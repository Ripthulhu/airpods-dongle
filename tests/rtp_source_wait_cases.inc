// Included by the USB playback pipeline linked to the pinned SDK sender.
static void rtp_source_wait_cases(void) {
    enum { CLEAN, NO_CATCHUP_DEBT, NEW_ENCODER, NEW_SESSION, NEW_USB, PCM_LOSS, NO_PROGRAM, FINAL_PRIMER,
           PRIMING, GAME_CHANGE, COMPLETED_GAME_CHANGE, PHONE_OPEN, CALL_OPEN, MIXED_WAIT, OUTSIDE_GAME_WINDOW };
    for (unsigned scenario = CLEAN; scenario <= OUTSIDE_GAME_WINDOW; ++scenario) {
        fixture(0);
        sdk_check_sequence = true;
        encode_cost = 4;
        while (eld_packets < 19 && now < 300) step();
        assert(eld_packets == 19 && rtp_source_wait.baseline);
        // The last priming submission itself exposes warm PCM for the first time.
        if (scenario == FINAL_PRIMER) {
            playback_pcm.priming = 0;
            playback_pcm.primed_on_wire = false;
        }
        while (eld_packets < 20 && now < 300) step();
        assert(eld_packets == 20 && playback_pcm.primed_on_wire);
        assert(rtp_source_wait.baseline == (scenario != FINAL_PRIMER));
        while (now < media_tracker.audio_timer.timeout) advance(1);
        if (scenario == NEW_ENCODER) playback_encoder_invalidate();
        if (scenario == NEW_SESSION) ++control_session;
        if (scenario == NEW_USB) ++usb_playback_revision;
        advance(40);
        blocked_until = now + 100;
        while (!send_requested && now < blocked_until) step();
        assert(send_requested && media_tracker.codec_num_frames == 1);
        assert(media_tracker.samples_ready>=PLAYBACK_ELD_FRAME_SAMPLES);
        // Isolate the existing no-debt admission and individual scope fences.
        // Only CLEAN keeps the natural delayed worker's outstanding source time.
        if (scenario != CLEAN) media_tracker.samples_ready=0;
        if (scenario == PCM_LOSS) ++playback_metrics.pcm_underflows;
        if (scenario == NO_PROGRAM) atomic_store(&usb_program_stamp, 0);
        if (scenario == PRIMING) playback_pcm.primed_on_wire = false;
        if (scenario == GAME_CHANGE) playback_game.waiting_report = true;
        // The entire command/report exchange happened between the two observations.
        // Even a return to the same phase has a new receiver-buffer command timestamp.
        if (scenario == COMPLETED_GAME_CHANGE) playback_game.sent_since = now;
        if (scenario == PHONE_OPEN) phone_opened = true;
        if (scenario == CALL_OPEN) call_opened = true;
        if (scenario == MIXED_WAIT) advance(4);
        if (scenario == OUTSIDE_GAME_WINDOW) advance(40);
        sdk_expected_offset = scenario == NO_CATCHUP_DEBT ? 5 : 0;
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(eld_packets == 21);
        if (scenario == CLEAN) {
            assert(!rtp_source_wait.skip);
            // Catch-up still owes complete units. Neither the delayed packet nor
            // the first catch-up packet supplies a baseline for another adjustment.
            assert(!rtp_source_wait.baseline);
            blocked_until = 0;
            while (eld_packets < 22 && now < 400) step();
            assert(eld_packets == 22 && !rtp_source_wait.baseline && !playback_metrics.recoveries);
        }
        if (scenario == OUTSIDE_GAME_WINDOW) {
            assert(playback_transport_stale);
            allow_recovery = true;
            playback_audio_work(now);
            assert(!media_tracker.streaming && playback_metrics.recoveries == 1);
        }
    }
}

// Two independent source waits in one physical media stream, with a feeding reset in between.
// Check every RTP/Apple header (including 100 subsequent packets per wait) against known wire values.
static void repeated_source_waits(void) {
    fixture(0);
    encode_cost = 4;
    sdk_check_sequence = true;
    while (eld_packets < 20 && now < 300) step();
    assert(eld_packets == 20);
    for (unsigned episode = 0; episode < 2; episode++) {
        unsigned before = eld_packets;
        unsigned limit = now + 1600;
        while (now < media_tracker.audio_timer.timeout) advance(1);
        advance(40);
        while (eld_packets < before + 101 && now < limit) step();
        assert(eld_packets == before + 101 && !playback_metrics.recoveries);
        if (episode == 0) {
            playback_encoder_invalidate(); // Same media channel and next outer number.
            while (eld_packets < before + 121 && now < limit) step();
            assert(eld_packets == before + 121 && rtp_source_wait.baseline);
        }
    }
    puts("Two delayed workers across an encoder refresh: retained PCM caught up, 200 consecutive RTP headers verified");
}

static void source_wait_cutoff_and_count(void) {
    for (unsigned idle_ms = 30; idle_ms <= 31; idle_ms++) {
        fixture(0);
        encode_cost = 9;
        late_packet.state = LATE_PACKET_ARMED;
        sdk_check_sequence = true;
        while (eld_packets < 20 && now < 320) step();
        assert(eld_packets == 20 && rtp_source_wait.baseline);
        uint32_t previous_send = media_last_sent_us;
        uint32_t previous_prepare = rtp_source_wait.prepared_us;
        assert(previous_send - previous_prepare == 9000u);
        encode_cost = 0;
        uint32_t target = previous_send / 1000u + idle_ms;
        assert(now <= target && !send_requested && !playback_encoder_busy());
        advance(target - now);
        blocked_until=now+100;
        while (!send_requested && now<target+20u) step();
        assert(send_requested && media_tracker.codec_num_frames==1);
        // Isolate the old no-debt count/cutoff contract from real queued catch-up.
        media_tracker.samples_ready=0;
        sdk_expected_offset = idle_ms == 30 ? 0 : 4;
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(eld_packets == 21 && late_packet.state == LATE_PACKET_CAPTURED);
        assert(late_packet.prepare_us - previous_send == idle_ms * 1000u);
        assert(late_packet.prepare_us - previous_prepare == (idle_ms + 9u) * 1000u);
        assert((media_last_sent_us - previous_send) / 10000u == 3u);
    }
}
