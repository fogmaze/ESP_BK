#pragma once
#include <stdbool.h>

// The switch may be active high or active low. Without a verified selection
// leave GPIO16 untouched and keep using the externally powered test bench.
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
_Static_assert(BK_MOTOR_POWER_ACTIVE_LEVEL == 0 || BK_MOTOR_POWER_ACTIVE_LEVEL == 1,
               "BK_MOTOR_POWER_ACTIVE_LEVEL must be 0 or 1");
#endif

static inline void apply_servo_output(int *previous, int angle, void (*power)(bool), void (*servo)(int))
{
    if (*previous == angle) return;
    if (!angle) servo(0);
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    if (!*previous && angle) power(BK_MOTOR_POWER_ACTIVE_LEVEL);
    if (!angle) power(!BK_MOTOR_POWER_ACTIVE_LEVEL);
#else
    (void)power;
#endif
    if (angle) servo(angle);
    *previous = angle;
}
