// SPDX-License-Identifier: GPL-3.0-only
#include <string.h>

#include "hardware/sync.h"
#include "pico/time.h"
#include "tusb.h"
#include "motion_usb.h"
#include "uac.h"
#include "../btstack/btstack_aacp.h"

// The USB task and BTstack both run on core 0. Keep this mailbox newest-only.
static uint32_t serial, lease, renewed, arrived, revision;
static uint32_t submitted, completed, mic_generation;
static uint8_t requested_rate;
static volatile bool pending;
static uint8_t latest[USB_MOTION_SIZE];

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void expire(uint32_t now) {
    if (lease && (uint32_t)(now - renewed) >= 3000u) {
        lease = 0;
        pending = false;
    }
}

void usb_motion_reset(void) {
    uint32_t irq = save_and_disable_interrupts();
    lease = 0;
    pending = false;
    restore_interrupts(irq);
}

void usb_motion_set_rate(uint8_t rate) {
    if (rate != 0 && rate != 30 && rate != 50 && rate != 100) return;
    if (rate == 0) {
        usb_motion_reset();
        return;
    }
    uint32_t irq = save_and_disable_interrupts();
    uint32_t now = now_ms();
    expire(now);
    if (!lease || requested_rate != rate) {
        if (!++serial) ++serial;
        lease = serial;
        requested_rate = rate;
        pending = false;
    }
    renewed = now;
    restore_interrupts(irq);
}

uint32_t usb_motion_lease(uint8_t *rate) {
    uint32_t irq = save_and_disable_interrupts();
    expire(now_ms());
    uint32_t current = lease;
    *rate = current ? requested_rate : 0;
    restore_interrupts(irq);
    return current;
}

uint8_t usb_motion_rate(void) {
    uint8_t rate;
    usb_motion_lease(&rate);
    return rate;
}

void usb_motion_invalidate(void) {
    uint32_t irq = save_and_disable_interrupts();
    pending = false;
    restore_interrupts(irq);
}

void usb_motion_publish(uint32_t owner, const uint8_t report[USB_MOTION_SIZE]) {
    uint32_t irq = save_and_disable_interrupts();
    uint32_t now = now_ms();
    expire(now);
    if (owner && owner == lease) {
        memcpy(latest, report, sizeof(latest));
        arrived = now;
        mic_generation = usb_mic_request_generation();
        ++revision;
        pending = true;
    }
    restore_interrupts(irq);
}

void usb_motion_task(void) {
    // An IRQ can publish after the empty check. The next USB tick picks it up.
    if (!pending || !tud_hid_ready()) return;
    uint8_t report[USB_MOTION_SIZE];
    uint32_t irq = save_and_disable_interrupts();
    uint32_t now = now_ms();
    expire(now);
    // The USB tick can see capture open and close before the Bluetooth poll.
    bool fresh = pending && (uint32_t)(now - arrived) <= 100u && usb_audio_available() &&
                 aacp_audio_owned() && !usb_mic_requested() && mic_generation == usb_mic_request_generation();
    uint32_t copied = revision;
    if (fresh) memcpy(report, latest, sizeof(report));
    else pending = false;
    restore_interrupts(irq);
    if (fresh && tud_hid_report(USB_MOTION_INPUT_ID, report, sizeof(report))) {
        irq = save_and_disable_interrupts();
        ++submitted;
        if (revision == copied) pending = false;
        restore_interrupts(irq);
    }
}

void usb_motion_completed(void) {
    ++completed;
}

usb_motion_counts_t usb_motion_counts(void) {
    uint32_t irq = save_and_disable_interrupts();
    usb_motion_counts_t counts = {revision, submitted, completed};
    restore_interrupts(irq);
    return counts;
}
