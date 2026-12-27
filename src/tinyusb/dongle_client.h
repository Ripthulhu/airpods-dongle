// SPDX-License-Identifier: GPL-3.0-only
#ifndef DONGLE_CLIENT_H
#define DONGLE_CLIENT_H
#include <stdbool.h>
#include <stdint.h>
#include "../btstack/phone_relay.h"
enum {
    DONGLE_CLIENT_USB,
#if AIRPODS_LEGACY_PHONE_RELAY
    DONGLE_CLIENT_PHONE,
#endif
    DONGLE_CLIENT_COUNT
};
#endif
