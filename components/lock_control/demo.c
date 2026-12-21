#if defined(BK_PHYSICAL_DEMO) || !defined(ESP_PLATFORM)
#include "demo.h"
#include "n20.h"
#include <stdio.h>
#include <string.h>

enum { LINK_MS=1200, SESSION_MS=300000, RELEASE_MS=400, WARNING_MS=10000 };
typedef struct {
    enum position raw, side, target;
    int motor;
    bool enabled, leaving, verifying, pulse;
    int64_t changed, started, contact, heartbeat, expires;
    int64_t led_until;
    const char *fault;
} demo_t;

static void disable(demo_t *d, const char *reason)
{
    d->motor = 0;
    d->led_until = 0;
    d->enabled = d->leaving = d->verifying = false;
    d->side = UNKNOWN;
    if (reason && !d->fault) d->fault = reason;
}

static void expire(demo_t *d, int64_t now)
{
    if (now >= d->led_until) d->led_until = 0;
    if (d->enabled && (now >= d->heartbeat || now >= d->expires))
        disable(d, "session_expired");
}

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

static const char *remote(demo_t *d, const char *cmd, const char *topic, int64_t now)
{
    expire(d, now);
    if (!strcmp(cmd, "demo_enable")) return enable(d, topic, now);
    if (!strcmp(cmd,"demo_stop")) {
        disable(d, NULL);
        return NULL;
    }
    if (!strcmp(cmd,"demo_state")) {
        d->heartbeat = now + LINK_MS;
        return NULL;
    }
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
#include "esp_timer.h"
#include "board_pins.h"
#include "driver/gpio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static demo_t demo = { .raw=UNKNOWN, .side=UNKNOWN };


void demo_disconnect(void)
{
    portENTER_CRITICAL(&mux);
    disable(&demo, NULL);
    demo.heartbeat = 0;

    portEXIT_CRITICAL(&mux);
}

const char *demo_request(const char *cmd, const char *topic, char *data, size_t capacity)
{
    portENTER_CRITICAL(&mux);
    const char *err = remote(&demo, cmd, topic, esp_timer_get_time()/1000);
    demo_t s = demo;
    portEXIT_CRITICAL(&mux);
    if (err) return err;
    snprintf(data, capacity,
        "{\"enabled\":%s,\"motor\":%d,\"checking\":%s,\"side\":\"%s\","
        "\"limit_open\":%s,\"limit_closed\":%s,\"warning_led\":%s,\"fault\":\"%s\"}",
        s.enabled ? "true":"false", s.motor, s.verifying ? "true":"false",
        s.side == OPEN ? "open" : s.side == CLOSED ? "closed" : "unknown",
        s.raw & OPEN ? "true":"false", s.raw & CLOSED ? "true":"false",
        s.led_until ? "true":"false", s.fault ? s.fault : "");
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
        portENTER_CRITICAL(&mux);
        sample(&demo, n20_read(), esp_timer_get_time()/1000);
        int motor = demo.motor;
        bool light = demo.led_until != 0;
        portEXIT_CRITICAL(&mux);
        n20_drive(motor);
        if (light != led) {
            ESP_ERROR_CHECK(gpio_set_level(BK_WARNING_LED, light));
            led = light;
        }
    }
}

void demo_start(void)
{
    n20_init();
    ESP_ERROR_CHECK(gpio_set_level(BK_WARNING_LED, 0));
    gpio_config_t led = {
        .pin_bit_mask = 1ULL << BK_WARNING_LED,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&led));
    puts("N20 BLE BENCH ONLY. Wheel isolated, latch disengaged. Confirm starting side before enabling.");
    ESP_ERROR_CHECK(xTaskCreate(control_demo, "demo_motor", 4096, NULL, 10, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
#endif
#endif
