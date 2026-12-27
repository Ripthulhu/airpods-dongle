// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdatomic.h>
#include "../src/btstack/a2dp_priority.h"
#include <stdio.h>
#include <string.h>
static void playback_restart_channel_changed(void) {}
static bool playback_restart_pending(void) {return false;}
static bool playback_restart_preparing_relay(uint32_t time) {(void)time;return false;}
static bool playback_restart_signal(unsigned signal,bool local,bool accepted) {(void)signal;(void)local;(void)accepted;return false;}
#include "../src/btstack/playback_options.h"
#include "../src/btstack/playback_adjust.h"
#include "../src/btstack/playback_continuity.h"
static playback_continuity_t output_continuity;
static bool playback_transport_stale;
static playback_adjust_t playback_adjust;
static uint32_t usb_playback_revision;
static struct {bool active;} playback_claim;
static playback_usb_verification_t usb_game_verification;
static void playback_usb_verify_cancel(void) {memset(&usb_game_verification,0,sizeof(usb_game_verification));}
static bool playback_usb_verify_scope(bool activity) {(void)activity;return false;}
static bool playback_usb_verify_poll(uint32_t time) {(void)time;return false;}
static void playback_accessory_poll(void) {}
static void playback_usb_verify_sent(void) {}
#include "../src/tinyusb/dongle_protocol.h"

#define ERROR_CODE_SUCCESS 0
#define AVDTP_SI_DISCOVER 1
#define AVDTP_SI_GET_CAPABILITIES 2
#define AVDTP_SI_SET_CONFIGURATION 3
#define AVDTP_SI_GET_CONFIGURATION 4
#define AVDTP_SI_OPEN 6
#define AVDTP_SI_START 7
#define AVDTP_SI_SUSPEND 9
#define AVDTP_SI_GET_ALL_CAPABILITIES 12
static bool is_usb_streaming, phone_active, phone_opened, profile_pending;
static bool is_streaming;
static bool call_active, call_opened, call_capture;
static bool a2dp_connect_pending, a2dp_is_connected_flag, profile_reconnect;
static bool allow_switch_slot, finish_scan_avdtp_codec;
static bool aaceld_variable_allowed;
static unsigned codec_configuration_releases;
static void a2dp_codec_configuration_released(void) { ++codec_configuration_releases; }
static playback_options_t playback_options, profile_previous;
#include "playback_defaults.inc"
static unsigned priority_mode_changes;
void bt_hci_priority_transition(enum priority_reason reason) {
    if(reason==PRIORITY_ARM || reason==PRIORITY_OFF) {
        assert(playback_game.requested==(reason==PRIORITY_ARM));
        ++priority_mode_changes;
    }
}
static uint8_t address[6], profile_peer[6], game_peer[6], connected_address[6];
static uint8_t cur_active_device[6];
static struct { struct { uint16_t l2cap_media_cid; } *local_stream_endpoint; } sc;
static uint8_t cur_codec, cur_capability;
static uint32_t now, profile_since, game_session, delay_revision, actual_bitrate;
// This fixture delivers each synthetic report immediately before polling.
#define delay_arrived_ms now
static uint32_t reconnect_since, reconnect_delay = 1000;
static uint16_t reported_delay, aaceld_frame_sequence;
enum { PLAYBACK_RUNNING, PLAYBACK_SUSPENDING, PLAYBACK_SUSPENDED, PLAYBACK_STARTING, PLAYBACK_CLAIMING };
static unsigned playback_idle_phase;
static bool mic_prepare_open, mic_recovery_pending, mic_recovery_started;
static uint32_t mic_prepare_serial, mic_prepare_session, mic_recovery_since, mic_recovery_revision;
static uint16_t mic_recovery_cid;
static unsigned playback_recoveries;

static void *handleAAC;
typedef struct { uint32_t timeout; } btstack_timer_source_t;
typedef struct {
    uint16_t avdtp_cid, avrcp_cid, local_seid, remote_seid;
    bool streaming;
    uint8_t codec_ready_to_send;
    uint32_t time_audio_data_sent, samples_ready, acc_num_missed_samples, rtp_timestamp;
    uint16_t usb_trim_credit;
    uint64_t sample_debt;
    btstack_timer_source_t audio_timer;
} a2dp_media_sending_context_t;
static a2dp_media_sending_context_t media_tracker;
// The AVRCP channel is owned by avrcp_connection.c; this fixture keeps it beside the media session.
static uint16_t avrcp_connection_cid(void) { return media_tracker.avrcp_cid; }
static void playback_transport_recover(void *context) {(void)context;++playback_recoveries;media_tracker.streaming=false;}
static uint32_t audio_timer_interval=10, scheduled_interval, timer_adds, timer_removes;
static unsigned a2dp_sample_rate(void) { return 48000; }
static void btstack_run_loop_set_timer(btstack_timer_source_t *timer, uint32_t interval) {
    timer->timeout=now+interval+1u; scheduled_interval=interval+1u;
}
static void btstack_run_loop_remove_timer(btstack_timer_source_t *timer) { (void)timer; ++timer_removes; }
static void btstack_run_loop_add_timer(btstack_timer_source_t *timer) { (void)timer; ++timer_adds; }
static unsigned connects, disconnects, scans, keys_dropped;
static unsigned volume_releases;
static void bluetooth_volume_ownership_lost(void) { ++volume_releases; }
static bool slot_write_ok, inquiry_ok, slot_cleared;
static uint8_t pair_slot = 1, slot_written;
static unsigned selected_retirements;
static bool game_ready, game_eligible, send_synchronously;
static bool audio_owned=true;
static bool aacp_audio_owned(void) {return audio_owned;}
// USB identity changes are driven by usb_game_verification_test.c.
static struct {atomic_uint epoch;} encoder_job;
static uint32_t aacp_audio_ownership_epoch(void) {return 1;}
static uint32_t usb_mic_request_generation(void) {return 1;}
static bool connection_requested=true;
static bool aacp_takeover_pending(const uint8_t *peer) {return peer && peer[0] && connection_requested;}
typedef struct {uint32_t revision,age_ms,nonce;uint8_t flags,stage,action;} aacp_routing_state_t;
static aacp_routing_state_t routing_state={.revision=1};
static aacp_routing_state_t aacp_routing_state(void) {
    aacp_routing_state_t state=routing_state;
    state.flags=(audio_owned?2:0)|(connection_requested?4:0);return state;
}
static void aacp_routing_override(void) {
    if(!++routing_state.revision)++routing_state.revision;
    routing_state.nonce=routing_state.action=0;connection_requested=false;
}
static void aacp_routing_receipt(uint32_t nonce,uint8_t action) {routing_state.nonce=nonce;routing_state.action=action;}
void dongle_playback_connect_requested(void);
static bool model_known=true;
static uint32_t control_session=1;
static unsigned game_feedback_count;
static bool game_feedback_enabled;
static bool inspect_enabled;
static uint32_t inspect_deadline;
static void set_led_game_feedback(bool enabled) {++game_feedback_count;game_feedback_enabled=enabled;}
static bool pcm_warm=true;
static bool playback_pcm_warm(void) {return pcm_warm;}
static uint32_t buffer_serial;
static unsigned buffer_cancels;
static void aacp_receive_buffer_cancel(void) { ++buffer_cancels; }
static uint16_t buffer_target;
static uint8_t buffer_result;
void dongle_playback_receive_buffer_sent(uint32_t now);

static bool mic_requested, mic_active, usb_mic_wanted;
static bool usb_mic_requested(void) {return usb_mic_wanted;}
static bool aacp_mic_requested(void) { return mic_requested || call_capture; }
static bool aacp_mic_active(void) { return mic_active; }
static bool aacp_mic_uplink_active(void) {return mic_active;}
static bool aacp_takeover_request(const uint8_t *peer) {
    if(!peer || !peer[0] || mic_requested || mic_active)return false;
    aacp_routing_override();connection_requested=true;dongle_playback_connect_requested();return true;
}
static bool peer_address_valid(const uint8_t *p) { return p[0] != 0; }
static bool playback_profile_preflight(playback_options_t p, const uint8_t *peer) {
    (void)p; (void)peer; return true;
}
static void *get_device_addr(void) { return address; }
static uint32_t btstack_run_loop_get_time_ms(void) { return now; }
static int a2dp_source_disconnect(uint16_t cid) { (void)cid; ++disconnects; return 0; }
static uint16_t connect_cid=20;
static uint8_t connect_status;
static int avdtp_source_connect(uint8_t *peer, uint16_t *cid) {
    ++connects; memcpy(connected_address, peer, 6); *cid = connect_cid; return connect_status;
}
static void a2dp_demo_timer_stop(void *p) { (void)p; media_tracker.streaming = is_streaming = false; }
static void aacp_disconnect(void) {game_ready=false;}
static unsigned control_connects;
static uint8_t control_peer[6];
static void aacp_connect(uint8_t *peer) {++control_connects;memcpy(control_peer,peer,sizeof(control_peer));}
static struct {uint8_t peer[6];uint16_t cid;uint32_t since;} passive_attempt;
enum {AVDTP_SIGNALING_CONNECTION_OPENED=1,AVDTP_SIGNALING_CONNECTION_W4_L2CAP_DISCONNECTED};
typedef struct {uint8_t remote_addr[6];unsigned state;} avdtp_connection_t;
static avdtp_connection_t sdk_attempt;
static avdtp_connection_t *avdtp_get_connection_for_avdtp_cid(uint16_t cid) {return cid==20 ? &sdk_attempt : NULL;}
static unsigned passive_expirations;
static void signaling_connect_failed(uint16_t cid,const uint8_t address[6]);
static uint8_t avdtp_disconnect(uint16_t cid) {
    assert(cid==20 && !passive_attempt.cid && !a2dp_connect_pending && !media_tracker.avdtp_cid);
    signaling_connect_failed(cid,sdk_attempt.remote_addr); // The pinned profile emits its terminal event inline.
    ++passive_expirations;return 0;
}
static void aacp_route_avdtp_event(uint8_t stage,uint8_t status) {(void)stage;(void)status;}
static void aacp_media_disconnected(void) {aacp_disconnect();}
static void aacp_mic_recovery_failed(void) {}
static uint32_t aacp_control_session(void) { return control_session; }
static uint32_t aacp_receive_buffer_serial(void) { return buffer_serial; }
static uint16_t aacp_receive_buffer_last(void) { return buffer_target; }
static bool aacp_control_ready(void) { return game_ready; }
static bool bt_hci_selected_bond(const uint8_t peer[6]) {return !memcmp(peer,address,6);}
static bool aacp_secure_control_peer(const uint8_t peer[6]) {return game_ready && !memcmp(peer,address,6);}
static bool aacp_model_known(void) {return model_known;}
static bool playback_game_eligible(void) { return game_eligible; }
static uint8_t aacp_receive_buffer(uint16_t target) {
    if (buffer_result) return buffer_result;
    buffer_target=target;
    if (send_synchronously) {
        ++buffer_serial;
        dongle_playback_receive_buffer_sent(now);
    }
    return DONGLE_ACCEPTED;
}
static void playback_idle_poll(uint32_t time) { (void)time; }
static void playback_prepare_packet(void *context, uint32_t time) { (void)context; (void)time; }
static void (*audio_work_hook)(void);
static void playback_audio_work(uint32_t time) {
    if(audio_work_hook)audio_work_hook();
    if(media_tracker.codec_ready_to_send==2)playback_prepare_packet(&media_tracker,time);
}
static void playback_bitrate_poll(uint32_t time) {(void)time;}
static void playback_repair_refresh_poll(uint32_t time) {(void)time;}
static bool suspend_recovery_pending, phone_output_recovery;
static bool playback_phone_recovery_poll(void) {return false;}
static void l2cap_set_flushable_local_cid(uint16_t cid) { (void)cid; }
static void avrcp_disconnect(uint16_t cid) { (void)cid; }
static void avrcp_reconnect_reset(void) {}
static unsigned avrcp_schedules;
static void avrcp_reconnect_schedule(bool immediate) {assert(immediate);++avrcp_schedules;}
static void avrcp_reconnect_poll(uint32_t time) {(void)time;}
static void avrcp_playback_poll(uint32_t time) {(void)time;}
static void audio_slot_queue_init(void) {}
static uint8_t read_uint8_last_flash(void) { return pair_slot; }
static uint8_t saved_address[6]={1};
static bool bonded=true, policy_storage_ready=true, stored_automatic, policy_write_ok=true;
static unsigned policy_reads, policy_writes;
static uint8_t saved_game_ms=60;
static unsigned game_writes;
static bool read_game_buffer_ms(uint8_t *ms) {
    *ms=saved_game_ms;return policy_storage_ready;
}
static bool write_game_buffer_ms(uint8_t ms) {
    ++game_writes;
    if (!policy_storage_ready || !policy_write_ok) return false;
    saved_game_ms=ms;return true;
}
static bool read_reconnect_policy(bool *automatic) {
    ++policy_reads;*automatic=policy_storage_ready && stored_automatic;return policy_storage_ready;
}
static bool write_reconnect_policy(bool automatic) {
    ++policy_writes;if(!policy_write_ok)return false;stored_automatic=automatic;return true;
}
static void read_slot1_mac(uint8_t *peer) {memcpy(peer,saved_address,6);}
static void read_slot2_mac(uint8_t *peer) {read_slot1_mac(peer);}
typedef uint8_t link_key_t[16];
typedef uint8_t link_key_type_t;
static bool gap_get_link_key_for_bd_addr(const uint8_t *peer,link_key_t key,link_key_type_t *type) {
    (void)key;(void)type;return bonded && !memcmp(peer,saved_address,6);
}
static bool write_slot1_mac(const uint8_t *p) {
    static const uint8_t empty[6];
    assert(!memcmp(p, empty, 6));
    slot_written = 1; slot_cleared = slot_write_ok; return slot_write_ok;
}
static bool write_slot2_mac(const uint8_t *p) {
    bool result = write_slot1_mac(p); slot_written = 2; return result;
}
static void set_led_mode_off(void) {}
static inline void set_led_mode_on(void) {}
static void gap_drop_link_key_for_bd_addr(uint8_t *p) {
    assert(!memcmp(p, address, 6)); ++keys_dropped;
}
static inline void bt_hci_retire_selected_peer(void) { memset(address, 0, sizeof(address)); ++selected_retirements; }
static bool gap_start_scanning(void) { ++scans; return inquiry_ok; }
static uint16_t avdtp_subevent_signaling_connection_released_get_avdtp_cid(const uint8_t *p) {
    return (uint16_t)p[3] | (uint16_t)p[4] << 8;
}
static void aacEncClose(void **handle) { *handle = NULL; }
static void playback_encoder_close(void) {if(handleAAC)aacEncClose(&handleAAC);}
static void playback_encoder_mic_changed(void) { atomic_fetch_add(&encoder_job.epoch, 1u); }
void avdtp_source_establish_stream(void);

// The runner extracts these functions and this callback case from the firmware.
#include "playback_cancel.inc"
static void bt_hci_airpods_flush_timeout(bool enabled) {(void)enabled;}
#define PB_EVENT(kind,a,b) ((void)0)
#include "playback_lifecycle.inc"
#define UNUSED(x) (void)(x)
static uint16_t avdtp_subevent_streaming_connection_established_get_avdtp_cid(const uint8_t *p) {
    return (uint16_t)p[3] | (uint16_t)p[4] << 8;
}
static void avdtp_subevent_streaming_connection_established_get_bd_addr(const uint8_t *p, uint8_t *peer) {
    for (unsigned i=0;i<6;++i)peer[i]=p[10-i];
}
static uint8_t avdtp_subevent_streaming_connection_established_get_local_seid(const uint8_t *p) {return p[11];}
static uint8_t avdtp_subevent_streaming_connection_established_get_remote_seid(const uint8_t *p) {return p[12];}
static uint8_t avdtp_subevent_streaming_connection_established_get_status(const uint8_t *p) {return p[13];}
typedef uint8_t bd_addr_t[6];
#include "playback_media_established.inc"
static void media_established(uint16_t cid, const uint8_t peer[6], uint8_t status_code, unsigned size) {
    uint8_t event[14]={0xD1,12,0, (uint8_t)cid,(uint8_t)(cid>>8)};
    for(unsigned i=0;i<6;++i)event[10-i]=peer[i];
    event[11]=2;event[12]=3;event[13]=status_code;
    media_connection_established(event,(uint16_t)size);
}
#include "playback_release.inc"
static void signaling_released(uint16_t cid) {
    uint8_t event[5]={0xD1,3,0,(uint8_t)cid,(uint8_t)(cid>>8)};
    signaling_connection_released(event,sizeof(event));
}

static uint16_t avdtp_subevent_signaling_reject_get_avdtp_cid(const uint8_t *p) {
    return (uint16_t)p[3] | (uint16_t)p[4] << 8;
}
static inline uint8_t avdtp_subevent_signaling_reject_get_is_initiator(const uint8_t *p) {return p[6];}
static inline uint8_t avdtp_subevent_signaling_reject_get_local_seid(const uint8_t *p) {return p[5];}
static uint8_t avdtp_subevent_signaling_reject_get_signal_identifier(const uint8_t *p) {return p[7];}
static bool playback_park_unowned_open(bool rejected_start) {(void)rejected_start;return false;} // SEP state is exercised by playback_idle_test.
static bool playback_shared_pause_refused(void) {return false;}
#include "playback_reject.inc"
static void signaling_rejected(uint16_t cid, uint8_t seid, uint8_t signal, uint8_t initiator, bool general, unsigned size) {
    const uint8_t event[8]={0xD1,6,(uint8_t)(general?0x1E:0x1D),(uint8_t)cid,(uint8_t)(cid>>8),seid,initiator,signal};
    signaling_command_rejected((uint8_t *)event,(uint16_t)size);
}
static uint16_t avdtp_subevent_streaming_connection_released_get_avdtp_cid(const uint8_t *p) {
    return (uint16_t)p[3] | (uint16_t)p[4] << 8;
}
static inline uint8_t avdtp_subevent_streaming_connection_released_get_local_seid(const uint8_t *p) {return p[5];}
#include "playback_media_released.inc"
static void media_released(uint16_t cid, uint8_t seid, unsigned size) {
    const uint8_t event[6]={0xD1,4,0,(uint8_t)cid,(uint8_t)(cid>>8),seid};
    media_connection_released((uint8_t *)event,(uint16_t)size);
}

static void media_failure_fixture(void) {
    memcpy(address,(uint8_t[]){1,2,3,4,5,6},6);
    memcpy(cur_active_device,address,6);
    a2dp_is_connected_flag=a2dp_accept_incoming=finish_scan_avdtp_codec=true;
    a2dp_connect_pending=profile_pending=profile_reconnect=false;
    is_usb_streaming=phone_active=phone_opened=mic_requested=mic_active=call_active=call_capture=false;
    audio_owned=false;
    media_tracker=(a2dp_media_sending_context_t){.avdtp_cid=70,.local_seid=2,.remote_seid=3};
    playback_idle_phase=PLAYBACK_RUNNING;
    playback_game=(playback_game_t){0};game_ready=game_eligible=false;
    connects=disconnects=avrcp_schedules=0;reconnect_delay=1000;
}

static void receiver_repair_follows_selected_pair(void) {
    // Reusing the same CID and SEID cannot carry a deferred command or its receipt.
    for(unsigned sent=0;sent<2;++sent) {
        media_failure_fixture();
        playback_game_queued(&playback_game,150,100,10);
        if(sent) playback_game_observe_send(&playback_game,101,11,150,1);
        unsigned before=buffer_cancels;
        media_established(69,address,0,14);
        assert((playback_game.waiting_tx || playback_game.waiting_report) && buffer_cancels==before);
        media_established(70,address,0,14);
        assert(buffer_cancels==before+!sent);
        assert(!playback_game.waiting_tx && !playback_game.waiting_report);
        assert(!playback_game_fresh_report(&playback_game,2,250,102));
        assert(playback_game.repairing_receiver && !playback_game.requested && !playback_game.low_sent);
    }
    media_failure_fixture();
    memcpy(game_peer,address,6);game_session=control_session;
    playback_game=(playback_game_t){.low_sent=true,.changed=true,.restore_failed=true,
        .requested=true,.target=150,.phase=GAME_FAILED};
    media_established(70,address,0,14);
    assert(playback_game.repairing_receiver && !playback_game.restore_failed);
    // Both pair slots can have an ACL. Selecting a different pair discards the old obligation.
    address[5]^=1;dongle_playback_poll();
    assert(playback_game.requested && !playback_game.changed && !playback_game.repairing_receiver);
    assert(!playback_game.waiting_tx && !playback_game.waiting_report);
}

static void startup_rejection_cannot_leave_connected_but_silent_output(void) {
    const uint8_t signals[]={AVDTP_SI_DISCOVER,AVDTP_SI_GET_CAPABILITIES,
        AVDTP_SI_GET_ALL_CAPABILITIES,AVDTP_SI_SET_CONFIGURATION,AVDTP_SI_OPEN,
        AVDTP_SI_START,AVDTP_SI_SUSPEND};
    for(unsigned general=0;general<2;++general) {
        for(unsigned i=0;i<sizeof(signals);++i) {
            media_failure_fixture();
            uint8_t seid=i<3?0:2;
            signaling_rejected(70,seid,signals[i],1,general!=0,8);
            assert(disconnects==1 && !finish_scan_avdtp_codec && !media_tracker.streaming);
            assert(!avrcp_schedules && !audio_owned);
        }
    }
    for(unsigned stale=0;stale<5;++stale) {
        media_failure_fixture();
        if(stale==0)address[0]^=1;
        signaling_rejected(stale==1?69:70,stale==4?3:2,AVDTP_SI_OPEN,stale==2?0:1,false,stale==3?7:8);
        assert(!disconnects && finish_scan_avdtp_codec);
    }
    media_failure_fixture();
    signaling_rejected(70,2,AVDTP_SI_GET_CONFIGURATION,1,false,8);
    assert(!disconnects && finish_scan_avdtp_codec); // A read-only query rejection is not a startup failure.
}

static void media_release_cannot_leave_connected_but_silent_output(void) {
    for(unsigned intentional_profile=0;intentional_profile<2;++intentional_profile) {
        media_failure_fixture();
        media_tracker.streaming=is_streaming=true;
        profile_pending=profile_reconnect=intentional_profile!=0;
        media_released(70,2,6);
        assert(disconnects==1 && !finish_scan_avdtp_codec && !media_tracker.streaming && !is_streaming);
        assert(profile_pending==(intentional_profile!=0) && profile_reconnect==(intentional_profile!=0));
        assert(a2dp_accept_incoming && !audio_owned && !avrcp_schedules);
    }
    for(unsigned stale=0;stale<4;++stale) {
        media_failure_fixture();
        media_tracker.streaming=is_streaming=true;
        if(stale==0)address[0]^=1;
        media_released(stale==1?69:70,stale==2?3:2,stale==3?5:6);
        assert(!disconnects && media_tracker.streaming && finish_scan_avdtp_codec);
    }
}

static void media_open_failure_retires_only_the_current_output(void) {
    (void)&playback_encoder_failed;
    (void)&avdtp_subevent_streaming_connection_established_get_bd_addr;
    for(unsigned active_input=0;active_input<3;++active_input) {
        memcpy(address,(uint8_t[]){1,2,3,4,5,6},6);
        memcpy(cur_active_device,address,6);
        a2dp_is_connected_flag=a2dp_accept_incoming=finish_scan_avdtp_codec=true;
        a2dp_connect_pending=profile_pending=profile_reconnect=false;
        is_usb_streaming=active_input==1;
        phone_active=phone_opened=active_input==2;
        mic_requested=mic_active=false;
        audio_owned=active_input!=0;
        media_tracker=(a2dp_media_sending_context_t){.avdtp_cid=70,.local_seid=2,.remote_seid=3};
        playback_idle_phase=PLAYBACK_RUNNING;
        playback_game=(playback_game_t){0};game_ready=game_eligible=false;
        connects=disconnects=avrcp_schedules=0;reconnect_delay=1000;
        uint8_t other[6]={7,8,9,10,11,12};
        media_established(69,address,0x67,14);
        media_established(70,other,0x67,14);
        media_established(70,address,0x67,13);
        address[0]^=1;
        media_established(70,cur_active_device,0x67,14);
        address[0]^=1;
        assert(!disconnects && finish_scan_avdtp_codec);
        media_established(70,address,0x67,14);
        assert(disconnects==1 && !finish_scan_avdtp_codec && !media_tracker.streaming);
        assert(!avrcp_schedules && a2dp_accept_incoming && audio_owned==(active_input!=0));
        now=100;dongle_playback_poll();assert(!connects);
        signaling_released(70);
        now=1099;dongle_playback_poll();assert(!connects);
        now=1100;dongle_playback_poll();assert(connects==1 && a2dp_connect_pending);
        assert(!memcmp(connected_address,address,6));
        // A late failure from the retired CID cannot tear down its replacement.
        a2dp_is_connected_flag=true;a2dp_connect_pending=false;finish_scan_avdtp_codec=true;
        media_tracker.rtp_timestamp=1920;
        aaceld_frame_sequence=5;
        media_established(70,address,0x67,14);assert(disconnects==1 && finish_scan_avdtp_codec);
        assert(media_tracker.rtp_timestamp==1920 && aaceld_frame_sequence==5);
        media_established(media_tracker.avdtp_cid,address,0,14);
        assert(disconnects==1 && avrcp_schedules==1 && !media_tracker.streaming);
        assert(media_tracker.rtp_timestamp==0 && aaceld_frame_sequence==1);
        assert(playback_idle_phase==(audio_owned?PLAYBACK_SUSPENDED:PLAYBACK_RUNNING));
        assert(audio_owned==(active_input!=0)); // Recovery never claims a standby route or sends Play.
    }
    audio_owned=true;is_usb_streaming=phone_active=phone_opened=false;
}

static void headset_presence_follows_current_signaling(void) {
    // Media/AACP can be idle while the actual headset profile remains connected.
    a2dp_is_connected_flag=true;media_tracker.avdtp_cid=70;
    aaceld_variable_allowed=true;
    media_tracker.streaming=game_ready=false;
    assert(get_a2dp_connected_flag());
    signaling_released(69);
    assert(get_a2dp_connected_flag() && media_tracker.avdtp_cid==70 && aaceld_variable_allowed);
    signaling_released(70);
    assert(!get_a2dp_connected_flag() && media_tracker.avdtp_cid==0 && !aaceld_variable_allowed);

    // A late release from the old connection cannot hide a newly connected pair.
    a2dp_is_connected_flag=true;media_tracker.avdtp_cid=71;
    aaceld_variable_allowed=true;
    signaling_released(70);
    assert(get_a2dp_connected_flag() && media_tracker.avdtp_cid==71 && aaceld_variable_allowed);
    signaling_released(71);
    assert(!get_a2dp_connected_flag() && media_tracker.avdtp_cid==0 && !aaceld_variable_allowed);
}

static void pairing_cannot_reconnect_an_unsaved_ram_peer(void) {
    static const uint8_t old_peer[6] = {1, 2, 3, 4, 5, 6};
    static const uint8_t new_peer[6] = {7, 8, 9, 10, 11, 12};
    static const uint8_t empty[6];
    for (unsigned slot = 1; slot <= 2; ++slot) {
        for (unsigned stored = 0; stored <= 1; ++stored) {
            for (unsigned inquiry = 0; inquiry <= 1; ++inquiry) {
                pair_slot = (uint8_t)slot;
                slot_write_ok = stored != 0; inquiry_ok = inquiry != 0;
                slot_cleared = false; slot_written = 0;
                connects = disconnects = scans = keys_dropped = selected_retirements = 0;
                call_active = call_opened = call_capture = mic_requested = mic_active = is_usb_streaming = false;
                phone_active = phone_opened = profile_pending = profile_reconnect = a2dp_connect_pending = false;
                a2dp_is_connected_flag = a2dp_accept_incoming = true;
                media_tracker = (a2dp_media_sending_context_t){.avdtp_cid = 10};
                memcpy(address, old_peer, sizeof(address));
                assert(avdtp_disconnect_and_scan() == (stored && inquiry));
                assert(slot_written == slot && slot_cleared == (stored != 0));
                assert(keys_dropped == stored && scans == stored);
                assert(!memcmp(address, stored ? empty : old_peer, sizeof(address)));
                assert(selected_retirements == stored);
                signaling_released(10);
                // A failed Pair cannot leave its old automatic permission alive.
                assert(bridge_phone_open() == !stored);
                avdtp_source_establish_stream();
                assert(!connects && !a2dp_connect_pending);
                if(!stored){assert(aacp_takeover_request(address));avdtp_source_establish_stream();assert(connects==1);}
                if (stored) {
                    // The HCI discovery handler may make a genuinely selected new pair connectable again.
                    memcpy(address, new_peer, sizeof(address));
                    assert(aacp_takeover_request(address));
                    assert(bridge_phone_open() && connects == 1 && a2dp_connect_pending);
                    assert(!memcmp(connected_address, new_peer, sizeof(new_peer)));
                }
            }
        }
    }
    pair_slot = 1;
    call_opened = phone_opened = false;
}

static void selected_pair_waits_for_the_old_signaling_release(void) {
    static const uint8_t old_peer[6] = {1, 2, 3, 4, 5, 6};
    static const uint8_t new_peer[6] = {7, 8, 9, 10, 11, 12};
    for (unsigned slot = 1; slot <= 2; ++slot) {
        pair_slot = (uint8_t)slot;
        slot_write_ok = inquiry_ok = true;
        connects = disconnects = scans = keys_dropped = selected_retirements = 0;
        call_active = call_opened = call_capture = mic_requested = mic_active = is_usb_streaming = false;
        phone_active = phone_opened = profile_pending = profile_reconnect = a2dp_connect_pending = false;
        a2dp_is_connected_flag = a2dp_accept_incoming = true;
        media_tracker = (a2dp_media_sending_context_t){.avdtp_cid = 10};
        reconnect_since = now = 0; reconnect_delay = 1000;
        memcpy(address, old_peer, sizeof(address));
        assert(avdtp_disconnect_and_scan());
        avdtp_source_establish_stream(); // An empty Pair target cannot re-arm old-peer retries.
        assert(!a2dp_accept_incoming && !connects && !a2dp_connect_pending);
        memcpy(address, new_peer, sizeof(address)); // Genuine inquiry selection arrives before the old CID retires.
        assert(aacp_takeover_request(address));
        avdtp_source_establish_stream();
        assert(!connects && !a2dp_connect_pending && media_tracker.avdtp_cid == 10);
        signaling_released(10);
        now = 1000; dongle_playback_poll();
        assert(connects == 1 && a2dp_connect_pending);
        assert(!memcmp(connected_address, new_peer, sizeof(new_peer)) && media_tracker.avdtp_cid == 20);
        signaling_released(10); // A late old release cannot cancel the replacement attempt.
        assert(a2dp_connect_pending && media_tracker.avdtp_cid == 20);
    }
    pair_slot = 1;
}

static void profile_then_pair(bool storage_succeeds, bool inquiry_succeeds) {
    static const uint8_t old_peer[6] = {1, 2, 3, 4, 5, 6};
    playback_options = (playback_options_t){0};
    playback_game = (playback_game_t){0};
    media_tracker.avdtp_cid = 10;
    a2dp_is_connected_flag = a2dp_accept_incoming = true;
    a2dp_connect_pending = profile_pending = profile_reconnect = false;
    memcpy(address, old_peer, 6);
    connects = disconnects = scans = keys_dropped = 0;
    slot_cleared = false;
    slot_write_ok = storage_succeeds; inquiry_ok = inquiry_succeeds; now = 100;

    assert(dongle_playback_configure(3, 0, 128000) == DONGLE_ACCEPTED);
    assert(profile_pending && profile_reconnect && disconnects == 1);
    // Pair supersedes the profile while the asynchronous disconnect is outstanding.
    assert(avdtp_disconnect_and_scan() == (storage_succeeds && inquiry_succeeds));
    assert(a2dp_is_connected_flag && media_tracker.avdtp_cid == 10);
    assert(!profile_pending && !profile_reconnect && !a2dp_accept_incoming);
    assert(slot_cleared == storage_succeeds);
    assert(scans == (unsigned)storage_succeeds && keys_dropped == (unsigned)storage_succeeds);
    assert(playback_options.codec == 3 && playback_options.bitrate == 128000);
    dongle_playback_poll();
    assert(connects == 0 && !a2dp_connect_pending);

    signaling_released(10);
    assert(!a2dp_is_connected_flag && media_tracker.avdtp_cid == 0);
    dongle_playback_poll();
    now += 16000;
    dongle_playback_poll();
    assert(connects == 0 && !a2dp_connect_pending && !a2dp_accept_incoming);
    assert(!profile_pending && !profile_reconnect && disconnects == 2);

    // A later legitimate profile request still reconnects the newly selected peer.
    address[0] = 7;
    a2dp_is_connected_flag = true; media_tracker.avdtp_cid = 11;
    assert(dongle_playback_configure(2, 0, 174000) == DONGLE_ACCEPTED);
    assert(profile_pending && profile_reconnect && disconnects == 3);
    signaling_released(11);
    dongle_playback_poll();
    assert(connects == 1 && a2dp_connect_pending && a2dp_accept_incoming);
    assert(!memcmp(connected_address, address, 6) && memcmp(connected_address, old_peer, 6));
    assert(!profile_reconnect && profile_pending);
}

static void game_receipts_follow_actual_send(void) {
    for (unsigned synchronous=0; synchronous<2; ++synchronous) {
        playback_game=(playback_game_t){0};
        profile_pending=profile_reconnect=a2dp_connect_pending=false;
        a2dp_is_connected_flag=true;
        // The relay prepares the target while suspended, including deferred control sends.
        game_ready=game_eligible=phone_opened=true;
        is_usb_streaming=media_tracker.streaming=false;
        memcpy(game_peer,address,6); game_session=1;
        buffer_serial=delay_revision=0; reported_delay=1500; buffer_result=0;
        send_synchronously=synchronous!=0; now=100;
        playback_game_request(&playback_game,true);
        dongle_playback_poll(); now+=500; dongle_playback_poll();
        assert(playback_game.changed);
        if (!synchronous) {
            assert(playback_game.waiting_tx && playback_game.phase==GAME_PENDING);
            // A report before the deferred send must not confirm that send.
            ++delay_revision; ++buffer_serial;
            dongle_playback_receive_buffer_sent(++now);
        }
        assert(!playback_game.waiting_tx && playback_game.waiting_report);
        assert(playback_game.phase==GAME_SENT);
        dongle_playback_poll(); assert(playback_game.phase==GAME_SENT);
        ++delay_revision; reported_delay=600; ++now; dongle_playback_poll();
        assert(playback_game.phase==GAME_CONFIRMED);
        media_tracker.streaming=true; dongle_playback_poll();
        assert(playback_game.phase==GAME_CONFIRMED && playback_game.changed);
        media_tracker.streaming=false; dongle_playback_poll();
        assert(playback_game.phase==GAME_CONFIRMED && playback_game.changed);
        playback_game_request(&playback_game,false);
        send_synchronously=true; dongle_playback_poll();
        assert(playback_game.phase==GAME_RESTORING && playback_game.waiting_report);
        ++delay_revision; reported_delay=1500; ++now; dongle_playback_poll();
        assert(!playback_game.changed && playback_game.phase==GAME_OFF);
    }
    playback_game=(playback_game_t){0}; playback_game_request(&playback_game,true);
    now=100; dongle_playback_poll(); now+=500;
    buffer_result=DONGLE_BUSY; dongle_playback_poll();
    assert(!playback_game.changed && !playback_game.waiting_tx);
    buffer_result=0; now+=9; dongle_playback_poll();
    assert(!playback_game.changed && !playback_game.waiting_tx);
    ++now; dongle_playback_poll();
    assert(playback_game.phase==GAME_SENT);
    // A high live report drains only on the 60 ms route.
    phone_opened=false;is_usb_streaming=true;
    playback_game=(playback_game_t){0}; media_tracker.streaming=true;
    playback_game_request(&playback_game,true);
    now+=10000; dongle_playback_poll(); now+=500; dongle_playback_poll();
    assert(playback_game.phase==GAME_SENT && playback_game.changed);
    ++delay_revision; reported_delay=1590; ++now; dongle_playback_poll();
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    assert(!playback_adjust_busy(&playback_adjust));
#else
    assert(playback_adjust.pending && playback_adjust.interval==11);
    assert(playback_game.phase==GAME_PENDING);
    playback_adjust_start(&playback_adjust,now);
    now+=990; playback_adjust_sent(&playback_adjust,43200,now,true);
    dongle_playback_poll();
#endif
    assert(!playback_adjust_busy(&playback_adjust) && playback_game.phase==GAME_CONFIRMED);
    assert(media_tracker.streaming);
}

static void saved_pair_reconnects_with_backoff(void) {
    connection_requested=true;
    playback_game=(playback_game_t){0}; game_ready=game_eligible=false;
    a2dp_is_connected_flag=a2dp_connect_pending=profile_pending=profile_reconnect=false;
    a2dp_accept_incoming=true; address[0]=1;
    reconnect_since=connects=0; reconnect_delay=1000;
    now=999; dongle_playback_poll(); assert(connects==0);
    now=1000; dongle_playback_poll(); assert(connects==1 && a2dp_connect_pending);
    now=1001; dongle_playback_poll(); assert(connects==1);
    a2dp_connect_pending=false;
    now=3000; dongle_playback_poll(); assert(connects==1);
    now=3001; dongle_playback_poll(); assert(connects==2 && a2dp_connect_pending);
    // A successful connection resets the wait before the next case return.
    a2dp_connect_pending=false; a2dp_is_connected_flag=true;
    now=5000; dongle_playback_poll(); assert(reconnect_delay==1000);
    a2dp_is_connected_flag=false;
    now=5999; dongle_playback_poll(); assert(connects==2);
    now=6000; dongle_playback_poll(); assert(connects==3);
    // Pairing cancellation, profile negotiation and invalid identity inhibit retries.
    a2dp_connect_pending=false; a2dp_accept_incoming=false;
    now+=100000; dongle_playback_poll(); assert(connects==3);
    a2dp_accept_incoming=true; profile_pending=true; profile_since=now;
    memcpy(profile_peer,address,6);
    ++now; dongle_playback_poll(); assert(connects==3 && profile_pending);
    profile_pending=false; address[0]=0;
    now+=100000; dongle_playback_poll(); assert(connects==3);
    address[0]=1; reconnect_since=UINT32_MAX-500; reconnect_delay=1000;
    now=498; dongle_playback_poll(); assert(connects==3);
    now=499; dongle_playback_poll(); assert(connects==4);
    for (unsigned attempt=0; attempt<6; ++attempt) {
        a2dp_connect_pending=false; now+=reconnect_delay; dongle_playback_poll();
        assert(connects==5+attempt && reconnect_delay<=8000);
    }
}

static void standalone_boot_waits_for_explicit_connect_in_normal_mode(void) {
    assert(a2dp_accept_incoming && !playback_game.requested && playback_game.phase==GAME_OFF);
    connection_requested=false;
    address[0]=1; now=1000;
    dongle_playback_poll();
    avdtp_source_establish_stream();
    assert(!connects && !a2dp_connect_pending);
    now+=60000;dongle_playback_poll();
    assert(!connects && a2dp_accept_incoming); // The saved buds may still initiate their own return.
    connection_requested=true;
    avdtp_source_establish_stream();
    assert(connects==1 && a2dp_connect_pending);
    a2dp_is_connected_flag=game_ready=game_eligible=send_synchronously=true;
    a2dp_connect_pending=false; now+=1000;
    dongle_playback_poll();
    assert(!playback_game.requested && playback_game.waiting_report && buffer_target==150);
    ++delay_revision;reported_delay=1500;++now;dongle_playback_poll();
    assert(!playback_game.changed && !playback_game.waiting_report && playback_game.phase==GAME_OFF);
    assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED);
    now+=500;dongle_playback_poll();
    assert(!playback_game.changed && !playback_game.waiting_report && buffer_target==150);
    is_usb_streaming=media_tracker.streaming=true;dongle_playback_poll();
    now+=500;dongle_playback_poll();
    assert(playback_game.waiting_report && buffer_target==PLAYBACK_GAME_DEFAULT_MS);
    ++delay_revision; reported_delay=600; ++now; dongle_playback_poll();
    assert(playback_game.phase==GAME_CONFIRMED);
    is_usb_streaming=media_tracker.streaming=false;
}
static void game_waits_for_encoder_warmup(void) {
    playback_game=(playback_game_t){0};playback_game_request(&playback_game,true);
    media_tracker.streaming=is_usb_streaming=game_ready=game_eligible=true;
    pcm_warm=false;now+=10000;
    dongle_playback_poll();now+=1000;dongle_playback_poll();
    assert(!playback_game.changed);
    pcm_warm=true;++now;dongle_playback_poll();
    now+=499;dongle_playback_poll();assert(!playback_game.changed);
    ++now;dongle_playback_poll();assert(playback_game.changed && playback_game.waiting_report);
}


static uint64_t prepare_live_adjustment(unsigned interval) {
    playback_game=(playback_game_t){.requested=true,.changed=true,.target=PLAYBACK_GAME_DEFAULT_MS,
                                    .phase=GAME_CONFIRMED,.active=true};
    profile_pending=profile_reconnect=a2dp_connect_pending=false;
    game_ready=game_eligible=is_usb_streaming=media_tracker.streaming=pcm_warm=true;
    phone_active=phone_opened=mic_requested=mic_active=false;
    memcpy(game_peer,address,6); game_session=1;
    send_synchronously=true; buffer_result=0;
    now+=20000;
    playback_adjust=(playback_adjust_t){.running=true,.interval=(uint8_t)interval,
                                       .started=now-20,.target=PLAYBACK_GAME_DEFAULT_MS};
    media_tracker.time_audio_data_sent=now-5;
    media_tracker.samples_ready=960; media_tracker.acc_num_missed_samples=12345;
    timer_adds=timer_removes=scheduled_interval=0;
    // Independent source-time calculation, including the fractional frame debt.
    uint64_t debt=960u*99000u+12345u+(uint64_t)5u*48000u*(interval==9 ? 110u : 90u);
    return debt*interval/10u;
}
static void assert_adjustment_normalized(uint64_t expected) {
    assert(!playback_adjust_busy(&playback_adjust));
    assert((uint64_t)media_tracker.samples_ready*99000u+
           media_tracker.acc_num_missed_samples==expected);
    assert(media_tracker.time_audio_data_sent==now);
    assert(scheduled_interval==10 && media_tracker.audio_timer.timeout==now+10);
    assert(timer_adds==1 && timer_removes==1 && media_tracker.streaming);
}
static void microphone_and_toggle_cancel_live_clock(void) {
    for (unsigned interval=9;interval<=11;interval+=2) {
        for (unsigned remote=0;remote<2;++remote) {
            uint64_t expected=prepare_live_adjustment(interval);
            mic_requested=!remote; mic_active=remote!=0;
            dongle_playback_poll();
            assert_adjustment_normalized(expected);
            assert(buffer_target==150); // Capture restores the normal receive buffer.
            // Repeated polling must not accrue or convert that debt a second time.
            dongle_playback_poll();
            assert_adjustment_normalized(expected);
        }
        uint64_t expected=prepare_live_adjustment(interval);
        assert(dongle_playback_game_mode(false)==DONGLE_ACCEPTED);
        assert_adjustment_normalized(expected);
        assert(!playback_game.requested);
        // A timeout clears running inside the policy; retain its prior clock domain.
        expected=prepare_live_adjustment(interval);
        playback_adjust.started=now-10000;
        dongle_playback_poll();
        assert_adjustment_normalized(expected);
        assert(playback_game.failed);
    }
    uint64_t unused=prepare_live_adjustment(11); (void)unused;
    media_tracker.streaming=false;
    playback_adjust_cancel_stream(&media_tracker,now,11);
    assert(!playback_adjust_busy(&playback_adjust));
    assert(media_tracker.samples_ready==960 && media_tracker.acc_num_missed_samples==12345);
    assert(!timer_adds && !timer_removes); // A stopped stream must never be restarted.
    mic_requested=mic_active=false;
}

static unsigned completed_source_frames,post_prepare_change;
static void prepare_crosses_clock_tick(void) {
    audio_work_hook=NULL;
    ++now;
    // Match fill_aac_audio_buffer's fresh clock read and debit after tempo preparation.
    playback_clock_accrue(&media_tracker,now);
    playback_clock_debit(&media_tracker,completed_source_frames,playback_adjust.interval);
    if(post_prepare_change==1)game_peer[0]^=0x80;
    else if(post_prepare_change==2)++control_session;
    else if(post_prepare_change==3)game_eligible=false;
}
static void game_policy_uses_post_preparation_clock(void) {
    const uint32_t starts[]={123400u,UINT32_MAX};
    for(unsigned wrap=0;wrap<sizeof starts/sizeof *starts;++wrap)
    for(unsigned interval=9;interval<=11;interval+=2)
    for(unsigned balance=0;balance<3;++balance)
    for(post_prepare_change=0;post_prepare_change<4;++post_prepare_change) {
        control_session=1;
        (void)prepare_live_adjustment(interval);
        now=starts[wrap];playback_adjust.started=now-20u;
        media_tracker.time_audio_data_sent=now;
        media_tracker.samples_ready=balance==0?586u:480u;
        media_tracker.acc_num_missed_samples=0;media_tracker.sample_debt=0;
        completed_source_frames=balance==2?482u:480u;
        media_tracker.codec_ready_to_send=0;
        a2dp_is_connected_flag=true;mic_prepare_open=mic_recovery_pending=false;
        playback_game.requested=false;
        // Source-time oracle includes exactly one elapsed millisecond, never UINT32_MAX.
        int64_t expected=(int64_t)media_tracker.samples_ready*99000u+
            (int64_t)48000u*(interval==9?110u:90u)-
            (int64_t)completed_source_frames*10u*(99000u/interval);
        expected=expected*interval/10;
        audio_work_hook=prepare_crosses_clock_tick;
        dongle_playback_poll();
        assert(!audio_work_hook && now==starts[wrap]+1u);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        if(media_tracker.time_audio_data_sent!=now)
            fprintf(stderr,"stale poll interval=%u wrap=%u balance=%u change=%u ready=%u remainder=%u time=%u actual=%u\n",
                interval,wrap,balance,post_prepare_change,media_tracker.samples_ready,
                media_tracker.acc_num_missed_samples,media_tracker.time_audio_data_sent,now);
        assert(media_tracker.time_audio_data_sent==now);
        assert(scheduled_interval==10 && media_tracker.audio_timer.timeout==now+10u);
        assert(timer_adds==1 && timer_removes==1 && buffer_target==150);
        assert(media_tracker.samples_ready==(expected>0?(uint32_t)(expected/99000u):0));
        assert(media_tracker.acc_num_missed_samples==(expected>0?(uint32_t)(expected%99000u):0));
        assert(media_tracker.sample_debt==(expected<0?(uint64_t)-expected:0));
        assert(media_tracker.samples_ready<1000 && media_tracker.sample_debt<1000u*99000u);
        dongle_playback_poll(); // The same target cannot debit or rescale the clock twice.
        assert(media_tracker.time_audio_data_sent==now);
        assert(media_tracker.samples_ready==(expected>0?(uint32_t)(expected/99000u):0));
        assert(media_tracker.acc_num_missed_samples==(expected>0?(uint32_t)(expected%99000u):0));
        assert(media_tracker.sample_debt==(expected<0?(uint64_t)-expected:0));
    }
    control_session=1;game_session=1;game_eligible=true;
    puts("Game policy: fresh post-preparation clock, wrap and signed source credit survive target, peer, session and eligibility changes");
}


static void microphone_prepares_normal_buffer_and_binds_repair(bool call) {
    prepare_live_adjustment(11);
    mic_requested=call_capture=false;
    bool *demand=call?&call_capture:&mic_requested;
    a2dp_is_connected_flag=finish_scan_avdtp_codec=true;
    media_tracker.local_seid=5; media_tracker.avdtp_cid=10;
    playback_idle_phase=PLAYBACK_RUNNING;
    mic_prepare_open=mic_recovery_pending=mic_recovery_started=false;
    *demand=true; buffer_serial=20; delay_revision=10;
    assert(!dongle_playback_mic_ready());
    // A fresh Pico boot may meet AirPods retaining a low target before local metadata arrives.
    playback_adjust_cancel(&playback_adjust);
    playback_game.changed=false; game_eligible=false; model_known=false;
    dongle_playback_poll(); assert(!dongle_playback_mic_ready());
    model_known=game_eligible=true;
    dongle_playback_poll(); assert(buffer_target==150 && playback_game.waiting_report);
    assert(playback_game.requested && !dongle_playback_mic_ready());
    uint32_t sent=playback_game.sent_since;
    ++delay_revision; reported_delay=7000; now=sent+300; dongle_playback_poll();
    assert(playback_game.waiting_report && !dongle_playback_mic_ready());
    ++delay_revision; reported_delay=1500; now=sent+499; dongle_playback_poll();
    assert(!dongle_playback_mic_ready());
    ++now; dongle_playback_poll(); assert(dongle_playback_mic_ready());
    // An old normal-buffer receipt cannot authorize capture on a new control session.
    ++control_session; assert(!dongle_playback_mic_ready());
    dongle_playback_poll(); assert(playback_game.waiting_report && !dongle_playback_mic_ready());
    sent=playback_game.sent_since; ++delay_revision; now=sent+500; dongle_playback_poll();
    assert(dongle_playback_mic_ready());
    // A missing model/profile after AACP reconnect is not evidence that an old
    // Game Mode request stopped applying on the already-connected AirPods.
    playback_game.changed=true; playback_game.target=PLAYBACK_GAME_DEFAULT_MS; game_eligible=false;
    assert(!dongle_playback_mic_ready());
    playback_game.changed=false; playback_game.waiting_tx=true;
    assert(!dongle_playback_mic_ready());
    playback_game.waiting_tx=false; playback_game.waiting_report=true;
    assert(!dongle_playback_mic_ready());
    playback_game.waiting_report=false; playback_game.restore_failed=true;
    assert(!dongle_playback_mic_ready());
    // A failed fresh-150 attempt can be retried once by actually closing/opening capture.
    game_eligible=true; playback_game.changed=true; playback_game.target=150;
    *demand=false; dongle_playback_poll(); assert(playback_game.restore_failed);
    *demand=true; dongle_playback_poll();
    assert(!playback_game.restore_failed && playback_game.waiting_report);
    sent=playback_game.sent_since; ++delay_revision; now=sent+500; dongle_playback_poll();
    assert(dongle_playback_mic_ready());
    // A close/open coalesced by USB callbacks has final wanted=true, but a new revision.
    playback_game.restore_failed=playback_game.changed=true; playback_game.target=150;
    ++control_session; dongle_playback_poll();
    assert(playback_game.restore_failed); // An ordinary AACP session change is not a user retry.
    dongle_playback_mic_request_changed(); dongle_playback_poll();
    assert(!playback_game.restore_failed && playback_game.waiting_report);
    sent=playback_game.sent_since; ++delay_revision; now=sent+500; dongle_playback_poll();
    assert(dongle_playback_mic_ready());
    // Reopening during physical cleanup cannot clear that operation's failure guard.
    playback_game.restore_failed=true; mic_active=true;
    *demand=false; dongle_playback_poll(); *demand=true; dongle_playback_poll();
    assert(playback_game.restore_failed && !dongle_playback_mic_ready());
    playback_game.restore_failed=false; playback_game.changed=false;
    *demand=false; mic_active=true; playback_recoveries=0;
    uint32_t before=dongle_playback_mic_recovery_revision();
    assert(dongle_playback_mic_recover()); dongle_playback_poll();
    assert(mic_recovery_pending && mic_recovery_started && playback_recoveries==1);
    dongle_playback_poll(); assert(playback_recoveries==1);
    assert(dongle_playback_mic_recovery_revision()==before && playback_game.requested);
    // A release/new peer before another poll cannot carry the old repair forward.
    signaling_released(11); assert(mic_recovery_pending);
    signaling_released(10); assert(!mic_recovery_pending && !mic_prepare_open);
    mic_active=false; control_session=1; game_session=1;
}

static void game_commands_preserve_usb_history_until_clock_work(void) {
    playback_game=(playback_game_t){0};game_eligible=true;
    bool previous_usb=is_usb_streaming;
    is_usb_streaming=true;
    unsigned before=priority_mode_changes;
    output_continuity=(playback_continuity_t){.armed=true,.deficit_us=80000,.last_us=1000};
    assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED && output_continuity.armed);
    assert(output_continuity.deficit_us==80000 && output_continuity.last_us==1000);
    assert(priority_mode_changes==before+1);
    output_continuity.armed=true;output_continuity.deficit_us=1000;
    assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED && output_continuity.armed);
    assert(priority_mode_changes==before+1);
    // Off can arrive before a queued low target gets a send grant, even
    // before the next playback poll. The receiver has never seen that target.
    unsigned cancels=buffer_cancels;
    playback_game_queued(&playback_game,PLAYBACK_GAME_DEFAULT_MS,now,buffer_serial);
    assert(dongle_playback_game_mode(false)==DONGLE_ACCEPTED && output_continuity.armed);
    assert(output_continuity.deficit_us==1000);
    is_usb_streaming=previous_usb;
    assert(buffer_cancels==cancels+1 && !playback_game.waiting_tx && !playback_game.changed);
    assert(priority_mode_changes==before+2);
    output_continuity.armed=true;
    playback_adjust_cancel(&playback_adjust);
    playback_adjust_cancel_stream(&media_tracker,now,10);
    assert(output_continuity.armed); // The ordinary phone poll's no-op cancel is not a reset.
    playback_adjust.pending=true;
    playback_adjust_cancel_stream(&media_tracker,now,10);
    assert(!output_continuity.armed);
    // Off during a depleted return cancels the low target but keeps the refill.
    is_usb_streaming=true;
    playback_game=(playback_game_t){.requested=true,.target=150,.handoff=GAME_HANDOFF_RETURNED};
    playback_adjust_request(&playback_adjust,10,150);
    playback_adjust_start(&playback_adjust,now);
    assert(dongle_playback_game_mode(false)==DONGLE_ACCEPTED);
    assert(playback_adjust.running && playback_adjust.goal_frames==149*48);
    assert(!playback_game.requested && playback_game.handoff==GAME_HANDOFF_NONE);
    playback_adjust_cancel(&playback_adjust);
    is_usb_streaming=previous_usb;
}

static void enable_waits_for_normal_usb_refill(void) {
    for(unsigned running=0;running<2;++running) {
        media_failure_fixture();
        playback_released=playback_release_pending=mic_prepare_open=mic_recovery_pending=false;
        game_ready=game_eligible=audio_owned=pcm_warm=send_synchronously=true;
        is_usb_streaming=media_tracker.streaming=true;
        memcpy(game_peer,address,6);game_session=control_session;
        playback_adjust_cancel(&playback_adjust);buffer_result=0;
        playback_game=(playback_game_t){.requested=true,.changed=true,.target=PLAYBACK_GAME_DEFAULT_MS,
            .phase=GAME_CONFIRMED,.low_sent=true,.low_latency_confirmed=true,.active=true};
        assert(dongle_playback_game_mode(false)==DONGLE_ACCEPTED);
        dongle_playback_poll();assert(buffer_target==150 && playback_game.waiting_report);
        ++delay_revision;reported_delay=110;++now;dongle_playback_poll();
        assert(playback_adjust.pending && playback_adjust.goal_frames==139*48);
        unsigned writes=buffer_serial;
        if(running) {
            playback_adjust_start(&playback_adjust,now);
            now+=9;playback_adjust_sent(&playback_adjust,480,now,true);
        }
        assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED);
        assert(playback_adjust_busy(&playback_adjust) && playback_adjust.sent_frames==running*480);
        dongle_playback_poll();assert(buffer_serial==writes);
        if(!running)playback_adjust_start(&playback_adjust,now);
        for(unsigned n=running;n<139;++n) {
            now+=9;playback_adjust_sent(&playback_adjust,480,now,true);
            dongle_playback_poll();assert(buffer_serial==writes);
        }
        assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
        now+=499;dongle_playback_poll();assert(buffer_serial==writes);
        ++now;dongle_playback_poll();assert(buffer_serial==writes+1 && buffer_target==game_buffer_ms);
    }
}

static void idle_inputs_and_preferences_do_not_reclaim_the_buds(void) {
    connection_requested=false;audio_owned=false;
    a2dp_is_connected_flag=a2dp_connect_pending=profile_pending=profile_reconnect=false;
    a2dp_accept_incoming=true;address[0]=1;
    is_usb_streaming=phone_active=phone_opened=call_opened=call_active=call_capture=mic_requested=mic_active=false;
    playback_options=(playback_options_t){0};playback_game=(playback_game_t){0};
    media_tracker=(a2dp_media_sending_context_t){0};
    reconnect_since=now=connects=disconnects=0;reconnect_delay=1000;
    assert(bridge_phone_open() && !connects);phone_opened=false;
    avdtp_source_establish_stream();assert(!connects);
    is_usb_streaming=true;
    for(unsigned i=0;i<20;++i){now+=8000;dongle_playback_poll();assert(!connects);}
    is_usb_streaming=false;
    assert(dongle_playback_configure(2,0,174000)==DONGLE_ACCEPTED);
    assert(playback_options.codec==2 && !connects && !profile_pending);
    // A short-lived button request permits connection; it is not a standing reconnect policy.
    connection_requested=true;avdtp_source_establish_stream();assert(connects==1 && a2dp_connect_pending);
    connection_requested=false;a2dp_connect_pending=false;
    for(unsigned i=0;i<20;++i){now+=8000;dongle_playback_poll();assert(connects==1);}
    // A control-only standby connection cannot turn a codec change into a takeover.
    a2dp_is_connected_flag=true;
    assert(dongle_playback_configure(3,0,128000)==DONGLE_BUSY);
    assert(!disconnects && !profile_pending && a2dp_accept_incoming);
    connection_requested=audio_owned=true;
}

static void handover_release_preserves_pairing_and_requires_a_current_intent(void) {
    uint8_t out[DONGLE_ROUTING_STATUS_SIZE];
    const uint8_t selected[6]={0x02,0x11,0x22,0x33,0x44,0x55};
    memcpy(address,selected,sizeof(selected));
    playback_released=profile_pending=profile_reconnect=a2dp_connect_pending=false;
    mic_requested=mic_active=mic_prepare_open=mic_recovery_pending=false;
    phone_output_recovery=suspend_recovery_pending=call_active=call_opened=false;
    playback_game=(playback_game_t){0};game_ready=true;audio_owned=true;
    a2dp_is_connected_flag=true;a2dp_accept_incoming=true;
    media_tracker=(a2dp_media_sending_context_t){.avdtp_cid=20,.avrcp_cid=21,.streaming=true};
    connection_requested=false;
    routing_state=(aacp_routing_state_t){.revision=10,.nonce=122,.action=2};
    unsigned original_scans=scans,original_keys=keys_dropped,original_retirements=selected_retirements;
    unsigned original_disconnects=disconnects;
    assert(dongle_routing_snapshot(out,31)==0);
    // A selected headset and an open link alone do not establish ownership.
    audio_owned=false;
    assert(dongle_routing_snapshot(out,sizeof(out))==32);
    assert(DONGLE_ROUTING_STATUS_SIZE_PEER_ADDRESS==sizeof(selected));
    assert(!memcmp(out+DONGLE_ROUTING_STATUS_OFFSET_PEER_ADDRESS,selected,sizeof(selected)));
    assert(!(out[DONGLE_ROUTING_STATUS_OFFSET_FLAGS]&
        (DONGLE_ROUTING_STATUS_FLAG_OWNERSHIP_KNOWN|DONGLE_ROUTING_STATUS_FLAG_AUDIO_OWNED)));
    audio_owned=true;
    assert(dongle_routing_snapshot(out,32)==32 && out[0]==1 && out[1]==32 && (out[2]&32));
    unsigned before_release=volume_releases;
    assert(dongle_routing_request(0,9,123)==DONGLE_STALE && disconnects==original_disconnects);
    assert(dongle_routing_request(0,10,0)==DONGLE_MALFORMED);
    mic_active=true;
    assert(dongle_routing_request(0,10,123)==DONGLE_BUSY && routing_state.revision==10);
    mic_active=false;playback_game.changed=true;
    assert(dongle_routing_request(0,10,123)==DONGLE_BUSY);
    playback_game.changed=false;
    assert(volume_releases==before_release);
    assert(dongle_routing_request(0,10,123)==DONGLE_ACCEPTED);
    assert(volume_releases==before_release+1);
    audio_owned=false; // The production AACP teardown revokes authority immediately.
    assert(disconnects==original_disconnects+1 && !a2dp_accept_incoming && playback_released);
    assert(scans==original_scans && keys_dropped==original_keys && selected_retirements==original_retirements);
    assert(!memcmp(address,selected,sizeof(selected)));
    assert(dongle_routing_snapshot(out,32)==32 && (out[2]&16) && !(out[2]&8));
    assert(dongle_u32(out+4)==11 && dongle_u32(out+28)==123 && out[18]==1);
    assert(dongle_routing_request(0,10,123)==DONGLE_STALE && disconnects==original_disconnects+1);
    assert(dongle_routing_request(0,11,123)==DONGLE_STALE && disconnects==original_disconnects+1);
    assert(dongle_routing_request(1,11,124)==DONGLE_BUSY);
    // Clearing only the cached connection flag is not a release receipt.
    a2dp_is_connected_flag=false;
    assert(dongle_routing_snapshot(out,32)==32 && (out[2]&16));
    media_tracker.avdtp_cid=0;
    assert(dongle_routing_snapshot(out,32)==32 && (out[2]&8) && !(out[2]&16));
    assert(!memcmp(out+DONGLE_ROUTING_STATUS_OFFSET_PEER_ADDRESS,selected,sizeof(selected)));
    assert(dongle_routing_request(1,11,123)==DONGLE_STALE); // Latest revision but reused release nonce.
    unsigned original_connects=connects;
    now+=60000;dongle_playback_poll();avdtp_source_establish_stream();
    assert(connects==original_connects && !a2dp_accept_incoming);
    assert(dongle_routing_request(1,11,124)==DONGLE_ACCEPTED);
    assert(connects==original_connects+1 && a2dp_accept_incoming && !playback_released);
    assert(dongle_routing_snapshot(out,32)==32 && out[18]==2 && dongle_u32(out+28)==124 && dongle_u32(out+4)==12);
    aacp_routing_override(); // Physical Pair/manual override invalidates the automatic receipt.
    assert(dongle_routing_request(0,12,125)==DONGLE_STALE);
    assert(!aacp_routing_state().nonce && !aacp_routing_state().action);
}

static void handover_restores_game_mode_only_on_its_original_owner(void) {
    enum { NORMAL, OVERRIDE, SESSION, MIC, EMPTY, BUSY, LOST_BEFORE_SEND };
    for(unsigned reason=NORMAL;reason<=LOST_BEFORE_SEND;++reason){
        address[0]=1;memset(address+1,0,5);
        memcpy(game_peer,address,sizeof(address));
        playback_released=playback_release_pending=profile_pending=profile_reconnect=a2dp_connect_pending=false;
        mic_requested=mic_active=mic_prepare_open=mic_recovery_pending=false;
        phone_output_recovery=suspend_recovery_pending=call_active=call_opened=false;
        game_ready=game_eligible=audio_owned=a2dp_is_connected_flag=a2dp_accept_incoming=true;
        connection_requested=false;is_usb_streaming=true;phone_active=false;
        media_tracker=(a2dp_media_sending_context_t){.avdtp_cid=40,.local_seid=1,.streaming=true};
        routing_state=(aacp_routing_state_t){.revision=20};
        playback_adjust=(playback_adjust_t){0};buffer_result=0;send_synchronously=true;
        playback_game=(playback_game_t){.requested=true,.changed=true,.target=PLAYBACK_GAME_DEFAULT_MS,
            .phase=GAME_CONFIRMED,.low_sent=true,.low_latency_confirmed=true};
        game_session=control_session;
        unsigned before=disconnects;now+=100;
        unsigned before_release=volume_releases;
        assert(dongle_routing_request(0,20,200+reason)==DONGLE_ACCEPTED);
        assert(volume_releases==before_release+1 && audio_owned && !a2dp_accept_incoming);
        assert(playback_release_pending && disconnects==before && playback_game.requested);
        if(reason==BUSY)buffer_result=DONGLE_BUSY;
        if(reason==LOST_BEFORE_SEND)send_synchronously=false;
        dongle_playback_poll();
        if(reason>=EMPTY) {
            unsigned cancels=buffer_cancels;
            if(reason==LOST_BEFORE_SEND) {
                assert(playback_game.waiting_tx);
                game_ready=false;
            } else {
                if(reason==EMPTY) {
                    assert(buffer_target==150 && playback_game.waiting_report);
                    ++delay_revision;reported_delay=0;++now;dongle_playback_poll();
                }
                now=playback_game.sent_since+1999;dongle_playback_poll();
                assert(playback_release_pending && disconnects==before);
            }
            ++now;dongle_playback_poll();
            assert(disconnects==before+1 && playback_released && !playback_release_pending);
            assert(!a2dp_accept_incoming && playback_game.requested && playback_game.repairing_receiver);
            assert(playback_game.low_sent && !playback_game.restore_failed);
            assert(!playback_game.waiting_tx && !playback_game.waiting_report);
            assert(buffer_cancels==cancels+(reason==LOST_BEFORE_SEND));
            assert(dongle_routing_request(1,21,400)==DONGLE_BUSY);
            audio_owned=game_ready=false;
            signaling_released(40);
            now+=60000;dongle_playback_poll();
            assert(!a2dp_accept_incoming && !a2dp_connect_pending && playback_game.repairing_receiver);
            assert(dongle_routing_request(1,21,400)==DONGLE_ACCEPTED);
            assert(!playback_released && a2dp_accept_incoming && playback_game.repairing_receiver);
            continue;
        }
        assert(buffer_target==150 && playback_game.waiting_report && disconnects==before);
        if(reason==OVERRIDE)assert(aacp_takeover_request(address));
        if(reason==SESSION)++control_session;
        if(reason==MIC)mic_requested=true;
        ++delay_revision;reported_delay=1500;++now;dongle_playback_poll();
        assert(!playback_release_pending && playback_game.requested);
        assert(disconnects==before+(reason==NORMAL));
        if(reason!=NORMAL)assert(!playback_released && a2dp_accept_incoming);
    }
    send_synchronously=true;buffer_result=0;
}
static void reconnect_policy_fixture(void) {
    connect_cid=20;connect_status=0;
    passive_attempt.cid=0;passive_expirations=0;sdk_attempt=(avdtp_connection_t){.remote_addr={1}};
    is_usb_streaming=phone_opened=phone_active=call_active=call_opened=call_capture=false;
    usb_mic_wanted=mic_requested=mic_active=profile_pending=profile_reconnect=a2dp_connect_pending=a2dp_is_connected_flag=false;
    mic_prepare_open=mic_recovery_pending=phone_output_recovery=suspend_recovery_pending=false;
    playback_released=playback_release_pending=reconnect_auto_intent=connection_requested=false;
    a2dp_accept_incoming=true;playback_game=(playback_game_t){0};playback_adjust=(playback_adjust_t){0};
    media_tracker=(a2dp_media_sending_context_t){0};playback_idle_phase=PLAYBACK_RUNNING;
    memset(address,0,6);address[0]=1;memcpy(saved_address,address,6);pair_slot=1;bonded=true;
    policy_storage_ready=policy_write_ok=true;stored_automatic=false;policy_reads=policy_writes=0;
    connects=0;now=0;reconnect_since=0;reconnect_delay=1000;playback_preferences_load();
}
static void game_buffer_persists_without_changing_the_switch(void) {
    reconnect_policy_fixture();
    uint8_t ms;
    assert(dongle_playback_game_buffer(false,0,&ms)==DONGLE_ACCEPTED && ms==60);
    assert(dongle_playback_game_buffer(true,60,&ms)==DONGLE_ACCEPTED && !game_writes);
    assert(dongle_playback_game_buffer(true,150,&ms)==DONGLE_MALFORMED && !game_writes);
    assert(dongle_playback_game_buffer(true,15,NULL)==DONGLE_MALFORMED && !game_writes);
    assert(dongle_playback_game_buffer(true,30,&ms)==DONGLE_ACCEPTED && ms==30 && game_writes==1);
    assert(!playback_game.requested && !policy_writes);
    game_buffer_ms=60;
    playback_preferences_load();
    assert(dongle_playback_game_buffer(false,0,&ms)==DONGLE_ACCEPTED && ms==30);
    playback_game=(playback_game_t){.requested=true,.changed=true,.target=30,.low_sent=true,
        .phase=GAME_CONFIRMED,.low_latency_confirmed=true};
    usb_game_verification.unverified=true;
    assert(dongle_playback_game_buffer(true,15,&ms)==DONGLE_ACCEPTED && ms==15);
    assert(playback_game.requested && playback_game.low_sent && playback_game.repairing_receiver &&
           playback_game.phase==GAME_RESTORING && !playback_game.low_latency_confirmed &&
           !usb_game_verification.unverified && !playback_game.target);
    policy_write_ok=false;
    assert(dongle_playback_game_buffer(true,60,&ms)==DONGLE_TRANSPORT && game_buffer_ms==15);
    assert(dongle_playback_game_buffer(false,0,&ms)==DONGLE_UNSUPPORTED);
    policy_write_ok=true;
    assert(dongle_playback_game_buffer(true,60,&ms)==DONGLE_ACCEPTED && ms==60);
    policy_storage_ready=false;
    saved_game_ms=15;playback_preferences_load();
    assert(game_buffer_ms==60 && dongle_playback_game_buffer(false,0,&ms)==DONGLE_UNSUPPORTED);
    saved_game_ms=60;reconnect_policy_fixture();
}
static void explicit_connect_reopens_control_on_retained_media(void) {
    reconnect_policy_fixture();
    a2dp_is_connected_flag=true;media_tracker.avdtp_cid=20;
    memcpy(cur_active_device,address,6);
    audio_owned=game_ready=false;control_connects=0;
    routing_state=(aacp_routing_state_t){.revision=1};
    reconnect_automatic=true;
    for(unsigned i=0;i<20;++i)playback_reconnect_poll(now+=8000);
    avdtp_source_establish_stream();
    assert(!control_connects && !connects && !connection_requested);
    // An existing profile-recovery permission is not a new takeover request.
    profile_pending=true;profile_since=now;memcpy(profile_peer,address,6);
    avdtp_source_establish_stream();
    assert(!control_connects && !connects);
    profile_pending=false;
    assert(dongle_routing_request(1,routing_state.revision,1)==DONGLE_ACCEPTED);
    assert(control_connects==1 && !memcmp(control_peer,address,6));
    assert(!connects && a2dp_is_connected_flag && !audio_owned && !game_ready);
    // A pending new-pair request must wait for the old media peer to retire.
    cur_active_device[0]^=1;
    avdtp_source_establish_stream();
    assert(control_connects==1 && !connects);
    a2dp_is_connected_flag=false;
    avdtp_source_establish_stream();
    assert(control_connects==1 && connects==1 && a2dp_connect_pending);
    reconnect_policy_fixture();
    audio_owned=true;
}

static void reconnect_policy_is_verified_and_respects_manual_release(void) {
    bool automatic=true;
    reconnect_policy_fixture();
    assert(dongle_reconnect_policy(false,false,&automatic)==DONGLE_ACCEPTED && !automatic);
    for(unsigned i=0;i<2000;++i)playback_reconnect_poll(++now);
    assert(!connects && policy_reads==1); // Never read flash in the audio poll.
    assert(dongle_reconnect_policy(true,true,&automatic)==DONGLE_ACCEPTED && automatic);
    assert(!connects && !connection_requested); // Saving a preference is not a Connect action.
    now+=1000;playback_reconnect_poll(now);
    assert(connects==1 && reconnect_auto_intent && !connection_requested);
    assert(dongle_reconnect_policy(true,false,&automatic)==DONGLE_BUSY); // Physical connect is still in flight.
    a2dp_connect_pending=false;
    assert(dongle_reconnect_policy(true,false,&automatic)==DONGLE_ACCEPTED && !automatic && !connection_requested);
    now+=60000;playback_reconnect_poll(now);assert(connects==1);
    assert(aacp_takeover_request(address) && !reconnect_auto_intent);
    assert(dongle_reconnect_policy(true,false,&automatic)==DONGLE_ACCEPTED && connection_requested);
    now+=reconnect_delay;playback_reconnect_poll(now);assert(connects==2); // Manual still honors explicit requests.

    reconnect_policy_fixture();
    playback_released=true;a2dp_accept_incoming=false;memcpy(release_peer,address,6);
    assert(dongle_reconnect_policy(true,true,&automatic)==DONGLE_ACCEPTED && playback_released && !a2dp_accept_incoming);
    now+=60000;playback_reconnect_poll(now);assert(!connects);
    a2dp_accept_incoming=true;now+=60000;playback_reconnect_poll(now);assert(!connects);
    playback_released=false;a2dp_accept_incoming=false;now+=60000;playback_reconnect_poll(now);assert(!connects);
    assert(aacp_takeover_request(address));now+=1000;playback_reconnect_poll(now);assert(connects==1);

    reconnect_policy_fixture();stored_automatic=true;playback_preferences_load();
    now=1000;playback_reconnect_poll(now);
    assert(!game_ready && !is_usb_streaming && connects==1 && passive_attempt.cid==20 && !connection_requested);

    reconnect_policy_fixture();stored_automatic=true;playback_preferences_load();
    now=1000;playback_reconnect_poll(now);a2dp_connect_pending=connection_requested=false;
    assert(reconnect_auto_intent);
    assert(dongle_routing_request(0,routing_state.revision,77)==DONGLE_ACCEPTED && !reconnect_auto_intent);
    assert(dongle_reconnect_policy(true,false,&automatic)==DONGLE_ACCEPTED && playback_released);
    assert(routing_state.nonce==77 && routing_state.action==1); // Saving Manual cannot erase the later release receipt.

    for(unsigned bad=0;bad<3;++bad) {
        reconnect_policy_fixture();stored_automatic=true;playback_preferences_load();
        if(bad==0)saved_address[1]=1;else if(bad==1)bonded=false;else pair_slot=3;
        now=1000;playback_reconnect_poll(now);assert(!connects && !connection_requested);
    }
    reconnect_policy_fixture();stored_automatic=true;playback_preferences_load();
    now=1000;playback_reconnect_poll(now);assert(connects==1);
    a2dp_connect_pending=connection_requested=false;now=2999;playback_reconnect_poll(now);assert(connects==1);
    now=3000;playback_reconnect_poll(now);assert(connects==2); // Automatic retains bounded backoff.
    a2dp_connect_pending=false;mic_requested=true;now+=reconnect_delay;
    playback_reconnect_poll(now);assert(connects==2); // Existing automatic intent cannot bypass mic/call safety.
    mic_requested=false;usb_mic_wanted=true;audio_owned=false;now+=reconnect_delay;
    playback_reconnect_poll(now);assert(connects==2); // USB can request capture before AACP owns audio.

    bool *busy[]={&is_usb_streaming,&phone_opened,&phone_active,&call_active,&call_opened,&usb_mic_wanted,&mic_requested,
        &mic_active,&profile_pending,&profile_reconnect,&a2dp_connect_pending,&playback_release_pending,
        &mic_prepare_open,&mic_recovery_pending,&phone_output_recovery,&suspend_recovery_pending,
        &media_tracker.streaming,&playback_game.waiting_tx,&playback_game.waiting_report,&playback_game.restore_failed};
    for(unsigned i=0;i<sizeof(busy)/sizeof(*busy);++i) {
        reconnect_policy_fixture();*busy[i]=true;
        uint8_t ms;
        unsigned writes=game_writes;
        assert(dongle_playback_game_buffer(true,30,&ms)==DONGLE_BUSY && game_writes==writes);
        assert(dongle_playback_game_buffer(false,0,&ms)==DONGLE_ACCEPTED && ms==60);
        assert(dongle_reconnect_policy(true,true,&automatic)==DONGLE_BUSY && !policy_writes);
        assert(dongle_reconnect_policy(false,false,&automatic)==DONGLE_ACCEPTED && !automatic);
    }
    for(unsigned phase=PLAYBACK_SUSPENDING;phase<=PLAYBACK_STARTING;phase+=2) {
        reconnect_policy_fixture();playback_idle_phase=phase;
        assert(dongle_reconnect_policy(true,true,&automatic)==DONGLE_BUSY && !policy_writes);
    }
    reconnect_policy_fixture();policy_storage_ready=false;
    assert(dongle_reconnect_policy(true,true,&automatic)==DONGLE_UNSUPPORTED && !policy_writes && !reconnect_automatic);
    reconnect_policy_fixture();stored_automatic=true;playback_preferences_load();
    now=1000;playback_reconnect_poll(now);a2dp_connect_pending=false;policy_write_ok=false;
    assert(dongle_reconnect_policy(true,false,&automatic)==DONGLE_TRANSPORT && !reconnect_automatic && !connection_requested);
    unsigned reads=policy_reads;
    assert(dongle_reconnect_policy(false,false,&automatic)==DONGLE_UNSUPPORTED && policy_reads==reads);
    now+=60000;playback_reconnect_poll(now);assert(connects==1); // Query cannot reactivate uncertain stored Auto.
    policy_write_ok=true;
    assert(dongle_reconnect_policy(true,false,&automatic)==DONGLE_ACCEPTED && !automatic);
    assert(dongle_reconnect_policy(false,false,NULL)==DONGLE_MALFORMED);
    reconnect_policy_fixture();
}

static void manual_connect_recovers_after_lost_sdk_callback(void) {
    reconnect_policy_fixture();
    now=1000;
    assert(aacp_takeover_request(address));
    avdtp_source_establish_stream();
    assert(connects==1 && a2dp_connect_pending && passive_attempt.cid==20);
    connection_requested=false; // The ten-second takeover intent has expired.
    now+=59999;
    playback_reconnect_poll(now);
    assert(a2dp_connect_pending && !passive_expirations);
    playback_reconnect_poll(++now);
    assert(passive_expirations==1 && !a2dp_connect_pending && !media_tracker.avdtp_cid);
    connect_cid=21;
    assert(aacp_takeover_request(address));
    avdtp_source_establish_stream();
    assert(connects==2 && a2dp_connect_pending && passive_attempt.cid==21);
    signaling_connect_failed(20,address); // Late completion for the retired request.
    signaling_connect_failed(21,(uint8_t[6]){7});
    assert(a2dp_connect_pending && media_tracker.avdtp_cid==21);
    signaling_connect_failed(21,address);
    assert(!a2dp_connect_pending && !passive_attempt.cid);
    connect_status=1;
    avdtp_source_establish_stream(); // Immediate SDK refusal has nothing to expire.
    assert(connects==3 && !a2dp_connect_pending && !passive_attempt.cid && !media_tracker.avdtp_cid);
    reconnect_policy_fixture();
}

static void passive_profile_survives_long_absence_and_one_lost_sdk_callback(void) {
    reconnect_policy_fixture();stored_automatic=true;playback_preferences_load();now=1000;
    for(unsigned trial=0;trial<24;++trial) {
        playback_reconnect_poll(now);
        assert(connects==trial+1 && a2dp_connect_pending && !connection_requested && !game_ready);
        uint16_t cid=media_tracker.avdtp_cid;
        now+=25000;playback_reconnect_poll(now);
        assert(a2dp_connect_pending && passive_attempt.cid==cid && !passive_expirations);
        signaling_connect_failed(cid+1,address);signaling_connect_failed(cid,(uint8_t[6]){7});
        assert(a2dp_connect_pending);
        signaling_connect_failed(cid,address); // Authoritative SDP page failure frees the profile.
        assert(!a2dp_connect_pending && !media_tracker.avdtp_cid);
        now+=reconnect_delay;
    }
    assert(now>600000);
    playback_reconnect_poll(now);now+=60000;playback_reconnect_poll(now);
    assert(passive_expirations==1 && !a2dp_connect_pending && connects==25);
    playback_reconnect_poll(++now);assert(passive_expirations==1 && !a2dp_connect_pending);
    now+=reconnect_delay;playback_reconnect_poll(now);assert(a2dp_connect_pending && !connection_requested);
    sdk_attempt.state=AVDTP_SIGNALING_CONNECTION_OPENED;
    now+=60000;playback_reconnect_poll(now);
    assert(passive_expirations==1 && a2dp_connect_pending); // Never tear down an opened SDK profile.
    a2dp_is_connected_flag=true;a2dp_connect_pending=false;playback_reconnect_poll(++now);
    assert(!passive_attempt.cid && !connection_requested && reconnect_delay==1000);
    reconnect_policy_fixture();
}
int main(int argc,char **argv) {
    manual_connect_recovers_after_lost_sdk_callback();
    explicit_connect_reopens_control_on_retained_media();
    passive_profile_survives_long_absence_and_one_lost_sdk_callback();
    if(argc==2 && !strcmp(argv[1],"pair_selection_race")) {selected_pair_waits_for_the_old_signaling_release();return 0;}
    if(argc==2 && !strcmp(argv[1],"pair_retirement")) {pairing_cannot_reconnect_an_unsaved_ram_peer();return 0;}
    if(argc==2 && !strcmp(argv[1],"startup_reject")) {startup_rejection_cannot_leave_connected_but_silent_output();return 0;}
    if(argc==2 && !strcmp(argv[1],"media_release")) {media_release_cannot_leave_connected_but_silent_output();return 0;}
    assert(!get_a2dp_connected_flag());
    standalone_boot_waits_for_explicit_connect_in_normal_mode();
    profile_then_pair(true, true);
    profile_then_pair(false, true);
    profile_then_pair(true, false);
    pairing_cannot_reconnect_an_unsaved_ram_peer();
    selected_pair_waits_for_the_old_signaling_release();
    game_receipts_follow_actual_send();
    game_waits_for_encoder_warmup();
    saved_pair_reconnects_with_backoff();
    microphone_and_toggle_cancel_live_clock();
    game_policy_uses_post_preparation_clock();
    microphone_prepares_normal_buffer_and_binds_repair(false);
    microphone_prepares_normal_buffer_and_binds_repair(true);
    playback_game=(playback_game_t){.requested=true};game_eligible=true;
    assert(dongle_playback_game_toggle()==DONGLE_ACCEPTED && !playback_game.requested);
    assert(game_feedback_count==1 && !game_feedback_enabled);
    assert(dongle_playback_game_toggle()==DONGLE_ACCEPTED && playback_game.requested);
    assert(game_feedback_count==2 && game_feedback_enabled);
    playback_game.requested=false;game_eligible=false;
    assert(dongle_playback_game_toggle()==DONGLE_UNSUPPORTED && !playback_game.requested);
    assert(game_feedback_count==2);
    inspect_enabled=true;inspect_deadline=now+10;
    now+=9;dongle_playback_poll();assert(inspect_enabled);
    ++now;dongle_playback_poll();assert(!inspect_enabled);
    game_commands_preserve_usb_history_until_clock_work();
    headset_presence_follows_current_signaling();
    media_open_failure_retires_only_the_current_output();
    startup_rejection_cannot_leave_connected_but_silent_output();
    media_release_cannot_leave_connected_but_silent_output();
    memset(&playback_work_metrics,0,sizeof(playback_work_metrics));
    now=UINT32_MAX-5u;dongle_playback_poll();
    suspend_recovery_pending=true;dongle_playback_poll();
    now=4;dongle_playback_poll();
    assert(playback_work_metrics.recovery_poll_ms==10);
    suspend_recovery_pending=false;now=7;dongle_playback_poll();
    assert(playback_work_metrics.recovery_poll_ms==13 && !playback_work_metrics.recovery_active);
    now=20;dongle_playback_poll();assert(playback_work_metrics.recovery_poll_ms==13);
    idle_inputs_and_preferences_do_not_reclaim_the_buds();
    handover_release_preserves_pairing_and_requires_a_current_intent();
    handover_restores_game_mode_only_on_its_original_owner();
    game_buffer_persists_without_changing_the_switch();
    reconnect_policy_is_verified_and_respects_manual_release();
    receiver_repair_follows_selected_pair();
    enable_waits_for_normal_usb_refill();
    puts("playback lifecycle: passive boot, bounded explicit reconnect, unchanged incoming/profile recovery and Pair cancellation passed");
}
