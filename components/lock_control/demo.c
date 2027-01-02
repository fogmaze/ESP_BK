#include "demo.h"
#include "accessories.h"
#include "event_log.h"
#include <stdio.h>
#include <string.h>
#include "lock_control.h"

enum { LINK_MS=1200, DEBOUNCE_MS=20 };
typedef struct {
    enum position raw;
    enum position position;
    int angle;
    bool pwm;
    bool tilt_detected;
    int64_t changed, heartbeat;
    const char *fault;
} demo_t;

static void disable(demo_t *d, const char *reason)
{
    d->pwm = false;
    if (reason && !d->fault) d->fault = reason;
}

static void expire(demo_t *d, int64_t now)
{
    if (d->pwm && now >= d->heartbeat) disable(d, "session_expired");
}
static const char *remote(demo_t *d, const char *cmd, const char *topic, int64_t now)
{
    expire(d, now);
    if (!strcmp(cmd,"restart")) return NULL;
    if (!strcmp(cmd,"demo_stop")) {
        disable(d, NULL);
        return NULL;
    }
    if (!strcmp(cmd,"demo_state")) {
        d->heartbeat = now + LINK_MS;
        return NULL;
    }
    if (strcmp(cmd, "demo_servo")) return "unknown_command";
    if (d->fault || d->raw != CLEAR || now - d->changed < DEBOUNCE_MS) return "check_limits";
    size_t len = strlen(topic);
    if (len < 2 || len > 3 || topic[0] == '0' || strspn(topic, "0123456789") != len)
        return "invalid_angle";
    int angle = 0;
    for (; *topic; topic++) angle = 10 * angle + *topic - '0';
    if (angle < 45 || angle > 135) return "invalid_angle";
    d->angle = angle;
    d->pwm = true;
    d->heartbeat = now + LINK_MS;
    return NULL;
}
static void sample(demo_t *d, enum position raw, int64_t now)
{
    expire(d, now);
    if (raw != d->raw) {
        d->raw = raw;
        d->changed = now;
#ifdef ESP_PLATFORM
        accessories_log_event(BK_LOG_LIMIT, raw);
#endif
    }
    if (raw == INVALID) { disable(d, "both_limits"); return; }
    if (raw == OPEN || raw == CLOSED) {
        if (now-d->changed >= DEBOUNCE_MS) d->position = raw;
    }
    if (d->pwm && raw != CLEAR) disable(d, "unexpected_limit");
}

#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_bt.h"
#include "esp_pm.h"
#include "board_pins.h"
#include "driver/gpio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "freertos/semphr.h"
#include "driver/touch_sens.h"
#include "features.h"
#include "nvs.h"
#include <stdatomic.h>
static feature_config_t touch_config = {0, 20, 10}, latch_config = {0, 88, 103};
static touch_state_t touch_state;
static nvs_handle_t settings;
static TaskHandle_t control_task;
static atomic_bool ble_stack_ready;
static esp_pm_lock_handle_t mechanism_pm_lock;
static bool mechanism_lock_held;
static int configured_power_mode = -1;
static int configured_bt_power_mode = -1;

static void schedule_restart(void *unused)
{
    esp_restart();
}

static void load_config(const char *key, bool touch, feature_config_t *config)
{
    feature_config_t saved;
    size_t size = sizeof(saved);
    esp_err_t err = nvs_get_blob(settings, key, &saved, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    ESP_ERROR_CHECK(err);
    if (size == sizeof(saved) && valid_config(touch, saved)) *config = saved;
}
static touch_channel_handle_t touch_channel;
static bool touch_ready;

// IDF 6.0.1 on ESP32 only permits reads from the configured software filter.
static uint32_t keep_touch_count(touch_channel_handle_t channel,
                                 const touch_sw_filter_data_t *sample, void *context)
{
    return sample->curr_input;
}

static esp_err_t start_touch(void)
{
    touch_sensor_handle_t controller;
    touch_sensor_sample_config_t sample_cfg =
        TOUCH_SENSOR_V1_DEFAULT_SAMPLE_CONFIG(5.0, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_1V7);
    touch_sensor_config_t config = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, &sample_cfg);
    touch_channel_config_t channel = {
        .charge_speed = TOUCH_CHARGE_SPEED_7,
        .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
        .group = TOUCH_CHAN_TRIG_GROUP_BOTH,
    };
    esp_err_t err = touch_sensor_new_controller(&config, &controller);
    if (err == ESP_OK) err = touch_sensor_new_channel(controller, 7, &channel, &touch_channel); // GPIO27
    touch_sensor_filter_config_t filter = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
    filter.data_filter_fn = keep_touch_count;
    if (err == ESP_OK) err = touch_sensor_config_filter(controller, &filter);
    if (err == ESP_OK) err = touch_sensor_enable(controller);
    if (err == ESP_OK) err = touch_sensor_start_continuous_scanning(controller);
    return err;
}
static SemaphoreHandle_t mux;
static demo_t demo = { .raw=UNKNOWN, .position=UNKNOWN };

#include "bench.inc"

void demo_set_ble_stack_ready(void)
{
    atomic_store(&ble_stack_ready, true);
    if (control_task) xTaskNotifyGive(control_task);
}

void demo_set_ble_connection(bool connected)
{
#ifdef ESP_PLATFORM
    if (!mux) return;
    xSemaphoreTake(mux, portMAX_DELAY);
#endif
    int64_t now = 0;
#ifdef ESP_PLATFORM
    now = esp_timer_get_time() / 1000;
#else
    now = ble_disconnected_since ? ble_disconnected_since : 0;
#endif
    ble_connected = connected;
    if (connected) {
        ble_disconnected_since = 0;
    } else if (!ble_disconnected_since) {
        ble_disconnected_since = now;
    }
#ifdef ESP_PLATFORM
    xSemaphoreGive(mux);
    accessories_set_ble_connection(connected);
    if (control_task) xTaskNotifyGive(control_task);
#endif
}

void demo_set_owner_presence(bool present)
{
    if (!mux) return;
    xSemaphoreTake(mux, portMAX_DELAY);
    owner_present = present;
    if (present) {
        owner_seen = true;
        owner_absent_since = 0;
    } else if (owner_seen && !owner_absent_since) {
        owner_absent_since = esp_timer_get_time() / 1000;
    }
    xSemaphoreGive(mux);
}

esp_err_t demo_clear_keyless_on_unbind(void)
{
    xSemaphoreTake(mux, portMAX_DELAY);
    esp_err_t err = nvs_set_u8(settings, "keyless", 0);
    if (err == ESP_OK) err = nvs_commit(settings);
    if (err == ESP_OK) {
        keyless_enabled = false;
        keyless_stage = KEYLESS_DISABLED;
        owner_absent_since = 0;
    }
    xSemaphoreGive(mux);
    return err;
}

bool demo_owner_clear_button_pressed(void)
{
    return gpio_get_level(BK_OWNER_CLEAR_BUTTON) == 0;
}

void demo_disconnect(void)
{
    xSemaphoreTake(mux, portMAX_DELAY);
    if (moving() && !local_motion) halt_core("session_expired");
    accessories_disconnect();
    disable(&demo, NULL);
    demo.heartbeat = 0;

    xSemaphoreGive(mux);
}

const char *demo_request(const char *cmd, const char *topic, char *data, size_t capacity)
{
    xSemaphoreTake(mux, portMAX_DELAY);
    const char *err = NULL;
    bool accessory_response = false;
    bool touch = !strcmp(cmd, "set_touch");
    bool keyless = !strcmp(cmd, "set_keyless");
    bool auto_lock = !strcmp(cmd, "set_auto_lock");
    bool startup_behavior_setting = !strcmp(cmd, "set_startup_behavior");
    int64_t now=esp_timer_get_time()/1000;
    if (moving() && !local_motion && now>=demo.heartbeat) halt_core("session_expired");
    if (!strcmp(cmd,"demo_stop")) boot_pending=false;
    #ifdef ESP_PLATFORM
    demo.tilt_detected = !gpio_get_level(BK_TILT);
    #endif
    if (!strcmp(cmd,"restart")) {
        boot_pending=false;
        halt_core(NULL);
        disable(&demo,NULL);
        #ifdef ESP_PLATFORM
        esp_timer_handle_t restart_timer;
        esp_timer_create_args_t args = {
            .callback=schedule_restart, .arg=NULL, .name="restart"
        };
        if (esp_timer_create(&args,&restart_timer) == ESP_OK)
            esp_timer_start_once(restart_timer,100000);
        #endif
    } else if (!strcmp(cmd,"bench_close")) {
        err=request_close(now,false);
    } else if (!strcmp(cmd,"bench_unlock")) {
        accessories_log_event(BK_LOG_LOCK_REQUEST, 3);
        if (!latch_config.enabled) err="latch_disabled";
        else if (demo.pwm || moving() || demo.fault || now-demo.changed<DEBOUNCE_MS ||
                 (demo.raw!=CLOSED && demo.raw!=CLEAR))
            err="check_interlocks";
        else {
            demo.heartbeat=now+LINK_MS;
            begin_unlock(demo.raw);
        }
    } else if (!strcmp(cmd,"demo_stop") && moving()) {
        accessories_log_event(BK_LOG_LOCK_REQUEST, 7);
        halt_core(NULL);
    } else if (!strcmp(cmd,"demo_stop")) {
        accessories_log_event(BK_LOG_LOCK_REQUEST, 7);
        disable(&demo,NULL);
    }
    else if (moving() && strcmp(cmd,"demo_state")) err="mechanism_busy";
    else if (!strncmp(cmd,"audio_",6) || !strncmp(cmd,"log_",4) ||
             !strcmp(cmd,"set_volume") ||
             !strcmp(cmd,"set_tilt_volume") || !strcmp(cmd,"set_power_mode") ||
             !strcmp(cmd,"set_battery") || !strcmp(cmd,"set_battery_threshold")) {
        if (demo.pwm) err="stop_pwm_first";
        else {
            accessory_response = !strcmp(cmd,"audio_list") ||
                                 !strcmp(cmd,"audio_delete") ||
                                 !strcmp(cmd,"audio_select") ||
                                 !strcmp(cmd,"log_list") ||
                                 !strcmp(cmd,"log_enable") ||
                                 !strcmp(cmd,"log_clear");
            xSemaphoreGive(mux);
            err=accessory_command(cmd,topic,data,capacity);
            xSemaphoreTake(mux,portMAX_DELAY);
        }
    } else if (touch || !strcmp(cmd, "set_latch")) {
        feature_config_t next;
        if (!parse_config(touch, topic, &next)) err = "invalid_config";
        else if (demo.pwm) err = "stop_pwm_first";
        else {
            xSemaphoreGive(mux);
            esp_err_t result = nvs_set_blob(settings, touch ? "touch" : "latch", &next, sizeof(next));
            if (result == ESP_OK) result = nvs_commit(settings);
            xSemaphoreTake(mux, portMAX_DELAY);
            if (result != ESP_OK) err = "storage_error";
            else if (touch) {
                touch_config = next;
                touch_state = (touch_state_t){0};
            } else latch_config = next;
        }
    } else if (!strcmp(cmd, "set_travel_timeout")) {
        uint32_t next;
        if (!parse_travel_timeout(topic, &next)) err = "invalid_config";
        else if (demo.pwm) err = "stop_pwm_first";
        else {
            xSemaphoreGive(mux);
            esp_err_t result = nvs_set_u32(settings, "travel_timeout", next);
            if (result == ESP_OK) result = nvs_commit(settings);
            xSemaphoreTake(mux, portMAX_DELAY);
            if (result != ESP_OK) err = "storage_error";
            else travel_timeout_ms = next;
        }
    } else if (keyless) {
        if (strcmp(topic, "0") && strcmp(topic, "1")) err = "invalid_config";
        else if (moving() || demo.pwm) err = "mechanism_busy";
        else {
            bool enabled = topic[0] == '1';
            xSemaphoreGive(mux);
            esp_err_t result = nvs_set_u8(settings, "keyless", enabled ? 1 : 0);
            if (result == ESP_OK) result = nvs_commit(settings);
            xSemaphoreTake(mux, portMAX_DELAY);
            if (result != ESP_OK) err = "storage_error";
            else {
                int64_t update_now = esp_timer_get_time() / 1000;
                bool absent_long_enough = owner_absent_since &&
                    update_now - owner_absent_since >= OWNER_ABSENT_CONFIRM_MS;
                keyless_enabled = enabled;
                keyless_stage = !enabled ? KEYLESS_DISABLED :
                    (phase == LOCKED && owner_seen && !owner_present && absent_long_enough
                        ? KEYLESS_ARMED : KEYLESS_WAIT_LEAVE);
                if (!enabled || owner_present) owner_absent_since = 0;
                else if (phase == LOCKED && owner_seen && !absent_long_enough)
                    owner_absent_since = update_now;
            }
        }
    } else if (auto_lock) {
        if (strcmp(topic, "0") && strcmp(topic, "1")) err = "invalid_config";
        else if (moving() || demo.pwm) err = "mechanism_busy";
        else {
            bool enabled = topic[0] == '1';
            xSemaphoreGive(mux);
            esp_err_t result = nvs_set_u8(settings, "auto_lock", enabled ? 1 : 0);
            if (result == ESP_OK) result = nvs_commit(settings);
            xSemaphoreTake(mux, portMAX_DELAY);
            if (result != ESP_OK) err = "storage_error";
            else {
                auto_lock_enabled = enabled;
                ble_disconnected_since = enabled && !ble_connected
                    ? esp_timer_get_time() / 1000 : 0;
            }
        }
    } else if (startup_behavior_setting) {
        if (strcmp(topic, "0") && strcmp(topic, "1")) err = "invalid_config";
        else if (moving() || demo.pwm) err = "mechanism_busy";
        else {
            enum startup_behavior next = topic[0] == '1'
                ? STARTUP_CLOSE : STARTUP_UNLOCK;
            xSemaphoreGive(mux);
            esp_err_t result = nvs_set_u8(settings, "startup_behavior",
                                          (uint8_t)next);
            if (result == ESP_OK) result = nvs_commit(settings);
            xSemaphoreTake(mux, portMAX_DELAY);
            if (result != ESP_OK) err = "storage_error";
            else startup_behavior = next;
        }
    } else if (!strcmp(cmd, "demo_servo") && !latch_config.enabled) err = "latch_disabled";
    else
        err = remote(&demo, cmd, topic, esp_timer_get_time()/1000);
    touch_state_t reading = touch_state;
    demo_t s = demo;
    const char *state_name=reported_phase(now);
    enum phase snapshot=phase;
    bool cycle_pwm=snapshot==ENGAGE || snapshot==STARTUP_RELEASE ||
                   ((snapshot==RELEASE || snapshot==RELEASE_TO_CLOSE) && deadline!=0);
    xSemaphoreGive(mux);
    if (err) accessories_log_event(BK_LOG_ERROR, log_error_code(err));
    if (err) return err;
    if (accessory_response) return NULL;
    uint32_t raw;
    char count[16] = "null";
    raw = reading.raw;
    if (raw)
        snprintf(count, sizeof(count), "%lu", (unsigned long)raw);
    snprintf(data, capacity,
        "{"
        "\"phase\":\"%s\",\"adc\":%d,\"mv\":%d,\"pct\":%d,\"battery_threshold\":%d,\"power_mode\":%d,\"power_policy_active\":%s,\"volume\":%d,\"tilt_volume\":%d,"
        "\"keyless_enabled\":%s,\"keyless_state\":\"%s\","
        "\"auto_lock_enabled\":%s,"
        "\"startup_behavior\":%u,"
        "\"travel_timeout\":%lu,\"touch_cfg\":[%u,%u,%u],\"latch_cfg\":[%u,%u,%u],\"baseline\":%.0f,\"touch_active\":%s,\"warning_led\":%s,"
        "\"touch_raw\":%s,\"angle\":%d,\"pwm\":%s,\"limit_open\":%s,\"limit_closed\":%s,\"tilt\":%s,\"fault\":\"%s\"}",
        state_name,battery_raw(),battery_mv(),battery_percent(),battery_threshold_percent(),
        accessories_power_mode(),
        accessories_power_mode() == 1 && !ble_connected ? "true" : "false",
        audio_volume(),audio_tilt_volume(),
        keyless_enabled ? "true" : "false",
        keyless_stage == KEYLESS_DISABLED ? "disabled" :
            keyless_stage == KEYLESS_ARMED ? "armed" : "wait_leave",
        auto_lock_enabled ? "true" : "false",
        (unsigned)startup_behavior,
        (unsigned long)travel_timeout_ms,
        touch_config.enabled, touch_config.first, touch_config.second,
        latch_config.enabled, latch_config.first, latch_config.second,
        reading.baseline, reading.active ? "true":"false",
        reading.light_until > esp_timer_get_time()/1000 ? "true":"false",
        count, s.angle, (s.pwm || cycle_pwm) ? "true":"false", s.raw & OPEN ? "true":"false",
        s.raw & CLOSED ? "true":"false", s.tilt_detected ? "true":"false",
        s.fault ? s.fault : "");
    return NULL;
}

static void wake_demo(void *task) { xTaskNotifyGive((TaskHandle_t)task); }

static void apply_power_policy(int mode, bool mechanism_active)
{
    if (configured_power_mode != mode) {
        esp_pm_config_t config = {
            .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
            .min_freq_mhz = mode ? 80 : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
            .light_sleep_enable = false,
        };
        ESP_ERROR_CHECK(esp_pm_configure(&config));
        configured_power_mode = mode;
    }

    if (atomic_load(&ble_stack_ready) && configured_bt_power_mode != mode) {
        esp_err_t err = mode ? esp_bt_sleep_enable() : esp_bt_sleep_disable();
        ESP_ERROR_CHECK(err);
        configured_bt_power_mode = mode;
    }

    bool lock_needed = mode && mechanism_active;
    if (lock_needed && !mechanism_lock_held) {
        ESP_ERROR_CHECK(esp_pm_lock_acquire(mechanism_pm_lock));
        mechanism_lock_held = true;
    } else if (!lock_needed && mechanism_lock_held) {
        ESP_ERROR_CHECK(esp_pm_lock_release(mechanism_pm_lock));
        mechanism_lock_held = false;
    }
}

static void control_demo(void *unused)
{
    esp_timer_handle_t timer;
    esp_timer_create_args_t args = {
        .callback=wake_demo, .arg=xTaskGetCurrentTaskHandle(), .name="demo"
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 1000));
    bool led = false;
    unsigned period_us=1000;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreTake(mux, portMAX_DELAY);
        sample(&demo, read_limits(), esp_timer_get_time()/1000);
        // Commit power and direction before a stop/disconnect can invalidate the sample.
        if (!moving()) set_servo_angle(demo.pwm ? demo.angle : 0);
        static int64_t next_sample;
        int64_t now = esp_timer_get_time()/1000;
        tick_core(now);
        operator_inputs(now);
        if (now >= next_sample) {
            next_sample = now + 20;
            uint32_t raw = 0;
            if (!touch_ready || touch_channel_read_data(touch_channel, TOUCH_CHAN_DATA_TYPE_SMOOTH, &raw) != ESP_OK)
                raw = 0;
            bool was_active = touch_state.active;
            update_touch(&touch_state, touch_config, raw, now);
            if (raw && was_active != touch_state.active)
                printf("D27 %s\n", touch_state.active ? "touch" : "release");
            if (raw && was_active != touch_state.active)
                accessories_log_event(BK_LOG_TOUCH, touch_state.active ? 1 : 0);
        }
        int selected_power_mode = accessories_power_mode();
        int effective_power_mode = selected_power_mode == 1 && !ble_connected ? 1 : 0;
        bool mechanism_active = demo.pwm || moving();
        unsigned next_period=effective_power_mode && !mechanism_active ? 10000 : 1000;
        bool light = touch_state.light_until > now;
        accessories_set_log_write_safe(!moving() && !demo.pwm);
        static int previous_phase = -1;
        if (previous_phase != phase) {
            previous_phase = phase;
            accessories_log_event(BK_LOG_LOCK_PHASE, phase);
        }
        static const char *previous_fault;
        if (demo.fault != previous_fault) {
            previous_fault = demo.fault;
            if (demo.fault)
                accessories_log_event(BK_LOG_ERROR, log_error_code(demo.fault));
        }
        xSemaphoreGive(mux);
        apply_power_policy(effective_power_mode, mechanism_active);
        if (next_period!=period_us) {
            ESP_ERROR_CHECK(esp_timer_restart(timer,next_period));
            period_us=next_period;
        }
        if (light != led) {
            ESP_ERROR_CHECK(gpio_set_level(BK_WARNING_LED, light));
            led = light;
            accessories_log_event(BK_LOG_WARNING_LED, light ? 1 : 0);
        }
    }
}

void demo_start(void)
{
    mux = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(mux ? ESP_OK : ESP_ERR_NO_MEM);
    lock_control_init();
    gpio_config_t inputs={
        .pin_bit_mask=(1ULL<<4)|(1ULL<<33)|(1ULL<<BK_OWNER_CLEAR_BUTTON),
        .mode=GPIO_MODE_INPUT,
        .pull_up_en=GPIO_PULLUP_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&inputs));
    accessories_start();
    touch_ready = start_touch() == ESP_OK;
    ESP_ERROR_CHECK(nvs_open("feature_debug", NVS_READWRITE, &settings));
    load_config("touch", true, &touch_config);
    load_config("latch", false, &latch_config);
    uint32_t saved_travel_timeout;
    esp_err_t travel_timeout_result = nvs_get_u32(settings, "travel_timeout", &saved_travel_timeout);
    if (travel_timeout_result != ESP_ERR_NVS_NOT_FOUND) ESP_ERROR_CHECK(travel_timeout_result);
    if (travel_timeout_result == ESP_OK && saved_travel_timeout >= TRAVEL_TIMEOUT_MIN_MS &&
        saved_travel_timeout <= TRAVEL_TIMEOUT_MAX_MS)
        travel_timeout_ms = saved_travel_timeout;
    uint8_t saved_keyless = 0;
    esp_err_t keyless_result = nvs_get_u8(settings, "keyless", &saved_keyless);
    if (keyless_result != ESP_ERR_NVS_NOT_FOUND) ESP_ERROR_CHECK(keyless_result);
    keyless_enabled = saved_keyless != 0;
    keyless_stage = keyless_enabled ? KEYLESS_WAIT_LEAVE : KEYLESS_DISABLED;
    uint8_t saved_auto_lock = 0;
    esp_err_t auto_lock_result = nvs_get_u8(settings, "auto_lock", &saved_auto_lock);
    if (auto_lock_result != ESP_ERR_NVS_NOT_FOUND) ESP_ERROR_CHECK(auto_lock_result);
    auto_lock_enabled = saved_auto_lock != 0;
    uint8_t saved_startup_behavior = STARTUP_CLOSE;
    esp_err_t startup_behavior_result = nvs_get_u8(settings, "startup_behavior",
                                                    &saved_startup_behavior);
    if (startup_behavior_result != ESP_ERR_NVS_NOT_FOUND)
        ESP_ERROR_CHECK(startup_behavior_result);
    startup_behavior = saved_startup_behavior == STARTUP_UNLOCK
        ? STARTUP_UNLOCK : STARTUP_CLOSE;
    ble_connected = false;
    ble_disconnected_since = esp_timer_get_time() / 1000;
    startup_release_pending = true;
    local_motion = true;
    puts("SG90 BLE BENCH ONLY. Isolate wheel and disconnect N20.");
    ESP_ERROR_CHECK(gpio_set_level(BK_WARNING_LED, 0));
    gpio_config_t led = {
        .pin_bit_mask = 1ULL << BK_WARNING_LED,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&led));
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "mechanism",
                                       &mechanism_pm_lock));
    ESP_ERROR_CHECK(xTaskCreate(control_demo, "demo_motor", 4096, NULL, 10,
                                &control_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
#endif
