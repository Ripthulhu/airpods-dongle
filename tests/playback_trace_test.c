#include <assert.h>
#include <stdio.h>
#include "../src/btstack/playback_trace.h"
int main(void) {
    playback_trace_t trace={0}; uint8_t data[512];
    assert(playback_trace_pack(&trace,data,512,0,0,0,0,0)==512);
    assert(data[28]==0x80 && !data[29] && !data[30] && !data[31]);
    assert(sizeof(trace)<=540 && data[3]==1);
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
