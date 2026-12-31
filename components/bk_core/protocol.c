#include "internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const struct { const char *name; bk_command_t code; } commands[] = {
    {"ping", CMD_PING}, {"get_info", CMD_INFO}, {"subscribe", CMD_SUBSCRIBE},
    {"get_state", CMD_STATE}, {"get_battery", CMD_BATTERY}, {"unlock", CMD_UNLOCK},
    {"get_logs", CMD_OWNER_ONLY}, {"get_config", CMD_OWNER_ONLY},
    {"set_config", CMD_OWNER_ONLY}, {"sync_time", CMD_OWNER_ONLY},
    {"play_sound", CMD_OWNER_ONLY}, {"tilt_calibration_start", CMD_OWNER_ONLY},
    {"tilt_calibration_stop", CMD_OWNER_ONLY}
};

void bk_session_reset(bk_session_t *s)
{
    *s = (bk_session_t){.rev = 1};
}

void bk_send(bk_emit_fn emit, const char *format, ...)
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

void bk_error(bk_emit_fn emit, uint32_t id, const char *reason)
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

typedef struct { uint32_t id; char cmd[40]; char topic[24]; } request_t;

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

static void dispatch(bk_session_t *s, uint64_t now, bk_emit_fn emit)
{
    request_t r = {0};
    if (memchr(s->line, 0, s->used) || !parse(s->line, &r)) {
        bk_error(emit, 0, "invalid_request");
        return;
    }
    // Frequent status polling would otherwise evict motion IDs from the short replay cache.
    if (s->demo && strcmp(r.cmd, "demo_stop") && r.id <= s->demo_last_id) {
        bk_error(emit, r.id, "duplicate_id");
        return;
    }
    if (s->demo && r.id > s->demo_last_id) s->demo_last_id = r.id;
    const unsigned count = sizeof(s->recent_ids) / sizeof(s->recent_ids[0]);
    for (unsigned i = 0; i < count; i++) {
        if ((s->recent_ids[i] == r.id || s->unlock_id == r.id) &&
            !(s->demo && !strcmp(r.cmd, "demo_stop"))) {
            bk_error(emit, r.id, "duplicate_id");
            return;
        }
    }
    s->recent_ids[s->cursor++ % count] = r.id;
    if (s->demo && strcmp(r.cmd, "ping")) {
#ifdef BK_SERVO_DEMO
#ifdef BK_FEATURE_DEBUG
#define DEMO_VERSION "feature-debug-1"
        bool config_cmd = !strcmp(r.cmd, "set_touch") || !strcmp(r.cmd, "set_latch");
#else
#define DEMO_VERSION "servo-demo-3"
#endif
        const char *topic_cmd = "demo_servo";
#else
#define DEMO_VERSION "n20-demo-5"
        const char *topic_cmd = "demo_enable";
#endif
        if (*r.topic && strcmp(r.cmd, topic_cmd)
#ifdef BK_FEATURE_DEBUG
            && !config_cmd
#endif
        ) {
            bk_error(emit, r.id, "invalid_topic");
        } else if (!strcmp(r.cmd, "get_info")) {
            bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"firmware_version\":\"" DEMO_VERSION "\","
                    "\"ble\":{\"security_mode\":\"bench\",\"connected\":true,\"encrypted\":%s,"
                    "\"authenticated\":false,\"bonded\":false}}}", r.id, s->encrypted ? "true" : "false");
        }
#ifdef BK_SERVO_DEMO
        else if (
#ifdef BK_FEATURE_DEBUG
            config_cmd ||
#endif
            !strcmp(r.cmd, "demo_servo") || !strcmp(r.cmd, "demo_state") || !strcmp(r.cmd, "demo_stop")) {
#else
        else if (!strcmp(r.cmd, "demo_enable") || !strcmp(r.cmd, "demo_state") || !strcmp(r.cmd, "demo_forward") ||
                   !strcmp(r.cmd, "demo_reverse") || !strcmp(r.cmd, "demo_stop") ||
                   !strcmp(r.cmd, "demo_tone") || !strcmp(r.cmd, "demo_sound") ||
                   !strcmp(r.cmd, "demo_led_on") || !strcmp(r.cmd, "demo_led_off")) {
#endif
            char data[512];
            const char *error = s->demo(r.cmd, r.topic, data, sizeof(data));
            if (error) bk_error(emit, r.id, error);
            else bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":%s}", r.id, data);
        } else {
            bk_error(emit, r.id, "unknown_command");
        }
        return;
    }
    bk_command_t cmd = CMD_UNKNOWN;
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        if (!strcmp(r.cmd, commands[i].name)) cmd = commands[i].code;
    }
    const char *denial = bk_denied(cmd);
    if (denial) {
        bk_error(emit, r.id, denial);
    } else if (cmd == CMD_SUBSCRIBE ? strcmp(r.topic, "state") != 0 : *r.topic != 0) {
        bk_error(emit, r.id, "invalid_topic");
    } else if (cmd == CMD_PING) {
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"pong\":true}}", r.id);
    } else if (cmd == CMD_INFO) {
        bool dev = bk_development_mode();
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"firmware_version\":\"0.1.0%s\","
                "\"ble\":{\"security_mode\":\"%s\",\"pairing_required\":%s,\"connected\":true,"
                "\"encrypted\":%s,\"bonded\":false,\"authenticated\":false,\"max_connections\":1}}}",
                r.id, dev ? "-dev" : "", dev ? "development" : "owner",
                dev ? "false" : "true", s->encrypted ? "true" : "false");
    } else if (bk_development_mode()) {
        bk_mock_command(s, cmd, r.id, now, emit);
    }
}

void bk_receive(bk_session_t *s, const uint8_t *bytes, size_t length,
                uint64_t now_ms, bk_emit_fn emit)
{
    for (size_t i = 0; i < length; i++) {
        if (bytes[i] == '\n') {
            s->line[s->used] = 0;
            if (s->discard) bk_error(emit, 0, "line_too_long");
            else if (s->used) dispatch(s, now_ms, emit);
            s->used = 0;
            s->discard = false;
        } else if (s->used < BK_RX_MAX) {
            s->line[s->used++] = (char)bytes[i];
        } else {
            s->discard = true;
        }
    }
}
