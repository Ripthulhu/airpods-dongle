// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_REFILL_H
#define AIRPODS_PLAYBACK_REFILL_H

// One stereo splice when a 9 ms Off refill runs low. Reuse the encoder's
// existing float workspace for the similarity search and the outgoing overlap.
enum { REFILL_OVERLAP = 192, REFILL_MIN_LAG = 240, REFILL_MAX_LAG = 2400, REFILL_STRIDE = 4,
       REFILL_AU = 480 };
_Static_assert((REFILL_MAX_LAG + REFILL_OVERLAP) / REFILL_STRIDE <= PLAYBACK_RESAMPLE_WINDOW &&
               REFILL_AU + REFILL_OVERLAP <= PLAYBACK_RESAMPLE_WINDOW, "Refill workspace");

static inline uint32_t refill_lookback_index(const playback_pcm_t *pcm, uint32_t lag) {
    return pcm->read >= lag ? pcm->read - lag : pcm->capacity - (lag - pcm->read);
}

static inline uint32_t refill_snapshot(const playback_pcm_t *pcm, playback_resample_t *work) {
    uint32_t past = pcm->usb_valid_past < REFILL_MAX_LAG ? pcm->usb_valid_past : REFILL_MAX_LAG;
    past -= past % REFILL_STRIDE;
    if (past < REFILL_MIN_LAG || pcm->used < REFILL_OVERLAP) return 0;
    uint32_t index = refill_lookback_index(pcm, past);
    for (uint32_t i = 0; i < (past + REFILL_OVERLAP) / REFILL_STRIDE; ++i) {
        memcpy(work->samples + 2*i, pcm->samples + 2*index, 2*sizeof(float));
        index += REFILL_STRIDE;
        if (index >= pcm->capacity) index -= pcm->capacity;
    }
    return past;
}

static inline uint32_t refill_choose_lag(const playback_resample_t *work, uint32_t past, uint32_t queued) {
    const float *ref = work->samples + 2*(past/REFILL_STRIDE);
    float best_error = FLT_MAX;
    uint32_t best = 0;
    uint32_t first = REFILL_MIN_LAG;
    if (queued + first < REFILL_AU)
        first = (REFILL_AU - queued + REFILL_STRIDE - 1u) / REFILL_STRIDE * REFILL_STRIDE;
    for (uint32_t lag = first; lag <= past; lag += REFILL_STRIDE) {
        const float *candidate = ref - 2*(lag/REFILL_STRIDE);
        float error = 0;
        // Compare both channels at pairs of positions spread across the crossfade.
        for (unsigned i = 0; i < REFILL_OVERLAP/REFILL_STRIDE; i += 6) {
            for (unsigned j = 0; j < 4; ++j) {
                float d = ref[2*i+j] - candidate[2*i+j];
                error += d*d;
            }
            if (error >= best_error) break;
        }
        if (error < best_error) {
            best_error = error;
            best = lag;
            if (error == 0) break;
        }
    }
    return best;
}

static inline float *refill_outgoing(playback_resample_t *work) {
    return work->samples + 2*(PLAYBACK_FILTER_TAPS + REFILL_AU);
}

static inline bool refill_crosses_burst(const playback_pcm_t *pcm, uint32_t lag, const float *outgoing) {
    // Similar endpoints can surround a much louder sound. Only inspect the
    // proposed replay if the overlap ends with 32 quiet stereo frames.
    for (unsigned i = REFILL_OVERLAP - 32; i < REFILL_OVERLAP; ++i)
        if (fabsf(outgoing[2*i]) > 0x1p-9f || fabsf(outgoing[2*i+1]) > 0x1p-9f) return false;
    // Sample at most 130 positions beyond the crossfade. Require at least
    // 30 dB of contrast so continuous quiet audio keeps its ordinary splice.
    for (unsigned i = REFILL_OVERLAP; i < lag; i += 17) {
        uint32_t at = refill_lookback_index(pcm, lag - i);
        if (fabsf(pcm->samples[2*at]) > 0x1p-4f || fabsf(pcm->samples[2*at+1]) > 0x1p-4f) return true;
    }
    return false;
}

static inline uint32_t refill_rewind(playback_pcm_t *pcm, playback_resample_t *work,
                                      uint32_t lag, bool *blend) {
    float *outgoing = refill_outgoing(work);
    uint32_t first = pcm->capacity - pcm->read;
    if (first > REFILL_OVERLAP) first = REFILL_OVERLAP;
    memcpy(outgoing, pcm->samples + 2*pcm->read, 2*first*sizeof(float));
    memcpy(outgoing + 2*first, pcm->samples, 2*(REFILL_OVERLAP-first)*sizeof(float));
    // Two matching silent windows can have a complete sound between them.
    // Extend a stereo pause in the outgoing overlap instead. Keep
    // the tail before the pause once, even when it straddles the ring end.
    *blend = true;
    unsigned silent = 0, quiet = 0;
    for (unsigned i = 0; i < REFILL_OVERLAP; ++i) {
        silent = outgoing[2*i] == 0 && outgoing[2*i+1] == 0 ? silent + 1 : 0;
        // Dither can leave a one-bit S16 floor. Require a longer run on
        // both channels to avoid treating a zero crossing as a pause.
        quiet = fabsf(outgoing[2*i]) <= 0x1p-15f && fabsf(outgoing[2*i+1]) <= 0x1p-15f ? quiet + 1 : 0;
        if (silent < 4 && quiet < 16 &&
            (i + 1 != REFILL_OVERLAP || !refill_crosses_burst(pcm, lag, outgoing))) continue;
        // The validated lag covers at least this much consumed ring space.
        lag = pcm->used + REFILL_MIN_LAG < REFILL_AU ? REFILL_AU - pcm->used : REFILL_MIN_LAG;
        uint32_t index = refill_lookback_index(pcm, lag);
        for (unsigned j = 0; j < i; ++j) {
            memcpy(pcm->samples + 2*index, outgoing + 2*j, 2*sizeof(float));
            if (++index == pcm->capacity) index = 0;
        }
        first = pcm->capacity - index;
        if (first > lag) first = lag;
        memset(pcm->samples + 2*index, 0, 2*first*sizeof(float));
        memset(pcm->samples, 0, 2*(lag-first)*sizeof(float));
        *blend = false;
        break;
    }
    pcm->read = refill_lookback_index(pcm, lag);
    pcm->used += lag;
    pcm->usb_valid_past -= lag;
    return lag;
}

static inline void refill_blend(playback_resample_t *work) {
    const float *outgoing = refill_outgoing(work);
    float *in = work->samples + 2*PLAYBACK_FILTER_TAPS;
    for (unsigned i = 0; i < REFILL_OVERLAP; ++i) {
        float t = i * (1.0f / (REFILL_OVERLAP-1));
        for (unsigned ch = 0; ch < 2; ++ch) {
            unsigned j = 2*i + ch;
            in[j] = outgoing[j]*(1.0f-t) + in[j]*t;
        }
    }
}
#endif
