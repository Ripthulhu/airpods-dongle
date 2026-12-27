// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_VOLUME_REGISTRATION_H
#define AIRPODS_VOLUME_REGISTRATION_H

#include <stdbool.h>
#include <stdint.h>

// One extra registration per unanswered notification or quiet handoff.
// A send attempt advances the generation even if L2CAP refuses it.
// Only a response advances the event generation, including an explicit reject.
typedef struct {
    uint32_t last_event, since;
    bool waiting, retried, refresh, refreshing;
} volume_registration_t;

static inline void volume_registration_poll(volume_registration_t *watch,
                                             avrcp_connection_t *c, uint32_t now) {
    const uint16_t bit = 1u << AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED;
    uint32_t event = c->controller_volume_event_generation;
    if (watch->refreshing) {
        if (c->controller_notifications_to_register & bit) return;
        if (!c->controller_volume_interim) {
            if (!watch->waiting) {
                watch->waiting = true;
                watch->since = now;
            }
            if (c->controller_volume_active && now-watch->since < 500u) return;
            // Some targets keep the first subscription and ignore a second.
            // Accept CHANGED on its label again, never its old INTERIM.
            c->controller_volume_expired_label = c->controller_volume_label;
            c->controller_volume_label = c->controller_volume_fallback_label;
            c->controller_volume_active = c->controller_volume_interim = true;
            c->notifications_enabled |= bit;
        }
        c->controller_volume_fallback_label = 0;
        watch->refreshing = false;
    }
    if (watch->refresh && c->controller_volume_active && c->controller_volume_interim) {
        if (c->state != AVCTP_CONNECTION_OPENED || c->wait_to_send ||
            ((c->controller_notifications_to_register | c->controller_notifications_to_deregister) & bit)) return;
        // A phone can change gain without notifying this still-open PC link.
        // Ask once on return. Keep accepting CHANGED on the original label.
        watch->refresh = watch->waiting = false;
        watch->refreshing = true;
        c->controller_volume_fallback_label = c->controller_volume_label;
        c->notifications_enabled &= (uint16_t)~bit;
        if (avrcp_controller_enable_notification(c->avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED) != ERROR_CODE_SUCCESS) {
            c->notifications_enabled |= bit;
            c->controller_volume_fallback_label = 0;
            watch->refreshing = false;
        }
        return;
    }
    if (!c->controller_volume_generation || c->controller_volume_interim ||
        c->controller_volume_generation == event) {
        watch->waiting = false;
        return;
    }
    if (!watch->waiting || watch->last_event != event) {
        *watch = (volume_registration_t){.waiting=true, .last_event=event, .since=now};
    }
    // Let an ordinary INTERIM arrive before the 500 ms readback deadline.
    // A refused local send needs no reply wait. Never compete with a setter.
    if (watch->retried || (c->controller_volume_active && now-watch->since < 250u) ||
        c->state != AVCTP_CONNECTION_OPENED || c->wait_to_send ||
        ((c->notifications_enabled | c->controller_notifications_to_register |
          c->controller_notifications_to_deregister) & bit)) return;

    // Enabling can synchronously grant the send. Retire only this expired
    // registration first. The SDK will assign a fresh label and generation.
    watch->retried = true;
    c->controller_volume_active = false;
    (void)avrcp_controller_enable_notification(c->avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
}
#endif
