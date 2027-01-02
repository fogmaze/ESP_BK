#include "bk_protocol.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void bk_session_reset(bk_session_t *s)
{
    *s = (bk_session_t){0};
}

static void bk_send(bk_emit_fn emit, const char *format, ...)
{
    char msg[BK_TX_MAX];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(msg, sizeof(msg), format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= sizeof(msg)) {
        static const char error[] = "{\"id\":null,\"ok\":false,\"error\":\"response_too_long\"}\n";
        emit(error, sizeof(error) - 1);
        return;
    }
    msg[n] = '\n';
    emit(msg, n + 1);
}

static void bk_error(bk_emit_fn emit, uint32_t id, const char *reason)
{
    if (id) bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":false,\"error\":\"%s\"}", id, reason);
    else bk_send(emit, "{\"id\":null,\"ok\":false,\"error\":\"%s\"}", reason);
}

// The current request grammar has only literal ASCII identifiers and a positive
// integer. Reject duplicate fields, escapes, nested values and trailing data.
static const char *skip_space(const char *p)
{
    return p + strspn(p, " \t\r");
}

static bool identifier(const char **cursor, char *out, size_t cap)
{
    const char *p = *cursor;
    if (*p != '"') return false;
    p++;
    size_t n = strspn(p, "abcdefghijklmnopqrstuvwxyz_0123456789");
    if (!n || n >= cap || p[n] != '"') return false;
    memcpy(out, p, n);
    out[n] = 0;
    *cursor = p + n + 1;
    return true;
}

typedef struct { uint32_t id; char cmd[40]; char topic[385]; } request_t;

static bool parse(const char *p, request_t *r)
{
    p = skip_space(p);
    if (*p++ != '{') return false;
    for (;;) {
        char key[12];
        p = skip_space(p);
        if (!identifier(&p, key, sizeof(key))) return false;
        p = skip_space(p);
        if (*p++ != ':') return false;
        p = skip_space(p);
        if (!strcmp(key, "id")) {
            if (r->id || *p < '1' || *p > '9') return false;
            do {
                unsigned digit = *p++ - '0';
                if (r->id > (UINT32_MAX - digit) / 10) return false;
                r->id = r->id * 10 + digit;
            } while (*p >= '0' && *p <= '9');
        } else if (!strcmp(key, "cmd")) {
            if (*r->cmd || !identifier(&p, r->cmd, sizeof(r->cmd))) return false;
        } else if (!strcmp(key, "topic")) {
            if (*r->topic || !identifier(&p, r->topic, sizeof(r->topic))) return false;
        } else return false;
        p = skip_space(p);
        if (*p == '}') return !*skip_space(p + 1) && r->id && *r->cmd;
        if (*p++ != ',') return false;
    }
}

static void dispatch(bk_session_t *s, bk_emit_fn emit)
{
    request_t r = {0};
    if (memchr(s->line, 0, s->used) || !parse(s->line, &r)) {
        bk_error(emit, 0, "invalid_request");
        return;
    }
    if (strcmp(r.cmd, "demo_stop") && r.id <= s->demo_last_id) {
        bk_error(emit, r.id, "duplicate_id");
        return;
    }
    if (r.id > s->demo_last_id) s->demo_last_id = r.id;
    bool parameter = !strcmp(r.cmd,"audio_begin") || !strcmp(r.cmd,"audio_chunk") ||
        !strcmp(r.cmd,"audio_list") || !strcmp(r.cmd,"audio_delete") ||
        !strcmp(r.cmd,"audio_select") || !strcmp(r.cmd,"audio_preview") ||
        !strcmp(r.cmd,"log_list") || !strcmp(r.cmd,"log_enable") ||
        !strcmp(r.cmd,"set_volume") || !strcmp(r.cmd,"set_tilt_volume") ||
        !strcmp(r.cmd,"set_power_mode") || !strcmp(r.cmd,"set_battery") ||
        !strcmp(r.cmd,"set_battery_threshold") ||
        !strcmp(r.cmd,"set_keyless") ||
        !strcmp(r.cmd,"set_auto_lock") ||
        !strcmp(r.cmd,"set_startup_behavior") ||
        !strcmp(r.cmd,"set_touch") || !strcmp(r.cmd,"set_latch") ||
        !strcmp(r.cmd,"set_travel_timeout") ||
        !strcmp(r.cmd,"demo_servo");
    if (*r.topic && !parameter) {
        bk_error(emit, r.id, "invalid_topic");
    } else if (!strcmp(r.cmd,"ping")) {
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"pong\":true}}", r.id);
    } else if (!strcmp(r.cmd,"get_info")) {
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"firmware_version\":\"feature-debug-1\","
                "\"close_enabled\":true,\"ble\":{\"security_mode\":\"owner\",\"connected\":true,\"encrypted\":%s,"
                "\"authenticated\":false,\"bonded\":%s}}}", r.id, s->encrypted ? "true" : "false",
                s->bonded ? "true" : "false");
    } else if (parameter || !strcmp(r.cmd,"log_clear") || !strcmp(r.cmd,"bench_close") ||
               !strcmp(r.cmd,"bench_unlock") || !strcmp(r.cmd,"demo_state") ||
               !strcmp(r.cmd,"demo_stop") || !strcmp(r.cmd,"restart")) {
        char data[512];
        const char *err = s->demo(r.cmd, r.topic, data, sizeof(data));
        if (err) bk_error(emit, r.id, err);
        else bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":%s}", r.id, data);
    } else {
        bk_error(emit, r.id, "unknown_command");
    }
}

void bk_receive(bk_session_t *s, const uint8_t *bytes, size_t length,
                bk_emit_fn emit)
{
    for (size_t i = 0; i < length; i++) {
        if (bytes[i] == '\n') {
            s->line[s->used] = 0;
            if (s->discard) bk_error(emit, 0, "line_too_long");
            else if (s->used) dispatch(s, emit);
            s->used = 0;
            s->discard = false;
        } else if (s->used < BK_RX_MAX) {
            s->line[s->used++] = (char)bytes[i];
        } else {
            s->discard = true;
        }
    }
}
