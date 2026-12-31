#include "accessories.h"
enum phase { IDLE, CLOSING, CHECK_CLOSED, ENGAGE, LOCKED, RELEASE, OPENING, CHECK_OPEN, RELEASE_TO_CLOSE };
static enum phase phase;
static int64_t deadline;
static bool left_origin, reached_open;
static bool boot_pending=true, local_motion;
static int64_t ignored_contact=-1;
static enum position release_origin=CLOSED;

static void begin_unlock(enum position origin)
{
    reached_open=false;
    release_origin=origin;
    phase=RELEASE;
    deadline=0;
}
static const char *phase_names[]={"idle","closing","check_closed","engage","locked","release","opening","check_open","release_to_close"};
static void halt_core(const char *reason)
{
    drive_core(0);
    drive_servo(0);
    disable(&demo,reason);
    phase=IDLE;
    reached_open=false;
    local_motion=false;
}
static void start_travel(enum phase next, int64_t now)
{
    reached_open=false;
    phase=next;
    left_origin=false;
    deadline=now+2000;
}
static bool moving(void) { return phase!=IDLE && phase!=LOCKED; }

static bool battery_reserve_low(void)
{
    int level=battery_percent();
    int mv=battery_mv();
    if (level<0 || mv<=0) return false;
#ifdef BK_UNLOCK_RESERVE_MV
    if (mv<=BK_UNLOCK_RESERVE_MV) return true;
#endif
    return level<=20;
}

static const char *request_close(int64_t now, bool local)
{
    if (demo.fault) return "mechanism_fault";
    if (demo.pwm) return "stop_pwm_first";
    if (phase==LOCKED) return "already_locked";
    if (phase!=IDLE) return "mechanism_busy";
    if (now-demo.changed<DEBOUNCE_MS) return "limit_unstable";
    if (demo.raw!=CLEAR && ignored_contact==demo.changed) return "stale_limit";
    if (demo.raw==CLOSED) return "at_closed_limit";
    if (demo.raw!=OPEN && demo.raw!=CLEAR) return "check_limits";
    if (!latch_config.enabled) return "latch_disabled";
    if (battery_reserve_low()) return "reserve_required";
    local_motion=local;
    if (!local) demo.heartbeat=now+LINK_MS;
    if (demo.raw==CLEAR) {
        phase=RELEASE_TO_CLOSE;
        deadline=0;
    } else start_travel(CLOSING,now);
    return NULL;
}

static void tick_core(int64_t now)
{
    static int64_t reserve_since;
    if (boot_pending && now-demo.changed>=DEBOUNCE_MS) {
        boot_pending=false;
        if (!demo.fault && !demo.pwm && phase==IDLE && latch_config.enabled &&
            (demo.raw==CLEAR || demo.raw==CLOSED)) {
            local_motion=true;
            begin_unlock(demo.raw);
        }
    }
    if (phase==LOCKED && (demo.raw==CLOSED || demo.raw==CLEAR) && !demo.fault && battery_reserve_low()) {
        if (!reserve_since) reserve_since=now;
        if (now-reserve_since>=10000) {
            puts("bench low battery unlock");
            local_motion=true;
            begin_unlock(demo.raw);
            reserve_since=0;
        }
    } else reserve_since=0;
    if ((phase==RELEASE_TO_CLOSE || phase==CLOSING || phase==CHECK_CLOSED || phase==ENGAGE) && battery_reserve_low()) { halt_core("low_battery"); return; }
    if (moving() && (demo.fault || (!local_motion && now>=demo.heartbeat))) {
        halt_core("session_expired");
        return;
    }
    if (phase==LOCKED && demo.raw!=CLOSED && demo.raw!=CLEAR) { halt_core("unexpected_limit"); return; }
    if (!moving()) return;
    bool closing=phase==CLOSING;
    if (closing || phase==OPENING) {
        enum position target=closing?CLOSED:OPEN;
        if (now>=deadline && demo.raw!=target) {
            ignored_contact=demo.changed;
            halt_core(NULL);
            return;
        }
        if (demo.raw==target) {
            drive_core(0);
            phase=closing?CHECK_CLOSED:CHECK_OPEN;
            deadline=now+30;
        } else if (demo.raw==CLEAR || (!left_origin && demo.raw==(closing?OPEN:CLOSED))) {
            if (demo.raw==CLEAR) left_origin=true;
            drive_core(closing?1:-1);
        } else halt_core("unexpected_limit");
        return;
    }
    enum position required = phase==CHECK_OPEN ? OPEN : phase==RELEASE ? release_origin : phase==RELEASE_TO_CLOSE ? CLEAR : CLOSED;
    if (demo.raw!=required && demo.raw!=CLEAR) { halt_core("unexpected_limit"); return; }
    if (now<deadline) return;
    switch (phase) {
    case CHECK_CLOSED: drive_servo(latch_config.first); phase=ENGAGE; deadline=now+400; break;
    case ENGAGE: drive_servo(0); phase=LOCKED; local_motion=false; break;
    case RELEASE_TO_CLOSE:
    case RELEASE:
        if (deadline==0) {
            drive_servo(latch_config.second);
            deadline=now+400;
        } else {
            drive_servo(0);
            bool to_close=phase==RELEASE_TO_CLOSE;
            start_travel(to_close ? CLOSING : OPENING,now);
            left_origin=to_close || release_origin==CLEAR;
        }
        break;
    case CHECK_OPEN: reached_open=true; phase=IDLE; local_motion=false; break;
    default: break;
    }
}

static const char *reported_phase(int64_t now)
{
    if (phase!=IDLE || demo.fault) return phase_names[phase];
    if (ignored_contact==demo.changed || now-demo.changed<DEBOUNCE_MS) return "unknown";
    if (demo.raw==OPEN) return "unlocked";
    if (demo.raw==CLOSED) return "closed";
    return reached_open ? "unlocked" : "unknown";
}

static void operator_inputs(int64_t now)
{
    static bool raw, pressed, held, waiting, ready;
    static int64_t changed, down, window, horn_until, tilt_since;
    bool button=!gpio_get_level(4);
    if (button!=raw) { raw=button; changed=now; }
    static enum position gesture_origin=UNKNOWN;
    if (demo.raw==CLOSED) reached_open=false;
    bool at_open=demo.raw==OPEN || (demo.raw==CLEAR && reached_open);
    bool opening_input=!at_open &&(phase==LOCKED || phase==IDLE) && (demo.raw==CLOSED || demo.raw==CLEAR);
    if (demo.fault || demo.pwm || moving() || gesture_origin!=demo.raw ||
        (!at_open && !opening_input)) {
        gesture_origin=demo.raw;
        ready=waiting=held=false;
        horn_until=0;
        pressed=raw;
    } else {
        if (!raw && now-changed>=25) ready=true;
        if (waiting && !pressed && now>window && !(raw && changed<=window)) {
            waiting=false; if (!opening_input) horn_until=now+150;
        }
        if (ready && now-changed>=25 && pressed!=raw) {
            pressed=raw;
            if (pressed) down=changed;
            else if (held) held=waiting=false;
            else if (waiting) {
                waiting=false;
                if (opening_input && latch_config.enabled && now-demo.changed>=DEBOUNCE_MS) {
                    local_motion=true;
                    begin_unlock(demo.raw);
                } else if (!opening_input) request_close(now,true);
            } else { waiting=true; window=now+250; }
        }
        if (pressed && ready && raw && now-down>=150) { held=true; waiting=false; }
    }
    bool tilt=phase==LOCKED && !gpio_get_level(33);
    if (!tilt) tilt_since=0;
    else if (!tilt_since) { tilt_since=now; puts("locked tilt"); }
    int level=battery_percent();
    sound_select(level>=0 && level<=20 ? 0 : !opening_input && (held || now<horn_until) ? 1 :
                 tilt && now-tilt_since>=50 && now-tilt_since<10000 ? 2 : 0);
}
