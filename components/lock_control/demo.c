#if defined(BK_PHYSICAL_DEMO) || !defined(ESP_PLATFORM)
#include "demo.h"
#include "n20.h"
#include <stdio.h>
#include <string.h>

enum { LINK_MS=1200, SESSION_MS=300000, RELEASE_MS=400, WARNING_MS=10000 };
typedef struct {
    enum position raw, side, target;
    int motor, angle;
    bool pwm;
    bool enabled, leaving, verifying, pulse;
    int64_t changed, started, contact, heartbeat, expires;
    int64_t led_until;
    const char *fault;
} demo_t;

static void disable(demo_t *d, const char *reason)
{
    d->pwm = false;
    d->motor = 0;
    d->led_until = 0;
    d->enabled = d->leaving = d->verifying = false;
    d->side = UNKNOWN;
    if (reason && !d->fault) d->fault = reason;
}

static void expire(demo_t *d, int64_t now)
{
    if (now >= d->led_until) d->led_until = 0;
    if (d->pwm && now >= d->heartbeat) disable(d, "session_expired");
    if (d->enabled && (now >= d->heartbeat || now >= d->expires))
        disable(d, "session_expired");
}

#ifndef BK_SERVO_DEMO
static const char *enable(demo_t *d, const char *topic, int64_t now)
{
    if (d->motor || d->verifying || d->enabled) return "busy";
    enum position side = !strcmp(topic, "open") ? OPEN :
                         !strcmp(topic, "closed") ? CLOSED : UNKNOWN;
    if (side == UNKNOWN) return "invalid_origin";
    if (d->raw == INVALID || d->raw == UNKNOWN || now - d->changed < DEBOUNCE_MS)
        return "check_limits";
    if (d->raw != CLEAR && d->raw != side) return "origin_mismatch";
    d->fault = NULL;
    d->side = side;
    d->enabled = true;
    d->expires = now + SESSION_MS;
    d->heartbeat = now + LINK_MS;
    return NULL;
}

#endif
static const char *remote(demo_t *d, const char *cmd, const char *topic, int64_t now)
{
    expire(d, now);
#ifndef BK_SERVO_DEMO
    if (!strcmp(cmd, "demo_enable")) return enable(d, topic, now);
#endif
    if (!strcmp(cmd,"demo_stop")) {
        disable(d, NULL);
        return NULL;
    }
    if (!strcmp(cmd,"demo_state")) {
        d->heartbeat = now + LINK_MS;
        return NULL;
    }
#ifdef BK_SERVO_DEMO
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
#else
    if (!strcmp(cmd, "demo_sound") || !strcmp(cmd, "demo_tone"))
        return d->enabled || d->motor || d->verifying ? "busy" : NULL;
    if (!d->enabled) return "local_confirmation_required";
    if (!strcmp(cmd,"demo_led_on") || !strcmp(cmd,"demo_led_off")) {
        d->led_until = !strcmp(cmd,"demo_led_on") ? now + WARNING_MS : 0;
        return NULL;
    }
    if (d->motor || d->verifying) return "busy";
    if (strcmp(cmd,"demo_forward") && strcmp(cmd,"demo_reverse")) return "unknown_command";
    bool forward = !strcmp(cmd,"demo_forward");
    if (d->side != (forward ? OPEN : CLOSED)) return "origin_mismatch";
    if (now - d->changed < DEBOUNCE_MS || (d->raw != CLEAR && d->raw != d->side))
        return "check_limits";
    d->target = forward ? CLOSED : OPEN;
    d->leaving = d->raw == d->side;
    d->motor = forward ? 1 : -1;
    d->started = now;
    return NULL;
#endif
}

static void sample(demo_t *d, enum position raw, int64_t now)
{
    expire(d, now);
    if (d->verifying && d->raw == d->target && now - d->changed >= MIN_PRESS_MS)
        d->pulse = true;
    if (raw != d->raw) {
        d->raw = raw;
        d->changed = now;
    }
    if (raw == INVALID) { disable(d, "both_limits"); return; }
    if (d->pwm && raw != CLEAR) disable(d, "unexpected_limit");
    if (!d->enabled) return;
    if (d->motor) {
        if (now - d->started >= TRAVEL_MS) { disable(d, "travel_timeout"); return; }
        if (d->leaving) {
            if (raw == d->target || now - d->started >= RELEASE_MS)
                disable(d, "release_timeout");
            else if (raw == CLEAR && now - d->changed >= DEBOUNCE_MS)
                d->leaving = false;
            return;
        }
        if (raw == CLEAR) return;
        d->motor = 0;
        if (raw != d->target) { disable(d, "wrong_endpoint"); return; }
        d->verifying = true;
        d->pulse = false;
        d->contact = now;
    }
    if (d->verifying) {
        if (raw != CLEAR && raw != d->target) { disable(d, "wrong_endpoint"); return; }
        if (now - d->contact >= REBOUND_MS) { disable(d, "unstable_target"); return; }
        if (now - d->changed >= DEBOUNCE_MS) {
            if (!d->pulse) { disable(d, "short_pulse"); return; }
            d->side = d->target;
            d->verifying = false;
        }
    } else if (raw != CLEAR && raw != d->side) {
        disable(d, "unexpected_limit");
    }
}

#ifdef BK_PHYSICAL_DEMO
#include "lock_control.h"
#include "bk_audio.h"
#include "esp_timer.h"
#include "board_pins.h"
#include "driver/gpio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "freertos/semphr.h"
#ifdef BK_SERVO_DEMO
#include "driver/touch_sens.h"
#ifdef BK_FEATURE_DEBUG
#include "features.h"
#include "nvs.h"
static feature_config_t touch_config = {0, 20, 10}, latch_config = {0, 88, 103};
static touch_state_t touch_state;
static nvs_handle_t settings;

static void load_config(const char *key, bool touch, feature_config_t *config)
{
    feature_config_t saved;
    size_t size = sizeof(saved);
    esp_err_t err = nvs_get_blob(settings, key, &saved, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    ESP_ERROR_CHECK(err);
    if (size == sizeof(saved) && valid_config(touch, saved)) *config = saved;
}
#endif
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
#endif
static SemaphoreHandle_t mux;
static demo_t demo = { .raw=UNKNOWN, .side=UNKNOWN };


void demo_disconnect(void)
{
    bk_audio_stop();
    xSemaphoreTake(mux, portMAX_DELAY);
    disable(&demo, NULL);
    demo.heartbeat = 0;

    xSemaphoreGive(mux);
}

const char *demo_request(const char *cmd, const char *topic, char *data, size_t capacity)
{
    // NimBLE serializes requests. Keep audio calls outside the motor critical section.
    if (!strcmp(cmd, "demo_enable") && bk_audio_busy()) return "busy";
    if (!strcmp(cmd, "demo_stop")) bk_audio_stop();
    xSemaphoreTake(mux, portMAX_DELAY);
    const char *err = NULL;
#ifdef BK_FEATURE_DEBUG
    bool touch = !strcmp(cmd, "set_touch");
    if (touch || !strcmp(cmd, "set_latch")) {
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
    } else if (!strcmp(cmd, "demo_servo") && !latch_config.enabled) err = "latch_disabled";
    else
#endif
        err = remote(&demo, cmd, topic, esp_timer_get_time()/1000);
#ifdef BK_FEATURE_DEBUG
    touch_state_t reading = touch_state;
#endif
    demo_t s = demo;
    xSemaphoreGive(mux);
    if (err) return err;
    if (!strcmp(cmd, "demo_sound") || !strcmp(cmd, "demo_tone")) {
        err = bk_audio_play(!strcmp(cmd, "demo_tone"));
        if (err) return err;
    }
#ifdef BK_SERVO_DEMO
    uint32_t raw;
    char count[16] = "null";
#ifdef BK_FEATURE_DEBUG
    raw = reading.raw;
    if (raw)
#else
    if (touch_ready && touch_channel_read_data(touch_channel, TOUCH_CHAN_DATA_TYPE_SMOOTH, &raw) == ESP_OK)
#endif
        snprintf(count, sizeof(count), "%lu", (unsigned long)raw);
    snprintf(data, capacity,
        "{"
#ifdef BK_FEATURE_DEBUG
        "\"touch_cfg\":[%u,%u,%u],\"latch_cfg\":[%u,%u,%u],\"baseline\":%.0f,\"touch_active\":%s,\"warning_led\":%s,"
#endif
        "\"touch_raw\":%s,\"angle\":%d,\"pwm\":%s,\"limit_open\":%s,\"limit_closed\":%s,\"fault\":\"%s\"}",
#ifdef BK_FEATURE_DEBUG
        touch_config.enabled, touch_config.first, touch_config.second,
        latch_config.enabled, latch_config.first, latch_config.second,
        reading.baseline, reading.active ? "true":"false",
        reading.light_until > esp_timer_get_time()/1000 ? "true":"false",
#endif
        count, s.angle, s.pwm ? "true":"false", s.raw & OPEN ? "true":"false",
        s.raw & CLOSED ? "true":"false", s.fault ? s.fault : "");
#else
    snprintf(data, capacity,
        "{\"enabled\":%s,\"motor\":%d,\"checking\":%s,\"side\":\"%s\","
        "\"limit_open\":%s,\"limit_closed\":%s,\"warning_led\":%s,\"audio\":\"%s\",\"fault\":\"%s\"}",
        s.enabled ? "true":"false", s.motor, s.verifying ? "true":"false",
        s.side == OPEN ? "open" : s.side == CLOSED ? "closed" : "unknown",
        s.raw & OPEN ? "true":"false", s.raw & CLOSED ? "true":"false",
        s.led_until ? "true":"false", bk_audio_state(), s.fault ? s.fault : "");
#endif
    return NULL;
}

static void wake_demo(void *task) { xTaskNotifyGive((TaskHandle_t)task); }

static void control_demo(void *unused)
{
    esp_timer_handle_t timer;
    esp_timer_create_args_t args = {
        .callback=wake_demo, .arg=xTaskGetCurrentTaskHandle(), .name="demo"
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 1000));
    bool led = false;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreTake(mux, portMAX_DELAY);
        sample(&demo, n20_read(), esp_timer_get_time()/1000);
        // Commit power and direction before a stop/disconnect can invalidate the sample.
        demo_drive(demo.motor, demo.pwm ? demo.angle : 0);
        bool light = demo.led_until != 0;
#ifdef BK_FEATURE_DEBUG
        static int64_t next_sample;
        int64_t now = esp_timer_get_time()/1000;
        if (now >= next_sample) {
            next_sample = now + 20;
            uint32_t raw = 0;
            if (!touch_ready || touch_channel_read_data(touch_channel, TOUCH_CHAN_DATA_TYPE_SMOOTH, &raw) != ESP_OK)
                raw = 0;
            bool was_active = touch_state.active;
            update_touch(&touch_state, touch_config, raw, now);
            if (raw && was_active != touch_state.active)
                printf("D27 %s\n", touch_state.active ? "touch" : "release");
        }
        light = touch_state.light_until > now;
#endif
        xSemaphoreGive(mux);
        if (light != led) {
            ESP_ERROR_CHECK(gpio_set_level(BK_WARNING_LED, light));
            led = light;
        }
    }
}

void demo_start(void)
{
    mux = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(mux ? ESP_OK : ESP_ERR_NO_MEM);
#ifdef BK_SERVO_DEMO
    lock_control_bench_init();
    touch_ready = start_touch() == ESP_OK;
#ifdef BK_FEATURE_DEBUG
    ESP_ERROR_CHECK(nvs_open("feature_debug", NVS_READWRITE, &settings));
    load_config("touch", true, &touch_config);
    load_config("latch", false, &latch_config);
#endif
    puts("SG90 BLE BENCH ONLY. Isolate wheel and disconnect N20.");
#else
    n20_init();
    puts("N20 BLE BENCH ONLY. Wheel isolated, latch disengaged. Confirm starting side before enabling.");
#endif
    ESP_ERROR_CHECK(gpio_set_level(BK_WARNING_LED, 0));
    gpio_config_t led = {
        .pin_bit_mask = 1ULL << BK_WARNING_LED,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&led));
    ESP_ERROR_CHECK(xTaskCreate(control_demo, "demo_motor", 4096, NULL, 10, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
#endif
#endif
