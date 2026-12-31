#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Each feature uses one independently committed three-byte NVS value.
typedef struct { uint8_t enabled, first, second; } feature_config_t;

static bool valid_config(bool touch, feature_config_t c)
{
    if (c.enabled > 1) return false;
    if (touch) return c.first >= 5 && c.first <= 75 && c.second >= 1 && c.second <= 60;
    return c.first >= 45 && c.first <= 135 && c.second >= 45 && c.second <= 135;
}

static bool parse_config(bool touch, const char *topic, feature_config_t *out)
{
    unsigned enabled, first, second;
    char trailing;
    if (sscanf(topic, "%1u_%3u_%3u%c", &enabled, &first, &second, &trailing) != 3 ||
        first > 255 || second > 255) return false;
    *out = (feature_config_t){enabled, first, second};
    return valid_config(touch, *out);
}

typedef struct {
    double baseline;
    bool active;
    unsigned consecutive;
    uint32_t raw;
    int64_t light_until;
} touch_state_t;

// Called at 20 ms intervals. Three matching samples confirm an edge.
static void update_touch(touch_state_t *s, feature_config_t c, uint32_t raw, int64_t now)
{
    if (!raw || !c.enabled) {
        *s = (touch_state_t){.raw = raw};
        return;
    }
    s->raw = raw;
    if (!s->baseline) s->baseline = raw;
    double drop = s->active ? c.first * 0.5 : c.first;
    bool pressed = raw < s->baseline * (1.0 - drop / 100.0);
    if (pressed == s->active) {
        s->consecutive = 0;
        if (!pressed) s->baseline += (raw - s->baseline) / 64.0;
    } else if (++s->consecutive >= 3) {
        s->consecutive = 0;
        s->active = pressed;
        if (!pressed) s->light_until = now + 1000 * c.second;
    }
}
