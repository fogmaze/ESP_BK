#include <assert.h>
#include "../../components/lock_control/features.h"

int main(void)
{
    feature_config_t c;
    assert(!parse_config(false, "1_44_90", &c));
    assert(!parse_config(false, "1_90_256", &c));
    assert(parse_config(false, "0_45_135", &c));
    assert(!parse_config(true, "1_20_0", &c));
    assert(!parse_config(true, "1_20_10x", &c));
    assert(parse_config(true, "1_20_10", &c));
    touch_state_t s = {0};
    update_touch(&s, c, 1000, 0);
    update_touch(&s, c, 750, 20);
    update_touch(&s, c, 1000, 40);
    assert(!s.active && !s.light_until);
    for (int cycle = 1; cycle <= 2; cycle++) {
        int start = 1000 * cycle;
        for (int i = 0; i < 3; i++) update_touch(&s, c, 700, start + 20*i);
        assert(s.active && s.light_until == (cycle == 1 ? 0 : 11100));
        update_touch(&s, c, 850, start + 50);
        assert(s.active);
        for (int i = 0; i < 3; i++) update_touch(&s, c, 1000, start + 60 + 20*i);
        assert(!s.active && s.light_until == start + 10100);
    }
    update_touch(&s, c, 0, 3000);
    assert(!s.active && !s.light_until && !s.baseline);
    c.enabled = 0;
    update_touch(&s, c, 800, 4000);
    assert(s.raw == 800 && !s.baseline && !s.light_until);
}
