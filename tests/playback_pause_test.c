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

static void usb_media_cancel_volume(void) {}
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
        .low_latency_confirmed = true, .target = PLAYBACK_GAME_TARGET_MS,
        .phase = GAME_CONFIRMED,
    };
    receiver_buffer_ms = PLAYBACK_GAME_TARGET_MS;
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
        if ((int32_t)(now - media_tracker.audio_timer.timeout) >= 0)
            avdtp_audio_timeout_handler(&media_tracker.audio_timer);
        playback_audio_work(now);
        complete_test_encode();
        if (send_requested && !defer_submission) {
            send_requested = false;
            a2dp_demo_send_media_packet();
        }
    }
}

static void print_packet_schedule(unsigned from, const char *phase) {
    fprintf(stderr, "%s target=%u ms:", phase, PLAYBACK_GAME_TARGET_MS);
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
    assert(playback_game.target == PLAYBACK_GAME_TARGET_MS && playback_game.low_sent);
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
    // At 15 ms the open stream cannot safely switch to a 20 ms idle cadence.
    // The wider target keeps its existing legal packet grouping.
    for (unsigned i = before_pause; i < after_pause; ++i) {
        assert(packets[i].input == 0);
        assert(packets[i].frames <= PLAYBACK_GAME_TARGET_MS * 48u);
        assert(packets[i].ms - packets[i - 1].ms <= PLAYBACK_GAME_TARGET_MS);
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
    set_usb_streaming(true);
    assert(aaceld_frame_sequence == sequence_before && media_tracker.rtp_timestamp == timestamp_before);
    assert(!playback_encoder_packet_current(NULL));
    assert(encoder_job.cancelled == encoded_before + 1);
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
            assert(!playback_game_step(&playback_game, true, true, true, now, true));
            assert(!playback_game.changed && !playback_game.low_sent && playback_game.target == 150);
            receiver_buffer_ms = 150;
            if (state == LATE_LOW) {
                // dongle_playback_receive_buffer_sent records any actual low write,
                // including a queued low receipt that arrives after Off supersedes it.
                playback_game.low_sent = true;
                receiver_buffer_ms = PLAYBACK_GAME_TARGET_MS;
            }
        } else if (state == LOW_QUEUED) {
            playback_game = (playback_game_t) {.requested = true};
            playback_game_queued(&playback_game, PLAYBACK_GAME_TARGET_MS, now, 0);
            receiver_buffer_ms = 150;
            assert(!playback_game.low_sent && playback_game.changed && playback_game.waiting_tx);
        }
        uint16_t sequence_before = aaceld_frame_sequence;
        uint32_t timestamp_before = media_tracker.rtp_timestamp;
        pause_run_until(120);
        assert(packet_count && !suspend_recovery_pending && !encoder_resets && media_tracker.streaming);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        bool low_cap = PLAYBACK_GAME_TARGET_MS < 20u && state != NORMAL_CONFIRMED;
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

static void usb_generation_change_starts_a_fresh_continuity_measurement(void) {
    if (PLAYBACK_GAME_TARGET_MS != 15u) return;
    pause_fixture();
    pause_run_until(100);
    for (unsigned i = 0; i < 8; ++i) delayed_send(12);
    assert(output_continuity.deficit_us > 15000u && output_continuity.over_budget);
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

static void game_mode_off_preserves_a_latched_recovery(void) {
    if (PLAYBACK_GAME_TARGET_MS != 15u) return;
    pause_fixture();
    pause_run_until(100);
    for (unsigned i = 0; i < 10; ++i) delayed_send(12);
    assert(playback_transport_stale && output_continuity.over_budget);
    assert(!playback_metrics.recoveries && media_tracker.streaming);
    uint16_t sequence_before = aaceld_frame_sequence;
    uint32_t timestamp_before = media_tracker.rtp_timestamp;
    assert(dongle_playback_game_mode(false) == DONGLE_ACCEPTED);
    assert(!playback_game.requested && !output_continuity.armed);
    assert(playback_transport_stale); // Preference changes cannot erase a measured transport fault.
    allow_recovery = true;
    playback_audio_work(now);
    assert(playback_metrics.recoveries == 1 && suspend_recovery_pending && recovery_reset_encoder);
    assert(!media_tracker.streaming && !encoder_resets);
    assert(aaceld_frame_sequence == sequence_before && media_tracker.rtp_timestamp == timestamp_before);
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
    guarded_continuity_handles_microsecond_wrap();
    resume_discards_unsent_idle_audio_without_rewinding_wire_counters();
    low_target_receipts_keep_usb_idle_and_relay_packet_cadence();
    short_usb_pause_respects_the_live_receiver_target();
    game_mode_off_preserves_a_latched_recovery();
    usb_generation_change_starts_a_fresh_continuity_measurement();
    puts("USB pause: live receiver cadence and accepted-wire continuity passed");
    return 0;
}
