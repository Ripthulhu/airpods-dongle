// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <string.h>

#include "../src/btstack/head_motion.h"
#include "../src/tinyusb/motion_usb.h"
#include "head_motion_announcement.inc"
#include "heart_rate_announcement.inc"

static uint32_t now, writes, reports;
static uint32_t readiness_checks, absolute_time_reads, parser_clock, publish_during_send;
static bool hid_ready, hid_accepts, tx_ready;
static bool audio_available = true, owned = true;
static uint32_t capture;
bool aacp_audio_owned(void) { return owned; }
bool usb_audio_available(void) { return audio_available; }
bool usb_mic_requested(void) { return capture & 1u; }
uint32_t usb_mic_request_generation(void) { return capture; }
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

static void test_log_five_pair(void) {
    uint8_t packet[160];
    setup(sizeof(motion_announcement));
    size_t n = make_report(packet, 5, 16, 2) - 2;
    memcpy(packet + n, packet + 16, 60);
    packet[n + 5] = 3;
    packet[n + 60] = 0x48; // Shared 9B47 trailer can look like a protobuf field.
    packet[n + 61] = 1;
    packet[10] += 60;
    const uint8_t invalid[][2] = {
        {15, 7}, {21, 0}, {n + 2, 17}, {n + 3, 1}, {n + 4, 2},
        {n + 5, 1}, {n + 5, 2}, {n + 12, 0x80},
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        uint8_t *p = packet + invalid[i][0], saved = *p;
        *p = invalid[i][1];
        head_motion_receive(packet, n + 62, now);
        usb_motion_task();
        assert(!reports);
        *p = saved;
    }
    head_motion_receive(packet, n + 3, now);
    head_motion_receive(packet + n + 3, 59, now);
    usb_motion_task();
    assert(reports == 1 && output[14] == 3 && !output[1]);
}

static void test_service_retirement(void) {
    uint8_t packet[sizeof(motion_announcement) + 4];
    setup(sizeof(motion_announcement));
    size_t n = make_report(packet, 3, 16, 1);
    head_motion_receive(packet, n, now);
    uint32_t generation = head_motion_status().generation;
    uint8_t change[] = {4,0,4,0,0x17,0,0,0,0x10,0,10,0,8,1,16,3,0x32,2,8,16,0x30,1};
    head_motion_receive(change, sizeof(change), now); // Mixed wire types invalidate the batch.
    change[10] = 8;
    change[19] = 17;
    head_motion_receive(change, 20, now);
    change[19] = 16;
    change[15] = 7;
    head_motion_receive(change, 20, now);
    assert(head_motion_status().generation == generation && head_motion_status().rate_hz == 50);
    change[15] = 1;
    head_motion_receive(change, 20, now);
    usb_motion_task();
    assert(!reports && !head_motion_status().service && !head_motion_status().rate_hz);
    assert(head_motion_status().generation != generation && head_motion_status().primary == 1);
    head_motion_poll(++now, 100, send);
    assert(writes == 4 && sent[14] == 0x22); // Discover, never send a stop to the retired ID.
    head_motion_receive(motion_announcement, sizeof(motion_announcement), now);
    head_motion_poll(++now, 100, send);
    head_motion_poll(++now, 100, send);
    feature(16, 1, 20000);

    // A replacement and a withdrawal can arrive in one catalog.
    memcpy(packet, motion_announcement, sizeof(motion_announcement));
    packet[20] = 17;
    packet[10] = (uint8_t)(sizeof(packet) - 12);
    packet[11] = (sizeof(packet) - 12) >> 8;
    memcpy(packet + sizeof(motion_announcement), change + 16, 4);
    head_motion_receive(packet, sizeof(packet), now);
    head_motion_poll(++now, 100, send);
    feature(17, 4, 1);
    head_motion_poll(++now, 100, send);
    feature(17, 1, 20000);
    usb_motion_reset();
    head_motion_poll(++now, 100, send);
    feature(17, 4, 10);
    change[19] = 17;
    change[15] = 3;
    head_motion_receive(change, 20, now);
    uint32_t before = writes;
    head_motion_poll(++now, 100, send);
    assert(writes == before && !head_motion_status().service);

    // A replacement arriving during shutdown cannot be reused after a gap in reception.
    setup(sizeof(motion_announcement));
    usb_motion_reset();
    head_motion_poll(++now, 100, send);
    head_motion_receive(packet, sizeof(packet), now);
    assert(!head_motion_status().service);
    usb_motion_set_rate(50);
    head_motion_poll(++now, 100, send);
    assert(sent[14] == 0x22);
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
    n = make_report(packet, 9, 16, 8);
    head_motion_receive(packet, n, now); // Rejected envelopes cannot consume the wrap.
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

static void test_mailbox_capture_boundary(void) {
    uint8_t frame[80];
    setup(sizeof(motion_announcement));
    for (unsigned i = 0; i < 4; ++i) {
        size_t n = make_report(frame, 3, 16, i + 1);
        head_motion_receive(frame, n, now);
        // The USB tick can run before the Bluetooth side sees a new route.
        if (i == 0) capture += 2; // Open and close while HID was busy.
        if (i == 1) ++capture;
        if (i == 2) owned = false;
        if (i == 3) audio_available = false;
        usb_motion_task();
        if (usb_mic_requested()) ++capture;
        owned = audio_available = true;
        usb_motion_task();
        assert(!reports && usb_motion_rate() == 50);
    }
    size_t n = make_report(frame, 3, 16, 5);
    head_motion_receive(frame, n, now);
    usb_motion_task();
    assert(reports == 1 && output[14] == 5);
}

static unsigned role_attempts;
static bool refresh_role(void) {
    ++role_attempts;
    return tx_ready;
}

static void test_late_primary(bool busy) {
    uint8_t frame[160];
    static const uint8_t left[] = {1, 0, 1, 0};
    hid_ready = hid_accepts = tx_ready = true;
    writes = reports = role_attempts = 0;
    now = busy ? UINT32_MAX-2100u : 0;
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
    unsigned refreshes = 0;
    for (unsigned i = 1; i <= 20; ++i) {
        now += 1000;
        usb_motion_set_rate(100);
        head_motion_poll(now, HEAD_MOTION_GAME_MAX_HZ, send);
        frame[21] = i;
        head_motion_receive(frame, size, now);
        // Refuse the first send in each slot locally. Even across wrap,
        // neither refusal can consume the two actual subscription writes.
        tx_ready = !(busy && (i == 2 || i == 7));
        bool refresh = head_motion_retry_role(now, refresh_role);
        assert(refresh == (busy ? (i == 3 || i == 8) : (i == 2 || i == 6)));
        if (refresh) ++refreshes;
        unsigned attempts = role_attempts;
        tx_ready = true;
        assert(!head_motion_retry_role(now, refresh_role));
        assert(!head_motion_retry_role(now+249u, refresh_role));
        assert(role_attempts == attempts);
        usb_motion_task();
    }
    head_motion_status_t waiting = head_motion_status();
    assert(writes == 3 && !reports && usb_motion_counts().queued == counts.queued);
    assert(waiting.envelopes == start.envelopes + 20 && waiting.poses == start.poses + 20);
    assert(waiting.withheld == start.withheld + 20 && refreshes == 2);
    assert(role_attempts == (busy ? 4u : 2u));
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
    uint32_t generation = head_motion_status().generation;
    head_motion_role((const uint8_t[]){0,0,0,0});
    head_motion_role((const uint8_t[]){3,0,1,1});
    assert(head_motion_status().primary == 1 && head_motion_status().generation == generation);
    frame[21]++;
    head_motion_receive(frame, size, now);
    usb_motion_task();
    assert(reports == 2 && output[2] == 1 && head_motion_status().withheld == waiting.withheld);

    // The advertised value is independent of the requested and applied rate.
    uint8_t body[] = {1,1,0,25,0};
    assert(!head_motion_status().advertised_valid);
    head_motion_advertised(body, 4);
    assert(head_motion_status().advertised_valid && head_motion_status().advertised == 25);
    body[3] = 50;
    head_motion_advertised(body, 5);
    head_motion_advertised(body, 3);
    head_motion_advertised((const uint8_t[]){2,1,0,50}, 4);
    head_motion_advertised((const uint8_t[]){1,1,1,50}, 4);
    assert(head_motion_status().advertised == 25);
    head_motion_advertised(body, 4);
    assert(head_motion_status().advertised == 50 && head_motion_status().generation == generation);
    assert(head_motion_status().rate_hz == HEAD_MOTION_GAME_MAX_HZ && writes == 3);

    // Interleaving the first role with the fragmented descriptor also needs only one discovery.
    head_motion_reset();
    assert(!head_motion_status().advertised_valid && !head_motion_status().primary);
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

static void timed_pose(uint64_t timestamp, bool placeholder) {
    uint8_t frame[96];
    size_t n = make_report(frame, 3, 16, 1);
    for (unsigned i = 0; i < 8; ++i) frame[21 + i] = (uint8_t)(timestamp >> (8 * i));
    if (placeholder) memset(frame + 40, 0, 6);
    head_motion_receive(frame, n, now);
    usb_motion_task();
}

static void test_running_rate_boundary(void) {
    const uint64_t ms = 1000000, previous = 22000 * ms;
    for (unsigned wrap = 0; wrap < 2; ++wrap) {
        setup(sizeof(motion_announcement));
        if (wrap) { now = UINT32_MAX - 25; usb_motion_set_rate(50); head_motion_poll(now, 100, send); }
        if (wrap) { // Moving the clock forward expired the first USB lease.
            for (unsigned i = 0; i < 3; ++i) head_motion_poll(++now, 100, send);
        }
        timed_pose(previous, false);
        uint32_t generation = head_motion_status().generation;
        assert(reports == 1);
        hid_ready = false;
        timed_pose(previous + 20 * ms, false);
        tx_ready = false;
        head_motion_poll(++now, 30, send);
        hid_ready = true;
        usb_motion_task();
        assert(reports == 2); // No accepted change yet.
        hid_ready = false;
        timed_pose(previous + 40 * ms, false);
        uint8_t frame[96];
        size_t n = make_report(frame, 3, 16, 1);
        head_motion_receive(frame, n - 4, now);
        tx_ready = true;
        head_motion_poll(++now, 30, send);
        hid_ready = true;
        assert(!head_motion_receive(frame + n - 4, 4, now));
        usb_motion_task();
        assert(reports == 2);

        now += 10;
        timed_pose(10 * ms, true);
        timed_pose(20 * ms, false);
        timed_pose(20 * ms, false);
        assert(reports == 2 && head_motion_status().generation == generation);
        now += 33;
        timed_pose(53 * ms, false);
        assert(reports == 3 && head_motion_status().generation == generation + 1);
        timed_pose(previous + 60 * ms, false); // Old clock tail cannot poison the new run.
        now += 33;
        timed_pose(86 * ms, false);
        assert(reports == 4 && head_motion_status().generation == generation + 1);
        now += 400;
        timed_pose(490 * ms, false);
        timed_pose(20 * ms, false);
        timed_pose(53 * ms, false);
        assert(reports == 5 && head_motion_status().generation == generation + 1);
    }

    setup(sizeof(motion_announcement));
    timed_pose(previous, false);
    uint32_t generation = head_motion_status().generation;
    head_motion_poll(++now, 30, send);
    timed_pose(20 * ms, false); // One delayed record, followed by continuous motion.
    timed_pose(previous + 30 * ms, false);
    timed_pose(50 * ms, false);
    timed_pose(previous + 60 * ms, false);
    assert(reports == 3 && head_motion_status().generation == generation);
}

static void test_delayed_clock_reset(void) {
    const uint64_t ms = 1000000, previous = 22000 * ms;
    const unsigned delays[] = {20, 230, 260, 1000};
    for (unsigned i = 0; i < sizeof(delays) / sizeof(*delays); ++i) {
        setup(sizeof(motion_announcement));
        usb_motion_set_rate(100);
        for (unsigned n = 0; n < 4; ++n) head_motion_poll(++now, 100, send);
        assert(head_motion_status().rate_hz == 100);
        timed_pose(previous, false);
        uint32_t generation = head_motion_status().generation;
        head_motion_poll(++now, 50, send);
        assert(head_motion_status().rate_hz == 50);
        now += delays[i];
        timed_pose(20 * ms, false);
        assert(reports == 1);
        now += 20;
        timed_pose(40 * ms, false);
        assert(reports == 2 && head_motion_status().generation == generation + 1);
        now += 220;
        timed_pose(previous + 10 * ms, false);
        assert(reports == 2);
        timed_pose(260 * ms, false);
        assert(reports == 3 && head_motion_status().generation == generation + 1);
    }
    // A trailing old-clock packet can be the first report after a slow switch.
    setup(sizeof(motion_announcement));
    timed_pose(previous, false);
    uint32_t before = head_motion_status().generation;
    head_motion_poll(++now, 30, send);
    now += 260;
    timed_pose(previous + 10 * ms, false);
    assert(reports == 1);
    timed_pose(20 * ms, false);
    now += 33;
    timed_pose(53 * ms, false);
    assert(reports == 2 && head_motion_status().generation == before + 1);

    // One timely old report, then the new pair straddles the confirmation window.
    setup(sizeof(motion_announcement));
    timed_pose(previous, false);
    before = head_motion_status().generation;
    head_motion_poll(++now, 30, send);
    timed_pose(previous + 10 * ms, false);
    now += 240;
    timed_pose(20 * ms, false);
    now += 33;
    timed_pose(53 * ms, false);
    assert(reports == 3 && head_motion_status().generation == before + 1);

    // A pair split by a long stall cannot confirm the reset.
    setup(sizeof(motion_announcement));
    timed_pose(previous, false);
    uint32_t generation = head_motion_status().generation;
    head_motion_poll(++now, 30, send);
    timed_pose(20 * ms, false);
    now += 400;
    timed_pose(53 * ms, false);
    assert(reports == 1 && head_motion_status().generation == generation);
    timed_pose(previous + 410 * ms, false);
    assert(reports == 2 && head_motion_status().generation == generation);
    now += 300;
    timed_pose(60 * ms, false);
    now += 33;
    timed_pose(93 * ms, false);
    timed_pose(previous + 743 * ms, false);
    assert(reports == 3 && head_motion_status().generation == generation);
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

static const uint8_t heart_packet[40] = {
    4,0,4,0,0x17,0,0,0,0x10,0,28,0,8,4,16,1,0x3a,22,8,20,0x1a,18,1,72,160,[37]=0x10
};

static void check_heart(uint32_t expected, uint32_t when, uint8_t value) {
    uint32_t sequence, received;
    uint8_t bpm;
    assert(heart_rate_sample(&sequence, &received, &bpm) == (expected != 0));
    assert(sequence == expected && received == when && bpm == value);
}

static void test_heart_activation(void) {
    setup(sizeof(motion_announcement));
    assert(!heart_rate_begin());
    usb_motion_reset();
    head_motion_poll(++now, 100, send);
    assert(!heart_rate_begin()); // Motion stop still in flight.
    head_motion_poll(++now, 100, send);
    head_motion_reset();
    assert(!head_motion_receive(heart_announcement, sizeof(heart_announcement), now));
    assert(!heart_rate_discover(send) && !heart_rate_command(true, send));
    usb_motion_set_rate(50);
    assert(!heart_rate_begin());
    usb_motion_reset();
    assert(heart_rate_begin() && !heart_rate_begin());
    assert(heart_rate_discover(send) && sent_size == 16 && sent[13] == 1 && sent[14] == 0x22);
    uint32_t envelopes = head_motion_status().envelopes;
    assert(head_motion_receive(heart_packet, sizeof(heart_packet), now));
    check_heart(0, 0, 0);

    uint8_t catalog[sizeof(heart_announcement)];
    memcpy(catalog, heart_announcement, sizeof(catalog));
    // Unknown name/key, vendor, maximum, HID layout and non-live log cannot bind.
    const unsigned changed[] = {36, 60, 92, 124, 160, 285, 15};
    for (unsigned i = 0; i < sizeof(changed) / sizeof(*changed); ++i) {
        catalog[changed[i]] ^= 1;
        assert(head_motion_receive(catalog, sizeof(catalog), now));
        assert(!heart_rate_bound() && !heart_rate_command(true, send));
        catalog[changed[i]] ^= 1;
    }
    assert(head_motion_receive(catalog, 127, now) && !heart_rate_bound());
    assert(head_motion_receive(catalog + 127, sizeof(catalog) - 127, now));
    assert(heart_rate_bound() && !heart_rate_discover(send));
    tx_ready = false;
    assert(!heart_rate_command(true, send));
    assert(head_motion_receive(heart_packet, sizeof(heart_packet), now));
    check_heart(0, 0, 0);
    assert(head_motion_receive(heart_packet, 25, now));
    tx_ready = true;
    assert(!heart_rate_command(true, send));
    assert(head_motion_receive(heart_packet + 25, sizeof(heart_packet) - 25, now));
    assert(heart_rate_command(true, send) && !heart_rate_command(true, send));
    const uint8_t start[] = {8,2,16,2,0x42,11,8,84,16,2,0x1a,5,1,0x40,0x42,0x0f,0};
    assert(sent_size == 29 && !memcmp(sent + 12, start, sizeof(start)));
    check_heart(0, 0, 0);

    uint8_t sample[sizeof(heart_packet)];
    memcpy(sample, heart_packet, sizeof(sample));
    const uint8_t invalid[][2] = {
        {13,0}, {15,2}, {15,5}, {16,0x42}, {16,0x4a}, {19,84}, {19,19}, {21,17},
        {22,2}, {23,29}, {23,221}, {24,127}, {37,0}, {38,1}, {39,1}
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        unsigned offset = invalid[i][0];
        sample[offset] = invalid[i][1];
        assert(head_motion_receive(sample, sizeof(sample), ++now));
        check_heart(0, 0, 0);
        sample[offset] = heart_packet[offset];
    }
    const uint8_t tails[][3] = {
        {0x10,0,0}, {0x10,0,0x80}, {0x20,0,0}, {0x20,0x80,0}, {0x20,2,0x80}, {0x20,0x82,0x80}
    };
    for (unsigned i = 0; i <= sizeof(sample); ++i) {
        sample[13]++;
        sample[15] = i % 2 ? 1 : 3;
        sample[23] = i % 2 ? 30 : 220;
        sample[24] = 128;
        memcpy(sample + 37, tails[i % 6], 3);
        head_motion_receive(sample, i, ++now);
        head_motion_receive(sample + i, sizeof(sample) - i, now);
        check_heart(i + 1, now, sample[23]);
        head_motion_receive(sample, sizeof(sample), ++now);
        check_heart(i + 1, now - 1, sample[23]); // Duplicate cannot refresh age.
        if (i) {
            sample[13]--;
            head_motion_receive(sample, sizeof(sample), now);
            check_heart(i + 1, now - 1, sample[23]); // An older frame arrived late.
            sample[13]++;
        }
    }
    assert(head_motion_status().envelopes == envelopes && !reports);
    heart_rate_end();
    assert(!heart_rate_armed() && !heart_rate_bound());
    check_heart(0, 0, 0);
    assert(heart_rate_command(false, send));
    assert(sent_size == 29 && sent[13] == 3 && !memcmp(sent + 14, start + 2, 11));
    assert(!sent[25] && !sent[26] && !sent[27] && !sent[28]);
}

static void test_heart_retirement(void) {
    uint8_t withdrawal[] = {4,0,4,0,0x17,0,0,0,0x10,0,8,0,8,5,16,3,0x32,2,8,19};
    uint8_t catalog[sizeof(heart_announcement)];
    for (unsigned i = 0; i < 8; ++i) {
        head_motion_reset();
        head_motion_role((const uint8_t[]){1,0,1,0});
        assert(heart_rate_begin());
        memcpy(catalog, heart_announcement, sizeof(catalog));
        assert(head_motion_receive(catalog, sizeof(catalog), now));
        if (i == 7) {
            withdrawal[19] = 20;
            assert(head_motion_receive(withdrawal, 18, now));
            assert(!heart_rate_command(true, send));
            assert(head_motion_receive(withdrawal + 18, 2, now));
            assert(!heart_rate_armed() && !heart_rate_command(true, send));
            break;
        }
        assert(heart_rate_command(true, send));
        assert(head_motion_receive(heart_packet, sizeof(heart_packet), now));
        withdrawal[19] = 19;
        assert(head_motion_receive(withdrawal, sizeof(withdrawal), now));
        check_heart(1, now, 72);
        switch (i) {
            case 0:
                withdrawal[19] = 20;
                head_motion_receive(withdrawal, sizeof(withdrawal), now);
                break;
            case 1: case 2: case 3:
                catalog[i == 1 ? 20 : i == 2 ? 160 : 13] ^= 2; // Remap, replacement, restart.
                head_motion_receive(catalog, sizeof(catalog), now);
                break;
            case 4: head_motion_role((const uint8_t[]){2,0,1,0}); break;
            case 5: head_motion_pause(); break;
            case 6: head_motion_yield(); break;
        }
        assert(!heart_rate_armed() && !heart_rate_bound());
        assert(!head_motion_receive(heart_packet, sizeof(heart_packet), ++now));
        check_heart(0, 0, 0);
    }
}

static void test_heart_rollover(void) {
    uint8_t catalog[sizeof(heart_announcement)], before[sizeof(heart_packet) + 1];
    memcpy(catalog, heart_announcement, sizeof(catalog));
    memcpy(catalog + 36, "AccessoryService", 16);
    catalog[20] = 27;
    assert(heart_rate_begin());
    assert(head_motion_receive(catalog, sizeof(catalog), now));
    assert(heart_rate_command(true, send));
    assert(head_motion_receive(heart_packet, sizeof(heart_packet), now));
    check_heart(0, 0, 0);
    memcpy(before, heart_packet, 13);
    before[10]++;
    before[13] = 0xff;
    before[14] = 0x7f;
    memcpy(before + 15, heart_packet + 14, sizeof(heart_packet) - 14);
    before[20] = 27;
    assert(head_motion_receive(before, sizeof(before), ++now));
    check_heart(1, now, 72);
    catalog[13] = 1;
    assert(head_motion_receive(catalog, sizeof(catalog), now));
    uint8_t after[sizeof(heart_packet)];
    memcpy(after, heart_packet, sizeof(after));
    after[19] = 27;
    after[23] = 75;
    assert(head_motion_receive(after, sizeof(after), ++now));
    assert(head_motion_receive(before, sizeof(before), ++now));
    check_heart(2, now - 1, 75);
    head_motion_reset();
    check_heart(0, 0, 0);
}

int main(void) {
    test_heart_activation();
    test_heart_retirement();
    test_heart_rollover();
    test_mailbox_idle_and_publish_during_send();
    test_mailbox_capture_boundary();
    test_late_primary(false);
    test_late_primary(true);
    test_rejected_motion_shapes();
    test_long_report_without_device_time();
    test_packed_motion_validation();
    test_log_five_pair();
    test_service_retirement();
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
    assert(!head_motion_status().service);
    usb_motion_set_rate(50);
    head_motion_poll(now, 100, send);
    assert(sent[14] == 0x22); // The catalog could have changed while reception was off.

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
    test_running_rate_boundary();
    test_delayed_clock_reset();
}
