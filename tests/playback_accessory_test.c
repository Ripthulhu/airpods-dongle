// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "../src/btstack/accessory_automation.h"
#include "../src/btstack/playback_duck.h"
#include "../src/btstack/playback_options.h"
#include "../src/tinyusb/media_control.h"

static uint32_t now, session, host, pause_receipt;
static uint32_t owner_visit, mic_generation;
uint32_t aacp_audio_ownership_epoch(void) {return owner_visit;}
uint32_t usb_mic_request_generation(void) {return mic_generation;}
static bool is_usb_streaming, phone_opened, phone_active, a2dp_is_connected_flag, ready, owned, model_known;
static bool controls_owned;
static bool call_active, call_opened, mic, mic_prepare_open, mic_recovery_pending;
static bool profile_pending, playback_released, playback_peer_suspended, queue_ok;
static struct {uint16_t avdtp_cid;bool streaming;uint8_t codec_ready_to_send;uint32_t send_wait_start;} media_tracker;
static struct test_endpoint {uint16_t l2cap_media_cid;} endpoint;
static struct {struct test_endpoint *local_stream_endpoint;} sc;
static playback_game_t playback_game;
static uint8_t cur_codec;
static uint32_t usb_playback_revision;
static bool game_eligible;
static uint8_t cur_active_device[6], selected_device[6];
static const uint8_t *get_device_addr(void) {return selected_device;}
static bool playback_game_eligible(void) {return game_eligible;}
// The real local Suspend/Start sequence is covered in playback_idle_test.c.
static bool playback_scan_recovering_usb(void) {return false;}
static unsigned pauses, plays, cancellations;
static uint8_t cached_wear[40];
static uint16_t cached_length;
static uint32_t cached_session;
static uint32_t aacp_control_session(void) {return session;}
uint32_t usb_media_generation(void) {return host;}
static bool usb_host_active(void) {return (host&1u)!=0;}
static bool aacp_control_ready(void) {return ready;}
static bool aacp_settings_model_known(void) {return model_known;}
static bool aacp_audio_owned(void) {return owned;}
static bool aacp_media_controls_owned(void) {return controls_owned;}
static bool usb_mic_requested(void) {return mic;}
static bool aacp_mic_requested(void) {return mic;}
static bool aacp_mic_active(void) {return mic;}
static void (*after_clock_sample)(void);
static uint32_t btstack_run_loop_get_time_ms(void) {
    uint32_t sampled=now;
    if(after_clock_sample)after_clock_sample();
    return sampled;
}
static uint16_t aacp_research_cached(uint8_t slot,uint8_t *out,uint16_t capacity) {
    assert(slot==5);
    if(!ready || cached_session!=session || capacity<cached_length)return 0;
    memcpy(out,cached_wear,cached_length);return cached_length;
}
uint32_t usb_media_pause_sent(void) {return pause_receipt;}
void usb_media_cancel_automatic(void) {++cancellations;}
bool usb_media_enqueue(enum usb_media_command command) {
    if(!queue_ok)return false;
    if(command==USB_MEDIA_AUTO_PAUSE)++pauses;
    else {assert(command==USB_MEDIA_AUTO_PLAY);++plays;}
    return true;
}
#include "playback_accessory.inc"

static void ear(uint8_t a,uint8_t b) {
    const uint8_t packet[]={4,0,4,0,6,0,a,b};
    memset(cached_wear,0,sizeof(cached_wear));
    cached_wear[0]=0x60;cached_wear[1]=0xea;cached_wear[4]=1; // A 60-second-old unchanged report is still current.
    memcpy(cached_wear+8,packet,sizeof(packet));
    cached_length=8+sizeof(packet);cached_session=session;
    dongle_playback_accessory_event(packet,sizeof(packet));
}
static void stage(uint8_t n) {
    const uint8_t packet[]={4,0,4,0,0x4b,0,2,0,1,n};
    dongle_playback_accessory_event(packet,sizeof(packet));
}
static void choice(uint8_t id,uint8_t value) {
    const uint8_t packet[]={4,0,4,0,9,0,id,value,0,0,0};
    dongle_playback_accessory_event(packet,sizeof(packet));
}
static void signal(void) {
    int16_t sample[]={123,-123};playback_accessory_signal(sample,1,false);
}
static void fixture(void) {
    memset(&playback_accessory,0,sizeof(playback_accessory));
    atomic_store(&usb_program_stamp,0);atomic_store(&usb_signal_stamp,0);
    ++usb_playback_revision;
    session=1;host=3;now=100;pause_receipt=0;
    is_usb_streaming=a2dp_is_connected_flag=ready=owned=controls_owned=queue_ok=model_known=true;
    phone_opened=phone_active=call_active=call_opened=mic=mic_prepare_open=mic_recovery_pending=false;
    profile_pending=playback_released=false;media_tracker.avdtp_cid=7;
    cached_length=0;cached_session=0;
    pauses=plays=cancellations=0;playback_accessory_poll();
}
static void paused(void) {
    ear(0,0);signal();ear(0,1);assert(pauses==1 && !plays);
    ++pause_receipt;now+=200;playback_accessory_poll();
    assert(playback_accessory.state.phase==ACCESSORY_AUTO_PAUSED);
}
static void test_wear_and_signal(void) {
    fixture();ear(0,0);assert(!pauses && !plays);
    signal();ear(0,2);assert(!pauses); // The other bud is safely docked.
    ear(0,0);ear(0,1);assert(pauses==1 && !plays);
    ++pause_receipt;now+=200;is_usb_streaming=false;playback_accessory_poll();
    ear(0,0);assert(plays==1);ear(0,0);assert(plays==1);
    fixture();ear(0,0);ear(1,0);assert(!pauses); // An idle player is never resumed.
    // The host can close OUT while the previous sample still looks recent.
    fixture();ear(0,0);signal();is_usb_streaming=false;now+=10;ear(1,0);
    assert(!pauses);now+=200;ear(0,0);assert(!plays);
    fixture();ear(0,0);signal();ear(1,0);assert(pauses==1);
    is_usb_streaming=false;now+=10;playback_accessory_poll();
    assert(playback_accessory.state.phase==ACCESSORY_AUTO_IDLE);
    ++pause_receipt;now+=200;ear(0,0);assert(!plays);
    fixture();ear(0,0);signal();ear(1,0);++pause_receipt;
    is_usb_streaming=false;now+=10;ear(0,0);assert(plays==1);
    fixture();ear(0,0);signal();now+=500;ear(1,0); // Windows still sends silence after Pause.
    assert(!pauses && is_usb_streaming);
    now+=2000;ear(0,0);assert(!plays);
    fixture();ear(0,0);float bad[]={NAN,INFINITY};
    playback_accessory_signal(bad,1,true);ear(0,1);assert(!pauses);
    fixture();ear(0,0);float quiet[]={0x1p-25f,-0x1p-25f};
    playback_accessory_signal(quiet,1,true);ear(0,1);assert(pauses==1);
}
static void test_cached_startup_presence(void) {
    fixture();ready=model_known=false;playback_accessory_poll();
    ear(0,0);assert(!playback_accessory.state.have_presence && !pauses && !plays);
    ready=true;playback_accessory_poll();
    assert(!playback_accessory.state.have_presence && !pauses && !plays);
    model_known=true;playback_accessory_poll();
    assert(playback_accessory.state.have_presence && playback_accessory.state.presence==ACCESSORY_EARS_FULL);
    assert(!pauses && !plays && !playback_accessory_duck());
    signal();ear(0,1);assert(pauses==1 && !plays);
    ++pause_receipt;now+=200;playback_accessory_poll();
    assert(playback_accessory.state.phase==ACCESSORY_AUTO_PAUSED);
    ++session;playback_accessory_poll();
    assert(!playback_accessory.state.have_presence && !plays);
    ear(0,0);assert(playback_accessory.state.have_presence && pauses==1 && !plays);

    for(unsigned invalid=0;invalid<5;++invalid) {
        fixture();model_known=false;playback_accessory_poll();ear(0,0);
        if(invalid==0)cached_length=15;
        if(invalid==1)cached_wear[8]=0;
        if(invalid==2)cached_wear[14]=4;
        if(invalid==3)cached_wear[13]=1;
        if(invalid==4) {
            cached_length=18;cached_wear[12]=0x4b;cached_wear[17]=1;
        }
        model_known=true;playback_accessory_poll();signal();playback_accessory_poll();
        assert(!playback_accessory.state.have_presence && !pauses && !plays && !playback_accessory_duck());
    }
}
static void test_owner_and_manual_fences(void) {
    // The host list can move controls to the phone while USB audio is still owned.
    fixture();ear(0,0);signal();controls_owned=false;ear(0,1);
    assert(!pauses && playback_accessory.state.phase==ACCESSORY_AUTO_IDLE);
    controls_owned=true;ear(0,0);assert(!plays);
    fixture();paused();controls_owned=false;ear(0,0);
    assert(!plays && playback_accessory.state.phase==ACCESSORY_AUTO_IDLE);
    controls_owned=true;signal();ear(0,1);assert(pauses==2);

    for(unsigned change=0;change<2;++change) {
        fixture();paused();stage(1);
        assert(dongle_playback_conversation_duck(now));
        unsigned old=cancellations, epoch=playback_accessory.epoch;
        // Same channel and input at both polls. A complete capture or owner
        // change in between must end the old wear pause and speech attenuation.
        if(change) ++owner_visit;
        else mic_generation+=2;
        assert(!dongle_playback_conversation_duck(now));
        ear(0,0);
        assert(!plays && cancellations>old && playback_accessory.epoch!=epoch);
        assert(!playback_accessory_duck());
        signal();ear(0,1);++pause_receipt;now+=200;ear(0,0);
        assert(plays==1);
    }
    for(unsigned reason=0;reason<10;++reason) {
        fixture();paused();unsigned old=cancellations;
        if(reason==0)++session;
        if(reason==1)host+=2;
        if(reason==2)++media_tracker.avdtp_cid;
        if(reason==3)owned=false;
        if(reason==4)call_active=true;
        if(reason==5)mic=true;
        if(reason==6)playback_accessory_cancel_automatic_media();
        if(reason==7)host&=~1u;
        if(reason==8)choice(0x0a,1);
        if(reason==9)model_known=false;
        playback_accessory_poll();ear(0,0);
        assert(!plays && cancellations>old);
    }
    fixture();paused();signal();playback_accessory_poll();ear(0,0);assert(!plays);
    fixture();ear(0,0);signal();queue_ok=false;ear(0,1);queue_ok=true;
    now+=200;ear(0,0);assert(!plays && !pauses);
    fixture();choice(0x0a,1);mic=true;playback_accessory_poll();mic=false;
    playback_accessory_poll();ear(0,0);signal();ear(0,1);assert(!pauses);
    fixture();model_known=false;playback_accessory_poll();choice(0x0a,1);
    model_known=true;playback_accessory_poll();ear(0,0);signal();ear(0,1);assert(!pauses);
    fixture();ear(0,0);signal();ear(0,1);++pause_receipt;now+=20;
    ear(0,0);assert(playback_accessory.state.resume_pending && !plays);
    now+=200;choice(0x0a,1);assert(!plays); // The newest Off must beat a pending resume.
}
static void signal_next_tick(void) {
    after_clock_sample=NULL;
    ++now;
    signal();
}
static void test_wear_at_usb_irq(void) {
    for(unsigned wrap=0;wrap<2;++wrap) {
        fixture();ear(0,0);
        if(wrap)now=UINT32_MAX;
        signal();
        const uint8_t remove[]={4,0,4,0,6,0,0,1};
        accessory_automation_packet(&playback_accessory.state,remove,sizeof(remove),now);
        after_clock_sample=signal_next_tick;
        playback_accessory_poll();
        assert(!after_clock_sample && pauses==1);
        playback_accessory_poll();assert(pauses==1);
    }
}
static void test_duck_ends_with_admission(void) {
    for(unsigned cause=0;cause<4;++cause) {
        fixture();stage(1);
        uint32_t epoch=playback_accessory.epoch;
        playback_duck_target(&sbc_duck,playback_accessory_duck(),48000);
        for(unsigned n=0;n<7200;++n)playback_duck_next(&sbc_duck);
        assert(sbc_duck.gain==PLAYBACK_DUCK_ATTENUATED);
        if(cause==0) {
            stage(4);
            playback_duck_target(&sbc_duck,playback_accessory_duck(),48000);
            assert(epoch==playback_accessory.epoch && sbc_duck.remaining==24000);
            assert(sbc_duck.gain==PLAYBACK_DUCK_ATTENUATED);
            continue;
        }
        if(cause==1)mic=true;
        if(cause==2)owned=false;
        if(cause==3)call_opened=true;
        playback_accessory_poll();
        assert(!playback_accessory.admitted && epoch!=playback_accessory.epoch);
        assert(!sbc_duck.remaining && sbc_duck.gain==PLAYBACK_DUCK_UNITY);
        mic=call_opened=false;owned=true;playback_accessory_poll();
        assert(playback_accessory.admitted && !playback_accessory_duck());
    }
}
static void test_conversation_scope(void) {
    fixture();stage(12);assert(!dongle_playback_conversation_duck(now));
    stage(2);assert(playback_accessory_duck()==ACCESSORY_DUCK_SECOND);
    stage(4);assert(!playback_accessory_duck());
    stage(12);mic_generation+=2;stage(2);assert(!playback_accessory_duck());
    stage(12);owner_visit++;stage(2);assert(!playback_accessory_duck());
    stage(12);host+=2;stage(2);assert(!playback_accessory_duck());
    assert(!pauses && !plays);
    fixture();stage(2);assert(!playback_accessory_duck());
    assert(!dongle_playback_conversation_duck(now));
    stage(1);assert(playback_accessory_duck()==ACCESSORY_DUCK_FIRST);
    assert(dongle_playback_conversation_duck(now));
    assert(!dongle_playback_conversation_duck(now+30000));
    assert(playback_accessory.state.duck==ACCESSORY_DUCK_FIRST); // A status read cannot release attenuation.
    owned=false;assert(!dongle_playback_conversation_duck(now));owned=true;
    session++;assert(!dongle_playback_conversation_duck(now));session--;
    stage(2);assert(playback_accessory_duck()==ACCESSORY_DUCK_SECOND);
    assert(dongle_playback_conversation_duck(now));
    stage(5);stage(11);assert(playback_accessory_duck()==ACCESSORY_DUCK_SECOND);
    stage(10);assert(!playback_accessory_duck() && !dongle_playback_conversation_duck(now));
    stage(9);stage(2);assert(!playback_accessory_duck() && !pauses && !plays);
    stage(1);stage(2);
    stage(1);assert(playback_accessory_duck()==ACCESSORY_DUCK_SECOND);
    stage(3);assert(playback_accessory_duck()==ACCESSORY_DUCK_FIRST);
    stage(2);assert(playback_accessory_duck()==ACCESSORY_DUCK_SECOND);
    choice(0x28,2);assert(!playback_accessory_duck());
    assert(!dongle_playback_conversation_duck(now));
    stage(1);assert(!playback_accessory_duck());
    choice(0x28,1);stage(1);now+=30000;assert(!playback_accessory_duck());
    stage(1);call_opened=true;playback_accessory_poll();assert(!playback_accessory_duck());
    fixture();is_usb_streaming=false;phone_active=true;playback_accessory_poll();
    stage(1);assert(playback_accessory_duck());ear(0,0);signal();ear(0,1);
    assert(!pauses && !plays);stage(4);assert(!playback_accessory_duck());
    fixture();stage(1);host+=2;playback_accessory_poll();assert(!playback_accessory_duck());
    dongle_playback_accessory_event(NULL,11);
}

static void test_priority_scope(void) {
    fixture();
    cur_codec=4;
    game_eligible=playback_game.requested=true;
    sc.local_stream_endpoint=&endpoint;
    endpoint.l2cap_media_cid=0x40;
    selected_device[0]=1;
    memcpy(cur_active_device,get_device_addr(),sizeof(cur_active_device));
    uint16_t cid=0;
#if AIRPODS_EXPERIMENTAL_RADIO0076
    // The local Start asks before AVDTP reports streaming. Keep the CID for late ownership.
    media_tracker.streaming=false;
    assert(dongle_playback_priority_scope(&cid) && cid==0x40);
    playback_game.requested=false;
    is_usb_streaming=false;
    assert(!dongle_playback_priority_scope(&cid) && cid==0x40);
    is_usb_streaming=true;
#if !AIRPODS_TEST_USB_A2DP_PRIORITY
    assert(!dongle_playback_priority_scope(&cid));
    playback_game.requested=true;
#endif
    assert(dongle_playback_priority_scope(&cid) && cid==0x40);
    bool *busy[]={&phone_opened,&phone_active,&call_active,&call_opened,&mic,&mic_prepare_open,
                  &mic_recovery_pending,&profile_pending,&playback_released};
    for(unsigned i=0;i<sizeof(busy)/sizeof(*busy);++i) {
        *busy[i]=true;
        assert(!dongle_playback_priority_scope(&cid));
        *busy[i]=false;
    }
    bool *required[]={&a2dp_is_connected_flag,&owned,&ready,&game_eligible};
    for(unsigned i=0;i<sizeof(required)/sizeof(*required);++i) {
        *required[i]=false;
        assert(!dongle_playback_priority_scope(&cid));
        *required[i]=true;
    }
    ++cur_active_device[0];assert(!dongle_playback_priority_scope(&cid));--cur_active_device[0];
    sc.local_stream_endpoint=NULL;assert(!dongle_playback_priority_scope(&cid));sc.local_stream_endpoint=&endpoint;
    endpoint.l2cap_media_cid=0;assert(!dongle_playback_priority_scope(&cid));endpoint.l2cap_media_cid=0x40;
    host&=~1u;assert(!dongle_playback_priority_scope(&cid));host|=1u;
    cur_codec=2;assert(!dongle_playback_priority_scope(&cid));cur_codec=4;
    assert(dongle_playback_priority_scope(&cid) && cid==0x40);
    playback_game.requested=true;
    is_usb_streaming=false;
    assert(dongle_playback_priority_scope(&cid) && cid==0x40);
#else
    assert(!dongle_playback_priority_scope(&cid));
#endif
}

static void test_scan_follows_real_usb_playback(void) {
    fixture();
    cur_codec=4;
    game_eligible=true;
    media_tracker.streaming=true;
    playback_game.requested=true;
    const float silence[]={0.0f,-0.0f};
    const float quiet[]={0x1p-25f,0.0f};
    playback_accessory_signal(silence,1,true);
    assert(!dongle_playback_defer_scan()); // Open USB endpoint playing zeros.
    now=UINT32_MAX;
    playback_accessory_signal(quiet,1,true);
    assert(dongle_playback_defer_scan()); // Timestamp zero is reserved for no samples yet.
    now+=998u;
    playback_accessory_signal(silence,1,true);
    assert(dongle_playback_defer_scan()); // Short musical rest, including across millisecond wrap.
    playback_game.requested=false;
    signal();
    assert(dongle_playback_defer_scan()); // Switching off mid-track must not restart the scanner.
    now+=1001u;
    playback_accessory_signal(silence,1,true);
    assert(!dongle_playback_defer_scan());
    signal();
    assert(dongle_playback_defer_scan()); // Normal playback after a pause.
    playback_game.requested=true;
    assert(dongle_playback_defer_scan());
    is_usb_streaming=false;
    assert(!dongle_playback_defer_scan()); // Explicit endpoint close takes effect immediately.
}

static void test_owned_playback_narrows_scanning(void) {
    fixture();
    media_tracker.streaming=false;
    playback_peer_suspended=false;
    atomic_store(&usb_program_stamp,0);
    playback_accessory_signal((const int16_t[]){4,-4},1,false);
    assert(!dongle_playback_narrow_scan());
    now=UINT32_MAX-400u;
    signal();
    assert(dongle_playback_narrow_scan()); // PCM before AVDTP Start.
    media_tracker.streaming=true;
    now+=999;
    assert(dongle_playback_narrow_scan());
    playback_accessory_signal((const int16_t[]){1,-1},1,false);
    ++now;
    assert(!dongle_playback_narrow_scan());
    signal();
    owned=false;assert(!dongle_playback_narrow_scan());
    owned=true;assert(dongle_playback_narrow_scan());
    playback_peer_suspended=true;assert(!dongle_playback_narrow_scan());
    playback_peer_suspended=false;
    playback_released=true;assert(!dongle_playback_narrow_scan());
    playback_released=false;
    is_usb_streaming=false;phone_opened=true;
    assert(!dongle_playback_narrow_scan());
    phone_active=true;assert(dongle_playback_narrow_scan());
    call_opened=true;assert(!dongle_playback_narrow_scan());
}

static void test_game_mode_exit_keeps_latest_hold(void) {
    fixture();
    cur_codec=4;
    game_eligible=media_tracker.streaming=playback_game.requested=true;
    now=UINT32_MAX-1400u;
    signal();
    assert(dongle_playback_defer_scan());
    now+=1100;
    playback_accessory_signal((const int16_t[]){1,-1},1,false);
    assert(dongle_playback_defer_scan());
    playback_game.requested=false;
    assert(dongle_playback_defer_scan()); // The older loud passage expired.
    now+=999;
    playback_accessory_signal((const int16_t[]){1,-1},1,false);
    assert(dongle_playback_defer_scan());
    ++now;
    assert(!dongle_playback_defer_scan()); // Dither cannot renew the normal hold.
}

static void test_normal_scan_pauses_before_first_grant(void) {
    fixture();
    cur_codec=4;
    game_eligible=media_tracker.streaming=false;
    playback_game=(playback_game_t){0};
    now=UINT32_MAX-400u;
    media_tracker.codec_ready_to_send=0;
    playback_accessory_signal((const int16_t[]){4,-4},1,false);
    assert(!dongle_playback_defer_scan());
    signal();
    assert(dongle_playback_defer_scan()); // Before Start, without Game Mode support.
    media_tracker.streaming=true;
    now+=999u;
    assert(dongle_playback_defer_scan()); // Rest across clock wrap.
    ++now;
    playback_accessory_signal((const int16_t[]){1,-1},1,false);
    assert(!dongle_playback_defer_scan()); // Paused Windows player, USB still open.
    // After a quiet passage, fresh music alone must stop discovery again.
    for(unsigned i=0;i<140;++i) {
        now+=100;
        signal();
        media_tracker.codec_ready_to_send=i&1u;
        media_tracker.send_wait_start=now-(i%31);
        assert(dongle_playback_defer_scan());
    }
    media_tracker.codec_ready_to_send=0;
    owned=false;assert(!dongle_playback_defer_scan());
    ++owner_visit;
    owned=true;
    signal();
    assert(dongle_playback_defer_scan());
    playback_released=true;assert(!dongle_playback_defer_scan());
    playback_released=false;
    profile_pending=true;assert(!dongle_playback_defer_scan());
    profile_pending=false;
    call_opened=true;assert(!dongle_playback_defer_scan());
    call_opened=false;
    assert(dongle_playback_defer_scan());
    is_usb_streaming=false;assert(!dongle_playback_defer_scan());
}

static void test_scan_relay_and_route_loss(void) {
    fixture();
    cur_codec=4;
    game_eligible=true;
    media_tracker.streaming=playback_game.requested=true;
    is_usb_streaming=false;
    assert(!dongle_playback_defer_scan());
    phone_active=true;
    assert(dongle_playback_defer_scan()); // Relay is independent of USB audio.
    phone_active=false;
    assert(!dongle_playback_defer_scan());
    is_usb_streaming=true;
    signal();
    playback_game.failed=true;
    assert(dongle_playback_defer_scan()); // Normal audio remains protected.
    playback_game.failed=false;
    game_eligible=false;
    assert(dongle_playback_defer_scan());
    game_eligible=true;
    assert(dongle_playback_defer_scan());
    playback_peer_suspended=true;
    assert(!dongle_playback_defer_scan());
    playback_peer_suspended=false;
    assert(dongle_playback_defer_scan());
    owned=false;
    assert(!dongle_playback_defer_scan());
    playback_game.requested=false;
    now+=1000;
    owned=true;
    assert(!dongle_playback_defer_scan()); // Old session cannot hold the scan on a new owner.
    playback_game.requested=true;
    a2dp_is_connected_flag=false;
    assert(!dongle_playback_defer_scan());
    a2dp_is_connected_flag=true;
    cur_codec=2;
    signal();
    assert(dongle_playback_defer_scan()); // Other USB codecs need airtime too.
}
static void test_program_excludes_dither_and_nonfinite_pcm(void) {
    fixture();atomic_store(&usb_program_stamp,0);
    const float quiet[]={NAN,4.0f/32768.0f,-4.0f/32768.0f,0.0f};
    const int16_t dither[]={4,-4};
    playback_accessory_signal(quiet,2,true);playback_accessory_signal(dither,1,false);
    assert(atomic_load(&usb_signal_stamp)==now+1 && !atomic_load(&usb_program_stamp));
    playback_accessory_signal((const float[]){0,-0.001f},1,true);assert(atomic_load(&usb_program_stamp)==now+1);
    ++now;playback_accessory_signal((const int16_t[]){0,8},1,false);assert(atomic_load(&usb_program_stamp)==now+1);
}
static void test_playback_status_follows_program(void) {
    fixture();atomic_store(&usb_program_stamp,0);
    media_tracker.streaming=true;
    playback_accessory_signal((const int16_t[]){4,-4},1,false);
    assert(!media_session_program_playing()); // Open AVDTP and USB dither.
    now=UINT32_MAX-400u;signal();assert(media_session_program_playing());
    now+=999;assert(media_session_program_playing());
    ++now;assert(!media_session_program_playing()); // Windows kept OUT open through Pause.
    signal();assert(media_session_program_playing());
    media_tracker.streaming=false;assert(!media_session_program_playing());
    media_tracker.streaming=true;phone_opened=true;assert(!media_session_program_playing());
    is_usb_streaming=false;assert(!media_session_program_playing());
    phone_active=true;assert(media_session_program_playing());
    call_opened=true;assert(!media_session_program_playing());
    call_opened=false;phone_active=false;assert(!media_session_program_playing());
}
int main(void) {
    test_wear_at_usb_irq();test_duck_ends_with_admission();
    test_program_excludes_dither_and_nonfinite_pcm();
    test_playback_status_follows_program();
    test_owned_playback_narrows_scanning();
    test_priority_scope();
    test_wear_and_signal();test_cached_startup_presence();test_owner_and_manual_fences();test_conversation_scope();
    test_scan_follows_real_usb_playback();test_normal_scan_pauses_before_first_grant();
    test_game_mode_exit_keeps_latest_hold();
    test_scan_relay_and_route_loss();
    puts("driverless accessory bridge: actual event/poll wiring, scope, signal, manual controls and relay duck passed");
}
