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
    update_touch(&s, c, 790, 20);
    assert(s.active);
    update_touch(&s, c, 850, 40);
    assert(!s.active && s.light_until == 10040);
    double baseline = s.baseline;
    update_touch(&s, c, 900, 60);
    assert(s.baseline < baseline && s.baseline > 900);
    update_touch(&s, c, 0, 3000);
    assert(!s.active && !s.light_until && !s.baseline);
    c.enabled = 0;
    update_touch(&s, c, 800, 4000);
    assert(s.raw == 800 && !s.baseline && !s.light_until);
}
