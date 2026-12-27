// SPDX-License-Identifier: GPL-3.0-only
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#define AVDTP_SI_SUSPEND 9
#include "playback_restart_state.inc"
static void playback_restart_program_sent(bool warm) {(void)warm;}
static bool playback_restart_automatic(void) {return false;}
#include "playback_work_metrics.inc"
#include "../src/btstack/playback_eld.h"
#include "../src/btstack/playback_continuity.h"
#include "../src/btstack/playback_adjust.h"
#include "../src/btstack/playback_options.h"
#include "playback_test_hooks.h"
#include "../src/runtime_watch.h"
#include "../src/btstack/playback_inspect.h"
#include "../src/btstack/playback_pcm.h"
#include "../src/btstack/playback_duck.h"
static playback_inspect_t playback_inspect;
#ifdef PLAYBACK_PIPELINE
static playback_pcm_t playback_pcm;
static playback_resample_t encoder_resample;
static uint16_t reported_delay = 1500;
#endif
static bool inspect_enabled;
static playback_adjust_t playback_adjust;
static playback_game_t playback_game;
static playback_continuity_t output_continuity;

#define HAVE_AAC_FDK
#define AVDTP_CODEC_SBC 1
#define AVDTP_CODEC_MPEG_1_2_AUDIO 2
#define AVDTP_CODEC_ATRAC_FAMILY 3
#define AVDTP_CODEC_NON_A2DP 4
#define AVDTP_CODEC_MPEG_2_4_AAC 5
#define A2DP_CODEC_VENDOR_ID_APPLE 76
#define A2DP_APPLE_CODEC_AAC_ELD 32769
#define ERROR_CODE_SUCCESS 0
#define SUSPEND_RECOVERY_TIMEOUT_MS 3000
#define AUDIO_SLOT_MAX_SAMPLES 1024
#define btstack_assert assert
#define IN_AUDIO_DATA 0
#define OUT_BITSTREAM_DATA 1
#define AACENC_OK 0
typedef int AACENC_ERROR;
typedef void *HANDLE_AACENCODER;
typedef struct { int numBufs; void **bufs; int *bufferIdentifiers, *bufSizes, *bufElSizes; } AACENC_BufDesc;
typedef struct { unsigned numInSamples; } AACENC_InArgs;
typedef struct { int numOutBytes, numInSamples; } AACENC_OutArgs;
static void *handleAAC = (void *)1;
static struct { unsigned inputChannels; } aacinf = {2};
static struct { bool rate_mode; } playback_options;
static bool bt_locked = true, encode_in_progress;
static uint32_t control_session = 1, usb_playback_revision = 1;
static struct {uint32_t epoch;} playback_accessory;
static playback_duck_t sbc_duck = {.gain=PLAYBACK_DUCK_UNITY, .target=PLAYBACK_DUCK_UNITY};
static bool accessory_duck_enabled;
static bool playback_accessory_duck(void) {return accessory_duck_enabled;}
#ifdef PLAYBACK_PIPELINE
static void playback_accessory_signal(const void *,uint16_t,bool);
#endif
static uint32_t aacp_control_session(void) {return control_session;}
static uint32_t owner_visit;
static uint32_t aacp_audio_ownership_epoch(void) {return owner_visit;}
static void (*encode_hook)(void);
static void (*pcm_read_hook)(void), (*pcm_lock_hook)(void);
static unsigned encoder_closes, encoder_resets, configuration_callbacks;
static unsigned encoder_errors;
static bool allow_encoder_failure, encode_zero;
static int encode_error, encode_consumed_delta;
static uint8_t last_configuration;
#include "playback_encoder_state.inc"
static uint16_t aaceld_frame_sequence;
static bool aaceld_variable_allowed;
static uint32_t now, consumed, emitted, frame_size, sample_frames, send_failures;
static uint16_t sbc_frame_bytes;
static unsigned encode_calls, eld_packets, eld_units;
static unsigned rtp_skipped_numbers;
static uint16_t eld_sequence;
static bool send_requested, phone_opened, recovery_reset_encoder, suspend_recovery_pending;
static bool phone_active, phone_output_recovery, phone_buffer_started;
static bool audio_owned = true;
static bool aacp_audio_owned(void) {return audio_owned;}
static bool call_active, call_opened;
static uint16_t phone_output_recovery_cid;
static uint32_t phone_output_recovery_since;
static uint8_t phone_output_recovery_peer[6], cur_active_device[6];
static bool bridge_phone_ready(void) {return phone_active;}
static bool profile_pending, a2dp_connect_pending;
static bool mic_usb_receiving, mic_stopping, mic_restoring;
static uint16_t receiver_buffer_ms;
static uint16_t aacp_receive_buffer_last(void) {return receiver_buffer_ms;}
static atomic_bool usb_send_wake;
static bool usb_mic_requested(void) {return mic_usb_receiving;}
static bool aacp_mic_requested(void) {return mic_usb_receiving;}
static bool aacp_mic_active(void) {return mic_usb_receiving || mic_stopping || mic_restoring;}
static bool aacp_mic_uplink_active(void) {return mic_usb_receiving || mic_stopping;}
static bool allow_recovery, synchronous_request;
static unsigned request_depth;
static unsigned scheduled_interval, source_consumed;
static unsigned audio_timer_interval, acc_num_simples, cur_codec, aaceld_bitrate = 256000;
enum { PLAYBACK_RUNNING, PLAYBACK_SUSPENDING, PLAYBACK_SUSPENDED, PLAYBACK_STARTING, PLAYBACK_CLAIMING };
static unsigned playback_idle_phase;
typedef struct { void *context; uint32_t timeout; } btstack_timer_source_t;
typedef struct { uint8_t *media_codec_information; } adtvp_media_codec_capabilities_t;
typedef unsigned avdtp_media_codec_type_t;
typedef struct {
    unsigned avdtp_cid, local_seid;
    uint32_t time_audio_data_sent, acc_num_missed_samples, samples_ready;
    uint64_t sample_debt;
    btstack_timer_source_t audio_timer;
    bool streaming, sent_valid, usb_due;
    int max_media_payload_size;
    uint32_t send_wait_start, rtp_timestamp;
    uint16_t usb_trim_credit;
    uint32_t usb_duplex_catchup;
    uint32_t usb_duplex_retained_epoch, usb_duplex_retained_mic, usb_duplex_retained_send;
    uint32_t usb_duplex_drain_epoch, usb_duplex_drain_start;
    uint32_t usb_duplex_drain_send, usb_duplex_drain_debt;
    uint8_t codec_storage[986];
    uint16_t codec_storage_count, codec_num_frames;
    uint8_t codec_ready_to_send;
} a2dp_media_sending_context_t;
static a2dp_media_sending_context_t media_tracker;
static void playback_adjust_cancel_stream(a2dp_media_sending_context_t *,uint32_t,uint8_t);
static bool a2dp_is_connected_flag = true;
#ifndef PLAYBACK_PIPELINE
static bool is_usb_streaming;
static unsigned usb_recovery_drops;
static bool playback_usb_duplex_headroom(void) {return false;}
static struct { uint16_t used, priming; bool primed_on_wire; } playback_pcm;
static unsigned playback_pcm_lock;
static void critical_section_enter_blocking(void *p) {
    (void)p;assert(bt_locked);if(pcm_lock_hook)pcm_lock_hook();
}
static void critical_section_exit(void *p) {(void)p;assert(bt_locked);}
#endif
static struct { unsigned encoded_units, recoveries, send_failures;
    uint32_t pcm_peak,pcm_drops,pcm_underflows; } playback_metrics;
static playback_encoder_pcm_t encoder_pcm;
static struct endpoint {
    struct { struct { unsigned media_codec_type; } media_codec; } remote_configuration;
    struct { struct { adtvp_media_codec_capabilities_t media_codec; } capabilities; } sep;
} endpoint;
static struct { struct endpoint *local_stream_endpoint; } sc = {&endpoint};
static btstack_timer_source_t suspend_recovery_timer;
static void btstack_run_loop_set_timer(void *a, unsigned b) {
    ((btstack_timer_source_t *)a)->timeout=now+b+1;
    scheduled_interval=b+1;
}
static void btstack_run_loop_add_timer(void *a) { (void)a; }
static void btstack_run_loop_remove_timer(void *a) { (void)a; }
static void *btstack_run_loop_get_timer_context(btstack_timer_source_t *t) { return t->context; }
static bool tick_after_clock_read;
static uint32_t btstack_run_loop_get_time_ms(void) {
    uint32_t sampled = now;
    if (tick_after_clock_read) {
        ++now;
        tick_after_clock_read = false;
    }
    return sampled;
}
static unsigned a2dp_sample_rate(void) { return 48000; }
static bool is_streaming;
static void playback_idle_reset(void) { playback_idle_phase = PLAYBACK_RUNNING; }
static void playback_usb_verify_cancel(void) {}
static void a2dp_demo_timer_stop(a2dp_media_sending_context_t *context);
static unsigned avdtp_source_suspend(unsigned a, unsigned b) { (void)a; (void)b; assert(allow_recovery); return 0; }
static void aacp_disconnect(void) { assert(false); }
static void a2dp_source_disconnect(unsigned a) { (void)a; assert(false); }
static void suspend_recovery_handler(btstack_timer_source_t *a) { (void)a; }
static void btstack_run_loop_set_timer_handler(void *a, void (*b)(btstack_timer_source_t *)) { (void)a; (void)b; }
static unsigned btstack_sbc_encoder_num_audio_frames(void) { return sample_frames; }
static int btstack_sbc_encoder_sbc_buffer_length(void) { return (int)frame_size; }
static uint8_t *btstack_sbc_encoder_sbc_buffer(void) { static uint8_t bytes[128]; return bytes; }
static void btstack_sbc_encoder_process_data(void *a) { (void)a; }
static unsigned time_us_32(void) { return now*1000u; }
static uint8_t test_acl_buffer[4];
static uint8_t *hci_get_outgoing_packet_buffer(void) { return test_acl_buffer; }
static bool hci_transport_cyw43_watch_rtp(const uint8_t *acl,uint32_t rtp,uint16_t size) {
    assert(acl==test_acl_buffer && rtp==media_tracker.rtp_timestamp &&
           size==12u+media_tracker.codec_storage_count);
    return true;
}
static void playback_encode_measured(unsigned a) { (void)a; }
#ifndef PLAYBACK_PIPELINE
static bool playback_repair_grant(void) {return true;}
static uint16_t audio_pcm_read(uint16_t frames) {
    uint16_t source_frames=frames*playback_adjust_interval(&playback_adjust)/10u;
    consumed+=frames;
    source_consumed+=source_frames;
    if(pcm_read_hook)pcm_read_hook();
    return source_frames;
}
#else
#include "../src/btstack/playback_pcm.h"
#include "../src/tinyusb/dongle_protocol.h"

static playback_usb_clock_t usb_clock;
static playback_trace_t playback_trace;
#undef PB_ADD
#undef PB_MAX
#undef PB_EVENT
#define PB_ADD(stat,value) (playback_trace.stats[stat]+=(value))
#define PB_MAX(stat,value) do {uint32_t v=(value);if(v>playback_trace.stats[stat])playback_trace.stats[stat]=v;}while(0)
#define PB_EVENT(kind,a,b) playback_trace_record(&playback_trace,time_us_32(),kind,a,b)
static unsigned playback_pcm_lock,usb_recovery_drops,pcm_frame_samples=480;
#define AUDIO_SLOT_COUNT_ELD 16
static unsigned active_slot_count = AUDIO_SLOT_COUNT_ELD;
static bool is_usb_streaming=true;
static bool playback_released;
static uint32_t mic_last_publication;
static bool aacp_mic_usb_receiving(void) {
    return mic_usb_receiving && (!mic_last_publication || now - mic_last_publication < 150u);
}
#ifdef PLAYBACK_REAL_PHONE
#include "btstack_resample.h"
#include "../src/btstack/phone_clock.h"
static phone_clock_t phone_clock;
static btstack_resample_t phone_resampler;
#else
static struct { unsigned unused; } phone_clock;
static unsigned phone_resampler;
static unsigned phone_clock_prefill(unsigned frames) {(void)frames;return 1440;}
static unsigned phone_clock_update(void *clock,unsigned remaining,unsigned frames) {
    (void)clock;(void)remaining;(void)frames;return 65536;
}
static void btstack_resample_set_factor(void *resampler,unsigned rate) {(void)resampler;(void)rate;}
#endif
static bool pcm_locked;
static void phone_sink_record_loss(bool overflow,uint32_t frames,uint32_t fill,uint32_t debt) {
    (void)overflow;(void)frames;(void)fill;(void)debt;
    assert(phone_active && !call_active && !is_usb_streaming);
}
static void pipeline_filter_cost(void);
static void critical_section_enter_blocking(void *p) {(void)p;if(pcm_lock_hook)pcm_lock_hook();assert(!pcm_locked);pcm_locked=true;}
static void critical_section_exit(void *p) {(void)p;assert(pcm_locked);pcm_locked=false;}
static void pipeline_render(const playback_resample_t *work,int16_t *dst) {
    assert(!pcm_locked);playback_pcm_render(work,dst);
    pipeline_filter_cost();
    if(pcm_read_hook)pcm_read_hook();
}
static void pipeline_render_q31(const playback_resample_t *work,int32_t *dst) {
    assert(!pcm_locked);playback_pcm_render_q31(work,dst);
    pipeline_filter_cost();
    if(pcm_read_hook)pcm_read_hook();
}
#define playback_pcm_render pipeline_render
#define playback_pcm_render_q31 pipeline_render_q31
static void playback_prepare_packet(a2dp_media_sending_context_t *,uint32_t);
static bool playback_encoder_scope_current(void);
static bool playback_eld_steady_route(void);
static void playback_transport_recover(a2dp_media_sending_context_t *);
static uint32_t game_session=1;
static bool control_ready=true;
static bool aacp_control_ready(void) {return control_ready;}
static bool restart_current;
static bool playback_restart_current(void) {assert(!pcm_locked);return restart_current;}
static bool repair_allowed;
static uint32_t repair_serial, repair_mic;
static uint32_t delay_revision, repair_refreshes;
static uint8_t refresh_result;
static uint8_t aacp_refresh_normal_buffer(void) {
    assert(!pcm_locked);
    ++repair_refreshes;
    return refresh_result;
}
static uint32_t aacp_receive_buffer_serial(void) {return repair_serial;}
static uint32_t usb_mic_request_generation(void) {return repair_mic;}
static uint16_t playback_repair_channel(bool starting) {
    (void)starting;
    return repair_allowed && !mic_usb_receiving && audio_owned && is_usb_streaming ? 1u : 0u;
}
static void playback_repair_queue_snapshot(bool returned) {(void)returned;assert(!pcm_locked);}
static bool playback_repair_headroom(void);
#include "playback_pipeline.inc"
static void pipeline_encode(AACENC_BufDesc *,AACENC_InArgs *);
static void pipeline_received(unsigned frames);
static void pipeline_request(void);
#endif
static void a2dp_demo_send_media_packet(void);
static void a2dp_source_stream_endpoint_request_can_send_now(unsigned a, unsigned b) {
    (void)a; (void)b;
    if (!synchronous_request) {
        send_requested=true;
#ifdef PLAYBACK_PIPELINE
        pipeline_request();
#endif
        return;
    }
    assert(++request_depth == 1); // A failed send must not recursively request another callback.
    a2dp_demo_send_media_packet();
    --request_depth;
}
static unsigned get_vendor_id(void *a) { (void)a; return A2DP_CODEC_VENDOR_ID_APPLE; }
static unsigned get_codec_id(void *a) { (void)a; return A2DP_APPLE_CODEC_AAC_ELD; }
static void playback_media_sent(void) {
#ifdef PLAYBACK_PIPELINE
    playback_pcm_sent(&playback_pcm);
#endif
}
#ifdef PLAYBACK_SDK_RTP
void rtp_sdk_test_open(uint16_t next_sequence);
void rtp_sdk_test_can_send(bool available);
const uint8_t *rtp_sdk_test_last_packet(uint16_t *size);
uint8_t avdtp_source_stream_send_media_payload_rtp(uint16_t,uint8_t,uint8_t,uint32_t,const uint8_t *,uint16_t);
uint8_t avdtp_source_stream_send_media_payload_rtp_with_skip(uint16_t,uint8_t,uint8_t,uint32_t,const uint8_t *,uint16_t,uint16_t);
enum { SDK_RTP_FIRST = 0xffea };
static bool sdk_check_sequence;
static unsigned sdk_expected_offset;
#endif
static unsigned test_submit_rtp(unsigned a, unsigned b, unsigned c, unsigned timestamp,
    const uint8_t *packet, unsigned length, bool explicit_skip, uint16_t skip) {
    (void)a; (void)b; (void)c;
    assert(timestamp == emitted);
    assert(length <= (unsigned)media_tracker.max_media_payload_size);
#ifdef PLAYBACK_SDK_RTP
    rtp_sdk_test_can_send(!send_failures);
    uint8_t status=explicit_skip ? avdtp_source_stream_send_media_payload_rtp_with_skip(a,b,c,timestamp,packet,length,skip)
                         : avdtp_source_stream_send_media_payload_rtp(a,b,c,timestamp,packet,length);
    if (send_failures) { --send_failures; assert(status!=0); return status; }
    assert(status==0);
    uint16_t size;
    const uint8_t *rtp=rtp_sdk_test_last_packet(&size);
    assert(size==12u+length && rtp[0]==0x80 && rtp[1]==0x60);
    uint16_t seq=(uint16_t)((uint16_t)rtp[2]<<8 | rtp[3]);
    if (sdk_check_sequence) {
        assert(seq==(uint16_t)(SDK_RTP_FIRST+eld_packets+sdk_expected_offset));
    }
    assert(((uint32_t)rtp[4]<<24 | (uint32_t)rtp[5]<<16 | (uint32_t)rtp[6]<<8 | rtp[7])==timestamp);
    assert(!memcmp(packet,rtp+12,length));
    packet=rtp+12;
#else
    (void)explicit_skip;
    if (send_failures) { --send_failures; return 1; }
#endif
    rtp_skipped_numbers += skip;
    if (cur_codec == 1) {
        assert(packet[0] >= 1 && packet[0] <= 15);
        assert(length == 1 + packet[0] * frame_size);
        emitted += packet[0] * sample_frames;
    } else {
        if (cur_codec == 4) {
            unsigned offset=0,units=0;
            while(offset<length) {
                assert(length-offset>=4);
                assert(packet[offset]==(uint8_t)(0xb0|(eld_sequence>>8)));
                assert(packet[offset+1]==(uint8_t)eld_sequence);
                assert((packet[offset+2]&0xf8)==0x10);
                unsigned bytes=((packet[offset+2]&7u)<<8)|packet[offset+3];
                assert(bytes && bytes<=length-offset-4);
                for(unsigned i=0;i<bytes;++i)assert(packet[offset+4+i]==(uint8_t)eld_units);
                offset+=4+bytes;++units;++eld_units;eld_sequence=(eld_sequence+1)&0xfff;
            }
            assert(units==media_tracker.codec_num_frames);++eld_packets;
        }
        emitted += media_tracker.codec_num_frames * sample_frames;
    }
#ifdef PLAYBACK_PIPELINE
    pipeline_received(media_tracker.codec_num_frames*sample_frames);
#endif
    return 0;
}
static void (*submit_hook)(void);
static unsigned a2dp_source_stream_send_media_payload_rtp(unsigned a, unsigned b, unsigned marker,
    unsigned timestamp, uint8_t *packet, unsigned length) {
    unsigned status = test_submit_rtp(a,b,marker,timestamp,packet,length,false,0);
    if (submit_hook) submit_hook();
    return status;
}
#ifdef PLAYBACK_PIPELINE
static atomic_uint usb_signal_stamp,usb_program_stamp;
static bool mic_prepare_open,mic_recovery_pending;
static struct {bool needed,queued;} usb_game_verification;
#include "playback_eld_rtp.inc"
#endif
static int playback_encoder_failed(a2dp_media_sending_context_t *context) {
    assert(allow_encoder_failure);++encoder_errors;a2dp_demo_timer_stop(context);return -1;
}
static void aacEncClose(void **handle) {
    assert(bt_locked && !encode_in_progress);
    ++encoder_closes; *handle = NULL;
}
#include "playback_encoder_reset_guard.inc"
static bool aaceld_encoder_init(void) {
    if(production_encoder_reset_guard())return true;
    assert(bt_locked && !encode_in_progress);
    ++encoder_resets; handleAAC = (void *)1; return true;
}
#define HCI_EVENT_PACKET 4
static uint16_t little_endian_read_16(const uint8_t *data, unsigned offset) {
    return data[offset] | (uint16_t)data[offset + 1] << 8;
}
static void packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)type; (void)channel;
    assert(bt_locked && !encode_in_progress); ++configuration_callbacks;
    last_configuration=size>5?packet[5]:0;
}
static AACENC_ERROR aacEncEncode(void *handle, AACENC_BufDesc *input, AACENC_BufDesc *output,
    AACENC_InArgs *args, AACENC_OutArgs *result) {
    (void)handle; (void)input;
    assert(!bt_locked && !encode_in_progress);
    encode_in_progress = true;
    if (encode_hook) encode_hook();
#ifdef PLAYBACK_PIPELINE
    pipeline_encode(input,args);
#endif
    assert(args->numInSamples == sample_frames * 2);
    unsigned bytes = frame_size - (cur_codec == 4 ? 4 : 0);
    assert(output->bufSizes[0] >= (int)bytes);
    // The byte tag checks committed packet order; canceled jobs never go on air.
    uint8_t tag=cur_codec==4?(uint8_t)(emitted/sample_frames+media_tracker.codec_num_frames):(uint8_t)encode_calls;
    ++encode_calls;memset(output->bufs[0],tag,bytes);
    result->numOutBytes = encode_zero?0:(int)bytes;
    result->numInSamples = (int)args->numInSamples+encode_consumed_delta;
    encode_in_progress = false;
    return encode_error;
}
#include "playback_timing.inc"
#include "playback_encoder_job.inc"

static void complete_test_encode(void) {
    assert(bt_locked);
    bt_locked = false; dongle_playback_encode_run(); bt_locked = true;
    dongle_playback_encode_complete();
}
static void prepare_test_packet(a2dp_media_sending_context_t *context, uint32_t time) {
    playback_prepare_packet(context, time);
    complete_test_encode();
    playback_prepare_packet(context, time);
}
#define playback_prepare_packet prepare_test_packet

static void drain(void) {
    unsigned limit=sample_frames*4;
    if(limit<1920)limit=1920;
    if(media_tracker.samples_ready>limit)media_tracker.samples_ready=limit;
    unsigned budget = 100;
    while (send_requested || playback_work_pending || playback_encoder_busy() ||
           (!media_tracker.codec_ready_to_send && media_tracker.samples_ready>=sample_frames)) {
        assert(budget--);
        if(playback_work_pending || playback_encoder_busy() ||
           (!media_tracker.codec_ready_to_send && media_tracker.samples_ready>=sample_frames)) {
            playback_work_pending=false;
            playback_prepare_packet(&media_tracker,now);
        }
        if(!send_requested)continue;
        send_requested = false;
        a2dp_demo_send_media_packet();
        if (media_tracker.codec_ready_to_send == 2) {
            assert(!send_requested); // Failed sends must return before the main loop retries.
            playback_prepare_packet(&media_tracker, now);
        }
    }
}
static void initialize(unsigned codec, unsigned samples, unsigned bytes, unsigned interval, unsigned mtu) {
#ifdef PLAYBACK_PIPELINE
    stream_repair=(playback_stream_repair_t){0};
    repair_allowed=false;
    mic_last_publication=0;
    repair_serial=repair_mic=0;
    refresh_result=DONGLE_ACCEPTED;
    repair_refreshes=0;
#endif
    memset(&encoder_job, 0, sizeof(encoder_job));
    memset(&late_packet, 0, sizeof(late_packet));
    atomic_init(&encoder_job.epoch, 1);
    atomic_init(&encoder_job.state, ENCODE_IDLE);
    accessory_duck_enabled=false;playback_accessory.epoch=1;
    playback_duck_reset(&encoder_duck);encoder_duck_epoch=0;
    playback_duck_reset(&sbc_duck);
    handleAAC = (void *)1; bt_locked = true; encode_in_progress = false; encode_hook = NULL;
    encoder_closes = encoder_resets = configuration_callbacks = 0;
    encoder_errors = 0;allow_encoder_failure = encode_zero = false;
    encode_error = encode_consumed_delta = 0;last_configuration = 0;
    pcm_read_hook = pcm_lock_hook = NULL;
    control_session = usb_playback_revision = 1;
    usb_ingress_frames=0;
    playback_continuity_reset(&output_continuity);
    phone_buffer_started=mic_usb_receiving=mic_stopping=mic_restoring=false;audio_owned=true;
    receiver_buffer_ms=150;
    atomic_store(&usb_send_wake,false);
    playback_adjust_cancel(&playback_adjust);
    playback_work_pending=playback_transport_stale=false;packet_oldest_us=media_last_sent_us=0;
    memset(&media_tracker, 0, sizeof(media_tracker));
#ifdef PLAYBACK_SDK_RTP
    rtp_sdk_test_open(SDK_RTP_FIRST);
    media_tracker.avdtp_cid=media_tracker.local_seid=1;
    sdk_check_sequence=false;
    sdk_expected_offset=0;
#endif
#ifdef PLAYBACK_PIPELINE
    atomic_store(&usb_program_stamp,0);
#endif
    memset(&playback_metrics, 0, sizeof(playback_metrics));
    now = consumed = emitted = send_failures = 0;
    encode_calls=eld_packets=eld_units=rtp_skipped_numbers=0;aaceld_frame_sequence=eld_sequence=4095;
    send_requested = false; phone_opened = phone_active = phone_output_recovery = call_active = call_opened = false;
    allow_recovery = synchronous_request = false;
    suspend_recovery_pending=recovery_reset_encoder=false;
    request_depth = 0;
    cur_codec = codec; sample_frames = acc_num_simples = samples;
    scheduled_interval=interval; source_consumed=0;
    frame_size = bytes; audio_timer_interval = interval;
    sbc_frame_bytes = (uint16_t)bytes;
    endpoint.remote_configuration.media_codec.media_codec_type =
        codec == 1 ? AVDTP_CODEC_SBC : codec == 2 ? AVDTP_CODEC_MPEG_2_4_AAC : AVDTP_CODEC_NON_A2DP;
    media_tracker.streaming = true;
    media_tracker.max_media_payload_size = (int)mtu;
}
static void timing(unsigned codec, unsigned samples, unsigned bytes, unsigned interval, unsigned mtu, bool phone) {
    initialize(codec, samples, bytes, interval, mtu);
    phone_opened = phone;
    btstack_timer_source_t timer = {.context=&media_tracker};
    for (unsigned i = 0; i < 1000; ++i) {
        now += interval;
        avdtp_audio_timeout_handler(&timer);
        drain();
    }
    unsigned expected = now * 48;
    assert(consumed <= expected && expected - consumed < samples);
    assert(emitted + media_tracker.codec_num_frames * samples == consumed);
    // A delayed callback bounds stale work; subsequent packets remain valid.
    unsigned before = consumed;
    now += 1000;
    avdtp_audio_timeout_handler(&timer);
    drain();
    assert(consumed - before <= (samples * 4 > 1920 ? samples * 4 : 1920));
    assert(playback_metrics.recoveries == 0);
}
static void usb_eld_sends_each_completed_unit(void) {
    initialize(4,480,324,10,986);
    is_usb_streaming=true;
    btstack_timer_source_t timer={.context=&media_tracker};
    for (unsigned unit=0;unit<60;++unit) {
        playback_game.changed=unit>=20 && unit<40;
        playback_game.target=playback_game.changed ? 60 : 150;
        now+=10;
        avdtp_audio_timeout_handler(&timer);
        playback_prepare_packet(&media_tracker,now);
        assert(send_requested && media_tracker.codec_num_frames==1);
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(eld_packets==unit+1 && media_tracker.rtp_timestamp==(unit+1)*480);
    }
    is_usb_streaming=false;
}
static void phone_packet_groups(void) {
    // A nominal 320-byte CBR AU can need one extra byte from FDK's reservoir alignment.
    initialize(4,480,324,10,324);media_tracker.samples_ready=480;
    assert(fill_aac_audio_buffer(&media_tracker)==0 && !encode_calls && !consumed);
    const unsigned mtus[]={325,648,649,986};
    for(unsigned target=60;target<=150;target+=90)for(unsigned m=0;m<4;++m) {
        initialize(4,480,324,10,mtus[m]);phone_opened=true;
        playback_game.changed=true;playback_game.target=(uint16_t)target;
        btstack_timer_source_t timer={.context=&media_tracker};
        unsigned group=mtus[m]<649?1:2;
        for(unsigned unit=0;unit<600;++unit) {
            if(unit==301)playback_game.target=(uint16_t)(210-target); // Change modes with one AU queued.
            now+=10;avdtp_audio_timeout_handler(&timer);
            unsigned before=encode_calls;playback_prepare_packet(&media_tracker,now);
            assert(encode_calls==before+1); // Each main-loop pass yields after one AU.
            if((unit+1)%group)assert(!send_requested && media_tracker.codec_num_frames==1);
            else {
                assert(send_requested && media_tracker.codec_num_frames==group);
                send_requested=false;a2dp_demo_send_media_packet();
            }
        }
        assert(eld_packets==600/group && eld_units==600 && consumed==288000);
        assert(emitted==consumed && media_tracker.rtp_timestamp==consumed);
    }
    initialize(4,480,324,10,986);phone_opened=true;
    btstack_timer_source_t timer={.context=&media_tracker};
    now=20;avdtp_audio_timeout_handler(&timer);
    playback_prepare_packet(&media_tracker,now);
    assert(encode_calls==1 && !send_requested && media_tracker.codec_num_frames==1);
    playback_prepare_packet(&media_tracker,now);
    assert(send_requested && media_tracker.codec_num_frames==2);
    uint8_t saved[648];memcpy(saved,media_tracker.codec_storage,sizeof(saved));
    playback_width=(playback_width_t){0};
    send_requested=false;send_failures=1;a2dp_demo_send_media_packet();
    assert(!emitted && media_tracker.codec_ready_to_send==2 && !media_tracker.rtp_timestamp);
    assert(!memcmp(saved,media_tracker.codec_storage,sizeof(saved)));
    assert(playback_width.refused==1 && !playback_width.pairs);
    playback_prepare_packet(&media_tracker,now);send_requested=false;a2dp_demo_send_media_packet();
    assert(emitted==960 && eld_packets==1 && eld_units==2 && encode_calls==2);
    assert(playback_width.pairs==1 && !playback_width.changes);
    // Narrow the MTU. Only a successful retry ends the gap after the pair.
    media_tracker.max_media_payload_size=325;
    now=30;avdtp_audio_timeout_handler(&timer);playback_prepare_packet(&media_tracker,now);
    assert(send_requested && media_tracker.codec_num_frames==1);
    send_requested=false;send_failures=1;a2dp_demo_send_media_packet();
    assert(playback_width.refused==2 && !playback_width.singles && !playback_width.after_pair);
    now=37;playback_prepare_packet(&media_tracker,now);send_requested=false;a2dp_demo_send_media_packet();
    assert(playback_width.singles==1 && playback_width.pair_single==1 && !playback_width.usb_pair_single);
    assert(playback_width.after_pair==1 && playback_width.after_pair_max_us==17000);
    assert(playback_width.pair_single_rtp==960 && playback_width.pair_single_us==17000 && playback_width.pending);
    now=47;avdtp_audio_timeout_handler(&timer);playback_prepare_packet(&media_tracker,now);
    assert(send_requested && media_tracker.codec_num_frames==1);
    send_requested=false;a2dp_demo_send_media_packet();
    assert(playback_width.singles==2 && playback_width.changes==1 && !playback_width.pending);
    assert(playback_width.following==1 && playback_width.following_us==10000);
    initialize(4,480,324,10,986);phone_opened=synchronous_request=true;
    now=100;avdtp_audio_timeout_handler(&timer);
    playback_prepare_packet(&media_tracker,now);assert(encode_calls==1 && !emitted);
    playback_prepare_packet(&media_tracker,now);
    assert(encode_calls==2 && emitted==960 && request_depth==0); // Inline send still yields to main.
}
static void live_clock(uint16_t delay, uint16_t target) {
    initialize(4,480,324,10,986);
    playback_adjust_request(&playback_adjust,delay,target);
    btstack_timer_source_t timer={.context=&media_tracker};
    now=10; avdtp_audio_timeout_handler(&timer); drain();
    assert(playback_adjust.running && !playback_adjust.pending);
    for(unsigned i=0;playback_adjust_busy(&playback_adjust) && i<1000;++i) {
        now+=scheduled_interval;
        avdtp_audio_timeout_handler(&timer); drain();
    }
    assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
    assert(media_tracker.streaming && !playback_metrics.recoveries);
    assert(source_consumed<=now*48 && now*48-source_consumed<480);
    assert(emitted+media_tracker.codec_num_frames*sample_frames==consumed && scheduled_interval==10);
}
static void fixed_deadlines(void) {
    initialize(4,480,324,10,986);
    btstack_timer_source_t timer={.context=&media_tracker};
    media_tracker.audio_timer.timeout=10;
    now=10;avdtp_audio_timeout_handler(&timer);drain();
    assert(media_tracker.audio_timer.timeout==20);
    now=21;avdtp_audio_timeout_handler(&timer);drain();
    assert(media_tracker.audio_timer.timeout==30); // A late callback does not shift the next tick.
    now=1000;avdtp_audio_timeout_handler(&timer);drain();
    assert(media_tracker.audio_timer.timeout==1010); // No timer spin after a long stall.
    now=1026;avdtp_audio_timeout_handler(&timer);
    assert(media_tracker.audio_timer.timeout==1030);
    assert(media_tracker.samples_ready==26u*48u); // All elapsed source time still accrues once.

    for (unsigned interval=9;interval<=11;interval+=2) {
        initialize(4,480,324,10,986);
        playback_adjust.running=true;
        playback_adjust.interval=interval;
        uint32_t due=UINT32_MAX-4u;
        media_tracker.audio_timer.timeout=media_tracker.time_audio_data_sent=due;
        now=due+2u*interval+2u;
        avdtp_audio_timeout_handler(&timer);
        assert(media_tracker.audio_timer.timeout==due+3u*interval);
        now=media_tracker.audio_timer.timeout;
        avdtp_audio_timeout_handler(&timer);
        assert(media_tracker.audio_timer.timeout==now+interval);
    }
}
static void rate_boundaries_preserve_source_time(void) {
    for(unsigned old=9;old<=11;++old)for(unsigned next=9;next<=11;++next) {
        initialize(4,480,324,10,986);
        now=UINT32_MAX-3u;
        media_tracker.time_audio_data_sent=now-7u;
        media_tracker.samples_ready=137;media_tracker.acc_num_missed_samples=14300;
        uint64_t before=((uint64_t)137*99000u+14300u)*old+7u*48u*990000u;
        playback_clock_switch(&media_tracker,now,(uint8_t)old,(uint8_t)next);
        uint64_t after=((uint64_t)media_tracker.samples_ready*99000u+
                        media_tracker.acc_num_missed_samples)*next;
        assert(after<=before && before-after<next);
        assert(media_tracker.time_audio_data_sent==now);
    }
}
#if !defined(PLAYBACK_PIPELINE) && !defined(PLAYBACK_ENCODER_JOB)
static void compact_primer_scope(void) {
    enum { PRIME, PARTIAL, MUSIC, FIXED_PEER, RELAY, RELAY_OPEN, CALL_OPEN, HEADER, FILL, END };
    const uint8_t signature[] = {0x14,0xa0,2,0xa8,0,0xa1,0x0a};
    const uint8_t compact[] = {0,0x68,0x34,0};
    for (unsigned test = PRIME; test <= END; ++test) {
        initialize(4, 480, 324, 10, 986);
        is_usb_streaming = true;
        phone_active = test == RELAY;
        phone_opened = test == RELAY_OPEN;
        call_opened = test == CALL_OPEN;
        aaceld_variable_allowed = test != FIXED_PEER;
        playback_pcm.priming = test == MUSIC ? 0 : test == PARTIAL ? 479 : 480;
        media_tracker.samples_ready = 480;
        fill_aac_audio_buffer(&media_tracker);
        assert(atomic_load(&encoder_job.state) == ENCODE_PREPARED);
        bt_locked = false;
        dongle_playback_encode_run();
        bt_locked = true;
        uint8_t *au = media_tracker.codec_storage + encoder_job.offset;
        uint8_t original[320];
        assert(encoder_job.bytes == sizeof(original));
        memset(original, 0x5a, sizeof(original));
        memcpy(original, signature, sizeof(signature));
        original[sizeof(original) - 1] = 0x50;
        if (test == HEADER) original[1] ^= 1;
        if (test == FILL) original[312] ^= 1;
        if (test == END) original[319] ^= 1;
        memcpy(au, original, sizeof(original));
        dongle_playback_encode_complete();
        size_t expected = test == PRIME ? sizeof(compact) : sizeof(original);
        assert(media_tracker.codec_num_frames == 1 && media_tracker.codec_storage_count == 4 + expected);
        assert(media_tracker.codec_storage[0] == 0xbf && media_tracker.codec_storage[1] == 0xff);
        assert(!memcmp(au, test == PRIME ? compact : original, expected));
    }
    is_usb_streaming = phone_active = aaceld_variable_allowed = false;
    playback_pcm.priming = 0;
}

static void signed_source_credit(void) {
    initialize(4,480,324,10,986);
    playback_adjust.running=true;playback_adjust.interval=9;
    media_tracker.samples_ready=480;
    playback_clock_debit(&media_tracker,450,9);
    assert(!media_tracker.samples_ready && media_tracker.sample_debt==20u*99000u);
    playback_clock_accrue(&media_tracker,1);
    assert(media_tracker.samples_ready==33 && media_tracker.acc_num_missed_samples==33000 && !media_tracker.sample_debt);
    initialize(4,480,324,10,986);
    media_tracker.samples_ready=480;
    playback_clock_debit(&media_tracker,450,9);
    playback_clock_switch(&media_tracker,0,9,10);
    assert(media_tracker.sample_debt==18u*99000u);
    playback_clock_accrue(&media_tracker,1);
    assert(media_tracker.samples_ready==30 && !media_tracker.acc_num_missed_samples && !media_tracker.sample_debt);
    initialize(4,480,324,10,986);
    playback_adjust.running=true;playback_adjust.interval=9;
    media_tracker.samples_ready=480;
    playback_clock_debit(&media_tracker,528,9);
    assert(media_tracker.sample_debt==10560000u);
    playback_clock_accrue(&media_tracker,2);
    assert(!media_tracker.samples_ready && !media_tracker.acc_num_missed_samples && !media_tracker.sample_debt);
}
int main(void) {
    signed_source_credit();
    usb_eld_sends_each_completed_unit();
    phone_packet_groups();
    rate_boundaries_preserve_source_time();
    fixed_deadlines();
    compact_primer_scope();
    live_clock(1590,60); live_clock(900,150);
    timing(1, 128, 118, 10, 656, false); // Ordinary stereo SBC, bitpool 53.
    timing(1, 128, 38, 10, 656, false);  // Valid bitpool 13 must respect the 15-frame header.
    timing(1, 16, 9, 10, 656, false);    // Small blocks need multiple sends per timer tick.
    timing(1, 128, 118, 10, 120, false); // A valid small MTU cannot reduce the playback rate.
    timing(2, 1024, 587, 12, 656, false);
    timing(4, 480, 324, 10, 986, false);
    timing(4, 480, 324, 10, 986, true);
    initialize(1, 128, 118, 10, 656);
    btstack_timer_source_t timer = {.context=&media_tracker};
    now = 10;
    avdtp_audio_timeout_handler(&timer);
    now = 20;
    avdtp_audio_timeout_handler(&timer);
    playback_width=(playback_width_t){0};
    send_failures = 2;
    drain();
    assert(emitted && playback_metrics.send_failures == 2);
    assert(!playback_width.refused && !playback_width.previous);
    initialize(1, 128, 118, 10, 656);
    now = 10; avdtp_audio_timeout_handler(&timer);playback_prepare_packet(&media_tracker,now);
    now = 20; avdtp_audio_timeout_handler(&timer);playback_prepare_packet(&media_tracker,now);
    send_requested = false; send_failures = 1000;
    a2dp_demo_send_media_packet();
    assert(!send_requested && media_tracker.codec_ready_to_send == 2);
    // A repeated failure returns to the poller without resetting its original deadline.
    unsigned started = media_tracker.send_wait_start;
    synchronous_request = true;
    playback_prepare_packet(&media_tracker, now);
    assert(request_depth == 0);
    assert(!send_requested && media_tracker.codec_ready_to_send == 2);
    assert(media_tracker.send_wait_start == started);
    now = started + 200; allow_recovery = true;
    avdtp_audio_timeout_handler(&timer);
    assert(playback_metrics.recoveries == 1 && suspend_recovery_pending && !media_tracker.streaming);
    puts("playback timing: SBC/AAC/ELD pacing, bounded debt, 15-frame headers, MTU and retries passed");
    return 0;
}
#endif
