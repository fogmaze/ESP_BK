#pragma once
#include <stdbool.h>

// The switch may be active high or active low. Without a verified selection
// leave GPIO16 untouched and keep using the externally powered test bench.
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
_Static_assert(BK_MOTOR_POWER_ACTIVE_LEVEL == 0 || BK_MOTOR_POWER_ACTIVE_LEVEL == 1,
               "BK_MOTOR_POWER_ACTIVE_LEVEL must be 0 or 1");
#endif

typedef struct {
    int direction;
    int angle;
} motor_output_t;

// Only the lock_control task owns the outputs. Never remove power before
// clearing the direction pins and stopping PWM.
static inline void apply_motor_outputs(motor_output_t *out, int direction, int angle,
                                       void (*power)(bool), void (*motor)(int), void (*servo)(int))
{
    if (direction && angle) direction = angle = 0;
    if (direction == out->direction && angle == out->angle) return;
    if (out->direction) motor(0);
    if (out->angle && !angle) servo(0);
    bool was_on = out->direction || out->angle;
    bool needed = direction || angle;
    if (needed != was_on) {
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
        power(needed ? BK_MOTOR_POWER_ACTIVE_LEVEL : !BK_MOTOR_POWER_ACTIVE_LEVEL);
#else
        (void)power;
#endif
    }
    if (direction) motor(direction);
    if (angle) servo(angle);
    out->direction = direction;
    out->angle = angle;
}
