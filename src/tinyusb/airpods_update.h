// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_UPDATE_H
#define AIRPODS_UPDATE_H
#include <stdbool.h>
#include <stdint.h>

// All calls run on core 0 under the Bluetooth async lock.
bool airpods_update_active(void);
void airpods_update_poll(void);
void airpods_update_cancel(void);
void airpods_update_receive(const uint8_t *packet, uint16_t size);
bool airpods_update_can_send(void);
uint8_t airpods_update_request(uint8_t client, bool cdc, const uint8_t *request, uint16_t size,
                               uint8_t *reply, uint16_t capacity, uint16_t *length);
#endif
