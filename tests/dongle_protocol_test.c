// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#include "../src/tinyusb/dongle_protocol.h"

static void battery_observations(void) {
    dongle_readback_t state;
    dongle_readback_clear(&state);
    for (unsigned slot = 0; slot < 3; ++slot)
        assert(state.raw_level[slot] == 255 && state.raw_status[slot] == 255 && !state.revision[slot]);

    const uint8_t policies[] = {4,0,4,0,4,0,3, 4,1,80,5,0, 2,1,79,6,0, 8,1,100,0,0};
    dongle_readback_packet(&state, policies, sizeof(policies), 100);
    assert(!state.charging && state.raw_status[0] == 5 && state.raw_status[1] == 6 && state.raw_status[2] == 0);
    for (unsigned slot = 0; slot < 3; ++slot)
        assert(state.known[slot] && state.revision[slot] == 1 && state.updated[slot] == 100);

    const uint8_t charging[] = {4,0,4,0,4,0,1, 2,1,82,1,0};
    dongle_readback_packet(&state, charging, sizeof(charging), 200);
    assert(state.charging == 2 && state.revision[1] == 2 && state.updated[1] == 200);
    assert(state.raw_level[0] == 80 && state.raw_status[0] == 5 && state.revision[0] == 1 && state.updated[0] == 100);
    assert(state.raw_level[2] == 100 && state.raw_status[2] == 0 && state.revision[2] == 1 && state.updated[2] == 100);
    dongle_readback_packet(&state, charging, sizeof(charging), 250);
    assert(state.revision[1] == 3 && dongle_readback_age(&state, 1, 300) == 50);

    const uint8_t unavailable[] = {4,0,4,0,4,0,2, 4,1,77,4,0, 2,1,255,1,0};
    dongle_readback_packet(&state, unavailable, sizeof(unavailable), 300);
    assert(!state.charging && state.battery[0] == 255 && state.raw_level[0] == 77 && state.raw_status[0] == 4);
    assert(state.battery[1] == 255 && state.raw_level[1] == 255 && state.raw_status[1] == 1);
    assert(state.known[0] && state.known[1] && state.revision[0] == 2 && state.revision[1] == 4);

    const uint8_t unknown_status[] = {4,0,4,0,4,0,1, 8,1,44,0xfe,0};
    dongle_readback_packet(&state, unknown_status, sizeof(unknown_status), 400);
    assert(state.raw_level[2] == 44 && state.raw_status[2] == 0xfe && state.revision[2] == 2 && !state.charging);
    dongle_readback_t before = state;
    const uint8_t duplicate[] = {4,0,4,0,4,0,3, 4,1,12,1,0, 8,1,13,2,0, 4,1,14,5,0};
    const uint8_t invalid_level[] = {4,0,4,0,4,0,2, 2,1,13,1,0, 8,1,101,2,0};
    const uint8_t invalid_unknown[] = {4,0,4,0,4,0,2, 2,1,13,1,0, 0x7f,1,254,2,0};
    const uint8_t no_components[] = {4,0,4,0,4,0,0};
    const uint8_t trailing[] = {4,0,4,0,4,0,1, 4,1,13,1,0, 0};
    dongle_readback_packet(&state, duplicate, sizeof(duplicate), 500);
    assert(!memcmp(&state, &before, sizeof(state)));
    dongle_readback_packet(&state, invalid_level, sizeof(invalid_level), 500);
    assert(!memcmp(&state, &before, sizeof(state)));
    dongle_readback_packet(&state, invalid_unknown, sizeof(invalid_unknown), 500);
    assert(!memcmp(&state, &before, sizeof(state)));
    dongle_readback_packet(&state, no_components, sizeof(no_components), 500);
    assert(!memcmp(&state, &before, sizeof(state)));
    dongle_readback_packet(&state, trailing, sizeof(trailing), 500);
    assert(!memcmp(&state, &before, sizeof(state)));
    for (unsigned size = 0; size < sizeof(policies); ++size) {
        dongle_readback_packet(&state, policies, size, 500);
        assert(!memcmp(&state, &before, sizeof(state)));
    }
    // Unknown components do not alias a supported component or refresh its receipt.
    const uint8_t unknown_components[] = {4,0,4,0,4,0,2, 0x7f,1,22,1,0, 0x7f,1,23,2,0};
    dongle_readback_packet(&state, unknown_components, sizeof(unknown_components), 600);
    assert(!memcmp(&state, &before, sizeof(state)));
    state.revision[1] = UINT32_MAX;
    dongle_readback_packet(&state, charging, sizeof(charging), 700);
    assert(state.revision[1] == 1 && state.raw_level[1] == 82 && state.updated[1] == 700);
}

int main(void) {
    battery_observations();
    uint8_t command[64];
    dongle_header(command); command[7] = 3; command[22] = 2;
    dongle_put32(command + 18, 0xabcdef01);
    assert(dongle_u32(command + 18) == 0xabcdef01);
    assert(dongle_command_valid(command, sizeof(command)));
    for (unsigned i = 0; i < sizeof(command); ++i) assert(!dongle_command_valid(command, i));
    command[5]++; assert(!dongle_command_valid(command, sizeof(command))); command[5]--;
    command[63] = 1; assert(!dongle_command_valid(command, sizeof(command))); command[63] = 0;
    command[22] = 4; assert(!dongle_command_valid(command, sizeof(command)));
    command[7] = 1; command[22] = 0; assert(dongle_command_valid(command, sizeof(command)));
    command[7] = 0x58; assert(!dongle_command_valid(command, sizeof(command)));
    dongle_readback_t readback;
    dongle_readback_clear(&readback);
    assert(readback.battery[0] == 255 && !readback.known[0]);
    uint8_t battery[] = {4,0,4,0,4,0,3, 4,1,95,1,0, 2,1,91,2,0, 8,1,62,5,0};
    for (unsigned i = 0; i < sizeof(battery); ++i) dongle_readback_packet(&readback, battery, i, 10);
    assert(!readback.known[0]);
    dongle_readback_packet(&readback, battery, sizeof(battery), 20);
    assert(readback.battery[0] == 95 && readback.battery[1] == 91 && readback.battery[2] == 62);
    assert(readback.charging == 1 && readback.updated[0] == 20);
    assert(dongle_readback_age(&readback,0,20)==0);
    assert(dongle_readback_age(&readback,0,20+UINT64_C(0xffffffff))==UINT32_MAX-1u);
    assert(dongle_readback_age(&readback,0,20+(UINT64_C(1)<<33))==UINT32_MAX-1u);
    uint8_t absent[] = {4,0,4,0,4,0,1, 2,1,255,4,0};
    dongle_readback_packet(&readback, absent, sizeof(absent), 100);
    assert(readback.battery[1] == 255 && readback.updated[1] == 100 && readback.updated[0] == 20);
    battery[9] = 20; battery[19] = 101;
    dongle_readback_packet(&readback, battery, sizeof(battery), 200);
    assert(readback.battery[0] == 95 && readback.updated[0] == 20); // no partial mutation
    uint8_t anc[] = {4,0,4,0,9,0,0x0d,3,0,0,0};
    dongle_readback_packet(&readback, anc, sizeof(anc), 200);
    assert(readback.anc == 3);
    anc[8] = 1; dongle_readback_packet(&readback, anc, sizeof(anc), 210);
    assert(readback.anc == 3);
    dongle_readback_clear(&readback); assert(!readback.anc && !readback.known[1]);
    assert(dongle_readback_age(&readback,1,UINT64_MAX)==UINT32_MAX);
    battery[19]=62;
    dongle_readback_packet(&readback,battery,sizeof(battery),(UINT64_C(1)<<32)+100);
    assert(readback.updated[2]==(UINT64_C(1)<<32)+100);
    assert(dongle_readback_age(&readback,2,(UINT64_C(1)<<32)+125)==25);
    puts("dongle protocol: bounded commands, readback, stale components and malformed packets passed");
}
