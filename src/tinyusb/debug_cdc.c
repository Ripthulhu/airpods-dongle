// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 han-um
//
// Debug logging over USB CDC — see debug_cdc.h.
//
// printf() may be called from both thread context (BTstack run loop on Core 0)
// and IRQ context (the 500us USB timer that drives tud_task and its callbacks).
// To keep the TinyUSB CDC FIFO single-writer, all printf output first lands in
// an interrupt-safe ring buffer (producers briefly disable IRQs), and only the
// USB task/callback context ever touches tud_cdc_*.
//

#include <stdint.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <string.h>

#include "pico/stdio/driver.h"
#include "hardware/sync.h"
#include "tusb.h"

#include "debug_cdc.h"
#include "airpods_update.h"
#include "dongle_protocol.h"
#include "dongle_client.h"

// Diagnostic history is expendable; reserve scarce SRAM for live duplex audio.
#if AIRPODS_HEAD_TRACKING
#define DBG_BUF_SIZE 512u                  // Make room for RTBuddy without reducing the codec heap.
#else
#define DBG_BUF_SIZE 2048u                 // must be a power of two
#endif
#define DBG_BUF_MASK (DBG_BUF_SIZE - 1u)

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
_Static_assert(ATOMIC_BOOL_LOCK_FREE == 2, "Diagnostic requests require lock-free IRQ publication");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "CDC epochs require lock-free IRQ publication");
#endif

static uint8_t           dbg_buf[DBG_BUF_SIZE];
static volatile uint32_t dbg_head = 0;     // producer index
static volatile uint32_t dbg_tail = 0;     // consumer index (USB task only)
static volatile uint32_t dbg_dropped = 0;  // bytes discarded while the ring was full
enum { TIMING_REPORT = 1u, WORK_REPORT = 2u, ROUTE_REPORT = 4u };
static atomic_uint report_requests;
static uint32_t report_epoch;
static uint16_t report_length;
static uint8_t report_kind, report_row, next_kind;
static volatile bool report_formatting, report_buffered;
static atomic_bool bootsel_requested, terminal_connected;
static atomic_uint terminal_generation, volume_trace_requested;
static uint8_t command_length;
static bool command_invalid;

enum binary_phase { CONSOLE, ARMED, RECEIVING, REQUEST_READY, PROCESSING, REPLY_READY, PARKED };
static atomic_uint binary_phase;
static uint32_t binary_token,binary_epoch;
static uint8_t binary_header[7];
static uint16_t header_pos,data_pos,data_len;
_Static_assert(DBG_BUF_SIZE>=DONGLE_RPC_MAXIMUM_PAYLOAD_LENGTH,"Update records share the diagnostic buffer");

// Keep the inherited bare 't' request, but never interpret the 't' inside a
// fragmented BOOTSEL command as a diagnostics request. Other lines are ignored.
static void command_byte(uint8_t c) {
    static const char command[] = "bootsel";
    if (c == '\n') {
        if (!command_invalid && (command_length == sizeof(command) - 1u ||
                                 command_length == sizeof(command)))
            atomic_store_explicit(&bootsel_requested, true, memory_order_release);
        command_length = 0;
        command_invalid = false;
    } else if (!command_invalid) {
        if (command_length == sizeof(command) - 1u && c == '\r') {
            ++command_length;
        } else if ((command_length == 0 || command_length == UINT8_MAX) &&
                   (c == 't' || c == 'w' || c == 'r' || c == 'v' || c == 'V')) {
            if (c != 'v' && c != 'V')
                atomic_fetch_or_explicit(&report_requests,
                    c == 't' ? TIMING_REPORT : c == 'w' ? WORK_REPORT : ROUTE_REPORT, memory_order_release);
            else atomic_store_explicit(&volume_trace_requested,
                c == 'v' ? DEBUG_CDC_VOLUME_TRACE_ARM : DEBUG_CDC_VOLUME_TRACE_DUMP, memory_order_release);
            command_length = UINT8_MAX; // bare diagnostics remain repeatable without LF
        } else if (command_length < sizeof(command) - 1u && c == command[command_length]) {
            ++command_length;
        } else {
            command_invalid = true;
        }
    }
}

// Producer side. Runs with IRQs disabled so thread- and IRQ-context printf
// calls can't interleave, and so the USB-task consumer can't preempt a push.
static void dbg_push_locked(uint8_t c) {
    uint32_t next = (dbg_head + 1u) & DBG_BUF_MASK;
    if (next == dbg_tail) {                // full: drop (debug output is best-effort)
        dbg_dropped++;                     // ...but make the gap self-evident later
        return;
    }
    dbg_buf[dbg_head] = c;
    dbg_head = next;
}

static void cdc_out_chars(const char *buf, int len) {
    uint32_t save = save_and_disable_interrupts();
    if (atomic_load_explicit(&binary_phase,memory_order_acquire)!=CONSOLE) {
        restore_interrupts(save);
        return;
    }
    if (report_formatting || atomic_load_explicit(&report_requests, memory_order_relaxed)) {
        // Reserve the writer's turn even when ordinary log traffic is continuous.
        dbg_dropped += (uint32_t)len;
        restore_interrupts(save);
        return;
    }
    for (int i = 0; i < len; i++) {
        char c = buf[i];
        if (c == '\n') dbg_push_locked('\r');  // make output terminal-friendly
        dbg_push_locked((uint8_t) c);
    }
    restore_interrupts(save);
}

static stdio_driver_t debug_cdc_driver = {
    .out_chars = cdc_out_chars,
    .out_flush = NULL,
    .in_chars  = NULL,
#if PICO_STDIO_ENABLE_CRLF_SUPPORT
    .crlf_enabled = false,   // we insert CR ourselves above
#endif
};

void debug_cdc_init(void) {
    atomic_store_explicit(&report_requests, 0, memory_order_relaxed);
    atomic_store_explicit(&volume_trace_requested, 0, memory_order_relaxed);
    atomic_store_explicit(&bootsel_requested, false, memory_order_relaxed);
    atomic_store_explicit(&terminal_connected, false, memory_order_relaxed);
    atomic_store_explicit(&terminal_generation, 0, memory_order_relaxed);
    command_length = 0;
    command_invalid = false;
    stdio_set_driver_enabled(&debug_cdc_driver, true);
}

bool debug_cdc_report_ready(void) {
    return atomic_load_explicit(&report_requests, memory_order_acquire) && dbg_head == dbg_tail;
}

// Main owns the empty ring while this row is built. USB can interrupt and
// service other endpoints without seeing a partial record.
static int report_write(const char *format, ...) {
    va_list args;
    va_start(args, format);
    size_t room = DBG_BUF_SIZE - report_length;
    int n = vsnprintf((char *)dbg_buf + report_length, room, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= room) report_length = DBG_BUF_SIZE;
    else report_length += (uint16_t)n;
    return n;
}

void debug_cdc_report_poll(bool (*emit)(char, unsigned, diagnostic_write_t)) {
    uint32_t save = save_and_disable_interrupts();
    unsigned pending = atomic_load_explicit(&report_requests, memory_order_acquire);
    if (!pending || dbg_tail != dbg_head || !debug_cdc_terminal_connected() ||
        atomic_load_explicit(&binary_phase, memory_order_acquire) != CONSOLE) {
        restore_interrupts(save);
        return;
    }
    uint32_t epoch = debug_cdc_terminal_generation();
    if (epoch != report_epoch) {
        report_epoch = epoch;
        report_kind = report_row = next_kind = 0;
    }
    if (!report_kind) {
        // Round-robin across pending kinds even if one command is repeated.
        do {
            report_kind = 1u << next_kind;
            next_kind = (next_kind + 1u) % 3u;
        } while (!(pending & report_kind));
    }
    report_formatting = true;
    dbg_head = dbg_tail = report_length = 0;
    restore_interrupts(save);

    char command = report_kind == TIMING_REPORT ? 't' : report_kind == WORK_REPORT ? 'w' : 'r';
    bool last = emit(command, report_row, report_write);
    // Each production record, including maximum-width counters, fits in 511 bytes.
    // Keep an oversized future record visible instead of exposing a partial line.
    if (report_length >= DBG_BUF_SIZE - 1u) {
        static const char error[] = "[CDC] report row too long\n";
        memcpy(dbg_buf, error, sizeof(error) - 1);
        report_length = sizeof(error) - 1;
    }
    if (report_length && dbg_buf[report_length - 1] == '\n') {
        dbg_buf[report_length - 1] = '\r';
        dbg_buf[report_length++] = '\n';
    }
    save = save_and_disable_interrupts();
    if (debug_cdc_terminal_generation() == epoch) {
        report_buffered = report_length != 0;
        dbg_head = report_length;
        if (last) {
            atomic_fetch_and_explicit(&report_requests, ~(unsigned)report_kind, memory_order_release);
            report_kind = report_row = 0;
        } else ++report_row;
    }
    report_formatting = false;
    restore_interrupts(save);
}

uint8_t debug_cdc_take_volume_trace_request(void) {
    return (uint8_t)atomic_exchange_explicit(&volume_trace_requested, 0, memory_order_acq_rel);
}

bool debug_cdc_take_bootsel_request(void) {
    if (!atomic_exchange_explicit(&bootsel_requested, false, memory_order_acq_rel)) return false;
    uint32_t save = save_and_disable_interrupts();
    if (atomic_exchange_explicit(&report_requests, 0, memory_order_acq_rel) || report_buffered) {
        // An explicit reboot supersedes a slow dump; make room for its acknowledgement.
        dbg_tail = dbg_head;
        dbg_dropped = 0;
        report_buffered = false;
        report_kind = report_row = 0;
    }
    restore_interrupts(save);
    return true;
}

bool debug_cdc_terminal_connected(void) {
    return atomic_load_explicit(&terminal_connected, memory_order_acquire);
}

uint32_t debug_cdc_terminal_generation(void) {
    return atomic_load_explicit(&terminal_generation, memory_order_acquire);
}

bool debug_cdc_output_pending(void) {
    uint32_t save = save_and_disable_interrupts();
    bool pending = dbg_head != dbg_tail || dbg_dropped != 0 ||
                   atomic_load_explicit(&report_requests, memory_order_relaxed) != 0;
    restore_interrupts(save);
    return pending;
}
bool debug_cdc_arm_update(uint32_t token,uint32_t *epoch) {
    uint32_t save=save_and_disable_interrupts();
    unsigned phase=atomic_load_explicit(&binary_phase,memory_order_acquire);
    bool ok=!report_formatting && debug_cdc_terminal_connected() && token && (phase==CONSOLE ||
            (phase!=PARKED && token==binary_token && binary_epoch==debug_cdc_terminal_generation()));
    if (ok && phase==CONSOLE) {
        // Invalidate queued text-console commands before the binary client owns this DTR session.
        atomic_store(&bootsel_requested,false); atomic_store(&report_requests,0);
        atomic_store(&volume_trace_requested,0); command_length=0; command_invalid=false;
        binary_epoch=atomic_fetch_add_explicit(&terminal_generation,1,memory_order_acq_rel)+1;
        binary_token=token; dbg_head=dbg_tail=dbg_dropped=0; report_buffered=false;
        header_pos=data_pos=data_len=0;
        atomic_store_explicit(&binary_phase,ARMED,memory_order_release);
    }
    if (ok) *epoch=binary_epoch;
    restore_interrupts(save);
    return ok;
}

void debug_cdc_process_update(void) {
    unsigned ready=REQUEST_READY;
    if (!atomic_compare_exchange_strong_explicit(&binary_phase,&ready,PROCESSING,
                                                 memory_order_acq_rel,memory_order_relaxed)) return;
    uint16_t length=0;
    uint8_t error=DONGLE_RPC_ERROR_MALFORMED;
    if (data_len>=6 && dbg_buf[0]==DONGLE_FEATURE_AIRPODS_UPDATE_TRANSPORT &&
        dongle_u32(dbg_buf+2)==binary_token && dbg_buf[1]>=2 && dbg_buf[1]<=5 &&
        debug_cdc_terminal_generation()==binary_epoch && debug_cdc_terminal_connected())
        error=airpods_update_request(DONGLE_CLIENT_USB,true,dbg_buf,data_len,dbg_buf,
                                     DONGLE_RPC_MAXIMUM_PAYLOAD_LENGTH,&length);
    uint32_t save=save_and_disable_interrupts();
    if (!debug_cdc_terminal_connected() || debug_cdc_terminal_generation()!=binary_epoch) {
        // A DTR drop while processing kept console writers out until this point.
        atomic_store_explicit(&binary_phase,CONSOLE,memory_order_release);
    } else {
        if (error || length>DONGLE_RPC_MAXIMUM_PAYLOAD_LENGTH) {
            if (!error) error=DONGLE_RPC_ERROR_TRANSPORT;
            length=0;
        }
        memcpy(binary_header,"APU1",4);
        binary_header[4]=(uint8_t)length; binary_header[5]=(uint8_t)(length>>8); binary_header[6]=error;
        header_pos=data_pos=0; data_len=length;
        atomic_store_explicit(&binary_phase,REPLY_READY,memory_order_release);
    }
    restore_interrupts(save);
}

static void binary_usb_task(unsigned phase) {
    if (phase==ARMED) {
        tud_cdc_write_clear();
        atomic_store_explicit(&binary_phase,RECEIVING,memory_order_release);
        phase=RECEIVING;
    }
    if (phase==RECEIVING) {
        if (header_pos<6) {
            header_pos+=(uint16_t)tud_cdc_read(binary_header+header_pos,6-header_pos);
            if (header_pos!=6) return;
            data_len=(uint16_t)(binary_header[4]|((uint16_t)binary_header[5]<<8));
            if (memcmp(binary_header,"APU1",4) || data_len<6 || data_len>DONGLE_RPC_MAXIMUM_PAYLOAD_LENGTH)
                atomic_store_explicit(&binary_phase,PARKED,memory_order_release);
            return;
        }
        uint16_t count=data_len-data_pos;
        data_pos+=(uint16_t)tud_cdc_read(dbg_buf+data_pos,count>64?64:count);
        if (data_pos==data_len) atomic_store_explicit(&binary_phase,REQUEST_READY,memory_order_release);
    } else if (phase==REPLY_READY) {
        uint32_t available=tud_cdc_write_available();
        bool header=header_pos<7;
        uint16_t count=header?7-header_pos:data_len-data_pos;
        if (count>64) count=64;
        if (count>available) count=(uint16_t)available;
        if (!count) return;
        uint16_t sent=(uint16_t)tud_cdc_write(header?binary_header+header_pos:dbg_buf+data_pos,count);
        if (header) header_pos+=sent; else data_pos+=sent;
        if (sent) tud_cdc_write_flush();
        if (header_pos==7 && data_pos==data_len) {
            header_pos=data_pos=data_len=0;
            atomic_store_explicit(&binary_phase,RECEIVING,memory_order_release);
        }
    }
}

static void terminal_closed(void) {
    if (atomic_exchange_explicit(&terminal_connected, false, memory_order_acq_rel))
        atomic_fetch_add_explicit(&terminal_generation, 1, memory_order_release);
    atomic_store_explicit(&report_requests, 0, memory_order_release);
    atomic_store_explicit(&volume_trace_requested, 0, memory_order_release);
    atomic_store_explicit(&bootsel_requested, false, memory_order_release);
    if (report_buffered) {
        dbg_tail = dbg_head;
        report_buffered = false;
        tud_cdc_write_clear();
    }
    command_length = 0;
    command_invalid = false;
    unsigned phase=atomic_load_explicit(&binary_phase,memory_order_acquire);
    if (phase!=CONSOLE) {
        tud_cdc_write_clear();
        if (phase!=PROCESSING) atomic_store_explicit(&binary_phase,CONSOLE,memory_order_release);
    }
    tud_cdc_read_flush();
}

// TinyUSB can dispatch a DTR close and reopen within one tud_task() pass.
// Record the close edge rather than relying only on the later connected poll.
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts) {
    (void)rts;
    if (itf == 0 && !dtr) terminal_closed();
}

void debug_cdc_task(void) {
    // Drain only while a terminal is actually attached (DTR asserted). Until
    // then, output accumulates in the 2KB ring, so recent boot/pairing logs are still
    // delivered when the user opens the terminal late.
    if (!tud_cdc_connected()) {
        terminal_closed();
        return;
    }
    atomic_store_explicit(&terminal_connected, true, memory_order_release);
    unsigned phase=atomic_load_explicit(&binary_phase,memory_order_acquire);
    if (phase!=CONSOLE) {
        binary_usb_task(phase);
        return;
    }

    // Publish requests only; main context checks idle state before rebooting.
    // Other bytes never reach the inherited pairing/storage console commands.
    uint8_t input[64];
    uint32_t received = tud_cdc_read(input, sizeof(input));
    for (uint32_t i = 0; i < received; ++i) command_byte(input[i]);
    if (report_formatting || (dbg_tail == dbg_head && dbg_dropped == 0)) return;

    // If bytes were discarded while the ring was full, report the gap once the
    // ring has room again, so a log gap is never silent. (We run in the USB
    // timer IRQ; producers push with IRQs disabled, so guard the same way.)
    if (dbg_dropped != 0 && !atomic_load_explicit(&report_requests, memory_order_relaxed) && ((dbg_head - dbg_tail) & DBG_BUF_MASK) < DBG_BUF_SIZE / 2u) {
        char msg[48];
        int n = snprintf(msg, sizeof(msg), "\r\n[log dropped %lu bytes]\r\n",
                         (unsigned long) dbg_dropped);
        uint32_t save = save_and_disable_interrupts();
        dbg_dropped = 0;
        for (int i = 0; i < n; i++) dbg_push_locked((uint8_t) msg[i]);
        restore_interrupts(save);
    }

    if (dbg_tail == dbg_head) return;

    // Bounded work per call: at most ONE 64-byte chunk per tick. This runs in
    // the 500us USB timer IRQ; an unbounded drain loop under heavy printf
    // traffic could hog the IRQ.
    uint32_t avail = tud_cdc_write_available();
    if (avail == 0) return;

    uint32_t tail = dbg_tail;
    uint32_t n = (dbg_head - tail) & DBG_BUF_MASK;
    if (n > avail) n = avail;
    if (n > 64u) n = 64u;
    if (n > DBG_BUF_SIZE - tail) n = DBG_BUF_SIZE - tail;
    // Keep this span reserved until TinyUSB has copied the bytes it accepted.
    uint32_t sent = tud_cdc_write(dbg_buf + tail, n);
    dbg_tail = (tail + sent) & DBG_BUF_MASK;
    if (dbg_tail == dbg_head) report_buffered = false;
    if (sent != 0) tud_cdc_write_flush();
}
