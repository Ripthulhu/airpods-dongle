// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_ADJUST_H
#define AIRPODS_PLAYBACK_ADJUST_H
#include <stdbool.h>
#include <stdint.h>
#include "playback_game_target.h"

#define PLAYBACK_ADJUST_CATCH_UP_UNITS 4u

typedef struct {
    bool pending, running, failed, source_started, automatic_refill, deferred;
    uint8_t interval, losing_units;
    uint16_t target;
    uint32_t goal_frames, started, sent_frames, next_unit_ms;
    uint32_t source_cursor;
#if AIRPODS_PIXEL_PACKET_PACING
    uint32_t refill_frames, refill_max_us;
#endif
} playback_adjust_t;

static inline bool playback_adjust_busy(const playback_adjust_t *s) {
    return s->pending || s->running;
}
static inline void playback_adjust_cancel(playback_adjust_t *s) {
    *s = (playback_adjust_t){0};
}
static inline uint8_t playback_adjust_interval(const playback_adjust_t *s) {
    return s->running ? s->interval : 10;
}
// Follow fixed-rate USB arrivals without turning each millisecond of ingress jitter into pitch modulation.
static inline uint16_t playback_adjust_source_frames(playback_adjust_t *s, uint32_t ingress) {
    int nominal=48*s->interval;
    if (!s->source_started) {
        s->source_cursor=ingress;
        s->source_started=true;
        return (uint16_t)nominal;
    }
    int32_t error=(int32_t)(ingress-s->source_cursor)-nominal;
    int frames=nominal+error/8;
    if (frames<384) frames=384;
    if (frames>528) frames=528;
    frames=(frames+1)/3*3;
    s->source_cursor+=(uint32_t)frames;
    return (uint16_t)frames;
}
// Match the captured finite +/-10% interval change, with 10 ms of entry headroom.
static inline void playback_adjust_request(playback_adjust_t *s, uint16_t delay,
                                            uint16_t target) {
    playback_adjust_cancel(s);
    if (!delay || delay == UINT16_MAX) return;
    uint32_t ms = delay / 10u;
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    // At 15 ms the buds anchor the receiver clock. Keep feeding at 10 ms when draining.
    // No source-clock work is requested, so a high valid report spends no drift budget.
    if (target == PLAYBACK_GAME_TARGET_MS && ms > target) return;
#endif
    uint32_t drift = ms > target ? ms - target : target - ms;
    if (drift > 500u) { s->failed = true; return; }
    if (target != 150 && drift > 10) drift -= 10;
    if (!drift) return;
    s->pending = true; s->target = target;
    s->interval = ms > target ? 11 : 9;
    s->goal_frames = drift * 48u;
}
static inline void playback_adjust_start(playback_adjust_t *s, uint32_t now) {
    if (!s->pending) return;
    s->pending = false; s->running = true;
    s->started = now; s->sent_frames = 0;
    s->next_unit_ms = now;
}
static inline void playback_adjust_poll(playback_adjust_t *s, uint32_t now) {
    if (s->running && (uint32_t)(now - s->started) >= 10000) {
        s->running = false; s->failed = true;
    }
}
static inline void playback_adjust_sent(playback_adjust_t *s, uint32_t frames,
                                         uint32_t now, bool caught_up) {
    if (!s->running) return;
    playback_adjust_poll(s, now);
    if (!s->running) return;
    s->sent_frames += frames;
    int32_t drift = (int32_t)((uint32_t)(now - s->started) * 48u) -
                    (int32_t)s->sent_frames;
    bool losing_reserve = false;
    if (s->interval == 9) {
        // A losing refill consumes the receiver's reserve. Allow a short packet burst to catch up.
        int32_t starting_frames = (int32_t)s->target * 48 - (int32_t)s->goal_frames;
        losing_reserve = s->target == 150 && drift > starting_frames / 2;
        drift = -drift;
    } else if (!caught_up) return; // Only slowing down can mistake a stall for progress.
    if (drift >= (int32_t)s->goal_frames) { s->running = false; return; }
    // A 9 ms sender can gain 1 ms per 9 ms. Allow 200 ms to settle, then
    // require just 1 ms per 40 ms, ignoring short gaps between receipts.
    uint32_t elapsed = now - s->started;
    bool slow_refill = s->automatic_refill && elapsed >= 300u &&
        drift < (int32_t)((elapsed - 200u) * 48u / 40u);
    if (!losing_reserve && !slow_refill) s->losing_units = 0;
    else if (++s->losing_units >= PLAYBACK_ADJUST_CATCH_UP_UNITS) {
        s->running = false;
        s->deferred = s->automatic_refill;
        s->failed = !s->deferred;
    }
}
// A common denominator preserves fractional frame debt when the interval changes.
static inline uint32_t playback_adjust_samples(uint8_t interval, uint32_t elapsed,
                                                uint32_t rate, uint32_t *remainder) {
    uint32_t scale = interval == 11 ? 90 : interval == 9 ? 110 : 99;
    uint64_t numerator = (uint64_t)elapsed * rate * scale + *remainder;
    *remainder = (uint32_t)(numerator % 99000u);
    return (uint32_t)(numerator / 99000u);
}
#endif
