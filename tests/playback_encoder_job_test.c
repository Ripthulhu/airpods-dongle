// Production job functions; callbacks run during the unlocked fake FDK call.
#define PLAYBACK_ENCODER_JOB
#include "playback_timing_test.c"
#undef playback_prepare_packet
#include "playback_encoder_lifecycle.inc"
#include "../src/tinyusb/dongle_protocol.h"
static bool bus_committed;
static void hci_transport_cyw43_forget_rtp(void) {bus_committed=false;}
static bool hci_transport_cyw43_rtp_times(uint32_t *accepted,uint32_t *committed) {
    *accepted=112010;*committed=112250;return bus_committed;
}
#include "playback_late_packet.inc"

static void ready_job(void) {
    initialize(4,480,324,10,986);
    is_usb_streaming=true;allow_recovery=true;
    phone_opened=true; // Keep partial-packet lifecycle coverage on the grouped path.
    media_tracker.avdtp_cid=42;media_tracker.local_seid=5;
    media_tracker.samples_ready=960;
    playback_game.changed=true;playback_game.target=60;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    assert(playback_encoder_busy() && consumed==480 && media_tracker.samples_ready==480);
    assert(!encode_calls && !media_tracker.codec_num_frames && !media_tracker.rtp_timestamp);
}
static void run_unlocked(void) {
    assert(bt_locked);bt_locked=false;dongle_playback_encode_run();bt_locked=true;
}
static void close_during_encode(void) {
    bt_locked=true;playback_encoder_close();
    assert(handleAAC && !encoder_closes && encoder_job.close_pending);
    bt_locked=false;
}
static void reset_during_encode(void) {
    bt_locked=true;
    assert(aaceld_encoder_init());
    assert(!encoder_closes && !encoder_resets && encoder_job.reset_pending);
    bt_locked=false;
}
static void invalidate_usb(void) {
    ++usb_playback_revision;playback_encoder_invalidate();
}
static void reset_at_commit_entry(void) {
    pcm_lock_hook=NULL;invalidate_usb();
}
static void timer_during_encode(void) {
    btstack_timer_source_t timer={.context=&media_tracker};
    bt_locked=true;now=10;avdtp_audio_timeout_handler(&timer);bt_locked=false;
}
static void defer_during_encode(void) {
    uint8_t event[6]={0,0,0,42,0,17};
    bt_locked=true;
    assert(playback_encoder_defer_configuration(event,sizeof(event)));
    event[5]=99; // The production helper must own a copy, not this stack buffer.
    assert(!configuration_callbacks && !encoder_closes);
    bt_locked=false;
}
static void defer_then_reset_during_encode(void) {
    defer_during_encode();
    bt_locked=true;
    assert(aaceld_encoder_init() && encoder_job.deferred_size && !encoder_job.reset_pending);
    bt_locked=false;
}
static void prepare_run_commit_is_one_unit(void) {
    ready_job();
    assert(fill_aac_audio_buffer(&media_tracker)==0 && consumed==480);
    a2dp_demo_send_media_packet();assert(!emitted && !encode_calls);
    encode_hook=timer_during_encode;run_unlocked();
    assert(encode_calls==1 && media_tracker.samples_ready==960);
    assert(!media_tracker.codec_num_frames && aaceld_frame_sequence==4095);
    dongle_playback_encode_complete();
    assert(!playback_encoder_busy() && media_tracker.samples_ready==960);
    assert(media_tracker.codec_num_frames==1 && media_tracker.codec_storage_count==324);
    assert(aaceld_frame_sequence==4095 && !media_tracker.rtp_timestamp);
    encode_hook=NULL;
    synchronous_request=true;
    playback_prepare_packet(&media_tracker,now);run_unlocked();dongle_playback_encode_complete();
    assert(encode_calls==2 && consumed==960 && media_tracker.samples_ready==480);
    assert(!playback_encoder_busy() && encode_calls==2 && emitted==960);
    assert(media_tracker.rtp_timestamp==960 && aaceld_frame_sequence==1);
}
static void cancellation_fences_every_scope(void) {
    for(unsigned kind=0;kind<7;++kind) {
        ready_job();run_unlocked();
        if(kind==0)playback_encoder_invalidate();
        if(kind==1)++control_session;
        if(kind==2)++usb_playback_revision;
        if(kind==3)is_usb_streaming=false;
        if(kind==4)a2dp_is_connected_flag=false;
        if(kind==5)audio_owned=false;
        if(kind==6)pcm_lock_hook=reset_at_commit_entry;
        dongle_playback_encode_complete();
        assert(!media_tracker.codec_num_frames && !media_tracker.codec_storage_count);
        assert(!emitted && aaceld_frame_sequence==4095 && encoder_job.cancelled==1);
        audio_owned=true;a2dp_is_connected_flag=true;
    }
    ready_job();playback_encoder_invalidate();run_unlocked();dongle_playback_encode_complete();
    assert(!encode_calls && encoder_job.cancelled==1);
    initialize(4,480,324,10,986);is_usb_streaming=true;media_tracker.samples_ready=480;
    pcm_read_hook=invalidate_usb;
    assert(fill_aac_audio_buffer(&media_tracker)==0);
    assert(media_tracker.samples_ready==480 && atomic_load(&encoder_job.state)==ENCODE_IDLE);
    run_unlocked();dongle_playback_encode_complete();
    assert(!encode_calls && !media_tracker.codec_num_frames && encoder_job.cancelled==1);
}
static void lifecycle_waits_until_encode_returns(void) {
    ready_job();encode_hook=reset_during_encode;run_unlocked();
    assert(!encoder_resets);dongle_playback_encode_complete();
    assert(encoder_resets==1 && !encoder_job.reset_pending && encoder_job.cancelled==1);
    dongle_playback_encode_complete();assert(encoder_resets==1);
    ready_job();encode_hook=defer_then_reset_during_encode;run_unlocked();
    dongle_playback_encode_complete();
    assert(configuration_callbacks==1 && !encoder_resets && !encoder_job.reset_pending);
    ready_job();encode_hook=close_during_encode;run_unlocked();
    assert(!encoder_closes);dongle_playback_encode_complete();
    assert(encoder_closes==1 && !handleAAC && encoder_job.cancelled==1);
    for(unsigned changed=0;changed<5;++changed) {
        ready_job();encode_hook=defer_during_encode;run_unlocked();
        if(changed==1)++control_session;
        if(changed==2)cur_active_device[0]^=1;
        if(changed==3)++media_tracker.avdtp_cid;
        if(changed==4)playback_encoder_invalidate();
        dongle_playback_encode_complete();
        assert(configuration_callbacks==(changed==0?1u:0u));
        if(!changed)assert(last_configuration==17);
        assert(!media_tracker.codec_num_frames && encoder_job.cancelled==1);
    }
}
static void failure_discards_partial_packet(void) {
    for(unsigned kind=0;kind<2;++kind) {
        ready_job();run_unlocked();dongle_playback_encode_complete();
        assert(media_tracker.codec_num_frames==1);
        media_tracker.samples_ready=480;
        assert(fill_aac_audio_buffer(&media_tracker)==480);
        allow_encoder_failure=true;
        if(kind==0)encode_error=1;else encode_consumed_delta=-2;
        run_unlocked();dongle_playback_encode_complete();
        assert(encoder_errors==1 && !media_tracker.streaming);
        assert(!media_tracker.codec_num_frames && !media_tracker.codec_storage_count);
        a2dp_demo_send_media_packet();assert(!emitted);
    }
    ready_job();encode_zero=true;run_unlocked();dongle_playback_encode_complete();
    assert(!encoder_errors && media_tracker.streaming && !media_tracker.codec_num_frames);
    assert(consumed==480 && media_tracker.samples_ready==480);
}
static void suspend_preserves_next_eld_unit(void) {
    for (unsigned pending = 0; pending <= 3; ++pending) {
        initialize(4,480,324,10,986);
        playback_game = (playback_game_t){0};
        is_usb_streaming = true;
        aaceld_frame_sequence = eld_sequence = 4094;
        media_tracker.samples_ready = 480;
        assert(fill_aac_audio_buffer(&media_tracker) == 480);
        complete_test_encode();
        assert(send_requested);
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(eld_units == 1 && eld_sequence == 4095);

        is_usb_streaming = false; // The grouped path can retain three encoded AUs.
        for (unsigned i = 0; i < pending; ++i) {
            media_tracker.samples_ready = 480;
            assert(fill_aac_audio_buffer(&media_tracker) == 480);
            complete_test_encode();
        }
        assert(media_tracker.codec_num_frames == pending);
        if (pending == 1) {
            media_tracker.samples_ready = 480;
            assert(fill_aac_audio_buffer(&media_tracker) == 480);
            run_unlocked(); // The old job will complete after the stream resumes.
        }
        if (pending == 3) {
            assert(send_requested);
            send_requested = false;
            send_failures = 1;
            a2dp_demo_send_media_packet();
            assert(media_tracker.codec_ready_to_send == 2);
        }
        a2dp_demo_timer_stop(&media_tracker);
        assert(!media_tracker.streaming && !media_tracker.codec_num_frames && !media_tracker.codec_storage_count);
        media_tracker.streaming = true; // Same channel after the peer accepts Start.
        dongle_playback_encode_complete();
        assert(encoder_job.cancelled == (unsigned)(pending == 1));
        assert(media_tracker.rtp_timestamp == 480 && aaceld_frame_sequence == 4095);

        for (unsigned i = 0; i < 3; ++i) {
            media_tracker.samples_ready = 480;
            assert(fill_aac_audio_buffer(&media_tracker) == 480);
            complete_test_encode();
        }
        assert(send_requested);
        a2dp_demo_send_media_packet(); // The fake transport checks AU 4095, 0, 1 on wire.
        assert(eld_units == 4 && aaceld_frame_sequence == 2 && media_tracker.rtp_timestamp == 1920);
    }
}
static void cancellation_discards_partial_packet(void) {
    for(unsigned kind=0;kind<4;++kind) {
        ready_job();run_unlocked();dongle_playback_encode_complete();
        assert(media_tracker.codec_num_frames==1 && media_tracker.codec_storage_count==324);
        media_tracker.samples_ready=480;
        assert(fill_aac_audio_buffer(&media_tracker)==480);
        run_unlocked();
        if(kind==0)++usb_playback_revision;
        if(kind==1)++control_session;
        if(kind==2)is_usb_streaming=false;
        if(kind==3)playback_encoder_invalidate();
        dongle_playback_encode_complete();
        assert(!media_tracker.codec_num_frames && !media_tracker.codec_storage_count);
        assert(!media_tracker.codec_ready_to_send && !output_continuity.armed);
        assert(aaceld_frame_sequence==4095 && !media_tracker.rtp_timestamp);
        a2dp_demo_send_media_packet();assert(!emitted);
    }
}
static void cached_packet_scope_and_fresh_resumption(void) {
    ready_job();run_unlocked();dongle_playback_encode_complete();
    assert(media_tracker.codec_num_frames==1);
    ++usb_playback_revision;
    media_tracker.samples_ready=480;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    assert(!media_tracker.codec_storage_count && encoder_job.offset==4 && aaceld_frame_sequence==4095);
    run_unlocked();dongle_playback_encode_complete();
    assert(media_tracker.codec_num_frames==1 && aaceld_frame_sequence==4095);
    media_tracker.samples_ready=480;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    run_unlocked();dongle_playback_encode_complete();
    assert(send_requested && media_tracker.codec_num_frames==2);
    send_requested=false;a2dp_demo_send_media_packet();
    assert(emitted==960 && media_tracker.rtp_timestamp==960 && aaceld_frame_sequence==1);

    ready_job();run_unlocked();dongle_playback_encode_complete();
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    run_unlocked();dongle_playback_encode_complete();
    assert(send_requested && media_tracker.codec_ready_to_send);
    ++control_session;
    send_requested=false;a2dp_demo_send_media_packet();
    assert(!emitted && !media_tracker.codec_storage_count && !media_tracker.codec_ready_to_send);
    assert(aaceld_frame_sequence==4095 && !media_tracker.rtp_timestamp);
}
static void three_ms_encode(void) { now += 3; }
static void cumulative_output_work(void) {
    ready_job();
    memset(&playback_work_metrics, 0, sizeof(playback_work_metrics));
    encode_hook=three_ms_encode;
    run_unlocked();now+=2;dongle_playback_encode_complete();
    assert(playback_work_metrics.aac_calls==1 && playback_work_metrics.aac_us==3000);
    assert(playback_work_metrics.aac_jobs==1 && playback_work_metrics.aac_job_us==5000);
    dongle_playback_encode_complete();
    assert(playback_work_metrics.aac_jobs==1);
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    run_unlocked();now+=2;dongle_playback_encode_complete();
    assert(playback_work_metrics.aac_calls==2 && playback_work_metrics.aac_us==6000);
    assert(playback_work_metrics.aac_jobs==2 && playback_work_metrics.aac_job_us==10000);
    send_failures=1;now+=2;a2dp_demo_send_media_packet();
    assert(!playback_work_metrics.sent_packets && !playback_work_metrics.send_wait_us);
    media_tracker.samples_ready=480;
    now+=3;a2dp_demo_send_media_packet();
    assert(playback_work_metrics.sent_packets==1 && playback_work_metrics.sent_samples==960);
    assert(playback_work_metrics.send_wait_us==5000 && !playback_work_metrics.cancelled_waits);
    now+=2;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    assert(playback_work_metrics.usb_due_jobs==1 && playback_work_metrics.usb_due_us==2000);
    run_unlocked();dongle_playback_encode_complete();

    media_tracker.codec_ready_to_send=2;media_tracker.send_wait_start=UINT32_MAX-1u;now=1;
    playback_work_metrics.cancelled_waits=UINT32_MAX;
    playback_work_metrics.cancelled_wait_us=UINT32_MAX-1000u;
    playback_encoder_discard(false);
    assert(!playback_work_metrics.cancelled_waits && playback_work_metrics.cancelled_wait_us==1999);
    playback_encoder_discard(false);
    assert(!playback_work_metrics.cancelled_waits && playback_work_metrics.cancelled_wait_us==1999);

    ready_job();memset(&playback_work_metrics,0,sizeof(playback_work_metrics));
    playback_encoder_invalidate();run_unlocked();now=4;dongle_playback_encode_complete();
    assert(!playback_work_metrics.aac_calls && !playback_work_metrics.aac_us);
    assert(playback_work_metrics.aac_jobs==1 && playback_work_metrics.aac_job_us==4000);
}
static void submit_at(unsigned start_ms, unsigned grant_ms) {
    now=start_ms;
    media_tracker.samples_ready=480;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    run_unlocked();dongle_playback_encode_complete();
    assert(media_tracker.codec_ready_to_send);
    now=grant_ms;a2dp_demo_send_media_packet();
    assert(!media_tracker.codec_ready_to_send);
}
static void late_usb_packet_latches_first_gap(void) {
    initialize(4,480,324,10,986);
    is_usb_streaming=true;encode_hook=three_ms_encode;
    uint8_t snapshot[PLAYBACK_LATE_PACKET_SIZE];
    assert(!dongle_playback_late_packet(true,snapshot,sizeof(snapshot)-1) && !dongle_playback_probe_armed());
    assert(dongle_playback_late_packet(true,snapshot,sizeof(snapshot))==sizeof(snapshot) && snapshot[1]==1);
    media_tracker.avdtp_cid=42;media_tracker.local_seid=5;
    submit_at(7,10);
    submit_at(34,38); // 28 ms is below the trigger.
    assert(late_packet.state==LATE_PACKET_ARMED);
    ++usb_playback_revision;
    now=79;dongle_playback_probe_phase(1);
    submit_at(80,83); // A new USB stream may legitimately start after a long pause.
    assert(late_packet.state==LATE_PACKET_ARMED);
    submit_at(101,112);
    assert(late_packet.state==LATE_PACKET_CAPTURED && late_packet.bus_watched);
    assert(late_packet.rtp==1440 && late_packet.previous_us==83000 && late_packet.prepare_us==101000);
    assert(late_packet.encode_start_us==101000 && late_packet.encode_end_us==104000);
    assert(late_packet.request_us==104000 && late_packet.callback_us==112000 && late_packet.submitted_us==112000);
    assert(late_packet.longest_us==29000 && late_packet.longest_start_us==83000 && late_packet.longest_phase==1);
    submit_at(330,390);
    assert(dongle_playback_late_packet(false,snapshot,sizeof(snapshot))==sizeof(snapshot));
    assert(snapshot[1]==2 && snapshot[6]==5 && dongle_u32(snapshot+12)==83000 &&
           dongle_u32(snapshot+36)==112000 && snapshot[52]==1 && !dongle_u32(snapshot+60));
    bus_committed=true;
    assert(dongle_playback_late_packet(false,snapshot,sizeof(snapshot))==sizeof(snapshot));
    assert(snapshot[52]==3 && dongle_u32(snapshot+56)==112010 && dongle_u32(snapshot+60)==112250);
    assert(dongle_u32(snapshot+72)==29000 && snapshot[64]==1);
    assert(dongle_playback_late_packet(true,snapshot,sizeof(snapshot))==sizeof(snapshot));
    assert(snapshot[1]==1 && !snapshot[52] && !dongle_u32(snapshot+36) && !late_packet.previous_valid);
    submit_at(4294947,4294950);
    submit_at(4294974,4294979);
    assert(late_packet.previous_us>late_packet.submitted_us && late_packet.state==LATE_PACKET_CAPTURED);
    assert(late_packet.submitted_us-late_packet.previous_us==29000);
}
int main(void) {
    late_usb_packet_latches_first_gap();
    cumulative_output_work();
    prepare_run_commit_is_one_unit();
    cancellation_fences_every_scope();
    lifecycle_waits_until_encode_returns();
    failure_discards_partial_packet();
    suspend_preserves_next_eld_unit();
    cancellation_discards_partial_packet();
    cached_packet_scope_and_fresh_resumption();
    puts("encoder job: unlocked FDK, single PCM debt, packet/RTP order, scope races, deferred lifecycle and failures passed");
}
