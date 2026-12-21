#include "bench.h"
#include <string.h>

static const char *halt(bench_t *b, const char *fault)
{
    b->direction = 0;
    b->op = IDLE;
    b->permit = NONE;
    b->referenced = false;
    if (fault && !b->fault) b->fault = fault;
    return b->fault ? "FAULT" : "stopped";
}

const char *bench_tick(bench_t *b, enum position raw, int64_t now)
{
    // Count the low interval before the rising edge resets changed.
    if (b->op == VERIFY && b->raw == b->target && now - b->changed >= MIN_PRESS_MS)
        b->pressed = true;
    if (raw != b->raw) {
        b->raw = raw;
        b->changed = now;
        b->position = UNKNOWN;
        b->permit = NONE;
        b->referenced = false;
    }
    if (now - b->changed >= DEBOUNCE_MS) b->position = raw;
    if (b->fault) return NULL;
    if (raw == INVALID) return halt(b, "both_limits");
    if (now >= b->expires) b->permit = NONE;

    switch (b->op) {
    case TIMED:
        if (raw != CLEAR || now >= b->deadline) {
            if (raw != CLEAR && raw != b->target) return halt(b, "wrong_endpoint");
            halt(b, NULL);
            return raw == CLEAR ? "timed_stop" : "contact_stop";
        }
        break;
    case REFERENCE:
    case TRAVEL:
        if (now >= b->deadline)
            return halt(b, b->op == TRAVEL ? "travel_timeout" : "reference_timeout");
        if (raw == CLEAR) break;
        // Cut drive on first contact. Verify the pulse with the motor off.
        b->direction = 0;
        b->manual = b->op == REFERENCE;
        if (!b->manual && raw != b->target) return halt(b, "wrong_endpoint");
        b->target = raw;
        b->pressed = false;
        b->op = VERIFY;
        b->deadline = now + REBOUND_MS;
        return "contact";
    case VERIFY:
        if (raw != CLEAR && raw != b->target) return halt(b, "wrong_endpoint");
        if (now >= b->deadline) return halt(b, "rebound_timeout");
        if (b->position == CLEAR) {
            if (!b->pressed) return halt(b, "short_pulse");
            halt(b, NULL);
            b->last_endpoint = b->target;
            b->referenced = true;
            return b->manual ? "reference_verified" : "endpoint_verified";
        }
        break;
    case JOG:
    case SERVO:
        if (raw != CLEAR) return halt(b, "contact_changed");
        if (now >= b->deadline) return halt(b, NULL);
        break;
    case IDLE: break;
    }
    return NULL;
}

static int number(const char *s)
{
    if (!*s || strlen(s) > 3) return -1;
    int n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return -1;
        n = n * 10 + *s - '0';
    }
    return n;
}

const char *bench_command(bench_t *b, const char *line, int64_t now)
{
    if (!strcmp(line, "stop") || !strcmp(line, "servo off")) return halt(b, NULL);
    if (!strcmp(line, "status")) return "status";
    if (!strcmp(line, "limit")) {
        b->watch = !b->watch;
        return b->watch ? "watch_on" : "watch_off";
    }
    if (b->op != IDLE) return "busy";
    if (b->position != CLEAR) return "check_limits";
    if (!strcmp(line, "reset")) {
        b->fault = NULL;
        return halt(b, NULL);
    }
    if (b->fault) return "FAULT";

    enum permit permit = now < b->expires ? b->permit : NONE;
    b->permit = NONE;
    if (!strcmp(line, "reference")) {
        b->referenced = false;
        b->op = REFERENCE;
        b->deadline = now + 15000;
        return "waiting_for_contact";
    }
    if (!strcmp(line, "arm unloaded")) b->permit = UNLOADED;
    if (!strcmp(line, "arm detached")) b->permit = DETACHED;
    if (!strcmp(line, "arm timed open")) b->permit = TIMED_OPEN;
    if (!strcmp(line, "arm timed closed")) b->permit = TIMED_CLOSED;
    if (!strcmp(line, "arm clear open")) b->permit = FROM_OPEN;
    if (!strcmp(line, "arm clear closed")) b->permit = FROM_CLOSED;
    if (b->permit) {
        bool open = b->permit == FROM_OPEN || b->permit == TIMED_OPEN;
        bool closed = b->permit == FROM_CLOSED || b->permit == TIMED_CLOSED;
        if ((b->permit == FROM_OPEN || b->permit == FROM_CLOSED) && !b->referenced) {
            b->permit = NONE;
            return "need_reference";
        }
        if (b->referenced && (open || closed) && b->last_endpoint != (open ? OPEN : CLOSED)) {
            b->permit = NONE;
            return "origin_mismatch";
        }
        b->expires = now + 15000;
        return "armed_once";
    }

    bool travel = !strcmp(line, "travel");
    if (travel || !strcmp(line, "motor forward") || !strcmp(line, "motor reverse")) {
        if (travel && !b->referenced) return "need_reference";
        bool forward = travel ? permit == FROM_OPEN : !strcmp(line, "motor forward");
        if (travel && permit != FROM_OPEN && permit != FROM_CLOSED) return "need_arm_clear";
        if (!travel && permit != (forward ? TIMED_OPEN : TIMED_CLOSED)) return "need_arm_timed";
        b->referenced = false;
        b->direction = forward ? 1 : -1;
        b->target = forward ? CLOSED : OPEN;
        b->op = travel ? TRAVEL : TIMED;
        b->deadline = now + TRAVEL_MS;
        return travel ? "travel" : "timed";
    }

    if (!strncmp(line, "servo ", 6)) {
        if (permit != DETACHED) return "need_arm_detached";
        int angle = number(line + 6);
        if (!strcmp(line+6, "+5") && b->angle) angle = b->angle + 5;
        if (!strcmp(line+6, "-5") && b->angle) angle = b->angle - 5;
        if (angle < 45 || angle > 135) return "angle_45_to_135";
        b->angle = angle;
        b->referenced = false;
        b->op = SERVO;
        b->deadline = now + PWM_MS;
        return "pwm";
    }
    if (!strncmp(line,"motor forward ",14) || !strncmp(line,"motor reverse ",14)) {
        if (permit != UNLOADED) return "need_arm_unloaded";
        int ms = number(line + 14);
        if (ms < 10 || ms > 100) return "jog_10_to_100_ms";
        b->direction = line[6] == 'f' ? 1 : -1;
        b->referenced = false;
        b->op = JOG;
        b->deadline = now + ms;
        return "jog";
    }
    return "invalid_command";
}
