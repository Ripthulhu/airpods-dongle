// SPDX-License-Identifier: GPL-3.0-only
#include <stddef.h>
#include <string.h>
#include "pico/time.h"

#include "head_motion.h"
#include "../tinyusb/motion_usb.h"

static const uint8_t prefix[] = {4,0,4,0,0x17,0,0,0,0x10,0};
static const uint8_t motion_descriptor[] = {
    0x06,0x0c,0xff,0x09,0x11,0xa1,0x01,0x06,0x00,0xff,0x09,0x23,0xa1,0x00,0x85,0x01,
    0x06,0x15,0xff,0x09,0x04,0x95,0x01,0x75,0x40,0x81,0x02,0x06,0x0c,0xff,0x09,0x0d,
    0x76,0xb0,0x05,0x81,0x02,0x85,0x02,0x09,0x0e,0x81,0x02,0xc0,0x85,0x01,0x05,0x20,
    0x0a,0x0e,0x03,0x75,0x20,0xb1,0x02,0x85,0x02,0x0a,0x1b,0x03,0xb1,0x02,0x06,0x15,
    0xff,0x0a,0x01,0x00,0x85,0x03,0xb1,0x02,0x85,0x04,0x05,0x20,0x0a,0x1a,0x03,0xb1,
    0x02,0x85,0xff,0x06,0x15,0xff,0x0a,0x20,0x00,0x75,0x08,0x95,0xe0,0xb1,0x02,0xc0,
};

// shortcut: bound the envelope to 1 KiB, raise it only if a supported capture needs it.
static uint8_t frame[1024];
static uint16_t used;
static uint32_t fragment_ms, generation, active_lease, probe_ms, last_sample_ms, last_bad_clock_ms;
static uint64_t announcement, last_timestamp;
static uint16_t tx_sequence;
static uint8_t role[4], service, probes, applied_rate;
static bool receive_enabled, rediscover_after_stop, retried, at_sequence_wrap;
static bool rearm_on_return, bad_clock_in_run;
static realtime_metric_t rx_work;
static uint32_t envelopes, poses;
static head_motion_parse_stats_t parse_stats;
static head_motion_clock_stats_t clock_stats;
static uint64_t previous_inner_us;
static bool compare_invalid_time;
static enum { STOPPED, START_FIFO_SET, RUNNING, STOP_REQUESTED, STOP_FIFO_SET } stream;

static uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(n >> (8 * i));
}

static void new_source(void) {
    ++generation;
    last_timestamp = 0;
    at_sequence_wrap = false;
    probes = 0;
    rediscover_after_stop = false;
    retried = false;
    usb_motion_invalidate();
}

static void forget_service(void) {
    service = 0;
    stream = STOPPED;
    new_source();
}

void head_motion_reset(void) {
    receive_enabled = false;
    rearm_on_return = false;
    used = 0;
    active_lease = 0;
    announcement = 0;
    tx_sequence = 0;
    memset(role, 0, sizeof(role));
    forget_service();
}

void head_motion_yield(void) {
    // The phone may configure the same sensor as soon as it owns audio.
    rearm_on_return |= stream != STOPPED || active_lease != 0;
    receive_enabled = false;
    used = 0;
    active_lease = 0;
    announcement = 0;
    forget_service();
}

void head_motion_role(const uint8_t next[4]) {
    if (next[0] > 2) return;
    if (!memcmp(role, next, sizeof(role))) return;
    bool changed_bud = role[0] && role[0] != next[0];
    // The first role may arrive in the middle of initial service discovery.
    if (role[0] || stream == RUNNING) used = 0;
    memcpy(role, next, sizeof(role));
    if (changed_bud) {
        announcement = 0;
        forget_service();
    } else {
        // Keep the mapping and timestamp across first identification and wear changes.
        ++generation;
        usb_motion_invalidate();
    }
}

typedef struct { const uint8_t *p; size_t size; } bytes_t;
typedef struct { bytes_t bytes; uint64_t number; unsigned id, wire; } field_t;

static bool varint(bytes_t *b, uint64_t *value) {
    *value = 0;
    for (unsigned shift = 0; b->size && shift < 64; shift += 7) {
        uint8_t byte = *b->p++;
        --b->size;
        if (shift == 63 && byte > 1) return false;
        *value |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128)) return true;
    }
    return false;
}

static bool field(bytes_t *b, field_t *f) {
    uint64_t key, len;
    if (!varint(b, &key) || key < 8 || (key >> 3) > 4096) return false;
    *f = (field_t){.id = (unsigned)(key >> 3), .wire = key & 7};
    switch (f->wire) {
        case 0: return varint(b, &f->number);
        case 1: len = 8; break;
        case 2: if (!varint(b, &len)) return false; break;
        case 5: len = 4; break;
        default: return false;
    }
    if (len > b->size) return false;
    f->bytes = (bytes_t){b->p, (size_t)len};
    b->p += len;
    b->size -= len;
    return true;
}

static bool item(bytes_t *b, unsigned *kind, bytes_t *value) {
    if (b->size < 4) return false;
    uint32_t header = le32(b->p);
    unsigned count = header & 0xffffffu;
    *kind = (header >> 24) & 127;
    unsigned size;
    if (*kind == 4 && count <= 64) size = 8;
    else if (*kind >= 8 && *kind <= 10) size = count;
    else if (*kind == 11 && count <= 1) size = 0;
    else return false;
    unsigned total = 4 + ((size + 3) & ~3u);
    if (total > b->size) return false;
    *value = (bytes_t){b->p + 4, size};
    b->p += total;
    b->size -= total;
    return true;
}

static bool string_is(bytes_t b, const char *s) {
    if (b.size && b.p[b.size - 1] == 0) --b.size;
    return b.size == strlen(s) && !memcmp(b.p, s, b.size);
}

static bool is_motion_descriptor(bytes_t b) {
    if (b.size < 8 || le32(b.p) != 0xd3) return false;
    uint32_t root = le32(b.p + 4);
    unsigned count = root & 0xffffffu;
    if (((root >> 24) & 127) != 1 || count > 96) return false;
    b.p += 8;
    b.size -= 8;
    unsigned seen = 0;
    for (unsigned i = 0; i < count; ++i) {
        bytes_t key, value;
        unsigned kind, match = 0;
        if (!item(&b, &kind, &key) || (kind != 8 && kind != 9) || key.size > 128 ||
            !item(&b, &kind, &value)) return false;
        if (string_is(key, "AccessoryService")) {
            if ((kind != 8 && kind != 9) || !string_is(value, "devmotion6")) return false;
            match = 1;
        } else if (string_is(key, "VendorID") || string_is(key, "MaxReportSize")) {
            bool vendor = string_is(key, "VendorID");
            if (kind != 4 || le32(value.p) != (vendor ? 1452u : 191u) || le32(value.p + 4)) return false;
            match = vendor ? 2 : 4;
        } else if (string_is(key, "ReportDescriptor")) {
            if (kind != 10 || value.size != sizeof(motion_descriptor) ||
                memcmp(value.p, motion_descriptor, sizeof(motion_descriptor))) return false;
            match = 8;
        }
        if (seen & match) return false;
        seen |= match;
    }
    return b.size == 0 && seen == 15;
}

static bool service_data(bytes_t b, unsigned data_id, uint8_t *id, bytes_t *data) {
    *id = 0;
    *data = (bytes_t){0};
    for (field_t f; b.size;) {
        if (!field(&b, &f)) return false;
        if (f.id == 1) {
            if (*id || f.wire != 0 || !f.number || f.number > 127) return false;
            *id = (uint8_t)f.number;
        } else if (f.id == data_id) {
            if (data->p || f.wire != 2) return false;
            *data = f.bytes;
        }
    }
    return *id && data->p;
}

static uint64_t motion_timestamp(bytes_t record) {
    if ((record.size != 56 && record.size != 58) || record.p[0] != 1) return 0;
    uint64_t timestamp = le32(record.p + 1) | (uint64_t)le32(record.p + 5) << 32;
    return timestamp >> 63 ? 0 : timestamp;
}

// Inspect only a fully validated, rejected record before its receive buffer is reused.
// The inner clock and counter are evidence of sensor progress, never a substitute pose time.
static void observe_invalid_time(bytes_t record) {
    const uint8_t *p = record.p;
    bool high = (p[8] & 0x80) != 0;
    if (high) ++clock_stats.high_time;
    else ++clock_stats.zero_time;
    clock_stats.time_kind = !high ? 1 :
        (le32(p + 1) == UINT32_MAX && le32(p + 5) == UINT32_MAX ? 3 : 2);
    uint8_t vectors = 0;
    const unsigned start[] = {20, 26, 38, 44};
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t *v = p + start[i];
        if (le32(v) || v[4] || v[5]) vectors |= 1u << i;
    }
    clock_stats.vectors = vectors;
    if (!vectors) ++clock_stats.zero_vectors;

    // Both 9B47 long-report clocks and the modulo-65536 sensor counter are verified
    // on Pixel. A changed primary or discovery generation begins a new comparison.
    bool long_report = record.size == 58;
    bool counter_valid = long_report && !p[56] && !p[57];
    uint16_t counter = long_report ? (uint16_t)le32(p + 54) : 0;
    uint64_t inner_us = long_report ? le32(p + 12) | (uint64_t)le32(p + 16) << 32 : 0;
    bool inner_valid = inner_us && !(inner_us >> 63);
    if (long_report && compare_invalid_time && clock_stats.generation == generation &&
        clock_stats.primary == role[0] && clock_stats.service == service) {
        ++clock_stats.pairs;
        uint16_t step = counter - clock_stats.counter;
        bool count_advanced = counter_valid && clock_stats.counter_valid && step && step < 0x8000;
        bool time_advanced = inner_valid && clock_stats.inner_valid && inner_us > previous_inner_us;
        if (count_advanced) ++clock_stats.counter_forward;
        if (time_advanced) ++clock_stats.inner_forward;
        if (count_advanced && time_advanced) ++clock_stats.both_forward;
    }
    compare_invalid_time = long_report;
    clock_stats.counter_valid = counter_valid;
    clock_stats.inner_valid = inner_valid;
    clock_stats.counter = counter;
    previous_inner_us = inner_us;
    clock_stats.primary = role[0];
    clock_stats.service = service;
    clock_stats.generation = generation;
}

static head_motion_result_t sample(const uint8_t *p, bool long_report, uint64_t timestamp, uint32_t now) {
    if (!timestamp) return MOTION_TIME;
    if (timestamp <= last_timestamp) return MOTION_STALE;
    last_timestamp = timestamp;
    last_sample_ms = now;
    retried = false;
    ++poses;
    if (!role[0]) return MOTION_ACCEPTED; // Windows needs the primary to select its calibration.
    uint8_t report[USB_MOTION_SIZE] = {1, long_report};
    memcpy(report + 2, role, sizeof(role));
    put32(report + 6, generation);
    put32(report + 10, now);
    memcpy(report + 14, p + 1, 8);
    if (report[1]) memcpy(report + 22, p + 54, 4);
    memcpy(report + 26, p + 20, 12);
    memcpy(report + 38, p + 38, 12);
    usb_motion_publish(active_lease, report);
    return MOTION_ACCEPTED;
}

// 9B47 appends two opaque bytes to this exact single-record shape.
static bool short_motion_footer(bytes_t b) {
    if (b.size < 64 || b.size > 67) return false;
    if (b.p[0] == 8) {
        uint64_t sequence;
        ++b.p;
        --b.size;
        if (!varint(&b, &sequence)) return false;
    }
    return b.size == 64 && b.p[0] == 16 && (b.p[1] == 5 || b.p[1] == 7) &&
           b.p[2] == 0x1a && b.p[3] == 58 && b.p[4] && b.p[4] <= 127 &&
           !b.p[5] && b.p[6] == 1;
}

static head_motion_result_t payload(bytes_t b, uint32_t now, head_motion_shape_t *shape,
                                   bytes_t *invalid_record) {
    uint64_t sequence = 0, log = 0;
    uint8_t mapped = 0;
    unsigned seen = 0;
    bool descriptors = false, replaced = false;
    bytes_t command = {0};
    unsigned packed_count = 0;
    head_motion_result_t packed_error = MOTION_SERVICE;
    // Field order is arbitrary. Keep the newest candidate of each allowed length
    // until the envelope's log type is known and every field has been validated.
    struct { const uint8_t *record; uint64_t timestamp; } best[2] = {0};
    bool trailer = short_motion_footer(b);
    if (trailer) b.size -= 2;
    for (field_t f; b.size;) {
        if (log == 5 && b.size == 2 && b.p[0] == 0xff && b.p[1] == 0xff) {
            trailer = true;
            break;
        }
        if (!field(&b, &f)) return MOTION_WIRE;
        if (!packed_count && !command.p && f.id > 2)
            shape->field = f.id > UINT8_MAX ? UINT8_MAX : (uint8_t)f.id;
        unsigned bit = f.id == 1 || f.id == 2 || f.id == 7 ? 1u << f.id : 0;
        if (seen & bit) return MOTION_WIRE;
        seen |= bit;
        if ((f.id == 1 || f.id == 2) && f.wire != 0) return MOTION_WIRE;
        if ((f.id == 3 || f.id == 5 || f.id == 7) && f.wire != 2) return MOTION_WIRE;
        switch (f.id) {
            case 1: sequence = f.number; break;
            case 2:
                log = f.number;
                shape->log = log > UINT8_MAX ? UINT8_MAX : (uint8_t)log;
                break;
            case 3: {
                ++packed_count;
                if (f.bytes.size < 2) { packed_error = MOTION_LAYOUT; break; }
                bytes_t record = { f.bytes.p + 2, f.bytes.size - 2 };
                // Prefer a record addressed to our mapped service in a mixed batch.
                if (packed_count == 1 || f.bytes.p[0] == service) {
                    shape->field = 3;
                    shape->service = f.bytes.p[0];
                    shape->flags = f.bytes.p[1];
                    shape->record_bytes = (uint16_t)record.size;
                    shape->report = record.size ? record.p[0] : 0;
                }
                if (f.bytes.p[0] != service) break;
                if ((record.size != 56 && record.size != 58) || f.bytes.p[1] || record.p[0] != 1) {
                    packed_error = MOTION_LAYOUT;
                    break;
                }
                uint64_t timestamp = motion_timestamp(record);
                packed_error = timestamp ? MOTION_LAYOUT : MOTION_TIME;
                if (!timestamp && (!invalid_record->p || record.size == 56)) *invalid_record = record;
                unsigned slot = record.size == 58;
                if (timestamp > best[slot].timestamp) {
                    best[slot].record = record.p;
                    best[slot].timestamp = timestamp;
                }
                break;
            }
            case 7: command = f.bytes; break;
            case 5: {
                bytes_t dictionary;
                uint8_t id;
                if (!service_data(f.bytes, 2, &id, &dictionary)) return MOTION_WIRE;
                descriptors = true;
                if (is_motion_descriptor(dictionary)) {
                    if (mapped) return MOTION_WIRE;
                    mapped = id;
                } else if (id == service) {
                    replaced = true;
                }
                break;
            }
            default: break;
        }
    }
    bool wrapped = at_sequence_wrap;
    at_sequence_wrap = sequence == 0x3fff || (!sequence && wrapped);
    bool short_only = log == 5 || log == 7;
    if (log == 5 && !trailer) return MOTION_WIRE;
    if (!short_only && (trailer || (log != 1 && log != 3))) return MOTION_LOG;
    if (descriptors) {
        if (short_only || !sequence || packed_count || command.p) return MOTION_WIRE;
        bool continuing_service = wrapped && mapped && mapped == service;
        if ((sequence == 1 && announcement > 1 && !continuing_service) ||
            replaced || (mapped && mapped != service))
            forget_service();
        announcement = sequence;
        if (mapped && !replaced) service = mapped;
        return MOTION_CONTROL;
    }
    if (!packed_count && !command.p) return MOTION_CONTROL;
    if (packed_count && command.p) return MOTION_WIRE;
    if (stream != RUNNING || !service) return MOTION_INACTIVE;
    if (packed_count) {
        if (log == 7 && packed_count != 1) return MOTION_LAYOUT;
        unsigned slot = !short_only && best[1].timestamp > best[0].timestamp;
        if (!best[slot].record) {
            if (packed_error == MOTION_TIME && short_only && invalid_record->size != 56)
                return MOTION_LAYOUT;
            return packed_error;
        }
        return sample(best[slot].record, slot, best[slot].timestamp, now);
    }
    bytes_t record;
    uint8_t id;
    if (!service_data(command, 3, &id, &record)) return MOTION_WIRE;
    shape->service = id;
    shape->record_bytes = (uint16_t)record.size;
    shape->report = record.size ? record.p[0] : 0;
    if (id != service) return MOTION_SERVICE;
    if (short_only || (record.size != 56 && record.size != 58) || shape->report != 1)
        return MOTION_LAYOUT;
    uint64_t timestamp = motion_timestamp(record);
    if (!timestamp) *invalid_record = record;
    return sample(record.p, record.size == 58, timestamp, now);
}

bool head_motion_receive(const uint8_t *p, uint16_t n, uint32_t now) {
    if (!receive_enabled || !n) return false;
    uint32_t started = time_us_32();
    if (used && (uint32_t)(now - fragment_ms) > 100u) used = 0;
    if (n >= sizeof(prefix) && !memcmp(p, prefix, sizeof(prefix))) used = 0;
    else if (n >= 6 && !memcmp(p, prefix, 4) && memcmp(p, prefix, n < sizeof(prefix) ? n : sizeof(prefix)))
        return false;
    bool consumed = used != 0;
    while (n) {
        if (used < sizeof(prefix) && p[0] != prefix[used]) {
            used = 0;
            break;
        }
        if (used < 12) {
            frame[used++] = *p++;
            --n;
            if (used == 12 && !frame[10] && !frame[11]) used = 0;
        } else {
            unsigned end = 12u + frame[10] + ((unsigned)frame[11] << 8);
            if (end > sizeof(frame)) {
                used = 0;
                break;
            }
            unsigned count = end - used;
            if (count > n) count = n;
            memcpy(frame + used, p, count);
            used += count;
            p += count;
            n -= count;
            if (used == end) {
                ++envelopes;
                head_motion_shape_t shape = {.body_bytes = (uint16_t)(end - 12)};
                bytes_t invalid_record = {0};
                head_motion_result_t result = payload((bytes_t){frame + 12, end - 12}, now, &shape,
                                                      &invalid_record);
                if (result == MOTION_TIME) {
                    observe_invalid_time(invalid_record);
                    bad_clock_in_run = true;
                    last_bad_clock_ms = now;
                }
                else if (result != MOTION_CONTROL) compare_invalid_time = false;
                if (result != MOTION_ACCEPTED) {
                    ++parse_stats.count[result];
                    if (result == MOTION_CONTROL) parse_stats.control_field = shape.field;
                    else {
                        parse_stats.reason = result;
                        parse_stats.generation = generation;
                        parse_stats.shape = shape;
                    }
                }
                used = 0;
            }
        }
        consumed = true;
    }
    fragment_ms = now;
    // Wall time through parsing and mailbox publication includes any IRQ preemption.
    // Controller reception and the later USB transfer are outside this interval.
    if (consumed) realtime_metric_record(&rx_work, started, time_us_32(), UINT32_MAX);
    return consumed;
}

realtime_metric_t head_motion_receive_work(void) {
    return rx_work;
}

head_motion_status_t head_motion_status(void) {
    return (head_motion_status_t){envelopes, poses, generation, service, role[0], stream,
                                  stream == RUNNING ? applied_rate : 0};
}

head_motion_parse_stats_t head_motion_parse_stats(void) {
    return parse_stats;
}

head_motion_clock_stats_t head_motion_clock_stats(void) {
    return clock_stats;
}

static bool request(uint8_t report, uint32_t value, bool (*send)(uint8_t *, uint16_t)) {
    uint8_t packet[30];
    memcpy(packet, prefix, sizeof(prefix));
    unsigned end = 12;
    packet[end++] = 8;
    uint16_t seq = tx_sequence == 16383 ? 1 : tx_sequence + 1;
    if (seq >= 128) packet[end++] = (seq & 127) | 128;
    packet[end++] = seq < 128 ? seq : seq >> 7;
    if (report) {
        const uint8_t command[] = {0x42,11,8,service,0x10,2,0x1a,5,report};
        memcpy(packet + end, command, sizeof(command));
        end += sizeof(command);
        put32(packet + end, value);
        end += 4;
    } else {
        packet[end++] = 0x22;
        packet[end++] = 0;
    }
    packet[10] = end - 12;
    packet[11] = 0;
    if (!send(packet, end)) return false;
    tx_sequence = seq;
    return true;
}

void head_motion_poll(uint32_t now, uint8_t max_rate, bool (*send)(uint8_t *, uint16_t)) {
    uint8_t rate = 0;
    uint32_t lease = max_rate ? usb_motion_lease(&rate) : 0;
    if (lease != active_lease) {
        active_lease = lease;
        used = 0;
        new_source();
        if (stream == RUNNING || stream == START_FIFO_SET) stream = STOP_REQUESTED;
    }
    receive_enabled = lease != 0;
    if (rate > max_rate) rate = max_rate;
    // After one rearm, let a reporting sensor establish its clock. Resume discovery if it falls silent.
    bool awaiting_clock = retried && bad_clock_in_run && (uint32_t)(now - last_bad_clock_ms) < 1000u;
    if (stream == RUNNING && (uint32_t)(now - last_sample_ms) >= 3000u && !awaiting_clock) {
        usb_motion_invalidate();
        ++generation;
        last_timestamp = 0;
        used = 0;
        rediscover_after_stop = retried;
        retried = true;
        stream = STOP_REQUESTED;
    }
    if (lease && service && rearm_on_return && stream == STOPPED) {
        rearm_on_return = false;
        stream = STOP_REQUESTED;
    }
    if (!lease || stream == STOP_REQUESTED || stream == STOP_FIFO_SET) {
        if (stream == RUNNING || stream == START_FIFO_SET || stream == STOP_REQUESTED) {
            if (request(4, 10, send)) stream = STOP_FIFO_SET;
        } else if (stream == STOP_FIFO_SET && request(1, 0, send)) {
            stream = STOPPED;
            // Two silent starts can mean the buds moved motion to a different service.
            if (rediscover_after_stop) forget_service();
        }
        return;
    }
    if (!service) {
        uint32_t interval_ms = probes < 3 ? 1000u : 10000u;
        if ((!probes || (uint32_t)(now - probe_ms) >= interval_ms) && request(0, 0, send)) {
            if (probes < 3) ++probes;
            probe_ms = now;
        }
    } else if (stream == STOPPED) {
        if (request(4, 1, send)) stream = START_FIFO_SET;
    } else if (stream == START_FIFO_SET || (stream == RUNNING && rate != applied_rate)) {
        if (request(1, 1000000u / rate, send)) {
            if (stream == START_FIFO_SET) {
                last_sample_ms = now;
                bad_clock_in_run = false;
            }
            stream = RUNNING;
            applied_rate = rate;
        }
    }
}
