// SPDX-License-Identifier: GPL-3.0-only
#include "media_control.h"
#include "dongle_control.h"
#include "dongle_rpc.h"
#include "uac.h"
#include "../btstack/btstack_aacp.h"
#include "../btstack/btstack_avdtp_source.h"
#include "../btstack/bluetooth_volume.h"

#include <stdatomic.h>
#include <stddef.h>
#include "tusb.h"
#include "pico/time.h"
#if AIRPODS_HEAD_TRACKING
#include "dongle_protocol_spec.h"
#include "motion_usb.h"
#endif

#define MEDIA_QUEUE_LENGTH 8u

typedef struct {
    uint32_t generation;
    uint32_t intent_epoch, deadline;
    uint32_t ownership, mic_generation, avrcp_epoch;
    uint16_t usage;
    uint8_t command;
    bool delegated;
} media_event_t;

static media_event_t queue[MEDIA_QUEUE_LENGTH];
static _Atomic uint32_t written;
static _Atomic uint32_t read;
static _Atomic uint32_t host_state;
static _Atomic uint32_t pause_epoch;
static _Atomic uint32_t automatic_epoch;
static _Atomic uint32_t pause_sent;
static _Atomic uint32_t play_sent;
static bool release_pending;
static uint16_t last_usage;
// One HID IN transfer at a time; these fields belong to the USB task/callbacks.
// RP2350 queues completions before reset/setup; tud_task drains them before
// usb_media_task can submit a report in the next configuration.
static bool receipt_pending;
static media_event_t receipt;

// USB completion is the sole writer. The diagnostic reader can be interrupted
// between any two fields, so publish the complete row under one revision.
static struct {
    _Atomic uint32_t revision, play, pause, toggle, toggle_pause, last, last_us;
} delivery;

static bool wear_command(enum usb_media_command command) {
    return command == USB_MEDIA_AUTO_PLAY || command == USB_MEDIA_AUTO_PAUSE;
}

static bool shared_command(enum usb_media_command command) {
    return command == USB_MEDIA_SHARED_PLAY || command == USB_MEDIA_SHARED_PAUSE;
}

static bool media_enqueue(enum usb_media_command command, uint32_t generation,
                          uint32_t mic_generation, uint16_t remaining_ms) {
    uint16_t usage;
    switch (command) {
        case USB_MEDIA_PLAY: case USB_MEDIA_PAUSE: usage = 0x00cd; break;
        // shortcut: Android may map Pause to BREAK; universal auto-pause needs host support, never a toggle fallback.
        case USB_MEDIA_PAUSE_ONLY:
        case USB_MEDIA_AUTO_PAUSE: case USB_MEDIA_SHARED_PAUSE: usage = 0x00b1; break;
        case USB_MEDIA_AUTO_PLAY: case USB_MEDIA_SHARED_PLAY: usage = 0x00b0; break;
        case USB_MEDIA_NEXT: usage = 0x00b5; break;
        case USB_MEDIA_PREVIOUS: usage = 0x00b6; break;
        case USB_MEDIA_STOP: usage = 0x00b7; break;
        default: return false;
    }
    uint32_t state = atomic_load_explicit(&host_state, memory_order_acquire);
    if (!(state & 1u)) return false;
    uint32_t mic = usb_mic_request_generation();
    bool delegated = remaining_ms != 0;
    bool shared = shared_command(command);
    if (shared && (usb_mic_requested() || aacp_mic_requested())) return false;
    if (delegated && (state != generation || mic != mic_generation || usb_mic_requested())) return false;
    uint32_t w = atomic_load_explicit(&written, memory_order_relaxed);
    uint32_t r = atomic_load_explicit(&read, memory_order_acquire);
    if (w - r >= MEDIA_QUEUE_LENGTH) return false;
    bool automatic = wear_command(command);
    queue[w % MEDIA_QUEUE_LENGTH] = (media_event_t){
        .generation=state, .usage=usage, .command=command, .delegated=delegated,
        .ownership=aacp_audio_ownership_epoch(), .mic_generation=mic,
        .avrcp_epoch=bt_volume_channel_epoch(),
        .intent_epoch=automatic || command == USB_MEDIA_PAUSE_ONLY ?
            atomic_load_explicit(automatic ? &automatic_epoch : &pause_epoch,memory_order_acquire) :
            aacp_media_controls_epoch(),
        .deadline=time_us_32()+(delegated ? remaining_ms*1000u : shared ? 500000u : 5000000u)};
    atomic_store_explicit(&written, w + 1u, memory_order_release);
    return atomic_load_explicit(&host_state, memory_order_acquire) == state;
}

bool usb_media_enqueue(enum usb_media_command command) {
    return media_enqueue(command, 0, 0, 0);
}

bool usb_media_enqueue_stem_previous(uint32_t generation, uint32_t mic_generation, uint16_t remaining_ms) {
    return remaining_ms && media_enqueue(USB_MEDIA_PREVIOUS, generation, mic_generation, remaining_ms);
}

uint32_t usb_media_generation(void) {
    return atomic_load_explicit(&host_state, memory_order_acquire);
}

uint32_t usb_media_pause_sent(void) {
    return atomic_load_explicit(&pause_sent, memory_order_acquire);
}

uint32_t usb_media_play_sent(void) {
    return atomic_load_explicit(&play_sent, memory_order_acquire);
}

static void record_delivery(void) {
    ++delivery.revision;
    switch (receipt.usage) {
        case 0x00b0: ++delivery.play; break;
        case 0x00b1: ++delivery.pause; break;
        case 0x00cd:
            ++delivery.toggle;
            if (receipt.command == USB_MEDIA_PAUSE) ++delivery.toggle_pause;
            break;
    }
    delivery.last = receipt.usage;
    delivery.last_us = time_us_32();
    ++delivery.revision;
}

void usb_media_delivery_report(diagnostic_write_t write) {
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        uint32_t revision = delivery.revision;
        if (revision & 1u) continue;
        unsigned long play = delivery.play, pause = delivery.pause, toggle = delivery.toggle;
        unsigned long toggle_pause = delivery.toggle_pause, last_us = delivery.last_us;
        unsigned last = delivery.last;
        if (revision != delivery.revision) continue;
        write("[HID] play=%lu pause=%lu toggle=%lu toggle_pause=%lu last=%u last_us=%lu\n",
              play, pause, toggle, toggle_pause, last, last_us);
        return;
    }
    write("[HID] busy\n");
}

void usb_media_cancel_pause(void) {
    atomic_fetch_add_explicit(&pause_epoch, 1u, memory_order_acq_rel);
}

void usb_media_cancel_automatic(void) {
    atomic_fetch_add_explicit(&automatic_epoch, 1u, memory_order_acq_rel);
}

void usb_media_set_available(bool available) {
#if AIRPODS_HEAD_TRACKING
    usb_motion_reset();
#endif
    dongle_control_available(available);
    dongle_rpc_available(available);
    uint32_t old = atomic_load_explicit(&host_state, memory_order_relaxed);
    uint32_t next = ((old + 2u) & ~1u) | (uint32_t)available;
    atomic_store_explicit(&host_state, next, memory_order_release);
    receipt_pending = false;
    atomic_store_explicit(&read, atomic_load_explicit(&written, memory_order_acquire),
                          memory_order_release);
    last_usage = 0;
    // A suspended bus cannot transmit; release first when the host returns.
    release_pending = true;
}

static bool send_usage(const media_event_t *event) {
    uint16_t usage = event->usage;
    const uint8_t report[] = {(uint8_t)usage, (uint8_t)(usage >> 8)};
    receipt_pending = usage != 0;
    if (receipt_pending) receipt = *event;
    if (!tud_hid_report(1, report, sizeof(report))) {
        receipt_pending = false;
        return false;
    }
    last_usage = usage;
    return true;
}

void tud_hid_report_complete_cb(uint8_t instance, uint8_t const *report, uint16_t length) {
    // TinyUSB includes the report ID in its completed endpoint buffer.
#if AIRPODS_HEAD_TRACKING
    if (instance == 0 && report && length == USB_MOTION_SIZE + 1 && report[0] == USB_MOTION_INPUT_ID) {
        usb_motion_completed();
        return;
    }
#endif
    if (instance != 0 || report == NULL || length != 3 || report[0] != 1 ||
        !receipt_pending || (uint16_t)(report[1] | (uint16_t)report[2] << 8) != receipt.usage) return;
    receipt_pending = false;
    // A handoff after submission cannot undo a delivered press, but it does
    // revoke the authority to resume playback on a later wear transition.
    record_delivery();
    if (!wear_command(receipt.command) || receipt.ownership != aacp_audio_ownership_epoch() ||
        receipt.mic_generation != usb_mic_request_generation()) return;
    if (receipt.generation == usb_media_generation() &&
        receipt.intent_epoch == atomic_load_explicit(&automatic_epoch,
                                                      memory_order_acquire))
        atomic_fetch_add_explicit(receipt.usage == 0x00b0 ? &play_sent : &pause_sent,
                                  1u, memory_order_release);
}

void tud_hid_report_failed_cb(uint8_t instance, hid_report_type_t type,
                              uint8_t const *report, uint16_t length) {
    (void)length;
    if (instance == 0 && type == HID_REPORT_TYPE_INPUT && (!report || report[0] == 1)) {
        receipt_pending = false;
        // A failed release can leave the host holding the previous key.
        release_pending = true;
    }
}

void usb_media_task(void) {
    uint32_t state = atomic_load_explicit(&host_state, memory_order_acquire);
    if (!(state & 1u)) return;
    if (release_pending) {
        if (tud_hid_ready() && send_usage(&(media_event_t){0})) release_pending = false;
        return;
    }
    // Stale events can be published by a Bluetooth callback interrupted by reset.
    for (unsigned i = 0; i < MEDIA_QUEUE_LENGTH; ++i) {
        uint32_t r = atomic_load_explicit(&read, memory_order_relaxed);
        uint32_t w = atomic_load_explicit(&written, memory_order_acquire);
        if (r == w) break;
        media_event_t event = queue[r % MEDIA_QUEUE_LENGTH];
        bool automatic = wear_command(event.command);
        bool shared = shared_command(event.command);
        bool takeover_pause = event.command == USB_MEDIA_PAUSE_ONLY;
        // A quick handback can leave the same owner visible on both USB ticks.
        // Only a takeover Pause is meant for the departing playback session.
        bool stale_owner = !takeover_pause &&
            (!usb_audio_available() || !aacp_audio_owned() || event.ownership != aacp_audio_ownership_epoch());
        // Phone call changes revoke the controls epoch on the Bluetooth side.
        // Only USB request state is safe to inspect from this task.
        bool stale_mic = (automatic || shared || event.delegated) &&
            (event.mic_generation != usb_mic_request_generation() || usb_mic_requested() ||
             (event.command == USB_MEDIA_AUTO_PAUSE && !get_usb_streaming()));
        // A replaced AVRCP channel invalidates its own keys even on CID reuse.
        // The delegated Previous key came over AACP and has its own lifetime.
        bool stale_press = !automatic && !takeover_pause &&
            (event.intent_epoch != aacp_media_controls_epoch() ||
             (!event.delegated && event.avrcp_epoch != bt_volume_channel_epoch()));
        bool expired = (automatic || shared || takeover_pause || event.delegated) &&
            (int32_t)(time_us_32()-event.deadline)>=0;
        if (event.generation != state || stale_owner || stale_mic || stale_press || expired ||
            ((automatic || takeover_pause) && event.intent_epoch !=
             atomic_load_explicit(automatic ? &automatic_epoch : &pause_epoch, memory_order_acquire))) {
            atomic_store_explicit(&read, r + 1u, memory_order_release);
            continue;
        }
        if (tud_hid_ready() && send_usage(&event)) {
            release_pending = true;
            atomic_store_explicit(&read, r + 1u, memory_order_release);
        }
        return;
    }
#if AIRPODS_HEAD_TRACKING
    usb_motion_task();
#endif
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t requested) {
#if AIRPODS_HEAD_TRACKING
    if (instance == 0 && report_id == USB_MOTION_RATE_ID &&
        report_type == HID_REPORT_TYPE_FEATURE && buffer && requested && usb_audio_available()) {
        buffer[0] = usb_motion_rate();
        return 1;
    }
#endif
    if (instance == 0 && report_id == 2 && report_type == HID_REPORT_TYPE_FEATURE)
        return dongle_control_get(buffer, requested);
    if (instance == 0 && report_id == 3 && report_type == HID_REPORT_TYPE_FEATURE)
        return dongle_rpc_get(buffer, requested);
    if (instance != 0 || report_id != 1 || report_type != HID_REPORT_TYPE_INPUT ||
        buffer == NULL || requested < 2) return 0;
    buffer[0] = (uint8_t)last_usage;
    buffer[1] = (uint8_t)(last_usage >> 8);
    return 2;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type, uint8_t const *buffer,
                           uint16_t size) {
#if AIRPODS_HEAD_TRACKING
    // Windows may pad this feature to the vendor collection's largest report.
    if (instance == 0 && report_id == USB_MOTION_RATE_ID && report_type == HID_REPORT_TYPE_FEATURE &&
        buffer && (size == 1 || size == DONGLE_USB_REPORT_COUNT) && usb_audio_available())
        usb_motion_set_rate(buffer[0]);
#endif
    if (instance == 0 && report_id == 2 && report_type == HID_REPORT_TYPE_FEATURE)
        dongle_control_set(buffer, size);
    if (instance == 0 && report_id == 3 && report_type == HID_REPORT_TYPE_FEATURE)
        dongle_rpc_set(buffer, size);
}
