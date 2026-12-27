// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include "../src/btstack/a2dp_priority.h"
static unsigned priority_starts,priority_suspends,priority_closes,priority_at_local_start,priority_at_peer_accept,peer_accepts;
void bt_hci_priority_transition(enum priority_reason reason) {
    if(reason==PRIORITY_START)++priority_starts;
    if(reason==PRIORITY_SUSPEND)++priority_suspends;
    if(reason==PRIORITY_CLOSE)++priority_closes;
}
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "../src/tinyusb/dongle_protocol.h"
#define AVDTP_SI_SUSPEND 2
#include "playback_restart_state.inc"
static bool playback_restart_poll(uint32_t time);
static bool playback_restart_transport_current(void);
static bool playback_restart_current(void);
static bool playback_restart_automatic(void);
#include "../src/btstack/playback_pcm.h"
#include "../src/btstack/playback_eld.h"
#include "../src/btstack/playback_continuity.h"
static playback_continuity_t output_continuity;
#include "../src/btstack/playback_options.h"
static playback_options_t playback_options;
#include "../src/btstack/playback_adjust.h"
#include "../src/btstack/playback_usb_clock.h"
#include "../src/btstack/phone_clock.h"
static playback_usb_clock_t usb_clock;
static uint32_t usb_recovery_drops;
static uint32_t media_last_sent_us,packet_oldest_us;
static bool playback_transport_stale;
static playback_adjust_t playback_adjust;

#define ERROR_CODE_SUCCESS 0
#define PLAYBACK_IDLE_MS 1000u
#define PLAYBACK_TRANSITION_MS 3000u
#define SUSPEND_RECOVERY_TIMEOUT_MS 3000u
#define AVDTP_SI_START 1
#define AVDTP_SI_ACCEPT_START 3
#define AVDTP_SI_OPEN 4
#define AVDTP_SI_SET_CONFIGURATION 5
#define AVDTP_SI_ABORT 6
#define AVDTP_SI_CLOSE 7
#define AVDTP_SI_DISCOVER 8
#define AVDTP_SI_GET_CAPABILITIES 9
#define AVDTP_SI_GET_ALL_CAPABILITIES 10
enum { PLAYBACK_RUNNING, PLAYBACK_SUSPENDING, PLAYBACK_SUSPENDED, PLAYBACK_STARTING, PLAYBACK_CLAIMING };
static uint8_t playback_idle_phase, cur_codec = 4;
static struct {
    uint32_t session, revision;
    uint16_t cid;
    uint8_t seid, peer[6];
    bool active;
} playback_claim;
#include "playback_transport_state.inc"
static bool playback_idle_counting, phone_opened, phone_active, phone_buffer_started;
static bool playback_peer_suspended;
static uint32_t usb_playback_revision, playback_peer_suspend_revision;
static atomic_uint usb_signal_stamp, usb_program_stamp;
static bool reconnect_automatic;
static bool call_active, call_opened, call_capture;
static bool phone_output_recovery;
static uint16_t phone_output_recovery_cid;
static uint32_t phone_output_recovery_since;
static uint8_t phone_output_recovery_peer[6], cur_active_device[6], selected_peer[6];
static phone_clock_t phone_clock;
static unsigned phone_resampler, acc_num_simples=480;
static void btstack_resample_init(void *resampler,unsigned channels) {(void)resampler;assert(channels==2);}
static const uint8_t *get_device_addr(void) {return selected_peer;}
static bool peer_address_valid(const uint8_t *peer) {return peer && peer[0];}
void bridge_phone_stop(void);
void bridge_call_stop(void);
static unsigned phone_yields;
static void phone_sink_yield(void) {++phone_yields;bridge_phone_stop();}
static void phone_sink_pause_for_call(void) {phone_sink_yield();}
static void avdtp_source_establish_stream(void) {}
static bool is_usb_streaming, is_streaming, a2dp_is_connected_flag, finish_scan_avdtp_codec;
static bool profile_pending, a2dp_connect_pending;
static bool recovery_reset_encoder, suspend_recovery_pending, mic_requested, mic_active;
static bool mic_recovery_pending, mic_recovery_started;
static bool mic_prepare_open;
static bool audio_owned=true, call_in_progress;
static bool aacp_audio_owned(void) {return audio_owned;}
static bool phone_call_active(void) {return call_in_progress;}
static unsigned buffer_cancels, usb_pauses, phone_pauses, usb_pause_cancels;
#ifdef USB_GAME_VERIFICATION_TEST
static void verification_test_buffer_cancel(void);
#endif
static void aacp_receive_buffer_cancel(void) {
    ++buffer_cancels;
#ifdef USB_GAME_VERIFICATION_TEST
    verification_test_buffer_cancel();
#endif
}
#define USB_MEDIA_PAUSE_ONLY 7
#define AVRCP_OPERATION_ID_PAUSE 0x46
static bool usb_media_enqueue(unsigned command) {assert(command==USB_MEDIA_PAUSE_ONLY);++usb_pauses;return true;}
static void phone_sink_pause_for_takeover(void) {++phone_pauses;}
static void usb_media_cancel_pause(void) {++usb_pause_cancels;}
enum {AVDTP_STREAM_ENDPOINT_OPENED=7,AVDTP_STREAM_ENDPOINT_STREAMING};
enum {AVDTP_INITIATOR_STREAM_CONFIG_IDLE=0,AVDTP_INITIATOR_W4_ANSWER=7};
static bool packet_reserved;
static bool hci_is_packet_buffer_reserved(void) {return packet_reserved;}
typedef struct { unsigned l2cap_media_cid,state,start_stream,suspend_stream,initiator_config_state,abort_stream,close_stream; } test_endpoint_t;
bool dongle_playback_auto_standby(const uint8_t peer[6]);
uint32_t dongle_playback_return_signal(const uint8_t peer[6],uint32_t now);
static void aacp_route_avdtp_event(uint8_t stage,uint8_t status) {(void)stage;(void)status;}
static test_endpoint_t endpoint;
static struct { test_endpoint_t *local_stream_endpoint; } sc={&endpoint};
static uint16_t mic_recovery_cid;
static uint32_t mic_recovery_revision;
static uint32_t playback_idle_since, playback_idle_transition_since, now;
static uint32_t control_session;
static bool control_ready, reconnect_auto_intent, playback_released;
static uint32_t claim_revision, claim_since;
static unsigned claim_cancels;
static uint8_t claim_peer[6], claim_stage;
static bool claim_known, claim_pending;
typedef struct {uint32_t revision,age_ms,nonce;uint8_t flags,stage,action;} aacp_routing_state_t;
static inline bool aacp_control_ready(void) {return control_ready;}
static inline bool aacp_secure_control_peer(const uint8_t peer[6]) {return control_ready && !memcmp(peer,selected_peer,6);}
static inline uint32_t aacp_control_session(void) {return control_session;}
static inline bool aacp_takeover_pending(const uint8_t *peer) {
    return peer && claim_pending && !memcmp(peer,claim_peer,6) && (uint32_t)(now-claim_since)<10000u;
}
static inline aacp_routing_state_t aacp_routing_state(void) {
    bool pending=aacp_takeover_pending(claim_peer);
    return (aacp_routing_state_t){claim_revision,pending?now-claim_since:0,0,
        (claim_known?1u:0u)|(audio_owned?2u:0u)|(pending?4u:0u),claim_stage,0};
}
static inline void aacp_routing_override(void) {
    ++claim_cancels;claim_pending=false;claim_stage=0;
    if(!++claim_revision)++claim_revision;
}
static unsigned suspends, starts, closes, resets;
static uint8_t suspend_error, start_error;
static bool encoder_ready = true;
static bool game_eligible;
static playback_game_t playback_game;
static bool playback_game_eligible(void) { return game_eligible; }
static struct { unsigned recoveries, pcm_drops; } playback_metrics;
static void *handleAAC = (void *)1;
static struct { unsigned deferred_size; atomic_uint epoch; } encoder_job;
static void playback_encoder_invalidate(void) {atomic_fetch_add(&encoder_job.epoch,1);}
static bool restart_worker_busy;
static bool playback_encoder_busy(void) {return restart_worker_busy;}
static uint32_t ownership_epoch;
static uint32_t usb_mic_generation;
static uint32_t usb_mic_request_generation(void) {return usb_mic_generation;}
static uint32_t aacp_audio_ownership_epoch(void) {return ownership_epoch;}
static uint32_t aaceld_bitrate = 256000;
static uint32_t actual_bitrate = 220000;
static uint16_t pcm_frame_samples = 480, active_slot_count = 16;
static unsigned audio_timer_interval = 10;
static playback_pcm_t playback_pcm;
static uint32_t audio_slot_capacity(void) {return pcm_frame_samples*active_slot_count;}
static unsigned playback_pcm_lock;
typedef struct timer { bool active; void *context; } btstack_timer_source_t;
static btstack_timer_source_t suspend_recovery_timer;
typedef struct {
    uint16_t avdtp_cid;
    uint8_t local_seid;
    int max_media_payload_size;
    unsigned codec_num_frames, codec_storage_count;
    uint32_t time_audio_data_sent, samples_ready, acc_num_missed_samples, send_wait_start, rtp_timestamp;
    uint16_t usb_trim_credit;
    uint64_t sample_debt;
    bool codec_ready_to_send, streaming, sent_valid, usb_due;
    btstack_timer_source_t audio_timer;
} a2dp_media_sending_context_t;
static a2dp_media_sending_context_t media_tracker;
#if AIRPODS_USB_ELD_RTP_RESTART
static uint16_t aaceld_frame_sequence;
static unsigned rtp_resets;
#define PB_EVENT(kind,a,b) ((void)++rtp_resets)
#ifdef PLAYBACK_SDK_RTP
extern void rtp_sdk_test_open_channel(uint16_t, uint8_t, uint16_t);
extern bool rtp_sdk_test_restart(uint16_t, uint8_t, uint16_t);
extern uint16_t rtp_sdk_test_next_sequence(void);
#define playback_rtp_restart rtp_sdk_test_restart
#else
static bool playback_rtp_restart(uint16_t cid, uint8_t seid, uint16_t media) {
    return cid==10 && seid==5 && media==0x40 && endpoint.state==AVDTP_STREAM_ENDPOINT_STREAMING;
}
#endif
#endif
#ifdef USB_GAME_VERIFICATION_TEST
static playback_usb_verification_t usb_game_verification;
static bool playback_usb_verify_scope(bool activity);
static void playback_usb_verify_cancel(void);
static void playback_usb_verify_started(a2dp_media_sending_context_t *context);
static bool playback_usb_verify_poll(uint32_t time);
static void playback_usb_verify_sent(void);
#else
static void playback_usb_verify_cancel(void) {}
static void playback_usb_verify_started(a2dp_media_sending_context_t *context) {(void)context;}
#endif
static void critical_section_enter_blocking(void *p) { (void)p; }
static void critical_section_exit(void *p) { (void)p; }
static uint32_t btstack_run_loop_get_time_ms(void) {return now;}
static void btstack_run_loop_remove_timer(btstack_timer_source_t *t) { t->active = false; }
static void btstack_run_loop_set_timer(btstack_timer_source_t *t, unsigned delay) { (void)t; (void)delay; }
static void btstack_run_loop_add_timer(btstack_timer_source_t *t) { t->active = true; }
static void btstack_run_loop_set_timer_context(btstack_timer_source_t *t, void *context) { t->context = context; }
static void btstack_run_loop_set_timer_handler(btstack_timer_source_t *t, void (*handler)(btstack_timer_source_t *)) { (void)t; (void)handler; }
static void avdtp_audio_timeout_handler(btstack_timer_source_t *t) { (void)t; }
static int media_mtu=986, sbc_frame_bytes=118, sdk_sbc_frame_bytes;
static int avdtp_max_media_payload_size(unsigned cid, unsigned seid) { assert(cid == 10 && seid == 5); return media_mtu; }
static int btstack_sbc_encoder_sbc_buffer_length(void) {return sdk_sbc_frame_bytes;}
static void aacp_disconnect(void) { }
static unsigned a2dp_source_disconnect(unsigned cid) { assert(cid == 10); ++closes; return 0; }
static unsigned avdtp_source_suspend(unsigned cid, unsigned seid) { assert(cid == 10 && seid == 5); ++suspends; return suspend_error; }
static unsigned avdtp_source_start_stream(unsigned cid, unsigned seid) {
    assert(cid==10 && seid==5);
    priority_at_local_start=priority_starts;
    ++starts;
    return start_error;
}
static unsigned start_rejections;
static void avdtp_start_stream_reject(unsigned cid,unsigned seid) {
    assert(cid==media_tracker.avdtp_cid && seid==media_tracker.local_seid);++start_rejections;
}
static void avdtp_start_stream_accept(unsigned cid,unsigned seid) {
    assert(cid==10 && seid==5);
    priority_at_peer_accept=priority_starts;
    ++peer_accepts;
}
static bool aaceld_encoder_init(void) {
    ++resets;
    handleAAC=encoder_ready?(void *)1:NULL;
    return encoder_ready;
}
static bool usb_mic_requested(void) { return mic_requested; }
static unsigned volume_ownership_losses;
static void bluetooth_volume_ownership_lost(void) { ++volume_ownership_losses; }
static bool aacp_mic_requested(void) { return mic_requested || call_capture; }
static bool aacp_mic_active(void) { return mic_active; }
void dongle_playback_ownership_changed(bool owned);
static bool two_hosts, mic_draining, standby_drain, controls_uncertain;
static bool gain_swipe_enabled;
static bool aacp_gain_swipe_idle_enabled(void) {return gain_swipe_enabled;}
static uint32_t controls_epoch;
static uint32_t aacp_media_controls_epoch(void) {return controls_epoch;}
static bool aacp_mic_standby_drain(void) {return standby_drain && !aacp_mic_requested();}
static bool aacp_shared_media_route(void) { return two_hosts; }
static bool aacp_media_controls_owned(void) { return audio_owned && !claim_pending && !controls_uncertain; }
static unsigned rejected_yields;
static bool aacp_yield_rejected_start(const uint8_t peer[6], bool repair) {
    if (!audio_owned || !two_hosts || !aacp_secure_control_peer(peer) || claim_pending ||
        mic_draining || mic_active != repair) return false;
    ++rejected_yields;
    mic_active=false;
    audio_owned=false;
    ++ownership_epoch;
    dongle_playback_ownership_changed(false);
    return true;
}
static uint8_t avdtp_subevent_signaling_accept_get_local_seid(const uint8_t *p) { return *p; }
static bool local_accept = true;
static uint8_t avdtp_subevent_signaling_accept_get_is_initiator(const uint8_t *p) {(void)p;return local_accept;}
static void set_led_mode_on(void) { }
bool bridge_phone_recovering(void);
#include "playback_idle.inc"
#include "../src/btstack/playback_trace.h"
static playback_trace_t recovery_trace;
static bool queue_known;
static unsigned queue_samples;
typedef struct { uint32_t flush_events; } bt_hci_radio_diagnostics_t;
typedef struct { uint32_t blocked, committed, pending_ms; bool pending; } hci_transport_cyw43_stats_t;
static bool bt_hci_radio_diagnostics(bt_hci_radio_diagnostics_t *link) {
    link->flush_events=65539; return true;
}
static void hci_transport_cyw43_get_stats(hci_transport_cyw43_stats_t *bus) {
    *bus=(hci_transport_cyw43_stats_t){.blocked=65538,.committed=65541,.pending_ms=20000,.pending=true};
}
static bool bt_hci_playback_queue(uint32_t *slots, uint32_t *age_ms) {
    if (!queue_known) return false;
    assert(!suspends);
    ++queue_samples;
    *slots=0x00080800u;
    *age_ms=158;
    return true;
}
#undef PB_EVENT
#define PB_EVENT(kind,a,b) playback_trace_record(&recovery_trace,now*1000u,kind,a,b)
static void playback_bitrate_suspend(void) {}
#include "playback_restart.inc"
static uint16_t avdtp_subevent_signaling_reject_get_avdtp_cid(const uint8_t *p) {return p[3];}
static uint8_t avdtp_subevent_signaling_reject_get_local_seid(const uint8_t *p) {return p[5];}
static uint8_t avdtp_subevent_signaling_reject_get_is_initiator(const uint8_t *p) {return p[6];}
static uint8_t avdtp_subevent_signaling_reject_get_signal_identifier(const uint8_t *p) {return p[7];}
#include "playback_reject.inc"

static void accept(unsigned signal, uint8_t seid) {
    const uint8_t *packet = &seid;
    // BTstack changes its endpoint state before delivering the local signalling callback.
    if (seid == media_tracker.local_seid) {
        if (signal == AVDTP_SI_SUSPEND) endpoint.state = AVDTP_STREAM_ENDPOINT_OPENED;
        if (signal == AVDTP_SI_START) endpoint.state = AVDTP_STREAM_ENDPOINT_STREAMING;
    }
    switch (signal) {
#include "playback_accept.inc"
        default: assert(false);
    }
}
static void fixture(void) {
    memset(&recovery_trace,0,sizeof(recovery_trace));
#if AIRPODS_USB_ELD_RTP_RESTART
    rtp_resets=0;
    aaceld_frame_sequence=41;
    retained_usb.media_cid=0;
#ifdef PLAYBACK_SDK_RTP
    rtp_sdk_test_open_channel(10,5,41);
#endif
#endif
    memset(&manual_restart,0,sizeof manual_restart);
    restart_worker_busy=false;
    local_accept=true;
    playback_idle_reset();
    memset(&playback_claim,0,sizeof playback_claim);
    memset(&owned_start,0,sizeof owned_start);
    memset(&shared_pause,0,sizeof shared_pause);
    gain_swipe_enabled=false;
    atomic_store(&usb_signal_stamp,0);
    mic_prepare_open=mic_recovery_pending=mic_recovery_started=false;
    two_hosts=mic_draining=standby_drain=controls_uncertain=false;rejected_yields=0;
    endpoint.abort_stream=endpoint.close_stream=endpoint.start_stream=endpoint.suspend_stream=endpoint.initiator_config_state=0;
    memset(&media_tracker, 0, sizeof(media_tracker));
    media_tracker.avdtp_cid = 10; media_tracker.local_seid = 5;
    media_tracker.rtp_timestamp = 40*480;
    media_tracker.streaming = is_streaming = a2dp_is_connected_flag = finish_scan_avdtp_codec = true;
    media_tracker.audio_timer.active = true;
    assert(playback_pcm_reset(&playback_pcm, 7680, false));
    playback_pcm.primed_on_wire = true;
    now = suspends = starts = closes = resets = 0;
    suspend_error = start_error = 0; encoder_ready = true; handleAAC=(void *)1;
    recovery_reset_encoder = suspend_recovery_pending = false;
    profile_pending = a2dp_connect_pending = false;
    is_usb_streaming = phone_opened = phone_active = mic_requested = mic_active = false;
    call_active = call_opened = call_capture = false;
    audio_owned=true;call_in_progress=false;endpoint.l2cap_media_cid=0x40;endpoint.state=AVDTP_STREAM_ENDPOINT_STREAMING;
    buffer_cancels=usb_pauses=phone_pauses=usb_pause_cancels=0;
    playback_peer_suspended=false;
    usb_playback_revision=playback_peer_suspend_revision=0;
    phone_yields=0;
    phone_output_recovery=false;
    for(unsigned i=0;i<6;++i)selected_peer[i]=cur_active_device[i]=(uint8_t)(i+1);
    memcpy(claim_peer,selected_peer,6);
    control_session=claim_revision=1;control_ready=true;
    reconnect_auto_intent=playback_released=claim_known=claim_pending=false;
    reconnect_automatic=false;atomic_store(&usb_program_stamp,0);
    claim_since=0;claim_stage=0;claim_cancels=0;
    cur_codec = 4;
    media_mtu=986;sbc_frame_bytes=118;sdk_sbc_frame_bytes=0;
    game_eligible=false; playback_game=(playback_game_t){0};
}
static void suspend_idle(void) {
    unsigned before=priority_suspends;
    playback_idle_poll(now);
    now += 999; playback_idle_poll(now); assert(!suspends);
    ++now; playback_idle_poll(now); assert(suspends == 1);
    assert(is_streaming && media_tracker.streaming && playback_idle_phase == PLAYBACK_SUSPENDING);
    assert(get_a2dp_connected_flag()); // USB availability survives ordinary idle suspension.
    accept(AVDTP_SI_SUSPEND, 6); assert(media_tracker.streaming);
    assert(priority_suspends==before);
    accept(AVDTP_SI_SUSPEND, 5);
    assert(priority_suspends==before+1);
    assert(!is_streaming && !media_tracker.streaming && !media_tracker.audio_timer.active);
    assert(playback_idle_phase == PLAYBACK_SUSPENDED);
    assert(get_a2dp_connected_flag());
}
#if AIRPODS_USB_ELD_RTP_RESTART
static void check_packet_origin(bool reset) {
    assert(rtp_resets==(unsigned)reset);
    assert(media_tracker.rtp_timestamp==(reset ? 0u : 40u*480u));
    assert(aaceld_frame_sequence==(reset ? 1u : 41u));
#ifdef PLAYBACK_SDK_RTP
    assert(rtp_sdk_test_next_sequence()==(reset ? 1u : 41u));
#endif
}
static void retained_usb_needs_a_confirmed_boundary(void) {
    fixture();set_usb_streaming(true);
    playback_idle_poll(now); playback_idle_poll(now+=72000);
    assert(!suspends && !starts);check_packet_origin(false); // Windows kept sending silence.
    set_usb_streaming(false);set_usb_streaming(true);
    playback_idle_poll(++now);assert(!suspends && !starts);check_packet_origin(false);
    for(unsigned path=0;path<6;++path) {
        fixture();
        if(path==1) {
            set_usb_streaming(true);audio_owned=false;dongle_playback_ownership_changed(false);
            assert(suspends==1);accept(AVDTP_SI_SUSPEND,5);
            audio_owned=true;dongle_playback_ownership_changed(true);
        } else {
            suspend_idle();now+=72000;set_usb_streaming(true);
        }
        check_packet_origin(false);
        playback_idle_poll(++now);assert(starts==1);
        accept(AVDTP_SI_START,6);check_packet_origin(false);
        if(path==2) playback_restart_channel_changed(); // recycled CIDs
        if(path==3) mic_requested=true;
        if(path==4) media_tracker.codec_ready_to_send=true;
        if(path==5) { audio_owned=false;dongle_playback_ownership_changed(false); }
        accept(AVDTP_SI_START,5);
        check_packet_origin(path<2);
        assert(!retained_usb.media_cid || !media_tracker.streaming);
    }
}
#endif
static void usb_onset_survives_restart(void) {
    fixture(); suspend_idle();
    unsigned before=priority_starts;
    for(unsigned i=0;i<PLAYBACK_FILTER_TAPS*2;++i)playback_pcm.history[i]=0.5f;
    int16_t onset[960], output[960];
    for (unsigned i = 0; i < 960; ++i) onset[i] = (int16_t)(i + 1);
    set_usb_streaming(true); playback_pcm_push(&playback_pcm, onset, 480);
    playback_idle_poll(++now);
    assert(starts == 1 && resets == 1 && !media_tracker.streaming);
    assert(playback_idle_phase == PLAYBACK_STARTING);
    assert(priority_starts==before+1 && priority_at_local_start==before+1);
    assert(get_a2dp_connected_flag());
    accept(AVDTP_SI_START, 6); assert(!media_tracker.streaming);
    accept(AVDTP_SI_START, 5);
    assert(media_tracker.streaming && is_streaming && playback_idle_phase == PLAYBACK_RUNNING);
    assert(get_a2dp_connected_flag());
    assert(playback_pcm.priming == 4800 && playback_pcm.used == 480);
    // A second Start on the running channel cannot discard the retained onset.
    accept(AVDTP_SI_START, 5);
    assert(playback_pcm.used == 480);
    for(unsigned i=0;i<PLAYBACK_FILTER_TAPS*2;++i)assert(playback_pcm.history[i]==0.0f);
    for (unsigned i = 0; i < 10; ++i) {
        assert(playback_pcm_read(&playback_pcm, output, 480) == 0);
        for (unsigned j = 0; j < 960; ++j) assert(output[j] == 0);
    }
    assert(playback_pcm_read(&playback_pcm, output, 480) == 480);
    assert(memcmp(onset, output, sizeof(onset)) == 0);
}
static void close_and_abort_only_stop_their_own_stream(void) {
    const unsigned signals[] = {AVDTP_SI_CLOSE, AVDTP_SI_ABORT};
    for (unsigned i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        fixture();
        unsigned before = priority_closes;
        accept(signals[i], 6);
        assert(media_tracker.streaming && media_tracker.audio_timer.active && priority_closes == before);
        accept(signals[i], 5);
        assert(!media_tracker.streaming && !media_tracker.audio_timer.active && priority_closes == before + 1);
    }
}

static void peer_start_sets_priority_before_acceptance(void) {
    fixture();
    unsigned before=priority_starts,accepted=peer_accepts;
    accept(AVDTP_SI_ACCEPT_START,6);
    assert(peer_accepts==accepted && priority_starts==before);
    accept(AVDTP_SI_ACCEPT_START,5);
    assert(peer_accepts==accepted+1 && priority_at_peer_accept==before+1);
}

static void fresh_usb_start_reclaims_peer_suspend(void) {
    fixture();set_usb_streaming(true);
    accept(AVDTP_SI_SUSPEND,5);
    assert(!media_tracker.streaming && !is_streaming);
    playback_idle_poll(++now);playback_idle_poll(now+=10000);
    assert(!starts && !closes); // Keep the peer's stop authoritative for this activity.
    int16_t onset[960],output[960];
    for(unsigned i=0;i<960;++i)onset[i]=(int16_t)(i+1);
    // The USB IRQ may publish both edges before main gets another pass.
    set_usb_streaming(false);set_usb_streaming(true);
    playback_pcm_push(&playback_pcm,onset,480);
    playback_idle_poll(++now);
    assert(starts==1 && !media_tracker.streaming && playback_idle_phase==PLAYBACK_STARTING);
    for(unsigned i=0;i<10;++i)playback_idle_poll(++now);
    assert(starts==1 && !closes);
    accept(AVDTP_SI_START,6);assert(!media_tracker.streaming);
    accept(AVDTP_SI_START,5);
    assert(media_tracker.streaming && is_streaming && playback_pcm.used==480);
    assert(playback_pcm.priming==4800);
    for(unsigned i=0;i<10;++i)assert(playback_pcm_read(&playback_pcm,output,480)==0);
    assert(playback_pcm_read(&playback_pcm,output,480)==480);
    assert(!memcmp(onset,output,sizeof(onset)));
    playback_idle_poll(++now);assert(starts==1);

    // A later peer stop wins over a host restart which already happened.
    fixture();set_usb_streaming(true);set_usb_streaming(false);set_usb_streaming(true);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);assert(!starts);
    set_usb_streaming(true);playback_idle_poll(++now);assert(!starts); // Not another edge.
    set_usb_streaming(false);playback_idle_poll(++now);assert(!starts);
    set_usb_streaming(true);playback_idle_poll(++now);assert(starts==1);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
    assert(starts==1 && !media_tracker.streaming); // No repeated Start against the peer.

    // A genuinely idle USB host can start after the peer has already suspended.
    fixture();accept(AVDTP_SI_SUSPEND,5);
    set_usb_streaming(true);playback_idle_poll(++now);assert(starts==1);
    // Revision wrap still denotes a fresh edge.
    fixture();usb_playback_revision=UINT32_MAX;accept(AVDTP_SI_SUSPEND,5);
    set_usb_streaming(true);playback_idle_poll(++now);assert(starts==1);

    // A normal teardown invalidates the latch; never Start a closed/replaced stream.
    fixture();set_usb_streaming(true);accept(AVDTP_SI_SUSPEND,5);
    a2dp_demo_timer_stop(&media_tracker);
    set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
    assert(!starts && !closes);
    // Wrong-SEID signaling does not arm the restart permission.
    fixture();set_usb_streaming(true);accept(AVDTP_SI_SUSPEND,6);
    set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
    assert(media_tracker.streaming && !starts);

    // Missing/rejected admission stays bounded by the existing transition deadline.
    fixture();set_usb_streaming(true);accept(AVDTP_SI_SUSPEND,5);
    set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
    now+=3000;playback_idle_poll(now);assert(closes==1 && starts==1);
    set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
    assert(closes==1 && starts==1 && !finish_scan_avdtp_codec);
    fixture();set_usb_streaming(true);accept(AVDTP_SI_SUSPEND,5);
    set_usb_streaming(false);set_usb_streaming(true);start_error=1;
    playback_idle_poll(++now);assert(closes==1 && starts==1);
    playback_idle_poll(++now);assert(closes==1 && starts==1);
}
static void ownership_loss_is_passive_until_explicit_claim(void) {
    fixture();set_usb_streaming(true);audio_owned=false;
    unsigned losses=volume_ownership_losses;
    output_continuity=(playback_continuity_t){.armed=true,.deficit_us=80000,.last_us=1000};
    dongle_playback_ownership_changed(false);
    assert(volume_ownership_losses==losses+1);
    assert(!output_continuity.armed && !output_continuity.deficit_us);
    assert(!media_tracker.streaming && !is_streaming && suspends==1 && usb_pauses==1);
    assert(get_a2dp_connected_flag()); // The standby dongle keeps its connected USB endpoint.
    accept(AVDTP_SI_SUSPEND,5);assert(playback_idle_phase==PLAYBACK_SUSPENDED);
    for(unsigned i=0;i<100;++i){now+=10;playback_idle_poll(now);}
    set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
    assert(!starts && !closes && suspends==1 && usb_pauses==1);
    assert(get_a2dp_connected_flag());
    audio_owned=true;dongle_playback_ownership_changed(true);playback_idle_poll(++now);
    assert(volume_ownership_losses==losses+1);
    assert(starts==1 && playback_idle_phase==PLAYBACK_STARTING && usb_pause_cancels==1);
    accept(AVDTP_SI_START,5);assert(media_tracker.streaming);
    assert(get_a2dp_connected_flag());

    // Both powered hosts can keep USB packets arriving without an initial claim.
    fixture();a2dp_demo_timer_stop(&media_tracker);audio_owned=false;set_usb_streaming(true);
    for(unsigned i=0;i<100;++i)playback_idle_poll(now+=100);
    assert(!starts && !suspends && !closes);
    audio_owned=true;dongle_playback_ownership_changed(true);playback_idle_poll(++now);
    assert(starts==1);
    // A closed transport cannot be restarted merely by an ownership report.
    fixture();a2dp_demo_timer_stop(&media_tracker);endpoint.l2cap_media_cid=0;
    dongle_playback_ownership_changed(true);set_usb_streaming(true);playback_idle_poll(++now);
    assert(!starts);

    // Ownership loss during Start waits for that command, then stops without encoding.
    fixture();suspend_idle();set_usb_streaming(true);playback_idle_poll(++now);
    audio_owned=false;dongle_playback_ownership_changed(false);
    accept(AVDTP_SI_START,5);
    assert(!media_tracker.streaming && playback_idle_phase==PLAYBACK_SUSPENDING && suspends==2);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);assert(starts==1);
    // Claiming while the old Suspend ACK is pending does not race a second command.
    fixture();set_usb_streaming(true);audio_owned=false;dongle_playback_ownership_changed(false);
    audio_owned=true;dongle_playback_ownership_changed(true);playback_idle_poll(++now);assert(!starts);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);assert(starts==1);

    fixture();set_usb_streaming(true);call_in_progress=true;audio_owned=false;
    dongle_playback_ownership_changed(false);assert(!usb_pauses && !phone_pauses);
    fixture();set_usb_streaming(true);mic_requested=true;audio_owned=false;
    dongle_playback_ownership_changed(false);assert(!usb_pauses && !phone_pauses);
    fixture();phone_active=true;audio_owned=false;
    dongle_playback_ownership_changed(false);assert(phone_pauses==1 && !usb_pauses);
    // An explicit successful same-owner claim resumes a peer-suspended transport.
    fixture();set_usb_streaming(true);accept(AVDTP_SI_SUSPEND,5);
    playback_idle_poll(++now);assert(!starts);
    dongle_playback_ownership_changed(true);playback_idle_poll(++now);assert(starts==1);
}
static void fresh_phone_start_reclaims_only_owned_output(void) {
    fixture();accept(AVDTP_SI_SUSPEND,5);
    assert(bridge_phone_open());
    playback_idle_poll(now+=1000);assert(!starts); // Passive Open cannot reclaim.
    bridge_phone_stop(); // A phone pause has released its input ownership.
    bridge_phone_start_requested();playback_idle_poll(++now);
    assert(starts==1 && phone_opened && playback_idle_phase==PLAYBACK_STARTING);
    bridge_phone_start_requested();playback_idle_poll(++now);assert(starts==1);
    accept(AVDTP_SI_START,5);assert(media_tracker.streaming);

    for(unsigned blocked=0;blocked<8;++blocked) {
        fixture();accept(AVDTP_SI_SUSPEND,5);
        switch(blocked) {
            case 0:audio_owned=false;break;
            case 1:is_usb_streaming=true;break;
            case 2:mic_requested=true;break;
            case 3:call_opened=true;break;
            case 4:profile_pending=true;break;
            case 5:a2dp_connect_pending=true;break;
            case 6:++selected_peer[0];break;
            case 7:mic_active=true;break;
        }
        bridge_phone_start_requested();playback_idle_poll(++now);
        assert(!starts && !phone_opened);
    }
    fixture();accept(AVDTP_SI_SUSPEND,5);
    bridge_phone_start_requested();bridge_phone_stop();playback_idle_poll(++now);
    assert(!starts); // A canceled input leaves no deferred takeover intent.
    for(unsigned cleanup=0;cleanup<2;++cleanup) {
        fixture();accept(AVDTP_SI_SUSPEND,5);
        if(cleanup==0)is_usb_streaming=true;else mic_active=true;
        bridge_phone_start_requested();playback_idle_poll(++now);assert(!starts);
        is_usb_streaming=mic_active=false;
        bridge_phone_start_requested();playback_idle_poll(++now);
        assert(starts==1 && playback_idle_phase==PLAYBACK_STARTING);
    }
    fixture();accept(AVDTP_SI_SUSPEND,5);bridge_phone_start_requested();
    audio_owned=false;dongle_playback_ownership_changed(false);playback_idle_poll(++now);
    assert(!starts && !output_continuity.armed);
}
static void phone_recovery_start(void) {
    fixture(); phone_opened=phone_active=phone_buffer_started=true;
    playback_transport_stale=true;
    assert(!playback_phone_recovery_poll());
    assert(suspends==1 && !media_tracker.streaming && bridge_phone_recovering());
    playback_transport_recover(&media_tracker);
    assert(suspends==1); // One confirmed boundary at a time.
}

static void manual_restart_fixture(bool relay) {
    fixture();
    playback_game=(playback_game_t){.requested=true};
    playback_adjust=(playback_adjust_t){0};
    mic_prepare_open=mic_recovery_pending=false;
    phone_active=phone_opened=phone_buffer_started=relay;
    is_usb_streaming=!relay;
    atomic_store(&usb_program_stamp,now+1);
}

static void manual_restart_verifies_program_on_the_original_input(void) {
    uint8_t out[8];
    for (unsigned relay=0;relay<=1;++relay) {
        manual_restart_fixture(relay);
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED);
        assert(out[1]==RESTART_SUSPEND && out[2]==relay+1 && out[4]==41);
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED && suspends==1);
        assert(dongle_playback_restart_audio(true,42,out)==DONGLE_BUSY);
        assert(media_tracker.streaming && !resets && !closes);
        restart_worker_busy=true;
        accept(AVDTP_SI_SUSPEND,5);
        assert(!media_tracker.streaming && manual_restart.phase==RESTART_START);
        playback_idle_poll(++now);
        assert(!starts && !resets);
        restart_worker_busy=false;
        playback_idle_poll(++now);
        assert(starts==1 && resets==1);
        accept(AVDTP_SI_START,5);
        assert(manual_restart.phase==RESTART_PRIMING && playback_pcm.priming==4800 && media_tracker.streaming);
#if AIRPODS_USB_ELD_RTP_RESTART
        check_packet_origin(!relay);
#endif
        unsigned accepted_epoch=atomic_load(&encoder_job.epoch);
        accept(AVDTP_SI_START,5);
        assert(atomic_load(&encoder_job.epoch)==accepted_epoch && manual_restart.phase==RESTART_PRIMING);
        assert(!relay || (phone_active && bridge_phone_recovering() && playback_pcm.capacity==PHONE_PCM_CAPACITY));
        manual_restart.program=true;playback_restart_program_sent(false);
        manual_restart.program=false;playback_restart_program_sent(true);
        assert(manual_restart.phase==RESTART_PRIMING);
        manual_restart.program=true;playback_restart_program_sent(true);
        assert(dongle_playback_restart_audio(false,41,out)==DONGLE_ACCEPTED && out[1]==RESTART_SUBMITTED);
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED && suspends==1);
        assert(dongle_playback_restart_audio(false,42,out)==DONGLE_STALE && playback_game.requested && !closes);
    }

    for (unsigned reason=0;reason<8;++reason) {
        manual_restart_fixture(true);
        assert(dongle_playback_restart_audio(true,51,out)==DONGLE_ACCEPTED);
        switch(reason) {
            case 0: is_usb_streaming=true;break;
            case 1: ++ownership_epoch;break;
            case 2: ++control_session;break;
            case 3: playback_encoder_invalidate();break; // Mic or input changed and returned.
            case 4: ++endpoint.l2cap_media_cid;break;
            case 5: mic_requested=true;break;
            case 6: local_accept=false;break;
            case 7: ++usb_mic_generation;break; // USB capture opened and closed between polls.
        }
        accept(AVDTP_SI_SUSPEND,5);
        assert(manual_restart.phase==RESTART_CANCELLED && !resets && !starts && !closes);
        if(reason==6) {local_accept=true;accept(AVDTP_SI_SUSPEND,5);}
        assert(!starts && !closes);
    }
    manual_restart_fixture(false);
    suspend_error=1;
    assert(dongle_playback_restart_audio(true,1,out)==DONGLE_ACCEPTED && out[1]==RESTART_UNCONFIRMED);
    assert(media_tracker.streaming && !closes && !resets);
    for (unsigned reason=0;reason<3;++reason) {
        manual_restart_fixture(false);
        assert(dongle_playback_restart_audio(true,1,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);
        encoder_ready=reason!=0;
        start_error=reason==1;
        if(reason==2) ++ownership_epoch;
        playback_idle_poll(++now);
        assert(manual_restart.phase==(reason==2?RESTART_CANCELLED:RESTART_UNCONFIRMED));
        assert(resets==(reason==2?0u:1u) && starts==(reason==1?1u:0u) && !closes);
    }
    manual_restart_fixture(false);
    assert(dongle_playback_restart_audio(true,1,out)==DONGLE_ACCEPTED);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);assert(starts==1);
    now+=3000;atomic_store(&usb_program_stamp,now+1);
    assert(!playback_restart_poll(now) && manual_restart.phase==RESTART_UNCONFIRMED);
    accept(AVDTP_SI_START,5);
    assert(!media_tracker.streaming && !closes && !manual_restart.awaiting);
    manual_restart_fixture(false);
    playback_game.restore_admitting=true;
    assert(dongle_playback_restart_audio(true,1,out)==DONGLE_BUSY && !suspends);
    playback_game=(playback_game_t){.changed=true,.restore_failed=true,.phase=GAME_RESTORING};
    assert(dongle_playback_restart_audio(true,1,out)==DONGLE_ACCEPTED);
    playback_restart_channel_changed(); // Replacement with the same numeric CIDs.
    assert(!playback_restart_poll(now) && !starts && !manual_restart.awaiting && playback_game.restore_failed);
    fixture();
}

static void automatic_usb_restart_confirms_fresh_program(void) {
    for (unsigned failure=0;failure<3;++failure) {
        manual_restart_fixture(false);
        playback_game=(playback_game_t){.target=150};
        playback_transport_recover(&media_tracker);
        assert(!manual_restart.id && manual_restart.phase==RESTART_SUSPEND &&
               playback_restart_blocks_send() && media_tracker.streaming && suspends==1 && !resets);
        playback_transport_recover(&media_tracker);
        assert(suspends==1);
        if (failure==1) {
            ++ownership_epoch;
            accept(AVDTP_SI_SUSPEND,5);
            assert(recovery_trace.count==1 && recovery_trace.events[0].a==USB_RECOVERY_BEGIN);
            assert(manual_restart.phase==RESTART_CANCELLED && !resets && !starts && !closes);
            continue;
        }
        if (failure==2) {
            now+=PLAYBACK_TRANSITION_MS;
            assert(playback_restart_poll(now));
            assert(manual_restart.phase==RESTART_CANCELLED && !resets && !starts && closes==1);
            continue;
        }
        restart_worker_busy=true;
        now+=123;
        accept(AVDTP_SI_SUSPEND,5);
        playback_idle_poll(++now);
        assert(!media_tracker.streaming && !starts && !resets);
        restart_worker_busy=false;
        playback_idle_poll(++now);
        assert(starts==1 && resets==1);
        now+=464;
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && manual_restart.phase==RESTART_PRIMING && !closes);
        playback_restart_program_sent(true);
        assert(manual_restart.phase==RESTART_PRIMING);
        manual_restart.program=true;
        now+=100;
        playback_restart_program_sent(true);
        assert(manual_restart.phase==RESTART_SUBMITTED);
        const unsigned elapsed[]={0,123,125,125,589,689};
        assert(recovery_trace.count==6);
        for (unsigned i=0; i<6; ++i) {
            playback_trace_event_t event=recovery_trace.events[i];
            assert(event.kind==TRACE_USB_RECOVERY_STAGE && event.a==i && event.b==elapsed[i]);
        }
        assert(recovery_trace.restart_ms[USB_RECOVERY_START_DISPATCH-1]==UINT16_MAX);
    }
}
static void automatic_usb_restart_samples_queue_once(void) {
    manual_restart_fixture(false);
    playback_game=(playback_game_t){.target=150};
    queue_known=true;
    playback_transport_recover(&media_tracker);
    playback_transport_recover(&media_tracker);
    assert(queue_samples==1 && suspends==1 && recovery_trace.count==3);
    playback_trace_event_t event=recovery_trace.events[0];
    assert(event.kind==TRACE_USB_RADIO_QUEUE && event.a==0x00080800u && event.b==158);
    assert(recovery_trace.events[1].kind==TRACE_USB_RADIO_BUS &&
           recovery_trace.events[1].a==0x7fff0002 && recovery_trace.events[1].b==0x00030005);
    assert(recovery_trace.events[2].kind==TRACE_USB_RECOVERY_STAGE && recovery_trace.restart_seen);
    manual_restart_fixture(false);
    playback_restart_begin(17,1,now,false);
    assert(suspends==1 && queue_samples==1 && !recovery_trace.count);
    queue_known=false;
}

static void automatic_usb_restart_observes_start(void) {
    enum { WAIT, FREE, EARLY_ACCEPT, NEW_OWNER, MANUAL, WRAP };
    for (unsigned action=WAIT; action<=WRAP; ++action) {
        manual_restart_fixture(false);
        playback_game=(playback_game_t){.target=150};
        uint32_t base=now=action==WRAP ? UINT32_MAX-40u : 8u;
        atomic_store(&usb_program_stamp,now+1);
        endpoint.initiator_config_state=AVDTP_INITIATOR_STREAM_CONFIG_IDLE;
        endpoint.start_stream=0;
        if (action==MANUAL) playback_restart_begin(17,1,now,false);
        else playback_transport_recover(&media_tracker);
        now=base+120;accept(AVDTP_SI_SUSPEND,5);
        now=base+123;playback_idle_poll(now);
        assert(starts==1);
        // Model the same 460 ms Start window with different local waits.
        endpoint.start_stream=1;
        packet_reserved=true;
        now=base+136;playback_idle_poll(now);
        endpoint.start_stream=0;
        now=base+137;playback_idle_poll(now);
        assert(recovery_trace.count==(action==MANUAL ? 0u : 4u));
        if (action==NEW_OWNER) ++ownership_epoch;
        endpoint.initiator_config_state=AVDTP_INITIATOR_W4_ANSWER;
        packet_reserved=action!=FREE;
        now=base+182;playback_idle_poll(now);
        if (action==MANUAL || action==NEW_OWNER) {
            assert(recovery_trace.count==(action==MANUAL ? 0u : 4u));
            continue;
        }
        now=base+183;playback_idle_poll(now);
        now=base+556;packet_reserved=action==EARLY_ACCEPT;playback_idle_poll(now);
        now=base+559;playback_idle_poll(now);
        now=base+583;accept(AVDTP_SI_START,5);
        manual_restart.program=true;
        now=base+700;playback_restart_program_sent(true);
        assert(starts==1 && suspends==1 && recovery_trace.count==(action==EARLY_ACCEPT ? 7u : 8u));
        const uint16_t elapsed[]={120,123,123,583,700,182,
            action==EARLY_ACCEPT ? UINT16_MAX : action==FREE ? 182u : 556u};
        assert(!memcmp(recovery_trace.restart_ms,elapsed,sizeof(elapsed)));
    }
    packet_reserved=false;
    endpoint.initiator_config_state=AVDTP_INITIATOR_STREAM_CONFIG_IDLE;
}
static void automatic_usb_restart_preserves_scan_deferral(void) {
    enum { RESUME, NO_HOLD, PEER_PAUSE, OWNER, SESSION, USB, CHANNEL, MIC, SILENCE, TIMEOUT, MANUAL };
    for (unsigned action=RESUME; action<=MANUAL; ++action) {
        manual_restart_fixture(false);
        playback_game=(playback_game_t){.target=150};
        game_eligible=true;
        now=31;
        media_tracker.codec_ready_to_send=0;
        if (action==NO_HOLD) atomic_store(&usb_program_stamp,0);
        assert(dongle_playback_defer_scan()==(action!=NO_HOLD));
        if (action==MANUAL) {
            uint8_t out[8];
            assert(dongle_playback_restart_audio(true,72,out)==DONGLE_ACCEPTED);
        } else playback_transport_recover(&media_tracker);
        accept(AVDTP_SI_SUSPEND,5);
        assert(playback_peer_suspended && !media_tracker.streaming && manual_restart.phase==RESTART_START);
        if (action==NO_HOLD || action==MANUAL) {
            assert(!dongle_playback_defer_scan());
            continue;
        }
        assert(dongle_playback_defer_scan()); // Local Suspend, still receiving music.
        playback_idle_poll(++now);
        assert(starts==1 && dongle_playback_defer_scan());
        switch (action) {
            case RESUME:
                accept(AVDTP_SI_START,5);
                assert(media_tracker.streaming && !playback_peer_suspended && dongle_playback_defer_scan());
                set_usb_streaming(false);
                break;
            case PEER_PAUSE: local_accept=false;accept(AVDTP_SI_SUSPEND,5);local_accept=true;break;
            case OWNER: ++ownership_epoch;break;
            case SESSION: ++control_session;break;
            case USB: set_usb_streaming(false);set_usb_streaming(true);atomic_store(&usb_program_stamp,now+1);break;
            case CHANNEL: ++endpoint.l2cap_media_cid;break;
            case MIC: ++usb_mic_generation;break;
            case SILENCE: now=1000;break;
            case TIMEOUT: now=manual_restart.since+PLAYBACK_TRANSITION_MS;atomic_store(&usb_program_stamp,now+1);break;
        }
        assert(!dongle_playback_defer_scan());
    }
}

static void automatic_suspend_is_not_queued_twice(void) {
    manual_restart_fixture(false);
    playback_game=(playback_game_t){.target=150};
    playback_transport_recover(&media_tracker);
    assert(suspends==1 && manual_restart.awaiting==AVDTP_SI_SUSPEND);
    audio_owned=false;
    dongle_playback_ownership_changed(false);
    assert(suspends==1 && manual_restart.phase==RESTART_CANCELLED &&
           manual_restart.awaiting==AVDTP_SI_SUSPEND);
    playback_idle_poll(++now);
    assert(suspends==1 && !closes);
    accept(AVDTP_SI_SUSPEND,5);
    assert(suspends==1 && !closes && !manual_restart.awaiting);

    manual_restart_fixture(false);
    playback_transport_recover(&media_tracker);
    ++usb_playback_revision; // Cancel after submission but before its ACK.
    assert(playback_restart_poll(++now));
    playback_idle_poll(++now);
    assert(suspends==1 && !closes && manual_restart.awaiting==AVDTP_SI_SUSPEND);
    accept(AVDTP_SI_SUSPEND,5);
    assert(suspends==1 && !closes && !manual_restart.awaiting);
}

static void cancelled_restart_keeps_its_local_suspend_boundary(void) {
    uint8_t out[8];
    for(unsigned automatic=0;automatic<=1;++automatic) for(unsigned change=0;change<=1;++change)
    for(unsigned timed_out=0;timed_out<=1;++timed_out) {
        if(automatic && timed_out) continue; // Internal restart timeout disconnects immediately.
        manual_restart_fixture(false);
        if(automatic) playback_transport_recover(&media_tracker);
        else assert(dongle_playback_restart_audio(true,72,out)==DONGLE_ACCEPTED);
        assert(manual_restart.phase==RESTART_SUSPEND && suspends==1);
        if(timed_out) {
            now+=PLAYBACK_TRANSITION_MS;
            // The physical Suspend outcome is unknown. Close this transport
            // rather than queuing another command or starting over it.
            assert(playback_restart_poll(now) && closes==1 &&
                   manual_restart.phase==RESTART_CANCELLED && !manual_restart.awaiting);
            continue;
        }
        if(change==0) {
            // Both USB edges can arrive while our recovery SUSPEND is still in flight.
            set_usb_streaming(false);
            set_usb_streaming(true);
        } else ++control_session; // Control can reopen without replacing the media channel.
        playback_idle_poll(++now);
        assert(manual_restart.phase==RESTART_CANCELLED && !starts);
        accept(AVDTP_SI_SUSPEND,5);
        assert(!media_tracker.streaming && !manual_restart.awaiting);
        // This was our own stop: the already resumed USB input needs no third edge.
        assert(playback_idle_phase==PLAYBACK_SUSPENDED && !playback_peer_suspended);
        playback_idle_poll(++now);
        assert(starts==1 && resets==1 && playback_idle_phase==PLAYBACK_STARTING);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && manual_restart.phase==RESTART_CANCELLED);
        assert(!manual_restart.stopped); // The cancelled request never becomes retryable.
    }

    manual_restart_fixture(false);
    playback_transport_recover(&media_tracker);
    set_usb_streaming(false);
    accept(AVDTP_SI_SUSPEND,5);
    playback_idle_poll(++now);
    assert(!starts && !media_tracker.streaming && playback_idle_phase==PLAYBACK_SUSPENDED);
    set_usb_streaming(true);
    playback_idle_poll(++now);
    assert(starts==1); // A cancelled restart cannot manufacture input demand.
}

static void cancelled_restart_returns_its_accepted_stop_to_idle(void) {
    uint8_t out[8];
    for(unsigned kind=0;kind<3;++kind) for(unsigned change=0;change<5;++change) {
        if(!kind && change==4) continue; // Only a manual request can retry a rejected Start.
        manual_restart_fixture(kind==2);
        if(!kind) playback_transport_recover(&media_tracker);
        else assert(dongle_playback_restart_audio(true,72,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);
        if(change>=3) {
            playback_idle_poll(++now);
            assert(starts==1 && manual_restart.awaiting==AVDTP_SI_START);
            if(change==3) {
                ++usb_mic_generation;
                playback_idle_poll(++now);
                assert(starts==1 && manual_restart.phase==RESTART_CANCELLED);
            }
            uint8_t reject[8]={0,0,0,10,0,5,1,AVDTP_SI_START};
            signaling_command_rejected(reject,sizeof reject);
            if(change==4) {
                assert(dongle_playback_restart_audio(true,73,out)==DONGLE_ACCEPTED);
                ++usb_mic_generation;
            }
        } else if(change==0) ++usb_mic_generation; // Capture opened and closed between polls.
        else if(change==1) ++control_session;
        else playback_encoder_invalidate();
        unsigned sent=starts;
        restart_worker_busy=true;
        playback_idle_poll(++now);
        assert(starts==sent && !media_tracker.streaming);
        restart_worker_busy=false;
        playback_idle_poll(++now);
        playback_idle_poll(++now);
        assert(manual_restart.phase==RESTART_CANCELLED && !manual_restart.stopped);
        assert(starts==sent+1 && playback_idle_phase==PLAYBACK_STARTING && !media_tracker.streaming);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && manual_restart.phase==RESTART_CANCELLED && !closes);
    }

    for(unsigned fence=0;fence<6;++fence) {
        manual_restart_fixture(false);
        playback_transport_recover(&media_tracker);
        accept(AVDTP_SI_SUSPEND,5);
        ++control_session;
        switch(fence) {
            case 0: local_accept=false;accept(AVDTP_SI_SUSPEND,5);local_accept=true;break;
            case 1: ++endpoint.l2cap_media_cid;break;
            case 2: playback_restart_channel_changed();break;
            case 3: set_usb_streaming(false);break;
            case 4: audio_owned=false;++ownership_epoch;break;
            case 5: playback_released=true;break;
        }
        for(unsigned i=0;i<5;++i)playback_idle_poll(++now);
        assert(!starts && !media_tracker.streaming && !closes);
        if(fence==0) assert(playback_peer_suspended);
    }
}

static void cancelled_restart_keeps_peer_and_transport_fences(void) {
    for(unsigned change=0;change<6;++change) {
        manual_restart_fixture(false);
        playback_transport_recover(&media_tracker);
        set_usb_streaming(false);set_usb_streaming(true);
        switch(change) {
            case 0:
                local_accept=false;accept(AVDTP_SI_SUSPEND,5);local_accept=true;
                break;
            case 1:
                local_accept=false;accept(AVDTP_SI_START,5);local_accept=true;
                break;
            case 2: ++endpoint.l2cap_media_cid;break;
            case 3: ++selected_peer[0];break;
            case 4: playback_restart_channel_changed();break;
            case 5: cur_codec=2;break;
        }
        accept(AVDTP_SI_SUSPEND,5);
        for(unsigned i=0;i<10;++i)playback_idle_poll(++now);
        assert(!starts && !resets && !media_tracker.streaming && !closes);
        assert(manual_restart.phase==RESTART_CANCELLED);
    }

    manual_restart_fixture(false);
    playback_transport_recover(&media_tracker);
    audio_owned=false;++ownership_epoch;
    accept(AVDTP_SI_SUSPEND,5);
    playback_idle_poll(++now);
    assert(!starts && !media_tracker.streaming && manual_restart.phase==RESTART_CANCELLED);
    audio_owned=true;++ownership_epoch;dongle_playback_ownership_changed(true);
    playback_idle_poll(++now);
    assert(starts==1); // Current authority, never the cancelled request, permits Start.

    manual_restart_fixture(false);
    playback_transport_recover(&media_tracker);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
    assert(starts==1 && manual_restart.awaiting==AVDTP_SI_START);
    set_usb_streaming(false);set_usb_streaming(true);
    ++endpoint.l2cap_media_cid;
    accept(AVDTP_SI_START,5);
    assert(manual_restart.phase==RESTART_CANCELLED && !manual_restart.awaiting && !media_tracker.streaming);
}

static void cancelled_start_fixture(unsigned kind) {
    manual_restart_fixture(false);
    uint8_t out[8];
    if(!kind) playback_transport_recover(&media_tracker);
    else assert(dongle_playback_restart_audio(true,73,out)==DONGLE_ACCEPTED);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
    assert(starts==1 && manual_restart.awaiting==AVDTP_SI_START);
    if(kind==2) {
        now+=PLAYBACK_TRANSITION_MS;
        assert(!playback_restart_poll(now) && manual_restart.phase==RESTART_UNCONFIRMED);
    }
    set_usb_streaming(false);set_usb_streaming(true);
}

static void cancelled_restart_reconciles_its_accepted_start(void) {
    for(unsigned kind=0;kind<3;++kind) {
        cancelled_start_fixture(kind);
        if(kind<2) {
            playback_idle_poll(++now);
            assert(starts==1 && manual_restart.awaiting==AVDTP_SI_START && !closes);
        }
        accept(AVDTP_SI_START,5);
        assert(manual_restart.phase==RESTART_CANCELLED && !media_tracker.streaming);
        assert(manual_restart.reconciling && playback_restart_blocks_send());
        playback_idle_poll(++now);
        // The SDK silently drops START while its endpoint is already STREAMING.
        // Reconcile the accepted old Start with a confirmed local stop first.
        assert(starts==1 && suspends==2 && !closes);
        assert(playback_idle_phase==PLAYBACK_SUSPENDING);
        accept(AVDTP_SI_SUSPEND,5);
        assert(!manual_restart.reconciling && !playback_restart_blocks_send());
        playback_idle_poll(++now);
        assert(starts==2 && !closes && !media_tracker.streaming);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && manual_restart.phase==RESTART_CANCELLED);
    }
    for(unsigned kind=0;kind<2;++kind) {
        cancelled_start_fixture(kind);
        now=manual_restart.since+PLAYBACK_TRANSITION_MS-1;
        playback_idle_poll(now);
        assert(starts==1 && !closes && !media_tracker.streaming);
        playback_idle_poll(++now);
        assert(starts==1 && closes==1 && !manual_restart.awaiting);
    }
}

static void cancelled_start_cleanup_preserves_peer_intent(void) {
    for(unsigned before=0;before<=1;++before) for(unsigned usb_edge=0;usb_edge<=1;++usb_edge) {
        cancelled_start_fixture(0);
        if(before) {local_accept=false;accept(AVDTP_SI_SUSPEND,5);local_accept=true;}
        accept(AVDTP_SI_START,5);
        if(!before) {local_accept=false;accept(AVDTP_SI_SUSPEND,5);local_accept=true;}
        uint32_t peer_revision=playback_peer_suspend_revision;
        // This case still has a physical local stop waiting for a grant.
        endpoint.suspend_stream=1;
        playback_idle_poll(++now);
        assert(starts==1 && !media_tracker.streaming && manual_restart.reconciling);
        if(usb_edge) {set_usb_streaming(false);set_usb_streaming(true);}
        playback_idle_poll(++now);
        assert(starts==1); // No Start until the queued local stop has completed.
        endpoint.suspend_stream=0;
        accept(AVDTP_SI_SUSPEND,5);
        assert(!manual_restart.reconciling && playback_peer_suspended);
        assert(playback_peer_suspend_revision==peer_revision);
        playback_idle_poll(++now);
        assert(starts==(usb_edge ? 2u : 1u) && !media_tracker.streaming && !closes);
        if(!usb_edge) {
            set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
            assert(starts==2);
        }
    }
    // A newer peer Start already running our sender wins over either local reply.
    for (unsigned rejected=0;rejected<2;++rejected) {
        cancelled_start_fixture(0);
        local_accept=false;accept(AVDTP_SI_START,5);local_accept=true;
        assert(media_tracker.streaming);
        unsigned before=priority_suspends;
        if (rejected) {
            uint8_t reject[8]={0,0,0,10,0,5,1,AVDTP_SI_START};
            signaling_command_rejected(reject,sizeof reject);
        } else accept(AVDTP_SI_START,5);
        playback_idle_poll(++now);
        assert(priority_suspends==before);
        assert(media_tracker.streaming && !manual_restart.reconciling && suspends==1 && starts==1);
    }

    // A peer Start during cleanup becomes fresh intent after the local stop completes.
    cancelled_start_fixture(0);accept(AVDTP_SI_START,5);
    local_accept=false;accept(AVDTP_SI_START,5);local_accept=true;
    playback_idle_poll(++now);assert(starts==1 && playback_restart_blocks_send());
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
    assert(starts==2 && !playback_peer_suspended && !closes);
}

#ifdef PLAYBACK_SDK_CROSSED
extern void avdtp_crossed_peer(bool start, bool sent);
extern void avdtp_crossed_complete(void);
#endif

// For a matching peer command the SDK may retire the local command without
// emitting a second accept. Exercise the two orders around its send grant.
static void crossed_restart_retires_only_an_idle_local_command(void) {
    for (unsigned kind=0;kind<3;++kind) for (unsigned sent=0;sent<2;++sent) {
        bool start=kind==1;
        if (kind==2) {
            cancelled_start_fixture(0);
            accept(AVDTP_SI_START,5); // Local cleanup must also preserve the peer pause.
            assert(manual_restart.reconciling);
        } else {
            manual_restart_fixture(false);
            playback_transport_recover(&media_tracker);
            if (start) {accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);}
        }
        uint8_t signal=start ? AVDTP_SI_START : AVDTP_SI_SUSPEND;
        assert(manual_restart.awaiting==signal);
        endpoint.start_stream=start && !sent;
        endpoint.suspend_stream=!start && !sent;
        endpoint.initiator_config_state=sent;
#ifdef PLAYBACK_SDK_CROSSED
        avdtp_crossed_peer(start,sent);
#endif
        local_accept=false;accept(signal,5);local_accept=true;
        playback_idle_poll(++now);
        assert(manual_restart.awaiting==signal && !closes);
#ifdef PLAYBACK_SDK_CROSSED
        avdtp_crossed_complete();
#endif
        endpoint.start_stream=endpoint.suspend_stream=endpoint.initiator_config_state=0;
        playback_idle_poll(++now);
        assert(!manual_restart.awaiting && !manual_restart.reconciling && !closes);
        assert(media_tracker.streaming==start && playback_peer_suspended==!start);
        now+=PLAYBACK_TRANSITION_MS;playback_idle_poll(now);
        assert(!closes && media_tracker.streaming==start);
        if (start) {local_accept=false;accept(AVDTP_SI_SUSPEND,5);local_accept=true;}
        unsigned previous_starts=starts, previous_stops=suspends;
        set_usb_streaming(false);set_usb_streaming(true);
        playback_idle_poll(++now);assert(starts==previous_starts+1);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && suspends==previous_stops && !closes);
    }
    // A genuinely outstanding response still owns its original deadline.
    manual_restart_fixture(false);playback_transport_recover(&media_tracker);
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
    endpoint.initiator_config_state=1;
    local_accept=false;accept(AVDTP_SI_START,5);local_accept=true;
    now=manual_restart.since+PLAYBACK_TRANSITION_MS-1;playback_idle_poll(now);
    assert(!closes && manual_restart.awaiting==AVDTP_SI_START);
    playback_idle_poll(++now);assert(closes==1 && !manual_restart.awaiting);
    endpoint.initiator_config_state=0;
}

static void cancelled_start_cleanup_is_bounded_and_transport_scoped(void) {
    for(unsigned failure=0;failure<5;++failure) {
        cancelled_start_fixture(0);
        if(failure==0) suspend_error=1;
        accept(AVDTP_SI_START,5);
        if(failure==1) assert(playback_restart_signal(AVDTP_SI_SUSPEND,true,false));
        if(failure==2) {now+=PLAYBACK_TRANSITION_MS;playback_idle_poll(now);}
        if(failure==3) {
            // Media release stops the old sender before a replacement is established.
            playback_restart_channel_changed();a2dp_demo_timer_stop(&media_tracker);
            ++endpoint.l2cap_media_cid;
            now+=PLAYBACK_TRANSITION_MS;playback_idle_poll(now);
        }
        if(failure==4) {
            ++endpoint.l2cap_media_cid; // Identity fence also retires its own deadline.
            now+=PLAYBACK_TRANSITION_MS;playback_idle_poll(now);
        }
        assert(!manual_restart.reconciling && !manual_restart.awaiting);
        assert(closes==(failure>=3 ? 0u : 1u) && starts==1);
    }
    cancelled_start_fixture(0);accept(AVDTP_SI_START,5);
    audio_owned=false;++ownership_epoch;
    accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
    assert(starts==1 && !media_tracker.streaming && !closes);
    audio_owned=true;++ownership_epoch;dongle_playback_ownership_changed(true);
    playback_idle_poll(++now);assert(starts==2);
}

static void late_start_before_input_change_requires_a_new_stop(void) {
    uint8_t out[8];
    for (unsigned relay=0;relay<=1;++relay) for (unsigned retry=0;retry<=1;++retry) {
        manual_restart_fixture(relay);
        game_eligible=true;
        playback_game=(playback_game_t){.target=150,.phase=GAME_OFF};
        assert(dongle_playback_restart_audio(true,72,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
        now+=PLAYBACK_TRANSITION_MS;
        assert(!playback_restart_poll(now) && manual_restart.phase==RESTART_UNCONFIRMED);
        accept(AVDTP_SI_START,5);
        playback_idle_poll(++now);
        assert(!media_tracker.streaming && endpoint.state==AVDTP_STREAM_ENDPOINT_STREAMING);
        assert(!manual_restart.awaiting && starts==1 && suspends==1);
        if (retry) {
            atomic_store(&usb_program_stamp,now+1);
            assert(dongle_playback_restart_audio(true,73,out)==DONGLE_ACCEPTED);
        }
        // The input changes after the late ACK, possibly before the retry's first poll.
        if (relay) {bridge_phone_stop();bridge_phone_start_requested();}
        else {set_usb_streaming(false);set_usb_streaming(true);}
        playback_idle_poll(++now);
        assert(manual_restart.reconciling && starts==1 && suspends==2 && !media_tracker.streaming);
        accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
        assert(starts==2 && !manual_restart.reconciling && !media_tracker.streaming);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && manual_restart.phase==RESTART_CANCELLED && !closes);
    }
}

static void manual_restart_reconciles_only_its_own_stop(void) {
    uint8_t out[8];
    for (unsigned relay=0;relay<=1;++relay) {
        manual_restart_fixture(relay);
        assert(dongle_playback_restart_audio(true,1,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);
        now=190; // A rest in the music changes no USB, phone, owner, or microphone generation.
        playback_idle_poll(now);
        assert(starts==1 && manual_restart.phase==RESTART_START);
        accept(AVDTP_SI_START,5);
        manual_restart.program=true;playback_restart_program_sent(true);
        assert(manual_restart.phase==RESTART_SUBMITTED && media_tracker.streaming && !closes);

        for(unsigned late=0;late<=1;++late) {
            manual_restart_fixture(relay);
            assert(dongle_playback_restart_audio(true,2,out)==DONGLE_ACCEPTED);
            accept(AVDTP_SI_SUSPEND,5);
            unsigned before=priority_suspends;
            start_error=late?0:1;playback_idle_poll(++now);
            if(late) {
                now+=PLAYBACK_TRANSITION_MS;assert(!playback_restart_poll(now));
                endpoint.initiator_config_state=1;
                assert(dongle_playback_restart_audio(true,3,out)==DONGLE_BUSY);
                endpoint.initiator_config_state=AVDTP_INITIATOR_STREAM_CONFIG_IDLE;
                accept(AVDTP_SI_START,5);
            }
            assert(manual_restart.phase==RESTART_UNCONFIRMED && !media_tracker.streaming && !closes);
            assert(priority_suspends==before+!late);
            if(relay) assert(bridge_phone_recovering());
            atomic_store(&usb_program_stamp,now+1);
            assert(dongle_playback_restart_audio(true,2,out)==DONGLE_ACCEPTED && out[1]==RESTART_UNCONFIRMED);
            assert(dongle_playback_restart_audio(true,3,out)==DONGLE_ACCEPTED && out[1]==RESTART_START);
            assert(dongle_playback_restart_audio(true,3,out)==DONGLE_ACCEPTED && suspends==1 && starts==1);
            start_error=0;playback_idle_poll(++now);
            if(late) assert(starts==1 && resets==1);
            else {assert(starts==2 && !media_tracker.streaming);accept(AVDTP_SI_START,5);}
            assert(manual_restart.phase==RESTART_PRIMING && media_tracker.streaming && !closes);
            manual_restart.program=true;playback_restart_program_sent(true);
            assert(manual_restart.phase==RESTART_SUBMITTED && playback_game.requested);
        }

        for(unsigned reason=0;reason<5;++reason) {
            manual_restart_fixture(relay);
            assert(dongle_playback_restart_audio(true,4,out)==DONGLE_ACCEPTED);
            accept(AVDTP_SI_SUSPEND,5);start_error=1;playback_idle_poll(++now);
            assert(manual_restart.phase==RESTART_UNCONFIRMED);
            switch(reason) {
                case 0: ++ownership_epoch;break;
                case 1: playback_restart_channel_changed();break;
                case 2: now+=RESTART_RETRY_WINDOW_MS;break;
                case 3: local_accept=false;accept(AVDTP_SI_SUSPEND,5);break;
                case 4:
                    assert(dongle_playback_restart_audio(true,5,out)==DONGLE_ACCEPTED);
                    playback_idle_poll(++now);assert(manual_restart.phase==RESTART_UNCONFIRMED);
                    break;
            }
            atomic_store(&usb_program_stamp,now+1);
            assert(dongle_playback_restart_audio(true,6,out)==DONGLE_BUSY);
            assert(suspends==1 && starts==(reason==4?2u:1u) && !closes && !media_tracker.streaming);
            if(relay) assert(!bridge_phone_recovering());
        }
        for(unsigned reset_failed=0;reset_failed<=1;++reset_failed) {
            manual_restart_fixture(relay);
            assert(dongle_playback_restart_audio(true,12,out)==DONGLE_ACCEPTED);
            accept(AVDTP_SI_SUSPEND,5);
            unsigned before=priority_suspends;
            encoder_ready=!reset_failed;playback_idle_poll(++now);
            if(reset_failed) assert(!handleAAC && !starts);
            else {
                uint8_t reject[8]={0,0,0,10,0,5,1,AVDTP_SI_START};
                signaling_command_rejected(reject,sizeof reject);
            }
            assert(manual_restart.phase==RESTART_UNCONFIRMED && !media_tracker.streaming && !closes);
            assert(priority_suspends==before+!reset_failed);
            encoder_ready=true;
            assert(dongle_playback_restart_audio(true,13,out)==DONGLE_ACCEPTED);
            playback_idle_poll(++now);assert(handleAAC && suspends==1 && starts==(reset_failed?1u:2u));
            accept(AVDTP_SI_START,5);assert(manual_restart.phase==RESTART_PRIMING && media_tracker.streaming);
        }
        manual_restart_fixture(relay);
        assert(dongle_playback_restart_audio(true,7,out)==DONGLE_ACCEPTED);
        now+=PLAYBACK_TRANSITION_MS;
        assert(playback_restart_poll(now) && closes==1 &&
               manual_restart.phase==RESTART_CANCELLED && !manual_restart.awaiting);
        accept(AVDTP_SI_SUSPEND,5); // Local stop acknowledgement arrived after timeout.
        assert(manual_restart.phase==RESTART_CANCELLED && !media_tracker.streaming && !starts);
    }
    manual_restart_fixture(false);
    now=200;
    assert(dongle_playback_restart_audio(true,9,out)==DONGLE_BUSY && !suspends);
    fixture();
}

static void phone_output_recovers_without_losing_input(void) {
    phone_recovery_start();
    assert(!playback_phone_recovery_poll());
    accept(AVDTP_SI_SUSPEND,6); assert(!starts && bridge_phone_recovering());
    now=10; accept(AVDTP_SI_SUSPEND,5);
    assert(starts==1 && resets==1 && bridge_phone_recovering());
    playback_pcm.used=777;
    now=20; accept(AVDTP_SI_START,5);
    assert(media_tracker.streaming && phone_active && bridge_phone_recovering());
    assert(playback_pcm.capacity==PHONE_PCM_CAPACITY && !playback_pcm.used && !phone_buffer_started);
    assert(playback_pcm.priming==4800 && !bridge_phone_ready());
    int16_t output[960];
    for(unsigned i=0;i<10;++i) {
        assert(playback_pcm_read(&playback_pcm,output,480)==0);
        playback_pcm_sent(&playback_pcm);
    }
    assert(bridge_phone_ready() && !playback_phone_recovery_poll() && !phone_output_recovery);
    assert(phone_active && !closes);

    phone_recovery_start(); now=2999;
    assert(bridge_phone_recovering() && !playback_phone_recovery_poll());
    now=3000; assert(!bridge_phone_recovering());
    assert(playback_phone_recovery_poll() && closes==1 && !phone_output_recovery);

    for(unsigned reason=0;reason<8;++reason) {
        phone_recovery_start();
        switch(reason) {
            case 0: is_usb_streaming=true;break;
            case 1: mic_requested=true;break;
            case 2: mic_active=true;break;
            case 3: profile_pending=true;break;
            case 4: a2dp_connect_pending=true;break;
            case 5: ++media_tracker.avdtp_cid;break;
            case 6: ++selected_peer[0];break;
            case 7: ++cur_active_device[0];break;
        }
        assert(!bridge_phone_recovering());
        assert(!playback_phone_recovery_poll() && !phone_output_recovery && !closes);
        if (reason>=5) {
            assert(!suspend_recovery_pending && !suspend_recovery_timer.active);
            suspend_recovery_handler(&suspend_recovery_timer);
            assert(!closes); // A stale timer cannot release a replacement output.
        } else assert(suspend_recovery_pending && suspend_recovery_timer.active);
        if (reason==0) {
            accept(AVDTP_SI_SUSPEND,5); accept(AVDTP_SI_START,5);
            assert(media_tracker.streaming && starts==1 && !closes && !phone_output_recovery);
        }
    }
    phone_recovery_start(); phone_output_recovery_since=UINT32_MAX-1000u;
    now=1998; assert(bridge_phone_recovering());
    now=1999; assert(!bridge_phone_recovering());

    phone_recovery_start(); now=10;accept(AVDTP_SI_SUSPEND,5);accept(AVDTP_SI_START,5);
    now=3000;assert(playback_phone_recovery_poll() && closes==1); // Warm-up is bounded too.
    phone_recovery_start();bridge_phone_stop();assert(!phone_output_recovery);
}

static void call_output_ownership(void) {
    fixture();phone_opened=phone_active=true;
    assert(bridge_call_open() && bridge_call_ready() && phone_yields==1);
    assert(call_active && !phone_active && !phone_opened && !phone_buffer_started);
    assert(phone_clock.target_q8==1080*256 && playback_pcm.capacity==8192);
    assert(bridge_call_open() && phone_yields==1);
    playback_pcm.used=1200;phone_buffer_started=true;
    bridge_phone_stop();bridge_phone_drop_pcm();
    assert(bridge_call_ready() && playback_pcm.used==1200 && phone_buffer_started);
    suspend_recovery_pending=recovery_reset_encoder=true;
    accept(AVDTP_SI_SUSPEND,5);assert(call_opened && call_active && !bridge_call_ready());
    accept(AVDTP_SI_START,5);
    assert(call_active && !playback_pcm.used && playback_pcm.priming==4800 && !phone_buffer_started);
    int16_t pcm[960];
    for(unsigned i=0;i<10;++i) {playback_pcm_read(&playback_pcm,pcm,480);playback_pcm_sent(&playback_pcm);}
    assert(bridge_call_ready());
    set_usb_streaming(true);
    assert(!call_active && !call_opened && !bridge_call_ready() && !bridge_call_open());
    fixture();mic_requested=true;assert(!bridge_call_open());
    fixture();assert(bridge_call_open());bridge_call_stop();assert(!call_opened && !call_active);
}

static void sbc_start_requires_one_complete_frame(void) {
    const int sizes[]={-1,0,1,100,118,119,120,986};
    for(unsigned i=0;i<sizeof(sizes)/sizeof(*sizes);++i) {
        fixture();a2dp_demo_timer_stop(&media_tracker);
        cur_codec=1;media_mtu=sizes[i];
        assert(btstack_sbc_encoder_sbc_buffer_length()==0); // SDK has not encoded its first frame.
        bool fits=media_mtu>=119; // One-byte SBC header plus a whole 118-byte frame.
        assert(a2dp_demo_timer_start(&media_tracker)==fits);
        assert(media_tracker.streaming==fits && media_tracker.audio_timer.active==fits);
        assert(closes==(unsigned)!fits);
    }
    const int invalid_frames[]={-1,0,656}; // The local packet ceiling is 656 bytes.
    for(unsigned i=0;i<sizeof(invalid_frames)/sizeof(*invalid_frames);++i) {
        fixture();a2dp_demo_timer_stop(&media_tracker);
        cur_codec=1;sbc_frame_bytes=invalid_frames[i];
        assert(!a2dp_demo_timer_start(&media_tracker));
        assert(closes==1 && !media_tracker.streaming && !media_tracker.audio_timer.active);
    }
}

static void cancelled_wait_is_counted_once(void) {
    fixture();memset(&playback_work_metrics,0,sizeof(playback_work_metrics));
    media_tracker.codec_ready_to_send=true;media_tracker.send_wait_start=UINT32_MAX-1u;now=1;
    a2dp_demo_timer_stop(&media_tracker);
    assert(playback_work_metrics.cancelled_waits==1 && playback_work_metrics.cancelled_wait_us==3000);
    a2dp_demo_timer_stop(&media_tracker);
    assert(a2dp_demo_timer_start(&media_tracker));
    assert(playback_work_metrics.cancelled_waits==1 && playback_work_metrics.cancelled_wait_us==3000);
    a2dp_demo_timer_stop(&media_tracker);
    assert(playback_work_metrics.cancelled_waits==1 && playback_work_metrics.cancelled_wait_us==3000);
}
static void explicit_claim_fixture(void) {
    fixture();a2dp_demo_timer_stop(&media_tracker);
    audio_owned=false;claim_known=claim_pending=true;claim_stage=3;
    set_usb_streaming(true);
    int16_t onset[960];
    for(unsigned i=0;i<960;++i)onset[i]=(int16_t)(i+1);
    playback_pcm_push(&playback_pcm,onset,480);
}
static void assert_control_only(unsigned expected_starts) {
    assert(starts==expected_starts && !media_tracker.streaming && !is_streaming);
    assert(!media_tracker.audio_timer.active && !media_tracker.samples_ready && !media_tracker.sample_debt);
    assert(!media_tracker.codec_storage_count && !media_tracker.codec_num_frames && !resets);
    assert(get_a2dp_connected_flag()); // Claim negotiation never removes the USB endpoint.
}
static void explicit_claim_waits_for_real_owner(void) {
    for(unsigned game=0;game<2;++game)for(unsigned owner_before_ack=0;owner_before_ack<2;++owner_before_ack) {
        explicit_claim_fixture();
        uint32_t read=playback_pcm.read,used=playback_pcm.used;
        playback_idle_poll(now);
        assert_control_only(1);
        assert(playback_claim.active && playback_idle_phase==PLAYBACK_STARTING);
        uint32_t started=playback_idle_transition_since;
        for(unsigned i=0;i<10;++i)playback_idle_poll(++now);
        assert_control_only(1);
        accept(AVDTP_SI_START,6);assert_control_only(1);
        if(owner_before_ack) {
            audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
            playback_idle_poll(++now);assert_control_only(1);
        }
        ++now;accept(AVDTP_SI_START,5);
        assert_control_only(1);
        assert(playback_idle_phase==PLAYBACK_CLAIMING && playback_idle_transition_since==started);
        assert(playback_pcm.read==read && playback_pcm.used==used);
        if(!owner_before_ack) {
            for(unsigned i=0;i<10;++i)playback_idle_poll(++now);
            assert_control_only(1);
            audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        }
        game_eligible=true;
        playback_game=(playback_game_t){.requested=game!=0,.phase=game?GAME_PENDING:GAME_OFF};
        // An accepted control Start with real ownership can produce the PCM needed for buffer proof.
        playback_idle_poll(++now);
        assert(starts==1 && resets==1 && media_tracker.streaming && is_streaming);
        assert(media_tracker.audio_timer.active && playback_idle_phase==PLAYBACK_RUNNING && !playback_claim.active);
        assert(!claim_cancels); // Starting a genuinely owned pipeline does not retire that ownership.
        assert(playback_game.phase==(game?GAME_PENDING:GAME_OFF)); // Starting is not a timing receipt.
        assert(playback_pcm.used==used && playback_pcm.priming==PLAYBACK_PRIMING_FRAMES);
        for(unsigned i=0;i<10;++i)playback_idle_poll(++now);
        assert(starts==1 && resets==1 && !suspends && !closes);
    }
}
static void explicit_claim_admission_does_not_spend_denied_intent(void) {
    for(unsigned blocked=0;blocked<24;++blocked) {
        explicit_claim_fixture();
        switch(blocked) {
            case 0:claim_known=false;break;
            case 1:claim_pending=false;break;
            case 2:claim_stage=2;break;
            case 3:reconnect_auto_intent=true;break;
            case 4:is_usb_streaming=false;break;
            case 5:cur_codec=1;break;
            case 6:profile_pending=true;break;
            case 7:a2dp_connect_pending=true;break;
            case 8:call_opened=true;break;
            case 9:call_active=true;break;
            case 10:call_in_progress=true;break;
            case 11:mic_requested=true;break;
            case 12:mic_active=true;break;
            case 13:call_capture=true;break;
            case 14:phone_opened=true;break;
            case 15:phone_active=true;break;
            case 16:control_ready=false;break;
            case 17:++selected_peer[0];break;
            case 18:++cur_active_device[0];break;
            case 19:endpoint.l2cap_media_cid=0;break;
            case 20:media_tracker.local_seid=0;break;
            case 21:now=10000;break;
            case 22:playback_released=true;break;
            case 23:media_tracker.avdtp_cid=0;break;
        }
        playback_idle_poll(now);
        assert(!starts && !resets && !media_tracker.streaming && !playback_claim.active);
        assert(!playback_claim.session && !playback_claim.revision);
        // Restore eligibility without changing this request's identity or extending its lifetime.
        claim_known=claim_pending=control_ready=is_usb_streaming=true;claim_stage=3;
        reconnect_auto_intent=profile_pending=a2dp_connect_pending=playback_released=false;
        call_opened=call_active=call_in_progress=mic_requested=mic_active=call_capture=false;
        phone_opened=phone_active=false;cur_codec=4;
        memcpy(selected_peer,claim_peer,6);memcpy(cur_active_device,claim_peer,6);
        endpoint.l2cap_media_cid=0x40;media_tracker.local_seid=5;media_tracker.avdtp_cid=10;
        playback_idle_poll(now);
        assert(starts==(blocked==21?0u:1u));
        assert(!resets && !media_tracker.streaming);
    }
}
static void explicit_claim_keeps_original_deadline_and_attempt(void) {
    for(unsigned wrap=0;wrap<2;++wrap) {
        explicit_claim_fixture();now=wrap?UINT32_MAX-2000u:100u;claim_since=now;
        playback_idle_poll(now);uint32_t started=now;
        now=started+2900u;accept(AVDTP_SI_START,5);
        assert(playback_idle_phase==PLAYBACK_CLAIMING && playback_idle_transition_since==started);
        now=started+2999u;playback_idle_poll(now);assert_control_only(1);assert(!suspends);
        ++now;playback_idle_poll(now);
        assert(suspends==1 && !closes && !playback_claim.active && !media_tracker.streaming);
        assert(claim_cancels==1 && !claim_pending);
        accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
        assert(starts==1 && !playback_claim.active); // An expired probe cannot retry the same intent.

        explicit_claim_fixture();now=wrap?UINT32_MAX-500u:9000u;claim_since=now-9000u;
        playback_idle_poll(now);started=now;accept(AVDTP_SI_START,5);
        now=started+1000u;playback_idle_poll(now);
        assert(suspends==1 && starts==1 && !media_tracker.streaming); // Ten-second intent expires first.

        explicit_claim_fixture();now=wrap?UINT32_MAX-2000u:0u;claim_since=now;
        playback_idle_poll(now);now+=3000u;accept(AVDTP_SI_START,5);
        assert(suspends==1 && !resets && !media_tracker.streaming); // Late accepted Start never publishes PCM.
    }
    explicit_claim_fixture();playback_idle_poll(now);now+=3000u;playback_idle_poll(now);
    assert(closes==1 && starts==1 && !media_tracker.streaming); // Missing Start ACK remains bounded.
    explicit_claim_fixture();start_error=1;playback_idle_poll(now);
    assert(closes==1 && starts==1 && !resets && !media_tracker.streaming);
    for(unsigned unavailable=0;unavailable<3;++unavailable) {
        explicit_claim_fixture();playback_idle_poll(now);
        if(unavailable==0)profile_pending=true;
        else if(unavailable==1)a2dp_connect_pending=true;
        else finish_scan_avdtp_codec=false;
        now+=3000u;playback_idle_poll(now);
        assert(closes==1 && starts==1 && !playback_claim.active && !media_tracker.streaming);
    }
}
static void explicit_claim_cleans_invalid_ack_and_wait(void) {
    for(unsigned accepted=0;accepted<2;++accepted)for(unsigned change=0;change<20;++change) {
        explicit_claim_fixture();playback_idle_poll(now);
        if(accepted)accept(AVDTP_SI_START,5);
        switch(change) {
            case 0:claim_pending=false;break; // Exact newer remote intent or explicit Cancel.
            case 1:++control_session;break;
            case 2:++claim_revision;break;
            case 3:++selected_peer[0];break;
            case 4:++cur_active_device[0];break;
            case 5:++media_tracker.avdtp_cid;break;
            case 6:++media_tracker.local_seid;break;
            case 7:endpoint.l2cap_media_cid=0;break;
            case 8:profile_pending=true;break;
            case 9:a2dp_connect_pending=true;break;
            case 10:reconnect_auto_intent=true;break;
            case 11:is_usb_streaming=false;break;
            case 12:call_in_progress=true;break;
            case 13:mic_active=true;break;
            case 14:cur_codec=1;break;
            case 15:control_ready=false;break;
            case 16:playback_released=true;break;
            case 17:now=10000;break;
            case 18:claim_known=false;break;
            case 19:a2dp_is_connected_flag=false;break;
        }
        if(accepted)playback_idle_poll(now);
        else accept(AVDTP_SI_START,5);
        // An old ACK for a replaced SEID is ignored; polling must retire its old scope safely.
        if(!accepted && change==6)playback_idle_poll(now);
        bool replaced=(change>=4 && change<=7) || change==19;
        assert(suspends==(replaced?0u:1u) && !closes && !resets);
        if(playback_claim.active || media_tracker.streaming || media_tracker.audio_timer.active)
            fprintf(stderr,"claim cleanup accepted=%u change=%u phase=%u active=%u streaming=%u timer=%u\n",
                accepted,change,playback_idle_phase,playback_claim.active,media_tracker.streaming,media_tracker.audio_timer.active);
        assert(!playback_claim.active && !media_tracker.streaming && !media_tracker.audio_timer.active);
        assert(starts==1 && !media_tracker.samples_ready && !media_tracker.sample_debt);
        if(change==11)assert(claim_cancels==1 && !claim_pending);
    }
}
static void peer_suspend_keeps_claim_attempt_spent(void) {
    for(unsigned accepted=0;accepted<2;++accepted) {
        explicit_claim_fixture();playback_idle_poll(now);
        if(accepted)accept(AVDTP_SI_START,5);
        uint32_t session=playback_claim.session,revision=playback_claim.revision;
        accept(AVDTP_SI_SUSPEND,5);
        assert(!playback_claim.active && playback_claim.session==session && playback_claim.revision==revision);
        assert(claim_cancels==1 && !claim_pending);
        for(unsigned i=0;i<10;++i)playback_idle_poll(++now);
        set_usb_streaming(false);set_usb_streaming(true);playback_idle_poll(++now);
        assert(starts==1 && !resets && !media_tracker.streaming);
    }
}
static void claim_ownership_loss_suspends_without_pcm(void) {
    for(unsigned positive=0;positive<2;++positive) {
        explicit_claim_fixture();playback_idle_poll(now);accept(AVDTP_SI_START,5);
        if(positive) {
            audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
            game_eligible=true; // Ownership can be lost again before the next idle-policy pass.
            assert(playback_idle_phase==PLAYBACK_CLAIMING);
        }
        audio_owned=false;claim_pending=false;dongle_playback_ownership_changed(false);
        assert(suspends==1 && starts==1 && !resets && !media_tracker.streaming && !media_tracker.audio_timer.active);
        assert(playback_idle_phase==PLAYBACK_SUSPENDING && !playback_claim.active);
        dongle_playback_ownership_changed(false);
        assert(suspends==1); // Repeated loss cannot queue a second Suspend.
        accept(AVDTP_SI_SUSPEND,5);playback_idle_poll(++now);
        assert(starts==1 && !media_tracker.streaming);
    }
}

static void owned_start_fixture(bool repair, bool automatic) {
    fixture();
    two_hosts=true;
    reconnect_automatic=automatic;
    if (repair) {
        is_usb_streaming=mic_requested=mic_active=true;
        mic_recovery_pending=mic_recovery_started=true;
        mic_recovery_cid=media_tracker.avdtp_cid;
        playback_transport_recover(&media_tracker);
        assert(suspend_recovery_pending && !media_tracker.streaming);
        accept(AVDTP_SI_SUSPEND,5);
    } else {
        suspend_idle();set_usb_streaming(true);
        playback_idle_poll(++now);
    }
    assert(starts==1 && suspends==1 && playback_idle_phase==PLAYBACK_STARTING);
    assert(!media_tracker.streaming && !is_streaming && endpoint.state==AVDTP_STREAM_ENDPOINT_OPENED);
}
static void rejected_start_yields_only_a_current_two_host_route(void) {
    uint8_t reject[8]={0,0,0,10,0,5,1,AVDTP_SI_START};
    for (unsigned repair=0;repair<2;++repair) for (unsigned automatic=0;automatic<2;++automatic) {
        owned_start_fixture(repair,automatic);
        uint32_t revision=mic_recovery_revision;
        unsigned prior=priority_suspends;
        playback_game.requested=true;
        signaling_command_rejected(reject,sizeof reject);
        assert(!audio_owned && rejected_yields==1 && !mic_active && !mic_recovery_pending);
        assert(mic_recovery_revision==revision && playback_game.requested);
        assert(playback_idle_phase==PLAYBACK_SUSPENDED && !media_tracker.streaming);
        assert(priority_suspends==prior+1 && !usb_pauses && !phone_pauses && !closes);
        assert(get_a2dp_connected_flag() && finish_scan_avdtp_codec && endpoint.l2cap_media_cid==0x40);
        for (unsigned i=0;i<20;++i) {
            now+=500;atomic_store(&usb_program_stamp,now+1);
            playback_idle_poll(now);
        }
        assert(starts==1 && suspends==1 && !closes && !media_tracker.audio_timer.active);
        // Only a later authorized route can start this channel again.
        mic_requested=false;
        audio_owned=true;dongle_playback_ownership_changed(true);
        playback_idle_poll(++now);
        assert(starts==2);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && !closes && !usb_pauses);
    }
    for (unsigned guard=0;guard<17;++guard) {
        owned_start_fixture(true,true);
        switch (guard) {
            case 0: two_hosts=false;break;
            case 1: mic_draining=true;break;
            case 2: control_ready=false;break;
            case 3: endpoint.l2cap_media_cid=0;break;
            case 4: endpoint.state=AVDTP_STREAM_ENDPOINT_STREAMING;break;
            case 5: endpoint.initiator_config_state=AVDTP_INITIATOR_W4_ANSWER;break;
            case 6: endpoint.suspend_stream=1;break;
            case 7: phone_active=true;break;
            case 8: call_in_progress=true;break;
            case 9: profile_pending=true;break;
            case 10: mic_recovery_started=false;break;
            case 11: ++mic_recovery_cid;break;
            case 12: now+=PLAYBACK_TRANSITION_MS;break;
            case 13: reject[7]=AVDTP_SI_SUSPEND;break;
            case 14: cur_codec=1;break;
            case 15: endpoint.close_stream=1;break;
            case 16: endpoint.abort_stream=1;break;
        }
        signaling_command_rejected(reject,sizeof reject);
        assert(closes==1 && !rejected_yields && !usb_pauses);
        reject[7]=AVDTP_SI_START;
    }
    owned_start_fixture(true,true);
    playback_idle_poll(now+=PLAYBACK_TRANSITION_MS);
    assert(closes==1 && !rejected_yields); // Timeout is not a reject.
    for (unsigned change=0;change<4;++change) {
        owned_start_fixture(false,true);
        if (change==0) ++endpoint.l2cap_media_cid;
        if (change==1) ++control_session;
        if (change==2) {
            audio_owned=false;++ownership_epoch;dongle_playback_ownership_changed(false);
            audio_owned=true;dongle_playback_ownership_changed(true);
        }
        if (change==3) claim_pending=true;
        signaling_command_rejected(reject,sizeof reject);
        playback_idle_poll(now+=PLAYBACK_TRANSITION_MS);
        assert(!closes && !rejected_yields && !usb_pauses && audio_owned && starts==1);
        assert(claim_pending==(change==3));
        if (change==2) {
            set_usb_streaming(false);set_usb_streaming(true);
            playback_idle_poll(++now);
            assert(starts==2); // A genuinely new source can still resume.
        }
    }
    owned_start_fixture(true,true);
    local_accept=false;accept(AVDTP_SI_START,5);local_accept=true;
    assert(media_tracker.streaming && !mic_recovery_pending);
    signaling_command_rejected(reject,sizeof reject);
    assert(!closes && !rejected_yields && !usb_pauses && audio_owned && media_tracker.streaming);
}
static void crossed_phone_suspend_keeps_the_selected_transport(void) {
    for(unsigned rejected=0;rejected<2;++rejected) {
        fixture();reconnect_automatic=reconnect_auto_intent=is_usb_streaming=true;
        endpoint.state=AVDTP_STREAM_ENDPOINT_OPENED;accept(AVDTP_SI_SUSPEND,5);
        playback_idle_phase=PLAYBACK_SUSPENDED;
        atomic_store(&usb_program_stamp,now+1);playback_idle_poll(now);
        assert(starts==1 && playback_idle_phase==PLAYBACK_STARTING);
        audio_owned=false;dongle_playback_ownership_changed(false);
        assert(!media_tracker.streaming && !usb_pauses);
        if(rejected) {
            endpoint.state=AVDTP_STREAM_ENDPOINT_STREAMING;accept(AVDTP_SI_START,5);
            assert(suspends==1 && !media_tracker.streaming); // Accepted after the phone resumed.
        }
        endpoint.state=AVDTP_STREAM_ENDPOINT_OPENED;accept(AVDTP_SI_SUSPEND,5);
        uint8_t late[8]={0,0,0,10,0,5,1,rejected ? AVDTP_SI_SUSPEND : AVDTP_SI_START};
        signaling_command_rejected(late,sizeof(late));
        assert(!closes && finish_scan_avdtp_codec && media_tracker.avdtp_cid==10 &&
               endpoint.l2cap_media_cid==0x40 && playback_idle_phase==PLAYBACK_SUSPENDED && !media_tracker.streaming);
        now+=900;audio_owned=true;dongle_playback_ownership_changed(true);atomic_store(&usb_program_stamp,now+1);
        playback_idle_poll(now);assert(starts==2);
        endpoint.state=AVDTP_STREAM_ENDPOINT_STREAMING;accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && !closes && !usb_pauses);
    }
}
static void automatic_return_requires_live_selected_usb_audio(void) {
    rejected_start_yields_only_a_current_two_host_route();
    crossed_phone_suspend_keeps_the_selected_transport();
    fixture();reconnect_automatic=is_usb_streaming=true;
    assert(!dongle_playback_return_signal(selected_peer,now));
    atomic_store(&usb_program_stamp,now+1);
    assert(dongle_playback_return_signal(selected_peer,now));
    assert(!dongle_playback_return_signal(selected_peer,now+150));
    // The routing poll sampled its clock before USB interrupt arrival, even at wrap.
    now=101;atomic_store(&usb_program_stamp,now+1);
    assert(dongle_playback_return_signal(selected_peer,100)==102);
    now=0;atomic_store(&usb_program_stamp,1);
    assert(dongle_playback_return_signal(selected_peer,UINT32_MAX)==1);
    now=150;
    assert(!dongle_playback_return_signal(selected_peer,UINT32_MAX)); // A late poll still rejects stale data.
    atomic_store(&usb_program_stamp,now+1);
    assert(!dongle_playback_return_signal((uint8_t[6]){0},now));
    call_in_progress=true;assert(!dongle_playback_return_signal(selected_peer,now));call_in_progress=false;
    playback_released=true;assert(!dongle_playback_return_signal(selected_peer,now));playback_released=false;
    // USB overran just before the phone took over and the worker has not serviced it.
    usb_recovery_drops=48;playback_metrics.pcm_drops=96;
    media_tracker.streaming=true;audio_owned=false;dongle_playback_ownership_changed(false);
    assert(!usb_pauses); // Leave an independently playing PC source running through the phone interruption.
    assert(!usb_recovery_drops && playback_metrics.pcm_drops==96);
    accept(AVDTP_SI_SUSPEND,5);
    audio_owned=true;dongle_playback_ownership_changed(true);playback_idle_poll(++now);
    assert(starts==1 && is_usb_streaming);
    accept(AVDTP_SI_START,5);assert(media_tracker.streaming && !usb_recovery_drops);
    set_usb_streaming(false);assert(!atomic_load(&usb_program_stamp));
}

static void shared_usb_fixture(void) {
    fixture();
    two_hosts=true;
    set_usb_streaming(true);
    now=UINT32_MAX-400;
    playback_accessory_signal((const int16_t[]){5,-5},1,false);
}
static void gain_swipe_parks_only_silent_owned_usb(void) {
    for (unsigned shared=0; shared<2; ++shared) {
        shared_usb_fixture();
        two_hosts=shared;
        gain_swipe_enabled=true;
        now+=200;playback_idle_poll(now);
        playback_idle_poll(now+=2999);
        assert(!suspends);
        // Even a single nonzero sample below the AVRCP program threshold
        // interrupts the silence window. Exercise the timer across wrap.
        playback_accessory_signal((const int16_t[]){0,1},1,false);
        playback_idle_poll(++now);
        playback_idle_poll(now+=200);
        playback_idle_poll(now+=2999);
        assert(!suspends);
        playback_accessory_signal((const int16_t[]){0,0},1,false);
        playback_idle_poll(++now);
        assert(suspends==1 && shared_pause.parked && shared_pause.for_gain);
        accept(AVDTP_SI_SUSPEND,5);
        playback_idle_poll(now+=60000);
        assert(!starts && !closes && !media_tracker.streaming && is_usb_streaming && !usb_pauses);
        // No assumption that the first sample exceeds the dither threshold.
        int16_t onset[960]={1}, output[960];
        playback_accessory_signal(onset,480,false);
        playback_pcm_push(&playback_pcm,onset,480);
        playback_idle_poll(++now);
        assert(starts==1 && !shared_pause.media_cid);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && !closes && !usb_pauses && !phone_pauses);
        for (unsigned i=0;i<10;++i) assert(!playback_pcm_read(&playback_pcm,output,480));
        assert(playback_pcm_read(&playback_pcm,output,480)==480 && !memcmp(onset,output,sizeof onset));
    }
    for (unsigned guard=0;guard<9;++guard) {
        shared_usb_fixture();
        gain_swipe_enabled=guard!=0;
        playback_idle_poll(now+=200);
        switch(guard) {
            case 1: mic_requested=true;break;
            case 2: phone_opened=true;break;
            case 3: call_active=true;break;
            case 4: controls_uncertain=true;break;
            case 5: playback_game.waiting_report=true;break;
            case 6: cur_codec=0;break;
            case 7: control_ready=false;break;
            case 8: mic_active=true;break;
        }
        playback_idle_poll(now+=5000);
        assert(!suspends && !closes && media_tracker.streaming);
    }
    shared_usb_fixture(); two_hosts=false; gain_swipe_enabled=true;
    playback_idle_poll(now+=200); suspend_error=1;
    playback_idle_poll(now+=3000);
    playback_idle_poll(now+=10000);
    assert(suspends==1 && !closes && media_tracker.streaming && !shared_pause.media_cid);
}

static void gain_swipe_resumes_quiet_pcm_after_automatic_claim(void) {
    explicit_claim_fixture();
    endpoint.state=AVDTP_STREAM_ENDPOINT_OPENED;
    two_hosts=reconnect_automatic=reconnect_auto_intent=true;
    playback_accessory_signal((const int16_t[]){5,-5},1,false);
    playback_idle_poll(now);
    assert(starts==1 && playback_claim.active);
    accept(AVDTP_SI_START,5);
    assert(playback_idle_phase==PLAYBACK_CLAIMING && reconnect_auto_intent);
    audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
    playback_idle_poll(++now);
    assert(media_tracker.streaming && is_streaming);
    playback_pcm.priming=0;playback_pcm_sent(&playback_pcm);

    gain_swipe_enabled=true;
    playback_idle_poll(now+=200);
    playback_idle_poll(now+=3000);
    assert(suspends==1 && shared_pause.parked && shared_pause.for_gain);
    accept(AVDTP_SI_SUSPEND,5);
    playback_idle_poll(now+=60000);
    assert(starts==1 && !media_tracker.streaming);
    // The automatic claim needed program audio. Resuming our own gain pause
    // on the same owned channel only needs a nonzero sample.
    playback_accessory_signal((const int16_t[]){1,0},1,false);
    playback_idle_poll(++now);
    assert(starts==2 && !shared_pause.media_cid && !reconnect_auto_intent);
    accept(AVDTP_SI_START,5);
    assert(media_tracker.streaming && !closes && !usb_pauses);
}

static void shared_pause_needs_silence_and_preserves_resume(void) {
    for (unsigned automatic=0;automatic<2;++automatic) {
        shared_usb_fixture();
        reconnect_automatic=automatic;
        dongle_playback_shared_pause();
        assert(shared_pause.media_cid && !shared_pause.parked);
        now+=50;playback_accessory_signal((const int16_t[]){0,6},1,false); // Player tail.
        now+=999;playback_accessory_signal((const int16_t[]){4,-4},1,false); // Dither only.
        playback_idle_poll(now);
        assert(!suspends && media_tracker.streaming);
        playback_idle_poll(++now);
        assert(suspends==1 && shared_pause.parked && media_tracker.streaming);
        accept(AVDTP_SI_SUSPEND,5);
        assert(!media_tracker.streaming && is_usb_streaming && !closes && !usb_pauses);
        standby_drain=mic_active=true; // Unsolicited type-58 uplink is being stopped.
        playback_idle_poll(++now);
        assert(shared_pause.media_cid && !starts);
        standby_drain=mic_active=false;
        now+=60000;playback_accessory_signal((const int16_t[]){0,0},1,false);
        playback_idle_poll(now);
        assert(!starts && !closes);
        unsigned previous=start_rejections;
        accept(AVDTP_SI_ACCEPT_START,5);
        assert(start_rejections==previous+1 && shared_pause.media_cid);
        int16_t onset[960],output[960];
        for(unsigned i=0;i<960;++i) onset[i]=(int16_t)(i+1);
        playback_accessory_signal(onset,480,false);
        playback_pcm_push(&playback_pcm,onset,480);
        playback_idle_poll(++now);
        assert(starts==1 && !media_tracker.streaming && !shared_pause.media_cid);
        accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming && !closes && !usb_pauses && !phone_pauses);
        for (unsigned i=0;i<10;++i) assert(!playback_pcm_read(&playback_pcm,output,480));
        assert(playback_pcm_read(&playback_pcm,output,480)==480 && !memcmp(onset,output,sizeof onset));
        playback_idle_poll(now+=60000);
        assert(suspends==1); // No second Pause during an ordinary quiet passage.
    }
    shared_usb_fixture();dongle_playback_shared_pause();
    playback_idle_poll(now+=1000);accept(AVDTP_SI_SUSPEND,5);
    standby_drain=mic_active=mic_requested=true;
    playback_idle_poll(++now);assert(starts==1); // Actual capture still wakes.
    fixture();suspend_idle();
    two_hosts=standby_drain=mic_active=true;
    playback_idle_poll(++now);assert(!starts);
    set_usb_streaming(true);
    playback_idle_poll(++now);assert(!starts);
    mic_requested=true;playback_idle_poll(++now);assert(starts==1);
}
static void shared_pause_expires_and_follows_the_original_route(void) {
    shared_usb_fixture();
    dongle_playback_shared_pause();
    for (unsigned i=0;i<4;++i) {
        now+=500;playback_accessory_signal((const int16_t[]){5,5},1,false);
        dongle_playback_shared_pause(); // Duplicates cannot extend the window.
        playback_idle_poll(now);
    }
    assert(!shared_pause.media_cid && !suspends);
    playback_idle_poll(now+=5000);assert(!suspends);
    for (unsigned guard=0;guard<17;++guard) {
        shared_usb_fixture();
        if (guard>=3) dongle_playback_shared_pause();
        switch(guard) {
            case 0: two_hosts=false;break;
            case 1: now+=150;break;
            case 2: playback_pcm.primed_on_wire=false;break;
            case 3: ++control_session;break;
            case 4: ++claim_revision;break;
            case 5: ++endpoint.l2cap_media_cid;break;
            case 6: playback_restart_channel_changed();break;
            case 7: set_usb_streaming(false);set_usb_streaming(true);break;
            case 8: ++usb_mic_generation;break;
            case 9: call_in_progress=true;break;
            case 10: mic_recovery_pending=true;break;
            case 11: phone_opened=true;break;
            case 12: control_ready=false;break;
            case 13: two_hosts=false;break;
            case 14: claim_pending=true;break;
            case 15: mic_requested=true;break;
            case 16: mic_active=true;break;
        }
        if (guard<3) dongle_playback_shared_pause();
        playback_idle_poll(now+=1000);
        assert(!shared_pause.media_cid && !suspends && !closes);
    }
    shared_usb_fixture();dongle_playback_shared_pause();
    audio_owned=false;dongle_playback_ownership_changed(false);
    assert(!shared_pause.media_cid);
}
static void shared_pause_with_a_peer_suspend_needs_a_witnessed_gap(void) {
    for (unsigned path=0;path<6;++path) {
        shared_usb_fixture();dongle_playback_shared_pause();
        local_accept=false;accept(AVDTP_SI_SUSPEND,5);
        assert(playback_peer_suspended && shared_pause.parked);
        now+=50;playback_accessory_signal((const int16_t[]){6,7},1,false);
        playback_idle_poll(now);
        assert(!starts && !shared_pause.peer_silent); // Player tail cannot reclaim.
        if (path!=1) {
            playback_idle_poll(now+=1000);
            assert(shared_pause.peer_silent && !starts);
        }
        now+=3000;
        if (path==2) accept(AVDTP_SI_SUSPEND,5);
        if (path==3) ++control_session;
        if (path==4) ++claim_revision;
        if (path==5) ++controls_epoch; // Different phone, same TOPO_BOTH.
        local_accept=true;
        playback_accessory_signal((const int16_t[]){8,9},1,false);
        playback_idle_poll(now);
        assert(starts==(path==0) && !suspends && !closes);
        assert(playback_peer_suspended==(path!=0));
    }
}
static void shared_peer_pause_wakes_for_fresh_usb_capture_only(void) {
    enum { PAUSE_FIRST, SUSPEND_FIRST, UNPAIRED, NO_SILENCE, STALE_MIC, MIC_CLOSED,
           NO_OWNER, PENDING, UNCERTAIN, SESSION, ROUTE, CONTROLS, CHANNEL, NO_SHARED,
           NO_CONTROL, RECOVERY, USB_CLOSED, REPEATED_STOP, CASES };
    for (unsigned path=0;path<CASES;++path) {
        shared_usb_fixture();
        if (path!=SUSPEND_FIRST && path!=UNPAIRED) dongle_playback_shared_pause();
        local_accept=false;
        accept(AVDTP_SI_SUSPEND,5);
        if (path==SUSPEND_FIRST) dongle_playback_shared_pause();
        if (path!=NO_SILENCE) playback_idle_poll(now+=1000);
        assert(!starts && playback_peer_suspended && !media_tracker.streaming);
        if (path!=UNPAIRED && path!=NO_SILENCE) assert(shared_pause.parked && shared_pause.peer_silent);
        mic_requested=mic_prepare_open=true;
        if (path!=STALE_MIC) ++usb_mic_generation;
        switch(path) {
            case MIC_CLOSED: mic_requested=mic_prepare_open=false; ++usb_mic_generation; break;
            case NO_OWNER: audio_owned=false; break;
            case PENDING: claim_pending=true; break;
            case UNCERTAIN: controls_uncertain=true; break;
            case SESSION: ++control_session; break;
            case ROUTE: ++claim_revision; break;
            case CONTROLS: ++controls_epoch; break;
            case CHANNEL: ++endpoint.l2cap_media_cid; break;
            case NO_SHARED: two_hosts=false; break;
            case NO_CONTROL: control_ready=false; break;
            case RECOVERY: mic_recovery_pending=true; break;
            case USB_CLOSED: set_usb_streaming(false); break;
            case REPEATED_STOP: accept(AVDTP_SI_SUSPEND,5); break;
        }
        local_accept=true;
        playback_idle_poll(++now);
        bool wake=path==PAUSE_FIRST || path==SUSPEND_FIRST;
        assert(starts==wake && !suspends && !closes && !media_tracker.streaming);
        if (wake) {
            assert(playback_idle_phase==PLAYBACK_STARTING && !playback_peer_suspended);
            accept(AVDTP_SI_START,5);
            playback_accessory_signal((const int16_t[]){8,9},1,false);
            playback_idle_poll(++now);
            assert(media_tracker.streaming && starts==1 && !shared_pause.media_cid && !usb_pauses);
        } else {
            playback_idle_poll(now+=4000);
            assert(!starts && !closes && !media_tracker.streaming);
        }
    }
    // Local gain-swipe parking needs no peer silence witness.
    shared_usb_fixture(); two_hosts=false; gain_swipe_enabled=true;
    playback_idle_poll(now+=200); playback_idle_poll(now+=3000);
    accept(AVDTP_SI_SUSPEND,5);
    assert(shared_pause.for_gain && !playback_peer_suspended && !media_tracker.streaming);
    ++usb_mic_generation; mic_requested=mic_prepare_open=true;
    playback_idle_poll(++now);
    assert(starts==1 && !shared_pause.media_cid);
    accept(AVDTP_SI_START,5);
    assert(media_tracker.streaming && !closes);
}
static void shared_pause_checks_controls_before_parking_and_resuming(void) {
    shared_usb_fixture();dongle_playback_shared_pause();
    ++controls_epoch;
    playback_idle_poll(now+=1000);
    assert(!suspends && !shared_pause.media_cid);
    shared_usb_fixture();dongle_playback_shared_pause();
    playback_idle_poll(now+=1000);
    ++controls_epoch;controls_uncertain=true;two_hosts=false; // Truncated 0x2e before ACK.
    accept(AVDTP_SI_SUSPEND,5);
    playback_idle_poll(++now);
    assert(!starts && shared_pause.media_cid && !media_tracker.streaming);
    playback_accessory_signal((const int16_t[]){8,9},1,false);
    playback_idle_poll(++now);
    assert(!starts); // Unverified control even with fresh PCM.
    now+=200;controls_uncertain=false;two_hosts=true;++controls_epoch;
    playback_idle_poll(now);
    assert(!starts && !closes); // Host list recovery alone is not Play.
    playback_accessory_signal((const int16_t[]){8,9},1,false);
    playback_idle_poll(++now);
    assert(starts==1);
}
static void shared_pause_refusal_keeps_only_the_running_sender(void) {
    uint8_t reject[8]={0,0,0,10,0,5,1,AVDTP_SI_SUSPEND};
    for (unsigned path=0;path<8;++path) {
        shared_usb_fixture();dongle_playback_shared_pause();
        if (path==0) suspend_error=1;
        playback_idle_poll(now+=1000);
        assert(suspends==1);
        if (path==2) ++endpoint.l2cap_media_cid;
        if (path==3) endpoint.initiator_config_state=AVDTP_INITIATOR_W4_ANSWER;
        if (path==4) endpoint.state=AVDTP_STREAM_ENDPOINT_OPENED;
        if (path==5) endpoint.suspend_stream=1;
        if (path==6) ++controls_epoch;
        if (path==7) now+=PLAYBACK_TRANSITION_MS;
        if (path) signaling_command_rejected(reject,sizeof reject);
        if (path>1) {assert(closes==1);continue;}
        playback_idle_poll(now+=10000);
        assert(!closes && !starts && !usb_pauses && suspends==1 && !shared_pause.media_cid);
        assert(playback_idle_phase==PLAYBACK_RUNNING && media_tracker.streaming && media_tracker.audio_timer.active);
    }
}
static void shared_pause_matches_only_a_recent_unclaimed_peer_stop(void) {
    for (unsigned path=0;path<7;++path) {
        shared_usb_fixture();
        local_accept=false;accept(AVDTP_SI_SUSPEND,5);
        assert(playback_peer_suspended && dongle_playback_shared_pause_recent());
        now+=path==1?150:30;
        if (path==2) ++controls_epoch;
        if (path==3) ++endpoint.l2cap_media_cid;
        if (path==4) ++usb_mic_generation;
        if (path==5) accept(AVDTP_SI_SUSPEND,5);
        local_accept=true;
        assert(dongle_playback_shared_pause_recent()==(path==0 || path==6));
        if (path!=6) dongle_playback_shared_pause();
        if (path==0) assert(!dongle_playback_shared_pause_recent());
        now+=20;playback_accessory_signal((const int16_t[]){6,7},1,false);
        playback_idle_poll(now);
        assert(!starts); // Existing program tail.
        playback_idle_poll(now+=1000);
        assert(!starts);
        playback_accessory_signal((const int16_t[]){8,9},1,false);
        playback_idle_poll(++now);
        assert(starts==(path==0) && !suspends && !closes);
    }
}
static void passive_media_open_does_not_start_silent_pc(void) {
    fixture();
    reconnect_automatic=reconnect_auto_intent=is_usb_streaming=true;
    media_tracker.streaming=is_streaming=false;playback_idle_phase=PLAYBACK_SUSPENDED;
    start_rejections=0;
    playback_idle_poll(++now);assert(!starts && reconnect_auto_intent);
    accept(AVDTP_SI_ACCEPT_START,5);assert(start_rejections==1);
    atomic_store(&usb_program_stamp,now+1);audio_owned=false;
    playback_idle_poll(++now);accept(AVDTP_SI_ACCEPT_START,5);assert(!starts && start_rejections==2);
    audio_owned=true;
    playback_idle_poll(++now);assert(starts==1);
    accept(AVDTP_SI_START,5);assert(media_tracker.streaming && !reconnect_auto_intent);
    now+=1000;playback_idle_poll(now);assert(media_tracker.streaming); // Quiet passages leave the owned stream intact.
}
int main(void) {
#if AIRPODS_USB_ELD_RTP_RESTART
    retained_usb_needs_a_confirmed_boundary();
#endif
    passive_media_open_does_not_start_silent_pc();
    gain_swipe_parks_only_silent_owned_usb();
    gain_swipe_resumes_quiet_pcm_after_automatic_claim();
    shared_pause_needs_silence_and_preserves_resume();
    shared_pause_expires_and_follows_the_original_route();
    shared_pause_with_a_peer_suspend_needs_a_witnessed_gap();
    shared_peer_pause_wakes_for_fresh_usb_capture_only();
    shared_pause_checks_controls_before_parking_and_resuming();
    shared_pause_refusal_keeps_only_the_running_sender();
    shared_pause_matches_only_a_recent_unclaimed_peer_stop();
    automatic_return_requires_live_selected_usb_audio();
    fixture();
    atomic_store(&usb_signal_stamp, 100);
    set_usb_streaming(true);
    assert(atomic_load(&usb_signal_stamp)==0); // Reopening the endpoint must wait for fresh PCM.
    atomic_store(&usb_signal_stamp, 200);
    set_usb_streaming(true);
    assert(atomic_load(&usb_signal_stamp)==200);
    explicit_claim_waits_for_real_owner();
    explicit_claim_admission_does_not_spend_denied_intent();
    explicit_claim_keeps_original_deadline_and_attempt();
    explicit_claim_cleans_invalid_ack_and_wait();
    peer_suspend_keeps_claim_attempt_spent();
    claim_ownership_loss_suspends_without_pcm();
    cancelled_wait_is_counted_once();
    sbc_start_requires_one_complete_frame();
    fresh_phone_start_reclaims_only_owned_output();
    call_output_ownership();
    manual_restart_verifies_program_on_the_original_input();
    automatic_usb_restart_confirms_fresh_program();
    automatic_usb_restart_samples_queue_once();
    automatic_usb_restart_observes_start();
    automatic_usb_restart_preserves_scan_deferral();
    automatic_suspend_is_not_queued_twice();
    cancelled_restart_keeps_its_local_suspend_boundary();
    cancelled_restart_returns_its_accepted_stop_to_idle();
    cancelled_restart_keeps_peer_and_transport_fences();
    cancelled_restart_reconciles_its_accepted_start();
    crossed_restart_retires_only_an_idle_local_command();
    cancelled_start_cleanup_preserves_peer_intent();
    cancelled_start_cleanup_is_bounded_and_transport_scoped();
    late_start_before_input_change_requires_a_new_stop();
    manual_restart_reconciles_only_its_own_stop();
    phone_output_recovers_without_losing_input();
    usb_onset_survives_restart();
    fresh_usb_start_reclaims_peer_suspend();
    peer_start_sets_priority_before_acceptance();
    close_and_abort_only_stop_their_own_stream();
    ownership_loss_is_passive_until_explicit_claim();
    fixture(); suspend_recovery_pending=recovery_reset_encoder=true; is_usb_streaming=true;
    mic_recovery_pending=mic_recovery_started=true; mic_recovery_cid=10; mic_recovery_revision=4;
    accept(AVDTP_SI_SUSPEND,5);
    assert(mic_recovery_pending && mic_recovery_revision==4 && playback_idle_phase==PLAYBACK_STARTING);
    accept(AVDTP_SI_START,6); assert(mic_recovery_pending && mic_recovery_revision==4);
    accept(AVDTP_SI_START,5); assert(!mic_recovery_pending && mic_recovery_revision==5);
    accept(AVDTP_SI_START,5); assert(mic_recovery_revision==5);
    fixture(); suspend_recovery_pending=recovery_reset_encoder=true; is_usb_streaming=true;
    mic_recovery_pending=mic_recovery_started=true; mic_recovery_cid=11;
    accept(AVDTP_SI_SUSPEND,5); accept(AVDTP_SI_START,5);
    assert(mic_recovery_pending && mic_recovery_revision==5); // Wrong-CID repair cannot complete.
    mic_recovery_pending=mic_recovery_started=false;
    fixture();suspend_recovery_pending=recovery_reset_encoder=true;is_usb_streaming=true;
    accept(AVDTP_SI_SUSPEND,5);
    assert(resets==1 && starts==1 && playback_idle_phase==PLAYBACK_STARTING && !media_tracker.streaming);
    playback_idle_poll(3000);
    assert(closes==1 && !finish_scan_avdtp_codec); // Missing recovery Start cannot strand audio.
    fixture();suspend_recovery_pending=recovery_reset_encoder=true;is_usb_streaming=true;
    accept(AVDTP_SI_SUSPEND,5);accept(AVDTP_SI_START,5);
    assert(resets==1 && media_tracker.streaming && playback_idle_phase==PLAYBACK_RUNNING);
    fixture(); suspend_idle(); is_usb_streaming=game_eligible=true;
    playback_game_request(&playback_game,true);
    playback_idle_poll(++now); assert(starts==1);
    fixture(); suspend_idle(); phone_opened=game_eligible=true;
    playback_game_request(&playback_game,true);
    playback_idle_poll(++now); assert(starts==0);
    playback_game.phase=GAME_SENT;
    playback_idle_poll(++now); assert(starts==0);
    playback_game.phase=GAME_CONFIRMED;
    playback_idle_poll(++now); assert(starts==1);
    fixture(); suspend_idle(); is_usb_streaming=game_eligible=true;
    playback_game_request(&playback_game,true); playback_game.failed=true;
    playback_idle_poll(++now); assert(starts==1); // A failed preparation cannot strand audio.
    fixture(); suspend_idle(); is_usb_streaming=game_eligible=mic_requested=true;
    playback_game_request(&playback_game,true);
    playback_idle_poll(++now); assert(starts==1);
    for (unsigned codec = 1; codec <= 2; ++codec) {
        fixture(); cur_codec = (uint8_t)codec; suspend_idle();
        is_usb_streaming = true; playback_idle_poll(++now);
        accept(AVDTP_SI_START, 5);
        assert(is_streaming && !playback_pcm.priming && !resets);
    }
    for (unsigned keep = 0; keep < 5; ++keep) {
        fixture();
        if (keep == 0) is_usb_streaming = true;
        if (keep == 1) phone_opened = true;
        if (keep == 2) mic_requested = true;
        if (keep == 3) mic_active = true;
        if (keep == 4) playback_pcm.primed_on_wire = false;
        playback_idle_poll(0); playback_idle_poll(10000); assert(!suspends);
    }
    fixture(); playback_idle_poll(0); playback_idle_poll(1000);
    phone_opened = true;
    assert(!bridge_phone_ready()); // A pending Suspend cannot authorize phone Start.
    accept(AVDTP_SI_SUSPEND, 5);
    playback_idle_poll(1001); assert(starts == 1 && !bridge_phone_ready());
    accept(AVDTP_SI_START, 5); assert(!bridge_phone_ready());
    playback_pcm.priming = 0; playback_pcm_sent(&playback_pcm); assert(bridge_phone_ready());
    bridge_phone_stop(); playback_idle_poll(1002); playback_idle_poll(2002); assert(suspends == 2);
    fixture(); suspend_idle();
    now += 60000; playback_idle_poll(now); assert(!starts && !closes);
    for (unsigned start = 0; start < 2; ++start) {
        fixture(); playback_idle_poll(0); playback_idle_poll(1000);
        if (start) { accept(AVDTP_SI_SUSPEND, 5); is_usb_streaming = true; playback_idle_poll(1001); }
        playback_idle_poll(start ? 4001 : 4000);
        assert(closes == 1 && !finish_scan_avdtp_codec);
        accept(AVDTP_SI_START, 5); assert(!media_tracker.streaming);
    }
    fixture(); suspend_error = 1; playback_idle_poll(0); playback_idle_poll(1000); assert(closes == 1);
    fixture(); suspend_idle(); start_error = 1; is_usb_streaming = true; playback_idle_poll(++now); assert(closes == 1);
    fixture(); suspend_idle(); encoder_ready = false; is_usb_streaming = true; playback_idle_poll(++now); assert(closes == 1 && !starts);
    fixture(); accept(AVDTP_SI_SUSPEND, 5); is_usb_streaming = true;
    playback_idle_poll(10000); assert(!starts); // An unsolicited peer stop cannot be reclaimed.
    fixture(); suspend_idle(); is_usb_streaming = profile_pending = true;
    playback_idle_poll(++now); assert(!starts);
    fixture(); now = UINT32_MAX - 500; suspend_idle(); assert(!closes);
    puts("idle playback: confirmed suspend/start, onset priming, preparation/mic fences, timeouts and stale accepts passed");
    return 0; // Also compiled under a renamed entry point by the USB verification suite.
}
