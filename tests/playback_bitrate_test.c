// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "../src/btstack/playback_bitrate.h"
#include "../src/btstack/playback_options.h"
#include "../src/btstack/playback_trace.h"
#include "../src/btstack/playback_adjust.h"
#include "../src/btstack/playback_continuity.h"

enum { AACENC_BITRATE, AACENC_PEAK_BITRATE, AACENC_BITRATEMODE, AACENC_SAMPLERATE };
#define AACENC_OK 0
typedef struct { unsigned inputChannels, frameLength, confSize; uint8_t confBuf[64]; } AACENC_InfoStruct;
static AACENC_InfoStruct aacinf;
static void *handleAAC;
static playback_options_t playback_options;
static playback_bitrate_t playback_bitrate;
static playback_trace_t playback_trace;
static playback_game_t playback_game;
static playback_usb_verification_t usb_game_verification;
static playback_adjust_t playback_adjust;
static uint32_t aaceld_bitrate, bitrate_pressure, bitrate_discontinuities, bitrate_radio_epoch, now;
static struct { atomic_uint epoch; } encoder_job;
static bool control_ready;
static uint32_t session;
static uint32_t aacp_control_session(void) {return session;}
static bool aacp_control_ready(void) {return control_ready;}
static void playback_encoder_invalidate(void) {++encoder_job.epoch;}
#define PB_EVENT(kind,a,b) playback_trace_record(&playback_trace,now*1000u,kind,a,b)
static uint8_t bitrate_input;
static bool bitrate_game_requested, aaceld_variable_allowed;
static uint16_t aaceld_frame_sequence;
static unsigned params[4], sets, initializes, fail_set, fail_init, bad_info, fail_rollback;
static bool a2dp_is_connected_flag, is_usb_streaming, phone_active, call_active, call_opened;
static bool profile_pending, a2dp_connect_pending, mic_prepare_open, mic_recovery_pending;
static bool phone_output_recovery, suspend_recovery_pending, playback_transport_stale;
static bool warm, owned, mic_requested, mic_active;
enum { PLAYBACK_RUNNING, PLAYBACK_SUSPENDING };
static unsigned playback_idle_phase;
typedef struct { bool streaming; uint16_t codec_storage_count,codec_num_frames;
    uint8_t codec_ready_to_send; uint32_t samples_ready,rtp_timestamp,time_audio_data_sent,acc_num_missed_samples,send_wait_start;
    uint64_t sample_debt;
    unsigned audio_timer; } a2dp_media_sending_context_t;
static a2dp_media_sending_context_t media_tracker;
static unsigned cur_codec;
typedef struct { uint32_t epoch, flush_events, last_flush_ms; } bt_hci_radio_diagnostics_t;
enum { RESTART_SUSPEND, RESTART_START, RESTART_PRIMING, RESTART_SUBMITTED, RESTART_CANCELLED };
static struct { uint32_t id, source, phase, since; } manual_restart;
static bool restart_current, packet_current;
static bool playback_restart_current(void) {return restart_current;}
static bool playback_encoder_scope_current(void) {return packet_current;}
static bt_hci_radio_diagnostics_t radio_state;
static bool radio_known, radio_active;
static playback_continuity_t output_continuity;
static bool is_streaming,recovery_reset_encoder;
static unsigned suspend_recovery_timer;
static unsigned warm_reads;
static bool playback_pcm_warm(void) {++warm_reads;return warm;}
static bool aacp_audio_owned(void) {return owned;}
static bool aacp_mic_requested(void) {return mic_requested;}
static bool aacp_mic_active(void) {return mic_active;}
static void playback_usb_verify_cancel(void) {memset(&usb_game_verification,0,sizeof(usb_game_verification));}
static void btstack_run_loop_remove_timer(void *timer) {(void)timer;}
static void playback_idle_reset(void) {playback_idle_phase=PLAYBACK_RUNNING;}
static uint32_t btstack_run_loop_get_time_ms(void) {return now;}
static void bt_hci_radio_active(bool active) {radio_active=active;}
static bool bt_hci_radio_diagnostics(bt_hci_radio_diagnostics_t *out) {*out=radio_state;return radio_known;}
static void dongle_put32(uint8_t *p,uint32_t n) {for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(n>>(8*i));}
static uint32_t get32(const uint8_t *p) {return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static unsigned aacEncoder_SetParam(void *handle,unsigned key,unsigned value) {
    assert(handle==handleAAC && key<4);++sets;
    if(fail_set && sets==fail_set)return 1;
    if(fail_rollback && value==256000)return 1;
    params[key]=value;return 0;
}
static unsigned aacEncoder_GetParam(void *handle,unsigned key) {assert(handle==handleAAC);return params[key];}
static unsigned aacEncEncode(void *handle,void *a,void *b,void *c,void *d) {
    assert(handle==handleAAC && !a && !b && !c && !d);++initializes;
    return fail_init && initializes==fail_init;
}
static unsigned aacEncInfo(void *handle,AACENC_InfoStruct *out) {
    assert(handle==handleAAC);*out=aacinf;
    if(bad_info && initializes==bad_info)out->confBuf[0]^=1;
    return 0;
}
#include "playback_bitrate.inc"

static void fixture(bool variable,uint32_t ceiling) {
    memset(&playback_trace,0,sizeof(playback_trace));
    memset(&playback_game,0,sizeof(playback_game));
    memset(&usb_game_verification,0,sizeof(usb_game_verification));
    memset(&playback_adjust,0,sizeof(playback_adjust));
    aacinf=(AACENC_InfoStruct){.inputChannels=2,.frameLength=480,.confSize=4,.confBuf={0xf8,0xe6,0x50,0}};
    handleAAC=(void *)1;playback_options=(playback_options_t){.codec=3,.rate_mode=variable};
    aaceld_variable_allowed=true;
    aaceld_bitrate=ceiling;playback_bitrate_reset(&playback_bitrate,ceiling,variable);
    params[AACENC_BITRATE]=params[AACENC_PEAK_BITRATE]=ceiling;
    params[AACENC_BITRATEMODE]=variable?5:0;params[AACENC_SAMPLERATE]=48000;
    sets=initializes=fail_set=fail_init=bad_info=fail_rollback=0;
    bitrate_pressure=bitrate_discontinuities=bitrate_radio_epoch=now=0;
    bitrate_input=0;bitrate_game_requested=false;
    a2dp_is_connected_flag=is_usb_streaming=warm=owned=true;
    phone_active=call_active=call_opened=profile_pending=a2dp_connect_pending=false;
    mic_prepare_open=mic_recovery_pending=mic_requested=mic_active=false;
    phone_output_recovery=suspend_recovery_pending=playback_transport_stale=false;
    playback_idle_phase=PLAYBACK_RUNNING;cur_codec=4;
    media_tracker=(a2dp_media_sending_context_t){.streaming=true,.samples_ready=960,.rtp_timestamp=123456};
    aaceld_frame_sequence=1999;
    radio_state=(bt_hci_radio_diagnostics_t){.epoch=7};radio_known=true;radio_active=false;
    memset(&manual_restart,0,sizeof manual_restart);
    restart_current=packet_current=true;
}
static void ready(void) {
    playback_bitrate_poll(now);++now;playback_bitrate_poll(now);
    now+=3000;playback_bitrate_poll(now);
    assert(playback_bitrate.active && !playback_bitrate.frozen);
}
static void window(uint32_t flushes,uint32_t pressure) {
    now+=1000;radio_state.flush_events+=flushes;bitrate_pressure+=pressure;playback_bitrate_poll(now);
}
static void game_ready(void) {
    fixture(false,255200);
    playback_game.requested=playback_game.changed=playback_game.low_latency_confirmed=true;
    playback_game.phase=GAME_CONFIRMED;playback_game.target=60;
    ready();
}
static void game_packet(uint32_t wait_us,uint32_t gap_us) {
    if (wait_us>20000u) ++bitrate_pressure;
    playback_bitrate_game_packet(wait_us,gap_us);
}
static void test_game_transport_episodes(void) {
    game_ready();
    game_packet(31000,40065);window(0,0); // Recorded mild event.
    game_packet(44000,54695);window(0,0); // Recorded near miss, no flush or drop.
    assert(playback_bitrate.current==255200 && playback_bitrate.target==255200 && playback_bitrate.bad_windows==1);
    game_packet(0,10000); // Nominal ELD packet rearms the counter.
    for(unsigned i=0;i<30;++i)window(0,0);
    assert(!playback_bitrate.bad_windows);
    game_packet(44000,54695);window(0,0);
    assert(playback_bitrate.target==255200 && playback_bitrate.bad_windows==1);

    // Replay the severe observation twice. Whether a 1 s observation cuts through them is immaterial.
    for(unsigned crossed=0;crossed<=1;++crossed) {
        game_ready();
        bitrate_pressure=playback_bitrate.last_pressure=UINT32_MAX;
        uint32_t start=now;
        now=start+940;game_packet(44000,54695);
        now=start+960;game_packet(0,10000);
        if(crossed) { now=start+1000;playback_bitrate_poll(now); }
        now=start+(crossed?1050:990);game_packet(44000,54695);
        now=start+(crossed?2000:1000);playback_bitrate_poll(now);
        assert(playback_bitrate.target==220000 && !playback_bitrate.urgent);
        assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.changes==1);
        // Still in the same late burst. Raw pressure and a coincident flush cannot charge it again.
        game_packet(44000,54695);game_packet(44000,54695);window(1,0);
        assert(playback_bitrate.target==220000 && !playback_bitrate.bad_windows);
        game_packet(0,10000);
        for(unsigned i=0;i<29;++i)window(0,0);
        assert(playback_bitrate.target==220000);
        window(0,0);assert(playback_bitrate.target==255200);
    }
    // One uninterrupted cluster cannot make two strikes by spanning an observation boundary.
    game_ready();
    now+=950;game_packet(44000,54695);
    now+=50;playback_bitrate_poll(now);
    now+=60;game_packet(44000,54695);
    now+=60;game_packet(44000,54695);
    now+=880;playback_bitrate_poll(now);
    assert(playback_bitrate.target==255200 && playback_bitrate.bad_windows==1);
    game_packet(44000,54695);window(0,0); // Still stalled a full second later.
    assert(playback_bitrate.target==220000);
    game_ready();
    now=playback_bitrate.window_since=UINT32_MAX-500u;
    game_packet(44000,54695);now+=600u;game_packet(44000,54695);
    assert(playback_bitrate.near_episodes==1);
    now+=400u;game_packet(44000,54695);playback_bitrate_poll(now);
    assert(playback_bitrate.target==220000);
    // Without a can-send wait, a delayed source alone is insufficient.
    game_ready();
    for(unsigned sec=0;sec<4;++sec) {
        game_packet(0,10000);game_packet(0,54695);
        game_packet(0,10000);game_packet(1000,54695);window(0,0);
    }
    assert(playback_bitrate.target==255200 && !playback_bitrate.bad_windows);
    // A corroborated late send still counts when its gap exceeds the target. Restart drops its evidence.
    game_ready();game_packet(52000,63000);
    assert(playback_bitrate.near_episodes==1 && !playback_bitrate.urgent);
    playback_transport_stale=true;playback_bitrate_poll(++now);
    assert(playback_bitrate.frozen && !playback_bitrate.near_episodes && !playback_bitrate.bad_windows);
    playback_transport_stale=false;ready();game_packet(44000,54695);window(0,0);
    assert(playback_bitrate.target==255200 && playback_bitrate.bad_windows==1);
}
static void test_game_transport_episode_scope(void) {
    game_ready();
    game_packet(44000,54695);window(0,0);
    playback_game.requested=false;playback_game.phase=GAME_OFF;playback_bitrate_poll(++now);
    assert(!playback_bitrate.bad_windows && !playback_bitrate.near_latched);
    for(unsigned sec=0;sec<8;++sec) {game_packet(0,10000);game_packet(44000,54695);window(0,0);}
    assert(playback_bitrate.target==255200 && !playback_bitrate.bad_windows);

    game_ready();game_packet(44000,54695);
    ++radio_state.epoch;playback_bitrate_poll(++now); // Before the strike is consumed.
    assert(playback_bitrate.frozen && !playback_bitrate.near_episodes);
    game_packet(44000,54695);assert(!playback_bitrate.near_episodes);
    ready();
    owned=false;game_packet(44000,54695);assert(!playback_bitrate.near_episodes);
    owned=true;usb_game_verification.needed=true;
    game_packet(44000,54695);assert(!playback_bitrate.near_episodes);
    usb_game_verification.needed=false;phone_active=true;is_usb_streaming=false;
    ready();game_packet(44000,54695);assert(!playback_bitrate.near_episodes);
    phone_active=false;is_usb_streaming=true;ready();
    for(unsigned i=0;i<300;++i){game_packet(0,10000);game_packet(44000,54695);}
    assert(playback_bitrate.near_episodes==2); // Saturates even before the next poll.
    now+=3000;playback_bitrate_poll(now);
    assert(!playback_bitrate.near_episodes && !playback_bitrate.bad_windows && playback_bitrate.target==255200);
}
static void test_live_updates_and_queued_old_units(void) {
    fixture(false,256000);ready();window(1,0);assert(playback_bitrate.target==256000);
    window(1,0);assert(playback_bitrate.target==220000 && playback_bitrate.current==256000);
    media_tracker.codec_storage_count=648;
    assert(playback_bitrate_apply(&media_tracker) && !sets); // Already queued AUs retain their original ceiling.
    media_tracker.codec_storage_count=0;
    assert(playback_bitrate_apply(&media_tracker));
    assert(playback_bitrate.current==220000 && playback_bitrate.changes==1 && initializes==1);
    assert(handleAAC==(void *)1 && params[AACENC_PEAK_BITRATE]==220000 && aacinf.frameLength==480);
    assert(aaceld_frame_sequence==1999 && media_tracker.rtp_timestamp==123456 && media_tracker.samples_ready==960);
    assert(playback_eld_au_ceiling(220000,false)==276 && playback_eld_au_ceiling(150400,false)==189);
    assert(playback_eld_au_ceiling(128000,true)==160);
    window(3,0);assert(playback_bitrate.target==192000);assert(playback_bitrate_apply(&media_tracker));
    window(3,0);assert(playback_bitrate.target==174000);assert(playback_bitrate_apply(&media_tracker));
    window(3,0);assert(playback_bitrate.target==128000);assert(playback_bitrate_apply(&media_tracker));
    for(unsigned i=0;i<10;++i)window(4,5);
    assert(playback_bitrate.current==128000 && playback_bitrate.target==128000 && playback_bitrate.changes==4);
    for(unsigned i=0;i<29;++i)window(0,0);
    assert(playback_bitrate.target==128000);
    window(0,0);assert(playback_bitrate.target==174000);assert(playback_bitrate_apply(&media_tracker));
    assert(playback_bitrate.current==174000);
}
static void test_vbr_limits_freezes_and_pressure_without_radio_queries(void) {
    fixture(true,173600);ready();window(3,0);assert(playback_bitrate.target==128000);
    mic_requested=true;assert(playback_bitrate_apply(&media_tracker) && !sets);
    playback_bitrate_poll(++now);assert(playback_bitrate.frozen && !radio_active && playback_bitrate.target==173600);
    mic_requested=false;ready(); // The live ACL remains known even if all optional RF queries are unsupported.
    window(0,2);window(0,2);assert(playback_bitrate.target==128000);
    assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.current==128000);
    for(unsigned i=0;i<30;++i)window(0,0);
    assert(playback_bitrate.target==173600);assert(playback_bitrate_apply(&media_tracker));
    assert(playback_options.rate_mode==1 && playback_options.bitrate==0 && aaceld_bitrate==173600);
    playback_game.phase=GAME_PENDING;playback_bitrate_poll(++now);assert(playback_bitrate.frozen);
    playback_game.phase=GAME_CONFIRMED;ready();
    ++playback_trace.stats[TRACE_ACTIVE_ZERO];playback_bitrate_poll(++now);assert(playback_bitrate.frozen);
    ready();window(3,0);++playback_trace.stats[TRACE_ACTIVE_DROP];
    assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.current==173600);
    playback_bitrate_poll(++now);assert(playback_bitrate.target==173600);
    owned=false;playback_bitrate_poll(++now);assert(!radio_active && !playback_bitrate.active);
}
static void test_errors_rollback_and_cap_validation(void) {
    fixture(false,256000);
    assert(playback_eld_rate_update(256000,256800)==1 && !sets);
    assert(playback_eld_rate_update(256000,127200)==1 && !sets);
    assert(playback_eld_rate_update(256000,256000)==0 && !sets);
    fail_set=2;assert(playback_eld_rate_update(256000,192000)==1);
    assert(params[AACENC_BITRATE]==256000 && params[AACENC_PEAK_BITRATE]==256000);
    fixture(false,256000);fail_init=1;assert(playback_eld_rate_update(256000,192000)==1);
    assert(params[AACENC_PEAK_BITRATE]==256000 && initializes==2);
    fixture(false,256000);bad_info=1;assert(playback_eld_rate_update(256000,192000)==1);
    assert(params[AACENC_PEAK_BITRATE]==256000 && aacinf.confBuf[0]==0xf8);
    fixture(false,256000);fail_init=1;fail_rollback=1;
    assert(playback_eld_rate_update(256000,192000)==-1);
    fixture(true,173600);assert(playback_eld_rate_update(173600,174000)==1 && !sets);
    assert(playback_eld_rate_update(173600,160001)==1 && !sets);
    fixture(false,256000);ready();window(3,0);fail_set=1;
    assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.fault && playback_bitrate.errors==1);
    unsigned before=sets;for(unsigned i=0;i<20;++i){window(4,4);assert(playback_bitrate_apply(&media_tracker));}
    assert(sets==before && playback_bitrate.current==256000);
}
static void test_jitter_wrap_pause_reconnect_and_read_only_snapshot(void) {
    fixture(false,220000);now=UINT32_MAX-2000u;ready();
    for(unsigned i=0;i<60;++i){now+=17;playback_bitrate_poll(now);}
    assert(playback_bitrate.current==220000 && !playback_bitrate.frozen);
    radio_state.flush_events=UINT32_MAX;playback_bitrate.last_flushes=UINT32_MAX;
    window(1,0);window(1,0);assert(playback_bitrate.target==192000);
    is_usb_streaming=false;playback_bitrate_poll(++now);assert(!playback_bitrate.active && playback_bitrate.target==220000);
    is_usb_streaming=true;ready();window(3,0);assert(playback_bitrate_apply(&media_tracker));
    ++radio_state.epoch;playback_bitrate_poll(++now);assert(playback_bitrate.frozen && playback_bitrate.current==192000);
    uint8_t out[64];playback_bitrate_t before=playback_bitrate;
    assert(!dongle_playback_adaptive_snapshot(NULL,64) && !dongle_playback_adaptive_snapshot(out,63));
    assert(dongle_playback_adaptive_snapshot(out,64)==64 && out[0]==1 && get32(out+4)==192000 && get32(out+8)==220000);
    assert(!memcmp(&before,&playback_bitrate,sizeof(before)));
    cur_codec=1;assert(dongle_playback_adaptive_snapshot(out,64)==64 && get32(out+4)==0 && get32(out+8)==0 && !(out[1]&1));
    fixture(false,128000);ready();for(unsigned i=0;i<12;++i)window(5,5);
    assert(playback_bitrate.target==128000 && !sets);
    assert(sizeof(playback_bitrate_t)<=64);
}
static void test_repeated_radio_recovery_can_lower_but_pcm_starvation_cannot(void) {
    fixture(false,256000);ready();
    for(unsigned i=0;i<8;++i) {
        unsigned before=sets;
        now+=200;++radio_state.flush_events;
        playback_bitrate_transport_stalled(); // The sender/200-ms timeout captures pressure before stopping.
        assert(playback_bitrate.urgent);
        a2dp_demo_timer_stop(&media_tracker); // Execute the actual recovery stop, including streaming=false.
        ++playback_trace.stats[TRACE_RECOVERIES];
        playback_bitrate_poll(now);
        assert(playback_bitrate.frozen && playback_bitrate.urgent);
        assert(playback_bitrate_apply(&media_tracker) && sets==before);
        media_tracker.streaming=true;warm=false;
        assert(playback_bitrate_apply(&media_tracker) && sets==before);
        warm=true;media_tracker.codec_storage_count=20;
        assert(playback_bitrate_apply(&media_tracker) && sets==before);
        media_tracker.codec_storage_count=0;
        assert(playback_bitrate_apply(&media_tracker));
        assert(sets>before && !playback_bitrate.urgent);
        if(playback_bitrate.current==128000)break;
    }
    assert(playback_bitrate.current==128000 && playback_bitrate.changes==4);
    fixture(false,256000);ready();
    for(unsigned i=0;i<50;++i) {
        now+=200;++playback_trace.stats[TRACE_ACTIVE_ZERO];++playback_trace.stats[TRACE_RECOVERIES];
        bitrate_pressure+=2;playback_bitrate_poll(now);assert(playback_bitrate_apply(&media_tracker));
    }
    assert(playback_bitrate.current==256000 && !playback_bitrate.urgent && !sets);
    bool *blocked[]={&mic_prepare_open,&mic_recovery_pending,&playback_game.restore_failed};
    for(unsigned i=0;i<sizeof(blocked)/sizeof(blocked[0]);++i) {
        *blocked[i]=true;++radio_state.flush_events;++playback_trace.stats[TRACE_RECOVERIES];
        playback_bitrate_poll(++now);assert(!playback_bitrate.urgent);
        *blocked[i]=false;ready();
    }
    playback_bitrate_transport_stalled();playback_bitrate_poll(++now);assert(playback_bitrate.urgent);
    mic_requested=true;playback_bitrate_poll(++now);
    assert(!playback_bitrate.urgent && playback_bitrate_apply(&media_tracker) && !sets);
    mic_requested=false;ready();playback_bitrate_transport_stalled();assert(playback_bitrate.urgent);
    playback_game.requested=true;playback_game.phase=GAME_PENDING;playback_bitrate_poll(++now);
    assert(!playback_bitrate.urgent && playback_bitrate_apply(&media_tracker) && !sets);
    playback_game.phase=GAME_CONFIRMED;ready();playback_bitrate_transport_stalled();assert(playback_bitrate.urgent);
    is_usb_streaming=false;phone_active=true;playback_bitrate_poll(++now);assert(!playback_bitrate.urgent);
    ready();playback_bitrate_transport_stalled();assert(playback_bitrate.urgent);
    ++radio_state.epoch;playback_bitrate_poll(++now);
    assert(!playback_bitrate.urgent && playback_bitrate.target==256000);
    radio_known=false;playback_bitrate_transport_stalled();assert(!playback_bitrate.urgent);
}
static void test_automatic_suspend_keeps_only_the_current_grants_flush(void) {
    enum { QUICK, LONG, ACK_FIRST, WRAP, NO_FLUSH, OLD_FLUSH, SHORT_WAIT, RETRY,
           MANUAL, RELAY, COLD, MIC, REPLACED, NEW_LINK, LOST_AFTER_ACK, CANCELLED };
    for (unsigned scenario=QUICK; scenario<=CANCELLED; ++scenario) {
        fixture(scenario==ACK_FIRST,255200);ready();
        if (scenario==WRAP) now=UINT32_MAX-40;
        // PC captures: 81 ms wait, 7 flushes before a 145 ms ACK. Then
        // 47 ms wait, 2 flushes, 60 ms ACK with no additional USB loss.
        bool longer=scenario==LONG;
        manual_restart.source=scenario==RELAY?2:1;
        manual_restart.id=scenario==MANUAL?8:0;
        manual_restart.phase=RESTART_SUSPEND;
        manual_restart.since=now;
        media_tracker.codec_storage_count=340;
        media_tracker.codec_ready_to_send=scenario==RETRY?2:1;
        media_tracker.send_wait_start=now-(longer?81u:scenario==SHORT_WAIT?20u:47u);
        ++playback_trace.stats[TRACE_RECOVERIES];
        playback_trace.stats[TRACE_ACTIVE_DROP]+=longer?3972:4834;
        if (scenario==OLD_FLUSH) {
            ++radio_state.flush_events;
            radio_state.last_flush_ms=media_tracker.send_wait_start-1;
        }
        playback_bitrate_poll(now+1);
        if (scenario!=NO_FLUSH && scenario!=OLD_FLUSH) {
            radio_state.flush_events+=longer?7u:2u;
            radio_state.last_flush_ms=now+(longer?114u:36u);
        }
        if (longer) playback_trace.stats[TRACE_ACTIVE_DROP]+=4128;
        now+=longer?145:60;
        if (scenario!=ACK_FIRST) playback_bitrate_poll(now-1);
        if (scenario==MIC) mic_requested=true;
        if (scenario==REPLACED) packet_current=false;
        if (scenario==NEW_LINK) ++radio_state.epoch;
        if (scenario==COLD) warm=false;
        playback_bitrate_suspend();
        a2dp_demo_timer_stop(&media_tracker);
        manual_restart.phase=RESTART_START;
        playback_bitrate_poll(++now);
        assert(!sets && playback_bitrate.current==255200);
        if (scenario>=NO_FLUSH && scenario<=NEW_LINK) {
            assert(!playback_bitrate.urgent && playback_bitrate.target==255200);
            continue;
        }
        assert(playback_bitrate.urgent && playback_bitrate.restart_bound);
        manual_restart.phase=RESTART_PRIMING;
        media_tracker.streaming=true;warm=false;
        playback_bitrate_poll(++now);
        assert(playback_bitrate_apply(&media_tracker) && !sets);
        warm=true;
        if (scenario==LOST_AFTER_ACK) restart_current=false;
        if (scenario==CANCELLED) manual_restart.phase=RESTART_CANCELLED;
        playback_bitrate_poll(++now);
        assert(playback_bitrate_apply(&media_tracker) && playback_bitrate_apply(&media_tracker));
        bool apply=scenario<=WRAP;
        assert(playback_bitrate.current==(apply?220000u:255200u) && playback_bitrate.changes==apply);
        assert(!playback_bitrate.urgent && !playback_bitrate.restart_bound);
    }
}
static void test_sparse_losses_accumulate_and_recovery_requires_truly_clean_windows(void) {
    fixture(false,256000);ready();
    window(1,0);assert(playback_bitrate.target==256000 && playback_bitrate.bad_windows==1);
    for(unsigned i=0;i<7;++i)window(0,0);
    assert(playback_bitrate.bad_windows==1 && playback_bitrate.target==256000);
    window(1,0);assert(playback_bitrate.target==220000);
    assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.current==220000);
    for(unsigned i=0;i<29;++i)window(0,0);
    assert(playback_bitrate.target==220000);
    for(unsigned i=0;i<60;++i)window(0,1); // A weak but recurring stall is not clean recovery.
    assert(playback_bitrate.target==220000 && playback_bitrate.changes==1);
    for(unsigned i=0;i<29;++i)window(0,0);
    assert(playback_bitrate.target==220000);
    window(0,0);assert(playback_bitrate.target==256000);
    assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.current==256000);

    window(1,0);
    for(unsigned i=0;i<29;++i)window(0,0);
    assert(playback_bitrate.bad_windows==1);
    window(0,0);assert(!playback_bitrate.bad_windows);
    window(1,0);assert(playback_bitrate.target==256000 && playback_bitrate.bad_windows==1);
    mic_requested=true;playback_bitrate_poll(++now);
    mic_requested=false;ready();window(1,0);
    assert(playback_bitrate.target==256000 && playback_bitrate.bad_windows==1); // No stale strike across a freeze.

    fixture(false,256000);now=UINT32_MAX-4500u;ready();window(1,0);
    for(unsigned i=0;i<9;++i)window(0,0);
    window(1,0);assert(playback_bitrate.target==220000);
    assert(playback_bitrate_apply(&media_tracker));
    for(unsigned i=0;i<29;++i)window(0,0);
    assert(playback_bitrate.target==220000);
    window(0,0);assert(playback_bitrate.target==256000);
    assert(sizeof(playback_bitrate_t)<=64); // The sensitivity correction needs no additional state.
}
static void test_effective_cbr_ceiling_and_fixed_only_permission(void) {
    const uint8_t variable_config[]={0x4c,0,0,0,1,0x80,0,0x80,0,0x84,0,0x83,0xe8,0};
    playback_options_t requested={3,0,256000};
    uint32_t ceiling=playback_options_eld_rate(variable_config,sizeof(variable_config),requested);
    assert(ceiling==255200 && playback_eld_au_ceiling(ceiling,false)*800u<=256000);
    fixture(false,ceiling);playback_options=requested;ready();
    const uint32_t down[]={220000,192000,174000,128000};
    for (unsigned i=0;i<sizeof(down)/sizeof(*down);++i) {
        window(3,0);assert(playback_bitrate.target==down[i]);
        assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.current==down[i]);
        assert(playback_eld_au_ceiling(playback_bitrate.current,false)*800u<=256000);
    }
    const uint32_t up[]={174000,192000,220000,255200};
    for (unsigned i=0;i<sizeof(up)/sizeof(*up);++i) {
        for (unsigned second=0;second<30;++second) window(0,0);
        assert(playback_bitrate.target==up[i]);
        assert(playback_bitrate_apply(&media_tracker) && playback_bitrate.current==up[i]);
        assert(playback_bitrate.current<=255200 && playback_options.bitrate==256000 && !playback_options.rate_mode);
    }
    uint8_t snapshot[64];assert(dongle_playback_adaptive_snapshot(snapshot,sizeof(snapshot))==64);
    assert(get32(snapshot+4)==255200 && get32(snapshot+8)==255200 && !(snapshot[1]&8));

    playback_bitrate_transport_stalled();
    assert(playback_bitrate.urgent && playback_bitrate.target==220000);
    aaceld_variable_allowed=false; // A released/replaced session cannot retain a live lower target.
    playback_bitrate_poll(++now);
    assert(!playback_bitrate.urgent && playback_bitrate.target==255200);
    unsigned before=sets;
    assert(!playback_bitrate_eligible() && playback_eld_rate_update(255200,220000)==1 && sets==before);
    playback_bitrate_transport_stalled();assert(!playback_bitrate.urgent);
    playback_transport_stale=true;++radio_state.flush_events;playback_bitrate_poll(++now);
    assert(!playback_bitrate.urgent && playback_bitrate.target==255200 && sets==before);

    uint8_t fixed_config[14];memcpy(fixed_config,variable_config,sizeof(fixed_config));fixed_config[11]&=0x7f;
    ceiling=playback_options_eld_rate(fixed_config,sizeof(fixed_config),requested);
    assert(ceiling==256000);
    playback_bitrate_reset(&playback_bitrate,ceiling,false);aaceld_bitrate=ceiling;
    playback_transport_stale=false;params[AACENC_BITRATE]=params[AACENC_PEAK_BITRATE]=ceiling;
    for(unsigned i=0;i<40;++i)window(3,3);
    assert(playback_bitrate.frozen && !playback_bitrate.active && !playback_bitrate.urgent);
    assert(playback_bitrate.current==256000 && playback_bitrate.target==256000);
    assert(playback_bitrate_apply(&media_tracker) && sets==before);
}
static void test_selected_credit_gaps_require_continuous_eld(void) {
    fixture(false,256000);
    aaceld_variable_allowed=false; // The read-only event also covers a fixed-rate-only peer.
    session=8;control_ready=true;now=200;
    dongle_playback_airpods_credits(0,1);
    unsigned reads=warm_reads;
    for(unsigned i=0;i<100;++i)dongle_playback_airpods_credits(10,1);
    dongle_playback_airpods_credits(39,4);
    assert(warm_reads==reads); // Ordinary credits do not take the PCM lock.
    dongle_playback_airpods_credits(40,2);
    assert(playback_trace.count==1 && playback_trace.events[0].a==40);
    for(unsigned state=0;state<7;++state) {
        switch(state) {
        case 0: owned=false;break;
        case 1: control_ready=false;break;
        case 2: is_usb_streaming=false;break;
        case 3: cur_codec=2;break;
        case 4: call_opened=true;break;
        case 5: playback_game.waiting_tx=true;break;
        case 6: warm=false;break;
        }
        dongle_playback_airpods_credits(70,7);
        owned=control_ready=is_usb_streaming=warm=true;
        cur_codec=4;call_opened=playback_game.waiting_tx=false;
        dongle_playback_airpods_credits(70,7); // First report after re-arming is a baseline.
        assert(playback_trace.count==1);
    }
    // No intervening report during stop/start, AACP reconnect or buffer transition.
    playback_encoder_invalidate();dongle_playback_airpods_credits(70,7);
    ++session;dongle_playback_airpods_credits(70,7);
    ++playback_game.sent_since;dongle_playback_airpods_credits(70,7);
    assert(playback_trace.count==1);
    now+=70;dongle_playback_airpods_credits(70,7);
    playback_trace_event_t event=playback_trace.events[1];
    assert(playback_trace.count==2 && event.kind==TRACE_CREDIT_GAP && event.us==now*1000u);
    assert(event.a==70 && event.b==7);
}
int main(void) {
    test_game_transport_episodes();
    test_game_transport_episode_scope();
    test_selected_credit_gaps_require_continuous_eld();
    test_live_updates_and_queued_old_units();
    test_vbr_limits_freezes_and_pressure_without_radio_queries();
    test_errors_rollback_and_cap_validation();
    test_jitter_wrap_pause_reconnect_and_read_only_snapshot();
    test_repeated_radio_recovery_can_lower_but_pcm_starvation_cannot();
    test_automatic_suspend_keeps_only_the_current_grants_flush();
    test_sparse_losses_accumulate_and_recovery_requires_truly_clean_windows();
    test_effective_cbr_ceiling_and_fixed_only_permission();
    puts("live ELD bitrate: bounded pressure response, slow recovery, freezes, encoder rollback and read-only diagnostics passed");
}
