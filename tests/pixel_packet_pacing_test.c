// SPDX-License-Identifier: GPL-3.0-only
#define main standard_pipeline_main
#include "playback_pipeline_test.c"
#undef main

static void fixed_pcm_at_packet_boundary(void) {
    static playback_pcm_t reference;
    static playback_resample_t work;
    playback_q31_t expected[480 * 2];
    for (unsigned interval = 9; interval <= 11; interval += 2) {
        fixture(0);
        playback_pcm.fraction = 409600;
        usb_clock.rate_q16 = 65600;
        reference = playback_pcm;
        assert(playback_pcm_prepare_resample(&reference, &work, 480, 655360));
        playback_pcm_render_q31(&work, expected);

        playback_adjust_request(&playback_adjust, interval == 9 ? 700 : 1500, interval == 9 ? 150 : 60);
        playback_adjust_start(&playback_adjust, now);
        media_tracker.samples_ready = 480;
        assert(fill_aac_audio_buffer(&media_tracker) == 480);
        assert(playback_pcm.used == reference.used && playback_pcm.fraction == reference.fraction);
        assert(!memcmp(expected, encoder_pcm.q31, sizeof(expected)));
        assert(media_tracker.samples_ready == 0 && media_tracker.sample_debt == 0);
    }
}

static void packet_cadence_round_trip(void) {
    waveform_start(401, 997, false, true);
    usb_jitter = true;
    sink_frames = 150 * 48;
    sink_started = true;
    for (unsigned restore = 0; restore != 2; ++restore) {
        unsigned start = now, before = waveform_frames, packets_before = eld_packets;
        unsigned receiver_before = sink_frames, fifo_before = playback_pcm.used;
        playback_game.target = restore ? 150 : 60;
        playback_adjust_request(&playback_adjust, restore ? 700 : 1500, playback_game.target);
        unsigned goal = playback_adjust.goal_frames;
        assert(goal == 80 * 48);
        do {
            step();
        } while (playback_adjust_busy(&playback_adjust) && now - start < 2000);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        assert(playback_adjust_interval(&playback_adjust) == 10);
        assert(eld_packets == eld_units && media_tracker.rtp_timestamp == eld_packets * 480);
        unsigned packets = eld_packets - packets_before;
        assert(packets && abs((int)(now - start) - (int)(packets * (restore ? 9 : 11))) <= 15);
        // Packet phase allows one AU of uncertainty at each queue boundary.
        int receiver_gain = (int)sink_frames - (int)receiver_before;
        int fifo_gain = (int)playback_pcm.used - (int)fifo_before;
        int expected = restore ? (int)goal : -(int)goal;
        assert(abs(receiver_gain - expected) <= 480);
        assert(abs(fifo_gain + expected) <= 960);
        waveform_check_pitch_level(before, waveform_frames, 1, 1);
        unsigned steady = now;
        while (now - steady < 200) step();
        waveform_check_joins(before, waveform_frames);
    }
}

static void queue_boundary_restores_cadence(void) {
    for (unsigned slow = 0; slow != 2; ++slow) {
        waveform_start(401, 997, false, true);
#if AIRPODS_USB_EXPLICIT_FEEDBACK
        // Start the fast clock with room to spend two milliseconds above reserve.
        if (!slow) {
            ingress(48);
            ingress(48);
        }
#endif
        sink_frames = (slow ? 500 : 70) * 48;
        sink_started = true;
        playback_game.target = slow ? 60 : 150;
        playback_adjust_request(&playback_adjust, slow ? 5000 : 700, playback_game.target);
        playback_adjust.automatic_refill = !slow;
        unsigned start = now, before = waveform_frames;
        do {
            step();
        } while (playback_adjust_busy(&playback_adjust) && now - start < 2000);
        assert(!playback_adjust_busy(&playback_adjust) && scheduled_interval == 10);
        assert(playback_game.failed == (slow != 0));
        assert(transition_jobs && now - start < 2000);
        unsigned packets = eld_packets, stop = now;
        while (now - stop < 400) step();
        assert(eld_packets >= packets + 39 && media_tracker.streaming && !suspend_recovery_pending);
        waveform_check_joins(before, waveform_frames);
    }
}

static void low_usb_reserve_game_off(unsigned receiver_ms) {
    const unsigned tones[][2] = {{41, 997}, {1031, 1543}};
    for (unsigned i = 0; i < sizeof(tones) / sizeof(tones[0]); ++i) {
        waveform_start(tones[i][0], tones[i][1], false, true);
        assert(playback_pcm.used < 4 * 480u && !playback_pcm.usb_pacing_reserve);
        usb_jitter = true;
        if (i == 1) {
            encode_cost = 6;
            waveform_encoder_hundredths = 30;
            filter_cost = 1;
        }
        sink_frames = receiver_ms * 48;
        sink_started = true;
        playback_game.target = 150;
        playback_adjust_request(&playback_adjust, receiver_ms * 10, playback_game.target);
        unsigned start = now, before = waveform_frames;
        do {
            step();
        } while (playback_adjust_busy(&playback_adjust) && now - start < 2000);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        assert(transition_jobs && playback_adjust_interval(&playback_adjust) == 10);
        assert(eld_packets == eld_units && media_tracker.rtp_timestamp == eld_packets * 480);
        // The modeled receiver drains continuously, even during the first and final packet.
        assert(sink_frames >= 140 * 48 && sink_frames <= 160 * 48 && !sink_underruns);
        unsigned end = waveform_frames;
        waveform_check_pitch_level(before, end, 1, 1);
        // A whole-passage average can hide a silent splice. Even the bass tone
        // cycles twice in this 50 ms window.
        for (unsigned first = before; first + 2400 <= end; first += 480)
            for (unsigned ch = 0; ch < 2; ++ch)
                assert(waveform_rms(first, first + 2400, ch) > 0.1);
        unsigned steady = now;
        while (now - steady < 400) step();
        waveform_check_pitch_level(end, waveform_frames, 1, 1);
        waveform_check_joins(before, waveform_frames);
    }
}

static void cancel_low_usb_reserve_game_off(void) {
    waveform_start(401, 997, false, true);
    sink_frames = 70 * 48;
    sink_started = true;
    playback_game.target = 150;
    playback_adjust_request(&playback_adjust, 700, 150);
    unsigned first = waveform_frames;
    unsigned start = now;
    while (now - start < 450) step();
    assert(playback_adjust.running && sink_frames > 100 * 48);
    playback_adjust_cancel_stream(&media_tracker, now, playback_adjust.interval);
    unsigned resumed = waveform_frames;
    start = now;
    while (now - start < 300) step();
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    waveform_check_joins(first, waveform_frames);
    waveform_check_pitch_level(resumed, waveform_frames, 1, 1);
}

#if AIRPODS_USB_EXPLICIT_FEEDBACK
static void usb_feedback_preserves_playback_after_normal_refill(void) {
    for (unsigned automatic = 0; automatic <= 1; ++automatic) {
        waveform_start(automatic ? 41 : 37, 997, false, true);
        filter_cost = 1;
        timer_phase = automatic ? 2 : 1;
        encode_cost = automatic ? 6 : 5;
        for (unsigned offset = 0; automatic && offset < 4; ++offset) step();
        usb_jitter = true;
        unsigned receiver_ms = automatic ? 116 : 20;
        sink_started = true;
        sink_frames = receiver_ms * 48;
        playback_game.target = 150;
        playback_adjust_request(&playback_adjust, receiver_ms * 10, 150);
        playback_adjust.automatic_refill = automatic != 0;
        unsigned start = now;
        do {
            step();
        } while (playback_adjust_busy(&playback_adjust) && now - start < 2000);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        if (!automatic) assert(sink_frames >= 140 * 48 && sink_frames <= 160 * 48);
        assert(sink_frames >= receiver_ms * 48 - 480);

        unsigned settled = now;
        while (now - settled < 1500) {
            if (now - settled > (automatic ? 400u : 90u)) {
                timer_phase = 0;
                filter_cost = 0;
                encode_cost = 4;
            }
            step();
        }
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
        assert(!playback_metrics.recoveries && !sink_underruns && media_tracker.streaming);
        assert(eld_packets == eld_units && media_tracker.rtp_timestamp == eld_packets * 480);
        waveform_fixture = false;
    }
}
#endif

static unsigned refill_lock_calls;
static void replace_refill_source(void) {
    // Prepare pins the USB revision, then reads PCM, then reacquires the lock
    // after the waveform search. Change the owner at that third acquisition.
    if (++refill_lock_calls == 3) {
        ++usb_playback_revision;
        pcm_lock_hook = NULL;
    }
}

static void refill_requires_current_history(void) {
    enum { OVERWRITTEN, SOURCE_REPLACED, INGRESS_STOPPED, NO_NEW_UNIT };
    for (unsigned fault = OVERWRITTEN; fault <= NO_NEW_UNIT; ++fault) {
        fixture(0);
        assert(audio_pcm_read(480) == 480);
        assert(playback_pcm.usb_valid_past == 480 && playback_pcm.used == 480);
        playback_adjust_request(&playback_adjust, 700, 150);
        playback_adjust_start(&playback_adjust, now);
        if (fault == OVERWRITTEN) {
            static const int16_t zeros[PLAYBACK_PCM_FRAMES * 2];
            // A USB write can wrap over consumed history while every queued sample still fits.
            playback_pcm_push(&playback_pcm, zeros, playback_pcm.capacity - playback_pcm.used - 100);
            assert(playback_pcm.usb_valid_past == 100 && !playback_pcm.dropped_pending);
            assert(!refill_snapshot(&playback_pcm, &encoder_resample));
            playback_pcm_limit(&playback_pcm, 480);
            assert(!playback_pcm.usb_valid_past);
        } else if (fault == SOURCE_REPLACED) {
            refill_lock_calls = 0;
            pcm_lock_hook = replace_refill_source;
        } else if (fault == INGRESS_STOPPED) {
            now += 5; // No new USB packet for five of the host's 1 ms frames.
        } else {
            playback_adjust.refill_frames = 480;
            playback_adjust.source_cursor = usb_ingress_frames;
        }
        uint32_t read = playback_pcm.read;
        media_tracker.samples_ready = 480;
        assert(fill_aac_audio_buffer(&media_tracker) == 0);
        assert(!pcm_lock_hook && playback_pcm.used == 480 && playback_pcm.read == read);
        assert(!playback_encoder_busy() && !send_requested && !emitted);
        if (fault == SOURCE_REPLACED) assert(!playback_game.failed);
    }
}

static void refill_pause_preserves_wrapped_tail_and_next_attack(void) {
    // Exercise both an overlap and an inserted pause wrapping the ring. Left
    // alone is silent throughout. A single stereo zero should still crossfade.
    const unsigned starts[] = {1024 - 32, 96, 256};
    for (unsigned n = 0; n < sizeof(starts)/sizeof(starts[0]); ++n)
    for (unsigned pause = 1; pause <= 8; pause *= 8) {
        float samples[2*REFILL_OVERLAP];
        for (unsigned i = 0; i < REFILL_OVERLAP; ++i) {
            samples[2*i] = 0;
            samples[2*i+1] = i >= 76 && i < 76 + pause ? 0 : (float)(i+1)/256;
        }
        assert(playback_pcm_reset(&playback_pcm, 1024, false));
        playback_pcm.read = starts[n];
        playback_pcm.usb_valid_past = REFILL_AU;
        playback_pcm_push_float(&playback_pcm, samples, REFILL_OVERLAP);
        bool blend;
        unsigned lag = refill_rewind(&playback_pcm, &encoder_resample, REFILL_AU, &blend);
        assert(blend == (pause == 1));
        assert(lag == (blend ? REFILL_AU : REFILL_AU - REFILL_OVERLAP));
        assert(playback_pcm.usb_valid_past == REFILL_AU - lag && playback_pcm.used == REFILL_OVERLAP + lag);
        if (blend) continue;
        for (unsigned i = 0; i < REFILL_AU; ++i) {
            unsigned index = (playback_pcm.read + i) % playback_pcm.capacity;
            float expected = i < 76 ? samples[2*i+1] : i < 76 + lag ? 0 : samples[2*(i-lag)+1];
            assert(playback_pcm.samples[2*index] == 0 && playback_pcm.samples[2*index+1] == expected);
        }
    }
}

static void short_usb_queue_waits_one_deadline(void) {
    for (unsigned starved = 0; starved != 2; ++starved) {
        fixture(0);
        assert(audio_pcm_read(480) == 480 && audio_pcm_read(480) == 480);
        assert(!playback_pcm.used && playback_pcm.usb_valid_past == 960);
        playback_adjust_request(&playback_adjust, 700, 150);
        playback_adjust_start(&playback_adjust, now);
        media_tracker.samples_ready = 480;
        uint32_t read = playback_pcm.read;
        for (now = 0; now < (starved ? 12u : 4u); ++now) {
            if (now) ingress(starved ? 1 : 48);
            assert(fill_aac_audio_buffer(&media_tracker) == 0 && playback_adjust.running);
            assert(playback_pcm.read == read && !encode_calls && !send_requested);
            assert(!playback_metrics.pcm_underflows);
        }
        ingress(starved ? 1 : 48);
        if (starved) {
            assert(fill_aac_audio_buffer(&media_tracker) == 0);
            assert(!playback_adjust.running && playback_game.failed);
            assert(playback_pcm.read == read && !playback_metrics.pcm_underflows);
        } else {
            assert(playback_pcm.used == REFILL_OVERLAP);
            assert(fill_aac_audio_buffer(&media_tracker) == 480);
            assert(playback_adjust.refill_frames >= 480 - REFILL_OVERLAP);
            assert(playback_adjust.running && !playback_metrics.pcm_underflows);
        }
    }
}

static void reserve_cancel_across_timer_tick(void) {
    fixture(0);
    assert(audio_pcm_read(480) == 480 && audio_pcm_read(480) == 480);
    now = media_tracker.time_audio_data_sent = 1000;
    playback_adjust_request(&playback_adjust, 700, 150);
    playback_adjust_start(&playback_adjust, now);
    media_tracker.samples_ready = 480;
    tick_after_clock_read = true;
    assert(fill_aac_audio_buffer(&media_tracker) == 0);
    assert(now == 1001 && !playback_adjust.running && playback_game.failed);
    assert(media_tracker.time_audio_data_sent == now && media_tracker.samples_ready == 480);
    encoded = 960; // The two setup reads consumed these samples.
    for (unsigned i = 0; i < 10; ++i) ingress(48);
    playback_audio_work(now);
    assert(media_tracker.streaming && !suspend_recovery_pending && !playback_metrics.recoveries);
}

static void retained_queue_lifetime(void) {
    fixture(0);
    check_sequence = false; // The steady USB clock slowly corrects the retained fill.
    sink_frames = 150 * 48;
    sink_started = true;
    playback_adjust_request(&playback_adjust, 1500, 60);
    while (playback_adjust_busy(&playback_adjust) && now < 2000) step();
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    uint32_t parked = playback_pcm.usb_pacing_reserve;
    assert(parked >= 3000);
    unsigned start = now;
    while (now - start < 30000) step();
    assert(playback_pcm.usb_pacing_reserve + 960 < parked);
    assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops &&
           !playback_metrics.recoveries && !sink_underruns);

    allow_recovery = true;
    playback_transport_stale = true;
    while (media_tracker.streaming && now - start < 30100) step();
    assert(suspend_recovery_pending && !playback_pcm.usb_pacing_reserve);
    playback_pcm.usb_pacing_reserve = 480;
    playback_pcm_clear(&playback_pcm, playback_pcm.capacity);
    assert(!playback_pcm.usb_pacing_reserve);
    playback_pcm.usb_pacing_reserve = 480;
    assert(playback_pcm_reset(&playback_pcm, playback_pcm.capacity, true));
    assert(!playback_pcm.usb_pacing_reserve);
}

#if AIRPODS_USB_EXPLICIT_FEEDBACK
enum { HOST_NOMINAL = 48u << 16, HOST_DRAIN = HOST_NOMINAL - (1u << 14) };
static uint32_t host_schedule[32];
static unsigned host_lead, drain_requests;
static bool ignore_feedback;

static uint32_t schedule_feedback(uint32_t request) {
    assert(request >= HOST_DRAIN && request <= HOST_NOMINAL + 3072u);
    if (request == HOST_DRAIN) ++drain_requests;
    if (ignore_feedback) return HOST_NOMINAL;
    if (!host_lead) return request;
    unsigned slot = now % host_lead;
    uint32_t due = host_schedule[slot];
    host_schedule[slot] = request;
    return due;
}

static void fill_usb_queue_to(unsigned frames) {
    while (playback_pcm.used < frames) {
        unsigned needed = frames - playback_pcm.used;
        ingress(needed < 48 ? needed : 48);
        assert(!playback_metrics.pcm_drops);
    }
}

static void automatic_refill_reserves_overdue_pcm(uint16_t target) {
    // The PC reported 114 ms, gained 1,152 frames, then needed 20 and 48
    // zero frames 101 and 110 ms after the reserve stop. Model the outstanding
    // work and timer phases with uninterrupted, fixed-rate USB.
    fixture(0);
    ignore_feedback = true;
    host_scheduled_rate = schedule_feedback;
    fill_usb_queue_to(1180);
    advance(28);
    playback_game = (playback_game_t){.target = target};
    // Both initial normal playback and a Game Mode return request 36 ms of gain.
    playback_adjust_request(&playback_adjust, target == 150 ? 1140 : 140, target);
    assert(playback_adjust.goal_frames == 36u * 48u);
    playback_adjust.automatic_refill = true;
    encode_cost = 9;
    unsigned start = now;
    do {
        step();
        if (now == start + 9) advance(3);
        if (now == start + 228) encode_cost = 8;
    } while (playback_adjust_busy(&playback_adjust) && now - start < 400);
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    assert(eld_packets && media_tracker.samples_ready >= 480);
    unsigned stopped = media_tracker.time_audio_data_sent;
    unsigned owed = media_tracker.samples_ready + (now - stopped) * 48u;
    assert(playback_pcm.used >= PLAYBACK_USB_RESERVE + owed);
    encode_cost = 5;
    while (now - stopped < 400) {
        timer_phase = now - stopped < 98 ? 2 : (now - stopped < 107 ? 1 : 0);
        step();
    }
    assert(!playback_trace.stats[TRACE_ACTIVE_ZERO] && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.pcm_drops && !playback_metrics.recoveries);
    assert(media_tracker.streaming && media_tracker.rtp_timestamp == eld_packets * 480);
    ignore_feedback = false;
}

static void automatic_refill_respects_clock_phase(void) {
    // After this read, 530 outstanding 9 ms frames convert to exactly
    // 477 normal frames. Any positive remainder requires one more frame.
    for (unsigned fractional = 0; fractional <= 1; ++fractional)
        for (unsigned enough = 0; enough <= 1; ++enough) {
            fixture(0);
            playback_pcm.fraction = 655359;
            playback_adjust_request(&playback_adjust, 1140, 150);
            playback_adjust.automatic_refill = true;
            playback_adjust_start(&playback_adjust, now);
            media_tracker.samples_ready = 480 + 530;
            media_tracker.acc_num_missed_samples = fractional;
            media_tracker.time_audio_data_sent = UINT32_MAX;
            now = 1; // Two more milliseconds have elapsed since accrual.
            unsigned before = PLAYBACK_USB_RESERVE + 480 + 477 + 96 + fractional - 1 + enough;
            fill_usb_queue_to(before);
            assert(audio_pcm_read(480) == (enough ? 480 : 0));
            assert(playback_pcm.used == before - (enough ? 480 : 0));
            assert(playback_pcm.fraction == 655359 && !playback_metrics.pcm_underflows);
        }
}

static void game_on_keeps_two_units_of_write_headroom(void) {
    for (unsigned extra = 0; extra <= 1; ++extra) {
        fixture(0);
        const unsigned unit = 480;
        const unsigned before = playback_pcm.capacity - unit + extra;
        playback_pcm.usb_pacing_reserve = before - PLAYBACK_USB_RESERVE;
        fill_usb_queue_to(before);
        playback_adjust_request(&playback_adjust, 1780, 60);
        playback_adjust_start(&playback_adjust, now);
        media_tracker.samples_ready = unit;
        unsigned accepted = fill_aac_audio_buffer(&media_tracker);
        if (extra) {
            assert(!accepted && playback_game.failed && playback_pcm.used == before);
        } else {
            assert(accepted == unit && !playback_game.failed);
            assert(playback_pcm.capacity - playback_pcm.used == 2 * unit);
        }
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
    }
}

static void first_game_on_with_high_queue(unsigned receiver_ms, unsigned lead, bool ignore, int ppm) {
    fixture(0); // The encoder checks every stereo frame against its original sample index.
    drift_ppm = ppm;
    host_lead = lead;
    ignore_feedback = ignore;
    drain_requests = 0;
    for (unsigned i = 0; i < lead; ++i) host_schedule[i] = HOST_NOMINAL + 3072;
    host_scheduled_rate = schedule_feedback;
    usb_jitter = true;
    while (eld_packets < 32 || playback_pcm.used > 1561) {
        assert(now < 1000);
        step();
    }
    fill_usb_queue_to(1561); // Last PCM snapshot before the failed first On request.
    sink_frames = receiver_ms * 48;
    sink_started = true;
    playback_adjust_request(&playback_adjust, receiver_ms * 10, 60);
    assert(playback_adjust.goal_frames == (receiver_ms - 70) * 48 && PLAYBACK_USB_RESERVE == 960);
    unsigned start = now;
    while (playback_adjust_busy(&playback_adjust) && now - start < 10000) step();
    printf("first Game On: %u frames, %u ms host lead, feedback %s, %+d ppm, %u ms, peak %u\n",
           (receiver_ms - 70) * 48, lead, ignore ? "ignored" : "applied", ppm, now - start, playback_metrics.pcm_peak);
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    // The correction removes the reported excess minus 10 ms of receiver headroom.
    assert(abs((int)sink_frames - 70 * 48) <= 480);
    unsigned sent = eld_packets, done = now;
    while (now - done < 200) step();
    assert(eld_packets >= sent + 19 && media_tracker.rtp_timestamp == eld_packets * 480);
    assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops &&
           !playback_metrics.recoveries && !sink_underruns && media_tracker.streaming);
}

static void transition_feedback_drain(unsigned lead, bool ignore, bool reverse) {
    fixture(0); // Every PCM sample up to the encoder is checked against its original position.
    host_lead = lead;
    ignore_feedback = ignore;
    drain_requests = 0;
    for (unsigned i = 0; i < lead; ++i) host_schedule[i] = HOST_NOMINAL;
    host_scheduled_rate = schedule_feedback;
    usb_jitter = true;
    sink_frames = 150 * 48;
    sink_started = true;
    playback_adjust_request(&playback_adjust, 1500, 60);
    while (playback_adjust_busy(&playback_adjust) && now < 2000) step();
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    assert(playback_pcm.usb_pacing_reserve >= 3000);
    unsigned start = now;
    do {
        step();
        if (reverse && now - start >= 500) break;
    } while ((playback_pcm.usb_pacing_reserve > PLAYBACK_USB_DEADBAND ||
              usb_clock.fill_q8 > (int)((PLAYBACK_USB_RESERVE + PLAYBACK_USB_DEADBAND) * 256)) &&
             now - start < 24000);
    assert(drain_requests);
    if (reverse) {
        playback_game.target = 150;
        playback_adjust_request(&playback_adjust, 700, 150);
        unsigned off = now, checked_units = 0;
        do {
            unsigned before = encode_calls;
            step();
            if (playback_adjust.running && encode_calls > before) {
                assert(playback_usb_feedback_read(&usb_clock, time_us_32()) == HOST_NOMINAL);
                ++checked_units;
            }
        } while (playback_adjust_busy(&playback_adjust) && now - off < 2000);
        assert(checked_units && !playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        assert(!playback_pcm.usb_pacing_reserve);
    } else if (ignore) {
        assert(now - start >= 24000 && playback_pcm.usb_pacing_reserve >= 2500);
    } else {
        assert(now - start < 24000);
        printf("Game On feedback: %u ms host lead, 20 ms target within 2.5 ms after %u ms\n",
               lead, now - start);
        unsigned settled = now;
        while (now - settled < 3000) step();
        assert(abs(usb_clock.fill_q8 / 256 - (int)PLAYBACK_USB_RESERVE) <= 120);
    }
    assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops &&
           !playback_metrics.recoveries && !sink_underruns && media_tracker.streaming);
}
#endif

int main(void) {
    usb_normal_receiver_absorbs_short_send_gaps();
    usb_normal_burst_stays_bounded();
    fixed_pcm_at_packet_boundary();
    packet_cadence_round_trip();
    game_transition_cancel_and_reverse();
    queue_boundary_restores_cadence();
    low_usb_reserve_game_off(70);
    low_usb_reserve_game_off(15);
    cancel_low_usb_reserve_game_off();
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    game_off_preserves_one_burst();
    automatic_refill_reserves_overdue_pcm(150);
    automatic_refill_reserves_overdue_pcm(60);
    automatic_refill_respects_clock_phase();
    usb_feedback_preserves_playback_after_normal_refill();
#endif
    refill_requires_current_history();
    refill_pause_preserves_wrapped_tail_and_next_attack();
    short_usb_queue_waits_one_deadline();
    reserve_cancel_across_timer_tick();
    retained_queue_lifetime();
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    first_game_on_with_high_queue(178, 0, false, 0);
    first_game_on_with_high_queue(178, 32, false, 500);
    first_game_on_with_high_queue(185, 32, true, 500);
    game_on_keeps_two_units_of_write_headroom();
    transition_feedback_drain(0, false, false);
    transition_feedback_drain(32, false, false);
    transition_feedback_drain(32, true, false);
    transition_feedback_drain(32, false, true);
#endif
    puts("Pixel packet pacing: consecutive PCM, fixed pitch, phase, RTP timing and bounded queues passed");
    return 0;
}
