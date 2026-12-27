// SPDX-License-Identifier: GPL-3.0-only
// Exercise the pinned HCI state machine and real case sender with a simulated
// controller. Include hci.c to seed a running stack and inspect its fixed pool.
#include <assert.h>
#include <stdio.h>
#include "hci.c"
#include "src/btstack/btstack_hci.h"
#include "src/btstack/case_find.h"

static bd_addr_t pair = {0x24,1,2,3,4,5};
static bd_addr_t phone = {0x24,1,2,3,4,6};
static ble_scan_report_t report = {.address={0x24,11,12,13,14,15}, .rssi=-56, .rssi_valid=true};
static uint32_t now;
static uint16_t opcode;
static bool checking_scan;
static uint16_t scan_value;
static unsigned sends;
static void (*deliver)(uint8_t, uint8_t *, uint16_t);
static btstack_context_callback_registration_t *pending;
static void register_transport(void (*cb)(uint8_t, uint8_t *, uint16_t)) { deliver = cb; }
static int send_command(uint8_t kind, uint8_t *p, int size) {
    // No ACL, ATT, pairing or other commands on this path.
    assert(kind == HCI_COMMAND_DATA_PACKET && size >= 3);
    if (checking_scan) assert(!opcode); // Only one command credit, restored by Command Complete.
    opcode = little_endian_read_16(p, 0);
    bd_addr_t address;
    switch (opcode) {
        case HCI_OPCODE_HCI_LE_SET_SCAN_PARAMETERS:
            assert(checking_scan && size == 10 && p[2] == 7 && p[3] == 0);
            assert(little_endian_read_16(p, 4) == 480 && p[8] == BD_ADDR_TYPE_LE_PUBLIC && p[9] == 0);
            scan_value = little_endian_read_16(p, 6);
            return 0;
        case HCI_OPCODE_HCI_LE_SET_SCAN_ENABLE:
            assert(checking_scan && size == 5 && p[2] == 2 && p[4] == 0);
            scan_value = p[3];
            return 0;
        case HCI_OPCODE_HCI_LE_CREATE_CONNECTION:
            assert(size == 28 && p[7] == 0 && p[8] == BD_ADDR_TYPE_LE_PUBLIC);
            reverse_bd_addr(p + 9, address);
            assert(!memcmp(address, report.address, 6));
            break;
        case HCI_OPCODE_HCI_CREATE_CONNECTION: // Deliberate phone reconnect in the last test.
            assert(size >= 9);
            reverse_bd_addr(p + 3, address);
            assert(!memcmp(address, phone, 6));
            break;
        case HCI_OPCODE_HCI_LE_CREATE_CONNECTION_CANCEL:
            break;
        case HCI_OPCODE_HCI_DISCONNECT:
            assert(size == 6 && little_endian_read_16(p, 3) == 0x40);
            break;
        default: assert(false);
    }
    ++sends;
    return 0;
}
static const hci_transport_t transport = {
    .name="simulator", .register_packet_handler=register_transport, .send_packet=send_command
};
static void on_event(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    if (type == HCI_EVENT_PACKET) case_find_hci_event(packet, size);
}
static btstack_packet_callback_registration_t rec = {.callback=on_event};
bool bt_hci_case_available(const uint8_t address[6]) { return !memcmp(address, report.address, 6); }
bool bt_hci_selected_bond(const uint8_t address[6]) { return !memcmp(address, pair, 6); }
bd_addr_t *get_device_addr(void) { return &pair; }
bool ble_scan_observing(void) { return hci_stack->le_scanning_active; }
uint64_t dongle_uptime_ms(void) { return now; }
uint32_t btstack_run_loop_get_time_ms(void) { return now; }
void btstack_run_loop_set_timer_context(btstack_timer_source_t *t, void *ctx) { t->context=ctx; }
void btstack_run_loop_set_timer_handler(btstack_timer_source_t *t, void (*p)(btstack_timer_source_t *)) { t->process=p; }
void *btstack_run_loop_get_timer_context(btstack_timer_source_t *t) { return t->context; }
void btstack_run_loop_set_timer(btstack_timer_source_t *t, uint32_t ms) { t->timeout=now+ms; }
void btstack_run_loop_add_timer(btstack_timer_source_t *t) { (void)t; }
int btstack_run_loop_remove_timer(btstack_timer_source_t *t) { (void)t; return 0; }
void btstack_run_loop_execute_on_main_thread(btstack_context_callback_registration_t *reg) {
    assert(!pending);
    pending = reg;
}
static void pump(void) {
    while (pending) {
        btstack_context_callback_registration_t *cb = pending;
        pending = NULL;
        cb->callback(cb->context);
    }
}
#define EMIT(data) do { pump(); deliver(HCI_EVENT_PACKET, data, sizeof(data)); pump(); } while (0)
static void complete_scan(uint16_t expected, uint16_t value) {
    assert(opcode == expected && scan_value == value && !hci_stack->num_cmd_packets);
    uint8_t p[] = {HCI_EVENT_COMMAND_COMPLETE, 4, 1, opcode, opcode >> 8, ERROR_CODE_SUCCESS};
    opcode = 0;
    EMIT(p);
}
static void scan_transitions(void) {
    checking_scan = true;
    assert(gap_set_scan_params(0, 480, 48, 0) == ERROR_CODE_SUCCESS);
    gap_set_scan_duplicate_filter(false);
    gap_start_scan();
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_PARAMETERS, 48);
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_ENABLE, 1);
    assert(!opcode && ble_scan_observing());

    // A live window change must stop scanning before changing the parameters.
    assert(gap_set_scan_params(0, 480, 12, 0) == ERROR_CODE_SUCCESS);
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_ENABLE, 0);
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_PARAMETERS, 12);
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_ENABLE, 1);
    assert(!opcode && ble_scan_observing());

    // Pause while the restore is in flight. Its completion must not restart scanning.
    assert(gap_set_scan_params(0, 480, 48, 0) == ERROR_CODE_SUCCESS);
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_ENABLE, 0);
    gap_stop_scan();
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_PARAMETERS, 48);
    assert(!opcode && !ble_scan_observing());
    gap_start_scan();
    complete_scan(HCI_OPCODE_HCI_LE_SET_SCAN_ENABLE, 1);
    assert(!opcode && ble_scan_observing() && !sends);
    checking_scan = false;
    puts("PASS pinned SDK passive scan window changes and mid-transition pause");
}
static void start(void) {
    report.received_ms = now;
    opcode = 0;
    assert(case_find_start(&report) && opcode == HCI_OPCODE_HCI_LE_CREATE_CONNECTION);
}
static void status(uint8_t code) {
    uint8_t p[] = {HCI_EVENT_COMMAND_STATUS, 4, code, 1, opcode, opcode >> 8};
    EMIT(p);
}
static void cancel_complete(uint8_t code) {
    assert(opcode == HCI_OPCODE_HCI_LE_CREATE_CONNECTION_CANCEL);
    uint8_t p[] = {HCI_EVENT_COMMAND_COMPLETE, 4, 1, opcode, opcode >> 8, code};
    EMIT(p);
}
static void connect_event(uint8_t code, bool with_address) {
    uint8_t p[21] = {HCI_EVENT_LE_META, 19, HCI_SUBEVENT_LE_CONNECTION_COMPLETE, code,
                     0x40,0,HCI_ROLE_MASTER,BD_ADDR_TYPE_LE_PUBLIC,0,0,0,0,0,0,24,0,0,0,72,0,0};
    if (with_address) reverse_bd_addr(report.address, p + 8);
    else memset(p + 4, 0, sizeof(p) - 4);
    EMIT(p);
}
static void expect_free(void) {
    assert(!case_find_busy() && !hci_connection_for_bd_addr_and_type(report.address, BD_ADDR_TYPE_LE_PUBLIC));
    assert(!gap_get_outgoing_le_connection());
    assert(hci_stack->le_connecting_state == LE_CONNECTING_IDLE);
    assert(hci_stack->le_connecting_request == LE_CONNECTING_IDLE);
    assert(hci_connection_for_handle(1) && ble_scan_observing());
}
static void accept_and_close(bool enhanced) {
    if (enhanced) {
        // The SDK maps an enhanced public identity completion back to the
        // pending public address, leaving the reported type in the GAP event.
        uint8_t p[33] = {HCI_EVENT_LE_META, 31, HCI_SUBEVENT_LE_ENHANCED_CONNECTION_COMPLETE_V1,
                         0,0x40,0,HCI_ROLE_MASTER,BD_ADDR_TYPE_LE_PUBLIC_IDENTITY,[26]=24,[30]=72};
        reverse_bd_addr(report.address, p + 8);
        EMIT(p);
    } else connect_event(0, true);
    assert(opcode == HCI_OPCODE_HCI_DISCONNECT);
    status(0);
    uint8_t closed[] = {HCI_EVENT_DISCONNECTION_COMPLETE, 4, 0, 0x40, 0, 0x13};
    EMIT(closed);
    expect_free();
    assert(hci_connection_for_handle(2));
}
static void rejected_close(bool failed_event) {
    start(); status(0); connect_event(0, true);
    assert(opcode == HCI_OPCODE_HCI_DISCONNECT);
    unsigned before = sends;
    if (failed_event) {
        status(0);
        // A later rejection for another link must not trigger our retry.
        status(ERROR_CODE_COMMAND_DISALLOWED);
        now += 1000; case_find_poll(false); assert(sends == before);
        uint8_t failed[] = {HCI_EVENT_DISCONNECTION_COMPLETE, 4, ERROR_CODE_COMMAND_DISALLOWED, 0x40, 0, 0x13};
        EMIT(failed);
    } else status(ERROR_CODE_COMMAND_DISALLOWED);
    now += 999; case_find_poll(false); assert(sends == before);
    ++now; case_find_poll(false);
    assert(sends == before + 1 && opcode == HCI_OPCODE_HCI_DISCONNECT);
    status(failed_event ? ERROR_CODE_COMMAND_DISALLOWED : 0);
    now += 1000; case_find_poll(false); assert(sends == before + 1);
    uint8_t closed[] = {HCI_EVENT_DISCONNECTION_COMPLETE, 4, 0, 0x40, 0, 0x13};
    EMIT(closed);
    expect_free();
    assert(hci_connection_for_handle(2));
}
int main(void) {
    btstack_memory_init();
    hci_init(&transport, NULL);
    hci_stack->state = HCI_STATE_WORKING;
    hci_stack->num_cmd_packets = 1;
    hci_stack->gap_tasks_classic = 0;
    scan_transitions();
    hci_add_event_handler(&rec);
    hci_connection_t *c = create_connection_for_bd_addr_and_type(pair, BD_ADDR_TYPE_ACL, HCI_ROLE_MASTER);
    assert(c);
    c->state = OPEN; c->con_handle = 1;
    c = create_connection_for_bd_addr_and_type(phone, BD_ADDR_TYPE_ACL, HCI_ROLE_SLAVE);
    assert(c);
    c->state = OPEN; c->con_handle = 2;

    // A full controller pool is a refusal, never an excuse to drop an ACL.
    const bd_addr_t third = {0x24,1,2,3,4,7};
    c = create_connection_for_bd_addr_and_type(third, BD_ADDR_TYPE_ACL, HCI_ROLE_MASTER);
    assert(c);
    c->state = OPEN; c->con_handle = 3;
    assert(!case_find_start(&report) && !sends);
    uint8_t other_closed[] = {HCI_EVENT_DISCONNECTION_COMPLETE, 4, 0, 3, 0, 0x13};
    EMIT(other_closed);
    expect_free();
    for (int i = 0; i < 3; ++i) {
        start(); status(0); accept_and_close(i == 2);
    }
    assert(case_find_successes() == 3 && sends == 6);

    // Cancel before command credit is available, then after a radio timeout.
    hci_stack->num_cmd_packets = 0;
    assert(case_find_start(&report));
    case_find_cancel(); expect_free();
    assert(sends == 6);
    hci_stack->num_cmd_packets = 1;
    start(); status(0); now += 4000; case_find_poll(true);
    cancel_complete(0); connect_event(ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER, false);
    now += 1000; case_find_poll(false); expect_free();

    // A late success still closes, without renewing the search.
    start(); status(0); case_find_cancel();
    cancel_complete(ERROR_CODE_COMMAND_DISALLOWED); accept_and_close(false);
    assert(case_find_successes() == 3);
    start(); status(ERROR_CODE_COMMAND_DISALLOWED);
    now += 4000; case_find_poll(true); expect_free();

    // Previously 0x3e left the only free slot occupied and sent a spurious cancel.
    for (int i = 0; i < 2; ++i) {
        start(); status(0);
        connect_event(ERROR_CODE_CONNECTION_FAILED_TO_BE_ESTABLISHED, i == 0);
        now += 4000; case_find_poll(true); expect_free();
        assert(opcode == HCI_OPCODE_HCI_LE_CREATE_CONNECTION && case_find_successes() == 3);
    }
    start(); status(0); accept_and_close(false);
    assert(case_find_successes() == 4);
    rejected_close(false);
    rejected_close(true);

    // A rejected classic reconnect must not erase the pending direct LE state.
    uint8_t closed[] = {HCI_EVENT_DISCONNECTION_COMPLETE, 4, 0, 2, 0, 0x13};
    EMIT(closed);
    start(); status(0);
    assert(gap_connect(phone, BD_ADDR_TYPE_ACL) == ERROR_CODE_SUCCESS);
    assert(opcode == HCI_OPCODE_HCI_CREATE_CONNECTION);
    status(ERROR_CODE_COMMAND_DISALLOWED);
    assert(!hci_connection_for_bd_addr_and_type(phone, BD_ADDR_TYPE_ACL));
    assert(hci_stack->le_connecting_state == LE_CONNECTING_DIRECT);
    case_find_cancel(); cancel_complete(0); connect_event(ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER, false);
    now += 1000; case_find_poll(false); expect_free();
    puts("PASS pinned SDK case search, cancellation, terminal failures, slot reuse and classic isolation");
    return 0;
}
