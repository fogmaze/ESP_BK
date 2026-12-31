#include <assert.h>
#include "../../components/board/include/board_pins.h"
#include "../../components/lock_control/motor_power.h"

_Static_assert(BK_MOTOR_POWER == 16, "Motor supply enable belongs on D16");

static int previous, angle, writes;
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
static int switches;
#endif
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
static bool on;
#endif

static void power(bool level)
{
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(!angle);
    assert(on != (level == BK_MOTOR_POWER_ACTIVE_LEVEL));
    on = !on;
    ++switches;
#else
    (void)level;
    assert(0 && "D16 must stay untouched without a polarity");
#endif
}

static void servo(int value)
{
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(on);
#endif
    angle = value;
    ++writes;
}

int main(void)
{
    apply_servo_output(&previous, 0, power, servo);
    assert(!writes);
    apply_servo_output(&previous, 90, power, servo);
    apply_servo_output(&previous, 90, power, servo);
    assert(angle == 90 && writes == 1);
    apply_servo_output(&previous, 91, power, servo);
    apply_servo_output(&previous, 0, power, servo);
    assert(!angle && writes == 3);
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(!on && switches == 2);
#endif
}
