#include "accessories.h"
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "event_log.h"
#define BK_LOG_RECORD(...) accessories_log_event(__VA_ARGS__)
#else
#define BK_LOG_RECORD(...) ((void)0)
#endif
enum { TRAVEL_TIMEOUT_MIN_MS=500, TRAVEL_TIMEOUT_MAX_MS=10000 };
static uint32_t travel_timeout_ms=2000;
enum phase { IDLE, CLOSING, CHECK_CLOSED, ENGAGE, LOCKED, RELEASE, OPENING, CHECK_OPEN, RELEASE_TO_CLOSE, STARTUP_RELEASE };
static enum phase phase;
static int64_t deadline;
static bool left_origin, reached_open;
static bool boot_pending=true, local_motion;
static bool startup_release_pending;
enum startup_behavior { STARTUP_UNLOCK = 0, STARTUP_CLOSE = 1 };
static enum startup_behavior startup_behavior = STARTUP_CLOSE;
static int64_t ignored_contact=-1;
static enum position release_origin=CLOSED;
static bool keyless_enabled;
static bool owner_present;
static bool owner_seen;
static int64_t owner_absent_since;
static enum { KEYLESS_DISABLED, KEYLESS_WAIT_LEAVE, KEYLESS_ARMED } keyless_stage;
enum { OWNER_ABSENT_CONFIRM_MS = 10000 };
enum { AUTO_LOCK_DISCONNECT_CONFIRM_MS = 30 * 60 * 1000 };
static bool auto_lock_enabled;
static bool ble_connected;
static int64_t ble_disconnected_since;

static bool parse_travel_timeout(const char *text, uint32_t *value)
{
    uint32_t parsed=0;
    if (!text || !*text) return false;
    for (; *text; text++) {
        if (*text<'0' || *text>'9') return false;
        uint32_t digit=(uint32_t)(*text-'0');
        if (parsed>(UINT32_MAX-digit)/10) return false;
        parsed=parsed*10+digit;
    }
    if (parsed<TRAVEL_TIMEOUT_MIN_MS || parsed>TRAVEL_TIMEOUT_MAX_MS) return false;
    *value=parsed;
    return true;
}

static void set_servo_angle(int angle)
{
    if (angle) demo.angle=angle;
    drive_servo(angle);
}

static void begin_unlock(enum position origin)
{
    reached_open=false;
    release_origin=origin;
    phase=RELEASE;
    deadline=0;
}
static const char *phase_names[]={"idle","closing","check_closed","engage","locked","release","opening","check_open","release_to_close","startup_release"};
static void halt_core(const char *reason)
{
    drive_core(0);
    set_servo_angle(0);
    disable(&demo,reason);
    startup_release_pending=false;
    phase=IDLE;
    reached_open=false;
    local_motion=false;
}
static void start_travel(enum phase next, int64_t now)
{
    reached_open=false;
    phase=next;
    left_origin=false;
    deadline=now+travel_timeout_ms;
}
static bool moving(void) { return startup_release_pending || (phase!=IDLE && phase!=LOCKED); }

static bool battery_reserve_low(void)
{
    int level=battery_percent();
    int mv=battery_mv();
    if (level<0 || mv<=0) return false;
#ifdef BK_UNLOCK_RESERVE_MV
    if (mv<=BK_UNLOCK_RESERVE_MV) return true;
#endif
    return level<=battery_threshold_percent();
}

#ifdef ESP_PLATFORM
static int log_error_code(const char *reason)
{
    if (!strcmp(reason, "mechanism_busy")) return 2;
    if (!strcmp(reason, "check_interlocks") || !strcmp(reason, "check_limits") ||
        !strcmp(reason, "both_limits") || !strcmp(reason, "unexpected_limit") ||
        !strcmp(reason, "limit_unstable") || !strcmp(reason, "stale_limit") ||
        !strcmp(reason, "at_closed_limit")) return 3;
    if (!strcmp(reason, "reserve_required") || !strcmp(reason, "low_battery")) return 4;
    if (!strcmp(reason, "mechanism_fault")) return 5;
    if (!strcmp(reason, "session_expired")) return 2;
    if (!strcmp(reason, "storage_error") || !strcmp(reason, "filesystem_error")) return 6;
    if (!strcmp(reason, "invalid_config") || !strcmp(reason, "invalid_topic") ||
        !strcmp(reason, "invalid_angle")) return 7;
    return 1;
}
#endif

static const char *reject_close(const char *reason)
{
    BK_LOG_RECORD(BK_LOG_ERROR, log_error_code(reason));
    return reason;
}

static const char *request_close(int64_t now, bool local)
{
    BK_LOG_RECORD(BK_LOG_LOCK_REQUEST, local ? 2 : 1);
    if (demo.fault) return reject_close("mechanism_fault");
    if (demo.pwm) return reject_close("stop_pwm_first");
    if (startup_release_pending) return reject_close("mechanism_busy");
    if (phase==LOCKED) return reject_close("already_locked");
    if (phase!=IDLE) return reject_close("mechanism_busy");
    if (now-demo.changed<DEBOUNCE_MS) return reject_close("limit_unstable");
    if (demo.raw!=CLEAR && ignored_contact==demo.changed) return reject_close("stale_limit");
    if (demo.raw==CLOSED) return reject_close("at_closed_limit");
    if (demo.raw!=OPEN && demo.raw!=CLEAR) return reject_close("check_limits");
    if (!latch_config.enabled) return reject_close("latch_disabled");
    if (battery_reserve_low()) return reject_close("reserve_required");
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
    if (startup_release_pending) {
        startup_release_pending=false;
        if (!demo.fault && demo.raw!=INVALID && demo.raw!=CLOSED) {
            local_motion=true;
            phase=STARTUP_RELEASE;
            set_servo_angle(latch_config.second);
            deadline=now+400;
            return;
        }
        local_motion=false;
    }
    if (phase==STARTUP_RELEASE) {
        if (demo.fault) { halt_core(NULL); return; }
        if (now>=deadline) {
            set_servo_angle(0);
            phase=IDLE;
            deadline=0;
            local_motion=false;
        }
        return;
    }
    if (boot_pending && now-demo.changed>=DEBOUNCE_MS) {
        boot_pending=false;
        if (!demo.fault && !demo.pwm && phase==IDLE) {
            if (startup_behavior == STARTUP_CLOSE) {
                if (latch_config.enabled && (demo.raw==CLEAR || demo.raw==OPEN)) {
                    BK_LOG_RECORD(BK_LOG_LOCK_REQUEST, 6);
                    request_close(now,true);
                }
            } else if (latch_config.enabled && (demo.raw==CLEAR || demo.raw==CLOSED)) {
                local_motion=true;
                BK_LOG_RECORD(BK_LOG_LOCK_REQUEST, 6);
                begin_unlock(demo.raw);
            }
        }
    }
    if (phase==LOCKED && (demo.raw==CLOSED || demo.raw==CLEAR) && !demo.fault && battery_reserve_low()) {
        if (!reserve_since) reserve_since=now;
        if (now-reserve_since>=10000) {
            puts("bench low battery unlock");
            local_motion=true;
            BK_LOG_RECORD(BK_LOG_LOCK_REQUEST, 5);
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
    if (phase==LOCKED && keyless_enabled) {
        if (owner_present) {
            owner_absent_since=0;
            if (keyless_stage==KEYLESS_ARMED && !demo.fault &&
                (demo.raw==CLOSED || demo.raw==CLEAR)) {
                keyless_stage=KEYLESS_WAIT_LEAVE;
                local_motion=true;
                BK_LOG_RECORD(BK_LOG_LOCK_REQUEST, 8);
                begin_unlock(demo.raw);
                return;
            }
        } else if (keyless_stage==KEYLESS_WAIT_LEAVE && owner_seen) {
            if (!owner_absent_since) owner_absent_since=now;
            if (now-owner_absent_since>=OWNER_ABSENT_CONFIRM_MS)
                keyless_stage=KEYLESS_ARMED;
        }
    }
    if (auto_lock_enabled && !ble_connected && phase==IDLE && !demo.fault && !demo.pwm &&
        ble_disconnected_since && now-ble_disconnected_since>=AUTO_LOCK_DISCONNECT_CONFIRM_MS) {
        const char *auto_lock_error=request_close(now,true);
        if (!auto_lock_error || strcmp(auto_lock_error,"already_locked")==0 ||
            strcmp(auto_lock_error,"at_closed_limit")==0)
            ble_disconnected_since=now;
    }
    if (phase==IDLE && latch_config.enabled && !demo.fault && !demo.pwm &&
        demo.position==CLOSED && (demo.raw==CLOSED || demo.raw==CLEAR) &&
        now-demo.changed>=DEBOUNCE_MS) {
        set_servo_angle(latch_config.first);
        phase=ENGAGE;
        deadline=now+400;
        local_motion=true;
        return;
    }
    if (!moving()) return;
    bool closing=phase==CLOSING;
    if (closing || phase==OPENING) {
        enum position target=closing?CLOSED:OPEN;
        if (now>=deadline && demo.raw!=target) {
            ignored_contact=demo.changed;
            demo.position=UNKNOWN;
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
    case CHECK_CLOSED: set_servo_angle(latch_config.first); phase=ENGAGE; deadline=now+400; break;
    case ENGAGE:
        set_servo_angle(0);
        phase=LOCKED;
        local_motion=false;
        keyless_stage = !keyless_enabled ? KEYLESS_DISABLED :
            (owner_seen && !owner_present && owner_absent_since &&
             now-owner_absent_since>=OWNER_ABSENT_CONFIRM_MS ? KEYLESS_ARMED : KEYLESS_WAIT_LEAVE);
        if (owner_seen && !owner_present && !owner_absent_since) owner_absent_since=now;
        break;
    case RELEASE_TO_CLOSE:
    case RELEASE:
        if (deadline==0) {
            set_servo_angle(latch_config.second);
            deadline=now+400;
        } else {
            set_servo_angle(0);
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
    if (startup_release_pending) return phase_names[STARTUP_RELEASE];
    if (phase!=IDLE || demo.fault) return phase_names[phase];
    if (ignored_contact==demo.changed || now-demo.changed<DEBOUNCE_MS) return "unknown";
    enum position position=demo.position;
    if (position==UNKNOWN) position=demo.raw;
    if (position==OPEN) return "unlocked";
    if (position==CLOSED) return "closed";
    return reached_open ? "unlocked" : "unknown";
}

static void operator_inputs(int64_t now)
{
    static bool raw, pressed, held, waiting, ready, previous_tilt;
    static int64_t changed, down, window, horn_until, tilt_since;
    bool button=!gpio_get_level(4);
    if (button!=raw) { raw=button; changed=now; }
    static enum position gesture_origin=UNKNOWN;
    if (demo.raw==CLOSED) reached_open=false;
    bool at_open=demo.raw==OPEN || (demo.raw==CLEAR && reached_open);
    bool opening_input=!at_open && phase==IDLE && (demo.raw==CLOSED || demo.raw==CLEAR);
    bool locked_input=phase==LOCKED && (demo.raw==CLOSED || demo.raw==CLEAR);
    if (demo.fault || demo.pwm || moving() || gesture_origin!=demo.raw ||
        (!at_open && !opening_input && !locked_input)) {
        gesture_origin=demo.raw;
        ready=waiting=held=false;
        horn_until=0;
        pressed=raw;
    } else {
        if (!raw && now-changed>=25) ready=true;
        if (waiting && !pressed && now>window && !(raw && changed<=window)) {
            waiting=false;
            if (!opening_input) {
                horn_until=now+150;
                BK_LOG_RECORD(BK_LOG_BUTTON, 1);
            }
        }
        if (ready && now-changed>=25 && pressed!=raw) {
            pressed=raw;
            if (pressed) down=changed;
            else if (held) held=waiting=false;
            else if (waiting) {
                waiting=false;
                BK_LOG_RECORD(BK_LOG_BUTTON, locked_input ? 5 : opening_input ? 4 : 3);
                if (!locked_input) {
                    if (opening_input && latch_config.enabled && now-demo.changed>=DEBOUNCE_MS) {
                        local_motion=true;
                        BK_LOG_RECORD(BK_LOG_LOCK_REQUEST, 4);
                        begin_unlock(demo.raw);
                    } else if (!opening_input) request_close(now,true);
                }
            } else { waiting=true; window=now+250; }
        }
        if (!held && pressed && ready && raw && now-down>=150) {
            held=true;
            waiting=false;
            BK_LOG_RECORD(BK_LOG_BUTTON, 2);
        }
    }
    #ifdef BK_TILT
    bool tilt_detected=!gpio_get_level(BK_TILT);
    #else
    bool tilt_detected=!gpio_get_level(33);
    #endif
    demo.tilt_detected=tilt_detected;
    if (tilt_detected != previous_tilt) {
        previous_tilt = tilt_detected;
        BK_LOG_RECORD(BK_LOG_TILT, tilt_detected ? 1 : 0);
    }
    bool tilt=phase==LOCKED && tilt_detected;
    if (!tilt) tilt_since=0;
    else if (!tilt_since) { tilt_since=now; puts("locked tilt"); }
    int level=battery_percent();
    sound_select(level>=0 && level<=battery_threshold_percent() ? 0 : !opening_input && (held || now<horn_until) ? 1 :
                 tilt && now-tilt_since>=50 && now-tilt_since<10000 ? 2 : 0);
}
