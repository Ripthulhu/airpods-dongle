// Included by the USB playback pipeline linked to the pinned SDK sender.
// Two independent worker delays in one physical media stream, with a feeding reset in between.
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
            assert(eld_packets == before + 121 && !rtp_skipped_numbers);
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
        assert(eld_packets == 20);
        uint32_t previous_send = media_last_sent_us;
        uint32_t previous_prepare = encoder_job.unit_started;
        assert(previous_send - previous_prepare == 9000u);
        encode_cost = 0;
        uint32_t target = previous_send / 1000u + idle_ms;
        assert(now <= target && !send_requested && !playback_encoder_busy());
        advance(target - now);
        blocked_until=now+100;
        while (!send_requested && now<target+20u) step();
        assert(send_requested && media_tracker.codec_num_frames==1);
        assert(media_tracker.samples_ready>=PLAYBACK_ELD_FRAME_SAMPLES);
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(eld_packets == 21 && late_packet.state == LATE_PACKET_CAPTURED && !rtp_skipped_numbers);
        assert(late_packet.prepare_us - previous_send == idle_ms * 1000u);
        assert(late_packet.prepare_us - previous_prepare == (idle_ms + 9u) * 1000u);
        assert((media_last_sent_us - previous_send) / 10000u == 3u);
    }
}
