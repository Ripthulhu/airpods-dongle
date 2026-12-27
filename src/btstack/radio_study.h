// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_RADIO_STUDY_H
#define AIRPODS_RADIO_STUDY_H
#include <stdbool.h>
#include <stdint.h>

// All calls, including the three transport wrappers, run under the Bluetooth lock.
void radio_study_bind(uint16_t handle, uint32_t epoch);
void radio_study_interrupted(void);
void radio_study_wait(uint32_t wait_ms, uint32_t slots, bool mic, bool game,
                      uint8_t priority, uint8_t mode, uint8_t role);
uint16_t radio_study_pack(uint8_t *out, uint16_t capacity);
uint16_t radio_returns_pack(uint8_t *out, uint16_t capacity);
void bt_hci_radio_context(uint8_t *priority, uint8_t *channels, uint32_t *age_ms);
bool bt_hci_radio_map(uint8_t *mode, uint8_t map[10], uint32_t *age_ms);
// Only an explicit USB request can queue a foreground measurement.
enum { TIMING_READ=6, TIMING_CLOCK=7, TIMING_RETRIES=9, TIMING_REQUEST_RETRIES=10,
       TIMING_DETAIL=11, TIMING_REQUEST_DETAIL=12, TIMING_CHANNELS=13,
       TIMING_CHANNEL_RX=14, TIMING_CHANNEL_SURVEY=15 };
bool radio_probe_pending(void);
void radio_probe_poll(bool eligible, bool game);
uint16_t radio_timing_pack(uint8_t *out, uint16_t capacity, uint8_t selector,
                           uint8_t priority, uint8_t mode, uint8_t role, bool playing);
uint16_t bt_hci_radio_timing(uint8_t *out, uint16_t capacity, uint8_t selector);
void bt_hci_radio_study_wait(uint32_t wait_ms, bool mic, bool game);
#endif
