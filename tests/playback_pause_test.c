// SPDX-License-Identifier: GPL-3.0-only
// Keep the real PCM, encoder publication, timer and RTP submission paths together
// while the host briefly closes/reopens its USB playback endpoint. The codec and
// Bluetooth send are deterministic test doubles; no receiver acoustics are assumed.
#define PLAYBACK_PIPELINE
#include "playback_timing_test.c"
#include "../src/btstack/a2dp_priority.h"
#include "../src/tinyusb/dongle_protocol.h"

static struct {
    uint32_t ms, frames, timestamp;
    uint16_t sequence;
    uint8_t input;
} packets[256];
static unsigned packet_count;
static bool defer_submission;

static void pipeline_filter_cost(void) {}
static void pipeline_encode(AACENC_BufDesc *input, AACENC_InArgs *args) {
    assert(input->bufElSizes[0] == 4 && args->numInSamples == 960);
}
static void pipeline_request(void) {}
static void pipeline_received(unsigned frames) {
    assert(packet_count < sizeof(packets) / sizeof(packets[0]));
    packets[packet_count].ms = now;
    packets[packet_count].frames = frames;
    packets[packet_count].timestamp = media_tracker.rtp_timestamp;
    packets[packet_count].sequence = aaceld_frame_sequence;
    packets[packet_count].input = encoder_job.input;
    ++packet_count;
}

static void aacp_receive_buffer_cancel(void) { assert(false); }
static void bridge_call_stop(void) { assert(false); }
static bool playback_game_eligible(void) { return true; }
void bt_hci_priority_transition(enum priority_reason reason) {
    assert(reason == PRIORITY_ARM || reason == PRIORITY_OFF);
    assert(playback_game.requested == (reason == PRIORITY_ARM));
}
#include "playback_pause_usb.inc"

static void pause_fixture(void) {
    initialize(4, 480, 324, 10, 986);
    is_usb_streaming = is_streaming = true;
    playback_idle_phase = PLAYBACK_RUNNING;
    playback_game = (playback_game_t) {
        .requested = true, .changed = true, .low_sent = true,
        .low_latency_confirmed = true, .target = PLAYBACK_GAME_DEFAULT_MS,
        .phase = GAME_CONFIRMED,
    };
    receiver_buffer_ms = PLAYBACK_GAME_DEFAULT_MS;
    memset(&playback_pcm, 0, sizeof(playback_pcm));
    memset(&playback_trace, 0, sizeof(playback_trace));
    assert(playback_pcm_reset(&playback_pcm, audio_slot_capacity(), false));
    playback_pcm.primed_on_wire = true;
    playback_usb_clock_reset(&usb_clock);
    usb_recovery_drops = 0;
    packet_count = 0;
    defer_submission = false;
    media_tracker.audio_timer.context = &media_tracker;
    media_tracker.audio_timer.timeout = 10;
    int16_t prime[PLAYBACK_USB_MIN_FRAMES * 2] = {0};
    audio_slot_push_samples(prime, PLAYBACK_USB_MIN_FRAMES);
}

static void pause_worker(void) {
    if ((int32_t)(now - media_tracker.audio_timer.timeout) >= 0)
        avdtp_audio_timeout_handler(&media_tracker.audio_timer);
    playback_audio_work(now);
    complete_test_encode();
    if (send_requested && !defer_submission) {
        send_requested = false;
        a2dp_demo_send_media_packet();
    }
}

static void pause_run_until(uint32_t end) {
    while (now < end) {
        ++now;
        if (is_usb_streaming) {
            int16_t samples[48 * 2] = {0};
            audio_slot_push_samples(samples, 48);
        } else if (phone_active) {
            int16_t samples[48 * 2] = {0};
            playback_pcm_push_measured(samples, 48);
        }
        pause_worker();
    }
}

#if AIRPODS_USB_EXPLICIT_FEEDBACK
static void reopen_before_pcm_read(void) {
    if (!encoder_job.epoch_at_prepare) return;
    pcm_lock_hook = NULL;
    set_usb_streaming(true);
    int16_t first[96] = {1, -1};
    audio_slot_push_samples(first, 48);
}

static void stale_idle_job_cannot_spend_the_new_prefix(void) {
    pause_fixture();
    set_usb_streaming(false);
    media_tracker.samples_ready = 480;
    pcm_lock_hook = reopen_before_pcm_read;
    assert(!fill_aac_audio_buffer(&media_tracker));
    assert(!pcm_lock_hook && usb_clock.reopening && !usb_clock.idle_tail);
    assert(playback_pcm.used == 48 && media_tracker.samples_ready == 480);
    assert(fill_aac_audio_buffer(&media_tracker) == 480);
    assert(!usb_clock.reopening && usb_clock.idle_tail == PLAYBACK_USB_RESERVE - 48);
    assert(playback_pcm.used == 48 && !media_tracker.samples_ready);
    complete_test_encode();
}

static void reopened_usb_rebuilds_reserve_before_adjusting(void) {
    for (unsigned kind=0;kind<3;++kind) {
        pause_fixture();
        pause_run_until(100);
        unsigned target=kind==2 ? 60 : 150;
        playback_adjust_request(&playback_adjust,390,target);
        playback_adjust.automatic_refill=kind==0;
        playback_adjust.usb_revision=usb_playback_revision;
        pause_run_until(118);
        assert(playback_adjust.running && playback_adjust.next_unit_ms==119);
        set_usb_streaming(false);set_usb_streaming(true);
        pause_run_until(119); // A due worker can run before the policy poll.
        assert(usb_clock.reopening && playback_pcm.used==48 && !playback_game.failed);
        playback_adjust_cancel_stream(&media_tracker,now,9);
        pause_run_until(170);
        assert(!playback_metrics.pcm_underflows && playback_pcm.used>=PLAYBACK_USB_RESERVE);
    }

    // A replacement low write can receive a new reply before the first
    // program read. Keep nominal cadence until the idle prefix has gone.
    pause_fixture();pause_run_until(100);
    set_usb_streaming(false);set_usb_streaming(true);
    playback_adjust_request(&playback_adjust,390,60);
    playback_adjust.usb_revision=usb_playback_revision;
    pause_run_until(110);
    assert(playback_adjust.pending && usb_clock.idle_tail==480 && playback_pcm.used==480);
    pause_run_until(120);
    assert(playback_adjust.pending && !usb_clock.idle_tail && playback_pcm.used==PLAYBACK_USB_RESERVE);
    pause_run_until(130);
    assert(playback_adjust.running && playback_pcm.used==PLAYBACK_USB_RESERVE);
    pause_run_until(190);
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed && !playback_metrics.pcm_underflows);
}

static void warm_usb_reopen_keeps_the_onset(void) {
    enum { GAME, NORMAL, STILL_OPEN };
    for (unsigned route = GAME; route <= STILL_OPEN; ++route)
    for (unsigned phase = 0; phase < 10; ++phase) {
        pause_fixture();
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence = true;
#endif
        if (route == NORMAL) {
            playback_game = (playback_game_t){.phase = GAME_OFF};
            receiver_buffer_ms = 150;
        }
        pause_run_until(100);
        if (route != STILL_OPEN) set_usb_streaming(false);
        pause_run_until(340 + phase);
        // A player can also keep feeding silence with the reserve intact.
        if (route == STILL_OPEN) playback_pcm_limit(&playback_pcm, PLAYBACK_USB_RESERVE + phase * 48u);
        set_usb_streaming(true);
        unsigned generated = 0, rendered = 0;
        unsigned leading = PLAYBACK_USB_RESERVE + phase * 48u + PLAYBACK_FILTER_DELAY;
        while (now < 540) {
            ++now;
            // Deliver the 400 ms packet one millisecond late, without losing it.
            unsigned packets_due = now == 400 ? 0 : now == 401 ? 2 : 1;
            while (packets_due--) {
                int16_t input[96];
                for (unsigned i = 0; i < 48; ++i) {
                    input[2*i] = (int16_t)++generated;
                    input[2*i+1] = -input[2*i];
                }
                audio_slot_push_samples(input, 48);
            }
            unsigned before = packet_count;
            pause_worker();
            if (packet_count == before) continue;
            assert(packets[before].ms - packets[before-1].ms == 10 && packets[before].frames == 480);
            for (unsigned i = 0; i < 480; ++i, ++rendered) {
                int32_t expected = rendered < leading ? 0 : (int32_t)(rendered - leading + 1) * 65536;
                assert(encoder_pcm.q31[2*i] == expected && encoder_pcm.q31[2*i+1] == -expected);
            }
            if (now >= 370 || route == STILL_OPEN)
                assert(playback_pcm.used == PLAYBACK_USB_RESERVE - (now == 400 ? 48u : 0u));
        }
        assert(rendered == 20 * 480 && !playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
        assert(!suspend_recovery_pending && !encoder_resets && media_tracker.streaming);
    }
}
#endif

static void print_packet_schedule(unsigned from, const char *phase) {
    fprintf(stderr, "%s target=%u ms:", phase, PLAYBACK_GAME_DEFAULT_MS);
    for (unsigned i = from; i < packet_count; ++i)
        fprintf(stderr, " %ums/%uAU", packets[i].ms, packets[i].frames / 480u);
    fputc('\n', stderr);
}

static void short_usb_pause_respects_the_live_receiver_target(void) {
    pause_fixture();
    pause_run_until(100);
    assert(packet_count == 10 && packets[9].ms == 100);
    for (unsigned i = 0; i < packet_count; ++i) assert(packets[i].frames == 480);

    unsigned before_pause = packet_count;
    uint16_t sequence_before = aaceld_frame_sequence;
    uint32_t timestamp_before = media_tracker.rtp_timestamp;
    set_usb_streaming(false);
    assert(media_tracker.streaming && is_streaming && !playback_pcm.used);
    assert(playback_pcm.primed_on_wire && !playback_pcm.priming);
    assert(playback_game.target == PLAYBACK_GAME_DEFAULT_MS && playback_game.low_sent);
    pause_run_until(300); // No one-second idle Suspend has been requested yet.
    unsigned after_pause = packet_count;
    print_packet_schedule(before_pause, "USB closed");
    assert(!suspend_recovery_pending && !encoder_resets && media_tracker.streaming);

    set_usb_streaming(true);
    assert(aaceld_frame_sequence == ((sequence_before + (media_tracker.rtp_timestamp - timestamp_before) / 480u) & 0xfffu));
    pause_run_until(400);
    print_packet_schedule(after_pause, "USB reopened");
    assert(!suspend_recovery_pending && !encoder_resets && media_tracker.streaming);
    for (unsigned i = after_pause; i < packet_count; ++i) {
        assert(packets[i].frames == 480 && packets[i].input == 1);
        assert(packets[i].ms - packets[i - 1].ms == 10);
    }
    // The low-latency stream must keep its 10 ms cadence through the idle tail.
    for (unsigned i = before_pause; i < after_pause; ++i) {
        assert(packets[i].input == 0);
        unsigned max_ms = PLAYBACK_GAME_STEADY_PACING ? 10u : PLAYBACK_GAME_DEFAULT_MS;
        assert(packets[i].frames <= max_ms * 48u);
        assert(packets[i].ms - packets[i - 1].ms <= max_ms);
    }
}

static void resume_discards_unsent_idle_audio_without_rewinding_wire_counters(void) {
    pause_fixture();
    pause_run_until(100);
    set_usb_streaming(false);
    defer_submission = true;
    pause_run_until(130);
    assert(media_tracker.codec_storage_count && !playback_encoder_busy());
    unsigned before_resume = packet_count;
    uint16_t sequence_before = aaceld_frame_sequence;
    uint32_t timestamp_before = media_tracker.rtp_timestamp;
    uint32_t encoded_before = encoder_job.cancelled;
    uint32_t pending_bytes = media_tracker.codec_storage_count;
    uint32_t pending_frames = media_tracker.codec_num_frames * 480u;
    set_usb_streaming(true);
    assert(aaceld_frame_sequence == sequence_before && media_tracker.rtp_timestamp == timestamp_before);
    assert(!playback_encoder_packet_current(NULL));
    assert(encoder_job.cancelled == encoded_before + 1);
    playback_trace_event_t discard = playback_trace.events[
        (playback_trace.head + PLAYBACK_TRACE_EVENTS - 1) % PLAYBACK_TRACE_EVENTS];
    assert(discard.kind == TRACE_ENCODER_DISCARD && discard.a == pending_frames && discard.b == pending_bytes);
    assert(!playback_trace.stats[TRACE_ACTIVE_DROP]);
    assert(!media_tracker.codec_storage_count && !media_tracker.codec_num_frames && !media_tracker.codec_ready_to_send);
    assert(aaceld_frame_sequence == sequence_before && media_tracker.rtp_timestamp == timestamp_before);
    defer_submission = false;
    pause_run_until(170);
    assert(packet_count > before_resume);
    assert(packets[before_resume].input == 1 && packets[before_resume].frames == 480);
    assert(packets[before_resume].timestamp == timestamp_before && packets[before_resume].sequence == sequence_before);
    assert(!encoder_resets && media_tracker.streaming);
}

static void low_target_receipts_keep_usb_idle_and_relay_packet_cadence(void) {
    enum { USB_ACTIVE, USB_IDLE, PHONE_RELAY };
    enum { LOW_CONFIRMED, OFF_REQUESTED, OFF_QUEUED, OFF_SENT, LATE_LOW,
           LOW_QUEUED, NORMAL_CONFIRMED };
    for (unsigned route = USB_ACTIVE; route <= PHONE_RELAY; ++route)
    for (unsigned state = LOW_CONFIRMED; state <= NORMAL_CONFIRMED; ++state) {
        pause_fixture();
        if (route != USB_ACTIVE) set_usb_streaming(false);
        if (route == PHONE_RELAY) phone_opened = phone_active = phone_buffer_started = true;
        if (state >= OFF_REQUESTED && state <= LATE_LOW) {
            playback_game_request(&playback_game, false);
            if (state >= OFF_QUEUED) playback_game_queued(&playback_game, 150, now, 0);
            if (state >= OFF_SENT) playback_game_observe_send(&playback_game, now, 1, 150, 0);
        }
        if (state == LATE_LOW || state == NORMAL_CONFIRMED) {
            if (state == NORMAL_CONFIRMED) {
                playback_game_request(&playback_game, false);
                playback_game_queued(&playback_game, 150, now, 0);
                playback_game_observe_send(&playback_game, now, 1, 150, 0);
            }
            assert(!playback_game_step(&playback_game, true, true, true, now, true,PLAYBACK_GAME_DEFAULT_MS));
            assert(!playback_game.changed && !playback_game.low_sent && playback_game.target == 150);
            receiver_buffer_ms = 150;
            if (state == LATE_LOW) {
                // dongle_playback_receive_buffer_sent records any actual low write,
                // including a queued low receipt that arrives after Off supersedes it.
                playback_game.low_sent = true;
                receiver_buffer_ms = PLAYBACK_GAME_DEFAULT_MS;
            }
        } else if (state == LOW_QUEUED) {
            playback_game = (playback_game_t) {.requested = true};
            playback_game_queued(&playback_game, PLAYBACK_GAME_DEFAULT_MS, now, 0);
            receiver_buffer_ms = 150;
            assert(!playback_game.low_sent && playback_game.changed && playback_game.waiting_tx);
        }
        uint16_t sequence_before = aaceld_frame_sequence;
        uint32_t timestamp_before = media_tracker.rtp_timestamp;
        pause_run_until(120);
        assert(packet_count && !suspend_recovery_pending && !encoder_resets && media_tracker.streaming);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        bool low_cap = PLAYBACK_GAME_STEADY_PACING && state != NORMAL_CONFIRMED;
        unsigned expected_frames = low_cap || route == USB_ACTIVE ? 480 :
            route == PHONE_RELAY ? 960 :
            (state == LOW_CONFIRMED || state == OFF_REQUESTED || state == LOW_QUEUED) ? 960 : 1440;
        for (unsigned i = 0; i < packet_count; ++i) {
            assert(packets[i].frames == expected_frames);
            if (i) assert(packets[i].ms - packets[i - 1].ms == expected_frames / 48u);
        }
        assert(media_tracker.rtp_timestamp == timestamp_before + packet_count * expected_frames);
        assert(aaceld_frame_sequence == ((sequence_before + packet_count * expected_frames / 480u) & 0xfffu));
    }
}

static void delayed_send(unsigned spacing_ms) {
    defer_submission = true;
    pause_run_until(now + spacing_ms);
    assert(send_requested && media_tracker.codec_ready_to_send);
    defer_submission = false;
    send_requested = false;
    a2dp_demo_send_media_packet();
}

static void replace_channel_during_submit(void) {
    submit_hook = NULL;
    a2dp_demo_timer_stop(&media_tracker);
    pause_fixture(); // The new channel reuses the endpoint and identifiers.
    defer_submission = true;
    pause_run_until(10);
    assert(send_requested && media_tracker.codec_ready_to_send == 1);
}

static void close_usb_during_submit(void) {
    submit_hook = NULL;
    set_usb_streaming(false);
}

static void reopen_usb_during_submit(void) {
    close_usb_during_submit();
    set_usb_streaming(true);
}

static void submit_result_belongs_to_the_original_packet(void) {
    for (unsigned refused = 0; refused <= 1; ++refused) {
        pause_fixture();
        send_failures = refused;
        submit_hook = replace_channel_during_submit;
        delayed_send(10);
        assert(!submit_hook && !media_tracker.rtp_timestamp && aaceld_frame_sequence == 4095);
        assert(media_tracker.codec_ready_to_send == 1 && media_tracker.codec_num_frames == 1);
        assert(!media_last_sent_us && !playback_metrics.send_failures);
        defer_submission = false;
        pause_run_until(11);
        assert(packet_count == 1 && media_tracker.rtp_timestamp == 480 && !aaceld_frame_sequence);
    }
    // Closing just USB still commits the accepted packet on this same media channel.
    pause_fixture();
    submit_hook = close_usb_during_submit;
    delayed_send(10);
    assert(!is_usb_streaming && media_tracker.rtp_timestamp == 480 && !aaceld_frame_sequence);
}

static void usb_generation_change_starts_a_fresh_continuity_measurement(void) {
    if (!PLAYBACK_GAME_STEADY_PACING) return;
    pause_fixture();
    pause_run_until(100);
    for (unsigned i = 0; i < 16; ++i) delayed_send(12);
    assert(output_continuity.deficit_us > 30000u && output_continuity.over_budget);
    assert(!playback_transport_stale && !playback_encoder_busy() && !media_tracker.codec_storage_count);
    uint32_t previous_epoch = encoder_job.epoch_at_prepare;
    unsigned sent_before = packet_count;
    set_usb_streaming(false);
    set_usb_streaming(true); // No idle AU or stale queued packet existed between these edges.
    assert(atomic_load(&encoder_job.epoch) != previous_epoch);
    while (packet_count == sent_before) pause_run_until(now + 1);
    assert(encoder_job.epoch_at_prepare != previous_epoch);
    assert(output_continuity.armed && !output_continuity.deficit_us && !output_continuity.over_budget);
    assert(!playback_transport_stale && !suspend_recovery_pending && !encoder_resets);
}

static void usb_reopen_during_submit_retires_the_old_deficit(void) {
    if (!PLAYBACK_GAME_STEADY_PACING) return;
    pause_fixture();
    pause_run_until(100);
    for (unsigned i = 0; i < 18; ++i) delayed_send(12);
    assert(output_continuity.over_budget && !playback_transport_stale);
    uint32_t timestamp = media_tracker.rtp_timestamp;
    uint16_t sequence = aaceld_frame_sequence;
    // The USB IRQ replaces the source on the exact grant that would
    // otherwise trigger recovery. Bluetooth still accepted its last AU.
    submit_hook = reopen_usb_during_submit;
    delayed_send(12);
    assert(!submit_hook && media_tracker.rtp_timestamp == timestamp + 480);
    assert(aaceld_frame_sequence == ((sequence + 1u) & 0xfffu));
    assert(!output_continuity.armed && !playback_transport_stale);
    allow_recovery = true;
    pause_run_until(now + 100);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(output_continuity.armed && !output_continuity.over_budget);
}

static void game_mode_off_preserves_a_latched_recovery(void) {
    if (!PLAYBACK_GAME_STEADY_PACING) return;
    pause_fixture();
    pause_run_until(100);
    for (unsigned i = 0; i < 19; ++i) delayed_send(12);
    assert(playback_transport_stale && output_continuity.over_budget);
    assert(!playback_metrics.recoveries && media_tracker.streaming);
    uint16_t sequence_before = aaceld_frame_sequence;
    uint32_t timestamp_before = media_tracker.rtp_timestamp;
    assert(dongle_playback_game_mode(false) == DONGLE_ACCEPTED);
    assert(!playback_game.requested && output_continuity.over_budget);
    assert(playback_transport_stale); // Preference changes cannot erase a measured transport fault.
    allow_recovery = true;
    playback_audio_work(now);
    assert(playback_metrics.recoveries == 1 && suspend_recovery_pending && recovery_reset_encoder);
    assert(!media_tracker.streaming && !encoder_resets);
    assert(aaceld_frame_sequence == sequence_before && media_tracker.rtp_timestamp == timestamp_before);
}

static void reopen_during_sbc_frame(void) {
    pcm_read_hook = NULL;
    set_usb_streaming(false);
    set_usb_streaming(true);
    int16_t pcm[1440 * 2] = {0};
    audio_slot_push_samples(pcm, 1440);
}

static void sbc_discards_unsent_audio_on_usb_reopen(void) {
    enum { PARTIAL, WAITING, REFUSED, DURING_READ, SAME_STREAM };
    for (unsigned scenario = PARTIAL; scenario <= SAME_STREAM; ++scenario) {
        initialize(1, 128, 118, 10, 656); // Five stereo frames per packet.
        is_usb_streaming = is_streaming = true;
        packet_count = 0;
        playback_usb_clock_reset(&usb_clock);
        assert(playback_pcm_reset(&playback_pcm, PLAYBACK_USB_ACTIVE_LIMIT, false));
        playback_pcm.primed_on_wire = true;
        int16_t pcm[1440 * 2] = {0};
        audio_slot_push_samples(pcm, 1440);
        memset(btstack_sbc_encoder_sbc_buffer(), 0x11, 118);
        media_tracker.samples_ready = scenario == PARTIAL ? 384 : 640;
        if (scenario == DURING_READ) pcm_read_hook = reopen_during_sbc_frame;
        playback_prepare_packet(&media_tracker, now);
        if (scenario == DURING_READ) {
            assert(!pcm_read_hook && !send_requested && playback_pcm.used == 1440);
        } else assert(media_tracker.codec_num_frames == (scenario == PARTIAL ? 3 : 5));
        if (scenario == REFUSED || scenario == SAME_STREAM) {
            send_failures = 1;
            send_requested = false;
            a2dp_demo_send_media_packet();
            assert(media_tracker.codec_ready_to_send == 2 && !emitted);
        }
        if (scenario != SAME_STREAM) {
            if (scenario != DURING_READ) reopen_during_sbc_frame();
            memset(btstack_sbc_encoder_sbc_buffer(), 0x22, 118);
            if (scenario == WAITING) {
                send_requested = false;
                a2dp_demo_send_media_packet();
            }
            if (scenario == REFUSED) {
                playback_prepare_packet(&media_tracker, now);
                assert(!send_requested); // No retry from the old USB stream.
            }
            assert(!emitted && !media_tracker.rtp_timestamp);
            media_tracker.samples_ready = 640;
        }
        playback_prepare_packet(&media_tracker, now);
        assert(send_requested && media_tracker.codec_storage_count == 590);
        for (unsigned i = 1; i <= 590; ++i)
            assert(media_tracker.codec_storage[i] == (scenario == SAME_STREAM ? 0x11 : 0x22));
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(emitted == 640 && media_tracker.rtp_timestamp == 640);
        assert(encoder_job.cancelled == (scenario != SAME_STREAM));
    }
}

static void mic_edge_keeps_current_usb_audio(void) {
    for (unsigned closing = 0; closing <= 1; ++closing) {
        for (unsigned retry = 0; retry <= 1; ++retry) {
            pause_fixture();
            playback_game = (playback_game_t){.target = 150, .phase = GAME_OFF};
            receiver_buffer_ms = 150;
            mic_usb_receiving = closing;
            // Replace the silent prefill with 20 ms of numbered stereo input.
            assert(playback_pcm_reset(&playback_pcm, audio_slot_capacity(), false));
            playback_pcm.primed_on_wire = true;
            int previous = 0;
            for (int ms = -19; ms <= 120; ++ms) {
                int16_t samples[96];
                for (int i = 0; i < 48; ++i) {
                    samples[i*2] = (int16_t)((ms + 19)*48 + i + 1);
                    samples[i*2+1] = -samples[i*2];
                }
                audio_slot_push_samples(samples, 48);
                if (ms <= 0) continue;
                now = ms;
                if (now == 110) {
                    defer_submission = !retry;
                    send_failures = retry;
                }
                if (now == 111) {
                    assert(media_tracker.codec_ready_to_send == 1 + retry);
                    defer_submission = true;
                    mic_usb_receiving = !closing;
                    mic_stopping = closing;
                    dongle_playback_mic_request_changed();
                }
                if (now == 112) defer_submission = false;
                pause_worker();
                if (now == 100) previous = encoder_pcm.q31[958] >> 16;
                if (now == 112) {
                    assert(packet_count == 11 && packets[10].ms == 112);
                    assert(previous > 0 && (encoder_pcm.q31[0] >> 16) == previous + 1);
                }
            }
            assert(!encoder_job.cancelled && !playback_metrics.pcm_underflows);
            assert(packet_count == 12 && encode_calls == 12 && emitted == 12 * 480);
            assert(playback_metrics.send_failures == retry);
        }
    }

    // Neither a stale source nor a packet outside its live budget can be revived.
    for (unsigned stale = 0; stale < 5; ++stale) {
        pause_fixture();
        defer_submission = true;
        pause_run_until(10);
        assert(send_requested && media_tracker.codec_ready_to_send == 1);
        switch (stale) {
            case 0: ++usb_playback_revision; break;
            case 1: ++control_session; break;
            case 2: playback_encoder_invalidate(); break;
            case 3: audio_owned = false; break;
            case 4: now += playback_game_transport_budget_ms(&playback_game); break;
        }
        mic_usb_receiving = true;
        dongle_playback_mic_request_changed();
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(!packet_count && encoder_job.cancelled == 1);
    }
}

static void mic_close_keeps_fresh_held_unit(void) {
    enum { FRESH, EXPIRED, REPLACED, NEW_OWNER, WRONG_TARGET, REOPEN_PAIR };
    for (unsigned scenario = FRESH; scenario <= REOPEN_PAIR; ++scenario) {
        pause_fixture();
        playback_game = (playback_game_t){.target = 150, .phase = GAME_OFF};
        receiver_buffer_ms = 150;
        mic_usb_receiving = true;
        pause_run_until(100);
        assert(packet_count == 10);

        // Delay the worker for three units. Completion holds the first
        // encoded unit for a pair, then USB closes before main checks ownership.
        int16_t pcm[1440 * 2] = {0};
        audio_slot_push_samples(pcm, 1440);
        now += 30;
        pause_worker();
        assert(!send_requested && !media_tracker.codec_ready_to_send &&
               media_tracker.codec_num_frames == 1 && media_tracker.samples_ready == 960);
        if (scenario == REOPEN_PAIR) {
            // A coalesced mic reopen can preserve an encoded pair awaiting a grant.
            // That old pair cannot justify holding the new mic's first single.
            defer_submission = true;
            pause_worker();
            assert(send_requested && media_tracker.codec_num_frames == 2);
            ++repair_mic;
            dongle_playback_mic_request_changed();
            send_requested = false;
            a2dp_demo_send_media_packet();
            assert(packet_count == 11 && packets[10].frames == 960);
            audio_slot_push_samples(pcm, 480);
            now += 10;
            pause_worker();
            assert(media_tracker.samples_ready == 480 && send_requested && media_tracker.codec_num_frames == 1);
            continue;
        }
        packet_oldest_us = time_us_32() - (scenario == EXPIRED ? 12000u : 11999u);
        if (scenario == REPLACED) ++usb_playback_revision;
        if (scenario == NEW_OWNER) ++owner_visit;
        if (scenario == WRONG_TARGET) receiver_buffer_ms = 60;
        mic_usb_receiving = false;
        mic_stopping = true;
        dongle_playback_mic_request_changed();
        assert(!dongle_playback_prepare_duplex_pair());
        if (scenario != FRESH) {
            assert(!playback_encoder_packet_current(NULL));
            assert(encoder_job.cancelled == 1 && packet_count == 10);
            continue;
        }
        pause_worker();
        assert(packet_count == 11 && packets[10].frames == 480 && encode_calls == 11);
        pause_worker();
        pause_worker();
        assert(!encoder_job.cancelled && packet_count == 13 && encode_calls == 13);
        assert(emitted == 13 * 480 && !media_tracker.samples_ready);
    }
}

static void quiet_mic_restore_retires_trimmed_primer_debt(void) {
    for (unsigned state = 0; state < 3; ++state) {
        pause_fixture();
        playback_game = (playback_game_t){.target = 150, .phase = GAME_OFF};
        receiver_buffer_ms = 150;
        assert(playback_pcm_reset(&playback_pcm, audio_slot_capacity(), true));
        mic_restoring = state == 0;
        mic_stopping = state == 1;
        mic_usb_receiving = state == 2;
        pause_run_until(99);
        assert(packet_count == 9 && !playback_pcm.primed_on_wire);
        defer_submission = true;
        pause_run_until(139);
        defer_submission = false;
        pause_run_until(140);
        assert(packet_count == 10 && playback_pcm.primed_on_wire);
        if (!mic_restoring) {
            assert(media_tracker.samples_ready > 480); // Active or still draining.
            continue;
        }
        assert(media_tracker.samples_ready == 480);
        pause_run_until(210);
        assert(playback_pcm.used >= PLAYBACK_USB_RESERVE && !playback_metrics.pcm_underflows);
        assert(!playback_trace.stats[TRACE_ACTIVE_ZERO] && !playback_metrics.recoveries);
    }
}

static void guarded_continuity_handles_microsecond_wrap(void) {
    playback_continuity_t state = {0};
    uint32_t sent = UINT32_MAX - 40000u;
    assert(!playback_continuity_sent_guarded(&state, sent, 10000, 15000, 15000));
    sent += 30000u;
    assert(!playback_continuity_sent_guarded(&state, sent, 10000, 15000, 15000));
    assert(state.over_budget && state.deficit_us == 20000u);
    sent += 10000u;
    assert(!playback_continuity_sent_guarded(&state, sent, 10000, 15000, 15000));
    sent += 10000u; // The grace interval crosses UINT32_MAX without losing its deadline.
    assert(playback_continuity_sent_guarded(&state, sent, 10000, 15000, 15000));
    assert(state.deficit_us == 20000u);
    assert(!playback_continuity_sent_guarded(&state, sent, 10000, 15000, 15000));
    assert(!state.over_budget && state.deficit_us == 10000u); // A real extra AU repays the deficit.
}

int main(void) {
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    stale_idle_job_cannot_spend_the_new_prefix();
    reopened_usb_rebuilds_reserve_before_adjusting();
    warm_usb_reopen_keeps_the_onset();
#endif
    submit_result_belongs_to_the_original_packet();
    mic_edge_keeps_current_usb_audio();
    mic_close_keeps_fresh_held_unit();
    quiet_mic_restore_retires_trimmed_primer_debt();
    guarded_continuity_handles_microsecond_wrap();
    resume_discards_unsent_idle_audio_without_rewinding_wire_counters();
    low_target_receipts_keep_usb_idle_and_relay_packet_cadence();
    short_usb_pause_respects_the_live_receiver_target();
    game_mode_off_preserves_a_latched_recovery();
    usb_generation_change_starts_a_fresh_continuity_measurement();
    usb_reopen_during_submit_retires_the_old_deficit();
    sbc_discards_unsent_audio_on_usb_reopen();
    puts("USB pause: live receiver cadence and accepted-wire continuity passed");
    return 0;
}
