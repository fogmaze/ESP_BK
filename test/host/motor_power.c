#include <assert.h>
#include "../../components/board/include/board_pins.h"
#include "../../components/lock_control/motor_power.h"
#include "../../components/lock_control/bench.h"
#include "../../components/lock_control/demo.c"

_Static_assert(BK_MOTOR_POWER == 16, "Motor supply enable belongs on D16");

static motor_output_t out;
static int direction, angle, writes, switches;
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
static bool on;
#endif

static void power(bool level)
{
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(!direction && !angle);
    assert(on != (level == BK_MOTOR_POWER_ACTIVE_LEVEL));
    on = !on;
    ++switches;
#else
    (void)level;
    assert(0 && "D16 must stay untouched without a polarity");
#endif
}

static void motor(int value)
{
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(on);
#endif
    assert(!angle);
    direction = value;
    ++writes;
}

static void servo(int value)
{
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(on);
#endif
    assert(!direction);
    angle = value;
    ++writes;
}

static void apply(int dir, int degrees)
{
    apply_motor_outputs(&out, dir, degrees, power, motor, servo);
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(on == !!(direction || angle));
#else
    assert(!switches);
#endif
}

static void update(const bench_t *b)
{
    apply(b->direction, b->op == SERVO ? b->angle : 0);
}

static void check_demo_stop(void)
{
    for (int scenario = 0; scenario < 5; ++scenario) {
        demo_t d = {.raw = UNKNOWN, .side = UNKNOWN};
        sample(&d, CLEAR, 0);
        assert(!remote(&d, "demo_enable", "open", 25));
        apply(d.motor, 0);
        assert(!direction && !angle);
        assert(!remote(&d, "demo_forward", "", 30));
        apply(d.motor, 0);
        assert(direction == 1);
        switch (scenario) {
        case 0: assert(!remote(&d, "demo_stop", "", 31)); break;
        case 1: disable(&d, NULL); break; // BLE disconnect
        case 2: sample(&d, CLEAR, 1225); break; // heartbeat timeout
        case 3: sample(&d, INVALID, 31); break;
        case 4: sample(&d, CLOSED, 31); assert(d.verifying); break;
        }
        apply(d.motor, 0);
        assert(!direction && !angle);
    }
}

int main(void)
{
    bench_t b = BENCH_INIT;
    bench_tick(&b, CLEAR, 0);
    bench_tick(&b, CLEAR, 20);
    bench_command(&b, "arm timed open", 21);
    update(&b);
    assert(!writes && !switches);
    bench_command(&b, "motor forward", 22);
    update(&b);
    update(&b);
    assert(direction == 1 && writes == 1);
    bench_tick(&b, CLOSED, 30);
    update(&b);
    assert(!direction && !angle);
    bench_tick(&b, CLEAR, 31);
    bench_tick(&b, CLEAR, 51);
    bench_command(&b, "arm detached", 52);
    bench_command(&b, "servo 90", 53);
    update(&b);
    assert(angle == 90);
    int before = writes;
    apply(0, 91);
    assert(angle == 91 && writes == before + 1);
    bench_tick(&b, CLEAR, 53 + PWM_MS);
    update(&b);
    assert(!angle);
    apply(-1, 0);
    assert(direction == -1);
    apply(0, 0);
    apply(0, 0);
    apply(1, 90);
    assert(!direction && !angle);
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    assert(switches == 6);
#endif
    check_demo_stop();
    return 0;
}
