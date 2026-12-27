#include <sys/cdefs.h>
#include "pico/btstack_hci_transport_cyw43.h"
#if AIRPODS_EXPERIMENTAL_RADIO0076
#include "../radio0076/radio0076.h"
#endif
/*
 * Copyright (C) 2016 BlueKitchen GmbH
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holders nor the names of
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 * 4. Any redistribution, use, or modification is done solely for
 *    personal benefit and not for any commercial purpose or for
 *    monetary gain.
 *
 * THIS SOFTWARE IS PROVIDED BY BLUEKITCHEN GMBH AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL MATTHIAS
 * RINGWALD OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
 * THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Please inquire about commercial licensing options at 
 * contact@bluekitchen-gmbh.com
 *
 */


/*
 * 
*/

#include <stdint.h>
#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <stdatomic.h>
#include "btstack.h"
#include "btstack_avdtp_source.h"
#include "radio_study.h"
#include "pico/platform/sections.h"
#include "pico/sync.h"
#include <aacenc_lib.h>
#define PLAYBACK_PCM_Q31_TYPE INT_PCM
#include "playback_pcm.h"
#include "playback_duck.h"
#include "accessory_automation.h"
#include "../runtime_watch.h"
#include "playback_inspect.h"
#include "playback_eld.h"
#include "playback_continuity.h"
#include "playback_peer.h"
#include "playback_format.h"
#include "aaceld_quality.h"
#include "playback_options.h"
#include "playback_bitrate.h"
#include "pico/time.h"
#include "phone_sink.h"
#include "phone_call.h"
#include "phone_clock.h"

_Static_assert(PHONE_PCM_CAPACITY <= PLAYBACK_PCM_FRAMES, "Phone jitter reserve must fit the shared PCM ring");
#include "playback_adjust.h"
#if AIRPODS_USB_ELD_RTP_RESTART
#include "playback_rtp_restart.h"
#endif
#include "playback_trace.h"
#include "playback_usb_clock.h"
#include "bluetooth_volume.h"
#include "avrcp_connection.h"
#include "media_session.h"
#include "a2dp_codec_identifiers.h"
#include "a2dp_codec_configuration.h"
#include "bluetooth_debug_console.h"
#include "../tinyusb/dongle_control.h"
#include "btstack_resample.h"
#include "../tinyusb/uac.h"

#include "btstack_hci.h"
#include "btstack_ble_scan.h"
#include "btstack_aacp.h"
#include "classic/device_id_server.h"

#include "../pico_w_led.h"
#include "../slot_storage.h"
#include "../tinyusb/media_control.h"

#define HAVE_AAC_FDK


_Static_assert(sizeof(INT_PCM)==sizeof(int32_t) && SAMPLE_BITS==32,"FDK and playback must share Q31 PCM");
const uint32_t airpods_eld_cbr_bandwidth_hz __attribute__((used)) = AACELD_CBR_BANDWIDTH;


#define A2DP_CODEC_VENDOR_ID_FRAUNHOFER 0x08A9
#define A2DP_FRAUNHOFER_CODEC_LC3PLUS 0x0001

#define VOLUME_REDUCTION 2

typedef struct {
    int reconfigure;
    int num_channels;
    int sampling_frequency;
    int block_length;
    int subbands;
    int min_bitpool_value;
    int max_bitpool_value;

    int channel_mode;
    int allocation_method;
} avdtp_media_codec_configuration_sbc_t;


#ifdef HAVE_BTSTACK_STDIN

#endif

typedef struct {
    uint16_t avdtp_cid;
    uint8_t  local_seid;
    uint8_t  remote_seid;

    uint32_t time_audio_data_sent; // ms
    uint32_t acc_num_missed_samples;
    uint32_t samples_ready;
    uint64_t sample_debt;
    btstack_timer_source_t audio_timer;
    uint8_t  streaming;
    bool     sent_valid, usb_due; // The microsecond clock can read zero on a valid send.
    int      max_media_payload_size;

    uint32_t rtp_timestamp;
    uint32_t usb_duplex_catchup;
    uint32_t usb_duplex_retained_epoch, usb_duplex_retained_mic, usb_duplex_retained_send;
    uint32_t usb_duplex_drain_epoch, usb_duplex_drain_start;
    uint32_t usb_duplex_drain_send, usb_duplex_drain_debt;
    uint16_t usb_trim_credit;
    uint32_t send_wait_start;


    uint8_t  codec_storage[PLAYBACK_ELD_PAYLOAD_CEILING];
    uint16_t codec_storage_count;
    uint8_t  codec_ready_to_send;
    uint16_t codec_num_frames;
}  a2dp_media_sending_context_t;




#ifdef HAVE_AAC_FDK
static HANDLE_AACENCODER handleAAC;
static AACENC_InfoStruct aacinf;
enum { ENCODE_IDLE, ENCODE_PREPARED, ENCODE_RUNNING, ENCODE_DONE };
// One job exclusively owns the existing PCM buffer and unused packet tail.
static struct {
    atomic_uint epoch, state;
    HANDLE_AACENCODER handle;
    uint32_t epoch_at_prepare, session, ownership, usb_revision, unit_started, encode_us, encode_started;
    uint32_t cancelled, deferred_epoch, deferred_session, accessory_epoch;
    uint16_t samples, offset, capacity, reset_cid, sample_rate;
    uint8_t duck;
    bool compact_primer;
    int error, bytes, consumed;
    uint8_t codec, input, deferred_size, deferred_event[40], deferred_peer[6];
    bool close_pending, reset_pending;
} encoder_job = {.epoch = 1};
static playback_duck_t encoder_duck = {.gain=PLAYBACK_DUCK_UNITY, .target=PLAYBACK_DUCK_UNITY};
static uint32_t encoder_duck_epoch;
static uint32_t usb_ingress_frames;
static playback_late_packet_t late_packet;
static playback_width_t playback_width;
_Static_assert(sizeof(encoder_job) <= 136, "AAC job must not consume another audio buffer");
static bool playback_encoder_busy(void) {
    return atomic_load_explicit(&encoder_job.state, memory_order_acquire) != ENCODE_IDLE;
}
static void playback_encoder_invalidate(void) {
    atomic_fetch_add_explicit(&encoder_job.epoch, 1u, memory_order_relaxed);
}
static void playback_encoder_close(void);
static bool playback_encoder_defer_configuration(const uint8_t *packet, uint16_t size);
static bool playback_encoder_scope_current(void);
static void playback_encoder_discard(bool current_job);
static bool playback_encoder_packet_current(bool *warm);
#endif

static a2dp_media_sending_context_t media_tracker;
static playback_pcm_t playback_pcm;
static critical_section_t playback_pcm_lock;
static uint16_t aaceld_frame_sequence = 1; // First unsent AU on the current media channel.

static int current_sample_rate = 48000;

static uint8_t sdp_avdtp_source_service_buffer[150];

static uint8_t cur_capability = 0;
static bool is_streaming = false;
static bool is_usb_streaming;
static bool phone_opened, phone_active, phone_buffer_started;
static bool call_opened, call_active;
static bool phone_output_recovery;
#if AIRPODS_LEGACY_PHONE_RELAY
static uint16_t phone_output_recovery_cid;
static uint32_t phone_output_recovery_since;
static uint8_t phone_output_recovery_peer[6];
static phone_clock_t phone_clock;
static btstack_resample_t phone_resampler;
#endif
static void playback_media_sent(void);
static uint8_t cur_codec = 0;
// The SDK learns its frame length only after encoding the first frame.
static uint16_t sbc_frame_bytes;
static playback_options_t playback_options;
static playback_bitrate_t playback_bitrate;
static uint32_t bitrate_pressure, bitrate_discontinuities, bitrate_radio_epoch;
static uint8_t bitrate_input;
static bool bitrate_game_requested;
static void playback_bitrate_game_packet(uint32_t wait_us, uint32_t gap_us);
static void playback_bitrate_transport_stalled(void);
static playback_game_t playback_game = {.requested = false, .phase = GAME_OFF};
// Device preference survives media, peer and control-session replacement.
static uint8_t game_buffer_ms = PLAYBACK_GAME_DEFAULT_MS;
static bool game_buffer_ready;
static playback_usb_verification_t usb_game_verification;
static playback_adjust_t playback_adjust;
static playback_usb_clock_t usb_clock={.fill_q8=PLAYBACK_USB_RESERVE*256,.rate_q16=65536};
static playback_trace_t playback_trace={.stats={[TRACE_PCM_MIN]=UINT32_MAX}};
static uint32_t usb_last_arrival_us, media_last_sent_us, packet_oldest_us;
static bool playback_work_pending;
static atomic_bool usb_send_wake;
static bool playback_transport_stale;
static playback_continuity_t output_continuity;
static bool mic_prepare_open, mic_recovery_pending, mic_recovery_started;
static uint32_t mic_prepare_serial, mic_prepare_session, mic_recovery_since, mic_recovery_revision;
static uint16_t mic_recovery_cid;
static uint32_t usb_recovery_drops;

// Scope the local Start response independently of manual restart and unowned
// claims. A phone can take ownership while a mic repair is awaiting its ACK.
static struct {
    uint32_t session, ownership;
    uint16_t cid, media_cid;
    uint8_t seid;
    bool mic_repair, peer_started;
} owned_start;
// Both local idle parking and multipoint Pause retain the original USB channel.
static struct {
    uint32_t since, session, routing, controls, usb_revision, mic_generation;
    uint16_t media_cid;
    bool parked:1, peer_silent:1, awaiting_pause:1, for_gain:1, gain_quiet:1, gain_declined:1;
} shared_pause;

enum { RESTART_IDLE, RESTART_SUSPEND, RESTART_START, RESTART_PRIMING, RESTART_SUBMITTED,
       RESTART_CANCELLED, RESTART_UNCONFIRMED };
enum { RESTART_RETRY_WINDOW_MS = 30000u, RESTART_RELAY_GAME_MS = 8000u };
static struct {
    uint32_t id, since, session, ownership, encoder_epoch, mic_generation;
    uint16_t cid, media_cid;
    uint8_t seid, peer[6], phase, source, awaiting, peer_signal, start_observation;
    bool program, stopped, retry, reconciling, prepare_relay_game;
} manual_restart;
#if AIRPODS_USB_ELD_RTP_RESTART
// Only an accepted transport boundary can arm a fresh packet timeline.
static struct {
    uint16_t cid, media_cid;
    uint8_t seid;
    bool started;
} retained_usb;
#endif
static bool playback_restart_pending(void) {
    return manual_restart.phase >= RESTART_SUSPEND && manual_restart.phase <= RESTART_PRIMING;
}
static bool playback_restart_blocks_send(void) {
    return manual_restart.awaiting == AVDTP_SI_SUSPEND || manual_restart.reconciling || (!manual_restart.id &&
        (manual_restart.phase == RESTART_SUSPEND || manual_restart.phase == RESTART_UNCONFIRMED));
}
static bool playback_restart_poll(uint32_t now);
static bool playback_restart_transport_current(void);
static bool playback_restart_current(void);
static bool playback_restart_automatic(void);
static uint8_t playback_restart_source(void);
static bool playback_restart_endpoint_idle(void);
static void playback_restart_program_sent(bool warm);
static void playback_restart_channel_changed(void) {
    owned_start.media_cid = shared_pause.media_cid = 0;
#if AIRPODS_USB_ELD_RTP_RESTART
    retained_usb.media_cid = 0;
#endif
    if (playback_restart_pending() || manual_restart.phase == RESTART_UNCONFIRMED)
        manual_restart.phase = RESTART_CANCELLED;
    manual_restart.awaiting = 0;
    manual_restart.stopped = false;
    manual_restart.reconciling = false;
}

static void playback_trace_add(unsigned stat, uint32_t value) {
    uint32_t irq=save_and_disable_interrupts();
    playback_trace.stats[stat]+=value;
    restore_interrupts(irq);
}
static void playback_trace_max(unsigned stat, uint32_t value) {
    uint32_t irq=save_and_disable_interrupts();
    if(value>playback_trace.stats[stat])playback_trace.stats[stat]=value;
    restore_interrupts(irq);
}
static void playback_trace_note(unsigned kind, uint32_t a, uint32_t b) {
    uint32_t irq=save_and_disable_interrupts();
    playback_trace_record(&playback_trace,time_us_32(),kind,a,b);
    restore_interrupts(irq);
}
#define PB_ADD(stat,value) playback_trace_add(stat,value)
#define PB_MAX(stat,value) playback_trace_max(stat,value)
#define PB_EVENT(kind,a,b) playback_trace_note(kind,a,b)
static uint32_t actual_bitrate, delay_revision, game_session;
static uint32_t delay_arrived_ms;
static uint16_t reported_delay=UINT16_MAX;
static bool profile_pending, profile_reconnect;
static uint32_t profile_since;
static uint32_t reconnect_since, reconnect_delay = 1000;
static playback_options_t profile_previous;
static uint8_t profile_peer[6];
static uint8_t game_peer[6];
enum { PLAYBACK_RUNNING, PLAYBACK_SUSPENDING, PLAYBACK_SUSPENDED, PLAYBACK_STARTING, PLAYBACK_CLAIMING };
static uint8_t playback_idle_phase;
static struct {
    uint32_t session, revision;
    uint16_t cid;
    uint8_t seid, peer[6];
    bool active;
} playback_claim;
static bool playback_idle_counting;
static bool playback_peer_suspended;
static uint32_t usb_playback_revision, playback_peer_suspend_revision;
static uint32_t playback_idle_since, playback_idle_transition_since;
#define PLAYBACK_IDLE_MS 1000u
#define PLAYBACK_TRANSITION_MS 3000u
static struct {
    uint32_t pcm_peak, pcm_underflows, pcm_drops, encoded_units;
    uint32_t encoder_last_us, encoder_max_us, send_failures, recoveries;
} playback_metrics;
// Boot-lifetime modulo-32 totals; explicit reports do not reset them.
static struct {
    uint32_t aac_calls, aac_us, aac_jobs, aac_job_us;
    uint32_t sent_packets, sent_samples, send_wait_us;
    uint32_t cancelled_waits, cancelled_wait_us;
    uint32_t recovery_poll_ms, recovery_last_ms;
    uint32_t usb_drift_jobs, usb_drift_us, usb_due_jobs, usb_due_us;
    uint32_t usb_fixed_fir_jobs, usb_fixed_fir_us;
    bool recovery_active;
} playback_work_metrics;
_Static_assert(sizeof(playback_work_metrics) <= 76, "Bound the boot-lifetime playback diagnostics");
static void playback_work_cancel_wait(a2dp_media_sending_context_t *context) {
    if (!context->codec_ready_to_send) return;
    ++playback_work_metrics.cancelled_waits;
    playback_work_metrics.cancelled_wait_us +=
        (btstack_run_loop_get_time_ms() - context->send_wait_start) * 1000u;
}
static playback_inspect_t playback_inspect;
static volatile bool inspect_enabled;
static uint32_t inspect_deadline;

uint8_t dongle_output_codec(void) {
    return get_a2dp_connected_flag() ? (cur_codec == 4 ? 3 : cur_codec <= 2 ? cur_codec : 0) : 0;
}

static struct {
    avdtp_stream_endpoint_t * local_stream_endpoint;
}  sc;


static btstack_sbc_encoder_state_t sbc_encoder_state;
static uint8_t is_cmd_triggered_localy = 0;

static bool a2dp_is_connected_flag = false;
static bool a2dp_connect_pending;
static bool a2dp_accept_incoming = true;
static bool reconnect_policy_supported, reconnect_automatic, reconnect_auto_intent;
static struct {uint8_t peer[6];uint16_t cid;uint32_t since;} passive_attempt;
static bool playback_released;
static uint8_t release_peer[6];
static bool playback_release_pending;
static uint32_t release_revision, release_session;
static uint16_t release_cid;

static bool finish_scan_avdtp_codec = false;

static uint8_t audio_timer_interval = 5;

// on pico 2w the max stable aac bit rate under 512 simples without vbr is around 220000
static uint8_t aac_audio_timer_interval = 12;
static uint16_t acc_num_simples = 1024;


bool get_a2dp_connected_flag(){
    return a2dp_is_connected_flag;
}

static int a2dp_sample_rate(void){
    return current_sample_rate;
}


static void playback_prepare_packet(a2dp_media_sending_context_t *, uint32_t);
static void playback_clock_store(a2dp_media_sending_context_t *,int64_t);
static void playback_clock_accrue(a2dp_media_sending_context_t *,uint32_t);
static void playback_clock_switch(a2dp_media_sending_context_t *,uint32_t,uint8_t,uint8_t);
static void playback_adjust_cancel_stream(a2dp_media_sending_context_t *,uint32_t,uint8_t);

static bool playback_usb_duplex_headroom(void);
static bool playback_repair_grant(void);

static void a2dp_demo_send_media_packet(void) {
    enum { SUBMITTING = 3 };
    a2dp_media_sending_context_t *context = &media_tracker;
    if (context->codec_ready_to_send == SUBMITTING || playback_encoder_busy() || playback_restart_blocks_send()) return;
    bool warm = false;
    if (!playback_encoder_packet_current(&warm)) return;
    if (!context->streaming || !context->codec_ready_to_send ||
        !a2dp_is_connected_flag || context->codec_storage_count == 0) return;
    uint16_t payload_size = context->codec_storage_count;
    uint32_t samples = 0;
    switch (cur_codec) {
        case 1: {
            int frame_size = btstack_sbc_encoder_sbc_buffer_length();
            if (frame_size <= 0) return;
            uint8_t frames = context->codec_storage_count / frame_size;
            if (!frames || frames > 15) return;
            context->codec_storage[0] = frames;
            payload_size++;
            samples = frames * btstack_sbc_encoder_num_audio_frames();
            break;
        }
        case 2: samples = context->codec_num_frames * acc_num_simples; break;
        case 4: samples = context->codec_num_frames * PLAYBACK_ELD_FRAME_SAMPLES; break;
        default: return;
    }
    bool probing = late_packet.state == LATE_PACKET_ARMED && cur_codec == 4 && is_usb_streaming &&
        !phone_active && !call_active && context->codec_num_frames == 1;
    if (probing) late_packet.callback_us = time_us_32();
    // Every prepared AU already represents source time, including padded PCM
    // shortages. A late timer can leave samples_ready stale while PCM is queued;
    // elapsed wall time must not also manufacture missing RTP packet positions.
    // A synchronous stack callback can retire this packet and reuse the endpoint.
    if (!playback_repair_grant()) return;
    context->codec_ready_to_send = SUBMITTING;
    uint8_t status = a2dp_source_stream_send_media_payload_rtp(
        context->avdtp_cid, context->local_seid, 0, context->rtp_timestamp,
        context->codec_storage, payload_size);
    if (context->codec_ready_to_send != SUBMITTING) return;
    if (status != ERROR_CODE_SUCCESS) {
        ++playback_metrics.send_failures;
        if (cur_codec == 4) ++playback_width.refused;
        context->codec_ready_to_send = 2; // Retry from the main loop, not a synchronous can-send callback.
        return;
    }
    uint32_t sent_us=time_us_32();
    if (manual_restart.phase == RESTART_PRIMING) playback_restart_program_sent(warm);
    uint32_t wait_us=(btstack_run_loop_get_time_ms()-context->send_wait_start)*1000u;
    ++playback_work_metrics.sent_packets;
    playback_work_metrics.sent_samples += samples;
    playback_work_metrics.send_wait_us += wait_us;
    PB_MAX(TRACE_SEND_WAIT_US,wait_us);
    if(cur_codec==4 && inspect_enabled)playback_inspect_media(&playback_inspect,
        context->codec_storage,context->codec_storage_count,sent_us);
    uint32_t gap_us=context->sent_valid?sent_us-media_last_sent_us:0;
    playback_width_sent(&playback_width, cur_codec == 4 ? context->codec_num_frames : 0,
                        encoder_job.input == 1u, context->sent_valid, gap_us, context->rtp_timestamp);
    if (probing) {
        uint32_t elapsed_us = sent_us - late_packet.previous_us;
        if (late_packet.previous_valid && late_packet.previous_epoch == encoder_job.epoch_at_prepare &&
            late_packet.previous_usb_revision == encoder_job.usb_revision &&
            late_packet.previous_session == encoder_job.session &&
            context->rtp_timestamp - late_packet.previous_rtp == PLAYBACK_ELD_FRAME_SAMPLES &&
            elapsed_us >= PLAYBACK_LATE_PACKET_US) {
            late_packet.submitted_us = sent_us;
            late_packet.rtp = context->rtp_timestamp;
            late_packet.avdtp_cid = context->avdtp_cid;
            late_packet.seid = context->local_seid;
            late_packet.game_phase = playback_game.phase;
            late_packet.adjusting = playback_adjust.running;
            playback_late_work_until(&late_packet, sent_us);
            late_packet.bus_watched = hci_transport_cyw43_watch_rtp(
                hci_get_outgoing_packet_buffer(), context->rtp_timestamp, 12u + payload_size);
            late_packet.state = LATE_PACKET_CAPTURED;
            PB_EVENT(TRACE_USB_ELD_GAP, elapsed_us, context->rtp_timestamp);
        } else {
            late_packet.previous_valid = true;
            late_packet.longest_us = 0;
            late_packet.longest_start_us = 0;
            late_packet.longest_phase = 0;
            late_packet.previous_us = sent_us;
            late_packet.previous_rtp = context->rtp_timestamp;
            late_packet.previous_epoch = encoder_job.epoch_at_prepare;
            late_packet.previous_session = encoder_job.session;
            late_packet.previous_usb_revision = encoder_job.usb_revision;
        }
    } else if (late_packet.state == LATE_PACKET_ARMED) late_packet.previous_valid = false;
    // A long gap before encoding is visible in the trace but says nothing about send credits.
    if (cur_codec == 4 && wait_us > 20000u) ++bitrate_pressure;
    if (cur_codec == 4) playback_bitrate_game_packet(wait_us, gap_us);
    uint32_t receiver_ms=playback_game_transport_budget_ms(&playback_game);
    if (cur_codec == 4 && wait_us > receiver_ms * 1000u) playback_bitrate_transport_stalled();
    // USB can close and reopen between packets without an idle send or an old
    // packet to discard. Retire that generation's measurement here on core 0;
    // the USB IRQ only invalidates the encoder's atomic epoch.
    if (output_continuity.generation != encoder_job.epoch_at_prepare ||
        output_continuity.session != encoder_job.session) {
        playback_continuity_reset(&output_continuity);
        output_continuity.generation = encoder_job.epoch_at_prepare;
        output_continuity.session = encoder_job.session;
    }
    // USB can reopen inside the stack send. Commit the accepted AU on this
    // media channel, but never apply its old deficit to the replacement input.
    bool usb_steady = PLAYBACK_GAME_STEADY_PACING &&
        cur_codec == 4 && is_usb_streaming && warm && !phone_opened && !phone_active && !call_opened && !call_active &&
        encoder_job.epoch_at_prepare == atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed) &&
        aacp_audio_owned() && !usb_mic_requested() && !aacp_mic_requested() && !aacp_mic_active() &&
        playback_idle_phase == PLAYBACK_RUNNING && !playback_adjust_busy(&playback_adjust);
    if (usb_steady) {
        // A target write or receipt doesn't deliver any samples. Observe even
        // during negotiation, but wait for evidence before acting on the debt.
        // In ordinary confirmed Off keep only the latest packet as an anchor.
        if (!playback_game.requested && !playback_game.changed && !playback_game.repairing_receiver &&
            !playback_game.waiting_tx && !playback_game.waiting_report && !playback_game.restore_failed)
            output_continuity = (playback_continuity_t){.generation=encoder_job.epoch_at_prepare,
                                                       .session=encoder_job.session};
        uint32_t budget_us = PLAYBACK_GAME_DEFICIT_MS * 1000u;
        bool late = playback_continuity_sent_guarded(&output_continuity, sent_us,
            context->codec_num_frames * 10000u, budget_us, budget_us);
        bool low = playback_game.requested && playback_game.low_latency_confirmed &&
            playback_game_low_target(playback_game.target) && !playback_game.failed;
        bool empty_restore = playback_game.restore_failed && playback_game.target == 150 &&
            playback_game.restore_zero_reports == 2;
        if (empty_restore) {
            // Corroborate only the loss present at the end of this exact
            // restore. Never keep two zeros as authority to restart later.
            uint32_t age_ms = btstack_run_loop_get_time_ms() - playback_game.sent_since;
            empty_restore = !playback_game.zero_restart_used && playback_game.restore_check.retried &&
                playback_game.restore_check.encoder_epoch == encoder_job.epoch_at_prepare &&
                playback_game.restore_check.session == encoder_job.session &&
                age_ms >= 2000u && age_ms < 2100u;
            playback_game_clear_check(&playback_game);
        }
        if (late && (low || empty_restore) && !playback_game.waiting_tx && !playback_game.waiting_report) {
            if (empty_restore) playback_game.zero_restart_used = true;
            if (!playback_transport_stale)
                PB_EVENT(empty_restore ? TRACE_USB_EMPTY_RESTORE : TRACE_USB_PHASE_DEFICIT, output_continuity.deficit_us,
                         sent_us - output_continuity.over_budget_since_us);
            playback_transport_stale = true;
        }
    } else if (cur_codec==4 && phone_active && phone_buffer_started && !call_active &&
        !is_usb_streaming && aacp_audio_owned() && !aacp_mic_active() &&
        playback_idle_phase==PLAYBACK_RUNNING && !playback_adjust_busy(&playback_adjust) &&
        !playback_game.waiting_tx && !playback_game.waiting_report) {
        if (playback_continuity_sent(&output_continuity, sent_us,
                context->codec_num_frames * 10000u, receiver_ms * 1000u))
            playback_transport_stale=true;
    } else playback_continuity_reset(&output_continuity);
    if(cur_codec==4 && (is_usb_streaming || phone_active || call_active) &&
       !playback_adjust_busy(&playback_adjust) && gap_us>receiver_ms*1000u)
        playback_transport_stale=true;
    if((is_usb_streaming || phone_active || call_active) && (wait_us>20000u || gap_us>40000u))
        PB_EVENT(TRACE_SEND_WAIT,wait_us,gap_us);
    PB_MAX(TRACE_SEND_GAP_US,gap_us);
    PB_MAX(TRACE_PACKET_AGE_US,sent_us-packet_oldest_us);
    media_last_sent_us=sent_us;
    context->sent_valid=true;
    // Count only an already-owed USB unit; ordinary waits for the audio timer are healthy.
    context->usb_due=cur_codec==4 && is_usb_streaming && !phone_active && !call_active &&
        !playback_adjust_busy(&playback_adjust) && context->samples_ready>=PLAYBACK_ELD_FRAME_SAMPLES;
    if (context->usb_due && usb_mic_requested())
        atomic_store_explicit(&usb_send_wake, true, memory_order_release);
    packet_oldest_us=0;
    // Both wire counters advance only after the stack accepts the packet.
    context->rtp_timestamp += samples;
    if (cur_codec == 4)
        aaceld_frame_sequence = (aaceld_frame_sequence + context->codec_num_frames) & 0xfffu;
    // A healthy USB stream can absorb up to one ELD unit of input jitter, earning
    // five more frames per successful packet. A stalled sender earns nothing.
    if (cur_codec==4 && is_usb_streaming && !phone_active && !call_active) {
        unsigned credit=context->usb_trim_credit+samples/96u;
        context->usb_trim_credit=credit<PLAYBACK_ELD_FRAME_SAMPLES?credit:PLAYBACK_ELD_FRAME_SAMPLES;
        // A confirmed low-backlog duplex send earns one chance to drain a later burst.
        // Only reaching the low-water mark on a real send can earn it again.
        if (warm && usb_mic_requested() && gap_us && gap_us < 40000u &&
            context->usb_duplex_catchup != encoder_job.epoch_at_prepare &&
            context->samples_ready <= PLAYBACK_ELD_FRAME_SAMPLES) {
            critical_section_enter_blocking(&playback_pcm_lock);
            if (!usb_recovery_drops && playback_pcm.used >= PLAYBACK_ELD_FRAME_SAMPLES &&
                playback_pcm.used <= PLAYBACK_USB_MIN_FRAMES + PLAYBACK_ELD_FRAME_SAMPLES &&
                !playback_game.restore_failed && playback_usb_duplex_headroom() &&
                aacp_receive_buffer_last() == 150) {
                context->usb_duplex_catchup = encoder_job.epoch_at_prepare;
                context->usb_duplex_drain_epoch = 0;
            }
            critical_section_exit(&playback_pcm_lock);
        }
    }
    bool adjusting = playback_adjust.running;
    uint8_t old_interval=playback_adjust_interval(&playback_adjust);
    uint32_t now = btstack_run_loop_get_time_ms();
    // One unit can be due while the last encode finishes. A larger gap is not deliberate drift.
    bool caught_up = (int32_t)(now - playback_adjust.next_unit_ms) < old_interval;
    playback_adjust_sent(&playback_adjust, samples, now, caught_up);
    if (adjusting && !playback_adjust.running) {
#if AIRPODS_PIXEL_PACKET_PACING
        if (old_interval == 9 && is_usb_streaming)
            PB_EVENT(TRACE_USB_REFILL, playback_adjust.goal_frames |
                     ((playback_adjust.deferred ? 2u : playback_adjust.failed ? 3u : 0u) << 16),
                     playback_adjust.sent_frames - (now - playback_adjust.started) * 48u);
        if (playback_adjust.refill_frames)
            printf("[GAME] Off refill: overlap_frames=%lu preparation_max_us=%lu\n",
                   (unsigned long)playback_adjust.refill_frames, (unsigned long)playback_adjust.refill_max_us);
#endif
        if (playback_adjust.deferred)
            printf("[GAME] clock deferred: target=%u elapsed_ms=%lu sent_frames=%lu\n",
                playback_adjust.target, (unsigned long)(now-playback_adjust.started),
                (unsigned long)playback_adjust.sent_frames);
        else printf("[GAME] clock done: target=%u elapsed_ms=%lu sent_frames=%lu failed=%u\n",
            playback_adjust.target, (unsigned long)(now-playback_adjust.started),
            (unsigned long)playback_adjust.sent_frames, playback_adjust.failed);
        if (playback_adjust.failed) playback_game.failed=true;
        playback_adjust_cancel_stream(context,now,old_interval);
    }
    playback_media_sent();
    // The post-mic quiet check can outlast all ten primers. USB still trimmed
    // startup PCM, so retire the corresponding debt once the uplink is quiet.
    if (!warm && cur_codec==4 && encoder_job.input==1u && context->codec_num_frames==1 &&
        playback_idle_phase==PLAYBACK_RUNNING && !adjusting && !playback_adjust.pending &&
        !phone_opened && !call_opened && !usb_mic_requested() && !aacp_mic_requested() && !aacp_mic_uplink_active()) {
        critical_section_enter_blocking(&playback_pcm_lock);
        bool final_primer=playback_pcm.primed_on_wire && playback_encoder_scope_current();
        critical_section_exit(&playback_pcm_lock);
        if (final_primer) {
            // Startup trim already retired old USB input. Carry at most one
            // due music packet across this grant, then keep normal cadence.
            playback_clock_accrue(context,now);
            if (context->samples_ready>=PLAYBACK_ELD_FRAME_SAMPLES) {
                playback_clock_store(context,PLAYBACK_ELD_FRAME_SAMPLES*99000ll);
                btstack_run_loop_remove_timer(&context->audio_timer);
                btstack_run_loop_set_timer(&context->audio_timer,audio_timer_interval-1u);
                btstack_run_loop_add_timer(&context->audio_timer);
            }
        }
    }
    context->codec_storage_count = 0;
    context->codec_ready_to_send = 0;
    context->codec_num_frames = 0;
    playback_work_pending=true;
}

// The debug console's manual send (media_session.h); the timer path calls the static function.
void media_session_send_media_packet(void) { a2dp_demo_send_media_packet(); }

static playback_resample_t encoder_resample;
static bool playback_pcm_initialized;
// The unused core1 bank holds this serialized buffer; the linker rejects a core1 stack here.
static playback_encoder_pcm_t __scratch_x("encoder_pcm") encoder_pcm;
_Static_assert(sizeof(encoder_pcm.s16)==AUDIO_SLOT_MAX_INT16*sizeof(int16_t),"Legacy encoder staging size");
static uint16_t pcm_frame_samples = 128;
static uint8_t active_slot_count = AUDIO_SLOT_COUNT_SBC;
static uint32_t audio_slot_capacity(void) {
#if AIRPODS_PIXEL_PACKET_PACING && AIRPODS_USB_EXPLICIT_FEEDBACK
    // The ELD transition can use the tail of the existing pool beyond its 16 complete units.
    if (active_slot_count == AUDIO_SLOT_COUNT_ELD && pcm_frame_samples == PLAYBACK_ELD_FRAME_SAMPLES)
        return PLAYBACK_PCM_FRAMES;
#endif
    uint32_t capacity=(uint32_t)pcm_frame_samples*active_slot_count;
    return capacity<PLAYBACK_USB_ACTIVE_LIMIT?PLAYBACK_USB_ACTIVE_LIMIT:capacity;
}

bd_addr_t cur_active_device;
static uint32_t aaceld_bitrate = PLAYBACK_ELD_BITRATE;
static bool aaceld_variable_allowed;
bool allow_switch_slot = true;

// Narrow session view for the units split out of this file (media_session.h).
uint16_t media_session_cid(void) { return media_tracker.avdtp_cid; }
bool media_session_accepts_incoming(void) { return a2dp_accept_incoming; }
bool media_session_profile_change_pending(void) { return profile_pending; }
const uint8_t *media_session_active_device(void) { return cur_active_device; }
uint8_t media_session_codec(void) { return cur_codec; }
playback_options_t media_session_playback_options(void) { return playback_options; }
bool media_session_codec_scan_finished(void) { return finish_scan_avdtp_codec; }
struct avdtp_stream_endpoint *media_session_local_endpoint(void) { return sc.local_stream_endpoint; }
void media_session_set_local_endpoint(struct avdtp_stream_endpoint *endpoint) { sc.local_stream_endpoint = endpoint; }
uint8_t media_session_local_seid(void) { return media_tracker.local_seid; }
void media_session_set_local_seid(uint8_t local_seid) { media_tracker.local_seid = local_seid; }
uint8_t media_session_remote_seid(void) { return media_tracker.remote_seid; }
void media_session_set_remote_seid(uint8_t remote_seid) { media_tracker.remote_seid = remote_seid; }
uint8_t media_session_connect_signaling(void) {
    return avdtp_source_connect((uint8_t *) get_device_addr(), &media_tracker.avdtp_cid);
}
void media_session_mark_local_command(void) { is_cmd_triggered_localy = 1; }
static btstack_timer_source_t suspend_recovery_timer;
static bool suspend_recovery_pending;
static bool recovery_reset_encoder;
#define SUSPEND_RECOVERY_TIMEOUT_MS 3000

static void playback_media_sent(void) {
    critical_section_enter_blocking(&playback_pcm_lock);
    bool was_warm=playback_pcm.primed_on_wire;
    playback_pcm_sent(&playback_pcm);
    bool primed_usb=is_usb_streaming && !was_warm && playback_pcm.primed_on_wire;
    uint32_t revision=usb_playback_revision;
    bool fresh_start=is_usb_streaming && playback_pcm.primed_on_wire && revision!=playback_game.usb_start_revision;
    critical_section_exit(&playback_pcm_lock);
    // A cold low target can confirm on an almost empty receiver. Arm
    // normal preparation at the last primer, never on a live mode toggle.
    if (PLAYBACK_GAME_STEADY_PACING &&
        primed_usb && cur_codec==4 && playback_game.requested && !playback_game.target &&
        !playback_game.changed && !playback_game.failed &&
        !phone_opened && !phone_active && !call_opened && !call_active &&
        !aacp_mic_requested() && !aacp_mic_active())
        playback_game.repairing_receiver=true;
    if (fresh_start && !phone_active && !call_active && !playback_released && !playback_claim.active &&
        !profile_pending && !a2dp_connect_pending && playback_game_eligible() &&
        aacp_audio_owned() && aacp_control_ready() && !aacp_mic_requested() && !aacp_mic_active()) {
        // Retry a failed Off once after real USB media resumes on the owned route.
        playback_game.usb_start_revision=revision;
        if (!playback_game.requested) playback_game_request(&playback_game,false);
    }
}
// Called only at the existing USB high-water marks, with the PCM lock held.
static bool playback_usb_burst_scope(void) {
    return cur_codec == 4 && is_usb_streaming && !phone_opened && !phone_active &&
        !call_opened && !call_active && playback_pcm.primed_on_wire && media_tracker.streaming &&
        playback_idle_phase == PLAYBACK_RUNNING && !playback_released &&
        !profile_pending && !a2dp_connect_pending && !playback_transport_stale &&
        media_tracker.codec_ready_to_send != 2 && !playback_adjust_busy(&playback_adjust) &&
        !playback_game.changed && playback_game.target == 150 &&
        !playback_game.waiting_tx && !playback_game.waiting_report && media_tracker.sent_valid;
}

static bool playback_usb_duplex_headroom(void) {
    return playback_usb_burst_scope() && time_us_32() - media_last_sent_us < 40000u &&
        aacp_mic_usb_receiving();
}

// A full capture FIFO can stop mic PCM publication while USB still owns both
// directions. Let ingress and the worker keep an already admitted AU until the
// original send deadline. Only live mic PCM can earn batching or catch-up.
static bool playback_usb_duplex_retained(bool ingress) {
    a2dp_media_sending_context_t *c = &media_tracker;
    if (playback_usb_duplex_headroom()) {
        if (ingress) {
            c->usb_duplex_retained_epoch = atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed);
            c->usb_duplex_retained_mic = usb_mic_request_generation();
            c->usb_duplex_retained_send = media_last_sent_us;
        }
        return true;
    }
    if (!c->usb_duplex_retained_epoch) return false;
    if (time_us_32() - c->usb_duplex_retained_send < 40000u &&
        c->usb_duplex_retained_epoch == atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed) &&
        c->usb_duplex_retained_mic == usb_mic_request_generation() &&
        usb_mic_requested() && aacp_mic_active() && aacp_audio_owned() && playback_usb_burst_scope() &&
        !playback_game.restore_failed && !playback_game.low_sent && aacp_receive_buffer_last() == 150)
        return true;
    c->usb_duplex_retained_epoch = 0;
    return false;
}

static bool playback_usb_normal_scope(void) {
    return playback_usb_burst_scope() && !playback_game.requested && playback_game.phase == GAME_OFF &&
        !playback_game.restore_failed && media_tracker.usb_trim_credit && aacp_audio_owned() &&
        aacp_receive_buffer_last() == 150 && !usb_mic_requested() && !aacp_mic_active();
}

static bool playback_usb_grant_has_receiver_margin(void) {
    return reported_delay >= 900u && playback_game_plausible_delay(&playback_game,reported_delay);
}

static bool playback_usb_normal_headroom(void) {
    return playback_usb_normal_scope() &&
        time_us_32() - media_last_sent_us < 80000u;
}

static bool playback_usb_finish_pending_grant(bool ingress) {
    // At the 90 ms boundary a USB interrupt may precede the worker's
    // can-send check. Keep its PCM for that USB frame only. Neither the
    // worker's deadline nor the prepared packet's lifetime changes.
    uint32_t now = time_us_32();
    uint32_t age = now - media_last_sent_us;
    if (age >= PLAYBACK_USB_GRANT_US + (ingress ? 1000u : 0u) ||
        now - packet_oldest_us >= PLAYBACK_USB_GRANT_US ||
        !playback_usb_normal_scope() || !playback_usb_grant_has_receiver_margin()) return false;
    if (media_tracker.codec_ready_to_send) return media_tracker.codec_storage_count != 0;
    // USB can interrupt either handoff around the unlocked encoder. PREPARED
    // already debited the AU, but its packet has no bytes until publication.
    // Keep its PCM allowance without extending the send deadline.
    if (!ingress || age < 80000u || media_tracker.codec_storage_count) return false;
    unsigned job = atomic_load_explicit(&encoder_job.state, memory_order_acquire);
    return (job == ENCODE_PREPARED || job == ENCODE_RUNNING || job == ENCODE_DONE) &&
        encoder_job.unit_started - media_last_sent_us < 80000u && playback_encoder_scope_current();
}

// Both callers have checked the normal 150 ms USB route under the PCM lock.
// The timer and worker can be late together, before a packet is even prepared.
// USB can lead the timer by a few samples at exactly eight units. Retain
// the ninth within the normal clock band, with one unit of time left.
static bool playback_usb_late_prepare(uint32_t due) {
    uint32_t age = time_us_32() - media_last_sent_us;
    return age >= 60000u && age < 80000u &&
        due >= PLAYBACK_USB_DEBT_LIMIT + 2u * PLAYBACK_ELD_FRAME_SAMPLES &&
        due <= PLAYBACK_USB_DEBT_LIMIT + 3u * PLAYBACK_ELD_FRAME_SAMPLES &&
        playback_usb_catchup_covered(playback_pcm.used, due) && !usb_recovery_drops &&
        !media_tracker.codec_ready_to_send && !media_tracker.codec_storage_count &&
        !media_tracker.codec_num_frames && !playback_encoder_busy() &&
        !playback_game.low_sent && !playback_game.report_retired && !playback_game.receipt_obsolete &&
        !aacp_mic_requested() && aacp_control_ready() && game_session == aacp_control_session() &&
        encoder_job.ownership == aacp_audio_ownership_epoch() && playback_encoder_scope_current() &&
        playback_usb_grant_has_receiver_margin() &&
        reported_delay * 48u >= (due + PLAYBACK_ELD_FRAME_SAMPLES) * 10u;
}

// A normal-buffer grant can return just as the ninth overdue unit becomes due.
// Keep that unit and up to two more deadlines while the worker gets one bounded
// chance to drain them. A healthy USB clock may run one deadband below
// the 20 ms target. Both ingress and the worker hold the PCM lock here.
static uint32_t playback_usb_normal_catchup_limit(uint32_t due, bool ingress) {
    uint32_t cap = PLAYBACK_USB_DEBT_LIMIT + 5u * PLAYBACK_ELD_FRAME_SAMPLES;
    // At exactly eight units, the USB callback for the ninth can arrive
    // before its timer tick. Retain the PCM without starting the worker window.
    if (due < PLAYBACK_USB_DEBT_LIMIT + 2u * PLAYBACK_ELD_FRAME_SAMPLES || due > cap ||
        !playback_usb_catchup_covered(playback_pcm.used, due) ||
        !playback_usb_normal_scope() || !playback_usb_grant_has_receiver_margin() ||
        playback_game.low_sent || aacp_mic_requested()) return 0;
    if (media_tracker.codec_ready_to_send || media_tracker.codec_storage_count)
        return playback_usb_finish_pending_grant(ingress) ? cap : 0;
    if (time_us_32() - media_last_sent_us < 10000u) return cap;
    return !ingress && playback_usb_late_prepare(due) ? due : 0;
}

static bool playback_pcm_warm(void) {
    critical_section_enter_blocking(&playback_pcm_lock);
    bool warm = playback_pcm.primed_on_wire;
    critical_section_exit(&playback_pcm_lock);
    return warm;
}
static bool playback_usb_verify_scope(bool activity) {
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    bool valid = cur_codec == 4 && a2dp_is_connected_flag && media_tracker.streaming &&
        playback_idle_phase == PLAYBACK_RUNNING && !profile_pending && !a2dp_connect_pending &&
        !phone_opened && !phone_active && !call_opened && !call_active &&
        !aacp_mic_requested() && !aacp_mic_active() && aacp_audio_owned() && aacp_control_ready() &&
        playback_game.requested && playback_game_low_target(playback_game.target) && !playback_game.failed &&
        !playback_game.restore_failed && usb_game_verification.session == aacp_control_session() &&
        usb_game_verification.cid == media_tracker.avdtp_cid &&
        usb_game_verification.seid == media_tracker.local_seid && peer &&
        !memcmp(peer, usb_game_verification.peer, 6) && !memcmp(cur_active_device, peer, 6);
    if (!valid || !activity) return valid;
    critical_section_enter_blocking(&playback_pcm_lock);
    valid = is_usb_streaming && usb_game_verification.usb_revision == usb_playback_revision;
    critical_section_exit(&playback_pcm_lock);
    return valid;
}
static void playback_usb_verify_cancel(void) {
    if (usb_game_verification.queued && usb_game_verification.session == aacp_control_session() &&
        usb_game_verification.cid == media_tracker.avdtp_cid && playback_game_low_target(playback_game.target) &&
        playback_game.tx_revision == usb_game_verification.tx_revision) {
        if (playback_game.waiting_tx) aacp_receive_buffer_cancel();
        playback_game.waiting_tx = playback_game.waiting_report = false;
        playback_game.phase = !playback_game.requested ? GAME_RESTORING :
            playback_game.low_latency_confirmed ? GAME_CONFIRMED : GAME_PENDING;
        playback_adjust_cancel_stream(&media_tracker, btstack_run_loop_get_time_ms(),
                                      playback_adjust_interval(&playback_adjust));
    }
    usb_game_verification.needed = usb_game_verification.queued = usb_game_verification.unverified = false;
}
static void playback_usb_verify_started(a2dp_media_sending_context_t *context) {
    playback_usb_verify_cancel();
    if (!playback_game.requested || !playback_game.changed || !playback_game_low_target(playback_game.target) ||
        playback_game.failed || playback_game.restore_failed ||
        (playback_game.phase != GAME_CONFIRMED && !playback_game.waiting_tx && !playback_game.waiting_report &&
         playback_game.handoff != GAME_HANDOFF_VERIFY_RESTART))
        return;
    usb_game_verification.unverified = true;
    usb_game_verification.session = aacp_control_session();
    usb_game_verification.cid = context->avdtp_cid;
    usb_game_verification.seid = context->local_seid;
    memcpy(usb_game_verification.peer, cur_active_device, 6);
    if (!is_usb_streaming || phone_opened || phone_active || call_opened || call_active) return;
    critical_section_enter_blocking(&playback_pcm_lock);
    usb_game_verification.usb_revision = usb_playback_revision;
    critical_section_exit(&playback_pcm_lock);
    usb_game_verification.since = btstack_run_loop_get_time_ms();
    usb_game_verification.needed = true;
}
static bool playback_usb_verify_poll(uint32_t now) {
    if (!usb_game_verification.needed && !usb_game_verification.queued) {
        if (usb_game_verification.unverified &&
            (usb_game_verification.session != aacp_control_session() ||
             usb_game_verification.cid != media_tracker.avdtp_cid ||
             memcmp(usb_game_verification.peer, cur_active_device, 6))) {
            playback_usb_verify_cancel();
            return false;
        }
        // A warm phone-to-USB handoff need not produce a new AVDTP Start.
        if (usb_game_verification.unverified && is_usb_streaming && !phone_opened && !phone_active &&
            !call_opened && !call_active && media_tracker.streaming &&
            (playback_game.phase == GAME_CONFIRMED || playback_game.waiting_tx || playback_game.waiting_report))
            playback_usb_verify_started(&media_tracker);
        if (!usb_game_verification.needed) return false;
    }
    if (usb_game_verification.queued && !playback_game.waiting_tx && !playback_game.waiting_report &&
        playback_game.low_latency_confirmed &&
        (!usb_game_verification.unverified || (!playback_adjust_busy(&playback_adjust) &&
         playback_game.phase == GAME_CONFIRMED)) &&
        playback_usb_verify_scope(false)) {
        usb_game_verification.queued = false;
        usb_game_verification.unverified = false;
        return false;
    }
    if (!playback_usb_verify_scope(false)) {
        bool external = (phone_opened || phone_active || call_opened || call_active) &&
            playback_game.requested && playback_game.changed && playback_game_low_target(playback_game.target) &&
            !playback_game.failed && aacp_audio_owned();
        playback_usb_verify_cancel();
        usb_game_verification.unverified = external;
        if (playback_game.handoff==GAME_HANDOFF_VERIFY_RESTART) {
            playback_game.handoff=GAME_HANDOFF_NONE;
            playback_game.failed=true;
        }
        return false;
    }
    if (!playback_usb_verify_scope(true)) {
        // Preserve an unfinished need across USB pause/resume, never its old queued proof.
        playback_usb_verify_cancel();
        usb_game_verification.needed = usb_game_verification.unverified = true;
        critical_section_enter_blocking(&playback_pcm_lock);
        usb_game_verification.usb_revision = usb_playback_revision;
        bool active = is_usb_streaming;
        critical_section_exit(&playback_pcm_lock);
        usb_game_verification.since = now;
        if (!active) return false;
    }
    if (!usb_game_verification.needed) return false;
    if ((uint32_t)(now - usb_game_verification.since) >= 2000u) {
        usb_game_verification.needed = usb_game_verification.unverified = false;
        // The relay's old receipt cannot stand in for the USB check. Drop
        // low-latency flushing and let the normal restore run if we sent low.
        playback_game.handoff=GAME_HANDOFF_NONE;
        playback_game.low_latency_confirmed=false;
        playback_game.failed=true;
        return false;
    }
    return playback_pcm_warm() && !playback_game.waiting_tx && !playback_game.waiting_report &&
        !playback_adjust_busy(&playback_adjust);
}
static void playback_usb_verify_sent(void) {
    if (!playback_game_low_target(playback_game.target) || aacp_receive_buffer_last() != playback_game.target) {
        if (aacp_receive_buffer_last() == 150) playback_usb_verify_cancel();
        return;
    }
    bool live = is_usb_streaming && !phone_opened && !phone_active && !call_opened && !call_active &&
        media_tracker.streaming && playback_pcm_warm() && !aacp_mic_requested() && !aacp_mic_active();
    if (!live) {
        usb_game_verification.unverified = true;
        usb_game_verification.session = aacp_control_session();
        usb_game_verification.cid = media_tracker.avdtp_cid;
        usb_game_verification.seid = media_tracker.local_seid;
        memcpy(usb_game_verification.peer, cur_active_device, 6);
        return;
    }
    if (usb_game_verification.needed || usb_game_verification.queued) {
        if (!playback_usb_verify_scope(true)) { (void)playback_usb_verify_poll(btstack_run_loop_get_time_ms()); return; }
        usb_game_verification.needed = false;
        usb_game_verification.queued = true;
        usb_game_verification.tx_revision = playback_game.tx_revision;
    } else usb_game_verification.unverified = false; // Ordinary live ON already does this check.
}
#if AIRPODS_LEGACY_PHONE_RELAY
static void playback_pcm_push_measured(const int16_t *src, uint32_t frames) {
    if (playback_pcm.capacity && src && frames) {
        uint32_t available=playback_pcm.capacity-playback_pcm.used;
        if (frames>available) {
            uint32_t dropped=frames-available;
            playback_metrics.pcm_drops+=dropped;
            if (phone_active && !call_active && !is_usb_streaming && playback_pcm.primed_on_wire)
                phone_sink_record_loss(true, dropped, playback_pcm.used, media_tracker.samples_ready);
            if (phone_active || call_active) {
                PB_ADD(playback_pcm.primed_on_wire?TRACE_ACTIVE_DROP:TRACE_STARTUP_DROP,dropped);
                if (playback_pcm.primed_on_wire) PB_EVENT(TRACE_DROP,dropped,playback_pcm.used);
            }
        }
    }
    playback_pcm_push(&playback_pcm,src,frames);
    if (playback_pcm.used>playback_metrics.pcm_peak) playback_metrics.pcm_peak=playback_pcm.used;
}
#endif
static void playback_encode_measured(uint32_t started) {
    uint32_t elapsed=time_us_32()-started;
    playback_metrics.encoder_last_us=elapsed;
    if (elapsed>playback_metrics.encoder_max_us) playback_metrics.encoder_max_us=elapsed;
    PB_MAX(TRACE_ENCODER_US,elapsed);
}

#if AIRPODS_LEGACY_PHONE_RELAY
bool bridge_phone_open(void) {
    if (call_opened || call_active || is_usb_streaming || aacp_mic_requested() ||
        !peer_address_valid((const uint8_t *)get_device_addr())) return false;
    phone_opened = true;
    avdtp_source_establish_stream();
    return true;
}

void bridge_phone_start_requested(void) {
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    if (call_opened || call_active || is_usb_streaming ||
        aacp_mic_requested() || aacp_mic_active() || !aacp_audio_owned() || profile_pending || a2dp_connect_pending ||
        !peer_address_valid(peer) || memcmp(peer, cur_active_device, 6)) return;
    if (!bridge_phone_open()) return;
    // A fresh authenticated phone Start is new demand; opening its profile is not.
    dongle_playback_ownership_changed(true);
}

bool bridge_phone_ready(void) {
    if (!phone_opened || is_usb_streaming || aacp_mic_requested() ||
        !a2dp_is_connected_flag || !media_tracker.streaming || playback_idle_phase != PLAYBACK_RUNNING) return false;
    return playback_pcm_warm();
}

static bool phone_output_recovery_owned(void) {
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    return phone_output_recovery && phone_opened && phone_active &&
        !is_usb_streaming && !aacp_mic_requested() && !aacp_mic_active() &&
        a2dp_is_connected_flag && !profile_pending && !a2dp_connect_pending &&
        media_tracker.avdtp_cid == phone_output_recovery_cid && peer &&
        !memcmp(peer, phone_output_recovery_peer, 6) &&
        !memcmp(cur_active_device, phone_output_recovery_peer, 6);
}

bool bridge_phone_recovering(void) {
    if (manual_restart.source == 2 &&
        (playback_restart_pending() || (manual_restart.stopped && !manual_restart.retry && manual_restart.phase == RESTART_UNCONFIRMED &&
         btstack_run_loop_get_time_ms() - manual_restart.since < RESTART_RETRY_WINDOW_MS)) &&
        playback_restart_current()) return true;
    return phone_output_recovery_owned() &&
        (uint32_t)(btstack_run_loop_get_time_ms() - phone_output_recovery_since) < PLAYBACK_TRANSITION_MS;
}
bool bridge_phone_game_preparing(void) {
    return manual_restart.source==2 && manual_restart.prepare_relay_game &&
        (manual_restart.phase==RESTART_START || manual_restart.phase==RESTART_PRIMING) &&
        playback_restart_transport_current();
}

bool bridge_phone_start(void) {
    playback_encoder_invalidate();
    if (!bridge_phone_ready()) return false;
    playback_continuity_reset(&output_continuity);
    critical_section_enter_blocking(&playback_pcm_lock);
    playback_pcm_clear(&playback_pcm, PHONE_PCM_CAPACITY);
    phone_clock_init(&phone_clock, acc_num_simples);
    btstack_resample_init(&phone_resampler, 2);
    phone_buffer_started = false;
    phone_active = true;
    critical_section_exit(&playback_pcm_lock);
    return true;
}

void bridge_phone_drop_pcm(void) {
    playback_encoder_invalidate();
    critical_section_enter_blocking(&playback_pcm_lock);
    if (phone_active && !call_active) {
        playback_continuity_reset(&output_continuity);
        playback_pcm_clear(&playback_pcm, PHONE_PCM_CAPACITY);
        phone_buffer_started = false;
        phone_clock_init(&phone_clock, acc_num_simples);
        btstack_resample_init(&phone_resampler, 2);
    }
    critical_section_exit(&playback_pcm_lock);
}

void bridge_phone_stop(void) {
    playback_encoder_invalidate();
    playback_continuity_reset(&output_continuity);
    phone_output_recovery = false;
    critical_section_enter_blocking(&playback_pcm_lock);
    if (phone_active && !call_active)
        playback_pcm_clear(&playback_pcm, audio_slot_capacity());
    phone_opened = phone_active = false;
    if (!call_active) phone_buffer_started = false;
    critical_section_exit(&playback_pcm_lock);
}

static void bridge_input_pcm_push(const int16_t *src, uint16_t frames) {
    if (src == NULL) return;
    while (frames != 0) {
        uint16_t count = frames > 128 ? 128 : frames;
        int16_t adjusted[130 * 2];
        uint16_t output = btstack_resample_block(&phone_resampler, src, count, adjusted);
        if (output > 130) {
            if (call_active) bridge_call_stop();
            else bridge_phone_drop_pcm();
            return;
        }
        critical_section_enter_blocking(&playback_pcm_lock);
        playback_pcm_push_measured(adjusted, output);
        PB_MAX(TRACE_PCM_MAX, playback_pcm.used);
        critical_section_exit(&playback_pcm_lock);
        src += count * 2;
        frames -= count;
    }
}

void bridge_phone_pcm_push(const int16_t *src, uint16_t frames) {
    // Keep the relay connection during the retry window without filling a stopped output.
    if (phone_active && (bridge_phone_ready() ||
        ((phone_output_recovery || playback_restart_pending()) && bridge_phone_recovering())))
        bridge_input_pcm_push(src, frames);
}

static void call_clock_init(void) {
    uint32_t a = 360u, b = acc_num_simples;
    while (b) { uint32_t next = a % b; a = b; b = next; }
    // Reserve 20 ms after reads, plus the 7.5 ms SCO arrival sawtooth.
    phone_clock.target_q8 = (int32_t)(960u + (360u - a) / 2u) * 256;
    phone_clock.fill_q8 = phone_clock.target_q8;
    btstack_resample_init(&phone_resampler, 2);
    phone_buffer_started = false;
}

bool bridge_call_open(void) {
    if (is_usb_streaming || usb_mic_requested() ||
        !peer_address_valid((const uint8_t *)get_device_addr())) return false;
    if (!call_opened) {
        playback_encoder_invalidate();
        call_opened = true;
        phone_sink_pause_for_call();
    }
    if (!a2dp_is_connected_flag) avdtp_source_establish_stream();
    if (!call_active && a2dp_is_connected_flag && media_tracker.streaming &&
        playback_idle_phase == PLAYBACK_RUNNING && playback_pcm_warm()) {
        critical_section_enter_blocking(&playback_pcm_lock);
        playback_pcm_clear(&playback_pcm, PHONE_PCM_CAPACITY);
        call_clock_init();
        call_active = true;
        critical_section_exit(&playback_pcm_lock);
    }
    return true;
}

bool bridge_call_ready(void) {
    return call_opened && call_active && !is_usb_streaming && !usb_mic_requested() &&
        a2dp_is_connected_flag && media_tracker.streaming &&
        playback_idle_phase == PLAYBACK_RUNNING && playback_pcm_warm();
}

void bridge_call_stop(void) {
    if (call_opened || call_active) playback_encoder_invalidate();
    critical_section_enter_blocking(&playback_pcm_lock);
    if (call_active && !phone_active) playback_pcm_clear(&playback_pcm, audio_slot_capacity());
    call_opened = call_active = false;
    critical_section_exit(&playback_pcm_lock);
}

void bridge_call_pcm_push(const int16_t *src, uint16_t frames) {
    if (bridge_call_ready()) bridge_input_pcm_push(src, frames);
}
#else
static bool bridge_phone_recovering(void) { return false; }
#endif


static bool a2dp_demo_timer_start(a2dp_media_sending_context_t *context);
static void a2dp_demo_timer_stop(a2dp_media_sending_context_t *context);
static void playback_idle_reset(void);

static void suspend_recovery_handler(btstack_timer_source_t *timer) {
    (void)timer;
    if (!suspend_recovery_pending || !a2dp_is_connected_flag) return;
    suspend_recovery_pending = false;
    // A timed-out peer has not confirmed a reset; release the connection instead.
    aacp_disconnect();
    a2dp_source_disconnect(media_tracker.avdtp_cid);
}

void audio_slot_queue_init(void) {
    playback_encoder_invalidate();
    if (!playback_pcm_initialized) {
        critical_section_init(&playback_pcm_lock);
        playback_pcm_initialized = true;
    }
    critical_section_enter_blocking(&playback_pcm_lock);
    playback_pcm_reset(&playback_pcm, audio_slot_capacity(), false);
    critical_section_exit(&playback_pcm_lock);
}

static void audio_slot_queue_configure_with_count(uint16_t samples_per_slot, uint8_t slot_count) {
    playback_encoder_invalidate();
    if (samples_per_slot == 0 || samples_per_slot > AUDIO_SLOT_MAX_SAMPLES ||
        slot_count == 0 || (uint32_t)samples_per_slot * slot_count > PLAYBACK_PCM_FRAMES) return;
    critical_section_enter_blocking(&playback_pcm_lock);
    pcm_frame_samples = samples_per_slot;
    active_slot_count = slot_count;
    playback_pcm_reset(&playback_pcm, audio_slot_capacity(), false);
    critical_section_exit(&playback_pcm_lock);
}

// Our own accepted Suspend sets playback_peer_suspended until Start.
// Only an automatic USB restart on the same live route may bridge that gap.
static bool playback_scan_recovering_usb(void) {
    return manual_restart.phase == RESTART_START && manual_restart.stopped &&
        !manual_restart.id && manual_restart.source == 1 && !manual_restart.peer_signal &&
        btstack_run_loop_get_time_ms() - manual_restart.since < PLAYBACK_TRANSITION_MS &&
        playback_restart_current();
}

static bool playback_repair_headroom(void);

// Driverless accessory behavior is scoped to this audio owner, never a remembered device choice.
static struct {
    accessory_automation_t state;
    uint32_t session, host, epoch, ownership, mic_generation;
    uint16_t cid;
    uint8_t input;
    bool admitted;
} playback_accessory;
static atomic_uint usb_signal_stamp;
static atomic_uint usb_program_stamp;
static playback_duck_t sbc_duck = {.gain=PLAYBACK_DUCK_UNITY, .target=PLAYBACK_DUCK_UNITY};

static void playback_accessory_update(bool dispatch) {
    uint32_t session=aacp_control_session();
    uint32_t ownership=aacp_audio_ownership_epoch(), capture=usb_mic_request_generation();
    uint8_t input=is_usb_streaming ? 1 : phone_active ? 2 : usb_host_active() ? 1 : 0;
    uint32_t host=input==1 ? usb_media_generation() : 0;
    bool allowed=input && (input!=1 || (host&1u)) && a2dp_is_connected_flag && aacp_control_ready() &&
        aacp_settings_model_known() && aacp_audio_owned() &&
        !call_active && !call_opened && !usb_mic_requested() && !aacp_mic_requested() && !aacp_mic_active() &&
        !mic_prepare_open && !mic_recovery_pending && !profile_pending && !playback_released;
    bool changed=playback_accessory.session!=session || playback_accessory.host!=host ||
        playback_accessory.ownership!=ownership || playback_accessory.mic_generation!=capture ||
        playback_accessory.cid!=media_tracker.avdtp_cid || playback_accessory.input!=input;
    if(changed || playback_accessory.admitted!=allowed) {
        bool same_session=playback_accessory.session==session;
        bool ear=playback_accessory.state.ear_enabled, ca=playback_accessory.state.ca_enabled;
        accessory_automation_reset(&playback_accessory.state);
        if(same_session) {
            playback_accessory.state.ear_enabled=ear;playback_accessory.state.ca_enabled=ca;
        }
        playback_accessory.session=session;playback_accessory.host=host;
        playback_accessory.ownership=ownership;playback_accessory.mic_generation=capture;
        playback_accessory.cid=media_tracker.avdtp_cid;playback_accessory.input=input;
        playback_accessory.admitted=allowed;
        // A mic, call or loss of ownership can end admission on the same
        // channel. Retire both gain ramps before the next source can play.
        if(changed || !allowed) {
            if(++playback_accessory.epoch==0)++playback_accessory.epoch;
            playback_duck_reset(&sbc_duck);
        }
        atomic_store_explicit(&usb_signal_stamp,0,memory_order_release);
        usb_media_cancel_automatic();
    }
    if(allowed && !playback_accessory.state.have_presence) {
        // Wear can arrive before metadata or audio ownership; seed only this session's baseline.
        uint8_t cached[40];
        uint16_t length=aacp_research_cached(5,cached,sizeof(cached));
        if(length>=16 && cached[12]==6)
            accessory_automation_packet(&playback_accessory.state,cached+8,length-8,btstack_run_loop_get_time_ms());
    }
    if(!allowed || !dispatch)return;
    // Sample time after the IRQ's publication so a newer stamp cannot look stale.
    uint32_t stamp=atomic_load_explicit(&usb_signal_stamp,memory_order_acquire);
    uint32_t now=btstack_run_loop_get_time_ms();
    uint32_t age=now-(stamp-1u);
    uint32_t receipt=usb_media_pause_sent();
    uint8_t action=accessory_automation_poll(&playback_accessory.state,now,
        input==1 && stamp && age<1000u,is_usb_streaming && stamp && age<150u,receipt);
    if(action&ACCESSORY_AUTOMATION_CANCEL)usb_media_cancel_automatic();
    if(input!=1)return;
    if(action&ACCESSORY_AUTOMATION_PAUSE)
        accessory_automation_sent(&playback_accessory.state,ACCESSORY_AUTOMATION_PAUSE,
            aacp_media_controls_owned() && usb_media_enqueue(USB_MEDIA_AUTO_PAUSE),receipt,now);
    else if(action&ACCESSORY_AUTOMATION_PLAY)
        accessory_automation_sent(&playback_accessory.state,ACCESSORY_AUTOMATION_PLAY,
            aacp_media_controls_owned() && usb_media_enqueue(USB_MEDIA_AUTO_PLAY),receipt,now);
}

static void playback_accessory_poll(void) {playback_accessory_update(true);}

void dongle_playback_accessory_event(const uint8_t *packet,uint16_t size) {
    if(!packet || size<6)return;
    playback_accessory_update(false);
    if(playback_accessory.admitted || (size==11 && packet[4]==9))
        accessory_automation_packet(&playback_accessory.state,packet,size,btstack_run_loop_get_time_ms());
    playback_accessory_poll();
}

void playback_accessory_cancel_automatic_media(void) {
    accessory_automation_cancel_media(&playback_accessory.state);
    usb_media_cancel_automatic();
}

static uint8_t playback_accessory_duck(void) {
    if (!playback_accessory.admitted) return ACCESSORY_DUCK_OFF;
    return accessory_automation_duck(&playback_accessory.state,btstack_run_loop_get_time_ms());
}

bool dongle_playback_conversation_duck(uint32_t now) {
    return playback_accessory.admitted && accessory_automation_duck_active(&playback_accessory.state,now) &&
        playback_accessory.ownership==aacp_audio_ownership_epoch() &&
        playback_accessory.mic_generation==usb_mic_request_generation() &&
        playback_accessory.session==aacp_control_session() &&
        (playback_accessory.input!=1 || playback_accessory.host==usb_media_generation()) &&
        playback_accessory.cid==media_tracker.avdtp_cid && aacp_control_ready() && aacp_audio_owned();
}

static void playback_accessory_signal(const void *src,uint16_t frames,bool floating) {
    bool any = false, program = false;
    for(unsigned i=0;i<2u*frames;++i) {
        if(floating) {
            uint32_t magnitude = playback_pcm_finite_bits((const uint8_t *)src + i * sizeof(float)) & 0x7fffffffu;
            any |= magnitude != 0;
            program = magnitude > 0x39000000u; // Absolute level above 4/32768 in binary32.
        } else {
            int16_t sample;memcpy(&sample,(const uint8_t *)src+i*sizeof(sample),sizeof(sample));
            any |= sample != 0;
            program = sample < -4 || sample > 4;
        }
        if (program) break;
    }
    if (any) {
        uint32_t stamp = btstack_run_loop_get_time_ms() + 1u;
        if (!stamp) stamp = UINT32_MAX;
        atomic_store_explicit(&usb_signal_stamp, stamp, memory_order_release);
        if (program) atomic_store_explicit(&usb_program_stamp, stamp, memory_order_release);
    }
}

static bool playback_program_present(void) {
    if (call_active || call_opened) return false;
    if (!is_usb_streaming) return phone_active;
    if (phone_active || phone_opened) return false;
    // Windows can keep both OUT and AVDTP open during pause. Use the same
    // above-dither evidence and one-second silence tolerance as normal scanning.
    uint32_t stamp = atomic_load_explicit(&usb_program_stamp, memory_order_acquire);
    return stamp && btstack_run_loop_get_time_ms() - (stamp - 1u) < 1000u;
}

bool media_session_program_playing(void) {
    return media_tracker.streaming && playback_program_present();
}

bool dongle_playback_narrow_scan(void) {
    // PCM can arrive before Start and continue after ownership passes
    // to the phone. Standby needs normal scanning to detect a return.
    return a2dp_is_connected_flag && !profile_pending && !playback_released &&
        aacp_audio_owned() && (!playback_peer_suspended || playback_scan_recovering_usb()) &&
        playback_program_present();
}

bool dongle_playback_defer_scan(void) {
#if AIRPODS_RADIO_STUDY
    // Measure prepared-packet waits independently of the scan policy.
    static uint32_t observed_wait;
    static bool observed;
    if (is_usb_streaming && !phone_active && media_tracker.codec_ready_to_send == 1) {
        uint32_t wait = btstack_run_loop_get_time_ms() - media_tracker.send_wait_start;
        if (wait >= 20u && (!observed || observed_wait != media_tracker.send_wait_start)) {
            observed_wait = media_tracker.send_wait_start;
            observed = true;
            bt_hci_radio_study_wait(wait, usb_mic_requested() || aacp_mic_active(), playback_game.requested);
        }
    } else observed = false;
#endif
    static uint8_t held_input;
    static uint32_t held_session, held_owner, held_usb_revision, last_usb_signal;
    // Protect PC audio at the first program sample, even before AVDTP Start.
    // Windows can keep OUT open on silence. Do not equate that with playback.
    uint8_t input = is_usb_streaming ? (!phone_active && !phone_opened ? 1 : 0) : phone_active ? 2 : 0;
    uint32_t session = aacp_control_session();
    uint32_t owner = aacp_audio_ownership_epoch();
    if (input != held_input || session != held_session || owner != held_owner ||
        (input == 1 && usb_playback_revision != held_usb_revision)) held_input = 0;

    if (input == 1) {
        // Windows may continue feeding zero PCM after Pause. Allow short silent passages.
        bool game = playback_game.requested && !playback_game.failed && playback_game_eligible();
        uint32_t stamp = atomic_load_explicit(game ? &usb_signal_stamp : &usb_program_stamp,
                                               memory_order_acquire);
        uint32_t now = btstack_run_loop_get_time_ms();
        // Changing thresholds can expose a much older program sample.
        // Keep the last real hold time, without renewing it with dither.
        if (!held_input || !last_usb_signal ||
            (stamp && now - (stamp - 1u) < now - (last_usb_signal - 1u))) last_usb_signal = stamp;
        if (!last_usb_signal || now - (last_usb_signal - 1u) >= 1000u) input = 0;
    }
    if (!input || !a2dp_is_connected_flag || !aacp_audio_owned() || playback_released ||
        profile_pending || call_active || call_opened || (input == 2 && cur_codec != 4) ||
        (playback_peer_suspended && (held_input != 1 || !playback_scan_recovering_usb()))) {
        held_input = 0;
    } else if (!held_input && (input == 1 ||
               (playback_game.requested && !playback_game.failed && media_tracker.streaming &&
                aacp_control_ready() && playback_game_eligible()))) {
        // The same route must keep its hold through a local recovery or mode change.
        held_input = input;
        held_session = session;
        held_owner = owner;
        held_usb_revision = usb_playback_revision;
    }
    return held_input != 0;
}

bool dongle_playback_priority_scope(uint16_t *media_cid) {
#if defined(AIRPODS_EXPERIMENTAL_RADIO0076) && AIRPODS_EXPERIMENTAL_RADIO0076
    // The stream can start before USB ownership or Game Mode is enabled.
    *media_cid = sc.local_stream_endpoint ? sc.local_stream_endpoint->l2cap_media_cid : 0;
    bool requested = playback_game.requested;
#if AIRPODS_TEST_USB_A2DP_PRIORITY
    // Compare controller scheduling on ordinary USB playback with the same receiver and scan policy.
    requested |= is_usb_streaming;
#endif
    if (!*media_cid || !requested || !usb_host_active() || phone_opened || phone_active ||
        call_active || call_opened || usb_mic_requested() || mic_prepare_open ||
        mic_recovery_pending || aacp_mic_requested() || aacp_mic_active() || profile_pending ||
        !a2dp_is_connected_flag || playback_released || !media_tracker.avdtp_cid || cur_codec != 4 ||
        memcmp(cur_active_device, (const uint8_t *)get_device_addr(), 6) ||
        !playback_game_eligible() || !aacp_control_ready() || !aacp_audio_owned())
        return false;
    return true;
#else
    *media_cid = 0;
    return false;
#endif
}

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
__not_in_flash("audio_slot_push_data")
#endif
static void audio_slot_push_data(const void *src, uint16_t stereo_pair_count, bool floating) {
    critical_section_enter_blocking(&playback_pcm_lock);
    if (!phone_active && !call_active && src && stereo_pair_count) {
        playback_accessory_signal(src,stereo_pair_count,floating);
        usb_ingress_frames+=stereo_pair_count;
#if AIRPODS_PIXEL_PACKET_PACING
        playback_pcm.usb_last_ingress_us = time_us_32();
#endif
        if(inspect_enabled)playback_inspect_samples(&playback_inspect,src,2u*stereo_pair_count,floating,true,time_us_32());
        if (playback_pcm.used <= PLAYBACK_USB_ACTIVE_LIMIT)
            media_tracker.usb_duplex_retained_epoch = 0;
        playback_pcm_push_data(&playback_pcm,src,stereo_pair_count,floating);
        if(playback_pcm.used>playback_metrics.pcm_peak)playback_metrics.pcm_peak=playback_pcm.used;
        bool running=playback_pcm.primed_on_wire && is_usb_streaming && media_tracker.streaming;
        uint32_t debt=4u*pcm_frame_samples;
        if(debt<PLAYBACK_USB_DEBT_LIMIT)debt=PLAYBACK_USB_DEBT_LIMIT;
        uint32_t limit=running?PLAYBACK_USB_RESERVE+debt:PLAYBACK_USB_MIN_FRAMES;
        // Give the worker one ELD packet to drain a burst before forcing stream recovery.
        if(running && cur_codec==4)limit+=PLAYBACK_ELD_FRAME_SAMPLES;
#if AIRPODS_PIXEL_PACKET_PACING
        if (running && cur_codec == 4) limit += playback_pcm.usb_pacing_reserve;
#endif
        // Retain one extra unit during a bounded send gap on a steady normal-buffer route.
        if (playback_pcm.used > limit) {
            bool normal = playback_usb_normal_headroom();
            bool pending = !usb_recovery_drops && playback_usb_finish_pending_grant(true);
            // A second USB packet can beat the worker to a small pending trim.
            // Keep the earned queue allowance until that trim is charged. Losing
            // a whole extra unit here would itself exhaust the 480-frame credit.
            bool retain = !usb_recovery_drops || (normal && usb_recovery_drops <= media_tracker.usb_trim_credit &&
                                                 time_us_32() - media_last_sent_us < 40000u);
            if (playback_usb_duplex_retained(true) || normal || pending || playback_repair_headroom())
                limit += PLAYBACK_ELD_FRAME_SAMPLES;
            // USB can beat the timer to either high-water mark, on either
            // side of a grant. Usually only one tick of PCM is outstanding.
            // Only the timer can charge the encoder for that tick.
            uint32_t due = media_tracker.samples_ready;
            if (!usb_recovery_drops && (normal || pending) &&
                due < PLAYBACK_USB_DEBT_LIMIT + 2u * PLAYBACK_ELD_FRAME_SAMPLES) {
                uint32_t elapsed = btstack_run_loop_get_time_ms() - media_tracker.time_audio_data_sent;
                if (elapsed > 10u && elapsed <= 90u && normal && playback_pcm.used > limit &&
                    playback_usb_late_prepare(due + elapsed * 48u))
                    due += elapsed * 48u;
                else
                    due += elapsed < 10u ? elapsed * 48u : PLAYBACK_ELD_FRAME_SAMPLES;
            }
            if (playback_pcm.used > limit && retain &&
                ((pending && time_us_32() - media_last_sent_us >= 80000u) ||
                 (normal && playback_usb_grant_has_receiver_margin() &&
                  due >= PLAYBACK_USB_DEBT_LIMIT + PLAYBACK_ELD_FRAME_SAMPLES)))
                limit += PLAYBACK_ELD_FRAME_SAMPLES;
            if (playback_pcm.used > limit && retain) {
                uint32_t catchup = playback_usb_normal_catchup_limit(due,true);
                if (catchup && limit < PLAYBACK_USB_RESERVE + catchup)
                    limit = PLAYBACK_USB_RESERVE + catchup;
            }
        }
        uint32_t dropped=playback_pcm.dropped_pending+playback_pcm_limit(&playback_pcm,limit);
        playback_pcm.dropped_pending=0;
        playback_metrics.pcm_drops+=dropped;
        PB_ADD(running?TRACE_ACTIVE_DROP:TRACE_STARTUP_DROP,dropped);
        if(dropped && running) {
            // A delayed Suspend can produce a drop every USB frame. Keep
            // the first and all frame counts without evicting the cause.
            if (!usb_recovery_drops || !playback_restart_blocks_send())
                PB_EVENT(TRACE_DROP,dropped,playback_pcm.used);
            usb_recovery_drops+=dropped;
            if (cur_codec==4) {
                // Multiple USB arrivals can trim the same pending read.
                // Leave the actual stereo fade to the encoder worker.
                uint32_t lost=playback_pcm.usb_trim_frames+dropped;
                playback_pcm.usb_trim_frames=lost<UINT16_MAX ? (uint16_t)lost : UINT16_MAX;
            }
        }
        PB_MAX(TRACE_PCM_MAX,playback_pcm.used);
    }
    critical_section_exit(&playback_pcm_lock);
}
void audio_slot_push_samples(const int16_t *src,uint16_t frames) {
    audio_slot_push_data(src,frames,false);
}
void audio_slot_push_float(const float *src,uint16_t frames) {
    audio_slot_push_data(src,frames,true);
}
#if AIRPODS_USB_EXPLICIT_FEEDBACK
uint32_t audio_slot_usb_feedback_q16(uint32_t now_us) {
    return playback_usb_feedback_read(&usb_clock, now_us);
}
#endif
void audio_slot_usb_reset(void) {
    playback_encoder_invalidate();
    critical_section_enter_blocking(&playback_pcm_lock);
    if(!phone_active && !call_active)playback_pcm_clear(&playback_pcm,audio_slot_capacity());
    playback_usb_clock_reset(&usb_clock);
    usb_recovery_drops=0;
    critical_section_exit(&playback_pcm_lock);
}

static uint16_t audio_pcm_read(uint16_t frames) {
    btstack_assert(cur_codec!=4 || frames==480);
    critical_section_enter_blocking(&playback_pcm_lock);
    // A USB edge after a job is stamped must not spend the new stream's onset.
    if (!playback_encoder_scope_current()) {
        critical_section_exit(&playback_pcm_lock);
        return 0;
    }
    bool external = phone_active || call_active;
    // The IRQ can replace USB between policy polls. Leave the new stream's
    // idle prefix and samples untouched until the stale clock is retired.
    if (playback_adjust.running && playback_adjust.usb_revision &&
        playback_adjust.usb_revision != usb_playback_revision && is_usb_streaming && !external) {
        critical_section_exit(&playback_pcm_lock);
        return REFILL_WAIT_USB;
    }
    uint16_t prefix = 0;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    if (cur_codec != 4 || external || !is_usb_streaming || playback_pcm.priming ||
        !playback_pcm.primed_on_wire || playback_adjust.running) {
        usb_clock.reopening = false;
        usb_clock.idle_tail = 0;
    }
#endif
    if (external && !phone_buffer_started && playback_pcm.priming == 0) {
        uint32_t prefill = call_active ? (uint32_t)frames + 960u : phone_clock_prefill(acc_num_simples);
        if (playback_pcm.used < prefill) {
            memset(&encoder_pcm, 0, (size_t)frames * 2 * (cur_codec==4?sizeof(int32_t):sizeof(int16_t)));
            critical_section_exit(&playback_pcm_lock);
            return frames;
        }
        phone_buffer_started = true;
    }
    bool correcting=cur_codec==4 && is_usb_streaming && !external &&
        !playback_pcm.priming && playback_adjust.running;
    uint16_t source_frames=frames;
    uint32_t rate=usb_clock.rate_q16*10u;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    if (cur_codec == 4) {
        rate = 655360u;
        if (!is_usb_streaming || external || correcting || playback_pcm.priming || !playback_pcm.primed_on_wire)
            playback_usb_feedback_publish(&usb_clock, 0, false, 0);
    }
#endif
    uint32_t queued=0;
#if AIRPODS_PIXEL_PACKET_PACING
    bool spliced = false, blend = false;
#endif
    if (correcting) {
#if AIRPODS_PIXEL_PACKET_PACING
        bool slow = playback_adjust.interval == 11;
        bool manual_refill = !slow && playback_adjust.target == 150 && !playback_adjust.automatic_refill;
        uint32_t read_floor = slow ? frames : frames + 96u;
        uint32_t splice_below = read_floor;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
        // Feedback replaces only about 47 frames per second. Keep the operating
        // reserve once a manual refill already needs overlap, or stop borrowing
        // from it on a best-effort automatic return.
        if (!slow && playback_adjust.automatic_refill) {
            uint32_t elapsed = btstack_run_loop_get_time_ms() - media_tracker.time_audio_data_sent;
            if (!playback_usb_refill_covered(playback_pcm.used, frames, media_tracker.samples_ready,
                    media_tracker.acc_num_missed_samples, elapsed)) {
                critical_section_exit(&playback_pcm_lock);
                return 0;
            }
        } else if (manual_refill && playback_adjust.refill_frames) splice_below = frames + PLAYBACK_USB_RESERVE;
#endif
        if (manual_refill &&
            time_us_32() - playback_pcm.usb_last_ingress_us <= 4000u &&
            playback_pcm.used < splice_below && (!playback_adjust.refill_frames ||
            usb_ingress_frames - playback_adjust.source_cursor >= frames)) {
            uint32_t started_us = time_us_32();
            uint32_t anchor = playback_pcm.read;
            uint32_t available = playback_pcm.used;
            uint32_t past = refill_snapshot(&playback_pcm, &encoder_resample);
            if (past) {
                critical_section_exit(&playback_pcm_lock);
                uint32_t lag = refill_choose_lag(&encoder_resample, past, available);
                critical_section_enter_blocking(&playback_pcm_lock);
                if (!playback_encoder_scope_current()) {
                    critical_section_exit(&playback_pcm_lock);
                    return 0;
                }
                if (lag && playback_pcm.read == anchor && playback_pcm.usb_valid_past >= lag &&
                    playback_pcm.used >= REFILL_OVERLAP && playback_pcm.used < splice_below &&
                    time_us_32() - playback_pcm.usb_last_ingress_us <= 4000u) {
                    playback_adjust.refill_frames += refill_rewind(&playback_pcm, &encoder_resample,
                                                                   lag, &blend);
                    playback_adjust.source_cursor = usb_ingress_frames;
                    spliced = true;
                }
            }
            uint32_t elapsed_us = time_us_32() - started_us;
            if (elapsed_us > playback_adjust.refill_max_us) playback_adjust.refill_max_us = elapsed_us;
        }
        uint32_t write_headroom = playback_pcm.capacity - playback_pcm.used;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
        // This unity-rate read frees one whole unit before the USB writer can run.
        write_headroom += frames;
#endif
        if (playback_pcm.used < (spliced ? frames : read_floor) ||
            (slow && write_headroom < 2u * frames)) {
            // A live 48 kHz host can provide the full unit and guard in twelve USB frames.
            bool wait = manual_refill && time_us_32() - playback_pcm.usb_last_ingress_us <= 4000u &&
                (int32_t)(btstack_run_loop_get_time_ms() - playback_adjust.next_unit_ms) < 12;
            critical_section_exit(&playback_pcm_lock);
            return wait ? REFILL_WAIT_USB : 0;
        }
        rate = 655360u; // Unity with the existing FIR history and fractional phase.
        if (slow && playback_pcm.usb_pacing_reserve + 48u <= playback_pcm.capacity)
            playback_pcm.usb_pacing_reserve += 48u;
        // A manual Off splice can leave up to one lag beyond the normal
        // reserve. Keep its send-gap headroom until USB feedback drains it.
        if (spliced) {
            uint32_t needed = frames + PLAYBACK_USB_RESERVE;
            playback_pcm.usb_pacing_reserve = playback_pcm.used > needed ? playback_pcm.used - needed : 0;
        } else if (!slow)
            playback_pcm.usb_pacing_reserve = playback_pcm.usb_pacing_reserve > 48u ?
                playback_pcm.usb_pacing_reserve - 48u : 0;
#else
        source_frames=playback_adjust_source_frames(&playback_adjust,usb_ingress_frames);
        // For a 480-frame unit this step consumes exactly source_frames at any inherited FIR phase.
        rate=(source_frames/3u)*4096u;
#endif
    } else if (is_usb_streaming && !external && playback_pcm.primed_on_wire && !playback_pcm.priming) {
        uint32_t elapsed=btstack_run_loop_get_time_ms()-media_tracker.time_audio_data_sent;
        uint32_t due=media_tracker.samples_ready+(uint32_t)((uint64_t)elapsed*a2dp_sample_rate()/1000u);
        queued=due>frames?due-frames:0;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
        if (usb_clock.reopening || usb_clock.idle_tail) {
            // A USB edge can arrive between job admission and this read.
            if (!playback_encoder_scope_current()) {
                critical_section_exit(&playback_pcm_lock);
                return 0;
            }
            if (usb_clock.reopening) {
                // Continue the idle stream up to the first program sample. Measure
                // once, including elapsed deadlines, so slow input cannot keep
                // postponing playback. Feedback alone takes ~18 s to refill.
                uint32_t need = PLAYBACK_USB_RESERVE + frames + queued;
                uint32_t missing = need > playback_pcm.used ? need - playback_pcm.used : 0;
                usb_clock.idle_tail = missing > PLAYBACK_USB_ACTIVE_LIMIT ? PLAYBACK_USB_ACTIVE_LIMIT : missing;
                usb_clock.reopening = false;
            }
            prefix = usb_clock.idle_tail < frames ? usb_clock.idle_tail : frames;
            usb_clock.idle_tail -= prefix;
            if (prefix == frames) {
                critical_section_exit(&playback_pcm_lock);
                memset(encoder_pcm.q31, 0, 2u * frames * sizeof(*encoder_pcm.q31));
                return frames;
            }
        }
#else
        if (cur_codec==4) rate=playback_usb_clock_render_rate(&usb_clock,queued,frames)*10u;
#endif
    }
    if (playback_pcm.usb_trim_frames) {
        uint16_t lost=playback_pcm.usb_trim_frames;
        if (cur_codec==4 && is_usb_streaming && !external && !playback_pcm.priming &&
            lost<=PLAYBACK_ELD_FRAME_SAMPLES)
            playback_pcm_rebase(&playback_pcm,playback_pcm.used,lost);
        else playback_pcm.usb_trim_frames=0;
    }
    uint32_t resample_missing=0;
    if(is_usb_streaming && !external && playback_pcm.priming==0 &&
       playback_pcm_prepare_resample_fill(&playback_pcm,&encoder_resample,frames-prefix,rate,
                                          &resample_missing)) {
        // Never jump to undelayed raw PCM when fractional lookahead is short.
        // A shortage is audible source loss even if all whole output frames fit.
        playback_metrics.pcm_underflows+=resample_missing;
        bool active=playback_pcm.primed_on_wire;
        PB_ADD(active?TRACE_ACTIVE_ZERO:TRACE_STARTUP_ZERO,resample_missing);
        if(active && resample_missing)PB_EVENT(TRACE_ZERO,resample_missing,playback_pcm.used);
        if(playback_pcm.used<playback_trace.stats[TRACE_PCM_MIN])playback_trace.stats[TRACE_PCM_MIN]=playback_pcm.used;
        // Keep the FIR delay from the first real frame; only its clock feedback waits for priming.
        if(playback_pcm.primed_on_wire && !correcting) {
            uint32_t remaining=playback_pcm.used>queued?playback_pcm.used-queued:0;
            bool frozen=queued>=frames || usb_recovery_drops!=0 || resample_missing!=0;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
            uint32_t parked = 0;
#endif
#if AIRPODS_PIXEL_PACKET_PACING
            // Return the extra queue allowance as its samples reach the encoder.
            uint32_t excess = remaining > PLAYBACK_USB_RESERVE ? remaining - PLAYBACK_USB_RESERVE : 0;
            if (!frozen && playback_pcm.usb_pacing_reserve > excess)
                playback_pcm.usb_pacing_reserve = excess;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
            parked = playback_pcm.usb_pacing_reserve;
#endif
#endif
            playback_usb_clock_update(&usb_clock,remaining,frames,frozen);
#if AIRPODS_USB_EXPLICIT_FEEDBACK
            playback_usb_feedback_publish(&usb_clock, time_us_32(), cur_codec == 4 && !frozen, parked);
#endif
            playback_trace.stats[TRACE_CLOCK_Q16]=rate/10u;
        }
        critical_section_exit(&playback_pcm_lock);
#if AIRPODS_PIXEL_PACKET_PACING
        if (blend) refill_blend(&encoder_resample);
#endif
        bool drift=cur_codec==4 && !correcting && encoder_resample.rate!=655360u;
        bool fixed_fir=cur_codec==4 && encoder_resample.rate==655360u && encoder_resample.fraction!=0;
        uint32_t render_started=(drift || fixed_fir)?time_us_32():0;
        if(cur_codec==4) {
            if (prefix) memset(encoder_pcm.q31, 0, 2u * prefix * sizeof(*encoder_pcm.q31));
            playback_pcm_render_q31(&encoder_resample,encoder_pcm.q31 + 2u * prefix);
        }
        else playback_pcm_render(&encoder_resample,encoder_pcm.s16);
        if(drift) {
            ++playback_work_metrics.usb_drift_jobs;
            playback_work_metrics.usb_drift_us+=time_us_32()-render_started;
        } else if (fixed_fir) {
            ++playback_work_metrics.usb_fixed_fir_jobs;
            playback_work_metrics.usb_fixed_fir_us+=time_us_32()-render_started;
        }
        return source_frames;
    }
    uint32_t priming=playback_pcm.priming<frames ? playback_pcm.priming : frames;
    uint32_t copied=cur_codec==4?playback_pcm_read_q31(&playback_pcm,encoder_pcm.q31,frames):
        playback_pcm_read(&playback_pcm,encoder_pcm.s16,frames);
    if (is_usb_streaming || external) playback_metrics.pcm_underflows+=frames-priming-copied;
    uint32_t missing=frames-priming-copied;
    bool active=(is_usb_streaming || external) && playback_pcm.primed_on_wire;
    PB_ADD(active?TRACE_ACTIVE_ZERO:TRACE_STARTUP_ZERO,missing);
    if(active && missing)PB_EVENT(TRACE_ZERO,missing,playback_pcm.used);
#if AIRPODS_LEGACY_PHONE_RELAY
    if (active && missing && phone_active && !call_active && !is_usb_streaming)
        phone_sink_record_loss(false, missing, playback_pcm.used, media_tracker.samples_ready);
    if (external) {
        if (phone_buffer_started && playback_pcm.used < playback_trace.stats[TRACE_PCM_MIN])
            playback_trace.stats[TRACE_PCM_MIN] = playback_pcm.used;
        uint32_t factor = phone_clock_update(&phone_clock, playback_pcm.used, frames);
        btstack_resample_set_factor(&phone_resampler, factor);
        playback_trace.stats[TRACE_CLOCK_Q16] = factor;
    }
#endif
    critical_section_exit(&playback_pcm_lock);
    return frames;
}

bool check_is_streaming(){
    return is_streaming;
}
bool dongle_playback_transitioning(void) {
    return playback_restart_pending() || playback_idle_phase == PLAYBACK_SUSPENDING || playback_idle_phase == PLAYBACK_STARTING ||
        playback_idle_phase == PLAYBACK_CLAIMING ||
        playback_adjust_busy(&playback_adjust);
}

bool get_usb_streaming(void) { return is_usb_streaming; }

void set_usb_streaming(bool flag){
#if AIRPODS_LEGACY_PHONE_RELAY
    if (flag && (call_opened || call_active)) bridge_call_stop();
#endif
    if(is_usb_streaming!=flag) {
        atomic_store_explicit(&usb_program_stamp, 0, memory_order_release);
        playback_encoder_invalidate();
        critical_section_enter_blocking(&playback_pcm_lock);
        if (flag) {
            if (!++usb_playback_revision) ++usb_playback_revision; // Zero means no USB scope.
            atomic_store_explicit(&usb_signal_stamp, 0, memory_order_release);
        }
        playback_usb_clock_reset(&usb_clock);
#if AIRPODS_USB_EXPLICIT_FEEDBACK
        usb_clock.reopening = flag && cur_codec == 4 && media_tracker.streaming &&
            !phone_active && !call_active && playback_pcm.primed_on_wire &&
            !playback_pcm.priming && !playback_pcm.used;
#endif
        playback_pcm.fraction=0;
        usb_recovery_drops=0;
        critical_section_exit(&playback_pcm_lock);
    }
    if (is_usb_streaming && !flag && !phone_active && !call_active) {
        critical_section_enter_blocking(&playback_pcm_lock);
        playback_pcm_clear(&playback_pcm, audio_slot_capacity());
        critical_section_exit(&playback_pcm_lock);
    }
    is_usb_streaming = flag;
}

bool get_allow_switch_slot(){
    return allow_switch_slot;
}


// Caller holds the PCM lock. A partly filled packet belongs to one source.
static void playback_encoder_stamp(void) {
    encoder_job.session = aacp_control_session();
    encoder_job.ownership = aacp_audio_ownership_epoch();
    encoder_job.usb_revision = usb_playback_revision;
    encoder_job.epoch_at_prepare = atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed);
    encoder_job.input = (is_usb_streaming ? 1u : 0u) | (phone_active ? 2u : 0u) | (call_active ? 4u : 0u);
    encoder_job.handle = handleAAC;
    encoder_job.codec = cur_codec;
}

static int fill_sbc_audio_buffer(a2dp_media_sending_context_t * context){
    if (playback_encoder_busy()) return 0;
    int total_num_bytes_read = 0;
    unsigned int num_audio_samples_per_sbc_buffer = btstack_sbc_encoder_num_audio_frames();

    while (context->samples_ready >= num_audio_samples_per_sbc_buffer &&
           context->codec_num_frames < 15 &&
           (context->max_media_payload_size - context->codec_storage_count - 1) >= sbc_frame_bytes){

        if (!context->codec_storage_count) {
            critical_section_enter_blocking(&playback_pcm_lock);
            playback_encoder_stamp();
            encoder_job.samples = (uint16_t)(2u * num_audio_samples_per_sbc_buffer);
            critical_section_exit(&playback_pcm_lock);
        }
        if (!audio_pcm_read((uint16_t)num_audio_samples_per_sbc_buffer)) break;
        playback_duck_s16(&sbc_duck,encoder_pcm.s16,num_audio_samples_per_sbc_buffer,
            (uint32_t)a2dp_sample_rate(),playback_accessory_duck());
        uint32_t started=time_us_32();
        if(!context->codec_storage_count)packet_oldest_us=started;
        btstack_sbc_encoder_process_data(encoder_pcm.s16);
        playback_encode_measured(started);
        ++playback_metrics.encoded_units;

        uint16_t sbc_frame_size = btstack_sbc_encoder_sbc_buffer_length();
        uint8_t * sbc_frame = btstack_sbc_encoder_sbc_buffer();

        total_num_bytes_read += num_audio_samples_per_sbc_buffer;

        memcpy(&context->codec_storage[1 + context->codec_storage_count], sbc_frame, sbc_frame_size);
        context->codec_storage_count += sbc_frame_size;
        ++context->codec_num_frames;
        context->samples_ready -= num_audio_samples_per_sbc_buffer;

    }

    return total_num_bytes_read;
}

#ifdef HAVE_AAC_FDK

static int playback_encoder_failed(a2dp_media_sending_context_t *context) {
    printf("[PLAYBACK] aborted: codec=%u phase=%u\n", cur_codec, playback_idle_phase);
    bt_hci_priority_transition(PRIORITY_CLOSE);
    a2dp_demo_timer_stop(context);
    finish_scan_avdtp_codec = false;
    aacp_disconnect();
    a2dp_source_disconnect(context->avdtp_cid);
    return -1;
}

static bool aaceld_encoder_init(void) {
    if (playback_encoder_busy()) {
        if (encoder_job.deferred_size) return true;
        playback_encoder_invalidate();
        encoder_job.reset_pending = true;
        encoder_job.deferred_session = aacp_control_session();
        encoder_job.reset_cid = media_tracker.avdtp_cid;
        memcpy(encoder_job.deferred_peer, cur_active_device, sizeof(encoder_job.deferred_peer));
        return true;
    }
    if (handleAAC != NULL) aacEncClose(&handleAAC);
    handleAAC = NULL;
    if (aacEncOpen(&handleAAC, 0x01, 2) != AACENC_OK) return false;
    const struct { AACENC_PARAM key; UINT value; } params[] = {
        {AACENC_AOT, 39}, {AACENC_BITRATE, playback_bitrate.current ? playback_bitrate.current : aaceld_bitrate},
        {AACENC_SAMPLERATE, 48000}, {AACENC_CHANNELMODE, MODE_2},
        {AACENC_GRANULE_LENGTH, PLAYBACK_ELD_FRAME_SAMPLES},
        {AACENC_SBR_MODE, 0}, {AACENC_BITRATEMODE, playback_options.rate_mode ? 5u : 0u},
        {AACENC_PEAK_BITRATE, playback_bitrate.current ? playback_bitrate.current : aaceld_bitrate}, {AACENC_AFTERBURNER, 0},
        {AACENC_TRANSMUX, TT_MP4_RAW}
    };
    for (size_t i = 0; i < sizeof(params) / sizeof(params[0]); ++i) {
        if (aacEncoder_SetParam(handleAAC, params[i].key, params[i].value) != AACENC_OK) goto fail;
    }
    if (aacEncoder_SetParam(handleAAC,AACENC_BANDWIDTH,
        aaceld_bandwidth(aaceld_bitrate,playback_options.rate_mode))!=AACENC_OK) goto fail;
    if (aacEncEncode(handleAAC, NULL, NULL, NULL, NULL) != AACENC_OK ||
        aacEncInfo(handleAAC, &aacinf) != AACENC_OK ||
        playback_aac_frame_samples(48000, aacinf.inputChannels, aacinf.frameLength, true) == 0 ||
        aacEncoder_GetParam(handleAAC,AACENC_PEAK_BITRATE)!=(playback_bitrate.current ? playback_bitrate.current : aaceld_bitrate) ||
        aacEncoder_GetParam(handleAAC,AACENC_BITRATEMODE)!=(playback_options.rate_mode ?
            ((playback_bitrate.current ? playback_bitrate.current : aaceld_bitrate)<192000 ? 4u : 5u) : 0u)) goto fail;
    ++playback_inspect.stats[11];
    playback_inspect.stats[10]=0;
    return true;
fail:
    aacEncClose(&handleAAC);
    handleAAC = NULL;
    return false;
}

// A failed update is rolled back before another PCM unit can enter the encoder.
static int playback_eld_rate_update(uint32_t previous, uint32_t target) {
    if (!aaceld_variable_allowed || !handleAAC || previous < 128000u || previous > aaceld_bitrate ||
        target < 128000u || target > aaceld_bitrate ||
        (playback_options.rate_mode && (target % 800u || previous % 800u))) return 1;
    if (previous == target) return 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        uint32_t bitrate = attempt ? previous : target;
        AACENC_InfoStruct info;
        if (aacEncoder_SetParam(handleAAC, AACENC_BITRATE, bitrate) != AACENC_OK ||
            aacEncoder_SetParam(handleAAC, AACENC_PEAK_BITRATE, bitrate) != AACENC_OK ||
            aacEncoder_SetParam(handleAAC, AACENC_BITRATEMODE, playback_options.rate_mode ? 5u : 0u) != AACENC_OK ||
            aacEncEncode(handleAAC, NULL, NULL, NULL, NULL) != AACENC_OK ||
            aacEncInfo(handleAAC, &info) != AACENC_OK) continue;
        unsigned mode = aacEncoder_GetParam(handleAAC, AACENC_BITRATEMODE);
        if (info.inputChannels != 2 || info.frameLength != PLAYBACK_ELD_FRAME_SAMPLES ||
            info.confSize != aacinf.confSize || info.confSize > sizeof(info.confBuf) ||
            memcmp(info.confBuf, aacinf.confBuf, info.confSize) ||
            aacEncoder_GetParam(handleAAC, AACENC_SAMPLERATE) != 48000u ||
            aacEncoder_GetParam(handleAAC, AACENC_PEAK_BITRATE) != bitrate ||
            (playback_options.rate_mode ? (mode < 1 || mode > 5) : mode != 0)) continue;
        aacinf = info;
        return attempt ? 1 : 0;
    }
    return -1;
}

static bool playback_eld_steady_route(void) {
    return cur_codec == 4 && handleAAC && a2dp_is_connected_flag && media_tracker.streaming &&
        (is_usb_streaming || phone_active) && !call_active && !call_opened &&
        aacp_audio_owned() && playback_idle_phase == PLAYBACK_RUNNING &&
        !profile_pending && !a2dp_connect_pending && !aacp_mic_requested() && !aacp_mic_active() &&
        !mic_prepare_open && !mic_recovery_pending && !phone_output_recovery && !suspend_recovery_pending &&
        !playback_transport_stale && !playback_adjust_busy(&playback_adjust) &&
        !playback_game.waiting_tx && !playback_game.waiting_report && !playback_game.restore_failed &&
        (playback_game.phase == GAME_OFF || playback_game.phase == GAME_CONFIRMED) &&
        !usb_game_verification.needed && !usb_game_verification.queued;
}
static bool playback_bitrate_eligible(void) {
    return aaceld_variable_allowed && playback_eld_steady_route() && playback_pcm_warm();
}
void dongle_playback_airpods_credits(uint32_t gap_ms, uint16_t packets) {
    static uint32_t last_epoch, last_session, last_buffer_change;
    static bool steady_before;
    uint32_t epoch = atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed);
    uint32_t session = aacp_control_session();
    // HCI starts a new ACL with gap zero. The media epoch changes on pause, restart and PCM reset.
    bool same_scope = gap_ms && steady_before && epoch == last_epoch &&
        session == last_session && playback_game.sent_since == last_buffer_change;
    bool late = gap_ms >= 40;
    bool steady = aacp_control_ready() && playback_eld_steady_route();
    // Warmth persists within the media epoch. Lock PCM only to arm or confirm an exceptional gap.
    if (steady && (!same_scope || late)) steady = playback_pcm_warm();
    if (late && steady && same_scope)
        PB_EVENT(TRACE_CREDIT_GAP, gap_ms, packets);
    last_epoch = epoch;
    last_session = session;
    last_buffer_change = playback_game.sent_since;
    steady_before = steady;
}
static void playback_bitrate_game_packet(uint32_t wait_us, uint32_t gap_us) {
    if (!playback_bitrate.active || playback_bitrate.frozen || playback_bitrate.urgent ||
        playback_bitrate.target != playback_bitrate.current || !is_usb_streaming || phone_active ||
        !bitrate_game_requested || bitrate_input != 1u || !playback_game.requested ||
        !playback_game.low_latency_confirmed || playback_game.phase != GAME_CONFIRMED ||
        !playback_game_low_target(playback_game.target)) return;

    if (gap_us && gap_us <= 20000u && wait_us <= 10000u) {
        playback_bitrate.near_latched = false;
        return;
    }
    uint32_t now = btstack_run_loop_get_time_ms();
    if (playback_bitrate.near_latched) {
        // A burst straddling a poll is still one episode. A full second of ongoing stalls is fresh evidence.
        if ((uint32_t)(now - playback_bitrate.near_since) < 1000u) {
            playback_bitrate.near_seen = true;
            return;
        }
        playback_bitrate.near_latched = false;
    }
    // A 60 ms receiver target has at most one 10 ms ELD unit left at a 50 ms gap.
    // Require real can-send backpressure. A late encoder or a player pause alone is insufficient.
    if (wait_us < 30000u || wait_us > 60000u || gap_us < 50000u ||
        !playback_bitrate_eligible()) return;
    playback_bitrate.near_since = now;
    playback_bitrate.near_seen = playback_bitrate.near_latched = true;
    if (playback_bitrate.near_episodes < 2u) ++playback_bitrate.near_episodes;
}
static void playback_bitrate_transport_stalled(void) {
    if (!playback_bitrate_eligible()) return;
    bt_hci_radio_diagnostics_t radio;
    if (bt_hci_radio_diagnostics(&radio) && radio.epoch == bitrate_radio_epoch &&
        bitrate_input == (is_usb_streaming ? 1u : phone_active ? 2u : 0u) &&
        bitrate_game_requested == playback_game.requested)
        playback_bitrate_stalled(&playback_bitrate);
}
static void playback_bitrate_suspend(void) {
    // The USB trim and the controller flush can land in different polls. Check
    // the selected ACL once more before the accepted Suspend retires the grant.
    if (manual_restart.phase != RESTART_SUSPEND || manual_restart.id || manual_restart.source != 1 ||
        media_tracker.codec_ready_to_send != 1 || !media_tracker.codec_storage_count ||
        (uint32_t)(manual_restart.since - media_tracker.send_wait_start) <= 20u ||
        bitrate_input != 1 || bitrate_game_requested != playback_game.requested ||
        !playback_encoder_scope_current() || !playback_bitrate_eligible()) return;
    bt_hci_radio_diagnostics_t radio;
    if (!bt_hci_radio_diagnostics(&radio) || radio.epoch != bitrate_radio_epoch || !radio.flush_events) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (now - radio.last_flush_ms > now - media_tracker.send_wait_start) return;
    playback_bitrate_stalled(&playback_bitrate);
    playback_bitrate.restart_bound = playback_bitrate.urgent;
}
static bool playback_bitrate_restart_current(void) {
    return !playback_bitrate.restart_bound ||
        (!manual_restart.id && manual_restart.source == 1 && manual_restart.phase >= RESTART_START &&
         manual_restart.phase <= RESTART_SUBMITTED && bitrate_game_requested == playback_game.requested &&
         playback_restart_current());
}
static bool playback_bitrate_apply(a2dp_media_sending_context_t *context) {
    if (context->codec_storage_count || playback_bitrate.target == playback_bitrate.current ||
        (playback_bitrate.frozen && !playback_bitrate.urgent) || playback_bitrate.fault ||
        !playback_bitrate_restart_current() || !playback_bitrate_eligible() ||
        bitrate_discontinuities != playback_trace.stats[TRACE_ACTIVE_DROP] +
            playback_trace.stats[TRACE_ACTIVE_ZERO] + playback_trace.stats[TRACE_RECOVERIES]) return true;
    int result = playback_eld_rate_update(playback_bitrate.current, playback_bitrate.target);
    playback_bitrate_applied(&playback_bitrate, btstack_run_loop_get_time_ms(), result == 0);
    return result >= 0;
}
static void playback_bitrate_poll(uint32_t now) {
    bool active = a2dp_is_connected_flag && media_tracker.streaming && aacp_audio_owned() &&
        (is_usb_streaming || phone_active) && !call_active && !call_opened &&
        !aacp_mic_requested() && !aacp_mic_active() && !mic_prepare_open && !mic_recovery_pending &&
        playback_idle_phase == PLAYBACK_RUNNING;
    bt_hci_radio_active(active);
    bt_hci_radio_diagnostics_t radio;
    bool known = bt_hci_radio_diagnostics(&radio);
    bool eligible = playback_bitrate_eligible();
    uint32_t discontinuities = playback_trace.stats[TRACE_ACTIVE_DROP] +
        playback_trace.stats[TRACE_ACTIVE_ZERO] + playback_trace.stats[TRACE_RECOVERIES];
    uint8_t input = is_usb_streaming ? 1u : phone_active ? 2u : 0u;
    bool changed = input != bitrate_input || bitrate_game_requested != playback_game.requested;
    bool same_epoch = known && bitrate_radio_epoch == radio.epoch;
    bool scope_changed = known && !same_epoch;
    if (scope_changed || !aaceld_variable_allowed || cur_codec != 4 || !a2dp_is_connected_flag ||
        changed || !input || !aacp_audio_owned() || call_active || call_opened ||
        aacp_mic_requested() || aacp_mic_active() || mic_prepare_open || mic_recovery_pending ||
        playback_game.restore_failed || profile_pending || a2dp_connect_pending ||
        (!known && playback_bitrate.urgent) || !playback_bitrate_restart_current()) {
        playback_bitrate.urgent = playback_bitrate.restart_bound = false;
        playback_bitrate.target = playback_bitrate.current;
    } else if (same_epoch && active && playback_pcm_warm() &&
        (manual_restart.phase != RESTART_SUSPEND || manual_restart.id || manual_restart.source != 1) &&
        !playback_adjust_busy(&playback_adjust) && !playback_game.waiting_tx && !playback_game.waiting_report &&
        (playback_game.phase == GAME_OFF || playback_game.phase == GAME_CONFIRMED) &&
        radio.flush_events != playback_bitrate.last_flushes &&
        (playback_transport_stale || discontinuities != bitrate_discontinuities)) {
        // Radio-backed decreases survive recovery; generic PCM starvation never bypasses warmup.
        playback_bitrate_stalled(&playback_bitrate);
    }
    bitrate_input = input; bitrate_game_requested = playback_game.requested;
    if (!same_epoch || changed || discontinuities != bitrate_discontinuities)
        eligible = false;
    if (known) bitrate_radio_epoch = radio.epoch;
    bitrate_discontinuities = discontinuities;
    playback_bitrate_observe(&playback_bitrate, now, eligible,
        known ? radio.flush_events : playback_bitrate.last_flushes, bitrate_pressure);
}

static void playback_clock_accrue(a2dp_media_sending_context_t *,uint32_t);
static void playback_clock_debit(a2dp_media_sending_context_t *,uint32_t,uint8_t);

static int fill_aac_audio_buffer(a2dp_media_sending_context_t *context) {
    if (playback_encoder_busy()) return 0;
    if(!aacp_audio_owned()) {
        playback_continuity_reset(&output_continuity);
        return 0;
    }
    uint32_t now = btstack_run_loop_get_time_ms();
    if (playback_adjust.running) {
        int32_t late = (int32_t)(now - playback_adjust.next_unit_ms);
        if (late < 0) return 0;
        uint8_t interval = playback_adjust.interval;
        unsigned budget = PLAYBACK_ADJUST_CATCH_UP_UNITS * (interval > 10 ? interval : 10);
        if ((uint32_t)late >= budget) {
            if (interval == 11) {
                playback_adjust_cancel_stream(context,now,interval);
                playback_adjust.failed = true;
                return 0;
            }
            // The fast clock still has to earn its lead from actual sends.
            playback_adjust.next_unit_ms = now;
        }
    }
    (void)playback_encoder_packet_current(NULL);
    if (cur_codec == 4 && !playback_bitrate_apply(context)) return playback_encoder_failed(context);
    if(playback_adjust.running)playback_clock_accrue(context,btstack_run_loop_get_time_ms());
    unsigned frames = acc_num_simples;
    unsigned header = cur_codec == 4 ? PLAYBACK_ELD_HEADER_SIZE : 0;
    unsigned minimum = cur_codec == 4 ? playback_eld_au_ceiling(aaceld_bitrate,
        playback_options.rate_mode != 0) + header : 50u;
    if (!handleAAC) return playback_encoder_failed(context);
    if (context->samples_ready < frames ||
        context->max_media_payload_size - context->codec_storage_count < (int)minimum) return 0;
    btstack_assert(frames <= AUDIO_SLOT_MAX_SAMPLES);
    encoder_job.unit_started = time_us_32();
    if (context->usb_due) {
        ++playback_work_metrics.usb_due_jobs;
        playback_work_metrics.usb_due_us+=encoder_job.unit_started-media_last_sent_us;
        context->usb_due=false;
    }
    atomic_store_explicit(&usb_send_wake, false, memory_order_relaxed);
    critical_section_enter_blocking(&playback_pcm_lock);
    if (context->codec_storage_count && !playback_encoder_scope_current()) playback_encoder_discard(false);
    if (late_packet.state == LATE_PACKET_ARMED) {
        late_packet.prepare_us = encoder_job.unit_started;
        late_packet.usb_frames = usb_ingress_frames;
        late_packet.pcm_used = playback_pcm.used;
        late_packet.debt_frames = context->samples_ready;
    }
    playback_encoder_stamp();
    encoder_job.compact_primer = cur_codec == 4 && encoder_job.input == 1u && !phone_opened && !call_opened &&
        aaceld_variable_allowed && playback_pcm.priming >= (unsigned)frames;
    encoder_job.accessory_epoch=playback_accessory.epoch;
    encoder_job.duck=playback_accessory_duck();
    if (manual_restart.phase == RESTART_PRIMING)
        manual_restart.program = playback_pcm.primed_on_wire && !playback_pcm.priming &&
            playback_pcm.used >= frames && (!phone_active || phone_buffer_started);
    encoder_job.sample_rate=(uint16_t)a2dp_sample_rate();
    critical_section_exit(&playback_pcm_lock);
    runtime_watch_set(WATCH_PCM);
    uint8_t interval=playback_adjust_interval(&playback_adjust);
    uint16_t source_frames=audio_pcm_read((uint16_t)frames);
    critical_section_enter_blocking(&playback_pcm_lock);
    bool current=playback_encoder_scope_current();
#if AIRPODS_PIXEL_PACKET_PACING
    if (current && !source_frames) {
        critical_section_exit(&playback_pcm_lock);
        printf("[GAME] fixed PCM reserve limit: interval=%u automatic=%u\n",
               interval,playback_adjust.automatic_refill);
        if (interval == 9 && is_usb_streaming)
            PB_EVENT(TRACE_USB_REFILL, playback_adjust.goal_frames | (1u << 16),
                     playback_adjust.sent_frames - (btstack_run_loop_get_time_ms() - playback_adjust.started) * 48u);
        if (!playback_adjust.automatic_refill) playback_game.failed = true;
        // The accrual above may have crossed a millisecond since the eligibility check.
        playback_adjust_cancel_stream(context,btstack_run_loop_get_time_ms(),interval);
        return 0;
    }
#endif
    if (current && source_frames == REFILL_WAIT_USB) {
        critical_section_exit(&playback_pcm_lock);
        return 0;
    }
    if (current && inspect_enabled) {
        critical_section_exit(&playback_pcm_lock);
        if(cur_codec==4)playback_inspect_samples_q31(&playback_inspect,encoder_pcm.q31,
            frames*aacinf.inputChannels,time_us_32());
        else playback_inspect_samples(&playback_inspect,encoder_pcm.s16,
            frames*aacinf.inputChannels,false,false,time_us_32());
        critical_section_enter_blocking(&playback_pcm_lock);
        current=playback_encoder_scope_current();
    }
    if(!current) {
        playback_encoder_discard(false);
        critical_section_exit(&playback_pcm_lock);
        return 0;
    }
    encoder_job.samples = (uint16_t)(frames * aacinf.inputChannels);
    encoder_job.offset = context->codec_storage_count + header;
    encoder_job.capacity = (uint16_t)(context->max_media_payload_size - encoder_job.offset);
    // The timer can accrue more debt while encoding; debit this unit exactly once.
    if (interval!=10) playback_clock_accrue(context,btstack_run_loop_get_time_ms());
#if AIRPODS_PIXEL_PACKET_PACING
    // The timer already accrues at the selected cadence. One real USB AU spends 480 output ticks.
    if (encoder_job.codec == 4 && encoder_job.input == 1u) interval = 10u;
#endif
    playback_clock_debit(context,source_frames,interval);
    // Keep phase for bounded catch-up. The worker still prepares one unit at a time.
    if (playback_adjust.running) playback_adjust.next_unit_ms += playback_adjust.interval;
    if (!context->codec_storage_count) packet_oldest_us = encoder_job.unit_started;
    atomic_store_explicit(&encoder_job.state, ENCODE_PREPARED, memory_order_release);
    critical_section_exit(&playback_pcm_lock);
    return (int)frames;
}

// Lifecycle pins the handle while core 0 encodes outside the Bluetooth lock.
bool dongle_playback_encode_run(void) {
    if (atomic_load_explicit(&encoder_job.state, memory_order_acquire) != ENCODE_PREPARED) return false;
    atomic_store_explicit(&encoder_job.state, ENCODE_RUNNING, memory_order_release);
    encoder_job.error = AACENC_OK; encoder_job.bytes = encoder_job.consumed = 0;
    encoder_job.encode_us = 0;
    if (encoder_job.epoch_at_prepare == atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed)) {
        if(encoder_duck_epoch!=encoder_job.accessory_epoch) {
            playback_duck_reset(&encoder_duck);encoder_duck_epoch=encoder_job.accessory_epoch;
        }
        if(encoder_job.codec==4)playback_duck_q31(&encoder_duck,encoder_pcm.q31,
            encoder_job.samples/2u,encoder_job.sample_rate,encoder_job.duck);
        else playback_duck_s16(&encoder_duck,encoder_pcm.s16,
            encoder_job.samples/2u,encoder_job.sample_rate,encoder_job.duck);
        void *input_data = encoder_job.codec==4?(void *)encoder_pcm.q31:(void *)encoder_pcm.s16;
        void *output_data = media_tracker.codec_storage + encoder_job.offset;
        int input_id = IN_AUDIO_DATA, output_id = OUT_BITSTREAM_DATA;
        int input_element = encoder_job.codec==4?sizeof(int32_t):sizeof(int16_t), output_element = 1;
        int input_size = encoder_job.samples * input_element, output_size = encoder_job.capacity;
        AACENC_BufDesc input = {1, &input_data, &input_id, &input_size, &input_element};
        AACENC_BufDesc output = {1, &output_data, &output_id, &output_size, &output_element};
        AACENC_InArgs arguments = {0}; AACENC_OutArgs result = {0};
        arguments.numInSamples = encoder_job.samples;
        encoder_job.encode_started = time_us_32();
        runtime_watch_set(WATCH_ENCODER);
        encoder_job.error = aacEncEncode(encoder_job.handle, &input, &output, &arguments, &result);
        encoder_job.encode_us = time_us_32() - encoder_job.encode_started;
        encoder_job.bytes = result.numOutBytes;
        encoder_job.consumed = result.numInSamples;
    }
    bool encoded = encoder_job.encode_us != 0;
    atomic_store_explicit(&encoder_job.state, ENCODE_DONE, memory_order_release);
    return encoded;
}

static void playback_encoder_close(void) {
    playback_encoder_invalidate();
    encoder_job.reset_pending = false;
    encoder_job.deferred_size = 0;
    if (playback_encoder_busy()) { encoder_job.close_pending = true; return; }
    if (handleAAC) aacEncClose(&handleAAC);
}

static bool playback_encoder_defer_configuration(const uint8_t *packet, uint16_t size) {
    if (!playback_encoder_busy()) return false;
    a2dp_demo_timer_stop(&media_tracker);
    encoder_job.reset_pending = false;
    if (size > sizeof(encoder_job.deferred_event)) {
        encoder_job.deferred_size = 0;
        playback_encoder_failed(&media_tracker);
    } else {
        memcpy(encoder_job.deferred_event, packet, size);
        encoder_job.deferred_size = (uint8_t)size;
        encoder_job.deferred_epoch = atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed);
        encoder_job.deferred_session = aacp_control_session();
        memcpy(encoder_job.deferred_peer, cur_active_device, sizeof(encoder_job.deferred_peer));
    }
    return true;
}

static bool playback_encoder_scope_current(void) {
    return encoder_job.epoch_at_prepare == atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed) &&
        encoder_job.handle == handleAAC && encoder_job.codec == cur_codec &&
        encoder_job.session == aacp_control_session() && encoder_job.usb_revision == usb_playback_revision &&
        encoder_job.input == ((is_usb_streaming ? 1u : 0u) | (phone_active ? 2u : 0u) | (call_active ? 4u : 0u)) &&
        a2dp_is_connected_flag && media_tracker.streaming && aacp_audio_owned();
}

// Caller holds the PCM exclusion; every retained AU is still unsent while a job owns the packet.
static void playback_encoder_discard(bool current_job) {
    uint32_t discarded = media_tracker.codec_num_frames + (current_job ? 1u : 0u);
    uint32_t unsent_bytes = media_tracker.codec_storage_count;
    playback_work_cancel_wait(&media_tracker);
    media_tracker.codec_storage_count = media_tracker.codec_num_frames = media_tracker.codec_ready_to_send = 0;
    media_tracker.send_wait_start = 0;
    packet_oldest_us = media_last_sent_us = 0;
    media_tracker.sent_valid = media_tracker.usb_due = false;
    playback_continuity_reset(&output_continuity);
    playback_work_pending = true;
    ++encoder_job.cancelled;
    // A USB track change can invalidate a pending idle packet. Its byte
    // count is not PCM occupancy and this is not an ingress overrun.
    PB_EVENT(TRACE_ENCODER_DISCARD, discarded * (encoder_job.samples / 2u), unsent_bytes);
}

static bool playback_encoder_packet_current(bool *warm) {
    if (!media_tracker.codec_storage_count) return true;
    critical_section_enter_blocking(&playback_pcm_lock);
    if (warm) *warm = playback_pcm.primed_on_wire;
    bool current = playback_encoder_scope_current();
    if (!current) playback_encoder_discard(false);
    critical_section_exit(&playback_pcm_lock);
    return current;
}

static bool playback_aac_packet_submit(a2dp_media_sending_context_t *context, uint32_t now) {
    if (playback_encoder_busy() || context->codec_ready_to_send || !context->codec_storage_count) return false;
    if (!playback_encoder_packet_current(NULL)) return false;
    unsigned limit = playback_game.changed && playback_game_low_target(playback_game.target) ? 2u : 3u;
    if (phone_opened || call_opened) limit = 2;
    else if (is_usb_streaming) {
        limit = 1;
        // A second AU can save a send only when its input and deadline already exist.
        if (cur_codec == 4 && context->codec_num_frames == 1 &&
            context->samples_ready >= 2u * PLAYBACK_ELD_FRAME_SAMPLES &&
            time_us_32() - packet_oldest_us < 12000u && aacp_receive_buffer_last() == 150) {
            critical_section_enter_blocking(&playback_pcm_lock);
            if (!usb_recovery_drops && playback_pcm.used >= context->samples_ready &&
                playback_usb_duplex_headroom() && !playback_game.restore_failed) limit = 2;
            critical_section_exit(&playback_pcm_lock);
        }
    }
    // The receiver keeps its low target through USB pause and a pending Off
    // receipt. Keep 10 ms packets through the silence tail and relay handoff.
    if (cur_codec == 4 && PLAYBACK_GAME_STEADY_PACING &&
        (playback_game.low_sent ||
         (playback_game.changed && playback_game_low_target(playback_game.target))))
        limit = 1;
    bool full = cur_codec == 2 || (cur_codec == 4 &&
        (context->codec_num_frames >= limit ||
         context->max_media_payload_size - context->codec_storage_count <
         (int)(playback_eld_au_ceiling(aaceld_bitrate, playback_options.rate_mode != 0) + 4)));
    if (!full) return false;
    context->codec_ready_to_send = 1;
    context->send_wait_start = now;
    if (late_packet.state == LATE_PACKET_ARMED) late_packet.request_us = time_us_32();
    a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
    return true;
}

static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
void dongle_playback_encode_complete(void) {
    if (atomic_load_explicit(&encoder_job.state, memory_order_acquire) != ENCODE_DONE) return;
    ++playback_work_metrics.aac_jobs;
    playback_work_metrics.aac_job_us += time_us_32() - encoder_job.unit_started;
    bool failed = false;
    // USB reset/alternate IRQs share this exclusion; an old job cannot publish after reset.
    critical_section_enter_blocking(&playback_pcm_lock);
    bool current = playback_encoder_scope_current();
    atomic_store_explicit(&encoder_job.state, ENCODE_IDLE, memory_order_release);
    if (current) {
        failed = encoder_job.error != AACENC_OK || encoder_job.consumed != encoder_job.samples ||
            encoder_job.bytes < 0 || encoder_job.bytes > encoder_job.capacity ||
            (cur_codec == 4 && playback_options.rate_mode &&
             (unsigned)encoder_job.bytes > playback_bitrate.current / 800u);
        if (!failed && encoder_job.bytes) {
            if (cur_codec == 4) {
                size_t size = (size_t)encoder_job.bytes;
                if (encoder_job.compact_primer)
                    size = playback_eld_compact_primer(media_tracker.codec_storage + encoder_job.offset, size);
                failed = !playback_eld_append(media_tracker.codec_storage, media_tracker.max_media_payload_size,
                    &media_tracker.codec_storage_count, aaceld_frame_sequence + media_tracker.codec_num_frames, size);
            } else media_tracker.codec_storage_count += (uint16_t)encoder_job.bytes;
            if (!failed) { ++media_tracker.codec_num_frames; ++playback_metrics.encoded_units; }
        }
        playback_work_pending = true;
    } else playback_encoder_discard(true);
    critical_section_exit(&playback_pcm_lock);
    if (encoder_job.encode_us) {
        ++playback_work_metrics.aac_calls;
        playback_work_metrics.aac_us += encoder_job.encode_us;
        if (current && late_packet.state == LATE_PACKET_ARMED) {
            late_packet.encode_start_us = encoder_job.encode_started;
            late_packet.encode_end_us = encoder_job.encode_started + encoder_job.encode_us;
        }
        playback_encode_measured(encoder_job.encode_started);
        PB_MAX(TRACE_UNIT_US, time_us_32() - encoder_job.unit_started);
    }
    if (failed) playback_encoder_failed(&media_tracker);
    if (encoder_job.close_pending) {
        encoder_job.close_pending = false;
        if (handleAAC) aacEncClose(&handleAAC);
    }
    if (encoder_job.deferred_size) {
        uint8_t event[sizeof(encoder_job.deferred_event)];
        uint16_t size = encoder_job.deferred_size;
        memcpy(event, encoder_job.deferred_event, size); encoder_job.deferred_size = 0;
        if (a2dp_is_connected_flag && size >= 5 && little_endian_read_16(event, 3) == media_tracker.avdtp_cid &&
            encoder_job.deferred_epoch == atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed) &&
            encoder_job.deferred_session == aacp_control_session() &&
            !memcmp(encoder_job.deferred_peer, cur_active_device, sizeof(encoder_job.deferred_peer)))
            packet_handler(HCI_EVENT_PACKET, 0, event, size);
    } else if (encoder_job.reset_pending) {
        encoder_job.reset_pending = false;
        if (cur_codec == 4 && a2dp_is_connected_flag && encoder_job.reset_cid == media_tracker.avdtp_cid &&
            encoder_job.deferred_session == aacp_control_session() &&
            !memcmp(encoder_job.deferred_peer, cur_active_device, sizeof(encoder_job.deferred_peer)) &&
            !aaceld_encoder_init())
            playback_encoder_failed(&media_tracker);
    }
    if (current && !failed) (void)playback_aac_packet_submit(&media_tracker, btstack_run_loop_get_time_ms());
}

uint32_t dongle_playback_encode_cancelled(void) { return encoder_job.cancelled; }

#endif

static void a2dp_demo_timer_stop(a2dp_media_sending_context_t *context);
static void playback_transport_recover(a2dp_media_sending_context_t *context) {
    if (!context->streaming || suspend_recovery_pending || phone_output_recovery ||
        playback_restart_pending() || playback_restart_blocks_send()) return;
#if AIRPODS_LEGACY_PHONE_RELAY
    bool keep_phone = phone_active && bridge_phone_ready() && !aacp_mic_active() &&
        !profile_pending && !a2dp_connect_pending;
#endif
    ++playback_metrics.recoveries;
    if (context == &media_tracker && playback_restart_automatic()) return;
    a2dp_demo_timer_stop(context);
#if AIRPODS_LEGACY_PHONE_RELAY
    if (keep_phone) {
        phone_output_recovery = true;
        phone_output_recovery_cid = context->avdtp_cid;
        phone_output_recovery_since = btstack_run_loop_get_time_ms();
        memcpy(phone_output_recovery_peer, cur_active_device, 6);
    }
#endif
    // The receiver must confirm the boundary before either codec is reset.
    if (avdtp_source_suspend(context->avdtp_cid,context->local_seid)!=ERROR_CODE_SUCCESS) {
        phone_output_recovery = false;
        aacp_disconnect();
        a2dp_source_disconnect(context->avdtp_cid);
        return;
    }
    recovery_reset_encoder=cur_codec==4;
    suspend_recovery_pending=true;
    btstack_run_loop_set_timer_handler(&suspend_recovery_timer,suspend_recovery_handler);
    btstack_run_loop_set_timer(&suspend_recovery_timer,SUSPEND_RECOVERY_TIMEOUT_MS);
    btstack_run_loop_add_timer(&suspend_recovery_timer);
}

#if AIRPODS_LEGACY_PHONE_RELAY
static bool playback_phone_recovery_poll(void) {
    if (phone_output_recovery) {
        if (!phone_output_recovery_owned()) {
            const uint8_t *peer = (const uint8_t *)get_device_addr();
            if (media_tracker.avdtp_cid != phone_output_recovery_cid || !peer ||
                memcmp(peer, phone_output_recovery_peer, 6) ||
                memcmp(cur_active_device, phone_output_recovery_peer, 6)) {
                suspend_recovery_pending = recovery_reset_encoder = false;
                btstack_run_loop_remove_timer(&suspend_recovery_timer);
            }
            phone_output_recovery = false;
        }
        else if (!bridge_phone_recovering()) {
            playback_encoder_failed(&media_tracker);
            return true;
        }
        else if (bridge_phone_ready()) phone_output_recovery = false;
    }
    if ((phone_active || call_active) && playback_transport_stale) playback_transport_recover(&media_tracker);
    return false;
}
#endif

static uint16_t playback_repair_channel(bool starting) {
    if (!sc.local_stream_endpoint || sc.local_stream_endpoint->state != AVDTP_STREAM_ENDPOINT_STREAMING ||
        playback_restart_source()!=1 || !bt_hci_selected_bond(cur_active_device) ||
        playback_release_pending || !aacp_control_ready()) return 0;
    if (starting) {
        uint32_t program=atomic_load_explicit(&usb_program_stamp,memory_order_acquire);
        if (!program || btstack_run_loop_get_time_ms()-(program-1u)>=150u ||
            !playback_restart_endpoint_idle()) return 0;
    }
    return sc.local_stream_endpoint->l2cap_media_cid;
}

static void playback_repair_queue_snapshot(bool returned);

// One bounded attempt on the current normal USB stream. All PCM decisions
// run on the Bluetooth worker with the PCM lock held. No control IO here.
enum { REPAIR_IDLE, REPAIR_DRAIN, REPAIR_MEASURE, REPAIR_COOLDOWN };
enum { REPAIR_TRIM, REPAIR_REMEASURE, REPAIR_COMPLETE, REPAIR_FALLBACK, REPAIR_CANCEL };
typedef struct {
    uint32_t since, session, ownership, mic, usb, epoch, rtp, zero_frames, tx;
    uint32_t report_revision;
    uint16_t channel, refresh_after_ms;
    uint8_t phase;
    bool grant_refused;
} playback_stream_repair_t;
static playback_stream_repair_t stream_repair;

// A trim does not renew the original sender or packet deadline. The USB IRQ
// and worker can keep up to 80 ms due (20 ms retained + 60 ms of new input)
// until this exact packet gets its grant. Never buy time with another trim.
static bool playback_repair_first_packet(void) {
    return stream_repair.phase==REPAIR_DRAIN && stream_repair.rtp==media_tracker.rtp_timestamp &&
        stream_repair.epoch==encoder_job.epoch_at_prepare && stream_repair.usb==usb_playback_revision;
}

static bool playback_repair_expired(void) {
    uint32_t us=time_us_32();
    return us-media_last_sent_us>=150000u || us-packet_oldest_us>=150000u;
}

static bool playback_repair_headroom(void) {
    // USB can interrupt the stack send before it publishes acceptance. Keep
    // the same allowance through SUBMITTING. Normal scope excludes a refusal.
    return playback_repair_first_packet() && !stream_repair.grant_refused && media_tracker.codec_ready_to_send &&
        media_tracker.codec_num_frames==1 && media_tracker.codec_storage_count && !usb_recovery_drops &&
        !playback_repair_expired() && playback_usb_normal_scope() && playback_usb_grant_has_receiver_margin();
}

static bool playback_repair_grant(void) {
    if (!playback_repair_first_packet()) {
        // A late USB encode can finish after the grant window and its one
        // ingress tick. An inline callback must not publish that AU ahead of
        // an unavoidable overrun recovery. Keep ordinary grants lock-free here.
        if (media_tracker.samples_ready<=PLAYBACK_USB_DEBT_LIMIT || stream_repair.phase ||
            !media_tracker.sent_valid || media_tracker.codec_num_frames!=1 ||
            cur_codec!=4 || encoder_job.input!=1u) return true;
        uint32_t started=encoder_job.unit_started-media_last_sent_us;
        uint32_t finished=encoder_job.encode_started+encoder_job.encode_us-media_last_sent_us;
        if (started<60000u || started>=80000u || finished<PLAYBACK_USB_GRANT_US+1000u ||
            !aacp_control_ready() || !playback_eld_steady_route()) return true;
        critical_section_enter_blocking(&playback_pcm_lock);
        bool overrun=usb_recovery_drops>media_tracker.usb_trim_credit &&
            encoder_job.ownership==aacp_audio_ownership_epoch() && playback_encoder_scope_current() &&
            playback_usb_normal_scope() && !playback_game.low_sent && playback_usb_grant_has_receiver_margin();
        critical_section_exit(&playback_pcm_lock);
        if (overrun) playback_work_pending=true;
        return !overrun;
    }
    if (!stream_repair.grant_refused && media_tracker.codec_ready_to_send==1)
        playback_repair_queue_snapshot(true);
    // L2CAP can call back before the next worker poll, including exactly at
    // the deadline. Don't let that send reset media_last_sent_us first.
    if (!playback_repair_expired()) return true;
    playback_transport_stale=true;
    playback_work_pending=true;
    return false;
}

static bool playback_repair_begin(uint32_t now, uint32_t us) {
    a2dp_media_sending_context_t *c=&media_tracker;
    const uint32_t keep=PLAYBACK_USB_RESERVE+2u*PLAYBACK_ELD_FRAME_SAMPLES;
    if (!PLAYBACK_GAME_STEADY_PACING || stream_repair.phase || playback_restart_pending() ||
        c->codec_ready_to_send!=1 || !c->codec_storage_count || c->codec_num_frames!=1 ||
        c->samples_ready<=PLAYBACK_USB_DEBT_LIMIT || usb_recovery_drops>c->usb_trim_credit ||
        now-c->send_wait_start<=20u || us-media_last_sent_us>=150000u || us-packet_oldest_us>=150000u ||
        playback_pcm.used<=keep || !playback_usb_catchup_covered(playback_pcm.used,c->samples_ready) ||
        playback_pcm.dropped_pending || playback_pcm.priming ||
        !playback_usb_normal_scope() || !playback_usb_grant_has_receiver_margin() ||
        !playback_eld_steady_route() || !playback_encoder_scope_current() ||
        playback_game.low_sent || playback_game.failed || playback_game.repairing_receiver ||
        playback_game.handoff || playback_adjust.failed) return false;
#if AIRPODS_PIXEL_PACKET_PACING
    if (us-playback_pcm.usb_last_ingress_us>4000u) return false;
#endif
    uint16_t channel=playback_repair_channel(true);
    if (!channel) return false;
    stream_repair=(playback_stream_repair_t){
        .phase=REPAIR_DRAIN, .since=now, .session=aacp_control_session(),
        .ownership=aacp_audio_ownership_epoch(), .mic=usb_mic_request_generation(),
        .usb=usb_playback_revision, .epoch=encoder_job.epoch_at_prepare, .channel=channel,
        .rtp=c->rtp_timestamp, .zero_frames=playback_metrics.pcm_underflows,
    };
    // Preserve the unsent AU, its grant and the encoder/filter history. An
    // ingress trim has already been charged. Only debit the extra PCM here.
    uint32_t trimmed=playback_pcm_rebase(&playback_pcm,keep,usb_recovery_drops);
    playback_metrics.pcm_drops+=trimmed;
    PB_ADD(TRACE_ACTIVE_DROP,trimmed);
    PB_ADD(TRACE_DEBT_DROP,c->samples_ready-(keep-PLAYBACK_USB_RESERVE));
    PB_EVENT(TRACE_USB_STREAM_REPAIR,REPAIR_TRIM,trimmed+usb_recovery_drops);
    c->samples_ready=keep-PLAYBACK_USB_RESERVE;
    c->time_audio_data_sent=now;
    c->acc_num_missed_samples=0;
    c->sample_debt=0;
    c->usb_trim_credit-=(uint16_t)usb_recovery_drops;
    usb_recovery_drops=0;
    ++bitrate_pressure;
    return true;
}

static void playback_repair_end(unsigned reason, uint32_t now) {
    PB_EVENT(TRACE_USB_STREAM_REPAIR,reason,now-stream_repair.since);
    stream_repair.phase=REPAIR_COOLDOWN;
    stream_repair.since=now;
    // The delay that sized a successful refill describes the receiver BEFORE
    // it filled. Do not treat the requested target as a measured margin.
    if (reason==REPAIR_COMPLETE && reported_delay && reported_delay<900u) {
        stream_repair.report_revision=delay_revision;
        stream_repair.tx=aacp_receive_buffer_serial();
        stream_repair.refresh_after_ms=500u;
    }
}

// Sample once, outside the PCM lock, with no second pacing adjustment. A
// missing or still-low reply leaves the ordinary conservative limits intact.
bool dongle_playback_refresh_current(void) {
    const playback_stream_repair_t *r=&stream_repair;
    if (r->phase!=REPAIR_COOLDOWN || btstack_run_loop_get_time_ms()-r->since>=2000u ||
        r->report_revision!=delay_revision || r->tx!=aacp_receive_buffer_serial() ||
        r->session!=aacp_control_session() || r->ownership!=aacp_audio_ownership_epoch() ||
        r->mic!=usb_mic_request_generation() || usb_mic_requested() ||
        playback_restart_pending() || r->channel!=playback_repair_channel(true)) return false;
    critical_section_enter_blocking(&playback_pcm_lock);
    bool ok=r->epoch==atomic_load_explicit(&encoder_job.epoch,memory_order_relaxed) &&
        r->usb==usb_playback_revision && playback_usb_normal_scope() && !playback_game.low_sent &&
        !playback_game.failed && !playback_adjust.failed && !usb_recovery_drops &&
        media_tracker.samples_ready<=2u*PLAYBACK_ELD_FRAME_SAMPLES &&
        time_us_32()-media_last_sent_us<20000u;
    critical_section_exit(&playback_pcm_lock);
    return ok;
}

static void playback_repair_refresh_poll(uint32_t now) {
    uint32_t elapsed=now-stream_repair.since;
    if (!stream_repair.refresh_after_ms || elapsed<stream_repair.refresh_after_ms) return;
    // A busy control queue can defer the one sample within its original
    // two-second window. Retire it before enqueue, which may send inline.
    stream_repair.refresh_after_ms=0;
    if (dongle_playback_refresh_current() && aacp_refresh_normal_buffer()==DONGLE_BUSY)
        stream_repair.refresh_after_ms=(uint16_t)(elapsed+50u);
}

static void playback_repair_poll(uint32_t now, uint32_t epoch) {
    playback_stream_repair_t *r=&stream_repair;
    if (r->phase==REPAIR_COOLDOWN) {
        if (now-r->since>=5000u || epoch!=r->epoch) r->phase=REPAIR_IDLE;
        return;
    }
    if (epoch!=r->epoch || r->usb!=usb_playback_revision || r->session!=aacp_control_session() ||
        r->ownership!=aacp_audio_ownership_epoch() || r->mic!=usb_mic_request_generation() ||
        playback_game.requested || playback_restart_pending() || playback_idle_phase!=PLAYBACK_RUNNING ||
        r->channel!=playback_repair_channel(false)) {
        playback_repair_end(REPAIR_CANCEL,now);
        return;
    }
    uint32_t elapsed=now-r->since;
    if (playback_transport_stale || usb_recovery_drops || r->zero_frames!=playback_metrics.pcm_underflows ||
        playback_game.failed || playback_game.restore_failed || playback_adjust.failed ||
        time_us_32()-media_last_sent_us>=150000u || elapsed>=8000u) {
        playback_transport_stale=true;
        return;
    }
    if (r->phase==REPAIR_DRAIN) {
        // A retry changes the packet state back to waiting. Keep the refusal.
        if (media_tracker.codec_ready_to_send==2) r->grant_refused=true;
        if (elapsed>=900u) {
            playback_transport_stale=true;
            return;
        }
        // A single returned slot can follow a discard. Require sustained
        // accepted sends and a short queue before starting the strict refill.
        if (media_tracker.rtp_timestamp-r->rtp < 5u*PLAYBACK_ELD_FRAME_SAMPLES ||
            media_tracker.samples_ready>2u*PLAYBACK_ELD_FRAME_SAMPLES ||
            playback_pcm.used>PLAYBACK_USB_RESERVE+3u*PLAYBACK_ELD_FRAME_SAMPLES ||
            time_us_32()-media_last_sent_us>=10000u || playback_adjust_busy(&playback_adjust) ||
            playback_game.waiting_tx || playback_game.waiting_report || playback_game.changed) return;
        // Off on an already normal stream is a no-op. Mark its prior receipt
        // invalid and use the same scoped 150 ms repair as a returning stream.
        r->tx=aacp_receive_buffer_serial();
        playback_game_remeasure_normal(&playback_game);
        r->phase=REPAIR_MEASURE;
        PB_EVENT(TRACE_USB_STREAM_REPAIR,REPAIR_REMEASURE,elapsed);
    } else if (playback_game.receipt_obsolete || playback_game.report_retired) {
        playback_transport_stale=true;
    } else if (!playback_game.changed && !playback_game.repairing_receiver &&
               !playback_game.waiting_tx && !playback_game.waiting_report &&
               playback_game.target==150 && playback_game.phase==GAME_OFF &&
               !playback_adjust_busy(&playback_adjust) && r->tx!=aacp_receive_buffer_serial() &&
               aacp_receive_buffer_last()==150) {
        playback_repair_end(REPAIR_COMPLETE,now);
    }
}

static void playback_audio_work(uint32_t now) {
    if (playback_encoder_busy() || playback_restart_blocks_send()) return;
    static bool phone_overrun;
    a2dp_media_sending_context_t *context=&media_tracker;
    if(!context->streaming) {phone_overrun=false;return;}
    bool external = phone_active || call_active;
    if(!external || context->samples_ready<acc_num_simples)phone_overrun=false;
    bool recover=false;
    bool grant_stalled=false;
    // Validate the transport before taking the PCM lock, then fence a USB
    // edge during that check with the encoder epoch below.
    bool restart_primer=manual_restart.phase==RESTART_PRIMING && manual_restart.source==1 &&
        context->samples_ready>PLAYBACK_USB_DEBT_LIMIT && playback_restart_current();
    critical_section_enter_blocking(&playback_pcm_lock);
    uint32_t epoch = atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed);
    if (stream_repair.phase) playback_repair_poll(now,epoch);
    bool small_usb_trim=usb_recovery_drops && usb_recovery_drops<=context->usb_trim_credit &&
        is_usb_streaming && !external && cur_codec==4 && playback_pcm.primed_on_wire &&
        !playback_transport_stale && context->codec_ready_to_send!=2 && context->sent_valid &&
        time_us_32()-media_last_sent_us<40000u;
    if (small_usb_trim && playback_adjust.automatic_refill && playback_adjust.target==150)
        playback_adjust_cancel_stream(context,now,playback_adjust_interval(&playback_adjust));
    uint32_t limit=4u*acc_num_simples;
    if(limit<PLAYBACK_USB_DEBT_LIMIT)limit=PLAYBACK_USB_DEBT_LIMIT;
    limit=limit*10u/playback_adjust_interval(&playback_adjust);
    bool normal_burst=context->samples_ready>limit && (playback_usb_normal_headroom() ||
        (!usb_recovery_drops && playback_usb_finish_pending_grant(false) &&
         playback_usb_catchup_covered(playback_pcm.used, context->samples_ready)));
    // Let a progressing sender encode the actual PCM its USB high-water mark retained.
    if (context->samples_ready>limit && is_usb_streaming && !external && cur_codec==4 &&
        playback_pcm.primed_on_wire && !playback_adjust_busy(&playback_adjust) &&
        playback_pcm.used>=context->samples_ready && context->sent_valid &&
        (time_us_32()-media_last_sent_us<60000u || normal_burst)) {
        limit+=PLAYBACK_ELD_FRAME_SAMPLES;
        if (context->samples_ready > limit && (normal_burst || playback_usb_duplex_retained(false)))
            limit += PLAYBACK_ELD_FRAME_SAMPLES;
    }
    if(external && playback_pcm.dropped_pending) {
        // Credit physical losses only against overdue work that would otherwise
        // be trimmed again below. Cancelling healthy or future deadlines keeps
        // an overflowing FIFO full by preventing the reads that would drain it.
        uint32_t excess=!playback_pcm.priming && playback_pcm.primed_on_wire && phone_buffer_started &&
            context->samples_ready>limit?context->samples_ready-limit:0;
        uint32_t skipped=playback_pcm.dropped_pending<excess?playback_pcm.dropped_pending:excess;
        context->samples_ready-=skipped;
        playback_pcm.dropped_pending=0;
        PB_ADD(TRACE_DEBT_DROP,skipped);
        if(skipped) {
            if(!phone_overrun) {PB_ADD(TRACE_RECOVERIES,1);phone_overrun=true;}
            PB_EVENT(TRACE_RECOVERY,skipped,context->samples_ready);
        }
    }
    static uint32_t normal_epoch, normal_since, normal_session, normal_owner, normal_buffer, last_grant;
    static bool normal_draining;
    static unsigned drain_grants;
    if (normal_epoch != epoch || context->samples_ready <= PLAYBACK_USB_DEBT_LIMIT)
        normal_draining = false;
    if (normal_burst && context->samples_ready > limit && (!usb_recovery_drops || small_usb_trim)) {
        uint32_t catchup = playback_usb_normal_catchup_limit(context->samples_ready,false);
        if (catchup && !normal_draining && context->samples_ready <= limit + PLAYBACK_ELD_FRAME_SAMPLES) {
            normal_draining = true;
            normal_epoch = epoch;
            normal_since = now;
            normal_session = aacp_control_session();
            normal_owner = aacp_audio_ownership_epoch();
            normal_buffer = playback_game.sent_since;
            drain_grants = 0;
        }
        uint32_t elapsed = now - normal_since;
        if (catchup && normal_draining && elapsed < 40u) limit = catchup;
        else if (catchup && normal_draining && elapsed < 80u && !usb_recovery_drops &&
                 aacp_control_ready() && normal_session == game_session && normal_session == aacp_control_session() &&
                 normal_owner == aacp_audio_ownership_epoch() && normal_buffer == playback_game.sent_since &&
                 !playback_restart_pending() && playback_encoder_scope_current() && playback_eld_steady_route() &&
                 !playback_game.report_retired && !playback_game.receipt_obsolete &&
                 playback_game_plausible_delay(&playback_game,reported_delay)) {
            // Only a fresh acceptance can earn an encode. Its can-send callback
            // may run after this poll releases the Bluetooth lock. Keep that
            // packet within the same 10 ms deadline, without earning another.
            uint32_t age = time_us_32() - media_last_sent_us;
            bool accepted = !context->codec_ready_to_send && !context->codec_storage_count &&
                age < 2000u && (!drain_grants ||
                (media_last_sent_us != last_grant && media_last_sent_us - last_grant < 10000u));
            bool pending = drain_grants && media_last_sent_us == last_grant && age < 10000u &&
                context->codec_ready_to_send == 1 && context->codec_storage_count && context->codec_num_frames == 1;
            uint32_t tick_age = now - context->time_audio_data_sent;
            uint32_t due = context->samples_ready + tick_age * 48u;
            // The queued packet has spent its PCM but is still owed to the receiver.
            uint32_t margin = (pending ? 2u : 1u) * PLAYBACK_ELD_FRAME_SAMPLES;
            // After 60 ms, finish only a shrinking backlog within half an AU
            // of the ordinary limit. Include grants earned since 40 ms in
            // the four-grant budget. Rechecking a pending packet costs none.
            bool finishing = drain_grants && (pending || drain_grants < 4u) &&
                due <= limit + PLAYBACK_ELD_FRAME_SAMPLES / 2u;
            if ((elapsed < 60u || finishing) && (accepted || pending) && tick_age <= 20u &&
                playback_usb_catchup_covered(playback_pcm.used,due) &&
                reported_delay * 48u >= (due + margin) * 10u) {
                if (accepted) {
                    if (elapsed >= 60u) PB_EVENT(TRACE_USB_DRAIN_FINISH,elapsed,media_last_sent_us-last_grant);
                    ++drain_grants;
                }
                last_grant = media_last_sent_us;
                limit = catchup;
            }
        }
    }
    // The FIFO already discarded the excess. Keep the RTP timeline if the sender
    // is advancing and the retained PCM can repay all the outstanding deadlines.
    if (small_usb_trim && !playback_adjust_busy(&playback_adjust) && context->samples_ready<=playback_pcm.used) {
        uint32_t excess=context->samples_ready>limit ? context->samples_ready-limit : 0;
        // Retire only excess deadlines whose PCM was already discarded at USB ingress.
        if (excess<=usb_recovery_drops) {
            context->samples_ready-=excess;
            if (excess) PB_ADD(TRACE_DEBT_DROP,excess);
            context->usb_trim_credit-=(uint16_t)usb_recovery_drops;
            usb_recovery_drops=0;
        }
    }
    if ((usb_recovery_drops || context->samples_ready > limit) &&
        context->samples_ready >= PLAYBACK_ELD_FRAME_SAMPLES &&
        context->samples_ready <= limit + PLAYBACK_ELD_FRAME_SAMPLES &&
        playback_pcm.used >= PLAYBACK_ELD_FRAME_SAMPLES + 1u &&
        context->samples_ready <= playback_pcm.used &&
        !playback_game.restore_failed && playback_usb_duplex_headroom() &&
        aacp_receive_buffer_last() == 150 && context->usb_duplex_catchup &&
        context->usb_duplex_catchup == epoch &&
        context->codec_ready_to_send == 0 &&
        // A first AU held for duplex batching can still take the next overdue
        // AU immediately. Require a fresh send and the same 12 ms hold window.
        (!context->codec_storage_count ||
         (!usb_recovery_drops && context->codec_num_frames == 1 && !playback_game.low_sent &&
          context->samples_ready >= 2u * PLAYBACK_ELD_FRAME_SAMPLES && playback_encoder_scope_current() &&
          time_us_32() - media_last_sent_us < 12000u && time_us_32() - packet_oldest_us < 12000u)) &&
        usb_recovery_drops <= PLAYBACK_ELD_FRAME_SAMPLES) {
        // This worker can prepare a retained AU immediately. Keep its original
        // deadline, except for excess time already lost at the USB input.
        uint32_t excess = context->samples_ready > limit ? context->samples_ready - limit : 0;
        uint32_t retired = usb_recovery_drops < excess ? usb_recovery_drops : excess;
        PB_EVENT(TRACE_USB_DUPLEX_CATCHUP, usb_recovery_drops, context->samples_ready);
        context->samples_ready -= retired;
        PB_ADD(TRACE_DEBT_DROP, retired);
        context->usb_trim_credit = usb_recovery_drops < context->usb_trim_credit ?
            (uint16_t)(context->usb_trim_credit - usb_recovery_drops) : 0;
        usb_recovery_drops = 0;
        context->usb_duplex_catchup = 0;
        context->usb_duplex_drain_epoch = epoch;
        context->usb_duplex_drain_start = now;
        context->usb_duplex_drain_send = media_last_sent_us;
        context->usb_duplex_drain_debt = context->samples_ready;
        if (context->samples_ready > limit) limit = context->samples_ready;
    } else if (context->samples_ready > limit && !usb_recovery_drops &&
               context->usb_duplex_drain_epoch &&
               context->usb_duplex_drain_epoch == epoch &&
               now - context->usb_duplex_drain_start < 40u &&
               playback_pcm.used >= context->samples_ready &&
               playback_usb_duplex_headroom() && !playback_game.restore_failed &&
               aacp_receive_buffer_last() == 150 &&
               context->samples_ready < context->usb_duplex_drain_debt) {
        // Check the next AU against an accepted send, including async can-send.
        if (media_last_sent_us != context->usb_duplex_drain_send) {
            context->usb_duplex_drain_send = media_last_sent_us;
            context->usb_duplex_drain_debt = context->samples_ready;
            limit = context->samples_ready;
        } else if (context->codec_storage_count) {
            limit = context->samples_ready;
        }
    }
    if (restart_primer && manual_restart.encoder_epoch==epoch && !playback_pcm.primed_on_wire &&
        is_usb_streaming && !external && !usb_recovery_drops && context->samples_ready>limit &&
        context->codec_ready_to_send!=2 && playback_encoder_scope_current() && playback_eld_steady_route() &&
        !playback_game.requested && !playback_game.changed && !playback_game.low_sent &&
        playback_game.target==150 && aacp_receive_buffer_last()==150) {
        // A second restart cannot start during priming. Bound the outstanding
        // silence to 60 ms without throwing away every owed primer deadline.
        PB_ADD(TRACE_DEBT_DROP,context->samples_ready-limit);
        context->samples_ready=limit;
    }
    if (context->samples_ready>limit && playback_repair_headroom() &&
        playback_usb_catchup_covered(playback_pcm.used,context->samples_ready)) {
        limit=PLAYBACK_USB_DEBT_LIMIT+2u*PLAYBACK_ELD_FRAME_SAMPLES;
    }
    if(is_usb_streaming && !external &&
       (usb_recovery_drops || context->samples_ready>limit || playback_transport_stale)) {
        uint32_t decision_us=time_us_32();
        bool queued=context->codec_storage_count!=0;
        if (playback_repair_begin(now,decision_us)) {
            normal_draining=false;
            critical_section_exit(&playback_pcm_lock);
            playback_repair_queue_snapshot(false);
            return;
        }
        bool interrupted_refill=stream_repair.phase==REPAIR_MEASURE && !playback_game.changed &&
            !playback_game.waiting_tx && !playback_game.waiting_report;
        if (stream_repair.phase==REPAIR_DRAIN || stream_repair.phase==REPAIR_MEASURE)
            playback_repair_end(REPAIR_FALLBACK,now);
        if (normal_burst && normal_draining && context->samples_ready>limit && !usb_recovery_drops)
            PB_EVENT(TRACE_USB_DRAIN_STOP,now-normal_since,
                drain_grants ? media_last_sent_us-last_grant : UINT32_MAX);
        // A debt restart can beat both the send callback and the 200 ms timeout.
        // An existing restart won't cancel this packet again. It can still
        // receive its original grant, which already accounts for the wait.
        if (cur_codec==4 && queued && context->codec_ready_to_send==1 && !playback_restart_pending()) {
            uint32_t wait_ms=btstack_run_loop_get_time_ms()-context->send_wait_start;
            uint32_t budget_ms=playback_game_transport_budget_ms(&playback_game);
            PB_EVENT(TRACE_USB_CANCELLED_GRANT,wait_ms,budget_ms);
            if (wait_ms>20u && !usb_recovery_drops && context->samples_ready>limit &&
                playback_pcm.primed_on_wire && playback_encoder_scope_current() && playback_eld_steady_route()) {
                ++bitrate_pressure;
                grant_stalled=wait_ms>budget_ms;
            }
        }
        playback_trace_usb_recovery(&playback_trace,(playback_usb_decision_t){
            .us=decision_us,
            .pcm=playback_trace_frames(playback_pcm.used), .debt=playback_trace_frames(context->samples_ready),
            .lost=playback_trace_frames(usb_recovery_drops), .credit=context->usb_trim_credit,
            .submit_age_ms=context->sent_valid ? playback_trace_age_ms(decision_us,media_last_sent_us) : UINT8_MAX,
            .packet_age_ms=queued ? playback_trace_age_ms(decision_us,packet_oldest_us) : UINT8_MAX,
            .packet_state=queued ? (uint8_t)(1u+context->codec_ready_to_send) : 0,
            .game=(uint8_t)(playback_game.phase | (playback_game.requested ? 0x40u : 0) |
                            (playback_adjust_busy(&playback_adjust) ? 0x80u : 0)),
        },context->samples_ready>limit,playback_transport_stale);
        uint32_t trimmed=playback_pcm_limit(&playback_pcm,PLAYBACK_USB_MIN_FRAMES);
        playback_pcm.usb_trim_frames=0;
        uint32_t skipped=usb_recovery_drops+trimmed;
        playback_metrics.pcm_drops+=trimmed;
        PB_ADD(TRACE_ACTIVE_DROP,trimmed);
        PB_ADD(TRACE_DEBT_DROP,context->samples_ready);
        PB_ADD(TRACE_RECOVERIES,1);
        PB_EVENT(TRACE_RECOVERY,skipped,context->samples_ready);
        context->samples_ready=0;
        context->acc_num_missed_samples=0;
        context->sample_debt=0;
        context->time_audio_data_sent=now;
        usb_recovery_drops=0;
        playback_transport_stale=false;
        playback_pcm.fraction=0;
#if AIRPODS_PIXEL_PACKET_PACING
        playback_pcm.usb_pacing_reserve = 0;
#endif
        playback_usb_clock_reset(&usb_clock);
        if (playback_adjust_busy(&playback_adjust)) {
            if (playback_adjust.automatic_refill && aacp_audio_owned() && playback_game.requested &&
                playback_game.low_latency_confirmed && playback_game_low_target(playback_game.target)) {
                // The restart interrupts our local refill. Invalidate the previous
                // receipt and let the scoped post-Start USB check measure once again.
                playback_game.low_latency_confirmed=false;
                playback_game.handoff=GAME_HANDOFF_VERIFY_RESTART;
                playback_game.phase=GAME_PENDING;
            } else playback_game.failed=true;
        }
        playback_adjust_cancel(&playback_adjust);
        // A positive receipt on the old stream does not cover a failed
        // refill. Start must remeasure even if Windows kept USB open.
        if (interrupted_refill) playback_game_remeasure_normal(&playback_game);
        recover=true;
    } else if(external && (!phone_active || call_active) && context->samples_ready>limit) {
        uint32_t excess=context->samples_ready-limit;
        uint32_t keep=playback_pcm.used>excess?playback_pcm.used-excess:0;
        uint32_t skipped=playback_pcm_limit(&playback_pcm,keep);
        // Never forget phone source time while retaining the corresponding PCM.
        // If decoding is late, keep the remaining debt until its PCM arrives.
        context->samples_ready-=skipped;
        playback_metrics.pcm_drops+=skipped;
        PB_ADD(TRACE_ACTIVE_DROP,skipped);
        PB_ADD(TRACE_DEBT_DROP,skipped);
        if(skipped) {
            if(!phone_overrun) {PB_ADD(TRACE_RECOVERIES,1);phone_overrun=true;}
            PB_EVENT(TRACE_RECOVERY,skipped,context->samples_ready);
        }
    } else if(!external && context->samples_ready>limit)context->samples_ready=limit;
    // Retained phone PCM can repay a short radio stall; only actual FIFO loss retires its deadlines.
    critical_section_exit(&playback_pcm_lock);
    if(recover) {
        // The eligibility check takes the PCM lock, so run it after unlocking.
        if (grant_stalled && playback_encoder_scope_current()) playback_bitrate_transport_stalled();
        playback_transport_recover(context);
        return;
    }
    if(playback_work_pending || context->codec_ready_to_send==2 ||
       (!context->codec_ready_to_send && context->samples_ready>=acc_num_simples)) {
        playback_work_pending=false;
        playback_prepare_packet(context,now);
    }
}

static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context);

bool dongle_playback_take_usb_send_wake(void) {
    return atomic_load_explicit(&usb_send_wake, memory_order_acquire) &&
        atomic_exchange_explicit(&usb_send_wake, false, memory_order_acquire);
}

bool dongle_playback_usb_grant_due(uint32_t lock_started_us) {
    // Only the pass that crossed the deadline may service a queued grant.
    // Never wait for a future event or give a refused packet another try.
    if (media_tracker.samples_ready <= PLAYBACK_USB_DEBT_LIMIT ||
        media_tracker.codec_ready_to_send != 1 || media_tracker.codec_num_frames != 1 ||
        !media_tracker.codec_storage_count || lock_started_us - media_last_sent_us >= PLAYBACK_USB_GRANT_US)
        return false;
    uint32_t now = time_us_32();
    if (now - media_last_sent_us < PLAYBACK_USB_GRANT_US ||
        now - packet_oldest_us >= PLAYBACK_USB_GRANT_US || playback_restart_pending() ||
        !aacp_control_ready() || !playback_eld_steady_route()) return false;
    critical_section_enter_blocking(&playback_pcm_lock);
    bool due = !usb_recovery_drops && !playback_game.low_sent && playback_encoder_scope_current() &&
        playback_usb_normal_scope() && playback_usb_grant_has_receiver_margin() &&
        playback_usb_catchup_covered(playback_pcm.used, media_tracker.samples_ready);
    critical_section_exit(&playback_pcm_lock);
    if (due) PB_EVENT(TRACE_USB_GRANT_POLL,now-media_last_sent_us,now-packet_oldest_us);
    return due;
}

bool dongle_playback_usb_duplex_due(void) {
    return cur_codec == 4 && is_usb_streaming && media_tracker.streaming &&
        !phone_opened && !phone_active && !call_opened && !call_active &&
        (media_tracker.samples_ready >= PLAYBACK_ELD_FRAME_SAMPLES ||
         media_tracker.codec_ready_to_send) && aacp_mic_usb_receiving();
}

bool dongle_playback_prepare_duplex_pair(void) {
    // Completion may have deliberately held one AU to append another. Only
    // advance that packet. The worker rechecks loss, budget, MTU and scope.
    if (media_tracker.codec_num_frames != 1 || !media_tracker.codec_storage_count ||
        media_tracker.codec_ready_to_send || playback_encoder_busy() ||
        media_tracker.samples_ready < 2u * PLAYBACK_ELD_FRAME_SAMPLES ||
        time_us_32() - packet_oldest_us >= 12000u ||
        playback_game.low_sent || playback_game.restore_failed || aacp_receive_buffer_last() != 150)
        return false;
    critical_section_enter_blocking(&playback_pcm_lock);
    bool current = playback_usb_duplex_headroom() && playback_encoder_scope_current();
    critical_section_exit(&playback_pcm_lock);
    if (!current) return false;
    playback_audio_work(btstack_run_loop_get_time_ms());
    return atomic_load_explicit(&encoder_job.state, memory_order_acquire) == ENCODE_PREPARED;
}

void dongle_playback_encode_due(void) {
    if (!media_tracker.usb_due ||
        media_tracker.samples_ready < PLAYBACK_ELD_FRAME_SAMPLES || media_tracker.codec_ready_to_send ||
        media_tracker.codec_storage_count || cur_codec != 4 || !is_usb_streaming || !usb_mic_requested() ||
        phone_opened || phone_active || call_opened || call_active || !aacp_audio_owned() ||
        playback_idle_phase != PLAYBACK_RUNNING || playback_adjust_busy(&playback_adjust)) return;
    critical_section_enter_blocking(&playback_pcm_lock);
    // At nominal rate the drift filter can need one extra source frame.
    bool buffered = playback_pcm.primed_on_wire && !playback_pcm.priming &&
        playback_pcm.used >= PLAYBACK_ELD_FRAME_SAMPLES + 1u;
    critical_section_exit(&playback_pcm_lock);
    if (buffered) playback_audio_work(btstack_run_loop_get_time_ms());
}

static void playback_clock_store(a2dp_media_sending_context_t *context,int64_t balance) {
    context->sample_debt=balance<0?(uint64_t)-balance:0;
    uint64_t credit=balance>0?(uint64_t)balance:0;
    context->samples_ready=(uint32_t)(credit/99000u);
    context->acc_num_missed_samples=(uint32_t)(credit%99000u);
}
static void playback_clock_accrue(a2dp_media_sending_context_t *context,uint32_t now) {
    uint32_t added=playback_adjust_samples(playback_adjust_interval(&playback_adjust),
        now-context->time_audio_data_sent,a2dp_sample_rate(),&context->acc_num_missed_samples);
    int64_t balance=(int64_t)(((uint64_t)context->samples_ready+added)*99000u+
        context->acc_num_missed_samples)-(int64_t)context->sample_debt;
    playback_clock_store(context,balance);
    context->time_audio_data_sent=now;
}
// Debit actual source time; retain a fractional/negative balance until the next USB tick.
static void playback_clock_debit(a2dp_media_sending_context_t *context,uint32_t consumed,uint8_t interval) {
    int64_t balance=(int64_t)((uint64_t)context->samples_ready*99000u+
        context->acc_num_missed_samples)-(int64_t)context->sample_debt;
    playback_clock_store(context,balance-(int64_t)((uint64_t)consumed*10u*(99000u/interval)));
}
static void playback_clock_switch(a2dp_media_sending_context_t *context,uint32_t now,
                                   uint8_t old_interval,uint8_t next_interval) {
    uint32_t added=playback_adjust_samples(old_interval,now-context->time_audio_data_sent,
        a2dp_sample_rate(),&context->acc_num_missed_samples);
    int64_t balance=(int64_t)(((uint64_t)context->samples_ready+added)*99000u+
        context->acc_num_missed_samples)-(int64_t)context->sample_debt;
    playback_clock_store(context,balance*old_interval/next_interval);
    context->time_audio_data_sent=now;
}


// Cancellation must leave both source-time debt and the timer in the normal domain.
static void playback_adjust_cancel_stream(a2dp_media_sending_context_t *context,
                                           uint32_t now, uint8_t old_interval) {
    if (playback_adjust_busy(&playback_adjust) || old_interval!=10)
        playback_continuity_reset(&output_continuity);
    if (context->streaming && old_interval!=10) {
        playback_clock_switch(context,now,old_interval,10);
        uint32_t next = audio_timer_interval;
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL && AIRPODS_PIXEL_PACKET_PACING && AIRPODS_USB_EXPLICIT_FEEDBACK
        // A completed USB refill already earned part of the next 10 ms AU
        // while encoding. Waiting a full tick here can erase the entire gain.
        if (old_interval == 9 && !playback_adjust.running && !playback_adjust.failed &&
            !playback_adjust.deferred && playback_adjust.target == 60 && playback_game.target == 60 &&
            playback_game.requested && playback_game.low_latency_confirmed && cur_codec == 4 &&
            is_usb_streaming && playback_adjust.usb_revision == usb_playback_revision) {
            uint32_t earned_ms = context->samples_ready / 48u;
            if (earned_ms < next) next -= earned_ms;
        }
#endif
        btstack_run_loop_remove_timer(&context->audio_timer);
        btstack_run_loop_set_timer(&context->audio_timer,next-1u);
        btstack_run_loop_add_timer(&context->audio_timer);
    }
    playback_adjust_cancel(&playback_adjust);
}

static void avdtp_audio_timeout_handler(btstack_timer_source_t * timer){
    a2dp_media_sending_context_t * context = (a2dp_media_sending_context_t *) btstack_run_loop_get_timer_context(timer);
    if (!context->streaming || !a2dp_is_connected_flag || sc.local_stream_endpoint == NULL) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    uint32_t interval = playback_adjust.running ? playback_adjust.interval : audio_timer_interval;
    uint32_t late=now-(uint32_t)context->audio_timer.timeout;
    uint32_t remaining=interval;
    if(late<0x80000000u) {
        PB_MAX(TRACE_TIMER_LATE_US,late*1000u);
        if(late>=2)PB_EVENT(TRACE_LATE,late,context->samples_ready);
        // Skip missed wakes and keep the first future slot on the same clock.
        remaining-=late<interval ? late : late%interval;
    }
    // The pinned SDK adds one millisecond.
    btstack_run_loop_set_timer(&context->audio_timer, remaining - 1u);
    btstack_run_loop_add_timer(&context->audio_timer);
    if (playback_idle_phase == PLAYBACK_SUSPENDING || playback_restart_blocks_send()) return;
    playback_clock_accrue(context,now);

    // Bound stale work in time as well as frames; SBC's 128 samples are shorter than one tick.
    uint32_t max_ready = 4 * acc_num_simples;
    if (max_ready < (uint32_t)a2dp_sample_rate() / 25) max_ready = (uint32_t)a2dp_sample_rate() / 25;
    // Reconcile an overrun with retained source data in the main-loop worker.
    if(context->samples_ready>max_ready)playback_work_pending=true;

    //printf("num_samples is %d\n", num_samples);
    //printf("samples_ready is %d\n", context->samples_ready);

    if (context->codec_ready_to_send) {
        if ((uint32_t)(now - context->send_wait_start) >= 200) {
            playback_bitrate_transport_stalled();
            playback_transport_recover(context);
        }
        return;
    }

    playback_work_pending=true;
}

// A successful send can leave another whole packet owed by this timer interval.
static void playback_prepare_packet(a2dp_media_sending_context_t *context, uint32_t now) {
    if (playback_encoder_busy()) return;
    if (!context->streaming || !a2dp_is_connected_flag || sc.local_stream_endpoint == NULL ||
        playback_idle_phase != PLAYBACK_RUNNING) return;
    if (cur_codec == 1 && !playback_encoder_packet_current(NULL)) return;
    if (context->codec_ready_to_send == 2) {
        context->codec_ready_to_send = 1;
        a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
        return;
    }
    if (context->codec_ready_to_send) return;
    bool start_adjustment = !context->codec_storage_count && playback_adjust.pending;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    // Let normal cadence rebuild the reserve even if a fresh reply arrived
    // immediately after a reopen. A USB edge after this check is fenced at read.
    if (start_adjustment && (usb_clock.reopening || usb_clock.idle_tail))
        start_adjustment = false;
#endif
    if (start_adjustment) {
        // A send grant for the previous packet can wake us between ticks.
        // Keep the existing timer until the first refill packet is due,
        // otherwise the refill starts by losing nearly a whole interval.
        if (is_usb_streaming && playback_adjust.interval==9 && context->samples_ready<acc_num_simples) return;
        playback_clock_switch(context,now,10,playback_adjust.interval);
        playback_adjust_start(&playback_adjust, now);
        printf("[GAME] clock start: target=%u interval=%u/10 drift_frames=%lu\n",
            playback_adjust.target, playback_adjust.interval, (unsigned long)playback_adjust.goal_frames);
        btstack_run_loop_remove_timer(&context->audio_timer);
        btstack_run_loop_set_timer(&context->audio_timer, playback_adjust.interval - 1u);
        btstack_run_loop_add_timer(&context->audio_timer);
    }
    adtvp_media_codec_capabilities_t local_cap;
    avdtp_media_codec_type_t codec_type = sc.local_stream_endpoint->remote_configuration.media_codec.media_codec_type;

    switch (codec_type){

        case AVDTP_CODEC_SBC:
            fill_sbc_audio_buffer(context);
            if (context->codec_storage_count && (context->codec_num_frames == 15 ||
                (context->codec_storage_count + 1 + sbc_frame_bytes) > context->max_media_payload_size)){
                // schedule sending
                context->codec_ready_to_send = 1;
                context->send_wait_start = now;
                a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
            }
            break;
        case AVDTP_CODEC_MPEG_1_2_AUDIO:
            break;
        case AVDTP_CODEC_ATRAC_FAMILY:
            break;
#ifdef HAVE_AAC_FDK
        case AVDTP_CODEC_MPEG_2_4_AAC:
            if (!playback_aac_packet_submit(context, now) && context->codec_storage_count == 0)
                if (fill_aac_audio_buffer(context) < 0) return;
            break;
#endif
        case AVDTP_CODEC_NON_A2DP:
            local_cap = sc.local_stream_endpoint->sep.capabilities.media_codec;
            uint32_t local_vendor_id = get_vendor_id(local_cap.media_codec_information);
            uint16_t local_codec_id = get_codec_id(local_cap.media_codec_information);

            // Playback encoding stays with its packet/transport state on core 0.
            if (local_vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && local_codec_id == A2DP_APPLE_CODEC_AAC_ELD) {
                if (playback_aac_packet_submit(context, now)) return;
                if (fill_aac_audio_buffer(context) < 0) return;
            }
            break;
        default:
            break;
    }
}


static bool a2dp_demo_timer_start(a2dp_media_sending_context_t * context){
    playback_encoder_invalidate();
    playback_continuity_reset(&output_continuity);
    playback_transport_stale=false;

    int mtu = avdtp_max_media_payload_size(context->avdtp_cid, context->local_seid);
    if (mtu <= 0) {
        if (playback_restart_pending()) return false;
        aacp_disconnect();
        a2dp_source_disconnect(context->avdtp_cid);
        return false;
    }
    int ceiling = cur_codec == 4 ? PLAYBACK_ELD_PAYLOAD_CEILING : 0x290;
    context->max_media_payload_size = (mtu > 0 && mtu < ceiling) ? mtu : ceiling;
    if (cur_codec == 1) {
        int frame_bytes = sbc_frame_bytes;
        // SBC also needs its one-byte packet header; an undersized link never drains.
        if (frame_bytes <= 0 || frame_bytes >= context->max_media_payload_size) {
            aacp_disconnect();
            a2dp_source_disconnect(context->avdtp_cid);
            return false;
        }
    }
    // At 48 kHz an AAC-LC frame lasts 1024 samples, so this is the
    // minimum capacity for the negotiated peak bitrate.
    if (cur_codec == 2 && (handleAAC == NULL || context->max_media_payload_size <
                          (int)((actual_bitrate + 374u) / 375u))) {
        aacp_disconnect();
        a2dp_source_disconnect(context->avdtp_cid);
        return false;
    }
    if (cur_codec == 4 && (handleAAC == NULL || context->max_media_payload_size <
                          (int)(playback_eld_au_ceiling(aaceld_bitrate, playback_options.rate_mode != 0) + 4))) {
        if (playback_restart_pending()) return false;
        aacp_disconnect();
        a2dp_source_disconnect(context->avdtp_cid);
        return false;
    }
#if AIRPODS_USB_ELD_RTP_RESTART
    // The verified Start can precede ownership (a passive handoff), or arrive
    // during a manual restart. Consume it only when the new sender is admitted.
    uint16_t suspended_media = retained_usb.media_cid;
    retained_usb.media_cid = 0;
    if (suspended_media && retained_usb.started && retained_usb.cid == context->avdtp_cid &&
        retained_usb.seid == context->local_seid && !context->streaming && !context->codec_storage_count &&
        !context->codec_ready_to_send && cur_codec == 4 && is_usb_streaming && aacp_audio_owned() &&
        !phone_opened && !phone_active && !call_opened && !call_active &&
        !usb_mic_requested() && !aacp_mic_requested() && !aacp_mic_active() &&
        playback_rtp_restart(context->avdtp_cid, context->local_seid, suspended_media)) {
        PB_EVENT(TRACE_USB_RESTART, context->rtp_timestamp, aaceld_frame_sequence);
        context->rtp_timestamp = 0;
        aaceld_frame_sequence = 1;
    }
#endif
    critical_section_enter_blocking(&playback_pcm_lock);
    // USB can overrun while the former sender waits for Suspend. Keep the
    // cumulative counts, but retire its pending loss with its sample debt.
    usb_recovery_drops=0;
#if AIRPODS_LEGACY_PHONE_RELAY
    if (call_active) {
        playback_pcm_reset(&playback_pcm, PHONE_PCM_CAPACITY, cur_codec == 4);
        call_clock_init();
    } else if (bridge_phone_recovering()) {
        playback_pcm_reset(&playback_pcm, PHONE_PCM_CAPACITY, cur_codec == 4);
        phone_buffer_started = false;
        phone_clock_init(&phone_clock, acc_num_simples);
        btstack_resample_init(&phone_resampler, 2);
    } else
#endif
    if (playback_idle_phase == PLAYBACK_STARTING) {
        // USB may have supplied the onset while our confirmed idle stream restarts.
        playback_pcm.priming = cur_codec == 4 ? PLAYBACK_PRIMING_FRAMES : 0;
        playback_pcm.primed_on_wire = false;
        memset(playback_pcm.history,0,sizeof(playback_pcm.history));
    } else playback_pcm_reset(&playback_pcm, audio_slot_capacity(), cur_codec == 4);
    critical_section_exit(&playback_pcm_lock);
    playback_idle_reset();
    context->codec_num_frames = 0;
    context->time_audio_data_sent = btstack_run_loop_get_time_ms();
    context->samples_ready = 0;
    context->acc_num_missed_samples = 0;
    context->sample_debt = 0;
    context->codec_storage_count = 0;
    playback_work_cancel_wait(context);
    context->codec_ready_to_send = 0;
    context->streaming = 1;
    playback_usb_verify_started(context);
    media_last_sent_us=packet_oldest_us=0;
    context->sent_valid=context->usb_due=false;
    context->usb_trim_credit=0;
    btstack_run_loop_remove_timer(&context->audio_timer);
    btstack_run_loop_set_timer_handler(&context->audio_timer, avdtp_audio_timeout_handler);
    btstack_run_loop_set_timer_context(&context->audio_timer, context);
    btstack_run_loop_set_timer(&context->audio_timer, audio_timer_interval - 1u);
    btstack_run_loop_add_timer(&context->audio_timer);
    return true;
}

static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context){
    playback_work_cancel_wait(context);
    playback_encoder_invalidate();
    playback_continuity_reset(&output_continuity);
    playback_usb_verify_cancel();
    phone_output_recovery = false;
    playback_transport_stale=false;
    playback_adjust_cancel(&playback_adjust);
    is_streaming = false;
    recovery_reset_encoder = false;
    suspend_recovery_pending = false;
    btstack_run_loop_remove_timer(&suspend_recovery_timer);
    context->time_audio_data_sent = 0;
    context->acc_num_missed_samples = 0;
    context->sample_debt = 0;
    context->samples_ready = 0;
    context->streaming = 0;
    context->codec_num_frames = 0;
    context->codec_storage_count = 0;
    context->codec_ready_to_send = 0;
    btstack_run_loop_remove_timer(&context->audio_timer);
    playback_idle_reset();
}

static void playback_idle_reset(void) {
    shared_pause.gain_quiet = shared_pause.gain_declined = false;
    if (!shared_pause.parked && !shared_pause.awaiting_pause) shared_pause.media_cid = 0;
    if (playback_claim.active && playback_claim.session == aacp_control_session() &&
        playback_claim.revision == aacp_routing_state().revision &&
        aacp_takeover_pending(playback_claim.peer)) aacp_routing_override();
    playback_idle_phase = PLAYBACK_RUNNING;
    playback_claim.active = false; // Retain the attempted intent across peer Suspend.
    playback_idle_counting = false;
    playback_peer_suspended = false;
}

static bool playback_claim_transport_current(void) {
    return a2dp_is_connected_flag && media_tracker.avdtp_cid == playback_claim.cid &&
        media_tracker.local_seid == playback_claim.seid && sc.local_stream_endpoint &&
        sc.local_stream_endpoint->l2cap_media_cid && !memcmp(cur_active_device, playback_claim.peer, 6);
}

static bool playback_claim_current(void) {
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    aacp_routing_state_t state = aacp_routing_state();
    return playback_claim.active && cur_codec == 4 && playback_claim_transport_current() && peer &&
        !memcmp(peer, playback_claim.peer, 6) && finish_scan_avdtp_codec &&
        playback_claim.session == aacp_control_session() && playback_claim.revision == state.revision &&
        (state.flags & 1u) && aacp_control_ready() && !playback_released &&
        (!reconnect_auto_intent || dongle_playback_return_signal(peer,btstack_run_loop_get_time_ms())) &&
        !profile_pending && !a2dp_connect_pending && is_usb_streaming &&
        !phone_opened && !phone_active && !call_opened && !call_active && !phone_call_active() &&
        !usb_mic_requested() && !aacp_mic_requested() && !aacp_mic_active() &&
        (aacp_audio_owned() || (aacp_takeover_pending(peer) && state.stage == 3));
}

static uint8_t playback_request_start(void) {
    owned_start.media_cid = 0;
    bool repair = mic_recovery_pending && mic_recovery_started && mic_recovery_cid == media_tracker.avdtp_cid;
    if (playback_idle_phase == PLAYBACK_STARTING && cur_codec == 4 && !playback_claim.active &&
        !manual_restart.awaiting && aacp_audio_owned() && sc.local_stream_endpoint &&
        !phone_opened && !phone_active && !call_opened && !call_active && !phone_output_recovery &&
        (repair || (is_usb_streaming && !mic_recovery_pending && !mic_prepare_open &&
                    !aacp_mic_requested() && !aacp_mic_active()))) {
        owned_start.session = aacp_control_session();
        owned_start.ownership = aacp_audio_ownership_epoch();
        owned_start.cid = media_tracker.avdtp_cid;
        owned_start.seid = media_tracker.local_seid;
        owned_start.media_cid = sc.local_stream_endpoint->l2cap_media_cid;
        owned_start.mic_repair = repair;
        owned_start.peer_started = false;
    }
    bt_hci_priority_transition(PRIORITY_START);
    return avdtp_source_start_stream(media_tracker.avdtp_cid, media_tracker.local_seid);
}

static bool playback_claim_begin(uint32_t now) {
    // shortcut: unowned Start is AAC-ELD only; extend after other codecs have capture/test coverage.
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    aacp_routing_state_t state = aacp_routing_state();
    uint32_t session = aacp_control_session();
    if (cur_codec != 4 || aacp_audio_owned() || !peer || !peer_address_valid(peer) || !session ||
        !aacp_takeover_pending(peer) || state.stage != 3 ||
        (playback_claim.session == session && playback_claim.revision == state.revision) ||
        (playback_idle_phase != PLAYBACK_SUSPENDED && playback_idle_phase != PLAYBACK_RUNNING) ||
        media_tracker.streaming || !media_tracker.avdtp_cid || !media_tracker.local_seid) return false;
    uint32_t previous_session = playback_claim.session, previous_revision = playback_claim.revision;
    playback_claim.session = session; playback_claim.revision = state.revision;
    playback_claim.cid = media_tracker.avdtp_cid; playback_claim.seid = media_tracker.local_seid;
    memcpy(playback_claim.peer, peer, 6); playback_claim.active = true;
    if (!playback_claim_current()) {
        playback_claim.active = false;
        playback_claim.session = previous_session; playback_claim.revision = previous_revision;
        return false;
    }
    playback_peer_suspended = false;
    playback_idle_phase = PLAYBACK_STARTING;
    playback_idle_transition_since = now;
    // Negotiate only: the buds can report their source after accepting Start.
    if (playback_request_start() != ERROR_CODE_SUCCESS)
        playback_encoder_failed(&media_tracker);
    return true;
}

static bool playback_park_unowned_open(bool rejected_start) {
    // START can be rejected, or a peer SUSPEND can beat ours. BTstack keeps
    // the media CID and the SEP OPENED in either case. It can accept the next Start.
    if (!finish_scan_avdtp_codec || !media_tracker.avdtp_cid || !media_tracker.local_seid ||
        !sc.local_stream_endpoint || !sc.local_stream_endpoint->l2cap_media_cid) return false;
    // The pinned SDK can report a rejected local Start after a crossing peer
    // Start has already succeeded. Leave the peer's running sender intact.
    if (rejected_start && owned_start.media_cid && owned_start.peer_started &&
        media_tracker.streaming && is_streaming &&
        sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_STREAMING) {
        owned_start.media_cid = 0;
        return true;
    }
    if (sc.local_stream_endpoint->state!=AVDTP_STREAM_ENDPOINT_OPENED) return false;
    if (!aacp_audio_owned() && dongle_playback_auto_standby(cur_active_device)) {
        a2dp_demo_timer_stop(&media_tracker);
    } else if (rejected_start && owned_start.media_cid && playback_idle_phase == PLAYBACK_STARTING &&
        !media_tracker.streaming && !is_streaming && !playback_claim.active) {
        // The SDK clears W4_ANSWER before reporting the reject. No timeout,
        // suspend failure, busy endpoint or relay transition can authorize yield.
        if (cur_codec != 4 || profile_pending || a2dp_connect_pending || playback_released ||
            phone_opened || phone_active || call_opened || call_active || phone_call_active() ||
            phone_output_recovery || suspend_recovery_pending || sc.local_stream_endpoint->start_stream ||
            sc.local_stream_endpoint->suspend_stream || sc.local_stream_endpoint->abort_stream ||
            sc.local_stream_endpoint->close_stream ||
            sc.local_stream_endpoint->initiator_config_state != AVDTP_INITIATOR_STREAM_CONFIG_IDLE ||
            btstack_run_loop_get_time_ms() - playback_idle_transition_since >= PLAYBACK_TRANSITION_MS) return false;
        if (owned_start.cid != media_tracker.avdtp_cid || owned_start.seid != media_tracker.local_seid ||
            owned_start.media_cid != sc.local_stream_endpoint->l2cap_media_cid ||
            owned_start.session != aacp_control_session() || owned_start.ownership != aacp_audio_ownership_epoch() ||
            aacp_takeover_pending(cur_active_device)) {
            // A newer owner or channel has already superseded the request. Retire
            // the old deadline without yielding, closing or starting its replacement.
            owned_start.media_cid = 0;
            playback_idle_phase = PLAYBACK_RUNNING;
            critical_section_enter_blocking(&playback_pcm_lock);
            playback_peer_suspend_revision = usb_playback_revision;
            critical_section_exit(&playback_pcm_lock);
            playback_peer_suspended = true;
            return true;
        }
        if (owned_start.mic_repair ? (!mic_recovery_pending || !mic_recovery_started ||
                                      mic_recovery_cid != media_tracker.avdtp_cid) :
            (mic_recovery_pending || mic_prepare_open || aacp_mic_requested() || aacp_mic_active())) return false;
        // No running sender: the normal ownership callback cannot send a
        // takeover Pause. AACP also checks two-host membership and mic drain.
        if (!aacp_yield_rejected_start(cur_active_device, owned_start.mic_repair)) return false;
        bt_hci_priority_transition(PRIORITY_SUSPEND);
    } else return false;
    owned_start.media_cid = 0;
    playback_idle_phase=PLAYBACK_SUSPENDED;
    aacp_route_avdtp_event(4,0);
    return true;
}
static void playback_claim_suspend(uint32_t now) {
    bool current = playback_claim_transport_current();
    if (!current) { playback_idle_reset(); return; }
    if (playback_park_unowned_open(false)) return;
    a2dp_demo_timer_stop(&media_tracker);
    playback_idle_phase = PLAYBACK_SUSPENDING;
    playback_idle_transition_since = now;
    if (avdtp_source_suspend(media_tracker.avdtp_cid, media_tracker.local_seid) != ERROR_CODE_SUCCESS)
        playback_encoder_failed(&media_tracker);
}

static uint32_t playback_usb_program(uint32_t now, uint32_t limit_ms) {
    uint32_t stamp = atomic_load_explicit(&usb_program_stamp, memory_order_acquire);
    // The USB IRQ can publish a newer millisecond after the caller sampled now.
    // Re-read the clock after that publication, including at the 32-bit wrap.
    if (stamp && (int32_t)(now-(stamp-1u))<0) now=btstack_run_loop_get_time_ms();
    return stamp && (uint32_t)(now - (stamp - 1u)) < limit_ms ? stamp : 0;
}

static bool playback_shared_pause_source(void) {
    critical_section_enter_blocking(&playback_pcm_lock);
    bool same = is_usb_streaming && usb_playback_revision == shared_pause.usb_revision;
    critical_section_exit(&playback_pcm_lock);
    // A real USB capture can wake a matched peer Pause only after we have
    // observed its silent interval. Keep the route until the Start decision.
    uint32_t generation = usb_mic_request_generation();
    bool mic_idle = generation == shared_pause.mic_generation && !mic_prepare_open &&
        !usb_mic_requested() && !aacp_mic_requested() && (!aacp_mic_active() || aacp_mic_standby_drain());
    bool capture = playback_peer_suspended && shared_pause.parked && shared_pause.peer_silent &&
        !shared_pause.for_gain && !shared_pause.awaiting_pause && generation != shared_pause.mic_generation &&
        usb_mic_requested() && aacp_mic_requested();
    return same && cur_codec == 4 && a2dp_is_connected_flag && finish_scan_avdtp_codec &&
        !profile_pending && !a2dp_connect_pending && !playback_released &&
        sc.local_stream_endpoint && sc.local_stream_endpoint->l2cap_media_cid == shared_pause.media_cid &&
        !phone_opened && !phone_active && !call_opened && !call_active && !phone_call_active() &&
        (mic_idle || capture) && !mic_recovery_pending && !suspend_recovery_pending && !phone_output_recovery &&
        !playback_restart_pending() && !playback_restart_blocks_send() &&
        aacp_control_session() == shared_pause.session && aacp_routing_state().revision == shared_pause.routing;
}

static bool playback_shared_pause_current(void) {
    return playback_shared_pause_source() && aacp_media_controls_epoch() == shared_pause.controls &&
        (shared_pause.for_gain || aacp_shared_media_route()) && aacp_media_controls_owned() &&
        aacp_secure_control_peer(cur_active_device);
}

static void playback_note_shared_pause(bool peer_first, bool for_gain) {
    uint32_t now = btstack_run_loop_get_time_ms();
    if (shared_pause.media_cid || aacp_mic_standby_drain() || playback_idle_phase != PLAYBACK_RUNNING || !media_tracker.streaming ||
        !is_streaming || !sc.local_stream_endpoint || !sc.local_stream_endpoint->l2cap_media_cid ||
        sc.local_stream_endpoint->state != (peer_first ? AVDTP_STREAM_ENDPOINT_OPENED : AVDTP_STREAM_ENDPOINT_STREAMING) ||
        !playback_pcm_warm() || (!for_gain && !playback_usb_program(now, 150u))) return;
    shared_pause.session = aacp_control_session();
    if (!shared_pause.session) return;
    shared_pause.since = now;
    shared_pause.routing = aacp_routing_state().revision;
    shared_pause.controls = aacp_media_controls_epoch();
    shared_pause.mic_generation = usb_mic_request_generation();
    critical_section_enter_blocking(&playback_pcm_lock);
    shared_pause.usb_revision = usb_playback_revision;
    critical_section_exit(&playback_pcm_lock);
    shared_pause.media_cid = sc.local_stream_endpoint->l2cap_media_cid;
    shared_pause.awaiting_pause = peer_first;
    shared_pause.for_gain = for_gain;
    shared_pause.parked = shared_pause.peer_silent = false;
    if (!playback_shared_pause_current()) shared_pause.media_cid = 0;
}

bool dongle_playback_shared_pause_recent(void) {
    // AVDTP and AVRCP are different channels. A matching Suspend can beat
    // Pause, but is never permission by itself to restart a paused peer.
    uint32_t now = btstack_run_loop_get_time_ms();
    return shared_pause.media_cid && shared_pause.awaiting_pause && playback_peer_suspended &&
        playback_idle_phase == PLAYBACK_RUNNING && !media_tracker.streaming && !is_streaming &&
        now - shared_pause.since < 150u && playback_usb_program(now, 150u) &&
        !aacp_mic_standby_drain() && playback_shared_pause_current() &&
        sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_OPENED;
}

void dongle_playback_shared_pause(void) {
    if (dongle_playback_shared_pause_recent()) {
        shared_pause.awaiting_pause = false;
        shared_pause.parked = true;
    } else playback_note_shared_pause(false, false);
}

static bool playback_shared_pause_refused(void) {
    // The local optional Suspend failed. Only the original, still-running
    // sender on a confirmed idle initiator can safely ignore that failure.
    if (!shared_pause.media_cid || !shared_pause.parked || playback_idle_phase != PLAYBACK_SUSPENDING ||
        !media_tracker.streaming || !is_streaming || !playback_shared_pause_current() ||
        sc.local_stream_endpoint->state != AVDTP_STREAM_ENDPOINT_STREAMING ||
        sc.local_stream_endpoint->start_stream || sc.local_stream_endpoint->suspend_stream ||
        sc.local_stream_endpoint->close_stream || sc.local_stream_endpoint->abort_stream ||
        sc.local_stream_endpoint->initiator_config_state != AVDTP_INITIATOR_STREAM_CONFIG_IDLE ||
        btstack_run_loop_get_time_ms() - playback_idle_transition_since >= PLAYBACK_TRANSITION_MS) return false;
    shared_pause.gain_declined = shared_pause.for_gain;
    shared_pause.media_cid = 0;
    playback_idle_phase = PLAYBACK_RUNNING;
    return true;
}

static bool passive_start_ready(uint32_t now) {
    // Discarding unsolicited uplink traffic is not a request for PC audio.
    if (aacp_mic_standby_drain() && !phone_opened && !phone_active && !call_opened && !call_active &&
        (!is_usb_streaming || !playback_usb_program(now, 150u))) return false;
    if (shared_pause.media_cid && shared_pause.awaiting_pause) shared_pause.media_cid = 0;
    if (shared_pause.media_cid && shared_pause.parked) {
        // A malformed host list cannot convert a still-open USB OUT into a
        // playback request. A local stop waits for a verified route and PCM.
        uint32_t signal = atomic_load_explicit(&usb_signal_stamp, memory_order_acquire);
        bool onset = shared_pause.for_gain ? signal && (int32_t)(now - (signal - 1u)) < 150 :
            playback_usb_program(now, 150u) != 0;
        if (playback_shared_pause_source() && (!aacp_media_controls_owned() ||
            !aacp_secure_control_peer(cur_active_device) || !onset ||
            (playback_peer_suspended && !shared_pause.peer_silent))) return false;
        shared_pause.media_cid = 0;
    }
    if (!reconnect_auto_intent) return true;
    return aacp_audio_owned() && (phone_opened || phone_active || call_opened || call_active ||
        aacp_mic_requested() || aacp_mic_active() || dongle_playback_return_signal(cur_active_device,now));
}

static void playback_idle_poll(uint32_t now) {
    if (shared_pause.media_cid) {
        if (shared_pause.parked && !playback_peer_suspended) {
            if (!playback_shared_pause_source()) shared_pause.media_cid = 0;
        } else if (!playback_shared_pause_current() || (!shared_pause.peer_silent &&
            (int32_t)(now - shared_pause.since) >= (shared_pause.awaiting_pause ? 150 : 2000)))
            shared_pause.media_cid = 0;
    }
    if (playback_restart_poll(now)) return;
    if (playback_claim.active && !playback_claim_transport_current()) {
        playback_idle_reset();
        return;
    }
    if (playback_claim.active && playback_idle_phase == PLAYBACK_STARTING) {
        if ((uint32_t)(now - playback_idle_transition_since) >= PLAYBACK_TRANSITION_MS && !playback_park_unowned_open(false))
            playback_encoder_failed(&media_tracker);
        return;
    }
    if (playback_idle_phase == PLAYBACK_CLAIMING) {
        if (!playback_claim_current() || (uint32_t)(now - playback_idle_transition_since) >= PLAYBACK_TRANSITION_MS) {
            playback_claim_suspend(now);
            return;
        }
        if (!aacp_audio_owned()) return;
    }
    if (!a2dp_is_connected_flag || !finish_scan_avdtp_codec || !media_tracker.local_seid ||
        profile_pending || a2dp_connect_pending) return;
    if (playback_idle_phase == PLAYBACK_SUSPENDING || playback_idle_phase == PLAYBACK_STARTING) {
        if ((uint32_t)(now - playback_idle_transition_since) >= PLAYBACK_TRANSITION_MS && !playback_park_unowned_open(false))
            playback_encoder_failed(&media_tracker);
        return;
    }
    if (!aacp_audio_owned()) { (void)playback_claim_begin(now); return; }
    if (playback_peer_suspended && !media_tracker.streaming && playback_idle_phase != PLAYBACK_CLAIMING) {
        critical_section_enter_blocking(&playback_pcm_lock);
        bool restarted = is_usb_streaming && usb_playback_revision != playback_peer_suspend_revision;
        critical_section_exit(&playback_pcm_lock);
        // A peer Suspend can arrive while Windows is still playing its tail.
        // Require an observed silence before a later program onset can resume
        // the same USB activity. An unpaired peer Suspend still wins.
        if (shared_pause.media_cid && shared_pause.parked) {
            if (shared_pause.peer_silent && usb_mic_requested() && aacp_mic_requested()) restarted = true;
            else if (!playback_usb_program(now, PLAYBACK_IDLE_MS)) shared_pause.peer_silent = true;
            else if (shared_pause.peer_silent && playback_usb_program(now, 150u)) restarted = true;
        }
        if (restarted) {
            // The peer's stop wins until the host starts a genuinely new USB activity.
            // Reuse the confirmed-idle Start path, including its bounded ACK deadline.
            playback_peer_suspended = false;
            playback_idle_phase = PLAYBACK_SUSPENDED;
        }
    }
    bool wanted = is_usb_streaming || phone_opened || phone_active || call_opened || call_active || aacp_mic_requested() || aacp_mic_active();
    bool claimed = playback_idle_phase == PLAYBACK_CLAIMING;
    if (playback_idle_phase == PLAYBACK_SUSPENDED || claimed) {
        if (!wanted || playback_released) return;
        // USB enumeration can start a continuous stream of zeros before a player starts.
        if (!passive_start_ready(now)) return;
        if (!claimed && playback_game_eligible() && !aacp_mic_requested() && !aacp_mic_active() && !playback_game.failed) {
            bool relay=phone_opened || phone_active || call_opened || call_active;
            if (playback_game.requested && relay && playback_game.phase != GAME_CONFIRMED &&
                playback_game.handoff!=GAME_HANDOFF_VERIFY_RESTART) return;
            if (!playback_game.requested && (relay || !playback_game_after_usb_start(&playback_game)) &&
                (playback_game.target != 150 || playback_game.changed ||
                playback_game.waiting_tx || playback_game.waiting_report)) return;
        }
        playback_idle_phase = PLAYBACK_STARTING;
        if (!claimed) playback_idle_transition_since = now;
        if (cur_codec == 4 && !aaceld_encoder_init()) {
            playback_encoder_failed(&media_tracker);
        } else if (claimed) {
            is_streaming = a2dp_demo_timer_start(&media_tracker);
            if (is_streaming) {
                reconnect_auto_intent=false;
                set_led_mode_on();
            }
        } else if (playback_request_start() != ERROR_CODE_SUCCESS) {
            playback_encoder_failed(&media_tracker);
        }
        return;
    }
    if (!media_tracker.streaming) return; // Do not reclaim an unsolicited peer suspension.
    critical_section_enter_blocking(&playback_pcm_lock);
    bool primed = playback_pcm.primed_on_wire;
    critical_section_exit(&playback_pcm_lock);
    if (!primed) { playback_idle_counting = shared_pause.gain_quiet = false; return; }
    if (wanted) {
        playback_idle_counting = false;
        if (!shared_pause.media_cid) {
            // Windows can clock zeros indefinitely while its player is paused.
            // Only a local amplification swipe needs an actual Bluetooth stop.
            // Even the quietest nonzero sample prevents this optional Suspend.
            uint32_t signal = atomic_load_explicit(&usb_signal_stamp, memory_order_acquire);
            if (!is_usb_streaming || cur_codec != 4 || phone_opened || phone_active ||
                call_opened || call_active || usb_mic_requested() || aacp_mic_requested() || aacp_mic_active() ||
                (signal && (int32_t)(now - (signal - 1u)) < 150)) {
                shared_pause.gain_quiet = shared_pause.gain_declined = false;
                return;
            }
            if (!shared_pause.gain_quiet) {
                shared_pause.gain_quiet = true;
                playback_idle_since = now;
                return;
            }
            if (shared_pause.gain_declined || now - playback_idle_since < 3000u ||
                (signal && now - (signal - 1u) < 3000u) || playback_adjust_busy(&playback_adjust) ||
                playback_game.waiting_tx || playback_game.waiting_report || !aacp_gain_swipe_idle_enabled()) return;
            playback_note_shared_pause(false, true);
            if (!shared_pause.media_cid) return;
        } else if (shared_pause.awaiting_pause || aacp_mic_standby_drain() ||
                   playback_usb_program(now, PLAYBACK_IDLE_MS)) return;
        shared_pause.parked = true;
    } else {
        shared_pause.gain_quiet = shared_pause.gain_declined = false;
        if (!playback_idle_counting) { playback_idle_counting = true; playback_idle_since = now; return; }
        if ((uint32_t)(now - playback_idle_since) < PLAYBACK_IDLE_MS) return;
    }
    playback_idle_phase = PLAYBACK_SUSPENDING;
    playback_idle_transition_since = now;
    if (avdtp_source_suspend(media_tracker.avdtp_cid, media_tracker.local_seid) != ERROR_CODE_SUCCESS &&
        !playback_shared_pause_refused())
        playback_encoder_failed(&media_tracker);
}

bool dongle_playback_auto_standby(const uint8_t peer[6]) {
    const uint8_t *selected = (const uint8_t *)get_device_addr();
    return reconnect_automatic && !playback_released && a2dp_is_connected_flag && peer && selected &&
        !memcmp(peer,selected,6) && !memcmp(peer,cur_active_device,6) && !profile_pending && !a2dp_connect_pending &&
        !phone_opened && !phone_active && !call_opened && !call_active && !phone_call_active() &&
        !usb_mic_requested() && !aacp_mic_requested() && !aacp_mic_active() &&
        !mic_prepare_open && !mic_recovery_pending && !suspend_recovery_pending && !phone_output_recovery &&
        aacp_secure_control_peer(peer);
}
uint32_t dongle_playback_return_signal(const uint8_t peer[6], uint32_t now) {
    if (!is_usb_streaming || !finish_scan_avdtp_codec) return 0;
    uint32_t stamp = playback_usb_program(now, 150u);
    return stamp && dongle_playback_auto_standby(peer) ? stamp : 0;
}

void dongle_playback_ownership_changed(bool owned) {
    shared_pause.media_cid = 0;
    media_tracker.usb_due=false;
    if (owned) {
        usb_media_cancel_pause();
        // A passive media transport may already be open while control was resolved.
        if (a2dp_is_connected_flag && finish_scan_avdtp_codec && media_tracker.local_seid &&
            sc.local_stream_endpoint && sc.local_stream_endpoint->l2cap_media_cid &&
            !media_tracker.streaming && playback_idle_phase == PLAYBACK_RUNNING)
            playback_idle_phase = PLAYBACK_SUSPENDED;
        return;
    }
    bluetooth_volume_ownership_lost();
    aacp_receive_buffer_cancel();
    bool requested = playback_game.requested;
    if (playback_game.low_sent) playback_game_session_lost(&playback_game);
    else playback_game=(playback_game_t){.requested=requested,.phase=requested ? GAME_PENDING : GAME_OFF};
    mic_prepare_open = mic_recovery_pending = mic_recovery_started = false;
    uint8_t phase = playback_idle_phase;
    uint32_t transition_since = playback_idle_transition_since;
    bool running = media_tracker.streaming;
    bool claiming = phase == PLAYBACK_CLAIMING && playback_claim_transport_current();
    if (running && !call_active && !phone_call_active() && !usb_mic_requested()) {
        if (is_usb_streaming) {
            if (!reconnect_automatic) (void)usb_media_enqueue(USB_MEDIA_PAUSE_ONLY);
        }
#if AIRPODS_LEGACY_PHONE_RELAY
        else if (phone_active) phone_sink_pause_for_takeover();
#endif
    }
    a2dp_demo_timer_stop(&media_tracker);
    critical_section_enter_blocking(&playback_pcm_lock);
    playback_pcm_clear(&playback_pcm, audio_slot_capacity());
    usb_recovery_drops=0; // The discarded USB stream no longer needs overrun recovery.
    critical_section_exit(&playback_pcm_lock);
    // Stop encoding immediately, but keep an in-flight command and its deadline.
    // A late accepted Start is suspended below, never allowed to restart audio.
    if (manual_restart.awaiting == AVDTP_SI_SUSPEND && playback_restart_transport_current()) {
        manual_restart.phase=RESTART_CANCELLED;
        manual_restart.stopped=true;
        playback_idle_phase=PLAYBACK_SUSPENDING;
        playback_idle_transition_since=manual_restart.since;
        return;
    }
    if (phase == PLAYBACK_SUSPENDING || phase == PLAYBACK_STARTING) {
        playback_idle_phase = phase;
        playback_idle_transition_since = transition_since;
        return;
    }
    if ((running || claiming) && a2dp_is_connected_flag && media_tracker.local_seid) {
        if (playback_park_unowned_open(false)) return;
        playback_idle_phase = PLAYBACK_SUSPENDING;
        playback_idle_transition_since = btstack_run_loop_get_time_ms();
        if (avdtp_source_suspend(media_tracker.avdtp_cid, media_tracker.local_seid) != ERROR_CODE_SUCCESS)
            playback_encoder_failed(&media_tracker);
    }
}


static void dump_sbc_configuration(avdtp_media_codec_configuration_sbc_t configuration){
    printf("Received media codec configuration:\n");
    printf("    - num_channels: %d\n", configuration.num_channels);
    printf("    - sampling_frequency: %d\n", configuration.sampling_frequency);
    printf("    - channel_mode: %d\n", configuration.channel_mode);
    printf("    - block_length: %d\n", configuration.block_length);
    printf("    - subbands: %d\n", configuration.subbands);
    printf("    - allocation_method: %d\n", configuration.allocation_method);
    printf("    - bitpool_value [%d, %d] \n", configuration.min_bitpool_value, configuration.max_bitpool_value);
}






static void signaling_connect_failed(uint16_t cid,const uint8_t address[6]) {
    if (!a2dp_connect_pending || a2dp_is_connected_flag || !cid || media_tracker.avdtp_cid!=cid) return;
    if (passive_attempt.cid==cid && memcmp(passive_attempt.peer,address,6)) return;
    a2dp_connect_pending=false; media_tracker.avdtp_cid=0; passive_attempt.cid=0;
}

static void signaling_connection_established(uint8_t *packet, uint16_t size) {
    uint8_t status;
    uint16_t avdtp_cid;
    bd_addr_t address;
    if (size < 14) return;
    avdtp_subevent_signaling_connection_established_get_bd_addr(packet, address);
    // The raw AVDTP event is shared with the phone's independent sink role.
    if (bt_hci_phone_peer_allowed(address)) return;
    // print info
    printf("Current Device found: %s \n",  bd_addr_to_str(address));
    avdtp_cid = avdtp_subevent_signaling_connection_established_get_avdtp_cid(packet);
    status = avdtp_subevent_signaling_connection_established_get_status(packet);
    const uint8_t *selected=(const uint8_t *)get_device_addr();
    if (selected && !memcmp(address,selected,6)) aacp_route_avdtp_event(1,status);
    if (status != 0){
        signaling_connect_failed(avdtp_cid,address);
        printf("AVDTP source signaling connection failed: status %d\n", status);
        return;
    }
    if (!playback_peer_accept((const uint8_t *)get_device_addr(), address,
                              media_tracker.avdtp_cid, avdtp_cid,
                              a2dp_accept_incoming,
                              a2dp_is_connected_flag || a2dp_connect_pending)) {
        a2dp_source_disconnect(avdtp_cid);
        return;
    }
    if (!a2dp_connect_pending && reconnect_automatic && !aacp_takeover_pending(address) && !profile_pending)
        reconnect_auto_intent=true;
    a2dp_connect_pending = false;
    playback_encoder_close();
    aaceld_variable_allowed = false;
    memcpy(cur_active_device, address, sizeof(bd_addr_t));
    cur_codec=0; actual_bitrate=0; reported_delay=UINT16_MAX; delay_revision=0;
    a2dp_codec_configuration_reset();
    finish_scan_avdtp_codec=false;
    media_tracker.avdtp_cid = avdtp_subevent_signaling_connection_established_get_avdtp_cid(packet);
    printf("AVDTP source signaling connection established: avdtp_cid 0x%02x\n", avdtp_cid);

    allow_switch_slot = false;
    set_led_mode_on();
    // seid selected per argv
    status = avdtp_source_discover_stream_endpoints(media_tracker.avdtp_cid);
    a2dp_is_connected_flag = true;

    // Open the AACP channel (PSM 0x1001) to the same AirPods once
    // A2DP signaling is up. Runs after a short settle delay.
    aacp_connect(cur_active_device);
}

static void media_connection_established(uint8_t *packet, uint16_t size) {
    uint8_t status;
    uint16_t avdtp_cid;
    bd_addr_t address;
    if (size != 14 || !a2dp_is_connected_flag || !media_tracker.avdtp_cid) return;
    if (avdtp_subevent_streaming_connection_established_get_avdtp_cid(packet) != media_tracker.avdtp_cid) return;
    avdtp_subevent_streaming_connection_established_get_bd_addr(packet, address);
    if (memcmp(address, cur_active_device, 6) ||
        memcmp(address, (const uint8_t *)get_device_addr(), 6)) return;
    status = avdtp_subevent_streaming_connection_established_get_status(packet);
    if (status != 0){
        printf("Streaming connection failed: status %d\n", status);
        // The SDK keeps signaling open after a failed media channel; retire it for normal retry.
        playback_encoder_failed(&media_tracker);
        return;
    }
    avdtp_cid = avdtp_subevent_streaming_connection_established_get_avdtp_cid(packet);
    media_tracker.local_seid = avdtp_subevent_streaming_connection_established_get_local_seid(packet);
    media_tracker.remote_seid = avdtp_subevent_streaming_connection_established_get_remote_seid(packet);
    // A replacement media channel never inherits a retained-channel restart.
    playback_restart_channel_changed();
    media_tracker.rtp_timestamp = 0;
    if (playback_game.waiting_tx) aacp_receive_buffer_cancel();
    if (playback_game.low_sent || playback_game.waiting_tx || playback_game.waiting_report ||
        playback_game.handoff==GAME_HANDOFF_VERIFY_RESTART)
        playback_game_session_lost(&playback_game);
    aaceld_frame_sequence = 1;
    a2dp_is_connected_flag = true;

    printf("Streaming connection established, avdtp_cid 0x%02x\n", avdtp_cid);

    if (sc.local_stream_endpoint != NULL) {
        l2cap_set_flushable_local_cid(sc.local_stream_endpoint->l2cap_media_cid);
    }
    // Resolve AACP ownership before initial Start; two powered dongles
    // may retain their transports, but only the active host sends audio.
    if (aacp_audio_owned()) playback_idle_phase = PLAYBACK_SUSPENDED;
    avrcp_reconnect_schedule(true);
    avrcp_reconnect_poll(btstack_run_loop_get_time_ms());
}

static void delay_report_received(uint8_t *packet, uint16_t size) {
    if (size!=8 || !media_tracker.local_seid ||
        avdtp_subevent_signaling_delay_report_get_avdtp_cid(packet)!=media_tracker.avdtp_cid ||
        avdtp_subevent_signaling_delay_report_get_local_seid(packet)!=media_tracker.local_seid) return;
    delay_arrived_ms=btstack_run_loop_get_time_ms();
    playback_game_observe_send(&playback_game,delay_arrived_ms,
        aacp_receive_buffer_serial(),aacp_receive_buffer_last(),delay_revision);
    reported_delay=avdtp_subevent_signaling_delay_report_get_delay_100us(packet);
    if (++delay_revision==0) ++delay_revision;
    // Multiple callbacks can precede one policy poll. Keep the latest timely
    // positive for this write separately from the latest raw diagnostic.
    if (playback_game_fresh_report(&playback_game,delay_revision,reported_delay,delay_arrived_ms))
        playback_game.receipt_delay=reported_delay;
    else if (playback_game.waiting_report && playback_game.receipt_delay &&
             playback_game.receipt_delay!=reported_delay && playback_game_plausible_delay(&playback_game,reported_delay))
        // A changed estimate outside the deadline cannot confirm a write or
        // steer its clock, but it does invalidate the older pacing decision.
        playback_game.receipt_obsolete=true;
    if (playback_game.restore_check.cid)
        playback_game_observe_restore(&playback_game,delay_revision,reported_delay,delay_arrived_ms);
    PB_EVENT(TRACE_BUFFER_REPORT, playback_game.waiting_report ? playback_game.target : 0, reported_delay);
    printf("DELAY_REPORT received: %d.%0d ms, local seid %d\n", 
        avdtp_subevent_signaling_delay_report_get_delay_100us(packet)/10, avdtp_subevent_signaling_delay_report_get_delay_100us(packet)%10,
        avdtp_subevent_signaling_delay_report_get_local_seid(packet));
}

static void sbc_configuration_received(uint8_t *packet, uint16_t size) {
    aaceld_variable_allowed = false;
    if (size < 18) return;
    if (playback_options.codec && playback_options.codec!=DONGLE_AUDIO_PROFILE_REQUESTED_CODEC_SBC) { playback_encoder_failed(&media_tracker); return; }
    printf("Set configuration and init encoder\n");
    avdtp_media_codec_configuration_sbc_t sbc_configuration;
    sbc_configuration.reconfigure = avdtp_subevent_signaling_media_codec_sbc_configuration_get_reconfigure(packet);
    sbc_configuration.num_channels = avdtp_subevent_signaling_media_codec_sbc_configuration_get_num_channels(packet);
    sbc_configuration.sampling_frequency = avdtp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(packet);
    sbc_configuration.block_length = avdtp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet);
    sbc_configuration.subbands = avdtp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet);
    sbc_configuration.min_bitpool_value = avdtp_subevent_signaling_media_codec_sbc_configuration_get_min_bitpool_value(packet);
    sbc_configuration.max_bitpool_value = avdtp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet);

    avdtp_channel_mode_t channel_mode = (avdtp_channel_mode_t) avdtp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(packet);
    avdtp_sbc_allocation_method_t allocation_method = (avdtp_sbc_allocation_method_t) avdtp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(packet);

    // Map Bluetooth spec definition to SBC Encoder expected input
    sbc_configuration.allocation_method = (btstack_sbc_allocation_method_t)(((uint8_t) allocation_method) - 1);
    switch (channel_mode){
        case AVDTP_CHANNEL_MODE_JOINT_STEREO:
            sbc_configuration.channel_mode = SBC_CHANNEL_MODE_JOINT_STEREO;
            sbc_configuration.num_channels = 2;
            break;
        case AVDTP_CHANNEL_MODE_STEREO:
            sbc_configuration.channel_mode = SBC_CHANNEL_MODE_STEREO;
            sbc_configuration.num_channels = 2;
            break;
        case AVDTP_CHANNEL_MODE_DUAL_CHANNEL:
            sbc_configuration.channel_mode = SBC_CHANNEL_MODE_DUAL_CHANNEL;
            sbc_configuration.num_channels = 2;
            break;
        case AVDTP_CHANNEL_MODE_MONO:
            sbc_configuration.channel_mode = SBC_CHANNEL_MODE_MONO;
            sbc_configuration.num_channels = 1;
            break;
        default:
            sbc_configuration.num_channels = 0;
            break;
    }
    if (!playback_format_supported(sbc_configuration.sampling_frequency, sbc_configuration.num_channels)) {
        playback_encoder_failed(&media_tracker);
        return;
    }
    a2dp_demo_timer_stop(&media_tracker);
    playback_encoder_close();
    dump_sbc_configuration(sbc_configuration);
    current_sample_rate = 48000;
    btstack_sbc_encoder_init(&sbc_encoder_state, SBC_MODE_STANDARD, 
        sbc_configuration.block_length, sbc_configuration.subbands, 
        sbc_configuration.allocation_method, sbc_configuration.sampling_frequency, 
        sbc_configuration.max_bitpool_value,
        sbc_configuration.channel_mode);
    uint32_t audio_bits = sbc_configuration.block_length * sbc_configuration.max_bitpool_value *
        (sbc_configuration.channel_mode == SBC_CHANNEL_MODE_DUAL_CHANNEL ? 2u : 1u);
    if (sbc_configuration.channel_mode == SBC_CHANNEL_MODE_JOINT_STEREO)
        audio_bits += sbc_configuration.subbands;
    sbc_frame_bytes = (uint16_t)(4u + sbc_configuration.subbands + (audio_bits + 7u) / 8u);

    audio_timer_interval = 10;

    audio_slot_queue_configure_with_count(btstack_sbc_encoder_num_audio_frames(), AUDIO_SLOT_COUNT_SBC);

    acc_num_simples = btstack_sbc_encoder_num_audio_frames();
    cur_codec = 1;
    actual_bitrate=0; profile_pending=false;

    avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);
}

static void aac_configuration_received(uint8_t *packet, uint16_t size) {
    aaceld_variable_allowed = false;
    if (size < 18) return;
    if (!a2dp_codec_configuration_aac_offered()) return;
    if (playback_options.codec && playback_options.codec!=DONGLE_AUDIO_PROFILE_REQUESTED_CODEC_AAC) { playback_encoder_failed(&media_tracker); return; }
    uint32_t rate = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_sampling_frequency(packet);
    uint8_t channels = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_num_channels(packet);
    uint8_t object = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_object_type(packet);
    uint32_t bitrate = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_bit_rate(packet);
    uint8_t vbr = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_vbr(packet);
    if (!playback_format_supported(rate, channels) ||
        (object != AVDTP_AAC_MPEG2_LC && object != AVDTP_AAC_MPEG4_LC) ||
        vbr || bitrate < 96000 || bitrate > (uint32_t)a2dp_codec_configuration_maximum_aac_bitrate() ||
        (playback_options.bitrate && playback_options.bitrate!=bitrate)) {
        playback_encoder_failed(&media_tracker);
        return;
    }
    a2dp_demo_timer_stop(&media_tracker);
    playback_encoder_close();
    handleAAC = NULL;
    bool ready = aacEncOpen(&handleAAC, 0x01, channels) == AACENC_OK;
    const struct { AACENC_PARAM key; UINT value; } params[] = {
        {AACENC_AOT, AOT_AAC_LC}, {AACENC_BITRATE, bitrate},
        {AACENC_PEAK_BITRATE, bitrate},
        {AACENC_SAMPLERATE, rate}, {AACENC_CHANNELMODE, MODE_2},
        {AACENC_BITRATEMODE, 0}, {AACENC_AFTERBURNER, 0},
        {AACENC_TRANSMUX, TT_MP4_LATM_MCP1},
        {AACENC_HEADER_PERIOD, 1}, {AACENC_AUDIOMUXVER, 1}
    };
    for (size_t i = 0; ready && i < sizeof(params) / sizeof(params[0]); ++i) {
        ready = aacEncoder_SetParam(handleAAC, params[i].key, params[i].value) == AACENC_OK;
    }
    if (ready) ready = aacEncEncode(handleAAC, NULL, NULL, NULL, NULL) == AACENC_OK &&
                       aacEncInfo(handleAAC, &aacinf) == AACENC_OK;
    uint16_t frame_samples = ready ? playback_aac_frame_samples(rate, aacinf.inputChannels,
                                                               aacinf.frameLength, false) : 0;
    if (frame_samples == 0) {
        playback_encoder_close();
        handleAAC = NULL;
        playback_encoder_failed(&media_tracker);
        return;
    }
    acc_num_simples = frame_samples;
    current_sample_rate = rate;
    audio_timer_interval = aac_audio_timer_interval;
    audio_slot_queue_configure_with_count(acc_num_simples, AUDIO_SLOT_COUNT_AAC);
    cur_codec = 2;
    actual_bitrate=bitrate; profile_pending=false;
    avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);
}

static void vendor_codec_configuration_received(uint8_t *packet, uint16_t size) {
    uint32_t vendor_id;
    uint16_t codec_id;
    if (size < 19) return;
    printf("Received other configuration\n");
    uint8_t *codec_info = (uint8_t *) a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information(packet);
    uint16_t config_len = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information_len(packet);
    if (config_len < 6 || codec_info + config_len > packet + size) return;
    vendor_id = get_vendor_id(codec_info);
    codec_id = get_codec_id(codec_info);

    // Apple AAC-ELD
    if (vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && codec_id == A2DP_APPLE_CODEC_AAC_ELD) {
#if AIRPODS_USB_ELD_RTP_RESTART
        retained_usb.media_cid = 0;
#endif
        aaceld_variable_allowed = false;
        printf("A2DP Source: Received Apple AAC-ELD configuration!\n");
        printf("  raw config bytes: ");
        uint16_t config_info_len = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information_len(packet);
        for (int k = 0; k < config_info_len; k++) {
            printf("%02x ", codec_info[k]);
        }
        printf("\n");

        if (!playback_options_eld_configuration(codec_info, config_info_len,playback_options) ||
            !playback_eld_peer_configuration(
                a2dp_subevent_signaling_media_codec_other_configuration_get_local_seid(packet),
                a2dp_subevent_signaling_media_codec_other_configuration_get_remote_seid(packet),
                codec_info, config_info_len)) {
            printf("Unsupported AAC-ELD configuration\n");
            aacp_disconnect();
            a2dp_source_disconnect(media_tracker.avdtp_cid);
            return;
        }
        a2dp_demo_timer_stop(&media_tracker);
        playback_eld_bind_configuration(
            a2dp_subevent_signaling_media_codec_other_configuration_get_local_seid(packet),
            a2dp_subevent_signaling_media_codec_other_configuration_get_remote_seid(packet));
        aaceld_variable_allowed = playback_eld_variable(codec_info);
        aaceld_bitrate = playback_options_eld_rate(codec_info, config_info_len, playback_options);
        playback_bitrate_reset(&playback_bitrate, aaceld_bitrate, playback_options.rate_mode != 0);
        if (!aaceld_encoder_init()) {
            printf("AAC-ELD encoder initialization failed\n");
            aacp_disconnect();
            a2dp_source_disconnect(media_tracker.avdtp_cid);
            return;
        }

        current_sample_rate = 48000;
        acc_num_simples = aacinf.frameLength;  // use actual frame size from encoder
        audio_timer_interval = 10;

        printf("AAC-ELD acc_num_simples=%d\n", acc_num_simples);

        audio_slot_queue_configure_with_count(acc_num_simples, AUDIO_SLOT_COUNT_ELD);

        cur_codec = 4;  // new codec ID for AAC-ELD
        actual_bitrate=aaceld_bitrate; profile_pending=false;

        avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);
    }
    else
    {
        printf("Config not handled: vendor=0x%08lx codec=0x%04x\n", (unsigned long)vendor_id, codec_id);
    }
}

static uint8_t playback_restart_source(void) {
    if (cur_codec != 4 || !a2dp_is_connected_flag || !finish_scan_avdtp_codec ||
        !aacp_audio_owned() || !aacp_secure_control_peer(cur_active_device) || playback_released ||
        profile_pending || a2dp_connect_pending || playback_claim.active || mic_prepare_open ||
        mic_recovery_pending || usb_mic_requested() || aacp_mic_requested() || aacp_mic_active() ||
        call_opened || call_active || phone_call_active()) return 0;
    if (is_usb_streaming && !phone_opened && !phone_active) return 1;
    return !is_usb_streaming && phone_opened && phone_active ? 2 : 0;
}

static void playback_game_suspended(void) {
    if ((!media_tracker.streaming && !suspend_recovery_pending) || playback_released ||
        !aacp_audio_owned() || playback_game.handoff == GAME_HANDOFF_VERIFY_RESTART)
        return;
    // A real media stop, including Restart Audio, permits retrying a failed
    // normal write on either source. Control reconnects alone do not.
    bool usb_game = (playback_game.requested || playback_game.low_sent) && !phone_opened && !phone_active;
    bool recheck = (usb_game || playback_game.restore_failed) &&
        !call_opened && !call_active && !aacp_mic_requested() && !aacp_mic_active();
    if (!recheck && !playback_game.waiting_tx && !playback_game.waiting_report) return;
    // The buds can retain their target, but the old stream's delay report is no longer proof.
    if (playback_game.waiting_tx) aacp_receive_buffer_cancel();
    playback_game_retire_target(&playback_game);
}

static bool playback_restart_transport_current(void) {
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    return cur_codec == 4 && a2dp_is_connected_flag && finish_scan_avdtp_codec && peer &&
        !memcmp(peer, manual_restart.peer, 6) && !memcmp(cur_active_device, manual_restart.peer, 6) &&
        media_tracker.avdtp_cid == manual_restart.cid && media_tracker.local_seid == manual_restart.seid &&
        sc.local_stream_endpoint && sc.local_stream_endpoint->l2cap_media_cid == manual_restart.media_cid;
}

static bool playback_restart_current(void) {
    return playback_restart_transport_current() && playback_restart_source() == manual_restart.source &&
        aacp_control_session() == manual_restart.session &&
        usb_mic_request_generation() == manual_restart.mic_generation &&
        aacp_audio_ownership_epoch() == manual_restart.ownership &&
        atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed) == manual_restart.encoder_epoch;
}

static bool playback_restart_endpoint_idle(void) {
    return playback_idle_phase == PLAYBACK_RUNNING && sc.local_stream_endpoint &&
        sc.local_stream_endpoint->l2cap_media_cid && media_tracker.avdtp_cid && media_tracker.local_seid &&
        !sc.local_stream_endpoint->start_stream && !sc.local_stream_endpoint->suspend_stream &&
        sc.local_stream_endpoint->initiator_config_state == AVDTP_INITIATOR_STREAM_CONFIG_IDLE;
}

// Unlike USB, relay cannot enter Game Mode on an already running sender.
// Only the current, locally suspended channel may prepare its targets here.
static bool playback_restart_preparing_relay(uint32_t now) {
    return manual_restart.prepare_relay_game && manual_restart.phase==RESTART_START &&
        (uint32_t)(now-manual_restart.since)<RESTART_RELAY_GAME_MS &&
        !manual_restart.awaiting && !media_tracker.streaming && playback_restart_current() &&
        sc.local_stream_endpoint->state==AVDTP_STREAM_ENDPOINT_OPENED;
}

static void playback_restart_prepare_start(void) {
    manual_restart.phase=RESTART_START;
    manual_restart.prepare_relay_game=manual_restart.source==2 && playback_game.requested &&
        playback_game_eligible() && playback_game.phase!=GAME_CONFIRMED && !playback_game.failed;
}

static void playback_restart_begin(uint32_t id, uint8_t source, uint32_t now, bool retry) {
    manual_restart.id = id;
    manual_restart.source = source;
    manual_restart.session = aacp_control_session();
    manual_restart.ownership = aacp_audio_ownership_epoch();
    manual_restart.mic_generation = usb_mic_request_generation();
    manual_restart.encoder_epoch = atomic_load_explicit(&encoder_job.epoch, memory_order_relaxed);
    manual_restart.cid = media_tracker.avdtp_cid;
    manual_restart.seid = media_tracker.local_seid;
    manual_restart.media_cid = sc.local_stream_endpoint->l2cap_media_cid;
    memcpy(manual_restart.peer, cur_active_device, 6);
    manual_restart.program = false;
    manual_restart.retry = retry;
    // A late Start can reopen the endpoint while our sender is still stopped.
    manual_restart.stopped = retry;
    manual_restart.peer_signal = 0;
    manual_restart.reconciling = false;
    manual_restart.since = now;
    manual_restart.prepare_relay_game = false;
    manual_restart.start_observation = 0;
    manual_restart.phase = RESTART_SUSPEND;
    if (!id && source == 1) PB_EVENT(TRACE_USB_RECOVERY_STAGE, USB_RECOVERY_BEGIN, 0);
    if (retry) playback_restart_prepare_start();
    manual_restart.awaiting = retry ? 0 : AVDTP_SI_SUSPEND;
    if (!playback_restart_current() || (!retry && avdtp_source_suspend(manual_restart.cid, manual_restart.seid) != ERROR_CODE_SUCCESS)) {
        manual_restart.phase = RESTART_UNCONFIRMED;
        manual_restart.awaiting = 0;
    }
}

static void playback_repair_queue_snapshot(bool returned) {
    uint32_t slots, age_ms;
    if (!bt_hci_playback_queue(&slots, &age_ms)) return;
    PB_EVENT(TRACE_USB_RADIO_QUEUE,slots,age_ms);
    hci_transport_cyw43_stats_t bus;
    bt_hci_radio_diagnostics_t link;
    if (!bt_hci_radio_diagnostics(&link)) return;
    hci_transport_cyw43_get_stats(&bus);
    uint32_t age=bus.pending_ms<0x3fffu ? bus.pending_ms : 0x3fffu;
    PB_EVENT(TRACE_USB_RADIO_BUS,(bus.blocked&0xffffu) | (age<<16) |
        ((uint32_t)bus.pending<<30) | ((uint32_t)returned<<31),
        (bus.committed&0xffffu) | (link.flush_events<<16));
}

static bool playback_restart_automatic(void) {
    if (playback_restart_source() != 1 || !playback_restart_endpoint_idle() ||
        sc.local_stream_endpoint->state != AVDTP_STREAM_ENDPOINT_STREAMING || !handleAAC)
        return false;
    // Sample BTstack before Suspend can take a slot or the shared transmit buffer.
    playback_repair_queue_snapshot(false);
    // Zero identifies an internal restart and is never a host request ID.
    playback_restart_begin(0, 1, btstack_run_loop_get_time_ms(), false);
    return true;
}

static void playback_restart_validate(uint32_t now) {
    if (!playback_restart_pending()) return;
    // Allow two fresh report windows and the 500 ms settle, with one
    // absolute deadline below the host's ten-second request timeout.
    uint32_t deadline=manual_restart.prepare_relay_game ? RESTART_RELAY_GAME_MS : PLAYBACK_TRANSITION_MS;
    if (!playback_restart_current()) manual_restart.phase = RESTART_CANCELLED;
    else if (now - manual_restart.since >= deadline) manual_restart.phase = RESTART_UNCONFIRMED;
}

static void playback_restart_stage(unsigned stage) {
    if (!manual_restart.id && manual_restart.source == 1)
        PB_EVENT(TRACE_USB_RECOVERY_STAGE,stage,btstack_run_loop_get_time_ms()-manual_restart.since);
}

static void playback_restart_start_sender(void) {
    playback_restart_stage(USB_RECOVERY_STARTED);
    playback_idle_phase = PLAYBACK_STARTING;
    manual_restart.phase = RESTART_PRIMING;
    ++manual_restart.encoder_epoch;
    is_streaming = a2dp_demo_timer_start(&media_tracker);
    if (is_streaming) {
        manual_restart.stopped = false;
        playback_peer_suspended = false;
        set_led_mode_on();
    } else {
        playback_idle_reset();
        manual_restart.phase = RESTART_UNCONFIRMED;
    }
}

// A Start accepted on the old input leaves BTstack STREAMING. A second Start
// would be dropped, so finish a local Suspend before admitting fresh demand.
static void playback_restart_reconcile_start(void) {
    bool peer_paused = playback_peer_suspended;
    a2dp_demo_timer_stop(&media_tracker);
    playback_peer_suspended = peer_paused;
    manual_restart.stopped = false;
    manual_restart.reconciling = true;
    manual_restart.awaiting = AVDTP_SI_SUSPEND;
    manual_restart.since = btstack_run_loop_get_time_ms();
    playback_idle_phase = PLAYBACK_SUSPENDING;
    playback_idle_transition_since = manual_restart.since;
    if (avdtp_source_suspend(media_tracker.avdtp_cid, media_tracker.local_seid) != ERROR_CODE_SUCCESS) {
        playback_restart_channel_changed();
        playback_encoder_failed(&media_tracker);
    }
}

static bool playback_restart_signal(uint8_t signal, bool local, bool accepted);

static bool playback_restart_poll(uint32_t now) {
    // A crossed peer command can finish the transition before the local
    // grant or response. BTstack then consumes our request without a second
    // callback. Keep the peer's pause revision or running sender intact.
    if (manual_restart.awaiting && manual_restart.peer_signal == manual_restart.awaiting &&
        playback_restart_transport_current()) {
        bool start = manual_restart.awaiting == AVDTP_SI_START;
        if (!sc.local_stream_endpoint->start_stream && !sc.local_stream_endpoint->suspend_stream &&
            sc.local_stream_endpoint->initiator_config_state == AVDTP_INITIATOR_STREAM_CONFIG_IDLE &&
            sc.local_stream_endpoint->state == (start ? AVDTP_STREAM_ENDPOINT_STREAMING : AVDTP_STREAM_ENDPOINT_OPENED)) {
            manual_restart.awaiting = 0;
            manual_restart.reconciling = false;
            manual_restart.stopped = false;
        } else {
            uint32_t deadline = start && manual_restart.prepare_relay_game ? RESTART_RELAY_GAME_MS : PLAYBACK_TRANSITION_MS;
            if (now - manual_restart.since >= deadline) {
                playback_restart_channel_changed();
                playback_encoder_failed(&media_tracker);
            }
            return true;
        }
    }
    if (manual_restart.reconciling) {
        if (!playback_restart_transport_current()) {
            if (playback_idle_phase == PLAYBACK_SUSPENDING && playback_idle_transition_since == manual_restart.since) {
                playback_idle_phase = PLAYBACK_RUNNING; // Retire only this transport's cleanup deadline.
                playback_peer_suspended = false;
            }
            playback_restart_channel_changed();
        }
        else if (now - manual_restart.since >= PLAYBACK_TRANSITION_MS) {
            playback_restart_channel_changed();
            playback_encoder_failed(&media_tracker);
            return true;
        } else return true; // Await the local stop even if a peer signal also arrived.
    }
    playback_restart_validate(now);
    if (manual_restart.awaiting == AVDTP_SI_SUSPEND &&
        (manual_restart.phase == RESTART_CANCELLED || manual_restart.phase == RESTART_UNCONFIRMED)) {
        // Cancelling the logical restart cannot cancel a queued local Suspend.
        // Keep its deadline until its ACK or a real transport replacement.
        if (!playback_restart_transport_current()) {
            playback_restart_channel_changed();
            return false;
        }
        if ((uint32_t)(now-manual_restart.since) >= PLAYBACK_TRANSITION_MS) {
            playback_restart_channel_changed();
            playback_encoder_failed(&media_tracker);
        }
        return true;
    }
    if (manual_restart.phase == RESTART_UNCONFIRMED && manual_restart.stopped && !playback_restart_current())
        manual_restart.phase = RESTART_CANCELLED;
    if (manual_restart.phase == RESTART_CANCELLED && manual_restart.stopped) {
        if (manual_restart.awaiting == AVDTP_SI_START && playback_restart_transport_current()) {
            // A USB reopen cannot authorize a second Start over this one.
            // Keep the original deadline even when control changes again.
            uint32_t deadline = manual_restart.prepare_relay_game ? RESTART_RELAY_GAME_MS : PLAYBACK_TRANSITION_MS;
            if (now - manual_restart.since >= deadline) {
                playback_restart_channel_changed();
                if (!playback_park_unowned_open(false)) playback_encoder_failed(&media_tracker);
            }
            return true;
        }
        if (!manual_restart.peer_signal && !media_tracker.streaming && playback_restart_transport_current()) {
            // The input can also change after a late Start ACK but before retry.
            if (sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_STREAMING) {
                playback_restart_reconcile_start();
                return true;
            }
            // A rejected or cancelled local Start must not create a peer pause.
            if (playback_idle_phase == PLAYBACK_RUNNING && sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_OPENED) {
                if (playback_encoder_busy()) return true;
                playback_peer_suspended = false;
                playback_idle_phase = PLAYBACK_SUSPENDED;
            }
        }
        manual_restart.stopped = false;
        return true; // Recheck current ownership and input demand on the next idle poll.
    }
    if (manual_restart.phase == RESTART_START && !manual_restart.awaiting && !playback_encoder_busy()) {
        if (playback_restart_preparing_relay(now) && !playback_game.restore_failed) {
            // A failed low write still needs its normal restore. After a
            // terminal failure keep playback available and report GAME_FAILED.
            if (playback_game.changed ? playback_game.phase!=GAME_CONFIRMED :
                (playback_game.requested && !playback_game.failed)) return true;
        }
        if (sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_OPENED)
            playback_restart_stage(USB_RECOVERY_RESET);
        // A late local Start can have reopened BTstack after our deadline. Its encoder was already reset.
        if (manual_restart.retry && sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_STREAMING && handleAAC)
            playback_restart_start_sender();
        else if (sc.local_stream_endpoint->state != AVDTP_STREAM_ENDPOINT_OPENED || !aaceld_encoder_init())
            manual_restart.phase = RESTART_UNCONFIRMED;
        else if (!playback_restart_current()) manual_restart.phase = RESTART_CANCELLED;
        else {
            manual_restart.awaiting = AVDTP_SI_START;
            playback_restart_stage(USB_RECOVERY_START_REQUEST);
            if (playback_request_start() != ERROR_CODE_SUCCESS)
                (void)playback_restart_signal(AVDTP_SI_START, true, false);
        }
    }
    // BTstack clears start_stream when the signaling channel gets its grant.
    // An unreserved buffer is an upper bound on the local write. A fast
    // ACCEPT can beat either observation. Never hold the sender to sample it.
    if (manual_restart.phase == RESTART_START && !manual_restart.id && manual_restart.source == 1 &&
        manual_restart.awaiting == AVDTP_SI_START && !manual_restart.peer_signal &&
        manual_restart.start_observation < 2 && sc.local_stream_endpoint &&
        !sc.local_stream_endpoint->start_stream &&
        sc.local_stream_endpoint->initiator_config_state == AVDTP_INITIATOR_W4_ANSWER) {
        if (!manual_restart.start_observation) {
            playback_restart_stage(USB_RECOVERY_START_DISPATCH);
            manual_restart.start_observation = 1;
        }
        if (!hci_is_packet_buffer_reserved()) {
            playback_restart_stage(USB_RECOVERY_BUFFER_FREE);
            manual_restart.start_observation = 2;
        }
    }
    if (!manual_restart.id && manual_restart.phase == RESTART_UNCONFIRMED) {
        bool current = playback_restart_current();
        playback_restart_channel_changed();
        manual_restart.phase = RESTART_CANCELLED;
        if (current) {
            playback_encoder_failed(&media_tracker);
            return true;
        }
    }
    return playback_restart_pending();
}

static void playback_restart_program_sent(bool warm) {
    playback_restart_validate(btstack_run_loop_get_time_ms());
    if (manual_restart.phase == RESTART_PRIMING && warm && manual_restart.program) {
        playback_restart_stage(USB_RECOVERY_PROGRAM);
        manual_restart.phase = RESTART_SUBMITTED;
    }
}

static bool playback_restart_signal(uint8_t signal, bool local, bool accepted) {
    if (!local && accepted) {
        manual_restart.stopped = false;
        manual_restart.peer_signal = signal;
    }
    if (!playback_restart_pending() && !manual_restart.awaiting) return false;
    if (!local) {
        if (playback_restart_pending()) manual_restart.phase = RESTART_CANCELLED;
        if (accepted && signal == AVDTP_SI_SUSPEND && manual_restart.reconciling)
            playback_idle_phase = PLAYBACK_RUNNING; // Preserve this as a peer pause below.
        return false; // The peer still owns its unsolicited pause or start.
    }
    if (signal != manual_restart.awaiting) return playback_restart_pending();
    manual_restart.awaiting = 0;
    playback_restart_validate(btstack_run_loop_get_time_ms());
    if (manual_restart.phase == RESTART_UNCONFIRMED && !playback_restart_current())
        manual_restart.phase = RESTART_CANCELLED;
    bool transport_current = playback_restart_transport_current();
    // Undo the pre-Start priority request only if the same channel is still stopped.
    if (!accepted && signal == AVDTP_SI_START && transport_current && !media_tracker.streaming &&
        sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_OPENED)
        bt_hci_priority_transition(PRIORITY_SUSPEND);
    if (!accepted && manual_restart.reconciling) {
        playback_restart_channel_changed();
        if (transport_current) playback_encoder_failed(&media_tracker);
        return true;
    }
    if (accepted && signal == AVDTP_SI_START && manual_restart.phase == RESTART_CANCELLED && transport_current) {
        // A newer peer Start may already have established a valid current sender.
        if (manual_restart.peer_signal == AVDTP_SI_START && media_tracker.streaming) return true;
        playback_restart_reconcile_start();
        return true;
    }
    bool late_stop = accepted && signal == AVDTP_SI_SUSPEND && manual_restart.phase == RESTART_UNCONFIRMED &&
        playback_restart_current();
    bool cancelled_stop = accepted && signal == AVDTP_SI_SUSPEND && manual_restart.phase == RESTART_CANCELLED &&
        (!manual_restart.peer_signal || manual_restart.reconciling) && transport_current;
    if (!playback_restart_pending() && !late_stop && !cancelled_stop) return !accepted || signal == AVDTP_SI_START;
    if (!accepted) {
        manual_restart.phase = RESTART_UNCONFIRMED;
        return true;
    }
    if (signal == AVDTP_SI_SUSPEND) {
        if (manual_restart.phase == RESTART_SUSPEND) playback_restart_stage(USB_RECOVERY_SUSPENDED);
        bool peer_paused = playback_peer_suspended;
        playback_bitrate_suspend();
        playback_game_suspended();
        bt_hci_priority_transition(PRIORITY_SUSPEND);
        a2dp_demo_timer_stop(&media_tracker);
        if (cancelled_stop) {
            // New input or ownership invalidated the old restart, but its local stop
            // still reached this transport. Let current idle policy authorize a fresh
            // Start; do not make a resumed USB input wait for another endpoint edge.
            manual_restart.stopped = false;
            manual_restart.reconciling = false;
            if (manual_restart.peer_signal == AVDTP_SI_SUSPEND) {
                playback_peer_suspended = true;
                if (!peer_paused) {
                    critical_section_enter_blocking(&playback_pcm_lock);
                    playback_peer_suspend_revision = usb_playback_revision;
                    critical_section_exit(&playback_pcm_lock);
                }
            } else playback_idle_phase = PLAYBACK_SUSPENDED;
            return true;
        }
        ++manual_restart.encoder_epoch; // Only the invalidation performed by our own stop is allowed.
        manual_restart.stopped = true;
        playback_peer_suspended = true;
        critical_section_enter_blocking(&playback_pcm_lock);
        playback_peer_suspend_revision = usb_playback_revision;
        critical_section_exit(&playback_pcm_lock);
        if (!late_stop) playback_restart_prepare_start();
    } else playback_restart_start_sender();
    return true;
}

uint8_t dongle_playback_restart_audio(bool start, uint32_t request_id, uint8_t out[8]) {
    if (!request_id || !out) return DONGLE_MALFORMED;
    uint32_t now = btstack_run_loop_get_time_ms();
    playback_restart_validate(now);
    if (request_id != manual_restart.id) {
        if (!start) return DONGLE_STALE;
        if (playback_restart_pending()) return DONGLE_BUSY;
        uint8_t source = playback_restart_source();
        if (!source || !playback_restart_endpoint_idle() ||
            playback_adjust_busy(&playback_adjust) || suspend_recovery_pending || phone_output_recovery ||
            playback_game.waiting_tx || playback_game.waiting_report || playback_game.restore_admitting)
            return DONGLE_BUSY;
        if (source == 1) {
            uint32_t stamp = atomic_load_explicit(&usb_program_stamp, memory_order_acquire);
            if (!stamp || btstack_run_loop_get_time_ms() - (stamp - 1u) >= 150u) return DONGLE_BUSY;
        }
        bool retry = !media_tracker.streaming && manual_restart.stopped && !manual_restart.retry &&
            manual_restart.phase == RESTART_UNCONFIRMED &&
            now - manual_restart.since < RESTART_RETRY_WINDOW_MS && playback_restart_current() &&
            (sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_OPENED ||
             sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_STREAMING);
        // After our own Suspend, USB needs a warm sender before it can restore 150 ms.
        if (playback_game.phase == GAME_RESTORING && !playback_game.restore_failed &&
            !(retry && source == 1 && playback_game.repairing_receiver)) return DONGLE_BUSY;
        if (!retry && (!media_tracker.streaming || sc.local_stream_endpoint->state != AVDTP_STREAM_ENDPOINT_STREAMING ||
            !playback_pcm_warm() || !handleAAC || (source == 2 && !phone_buffer_started))) return DONGLE_BUSY;
        playback_restart_begin(request_id, source, now, retry);
    }
    out[0] = 1;
    out[1] = manual_restart.phase;
    out[2] = manual_restart.source;
    out[3] = 0;
    dongle_put32(out + 4, request_id);
    return DONGLE_ACCEPTED;
}

static void signaling_command_accepted(uint8_t *packet, uint16_t size) {
    uint8_t signal_identifier;
    if (size < 8) return;
    if (avdtp_subevent_signaling_accept_get_avdtp_cid(packet) != media_tracker.avdtp_cid) return;
    signal_identifier = avdtp_subevent_signaling_accept_get_signal_identifier(packet);
    if (is_cmd_triggered_localy){
        is_cmd_triggered_localy = 0;
        printf("AVDTP Source command accepted\n");
    }

    switch (signal_identifier){
        case AVDTP_SI_ACCEPT_START:
            if (avdtp_subevent_signaling_accept_get_local_seid(packet) == media_tracker.local_seid) {
                if (!passive_start_ready(btstack_run_loop_get_time_ms())) {
                    avdtp_start_stream_reject(media_tracker.avdtp_cid,media_tracker.local_seid);
                    break;
                }
                bt_hci_priority_transition(PRIORITY_START);
                avdtp_start_stream_accept(media_tracker.avdtp_cid, media_tracker.local_seid);
            }
            break;
        case AVDTP_SI_OPEN:
            break;
        case AVDTP_SI_SET_CONFIGURATION:
            break;
        case  AVDTP_SI_START:
            if (avdtp_subevent_signaling_accept_get_local_seid(packet) != media_tracker.local_seid) break;
            if (avdtp_subevent_signaling_accept_get_is_initiator(packet)) owned_start.media_cid = 0;
            else if (owned_start.media_cid && playback_idle_phase == PLAYBACK_STARTING)
                owned_start.peer_started = true;
#if AIRPODS_USB_ELD_RTP_RESTART
            retained_usb.started = true;
#endif
            if (playback_restart_signal(AVDTP_SI_START, avdtp_subevent_signaling_accept_get_is_initiator(packet), true)) break;
            if (encoder_job.deferred_size) break;
            if (playback_claim.active) {
                uint32_t now = btstack_run_loop_get_time_ms();
                if (playback_idle_phase == PLAYBACK_STARTING && playback_claim_current() &&
                    (uint32_t)(now - playback_idle_transition_since) < PLAYBACK_TRANSITION_MS)
                    playback_idle_phase = PLAYBACK_CLAIMING;
                else playback_claim_suspend(now);
                break;
            }
            if (profile_pending || a2dp_connect_pending || !finish_scan_avdtp_codec) break;
            if (!aacp_audio_owned() || !passive_start_ready(btstack_run_loop_get_time_ms())) {
                a2dp_demo_timer_stop(&media_tracker);
                playback_idle_phase = PLAYBACK_SUSPENDING;
                playback_idle_transition_since = btstack_run_loop_get_time_ms();
                if (avdtp_source_suspend(media_tracker.avdtp_cid, media_tracker.local_seid) != ERROR_CODE_SUCCESS)
                    playback_encoder_failed(&media_tracker);
                break;
            }
            // A second Start on the running channel must not re-prime or clear queued audio.
            if (media_tracker.streaming && is_streaming) break;
            printf("Stream started.\n");
            if (finish_scan_avdtp_codec){
                bool mic_repaired=mic_recovery_pending && mic_recovery_started &&
                    mic_recovery_cid==media_tracker.avdtp_cid &&
                    playback_idle_phase==PLAYBACK_STARTING;
                is_streaming = a2dp_demo_timer_start(&media_tracker);
                if (is_streaming) {
                    reconnect_auto_intent=false;
                    set_led_mode_on();
                    if (mic_repaired) {
                        mic_recovery_pending=mic_recovery_started=false;
                        if (++mic_recovery_revision==0) ++mic_recovery_revision;
                    }
                }
            }
            break;
        case AVDTP_SI_SUSPEND: {
            if (avdtp_subevent_signaling_accept_get_local_seid(packet) != media_tracker.local_seid) break;
#if AIRPODS_USB_ELD_RTP_RESTART
            retained_usb.started = false;
            retained_usb.cid = media_tracker.avdtp_cid;
            retained_usb.seid = media_tracker.local_seid;
            retained_usb.media_cid = cur_codec == 4 && !phone_opened && !phone_active &&
                !call_opened && !call_active && !usb_mic_requested() && !aacp_mic_active() &&
                !aacp_mic_requested() && sc.local_stream_endpoint &&
                sc.local_stream_endpoint->state == AVDTP_STREAM_ENDPOINT_OPENED ?
                sc.local_stream_endpoint->l2cap_media_cid : 0;
#endif
            if (playback_restart_signal(AVDTP_SI_SUSPEND, avdtp_subevent_signaling_accept_get_is_initiator(packet), true)) break;
            playback_game_suspended();
            bt_hci_priority_transition(PRIORITY_SUSPEND);
            bool idle = playback_idle_phase == PLAYBACK_SUSPENDING;
            bool recover = suspend_recovery_pending;
            bool reset = recovery_reset_encoder;
            bool keep_phone = bridge_phone_recovering();
            if (!idle && !recover && !shared_pause.media_cid &&
                !avdtp_subevent_signaling_accept_get_is_initiator(packet)) {
                playback_note_shared_pause(true, false);
            } else if (!idle && shared_pause.media_cid) {
                if (!recover && !shared_pause.parked && media_tracker.streaming &&
                    !avdtp_subevent_signaling_accept_get_is_initiator(packet) && playback_shared_pause_current() &&
                    btstack_run_loop_get_time_ms() - shared_pause.since < 2000u)
                    shared_pause.parked = true;
                else shared_pause.media_cid = 0; // A later peer stop supersedes the first.
            }
            critical_section_enter_blocking(&playback_pcm_lock);
            uint32_t usb_revision = usb_playback_revision;
            critical_section_exit(&playback_pcm_lock);
            a2dp_demo_timer_stop(&media_tracker);
            if (idle) playback_idle_phase = PLAYBACK_SUSPENDED;
            else if (recover) {
                phone_output_recovery = keep_phone;
                if (reset && !aaceld_encoder_init()) {
                    phone_output_recovery = false;
                    aacp_disconnect();
                    a2dp_source_disconnect(media_tracker.avdtp_cid);
                    break;
                }
                playback_idle_phase=PLAYBACK_STARTING;
                playback_idle_transition_since=btstack_run_loop_get_time_ms();
                if (playback_request_start() != ERROR_CODE_SUCCESS) {
                    phone_output_recovery = false;
                    aacp_disconnect();
                    a2dp_source_disconnect(media_tracker.avdtp_cid);
                }
            }
            else {
                playback_peer_suspended = true;
                playback_peer_suspend_revision = usb_revision;
            }
            break;
        }
        case AVDTP_SI_ABORT:
        case AVDTP_SI_CLOSE:
            if (avdtp_subevent_signaling_accept_get_local_seid(packet) != media_tracker.local_seid) break;
            playback_restart_channel_changed();
            bt_hci_priority_transition(PRIORITY_CLOSE);
            printf("Stream released.\n");
            a2dp_demo_timer_stop(&media_tracker);
            break;
        default:
            break;
    }
}

static void signaling_command_rejected(uint8_t *packet, uint16_t size) {
    uint8_t signal_identifier;
    if (size != 8 || !a2dp_is_connected_flag || !media_tracker.avdtp_cid ||
        avdtp_subevent_signaling_reject_get_is_initiator(packet) != 1 ||
        memcmp(cur_active_device, (const uint8_t *)get_device_addr(), 6)) return;
    if (avdtp_subevent_signaling_reject_get_avdtp_cid(packet) != media_tracker.avdtp_cid) return;
    signal_identifier = avdtp_subevent_signaling_reject_get_signal_identifier(packet);
    bool connection_query = signal_identifier == AVDTP_SI_DISCOVER ||
        signal_identifier == AVDTP_SI_GET_CAPABILITIES || signal_identifier == AVDTP_SI_GET_ALL_CAPABILITIES;
    if (!connection_query &&
        avdtp_subevent_signaling_reject_get_local_seid(packet) != media_tracker.local_seid) return;
    if (signal_identifier==AVDTP_SI_START || signal_identifier==AVDTP_SI_SUSPEND) {
        if (playback_restart_signal(signal_identifier, true, false)) return;
        aacp_route_avdtp_event(5,signal_identifier);
        if (signal_identifier == AVDTP_SI_SUSPEND && playback_shared_pause_refused()) return;
        if (playback_park_unowned_open(signal_identifier == AVDTP_SI_START)) return;
    }
    if (connection_query || signal_identifier == AVDTP_SI_SET_CONFIGURATION ||
        signal_identifier == AVDTP_SI_OPEN || signal_identifier == AVDTP_SI_SUSPEND ||
        signal_identifier == AVDTP_SI_START)
        playback_encoder_failed(&media_tracker);
}

static void media_connection_released(uint8_t *packet, uint16_t size) {
    if (size != 6 || !a2dp_is_connected_flag || !media_tracker.avdtp_cid ||
        avdtp_subevent_streaming_connection_released_get_local_seid(packet) != media_tracker.local_seid ||
        memcmp(cur_active_device, (const uint8_t *)get_device_addr(), 6)) return;
    if (avdtp_subevent_streaming_connection_released_get_avdtp_cid(packet) != media_tracker.avdtp_cid) return;
    bt_hci_priority_transition(PRIORITY_CLOSE);
    l2cap_set_flushable_local_cid(0);
    // Media Close resets the SDK endpoint; a live signaling link alone cannot restart it.
    playback_restart_channel_changed();
    aacp_route_avdtp_event(6,0);
    playback_encoder_failed(&media_tracker);
    printf("Streaming connection released.\n");
}

static void signaling_connection_released(uint8_t *packet, uint16_t size) {
    UNUSED(size);
    if (avdtp_subevent_signaling_connection_released_get_avdtp_cid(packet) != media_tracker.avdtp_cid) return;
    aacp_route_avdtp_event(2,0);
    playback_restart_channel_changed();
    bt_hci_priority_transition(PRIORITY_CLOSE);
    aaceld_variable_allowed = false;
    avrcp_reconnect_reset();
    mic_prepare_open=mic_recovery_pending=mic_recovery_started=false;
    a2dp_demo_timer_stop(&media_tracker);
    aacp_media_disconnected();
    l2cap_set_flushable_local_cid(0);
    audio_slot_queue_init();
    playback_encoder_close();
    a2dp_connect_pending = false;
    media_tracker.avdtp_cid = 0;
    media_tracker.local_seid = 0;
    media_tracker.remote_seid = 0;
    allow_switch_slot = true;
    finish_scan_avdtp_codec = false;
    a2dp_is_connected_flag = false;
    cur_codec=0; actual_bitrate=0; reported_delay=UINT16_MAX; delay_revision=0;
    cur_capability = 0;
    set_led_mode_off();
    a2dp_codec_configuration_released();
    printf("Signaling connection released.\n");
}

static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    if (packet_type != HCI_EVENT_PACKET || size < 3 || packet[1] + 2u != size) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_AVDTP_META) return;
    if (packet[2] != AVDTP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED &&
        (size < 5 || little_endian_read_16(packet, 3) != media_tracker.avdtp_cid)) return;
    if ((packet[2] == AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION ||
         packet[2] == AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CONFIGURATION ||
         packet[2] == AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION) &&
        playback_encoder_defer_configuration(packet, size)) return;
    UNUSED(channel);
    UNUSED(size);

    //printf("Current packet event is 0x%02x\n", packet[2]);
    if (a2dp_codec_configuration_discovery_event(packet, size)) return;

    switch (packet[2]){
        case AVDTP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
            signaling_connection_established(packet, size);
            break;
        case AVDTP_SUBEVENT_STREAMING_CONNECTION_ESTABLISHED:
            media_connection_established(packet, size);
            break;
        case AVDTP_SUBEVENT_SIGNALING_DELAY_REPORT:
            delay_report_received(packet, size);
            break;
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
            sbc_configuration_received(packet, size);
            break;
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CONFIGURATION:
            aac_configuration_received(packet, size);
            break;
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AUDIO_CONFIGURATION:
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_ATRAC_CONFIGURATION:
            // TODO: handle other configuration event
            printf("MPEG audio/ATRAC configuration not supported\n");
            break;
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION:
            vendor_codec_configuration_received(packet, size);
            break;
        case AVDTP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
            if (avdtp_subevent_streaming_can_send_media_packet_now_get_avdtp_cid(packet) != media_tracker.avdtp_cid ||
                avdtp_subevent_streaming_can_send_media_packet_now_get_local_seid(packet) != media_tracker.local_seid) break;
            a2dp_demo_send_media_packet();
            break;
        case AVDTP_SUBEVENT_SIGNALING_ACCEPT:
            signaling_command_accepted(packet, size);
            break;
        case AVDTP_SUBEVENT_SIGNALING_REJECT:
        case AVDTP_SUBEVENT_SIGNALING_GENERAL_REJECT:
            signaling_command_rejected(packet, size);
            break;
        case AVDTP_SUBEVENT_STREAMING_CONNECTION_RELEASED:
            media_connection_released(packet, size);
            break;
        case AVDTP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
            signaling_connection_released(packet, size);
            break;
        default:
            break;
    }
}






bool avdtp_disconnect_and_scan(void){
    reconnect_auto_intent=false;
    aacp_routing_override();
    playback_released=playback_release_pending=false;
    avrcp_reconnect_reset();
    // Pair supersedes a profile reconnect, even if clearing the slot or inquiry fails.
    profile_pending = profile_reconnect = false;
    a2dp_accept_incoming = false;
    a2dp_demo_timer_stop(&media_tracker);
    aacp_disconnect();
    l2cap_set_flushable_local_cid(0);
    a2dp_connect_pending = false;
    a2dp_source_disconnect(media_tracker.avdtp_cid);
    if (avrcp_connection_cid() != 0) avrcp_disconnect(avrcp_connection_cid());
    audio_slot_queue_init(); // reset all slots on disconnect
    uint8_t currect_slot = read_uint8_last_flash();

    printf("currect slot iss %d\n", currect_slot);

    uint8_t new_addr[6] = {0x0};

    bool cleared = (currect_slot == 1 && write_slot1_mac(new_addr)) ||
                   (currect_slot == 2 && write_slot2_mac(new_addr));
    if (!cleared) {
        printf("Pairing slot could not be cleared\n");
        set_led_mode_off();
        return false;
    }
    gap_drop_link_key_for_bd_addr((uint8_t *) get_device_addr());
    bt_hci_retire_selected_peer();
    //gap_delete_all_link_keys();
    return gap_start_scanning();
}

static void connect_selected_media(const uint8_t addr[6]) {
    a2dp_accept_incoming = true;
    if (a2dp_is_connected_flag || a2dp_connect_pending) return;
    a2dp_connect_pending = true;
    passive_attempt.cid=0;
    uint8_t status = avdtp_source_connect((uint8_t *)addr, &media_tracker.avdtp_cid);
    aacp_route_avdtp_event(0,status);
    if (status != ERROR_CODE_SUCCESS) {
        a2dp_connect_pending = false;
        media_tracker.avdtp_cid = 0;
    } else if (a2dp_connect_pending && media_tracker.avdtp_cid && !profile_pending) {
        // Both explicit and automatic Connect can lose the pre-open SDK callback.
        // Codec profile changes already have a separate, shorter timeout.
        memcpy(passive_attempt.peer,addr,6);
        passive_attempt.cid=media_tracker.avdtp_cid;
        passive_attempt.since=btstack_run_loop_get_time_ms();
    }
}

void avdtp_source_establish_stream(void) {
    const uint8_t *addr = (const uint8_t *)get_device_addr();
    if (addr == NULL || !peer_address_valid(addr)) return;
    bool requested=aacp_takeover_pending(addr);
    if (!requested &&
        !(profile_pending && !memcmp(profile_peer, addr, 6) &&
          (uint32_t)(btstack_run_loop_get_time_ms() - profile_since) < 15000u)) return;
    // A peer can close service 4 while retaining A2DP. Only a fresh Connect
    // intent reopens its control service; a current same-peer session is a no-op.
    if (requested && a2dp_is_connected_flag && !memcmp(cur_active_device,addr,6))
        aacp_connect((uint8_t *)addr);
    connect_selected_media(addr);
}

void a2dp_source_reconnect(void) {
    avdtp_source_establish_stream();
}

void dongle_playback_connect_requested(void) {
    playback_game.handoff=GAME_HANDOFF_NONE;
    reconnect_auto_intent=false;
    playback_released=playback_release_pending=false;
    a2dp_accept_incoming=true;
}

void dongle_playback_handoff_returned(void) {
    if (is_usb_streaming && (playback_game.requested || playback_game.changed || playback_game.target != 150))
        playback_game.handoff=GAME_HANDOFF_RETURNED;
}

static void playback_release_close(void) {
    playback_release_pending=false;
    avrcp_reconnect_reset();
    a2dp_demo_timer_stop(&media_tracker);
    aacp_disconnect();
    l2cap_set_flushable_local_cid(0);
    if (media_tracker.avdtp_cid) a2dp_source_disconnect(media_tracker.avdtp_cid);
    if (avrcp_connection_cid()) avrcp_disconnect(avrcp_connection_cid());
}

uint16_t dongle_routing_snapshot(uint8_t *out, uint16_t capacity) {
    if (!out || capacity<32) return 0;
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    aacp_routing_state_t state=aacp_routing_state();
    bool held=playback_released && peer && !memcmp(peer,release_peer,6);
    bool released=held && !aacp_audio_owned() && !a2dp_is_connected_flag && !a2dp_connect_pending && !media_tracker.avdtp_cid;
    memset(out,0,32);out[0]=1;out[1]=32;
    out[2]=state.flags|(released?8u:0u)|(held&&!released?16u:0u)|
        (a2dp_is_connected_flag?32u:0u)|(aacp_control_ready()?64u:0u)|
        ((aacp_mic_requested()||aacp_mic_active()||call_active||call_opened)?128u:0u);
    out[3]=state.stage;dongle_put32(out+4,state.revision);
    dongle_put32(out+8,aacp_control_session());
    if(peer)memcpy(out+12,peer,6);
    out[18]=state.action;dongle_put32(out+20,btstack_run_loop_get_time_ms());
    dongle_put32(out+24,state.age_ms);dongle_put32(out+28,state.nonce);
    return 32;
}

uint8_t dongle_routing_request(uint8_t action, uint32_t expected, uint32_t nonce) {
    if (action>1 || !expected || !nonce) return DONGLE_MALFORMED;
    aacp_routing_state_t state=aacp_routing_state();
    if (state.revision!=expected || state.nonce==nonce) return DONGLE_STALE;
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    if (!peer || !peer_address_valid(peer)) return DONGLE_DISCONNECTED;
    if (state.flags&4) return DONGLE_BUSY;
    // A disconnected pair can still owe a normal-buffer restore. Its next
    // owned media channel is the first place that work can finish.
    bool reconnect_repair=action && !a2dp_is_connected_flag && !media_tracker.avdtp_cid &&
        playback_game.repairing_receiver;
    if (aacp_mic_requested() || aacp_mic_active() || call_active || call_opened ||
        profile_pending || profile_reconnect || a2dp_connect_pending ||
        (playback_released && (a2dp_is_connected_flag || media_tracker.avdtp_cid)) || mic_prepare_open ||
        mic_recovery_pending || phone_output_recovery || suspend_recovery_pending ||
        (playback_game.changed && !reconnect_repair && (action || playback_game.phase!=GAME_CONFIRMED)) ||
        playback_game.waiting_tx || playback_game.waiting_report ||
        playback_game.restore_failed) return DONGLE_BUSY;
    if (action) {
        if (!aacp_takeover_request(peer)) return DONGLE_BUSY;
        aacp_routing_receipt(nonce,2);
        avdtp_source_establish_stream();
        return DONGLE_ACCEPTED;
    }
    reconnect_auto_intent=false;
    aacp_routing_override();
    aacp_routing_receipt(nonce,1);
    memcpy(release_peer,peer,6);playback_released=true;a2dp_accept_incoming=false;
    // Release volume immediately. A Game Mode restore can keep AACP owned until close.
    bluetooth_volume_ownership_lost();
    if (playback_game.changed) {
        // Restore only this owned receiver before closing; retain its requested preference.
        playback_release_pending=true;release_revision=aacp_routing_state().revision;
        release_session=aacp_control_session();release_cid=media_tracker.avdtp_cid;
        playback_usb_verify_cancel();
        playback_adjust_cancel_stream(&media_tracker,btstack_run_loop_get_time_ms(),playback_adjust_interval(&playback_adjust));
        playback_game.phase=GAME_RESTORING;
    } else playback_release_close();
    return DONGLE_ACCEPTED;
}

static void playback_preferences_load(void) {
    game_buffer_ready=read_game_buffer_ms(&game_buffer_ms);
    if (!game_buffer_ready) game_buffer_ms=PLAYBACK_GAME_DEFAULT_MS;
    reconnect_policy_supported=read_reconnect_policy(&reconnect_automatic);
    if (!reconnect_policy_supported) reconnect_automatic=false;
}

// TLV compaction can stall XIP. Keep all preference writes out of audio and route transitions.
static bool playback_preference_busy(void) {
    return is_usb_streaming || phone_opened || phone_active || media_tracker.streaming ||
        usb_mic_requested() || aacp_mic_requested() || aacp_mic_active() || call_active || call_opened ||
        profile_pending || profile_reconnect || a2dp_connect_pending || playback_release_pending ||
        mic_prepare_open || mic_recovery_pending || phone_output_recovery || suspend_recovery_pending ||
        playback_game.waiting_tx || playback_game.waiting_report || playback_game.restore_failed ||
        playback_adjust_busy(&playback_adjust) || playback_idle_phase==PLAYBACK_SUSPENDING ||
        playback_idle_phase==PLAYBACK_STARTING || playback_idle_phase==PLAYBACK_CLAIMING ||
        playback_restart_pending();
}

uint8_t dongle_playback_game_buffer(bool set, uint8_t milliseconds, uint8_t *current) {
    if (!current || (set && !playback_game_low_target(milliseconds))) return DONGLE_MALFORMED;
    if (set && (!game_buffer_ready || milliseconds!=game_buffer_ms)) {
        if (playback_preference_busy()) return DONGLE_BUSY;
        if (!write_game_buffer_ms(milliseconds)) {
            game_buffer_ready=false;
            return DONGLE_TRANSPORT;
        }
        game_buffer_ready=true;
        game_buffer_ms=milliseconds;
        // A retained low target is evidence about the old receiver setting only.
        // Keep the 150 ms restore obligation and the user's Game Mode switch.
        if (playback_game_low_target(playback_game.target)) {
            playback_usb_verify_cancel();
            playback_game_retire_target(&playback_game);
        }
    }
    if (!game_buffer_ready) return DONGLE_UNSUPPORTED;
    *current=game_buffer_ms;
    return DONGLE_ACCEPTED;
}

uint8_t dongle_reconnect_policy(bool set, bool automatic, bool *current) {
    if (!current) return DONGLE_MALFORMED;
    *current=false;
    if (set) {
        if (playback_preference_busy()) return DONGLE_BUSY;
        bool stored;
        bool readable=read_reconnect_policy(&stored);
        if (!readable || !write_reconnect_policy(automatic)) {
            // Persistence may have partly succeeded: do not claim the old mode is still stored.
            reconnect_policy_supported=reconnect_automatic=false;
            if (reconnect_auto_intent) {
                if (!a2dp_is_connected_flag) aacp_disconnect();
                aacp_routing_override();reconnect_auto_intent=false;
            }
            return readable?DONGLE_TRANSPORT:DONGLE_UNSUPPORTED;
        }
        reconnect_policy_supported=true;reconnect_automatic=automatic;
        if (!automatic && reconnect_auto_intent) {
            if (!a2dp_is_connected_flag) aacp_disconnect();
            aacp_routing_override();reconnect_auto_intent=false;
        }
    }
    if (!reconnect_policy_supported) return DONGLE_UNSUPPORTED;
    *current=reconnect_automatic;
    return DONGLE_ACCEPTED;
}


void set_next_capablity_and_start_stream(void) {
    if (is_streaming || !a2dp_is_connected_flag) return;
    int result = set_next_codec(cur_capability & 1);
    if (result != ERROR_CODE_SUCCESS && !playback_options.codec && (cur_capability & 1) == 0) {
        result = setup_sbc_configuration();
    }
    if (result != ERROR_CODE_SUCCESS) {
        profile_pending=false;
        aacp_disconnect();
        a2dp_source_disconnect(media_tracker.avdtp_cid);
        return;
    }
    cur_capability = (cur_capability + 1) & 1;
    finish_scan_avdtp_codec = true;
}

static uint8_t playback_input(void) {
    return is_usb_streaming ? DONGLE_INPUT_OWNERSHIP_USB :
        (phone_active || call_active) ? DONGLE_INPUT_OWNERSHIP_PHONE : DONGLE_INPUT_OWNERSHIP_IDLE;
}
uint8_t dongle_playback_configure(uint8_t codec, uint8_t rate_mode, uint32_t bitrate) {
    playback_options_t next={codec,rate_mode,bitrate};
    if (!playback_options_valid(next)) return DONGLE_UNSUPPORTED;
    if (playback_options.codec==codec && playback_options.rate_mode==rate_mode && playback_options.bitrate==bitrate)
        return DONGLE_ACCEPTED;
    if (is_usb_streaming || phone_active || phone_opened || aacp_mic_requested() || aacp_mic_active() ||
        profile_pending || a2dp_connect_pending || playback_game.changed) return DONGLE_BUSY;
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    if (!peer || !peer_address_valid(peer)) return DONGLE_DISCONNECTED;
    if (!playback_profile_preflight(next,peer)) return DONGLE_UNSUPPORTED;
    if (!a2dp_is_connected_flag) { playback_options=next; return DONGLE_ACCEPTED; }
    if (!aacp_audio_owned()) return DONGLE_BUSY;
    profile_previous=playback_options; playback_options=next;
    memcpy(profile_peer,peer,sizeof(profile_peer));
    profile_pending=true;
    profile_since=btstack_run_loop_get_time_ms();
    if (a2dp_source_disconnect(media_tracker.avdtp_cid)!=ERROR_CODE_SUCCESS) {
        playback_options=profile_previous; profile_pending=false; return DONGLE_BUSY;
    }
    profile_reconnect=true;
    a2dp_demo_timer_stop(&media_tracker);
    return DONGLE_ACCEPTED;
}

static void playback_encoder_mic_changed(void) {
    // Completion can hold a first AU for a duplex pair just before USB
    // closes capture. Like a packet waiting for a grant, it has already
    // consumed its PCM. The next worker can submit it alone on the same stream.
    critical_section_enter_blocking(&playback_pcm_lock);
    uint32_t age = time_us_32() - packet_oldest_us;
    bool held = !media_tracker.codec_ready_to_send && media_tracker.codec_num_frames == 1 &&
        age < 12000u && !playback_game.low_sent && !playback_game.restore_failed &&
        playback_usb_burst_scope() && aacp_receive_buffer_last() == 150 &&
        encoder_job.ownership == aacp_audio_ownership_epoch();
    bool keep = cur_codec == 4 && encoder_job.input == 1u && !phone_opened && !call_opened &&
        playback_idle_phase == PLAYBACK_RUNNING && !playback_restart_pending() &&
        !playback_transport_stale && !playback_adjust_busy(&playback_adjust) &&
        playback_pcm.primed_on_wire && !playback_encoder_busy() && media_tracker.codec_storage_count &&
        (held || media_tracker.codec_ready_to_send == 1 || media_tracker.codec_ready_to_send == 2) &&
        age < playback_game_transport_budget_ms(&playback_game) * 1000u &&
        playback_encoder_scope_current();
    playback_encoder_invalidate();
    if (keep) ++encoder_job.epoch_at_prepare;
    critical_section_exit(&playback_pcm_lock);
}

void dongle_playback_mic_request_changed(void) {
    playback_encoder_mic_changed();
    mic_prepare_open=false;
}
bool dongle_playback_mic_ready(void) {
    if (!mic_prepare_open || mic_prepare_session!=aacp_control_session() || !aacp_model_known() ||
        !a2dp_is_connected_flag || !media_tracker.streaming ||
        playback_idle_phase!=PLAYBACK_RUNNING || mic_recovery_pending ||
        playback_adjust_busy(&playback_adjust) || playback_game.changed ||
        playback_game.waiting_tx || playback_game.waiting_report || playback_game.restore_failed)
        return false;
    if (!playback_game_eligible()) return true;
    return aacp_receive_buffer_serial()!=mic_prepare_serial &&
        aacp_receive_buffer_last()==150 && playback_game.target==150 &&
        (uint32_t)(btstack_run_loop_get_time_ms()-playback_game.sent_since)>=500u;
}
bool dongle_playback_mic_recover(void) {
    if (!a2dp_is_connected_flag || !media_tracker.local_seid || !finish_scan_avdtp_codec)
        return false;
    if (!mic_recovery_pending) {
        mic_recovery_pending=true; mic_recovery_started=false;
        mic_recovery_cid=media_tracker.avdtp_cid;
        mic_recovery_since=btstack_run_loop_get_time_ms();
    }
    return true;
}
uint32_t dongle_playback_mic_recovery_revision(void) {
    return mic_recovery_revision;
}
void dongle_playback_mic_recovery_abort(void) {
    mic_recovery_pending=mic_recovery_started=false;
    aacp_mic_recovery_failed();
    aacp_disconnect();
    if (media_tracker.avdtp_cid) a2dp_source_disconnect(media_tracker.avdtp_cid);
}

uint8_t dongle_playback_game_mode(bool enabled) {
    if (enabled && !playback_game_eligible()) return DONGLE_UNSUPPORTED;
    bool changed = playback_game.requested != enabled;
    if (changed) {
        if (!enabled && playback_game.waiting_tx && playback_game_low_target(playback_game.target)) {
            // Off can arrive between the enqueue and the next AACP send grant.
            aacp_receive_buffer_cancel();
            playback_game.waiting_tx=false;
            if (!playback_game.low_sent) playback_game_retire_target(&playback_game);
        }
        playback_usb_verify_cancel();
        if (!is_usb_streaming) playback_continuity_reset(&output_continuity);
        // Both directions need the current normal refill. On must count
        // its settling interval from completion, even between poll ticks.
        if (is_usb_streaming && playback_adjust.target==150 && playback_adjust.interval==9 &&
            playback_adjust_busy(&playback_adjust)) {
            playback_game.active=false;
            if (enabled) playback_adjust.automatic_refill=false;
        } else
            playback_adjust_cancel_stream(&media_tracker,btstack_run_loop_get_time_ms(),
                                          playback_adjust_interval(&playback_adjust));
    }
    playback_game_request(&playback_game,enabled);
    // The USB reply precedes the next playback poll. The refill can still fail.
    if (!enabled && playback_adjust.target==150 && playback_adjust_busy(&playback_adjust))
        playback_game.phase=GAME_RESTORING;
    if (changed) bt_hci_priority_transition(enabled ? PRIORITY_ARM : PRIORITY_OFF);
    return DONGLE_ACCEPTED;
}
uint8_t dongle_playback_game_toggle(void) {
    bool next=!playback_game.requested;
    uint8_t result=dongle_playback_game_mode(next);
    if(result==DONGLE_ACCEPTED)set_led_game_feedback(next);
    return result;
}
#if AIRPODS_HEAD_TRACKING || AIRPODS_RADIO_STUDY
bool dongle_playback_game_timing(void) {
    return playback_game.requested || playback_game.changed || playback_game.phase == GAME_RESTORING;
}
#endif
void dongle_playback_receive_buffer_sent(uint32_t now) {
    PB_EVENT(TRACE_BUFFER_WRITE, aacp_receive_buffer_last(), delay_revision);
    printf("[GAME] receive buffer sent: %u ms\n", aacp_receive_buffer_last());
    // An actual low write creates a restore obligation even if its wait ended.
    if (playback_game_low_target(aacp_receive_buffer_last())) playback_game.low_sent=true;
    playback_game_observe_send(&playback_game, now, aacp_receive_buffer_serial(),
                              aacp_receive_buffer_last(), delay_revision);
    playback_usb_verify_sent();
}
static void playback_reconnect_poll(uint32_t now) {
    const uint8_t *peer = (const uint8_t *)get_device_addr();
    if (passive_attempt.cid) {
        uint16_t cid=passive_attempt.cid;
        if (!a2dp_connect_pending || a2dp_is_connected_flag || media_tracker.avdtp_cid!=cid ||
            !peer || memcmp(peer,passive_attempt.peer,6) || profile_pending || playback_released)
            passive_attempt.cid=0;
        else if ((uint32_t)(now-passive_attempt.since)>=60000u && !aacp_takeover_pending(peer)) {
            // BTstack can leave the AVDTP object waiting when allocating its
            // signaling L2CAP channel failed after SDP. Retire only this pre-open profile.
            const avdtp_connection_t *pending=avdtp_get_connection_for_avdtp_cid(cid);
            passive_attempt.since=now;
            if (pending && !memcmp(pending->remote_addr,peer,6) &&
                (pending->state==AVDTP_SIGNALING_CONNECTION_OPENED ||
                 pending->state==AVDTP_SIGNALING_CONNECTION_W4_L2CAP_DISCONNECTED)) return;
            passive_attempt.cid=0;
            a2dp_connect_pending=false;
            media_tracker.avdtp_cid=0;
            reconnect_since=now;
            if (pending && !memcmp(pending->remote_addr,peer,6)) {
                uint8_t status=avdtp_disconnect(cid); // Emits failure synchronously before finalizing.
                aacp_route_avdtp_event(3,status);
            }
            return;
        }
    }
    if (a2dp_is_connected_flag) reconnect_delay = 1000;
    if (a2dp_is_connected_flag || a2dp_connect_pending || !a2dp_accept_incoming ||
        playback_released || (!reconnect_automatic && !aacp_takeover_pending(peer)) ||
        profile_pending || profile_reconnect || !peer || !peer_address_valid(peer)) {
        reconnect_since = now;
        return;
    }
    if ((uint32_t)(now - reconnect_since) < reconnect_delay) return;
    reconnect_since = now;
    if (reconnect_delay < 8000) reconnect_delay *= 2;
    if ((reconnect_auto_intent || !aacp_takeover_pending(peer)) &&
        (usb_mic_requested() || aacp_mic_requested() || aacp_mic_active() || call_active || call_opened ||
            mic_prepare_open || mic_recovery_pending || phone_output_recovery || suspend_recovery_pending ||
            playback_game.waiting_tx || playback_game.waiting_report || playback_game.restore_failed ||
            playback_adjust_busy(&playback_adjust) || playback_idle_phase==PLAYBACK_SUSPENDING ||
            playback_idle_phase==PLAYBACK_STARTING || playback_idle_phase==PLAYBACK_CLAIMING)) return;
    if (!aacp_takeover_pending(peer)) {
        uint8_t saved[6], slot=read_uint8_last_flash();
        if (slot==1) read_slot1_mac(saved);
        else if (slot==2) read_slot2_mac(saved);
        else return;
        link_key_t key;
        link_key_type_t type;
        // BTstack's lookup takes a non-const address it never writes; hand it a copy.
        uint8_t lookup_address[6];
        memcpy(lookup_address, peer, sizeof lookup_address);
        if (memcmp(saved,peer,6) || !gap_get_link_key_for_bd_addr(lookup_address,key,&type)) return;
        reconnect_auto_intent=true;
        connect_selected_media(peer);
        return;
    }
    avdtp_source_establish_stream();
}
void dongle_playback_poll(void) {
    playback_accessory_poll();
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    uint32_t now=btstack_run_loop_get_time_ms();
    if (playback_release_pending && (!playback_released || !peer || memcmp(peer,release_peer,6) ||
        aacp_routing_state().revision!=release_revision || aacp_control_session()!=release_session ||
        media_tracker.avdtp_cid!=release_cid)) {
        playback_release_pending=playback_released=false;
        a2dp_accept_incoming=true;
    }
    if (playback_release_pending && (aacp_mic_requested() || aacp_mic_active() || call_active || call_opened)) {
        playback_release_pending=playback_released=false;
        a2dp_accept_incoming=true;
        aacp_routing_override();
    }
    // Recovery duty time is sampled here, with one poll interval of boundary uncertainty.
    if (playback_work_metrics.recovery_active)
        playback_work_metrics.recovery_poll_ms += now - playback_work_metrics.recovery_last_ms;
    playback_work_metrics.recovery_last_ms = now;
    playback_work_metrics.recovery_active = suspend_recovery_pending || phone_output_recovery ||
        playback_restart_pending();
    (void)playback_usb_verify_poll(now); // Revoke a stale verification before worker callbacks.
    if(inspect_enabled && (int32_t)(now-inspect_deadline)>=0)inspect_enabled=false;
    playback_bitrate_poll(now);
    playback_audio_work(now);
    playback_repair_refresh_poll(btstack_run_loop_get_time_ms());
    avrcp_playback_poll(now);
#if AIRPODS_LEGACY_PHONE_RELAY
    if (playback_phone_recovery_poll()) { bt_hci_airpods_flush_timeout(false); return; }
#endif
    // PCM preparation can accrue a newer clock tick before policy changes its interval.
    now=btstack_run_loop_get_time_ms();
    if (profile_pending && (!peer || memcmp(peer,profile_peer,6))) {
        profile_pending=profile_reconnect=false; playback_options=profile_previous;
    }
    if (profile_reconnect && !a2dp_is_connected_flag && !a2dp_connect_pending) {
        profile_reconnect=false; avdtp_source_establish_stream();
        if (!a2dp_connect_pending) profile_pending=false;
    }
    if (profile_pending && (uint32_t)(now-profile_since)>=15000) {
        profile_pending=profile_reconnect=false;
        a2dp_connect_pending=a2dp_accept_incoming=false;
        a2dp_demo_timer_stop(&media_tracker);
        aacp_disconnect();
        if (media_tracker.avdtp_cid) a2dp_source_disconnect(media_tracker.avdtp_cid);
    }
    if (!peer || memcmp(peer,game_peer,6)) {
        playback_adjust_cancel_stream(&media_tracker,now,playback_adjust_interval(&playback_adjust));
        bool requested=playback_game.requested;
        memset(&playback_game,0,sizeof(playback_game)); playback_game.requested=requested;
        if (peer) memcpy(game_peer,peer,6); else memset(game_peer,0,6);
    }
    uint32_t session=aacp_control_session();
    bool fresh_open=!mic_prepare_open;
    if (!aacp_mic_requested()) mic_prepare_open=false;
    else if (fresh_open || mic_prepare_session!=session) {
        mic_prepare_open=true; mic_prepare_session=session;
        mic_prepare_serial=aacp_receive_buffer_serial();
        // A fresh USB open may retry one failed normal-buffer receipt, never old uplink cleanup.
        if (fresh_open && playback_game.restore_failed && !aacp_mic_active()) {
            playback_game.restore_failed=false;
            playback_game.waiting_tx=playback_game.waiting_report=false;
        }
    }
    if (!a2dp_is_connected_flag || (mic_recovery_pending && mic_recovery_cid!=media_tracker.avdtp_cid))
        mic_recovery_pending=mic_recovery_started=false;
    if (mic_recovery_pending) {
        if ((uint32_t)(now-mic_recovery_since)>=8000u) {
            dongle_playback_mic_recovery_abort();
            bt_hci_airpods_flush_timeout(false);
            return;
        }
        if (!mic_recovery_started && (playback_idle_phase==PLAYBACK_SUSPENDED ||
            (media_tracker.streaming && playback_idle_phase==PLAYBACK_RUNNING))) {
            mic_recovery_started=true;
            if (media_tracker.streaming) playback_transport_recover(&media_tracker);
        }
    }
    if (session!=game_session) {
        playback_adjust_cancel_stream(&media_tracker,now,playback_adjust_interval(&playback_adjust));
        playback_game_session_lost(&playback_game); game_session=session;
    }
    // USB/Game Mode receive-buffer policy. USB starts media before setting a low target.
    // Capture requires a normal write after it opens. An older write cannot
    // satisfy that requirement, and its timeout must not fail the new capture.
    // Cancel a queued USB recheck before admitting capture's own write.
    // The new mic write has no USB recheck scope, so a busy grant stays bounded.
    if (mic_prepare_open && playback_game.target==150 &&
        (playback_game.waiting_report || (playback_game.waiting_tx && playback_game.restore_check.cid)) &&
        !aacp_mic_active() && aacp_receive_buffer_serial()==mic_prepare_serial) {
        if (playback_game.waiting_tx) aacp_receive_buffer_cancel();
        playback_game.waiting_tx=playback_game.waiting_report=false;
        playback_game.receipt_delay=0;
        playback_game_clear_check(&playback_game);
    }
    uint32_t input_revision=usb_playback_revision;
    // USB may have reopened during audio work since the pre-worker check.
    if (usb_game_verification.queued && (!is_usb_streaming ||
        usb_game_verification.usb_revision!=input_revision)) (void)playback_usb_verify_poll(now);
    bool claiming=playback_claim.active;
    bool settle_usb=playback_game_after_usb_start(&playback_game) &&
        !phone_opened && !phone_active && !call_opened && !call_active &&
        !aacp_mic_requested() && !aacp_mic_active();
    bool live=!playback_released && is_usb_streaming && !phone_active && !call_active && media_tracker.streaming && playback_pcm_warm() &&
        playback_game_eligible() && aacp_control_ready() && !aacp_mic_requested() && !aacp_mic_active();
    bool available=!claiming && !profile_pending && !a2dp_connect_pending &&
        aacp_control_ready() && aacp_audio_owned();
    // A retained channel can span several USB streams. Only an interrupted
    // strict Game warm-up needs another normal measurement before settling.
    if (playback_adjust_busy(&playback_adjust) && (!is_usb_streaming ||
        (playback_adjust.usb_revision && playback_adjust.usb_revision!=input_revision))) {
        if (settle_usb && playback_game.requested && !playback_game.changed &&
            playback_adjust.target==150 && !playback_adjust.automatic_refill) {
            playback_game.target=0;
            playback_game.repairing_receiver=true;
        }
        playback_adjust_cancel_stream(&media_tracker,now,playback_adjust_interval(&playback_adjust));
    }
    // Before the first write there's no receiver change to undo. A new
    // capture or relay must be free to run its own preparation.
    if (playback_game.repairing_receiver && !playback_game.changed &&
        (!settle_usb || !playback_game.requested || playback_released || mic_prepare_open)) {
        playback_game.repairing_receiver=false;
        playback_game.restore_admitting=false;
    }
    // The buds retain their last buffer target across transport changes. A repair
    // belongs to the selected bonded pair and can run on either USB or relay.
    bool repair=playback_game.repairing_receiver;
    playback_restore_check_t *check=&playback_game.restore_check;
    // The first intermediate 150 ms write can be queued in this very poll.
    bool low_timeout=live && available && playback_game.handoff==GAME_HANDOFF_RETURNED &&
        playback_game.requested && !playback_game.failed && playback_game_low_target(playback_game.target) &&
        playback_game.waiting_report && (uint32_t)(now-playback_game.sent_since)>=2000u;
    bool rebasing=playback_game.handoff==GAME_HANDOFF_RESTORE;
    // Loss during the 500 ms settle can make a previously healthy normal
    // estimate obsolete. A single stall still gets the usual catch-up window.
    bool settling_loss=!playback_game.changed && playback_game.target==150 && output_continuity.unrepaid &&
        output_continuity.session==aacp_control_session() &&
        output_continuity.generation==atomic_load_explicit(&encoder_job.epoch,memory_order_relaxed);
    // A prior low target verified while suspended may also prove empty once
    // USB is warm. Only a fresh zero on that exact verification counts.
    bool empty_verification=usb_game_verification.queued && playback_game.low_latency_confirmed && !playback_game.receipt_delay &&
        !reported_delay && playback_game_report_current(&playback_game,delay_revision,delay_arrived_ms) &&
        usb_game_verification.tx_revision==playback_game.tx_revision && playback_usb_verify_scope(true);
    bool remeasure=PLAYBACK_GAME_STEADY_PACING && playback_game.requested && !playback_game.failed &&
        !repair && !playback_game.live_repair_used && !playback_transport_stale &&
        !playback_adjust_busy(&playback_adjust) && !playback_adjust.failed && (settling_loss || empty_verification);
    // A quick Off/On can leave a low write awaiting restoration even with Game requested.
    bool restoring_low=playback_game.low_sent && playback_game.phase==GAME_RESTORING;
    bool check_normal=repair ? (!settle_usb || live) :
        live && (check->cid || remeasure || low_timeout || rebasing || restoring_low ||
            (!playback_game.requested && !playback_game.restore_failed &&
             (!playback_game.target || playback_game.low_sent || playback_game.handoff==GAME_HANDOFF_RETURNED)));
    bool receiver=check_normal && available && a2dp_is_connected_flag && finish_scan_avdtp_codec &&
        playback_game_eligible() && sc.local_stream_endpoint && sc.local_stream_endpoint->l2cap_media_cid &&
        media_tracker.avdtp_cid && media_tracker.local_seid && bt_hci_selected_bond(cur_active_device) &&
        aacp_secure_control_peer(cur_active_device) && !aacp_mic_uplink_active();
    if (repair) available=receiver;
    // A report during Suspend still belongs to the old sender. Explicit
    // release alone needs the restore to finish before closing the link.
    bool repairing_stream=(playback_restart_pending() && !playback_restart_preparing_relay(now)) || suspend_recovery_pending ||
        (!playback_released && playback_idle_phase==PLAYBACK_SUSPENDING) ||
        (repair && playback_idle_phase==PLAYBACK_STARTING);
    // Only the original warm, owned USB stream may repeat a normal-buffer write.
    // The encoder epoch also changes on a USB close/open between polls.
    bool check_usb=receiver && live && !repairing_stream && playback_idle_phase==PLAYBACK_RUNNING &&
        !phone_opened && !call_opened && !mic_prepare_open && !mic_recovery_pending &&
        !usb_mic_requested() && !playback_release_pending;
    if (remeasure && check_usb) {
        if (empty_verification) playback_usb_verify_cancel();
        playback_game_retire_target(&playback_game);
        playback_game.live_repair_used=true;
        repair=playback_game.repairing_receiver=true;
    }
    if (repair && !playback_game.changed) available=check_usb;
    if (check->cid) {
        if (!check_usb || check->session!=aacp_control_session() || check->ownership!=aacp_audio_ownership_epoch() ||
            check->mic_generation!=usb_mic_request_generation() ||
            check->encoder_epoch!=atomic_load_explicit(&encoder_job.epoch,memory_order_relaxed) ||
            check->cid!=media_tracker.avdtp_cid || check->seid!=media_tracker.local_seid ||
            check->media_cid!=sc.local_stream_endpoint->l2cap_media_cid) {
            // A sent write still owns its full reply window. Drop its saved
            // receipt and ignore later reports on the replacement USB route.
            // Clearing the check below also retires its recheck permission.
            if (playback_game.waiting_report) {
                playback_game.receipt_delay=0;
                playback_game.report_retired=true;
            }
            bool retried=check->retried;
            playback_game_clear_check(&playback_game);
            if (!retried && repair && !playback_game.low_sent && playback_game.requested &&
                settle_usb && (playback_game.waiting_tx || playback_game.waiting_report)) {
                // Replacing a cold measurement uses its one recheck if the
                // first write actually went out. A queued cancellation is free.
                bool sent=playback_game.waiting_report;
                if (playback_game.waiting_tx) aacp_receive_buffer_cancel();
                playback_game_retire_target(&playback_game);
                check->retried=sent;
                available=false;
            } else if (retried && playback_game.waiting_tx) {
                aacp_receive_buffer_cancel();
                playback_game_restore_failed(&playback_game);
            }
        }
#if AIRPODS_PIXEL_PACKET_PACING && AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
        // A report can precede the first warm packet. Give it up to 500 ms
        // from the write, but never retry a decision on an unhealthy sender.
        if ((uint32_t)(now-playback_game.sent_since)>=500u) check->refill_pending=false;
        if (check->refill_pending && output_continuity.armed) {
            check->refill_pending=false;
            if (!reported_delay && playback_game_report_current(&playback_game,delay_revision,delay_arrived_ms) &&
                !playback_adjust_busy(&playback_adjust) && !playback_adjust.failed && !output_continuity.over_budget &&
                output_continuity.deficit_us<=PLAYBACK_GAME_DEFICIT_MS*1000u &&
                output_continuity.generation==check->encoder_epoch &&
                output_continuity.session==check->session) {
                playback_adjust=(playback_adjust_t){.pending=true,.target=150,.interval=9,
                    .goal_frames=150u*48u,.usb_revision=input_revision};
                playback_continuity_reset(&output_continuity);
            }
        }
#endif
    }
    if ((!live || !available) && (playback_game.handoff==GAME_HANDOFF_RESTORE ||
        playback_game.handoff==GAME_HANDOFF_RETRY))
        playback_game.handoff=GAME_HANDOFF_NONE;
    if (!live) playback_adjust_cancel_stream(&media_tracker,now,playback_adjust_interval(&playback_adjust));
    uint8_t previous_interval=playback_adjust_interval(&playback_adjust);
    playback_adjust_poll(&playback_adjust,now);
    if (playback_adjust.failed) {
        playback_adjust_cancel_stream(&media_tracker,now,previous_interval);
        playback_game.failed=true;
    }
    uint16_t measured=playback_game.receipt_delay ? playback_game.receipt_delay : reported_delay;
    bool fresh=available && playback_game.waiting_report && (playback_game.receipt_delay ||
        playback_game_fresh_report(&playback_game,delay_revision,reported_delay,delay_arrived_ms));
    // Retire the provisional pacing clock before replacing it or its sender.
    if (playback_game.waiting_report && playback_adjust_busy(&playback_adjust) &&
        (fresh || !check->cid || (uint32_t)(now-playback_game.sent_since)>=2000u))
        playback_adjust_cancel_stream(&media_tracker,now,previous_interval);
    if (live && !repairing_stream && !usb_game_verification.needed && fresh) {
        if (repair || (rebasing && playback_game.target==150)) {
            if (rebasing) {
                playback_game.handoff=GAME_HANDOFF_RETRY;
                playback_game.sent_since=now;
            }
            if (PLAYBACK_GAME_STEADY_PACING &&
                check_usb && check->cid && playback_game.target==150) {
                // A retained low target gets the same bounded rebase as a phone
                // return. First ownership alone does not imply a handoff.
                if (repair && playback_game.requested && playback_game.low_sent && !playback_game.live_repair_used)
                    playback_game.handoff=GAME_HANDOFF_RETURNED;
                // A positive response confirms the write, not a full receiver.
                // Rebuild any shortfall as for explicit Off. Never drain an excess.
                playback_continuity_reset(&output_continuity);
                if (!playback_game.receipt_obsolete && measured<1500)
                    playback_adjust_request(&playback_adjust,measured,150);
            }
        } else {
            if (!playback_game.receipt_obsolete) playback_adjust_request(&playback_adjust,measured,playback_game.target);
            if (playback_adjust_busy(&playback_adjust)) playback_continuity_reset(&output_continuity);
            bool returned=playback_game.handoff==GAME_HANDOFF_RETURNED || playback_game.handoff==GAME_HANDOFF_RETRY;
            // Starting an ordinary stream and returning to a confirmed game target can
            // both outpace the encoder. A user-requested restore to normal buffering is stricter.
            playback_adjust.automatic_refill=playback_adjust.pending && playback_adjust.interval==9 &&
                ((returned && playback_game_low_target(playback_game.target)) ||
                 (playback_game.initial_normal && !playback_game.requested && !check->retried &&
                  !playback_release_pending && !aacp_mic_requested()));
            playback_game.handoff=GAME_HANDOFF_NONE;
        }
        // Bind once, at admission. A later policy poll must never reassign
        // a running or pending clock to replacement input.
        if (playback_adjust.pending) playback_adjust.usb_revision=input_revision;
    }
    // USB can adjust live; a phone source still prepares while suspended.
    // Do not spend the 500 ms settling window or the final admission timeout
    // while still building the normal buffer on the returning stream.
    bool filling=playback_game.requested && (!playback_game.changed || fresh) && playback_adjust.target==150 &&
        playback_adjust_busy(&playback_adjust);
    bool active=!filling && !claiming && !playback_released && !aacp_mic_requested() && !aacp_mic_active() &&
        ((!settle_usb && !media_tracker.streaming) || playback_game.changed || (live && available));
    if (filling && playback_game.handoff==GAME_HANDOFF_RETRY) playback_game.sent_since=now;
    if (playback_game.handoff==GAME_HANDOFF_RETRY && !playback_game.changed &&
        (uint32_t)(now-playback_game.sent_since)>=2000u) {
        // Normal was verified; stop if the control queue never admits the final low-latency target write.
        playback_game.handoff=GAME_HANDOFF_NONE;
        playback_game.failed=true;
    }
    if (low_timeout && !fresh) {
        // The other owner may have left the same target in place. Require a fresh
        // normal-buffer receipt and then a fresh game-buffer receipt on our own link.
        playback_game.waiting_report=false;
        playback_game.handoff=GAME_HANDOFF_RESTORE;
        playback_game.phase=GAME_RESTORING;
    }
    bool was_queued=playback_game.waiting_tx;
    // Capture and release need a normal write as soon as the control
    // queue frees up, even in the final frame before the original timeout.
    if (mic_prepare_open || playback_release_pending) playback_game.restore_retry_after=0;
    uint16_t target=repairing_stream ? 0 :
        playback_game_step(&playback_game,available,playback_game_eligible(),active,now,fresh,game_buffer_ms);
    // Timeout or a policy change can retire the wait before a send grant.
    // The single AACP buffer slot must be free before admitting a replacement.
    if (was_queued && !playback_game.waiting_tx) aacp_receive_buffer_cancel();
    bool verify_usb = !repair && !repairing_stream && playback_usb_verify_poll(now);
    if (!target && verify_usb) target = playback_game.target;
    // A capture opened before Game Mode ever ran still needs a fresh normal-buffer receipt.
    if (!repair && !repairing_stream && mic_prepare_open && playback_game_eligible() && available &&
        !aacp_mic_uplink_active() && !playback_game.changed &&
        !playback_game.waiting_tx && !playback_game.waiting_report && !playback_game.restore_failed &&
        (aacp_receive_buffer_serial()==mic_prepare_serial || aacp_receive_buffer_last()!=150)) target=150;
    if (playback_game_can_queue(&playback_game,target,now) && !claiming) {
        if (!repair) {
            if (!live) playback_continuity_reset(&output_continuity);
            playback_adjust_cancel_stream(&media_tracker,now,playback_adjust_interval(&playback_adjust));
        }
        playback_game_t previous=playback_game;
        // BTstack can send synchronously; arm the receipt before enqueueing.
        playback_game_queued(&playback_game,target,now,aacp_receive_buffer_serial());
        if (target==150 && check_usb && !check->cid && !playback_game.failed) {
            *check=(playback_restore_check_t){
                .session=aacp_control_session(), .ownership=aacp_audio_ownership_epoch(),
                .retried=previous.restore_check.retried,
                .mic_generation=usb_mic_request_generation(),
                .encoder_epoch=atomic_load_explicit(&encoder_job.epoch,memory_order_relaxed),
                .cid=media_tracker.avdtp_cid, .seid=media_tracker.local_seid,
                .media_cid=sc.local_stream_endpoint->l2cap_media_cid};
        }
        if (verify_usb && playback_game_low_target(target)) {
            usb_game_verification.needed = false;
            usb_game_verification.queued = true;
            usb_game_verification.tx_revision = playback_game.tx_revision;
        }
        if (aacp_receive_buffer(target)!=DONGLE_ACCEPTED) {
            playback_game=previous;
            // After settling, give the relay's low write the same two-second
            // admission budget as a restore. A busy queue must not strand Start.
            bool relay_start=phone_opened && !is_usb_streaming && !media_tracker.streaming &&
                playback_idle_phase==PLAYBACK_SUSPENDED;
            if (playback_game_low_target(target) && (relay_start || playback_restart_preparing_relay(now)) &&
                (uint32_t)(now-playback_game.active_since)>=2500u)
                playback_game.failed=true;
            // A busy queue consumes the single recheck opportunity.
            if (target==150 && playback_game.waiting_report && check->cid)
                playback_game_restore_failed(&playback_game);
            if (verify_usb && playback_game_low_target(target)) {
                usb_game_verification.needed = true;
                usb_game_verification.queued = false;
            }
        } else if (live && !verify_usb && playback_game_low_target(target)) {
            // A live switch needs the same USB edge fence as a retained
            // target. A late report cannot pace the replacement input.
            usb_game_verification=(playback_usb_verification_t){
                .queued=true, .session=aacp_control_session(), .cid=media_tracker.avdtp_cid,
                .seid=media_tracker.local_seid, .usb_revision=input_revision,
                .tx_revision=playback_game.tx_revision};
            memcpy(usb_game_verification.peer,cur_active_device,6);
        }
    }
    if (playback_adjust_busy(&playback_adjust))
        playback_game.phase=playback_game_low_target(playback_adjust.target) ? GAME_PENDING : GAME_RESTORING;
    else if (!playback_game.waiting_tx && !playback_game.waiting_report) {
        if (playback_game.failed) playback_game.phase=GAME_FAILED;
        else if (playback_game.phase==GAME_PENDING && playback_game.changed && playback_game.low_latency_confirmed)
            playback_game.phase=GAME_CONFIRMED;
    }
    if (playback_release_pending && (playback_game.restore_failed || !available)) {
        // An unavailable or unconfirmed receiver must not deadlock Release.
        // Keep the debt for this pair without accepting a stale delay report.
        if (playback_game.waiting_tx) aacp_receive_buffer_cancel();
        playback_game_retire_target(&playback_game);
        playback_release_close();
    } else if (playback_release_pending && !playback_game.changed && !playback_game.waiting_tx &&
        !playback_game.waiting_report && !playback_adjust_busy(&playback_adjust))
        playback_release_close();
    bt_hci_airpods_flush_timeout(available && playback_game_eligible() &&
        playback_game.requested && playback_game.low_latency_confirmed &&
        !playback_game.failed && !playback_game.restore_failed &&
        !aacp_mic_requested() && !aacp_mic_active());
    playback_idle_poll(now);
    playback_reconnect_poll(now);
    avrcp_reconnect_poll(now);
}
void dongle_playback_work_report(diagnostic_write_t write, unsigned row) {
    uint32_t now = btstack_run_loop_get_time_ms();
    bool eld = cur_codec == 4 && handleAAC && a2dp_is_connected_flag;
    if (row == 0) write("[FILTER_WORK] ms=%lu fixed_fir_jobs=%lu fixed_fir_us=%lu\n",
        (unsigned long)now, (unsigned long)playback_work_metrics.usb_fixed_fir_jobs,
        (unsigned long)playback_work_metrics.usb_fixed_fir_us);
    else if (row == 1) write("[OUTPUT_WORK] ms=%lu codec=%u input=%u recoveries=%lu drift_jobs=%lu drift_us=%lu due_jobs=%lu due_us=%lu aac_calls=%lu aac_us=%lu aac_jobs=%lu aac_job_us=%lu sent_packets=%lu sent_samples=%lu send_wait_us=%lu cancelled_waits=%lu cancelled_wait_us=%lu wait_pending=%u wait_ms=%lu recovery_poll_ms=%lu recovery_active=%u\n",
        (unsigned long)now, (unsigned)dongle_output_codec(), (unsigned)playback_input(),
        (unsigned long)playback_metrics.recoveries,
        (unsigned long)playback_work_metrics.usb_drift_jobs, (unsigned long)playback_work_metrics.usb_drift_us,
        (unsigned long)playback_work_metrics.usb_due_jobs, (unsigned long)playback_work_metrics.usb_due_us,
        (unsigned long)playback_work_metrics.aac_calls, (unsigned long)playback_work_metrics.aac_us,
        (unsigned long)playback_work_metrics.aac_jobs, (unsigned long)playback_work_metrics.aac_job_us,
        (unsigned long)playback_work_metrics.sent_packets, (unsigned long)playback_work_metrics.sent_samples,
        (unsigned long)playback_work_metrics.send_wait_us, (unsigned long)playback_work_metrics.cancelled_waits,
        (unsigned long)playback_work_metrics.cancelled_wait_us, (unsigned)(media_tracker.codec_ready_to_send != 0),
        (unsigned long)(media_tracker.codec_ready_to_send ? now - media_tracker.send_wait_start : 0),
        (unsigned long)playback_work_metrics.recovery_poll_ms, (unsigned)playback_work_metrics.recovery_active);
    else if (row == 2) write("[OUTPUT_RATE] eld=%u current_bps=%lu target_bps=%lu ceiling_bps=%lu changes=%lu errors=%lu active=%u frozen=%u reason=%u\n",
        (unsigned)eld, (unsigned long)(eld ? playback_bitrate.current : 0),
        (unsigned long)(eld ? playback_bitrate.target : 0),
        (unsigned long)(eld ? playback_bitrate.ceiling : 0), (unsigned long)playback_bitrate.changes,
        (unsigned long)playback_bitrate.errors, (unsigned)playback_bitrate.active,
        (unsigned)playback_bitrate.frozen, (unsigned)playback_bitrate.reason);
    else if (row == 3) write("[TAKEOVER] phase=%u claim_active=%u session=%lu revision=%lu cid=0x%04x seid=%u age_ms=%lu\n",
        (unsigned)playback_idle_phase, (unsigned)playback_claim.active,
        (unsigned long)playback_claim.session, (unsigned long)playback_claim.revision,
        (unsigned)playback_claim.cid, (unsigned)playback_claim.seid,
        (unsigned long)(playback_claim.active ? now-playback_idle_transition_since : 0));
    else if (row >= 6) playback_width_report(&playback_width, write, now);
#if AIRPODS_LEGACY_PHONE_RELAY
    else phone_sink_loss_report(write, row - 4);
#endif
}

uint16_t dongle_playback_adaptive_snapshot(uint8_t *out, uint16_t capacity) {
    if (!out || capacity < 64) return 0;
    memset(out, 0, 64); out[0] = 1;
    bool eld = cur_codec == 4 && handleAAC && a2dp_is_connected_flag;
    out[1] = eld ? (playback_bitrate.active ? 1u : 0u) | (playback_bitrate.frozen ? 2u : 0u) |
        (playback_bitrate.fault ? 4u : 0u) | (playback_bitrate.variable ? 8u : 0u) : 0;
    out[2] = eld ? playback_bitrate.reason : PLAYBACK_RATE_OFF;
    dongle_put32(out + 4, eld ? playback_bitrate.current : 0);
    dongle_put32(out + 8, eld ? playback_bitrate.ceiling : 0);
    dongle_put32(out + 12, eld ? playback_bitrate.target : 0);
    dongle_put32(out + 16, playback_bitrate.changes);
    dongle_put32(out + 20, playback_bitrate.errors);
    dongle_put32(out + 24, playback_bitrate.last_change);
    dongle_put32(out + 28, playback_bitrate.window_flushes);
    dongle_put32(out + 32, playback_bitrate.window_pressure);
    dongle_put32(out + 36, playback_bitrate.window_elapsed);
    dongle_put32(out + 40, 128000u);
    dongle_put32(out + 44, playback_bitrate.active && !playback_bitrate.frozen ?
        btstack_run_loop_get_time_ms() - playback_bitrate.clean_since : 0);
    dongle_put32(out + 52, bitrate_pressure);
    dongle_put32(out + 56, playback_bitrate.last_flushes);
    dongle_put32(out + 60, bitrate_radio_epoch);
    return 64;
}
uint16_t dongle_playback_status(uint8_t *out, uint16_t capacity) {
    if (!out || capacity<DONGLE_AUDIO_PROFILE_SIZE) return 0;
    memset(out,0,DONGLE_AUDIO_PROFILE_SIZE);
    out[DONGLE_AUDIO_PROFILE_OFFSET_VERSION]=DONGLE_AUDIO_PROFILE_VERSION;
    out[DONGLE_AUDIO_PROFILE_OFFSET_REQUESTED_CODEC]=playback_options.codec;
    out[DONGLE_AUDIO_PROFILE_OFFSET_ACTUAL_CODEC]=dongle_output_codec();
    out[DONGLE_AUDIO_PROFILE_OFFSET_RATE_MODE]=playback_options.rate_mode;
    dongle_put32(out+DONGLE_AUDIO_PROFILE_OFFSET_REQUESTED_BITRATE,playback_options.bitrate);
    dongle_put32(out+DONGLE_AUDIO_PROFILE_OFFSET_ACTUAL_BITRATE,actual_bitrate);
    out[DONGLE_AUDIO_PROFILE_OFFSET_GAME_MODE_REQUESTED]=playback_game.requested;
    out[DONGLE_AUDIO_PROFILE_OFFSET_GAME_MODE_STATE]=playback_game.phase;
    out[DONGLE_AUDIO_PROFILE_OFFSET_INPUT_OWNERSHIP]=playback_input();
    out[DONGLE_AUDIO_PROFILE_OFFSET_FLAGS]=(profile_pending ? DONGLE_AUDIO_PROFILE_FLAG_PROFILE_PENDING : 0) |
        (media_tracker.streaming ? DONGLE_AUDIO_PROFILE_FLAG_STREAMING : 0) |
        ((aacp_mic_requested() || aacp_mic_active()) ? DONGLE_AUDIO_PROFILE_FLAG_MICROPHONE : 0) |
        (playback_game_eligible() ? DONGLE_AUDIO_PROFILE_FLAG_GAME_MODE_SUPPORTED : 0);
    // reported_delay is UINT16_MAX until a report arrives, which is the protocol's unknown delay.
    out[DONGLE_AUDIO_PROFILE_OFFSET_DELAY_TENTHS_MILLISECONDS]=(uint8_t)reported_delay;
    out[DONGLE_AUDIO_PROFILE_OFFSET_DELAY_TENTHS_MILLISECONDS+1]=(uint8_t)(reported_delay>>8);
    out[DONGLE_AUDIO_PROFILE_OFFSET_STARTUP_PRIMING_MILLISECONDS]=DONGLE_AUDIO_PROFILE_STARTUP_PRIMING_MILLISECONDS;
    return DONGLE_AUDIO_PROFILE_SIZE;
}
uint16_t dongle_playback_inspect(uint8_t *out,uint16_t capacity) {
#ifdef HAVE_AAC_FDK
    if(cur_codec!=4)return 0;
    critical_section_enter_blocking(&playback_pcm_lock);
    uint16_t size=playback_inspect_pack(&playback_inspect,out,capacity,time_us_32(),
        media_tracker.rtp_timestamp,aacinf.confBuf,aacinf.confSize);
    if(size && inspect_enabled)out[2]|=2u;
    critical_section_exit(&playback_pcm_lock);
    return size;
#else
    (void)out;(void)capacity;return 0;
#endif
}
void dongle_playback_inspect_enable(bool enabled) {
    critical_section_enter_blocking(&playback_pcm_lock);
    inspect_deadline=btstack_run_loop_get_time_ms()+120000u;
    inspect_enabled=enabled;
    critical_section_exit(&playback_pcm_lock);
}
uint16_t dongle_playback_diagnostics(uint8_t *out, uint16_t capacity) {
    if (!out || capacity<DONGLE_PERFORMANCE_SIZE) return 0;
    memset(out,0,DONGLE_PERFORMANCE_SIZE);
    out[DONGLE_PERFORMANCE_OFFSET_VERSION]=DONGLE_PERFORMANCE_VERSION;
    out[DONGLE_PERFORMANCE_OFFSET_INPUT_OWNERSHIP]=playback_input();
    out[DONGLE_PERFORMANCE_OFFSET_ACTUAL_CODEC]=dongle_output_codec();
    out[DONGLE_PERFORMANCE_OFFSET_FLAGS]=(media_tracker.streaming ? DONGLE_PERFORMANCE_FLAG_STREAMING : 0) |
        ((aacp_mic_requested() || aacp_mic_active()) ? DONGLE_PERFORMANCE_FLAG_MICROPHONE : 0) |
        (phone_sink_connected() ? DONGLE_PERFORMANCE_FLAG_PHONE_CONNECTED : 0) |
        (aacp_control_ready() ? DONGLE_PERFORMANCE_FLAG_AACP_READY : 0);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_UPTIME_MILLISECONDS,btstack_run_loop_get_time_ms());
    if (playback_pcm_initialized) {
        critical_section_enter_blocking(&playback_pcm_lock);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_PCM_FRAMES_USED,playback_pcm.used);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_PCM_FRAMES_CAPACITY,playback_pcm.capacity);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_PCM_FRAMES_HIGH_WATER_MARK,playback_metrics.pcm_peak);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_PCM_UNDERFLOW_FRAMES,playback_metrics.pcm_underflows);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_PCM_DROPPED_FRAMES,playback_metrics.pcm_drops);
        critical_section_exit(&playback_pcm_lock);
    }
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_ENCODED_UNITS,playback_metrics.encoded_units);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_LAST_ENCODE_MICROSECONDS,playback_metrics.encoder_last_us);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_MAXIMUM_ENCODE_MICROSECONDS,playback_metrics.encoder_max_us);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_SEND_FAILURES,playback_metrics.send_failures);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_RECOVERY_REQUESTS,playback_metrics.recoveries);
    extern char end[], __StackLimit[];
    uint32_t heap=(uint32_t)((uintptr_t)__StackLimit-(uintptr_t)end);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_LINKED_HEAP_CAPACITY,heap);
    // mallinfo walks allocator free lists on the Bluetooth loop.
    if (dongle_audio_busy()) {
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_HEAP_ALLOCATED_BYTES,DONGLE_PERFORMANCE_UNAVAILABLE);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_HEAP_REMAINING_BYTES,DONGLE_PERFORMANCE_UNAVAILABLE);
        dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_ALLOCATOR_ARENA_BYTES,DONGLE_PERFORMANCE_UNAVAILABLE);
        return DONGLE_PERFORMANCE_SIZE;
    }
    struct mallinfo allocations=mallinfo();
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_HEAP_ALLOCATED_BYTES,(uint32_t)allocations.uordblks);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_HEAP_REMAINING_BYTES,(uint32_t)allocations.uordblks<=heap ?
        heap-(uint32_t)allocations.uordblks : DONGLE_PERFORMANCE_UNAVAILABLE);
    dongle_put32(out+DONGLE_PERFORMANCE_OFFSET_ALLOCATOR_ARENA_BYTES,(uint32_t)allocations.arena);
    return DONGLE_PERFORMANCE_SIZE;
}

void dongle_playback_usb_packet(uint32_t us, uint16_t frames, uint8_t format, uint8_t error) {
    uint32_t irq=save_and_disable_interrupts();
    if(error) {
        ++playback_trace.stats[error==2?TRACE_USB_SHORT:TRACE_USB_BAD];
        playback_trace_record(&playback_trace,us,TRACE_USB_ERROR,error,frames);
    } else {
        if(usb_last_arrival_us) {
            uint32_t gap=us-usb_last_arrival_us;
            if(gap>playback_trace.stats[TRACE_USB_GAP_US])playback_trace.stats[TRACE_USB_GAP_US]=gap;
        }
        usb_last_arrival_us=us;
        ++playback_trace.stats[TRACE_USB_PACKETS];
        playback_trace.stats[TRACE_USB_FRAMES]+=frames;
    }
    (void)format;
    restore_interrupts(irq);
}
void dongle_playback_usb_format(uint8_t format) {
    uint32_t irq=save_and_disable_interrupts();
    if(playback_trace.stats[TRACE_USB_FORMAT]!=format)
        playback_trace_record(&playback_trace,time_us_32(),TRACE_FORMAT,format,0);
    playback_trace.stats[TRACE_USB_FORMAT]=format;
    restore_interrupts(irq);
}
void dongle_playback_controller_event(const uint8_t *p,uint16_t size) {
    if(!p || size<2 || (unsigned)p[1]+2!=size)return;
    if(p[0]==0x11 && size==4) {
        PB_ADD(TRACE_FLUSHES,1);
        PB_EVENT(TRACE_FLUSH,(uint32_t)p[2]|(uint32_t)p[3]<<8,0);
    } else if(p[0]==0x13 && size>=3 && size==3u+4u*p[2]) {
        uint32_t count=0;
        for(unsigned i=0;i<p[2];++i)count+=(uint32_t)p[5+4*i]|(uint32_t)p[6+4*i]<<8;
        PB_ADD(TRACE_COMPLETED,count);
    }
}
bool dongle_playback_probe_armed(void) { return late_packet.state == LATE_PACKET_ARMED; }
void dongle_playback_probe_phase(uint8_t group) {
    if (!dongle_playback_probe_armed()) return;
    uint32_t now=time_us_32();
    playback_late_work_until(&late_packet,now);
    late_packet.phase=group;
    late_packet.phase_start_us=now;
}
uint16_t dongle_playback_late_packet(bool arm, uint8_t *out, uint16_t capacity) {
    if (!out || capacity < PLAYBACK_LATE_PACKET_SIZE) return 0;
    if (arm) {
        hci_transport_cyw43_forget_rtp();
        late_packet = (playback_late_packet_t){.state=LATE_PACKET_ARMED};
    }
    memset(out, 0, PLAYBACK_LATE_PACKET_SIZE);
    out[0] = 1;
    out[1] = late_packet.state;
    if (late_packet.state != LATE_PACKET_CAPTURED) return PLAYBACK_LATE_PACKET_SIZE;
    out[2] = late_packet.game_phase;
    out[3] = late_packet.adjusting;
    out[4] = (uint8_t)late_packet.avdtp_cid;
    out[5] = (uint8_t)(late_packet.avdtp_cid >> 8);
    out[6] = late_packet.seid;
    const uint32_t values[] = {late_packet.rtp, late_packet.previous_us, late_packet.prepare_us,
        late_packet.encode_start_us, late_packet.encode_end_us, late_packet.request_us,
        late_packet.callback_us, late_packet.submitted_us, late_packet.usb_frames,
        late_packet.debt_frames, late_packet.pcm_used};
    for (unsigned i=0; i<sizeof(values)/sizeof(values[0]); ++i)
        dongle_put32(out+8+4*i, values[i]);
    if (late_packet.bus_watched) {
        uint32_t accepted=0, committed=0;
        bool done=hci_transport_cyw43_rtp_times(&accepted, &committed);
        out[52]=1u | (done ? 2u : 0u);
        dongle_put32(out+56, accepted);
        if (done) dongle_put32(out+60, committed);
    }
    out[64]=late_packet.longest_phase;
    dongle_put32(out+68,late_packet.longest_start_us);
    dongle_put32(out+72,late_packet.longest_us);
    return PLAYBACK_LATE_PACKET_SIZE;
}
uint16_t dongle_playback_trace(uint8_t *out,uint16_t capacity) {
    if(!out || capacity<PLAYBACK_TRACE_SIZE)return 0;
    ble_scan_stats_t scan;
    ble_scan_get_stats(&scan);
    uint32_t irq=save_and_disable_interrupts();
    playback_trace.stats[TRACE_BLE_SCANNING]=scan.scan_requested;
    uint16_t result=playback_trace_pack(&playback_trace,out,capacity,time_us_32(),
        playback_pcm.used,media_tracker.samples_ready,playback_game.phase,media_tracker.rtp_timestamp);
    restore_interrupts(irq);
    return result;
}

uint16_t dongle_playback_incident(uint8_t *out, uint16_t capacity) {
    return playback_trace_pack_incident(&playback_trace,out,capacity);
}

uint16_t dongle_playback_usb_queue(uint8_t *out, uint16_t capacity) {
#if AIRPODS_USB_EXPLICIT_FEEDBACK && AIRPODS_PIXEL_PACKET_PACING
    if (!out || capacity < 12) return 0;
    critical_section_enter_blocking(&playback_pcm_lock);
    out[0] = 1;
    out[1] = is_usb_streaming && cur_codec == 4 && !phone_active && !call_active &&
        playback_pcm.primed_on_wire && !playback_adjust_busy(&playback_adjust) &&
        usb_clock.filter_updated_us && time_us_32() - usb_clock.filter_updated_us < 50000u;
    out[2] = (uint8_t)PLAYBACK_USB_RESERVE;
    out[3] = (uint8_t)(PLAYBACK_USB_RESERVE >> 8);
    dongle_put32(out + 4, (uint32_t)usb_clock.fill_q8);
    dongle_put32(out + 8, playback_pcm.usb_pacing_reserve);
    critical_section_exit(&playback_pcm_lock);
    return 12;
#else
    (void)out;
    (void)capacity;
    return 0;
#endif
}


int btstack_main(int argc, const char * argv[]){
    // BTstack's conventional entry signature; main.c passes no arguments.
    (void)argc;
    (void)argv;

    playback_preferences_load();

#if AIRPODS_EXPERIMENTAL_RADIO0076
    radio0076_register_gate();
#endif
    l2cap_init();
#if AIRPODS_LEGACY_PHONE_RELAY
    rfcomm_init();
#endif
    aacp_init();
    ble_scan_init();
    bt_hci_init();

    // Audio source to the AirPods.
    avdtp_source_init();
    avdtp_source_register_packet_handler(&packet_handler);

    avrcp_connection_init();

    // Initialize SDP
    sdp_init();

    // Device ID (DID) record advertising Apple as the vendor (0x004C). Several
    // AACP features are gated on the host's DID VendorID being Apple.
    static uint8_t sdp_device_id_service_buffer[100];
    memset(sdp_device_id_service_buffer, 0, sizeof(sdp_device_id_service_buffer));
    device_id_create_sdp_record(sdp_device_id_service_buffer, 0x10005,
                                DEVICE_ID_VENDOR_ID_SOURCE_BLUETOOTH, 0x004C, 0x0000, 0x0000);
    sdp_register_service(sdp_device_id_service_buffer);

    memset(sdp_avdtp_source_service_buffer, 0, sizeof(sdp_avdtp_source_service_buffer));
    a2dp_source_create_sdp_record(sdp_avdtp_source_service_buffer, 0x10002, AVDTP_SOURCE_FEATURE_MASK_PLAYER, NULL, NULL);
    sdp_register_service(sdp_avdtp_source_service_buffer);

    avrcp_connection_register_service_records();

#if AIRPODS_LEGACY_PHONE_RELAY
    if (!phone_sink_init()) return 1;
    if (!phone_call_init()) return 1;
#endif


#ifdef HAVE_BTSTACK_STDIN
    bluetooth_debug_console_init();
#endif

    // turn on!
    hci_power_control(HCI_POWER_ON);

    return 0;

}
