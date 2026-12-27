// SPDX-License-Identifier: GPL-3.0-only
#include "btstack_att.h"
#include "btstack_aacp.h"
#include "dongle_finder.h"
#include "btstack_avdtp_source.h"
#include "phone_sink.h"
#include "../tinyusb/uac.h"
#include "../tinyusb/dongle_rpc.h"
#include "btstack.h"
#include <string.h>

#define ATT_PSM 0x001f
#define ATT_TIMEOUT_MS 3000u
static uint16_t att_cid, tx_length, rx_length;
static union {
    struct { uint8_t tx[DONGLE_ATT_MAX], rx[DONGLE_ATT_MAX]; } att;
    uint8_t update[2 * DONGLE_ATT_MAX];
} storage;
static bool updating;
static bd_addr_t peer;
static uint32_t session, primary_generation, write_owner, started;
static bool opened, pending, sent;
static bool confirm_indication, group_requested;
static uint16_t group_handle;
static uint32_t group_epoch, group_started, group_lease, confirm_started;
static bool group_query(const uint8_t *p, uint16_t n) {
    return n == 6 && p[0] == 0x12 && p[3] == 1 && p[4] == 0x0b && p[5] == 1;
}
static dongle_att_result_t result;
static void packet_handler(uint8_t, uint16_t, uint8_t *, uint16_t);

static void close_channel(void) {
    uint16_t cid = att_cid;
    att_cid = 0;
    opened = pending = sent = false;
    confirm_indication = group_requested = false;
    group_handle = 0;
    tx_length = rx_length = 0;
    if (cid) l2cap_disconnect(cid);
}
static void fail(void) {
    bool affected = pending || result != DONGLE_ATT_WAIT;
    close_channel();
    result = affected ? DONGLE_ATT_FAILED : DONGLE_ATT_WAIT;
}
void dongle_att_cancel(void) { close_channel(); result = DONGLE_ATT_WAIT; }

uint8_t *dongle_att_acquire_update_storage(void) {
    if (updating || pending || result != DONGLE_ATT_WAIT) return NULL;
    close_channel();
    updating = true;
    return storage.update;
}
void dongle_att_release_update_storage(void) { updating = false; }

static uint32_t current_primary_generation(void) {
    uint8_t primary;
    uint32_t revision;
    aacp_primary_snapshot(&primary,&revision);
    return revision;
}
static bool same_peer(void) {
    bd_addr_t address;
    return aacp_control_session() == session && current_primary_generation() == primary_generation &&
           aacp_control_address(address) &&
           memcmp(peer, address, sizeof(peer)) == 0;
}
static bool valid_request(const uint8_t *p, uint16_t n) {
    if (!p || !n || n > DONGLE_ATT_MAX) return false;
    switch (p[0]) {
        case 0x06: return (n == 23 || (n == 9 && !memcmp(p+5,(uint8_t[]){0,0x28,0x44,0xfd},4))) &&
                          little_endian_read_16(p, 1) != 0 &&
                          little_endian_read_16(p, 1) <= little_endian_read_16(p, 3);
        case 0x08: return (n == 7 || n == 21) && little_endian_read_16(p, 1) != 0 &&
                          little_endian_read_16(p, 1) <= little_endian_read_16(p, 3);
        case 0x0a: return n == 3 && little_endian_read_16(p, 1) != 0;
        case 0x12: case 0x52: return n >= 4 && little_endian_read_16(p, 1) != 0;
        default: return false;
    }
}
bool dongle_att_request(const uint8_t *p, uint16_t n) {
    dongle_att_poll();
    if (updating || pending || result != DONGLE_ATT_WAIT || !valid_request(p, n)) return false;
    bd_addr_t address;
    if (!aacp_control_address(address)) return false;
    if (att_cid && (!same_peer() || memcmp(peer, address, sizeof(peer)))) close_channel();
    if (group_query(p,n)) {
        if (group_requested || !opened) return false;
        group_lease = dongle_case_finder_lease();
        group_epoch = aacp_case_lookup_epoch();
        if (!group_lease || !group_epoch) return false;
    }
    memcpy(peer, address, sizeof(peer));
    session = aacp_control_session();
    primary_generation = current_primary_generation();
    write_owner = aacp_media_controls_epoch();
    memcpy(storage.att.tx, p, n);
    tx_length = n;
    rx_length = 0;
    pending = true;
    sent = false;
    started = btstack_run_loop_get_time_ms();
    if (!att_cid) {
        if (l2cap_create_channel(packet_handler, peer, ATT_PSM, DONGLE_ATT_MAX, &att_cid) != ERROR_CODE_SUCCESS) {
            fail();
            return true;
        }
    } else l2cap_request_can_send_now_event(att_cid);
    return true;
}
void dongle_att_poll(void) {
    if ((att_cid || result == DONGLE_ATT_DONE) && !same_peer()) { fail(); return; }
    if (pending && (uint32_t)(btstack_run_loop_get_time_ms() - started) >= ATT_TIMEOUT_MS) fail();
    if (group_handle && btstack_run_loop_get_time_ms() - group_started >= 1500u) group_handle = 0;
    if (confirm_indication && btstack_run_loop_get_time_ms() - confirm_started >= 1000u) fail();
}
dongle_att_result_t dongle_att_take(uint8_t *out, uint16_t capacity, uint16_t *length) {
    dongle_att_poll();
    if (length) *length = 0;
    dongle_att_result_t value = result;
    if (value == DONGLE_ATT_DONE && rx_length) {
        if (!out || capacity < rx_length) {
            close_channel();
            result = DONGLE_ATT_WAIT;
            return DONGLE_ATT_FAILED;
        }
        memcpy(out, storage.att.rx, rx_length);
        if (length) *length = rx_length;
    }
    if (value != DONGLE_ATT_WAIT) { result = DONGLE_ATT_WAIT; rx_length = 0; }
    return value;
}
static bool matches_response(const uint8_t *p, uint16_t n) {
    const uint8_t *tx = storage.att.tx;
    if (n == 5 && p[0] == 1 && p[1] == tx[0]) return true;
    switch (tx[0]) {
        case 0x06: return p[0] == 0x07;
        case 0x08: return p[0] == 0x09;
        case 0x0a: return p[0] == 0x0b;
        case 0x12: return n == 1 && p[0] == 0x13;
        default: return false;
    }
}
static bool guarded_write_ready(void) {
    const uint8_t *tx = storage.att.tx;
    if (group_query(tx,tx_length))
        return group_epoch == aacp_case_lookup_epoch() && group_lease == dongle_case_finder_lease() &&
            l2cap_get_remote_mtu_for_local_cid(att_cid) >= 128 && !dongle_playback_transitioning();
    if ((tx[0] == 0x12 || tx[0] == 0x52) && write_owner != aacp_media_controls_epoch()) return false;
    // The host's confirmed self-check request is a one-byte ASCII '1' Write
    // Request. Recheck at the radio boundary, including after send retries.
    if (tx_length != 4 || tx[0] != 0x12 || tx[3] != '1') return true;
    if (get_usb_streaming() || check_is_streaming() || dongle_playback_transitioning() || usb_mic_requested() ||
        aacp_mic_active() || phone_sink_connected()) return false;
    uint8_t ears[40];
    static const uint8_t header[] = {4,0,4,0,6,0};
    uint16_t length = aacp_research_cached(5, ears, sizeof(ears));
    return length >= 16 && dongle_u32(ears) <= 30000u &&
           memcmp(ears + 8, header, sizeof(header)) == 0 && ears[14] == 2 && ears[15] == 2;
}
static void packet_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t n) {
    if (type == L2CAP_DATA_PACKET) {
        if (!att_cid || !opened || channel != att_cid) return;
        dongle_att_poll();
        if (!att_cid) return;
        if (n == 0 || n > DONGLE_ATT_MAX) { fail(); return; }
        if (n >= 3 && p[0] == 0x1b && little_endian_read_16(p, 1)) return;
        if (p[0] == 0x1d && n >= 3) {
            // Confirm all indications on this bearer, but never treat one
            // as a response to an unrelated settings transaction.
            if (group_handle && little_endian_read_16(p,1) == group_handle) {
                group_handle = 0;
                if (n == 119 && p[3] == 1 && btstack_run_loop_get_time_ms() - group_started < 1500u &&
                    group_lease == dongle_case_finder_lease())
                    aacp_case_accept(group_epoch,p+4,n-4);
            }
            if (!confirm_indication) confirm_started = btstack_run_loop_get_time_ms();
            confirm_indication = true;
            l2cap_request_can_send_now_event(att_cid);
            return;
        }
        if (!pending || !sent || !matches_response(p, n)) { fail(); return; }
        if (group_query(storage.att.tx,tx_length) && p[0] == 0x13) {
            group_handle = little_endian_read_16(storage.att.tx,1);
            group_started = btstack_run_loop_get_time_ms();
        }
        memcpy(storage.att.rx, p, n);
        rx_length = n;
        pending = false;
        result = DONGLE_ATT_DONE;
        return;
    }
    if (type != HCI_EVENT_PACKET || n < 2 || (unsigned)p[1] + 2 != n) return;
    switch (hci_event_packet_get_type(p)) {
        case L2CAP_EVENT_CHANNEL_OPENED: {
            if (n < 21) return;
            uint16_t cid = l2cap_event_channel_opened_get_local_cid(p);
            uint8_t status = l2cap_event_channel_opened_get_status(p);
            bd_addr_t address;
            l2cap_event_channel_opened_get_address(p, address);
            if (!pending || !att_cid || cid != att_cid || !same_peer() || memcmp(address, peer, sizeof(peer))) {
                if (!status) l2cap_disconnect(cid);
                return;
            }
            if (status) { fail(); return; }
            opened = true;
            l2cap_request_can_send_now_event(att_cid);
            break;
        }
        case L2CAP_EVENT_CAN_SEND_NOW:
            if (n < 4 || !opened || l2cap_event_can_send_now_get_local_cid(p) != att_cid) return;
            if (confirm_indication) {
                if (btstack_run_loop_get_time_ms() - confirm_started >= 1000u) { fail(); return; }
                uint8_t confirmation = 0x1e;
                if (!same_peer()) { fail(); return; }
                if (l2cap_send(att_cid,&confirmation,1) == ERROR_CODE_SUCCESS) confirm_indication = false;
                if (confirm_indication || (pending && !sent)) l2cap_request_can_send_now_event(att_cid);
                return;
            }
            if (!pending || sent) return;
            if (!same_peer() || !dongle_rpc_transport_current() || usb_mic_requested() || aacp_mic_active() ||
                (uint32_t)(btstack_run_loop_get_time_ms()-started)>=ATT_TIMEOUT_MS ||
                tx_length > l2cap_get_remote_mtu_for_local_cid(att_cid) ||
                !guarded_write_ready()) { fail(); return; }
            if (l2cap_send(att_cid, storage.att.tx, tx_length) != ERROR_CODE_SUCCESS) {
                l2cap_request_can_send_now_event(att_cid);
                return;
            }
            sent = true;
            if (group_query(storage.att.tx,tx_length)) group_requested = true;
            if (storage.att.tx[0] == 0x52) { pending = false; result = DONGLE_ATT_DONE; }
            break;
        case L2CAP_EVENT_CHANNEL_CLOSED:
            if (n >= 4 && att_cid && l2cap_event_channel_closed_get_local_cid(p) == att_cid) {
                att_cid = 0;
                opened = sent = false;
                confirm_indication = group_requested = false;
                group_handle = 0;
                // A valid reply may precede the peer's idle close before the main loop takes it.
                if (result != DONGLE_ATT_DONE) fail();
            }
            break;
        default: break;
    }
}
