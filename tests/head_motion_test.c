// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <string.h>

#include "../src/btstack/head_motion.h"
#include "../src/tinyusb/motion_usb.h"
#include "head_motion_announcement.inc"

static uint32_t now, writes, reports;
static uint32_t readiness_checks, absolute_time_reads, parser_clock, publish_during_send;
static bool hid_ready, hid_accepts, tx_ready;
static uint8_t sent[32], output[USB_MOTION_SIZE];
static uint16_t sent_size;

uint32_t save_and_disable_interrupts(void) { return 0; }
void restore_interrupts(uint32_t previous) { assert(previous == 0); }
uint32_t time_us_32(void) { return ++parser_clock; }
uint64_t get_absolute_time(void) { ++absolute_time_reads; return (uint64_t)now * 1000; }
uint32_t to_ms_since_boot(uint64_t time) { return time / 1000; }
bool tud_hid_ready(void) {
    ++readiness_checks;
    return hid_ready;
}
bool tud_hid_report(uint8_t id, const void *report, uint16_t length) {
    assert(id == USB_MOTION_INPUT_ID && length == sizeof(output));
    if (!hid_accepts) return false;
    memcpy(output, report, length);
    ++reports;
    if (publish_during_send) {
        uint8_t next[USB_MOTION_SIZE] = {2};
        usb_motion_publish(publish_during_send, next);
        publish_during_send = 0;
    }
    return true;
}

static bool send(uint8_t *packet, uint16_t size) {
    if (!tx_ready) return false;
    assert(size <= sizeof(sent) && (unsigned)packet[10] + 12 == size);
    assert(memcmp(packet, motion_announcement, 10) == 0);
    memcpy(sent, packet, size);
    sent_size = size;
    ++writes;
    return true;
}

static void feature(uint8_t id, uint8_t number, uint16_t value) {
    assert(sent_size == 27 && sent[14] == 0x42 && sent[17] == id);
    assert(sent[22] == number && sent[23] == (value & 255) && sent[24] == (value >> 8));
}

static void setup(size_t split) {
    static const uint8_t role[] = {1,0,1,0};
    now = writes = reports = 0;
    hid_ready = hid_accepts = tx_ready = true;
    usb_motion_reset();
    head_motion_reset();
    head_motion_role(role);
    head_motion_poll(now, 100, send);
    assert(writes == 0 && usb_motion_rate() == 0);
    usb_motion_set_rate(25);
    assert(usb_motion_rate() == 0);
    usb_motion_set_rate(50);
    head_motion_poll(now, 100, send);
    assert(writes == 1 && sent_size == 16 && sent[13] == 1 && sent[14] == 0x22 && !sent[15]);
    head_motion_receive(motion_announcement, split, now);
    head_motion_receive(motion_announcement + split, sizeof(motion_announcement) - split, now);
    tx_ready = false;
    head_motion_poll(++now, 100, send);
    assert(writes == 1);
    tx_ready = true;
    head_motion_poll(++now, 100, send);
    assert(writes == 2 && sent[13] == 2);
    feature(16, 4, 1);
    head_motion_poll(++now, 100, send);
    assert(writes == 3 && sent[13] == 3);
    feature(16, 1, 20000);
}

static size_t make_report(uint8_t *frame, uint8_t log, uint8_t service, uint8_t timestamp) {
    bool short_report = log == 5 || log == 7;
    size_t len = short_report ? 56 : 58;
    uint8_t body[] = {8,1,16,log,0x1a,(uint8_t)(len + 2),service,0};
    memcpy(frame, motion_announcement, 10);
    frame[10] = (uint8_t)(sizeof(body) + len + (short_report ? 2 : 0));
    frame[11] = 0;
    memcpy(frame + 12, body, sizeof(body));
    uint8_t *rec = frame + 12 + sizeof(body);
    memset(rec, 0, len);
    rec[0] = 1;
    rec[1] = timestamp;
    rec[20] = 0x45;
    rec[26] = 0xb2;
    rec[38] = 0x74;
    rec[44] = 0x6d;
    if (short_report) rec[56] = rec[57] = 0xff;
    else memset(rec + 54, 0xff, 4);
    return 12 + frame[10];
}

static void test_packed_motion_validation(void) {
    uint8_t packet[256], extra[80];
    setup(sizeof(motion_announcement));
    size_t n = make_report(packet, 7, 17, 1);
    packet[n - 2] = 0x48;
    packet[n - 1] = 1;
    head_motion_receive(packet, n, now);
    packet[18] = 16;
    packet[19] = 1;
    head_motion_receive(packet, n, now);
    packet[19] = 0;
    packet[20] = 2;
    head_motion_receive(packet, n, now);

    n = make_report(packet, 3, 16, 1);
    packet[15] = 7; // Type 7 cannot contain the long record.
    head_motion_receive(packet, n, now);
    n = make_report(packet, 7, 16, 2) - 2;
    size_t m = make_report(extra, 7, 16, 3) - 16 - 2;
    memcpy(packet + n, extra + 16, m);
    n += m;
    packet[10] = (uint8_t)(n - 12);
    head_motion_receive(packet, n, now); // Type 7 permits only one packed record.
    usb_motion_task();
    assert(!reports);

    // A type-5 batch may contain foreign services or a longer report. Only
    // the mapped, short sample survives, even when the log type comes last.
    n = make_report(packet, 5, 16, 4) - 2;
    memmove(packet + 14, packet + 16, n - 16);
    n -= 2;
    m = make_report(extra, 5, 17, 5) - 16 - 2;
    memcpy(packet + n, extra + 16, m);
    n += m;
    m = make_report(extra, 3, 16, 6) - 16;
    memcpy(packet + n, extra + 16, m);
    n += m;
    memcpy(packet + n, (const uint8_t[]){16,5,0xff,0xff}, 4);
    n += 4;
    packet[10] = (uint8_t)(n - 12);
    head_motion_receive(packet, n, now);
    usb_motion_task();
    assert(reports == 1 && output[14] == 4 && !output[1]);
}

static void test_packed_motion_and_sequence_wrap(void) {
    uint8_t packet[256], extra[80], descriptor[sizeof(motion_announcement)];
    setup(sizeof(motion_announcement));
    head_motion_poll(now, 30, send);
    feature(16, 1, 33333);
    for (unsigned i = 0; i < 2; ++i) {
        size_t n = make_report(packet, i ? 7 : 5, 16, 1 + i);
        packet[n - 2] = i ? 0x48 : 0x23;
        packet[n - 1] = i ? 1 : 0;
        head_motion_receive(packet, n, now);
        usb_motion_task();
        assert(reports == 1 + i && output[14] == 1 + i && !output[1]);
    }
    uint8_t source = output[6];
    size_t n = make_report(packet, 3, 16, 3);
    size_t m = make_report(extra, 3, 16, 5) - 16;
    memcpy(packet + n, extra + 16, m);
    packet[10] += m;
    n += m;
    extra[21] = 4;
    memcpy(packet + n, extra + 16, m);
    packet[10] += m;
    n += m;
    head_motion_receive(packet, n, now);
    usb_motion_task();
    assert(reports == 3 && output[14] == 5 && output[1]);
    // A malformed trailing field prevents publication of the earlier valid records.
    packet[21] = 6;
    packet[10]++;
    packet[n] = 0x1a;
    head_motion_receive(packet, n + 1, now);
    usb_motion_task();
    assert(reports == 3);

    memcpy(descriptor, motion_announcement, sizeof(descriptor));
    descriptor[13] = 4;
    head_motion_receive(descriptor, sizeof(descriptor), now);
    n = make_report(packet, 3, 16, 7);
    memmove(packet + 15, packet + 14, n - 14);
    packet[10]++;
    packet[13] = 0xff;
    packet[14] = 0x7f;  // 14-bit envelope sequence 16383.
    head_motion_receive(packet, n + 1, now);
    n = make_report(packet, 3, 16, 8);
    packet[13] = 0;
    head_motion_receive(packet, n, now);
    head_motion_receive(motion_announcement, sizeof(descriptor), now);
    n = make_report(packet, 3, 16, 9);
    head_motion_receive(packet, n, now);
    usb_motion_task();
    assert(reports == 4 && output[14] == 9 && output[6] == source);
    // The same descriptor at one without a preceding wrap still starts a new session.
    head_motion_receive(descriptor, sizeof(descriptor), now);
    head_motion_receive(motion_announcement, sizeof(descriptor), now);
    packet[21] = 10;
    head_motion_receive(packet, n, now);
    usb_motion_task();
    assert(reports == 4);
    head_motion_poll(now, 30, send);
    feature(16, 4, 1);
}

static void test_mailbox_idle_and_publish_during_send(void) {
    usb_motion_set_rate(100);
    uint8_t rate;
    uint32_t owner = usb_motion_lease(&rate);
    assert(owner && rate == 100);
    uint32_t reads = absolute_time_reads;
    for (unsigned tick = 0; tick < 2000; ++tick) usb_motion_task();
    assert(readiness_checks == 0 && absolute_time_reads == reads);

    uint8_t first[USB_MOTION_SIZE] = {1};
    usb_motion_publish(owner, first);
    hid_ready = hid_accepts = true;
    publish_during_send = owner;
    usb_motion_task();
    assert(readiness_checks == 1 && reports == 1 && output[0] == 1);
    usb_motion_task();
    assert(readiness_checks == 2 && reports == 2 && output[0] == 2);
    usb_motion_task();
    assert(readiness_checks == 2);

    // An idle lease expires on the next observation even when no USB poll needs it.
    now += 3000;
    usb_motion_task();
    assert(readiness_checks == 2 && !usb_motion_lease(&rate));
}

static void test_late_primary(void) {
    uint8_t frame[160];
    static const uint8_t left[] = {1, 0, 1, 0};
    hid_ready = hid_accepts = tx_ready = true;
    now = writes = reports = 0;
    usb_motion_reset();
    head_motion_reset();
    usb_motion_set_rate(100);
    head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
    head_motion_receive(motion_announcement, sizeof(motion_announcement), now);
    head_motion_poll(++now, HEAD_MOTION_GAME_MAX_HZ, send);
    feature(16, 4, 1);
    head_motion_poll(++now, HEAD_MOTION_GAME_MAX_HZ, send);
    feature(16, 1, 1000000u / HEAD_MOTION_GAME_MAX_HZ);
    head_motion_status_t start = head_motion_status();
    usb_motion_counts_t counts = usb_motion_counts();
    assert(!start.primary && start.service == 16 && start.rate_hz == HEAD_MOTION_GAME_MAX_HZ);

    size_t size = make_report(frame, 5, 16, 1);
    for (unsigned i = 1; i <= 20; ++i) {
        now += 1000;
        usb_motion_set_rate(100);
        head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
        frame[21] = i;
        head_motion_receive(frame, size, now);
        usb_motion_task();
    }
    head_motion_status_t waiting = head_motion_status();
    assert(writes == 3 && !reports && usb_motion_counts().queued == counts.queued);
    assert(waiting.envelopes == start.envelopes + 20 && waiting.poses == start.poses + 20);
    head_motion_role(left);
    head_motion_poll(++now, HEAD_MOTION_GAME_MAX_HZ, send);
    head_motion_receive(frame, size, now); // Duplicate from before the primary was known.
    usb_motion_task();
    assert(writes == 3 && !reports && head_motion_status().poses == waiting.poses);
    frame[21]++;
    head_motion_receive(frame, size, now);
    hid_ready = false;
    usb_motion_task();
    assert(usb_motion_counts().queued == counts.queued + 1 && usb_motion_counts().submitted == counts.submitted);
    hid_ready = true;
    usb_motion_task();
    assert(reports == 1 && output[2] == 1 && output[14] == 21);
    assert(head_motion_status().generation != start.generation && head_motion_status().primary == 1);
    assert(usb_motion_counts().submitted == counts.submitted + 1 && usb_motion_counts().completed == counts.completed);
    usb_motion_completed();
    assert(usb_motion_counts().completed == counts.completed + 1);

    // Interleaving the first role with the fragmented descriptor also needs only one discovery.
    head_motion_reset();
    head_motion_poll(++now, 100, send);
    assert(writes == 4);
    head_motion_receive(motion_announcement, 25, now);
    head_motion_role(left);
    head_motion_receive(motion_announcement + 25, sizeof(motion_announcement) - 25, now);
    head_motion_poll(++now, 100, send);
    feature(16, 4, 1);
    assert(writes == 5);
}

static void test_rejected_motion_shapes(void) {
    uint8_t frame[160];
    setup(sizeof(motion_announcement));
    head_motion_parse_stats_t start = head_motion_parse_stats();
    size_t n = make_report(frame, 3, 17, 1);
    head_motion_receive(frame, n, now);
    head_motion_parse_stats_t s = head_motion_parse_stats();
    assert(s.reason == MOTION_SERVICE && s.shape.field == 3 && s.shape.log == 3);
    assert(s.shape.body_bytes == n - 12 && s.shape.record_bytes == 58 && s.shape.service == 17);
    assert(s.shape.flags == 0 && s.shape.report == 1 && s.generation == head_motion_status().generation);
    frame[18] = 16;
    frame[19] = 2;
    head_motion_receive(frame, n, now);
    s = head_motion_parse_stats();
    assert(s.reason == MOTION_LAYOUT && s.shape.flags == 2);
    frame[19] = 0;
    frame[21] = 0;
    head_motion_receive(frame, n, now);
    frame[21] = 1;
    head_motion_receive(frame, n, now);
    head_motion_receive(frame, n, now);
    frame[15] = 9;
    head_motion_receive(frame, n, now);
    frame[15] = 3;
    frame[10]++;
    frame[n] = 0x1a; // Malformed trailing field after a well-formed record.
    head_motion_receive(frame, n + 1, now);
    // A control acknowledgement arriving between the last rejection and a status read.
    memcpy(frame + 12, (uint8_t[]){8,1,16,3,0x4a,2,8,16}, 8);
    frame[10] = 8;
    head_motion_receive(frame, 20, now);
    s = head_motion_parse_stats();
    assert(s.reason == MOTION_WIRE && s.shape.service == 16 && s.shape.report == 1);
    assert(s.shape.log == 3 && s.shape.field == 3 && s.control_field == 9);
    for (unsigned i = 0; i < MOTION_ACCEPTED; ++i)
        assert(s.count[i] == start.count[i] + (i != MOTION_INACTIVE));
    usb_motion_task();
    assert(reports == 1 && output[14] == 1);
}

static void test_long_report_without_device_time(void) {
    uint8_t frame[160], other[80];
    setup(sizeof(motion_announcement));
    size_t n = make_report(frame, 1, 16, 0);
    // Two-byte envelope sequence, 58-byte record. Pose fields and the rolling
    // sensor counter alone must not qualify a sample after a host handoff.
    memmove(frame + 15, frame + 14, n - 14);
    frame[13] = 0x80;
    frame[14] = 1;
    frame[10]++;
    n++;
    assert(frame[10] == 67);
    uint8_t *record = frame + 21;
    uint32_t invalid = head_motion_parse_stats().count[MOTION_TIME];
    head_motion_clock_stats_t baseline = head_motion_clock_stats();
    memset(record + 12, 0, 46); // All vectors zero, real-looking counter and inner clock.
    record[12] = 100;
    record[54] = record[55] = 0xff;
    head_motion_receive(frame, n, now);
    record[8] = 0x80;
    record[54] = record[55] = 0; // 16-bit counter rolls over while the inner clock advances.
    record[12] = 110;
    record[20] = 1;
    head_motion_receive(frame, n, now);
    head_motion_clock_stats_t clocks = head_motion_clock_stats();
    assert(clocks.pairs == baseline.pairs + 1 && clocks.both_forward == baseline.both_forward + 1);
    assert(clocks.counter_valid && clocks.inner_valid && clocks.vectors == 1 && clocks.time_kind == 2);
    memset(record + 1, 0xff, 8);
    record[54]++;
    head_motion_receive(frame, n, now);
    clocks = head_motion_clock_stats();
    assert(clocks.zero_time == baseline.zero_time + 1 && clocks.high_time == baseline.high_time + 2);
    assert(clocks.zero_vectors == baseline.zero_vectors + 1 && clocks.time_kind == 3);
    assert(clocks.counter_forward == baseline.counter_forward + 2 && clocks.inner_forward == baseline.inner_forward + 1);
    // A generation change prevents comparing these counters with a previous mounting context.
    head_motion_role((const uint8_t[]){1,0,1,1});
    head_motion_receive(frame, n, now);
    assert(head_motion_clock_stats().pairs == clocks.pairs);
    usb_motion_task();
    assert(!reports && head_motion_parse_stats().count[MOTION_TIME] == invalid + 4);

    // One bad candidate cannot hide a valid later record in the same envelope.
    size_t m = make_report(other, 1, 16, 1) - 16;
    memcpy(frame + n, other + 16, m);
    frame[10] += m;
    head_motion_receive(frame, n + m, now);
    usb_motion_task();
    assert(reports == 1 && output[14] == 1);
    // Reversing the ordering must still select the fresh positive device time.
    memset(record + 1, 0, 8);
    record[1] = 2;
    memset(frame + n + 5, 0xff, 8);
    head_motion_receive(frame, n + m, now);
    usb_motion_task();
    assert(reports == 2 && output[14] == 2);
}

static void test_owned_motion_return(void) {
    uint8_t packet[96];
    setup(sizeof(motion_announcement));
    size_t n = make_report(packet, 1, 16, 110);
    head_motion_receive(packet, n, now);
    usb_motion_task();
    assert(reports == 1);
    head_motion_yield();
    const unsigned before = writes;
    for (unsigned i = 0; i < 10; ++i) {
        head_motion_poll(++now, 0, send);
        assert(!head_motion_receive(packet, n, now));
    }
    assert(writes == before);
    const uint8_t cap = HEAD_MOTION_GAME_MAX_HZ;
    head_motion_poll(++now, cap, send);
    assert(writes == before + 1 && sent[14] == 0x22);
    head_motion_receive(motion_announcement, sizeof(motion_announcement), now);
    tx_ready = false;
    head_motion_poll(++now, cap, send);
    assert(writes == before + 1);
    tx_ready = true;
    head_motion_poll(++now, cap, send);
    feature(16, 4, 10);
    head_motion_poll(++now, cap, send);
    feature(16, 1, 0);
    head_motion_poll(++now, cap, send);
    feature(16, 4, 1);
    head_motion_poll(++now, cap, send);
    feature(16, 1, 1000000u / cap);
    n = make_report(packet, 1, 16, 0);
    for (unsigned i = 1; i <= 700; ++i) {
        now += 20;
        if (i % 50 == 0) usb_motion_set_rate(50);
        head_motion_receive(packet, n, now);
        head_motion_poll(now, cap, send);
        usb_motion_task();
    }
    // One restart was allowed. A stream still reporting a bad clock kept its mapping.
    assert(writes == before + 9 && reports == 1);
    n = make_report(packet, 1, 16, 1);
    head_motion_receive(packet, n, ++now);
    usb_motion_task();
    assert(reports == 2 && output[14] == 1 && output[2] == 1);
    // Yield again between the two stop writes: the other owner gets no stale command.
    head_motion_yield();
    head_motion_poll(++now, cap, send);
    head_motion_receive(motion_announcement, sizeof(motion_announcement), now);
    head_motion_poll(++now, cap, send);
    feature(16, 4, 10);
    head_motion_yield();
    unsigned interrupted = writes;
    head_motion_poll(++now, 0, send);
    assert(writes == interrupted);
}

int main(void) {
    test_mailbox_idle_and_publish_during_send();
    test_late_primary();
    test_rejected_motion_shapes();
    test_long_report_without_device_time();
    test_packed_motion_validation();
    test_packed_motion_and_sequence_wrap();
    for (size_t split = 0; split <= sizeof(motion_announcement); ++split) setup(split);
    uint8_t frame[160];
    size_t length = make_report(frame, 5, 14, 1);
    realtime_metric_t work = head_motion_receive_work();
    const uint8_t unrelated[] = {4, 0, 4, 0, 7, 0};
    assert(!head_motion_receive(unrelated, sizeof(unrelated), now));
    assert(head_motion_receive_work().count == work.count);
    assert(head_motion_receive(frame, length, now));
    realtime_metric_t after = head_motion_receive_work();
    assert(after.count == work.count + 1 && after.total_us == work.total_us + 1 && after.max_us == 1);
    usb_motion_task();
    assert(reports == 0);
    length = make_report(frame, 5, 16, 1);
    frame[10]--;
    head_motion_receive(frame, length - 1, now);
    usb_motion_task();
    assert(reports == 0);
    frame[10]++;
    for (size_t split = 0; split <= length; ++split) {
        frame[21] = split + 1;
        head_motion_receive(frame, split, now);
        usb_motion_task();
        assert(reports == split + (split == length));
        head_motion_receive(frame + split, length - split, now);
        usb_motion_task();
        assert(reports == split + 1 && output[0] == 1 && !output[1] && output[2] == 1);
    }
    assert(output[14] == length + 1 && output[26] == 0x45 && output[32] == 0xb2 &&
           output[38] == 0x74 && output[44] == 0x6d);
    uint8_t old_generation = output[6];
    uint32_t before = reports;
    size_t first = make_report(frame, 3, 16, 90);
    size_t second = make_report(frame + first, 3, 16, 91);
    hid_ready = false;
    head_motion_receive(frame, first + second, now);
    usb_motion_task();
    assert(reports == before);
    hid_ready = true;
    usb_motion_task();
    assert(reports == ++before && output[1] == 1 && output[14] == 91 && output[25] == 0xff);

    frame[21] = 92;
    head_motion_receive(frame, first, now);
    now += 101;
    usb_motion_task();
    assert(reports == before);
    frame[21] = 93;
    head_motion_receive(frame, first, now);
    head_motion_role((const uint8_t[]){2,0,1,0});
    usb_motion_task();
    assert(reports == before);
    head_motion_poll(now, 100, send);
    assert(writes == 4 && sent[14] == 0x22);
    head_motion_receive(motion_announcement, sizeof(motion_announcement), now);
    head_motion_poll(now, 100, send);
    head_motion_poll(now, 100, send);
    feature(16, 1, 20000);
    frame[21] = 1;
    head_motion_receive(frame, first, now);
    usb_motion_task();
    assert(reports == ++before && output[2] == 2 && output[6] != old_generation && output[14] == 1);
    frame[21] = 2;
    head_motion_receive(frame, first, now);
    frame[21] = 3;
    frame[first] = 16;
    frame[first + 1] = 3;
    frame[10] += 2;
    head_motion_receive(frame, first + 2, now);
    usb_motion_task();
    assert(reports == ++before && output[14] == 2);
    frame[10] -= 2;
    head_motion_receive(frame, first, now);
    now = 2999;
    uint8_t rate;
    uint32_t lease = usb_motion_lease(&rate);
    usb_motion_set_rate(50);
    assert(usb_motion_lease(&rate) == lease && rate == 50);
    now += 3000;
    usb_motion_task();
    assert(!usb_motion_rate() && reports == before);
    head_motion_poll(now, 100, send);
    feature(16, 4, 10);
    head_motion_poll(now, 100, send);
    feature(16, 1, 0);

    setup(sizeof(motion_announcement));
    usb_motion_set_rate(100);
    assert(usb_motion_rate() == 100);
    head_motion_poll(now, 100, send);
    feature(16, 4, 10);
    head_motion_poll(now, 100, send);
    feature(16, 1, 0);
    head_motion_poll(now, 100, send);
    feature(16, 4, 1);
    head_motion_poll(now, 100, send);
    feature(16, 1, 10000);
    length = make_report(frame, 3, 16, 1);
    for (unsigned i = 1; i <= 100; ++i) {
        now += 10;
        frame[21] = i;
        head_motion_poll(now, 100, send);
        head_motion_receive(frame, length, now);
        usb_motion_task();
        assert(reports == i && output[14] == i);
    }
    now += 10;
    frame[21] = 101;
    hid_accepts = false;
    head_motion_receive(frame, length, now);
    usb_motion_task();
    assert(reports == 100);
    hid_accepts = true;
    usb_motion_task();
    assert(reports == 101 && output[14] == 101);
    uint8_t stable_generation = output[6];
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    assert(HEAD_MOTION_GAME_MAX_HZ == 50);
#else
    assert(HEAD_MOTION_GAME_MAX_HZ == 30);
#endif
    const unsigned game_interval = 1000000u / HEAD_MOTION_GAME_MAX_HZ;
    tx_ready = false;
    before = writes;
    head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
    assert(writes == before);
    tx_ready = true;
    head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
    feature(16, 1, game_interval);
    assert(writes == before + 1 && usb_motion_rate() == 100);
    for (unsigned i = 102; i < 102 + HEAD_MOTION_GAME_MAX_HZ; ++i) {
        now += game_interval / 1000;
        frame[21] = i;
        head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
        head_motion_receive(frame, length, now);
        usb_motion_task();
        assert(reports == i && output[14] == i && output[6] == stable_generation);
    }
    uint32_t after_game_reports = reports;
    assert(writes == before + 1);
    head_motion_poll(now, 100, send);
    feature(16, 1, 10000);
    assert(writes == before + 2);
    usb_motion_set_rate(100);
    now += 2500;
    usb_motion_set_rate(100);
    now += 500;
    head_motion_poll(now, 100, send);
    feature(16, 4, 10);
    head_motion_poll(++now, 100, send);
    feature(16, 1, 0);
    head_motion_poll(++now, 100, send);
    feature(16, 4, 1);
    head_motion_poll(++now, 100, send);
    feature(16, 1, 10000);
    now += 2000;
    usb_motion_set_rate(100);
    now += 1000;
    head_motion_poll(now, 100, send);
    feature(16, 4, 10);
    head_motion_poll(++now, 100, send);
    feature(16, 1, 0);
    // If the first restart produced no samples, discover the service again.
    head_motion_poll(++now, HEAD_MOTION_GAME_MAX_HZ, send);
    assert(sent_size == 16 && sent[14] == 0x22);
    before = writes;
    for (unsigned second = 1; second <= 12; ++second) {
        now += 1000;
        usb_motion_set_rate(100);
        head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
        assert(writes == before + (second >= 1) + (second >= 2) + (second == 12));
    }
    uint8_t moved[sizeof(motion_announcement)];
    memcpy(moved, motion_announcement, sizeof(moved));
    moved[20] = 17;
    head_motion_receive(moved, sizeof(moved), now);
    head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
    feature(17, 4, 1);
    head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
    feature(17, 1, game_interval);
    // The USB freshness window starts at publication; BTstack owns the report clock.
    uint32_t bt_now = now + 1234;
    length = make_report(frame, 3, 17, 1);
    head_motion_receive(frame, length, bt_now);
    usb_motion_task();
    assert(reports == after_game_reports + 1 && output[14] == 1 && output[6] != stable_generation);
    // A healthy stream restores the fast restart allowance even after another dropout.
    for (unsigned stall = 0; stall < 2; ++stall) {
        now += 2000;
        usb_motion_set_rate(100);
        now += 1000;
        bt_now += 3000;
        head_motion_poll(bt_now, HEAD_MOTION_GAME_MAX_HZ, send);
        feature(17, 4, 10);
        head_motion_poll(bt_now, HEAD_MOTION_GAME_MAX_HZ, send);
        feature(17, 1, 0);
        head_motion_poll(bt_now, HEAD_MOTION_GAME_MAX_HZ, send);
        feature(17, 4, 1);
        head_motion_poll(bt_now, HEAD_MOTION_GAME_MAX_HZ, send);
        feature(17, 1, game_interval);
        head_motion_receive(frame, length, bt_now);
        usb_motion_task();
        assert(reports == after_game_reports + 2 + stall);
    }
    // A lower host request still wins after a lease change in either build.
    usb_motion_set_rate(30);
    for (unsigned i = 0; i < 4; ++i) head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
    feature(17, 1, 33333);
    test_owned_motion_return();
}
