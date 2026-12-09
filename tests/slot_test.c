// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include "../src/diagnostic_report.h"
#include "../src/slot_storage.c"

uint8_t legacy_flash[PICO_FLASH_SIZE_BYTES];
static uint8_t value[32];
static unsigned length, stores;
static uint8_t policy_value[32];
static unsigned policy_length, policy_stores;
static bool available, fail_store, corrupt_store;
static const uint8_t first[6] = {0x10, 2, 3, 4, 5, 6};
static const uint8_t second[6] = {0x20, 8, 9, 10, 11, 12};

static int get(void *context, uint32_t tag, uint8_t *buffer, uint32_t size) {
    assert(context == &value && (tag == SLOT_TAG || tag == RECONNECT_TAG));
    unsigned count=tag==SLOT_TAG?length:policy_length;
    if (buffer == NULL) return (int)count;
    if (size > count) size = count;
    memcpy(buffer, tag==SLOT_TAG?value:policy_value, size);
    return (int)size;
}
static int store(void *context, uint32_t tag, const uint8_t *data, uint32_t size) {
    assert(context == &value && ((tag == SLOT_TAG && size == 14) || (tag==RECONNECT_TAG && size==2)));
    if(tag==SLOT_TAG)stores++;else policy_stores++;
    if (fail_store) return 2;
    uint8_t *out=tag==SLOT_TAG?value:policy_value;
    memcpy(out, data, size);
    if(tag==SLOT_TAG)length=size;else policy_length=size;
    if (corrupt_store) out[tag==SLOT_TAG?2:1] ^= 1;
    return 0;
}
static const btstack_tlv_t impl = {get, store, NULL};
void btstack_tlv_get_instance(const btstack_tlv_t **tlv, void **context) {
    *tlv = available ? &impl : NULL;
    *context = &value;
}
static void reset(void) {
    memset(legacy_flash, 0xff, sizeof(legacy_flash));
    memset(value, 0, sizeof(value));
    length = stores = 0;
    policy_length=policy_stores=0;memset(policy_value,0,sizeof(policy_value));
    available = true;
    fail_store = corrupt_store = false;
}
static void expect_mac(bool left, const uint8_t expected[6]) {
    uint8_t mac[6];
    if (left) read_slot1_mac(mac);
    else read_slot2_mac(mac);
    assert(memcmp(mac, expected, 6) == 0);
}
typedef struct { uint32_t terminal_generation; } bootsel_request_t;
static jmp_buf entered_bootrom;
static unsigned usb_ticks, radio_stops, storage_messages, report_replies;
static void cyw43_arch_deinit(void) { ++radio_stops; }
static void tinyusb_task(void) { assert(radio_stops == 1); ++usb_ticks; }
static uint32_t debug_cdc_terminal_generation(void) { return usb_ticks >= 10 ? 7 : 6; }
static bool debug_cdc_terminal_connected(void) { return usb_ticks >= 10; }
static bool debug_cdc_output_pending(void) { return usb_ticks < 15; }
static bool debug_cdc_report_ready(void) { return usb_ticks == 20; }
static int report_write(const char *format, ...) {
    va_list args;
    char row[128];
    va_start(args, format);
    vsnprintf(row, sizeof(row), format, args);
    va_end(args);
    assert(strstr(row, "USB recovery"));
    ++report_replies;
    return 0;
}
static void debug_cdc_report_poll(bool (*emit)(char, unsigned, diagnostic_write_t)) {
    assert(emit('t', 0, report_write));
}
static uint32_t get_absolute_time(void) { return usb_ticks; }
static uint32_t to_ms_since_boot(uint32_t time) { return time; }
static void sleep_ms(unsigned ms) { assert(ms == 1 && usb_ticks < 30); }
static bool bootsel_request_poll(bootsel_request_t *state, uint32_t now) {
    state->terminal_generation = debug_cdc_terminal_generation();
    return now == 25;
}
static void bootsel_enter_if_current(uint32_t generation) {
    assert(generation == 7 && usb_ticks == 25);
    longjmp(entered_bootrom, 1);
}
static int storage_status(const char *line) {
    assert(strstr(line, "USB recovery") && !debug_cdc_output_pending());
    ++storage_messages;
    return 0;
}
#define puts storage_status
#include "main_pairing_storage.inc"
#undef puts
static void test_storage_recovery(void) {
    reset();
    require_pairing_storage(); // Healthy empty store starts normally.
    assert(!usb_ticks && !radio_stops && !stores);
    for (unsigned bad = 0; bad < 2; ++bad) {
        reset();
        length = 14; value[0] = bad ? 1 : 2; value[1] = bad ? 3 : 1;
        memcpy(value+2, first, 6); memcpy(value+8, second, 6);
        uint8_t before[sizeof(value)];
        memcpy(before, value, sizeof(value));
        usb_ticks = radio_stops = storage_messages = report_replies = 0;
        if (!setjmp(entered_bootrom)) {
            require_pairing_storage();
            assert(false); // Invalid records must never fall through to radio startup.
        }
        assert(radio_stops == 1 && storage_messages == 1 && report_replies == 1 && !stores);
        assert(!memcmp(before, value, sizeof(value)));
    }
}
int main(void) {
    test_storage_recovery();
    const uint8_t empty[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    reset();
    assert(read_uint8_last_flash() == 1 && stores == 0);
    expect_mac(true, empty);
    reset();
    bool automatic=true;
    assert(read_reconnect_policy(&automatic) && !automatic && !policy_stores);
    assert(write_reconnect_policy(false) && !policy_stores);
    assert(write_slot1_mac(first) && write_slot2_mac(second) && write_uint8_last_flash(2));
    unsigned previous_stores=stores;
    assert(write_reconnect_policy(true) && policy_stores==1);
    assert(write_reconnect_policy(true) && policy_stores==1);
    assert(read_reconnect_policy(&automatic) && automatic);
    assert(write_reconnect_policy(false) && policy_stores==2);
    assert(read_uint8_last_flash()==2 && stores==previous_stores);
    expect_mac(true,first);expect_mac(false,second);
    fail_store=true;assert(!write_reconnect_policy(true));
    assert(read_reconnect_policy(&automatic) && !automatic);
    fail_store=false;corrupt_store=true;assert(!write_reconnect_policy(true));
    for(unsigned bad=0;bad<4;++bad) {
        reset();policy_length=bad==0?1:bad==1?3:2;
        policy_value[0]=bad==2?2:1;policy_value[1]=bad==3?2:0;
        assert(!read_reconnect_policy(&automatic) && !automatic);
        assert(!write_reconnect_policy(true) && !policy_stores);
    }
    reset();available=false;
    assert(!read_reconnect_policy(&automatic) && !automatic && !write_reconnect_policy(true));
    assert(!read_reconnect_policy(NULL));
    reset();
    assert(write_slot1_mac(first) && stores == 1);
    assert(write_slot1_mac(first) && stores == 1);
    assert(write_uint8_last_flash(2) && stores == 2);
    assert(write_uint8_last_flash(2) && stores == 2);
    assert(write_slot2_mac(second) && stores == 3);
    assert(read_uint8_last_flash() == 2);
    expect_mac(true, first);
    expect_mac(false, second);
    assert(!write_uint8_last_flash(0) && !write_uint8_last_flash(3));
    assert(!write_slot1_mac(NULL) && stores == 3);
    fail_store = true;
    assert(!write_uint8_last_flash(1));
    assert(read_uint8_last_flash() == 2);
    expect_mac(true, first);
    fail_store = false;
    corrupt_store = true;
    assert(!write_uint8_last_flash(1));

    reset();
    memcpy(legacy_flash + LEGACY_PAGE, first, 6);
    memcpy(legacy_flash + LEGACY_PAGE + 6, second, 6);
    legacy_flash[LEGACY_PAGE + FLASH_PAGE_SIZE - 1] = 2;
    uint8_t before[PICO_FLASH_SIZE_BYTES];
    memcpy(before, legacy_flash, sizeof(before));
    assert(read_uint8_last_flash() == 2 && stores == 0);
    expect_mac(true, first);
    expect_mac(false, second);
    assert(write_uint8_last_flash(2) && stores == 1); // Migrate even if this field is unchanged.
    assert(memcmp(before, legacy_flash, sizeof(before)) == 0);
    memset(legacy_flash, 0, sizeof(legacy_flash));
    expect_mac(true, first); // New records take precedence over the untouched legacy sector.
    expect_mac(false, second);

    for (unsigned bad_length = 13; bad_length <= 15; ++bad_length) {
        reset();
        length = bad_length;
        value[0] = 9; // Unknown version or wrong length must not be silently overwritten.
        value[1] = 1;
        assert(read_uint8_last_flash() == 0xff);
        expect_mac(true, empty);
        assert(!write_slot1_mac(first) && stores == 0);
    }
    reset();
    length = 14;
    value[0] = 1;
    value[1] = 3;
    assert(!write_uint8_last_flash(1) && stores == 0);
    available = false;
    assert(read_uint8_last_flash() == 0xff && !write_slot1_mac(first));
    expect_mac(true, empty);
    puts("slot TLV: migration, verified reconnect policy, peer preservation and failed/unknown storage passed");
}
