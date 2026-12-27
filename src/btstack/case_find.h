// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_CASE_FIND_H
#define AIRPODS_CASE_FIND_H
#include "btstack_ble_scan.h"

// BTstack context only. The caller verifies the exact case address against
// this pair and its FD44 setup advertisement, and owns the renewal schedule.
// Neither a model match nor an encrypted battery advertisement is sufficient.
bool case_find_start(const ble_scan_report_t *matched);
void case_find_poll(bool allowed);
void case_find_cancel(void);
bool case_find_busy(void);
// Monotonic successful links, not RSSI samples or confirmation of a new beacon.
uint32_t case_find_successes(void);
void case_find_hci_event(const uint8_t *packet, uint16_t size);

#endif
