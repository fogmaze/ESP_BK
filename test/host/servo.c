#include <assert.h>
#include "../../components/lock_control/demo.c"
#include "bk_protocol.h"

static demo_t d;
static char reply[BK_TX_MAX];

static const char *handle(const char *cmd, const char *topic, char *out, size_t cap)
{
    snprintf(out, cap, "{}");
    return remote(&d, cmd, topic, 25);
}

static void output(const char *line, size_t len)
{
    assert(len < sizeof reply);
    memcpy(reply, line, len);
    reply[len] = 0;
}

static void send(bk_session_t *s, const char *line, const char *expected)
{
    reply[0] = 0;
    bk_receive(s, (const uint8_t*)line, strlen(line), 25, output);
    assert(strstr(reply, expected));
}

int main(void)
{
    bk_session_t s;
    bk_session_reset(&s);
    s.demo = handle;
    sample(&d, CLEAR, 0);
    assert(remote(&d, "demo_servo", "90", 19));
    const char *invalid[] = {"", "44", "136", "090", "9x", "90_", "999999999999"};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++)
        assert(!strcmp(remote(&d, "demo_servo", invalid[i], 25), "invalid_angle"));
    assert(!d.pwm);
#ifdef BK_FEATURE_DEBUG
    send(&s, "{\"cmd\":\"get_info\",\"id\":1}\n", "feature-debug-1");
#else
    send(&s, "{\"cmd\":\"get_info\",\"id\":1}\n", "servo-demo-3");
#endif
    send(&s, "{\"cmd\":\"demo_forward\",\"id\":2}\n", "unknown_command");
    send(&s, "{\"cmd\":\"demo_servo\",\"topic\":\"45\",\"id\":3}\n", "\"ok\":true");
    assert(d.angle == 45 && !d.motor && !d.enabled);
    send(&s, "{\"cmd\":\"demo_servo\",\"topic\":\"90\",\"id\":3}\n", "duplicate_id");
    sample(&d, CLEAR, 625);
    assert(d.pwm && d.angle == 45);
    assert(!remote(&d, "demo_servo", "135", 626));
    assert(d.pwm && d.angle == 135);
    assert(!remote(&d, "demo_stop", "", 627) && !d.pwm);
    assert(!remote(&d, "demo_servo", "91", 628));
    disable(&d, NULL);
    assert(!d.pwm);
    assert(!remote(&d, "demo_servo", "90", 629));
    for (int t = 1000; t <= 360000; t += 1000) {
        assert(!remote(&d, "demo_state", "", t));
        sample(&d, CLEAR, t);
        assert(d.pwm && d.angle == 90);
    }
    sample(&d, CLEAR, 361200);
    assert(!d.pwm && !strcmp(d.fault, "session_expired"));
    d = (demo_t){0};
    assert(!remote(&d, "demo_servo", "90", 629));
    sample(&d, INVALID, 630);
    assert(!d.pwm && d.fault);
    sample(&d, CLEAR, 631);
    assert(remote(&d, "demo_servo", "90", 660));
}
