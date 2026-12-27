// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_DONGLE_PLAYBACK_PCM_H
#define AIRPODS_DONGLE_PLAYBACK_PCM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include "playback_filter.h"
#ifndef PLAYBACK_PCM_Q31_TYPE
#define PLAYBACK_PCM_Q31_TYPE int32_t
#endif
typedef PLAYBACK_PCM_Q31_TYPE playback_q31_t;
_Static_assert(sizeof(playback_q31_t)==4,"Q31 samples must be 32 bits");

_Static_assert(sizeof(float) == sizeof(uint32_t) && FLT_RADIX == 2 &&
               FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128, "USB float requires binary32");
static inline uint32_t playback_pcm_finite_bits(const void *src) {
    uint32_t bits;
    memcpy(&bits, src, sizeof(bits));
    // Keep finite USB samples bit for bit, including subnormals and -0.
    return (bits & 0x7fffffffu) < 0x7f800000u ? bits : 0;
}

static inline int16_t playback_pcm_quantize(float sample) {
    if(!isfinite(sample))return 0;
    if(sample>=32767.0f/32768.0f)return INT16_MAX;
    if(sample<= -1.0f)return INT16_MIN;
    float scaled=sample*32768.0f;
    return (int16_t)(scaled+(scaled<0?-0.5f:0.5f));
}
static inline playback_q31_t playback_pcm_quantize_q31(float sample) {
    // Multiplication by a power of two is exact here. roundf keeps ties away
    // from zero, including just below the point where binary32 becomes integral.
    if (fabsf(sample) < 1.0f) return (playback_q31_t)roundf(sample * 0x1p31f);
    if (!isfinite(sample)) return 0;
    return sample < 0 ? INT32_MIN : INT32_MAX;
}
static inline void playback_pcm_store(void *dst,uint32_t index,float value,bool wide) {
    if(wide)((playback_q31_t *)dst)[index]=playback_pcm_quantize_q31(value);
    else ((int16_t *)dst)[index]=playback_pcm_quantize(value);
}

// The 480-frame stereo ELD job and legacy S16 codecs share the same scratch bank.
typedef union {
    int16_t s16[2048];
    playback_q31_t q31[480*2];
    float f32[1024];
} playback_encoder_pcm_t;
_Static_assert(sizeof(playback_encoder_pcm_t)==4096,"Encoder staging must fit scratch-X");

// One bounded stereo pool shared by USB input and the encoder. Callers serialize it.
#define PLAYBACK_PCM_FRAMES 8192u
#define PLAYBACK_PRIMING_FRAMES 4800u
#define PLAYBACK_USB_MIN_FRAMES 1440u
typedef struct {
    float samples[PLAYBACK_PCM_FRAMES * 2];
    uint32_t read;
    uint32_t used;
    uint32_t capacity;
    uint32_t dropped_pending;
#if AIRPODS_PIXEL_PACKET_PACING
    // Extra USB frames retained while the receiver's buffer drains.
    uint32_t usb_pacing_reserve;
    uint32_t usb_valid_past, usb_last_ingress_us;
#endif
    uint32_t priming;
    uint32_t fraction;
    float history[PLAYBACK_FILTER_TAPS*2];
    bool primed_on_wire;
    uint16_t usb_trim_frames; // Policy cuts since the previous USB ELD read.
} playback_pcm_t;

static inline bool playback_pcm_reset(playback_pcm_t *pcm, uint32_t capacity,
                                      bool prime) {
    if (capacity == 0 || capacity > PLAYBACK_PCM_FRAMES ||
        (prime && capacity < PLAYBACK_PRIMING_FRAMES)) return false;
    pcm->read = pcm->used = pcm->dropped_pending = 0;
    pcm->usb_trim_frames = 0;
#if AIRPODS_PIXEL_PACKET_PACING
    pcm->usb_pacing_reserve = 0;
    pcm->usb_valid_past = 0;
#endif
    pcm->fraction = 0;
    memset(pcm->history,0,sizeof(pcm->history));
    pcm->capacity = capacity;
    pcm->priming = prime ? PLAYBACK_PRIMING_FRAMES : 0;
    pcm->primed_on_wire = false;
    return true;
}

// Changing input discards its PCM, without restarting the AirPods' warm stream.
static inline void playback_pcm_clear(playback_pcm_t *pcm, uint32_t capacity) {
    if (capacity == 0 || capacity > PLAYBACK_PCM_FRAMES) return;
    pcm->read = pcm->used = pcm->dropped_pending = 0;
    pcm->usb_trim_frames = 0;
#if AIRPODS_PIXEL_PACKET_PACING
    pcm->usb_pacing_reserve = 0;
    pcm->usb_valid_past = 0;
#endif
    pcm->fraction = 0;
    memset(pcm->history,0,sizeof(pcm->history));
    pcm->capacity = capacity;
}

static inline void playback_pcm_sent(playback_pcm_t *pcm) {
    if (pcm->priming == 0 && !pcm->primed_on_wire) {
        // Startup losses must not become overdue work in the active stream.
        pcm->dropped_pending = 0;
        pcm->primed_on_wire = true;
    }
}

static inline void playback_pcm_push_data(playback_pcm_t *pcm, const void *data,
                                          uint32_t frames, bool floating) {
    const uint8_t *src=data;
    if (pcm->capacity == 0 || src == NULL) return;
    if (frames > pcm->capacity - pcm->used) {
        uint32_t dropped = frames - (pcm->capacity - pcm->used);
        // Track overwritten frames so overdue work is not trimmed twice.
        // This accounting must never cancel healthy or future output deadlines.
        pcm->dropped_pending = dropped > UINT32_MAX - pcm->dropped_pending ?
            UINT32_MAX : pcm->dropped_pending + dropped;
    }
    // Overflow keeps the newest whole stereo frames, never stale audio after a stall.
    if (frames > pcm->capacity) {
        src += (size_t)(frames - pcm->capacity)*2*(floating?sizeof(float):sizeof(int16_t));
        frames = pcm->capacity;
    }
    if (frames > pcm->capacity - pcm->used) {
        uint32_t drop = frames - (pcm->capacity - pcm->used);
        pcm->read += drop;
        if (pcm->read >= pcm->capacity) pcm->read -= pcm->capacity;
        pcm->used -= drop;
    }
    uint32_t write = pcm->read + pcm->used;
    if (write >= pcm->capacity) write -= pcm->capacity;
    pcm->used += frames;
#if AIRPODS_PIXEL_PACKET_PACING
    // Producer wrap can overwrite consumed samples even without dropping a queued frame.
    if (pcm->usb_valid_past > pcm->capacity - pcm->used)
        pcm->usb_valid_past = pcm->capacity - pcm->used;
#endif
    while (frames) {
        uint32_t span = pcm->capacity - write;
        if (span > frames) span = frames;
        float *dest = pcm->samples + 2u * write;
        if (floating) {
            for (uint32_t i = 0; i < 2u * span; ++i) {
                uint32_t bits = playback_pcm_finite_bits(src);
                src += sizeof(bits);
                memcpy(dest + i, &bits, sizeof(bits));
            }
        } else {
            for (uint32_t i = 0; i < 2u * span; ++i) {
                int16_t sample;
                memcpy(&sample, src, sizeof(sample));
                src += sizeof(sample);
                dest[i] = (float)sample * 0x1p-15f;
            }
        }
        frames -= span;
        write = 0;
    }
}
static inline void playback_pcm_push(playback_pcm_t *pcm,const int16_t *src,uint32_t frames) {
    playback_pcm_push_data(pcm,src,frames,false);
}
static inline void playback_pcm_push_float(playback_pcm_t *pcm,const float *src,uint32_t frames) {
    playback_pcm_push_data(pcm,src,frames,true);
}

// Priming and a disconnected sink must not leave a permanent live-audio backlog.
static inline uint32_t playback_pcm_limit(playback_pcm_t *pcm, uint32_t frames) {
    if (pcm->used <= frames) return 0;
#if AIRPODS_PIXEL_PACKET_PACING
    pcm->usb_valid_past = 0;
#endif
    uint32_t drop = pcm->used - frames;
    pcm->read += drop;
    if (pcm->read >= pcm->capacity) pcm->read -= pcm->capacity;
    pcm->used = frames;
    return drop;
}

// Include already charged ingress trims only while their PCM is still
// resident. Passing the current fill as keep joins a trim without a new cut.
static inline uint32_t playback_pcm_rebase(playback_pcm_t *pcm, uint32_t keep, uint32_t prior_loss) {
    enum { fade = 96 }; // 2 ms at 48 kHz
    uint32_t from = pcm->read;
    if (!pcm->dropped_pending && prior_loss <= pcm->capacity - pcm->used)
        from = from >= prior_loss ? from - prior_loss : pcm->capacity - (prior_loss - from);
    pcm->usb_trim_frames = 0;
    uint32_t drop = playback_pcm_limit(pcm, keep);
    if (from == pcm->read || pcm->used < fade) return drop;
    // For cuts shorter than the fade the spans overlap. Work backwards
    // so each original stereo frame is read before it can be overwritten.
    for (unsigned i = fade; i--;) {
        uint32_t src = from + i, dst = pcm->read + i;
        if (src >= pcm->capacity) src -= pcm->capacity;
        if (dst >= pcm->capacity) dst -= pcm->capacity;
        float t = i * (1.0f / fade);
        for (unsigned ch = 0; ch < 2; ++ch)
            pcm->samples[2*dst+ch] = pcm->samples[2*src+ch]*(1.0f-t) + pcm->samples[2*dst+ch]*t;
    }
    return drop;
}

static inline void playback_pcm_history(playback_pcm_t *pcm,uint32_t frames) {
    if(!frames)return;
    uint32_t keep=frames<PLAYBACK_FILTER_TAPS?frames:PLAYBACK_FILTER_TAPS;
    if(keep<PLAYBACK_FILTER_TAPS)
        memmove(pcm->history,pcm->history+keep*2,(PLAYBACK_FILTER_TAPS-keep)*2*sizeof(float));
    for(uint32_t i=0;i<keep;++i) {
        uint32_t index=pcm->read+frames-keep+i;
        if(index>=pcm->capacity)index-=pcm->capacity;
        pcm->history[2*(PLAYBACK_FILTER_TAPS-keep+i)]=pcm->samples[2*index];
        pcm->history[2*(PLAYBACK_FILTER_TAPS-keep+i)+1]=pcm->samples[2*index+1];
    }
}

static inline bool playback_pcm_consume(playback_pcm_t *pcm,uint32_t frames) {
    if(!pcm->capacity || frames>pcm->used)return false;
#if AIRPODS_PIXEL_PACKET_PACING
    pcm->usb_valid_past = 0; // A raw read or a timeline discard breaks the USB FIR history.
#endif
    playback_pcm_history(pcm,frames);
    pcm->read+=frames;
    if(pcm->read>=pcm->capacity)pcm->read-=pcm->capacity;
    pcm->used-=frames;
    return true;
}

static inline uint32_t playback_pcm_read_format(playback_pcm_t *pcm, void *dst,
                                         uint32_t frames,bool wide) {
    uint32_t prefix = pcm->priming < frames ? pcm->priming : frames;
    pcm->priming -= prefix;
    size_t element=wide?sizeof(int32_t):sizeof(int16_t);
    if (prefix) memset(dst, 0, (size_t)prefix * 2 * element);
    uint32_t copied = frames - prefix;
    if (copied > pcm->used) copied = pcm->used;
    if (copied) {
        for(uint32_t frame=0;frame<copied;++frame) {
            uint32_t index=pcm->read+frame;
            if(index>=pcm->capacity)index-=pcm->capacity;
            for(unsigned channel=0;channel<2;++channel)
                playback_pcm_store(dst,2u*(prefix+frame)+channel,pcm->samples[2u*index+channel],wide);
        }
        (void)playback_pcm_consume(pcm,copied);
    }
    uint32_t filled = prefix + copied;
    if (filled < frames) {
        memset((uint8_t *)dst + filled * 2 * element, 0, (size_t)(frames - filled) * 2 * element);
    }
    return copied;
}
static inline uint32_t playback_pcm_read(playback_pcm_t *pcm,int16_t *dst,uint32_t frames) {
    return playback_pcm_read_format(pcm,dst,frames,false);
}
static inline uint32_t playback_pcm_read_q31(playback_pcm_t *pcm,playback_q31_t *dst,uint32_t frames) {
    return playback_pcm_read_format(pcm,dst,frames,true);
}

// Fixed USB ingress needs matching resampling while the receiver fills or drains.
// Whole 480-frame ELD units keep phase integral across 0.9/1.0/1.1 transitions.
// Copy under the producer lock; filtering runs afterwards with USB IRQs enabled.
#define PLAYBACK_RESAMPLE_WINDOW 1128u
typedef struct {
    float samples[(PLAYBACK_RESAMPLE_WINDOW+PLAYBACK_FILTER_TAPS)*2];
    uint32_t frames,rate,fraction;
} playback_resample_t;
// With missing!=NULL, preserve the FIR timeline through an input shortage.
// missing counts padded required-window frames, including a possible single
// lookahead frame which is not consumed into the next history yet.
static inline bool playback_pcm_prepare_resample_fill(playback_pcm_t *pcm,playback_resample_t *work,
                                                 uint32_t frames,uint32_t rate,uint32_t *missing) {
    const uint32_t denominator=655360u;
    if(!frames || frames>1024 || !rate || rate>denominator*11u/10u || pcm->priming ||
       !pcm->capacity)return false;
    uint32_t end=pcm->fraction+frames*rate,last=end-rate;
    uint32_t consumed=end/denominator,needed=last/denominator+1u;
    if(needed<consumed)needed=consumed;
    if(needed>PLAYBACK_RESAMPLE_WINDOW || (!missing && pcm->used<needed))return false;
    uint32_t available=pcm->used<needed?pcm->used:needed;
    if(missing)*missing=needed-available;
    work->frames=frames;work->rate=rate;work->fraction=pcm->fraction;
    memcpy(work->samples,pcm->history,sizeof(pcm->history));
    uint32_t first=pcm->capacity-pcm->read;
    if(first>available)first=available;
    memcpy(work->samples+PLAYBACK_FILTER_TAPS*2,pcm->samples+pcm->read*2,first*2*sizeof(float));
    if(available>first)memcpy(work->samples+(PLAYBACK_FILTER_TAPS+first)*2,pcm->samples,(available-first)*2*sizeof(float));
    if(needed>available)memset(work->samples+(PLAYBACK_FILTER_TAPS+available)*2,0,(needed-available)*2*sizeof(float));
    // Keep the same FIR delay and fractional phase even at an input shortage.
    // The copied window contains history followed by actual/zero-filled input.
    memcpy(pcm->history,work->samples+consumed*2,sizeof(pcm->history));
    uint32_t copied=consumed<pcm->used?consumed:pcm->used;
    pcm->read+=copied;
    if(pcm->read>=pcm->capacity)pcm->read-=pcm->capacity;
    pcm->used-=copied;pcm->fraction=end%denominator;
#if AIRPODS_PIXEL_PACKET_PACING
    pcm->usb_valid_past = needed == available ? pcm->usb_valid_past + copied : 0;
#endif
    return true;
}
static inline bool playback_pcm_prepare_resample(playback_pcm_t *pcm,playback_resample_t *work,
                                                 uint32_t frames,uint32_t rate) {
    return playback_pcm_prepare_resample_fill(pcm,work,frames,rate,NULL);
}
// These output positions have the same fractional source phase and FIR coefficients.
static inline void playback_pcm_render_phase(const playback_resample_t *work,void *dst,bool wide,
        unsigned frame,unsigned output_step,unsigned input_step,unsigned filter) {
    const uint32_t denominator=655360u;
    uint32_t position=work->fraction+frame*work->rate;
    unsigned center=PLAYBACK_FILTER_TAPS+position/denominator;
    uint32_t phase=(position%denominator)*PLAYBACK_FILTER_PHASES;
    if(!filter && !phase) {
        for(;frame<work->frames;frame+=output_step,center+=input_step) {
            unsigned index=2u*(center-PLAYBACK_FILTER_DELAY);
            playback_pcm_store(dst,2*frame,work->samples[index],wide);
            playback_pcm_store(dst,2*frame+1,work->samples[index+1],wide);
        }
        return;
    }
    unsigned bin=phase/denominator;
    float blend=(float)(phase%denominator)/(float)denominator;
    float coefficients[PLAYBACK_FILTER_TAPS];
    for(unsigned tap=0;tap<PLAYBACK_FILTER_TAPS;++tap)
        coefficients[tap]=playback_filter[filter][bin][tap]+blend*
            (playback_filter[filter][bin+1][tap]-playback_filter[filter][bin][tap]);
    if (input_step == 1 && output_step == 1) {
        for (; frame + 4 <= work->frames; frame += 4, center += 4) {
            float left[4] = {0}, right[4] = {0};
            for (unsigned tap = 0; tap < PLAYBACK_FILTER_TAPS; ++tap) {
                const float *samples = work->samples + 2u * (center - tap);
                for (unsigned i = 0; i < 4; ++i) {
                    left[i] += coefficients[tap] * samples[2u * i];
                    right[i] += coefficients[tap] * samples[2u * i + 1u];
                }
            }
            for (unsigned i = 0; i < 4; ++i) {
                playback_pcm_store(dst, 2u * (frame + i), left[i], wide);
                playback_pcm_store(dst, 2u * (frame + i) + 1u, right[i], wide);
            }
        }
    }
    for(;frame<work->frames;frame+=output_step,center+=input_step) {
        float left=0,right=0;
        for(unsigned tap=0;tap<PLAYBACK_FILTER_TAPS;++tap) {
            left+=coefficients[tap]*work->samples[2*(center-tap)];
            right+=coefficients[tap]*work->samples[2*(center-tap)+1];
        }
        playback_pcm_store(dst,2*frame,left,wide);
        playback_pcm_store(dst,2*frame+1,right,wide);
    }
}
// Groups of four let Cortex-M33 keep both channels' accumulators in registers.
_Static_assert(PLAYBACK_FILTER_PHASES==128u,"Eight drift phases per FIR row");
static inline void playback_pcm_render_drift_group(const float *input,const float (*rows)[PLAYBACK_FILTER_TAPS],
        unsigned phase,bool rising,unsigned count,void *dst,unsigned frame,bool wide) {
    float blend[4],left[4]={0},right[4]={0};
    for (unsigned i=0;i<count;++i) blend[i]=(float)(rising?phase+i:phase-i)*0.125f;
    for (unsigned tap=0;tap<PLAYBACK_FILTER_TAPS;++tap) {
        float base=rows[0][tap],delta=rows[1][tap]-base;
        const float *samples=input-2u*tap;
        for (unsigned i=0;i<count;++i) {
            float c=base+blend[i]*delta;
            left[i]+=c*samples[2u*i];
            right[i]+=c*samples[2u*i+1u];
        }
    }
    for (unsigned i=0;i<count;++i) {
        playback_pcm_store(dst,2u*(frame+i),left[i],wide);
        playback_pcm_store(dst,2u*(frame+i)+1u,right[i],wide);
    }
}
// The two steady USB corrections advance or retreat one of 1024 phases per
// frame. Up to eight consecutive output frames share the same two FIR rows.
static inline void playback_pcm_render_drift(const playback_resample_t *work,void *dst,bool wide) {
    const bool rising=work->rate>655360u;
    unsigned position=work->fraction/640u;
    for (unsigned frame=0;frame<work->frames;) {
        unsigned phase=position%1024u, center=PLAYBACK_FILTER_TAPS+position/1024u;
        if (!phase) {
            unsigned index=2u*(center-PLAYBACK_FILTER_DELAY);
            playback_pcm_store(dst,2u*frame,work->samples[index],wide);
            playback_pcm_store(dst,2u*frame+1u,work->samples[index+1u],wide);
            ++frame;
            position+=rising?1025u:1023u;
            continue;
        }
        unsigned bin=phase/8u, offset=phase%8u;
        unsigned count=rising?8u-offset:offset+1u;
        if (!rising && !bin) count=offset; // Phase zero uses the exact delayed sample.
        const float *input=work->samples+2u*center;
        const float (*rows)[PLAYBACK_FILTER_TAPS]=&playback_filter[0][bin];
        if (count>=4 && work->frames-frame>=4) {
            count=4;
            playback_pcm_render_drift_group(input,rows,offset,rising,4,dst,frame,wide);
        } else {
            count=1;
            playback_pcm_render_drift_group(input,rows,offset,rising,1,dst,frame,wide);
        }
        frame+=count;
        position+=count*(rising?1025u:1023u);
    }
}
static inline void playback_pcm_render_format(const playback_resample_t *work,void *dst,bool wide) {
    const uint32_t denominator=655360u;
    if(work->rate==denominator) {
        playback_pcm_render_phase(work,dst,wide,0,1,1,0);
        return;
    }
    if ((work->rate==denominator+640u || work->rate==denominator-640u) && !(work->fraction%640u)) {
        playback_pcm_render_drift(work,dst,wide);
        return;
    }
    unsigned filter=work->rate>denominator+denominator/20u?1:0;
    if(work->frames==480 && !(work->rate%4096u)) {
        // Game Mode consumes multiples of three source frames per 480 output frames.
        unsigned numerator=work->rate/4096u;
        unsigned divisor=160,remainder=numerator;
        while(remainder) {
            unsigned next=divisor%remainder;
            divisor=remainder;
            remainder=next;
        }
        unsigned period=160u/divisor;
        for(unsigned first=0;first<period;++first)
            playback_pcm_render_phase(work,dst,wide,first,period,numerator/divisor,filter);
        return;
    }
    for(uint32_t frame=0;frame<work->frames;++frame) {
        uint32_t position=work->fraction+frame*work->rate;
        uint32_t phase=(position%denominator)*PLAYBACK_FILTER_PHASES;
        unsigned bin=phase/denominator;
        float blend=(float)(phase%denominator)/(float)denominator;
        uint32_t center=PLAYBACK_FILTER_TAPS+position/denominator;
        float left=0,right=0;
        if(!filter && !phase) {
            left=work->samples[2*(center-PLAYBACK_FILTER_DELAY)];
            right=work->samples[2*(center-PLAYBACK_FILTER_DELAY)+1];
        } else for(unsigned tap=0;tap<PLAYBACK_FILTER_TAPS;++tap) {
            float c=playback_filter[filter][bin][tap]+blend*
                (playback_filter[filter][bin+1][tap]-playback_filter[filter][bin][tap]);
            left+=c*work->samples[2*(center-tap)];
            right+=c*work->samples[2*(center-tap)+1];
        }
        playback_pcm_store(dst,2*frame,left,wide);playback_pcm_store(dst,2*frame+1,right,wide);
    }
}
static inline void playback_pcm_render(const playback_resample_t *work,int16_t *dst) {
    playback_pcm_render_format(work,dst,false);
}
static inline void playback_pcm_render_q31(const playback_resample_t *work,playback_q31_t *dst) {
    playback_pcm_render_format(work,dst,true);
}
static inline bool playback_pcm_read_scaled(playback_pcm_t *pcm,int16_t *dst,
                                            uint32_t frames,uint32_t rate) {
    playback_resample_t work;
    if(!playback_pcm_prepare_resample(pcm,&work,frames,rate))return false;
    playback_pcm_render(&work,dst);return true;
}

static inline bool playback_pcm_read_adjusted(playback_pcm_t *pcm, int16_t *dst,
                                              uint32_t frames, uint8_t interval) {
    if(frames!=480 || (interval!=9 && interval!=11))return false;
    return playback_pcm_read_scaled(pcm,dst,frames,(uint32_t)interval*65536u);
}

// A USB generation change can defer a read under either pacing policy.
enum { REFILL_WAIT_USB = UINT16_MAX };
#if AIRPODS_PIXEL_PACKET_PACING
#include "playback_refill.h"
#endif
#endif
