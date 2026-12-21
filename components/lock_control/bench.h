#pragma once
#include <stdint.h>
#include <stdbool.h>

// Active-low GPIO mask. CLEAR does not establish the rack position.
enum position { CLEAR, OPEN, CLOSED, INVALID, UNKNOWN };
enum operation { IDLE, JOG, SERVO, TIMED, REFERENCE, TRAVEL, VERIFY };
enum permit { NONE, UNLOADED, DETACHED, TIMED_OPEN, TIMED_CLOSED, FROM_OPEN, FROM_CLOSED };
enum { TRAVEL_MS=3500, PWM_MS=600, DEBOUNCE_MS=20, MIN_PRESS_MS=3, REBOUND_MS=400 };

typedef struct {
    enum position raw, position, target, last_endpoint;
    enum operation op;
    enum permit permit;
    int direction, angle;
    bool referenced, manual, pressed, watch;
    int64_t changed, deadline, expires;
    const char *fault;
} bench_t;

#define BENCH_INIT { .raw=UNKNOWN, .position=UNKNOWN, .last_endpoint=UNKNOWN }
const char *bench_tick(bench_t *b, enum position raw, int64_t now);
const char *bench_command(bench_t *b, const char *line, int64_t now);
