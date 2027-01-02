#include "accessories.h"
#include "event_log.h"
#include "lock_control.h"
#include "board_pins.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include <stdatomic.h>
#include <inttypes.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>

enum {
    UPLOAD_CHUNK_SAMPLES = 192,
    PLAYBACK_BUFFER_SAMPLES = 512,
    FILE_LIMIT = 16,
    NAME_LIMIT = 20,
    LOG_FILE_COUNT = 8,
    LOG_RECORDS_PER_FILE = 80,
    LOG_MAX_RECORDS = LOG_FILE_COUNT * LOG_RECORDS_PER_FILE,
    LOG_QUEUE_LENGTH = 32,
    LOG_BATCH_SIZE = 8,
    LOG_PAGE_SIZE = 4,
    LOG_RESERVED_BYTES = 32768,
    FILESYSTEM_RESERVE_BYTES = 8192 + LOG_RESERVED_BYTES,
};
static const char *const tag = "accessories";
static const char *const fs_path = "/littlefs";
static const char *const default_name = "ding";
// Converted from data/ding.mp3 to mono signed PCM at 8 kHz.
static const uint8_t default_chime[] = {
#embed "ding.pcm"
};
static int8_t playback_buffer[PLAYBACK_BUFFER_SAMPLES];
static uint8_t upload_buffer[UPLOAD_CHUNK_SAMPLES];
static uint8_t filesystem_scan_block[4096];
static size_t upload_written, upload_expected;
static char staging_name[NAME_LIMIT + 1], selected_names[2][NAME_LIMIT + 1] = {"ding", "ding"};
static char preview_name[NAME_LIMIT + 1];
static unsigned selection_revision[2];
static bool filesystem_ready;
static SemaphoreHandle_t audio_mutex;
static SemaphoreHandle_t log_mutex;
static SemaphoreHandle_t log_flush_mutex;
static QueueHandle_t log_queue;
static FILE *upload_file;
static atomic_int selected, volume = 30, tilt_volume = 30, preview_slot;
static atomic_int power_mode, reading, measured, percent = -1, battery_threshold = 20;
static atomic_bool ble_connected;
static atomic_bool log_enabled, log_write_safe = true;
static atomic_uint log_dropped, log_write_failures;
typedef struct {
    uint32_t sequence;
    uint64_t uptime_ms;
    uint16_t event;
    int16_t value;
    uint16_t millivolts;
    unsigned generation;
} log_record_t;
static log_record_t log_records[LOG_MAX_RECORDS];
static size_t log_record_count;
static uint32_t log_next_sequence = 1;
static unsigned log_file_index, log_file_records;
static atomic_uint log_generation;
static adc_oneshot_unit_handle_t adc;
static nvs_handle_t prefs;
typedef struct { int raw, reference, empty, full; } calibration_t;
static calibration_t calibration;
static SemaphoreHandle_t battery_mutex;
static TaskHandle_t battery_task_handle;
static i2s_chan_handle_t tx;

int audio_volume(void) { return atomic_load(&volume); }
int audio_tilt_volume(void) { return atomic_load(&tilt_volume); }
void sound_select(int slot) { atomic_store(&selected, slot); }
int battery_percent(void) { return atomic_load(&percent); }
int battery_mv(void) { return atomic_load(&measured); }
int battery_raw(void) { return atomic_load(&reading); }
int battery_threshold_percent(void) { return atomic_load(&battery_threshold); }
int accessories_power_mode(void) { return atomic_load(&power_mode); }

void accessories_set_ble_connection(bool connected)
{
    atomic_store(&ble_connected, connected);
    if (battery_task_handle) xTaskNotifyGive(battery_task_handle);
}

static void log_path(char *path, size_t capacity, unsigned index)
{
    snprintf(path, capacity, "%s/events_%u.log", fs_path, index);
}

static const char *check_log_storage_budget(void)
{
    size_t total_bytes, used_bytes;
    const char *error = NULL;
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    if (esp_littlefs_info("littlefs", &total_bytes, &used_bytes) != ESP_OK) {
        error = "filesystem_error";
        goto done;
    }
    size_t log_bytes = 0;
    for (unsigned i = 0; i < LOG_FILE_COUNT; i++) {
        char path[48];
        struct stat info;
        log_path(path, sizeof(path), i);
        if (stat(path, &info) == 0) {
            if (info.st_size > 0) log_bytes += (size_t)info.st_size;
        } else if (errno != ENOENT) {
            error = "filesystem_error";
            goto done;
        }
    }
    size_t available = total_bytes > used_bytes ? total_bytes - used_bytes : 0;
    if (available + log_bytes < FILESYSTEM_RESERVE_BYTES)
        error = "insufficient_space";
done:
    xSemaphoreGive(audio_mutex);
    return error;
}

static void cache_log_record(const log_record_t *record)
{
    if (log_record_count == LOG_MAX_RECORDS) {
        memmove(log_records, log_records + 1,
                (LOG_MAX_RECORDS - 1) * sizeof(log_records[0]));
        log_record_count--;
    }
    log_records[log_record_count++] = *record;
}

static int compare_log_records(const void *left, const void *right)
{
    const log_record_t *a = left, *b = right;
    return a->sequence < b->sequence ? -1 : a->sequence > b->sequence;
}

static void load_log_records(void)
{
    uint32_t newest_sequence = 0;
    unsigned newest_file = 0, newest_file_records = 0;
    log_record_count = 0;
    for (unsigned index = 0; index < LOG_FILE_COUNT; index++) {
        char path[48], line[64];
        unsigned file_lines = 0;
        bool file_corrupt = false;
        uint32_t last_sequence = 0;
        log_path(path, sizeof(path), index);
        FILE *file = fopen(path, "rb");
        if (!file) {
            if (errno != ENOENT) ESP_LOGW(tag, "Unable to read event log %s: %d", path, errno);
            continue;
        }
        while (fgets(line, sizeof(line), file)) {
            log_record_t record;
            unsigned event;
            int value, millivolts;
            file_lines++;
            if (!strchr(line, '\n') ||
                sscanf(line, "%" SCNu32 ",%" SCNu64 ",%u,%d,%d",
                       &record.sequence, &record.uptime_ms, &event, &value,
                       &millivolts) != 5 ||
                !record.sequence || event > UINT16_MAX ||
                value < INT16_MIN || value > INT16_MAX ||
                millivolts < 0 || millivolts > UINT16_MAX) {
                file_corrupt = true;
                continue;
            }
            record.event = (uint16_t)event;
            record.value = (int16_t)value;
            record.millivolts = (uint16_t)millivolts;
            record.generation = atomic_load(&log_generation);
            cache_log_record(&record);
            last_sequence = record.sequence;
        }
        if (ferror(file)) ESP_LOGW(tag, "Unable to scan event log %s", path);
        if (fclose(file) != 0) ESP_LOGW(tag, "Unable to close event log %s", path);
        if (last_sequence > newest_sequence) {
            newest_sequence = last_sequence;
            newest_file = index;
            newest_file_records = file_corrupt ? LOG_RECORDS_PER_FILE : file_lines;
        }
    }
    qsort(log_records, log_record_count, sizeof(log_records[0]), compare_log_records);
    log_next_sequence = newest_sequence + 1;
    if (!log_next_sequence) log_next_sequence = 1;
    if (newest_file_records >= LOG_RECORDS_PER_FILE) {
        log_file_index = (newest_file + 1) % LOG_FILE_COUNT;
        log_file_records = 0;
    } else {
        log_file_index = newest_file;
        log_file_records = newest_file_records;
    }
}

void accessories_log_event(bk_log_event_t event, int value)
{
    if (!log_queue || !log_mutex || !filesystem_ready || !atomic_load(&log_enabled))
        return;
    xSemaphoreTake(log_mutex, portMAX_DELAY);
    if (atomic_load(&log_enabled)) {
        int millivolts = battery_mv();
        log_record_t record = {
            .sequence = log_next_sequence,
            .uptime_ms = (uint64_t)(esp_timer_get_time() / 1000),
            .event = (uint16_t)event,
            .value = (int16_t)value,
            .millivolts = millivolts < 0 ? 0 :
                          millivolts > UINT16_MAX ? UINT16_MAX :
                          (uint16_t)millivolts,
            .generation = atomic_load(&log_generation),
        };
        if (xQueueSend(log_queue, &record, 0) == pdTRUE) {
            log_next_sequence++;
            if (!log_next_sequence) log_next_sequence = 1;
            cache_log_record(&record);
        } else {
            atomic_fetch_add(&log_dropped, 1);
        }
    }
    xSemaphoreGive(log_mutex);
}

void accessories_set_log_write_safe(bool safe)
{
    atomic_store(&log_write_safe, safe);
}

static bool write_log_batch(const log_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (log_file_records == LOG_RECORDS_PER_FILE) {
            log_file_index = (log_file_index + 1) % LOG_FILE_COUNT;
            char old_path[48];
            log_path(old_path, sizeof(old_path), log_file_index);
            if (remove(old_path) != 0 && errno != ENOENT) return false;
            log_file_records = 0;
        }
        char path[48];
        log_path(path, sizeof(path), log_file_index);
        FILE *file = fopen(path, log_file_records ? "ab" : "wb");
        if (!file) return false;
        bool saved = true;
        while (i < count && log_file_records < LOG_RECORDS_PER_FILE) {
            const log_record_t *record = &records[i];
            if (fprintf(file, "%" PRIu32 ",%" PRIu64 ",%u,%d,%u\n",
                        record->sequence, record->uptime_ms,
                        record->event, record->value, record->millivolts) <= 0) {
                saved = false;
                break;
            }
            log_file_records++;
            i++;
        }
        if (fclose(file) != 0) saved = false;
        if (!saved) {
            log_file_records = LOG_RECORDS_PER_FILE;
            return false;
        }
        i--;
    }
    return true;
}

static void event_log_writer(void *unused)
{
    for (;;) {
        log_record_t batch[LOG_BATCH_SIZE];
        if (xQueueReceive(log_queue, &batch[0], pdMS_TO_TICKS(10000)) != pdTRUE)
            continue;
        size_t count = 1;
        while (count < LOG_BATCH_SIZE &&
               xQueueReceive(log_queue, &batch[count], pdMS_TO_TICKS(2500)) == pdTRUE)
            count++;
        while (!atomic_load(&log_write_safe))
            vTaskDelay(pdMS_TO_TICKS(1000));
        xSemaphoreTake(log_flush_mutex, portMAX_DELAY);
        bool current = true;
        unsigned generation = atomic_load(&log_generation);
        for (size_t i = 0; i < count; i++)
            if (batch[i].generation != generation) current = false;
        bool saved = true;
        if (current) {
            xSemaphoreTake(audio_mutex, portMAX_DELAY);
            saved = filesystem_ready && write_log_batch(batch, count);
            xSemaphoreGive(audio_mutex);
        }
        xSemaphoreGive(log_flush_mutex);
        if (!saved) {
            atomic_fetch_add(&log_write_failures, count);
            ESP_LOGE(tag, "Failed to persist %u queued event log records",
                     (unsigned)count);
        }
    }
}

static const char *write_log_list(const char *topic, char *data, size_t capacity)
{
    if (strspn(topic, "0123456789") != strlen(topic) || !*topic)
        return "invalid_topic";
    errno = 0;
    char *end;
    unsigned long offset = strtoul(topic, &end, 10);
    if (errno || *end || offset > LOG_MAX_RECORDS) return "invalid_topic";
    xSemaphoreTake(log_mutex, portMAX_DELAY);
    int written = snprintf(data, capacity,
        "{\"enabled\":%s,\"count\":%u,\"dropped\":%u,\"write_failed\":%u,"
        "\"latest_seq\":%" PRIu32 ",\"entries\":[",
        atomic_load(&log_enabled) ? "true" : "false",
        (unsigned)log_record_count, atomic_load(&log_dropped),
        atomic_load(&log_write_failures),
        log_record_count ? log_records[log_record_count - 1].sequence : 0);
    if (written < 0 || (size_t)written >= capacity) {
        xSemaphoreGive(log_mutex);
        return "response_too_long";
    }
    size_t used = (size_t)written;
    size_t page_count = offset < log_record_count ? log_record_count - offset : 0;
    if (page_count > LOG_PAGE_SIZE) page_count = LOG_PAGE_SIZE;
    for (size_t i = 0; i < page_count; i++) {
        const log_record_t *record = &log_records[log_record_count - 1 - offset - i];
        written = snprintf(data + used, capacity - used,
            "%s{\"seq\":%" PRIu32 ",\"uptime_ms\":%" PRIu64
            ",\"event\":%u,\"value\":%d,\"mv\":%u}",
            i ? "," : "", record->sequence, record->uptime_ms,
            record->event, record->value, record->millivolts);
        if (written < 0 || (size_t)written >= capacity - used) {
            xSemaphoreGive(log_mutex);
            return "response_too_long";
        }
        used += (size_t)written;
    }
    written = snprintf(data + used, capacity - used, "]}");
    xSemaphoreGive(log_mutex);
    return written < 0 || (size_t)written >= capacity - used ?
        "response_too_long" : NULL;
}

static const char *set_log_enabled(const char *topic, char *data, size_t capacity)
{
    if (strcmp(topic, "0") && strcmp(topic, "1")) return "invalid_config";
    if (!filesystem_ready) return "filesystem_error";
    int enabled = topic[0] == '1';
    if (enabled) {
        const char *space_error = check_log_storage_budget();
        if (space_error) return space_error;
    }
    if (nvs_set_i32(prefs, "log_enabled", enabled) != ESP_OK ||
        nvs_commit(prefs) != ESP_OK)
        return "storage_error";
    atomic_store(&log_enabled, enabled);
    return write_log_list("0", data, capacity);
}

static const char *clear_event_logs(char *data, size_t capacity)
{
    if (!filesystem_ready) return "filesystem_error";
    xSemaphoreTake(log_flush_mutex, portMAX_DELAY);
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    xSemaphoreTake(log_mutex, portMAX_DELAY);
    bool cleared = true;
    for (unsigned i = 0; i < LOG_FILE_COUNT; i++) {
        char path[48];
        log_path(path, sizeof(path), i);
        if (remove(path) != 0 && errno != ENOENT) cleared = false;
    }
    if (cleared) {
        xQueueReset(log_queue);
        log_record_count = 0;
        log_next_sequence = 1;
        log_file_index = log_file_records = 0;
        atomic_store(&log_dropped, 0);
        atomic_store(&log_write_failures, 0);
        atomic_fetch_add(&log_generation, 1);
    }
    xSemaphoreGive(log_mutex);
    xSemaphoreGive(audio_mutex);
    xSemaphoreGive(log_flush_mutex);
    if (!cleared) return "filesystem_error";
    return write_log_list("0", data, capacity);
}

static bool valid_name(const char *name)
{
    size_t length = strlen(name);
    if (!length || length > NAME_LIMIT) return false;
    for (size_t i = 0; i < length; i++)
        if (!((name[i] >= 'a' && name[i] <= 'z') ||
              (name[i] >= '0' && name[i] <= '9') || name[i] == '_'))
            return false;
    return true;
}

static void audio_path(char *path, size_t capacity, const char *name)
{
    snprintf(path, capacity, "%s/%s.pcm", fs_path, name);
}

static bool audio_file_exists(const char *name)
{
    char path[48];
    audio_path(path, sizeof(path), name);
    struct stat info;
    return stat(path, &info) == 0 && info.st_size > 0;
}

static void abort_upload_locked(void)
{
    if (upload_file) {
        if (fclose(upload_file) != 0)
            ESP_LOGW(tag, "Failed to close incomplete audio upload");
        upload_file = NULL;
    }
    if (filesystem_ready) {
        char path[48];
        snprintf(path, sizeof(path), "%s/.upload.tmp", fs_path);
        if (remove(path) != 0 && errno != ENOENT)
            ESP_LOGW(tag, "Failed to remove incomplete audio upload: %d", errno);
    }
    upload_expected = upload_written = 0;
    staging_name[0] = 0;
}

void accessories_disconnect(void)
{
    if (!audio_mutex) return;
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    abort_upload_locked();
    atomic_store(&preview_slot, 0);
    preview_name[0] = 0;
    xSemaphoreGive(audio_mutex);
}

static int count_audio_files(void)
{
    DIR *directory = opendir(fs_path);
    if (!directory) return -1;
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        size_t length = strlen(entry->d_name);
        if (length <= 4 || strcmp(entry->d_name + length - 4, ".pcm")) continue;
        char name[NAME_LIMIT + 1];
        size_t name_length = length - 4;
        if (name_length > NAME_LIMIT) continue;
        memcpy(name, entry->d_name, name_length);
        name[name_length] = 0;
        if (valid_name(name)) count++;
    }
    closedir(directory);
    return count;
}

static const char *write_file_list(char *data, size_t capacity)
{
    DIR *directory = opendir(fs_path);
    if (!directory) return "filesystem_error";
    size_t used_data = (size_t)snprintf(data, capacity,
        "{\"files\":[");
    if (used_data >= capacity) { closedir(directory); return "response_too_long"; }
    size_t count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        size_t length = strlen(entry->d_name);
        if (length <= 4 || strcmp(entry->d_name + length - 4, ".pcm")) continue;
        char name[NAME_LIMIT + 1];
        size_t name_length = length - 4;
        if (name_length > NAME_LIMIT) continue;
        memcpy(name, entry->d_name, name_length);
        name[name_length] = 0;
        if (!valid_name(name)) continue;
        if (count == FILE_LIMIT) { closedir(directory); return "too_many_files"; }
        int written = snprintf(data + used_data, capacity - used_data, "%s\"%s\"",
                               count ? "," : "", name);
        if (written < 0 || (size_t)written >= capacity - used_data) {
            closedir(directory);
            return "response_too_long";
        }
        used_data += (size_t)written;
        count++;
    }
    closedir(directory);
    int written = snprintf(data + used_data, capacity - used_data,
        "],\"speaker\":\"%s\",\"tilt\":\"%s\"}",
        selected_names[0], selected_names[1]);
    return written < 0 || (size_t)written >= capacity - used_data ?
        "response_too_long" : NULL;
}

static const char *begin_audio_upload(const char *topic)
{
    const char *separator = strrchr(topic, '_');
    if (!separator || separator == topic || (size_t)(separator - topic) > NAME_LIMIT)
        return "invalid_filename";
    char name[NAME_LIMIT + 1];
    size_t name_length = (size_t)(separator - topic);
    memcpy(name, topic, name_length);
    name[name_length] = 0;
    if (!valid_name(name)) return "invalid_filename";
    errno = 0;
    char *end;
    unsigned long long samples = strtoull(separator + 1, &end, 10);
    if (errno || end == separator + 1 || *end || !samples || samples > SIZE_MAX)
        return "invalid_clip";
    if (!strcmp(name, default_name)) return "default_file";

    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    abort_upload_locked();
    char target[48], temporary[48];
    audio_path(target, sizeof(target), name);
    snprintf(temporary, sizeof(temporary), "%s/.upload.tmp", fs_path);
    struct stat info;
    if (stat(target, &info) == 0) {
        xSemaphoreGive(audio_mutex);
        return "file_exists";
    }
    if (errno != ENOENT) {
        xSemaphoreGive(audio_mutex);
        return "filesystem_error";
    }
    int count = count_audio_files();
    size_t total_bytes, used_bytes;
    if (count < 0 || esp_littlefs_info("littlefs", &total_bytes, &used_bytes) != ESP_OK) {
        xSemaphoreGive(audio_mutex);
        return "filesystem_error";
    }
    size_t available = total_bytes > used_bytes ? total_bytes - used_bytes : 0;
    if (available <= FILESYSTEM_RESERVE_BYTES ||
        samples > available - FILESYSTEM_RESERVE_BYTES) {
        xSemaphoreGive(audio_mutex);
        return "insufficient_space";
    }
    if (count >= FILE_LIMIT) {
        xSemaphoreGive(audio_mutex);
        return "file_limit";
    }
    upload_file = fopen(temporary, "wb");
    if (!upload_file) {
        xSemaphoreGive(audio_mutex);
        return "filesystem_error";
    }
    strcpy(staging_name, name);
    upload_expected = (size_t)samples;
    upload_written = 0;
    xSemaphoreGive(audio_mutex);
    return NULL;
}

static const char *write_audio_chunk(const char *topic)
{
    size_t length = strlen(topic);
    if (!length || length % 2 || length / 2 > sizeof(upload_buffer) ||
        strspn(topic, "0123456789abcdef") != length)
        return "invalid_chunk";
    size_t bytes = length / 2;
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    if (!upload_file || !upload_expected || bytes > upload_expected - upload_written) {
        xSemaphoreGive(audio_mutex);
        return "invalid_chunk";
    }
    for (size_t i = 0; i < bytes; i++) {
        char pair[] = {topic[2*i], topic[2*i+1], 0};
        upload_buffer[i] = (uint8_t)strtoul(pair, NULL, 16);
    }

    if (fwrite(upload_buffer, 1, bytes, upload_file) != bytes) {
        abort_upload_locked();
        xSemaphoreGive(audio_mutex);
        return "filesystem_error";
    }
    upload_written += bytes;
    if (upload_written == upload_expected) {
        char target[48], temporary[48];
        audio_path(target, sizeof(target), staging_name);
        snprintf(temporary, sizeof(temporary), "%s/.upload.tmp", fs_path);
        bool saved = fflush(upload_file) == 0;
        if (fclose(upload_file) != 0) saved = false;
        upload_file = NULL;
        if (!saved || rename(temporary, target) != 0) {
            remove(temporary);
            upload_expected = upload_written = 0;
            staging_name[0] = 0;
            xSemaphoreGive(audio_mutex);
            return "filesystem_error";
        }
        upload_expected = upload_written = 0;
        staging_name[0] = 0;
    }
    xSemaphoreGive(audio_mutex);
    return NULL;
}

static const char *select_audio(const char *topic)
{
    if ((topic[0] != '1' && topic[0] != '2') || topic[1] != '_') return "invalid_config";
    const char *name = topic + 2;
    if (!valid_name(name)) return "invalid_filename";
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    if (!audio_file_exists(name)) {
        xSemaphoreGive(audio_mutex);
        return "file_not_found";
    }
    if (atomic_load(&preview_slot)) {
        xSemaphoreGive(audio_mutex);
        return "audio_busy";
    }
    const char *key = topic[0] == '1' ? "speaker" : "tilt";
    if (nvs_set_str(prefs, key, name) != ESP_OK || nvs_commit(prefs) != ESP_OK) {
        xSemaphoreGive(audio_mutex);
        return "storage_error";
    }
    unsigned slot = (unsigned)(topic[0] - '1');
    strcpy(selected_names[slot], name);
    selection_revision[slot]++;
    xSemaphoreGive(audio_mutex);
    return NULL;
}

static void sample_voltage(void *arg)
{
    static bool previous_low;
    for (;;) {
        int sum = 0, raw = 0;
        for (int i = 0; i < 16; i++) {
            if (adc_oneshot_read(adc, ADC_CHANNEL_6, &raw) != ESP_OK || raw < 1 || raw >= 4095) {
                sum = 0;
                break;
            }
            sum += raw;
        }
        raw = sum / 16;
        xSemaphoreTake(battery_mutex, portMAX_DELAY);
        int mv = raw && calibration.raw ? raw * calibration.reference / calibration.raw : 0;
        int level = mv ? (mv - calibration.empty) * 100 / (calibration.full - calibration.empty) : -1;
        atomic_store(&reading, raw);
        atomic_store(&measured, mv);
        atomic_store(&percent, mv ? (level < 0 ? 0 : level > 100 ? 100 : level) : -1);
        xSemaphoreGive(battery_mutex);
        bool low = battery_percent() >= 0 &&
                   battery_percent() <= battery_threshold_percent();
        if (low != previous_low) {
            previous_low = low;
            accessories_log_event(BK_LOG_BATTERY, low ? 1 : 0);
        }
        uint32_t interval_ms = atomic_load(&ble_connected) ? 500 :
            accessories_power_mode() == 1 ? 5000 : 500;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(interval_ms));
    }
}

static esp_err_t mount_audio_fs(void)
{
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, "littlefs");
    if (!partition) return ESP_ERR_NOT_FOUND;
    bool blank = true;
    for (size_t offset = 0; blank && offset < partition->size; offset += sizeof(filesystem_scan_block)) {
        size_t length = partition->size - offset < sizeof(filesystem_scan_block) ?
            partition->size - offset : sizeof(filesystem_scan_block);
        esp_err_t err = esp_partition_read(partition, offset, filesystem_scan_block, length);
        if (err != ESP_OK) return err;
        for (size_t i = 0; i < length; i++) {
            if (filesystem_scan_block[i] != 0xff) { blank = false; break; }
        }
    }
    if (blank) {
        esp_err_t err = esp_littlefs_format("littlefs");
        if (err != ESP_OK) return err;
    }
    const esp_vfs_littlefs_conf_t fs_config = {
        .base_path = fs_path,
        .partition_label = "littlefs",
        .format_if_mount_failed = false,
    };
    return esp_vfs_littlefs_register(&fs_config);
}

static void close_playback_file(FILE **file, bool *channel_enabled)
{
    if (*file) {
        if (fclose(*file) != 0) ESP_LOGW(tag, "Failed to close audio file");
        *file = NULL;
    }
    if (*channel_enabled) {
        gpio_set_level(BK_AMP_SD, 0);
        ESP_ERROR_CHECK(i2s_channel_disable(tx));
        *channel_enabled = false;
    }
}

static void playback(void *arg)
{
    FILE *file = NULL;
    int current_slot = 0, failed_slot = 0;
    unsigned current_revision = 0, failed_revision = 0;
    size_t buffered = 0, cursor = 0, file_size = 0, remaining = 0;
    bool channel_enabled = false, current_preview = false;
    for (;;) {
        int16_t frames[64 * 2];
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        int preview = atomic_load(&preview_slot);
        bool one_shot = preview != 0;
        int slot = one_shot ? preview : atomic_load(&selected);
        if (slot < 0 || slot > 2) slot = 0;
        int gain = slot == 2 ? atomic_load(&tilt_volume) : atomic_load(&volume);
        if (!one_shot && !gain) slot = 0;
        unsigned revision = slot ? selection_revision[slot-1] : 0;
        if (!one_shot && slot == failed_slot && revision == failed_revision) {
            slot = 0;
        }
        if (slot != current_slot || (slot && revision != current_revision) ||
            (slot && one_shot != current_preview)) {
            if (current_slot) accessories_log_event(BK_LOG_AUDIO, 0);
            close_playback_file(&file, &channel_enabled);
            current_slot = 0;
            current_preview = false;
            buffered = cursor = file_size = remaining = 0;
            if (slot) {
                char path[48];
                audio_path(path, sizeof(path),
                    one_shot ? preview_name : selected_names[slot-1]);
                file = fopen(path, "rb");
                if (!file || fseek(file, 0, SEEK_END) != 0) {
                    if (file) fclose(file);
                    file = NULL;
                    ESP_LOGE(tag, "Unable to open selected audio file %s", path);
                    failed_slot = slot;
                    failed_revision = revision;
                    if (one_shot) {
                        atomic_store(&preview_slot, 0);
                        preview_name[0] = 0;
                    }
                    slot = 0;
                } else {
                    long length = ftell(file);
                    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) {
                        fclose(file);
                        file = NULL;
                        ESP_LOGE(tag, "Invalid selected audio file %s", path);
                        failed_slot = slot;
                        failed_revision = revision;
                        if (one_shot) {
                            atomic_store(&preview_slot, 0);
                            preview_name[0] = 0;
                        }
                        slot = 0;
                    } else {
                        file_size = remaining = (size_t)length;
                        ESP_ERROR_CHECK(i2s_channel_enable(tx));
                        channel_enabled = true;
                        current_slot = slot;
                        current_revision = revision;
                        current_preview = one_shot;
                        failed_slot = 0;
                        accessories_log_event(BK_LOG_AUDIO,
                            one_shot ? slot + 2 : slot);
                    }
                }
            }
        }
        bool preview_done = false;
        if (slot) {
            bool read_error = false;
            int i = 0;
            for (; i < 64; i++) {
                if (cursor == buffered) {
                    if (!remaining) {
                        if (one_shot) { preview_done = true; break; }
                        rewind(file);
                        remaining = file_size;
                    }
                    size_t read_size = remaining < sizeof(playback_buffer) ?
                        remaining : sizeof(playback_buffer);
                    buffered = fread(playback_buffer, 1, read_size, file);
                    cursor = 0;
                    if (!buffered) { read_error = true; break; }
                    remaining -= buffered;
                }
                frames[2*i] = frames[2*i+1] = playback_buffer[cursor++] * 256 * gain / 100;
            }
            if (one_shot && !remaining && cursor == buffered) preview_done = true;
            for (; i < 64; i++) frames[2*i] = frames[2*i+1] = 0;
            if (read_error) {
                ESP_LOGE(tag, "Audio stream read failed for %s",
                    one_shot ? preview_name : selected_names[current_slot-1]);
                failed_slot = current_slot;
                failed_revision = current_revision;
                if (one_shot) {
                    atomic_store(&preview_slot, 0);
                    preview_name[0] = 0;
                }
                slot = 0;
                accessories_log_event(BK_LOG_AUDIO, 0);
                current_slot = 0;
                current_preview = false;
                buffered = cursor = file_size = remaining = 0;
                close_playback_file(&file, &channel_enabled);
            }
        }
        xSemaphoreGive(audio_mutex);
        if (slot) {
            size_t written;
            ESP_ERROR_CHECK(i2s_channel_write(tx, frames, sizeof(frames), &written, 100));
            gpio_set_level(BK_AMP_SD, 1);
            if (preview_done) {
                vTaskDelay(pdMS_TO_TICKS(30));
                xSemaphoreTake(audio_mutex, portMAX_DELAY);
                if (atomic_load(&preview_slot) == slot) {
                    atomic_store(&preview_slot, 0);
                    preview_name[0] = 0;
                    accessories_log_event(BK_LOG_AUDIO, 0);
                    close_playback_file(&file, &channel_enabled);
                    current_slot = 0;
                    current_preview = false;
                    buffered = cursor = file_size = remaining = 0;
                }
                xSemaphoreGive(audio_mutex);
            }
        } else vTaskDelay(pdMS_TO_TICKS(10));
    }
}

const char *accessory_command(const char *cmd, const char *topic, char *data, size_t capacity)
{
    int a,b,c; char tail;
    if (!strcmp(cmd, "log_list")) {
        if (!filesystem_ready) return "filesystem_error";
        return write_log_list(topic, data, capacity);
    } else if (!strcmp(cmd, "log_enable")) {
        return set_log_enabled(topic, data, capacity);
    } else if (!strcmp(cmd, "log_clear")) {
        return clear_event_logs(data, capacity);
    }
    if (!filesystem_ready &&
        (!strcmp(cmd,"audio_list") || !strcmp(cmd,"audio_begin") ||
         !strcmp(cmd,"audio_chunk") || !strcmp(cmd,"audio_delete") ||
         !strcmp(cmd,"audio_select") || !strcmp(cmd,"audio_preview")))
        return "filesystem_error";
    if (!strcmp(cmd,"audio_list")) {
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        const char *err = write_file_list(data, capacity);
        xSemaphoreGive(audio_mutex);
        return err;
    } else if (!strcmp(cmd,"audio_begin")) {
        return begin_audio_upload(topic);
    } else if (!strcmp(cmd,"audio_chunk")) {
        return write_audio_chunk(topic);
    } else if (!strcmp(cmd,"audio_delete")) {
        if (!valid_name(topic)) return "invalid_filename";
        if (!strcmp(topic, default_name)) return "default_file";
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        if (!strcmp(topic, selected_names[0]) || !strcmp(topic, selected_names[1]) ||
            (atomic_load(&preview_slot) && !strcmp(topic, preview_name))) {
            xSemaphoreGive(audio_mutex);
            return "file_in_use";
        }
        char path[48];
        audio_path(path, sizeof(path), topic);
        if (remove(path) != 0) {
            xSemaphoreGive(audio_mutex);
            return "file_not_found";
        }
        const char *err = write_file_list(data, capacity);
        xSemaphoreGive(audio_mutex);
        return err;
    } else if (!strcmp(cmd,"audio_select")) {
        const char *err = select_audio(topic);
        if (err) return err;
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        err = write_file_list(data, capacity);
        xSemaphoreGive(audio_mutex);
        return err;
    } else if (!strcmp(cmd,"audio_preview")) {
        int slot = 0;
        const char *name = NULL;
        if (!strncmp(topic, "speaker_", 8)) { slot = 1; name = topic + 8; }
        else if (!strncmp(topic, "tilt_", 5)) { slot = 2; name = topic + 5; }
        if (!slot) return "invalid_config";
        if (!valid_name(name)) return "invalid_filename";
        int gain = slot == 2 ? audio_tilt_volume() : audio_volume();
        int level = battery_percent();
        if (!gain || (level >= 0 && level <= battery_threshold_percent())) return "audio_muted";
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        if (atomic_load(&selected) || atomic_load(&preview_slot)) {
            xSemaphoreGive(audio_mutex);
            return "audio_busy";
        }
        if (!audio_file_exists(name)) {
            xSemaphoreGive(audio_mutex);
            return "file_not_found";
        }
        strcpy(preview_name, name);
        atomic_store(&preview_slot, slot);
        xSemaphoreGive(audio_mutex);
    } else if (!strcmp(cmd,"set_volume") || !strcmp(cmd,"set_tilt_volume") ||
               !strcmp(cmd,"set_power_mode") || !strcmp(cmd,"set_battery_threshold")) {
        bool power=!strcmp(cmd,"set_power_mode");
        bool tilt=!strcmp(cmd,"set_tilt_volume");
        bool threshold=!strcmp(cmd,"set_battery_threshold");
        if (sscanf(topic,"%3d%c",&a,&tail)!=1 || a<0 || a>(power?1:100)) return "invalid_config";
        const char *key = power ? "power_mode" : tilt ? "tilt_volume" :
                          threshold ? "battery_threshold" : "volume";
        if (nvs_set_i32(prefs,key,a)!=ESP_OK || nvs_commit(prefs)!=ESP_OK) return "storage_error";
        if (power) {
            atomic_store(&power_mode,a);
            if (battery_task_handle) xTaskNotifyGive(battery_task_handle);
        }
        else if (threshold) atomic_store(&battery_threshold,a);
        else atomic_store(tilt ? &tilt_volume : &volume,a);
    } else if (!strcmp(cmd,"set_battery")) {
        if (sscanf(topic,"%4d_%4d_%4d%c",&a,&b,&c,&tail)!=3 || b<1000 || c>9000 || b>=c || a<b || a>c) return "invalid_calibration";
        calibration_t next={battery_raw(),a,b,c};
        if (!next.raw) return "adc_unavailable";
        if (nvs_set_blob(prefs,"battery",&next,sizeof(next))!=ESP_OK || nvs_commit(prefs)!=ESP_OK) return "storage_error";
        xSemaphoreTake(battery_mutex,portMAX_DELAY);
        calibration=next;
        atomic_store(&percent,-1);
        xSemaphoreGive(battery_mutex);
    } else return "unknown_command";
    return NULL;
}

void accessories_start(void)
{
    audio_mutex=xSemaphoreCreateMutex();
    battery_mutex=xSemaphoreCreateMutex();
    log_mutex=xSemaphoreCreateMutex();
    log_flush_mutex=xSemaphoreCreateMutex();
    log_queue=xQueueCreate(LOG_QUEUE_LENGTH, sizeof(log_record_t));
    ESP_ERROR_CHECK(audio_mutex && battery_mutex && log_mutex && log_flush_mutex && log_queue ?
                    ESP_OK : ESP_ERR_NO_MEM);
    esp_err_t fs_err = mount_audio_fs();
    if (fs_err == ESP_OK) {
        char path[48];
        audio_path(path, sizeof(path), default_name);
        struct stat info;
        if (stat(path, &info) != 0) {
            if (errno != ENOENT) fs_err = ESP_FAIL;
            else {
                FILE *file = fopen(path, "wb");
                if (!file) fs_err = ESP_FAIL;
                else {
                    bool saved = fwrite(default_chime, 1, sizeof(default_chime), file) == sizeof(default_chime);
                    if (fclose(file) != 0) saved = false;
                    if (!saved) fs_err = ESP_FAIL;
                }
            }
        }
    }
    filesystem_ready = fs_err == ESP_OK;
    if (!filesystem_ready)
        ESP_LOGE(tag, "LittleFS unavailable; BLE will remain available for other controls: %s",
                 esp_err_to_name(fs_err));
    else load_log_records();
    ESP_ERROR_CHECK(nvs_open("accessories",NVS_READWRITE,&prefs));
    int32_t log_setting;
    esp_err_t log_setting_err = nvs_get_i32(prefs, "log_enabled", &log_setting);
    if (log_setting_err == ESP_OK) {
        if (log_setting == 0 || log_setting == 1)
            atomic_store(&log_enabled, log_setting == 1);
        else ESP_LOGW(tag, "Ignoring invalid event log setting: %" PRId32, log_setting);
        if (log_setting == 1) {
            const char *space_error = check_log_storage_budget();
            if (space_error) {
                atomic_store(&log_enabled, false);
                ESP_LOGE(tag, "Event logging disabled: %s", space_error);
            }
        }
    } else if (log_setting_err != ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGW(tag, "Unable to read event log setting: %s", esp_err_to_name(log_setting_err));
    for (unsigned slot = 0; slot < 2; slot++) {
        const char *key = slot ? "tilt" : "speaker";
        char saved_name[NAME_LIMIT + 1] = {0};
        size_t size = sizeof(saved_name);
        if (!filesystem_ready || nvs_get_str(prefs, key, saved_name, &size) != ESP_OK ||
            !valid_name(saved_name))
            strcpy(selected_names[slot], default_name);
        else strcpy(selected_names[slot], saved_name);
        if (filesystem_ready && !audio_file_exists(selected_names[slot])) {
            strcpy(selected_names[slot], default_name);
        }
    }
    int32_t setting;
    if (nvs_get_i32(prefs,"volume",&setting)==ESP_OK && setting>=0 && setting<=100) atomic_store(&volume,setting);
    if (nvs_get_i32(prefs,"tilt_volume",&setting)==ESP_OK && setting>=0 && setting<=100) atomic_store(&tilt_volume,setting);
    esp_err_t mode_err = nvs_get_i32(prefs, "power_mode", &setting);
    if (mode_err == ESP_OK && setting >= 0 && setting <= 1) {
        atomic_store(&power_mode, setting);
    } else {
        if (mode_err == ESP_OK)
            ESP_LOGW(tag, "Ignoring invalid power mode: %" PRId32, setting);
        else if (mode_err != ESP_ERR_NVS_NOT_FOUND)
            ESP_LOGW(tag, "Unable to read power mode: %s", esp_err_to_name(mode_err));
        int32_t old_economy;
        esp_err_t old_err = nvs_get_i32(prefs, "economy", &old_economy);
        if (old_err == ESP_OK && (old_economy == 0 || old_economy == 1)) {
            atomic_store(&power_mode, old_economy);
            esp_err_t migration_err = nvs_set_i32(prefs, "power_mode", old_economy);
            if (migration_err == ESP_OK) migration_err = nvs_commit(prefs);
            if (migration_err != ESP_OK)
                ESP_LOGW(tag, "Unable to migrate saved power mode: %s",
                         esp_err_to_name(migration_err));
        } else if (old_err != ESP_OK && old_err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(tag, "Unable to read legacy power mode: %s",
                     esp_err_to_name(old_err));
        }
    }
    if (nvs_get_i32(prefs,"battery_threshold",&setting)==ESP_OK && setting>=0 && setting<=100) atomic_store(&battery_threshold,setting);
    calibration_t saved;
    size_t size=sizeof(saved);
    if (nvs_get_blob(prefs,"battery",&saved,&size)==ESP_OK && size==sizeof(saved) && saved.raw>0 && saved.raw<4095 && saved.empty>=1000 && saved.full<=9000 && saved.empty<saved.full && saved.reference>=saved.empty && saved.reference<=saved.full) calibration=saved;
    adc_oneshot_unit_init_cfg_t unit={.unit_id=ADC_UNIT_1};
    adc_oneshot_chan_cfg_t ch={.atten=ADC_ATTEN_DB_12,.bitwidth=ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit,&adc));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc,ADC_CHANNEL_6,&ch));
    i2s_chan_config_t channel=I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO,I2S_ROLE_MASTER);
    channel.dma_desc_num=3; channel.dma_frame_num=64;
    ESP_ERROR_CHECK(i2s_new_channel(&channel,&tx,NULL));
    i2s_std_config_t cfg={
        .clk_cfg=I2S_STD_CLK_DEFAULT_CONFIG(8000),
        .slot_cfg=I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,I2S_SLOT_MODE_STEREO),
        .gpio_cfg={.mclk=I2S_GPIO_UNUSED,.bclk=BK_I2S_BCLK,.ws=BK_I2S_WS,.dout=BK_I2S_DOUT,.din=I2S_GPIO_UNUSED}
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx,&cfg));
    ESP_ERROR_CHECK(xTaskCreate(event_log_writer, "event_log", 3072, NULL, 2, NULL) == pdPASS ?
                    ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(playback,"speaker",3072,NULL,5,NULL)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(sample_voltage,"battery",3072,NULL,3,
                                &battery_task_handle)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    accessories_log_event(BK_LOG_BOOT, 0);
}
