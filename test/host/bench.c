#include <assert.h>
#include <stdio.h>
#include "../../components/lock_control/demo.c"

static demo_t demo;
static struct { int enabled,first,second; } latch_config={1,88,103};
static int direction,servo,button=1,tilt=1,clip,level=-1,voltage=0;
void drive_servo(int value) { assert(!direction || !value); servo=value; }
void drive_core(int value) { assert(!servo || !value); direction=value; }
static int gpio_get_level(int pin) { return pin==4 ? button : tilt; }
void sound_select(int slot) { clip=slot; }
int battery_percent(void) { return level; }
int battery_mv(void) { return voltage; }
#include "../../components/lock_control/bench.inc"

static void step(int now) { tick_core(now); operator_inputs(now); }
static void press(int value,int now) { button=value; step(now); step(now+25); }
static void gesture(int now) {
    press(0,now); press(1,now+40); press(0,now+80); press(1,now+120);
}
int main(void) {
    demo.raw=OPEN; demo.heartbeat=0; level=10; voltage=6000;
    step(40); step(70); gesture(100); assert(phase==IDLE && !clip && !direction);
    level=-1; voltage=0; gesture(500); assert(phase==CLOSING && !clip);
    step(650); assert(direction==1); demo.raw=CLEAR; step(700);
    demo.raw=CLOSED; step(800); assert(!direction && !servo);
    step(831); assert(servo==88); step(1231); assert(phase==LOCKED && !servo);
    tilt=0; step(1232); step(1300); assert(clip==2);
    gesture(1310); assert(phase==RELEASE && local_motion); step(1460); assert(servo==103); step(1860); step(1861);
    assert(direction==-1); demo.raw=OPEN; step(1900); step(1931); assert(phase==IDLE && !direction);
    assert(request_close(2200,false)==NULL); step(2350); assert(direction==1);
    step(5000); assert(!servo && !direction && demo.fault);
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
    phase=LOCKED; demo.raw=CLOSED; voltage=6500; level=10;
    step(10200); step(20199); assert(phase==LOCKED);
    step(20200); assert(phase==RELEASE && servo==103);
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
    boot_pending=true; sample(&demo,CLEAR,30000); step(30020);
    assert(servo==103 && local_motion);
    step(30420); step(30421); assert(direction==-1);
    step(32420); step(40000);
    assert(!direction && !servo && !demo.fault && !boot_pending && !local_motion);
    assert(!strcmp(reported_phase(40000),"unknown"));
    sample(&demo,CLOSED,40100); step(40120);
    assert(!strcmp(reported_phase(40120),"closed") && !direction);
    sample(&demo,OPEN,40200); step(40220);
    assert(!strcmp(reported_phase(40220),"unlocked") && !direction);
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
    return 0;
}
