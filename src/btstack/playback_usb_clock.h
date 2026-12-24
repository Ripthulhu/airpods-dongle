// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_USB_CLOCK_H
#define AIRPODS_PLAYBACK_USB_CLOCK_H
#include <stdbool.h>
#include <stdint.h>

#define PLAYBACK_USB_RESERVE 960u
#define PLAYBACK_USB_DEADBAND 120u
// Ask the host for a small correction before the filtered queue reaches the
// separate 840-frame recovery floor. The operating target remains 960 frames.
#define PLAYBACK_USB_FEEDBACK_BAND 24u

// Only confirmed normal-buffer catch-up may use the low edge of the clock band.
static inline bool playback_usb_catchup_covered(uint32_t used, uint32_t due) {
    return used >= due && used - due >= PLAYBACK_USB_RESERVE - PLAYBACK_USB_DEADBAND;
}

// Retain 40 ms of send stalls plus encoding and one scheduler-phase unit.
#define PLAYBACK_USB_ACTIVE_LIMIT 3840u
#define PLAYBACK_USB_DEBT_LIMIT 2880u
#define PLAYBACK_USB_GRANT_US 90000u
#if AIRPODS_USB_EXPLICIT_FEEDBACK
#include <stdatomic.h>

// A 9 ms refill reads one whole unit. On return to 10 ms the unspent
// clock balance scales by 9/10 (playback_clock_switch). Compare in clock
// units to keep fractional debt and avoid rounding down the required PCM.
static inline bool playback_usb_refill_covered(uint32_t used, uint32_t frames,
        uint32_t due, uint32_t fraction, uint32_t elapsed_ms) {
    if (due < frames || used < frames + PLAYBACK_USB_RESERVE) return false;
    uint64_t balance = (uint64_t)(due - frames) * 99000u + fraction;
    uint64_t spare = used - frames - PLAYBACK_USB_RESERVE;
    return balance * 9u + (uint64_t)elapsed_ms * 48u * 990000u <= spare * 990000u;
}
#endif
typedef struct {
    int32_t fill_q8;
    uint32_t rate_q16;
    bool catching_up;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    bool reopening;
    uint16_t idle_tail;
    _Atomic uint32_t feedback_sample;
    uint32_t filter_updated_us;
#endif
} playback_usb_clock_t;

#if AIRPODS_USB_EXPLICIT_FEEDBACK
// The USB feedback callback can read this snapshot without taking the PCM lock.
// The two low timestamp bits select drift correction or temporary Game Mode drain.
static inline void playback_usb_feedback_publish(playback_usb_clock_t *s, uint32_t now_us,
                                                 bool valid, uint32_t parked_frames) {
    uint32_t correction = s->rate_q16 > 65536u ? 1u : s->rate_q16 < 65536u ? 2u : 0u;
    if (valid && s->fill_q8 > (int32_t)(PLAYBACK_USB_RESERVE + PLAYBACK_USB_FEEDBACK_BAND) * 256)
        correction = 1u;
    if (valid && s->fill_q8 < (int32_t)(PLAYBACK_USB_RESERVE - PLAYBACK_USB_FEEDBACK_BAND) * 256)
        correction = 2u;
    if (parked_frames > PLAYBACK_USB_DEADBAND) correction = 3u;
    uint32_t sample = valid && correction ? (now_us & ~3u) | correction : 0u;
    s->filter_updated_us = valid ? now_us : 0;
    atomic_store_explicit(&s->feedback_sample, sample, memory_order_relaxed);
}

static inline uint32_t playback_usb_feedback_read(playback_usb_clock_t *s, uint32_t now_us) {
    const uint32_t nominal = 48u << 16;
    uint32_t sample = atomic_load_explicit(&s->feedback_sample, memory_order_relaxed);
    if (!sample) return nominal;
    if (now_us - (sample & ~3u) >= 50000u) {
        atomic_compare_exchange_strong_explicit(&s->feedback_sample, &sample, 0,
            memory_order_relaxed, memory_order_relaxed);
        return nominal;
    }
    // One fewer stereo frame per four USB packets drains only the excess
    // from a packet-paced transition. The steady clock uses +/-977 ppm.
    if ((sample & 3u) == 3u) return nominal - (1u << 14);
    return (sample & 3u) == 1u ? nominal - 48u*64u : nominal + 48u*64u;
}
#endif
static inline void playback_usb_clock_reset(playback_usb_clock_t *s) {
    s->fill_q8=PLAYBACK_USB_RESERVE*256; s->rate_q16=65536; s->catching_up=false;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    s->reopening = false;
    s->idle_tail = 0;
    atomic_store_explicit(&s->feedback_sample, 0, memory_order_relaxed);
    s->filter_updated_us = 0;
#endif
}
static inline uint32_t playback_usb_clock_render_rate(playback_usb_clock_t *s,
    uint32_t queued, uint32_t frames) {
    // Repay a complete late packet before spending a deadline correcting less
    // than half a source frame. Keep the FIR phase and the drift estimate.
    if (queued>=frames) s->catching_up=true;
    else if (queued<=frames/4) s->catching_up=false;
    return s->catching_up?65536u:s->rate_q16;
}
static inline uint32_t playback_usb_clock_update(playback_usb_clock_t *s,
    uint32_t remaining, uint32_t frames, bool frozen) {
    if (frozen) return s->rate_q16;
    s->fill_q8+=((int32_t)remaining*256-s->fill_q8)*(int32_t)frames/(480*32);
    int32_t error=s->fill_q8-(int32_t)PLAYBACK_USB_RESERVE*256;
    // A 2.5 ms dead band ignores packet phase; +/-64 Q16 covers +/-500 ppm clocks.
    const int32_t deadband = PLAYBACK_USB_DEADBAND * 256;
    s->rate_q16=error>deadband?65600u:error< -deadband?65472u:65536u;
    return s->rate_q16;
}
#endif
