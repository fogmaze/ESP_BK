#include <assert.h>
#include <stdio.h>
#include "../../components/lock_control/demo.c"

static demo_t demo;
static struct { int enabled,first,second; } latch_config={1,88,103};
static int direction,servo,button=1,tilt=1,clip,level=-1,voltage=0,threshold=20;
void drive_servo(int value) { assert(!direction || !value); servo=value; }
void drive_core(int value) { assert(!servo || !value); direction=value; }
static int gpio_get_level(int pin) { return pin==4 ? button : tilt; }
void sound_select(int slot) { clip=slot; }
int battery_percent(void) { return level; }
int battery_mv(void) { return voltage; }
int battery_threshold_percent(void) { return threshold; }
#include "../../components/lock_control/bench.inc"

static void step(int now) { tick_core(now); operator_inputs(now); }
static void press(int value,int now) { button=value; step(now); step(now+25); }
static void gesture(int now) {
    press(0,now); press(1,now+40); press(0,now+80); press(1,now+120);
}
int main(void) {
    uint32_t parsed_timeout;
    assert(parse_travel_timeout("500",&parsed_timeout) && parsed_timeout==500);
    assert(parse_travel_timeout("10000",&parsed_timeout) && parsed_timeout==10000);
    assert(!parse_travel_timeout("499",&parsed_timeout));
    assert(!parse_travel_timeout("10001",&parsed_timeout));
    assert(!parse_travel_timeout("2s",&parsed_timeout));
    demo.raw=OPEN; demo.position=UNKNOWN; demo.heartbeat=0; level=10; voltage=6000;
    step(40); step(70); gesture(100); assert(phase==IDLE && !clip && !direction);
    threshold=5;
    assert(request_close(300,false)==NULL);
    assert(phase==CLOSING);
    halt_core(NULL);
    threshold=20;
    level=-1; voltage=0; gesture(500); assert(phase==CLOSING && !clip);
    step(650); assert(direction==1); demo.raw=CLEAR; step(700);
    demo.raw=CLOSED; step(800); assert(!direction && !servo);
    step(831); assert(servo==88); step(1231); assert(phase==LOCKED && !servo);
    tilt=0; step(1232); step(1300); assert(clip==2);
    assert(demo.tilt_detected);
    tilt=1; step(1301); clip=0;
    gesture(1310); assert(phase==LOCKED && !local_motion && !clip);
    local_motion=true; begin_unlock(demo.raw); step(1460); assert(phase==RELEASE && servo==103);
    step(1860); step(1861);
    assert(direction==-1); demo.raw=OPEN; step(1900); step(1931); assert(phase==IDLE && !direction);
    assert(request_close(2200,false)==NULL); step(2350); assert(direction==1);
    step(5000); assert(!servo && !direction && demo.fault);
    assert(demo.position==UNKNOWN);
    demo.fault=NULL; demo.heartbeat=9000; voltage=6000; level=10;
    gesture(5500); assert(phase==IDLE && !direction);
    voltage=8000; level=80; gesture(6000); step(6150); assert(direction==1);
    demo.raw=INVALID; sample(&demo,INVALID,6160); step(6160);
    assert(!direction && !servo && demo.fault);
    demo.fault=NULL; demo.raw=OPEN; demo.heartbeat=30000;
    start_travel(CLOSING,7000); step(7010); step(9000);
    assert(!demo.fault && !direction && !servo);
    assert(!strcmp(reported_phase(9000),"unknown"));
    step(9100);
    press(0,9200); step(9400); assert(clip==1);
    press(1,9450); assert(!clip);
    press(0,9600); press(1,9650); step(9950); assert(clip==1);
    step(10110); assert(!clip);
    phase=LOCKED; demo.raw=CLOSED; voltage=6500; level=10; threshold=10;
    step(10200); step(20199); assert(phase==LOCKED);
    step(20200); assert(phase==RELEASE && servo==103);
    threshold=20;
    halt_core(NULL); demo.fault=NULL; demo.raw=CLEAR;
    demo.heartbeat=40000;
    begin_unlock(CLEAR); step(21000); assert(servo==103 && direction==0);
    step(21400); step(21401); assert(!servo && direction==-1);
    demo.raw=OPEN; step(21500); assert(direction==0 && phase==CHECK_OPEN);
    sample(&demo,CLEAR,21520); step(21520);
    step(21529); assert(phase==CHECK_OPEN);
    step(21530); assert(phase==IDLE && !strcmp(reported_phase(21550),"unlocked"));
    demo.raw=CLEAR; begin_unlock(CLEAR); step(22000); step(22400);
    demo.raw=CLOSED; step(22401); assert(!direction && demo.fault);
    halt_core(NULL); demo.fault=NULL; demo.heartbeat=0;
    level=-1; voltage=0;
    startup_behavior=STARTUP_CLOSE;
    boot_pending=true; sample(&demo,CLEAR,30000); step(30020);
    assert(servo==103 && local_motion);
    step(30420); assert(phase==CLOSING && servo==0 && !direction);
    step(30421); assert(direction==1 && phase==CLOSING);
    demo.raw=CLOSED; step(30430);
    assert(!direction && phase==CHECK_CLOSED);
    step(30460); assert(servo==88 && phase==ENGAGE);
    step(30860); assert(phase==LOCKED && !servo);
    assert(!demo.fault && !boot_pending && !local_motion);
    assert(!strcmp(reported_phase(30860),"locked"));
    latch_config.enabled=0;
    phase=IDLE; sample(&demo,CLEAR,40100); step(40120);
    latch_config.enabled=1;
    phase=LOCKED; demo.raw=CLOSED; level=-1; voltage=0;
    step(41000); step(52000); assert(phase==LOCKED && !servo && !direction);
    assert(!strcmp(request_close(52500,false),"already_locked"));
    phase=IDLE;
    assert(!strcmp(request_close(52500,false),"at_closed_limit"));
    sample(&demo,CLEAR,52600);
    assert(!strcmp(request_close(52601,false),"limit_unstable"));
    assert(request_close(52630,false)==NULL); step(52631);
    assert(phase==RELEASE_TO_CLOSE && servo==103 && !direction);
    step(53031); step(53032); assert(direction==1 && !servo);
    sample(&demo,CLOSED,53100); step(53100); assert(!direction && phase==CHECK_CLOSED);
    step(53130); step(53530); assert(phase==LOCKED && !servo);
    halt_core(NULL);
    sample(&demo,CLEAR,53600); step(53630);
    assert(request_close(53630,true)==NULL);
    step(53631); step(54031); step(54032); step(56031);
    assert(phase==IDLE && !demo.fault && !direction);
    assert(request_close(56050,false)==NULL); // Explicit retry with both contacts still clear.
    halt_core(NULL);
    // One web close request, without D4, a battery reading or build overrides.
    phase=IDLE; sample(&demo,OPEN,57000); step(57030);
    assert(request_close(57030,false)==NULL);
    step(57031); assert(direction==1);
    sample(&demo,CLEAR,57100); step(57100);
    sample(&demo,CLOSED,57200); step(57200);
    assert(direction==0 && phase==CHECK_CLOSED);
    sample(&demo,CLEAR,57210); step(57210);
    step(57230); assert(servo==88);
    step(57630); assert(!servo && !strcmp(reported_phase(57630),"locked"));
    // Limit state is remembered after the physical button rebounds.
    latch_config.enabled=0;
    phase=IDLE; demo.fault=NULL; demo.heartbeat=0; demo.position=UNKNOWN;
    sample(&demo,OPEN,58000); sample(&demo,OPEN,58020); step(58020);
    assert(!strcmp(reported_phase(58020),"unlocked"));
    sample(&demo,CLEAR,58030); step(58050);
    assert(!strcmp(reported_phase(58050),"unlocked"));
    sample(&demo,CLOSED,58100); sample(&demo,CLOSED,58120); step(58120);
    assert(!strcmp(reported_phase(58120),"closed"));
    sample(&demo,CLEAR,58130); step(58150);
    assert(!strcmp(reported_phase(58150),"closed"));
    // Manually reaching the closed limit automatically engages the latch.
    latch_config.enabled=1;
    phase=IDLE; demo.fault=NULL; demo.heartbeat=0; demo.position=CLOSED;
    demo.raw=CLEAR; demo.changed=59000;
    step(59020);
    assert(phase==ENGAGE && servo==88);
    step(59420);
    assert(phase==LOCKED && servo==0);
    assert(demo.angle==88);
    assert(!strcmp(reported_phase(59420),"locked"));
    // An opening timeout must invalidate the remembered closed position.
    phase=IDLE; demo.fault=NULL; demo.heartbeat=0; demo.position=CLOSED;
    demo.raw=CLEAR; demo.changed=60000;
    local_motion=true;
    travel_timeout_ms=750;
    start_travel(OPENING,60000);
    step(60001);
    assert(direction==-1);
    step(60749);
    assert(phase==OPENING && direction==-1);
    step(60750);
    assert(phase==IDLE && !direction && !servo);
    assert(demo.position==UNKNOWN);
    travel_timeout_ms=2000;
    step(62400);
    assert(phase==IDLE && !direction && servo==0);
    // Startup always commands the configured release angle, even when latching is disabled.
    latch_config.enabled=0;
    phase=IDLE; deadline=0; local_motion=false; demo.fault=NULL; demo.angle=0;
    demo.raw=CLEAR; startup_release_pending=true;
    step(60000);
    assert(phase==STARTUP_RELEASE && servo==103 && demo.angle==103);
    step(60399);
    assert(phase==STARTUP_RELEASE && servo==103);
    step(60400);
    assert(phase==IDLE && servo==0 && demo.angle==103 && !local_motion);
    startup_release_pending=true;
    halt_core(NULL);
    assert(!startup_release_pending && servo==0);
    // Contradictory limit inputs suppress startup servo motion.
    demo.raw=INVALID; demo.fault="both_limits"; startup_release_pending=true;
    step(60500);
    assert(phase==IDLE && servo==0 && !startup_release_pending);
    // Keyless needs a full confirmed absence and a later owner return.
    phase=LOCKED; demo.raw=CLOSED; demo.fault=NULL; demo.pwm=false;
    latch_config.enabled=1; keyless_enabled=true; keyless_stage=KEYLESS_WAIT_LEAVE;
    owner_seen=true; owner_present=false; owner_absent_since=63001;
    step(68000);
    owner_present=true; owner_absent_since=0;
    step(68001);
    assert(phase==LOCKED && keyless_stage==KEYLESS_WAIT_LEAVE);
    owner_present=false; owner_absent_since=70000;
    step(79999);
    assert(phase==LOCKED && keyless_stage==KEYLESS_WAIT_LEAVE);
    step(80000);
    assert(phase==LOCKED && keyless_stage==KEYLESS_ARMED);
    owner_present=true; owner_absent_since=0;
    step(80001);
    assert(phase==RELEASE && local_motion);
    // After restart, don't arm until the owner has been observed again.
    phase=LOCKED; demo.raw=CLOSED; local_motion=false;
    keyless_stage=KEYLESS_WAIT_LEAVE; owner_seen=false;
    owner_present=false; owner_absent_since=0;
    step(90000); step(100000);
    assert(phase==LOCKED && keyless_stage==KEYLESS_WAIT_LEAVE);
    // 30 minutes without any BLE connection automatically requests a lock.
    halt_core(NULL);
    demo.fault=NULL; demo.raw=CLEAR; demo.changed=100000;
    latch_config.enabled=1; level=-1; voltage=0;
    auto_lock_enabled=true; ble_connected=false; ble_disconnected_since=100000;
    step(110000);
    assert(phase==IDLE);
    step(1899999);
    assert(phase==IDLE);
    step(1900000);
    assert(phase==RELEASE_TO_CLOSE);
    halt_core(NULL);
    // Reconnection clears and restarts the disconnect timer.
    ble_connected=true; ble_disconnected_since=0;
    demo.raw=CLEAR; demo.changed=1900100;
    step(1900100);
    ble_connected=false; ble_disconnected_since=1900100;
    step(3700100);
    assert(phase==RELEASE_TO_CLOSE);
    halt_core(NULL);
    phase=LOCKED; demo.raw=CLOSED; demo.position=CLOSED; demo.fault=NULL;
    keyless_enabled=false; auto_lock_enabled=false; local_motion=false;
    level=-1; voltage=0; button=1; tilt=1;
    step(3700200); step(3700250);
    clip=0; gesture(3700300);
    assert(phase==LOCKED && !local_motion && !clip);
    press(0,3700500); press(1,3700540); step(3700816);
    assert(phase==LOCKED && clip==1);
    step(3700967); assert(clip==0);
    press(0,3701000); step(3701151);
    assert(phase==LOCKED && clip==1);
    press(1,3701200); assert(clip==0);
    return 0;
}
