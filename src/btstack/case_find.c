// SPDX-License-Identifier: GPL-3.0-only
// Pro 3 9B47 setup advertising can resume after a short direct LE connection.
// No pairing, service discovery, ATT traffic or automatic reconnect.
#include "btstack.h"
#include "btstack_hci.h"
#include "case_find.h"
#include "peer_address.h"

#define CASE_LINK_FRESH_MS 2000u
#define CASE_LINK_SETUP_MS 4000u
#define CASE_LINK_RELEASE_MS 1000u

enum { CASE_IDLE, CASE_CONNECTING, CASE_CANCELLING, CASE_CLOSING };
enum { CLOSE_PENDING, CLOSE_ACCEPTED, CLOSE_RETRY, CLOSE_RETRIED };
static struct {
    uint32_t since, successes;
    uint16_t handle;
    uint8_t peer[6], pair[6], phase, close_status;
} case_link;

bool case_find_busy(void) { return case_link.phase != CASE_IDLE; }
uint32_t case_find_successes(void) { return case_link.successes; }

static void retire(void) {
    memset(case_link.peer, 0, sizeof(case_link.peer));
    memset(case_link.pair, 0, sizeof(case_link.pair));
    case_link.phase = CASE_IDLE;
}

static bool current(void) {
    return ble_scan_observing() && bt_hci_selected_bond(case_link.pair) &&
        bt_hci_case_available(case_link.peer);
}

bool case_find_start(const ble_scan_report_t *matched) {
    // All recorded setup beacons used public ADV_IND. Never initiate on
    // a scan response, a private address or an old/future cached reading.
    if (!matched || case_find_busy() || matched->event_type != 0 ||
        matched->address_type != BD_ADDR_TYPE_LE_PUBLIC ||
        !matched->rssi_valid || matched->rssi == INT8_MIN || matched->rssi == INT8_MAX ||
        !peer_address_valid(matched->address) || (matched->address[0] & 1u) ||
        !memcmp(matched->address, (const uint8_t[]){2,0,0,0,0,0}, 6) ||
        dongle_uptime_ms() - matched->received_ms > CASE_LINK_FRESH_MS ||
        !ble_scan_observing() || !bt_hci_case_available(matched->address) ||
        hci_connection_for_bd_addr_and_type(matched->address, BD_ADDR_TYPE_LE_PUBLIC)) return false;

    memcpy(case_link.peer, matched->address, 6);
    memcpy(case_link.pair, get_device_addr(), 6);
    case_link.since = btstack_run_loop_get_time_ms();
    case_link.phase = CASE_CONNECTING; // SDK callbacks can run synchronously.
    if (gap_connect(case_link.peer, BD_ADDR_TYPE_LE_PUBLIC) == ERROR_CODE_SUCCESS) return true;
    retire();
    return false;
}

void case_find_cancel(void) {
    if (case_link.phase != CASE_CONNECTING) return;
    // gap_connect_cancel has no address argument. Never cancel another
    // initiator if our pending entry disappeared after a command rejection.
    hci_connection_t *c = hci_connection_for_bd_addr_and_type(case_link.peer, BD_ADDR_TYPE_LE_PUBLIC);
    if (!c || c->role != HCI_ROLE_MASTER ||
        (c->state != SEND_CREATE_CONNECTION && c->state != SENT_CREATE_CONNECTION)) {
        retire();
        return;
    }
    case_link.phase = CASE_CANCELLING;
    case_link.since = btstack_run_loop_get_time_ms();
    (void)gap_connect_cancel();
}

void case_find_poll(bool allowed) {
    if (!case_find_busy()) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (case_link.phase == CASE_CONNECTING) {
        if (!allowed || now - case_link.since >= CASE_LINK_SETUP_MS || !current()) case_find_cancel();
        return;
    }
    // A canceled setup may complete with a zero address. Also handle a lost
    // close event, but never free the slot while our own link is still live.
    if (now - case_link.since < CASE_LINK_RELEASE_MS) return;
    case_link.since = now;
    hci_connection_t *c = hci_connection_for_bd_addr_and_type(case_link.peer, BD_ADDR_TYPE_LE_PUBLIC);
    if (!c || c->role != HCI_ROLE_MASTER ||
        (case_link.phase == CASE_CLOSING && c->con_handle != case_link.handle)) {
        retire();
        return;
    }
    // The pinned SDK leaves a rejected disconnect in SENT_DISCONNECT, so
    // gap_disconnect would refuse it. Retry once for the exact live link.
    if (case_link.phase == CASE_CLOSING && case_link.close_status == CLOSE_RETRY &&
        c->state == SENT_DISCONNECT && hci_can_send_command_packet_now()) {
        case_link.close_status = CLOSE_RETRIED;
        (void)hci_send_cmd(&hci_disconnect, c->con_handle, ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION);
    }
}

void case_find_hci_event(const uint8_t *p, uint16_t size) {
    if (!case_find_busy() || size < 2 || p[1] + 2u != size) return;
    if (p[0] == BTSTACK_EVENT_STATE && size == 3 && p[2] != HCI_STATE_WORKING) {
        retire();
        return;
    }
    if (case_link.phase == CASE_CLOSING) {
        if (p[0] == HCI_EVENT_DISCONNECTION_COMPLETE && size == 6 &&
            ((uint16_t)p[3] | (uint16_t)p[4] << 8) == case_link.handle) {
            if (!p[2]) retire();
            else if (case_link.close_status != CLOSE_RETRIED) case_link.close_status = CLOSE_RETRY;
        }
        // BTstack permits one command at a time. Ignore an earlier classic
        // disconnect while ours is queued, and later ones after our status.
        if (p[0] == HCI_EVENT_COMMAND_STATUS && size == 6 && case_link.close_status == CLOSE_PENDING &&
            hci_event_command_status_get_command_opcode(p) == hci_disconnect.opcode) {
            const hci_connection_t *c = hci_connection_for_handle(case_link.handle);
            if (c && c->state == SENT_DISCONNECT)
                case_link.close_status = p[2] ? CLOSE_RETRY : CLOSE_ACCEPTED;
        }
        return;
    }
    // The pinned SDK normalizes ordinary and enhanced completions into
    // this 36-byte GAP event after it binds the connection to its handle.
    // An enhanced completion may label the same public peer as an identity.
    // Still require the original public connection record before closing it.
    if (p[0] != HCI_EVENT_META_GAP || size != 36 || p[2] != GAP_SUBEVENT_LE_CONNECTION_COMPLETE ||
        p[6] != HCI_ROLE_MASTER ||
        (p[7] != BD_ADDR_TYPE_LE_PUBLIC && p[7] != BD_ADDR_TYPE_LE_PUBLIC_IDENTITY)) return;
    bd_addr_t peer;
    gap_subevent_le_connection_complete_get_peer_address(p, peer);
    if (memcmp(peer, case_link.peer, 6)) return;
    if (p[3] != ERROR_CODE_SUCCESS) {
        case_find_cancel();
        retire();
        return;
    }
    uint16_t handle = (uint16_t)p[4] | (uint16_t)p[5] << 8;
    const hci_connection_t *c = hci_connection_for_handle(handle);
    if (!c || c->state != OPEN || c->role != HCI_ROLE_MASTER ||
        c->address_type != BD_ADDR_TYPE_LE_PUBLIC || memcmp(c->address, peer, 6)) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (case_link.phase == CASE_CONNECTING && now - case_link.since < CASE_LINK_SETUP_MS &&
        current()) ++case_link.successes;
    // Even a successful completion racing cancellation belongs to us and
    // must close. Never retry by handle alone after it may have been reused.
    case_link.phase = CASE_CLOSING;
    case_link.close_status = CLOSE_PENDING;
    case_link.handle = handle;
    case_link.since = now;
    (void)gap_disconnect(handle);
}
