// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "../realtime_metrics.h"

#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
#define HEAD_MOTION_GAME_MAX_HZ 50
#else
#define HEAD_MOTION_GAME_MAX_HZ 30
#endif

void head_motion_reset(void);
void head_motion_yield(void);
void head_motion_pause(void);
void head_motion_role(const uint8_t role[4]);
void head_motion_advertised(const uint8_t *body, uint16_t size);
bool head_motion_retry_role(uint32_t now, bool (*refresh)(void));
bool head_motion_receive(const uint8_t *packet, uint16_t length, uint32_t now);
// Read under the Bluetooth context lock. Counts consumed RX callbacks, including fragments.
realtime_metric_t head_motion_receive_work(void);
typedef struct {
    uint32_t envelopes, poses, generation, withheld;
    uint8_t service, primary, stage, rate_hz, advertised;
    bool advertised_valid;
} head_motion_status_t;
head_motion_status_t head_motion_status(void);
typedef enum {
    MOTION_CONTROL, MOTION_WIRE, MOTION_LOG, MOTION_INACTIVE, MOTION_SERVICE,
    MOTION_LAYOUT, MOTION_TIME, MOTION_STALE, MOTION_ACCEPTED
} head_motion_result_t;
typedef struct {
    uint16_t body_bytes, record_bytes;
    uint8_t field, log, service, flags, report;
} head_motion_shape_t;
typedef struct {
    uint32_t count[MOTION_ACCEPTED], generation;
    head_motion_shape_t shape;
    uint8_t reason, control_field;
} head_motion_parse_stats_t;
// Read under the Bluetooth context lock. The shape belongs to the last rejected envelope.
// Ordinary descriptors and acknowledgements have their own count and last field.
head_motion_parse_stats_t head_motion_parse_stats(void);
typedef struct {
    uint32_t zero_time, high_time, zero_vectors, pairs, counter_forward, inner_forward, both_forward;
    uint32_t generation;
    uint16_t counter;
    uint8_t primary, service, vectors, time_kind, inner_valid, counter_valid;
} head_motion_clock_stats_t;
head_motion_clock_stats_t head_motion_clock_stats(void);
void head_motion_poll(uint32_t now, uint8_t max_rate, bool (*send)(uint8_t *, uint16_t));

// Exclusive RTBuddy receiver. AACP owns the opt-in lease, sample age and shutdown writes.
bool heart_rate_begin(void);
void heart_rate_end(void);
bool heart_rate_armed(void);
bool heart_rate_bound(void);
bool heart_rate_discover(bool (*send)(uint8_t *, uint16_t));
bool heart_rate_command(bool enable, bool (*send)(uint8_t *, uint16_t));
bool heart_rate_sample(uint32_t *sequence, uint32_t *received_ms, uint8_t *bpm);
