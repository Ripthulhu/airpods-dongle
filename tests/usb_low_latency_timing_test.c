// SPDX-License-Identifier: GPL-3.0-only
// Compare 30 and 60 ms receiver targets at the same PCM cadence and USB feedback.
// The receiver FIFO below is a timing oracle, not a model of AirPods concealment.
#define main standard_pipeline_main
#include "playback_pipeline_test.c"
#undef main

static bool accepted_packet(playback_continuity_t *state, uint32_t stamp_us) {
    uint32_t budget_us = PLAYBACK_GAME_DEFICIT_MS * 1000u;
    return playback_continuity_sent_guarded(state, stamp_us, 10000u, budget_us, budget_us);
}

static void catchup_grace_survives_the_microsecond_wrap(void) {
    const uint32_t starts[] = {0u, UINT32_MAX - 79999u, UINT32_MAX - 49999u, UINT32_MAX - 144999u};
    for (unsigned i = 0; i < sizeof(starts) / sizeof(starts[0]); ++i) {
        playback_continuity_t continuity = {0};
        uint32_t start = starts[i];
        assert(!accepted_packet(&continuity, start));
        assert(!accepted_packet(&continuity, start + 50000u));
        assert(!accepted_packet(&continuity, start + 60000u));
        assert(!accepted_packet(&continuity, start + 70000u));
        assert(!accepted_packet(&continuity, start + 75000u));
        // Repaying exactly to the budget cancels the old grace at its deadline.
        assert(!accepted_packet(&continuity, start + 80000u));
        assert(continuity.deficit_us == 30000u && !continuity.over_budget);
        assert(!accepted_packet(&continuity, start + 115000u));
        assert(!accepted_packet(&continuity, start + 125000u));
        assert(!accepted_packet(&continuity, start + 135000u));
        playback_continuity_t stalled = continuity;
        assert(accepted_packet(&stalled, start + 145000u));
        // A shrinking deficit gets at most one more packet interval, measured
        // from the original deadline, even when the timer wraps.
        assert(!accepted_packet(&continuity, start + 140000u));
        assert(!accepted_packet(&continuity, start + 145000u));
        assert(!accepted_packet(&continuity, start + 150000u));
        assert(accepted_packet(&continuity, start + 155000u));
    }
}

static void low_latency_fixture(unsigned target_ms) {
    fixture(0);
#if AIRPODS_USB_ELD_RTP_RESTART
    retained_usb.media_cid = 0; // No suspended media channel precedes this steady stream.
#endif
    playback_idle_phase = PLAYBACK_RUNNING;
    playback_game = (playback_game_t){
        .requested = target_ms != 150u,
        .changed = target_ms != 150u,
        .target = target_ms,
        .low_sent = playback_game_low_target(target_ms),
        .low_latency_confirmed = playback_game_low_target(target_ms),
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
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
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

static void a_repayable_gap_gets_one_catchup_window(unsigned target_ms) {
    low_latency_fixture(target_ms);
    unsigned started = now, sent_before = emitted, packets_before = eld_packets;
    // Both senders exceed the same deficit threshold. Only the 60 ms model
    // has enough buffered audio to cover this gap before the next packet.
    blocked_until = media_last_sent_us / 1000u + 45u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(eld_packets == packets_before + 1u);
    assert(playback_trace.stats[TRACE_SEND_GAP_US] == 45000u);
    assert(output_continuity.over_budget && output_continuity.deficit_us == 35000u);
    assert((sink_underruns != 0) == (target_ms < 45u));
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

static void a_shrinking_deficit_can_finish_repayment(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    encode_cost = 8u;
    allow_recovery = true;
    const unsigned start = media_last_sent_us / 1000u, first = eld_packets;
    blocked_until = start + 50u;
    while (now - start < 500u && media_tracker.streaming) {
        unsigned before = eld_packets;
        step();
        assert(!playback_metrics.recoveries && !suspend_recovery_pending);
        assert(playback_pcm.used >= PLAYBACK_USB_RESERVE);
        if (eld_packets != before && eld_packets - first <= 6u) {
            // At 82 ms the sender is still 32 ms late. The next AU gets
            // back to budget without throwing away the queued source.
            unsigned index = eld_packets - first - 1u;
            assert(media_last_sent_us / 1000u - start == 50u + index * 8u);
            assert(output_continuity.deficit_us == 40000u - index * 2000u);
            assert(output_continuity.over_budget == (index < 5u));
        }
    }
    assert(eld_packets >= first + 6u && media_tracker.streaming && !output_continuity.over_budget);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!rtp_skipped_numbers && eld_units == eld_packets && media_tracker.rtp_timestamp == emitted);
}

static void larger_receiver_keeps_the_same_real_source_time(void) {
    const unsigned targets[] = {60u, 150u};
    for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        low_latency_fixture(targets[i]);
        unsigned started = now, sent_before = emitted;
        grant_every(12u, 216u);
        int deficit = (int)((now - started) * 48u) - (int)(emitted - sent_before);
        assert(deficit > 30 * 48 && deficit < 60 * 48);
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

static void relay_keeps_one_unit_until_normal_buffer_returns(void) {
    fixture(0);
    is_usb_streaming=false;
    phone_active=phone_opened=phone_buffer_started=true;
    assert(playback_pcm_reset(&playback_pcm,8192,false));
    playback_pcm.primed_on_wire=true;
    generated=encoded=encode_cost=0;
    phone_ingress(4320);
    playback_game=(playback_game_t){.changed=true,.target=PLAYBACK_GAME_DEFAULT_MS,.low_sent=true};
    for (unsigned i=0;i<4;++i) {
        if (i==1) {
            playback_game.target=150;
            playback_game.waiting_report=true;
        }
        if (i==2) playback_game=(playback_game_t){.target=150};
        now+=10;
        avdtp_audio_timeout_handler(&media_tracker.audio_timer);
        playback_audio_work(now);
        // The relay can aggregate two units only after normal buffering resumes.
        assert(send_requested==(i!=2));
        if (send_requested) {
            assert(media_tracker.codec_num_frames==(i==3 ? 2 : 1));
            send_requested=false;
            a2dp_demo_send_media_packet();
        }
    }
    assert(eld_packets==3 && eld_units==4 && media_tracker.rtp_timestamp==4*480);
}

static void nominal_grants_do_not_repay_an_established_deficit(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, sent_before = emitted, packets_before = eld_packets;
    allow_recovery = true;
    blocked_until = media_last_sent_us / 1000u + 45u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(eld_packets == packets_before + 1u);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending);

    // The transport becomes perfectly regular again, but it does not deliver
    // the real queued source any faster than playback. The lost phase persists.
    grant_every(10u, 100u);
    assert(playback_trace.stats[TRACE_SEND_GAP_US] == 45000u);
    assert((int)((now - started) * 48u) - (int)(emitted - sent_before) > 30 * 48);
    assert(playback_metrics.recoveries == 1u);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    assert(playback_trace.usb_stale_recoveries == 1u);
    assert(!rtp_skipped_numbers && media_tracker.rtp_timestamp == emitted);
}

static void pending_receipts_track_debt_without_acting_early(void) {
    for (unsigned waiting = 0; waiting < 2u; ++waiting) {
        low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
        playback_game.waiting_tx = waiting == 0u;
        playback_game.waiting_report = waiting != 0u;
        grant_every(12u, 216u);
        assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(output_continuity.armed && output_continuity.deficit_us > 30000u);
        assert(!rtp_skipped_numbers);
    }
}

static void confirmation_preserves_only_unrepaid_time(void) {
    const unsigned when[] = {0, 17, 35, 43, 55, 85};
    const unsigned gaps[] = {10, 20, 30, 40, 41, 45};
    for (unsigned g=0; g<sizeof(gaps)/sizeof(gaps[0]); ++g)
    for (unsigned spacing=0; spacing<=10; spacing+=10)
    for (unsigned i=0; i<sizeof(when)/sizeof(when[0]); ++i) {
        unsigned gap=gaps[g];
        low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
        allow_recovery=true;
        unsigned start=media_last_sent_us/1000u;
        blocked_until=start+gap;
        if (when[i]) {
            playback_game.low_latency_confirmed=false;
            playback_game.waiting_report=true;
            playback_game.phase=GAME_SENT;
        }
        while (now-start<650 && media_tracker.streaming) {
            if (playback_game.waiting_report && now-start>=when[i]) {
                assert(!playback_metrics.recoveries && !playback_transport_stale);
                playback_adjust_request(&playback_adjust,1500,PLAYBACK_GAME_DEFAULT_MS);
                assert(!playback_game_step(&playback_game,true,true,true,now,true,PLAYBACK_GAME_DEFAULT_MS));
                assert(playback_game.low_latency_confirmed && !playback_adjust_busy(&playback_adjust));
                assert(!playback_adjust.failed && !playback_adjust.goal_frames);
            }
            unsigned before=eld_packets;
            step();
            if (eld_packets!=before) blocked_until=spacing ? media_last_sent_us/1000u+spacing : 0;
        }
        bool unrepaid=spacing && gap>40;
        assert(playback_metrics.recoveries==(unsigned)unrepaid && suspend_recovery_pending==unrepaid);
        // A confirmed recovery trims the remaining backlog to the startup reserve.
        // No PCM loss may have caused the decision itself.
        assert(!playback_metrics.pcm_underflows && (unrepaid || !playback_metrics.pcm_drops));
        assert(playback_trace.usb_stale_recoveries==(unsigned)unrepaid);
        assert(!playback_trace.usb_drop_recoveries);
        assert(!rtp_skipped_numbers && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    }
}

static void zero_only_restore_requires_independent_loss(void) {
    for (unsigned path=0; path<7; ++path) {
        low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
        allow_recovery=true;
        playback_game.low_latency_confirmed=false;
        playback_game.target=150;
        playback_game.waiting_report=true;
        playback_game.phase=GAME_RESTORING;
        playback_game.restore_check=(playback_restore_check_t){
            .cid=1, .retried=true, .encoder_epoch=encoder_job.epoch_at_prepare, .session=encoder_job.session
        };
        if (path!=1) grant_every(12,240);
        assert(!playback_metrics.recoveries && media_tracker.streaming);
        playback_game.restore_zero_reports=path==2 ? 1 : 2;
        playback_game.zero_restart_used=path==3;
        if (path==4) ++playback_game.restore_check.encoder_epoch;
        if (path==5) ++playback_game.restore_check.session;
        playback_game.sent_since=now-(path==6 ? 2200u : 2000u);
        assert(!playback_game_step(&playback_game,true,true,true,now,false,PLAYBACK_GAME_DEFAULT_MS));
        assert(playback_game.restore_failed);
        grant_every(10,100);
        assert(playback_metrics.recoveries==(path==0) && suspend_recovery_pending==(path==0));
        assert(playback_game.zero_restart_used==(path==0 || path==3));
        assert(!rtp_skipped_numbers);
        if (path==1) {
            // A later unrelated delay cannot spend that evidence.
            grant_every(12,240);
            assert(!playback_metrics.recoveries && !playback_game.restore_zero_reports);
        }
    }
}

static void primer_grant_cannot_borrow_future_music(void) {
    // The timer keeps accruing work during delayed grants, but until
    // the tenth primer is accepted only the newest 30 ms of USB sound remains.
    for (unsigned cost=5;cost<=9;++cost)
    for (unsigned after=1;after<=9;after+=2)
    for (unsigned hold=10;hold<=40;hold+=5) {
        fixture(0);
        playback_idle_phase=PLAYBACK_RUNNING;
        waveform_fixture=waveform_float=true;
        waveform_frames=0;
        waveform_hz[0]=401;waveform_hz[1]=997;
        waveform_antiphase=false;
        playback_pcm_clear(&playback_pcm,audio_slot_capacity());
        usb_ingress_frames=generated=0;
        for (unsigned i=0;i<30;++i) ingress(48);
        playback_pcm.primed_on_wire=false;
        playback_pcm.priming=PLAYBACK_PRIMING_FRAMES;
        playback_game=(playback_game_t){.requested=true,.target=150,.changed=true,.waiting_report=true};
        encode_cost=cost;
        while (eld_packets<after && now<150) step();
        assert(eld_packets==after && !playback_pcm.primed_on_wire);
        blocked_until=now+hold;
        while (!playback_pcm.primed_on_wire && now<200) step();
        assert(playback_pcm.primed_on_wire && eld_packets==10);
        while (now<400) step();
        assert(eld_packets>=35 && !playback_metrics.pcm_underflows && !playback_trace.stats[TRACE_ACTIVE_DROP]);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && eld_units==eld_packets);
        assert(media_tracker.rtp_timestamp==eld_packets*480 && PLAYBACK_USB_RESERVE==960);
    }
    waveform_fixture=false;
}

static void slow_game_return_preserves_usb_reserve(void) {
    low_latency_fixture(60);
    sink_frames=34u*48u;
    playback_adjust_request(&playback_adjust,340,60);
    playback_adjust.automatic_refill=true;
    // At 10 ms per encode the 9 ms clock built up debt and later padded an entire AU.
    unsigned start=now;
    while (now-start<700 && media_tracker.streaming) {
        encode_cost=now-start<340 ? 10 : 7;
        step();
    }
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops && !sink_underruns);
    assert(media_tracker.streaming && playback_pcm.used>=PLAYBACK_USB_RESERVE);
}

static void depleted_return_rebuilds_normal_buffer(void) {
    const unsigned reports_ms[]={0,1,13,21,28,39};
    for (unsigned i=0;i<sizeof(reports_ms)/sizeof(reports_ms[0]);++i) {
        waveform_start(401,997,false,true);
        unsigned start=now, packets=eld_packets;
        // The measured delay determines sender work. It does not tell us
        // exactly how much audio the physical buds have left to play.
        playback_game.target=150;
        playback_game.requested=true;
        if (reports_ms[i]) playback_adjust_request(&playback_adjust,reports_ms[i]*10,150);
        else playback_adjust=(playback_adjust_t){.pending=true,.target=150,.interval=9,.goal_frames=7200};
        do step(); while (playback_adjust_busy(&playback_adjust) && now-start<2500);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        int gained=(int)((eld_packets-packets)*10)-(int)(now-start);
        assert(abs(gained-(int)(150-reports_ms[i]))<=10);
        unsigned settled=now;
        while (now-settled<500) step();
        assert(media_tracker.streaming && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && eld_units==eld_packets);
        assert(media_tracker.rtp_timestamp==eld_packets*480 && PLAYBACK_USB_RESERVE==960);
        waveform_fixture=false;
    }
}

static uint32_t zero_during_encode(uint32_t rate) {
    if (encode_in_progress) host_scheduled_rate = NULL;
    return rate;
}

static void full_refill_respects_the_next_audio_deadline(void) {
    for (unsigned cost = 5; cost <= 8; ++cost)
    for (unsigned in_flight = 0; in_flight < 2; ++in_flight) {
        waveform_start(401, 997, false, true);
        encode_cost = cost;
        playback_game.target = 150;
        playback_game.waiting_report = true;
        playback_game.phase = GAME_RESTORING;
        // Poll the reply either while waiting for the next timer or after
        // encoding the old AU, before its send grant. A full refill starts
        // with no receiver margin for a premature clock switch.
        if (in_flight) {
            host_scheduled_rate = zero_during_encode;
            while (host_scheduled_rate && now < 650) step();
            assert(!host_scheduled_rate && playback_encoder_busy());
        } else {
            unsigned before = eld_packets;
            while (eld_packets == before && now < 650) step();
            assert(eld_packets == before + 1 && !playback_encoder_busy() && !send_requested);
        }
        assert(now < media_tracker.audio_timer.timeout);
        unsigned start = now, packets = eld_packets;
        playback_adjust = (playback_adjust_t){.pending=true, .target=150, .interval=9, .goal_frames=7200};
        do step(); while (playback_adjust_busy(&playback_adjust) && now - start < 2000);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        int gained = (int)((eld_packets - packets) * 10) - (int)(now - start);
        assert(abs(gained - 150) <= 10);
        assert(media_tracker.streaming && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && eld_units == eld_packets);
        assert(media_tracker.rtp_timestamp == eld_packets * 480);
        waveform_fixture = false;
    }
}

static void manual_off_refill_keeps_room_for_send_gaps(void) {
    // The 145 Hz channel selects a long final overlap. The 401 Hz control
    // finishes the same refill with almost no surplus.
    const unsigned left_hz[] = {401, 145};
    for (unsigned i = 0; i < 2; ++i)
    for (unsigned gap = 35; gap <= 45; gap += 5) {
        waveform_start(left_hz[i], 997, false, true);
        allow_recovery = true;
        encode_cost = 5;
        playback_game = (playback_game_t){.target=150};
        reported_delay = 600;
        sink_started = true;
        sink_frames = 60 * 48;
        playback_adjust_request(&playback_adjust, reported_delay, 150);
        unsigned start = now;
        while (playback_adjust_busy(&playback_adjust) && now - start < 2000) step();
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        assert(sink_frames >= 140 * 48 && sink_frames <= 160 * 48);
        unsigned ready = eld_packets + 3;
        while (eld_packets < ready && now - start < 2100) step();
        assert(eld_packets == ready);
        unsigned parked = playback_pcm.usb_pacing_reserve;
        blocked_until = last_local_send + gap;
        while (media_tracker.streaming && now < blocked_until + 400) step();
        assert(media_tracker.streaming && !playback_metrics.recoveries && !sink_underruns);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(eld_units == eld_packets && media_tracker.rtp_timestamp == eld_packets * 480);
        assert(!rtp_skipped_numbers && eld_packets >= ready + 40);
        if (left_hz[i] == 145) {
            assert(parked > 2000 && parked <= REFILL_MAX_LAG);
            assert(playback_pcm.usb_pacing_reserve < parked);
        } else assert(!parked);
        waveform_fixture = false;
    }
    reported_delay = 1500;
}

static void completed_game_refill_keeps_its_lead(void) {
    const unsigned reports_ms[] = {59, 45, 34};
    for (unsigned cost = 5; cost <= 9; ++cost)
    for (unsigned i = 0; i < sizeof(reports_ms) / sizeof(reports_ms[0]); ++i) {
        low_latency_fixture(60);
        encode_cost = cost;
        while (eld_packets < 30) step();
        unsigned start = last_local_send;
        playback_adjust_request(&playback_adjust, reports_ms[i] * 10u, 60);
        playback_adjust.usb_revision = usb_playback_revision;
        assert(playback_adjust.pending && playback_adjust.interval == 9);
        unsigned goal_ms = playback_adjust.goal_frames / 48u;
        while (eld_packets < 80 && now - start < 600) step();
        assert(eld_packets == 80 && !playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        // A 5 ms encode can finish a short refill on the first AU. Waiting
        // another full tick after that grant used to leave playback 5 ms late.
        unsigned elapsed = last_local_send - start;
        assert(elapsed < 500 && 500 - elapsed <= goal_ms);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && !sink_underruns);
    }
}

static void only_completed_current_game_refills_advance_the_timer(void) {
    enum { COMPLETE, CANCEL, FAILED, DEFERRED, REOPEN, UNCONFIRMED, NORMAL, LOW_30, LOW_15 };
    for (unsigned kind = COMPLETE; kind <= LOW_15; ++kind) {
        unsigned target = kind == NORMAL ? 150u : kind == LOW_30 ? 30u : kind == LOW_15 ? 15u : 60u;
        low_latency_fixture(target);
        playback_adjust_request(&playback_adjust, (target - 5u) * 10u, target);
        playback_adjust.usb_revision = usb_playback_revision;
        playback_adjust_start(&playback_adjust, now);
        now += 5u;
        if (kind != CANCEL) playback_adjust_sent(&playback_adjust, 480, now, true);
        if (kind == FAILED) playback_adjust.failed = true;
        if (kind == DEFERRED) playback_adjust.deferred = true;
        if (kind == REOPEN) ++usb_playback_revision;
        if (kind == UNCONFIRMED) playback_game.low_latency_confirmed = false;
        // 320 frames on the 9 ms clock convert to 288 frames, or 6 ms.
        media_tracker.samples_ready = 320;
        media_tracker.time_audio_data_sent = now;
        playback_adjust_cancel_stream(&media_tracker, now, 9);
        assert(media_tracker.samples_ready == 288);
        assert(media_tracker.audio_timer.timeout == now + (kind == COMPLETE ? 4u : 10u));
        assert(!playback_adjust_busy(&playback_adjust));
    }
}

static void finite_clock_adjustment_owns_its_phase(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    // A real below-target delay receipt asks the finite controller to fill the
    // receiver at nine-millisecond cadence. Its existing bounds own this phase.
    playback_adjust_request(&playback_adjust, 50u, PLAYBACK_GAME_DEFAULT_MS);
    assert(playback_adjust.pending && playback_adjust.interval == 9u);
    grant_every(12u, 180u);
    assert(playback_adjust.running && playback_adjust.target == PLAYBACK_GAME_DEFAULT_MS);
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
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, packets_before = eld_packets;
    blocked_until = media_last_sent_us / 1000u + 45u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(output_continuity.deficit_us > 30000u && !playback_metrics.recoveries);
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

static void cumulative_usb_deficit_uses_the_same_sender_guard(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, sent_before = emitted;
    allow_recovery = true;
    blocked_until = media_last_sent_us / 1000u + 12u;
    while (now - started < 240u && media_tracker.streaming) {
        // Every source frame is still retained before any recovery decision.
        // The trigger must be accumulated lateness, not fabricated PCM loss.
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        unsigned packets = eld_packets;
        step();
        if (eld_packets != packets)
            blocked_until = media_last_sent_us / 1000u + 12u;
    }
    // Twelve-millisecond grants never violate either receiver budget, but
    // each 10 ms AU loses another 2 ms. A nominal-rate sender cannot refill that
    // lost reserve later unless it actually sends retained PCM faster than real
    // time. Waiting for the 60 ms USB source queue to overflow misses this case.
    assert(playback_trace.stats[TRACE_SEND_GAP_US] <= 12000u);
    assert((int)((now - started) * 48u) - (int)(emitted - sent_before) > 30 * 48);
    assert(playback_metrics.recoveries == 1u);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    assert(playback_trace.usb_stale_recoveries == 1u);
    assert(!rtp_skipped_numbers && media_tracker.rtp_timestamp == emitted);
}

static void usb_grant_straddles_timer_tick(void) {
    // PC Off restart: 4,800 retained, 39 lost, 3,312 due, 480 credit.
    // Drive the real PCM and timer. Only the decision was recorded, so the
    // grant 6 ms later and the receiver's initial fill are modeled inputs.
    enum { RETURNS, JUST_ACCEPTED, STUCK, LOW_REPORT, UNKNOWN_REPORT, TRANSITION, NO_CREDIT };
    for (unsigned scenario=RETURNS; scenario<=NO_CREDIT; ++scenario) {
        fixture(-250);
        allow_recovery=check_sequence=true;
        encode_cost=4;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1000;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        advance(1);
        media_tracker.time_audio_data_sent=now;
        unsigned start=2510;
        while (eld_packets<250 && now<start+10) step();
        assert(eld_packets==250);
        sink_frames=100*48;
        sink_started=true;
        sink_underruns=0;
        blocked_until=start+31;
        while (now<blocked_until) step();
        assert(send_requested && now==blocked_until);
        send_requested=false;
        a2dp_demo_send_media_packet();
        advance(1);
        blocked_until=start+(scenario==STUCK ? 200 : 98);
        while (now<start+89) step();
        timer_phase=3;
        while (now<start+91) step();
        assert(now==start+91 && playback_pcm.used==4791 && media_tracker.samples_ready==3312);
        assert(media_tracker.codec_ready_to_send==1 && media_tracker.usb_trim_credit==480);
        if (scenario==LOW_REPORT) reported_delay=899;
        if (scenario==UNKNOWN_REPORT) reported_delay=UINT16_MAX;
        if (scenario==TRANSITION) playback_game.waiting_report=true;
        if (scenario==NO_CREDIT) media_tracker.usb_trim_credit=0;
        if (scenario==JUST_ACCEPTED) {
            // A grant can land before the USB push and the worker after it.
            send_requested=false;
            a2dp_demo_send_media_packet();
            advance(1);
        } else {
            step();
            assert(now==start+92 && time_us_32()-media_last_sent_us==61000 &&
                   time_us_32()-packet_oldest_us==60000);
        }
        if (scenario<=STUCK) assert(playback_pcm.used==4839 && !usb_recovery_drops);
        while (now<start+1250 && media_tracker.streaming) step();
        if (scenario>=STUCK) {
            assert(playback_metrics.recoveries==1 && eld_packets==251 && now-start<=122);
            if (scenario==LOW_REPORT || scenario==UNKNOWN_REPORT)
                assert(playback_trace.usb_decision.lost==39 && playback_trace.usb_decision.debt==3312);
            continue;
        }
        assert(!playback_metrics.recoveries && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_trace.stats[TRACE_DEBT_DROP] && !sink_underruns && !rtp_skipped_numbers);
        assert(eld_packets==250+125 && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
        assert(media_tracker.samples_ready<480 && playback_pcm.used<1920);
    }
    reported_delay=1500;
}

static uint32_t fixed_host_rate(uint32_t requested) {
    (void)requested;
    return 48u << 16;
}

// Match the two PC grant stalls with the real USB timer and encoder worker.
// Timer phase and host drift reproduce the saved PCM and outstanding work.
static void usb_stalled_normal_packet(bool second) {
    fixture(second ? -230 : -197);
    repair_allowed=allow_recovery=true;
#if AIRPODS_USB_ELD_RTP_RESTART
    retained_usb.media_cid=0;
#endif
    host_scheduled_rate=fixed_host_rate;
    playback_game=(playback_game_t){.target=150};
    reported_delay=1140;
    waveform_fixture=waveform_float=true;
    waveform_antiphase=false;
    waveform_hz[0]=401; waveform_hz[1]=997; waveform_frames=0;
#ifdef PLAYBACK_SDK_RTP
    sdk_check_sequence=true;
#endif
    media_tracker.audio_timer.timeout+=second ? 6 : 7;
    unsigned first=second ? 1114 : 1113;
    while (eld_packets<109 && now<first) step();
    for (unsigned i=0; i<=(unsigned)second; ++i) {
        blocked_until=first+i*63;
        while (now<blocked_until) step();
        dongle_playback_encode_complete();
        assert(now==blocked_until && send_requested);
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(eld_packets==110+i);
        encode_cost=6;
    }
    blocked_until=first+500;
    advance(second ? 3 : 4);
    encode_cost=second ? 4 : 5;
    unsigned decision=first+(second ? 117 : 90);
    while (now<decision) step();
    assert(now==decision && media_tracker.streaming && send_requested);
    assert(time_us_32()-media_last_sent_us==(second ? 54000u : 90000u));
    assert(time_us_32()-packet_oldest_us==(second ? 51000u : 86000u));
    assert(now-media_tracker.send_wait_start==(second ? 47u : 81u));
    assert(media_tracker.samples_ready==(second ? 5088u : 4176u));
    assert(playback_pcm.used==(second ? 6240u : 5412u));
    assert(usb_recovery_drops==(second ? 34u : 0u) && media_tracker.usb_trim_credit==480);
}

static void usb_repair_rejects_unrelated_or_repeated_loss(void) {
    enum { SHORT_INPUT, GAME, MIC, EXPIRED, COOLDOWN, OLD_GRANT, INVALID_DELAY, USB_EDGE };
    for (unsigned fault=SHORT_INPUT; fault<=USB_EDGE; ++fault) {
        usb_stalled_normal_packet(false);
        switch (fault) {
            case SHORT_INPUT: playback_pcm.used=media_tracker.samples_ready; break;
            case GAME: playback_game.requested=true; break;
            case MIC: mic_usb_receiving=true; break;
            case EXPIRED: packet_oldest_us=time_us_32()-150000u; break;
            case COOLDOWN: stream_repair.phase=REPAIR_COOLDOWN; break;
            case OLD_GRANT: media_tracker.codec_ready_to_send=2; break;
            case INVALID_DELAY: reported_delay=6501; break; // Above the normal report limit.
            case USB_EDGE: ++usb_playback_revision; break;
        }
        uint32_t used=playback_pcm.used;
        assert(!playback_repair_begin(now,time_us_32()));
        assert(playback_pcm.used==used && !playback_metrics.pcm_drops);
    }
}

static void usb_tick_during_repair_submit(void) {
    submit_hook=NULL;
    // The USB interrupt arrives inside the stack send, before its acceptance
    // is published. Losing the repair headroom here discarded 336 frames.
    assert(playback_pcm.used==4608 && media_tracker.samples_ready==3552);
    advance(1);
    assert(playback_pcm.used==4656 && !usb_recovery_drops);
}

static void usb_repair_waits_for_the_original_grant(void) {
    // At 14:06:25 the 47 ms after the trim rebuilt 3,216 frames of debt
    // over an intact 960-frame reserve. The return time is a modeled input.
    static const unsigned grants[]={137,144,146,149,150,151};
    for (unsigned i=0;i<sizeof(grants)/sizeof(*grants);++i) {
        usb_stalled_normal_packet(false);
        unsigned start=now, count=eld_packets, stamp=media_tracker.rtp_timestamp;
        media_tracker.audio_timer.timeout=start+7;
        encode_cost=5;
        step();
        assert(stream_repair.phase==REPAIR_DRAIN && send_requested);
        unsigned lost=playback_metrics.pcm_drops;
        advance(47-(now-start));
        avdtp_audio_timeout_handler(&media_tracker.audio_timer);
        assert(time_us_32()-media_last_sent_us==137000u);
        assert(playback_pcm.used==4176 && media_tracker.samples_ready==3216);
        playback_audio_work(now);
        assert(media_tracker.streaming && stream_repair.phase==REPAIR_DRAIN && !suspend_recovery_pending);
        blocked_until=start+grants[i]-90;
        if (grants[i]==146) media_tracker.audio_timer.timeout=start+54;
        if (grants[i]>=150) {
            // A can-send callback may arrive before the next worker poll.
            advance(blocked_until-now);
            send_requested=false;
            a2dp_demo_send_media_packet();
            assert(eld_packets==count && media_tracker.rtp_timestamp==stamp);
            playback_audio_work(now);
            assert(suspend_recovery_pending && playback_metrics.recoveries==1);
            continue;
        }
        while (now<blocked_until && media_tracker.streaming) step();
        assert(now==blocked_until && send_requested && media_tracker.streaming);
        assert(!usb_recovery_drops && playback_metrics.pcm_drops==lost);
        if (grants[i]==146) submit_hook=usb_tick_during_repair_submit;
        step();
        assert(!submit_hook && eld_packets==count+1 && media_tracker.rtp_timestamp==stamp+480);
        while (now-start<600 && media_tracker.streaming) step();
        assert(stream_repair.phase==REPAIR_MEASURE && media_tracker.streaming);
        assert(!playback_metrics.recoveries && !encoder_resets && !rtp_skipped_numbers);
        assert(eld_packets>=count+55 && playback_metrics.pcm_drops==lost && !playback_metrics.pcm_underflows);
        assert(playback_pcm.used>=media_tracker.samples_ready+PLAYBACK_USB_RESERVE);
    }
    repair_allowed=false;
    reported_delay=1500;
}

static void usb_repair_retry_has_no_extra_headroom(void) {
    usb_stalled_normal_packet(false);
    unsigned start=now, count=eld_packets;
    step();
    assert(stream_repair.phase==REPAIR_DRAIN && send_requested);
    advance(35-(now-start));
    avdtp_audio_timeout_handler(&media_tracker.audio_timer);
    send_requested=false;
    send_failures=1;
    a2dp_demo_send_media_packet();
    assert(media_tracker.codec_ready_to_send==2 && eld_packets==count);
    playback_audio_work(now);
    assert(send_requested && media_tracker.streaming);
    // A retry can still send promptly, but the original grant's allowance ended.
    advance(12);
    avdtp_audio_timeout_handler(&media_tracker.audio_timer);
    assert(media_tracker.samples_ready==3216 && !usb_recovery_drops);
    playback_audio_work(now);
    assert(suspend_recovery_pending && playback_metrics.recoveries==1 && eld_packets==count);
}

static void usb_check_post_refill_delay(void) {
    // At 400 s the AirPods reported 50 ms before the refill. That old
    // reading was still blocking the next grant recovery at 572 s.
    enum { REFRESH, HIGH, ZERO, FAILED, UNSUPPORTED, BUSY,
           NEW_REPORT, OWNER, CAPTURE, REOPEN, LOW, NEW_TX, EXPIRED };
    for (unsigned fault=REFRESH;fault<=EXPIRED;++fault) {
        fixture(0);repair_allowed=true;
        playback_game=(playback_game_t){.target=150};
        while(now<1100)step();
        reported_delay=fault==HIGH ? 900 : fault==ZERO ? 0 : 500;
        stream_repair=(playback_stream_repair_t){
            .phase=REPAIR_MEASURE,.since=now,.channel=1,.usb=usb_playback_revision,
            .epoch=atomic_load(&encoder_job.epoch),.ownership=owner_visit,
            .session=aacp_control_session(),.mic=repair_mic};
        playback_repair_end(fault==FAILED ? REPAIR_FALLBACK : REPAIR_COMPLETE,now);
        unsigned start=now;
        while(now-start<500) {
            playback_repair_refresh_poll(now);
            assert(!repair_refreshes);
            step();
        }
        // Model a busy control queue at 500 ms. Retry at 550 ms only if
        // the repair and its receiver observation are still current.
        if (fault>=UNSUPPORTED) {
            refresh_result=fault==UNSUPPORTED ? DONGLE_UNSUPPORTED : DONGLE_BUSY;
            playback_repair_refresh_poll(now);
            assert(repair_refreshes==1);
            assert((stream_repair.refresh_after_ms!=0)==(fault!=UNSUPPORTED));
            refresh_result=DONGLE_ACCEPTED;
            while(now-start<550) {
                playback_repair_refresh_poll(now);
                assert(repair_refreshes==1);
                step();
            }
        }
        if (fault==NEW_REPORT) ++delay_revision;
        if (fault==OWNER) ++owner_visit;
        if (fault==CAPTURE) ++repair_mic;
        if (fault==REOPEN) ++usb_playback_revision;
        if (fault==LOW) playback_game.requested=true;
        if (fault==NEW_TX) ++repair_serial;
        if (fault==EXPIRED) {
            // Hold the queue busy all the way to expiry with healthy media.
            refresh_result=DONGLE_BUSY;
            while (now-start<2000) {
                playback_repair_refresh_poll(now);
                step();
            }
            assert(repair_refreshes>1 && repair_refreshes<=30);
            assert(stream_repair.refresh_after_ms && time_us_32()-media_last_sent_us<20000u);
            refresh_result=DONGLE_ACCEPTED;
        }
        unsigned before=repair_refreshes;
        playback_repair_refresh_poll(now);
        playback_repair_refresh_poll(now+1);
        assert(!stream_repair.refresh_after_ms);
        assert(repair_refreshes==before+(fault==REFRESH || fault==BUSY));
        if (fault==REFRESH || fault==BUSY) {
            assert(dongle_playback_refresh_current());
            assert(!playback_usb_grant_has_receiver_margin());
            assert(!playback_adjust_busy(&playback_adjust) && !playback_game.changed);
            ++delay_revision;reported_delay=1370;
            assert(!dongle_playback_refresh_current() && playback_usb_grant_has_receiver_margin());
        }
    }
    // Reconstruct the 80 ms high-water transition at 572.616 s. The last
    // 48-frame arrival is modeled. The decision retained 4320, lost 497
    // and owed 3504 frames with a 77 ms old packet and 480 trim credit.
    for (unsigned refreshed=0;refreshed<2;++refreshed) {
        usb_stalled_normal_packet(false);
        reported_delay=refreshed ? 1370 : 500;
        media_last_sent_us=time_us_32()-80000;
        packet_oldest_us=time_us_32()-77000;
        media_tracker.samples_ready=3504;
        playback_pcm.used=4769;
        ingress(48);
        assert(media_tracker.usb_trim_credit==480);
        assert(playback_pcm.used==(refreshed ? 4817u : 4320u));
        assert(usb_recovery_drops==(refreshed ? 0u : 497u));
        playback_audio_work(now);
        assert(media_tracker.streaming==(bool)refreshed);
        if (refreshed) assert(send_requested && !playback_metrics.recoveries);
        else assert(playback_metrics.recoveries==1);
    }
    reported_delay=1500;repair_allowed=false;
}

static void usb_repair_keeps_the_prepared_packet(void) {
    // Completions after the real Suspend cannot establish when a media
    // grant would have returned. Model sparse service and failed recoveries.
    static const unsigned grants[]={29,54,63,74,83,94,104,114,145};
    enum { SPARSE, REPLY, NO_REPLY, INTERRUPTED, SLOW, ONE_GRANT, NO_GRANT, OWNER_CHANGED, MIC, REPLACED };
    for (unsigned second=0; second<2; ++second) for (unsigned fault=SPARSE; fault<=REPLACED; ++fault) {
        usb_stalled_normal_packet(second);
        unsigned start=now, sent=eld_packets, cut=waveform_frames, lost=second ? 4354 : 3492;
        encode_cost=fault==SLOW ? 10 : 5;
        step();
        assert(media_tracker.streaming && send_requested && eld_packets==sent);
        assert(!usb_recovery_drops && playback_metrics.pcm_drops==lost);
        assert(playback_pcm.used>=media_tracker.samples_ready+PLAYBACK_USB_RESERVE);
        if (fault==OWNER_CHANGED) ++owner_visit;
        if (fault==MIC) ++repair_mic;
        if (fault==REPLACED) ++usb_playback_revision;
        if (fault<=ONE_GRANT) blocked_until=start+(second ? 38 : grants[0]);
        unsigned check=0, duration=1000;
        if (fault>=OWNER_CHANGED) duration=10;
        if (fault==REPLY) duration=1600;
        if (fault==NO_REPLY) duration=4500;
        while (media_tracker.streaming && now-start<duration) {
            if (fault>=REPLY && fault<=INTERRUPTED && stream_repair.phase==REPAIR_MEASURE && playback_game.changed) {
                // Simulate a busy queue for 40 ms, then the control write and
                // either a fresh 39 ms response or two complete timeouts.
                if (!check) check=now;
                assert(playback_game_transport_budget_ms(&playback_game)==150);
                bool fresh=fault!=NO_REPLY && playback_game.waiting_report;
                if (fresh) playback_adjust_request(&playback_adjust,390,150);
                uint16_t target=playback_game_step(&playback_game,true,true,true,now,fresh,PLAYBACK_GAME_DEFAULT_MS);
                if (target && now-check>=40) {
                    assert(target==150);
                    playback_game_queued(&playback_game,target,now,repair_serial);
                    playback_game.restore_check.cid=1;
                    playback_game_observe_send(&playback_game,now,++repair_serial,target,1);
                }
            }
            if (fault==INTERRUPTED && playback_adjust.running) playback_transport_stale=true;
            unsigned before=eld_packets;
            step();
            if (eld_packets==before) continue;
            unsigned n=eld_packets-sent;
            if (fault==ONE_GRANT) blocked_until=start+500;
            else if (!second && n<sizeof(grants)/sizeof(*grants)) blocked_until=start+grants[n];
            else if (second && n==2) blocked_until=start+60;
        }
        bool stages[REPAIR_CANCEL+1]={0}, refilled=false;
        for (unsigned i=0; i<playback_trace.count; ++i) {
            playback_trace_event_t e=playback_trace.events[i];
            if (e.kind==TRACE_USB_REFILL && e.a==111*48 && e.b>=e.a) refilled=true;
            if (e.kind!=TRACE_USB_STREAM_REPAIR) continue;
            assert(e.a<=REPAIR_CANCEL && !stages[e.a]);
            stages[e.a]=true;
            if (e.a==REPAIR_TRIM) assert(e.b==lost);
        }
        assert(stages[REPAIR_TRIM] && !rtp_skipped_numbers && !playback_metrics.pcm_underflows);
        assert(stages[REPAIR_REMEASURE]==(fault<=INTERRUPTED));
        assert(stages[REPAIR_COMPLETE]==(fault==REPLY));
        assert(stages[REPAIR_CANCEL]==(fault>=OWNER_CHANGED));
        assert(stages[REPAIR_FALLBACK]==(fault>=NO_REPLY && fault<=NO_GRANT));
        assert(eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
        if (fault>=OWNER_CHANGED) {
            assert(!suspend_recovery_pending && !playback_metrics.recoveries);
        } else if (fault>=NO_REPLY) {
            assert(suspend_recovery_pending && !media_tracker.streaming && playback_metrics.recoveries==1);
            if (fault==NO_REPLY) assert(repair_serial==2 && now-check>=4000);
            else if (fault==INTERRUPTED)
                assert(repair_serial==1 && playback_game.repairing_receiver && playback_game.changed &&
                       !playback_game.failed && !playback_adjust_busy(&playback_adjust));
            else if (fault==SLOW) assert(now-start<=920);
            else assert(now-start<160 && eld_packets==sent+(fault==ONE_GRANT));
        } else {
            if (fault==REPLY) assert(repair_serial==1 && refilled && !playback_adjust_busy(&playback_adjust));
            assert(media_tracker.streaming && !playback_metrics.recoveries && !encoder_resets);
            assert(eld_packets>=sent+100 && playback_metrics.pcm_drops==lost);
            assert(playback_pcm.used>=media_tracker.samples_ready+PLAYBACK_USB_RESERVE);
            // 997 Hz at 0.3 amplitude steps by at most 0.040. Allow the
            // additional crossfade slope and inspect both filtered channels.
            for (unsigned ch=0; ch<2; ++ch) {
                for (unsigned i=cut; i<cut+480; ++i)
                    assert(fabsf(waveform_output[i][ch]-waveform_output[i-1][ch])<0.05f);
                // After the splice the exact retained source marker must match.
                double phase=(cut+479+lost-PLAYBACK_FILTER_DELAY)*6.2831853071795864769/48000.0;
                assert(fabs(waveform_output[cut+479][ch]-0.3*sin(phase*waveform_hz[ch]))<1e-6);
            }
        }
    }
    reported_delay=1500;
    repair_allowed=false;
}

static void usb_grant_queued_under_lock(bool irq_at_deadline) {
    // Two PC restarts at 90 ms. In the second, the USB interrupt raised
    // the queue from 5,188 to 5,236 just before the worker checked it.
    // Whether the controller already had a grant queued is a modeled input.
    enum { BLOCKED, QUEUED, LATE_WORKER };
    for (unsigned scenario=BLOCKED; scenario<=(irq_at_deadline ? LATE_WORKER : QUEUED); ++scenario) {
        fixture(irq_at_deadline ? 70 : 253);
        host_scheduled_rate=fixed_host_rate;
        allow_recovery=check_sequence=true;
        encode_cost=irq_at_deadline ? 5 : 4;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1000;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        media_tracker.audio_timer.timeout+=irq_at_deadline ? 3 : 1;
        unsigned first=irq_at_deadline ? 110 : 114;
        unsigned start=first*10, accepted=start+(irq_at_deadline ? 9 : 11);
        while (eld_packets<first-1 && now<accepted) step();
        blocked_until=accepted;
        while (now<blocked_until) step();
        assert(now==accepted && send_requested);
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(eld_packets==first);
        sink_started=true; sink_frames=100*48; sink_underruns=0;
        blocked_until=accepted+91;
        advance(encode_cost);
        while (now<start+89) step();
        if (!irq_at_deadline) timer_phase=3;
        while (now<accepted+89) step();
        uint32_t locked=time_us_32();
        assert(now==accepted+89 && send_requested && !dongle_playback_usb_grant_due(locked));
        if (irq_at_deadline) assert(playback_pcm.used==5188);
        usb_jitter=!irq_at_deadline;
        advance(1);
        usb_jitter=false;
        assert(playback_pcm.used==(irq_at_deadline ? 5236u : 5295u) && !usb_recovery_drops);
        assert(media_tracker.samples_ready==(irq_at_deadline ? 3984u : 4032u));
        assert(!dongle_playback_usb_grant_due(time_us_32()));
        if (scenario==LATE_WORKER) {
            advance(1);
            assert(playback_pcm.used==4320 && usb_recovery_drops==964);
            assert(!dongle_playback_usb_grant_due(locked));
            continue;
        }
        ++usb_playback_revision;
        assert(!dongle_playback_usb_grant_due(locked));
        --usb_playback_revision;
        reported_delay=899;
        assert(!dongle_playback_usb_grant_due(locked));
        reported_delay=1000;
        assert(dongle_playback_usb_grant_due(locked));
        playback_trace_event_t poll=playback_trace.events[(playback_trace.head+PLAYBACK_TRACE_EVENTS-1)%PLAYBACK_TRACE_EVENTS];
        assert(poll.kind==TRACE_USB_GRANT_POLL && poll.a==90000 && poll.b==(irq_at_deadline ? 85000u : 86000u));
        if (scenario==BLOCKED) {
            playback_audio_work(now);
            assert(playback_metrics.recoveries==1 && !media_tracker.streaming);
            assert(playback_trace.usb_decision.submit_age_ms==90 && !playback_trace.usb_decision.lost);
            assert(playback_metrics.pcm_drops==(irq_at_deadline ? 3796u : 3855u));
            continue;
        }
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(!dongle_playback_usb_grant_due(locked));
        while (now<start+1250 && media_tracker.streaming) step();
        assert(eld_packets==first+124 && !playback_metrics.recoveries && !sink_underruns);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!rtp_skipped_numbers && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    }
    reported_delay=1500;
}

static void usb_suspended_drop_counts_preserve_history(void) {
    // Reproduce 123 ms of USB input between the decision and Suspend.
    // Flush placement is synthetic because the old ring lost that history.
    for (unsigned blocked=0; blocked<2; ++blocked) {
        fixture(0);
        playback_pcm.used=1440;
        playback_metrics.pcm_drops=playback_trace.stats[TRACE_ACTIVE_DROP]=3796;
        PB_EVENT(TRACE_USB_CANCELLED_GRANT,85,150);
        PB_EVENT(TRACE_RECOVERY,3796,3984);
        if (blocked) manual_restart.phase=RESTART_SUSPEND;
        for (unsigned i=1; i<=123; ++i) {
            ++now;
            ingress(48);
            if (i>=75 && i<82) PB_EVENT(TRACE_FLUSH,1,0);
        }
        assert(playback_pcm.used==4320 && usb_recovery_drops==3024);
        assert(playback_metrics.pcm_drops==6820 && playback_trace.stats[TRACE_ACTIVE_DROP]==6820);
        if (blocked) {
            assert(playback_trace.count==10);
            assert(playback_trace.events[0].kind==TRACE_USB_CANCELLED_GRANT);
            assert(playback_trace.events[1].kind==TRACE_RECOVERY);
            assert(playback_trace.events[2].kind==TRACE_DROP);
            for (unsigned i=3; i<10; ++i) assert(playback_trace.events[i].kind==TRACE_FLUSH);
        } else {
            assert(playback_trace.count==PLAYBACK_TRACE_EVENTS);
            for (unsigned i=0; i<playback_trace.count; ++i) assert(playback_trace.events[i].kind==TRACE_DROP);
        }
    }
}

static void usb_grants_finish_shrinking_backlog(void) {
    // The PC logged 21 and 66 ms waits, 30 and 73 ms packet gaps, then
    // 5,001 PCM / 3,936 due immediately after a send. Short intervening
    // grants were not recorded. Model both progress and a second blockage.
    enum { DRAIN, BLOCKED, LOW_MARGIN, REPLACED, MIC, LOSS };
    for (unsigned fault=DRAIN; fault<=LOSS; ++fault) {
        fixture(0);
        host_scheduled_rate=fixed_host_rate;
        allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1000;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        encode_cost=6;
        media_tracker.audio_timer.timeout+=2;
        ingress(9);
        unsigned start=1108;
        while (eld_packets<109 && now<start) step();
        blocked_until=start;
        while (now<start) step();
        dongle_playback_encode_complete();
        assert(now==start && send_requested);
        send_requested=false;
        a2dp_demo_send_media_packet();
        assert(eld_packets==110);
        sink_started=true; sink_frames=100*48; sink_underruns=0;
        const unsigned grants[]={30,38,111,122,133,142,150,158,166};
        blocked_until=start+grants[0];
        while (media_tracker.streaming && now<start+1240) {
            unsigned elapsed=now-start, sent=eld_packets;
            encode_cost=elapsed<30 ? 5 : elapsed==38 ? 7 : 8;
            if (elapsed==166) {
                assert(sent==118 && playback_pcm.used==5001 && media_tracker.samples_ready==3936);
                assert(!usb_recovery_drops && media_tracker.usb_trim_credit==480);
                if (fault==LOW_MARGIN) reported_delay=939; // 82 ms due + 2 ms accrued + one AU
                if (fault==REPLACED) ++control_session;
                if (fault==MIC) mic_usb_receiving=true;
                if (fault==LOSS) usb_recovery_drops=1;
            }
            step();
            if (sent==eld_packets) continue;
            unsigned count=eld_packets-110;
            blocked_until=count<9 ? start+grants[count] : fault==BLOCKED ? start+200 : 0;
        }
        unsigned earned=0, stopped=0;
        for (unsigned i=0; i<playback_trace.count; ++i) {
            playback_trace_event_t event=playback_trace.events[i];
            if (event.kind==TRACE_USB_DRAIN_FINISH) {
                assert(event.a==62+earned*8 && event.b==8000);
                ++earned;
            }
            if (event.kind==TRACE_USB_DRAIN_STOP) ++stopped;
        }
        if (fault!=DRAIN) {
            assert(playback_metrics.recoveries==1 && now-start<=180);
            assert(playback_trace.usb_decision.debt==3936);
            if (fault==LOW_MARGIN || fault==BLOCKED) assert(stopped==1);
            continue;
        }
        assert(earned==2 && !stopped);
        assert(eld_packets>=230 && !playback_metrics.recoveries && !sink_underruns);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_trace.stats[TRACE_DEBT_DROP] && media_tracker.samples_ready<480);
        assert(!rtp_skipped_numbers && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    }
    reported_delay=1500;
}

int main(void) {
    _Static_assert(PLAYBACK_GAME_STEADY_PACING && PLAYBACK_GAME_DEFICIT_MS == 30u &&
                   PLAYBACK_GAME_TRANSPORT_BUDGET_MS == 60u, "Keep sender recovery fixed across targets");
    usb_normal_clock_wrap();
    usb_normal_grant_at_drain_deadline();
    usb_grant_straddles_timer_tick();
    usb_grant_queued_under_lock(false);
    usb_grant_queued_under_lock(true);
    usb_suspended_drop_counts_preserve_history();
    usb_grants_finish_shrinking_backlog();
    usb_repair_rejects_unrelated_or_repeated_loss();
    usb_repair_waits_for_the_original_grant();
    usb_repair_retry_has_no_extra_headroom();
    usb_check_post_refill_delay();
    usb_repair_keeps_the_prepared_packet();
    usb_restart_delayed_primer();
    usb_duplex_pair_before_controls();
    usb_duplex_publication_expires();
    usb_duplex_recovery_finishes_held_pair();
    usb_normal_consecutive_send_gaps(-50);
    usb_normal_consecutive_send_gaps(-500);
    catchup_grace_survives_the_microsecond_wrap();
    short_jitter_is_repaid_by_real_pcm();
    a_repayable_gap_gets_one_catchup_window(30);
    a_repayable_gap_gets_one_catchup_window(60);
    a_shrinking_deficit_can_finish_repayment();
    larger_receiver_keeps_the_same_real_source_time();
    relay_keeps_one_unit_until_normal_buffer_returns();
    pending_receipts_track_debt_without_acting_early();
    confirmation_preserves_only_unrepaid_time();
    zero_only_restore_requires_independent_loss();
    primer_grant_cannot_borrow_future_music();
    slow_game_return_preserves_usb_reserve();
    depleted_return_rebuilds_normal_buffer();
    game_off_preserves_one_burst();
    full_refill_respects_the_next_audio_deadline();
    manual_off_refill_keeps_room_for_send_gaps();
    completed_game_refill_keeps_its_lead();
    only_completed_current_game_refills_advance_the_timer();
    finite_clock_adjustment_owns_its_phase();
    invalidated_work_cannot_carry_the_old_phase_deficit();
    nominal_grants_do_not_repay_an_established_deficit();
    cumulative_usb_deficit_uses_the_same_sender_guard();
    printf("%u ms USB timing: repaid jitter, receiver-budget controls and bounded cumulative-deficit recovery passed\n",
           PLAYBACK_GAME_DEFAULT_MS);
    return 0;
}
