// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PHONE_RELAY_H
#define AIRPODS_PHONE_RELAY_H

// Firmware always supplies this flag. Standalone historical transport fixtures
// exercise the original receiver unless they explicitly select the USB build.
#ifndef AIRPODS_LEGACY_PHONE_RELAY
#define AIRPODS_LEGACY_PHONE_RELAY 1
#endif

#endif
