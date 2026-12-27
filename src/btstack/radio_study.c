// SPDX-License-Identifier: GPL-3.0-only
// Passive shared-memory and HCI observations. An explicit USB probe request
// is serviced by the foreground loop, never inside a transport wrapper.
#include "radio_study.h"
#include "btstack.h"
#include <stddef.h>
#include <string.h>
#include "pico/time.h"
#include "cybt_shared_bus_driver.h"
#include "cyw43.h"
#include "cyw43_ll.h"

#define HISTORY 7u
#define RING_MASK (BTSDIO_FWBUF_SIZE - 1u)
_Static_assert(BTSDIO_FWBUF_SIZE == 4096u, "Revisit ring math on a transport change");

enum { BASELINE=1, RETURNED=2, CLOSED=4, MIC=8, GAME=16, RESERVED=32, BAD_INDEX=64 };
// USB audio trace selector 5. Both RP2350 and the host fixture are little-endian.
typedef struct {
    uint32_t trigger, epoch, previous, returned, max_poll_gap, poll_age;
    uint16_t wait, tx, rx, peak_tx, peak_rx, consumed, polls, empty, acl_rx, other_rx;
    uint16_t acl_tx, credits, flushes, interval, end_tx, errors;
    uint8_t flags, free_slots, limit, outstanding, scan, priority, mode, role;
} record_t;
_Static_assert(sizeof(record_t)==64 && offsetof(record_t,flags)==56, "USB study record");

static record_t history[HISTORY], pending;
static record_t *window = &pending;
static uint32_t serial, epoch, last_poll;
static uint16_t selected=UINT16_MAX, tx=UINT16_MAX, rx=UINT16_MAX, last_out=UINT16_MAX;
static uint16_t mode_interval, scan_command;
static uint8_t count, next, scan=UINT8_MAX, requested_scan;
static bool polled;

static uint16_t read16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1]<<8);
}
static uint16_t bounded(uint32_t n) { return n<UINT16_MAX ? (uint16_t)n : UINT16_MAX; }
static void increment(uint16_t *value) { if (*value<UINT16_MAX) ++*value; }

// HCI Read Clock (native) and Read Clock Offset (the peripheral minus
// the central, in 1.25 ms units). Only the latter exchanges LMP messages.
// Take timestamps before sending and on receipt, never assume zero latency.
static const hci_cmd_t native_clock={0x1407,"H1"}, peer_offset={0x041f,"H"};
enum { INACTIVE, WANT_NATIVE, WAIT_NATIVE, WANT_OFFSET, WAIT_STATUS, WAIT_OFFSET, VALID, FAILED };
static struct {
    uint32_t start, native_at, request, reply, ticks;
    uint16_t offset;
    uint8_t state, error;
} clocks;
// USB captures may be separated by more than a full 32-bit timer period.
static uint64_t last_attempt;
static bool cooldown;

// CYW43 .0076. Both reads use mode 1 only. One link's cumulative retry
// total and RX filter are distinct from the controller-wide packet bins.
static const hci_cmd_t retry_detail={0xfced,"H1"};
static const hci_cmd_t packet_detail={0xfdce,"H1"};
enum { RETRY_IDLE, RETRY_QUEUED, RETRY_SENT, RETRY_VALID, RETRY_FAILED };
typedef struct {
    uint8_t version, state, error, accepted;
    uint32_t sequence, sent_at, reply_at, total, start_serial, end_serial;
} retry_sample_t;
_Static_assert(sizeof(retry_sample_t)==28, "USB retry sample");
static retry_sample_t retry={.version=1};
static uint64_t retry_attempt;
// This command has no transaction ID. Drain a late reply even across a
// reconnect before allowing another request with a possibly reused handle.
static uint16_t retry_outstanding; // opcode, retained across a link change
static bool retry_cooldown;
// Selector 11/12 appends this to the existing service report. The two
// commands share one sequence and deadline but have independent timestamps.
typedef struct {
    uint8_t version, state, error, paired;
    uint32_t requested, sent_at, reply_at, start_serial, end_serial;
    uint16_t ratio, rx_score;
    uint8_t histogram[64];
    uint32_t map_age_ms;
    uint8_t mode, map_valid, map[10];
    uint32_t wait_serial;
} detail_sample_t;
_Static_assert(sizeof(detail_sample_t)==112 && offsetof(detail_sample_t,histogram)==28 &&
               offsetof(detail_sample_t,wait_serial)==108, "USB controller detail");
static detail_sample_t detail={.version=1};

// Store all >=40 ms intervals on the selected link, including ones masked
// by recovery or the regular playback trace. Do not copy ACL payloads.
typedef struct {
    uint32_t end, duration, max_poll_gap, last_peer_age;
    uint16_t consumed, tx;
    uint8_t acl_tx, acl_rx, other_rx, credits, scan, flags, flushes, errors;
} interval_t;
_Static_assert(sizeof(interval_t)==28, "USB radio timing interval");
#define INTERVALS 14u
static interval_t gaps[INTERVALS];
// Selectors 9/10 include the latest nine gaps and their service markers in
// one USB response (472 bytes). Do not retain any BLE addresses or data.
#define SERVICE_INTERVALS 9u
#define DETAIL_INTERVALS 7u
typedef struct {
    uint32_t stop_at, reply_at, last_advertising;
    uint8_t commands, advertising, status, flags;
} service_t;
_Static_assert(sizeof(service_t)==16, "USB radio service markers");
enum { STOP_SCAN=1, START_SCAN=2, READ_RSSI=4, READ_AFH=8, READ_QUALITY=16,
       READ_POWER=32, OTHER_COMMAND=64 };
enum { STOP_REPLY=1, MULTIPLE_STOPS=2, MULTIPLE_REPLIES=4 };
static service_t service, services[INTERVALS];
static uint8_t gap_count, gap_next;
static uint32_t gap_serial, peer_at;
static uint64_t previous_credit, wait_trigger;
// Clock fitting spans multiple intervals. A return window only spans
// consecutive positive credits, including intervals below 40 ms.
static bool probe_overlap, interrupted, credit_interrupted;
static uint8_t scan_before;

// Selector 8. Keep the last uninterrupted >=90 ms gap separately from three other
// ones. Four reports cover a full eight-credit backlog at two per event.
// The gap serial joins these samples to selectors 6 and 7 even after wrap.
typedef struct {
    uint32_t first_tx, last_tx;
    uint16_t delta, reader, writer;
    uint8_t credits, outstanding, sent, flags, flushes, boundary_mask;
} completion_t;
typedef struct {
    uint32_t serial, end, duration;
    uint16_t map_age_ms;
    uint8_t count, channels, scan, priority, role, closed;
    uint8_t handles[4];
    completion_t reports[4];
} burst_t;
typedef struct {
    uint32_t at, rate, bucket, latency, host_at, priority_at;
    uint8_t event, status, role, service, direction, seen, pending, flags;
} negotiation_t;
enum { COMPLETE=1, NEXT_GAP=2, INTERRUPTED=3 };
enum { QOS=1, FLOW=2, PRIORITY=4 };
enum { TAINTED=1, PROBE=2, NO_INDEX=4, UNKNOWN_LINK=8, ACL_RX=16, OTHER_RX=32 };
_Static_assert(sizeof(completion_t)==20 && sizeof(burst_t)==104 &&
               sizeof(negotiation_t)==32, "USB return history");
static burst_t bursts[4];
static burst_t *collecting;
static negotiation_t negotiations[2];
static uint32_t first_tx, last_tx, host_at[2], priority_at, negotiation_serial;
static uint16_t reader, writer;
static uint8_t boundary_mask;
static bool first_index;
static uint8_t short_next, negotiation_count, host_seen, host_pending;

static void close_burst(uint8_t reason) {
    if (collecting) collecting->closed=reason;
    collecting=NULL;
}

uint16_t radio_returns_pack(uint8_t *out, uint16_t capacity) {
    unsigned n=0;
    for (unsigned i=0;i<4;i++) n+=bursts[i].count!=0;
    uint16_t length=20u+n*sizeof(burst_t)+negotiation_count*sizeof(negotiation_t);
    if (!out || capacity<length) return 0;
    uint32_t now=time_us_32();
    out[0]=1; out[1]=sizeof(burst_t); out[2]=n; out[3]=negotiation_count;
    memcpy(out+4,&epoch,4);
    memcpy(out+8,&now,4);
    memcpy(out+12,&gap_serial,4);
    memcpy(out+16,&negotiation_serial,4);
    out+=20;
    for (unsigned i=0;i<4;i++) {
        if (!bursts[i].count) continue;
        memcpy(out,&bursts[i],sizeof(burst_t));
        out+=sizeof(burst_t);
    }
    memcpy(out,negotiations,negotiation_count*sizeof(negotiation_t));
    return length;
}

static bool retry_pending(void) {
    return retry.state==RETRY_QUEUED || retry.state==RETRY_SENT ||
           detail.state==RETRY_QUEUED || detail.state==RETRY_SENT;
}

bool radio_probe_pending(void) {
    return retry_pending() || (clocks.state>=WANT_NATIVE && clocks.state<=WAIT_OFFSET);
}

static void probe_failed(uint8_t status) {
    if (detail.state==RETRY_QUEUED || detail.state==RETRY_SENT) {
        detail.state=RETRY_FAILED;
        detail.error=status;
        return;
    }
    if (retry_pending()) {
        retry.state=RETRY_FAILED;
        retry.error=status;
        return;
    }
    clocks.state=FAILED;
    clocks.error=status;
}

void radio_study_interrupted(void) {
    close_burst(INTERRUPTED);
    interrupted=true;
    credit_interrupted=true;
    if (radio_probe_pending()) probe_failed(0xfe);
}

void radio_probe_poll(bool eligible, bool game) {
    if (!radio_probe_pending()) return;
    if (!eligible || selected==UINT16_MAX || (game && retry_pending())) { probe_failed(0xfe); return; }
    uint64_t uptime=time_us_64();
    if (uptime-(retry_pending() ? retry_attempt : last_attempt)>1000000u) { probe_failed(0xfd); return; }
    // A grant wait is already in progress. Don't add a command to it.
    // Keep the original deadline, even when the wait starts between commands.
    if (window!=&pending) return;
    // The prepared-send wait recorder only arms at 20 ms. Give music the
    // command buffer even before that threshold if all ACL slots are taken.
    bool queued=retry.state==RETRY_QUEUED || detail.state==RETRY_QUEUED;
    if (queued && !hci_number_free_acl_slots_for_connection_type(BD_ADDR_TYPE_ACL))
        return;
    if ((clocks.state!=WANT_NATIVE && clocks.state!=WANT_OFFSET && !queued) ||
        !hci_can_send_command_packet_now()) return;
    uint32_t now=(uint32_t)uptime;
    probe_overlap=true;
    uint8_t error;
    if (queued) {
        const hci_cmd_t *command;
        if (detail.state==RETRY_QUEUED) {
            detail.state=RETRY_SENT;
            detail.sent_at=now;
            detail.start_serial=gap_serial;
            command=&packet_detail;
        } else {
            retry.state=RETRY_SENT;
            retry.sent_at=now;
            retry.start_serial=gap_serial;
            command=&retry_detail;
        }
        retry_outstanding=command->opcode;
        error=hci_send_cmd(command,selected,1);
        if (error) retry_outstanding=0;
    } else if (clocks.state==WANT_NATIVE) {
        clocks.start=now;
        clocks.state=WAIT_NATIVE;
        error=hci_send_cmd(&native_clock,selected,0);
    } else {
        clocks.request=now;
        clocks.state=WAIT_STATUS;
        error=hci_send_cmd(&peer_offset,selected);
    }
    if (error) probe_failed(error);
}

static void probe_event(const uint8_t *p, uint32_t len, uint64_t uptime) {
    if (retry_outstanding && len==6 && p[0]==0x0f && p[2] && read16(p+4)==retry_outstanding) {
        retry_outstanding=0;
        probe_overlap=true;
        if (retry.state==RETRY_SENT || detail.state==RETRY_SENT) probe_failed(p[2]);
        return;
    }
    if (retry_outstanding && len>=5 && p[0]==0x0e && read16(p+3)==retry_outstanding) {
        bool bins=retry_outstanding==packet_detail.opcode;
        retry_outstanding=0;
        probe_overlap=true;
        if ((bins ? detail.state : retry.state)!=RETRY_SENT) return;
        if (uptime-retry_attempt>1000000u) { probe_failed(0xfd); return; }
        if (len>=6 && p[5]) { probe_failed(p[5]); return; }
        if (len!=(bins ? 73u : 18u) || read16(p+6)!=selected || p[8]!=1 || (!bins && p[9]!=1)) {
            probe_failed(0xfc);
            return;
        }
        if (bins) {
            detail.reply_at=(uint32_t)uptime;
            detail.end_serial=gap_serial;
            memcpy(detail.histogram,p+9,sizeof(detail.histogram));
            detail.state=RETRY_VALID;
            return;
        }
        retry.reply_at=(uint32_t)uptime;
        retry.end_serial=gap_serial;
        memcpy(&retry.total,p+10,4);
        detail.ratio=read16(p+14);
        detail.rx_score=read16(p+16);
        retry.state=RETRY_VALID;
        if (detail.paired) detail.state=RETRY_QUEUED;
        return;
    }
    if (retry_pending() || !radio_probe_pending()) return;
    if (uptime-last_attempt>1000000u) { probe_failed(0xfd); return; }
    uint32_t now=(uint32_t)uptime;
    if (clocks.state==WAIT_NATIVE && p[0]==0x0e && len>=6 && read16(p+3)==native_clock.opcode) {
        if (p[5]) { probe_failed(p[5]); return; }
        if (len!=14 || p[11]&0xf0) { probe_failed(0xfc); return; }
        clocks.ticks=read16(p+8) | ((uint32_t)read16(p+10)<<16);
        clocks.native_at=now;
        clocks.state=WANT_OFFSET;
    } else if (clocks.state==WAIT_STATUS && p[0]==0x0f && len==6 && read16(p+4)==peer_offset.opcode) {
        if (p[2]) probe_failed(p[2]);
        else clocks.state=WAIT_OFFSET;
    } else if (clocks.state==WAIT_OFFSET && p[0]==0x1c && len==7 && read16(p+3)==selected) {
        if (p[2]) { probe_failed(p[2]); return; }
        if (p[6]&0x80) { probe_failed(0xfc); return; }
        clocks.reply=now;
        clocks.offset=read16(p+5);
        clocks.state=VALID;
    }
}

static uint8_t scan_state(void) { return scan_command ? UINT8_MAX : scan; }
static uint8_t small(uint16_t n) { return n<UINT8_MAX ? (uint8_t)n : UINT8_MAX; }

// A duration of a full timer period or more cannot fit in either USB history.
// Drop the stale baseline and mark the next representable gap as interrupted.
static void check_baseline(uint64_t uptime) {
    if ((window->flags&BASELINE) && uptime-previous_credit>UINT32_MAX) {
        close_burst(INTERRUPTED);
        window->flags &= ~BASELINE;
        interrupted=true;
    }
}

static void record_return(uint32_t now, uint32_t elapsed, uint16_t credits, uint8_t handles, bool anchor) {
    if (!anchor && !collecting) return;
    const hci_connection_t *link=hci_connection_for_handle(selected);
    if (anchor) {
        close_burst(NEXT_GAP);
        unsigned slot=0;
        if (elapsed<90000u || credit_interrupted) {
            slot=1+short_next;
            if (++short_next==3) short_next=0;
        }
        collecting=&bursts[slot];
        *collecting=(burst_t){.serial=gap_serial, .end=now, .duration=elapsed,
            .role=link ? link->role : UINT8_MAX, .scan=gaps[gap_next].scan};
        uint32_t age;
        bt_hci_radio_context(&collecting->priority,&collecting->channels,&age);
        collecting->map_age_ms=bounded(age);
    }
    collecting->handles[collecting->count]=handles;
    completion_t *r=&collecting->reports[collecting->count++];
    *r=(completion_t){.delta=anchor ? 0 : bounded(elapsed),
        .reader=reader, .writer=writer, .credits=small(credits),
        .outstanding=link ? small(link->num_packets_sent) : UINT8_MAX,
        .sent=small(window->acl_tx), .flushes=small(window->flushes),
        .flags=((credit_interrupted || window->errors || (window->flags&BAD_INDEX)) ? TAINTED : 0) |
               (probe_overlap ? PROBE : 0) | (reader==UINT16_MAX ? NO_INDEX : 0) |
               (!link ? UNKNOWN_LINK : 0) | (window->acl_rx ? ACL_RX : 0) |
               (window->other_rx ? OTHER_RX : 0)};
    if (window->acl_tx) {
        r->first_tx=first_tx;
        r->last_tx=last_tx;
        r->boundary_mask=boundary_mask;
    }
    if (collecting->count==4) close_burst(COMPLETE);
}

static void record_interval(uint64_t uptime,uint16_t credits,uint8_t handles) {
    check_baseline(uptime);
    previous_credit=uptime;
    uint32_t now=(uint32_t)uptime;
    uint32_t elapsed=now-window->previous;
    if ((window->flags&BASELINE) && elapsed>=40000u) {
        uint8_t current=scan_state();
        gaps[gap_next]=(interval_t){now,elapsed,window->max_poll_gap,
            window->acl_rx ? now-peer_at : UINT32_MAX,window->consumed,tx,
            small(window->acl_tx),small(window->acl_rx),small(window->other_rx),small(credits),
            scan_before==current ? current : UINT8_MAX,
            (uint8_t)(probe_overlap |
                ((window->flags&BAD_INDEX) ? 2 : 0) | (interrupted ? 4 : 0)),
            small(window->flushes),small(window->errors)};
        ++gap_serial;
        services[gap_next]=service;
        record_return(now,elapsed,credits,handles,true);
        if (++gap_next==INTERVALS) gap_next=0;
        if (gap_count<INTERVALS) ++gap_count;
        // Only a long interval can report this to legacy selectors 6/7.
        interrupted=false;
    } else if (window->flags&BASELINE) {
        record_return(now,elapsed,credits,handles,false);
    }
    service=(service_t){0};
    credit_interrupted=false;
    scan_before=scan_state();
    // The send path marks the interval containing the command. Carry that
    // mark across credit returns only while a reply is outstanding.
    probe_overlap=retry_outstanding || clocks.state==WAIT_NATIVE || clocks.state==WAIT_STATUS ||
                  clocks.state==WAIT_OFFSET;
}

// Selectors 13–15. Only the diagnostic .0076 build links this file. Fixed Classic
// classifier inputs, never a caller-provided address, packet or trace FIFO.
// The USB foreground holds the same async lock as the HCI driver. Do not wake
// the radio, spin on a peripheral, or read anything from the packet callbacks.
enum { CHANNEL_HEADER=36, CHANNEL_COUNT=79, CHANNEL_REPORT=CHANNEL_HEADER+6*CHANNEL_COUNT,
       CHANNEL_SPLIT_REPORT=CHANNEL_HEADER+3*CHANNEL_COUNT };
enum { CHANNEL_OK, CHANNEL_IDLE, CHANNEL_BUSY, CHANNEL_COOLDOWN, CHANNEL_ASLEEP,
       CHANNEL_IO, CHANNEL_SLOW, CHANNEL_CHANGED, CHANNEL_INVALID };
static uint64_t channel_attempt;
static bool channel_cooldown;

static uint8_t read_channels(uint8_t *out, uint32_t started, uint8_t selector) {
    // G, B, mark and hold are adjacent, so five 64-byte reads cover all four.
    // M and raw are isolated. Preserve the USB order G, B, M, raw, mark, hold.
    enum { STRIDE=CHANNEL_COUNT+1, G=0x19204e90, M=0x19205024, RAW=0x19204de0, MARK=0x19204f30 };
    typedef struct { uint32_t base; uint16_t size; uint8_t column[4]; } span_t;
    static const span_t full[]={
        {G,4*STRIDE,{0,1,4,5}}, {M,STRIDE,{2}}, {RAW,STRIDE,{3}}
    };
    // Each split request independently brackets five data reads with two pass reads.
    static const span_t rx[]={{G,2*STRIDE,{0,1}}, {M,STRIDE,{2}}};
    static const span_t survey[]={{MARK,2*STRIDE,{1,2}}, {RAW,STRIDE,{0}}};
    const span_t *spans=selector==TIMING_CHANNEL_RX ? rx :
                        selector==TIMING_CHANNEL_SURVEY ? survey : full;
    unsigned count=selector==TIMING_CHANNELS ? 3 : 2;
    _Static_assert(CYW43_BUS_MAX_BLOCK_SIZE>=64, "Backplane read size");
    uint8_t block[64] __attribute__((aligned(4)));
    if (!cybt_awake()) return CHANNEL_ASLEEP;
    cyw43_ll_t *ll=&cyw43_state.cyw43_ll;
    if (cyw43_ll_read_backplane_mem(ll,0x192050a0,4,block)) return CHANNEL_IO;
    uint16_t pass=read16(block+2);
    for (unsigned i=0;i<count;++i) {
        for (unsigned offset=0;offset<spans[i].size;offset+=sizeof(block)) {
            unsigned len=spans[i].size-offset;
            if (len>sizeof(block)) len=sizeof(block);
            if (time_us_32()-started>=500u) return CHANNEL_SLOW;
            if (cyw43_ll_read_backplane_mem(ll,spans[i].base+offset,len,block))
                return CHANNEL_IO;
            // A block can cross one bank boundary. Skip its padding byte.
            const uint8_t *column=spans[i].column;
            unsigned bank=offset/STRIDE;
            unsigned pos=offset%STRIDE, left=CHANNEL_COUNT-pos;
            memcpy(out+CHANNEL_HEADER+column[bank]*CHANNEL_COUNT+pos,block,len<left ? len : left);
            if (len>left+1)
                memcpy(out+CHANNEL_HEADER+column[bank+1]*CHANNEL_COUNT,block+left+1,len-left-1);
        }
    }
    if (time_us_32()-started>=500u) return CHANNEL_SLOW;
    if (cyw43_ll_read_backplane_mem(ll,0x192050a0,4,block)) return CHANNEL_IO;
    if (read16(block+2)!=pass) return CHANNEL_CHANGED;
    // The classification pass check cannot exclude changes between reads.
    // G never reaches 254. B and M saturate at 254. These bounds only apply to RX.
    if (selector!=TIMING_CHANNEL_SURVEY) {
        for (unsigned i=0;i<CHANNEL_COUNT;++i) {
            if (out[CHANNEL_HEADER+i]>=254 || out[CHANNEL_HEADER+CHANNEL_COUNT+i]==255 ||
                out[CHANNEL_HEADER+2*CHANNEL_COUNT+i]==255) return CHANNEL_INVALID;
        }
    }
    memcpy(out+24,&pass,2);
    return CHANNEL_OK;
}

static uint16_t channel_pack(uint8_t *out,uint16_t capacity,uint8_t selector,bool playing) {
    bool split=selector!=TIMING_CHANNELS;
    uint16_t length=split ? CHANNEL_SPLIT_REPORT : CHANNEL_REPORT;
    if (!out || capacity<length) return 0;
    uint64_t uptime=time_us_64();
    uint32_t now=(uint32_t)uptime, age=UINT32_MAX;
    memset(out,0,CHANNEL_HEADER);
    out[0]=split ? 2 : 1;
    out[2]=scan_state();
    out[3]=UINT8_MAX;
    memcpy(out+4,&epoch,4);
    memcpy(out+8,&now,4);
    memcpy(out+16,&gap_serial,4);
    if (playing && selected!=UINT16_MAX) bt_hci_radio_map(out+3,out+26,&age);
    memcpy(out+20,&age,4);
    if (!playing || selected==UINT16_MAX) out[1]=CHANNEL_IDLE;
    else if (channel_cooldown && uptime-channel_attempt<3000000u) out[1]=CHANNEL_COOLDOWN;
    else if (radio_probe_pending() || retry_outstanding || probe_overlap || collecting ||
             window!=&pending || window->flags!=BASELINE || credit_interrupted ||
             uptime-previous_credit>5000u ||
             hci_number_free_acl_slots_for_connection_type(BD_ADDR_TYPE_ACL)<3)
        out[1]=CHANNEL_BUSY;
    else {
        channel_cooldown=true;
        channel_attempt=uptime;
        probe_overlap=true;
        out[1]=read_channels(out,now,selector);
        uint32_t elapsed=time_us_32()-now;
        memcpy(out+12,&elapsed,4);
        if (elapsed>=500u && !out[1]) out[1]=CHANNEL_SLOW;
    }
    // No partial snapshots on errors.
    return out[1] ? CHANNEL_HEADER : length;
}

uint16_t radio_timing_pack(uint8_t *out, uint16_t capacity, uint8_t selector,
                           uint8_t priority, uint8_t mode, uint8_t role, bool playing) {
    if (selector==TIMING_CHANNELS || selector==TIMING_CHANNEL_RX || selector==TIMING_CHANNEL_SURVEY)
        return channel_pack(out,capacity,selector,playing);
    bool paired=selector==TIMING_DETAIL || selector==TIMING_REQUEST_DETAIL;
    bool extended=paired || selector==TIMING_RETRIES || selector==TIMING_REQUEST_RETRIES;
    uint8_t limit=paired ? DETAIL_INTERVALS : extended ? SERVICE_INTERVALS : INTERVALS;
    uint8_t n=gap_count>limit ? limit : gap_count;
    uint16_t length=48u+n*sizeof(interval_t)+(extended ? sizeof(retry)+n*sizeof(service_t) : 0u);
    if (paired) length+=sizeof(detail);
    if (!out || capacity<length) return 0;
    uint64_t uptime=time_us_64();
    uint32_t now=(uint32_t)uptime;
    // Fence old HCI replies even across disconnects and handle reuse.
    bool ready=playing && selected!=UINT16_MAX && !radio_probe_pending() && !retry_outstanding;
    if (selector==TIMING_CLOCK && ready &&
        (!cooldown || uptime-last_attempt>=35000000u)) {
        memset(&clocks,0,sizeof(clocks));
        clocks.state=WANT_NATIVE;
        cooldown=true;
        last_attempt=uptime;
    }
    out[0]=1; out[1]=sizeof(interval_t); out[2]=n; out[3]=playing;
    memcpy(out+4,&epoch,4);
    memcpy(out+8,&now,4);
    memcpy(out+12,&gap_serial,4);
    out[16]=scan_state(); out[17]=priority; out[18]=mode; out[19]=role;
    memcpy(out+20,&mode_interval,2);
    memcpy(out+22,&clocks.offset,2);
    memcpy(out+24,&clocks,20);
    out[44]=clocks.state; out[45]=clocks.error;
    out[46]=AIRPODS_TEST_USB_A2DP_PRIORITY; out[47]=0;
    for (unsigned i=0;i<n;++i) {
        unsigned slot=(gap_next+INTERVALS-n+i)%INTERVALS;
        memcpy(out+48u+i*sizeof(interval_t),&gaps[slot],sizeof(interval_t));
        if (extended) memcpy(out+48u+n*sizeof(interval_t)+i*sizeof(service_t),&services[slot],sizeof(service_t));
    }
    if (extended) {
        retry.accepted=0;
        if ((selector==TIMING_REQUEST_RETRIES || selector==TIMING_REQUEST_DETAIL) &&
            ready && window==&pending &&
            (!retry_cooldown || uptime-retry_attempt>=2000000u)) {
            retry=(retry_sample_t){.version=1,.state=RETRY_QUEUED,.accepted=1,.sequence=retry.sequence+1u};
            detail=(detail_sample_t){.version=1,.paired=paired,.requested=now};
            retry_attempt=uptime;
            retry_cooldown=true;
        }
        uint8_t *sample=out+48u+n*(sizeof(interval_t)+sizeof(service_t));
        memcpy(sample,&retry,sizeof(retry));
        if (paired) {
            detail.wait_serial=serial;
            detail.map_valid=bt_hci_radio_map(&detail.mode,detail.map,&detail.map_age_ms);
            if (!detail.map_valid) {
                detail.mode=0;
                detail.map_age_ms=0;
                memset(detail.map,0,sizeof(detail.map));
            }
            memcpy(sample+sizeof(retry),&detail,sizeof(detail));
        }
    }
    return length;
}

void radio_study_bind(uint16_t handle, uint32_t link_epoch) {
    collecting=NULL;
    for (unsigned i=0;i<4;i++) bursts[i].count=0;
    short_next=negotiation_count=host_seen=host_pending=0;
    negotiation_serial=0;
    host_at[0]=host_at[1]=priority_at=0;
    reader=writer=UINT16_MAX;
    memset(&clocks,0,sizeof(clocks));
    retry=(retry_sample_t){.version=1};
    detail=(detail_sample_t){.version=1};
    service=(service_t){0};
    gap_next=gap_count=0;
    gap_serial=0;
    probe_overlap=false;
    interrupted=false;
    credit_interrupted=false;
    if (window!=&pending) window->flags |= CLOSED;
    selected=handle;
    epoch=link_epoch;
    mode_interval=0;
    polled=false;
    last_out=tx=rx=UINT16_MAX;
    window=&pending;
    memset(window,0,sizeof(*window));
}

static void poll_gap(uint32_t now) {
    if (polled && now-last_poll>window->max_poll_gap) window->max_poll_gap=now-last_poll;
}

void radio_study_wait(uint32_t wait_ms, uint32_t slots, bool mic, bool game,
                      uint8_t priority, uint8_t mode, uint8_t role) {
    if (selected==UINT16_MAX || window!=&pending) return;
    wait_trigger=time_us_64();
    check_baseline(wait_trigger);
    uint32_t now=(uint32_t)wait_trigger;
    poll_gap(now);
    window=&history[next];
    *window=pending;
    window->trigger=now;
    window->epoch=epoch;
    window->poll_age=polled ? now-last_poll : UINT32_MAX;
    window->wait=bounded(wait_ms);
    window->tx=tx;
    window->rx=rx;
    window->end_tx=UINT16_MAX;
    window->flags |= (mic ? MIC : 0) | (game ? GAME : 0) | ((slots>>24)&1u ? RESERVED : 0);
    window->free_slots=(uint8_t)slots;
    window->limit=(uint8_t)(slots>>8);
    window->outstanding=(uint8_t)(slots>>16);
    window->scan=scan_command ? UINT8_MAX : scan;
    window->priority=priority;
    window->mode=mode;
    window->interval=mode_interval;
    window->role=role;
    ++serial;
    if (++next==HISTORY) next=0;
    if (count<HISTORY) ++count;
}

// Called inside the existing read and write operations, before moving the
// host cursors. The consumer may advance even when it returns no ACL credits.
cybt_result_t __real_cybt_get_bt_buf_index(cybt_fw_membuf_index_t *p);
cybt_result_t __wrap_cybt_get_bt_buf_index(cybt_fw_membuf_index_t *p) {
    cybt_result_t result=__real_cybt_get_bt_buf_index(p);
    if (selected==UINT16_MAX) return result;
    // The SDK reads the four-byte transport header and payload separately.
    // Sample exactly once, before the header advances the reader.
    bool capture=first_index;
    first_index=false;
    if (result!=CYBT_SUCCESS || ((p->host2bt_in_val | p->host2bt_out_val |
            p->bt2host_in_val | p->bt2host_out_val) & (~RING_MASK | 3u))) {
        window->flags |= BAD_INDEX;
        reader=writer=UINT16_MAX;
        last_out=tx=rx=UINT16_MAX;
        return result;
    }
    tx=(p->host2bt_in_val-p->host2bt_out_val)&RING_MASK;
    rx=(p->bt2host_in_val-p->bt2host_out_val)&RING_MASK;
    if (capture) {
        reader=(uint16_t)p->bt2host_out_val;
        writer=(uint16_t)p->bt2host_in_val;
    }
    if (last_out!=UINT16_MAX)
        window->consumed=bounded(window->consumed+((p->host2bt_out_val-last_out)&RING_MASK));
    last_out=(uint16_t)p->host2bt_out_val;
    if (tx>window->peak_tx) window->peak_tx=tx;
    if (rx>window->peak_rx) window->peak_rx=rx;
    return result;
}

int __real_cyw43_bluetooth_hci_write(uint8_t *buf, size_t len);
int __wrap_cyw43_bluetooth_hci_write(uint8_t *buf, size_t len) {
    int result=__real_cyw43_bluetooth_hci_write(buf,len);
    if (result || len<7) return result;
    tx=UINT16_MAX; // The index sample preceded this write.
    const uint8_t *p=buf+4;
    if (buf[3]==2 && len>=8 && (read16(p)&0xfffu)==selected) {
        last_tx=time_us_32();
        if (!window->acl_tx) {
            first_tx=last_tx;
            boundary_mask=0;
        }
        boundary_mask|=1u<<((p[1]>>4)&3u);
        increment(&window->acl_tx);
    }
    if (buf[3]==1 && len==7u+p[2]) {
        uint16_t op=read16(p);
        if (selected!=UINT16_MAX && p[2]>=2 && read16(p+3)==selected) {
            if ((op==0x0807 && p[2]==20) || (op==0x0810 && p[2]==21)) {
                unsigned which=op==0x0810;
                host_seen|=1u<<which;
                host_pending|=1u<<which;
                host_at[which]=time_us_32();
            } else if (op==0xfd1a && p[2]==4) {
                host_seen|=PRIORITY;
                priority_at=time_us_32();
            }
        }
        if (op==0x0c03) {
            scan=UINT8_MAX;
            scan_command=0;
            radio_study_interrupted();
            retry_outstanding=false;
        }
        if ((op==0x200c && p[2]==2) || (op==0x2042 && p[2]==6)) {
            scan_before=UINT8_MAX;
            scan_command=op;
            requested_scan=p[3]<=1 ? p[3] : UINT8_MAX;
            if (!requested_scan) {
                if (service.commands&STOP_SCAN) service.flags|=MULTIPLE_STOPS;
                service.commands|=STOP_SCAN;
                service.stop_at=time_us_32();
            } else service.commands|=requested_scan==1 ? START_SCAN : OTHER_COMMAND;
        } else if (op==0x1405) service.commands|=READ_RSSI;
        else if (op==0x1406) service.commands|=READ_AFH;
        else if (op==0x1403) service.commands|=READ_QUALITY;
        else if (op==0x0c2d) service.commands|=READ_POWER;
        else service.commands|=OTHER_COMMAND;
    }
    return result;
}

static void negotiation_event(const uint8_t *p, uint32_t len, uint32_t now) {
    if (p[0]==0x0f && len==6 && p[2]) {
        if (read16(p+4)==0x0807) host_pending&=~QOS;
        if (read16(p+4)==0x0810) host_pending&=~FLOW;
        return;
    }
    bool flow=p[0]==0x21;
    if ((!flow && p[0]!=0x0d) || len!=(flow ? 24u : 23u) || read16(p+3)!=selected) return;
    const hci_connection_t *link=hci_connection_for_handle(selected);
    if (negotiation_count==2) negotiations[0]=negotiations[1];
    else ++negotiation_count;
    negotiation_t *event=&negotiations[negotiation_count-1];
    *event=(negotiation_t){.at=now, .host_at=host_at[flow], .priority_at=priority_at,
        .event=p[0], .status=p[2], .role=link ? link->role : UINT8_MAX,
        .direction=UINT8_MAX, .seen=host_seen, .pending=host_pending};
    // Error completions have no usable numerical result. Even an apparent
    // local overlap cannot tell us which side initiated this negotiation.
    if (!p[2]) {
        event->flags=p[5];
        event->service=p[flow ? 7 : 6];
        if (flow) event->direction=p[6];
        memcpy(&event->rate,p+(flow ? 8 : 7),4);
        if (flow) memcpy(&event->bucket,p+12,4);
        memcpy(&event->latency,p+(flow ? 20 : 15),4);
    }
    ++negotiation_serial;
    host_pending&=~(flow ? FLOW : QOS);
}

static void observe_event(const uint8_t *p, uint32_t len, uint64_t uptime) {
    uint32_t now=(uint32_t)uptime;
    if (len<2 || len!=2u+p[1]) { increment(&window->errors); return; }
    if (p[0]==0x0e && len==6 && scan_command && read16(p+3)==scan_command) {
        if (!requested_scan) {
            if (service.flags&STOP_REPLY) service.flags|=MULTIPLE_REPLIES;
            service.flags|=STOP_REPLY;
            service.reply_at=now;
            service.status=p[5];
        }
        scan=p[5] ? UINT8_MAX : requested_scan;
        scan_command=0;
    }
    probe_event(p,len,uptime);
    if (selected==UINT16_MAX) return;
    if (p[0]==0x3e && len>=14 && p[2]==2 && p[3]) {
        if (service.advertising<UINT8_MAX) ++service.advertising;
        service.last_advertising=now;
    }
    negotiation_event(p,len,now);
    if (p[0]==0x14 && len==8 && !p[2] && read16(p+3)==selected) {
        mode_interval=read16(p+6);
        radio_study_interrupted();
    }
    // Role Change carries an address instead of a handle. Exclude a sample
    // even if the change could have concerned another Classic link.
    if (p[0]==0x12 && len==10 && !p[2]) radio_study_interrupted();
    if (p[0]==0x11 && len==4 && read16(p+2)==selected) increment(&window->flushes);
    // Inspect the raw return before L2CAP can reuse a slot in a synchronous grant.
    if (p[0]==0x13 && len>=3 && len==3u+4u*p[2]) {
        for (unsigned i=3;i<len;i+=4) {
            uint16_t n=read16(p+i+2);
            if ((read16(p+i)&0xfffu)!=selected || !n) continue;
            record_interval(uptime,n,p[2]);
            if (window!=&pending && uptime-wait_trigger>UINT32_MAX) {
                window->flags |= CLOSED;
            } else if (window!=&pending) {
                window->returned=now;
                window->credits=n;
                window->end_tx=tx;
                window->flags |= RETURNED;
            }
            window=&pending;
            memset(window,0,sizeof(*window));
            window->previous=now;
            window->flags=BASELINE;
            return;
        }
    }
    increment(&window->other_rx);
}

int __real_cyw43_bluetooth_hci_read(uint8_t *buf, uint32_t max_size, uint32_t *len);
int __wrap_cyw43_bluetooth_hci_read(uint8_t *buf, uint32_t max_size, uint32_t *len) {
    // Only the index sample taken by this read describes its pre-read queue.
    reader=writer=UINT16_MAX;
    first_index=true;
    int result=__real_cyw43_bluetooth_hci_read(buf,max_size,len);
    first_index=false;
    // Keep empty polls cheap. Only a received packet can carry a credit return.
    uint64_t uptime=!result && *len ? time_us_64() : time_us_32();
    uint32_t now=(uint32_t)uptime;
    poll_gap(now);
    last_poll=now;
    polled=true;
    increment(&window->polls);
    if (result || *len>max_size || (*len && *len<4)) increment(&window->errors);
    else if (!*len) increment(&window->empty);
    else {
        rx=UINT16_MAX; // Cursor advanced since the last index sample.
        if (buf[3]==4) observe_event(buf+4,*len-4,uptime);
        else if (buf[3]==2 && *len>=8 && (read16(buf+4)&0xfffu)==selected) {
            increment(&window->acl_rx);
            peer_at=now;
        }
        else increment(&window->other_rx);
    }
    return result;
}

uint16_t radio_study_pack(uint8_t *out, uint16_t capacity) {
    uint16_t length=8u+count*sizeof(record_t);
    if (!out || capacity<length) return 0;
    out[0]=1; out[1]=sizeof(record_t); out[2]=count; out[3]=AIRPODS_TEST_USB_A2DP_PRIORITY;
    memcpy(out+4,&serial,4);
    for (unsigned i=0;i<count;++i)
        memcpy(out+8u+i*sizeof(record_t),&history[(next+HISTORY-count+i)%HISTORY],sizeof(record_t));
    return length;
}
