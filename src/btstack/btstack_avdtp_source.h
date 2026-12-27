//
// Created by Sean on 8/7/23.
//

#ifndef PICOW_USB_BT_AUDIO_SSP_COUNTER_H
#define PICOW_USB_BT_AUDIO_SSP_COUNTER_H

#include <stdint.h>
#include "../diagnostic_report.h"
#include <stdbool.h>

// The float PCM pool supports priming; live USB occupancy is bounded separately.
#define AUDIO_SLOT_COUNT_SBC   8
#define AUDIO_SLOT_COUNT_AAC   8
#define AUDIO_SLOT_COUNT_ELD   16
#define AUDIO_SLOT_MAX_SAMPLES 1024
#define AUDIO_SLOT_MAX_INT16   (AUDIO_SLOT_MAX_SAMPLES * 2)

// Slot queue API (multicore-safe)
void audio_slot_queue_init(void);
#if AIRPODS_USB_EXPLICIT_FEEDBACK
uint32_t audio_slot_usb_feedback_q16(uint32_t now_us);
#endif
void audio_slot_push_samples(const int16_t *src, uint16_t stereo_pair_count);
void audio_slot_push_float(const float *src, uint16_t stereo_pair_count);
void audio_slot_usb_reset(void);

bool check_is_streaming();
// Sample under the Bluetooth lock. Includes pending audio routes and transitions.
bool dongle_audio_busy(void);
bool dongle_playback_transitioning(void);
// Capture startup waits for normal buffering; cleanup requires a confirmed media restart.
bool dongle_playback_mic_ready(void);
void dongle_playback_mic_request_changed(void);
bool dongle_playback_mic_recover(void);
uint32_t dongle_playback_mic_recovery_revision(void);
void dongle_playback_mic_recovery_abort(void);

void set_bt_volume(int16_t db256);
bool get_bt_volume(uint8_t *level);
void bt_volume_poll(void);
void bt_volume_cancel_phone(void);
uint8_t dongle_volume_request(uint8_t client,const uint8_t *p,uint16_t size,
                             uint8_t *out,uint16_t capacity,uint16_t *length);
uint16_t dongle_volume_snapshot(uint8_t client,uint8_t *out,uint16_t capacity);
void dongle_volume_client_disconnect(uint8_t client);

void set_usb_streaming(bool flag);
bool get_usb_streaming(void);
bool bridge_call_open(void);
bool bridge_call_ready(void);
void bridge_call_stop(void);
void bridge_call_pcm_push(const int16_t *stereo, uint16_t frames);

bool * get_is_bt_sink_volume_changed_ptr();

int btstack_main(int argc, const char * argv[]);

bool avdtp_disconnect_and_scan(void);

bool gap_start_scanning(void);

bool get_a2dp_connected_flag();
uint8_t dongle_output_codec(void);
uint8_t dongle_playback_configure(uint8_t codec, uint8_t rate_mode, uint32_t bitrate);
uint8_t dongle_playback_game_mode(bool enabled);
uint8_t dongle_playback_game_buffer(bool set, uint8_t milliseconds, uint8_t *current);
uint8_t dongle_playback_restart_audio(bool start, uint32_t request_id, uint8_t out[8]);
uint8_t dongle_playback_game_toggle(void);
bool dongle_playback_defer_scan(void);
bool dongle_playback_narrow_scan(void);
bool dongle_playback_conversation_duck(uint32_t now);
// Returns eligibility and separately reports the current local media CID, even before Game Mode starts.
bool dongle_playback_priority_scope(uint16_t *media_cid);
bool dongle_playback_game_timing(void);
uint16_t dongle_playback_status(uint8_t *out, uint16_t capacity);
void dongle_playback_connect_requested(void);
void dongle_playback_handoff_returned(void);
void dongle_playback_shared_pause(void);
bool dongle_playback_shared_pause_recent(void);
uint16_t dongle_routing_snapshot(uint8_t *out, uint16_t capacity);
uint8_t dongle_routing_request(uint8_t action, uint32_t expected, uint32_t nonce);
uint8_t dongle_reconnect_policy(bool set, bool automatic, bool *current);
uint16_t dongle_playback_diagnostics(uint8_t *out, uint16_t capacity);
uint16_t dongle_playback_adaptive_snapshot(uint8_t *out, uint16_t capacity);
// Main thread under the Bluetooth lock; cumulative diagnostics for an explicit w request.
void dongle_playback_work_report(diagnostic_write_t write, unsigned row);
uint16_t dongle_playback_trace(uint8_t *out, uint16_t capacity);
uint16_t dongle_playback_incident(uint8_t *out, uint16_t capacity);
uint16_t dongle_playback_usb_queue(uint8_t *out, uint16_t capacity);
uint16_t dongle_playback_late_packet(bool arm, uint8_t *out, uint16_t capacity);
enum { DONGLE_PLAYBACK_WORK_NONE, DONGLE_PLAYBACK_WORK_CONTROL, DONGLE_PLAYBACK_WORK_CDC };
bool dongle_playback_probe_armed(void);
void dongle_playback_probe_phase(uint8_t group);
uint16_t dongle_playback_inspect(uint8_t *out, uint16_t capacity);
void dongle_playback_inspect_enable(bool enabled);
void dongle_playback_usb_packet(uint32_t us, uint16_t frames, uint8_t format, uint8_t error);
void dongle_playback_usb_format(uint8_t format);
void dongle_playback_airpods_credits(uint32_t gap_ms, uint16_t packets);
void dongle_playback_controller_event(const uint8_t *packet, uint16_t size);
void dongle_playback_poll(void);
// Current AACP reports and accepted scalar sends, under the Bluetooth lock.
void dongle_playback_accessory_event(const uint8_t *packet,uint16_t size);
// Main thread: complete under the CYW43 lock, run pure AAC encoding after releasing it.
void dongle_playback_encode_complete(void);
bool dongle_playback_encode_run(void);
bool dongle_playback_take_usb_send_wake(void);
void dongle_playback_encode_due(void);
bool dongle_playback_usb_grant_due(uint32_t lock_started_us);
bool dongle_playback_usb_duplex_due(void);
bool dongle_playback_prepare_duplex_pair(void);
uint32_t dongle_playback_encode_cancelled(void);
// AACP routing callback under the Bluetooth lock; retain signaling/control.
void dongle_playback_ownership_changed(bool owned);

void a2dp_source_reconnect();

void avdtp_source_establish_stream();

void set_next_capablity_and_start_stream();



bool get_allow_switch_slot();


void increase_vol_by_key();
bool bt_volume_usb_ready(void);
bool bt_volume_native_readback_pending(void);
void bt_volume_report(diagnostic_write_t write, unsigned row);
// Main/BT context only; explicit manual capture, separate from ordinary status.
uint32_t bt_volume_trace_control(bool arm);
bool bt_volume_trace_take(uint32_t out[4]);
void set_bt_volume_from_usb(int16_t db256, uint32_t revision, uint32_t generation, uint32_t received_ms);

void decrease_vol_by_key();

#endif //PICOW_USB_BT_AUDIO_SSP_COUNTER_H
