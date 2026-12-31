#include <assert.h>
#include "../../components/lock_control/demo.c"
#include "bk_protocol.h"

static demo_t d;
static int64_t now;
static char reply[BK_TX_MAX];
static const char *handle(const char *cmd, const char *topic, char *out, size_t cap)
{
    snprintf(out,cap,"{}");
    return remote(&d,cmd,topic,now);
}

static void output(const char *line, size_t len)
{
    assert(len < sizeof reply);
    memcpy(reply,line,len);
    reply[len] = 0;
}

static void send(bk_session_t *s, const char *line, const char *expected)
{
    reply[0] = 0;
    bk_receive(s,(const uint8_t*)line,strlen(line),now,output);
    assert(strstr(reply,expected));
}

static void start(enum position raw)
{
    d = (demo_t){.raw=UNKNOWN,.side=UNKNOWN};
    sample(&d,raw,0);
    assert(!remote(&d,"demo_enable","open",25));
    assert(!d.motor && d.enabled);
    assert(!remote(&d,"demo_forward","",30));
    assert(d.motor == 1);
}

int main(void)
{
    bk_session_t s;
    bk_session_reset(&s);
    s.demo = handle;
    sample(&d,CLOSED,0);
    assert(!strcmp(remote(&d,"demo_enable","",25),"invalid_origin"));
    assert(!strcmp(remote(&d,"demo_enable","open",25),"origin_mismatch"));
    assert(!remote(&d,"demo_enable","closed",25) && !d.motor);
    assert(!remote(&d,"demo_reverse","",30) && d.motor == -1);
    remote(&d,"demo_stop","",35);
    sample(&d,CLEAR,40);
    now = 100;
    send(&s,"{\"cmd\":\"get_info\",\"id\":1}\n","\"bench\"");
    assert(strstr(reply, "n20-demo-5"));
    send(&s,"{\"cmd\":\"demo_forward\",\"id\":2}\n","local_confirmation_required");
    send(&s,"{\"cmd\":\"demo_enable\",\"topic\":\"unknown\",\"id\":3}\n","invalid_origin");
    send(&s,"{\"cmd\":\"demo_enable\",\"topic\":\"open\",\"id\":4}\n","\"ok\":true");
    send(&s,"{\"cmd\":\"demo_forward\",\"id\":5}\n","\"ok\":true");
    assert(d.motor == 1);
    send(&s,"{\"cmd\":\"demo_stop\",\"id\":5}\n","\"ok\":true");
    assert(!d.motor && !d.enabled);
    send(&s,"{\"cmd\":\"demo_forward\",\"id\":5}\n","duplicate_id");
    send(&s,"{\"cmd\":\"unlock\",\"id\":6}\n","unknown_command");
    send(&s,"{\"cmd\":\"demo_led_on\",\"id\":7}\n","local_confirmation_required");
    send(&s,"{\"cmd\":\"demo_enable\",\"topic\":\"open\",\"id\":8}\n","\"ok\":true");
    send(&s,"{\"cmd\":\"demo_led_on\",\"id\":9}\n","\"ok\":true");
    assert(d.led_until == 10100 && !d.motor);
    for (int t=1000; t<=10000; t+=1000) remote(&d,"demo_state","",t);
    sample(&d,CLEAR,10099);
    assert(d.led_until);
    sample(&d,CLEAR,10100);
    assert(!d.led_until && d.enabled);
    now = 10200;
    send(&s,"{\"cmd\":\"demo_led_on\",\"id\":10}\n","\"ok\":true");
    send(&s,"{\"cmd\":\"demo_led_off\",\"id\":11}\n","\"ok\":true");
    assert(!d.led_until && d.enabled);
    send(&s,"{\"cmd\":\"demo_sound\",\"id\":12}\n","busy");
    send(&s,"{\"cmd\":\"demo_stop\",\"id\":13}\n","\"ok\":true");
    send(&s,"{\"cmd\":\"demo_sound\",\"id\":14}\n","\"ok\":true");
    assert(!d.enabled && !d.motor && !d.led_until);
    send(&s,"{\"cmd\":\"demo_sound\",\"id\":14}\n","duplicate_id");
    send(&s,"{\"cmd\":\"demo_sound\",\"topic\":\"open\",\"id\":15}\n","invalid_topic");
    send(&s,"{\"cmd\":\"demo_tone\",\"id\":16}\n","\"ok\":true");
    assert(!d.enabled && !d.motor && !d.led_until);
    send(&s,"{\"cmd\":\"demo_tone\",\"id\":16}\n","duplicate_id");
    send(&s,"{\"cmd\":\"demo_tone\",\"topic\":\"open\",\"id\":17}\n","invalid_topic");
    start(CLEAR);
    assert(!strcmp(remote(&d,"demo_tone","",34),"busy") && d.motor == 1);
    assert(!strcmp(remote(&d,"demo_sound","",35),"busy") && d.motor == 1);
    assert(!remote(&d,"demo_led_on","",40) && d.motor == 1 && d.started == 30);
    remote(&d,"demo_stop","",50);
    assert(!d.led_until && !d.motor);
    start(CLEAR);
    remote(&d,"demo_led_on","",40);
    sample(&d,CLEAR,1225);
    assert(!d.enabled && !d.led_until);
    start(OPEN);
    sample(&d,OPEN,40);
    sample(&d,CLEAR,60);
    sample(&d,CLEAR,80);
    assert(!d.leaving && d.motor == 1);
    sample(&d,CLOSED,100);
    assert(!d.motor && d.verifying);
    sample(&d,CLOSED,120);
    assert(d.enabled && d.side == CLOSED && !d.verifying);
    assert(!remote(&d,"demo_reverse","",130) && d.motor == -1);
    sample(&d,CLEAR,140);
    sample(&d,CLEAR,160);
    sample(&d,OPEN,300);
    sample(&d,CLEAR,304);
    sample(&d,CLEAR,324);
    assert(d.enabled && !d.motor && d.side == OPEN && !d.verifying);
    start(OPEN);
    sample(&d,OPEN,430);
    assert(!d.motor && !strcmp(d.fault,"release_timeout"));
    start(CLEAR);
    sample(&d,INVALID,70);
    assert(!d.motor && !strcmp(d.fault,"both_limits"));
    start(CLEAR);
    sample(&d,OPEN,70);
    assert(!d.motor && !strcmp(d.fault,"wrong_endpoint"));
    start(CLEAR);
    sample(&d,CLOSED,70);
    sample(&d,CLEAR,71);
    sample(&d,CLEAR,91);
    assert(!d.enabled && !strcmp(d.fault,"short_pulse"));
    start(CLEAR);
    sample(&d,CLEAR,1225);
    assert(!d.motor && !d.enabled && !strcmp(d.fault,"session_expired"));
    start(CLEAR);
    for(int t=1000;t<=3000;t+=1000) remote(&d,"demo_state","",t);
    sample(&d,CLEAR,3529);
    assert(d.motor == 1);
    sample(&d,CLEAR,3530);
    assert(!d.motor && !strcmp(d.fault,"travel_timeout"));
    return 0;
}
