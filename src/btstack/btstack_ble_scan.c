// SPDX-License-Identifier: GPL-3.0-only
#include <string.h>

#include "btstack.h"
#include "btstack_ble_scan.h"

static btstack_packet_callback_registration_t scan_registration;
static ble_scan_snapshot_t scan_state;
static bool scan_initialized;
static uint64_t uptime_ms;
static uint32_t diagnostic_started;
static bool playback_window;
static bool cold_window, cold_window_used;
static uint32_t cold_window_since;

// All profiles are passive. BTstack stops an active scan even for an
// identical parameter write, so only change the controller on a profile edge.
static void scan_configure(void) {
    uint8_t window = cold_window ? 80 : playback_window ? 12 : 48;
    if (scan_state.stats.window_units == window) return;
    gap_set_scan_params(0, cold_window ? 96 : 480, window, 0);
    scan_state.stats.window_units = window;
}

uint64_t dongle_uptime_ms(void) {
    uint32_t now=btstack_run_loop_get_time_ms();
    uptime_ms+=(uint32_t)(now-(uint32_t)uptime_ms);
    return uptime_ms;
}

static void scan_update(void) {
    if((scan_state.stats.pause_reasons&BLE_SCAN_PAUSE_DIAGNOSTIC) &&
       (uint32_t)(btstack_run_loop_get_time_ms()-diagnostic_started)>=120000u)
        scan_state.stats.pause_reasons&=~BLE_SCAN_PAUSE_DIAGNOSTIC;
    bool wanted = scan_state.stats.controller_ready && scan_state.stats.le_supported && scan_state.stats.pause_reasons == 0;
    if (wanted) {
        scan_configure();
        if (scan_state.stats.scan_requested) return;
        scan_state.stats.scan_requested = true;
        gap_set_scan_duplicate_filter(false);
        gap_start_scan();
    } else if (scan_state.stats.scan_requested) {
        scan_state.stats.scan_requested = false;
        scan_state.stats.window_units = 0;
        // A hard stop ends a burst and starts its ten-second cooldown.
        if (cold_window) cold_window_since=btstack_run_loop_get_time_ms()-10000u;
        cold_window=false;
        gap_stop_scan();
    }
}

void ble_scan_cold_window(bool wanted) {
    uint32_t now=btstack_run_loop_get_time_ms();
    // A brief loss of evidence drops to ordinary scanning immediately.
    // Resuming within the same ten-second burst cannot renew its budget.
    uint32_t elapsed=now-cold_window_since;
    if (cold_window_used && !cold_window && elapsed>=20000u) cold_window_used=false;
    bool raise=wanted && !playback_window && scan_state.stats.scan_requested &&
               (!cold_window_used || elapsed<10000u);
    if (raise==cold_window) return;
    cold_window=raise;
    if (raise && !cold_window_used) {
        cold_window_since=now;
        cold_window_used=true;
    }
    scan_configure();
}

void ble_scan_controller_ready(bool ready) {
    if (!scan_initialized) return;
    if (!ready && scan_state.stats.controller_ready) {
        scan_state.stats.cache_count = 0;
        memset(scan_state.reports, 0, sizeof(scan_state.reports));
    }
    scan_state.stats.controller_ready = ready;
    scan_state.stats.le_supported = ready && hci_le_supported();
    scan_update();
}

void ble_scan_set_paused(uint32_t reason, bool paused) {
    const uint32_t known = BLE_SCAN_PAUSE_MIC | BLE_SCAN_PAUSE_INQUIRY | BLE_SCAN_PAUSE_USB_SUSPEND;
    reason &= known;
    if (!scan_initialized || reason == 0) return;
    if (paused) scan_state.stats.pause_reasons |= reason;
    else scan_state.stats.pause_reasons &= ~reason;
    scan_update();
}
void ble_scan_set_runtime_pauses(bool usb_suspended, bool mic, bool defer, bool playing) {
    if (!scan_initialized) return;
    // Replace these reasons together so a handoff between them never restarts scanning.
    uint32_t reasons = scan_state.stats.pause_reasons &
        ~(BLE_SCAN_PAUSE_USB_SUSPEND | BLE_SCAN_PAUSE_MIC | BLE_SCAN_PAUSE_GAME_PLAYBACK);
    if (usb_suspended) reasons |= BLE_SCAN_PAUSE_USB_SUSPEND;
    if (mic) reasons |= BLE_SCAN_PAUSE_MIC;
    if (defer) reasons |= BLE_SCAN_PAUSE_GAME_PLAYBACK;
    scan_state.stats.pause_reasons = reasons;
    // An ownership change can precede the next AACP poll. Go straight
    // from a takeover burst to the 7.5 ms window without a 30 ms scan.
    playback_window = playing;
    if (playing && cold_window && !reasons) ble_scan_cold_window(false);
    scan_update();
}
void ble_scan_diagnostic_pause(bool paused) {
    if(!scan_initialized)return;
    diagnostic_started=btstack_run_loop_get_time_ms();
    if(paused)scan_state.stats.pause_reasons|=BLE_SCAN_PAUSE_DIAGNOSTIC;
    else scan_state.stats.pause_reasons&=~BLE_SCAN_PAUSE_DIAGNOSTIC;
    scan_update();
}

void ble_scan_snapshot(ble_scan_snapshot_t *snapshot) {
    if (snapshot != NULL) *snapshot = scan_state;
}
void ble_scan_visit(void (*visit)(const ble_scan_report_t *,unsigned,void *),void *context) {
    if (!visit) return;
    for (unsigned i=0;i<scan_state.stats.cache_count;i++) visit(&scan_state.reports[i],i,context);
}

void ble_scan_get_stats(ble_scan_stats_t *stats) {
    if (stats != NULL) *stats = scan_state.stats;
}
bool ble_scan_observing(void) { return scan_state.stats.scan_requested; }

#define SCAN_DATA_VALID 1u
#define SCAN_DATA_APPLE 2u
#define SCAN_DATA_HAS_TYPE 4u
#define SCAN_DATA_CASE 8u

// Validate every AD structure and Apple type/length record before caching any prefix.
static unsigned scan_parse_data(const uint8_t *data, unsigned size, unsigned wanted_type) {
    unsigned result = SCAN_DATA_VALID;
    for (unsigned at = 0; at < size;) {
        unsigned length = data[at++];
        if (length == 0) {
            while (at < size) if (data[at++] != 0) return 0;
            return result;
        }
        if (length > size - at) return 0;
        unsigned end = at + length;
        // Pro 3 setup uses service data only. It must never enter the
        // manufacturer cache used for bud presence, battery or routing.
        if (length >= 3 && data[at] == 0x16 && data[at+1] == 0x44 && data[at+2] == 0xfd) {
            static const uint8_t prefix[] = {0x4c,0,0,0,0x29,0x20};
            if ((result & SCAN_DATA_CASE) || length != 24 ||
                memcmp(data+at+3,prefix,sizeof(prefix))) return 0;
            result |= SCAN_DATA_CASE;
        }
        if (data[at] == 0xff) {
            if (length < 3) return 0;
            if (data[at + 1] == 0x4c && data[at + 2] == 0x00) {
                result |= SCAN_DATA_APPLE;
                for (unsigned field = at + 3; field < end;) {
                    if (end - field < 2) return 0;
                    uint8_t type = data[field++];
                    unsigned bytes = data[field++];
                    if (bytes > end - field) return 0;
                    if (type == wanted_type) result |= SCAN_DATA_HAS_TYPE;
                    field += bytes;
                }
            }
        }
        at = end;
    }
    return result;
}

bool ble_scan_report_has_type(const ble_scan_report_t *report, uint8_t type) {
    if (report == NULL || report->data_length > BLE_SCAN_DATA_MAX) return false;
    return (scan_parse_data(report->data, report->data_length, type) & SCAN_DATA_HAS_TYPE) != 0;
}

static void scan_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    if (packet_type != HCI_EVENT_PACKET || packet == NULL || size == 0 ||
        packet[0] != GAP_EVENT_ADVERTISING_REPORT) return;
    if (!scan_state.stats.scan_requested) return;
    if (size < 12 || (unsigned)packet[1] + 2 != size) {
        scan_state.stats.malformed++;
        return;
    }
    unsigned length = gap_event_advertising_report_get_data_length(packet);
    if (length > BLE_SCAN_DATA_MAX || length != (unsigned)size - 12 ||
        gap_event_advertising_report_get_address_type(packet) > 3 ||
        gap_event_advertising_report_get_advertising_event_type(packet) > 4) {
        scan_state.stats.malformed++;
        return;
    }
    const uint8_t *data = gap_event_advertising_report_get_data(packet);
    unsigned parsed = scan_parse_data(data, length, 256);
    if (!(parsed & SCAN_DATA_VALID)) {
        scan_state.stats.malformed++;
        return;
    }
    if (!(parsed & (SCAN_DATA_APPLE | SCAN_DATA_CASE))) {
        scan_state.stats.ignored++;
        return;
    }
    ble_scan_report_t report = {0};
    gap_event_advertising_report_get_address(packet, report.address);
    report.address_type = gap_event_advertising_report_get_address_type(packet);
    report.event_type = gap_event_advertising_report_get_advertising_event_type(packet);
    report.rssi = (int8_t)gap_event_advertising_report_get_rssi(packet);
    report.rssi_valid = report.rssi != 127;
    report.received_ms = dongle_uptime_ms();
    report.data_length = (uint8_t)length;
    memcpy(report.data, data, length);
    if (parsed & SCAN_DATA_CASE) {
        dongle_case_setup_report(&report);
        return;
    }

    unsigned slot;
    for (slot = 0; slot < scan_state.stats.cache_count; ++slot) {
        ble_scan_report_t *saved = &scan_state.reports[slot];
        if (saved->address_type == report.address_type &&
            memcmp(saved->address, report.address, sizeof(report.address)) == 0) break;
    }
    if (slot < scan_state.stats.cache_count) {
        report.reports = scan_state.reports[slot].reports + 1u;
    } else {
        report.reports = 1;
        if (slot == BLE_SCAN_CACHE_SIZE) {
            slot = 0;
            for (unsigned i = 1; i < BLE_SCAN_CACHE_SIZE; ++i) {
                if (scan_state.reports[i].received_ms < scan_state.reports[slot].received_ms) slot = i;
            }
            scan_state.stats.evicted++;
        } else {
            scan_state.stats.cache_count++;
        }
    }
    scan_state.reports[slot] = report;
    scan_state.stats.accepted++;
    dongle_bud_proximity_report(&report);
}

void ble_scan_init(void) {
    if (scan_initialized) return;
    scan_initialized = true;
    scan_state.stats.pause_reasons = BLE_SCAN_PAUSE_USB_SUSPEND;
    scan_registration.callback = scan_packet_handler;
    hci_add_event_handler(&scan_registration);
}
