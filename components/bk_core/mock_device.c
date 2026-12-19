#include "internal.h"

#define BATTERY "{\"voltage_mv\":7840,\"percent\":76,\"state\":\"normal\"}"
#define SIM "\"simulated\":true"

typedef struct {
    const char *lock;
    const char *delta;
    unsigned duration_ms;
} stage_t;

// The snapshot and the patch for each step share the same revision.
static const stage_t stages[] = {
    { "\"state\":\"locked\",\"position\":\"closed\",\"limit_open\":false,"
      "\"limit_closed\":true,\"motor_running\":false,\"servo_powered\":false",
      NULL, 0 },
    { "\"state\":\"disengaging\",\"position\":\"closed\",\"limit_open\":false,"
      "\"limit_closed\":true,\"motor_running\":false,\"servo_powered\":true",
      "\"lock\":{\"state\":\"disengaging\",\"servo_powered\":true},"
      "\"power\":{\"mode\":\"active\"}", 650 },
    { "\"state\":\"unlocking\",\"position\":\"closed\",\"limit_open\":false,"
      "\"limit_closed\":true,\"motor_running\":true,\"servo_powered\":false",
      "\"lock\":{\"state\":\"unlocking\",\"motor_running\":true,\"servo_powered\":false}", 450 },
    { "\"state\":\"unlocking\",\"position\":\"between\",\"limit_open\":false,"
      "\"limit_closed\":false,\"motor_running\":true,\"servo_powered\":false",
      "\"lock\":{\"position\":\"between\",\"limit_closed\":false}", 900 },
    { "\"state\":\"unlocked\",\"position\":\"open\",\"limit_open\":true,"
      "\"limit_closed\":false,\"motor_running\":false,\"servo_powered\":false",
      "\"lock\":{\"state\":\"unlocked\",\"position\":\"open\","
      "\"limit_open\":true,\"motor_running\":false}", 0 }
};

static void advance(bk_session_t *s, uint64_t now, bk_emit_fn emit)
{
    const stage_t *step = &stages[++s->phase];
    s->rev++;
    if (s->subscribed) {
        bk_send(emit, "{\"type\":\"state\"," SIM ",\"rev\":%" PRIu32 ",\"data\":{%s}}",
                s->rev, step->delta);
    }
    if (step->duration_ms) {
        s->next_ms = now + step->duration_ms;
    } else {
        s->next_ms = 0;
        bk_send(emit, "{\"type\":\"event\",\"event\":\"unlock_completed\","
                "\"request_id\":%" PRIu32 ",\"source\":\"ble\"," SIM "}", s->unlock_id);
    }
}

void bk_tick(bk_session_t *s, uint64_t now, bk_emit_fn emit)
{
    if (s->next_ms && now >= s->next_ms) advance(s, now, emit);
}

void bk_mock_command(bk_session_t *s, bk_command_t cmd, uint32_t id,
                     uint64_t now_ms, bk_emit_fn emit)
{
    switch (cmd) {
    case CMD_SUBSCRIBE:
        s->subscribed = true;
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true}", id);
        break;
    case CMD_STATE:
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true," SIM ",\"rev\":%" PRIu32 ","
            "\"data\":{\"lock\":{%s},"
            "\"keyless\":{\"state\":\"disabled\",\"connected\":true,\"authenticated\":false},"
            "\"battery\":" BATTERY ",\"power\":{\"mode\":\"%s\"},"
            "\"tilt\":{\"active\":false,\"calibrating\":false},\"alarm\":{\"active\":false},"
            "\"audio\":{\"playing\":false,\"amplifier\":false},\"touch\":{\"active\":false},"
            "\"button\":{\"pressed\":false},\"errors\":[],\"uptime_ms\":%" PRIu64 "}}",
            id, s->rev, stages[s->phase].lock, s->phase ? "active" : "locked", now_ms);
        break;
    case CMD_BATTERY:
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true," SIM ",\"data\":" BATTERY "}", id);
        break;
    case CMD_UNLOCK:
        if (s->phase) {
            bk_error(emit, id, s->next_ms ? "busy" : "already_unlocked");
            return;
        }
        s->unlock_id = id;
        bk_send(emit, "{\"id\":%" PRIu32 ",\"ok\":true,\"status\":\"accepted\"," SIM "}", id);
        advance(s, now_ms, emit);
        break;
    default:
        bk_error(emit, id, "mode_restricted");
    }
}
