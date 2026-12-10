// SPDX-License-Identifier: GPL-3.0-only
// Run with the release's 15 ms receiver, fixed PCM cadence and explicit USB feedback.
// The receiver FIFO below is a timing oracle, not a model of AirPods concealment.
#define main standard_pipeline_main
#include "playback_pipeline_test.c"
#undef main

static void catchup_grace_survives_the_microsecond_wrap(void) {
    const uint32_t starts[] = {0u, UINT32_MAX - 45000u, UINT32_MAX - 29999u};
    for (unsigned i = 0; i < sizeof(starts) / sizeof(starts[0]); ++i) {
        playback_continuity_t continuity = {0};
        uint32_t start = starts[i];
        assert(!playback_continuity_sent_guarded(&continuity, start, 10000u, 15000u, 15000u));
        assert(!playback_continuity_sent_guarded(&continuity, start + 30000u, 10000u, 15000u, 15000u));
        assert(!playback_continuity_sent_guarded(&continuity, start + 40000u, 10000u, 15000u, 15000u));
        // Repaying exactly to the budget cancels the old grace at its deadline.
        assert(!playback_continuity_sent_guarded(&continuity, start + 45000u, 10000u, 15000u, 15000u));
        assert(!playback_continuity_sent_guarded(&continuity, start + 75000u, 10000u, 15000u, 15000u));
        assert(!playback_continuity_sent_guarded(&continuity, start + 85000u, 10000u, 15000u, 15000u));
        assert(playback_continuity_sent_guarded(&continuity, start + 90000u, 10000u, 15000u, 15000u));
    }
}

static void low_latency_fixture(unsigned target_ms) {
    fixture(0);
    playback_idle_phase = PLAYBACK_RUNNING;
    playback_game = (playback_game_t){
        .requested = target_ms != 150u,
        .changed = target_ms != 150u,
        .target = target_ms,
        .low_sent = target_ms == PLAYBACK_GAME_TARGET_MS,
        .low_latency_confirmed = target_ms == PLAYBACK_GAME_TARGET_MS,
        .phase = target_ms == 150u ? GAME_OFF : GAME_CONFIRMED,
    };
    receiver_buffer_ms = (uint16_t)target_ms;
    while (eld_packets < 20u) step();
    // Measure a steady stream from the requested reserve. The inherited fixture
    // deliberately starts its ordinary controls with a 60 ms receiver instead.
    sink_started = true;
    sink_frames = target_ms * 48u;
    sink_underruns = 0;
}

static void grant_every(unsigned spacing_ms, unsigned duration_ms) {
    unsigned started = now;
    blocked_until = media_last_sent_us / 1000u + spacing_ms;
    while (now - started < duration_ms && media_tracker.streaming) {
        unsigned packets = eld_packets;
        step();
        if (eld_packets != packets)
            blocked_until = media_last_sent_us / 1000u + spacing_ms;
    }
}

static void short_jitter_is_repaid_by_real_pcm(void) {
    low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
    unsigned started = now, sent_before = emitted;
    grant_every(12u, 36u);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending);
    assert(media_tracker.streaming && !playback_transport_stale && !sink_underruns);
    assert(media_tracker.samples_ready <= playback_pcm.used);
    assert(playback_pcm.used > PLAYBACK_USB_RESERVE);

    // Existing queued source data really can catch up when grants become free.
    // It must not be discarded or represented by invented RTP sequence gaps.
    blocked_until = 0;
    unsigned resumed = now;
    while (now - resumed < 500u) step();
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && !sink_underruns);
    assert(abs((int)((now - started) * 48u) - (int)(emitted - sent_before)) <= 480);
    assert(!rtp_skipped_numbers && eld_units == eld_packets && media_tracker.rtp_timestamp == emitted);
}

static void a_repayable_gap_gets_one_catchup_window(void) {
    low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
    unsigned started = now, sent_before = emitted, packets_before = eld_packets;
    // This crosses the receiver budget, but the complete source is queued and
    // five-millisecond encoding can repay the excess within one receiver window.
    blocked_until = media_last_sent_us / 1000u + 30u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(eld_packets == packets_before + 1u);
    assert(playback_trace.stats[TRACE_SEND_GAP_US] == 30000u);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    blocked_until = 0;
    unsigned resumed = now;
    while (now - resumed < 500u) step();
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(abs((int)((now - started) * 48u) - (int)(emitted - sent_before)) <= 480);
    assert(!rtp_skipped_numbers && eld_units == eld_packets && media_tracker.rtp_timestamp == emitted);
}

static void larger_receiver_keeps_the_same_real_source_time(void) {
    const unsigned targets[] = {60u, 150u};
    for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        low_latency_fixture(targets[i]);
        unsigned started = now, sent_before = emitted;
        grant_every(12u, 180u);
        int deficit = (int)((now - started) * 48u) - (int)(emitted - sent_before);
        assert(deficit > 15 * 48 && deficit < 60 * 48);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !sink_underruns);
        assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
        assert(media_tracker.samples_ready <= playback_pcm.used);
        blocked_until = 0;
        unsigned resumed = now;
        while (now - resumed < 500u) step();
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !sink_underruns);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers);
    }
}

static void nominal_grants_do_not_repay_an_established_deficit(void) {
    low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
    unsigned started = now, sent_before = emitted, packets_before = eld_packets;
    allow_recovery = true;
    blocked_until = media_last_sent_us / 1000u + 30u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(eld_packets == packets_before + 1u);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending);

    // The transport becomes perfectly regular again, but it does not deliver
    // the real queued source any faster than playback. The lost phase persists.
    grant_every(10u, 100u);
    assert(playback_trace.stats[TRACE_SEND_GAP_US] == 30000u);
    assert((int)((now - started) * 48u) - (int)(emitted - sent_before) > 15 * 48);
    assert(playback_metrics.recoveries == 1u);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    assert(playback_trace.usb_stale_recoveries == 1u);
    assert(!rtp_skipped_numbers && media_tracker.rtp_timestamp == emitted);
}

static void pending_target_receipts_do_not_supply_a_receiver_clock(void) {
    for (unsigned waiting = 0; waiting < 2u; ++waiting) {
        low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
        playback_game.waiting_tx = waiting == 0u;
        playback_game.waiting_report = waiting != 0u;
        grant_every(12u, 180u);
        assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!output_continuity.armed && !output_continuity.deficit_us);
        assert(!rtp_skipped_numbers);
    }
}

static void finite_clock_adjustment_owns_its_phase(void) {
    low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
    // A real below-target delay receipt asks the finite controller to fill the
    // receiver at nine-millisecond cadence. Its existing bounds own this phase.
    playback_adjust_request(&playback_adjust, 50u, PLAYBACK_GAME_TARGET_MS);
    assert(playback_adjust.pending && playback_adjust.interval == 9u);
    grant_every(12u, 180u);
    assert(playback_adjust.running && playback_adjust.target == PLAYBACK_GAME_TARGET_MS);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!output_continuity.armed && !output_continuity.deficit_us);
    playback_adjust_cancel_stream(&media_tracker, now, playback_adjust_interval(&playback_adjust));
    blocked_until = 0;
    unsigned resumed = now;
    while (now - resumed < 500u) step();
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !rtp_skipped_numbers);
}

static void invalidated_work_cannot_carry_the_old_phase_deficit(void) {
    low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
    unsigned started = now, packets_before = eld_packets;
    blocked_until = media_last_sent_us / 1000u + 30u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(output_continuity.deficit_us > 15000u && !playback_metrics.recoveries);
    assert(playback_encoder_busy());
    unsigned timestamp = media_tracker.rtp_timestamp, sequence = aaceld_frame_sequence;
    ++usb_playback_revision;
    dongle_playback_encode_complete();
    assert(!playback_encoder_busy() && encoder_job.cancelled == 1u);
    assert(!output_continuity.armed && !output_continuity.deficit_us);
    assert(!playback_transport_stale && !playback_metrics.recoveries);
    assert(media_tracker.rtp_timestamp == timestamp && aaceld_frame_sequence == sequence);
    assert(!media_tracker.codec_storage_count && !rtp_skipped_numbers);
}

static void cumulative_usb_deficit_uses_the_live_receiver_budget(void) {
    low_latency_fixture(PLAYBACK_GAME_TARGET_MS);
    unsigned started = now, sent_before = emitted;
    allow_recovery = true;
    blocked_until = media_last_sent_us / 1000u + 12u;
    while (now - started < 180u && media_tracker.streaming) {
        // Every source frame is still retained before any recovery decision.
        // The trigger must be accumulated lateness, not fabricated PCM loss.
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        unsigned packets = eld_packets;
        step();
        if (eld_packets != packets)
            blocked_until = media_last_sent_us / 1000u + 12u;
    }
    // Twelve-millisecond grants never violate the 15 ms per-packet budget, but
    // each 10 ms AU loses another 2 ms. A nominal-rate sender cannot refill that
    // lost reserve later unless it actually sends retained PCM faster than real
    // time. Waiting for the 60 ms USB source queue to overflow misses this case.
    assert(playback_trace.stats[TRACE_SEND_GAP_US] <= 12000u);
    assert((int)((now - started) * 48u) - (int)(emitted - sent_before) > 15 * 48);
    assert(playback_metrics.recoveries == 1u);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    assert(playback_trace.usb_stale_recoveries == 1u);
    assert(!rtp_skipped_numbers && media_tracker.rtp_timestamp == emitted);
}

int main(void) {
    _Static_assert(PLAYBACK_GAME_TARGET_MS == 15u, "Exercise the shipped receiver target");
    catchup_grace_survives_the_microsecond_wrap();
    short_jitter_is_repaid_by_real_pcm();
    a_repayable_gap_gets_one_catchup_window();
    larger_receiver_keeps_the_same_real_source_time();
    pending_target_receipts_do_not_supply_a_receiver_clock();
    finite_clock_adjustment_owns_its_phase();
    invalidated_work_cannot_carry_the_old_phase_deficit();
    nominal_grants_do_not_repay_an_established_deficit();
    cumulative_usb_deficit_uses_the_live_receiver_budget();
    puts("15 ms USB timing: repaid jitter, receiver-budget controls and bounded cumulative-deficit recovery passed");
    return 0;
}
