#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include "../src/btstack/playback_trace.h"

static char width_line[512];
static int width_write(const char *format, ...) {
    va_list args;
    va_start(args,format);
    int n=vsnprintf(width_line,sizeof(width_line),format,args);
    va_end(args);
    assert(n>0 && n<511 && width_line[n-1]=='\n'); // Room for the serial CR.
    return n;
}

static void check_packet_widths(void) {
    playback_width_t s={0};
    playback_width_sent(&s,3,true,false,0,0);
    playback_width_sent(&s,2,true,true,30000,1440);
    playback_width_sent(&s,2,true,true,21000,2400);
    playback_width_sent(&s,1,true,true,11000,3360);
    assert(s.singles==1 && s.pairs==2 && s.triples==1 && s.changes==2);
    assert(s.after_pair==2 && s.after_pair_max_us==21000 && s.pending);
    assert(s.pair_single==1 && s.usb_pair_single==1 && s.pair_single_max_us==11000);
    playback_width_sent(&s,1,true,true,19000,3840);
    assert(!s.pending && s.following==1 && s.following_max_us==19000);
    playback_width_report(&s,width_write,81);
    assert(strstr(width_line,"[ELD_WIDTH] ms=81 singles=2 pairs=2 triples=1 refused=0 changes=2 "));
    assert(strstr(width_line,"pair_single=1 usb_pair_single=1 pair_single_rtp=3360 pair_single_us=11000 "));
    assert(strstr(width_line,"following=1 following_us=19000 following_max_us=19000 pending=0\n"));

    // A restart or another codec breaks adjacency. A zero gap is still a send.
    playback_width_sent(&s,2,false,false,0,0);
    playback_width_sent(&s,1,true,true,0,960);
    assert(s.pair_single==2 && s.usb_pair_single==1 && !s.following_us && s.pending);
    playback_width_sent(&s,2,true,false,0,0);
    assert(!s.pending && s.following==1);
    playback_width_sent(&s,1,true,false,0,0);
    playback_width_sent(&s,2,true,true,10000,480);
    playback_width_sent(&s,0,false,true,20000,1440);
    s.singles=UINT32_MAX;
    playback_width_sent(&s,1,true,true,10000,1920);
    assert(!s.singles && s.pair_single==2 && s.changes==4 && s.after_pair==3);
    // All 32-bit counters must fit in one diagnostic record at their maximum.
    memset(&s,0xff,offsetof(playback_width_t,previous));
    s.pending=true;
    playback_width_report(&s,width_write,UINT32_MAX);
    assert(strstr(width_line,"following_max_us=4294967295 pending=1\n"));
}

static uint32_t get32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

static void check_incident_history(void) {
    playback_trace_t trace={0};
    uint8_t out[169]={0}, copy[168];
    assert(!playback_trace_pack_incident(&trace,NULL,8));
    assert(!playback_trace_pack_incident(&trace,out,7));
    assert(playback_trace_pack_incident(&trace,out,8)==8);
    assert(out[0]==1 && out[1]==16 && !out[2] && !out[3] && !get32(out+4));
    // Fail an in-place repair after the grant returned. The original stall,
    // grant and final pre-Suspend queue must survive a busy restart.
    const playback_trace_event_t events[]={
        {UINT32_MAX-47000,TRACE_USB_STREAM_REPAIR,0,3168},
        {UINT32_MAX-46990,TRACE_USB_RADIO_QUEUE,0x00070700,90},
        {UINT32_MAX-46980,TRACE_USB_RADIO_BUS,0x40040010,0x1234ffff},
        {0,TRACE_USB_RADIO_QUEUE,0x01060701,0},
        {1,TRACE_USB_RADIO_BUS,0x80000010,0x12350000},
        {50001,TRACE_USB_STREAM_REPAIR,1,97},
        {70001,TRACE_USB_STREAM_REPAIR,3,117},
        {70002,TRACE_USB_RADIO_QUEUE,0x00070700,20},
        {70003,TRACE_USB_RADIO_BUS,0x00000010,0x12350008},
        {70004,TRACE_USB_RECOVERY_STAGE,USB_RECOVERY_BEGIN,0}
    };
    trace.incident.serial=UINT32_MAX-10;
    playback_trace_record(&trace,17,TRACE_USB_STREAM_REPAIR,4,0);
    for(unsigned n=0;n<10;++n) {
        const playback_trace_event_t *e=&events[n];
        playback_trace_record(&trace,e->us,e->kind,e->a,e->b);
        for(unsigned j=0;j<40;++j) playback_trace_record(&trace,e->us,TRACE_LATE,j,0);
    }
    for(unsigned n=1;n<=USB_RECOVERY_STAGES;++n) {
        playback_trace_record(&trace,80000+n,TRACE_FLUSH,1,0);
        playback_trace_record(&trace,80000+n,TRACE_USB_RECOVERY_STAGE,n,10);
    }
    assert(!playback_trace_pack_incident(&trace,out,167));
    out[168]=42;
    assert(playback_trace_pack_incident(&trace,out,sizeof(out))==168 && out[168]==42);
    assert(out[2]==10 && get32(out+4)==0);
    for(unsigned n=0;n<10;++n) {
        const uint8_t *p=out+8+16*n;
        assert(get32(p)==events[n].us && get32(p+4)==events[n].kind);
        assert(get32(p+8)==events[n].a && get32(p+12)==events[n].b);
    }
    assert(playback_trace_pack_incident(&trace,copy,sizeof(copy))==168 && !memcmp(copy,out,168));
    playback_trace_record(&trace,100000,TRACE_USB_STREAM_REPAIR,0,960);
    playback_trace_record(&trace,300000,TRACE_USB_STREAM_REPAIR,2,200);
    for(unsigned n=0;n<70;++n) playback_trace_record(&trace,300000+n,TRACE_CREDIT_GAP,50,5);
    assert(playback_trace_pack_incident(&trace,out,168)==168 && get32(out+4)==2);
    assert(get32(out+152)==300000 && get32(out+156)==TRACE_USB_STREAM_REPAIR && get32(out+160)==2);
}
int main(void) {
    check_packet_widths();
    check_incident_history();
    playback_trace_t trace={0}; uint8_t data[512];
    assert(playback_trace_pack(&trace,data,512,0,0,0,0,0)==512);
    assert(data[28]==0x80 && !data[29] && !data[30] && !data[31]);
    assert(sizeof(trace)<=540+sizeof(playback_incident_t) && data[3]==1);
    assert(playback_trace_age_ms(1500,UINT32_MAX-39500u)==41 && playback_trace_age_ms(300000,0)==254);
    assert(playback_trace_frames(UINT32_MAX)==UINT16_MAX);
    playback_usb_decision_t d={.us=12000,.pcm=4800,.debt=3552,.lost=11,.credit=480,
                               .submit_age_ms=55,.packet_age_ms=42,.packet_state=2};
    playback_trace_usb_recovery(&trace,d,true,false);
    assert(playback_trace_pack(&trace,data,512,0,0,0,0,0)==512 && data[504]==11);
    d=(playback_usb_decision_t){.us=0,.pcm=4320,.debt=3072,.credit=7,
                                .submit_age_ms=255,.packet_age_ms=255,.game=0x46};
    playback_trace_usb_recovery(&trace,d,true,true);
    for(unsigned i=0;i<70;++i)playback_trace_record(&trace,i*100,TRACE_ZERO,i,70-i);
    trace.stats[TRACE_ACTIVE_ZERO]=70;
    assert(!playback_trace_pack(&trace,data,511,0,0,0,0,0));
    assert(playback_trace_pack(&trace,data,512,7000,960,480,3,1234)==512);
    assert(data[0]==1 && data[1]==16 && data[2]==23);
    assert(data[128+8]==47 && data[128+22*16+8]==69);
    const uint8_t expected[16]={0,0,0,0,0xe0,0x10,0x00,0x0c,0,0,7,0,255,255,0,0x46};
    assert(!memcmp(data+496,expected,sizeof(expected)));
    assert(data[32+4*TRACE_ACTIVE_ZERO]==70);
    assert(data[28]==0x86 && data[29]==1 && data[30]==2 && data[31]==1);
    assert(trace.serial==70); // Reading never resets counters or consumes history.
    trace.stats[TRACE_FLUSHES]=UINT32_MAX-1;
    playback_trace_record(&trace,0,TRACE_USB_RECOVERY_STAGE,USB_RECOVERY_BEGIN,0);
    trace.stats[TRACE_FLUSHES]+=7;
    playback_trace_record(&trace,120000,TRACE_USB_RECOVERY_STAGE,USB_RECOVERY_SUSPENDED,120);
    playback_trace_record(&trace,583000,TRACE_USB_RECOVERY_STAGE,USB_RECOVERY_STARTED,583);
    playback_trace_record(&trace,584000,TRACE_USB_RECOVERY_STAGE,USB_RECOVERY_STARTED,584);
    for(unsigned i=0;i<70;++i)playback_trace_record(&trace,700000+i*100,TRACE_LATE,i,0);
    assert(playback_trace_pack(&trace,data,512,708000,0,0,0,0)==512);
    assert(data[3]==3 && data[2]==21 && data[136]==49 && data[136+20*16]==69);
    assert(data[468]==120 && data[470]==7 && data[480]==71 && data[481]==2);
    assert(data[488]==255 && data[489]==255 && !memcmp(data+496,expected,sizeof(expected)));
    playback_trace_record(&trace,800000,TRACE_USB_RECOVERY_STAGE,USB_RECOVERY_BEGIN,0);
    assert(playback_trace_pack(&trace,data,512,800001,0,0,0,0)==512);
    assert(data[464]==0 && data[465]==53 && data[466]==12);
    assert(data[468]==255 && data[469]==255 && data[470]==0 && data[480]==255);
    d.lost=1;
    for(unsigned i=0;i<255;++i) playback_trace_usb_recovery(&trace,d,false,false);
    assert(playback_trace_pack(&trace,data,512,0,0,0,0,0)==512);
    assert(data[28]==0x81 && data[29]==0 && data[30]==2 && data[31]==1);
    puts("playback trace: bounded history, chronological snapshot and capacity passed");
}
