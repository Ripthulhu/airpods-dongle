// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_MEDIA_CONTROL_H
#define AIRPODS_MEDIA_CONTROL_H

#include <stdbool.h>
#include <stdint.h>
#include "../diagnostic_report.h"

enum usb_media_command {
    USB_MEDIA_PLAY,
    USB_MEDIA_PAUSE,
    USB_MEDIA_NEXT,
    USB_MEDIA_PREVIOUS,
    USB_MEDIA_STOP,
    USB_MEDIA_PAUSE_ONLY,
    USB_MEDIA_AUTO_PAUSE,
    USB_MEDIA_AUTO_PLAY,
    // Shared controls keep their exact intent for at most 500 ms.
    USB_MEDIA_SHARED_PLAY,
    USB_MEDIA_SHARED_PAUSE,
};

// Called on the Bluetooth press event. The USB task supplies the release.
// False if unavailable, blocked by a microphone request, or the queue is full.
bool usb_media_enqueue(enum usb_media_command command);
// A delegated triple is bound to the original USB host, microphone and press lifetime.
bool usb_media_enqueue_stem_previous(uint32_t generation, uint32_t mic_generation, uint16_t remaining_ms);
uint32_t usb_media_generation(void);
// Wear automation only, paired with host generation; not proof of player state.
uint32_t usb_media_pause_sent(void);
uint32_t usb_media_play_sent(void);
// Completed nonzero HID media reports since boot, independent of wear receipts.
void usb_media_delivery_report(diagnostic_write_t write);
// Supersede only an unsent automatic takeover Pause, preserving stem commands.
void usb_media_cancel_pause(void);
// Supersede wear Play/Pause without cancelling takeover or stems.
void usb_media_cancel_automatic(void);

// USB callbacks/task only; never call TinyUSB from the Bluetooth run loop.
void usb_media_set_available(bool available);
void usb_media_task(void);

#endif
