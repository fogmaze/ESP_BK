#include "bench.h"
#include <assert.h>
#include <string.h>

static bench_t ready(void)
{
    bench_t b = BENCH_INIT;
    assert(!bench_tick(&b, CLEAR, 0));
    assert(!strcmp(bench_command(&b, "arm unloaded", 1), "check_limits"));
    bench_tick(&b, CLEAR, 20);
    assert(!b.direction && b.position == CLEAR && !b.referenced);
    return b;
}

static bench_t start(enum position origin)
{
    bench_t b = ready();
    assert(!strcmp(bench_command(&b, "arm clear open", 21), "need_reference"));
    assert(!strcmp(bench_command(&b, "travel", 22), "need_reference"));
    bench_command(&b, "reference", 30);
    assert(b.op == REFERENCE && !b.direction);
    bench_tick(&b, origin, 40);
    bench_tick(&b, CLEAR, 43);
    assert(!b.referenced);
    assert(!strcmp(bench_tick(&b, CLEAR, 63), "reference_verified"));
    assert(b.last_endpoint == origin && b.referenced);
    const char *arm = origin == OPEN ? "arm clear open" : "arm clear closed";
    const char *wrong = origin == OPEN ? "arm clear closed" : "arm clear open";
    assert(!strcmp(bench_command(&b, wrong, 70), "origin_mismatch"));
    assert(!b.permit);
    bench_command(&b, arm, 80);
    bench_command(&b, "travel", 100);
    assert(b.direction == (origin == OPEN ? 1 : -1) && b.op == TRAVEL);
    return b;
}

static void fault(bench_t *b, enum position raw, int time, const char *reason)
{
    bench_tick(b, raw, time);
    assert(!b->direction && !b->referenced && b->op == IDLE);
    assert(b->fault && !strcmp(b->fault, reason));
    bench_command(b, "arm unloaded", time + 1);
    assert(!b->permit);
}

int main(void)
{
    bench_t b = ready();
    assert(!strcmp(bench_command(&b, "limit", 21), "watch_on"));
    assert(!strcmp(bench_command(&b, "limit", 22), "watch_off"));
    bench_command(&b, "reference", 30);
    fault(&b, CLEAR, 15030, "reference_timeout");
    b = start(OPEN);
    fault(&b, CLEAR, 3600, "travel_timeout");
    b = start(OPEN);
    fault(&b, OPEN, 200, "wrong_endpoint");
    b = start(CLOSED);
    bench_tick(&b, OPEN, 200);
    fault(&b, OPEN, 600, "rebound_timeout");
    b = start(OPEN);
    bench_tick(&b, CLOSED, 200);
    bench_tick(&b, CLEAR, 202);
    fault(&b, CLEAR, 222, "short_pulse");
    b = start(OPEN);
    fault(&b, INVALID, 200, "both_limits");
    bench_tick(&b, CLEAR, 201);
    bench_command(&b, "reset", 202);
    assert(b.fault);
    bench_tick(&b, CLEAR, 221);
    bench_command(&b, "reset", 222);
    assert(!b.fault && !b.referenced && !b.direction);

    for (int dir = -1; dir <= 1; dir += 2) {
        enum position target = dir > 0 ? CLOSED : OPEN;
        b = start(dir > 0 ? OPEN : CLOSED);
        bench_tick(&b, target, 3599);
        assert(!b.direction && b.op == VERIFY);
        bench_tick(&b, CLEAR, 3600);
        bench_tick(&b, target, 3601);
        bench_tick(&b, CLEAR, 3604);
        assert(!b.referenced);
        assert(!strcmp(bench_tick(&b, CLEAR, 3624), "endpoint_verified"));
        assert(b.referenced && b.last_endpoint == target);
        b = ready();
        const char *arm = dir > 0 ? "arm timed open" : "arm timed closed";
        const char *run = dir > 0 ? "motor forward" : "motor reverse";
        assert(!strcmp(bench_command(&b, run, 21), "need_arm_timed"));
        bench_command(&b, arm, 22);
        bench_command(&b, run, 23);
        assert(!strcmp(bench_tick(&b, target, 1174), "contact_stop"));
        assert(!b.direction && !b.referenced);
        b = ready();
        bench_command(&b, arm, 22);
        bench_command(&b, run, 23);
        fault(&b, dir > 0 ? OPEN : CLOSED, 1174, "wrong_endpoint");
        b = ready();
        bench_command(&b, arm, 30);
        bench_command(&b, run, 15030);
        assert(!b.direction);
        bench_command(&b, arm, 16000);
        bench_command(&b, run, 16010);
        assert(b.op == TIMED && b.direction == dir);
        assert(!strcmp(bench_command(&b, "arm detached", 16011), "busy"));
        for (int t = 0; t < 3500; ++t) {
            assert(!bench_tick(&b, CLEAR, 16010 + t));
            assert(b.direction == dir);
        }
        assert(!strcmp(bench_tick(&b, CLEAR, 19510), "timed_stop"));
        assert(!b.direction && b.op == IDLE);
        bench_command(&b, run, 19511);
        assert(!b.direction);
        bench_command(&b, arm, 19600);
        bench_command(&b, run, 19601);
        bench_command(&b, "stop", 19602);
        assert(!b.direction && !b.permit && b.op == IDLE);
    }
    b = ready();
    bench_command(&b, "arm timed open", 20);
    bench_command(&b, "motor reverse", 20);
    assert(!b.direction);
    bench_command(&b, "arm unloaded", 20);
    bench_command(&b, "motor forward 101", 30);
    assert(!b.direction);
    bench_command(&b, "arm unloaded", 40);
    bench_command(&b, "motor reverse 100", 50);
    assert(b.direction == -1 && b.op == JOG);
    bench_tick(&b, CLEAR, 150);
    assert(!b.direction);
    bench_command(&b, "arm detached", 160);
    bench_command(&b, "servo 180", 170);
    assert(b.op == IDLE);
    bench_command(&b, "arm detached", 180);
    bench_command(&b, "servo 90", 190);
    assert(b.op == SERVO && b.angle == 90);
    bench_tick(&b, CLEAR, 790);
    assert(b.op == IDLE);
    bench_command(&b, "arm detached", 800);
    bench_command(&b, "servo +5", 810);
    assert(b.angle == 95);
    bench_command(&b, "servo off", 820);
    assert(b.op == IDLE);
    return 0;
}
