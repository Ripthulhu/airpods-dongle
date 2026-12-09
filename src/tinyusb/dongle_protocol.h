// SPDX-License-Identifier: GPL-3.0-only
#ifndef DONGLE_PROTOCOL_H
#define DONGLE_PROTOCOL_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "dongle_protocol_spec.h"

// Short names for the report-2 result codes used throughout the firmware.
enum { DONGLE_ACCEPTED = DONGLE_RESULT_ACCEPTED, DONGLE_BUSY = DONGLE_RESULT_BUSY,
       DONGLE_STALE = DONGLE_RESULT_STALE, DONGLE_UNSUPPORTED = DONGLE_RESULT_UNSUPPORTED,
       DONGLE_DISCONNECTED = DONGLE_RESULT_DISCONNECTED, DONGLE_MALFORMED = DONGLE_RESULT_MALFORMED,
       DONGLE_TRANSPORT = DONGLE_RESULT_TRANSPORT };
static inline uint32_t dongle_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline void dongle_put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (i * 8));
}
static inline void dongle_header(uint8_t *p) {
    memset(p, 0, DONGLE_REPORT_SIZE);
    p[DONGLE_HEADER_OFFSET_REPORT_ID] = DONGLE_REPORT_ID;
    memcpy(p + DONGLE_HEADER_OFFSET_MAGIC, DONGLE_MAGIC, DONGLE_MAGIC_SIZE);
    p[DONGLE_HEADER_OFFSET_VERSION] = DONGLE_PROTOCOL_VERSION;
    p[DONGLE_HEADER_OFFSET_LENGTH] = DONGLE_REPORT_SIZE;
}
static inline bool dongle_command_valid(const uint8_t *p, unsigned size) {
    if (size != DONGLE_REPORT_SIZE || p[DONGLE_HEADER_OFFSET_REPORT_ID] != DONGLE_REPORT_ID ||
        memcmp(p + DONGLE_HEADER_OFFSET_MAGIC, DONGLE_MAGIC, DONGLE_MAGIC_SIZE) ||
        p[DONGLE_HEADER_OFFSET_VERSION] != DONGLE_PROTOCOL_VERSION || p[DONGLE_HEADER_OFFSET_LENGTH] != size ||
        !dongle_u32(p + DONGLE_COMMAND_OFFSET_COMMAND_SEQUENCE)) return false;
    for (unsigned i = DONGLE_COMMAND_OFFSET_RESERVED; i < size; ++i) if (p[i]) return false;
    uint8_t opcode = p[DONGLE_COMMAND_OFFSET_OPCODE], argument = p[DONGLE_COMMAND_OFFSET_ARGUMENT];
    if (opcode == DONGLE_COMMAND_CHANGE_LISTENING_MODE)
        return argument == DONGLE_LISTENING_MODE_ANC || argument == DONGLE_LISTENING_MODE_TRANSPARENCY;
    return opcode >= DONGLE_COMMAND_RECONNECT_AIRPODS && opcode <= DONGLE_COMMAND_OPEN_PHONE_PAIRING && argument == 0;
}
// Report-3 request header: fixed framing, zero phase, bounded payload, zero padding.
static inline bool dongle_rpc_header_valid(const uint8_t *p) {
    if (p[DONGLE_HEADER_OFFSET_REPORT_ID] != DONGLE_RPC_REPORT_ID ||
        memcmp(p + DONGLE_HEADER_OFFSET_MAGIC, DONGLE_MAGIC, DONGLE_MAGIC_SIZE) ||
        p[DONGLE_HEADER_OFFSET_VERSION] != DONGLE_PROTOCOL_VERSION ||
        p[DONGLE_HEADER_OFFSET_LENGTH] != DONGLE_REPORT_SIZE ||
        p[DONGLE_RPC_OFFSET_FRAGMENT_LENGTH] > DONGLE_RPC_MAXIMUM_FRAGMENT_LENGTH || p[DONGLE_RPC_OFFSET_RESPONSE_PHASE]) return false;
    for (unsigned i = DONGLE_RPC_OFFSET_PAYLOAD + p[DONGLE_RPC_OFFSET_FRAGMENT_LENGTH]; i < DONGLE_REPORT_SIZE; i++)
        if (p[i]) return false;
    return true;
}

// Each component retains its own age; omitted slots are not refreshed.
typedef struct {
    uint8_t anc, battery[3], charging;
    uint8_t raw_level[3], raw_status[3];
    uint64_t updated[3];
    uint32_t revision[3];
    bool known[3];
} dongle_readback_t;
static inline void dongle_readback_clear(dongle_readback_t *s) {
    memset(s, 0, sizeof(*s));
    memset(s->battery, DONGLE_BATTERY_UNKNOWN, sizeof(s->battery));
    memset(s->raw_level, DONGLE_BATTERY_UNKNOWN, sizeof(s->raw_level));
    memset(s->raw_status, UINT8_MAX, sizeof(s->raw_status));
}
static inline uint32_t dongle_age_ms(uint64_t now, uint64_t updated) {
    uint64_t age=now-updated;
    // DONGLE_AGE_UNKNOWN means unknown; known old observations must not wrap to fresh.
    return age>=DONGLE_AGE_UNKNOWN ? DONGLE_AGE_SATURATED : (uint32_t)age;
}
static inline uint32_t dongle_readback_age(const dongle_readback_t *s, unsigned slot,
                                         uint64_t now) {
    return s->known[slot] ? dongle_age_ms(now,s->updated[slot]) : DONGLE_AGE_UNKNOWN;
}
static inline int dongle_battery_slot(uint8_t component) {
    return component == AACP_BATTERY_COMPONENT_LEFT ? DONGLE_COMPONENT_SLOT_LEFT :
           component == AACP_BATTERY_COMPONENT_RIGHT ? DONGLE_COMPONENT_SLOT_RIGHT :
           component == AACP_BATTERY_COMPONENT_CASE ? DONGLE_COMPONENT_SLOT_CASE : -1;
}
static inline void dongle_readback_packet(dongle_readback_t *s, const uint8_t *p,
                                         unsigned size, uint64_t now) {
    if (size < 7 || memcmp(p, AACP_HEADER, AACP_HEADER_SIZE)) return;
    if (size == AACP_CONTROL_COMMAND_SIZE && p[AACP_OFFSET_OPCODE] == AACP_OPCODE_CONTROL_COMMAND && p[5] == 0 &&
        p[AACP_CONTROL_COMMAND_OFFSET_IDENTIFIER] == DONGLE_SETTING_LISTENING_MODE &&
        dongle_u32(p + AACP_CONTROL_COMMAND_OFFSET_VALUE) >= DONGLE_LISTENING_MODE_OFF &&
        dongle_u32(p + AACP_CONTROL_COMMAND_OFFSET_VALUE) <= DONGLE_LISTENING_MODE_ADAPTIVE)
        s->anc = p[AACP_CONTROL_COMMAND_OFFSET_VALUE];
    const uint8_t count = p[AACP_BATTERY_OFFSET_COUNT];
    if (p[AACP_OFFSET_OPCODE] != AACP_OPCODE_BATTERY_REPORT || p[5] || !count ||
        size != AACP_BATTERY_OFFSET_ENTRIES + count * AACP_BATTERY_ENTRY_SIZE) return;
    // Validate the entire battery report before changing any slot.
    unsigned seen = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *b = p + AACP_BATTERY_OFFSET_ENTRIES + i * AACP_BATTERY_ENTRY_SIZE;
        uint8_t level = b[AACP_BATTERY_ENTRY_OFFSET_LEVEL_PERCENT];
        if (level > 100 && level != AACP_BATTERY_LEVEL_UNKNOWN) return;
        int slot = dongle_battery_slot(b[AACP_BATTERY_ENTRY_OFFSET_COMPONENT]);
        if (slot < 0) continue;
        unsigned bit = 1u << slot;
        if (seen & bit) return;
        seen |= bit;
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *b = p + AACP_BATTERY_OFFSET_ENTRIES + i * AACP_BATTERY_ENTRY_SIZE;
        uint8_t component = b[AACP_BATTERY_ENTRY_OFFSET_COMPONENT], status = b[AACP_BATTERY_ENTRY_OFFSET_CHARGE_STATUS];
        int slot = dongle_battery_slot(component);
        if (slot < 0) continue;
        s->raw_level[slot] = b[AACP_BATTERY_ENTRY_OFFSET_LEVEL_PERCENT];
        s->raw_status[slot] = status;
        s->battery[slot] = status == AACP_BATTERY_STATUS_DISCONNECTED ? DONGLE_BATTERY_UNKNOWN :
                           s->raw_level[slot];
        s->charging &= (uint8_t)~(1u << slot);
        // DEOC (5) and OBC (6) describe policy holds, not active charging.
        if (s->battery[slot] <= 100 && status == AACP_BATTERY_STATUS_CHARGING)
            s->charging |= 1u << slot;
        s->updated[slot] = now;
        if (++s->revision[slot] == 0) ++s->revision[slot];
        s->known[slot] = true;
    }
}
#endif
