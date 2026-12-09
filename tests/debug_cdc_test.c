// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/tinyusb/debug_cdc.c"

static stdio_driver_t *registered;
static bool connected, interrupts_disabled;
static uint32_t available, accept_limit, write_calls, flush_calls;
static unsigned connected_queries;
static char output[20000];
static uint32_t output_size;
static uint8_t input[1024];
static uint32_t input_size, input_offset, read_calls, read_flush_calls;
static unsigned update_calls,write_clears;
static uint32_t attached_token=123;
static bool revoke_in_request;
uint8_t airpods_update_request(uint8_t client,bool cdc,const uint8_t *p,uint16_t n,uint8_t *out,uint16_t cap,uint16_t *length) {
    assert(cdc);
    assert(!interrupts_disabled && atomic_load(&binary_phase)==PROCESSING);
    assert(client==0 && p==dbg_buf && p==out && cap==512 && dongle_u32(p+2)==attached_token);
    ++update_calls;
    if(p[1]==2) {assert(n==6);*length=0;return DONGLE_RPC_ERROR_STALE;}
    assert(p[1]==3 && n==512);
    for(unsigned i=6;i<n;i++)assert(p[i]==(uint8_t)i);
    if(revoke_in_request) {
        connected=false;tud_cdc_line_state_cb(0,false,false);
        registered->out_chars("hidden after terminal close",27);
        connected=true;debug_cdc_task();
        assert(atomic_load(&binary_phase)==PROCESSING);
    }
    for(unsigned i=0;i<512;i++)out[i]=(uint8_t)(i^29);
    *length=512;return 0;
}

void stdio_set_driver_enabled(stdio_driver_t *driver, bool enabled) {
    assert(enabled);
    registered = driver;
}
uint32_t save_and_disable_interrupts(void) {
    uint32_t previous = interrupts_disabled;
    interrupts_disabled = true;
    return previous;
}
void restore_interrupts(uint32_t previous) { interrupts_disabled = previous; }
bool tud_cdc_connected(void) { connected_queries++; return connected; }
uint32_t tud_cdc_read(void *buffer, uint32_t count) {
    assert(connected && !interrupts_disabled && count <= 64u);
    ++read_calls;
    if (count > input_size - input_offset) count = input_size - input_offset;
    memcpy(buffer, input + input_offset, count);
    input_offset += count;
    return count;
}
void tud_cdc_read_flush(void) {
    assert(!connected && !interrupts_disabled);
    ++read_flush_calls;
    input_offset = input_size;
}
uint32_t tud_cdc_write_available(void) { return available; }
uint32_t tud_cdc_write(const void *buffer, uint32_t count) {
    assert(!interrupts_disabled && count <= available && count <= 64);
    write_calls++;
    if (count > accept_limit) count = accept_limit;
    assert(output_size + count < sizeof(output));
    memcpy(output + output_size, buffer, count);
    output_size += count;
    output[output_size] = 0;
    return count;
}
uint32_t tud_cdc_write_flush(void) { flush_calls++; return 0; }
bool tud_cdc_write_clear(void) {++write_clears;return true;}

static void reset(void) {
    dbg_head = dbg_tail = dbg_dropped = 0;
    connected = interrupts_disabled = false;
    available = accept_limit = UINT32_MAX;
    write_calls = flush_calls = output_size = 0;
    connected_queries = 0;
    input_size = input_offset = read_calls = read_flush_calls = 0;
    atomic_store(&report_requests, 0);
    report_epoch = report_kind = report_row = next_kind = 0;
    report_formatting = report_buffered = false;
    atomic_store(&volume_trace_requested, 0);
    atomic_store(&bootsel_requested, false);
    atomic_store(&terminal_connected, false);
    atomic_store(&terminal_generation, 0);
    command_length = 0;
    command_invalid = false;
    memset(output, 0, sizeof(output));
}

static void drain(void) {
    unsigned ticks = 0;
    while (dbg_head != dbg_tail || dbg_dropped != 0) {
        unsigned before = write_calls;
        debug_cdc_task();
        assert(write_calls - before <= 1);
        assert(++ticks < 1000);
    }
}

static void receive(const char *text) {
    input_size = (uint32_t)strlen(text);
    input_offset = 0;
    memcpy(input, text, input_size);
    while (input_offset < input_size) debug_cdc_task();
}

static void binary_request(uint16_t size,uint8_t action) {
    memcpy(input,"APU1",4); input[4]=(uint8_t)size; input[5]=(uint8_t)(size>>8);
    input[6]=26;input[7]=action;dongle_put32(input+8,attached_token);
    for(unsigned i=6;i<size;i++)input[6+i]=(uint8_t)i;
    input_offset=0;input_size=6+size;
    for(unsigned i=0;i<20 && atomic_load(&binary_phase)!=REQUEST_READY;i++)debug_cdc_task();
    assert(atomic_load(&binary_phase)==REQUEST_READY);
    assert(!debug_cdc_take_bootsel_request());
    debug_cdc_process_update();
}
static void binary_exchange(void) {
    reset();connected=true;debug_cdc_task();
    registered->out_chars("old log",7);
    uint32_t epoch;
    assert(debug_cdc_arm_update(attached_token,&epoch) && epoch==debug_cdc_terminal_generation());
    assert(!debug_cdc_arm_update(attached_token+1,&epoch));
    registered->out_chars("bootsel\n",8);assert(!debug_cdc_output_pending());
    binary_request(512,3);assert(write_clears && update_calls==1);
    available=9;accept_limit=3;
    while(atomic_load(&binary_phase)==REPLY_READY)debug_cdc_task();
    assert(output_size==519 && !memcmp(output,"APU1\0\2\0",7));
    for(unsigned i=0;i<512;i++)assert((uint8_t)output[7+i]==(uint8_t)(i^29));
    binary_request(6,2);
    while(atomic_load(&binary_phase)==REPLY_READY)debug_cdc_task();
    assert(output_size==526 && !memcmp(output+519,"APU1\0\0",6) &&
           (uint8_t)output[525]==DONGLE_RPC_ERROR_STALE);
    memcpy(input,"bootsel\nAPU1",12);input_size=12;input_offset=0;
    debug_cdc_task();assert(atomic_load(&binary_phase)==PARKED);
    debug_cdc_task();assert(!debug_cdc_take_bootsel_request() && update_calls==2);
    connected=false;tud_cdc_line_state_cb(0,false,false);assert(atomic_load(&binary_phase)==CONSOLE);
    connected=true;debug_cdc_task();assert(debug_cdc_arm_update(attached_token,&epoch));
    revoke_in_request=true;binary_request(512,3);
    assert(atomic_load(&binary_phase)==CONSOLE && !debug_cdc_output_pending() && output_size==526);
    receive("bootsel\n");assert(debug_cdc_take_bootsel_request());
}

static bool take_request(unsigned mask) {
    return (atomic_fetch_and(&report_requests, ~mask) & mask) != 0;
}

static unsigned emitted_rows;
static bool close_during_report;
static bool emit_row(char command, unsigned row, diagnostic_write_t write) {
    assert(!interrupts_disabled && report_formatting);
    uint32_t epoch;
    assert(!debug_cdc_arm_update(123, &epoch));
    ++emitted_rows;
    write("[%c] row=%u ", command, row);
    // USB and asynchronous logging can interrupt formatting between fragments.
    unsigned sent = output_size;
    debug_cdc_task();
    assert(output_size == sent);
    if (close_during_report) {
        connected = false;
        tud_cdc_line_state_cb(0, false, false);
        connected = true;
        debug_cdc_task();
    }
    write("%0440u\n", row);
    return row == 2;
}

static void incremental_reports(void) {
    reset(); connected = true; debug_cdc_task();
    receive("ttwwwrrt");
    assert(debug_cdc_output_pending()); // Other console writers must defer, including between rows.
    available = 0;
    debug_cdc_report_poll(emit_row);
    assert(emitted_rows == 1 && report_buffered);
    receive("tttttt");
    registered->out_chars("incidental", 10);
    for (unsigned i = 0; i < 100; ++i) {
        debug_cdc_report_poll(emit_row);
        debug_cdc_task();
    }
    assert(emitted_rows == 1 && output_size == 0);
    available = 3; accept_limit = 2;
    for (unsigned i = 0; i < 3000 && (atomic_load(&report_requests) || debug_cdc_output_pending()); ++i) {
        unsigned before = emitted_rows;
        if (debug_cdc_report_ready()) debug_cdc_report_poll(emit_row);
        assert(emitted_rows - before <= 1);
        debug_cdc_task();
    }
    assert(emitted_rows == 9 && !atomic_load(&report_requests) && !debug_cdc_output_pending());
    const char *actual = output;
    for (const char *id = "twr"; *id; ++id) {
        for (unsigned row = 0; row < 3; ++row) {
            char expected[470];
            int len = snprintf(expected, sizeof(expected), "[%c] row=%u %0440u\r\n", *id, row, row);
            assert(!strncmp(actual, expected, (size_t)len));
            actual += len;
        }
    }
    assert(!strcmp(actual, "\r\n[log dropped 10 bytes]\r\n"));
    reset(); connected = true; debug_cdc_task();
    receive("w");
    close_during_report = true;
    debug_cdc_report_poll(emit_row);
    close_during_report = false;
    assert(!debug_cdc_report_ready() && !debug_cdc_output_pending());
    receive("r");
    debug_cdc_report_poll(emit_row);
    assert(!memcmp(dbg_buf, "[r] row=0 ", 10));
    receive("\nbootsel\n");
    assert(debug_cdc_take_bootsel_request() && !debug_cdc_output_pending());
    registered->out_chars("[BOOTSEL] ready\n", 16);
    drain();
    assert(strstr(output, "[BOOTSEL] ready\r\n"));
    receive("r"); debug_cdc_report_poll(emit_row);
    // A close while the host stalls must discard already formatted rows too.
    connected = false;
    tud_cdc_line_state_cb(0, false, false);
    assert(!debug_cdc_output_pending());
}

int main(void) {
    debug_cdc_init();
    assert(registered != NULL && registered->out_chars != NULL);
    reset();
    for (unsigned i = 0; i < 2000; ++i) debug_cdc_task();
    assert(connected_queries == 2000 && write_calls == 0 && read_calls == 0);
    registered->out_chars("boot\n", 5);
    debug_cdc_task();
    assert(write_calls == 0 && output_size == 0);
    connected = true;
    available = 0;
    debug_cdc_task();
    assert(write_calls == 0);
    available = 64;
    accept_limit = 0;
    debug_cdc_task();
    assert(output_size == 0 && flush_calls == 0);
    accept_limit = 2;
    debug_cdc_task();
    assert(output_size == 2 && memcmp(output, "bo", 2) == 0 && flush_calls == 1);
    accept_limit = 64;
    drain();
    assert(strcmp(output, "boot\r\n") == 0);
    unsigned queries = connected_queries;
    for (unsigned i = 0; i < 2000; ++i) debug_cdc_task();
    assert(connected_queries == queries + 2000u);

    // Input is serviced with an empty output ring and cannot run old commands.
    reset();
    connected = true;
    memcpy(input, "pdlr\r\nT\n", 8);
    input_size = 8;
    debug_cdc_task();
    assert(input_offset == 8u && !take_request(TIMING_REPORT));
    assert(output_size == 0u && write_calls == 0u);
    memset(input, 't', 128);
    input_offset = 0;
    input_size = 128;
    read_calls = 0;
    debug_cdc_task();
    assert(input_offset == 64u && read_calls == 1u);
    assert(take_request(TIMING_REPORT) && !take_request(TIMING_REPORT));
    debug_cdc_task();
    assert(input_offset == 128u && read_calls == 2u);
    assert(take_request(TIMING_REPORT) && !take_request(TIMING_REPORT));

    // Work requests coalesce, remain separate, and cannot survive a closed terminal.
    receive("\nww");
    assert(take_request(WORK_REPORT) && !take_request(WORK_REPORT));
    assert(!take_request(TIMING_REPORT) && !debug_cdc_take_bootsel_request());
    receive("\nxw\nbootselw\n");
    assert(!take_request(WORK_REPORT) && !debug_cdc_take_bootsel_request());
    receive("w");
    connected = false; tud_cdc_line_state_cb(0, false, false);
    assert(!take_request(WORK_REPORT));
    connected = true;

    // Manual volume capture commands remain separate from timing and BOOTSEL.
    receive("\nv");
    assert(debug_cdc_take_volume_trace_request() == DEBUG_CDC_VOLUME_TRACE_ARM);
    assert(!debug_cdc_take_volume_trace_request() && !take_request(TIMING_REPORT));
    receive("V");
    assert(debug_cdc_take_volume_trace_request() == DEBUG_CDC_VOLUME_TRACE_DUMP);
    receive("vV"); // Coalesced input keeps the latest explicit request.
    assert(debug_cdc_take_volume_trace_request() == DEBUG_CDC_VOLUME_TRACE_DUMP);
    receive("\nxvV\nbootselv\nbootselV\n");
    assert(!debug_cdc_take_volume_trace_request() && !debug_cdc_take_bootsel_request());
    receive("v");
    connected = false; tud_cdc_line_state_cb(0, false, false);
    assert(!debug_cdc_take_volume_trace_request());
    connected = true; receive("V");
    assert(debug_cdc_take_volume_trace_request() == DEBUG_CDC_VOLUME_TRACE_DUMP);
    reset(); connected = true; memset(input, 't', 128);

    // A closed terminal discards both a pending request and unread old input.
    input_offset = 0;
    input_size = 128;
    debug_cdc_task();
    connected = false;
    debug_cdc_task();
    assert(!take_request(TIMING_REPORT));
    assert(input_offset == input_size && read_flush_calls == 1u);
    input_offset = 0;
    input_size = 1;
    debug_cdc_task();
    connected = true;
    debug_cdc_task();
    assert(!take_request(TIMING_REPORT));
    assert(output_size == 0u && write_calls == 0u);

    // Only the complete lowercase command line publishes a reboot request.
    // Every fragmentation point, including immediately before/after 't', works.
    reset();
    connected = true;
    receive("r");assert(take_request(ROUTE_REPORT) && !take_request(ROUTE_REPORT));
    receive("\nxr\n");assert(!take_request(ROUTE_REPORT));
    receive("r");connected=false;tud_cdc_line_state_cb(0,false,false);assert(!take_request(ROUTE_REPORT));
    connected=true;
    const char command[] = "bootsel\n";
    for (unsigned split = 1; split < sizeof(command) - 1u; ++split) {
        char fragment[sizeof(command)];
        memcpy(fragment, command, split); fragment[split] = 0;
        receive(fragment);
        assert(!debug_cdc_take_bootsel_request() && !take_request(TIMING_REPORT));
        receive(command + split);
        assert(debug_cdc_take_bootsel_request() && !debug_cdc_take_bootsel_request());
        assert(!take_request(TIMING_REPORT));
    }
    receive("bootsel\r");
    assert(!debug_cdc_take_bootsel_request() && !take_request(TIMING_REPORT));
    receive("\n");
    assert(debug_cdc_take_bootsel_request() && !take_request(TIMING_REPORT));
    receive("Bootsel\nxbootsel\nbootselx\nboot\nsel\nbootselt\nbootsel\rx\n");
    assert(!debug_cdc_take_bootsel_request() && !take_request(TIMING_REPORT));
    memset(input, 'x', sizeof(input));
    input_offset = 0; input_size = sizeof(input);
    while (input_offset < input_size) debug_cdc_task();
    receive("bootsel\n"); // overlong/unknown line stays invalid until its terminator
    assert(!debug_cdc_take_bootsel_request());
    receive("t");
    assert(take_request(TIMING_REPORT));
    receive("bootsel\n");
    assert(!debug_cdc_take_bootsel_request()); // embedded after bare t is not a command line
    receive("boo");
    uint32_t generation = debug_cdc_terminal_generation();
    connected = false; debug_cdc_task();
    assert(!debug_cdc_terminal_connected());
    assert(debug_cdc_terminal_generation() == generation + 1u);
    debug_cdc_task();
    assert(debug_cdc_terminal_generation() == generation + 1u);
    connected = true; receive("tsel\n");
    assert(!debug_cdc_take_bootsel_request() && take_request(TIMING_REPORT));
    receive("bootsel\n");
    connected = false; debug_cdc_task();
    assert(!debug_cdc_take_bootsel_request());

    // A close/open pair dispatched inside one TinyUSB pass still revokes intent,
    // including command bytes which were buffered before the close.
    connected = true; debug_cdc_task();
    receive("bootsel\n");
    generation = debug_cdc_terminal_generation();
    connected = false; tud_cdc_line_state_cb(0, false, false);
    connected = true; tud_cdc_line_state_cb(0, true, false);
    debug_cdc_task();
    assert(!debug_cdc_take_bootsel_request());
    assert(debug_cdc_terminal_generation() == generation + 1u);
    memcpy(input, "bootsel\n", 8); input_size = 8; input_offset = 0;
    connected = false; tud_cdc_line_state_cb(0, false, false);
    connected = true; tud_cdc_line_state_cb(0, true, false);
    debug_cdc_task();
    assert(input_offset == input_size && !debug_cdc_take_bootsel_request());

    reset();
    connected = true;
    dbg_head = dbg_tail = DBG_BUF_SIZE - 3;
    registered->out_chars("one\ntwo", 7);
    assert(debug_cdc_output_pending());
    drain();
    assert(!debug_cdc_output_pending());
    assert(strcmp(output, "one\r\ntwo") == 0 && write_calls == 2);

    reset();
    connected = true;
    char log_input[DBG_BUF_SIZE + 3];
    memset(log_input, 'x', sizeof(log_input));
    registered->out_chars(log_input, sizeof(log_input));
    assert(dbg_dropped == 4);
    drain();
    assert(output_size == DBG_BUF_SIZE - 1 + strlen("\r\n[log dropped 4 bytes]\r\n"));
    for (unsigned i = 0; i < DBG_BUF_SIZE - 1; ++i) assert(output[i] == 'x');
    assert(strcmp(output + DBG_BUF_SIZE - 1, "\r\n[log dropped 4 bytes]\r\n") == 0);
    assert(!interrupts_disabled);
    incremental_reports();
    binary_exchange();
    puts("CDC bounded RX/TX, fragmented BOOTSEL commands, timing isolation, DTR cleanup, partial writes, wrap and overflow: passed");
    return 0;
}
