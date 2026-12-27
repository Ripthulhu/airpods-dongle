// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_TRACE_H
#define AIRPODS_PLAYBACK_TRACE_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "../diagnostic_report.h"

// Count accepted AAC-ELD packets, not encoder jobs or attempts. Keep the two
// gaps around a single following a pair separate from radio loss estimates.
typedef struct {
    uint32_t singles, pairs, triples, refused, changes;
    uint32_t after_pair, after_pair_max_us;
    uint32_t pair_single, usb_pair_single, pair_single_rtp, pair_single_us, pair_single_max_us;
    uint32_t following, following_us, following_max_us;
    uint8_t previous;
    bool previous_usb, pending;
} playback_width_t;
_Static_assert(sizeof(playback_width_t) <= 64, "Bound packet width diagnostics");

static inline void playback_width_sent(playback_width_t *s, unsigned width, bool usb,
                                        bool continuous, uint32_t gap_us, uint32_t rtp) {
    unsigned prev = continuous ? s->previous : 0;
    if (width == 1) ++s->singles;
    else if (width == 2) ++s->pairs;
    else if (width == 3) ++s->triples;
    else prev = width = 0;
    if (prev && prev != width) ++s->changes;
    if (prev && s->pending) {
        ++s->following;
        s->following_us = gap_us;
        if (gap_us > s->following_max_us) s->following_max_us = gap_us;
    }
    s->pending = prev == 2 && width == 1;
    if (prev == 2) {
        ++s->after_pair;
        if (gap_us > s->after_pair_max_us) s->after_pair_max_us = gap_us;
        if (width == 1) {
            ++s->pair_single;
            if (usb && s->previous_usb) ++s->usb_pair_single;
            s->pair_single_rtp = rtp;
            s->pair_single_us = gap_us;
            s->following_us = 0; // Do not display a gap from an earlier transition.
            if (gap_us > s->pair_single_max_us) s->pair_single_max_us = gap_us;
        }
    }
    s->previous = (uint8_t)width;
    s->previous_usb = usb;
}

static inline void playback_width_report(const playback_width_t *s, diagnostic_write_t write, uint32_t ms) {
    write("[ELD_WIDTH] ms=%lu singles=%lu pairs=%lu triples=%lu refused=%lu changes=%lu "
          "after_pair=%lu after_pair_max_us=%lu pair_single=%lu usb_pair_single=%lu "
          "pair_single_rtp=%lu pair_single_us=%lu pair_single_max_us=%lu "
          "following=%lu following_us=%lu following_max_us=%lu pending=%u\n",
          (unsigned long)ms, (unsigned long)s->singles, (unsigned long)s->pairs, (unsigned long)s->triples,
          (unsigned long)s->refused, (unsigned long)s->changes, (unsigned long)s->after_pair,
          (unsigned long)s->after_pair_max_us, (unsigned long)s->pair_single, (unsigned long)s->usb_pair_single,
          (unsigned long)s->pair_single_rtp, (unsigned long)s->pair_single_us, (unsigned long)s->pair_single_max_us,
          (unsigned long)s->following, (unsigned long)s->following_us, (unsigned long)s->following_max_us,
          (unsigned)s->pending);
}

enum {
    TRACE_USB_PACKETS, TRACE_USB_FRAMES, TRACE_USB_GAP_US, TRACE_USB_BAD,
    TRACE_USB_SHORT, TRACE_STARTUP_DROP, TRACE_ACTIVE_DROP, TRACE_STARTUP_ZERO,
    TRACE_ACTIVE_ZERO, TRACE_TIMER_LATE_US, TRACE_ENCODER_US, TRACE_SEND_WAIT_US,
    TRACE_SEND_GAP_US, TRACE_PACKET_AGE_US, TRACE_FLUSHES, TRACE_COMPLETED,
    TRACE_DEBT_DROP, TRACE_RECOVERIES, TRACE_PCM_MIN, TRACE_PCM_MAX,
    TRACE_CLOCK_Q16, TRACE_BLE_SCANNING, TRACE_USB_FORMAT, TRACE_UNIT_US,
    TRACE_STAT_COUNT
};
enum { TRACE_DROP=1, TRACE_ZERO, TRACE_LATE, TRACE_SEND_WAIT, TRACE_RECOVERY,
       TRACE_FLUSH, TRACE_USB_ERROR, TRACE_FORMAT, TRACE_GAME, TRACE_CREDIT_GAP,
       TRACE_USB_ELD_GAP, TRACE_USB_RTP_SKIP, TRACE_USB_DUPLEX_CATCHUP,
       TRACE_USB_PHASE_DEFICIT, TRACE_USB_EMPTY_RESTORE, TRACE_USB_REFILL, TRACE_USB_RESTART,
       TRACE_BUFFER_WRITE, TRACE_BUFFER_REPORT, TRACE_USB_CANCELLED_GRANT,
       TRACE_USB_GRANT_POLL, TRACE_USB_DRAIN_FINISH, TRACE_USB_DRAIN_STOP, TRACE_USB_RECOVERY_STAGE,
       TRACE_USB_RADIO_QUEUE, TRACE_USB_STREAM_REPAIR, TRACE_ENCODER_DISCARD, TRACE_USB_RADIO_BUS };
enum { USB_RECOVERY_BEGIN, USB_RECOVERY_SUSPENDED, USB_RECOVERY_RESET, USB_RECOVERY_START_REQUEST,
       USB_RECOVERY_STARTED, USB_RECOVERY_PROGRAM, USB_RECOVERY_START_DISPATCH, USB_RECOVERY_BUFFER_FREE,
       USB_RECOVERY_STAGES=USB_RECOVERY_BUFFER_FREE };
_Static_assert(4+4*USB_RECOVERY_STAGES==32, "Automatic restart history occupies two trace slots");
#define PLAYBACK_LATE_PACKET_US 29000u
#define PLAYBACK_LATE_PACKET_SIZE 76u
enum { LATE_PACKET_IDLE, LATE_PACKET_ARMED, LATE_PACKET_CAPTURED };
typedef struct {
    uint32_t previous_us, previous_epoch, previous_usb_revision, previous_session, previous_rtp;
    uint32_t prepare_us, encode_start_us, encode_end_us, request_us, callback_us, submitted_us;
    uint32_t usb_frames, debt_frames, rtp;
    uint32_t phase_start_us, longest_start_us, longest_us;
    uint16_t pcm_used, avdtp_cid;
    uint8_t state, seid, game_phase, adjusting;
    uint8_t phase, longest_phase;
    bool previous_valid, bus_watched;
} playback_late_packet_t;

static inline void playback_late_work_until(playback_late_packet_t *p, uint32_t now) {
    if (!p->phase || !p->previous_valid) return;
    uint32_t duration=now-p->phase_start_us, interval=now-p->previous_us;
    if (duration>interval) duration=interval;
    if (duration>p->longest_us) {
        p->longest_us=duration;
        p->longest_start_us=now-duration;
        p->longest_phase=p->phase;
    }
}
#define PLAYBACK_TRACE_EVENTS 23u
#define PLAYBACK_TRACE_SIZE 512u
// Three radio samples (queue + bus), trim, remeasure, outcome, and a
// possible restart. Ordinary events and Suspend/Start noise can't evict them.
#define PLAYBACK_INCIDENT_EVENTS 10u
typedef struct {
    uint32_t serial;
    struct { uint32_t us, a, b; } events[PLAYBACK_INCIDENT_EVENTS];
    uint8_t kind[PLAYBACK_INCIDENT_EVENTS], head, count;
} playback_incident_t;
_Static_assert(sizeof(playback_incident_t)<=136, "Bound the additional SRAM used for radio history");
typedef struct { uint32_t us, kind, a, b; } playback_trace_event_t;
typedef struct {
    uint32_t us;
    uint16_t pcm, debt, lost, credit;
    uint8_t submit_age_ms, packet_age_ms, packet_state, game;
} playback_usb_decision_t;
_Static_assert(sizeof(playback_usb_decision_t)==sizeof(playback_trace_event_t),
               "The last USB restart occupies one existing trace slot");
typedef struct {
    uint32_t stats[TRACE_STAT_COUNT], serial;
    uint8_t head,count;
    uint8_t last_usb_recovery, usb_drop_recoveries, usb_debt_recoveries, usb_stale_recoveries;
    playback_trace_event_t events[PLAYBACK_TRACE_EVENTS];
    playback_usb_decision_t usb_decision;
    // Independent of the decision above. A USB restart can also originate
    // outside the timeline guard. Each stage retains time and flush delta.
    bool restart_seen;
    uint32_t restart_us, restart_flush_base;
    uint16_t restart_ms[USB_RECOVERY_STAGES], restart_flushes[USB_RECOVERY_STAGES];
    playback_incident_t incident;
} playback_trace_t;

static inline uint8_t playback_trace_age_ms(uint32_t now, uint32_t since) {
    uint32_t elapsed=(now-since)/1000u;
    return elapsed<254u ? (uint8_t)elapsed : 254u; // 255 means no timestamp.
}
static inline uint16_t playback_trace_frames(uint32_t frames) {
    return frames<UINT16_MAX ? (uint16_t)frames : UINT16_MAX;
}
static inline void playback_trace_usb_recovery(playback_trace_t *s, playback_usb_decision_t decision,
                                              bool deadline_debt, bool stale_send) {
    s->usb_decision=decision;
    bool pcm_dropped=decision.lost!=0;
    s->last_usb_recovery=(pcm_dropped ? 1u : 0u) | (deadline_debt ? 2u : 0u) | (stale_send ? 4u : 0u);
    s->usb_drop_recoveries+=pcm_dropped;
    s->usb_debt_recoveries+=deadline_debt;
    s->usb_stale_recoveries+=stale_send;
}

// Core 0 and its USB IRQ serialize access; callers exclude the IRQ briefly.
static inline void playback_trace_record(playback_trace_t *s, uint32_t us,
                                          uint32_t kind, uint32_t a, uint32_t b) {
    if (kind==TRACE_USB_RADIO_QUEUE || kind==TRACE_USB_RADIO_BUS || kind==TRACE_USB_STREAM_REPAIR ||
        (kind==TRACE_USB_RECOVERY_STAGE && a==USB_RECOVERY_BEGIN)) {
        playback_incident_t *i=&s->incident;
        i->kind[i->head]=(uint8_t)kind;
        i->events[i->head].us=us;
        i->events[i->head].a=a;
        i->events[i->head].b=b;
        if (++i->head==PLAYBACK_INCIDENT_EVENTS) i->head=0;
        if (i->count<PLAYBACK_INCIDENT_EVENTS) ++i->count;
        ++i->serial;
    }
    if (kind==TRACE_USB_RECOVERY_STAGE) {
        if (a==USB_RECOVERY_BEGIN) {
            s->restart_seen=true;
            s->restart_us=us;
            s->restart_flush_base=s->stats[TRACE_FLUSHES];
            memset(s->restart_ms,0xff,sizeof(s->restart_ms));
            memset(s->restart_flushes,0,sizeof(s->restart_flushes));
        } else if (s->restart_seen && a<=USB_RECOVERY_STAGES && s->restart_ms[a-1]==UINT16_MAX) {
            s->restart_ms[a-1]=b<UINT16_MAX ? (uint16_t)b : UINT16_MAX-1u;
            s->restart_flushes[a-1]=playback_trace_frames(s->stats[TRACE_FLUSHES]-s->restart_flush_base);
        }
    }
    s->events[s->head] = (playback_trace_event_t){us,kind,a,b};
    s->head=(uint8_t)((s->head+1)%PLAYBACK_TRACE_EVENTS);
    if(s->count<PLAYBACK_TRACE_EVENTS)++s->count;
    ++s->serial;
}
static inline void playback_trace_put32(uint8_t *p, uint32_t v) {
    for (unsigned i=0;i<4;++i) p[i]=(uint8_t)(v>>(8*i));
}
// USB selector 4. Only the Bluetooth worker records these kinds, so it
// can serialize the ring directly without excluding the USB interrupt.
static inline uint16_t playback_trace_pack_incident(const playback_trace_t *s, uint8_t *out, uint16_t capacity) {
    const playback_incident_t *i=&s->incident;
    uint16_t length=8u+16u*i->count;
    if (!out || capacity<length) return 0;
    out[0]=1; out[1]=16; out[2]=i->count; out[3]=0;
    playback_trace_put32(out+4,i->serial);
    for (unsigned n=0;n<i->count;++n) {
        unsigned index=(i->head+PLAYBACK_INCIDENT_EVENTS-i->count+n)%PLAYBACK_INCIDENT_EVENTS;
        uint8_t *event=out+8+16*n;
        playback_trace_put32(event,i->events[index].us);
        playback_trace_put32(event+4,i->kind[index]);
        playback_trace_put32(event+8,i->events[index].a);
        playback_trace_put32(event+12,i->events[index].b);
    }
    return length;
}
static inline uint16_t playback_trace_pack(const playback_trace_t *s, uint8_t *out,
    uint16_t capacity, uint32_t us, uint32_t used, uint32_t debt, uint32_t game, uint32_t rtp) {
    if (!out || capacity<PLAYBACK_TRACE_SIZE) return 0;
    memset(out,0,PLAYBACK_TRACE_SIZE);
    out[0]=1; out[1]=16;
    unsigned count=s->count;
    out[3]=1; // The final slot retains the decision even when the ordinary ring wraps.
    if (s->restart_seen) {
        // Reserve two slots only once an automatic USB restart has begun.
        out[3]|=2u;
        if (count>PLAYBACK_TRACE_EVENTS-2) count=PLAYBACK_TRACE_EVENTS-2;
        playback_trace_put32(out+464,s->restart_us);
        for(unsigned i=0;i<USB_RECOVERY_STAGES;++i)
            playback_trace_put32(out+468+4*i,s->restart_ms[i] | ((uint32_t)s->restart_flushes[i]<<16));
    }
    out[2]=(uint8_t)count;
    const uint32_t header[]={us,s->serial,used,debt,game,rtp};
    for(unsigned i=0;i<6;++i)playback_trace_put32(out+4+4*i,header[i]);
    out[28]=0x80u | s->last_usb_recovery; // Older firmware leaves this word zero.
    out[29]=s->usb_drop_recoveries;
    out[30]=s->usb_debt_recoveries;
    out[31]=s->usb_stale_recoveries;
    for(unsigned i=0;i<TRACE_STAT_COUNT;++i)playback_trace_put32(out+32+4*i,s->stats[i]);
    for(unsigned i=0;i<count;++i) {
        const playback_trace_event_t *e=&s->events[(s->head+PLAYBACK_TRACE_EVENTS-count+i)%PLAYBACK_TRACE_EVENTS];
        const uint32_t values[]={e->us,e->kind,e->a,e->b};
        for(unsigned j=0;j<4;++j)playback_trace_put32(out+128+16*i+4*j,values[j]);
    }
    const playback_usb_decision_t *d=&s->usb_decision;
    playback_trace_put32(out+496,d->us);
    playback_trace_put32(out+500,d->pcm | ((uint32_t)d->debt<<16));
    playback_trace_put32(out+504,d->lost | ((uint32_t)d->credit<<16));
    out[508]=d->submit_age_ms;
    out[509]=d->packet_age_ms;
    out[510]=d->packet_state;
    out[511]=d->game;
    return PLAYBACK_TRACE_SIZE;
}
#endif
