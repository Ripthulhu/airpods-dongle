/*
 * Bluetooth side of the volume bridge: AVRCP absolute volume for the selected
 * AirPods, the explicit host volume authority, and the USB host relay.
 * Split out of btstack_avdtp_source.c; main/Bluetooth context only.
 */
/*
 * Copyright (C) 2016 BlueKitchen GmbH
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holders nor the names of
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 * 4. Any redistribution, use, or modification is done solely for
 *    personal benefit and not for any commercial purpose or for
 *    monetary gain.
 *
 * THIS SOFTWARE IS PROVIDED BY BLUEKITCHEN GMBH AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL MATTHIAS
 * RINGWALD OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
 * THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Please inquire about commercial licensing options at 
 * contact@bluekitchen-gmbh.com
 *
 */

#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "btstack.h"
#include "btstack_avdtp_source.h"
#include "media_session.h"
#include "pico/time.h"
#include "phone_sink.h"
#include "volume_scale.h"
#include "volume_sync.h"
#include "volume_trace.h"
#include "volume_authority.h"
#include "../tinyusb/dongle_control.h"
#include "../tinyusb/uac.h"
#include "../tinyusb/media_control.h"
#include "btstack_hci.h"
#include "btstack_aacp.h"
#include "host_test_visibility.h"
#include "bluetooth_volume.h"
#include "bluetooth_volume_internal.h"

PRIVATE_UNLESS_HOST_TEST volume_sync_t sink_volume;
PRIVATE_UNLESS_HOST_TEST uint32_t volume_operations_up, volume_operations_down;
PRIVATE_UNLESS_HOST_TEST uint32_t volume_changed_reports, volume_interim_reports, volume_ack_reports;
PRIVATE_UNLESS_HOST_TEST uint32_t volume_target_requests;
PRIVATE_UNLESS_HOST_TEST bluetooth_volume_relay_t usb_volume_relay;
PRIVATE_UNLESS_HOST_TEST volume_authority_t usb_host_volume;
PRIVATE_UNLESS_HOST_TEST uint32_t volume_observation_revision;
PRIVATE_UNLESS_HOST_TEST bool host_volume_quiet;
PRIVATE_UNLESS_HOST_TEST bool _bt_sink_volume_changed;
static _Atomic uint32_t volume_channel_epoch;
static _Atomic uint8_t resume_gain=UINT8_MAX;

uint32_t bt_volume_channel_epoch(void) { return atomic_load(&volume_channel_epoch); }
uint8_t bt_volume_resume_gain(void) { return atomic_load(&resume_gain); }

// Explicit Disconnect stops volume immediately. AACP may remain owned
// briefly to restore the normal receiver buffer before closing.
static bool bt_volume_owned(void) {
    return aacp_media_controls_owned();
}
PRIVATE_UNLESS_HOST_TEST volume_authority_scope_t bt_volume_authority_scope(void) {
    volume_authority_scope_t scope={
        .usb_generation=usb_media_generation(),
        .control_generation=dongle_control_client_generation(DONGLE_CLIENT_USB),
        .cid=sink_volume.cid,
        .ready=usb_audio_available() && usb_host_active() && get_a2dp_connected_flag() &&
            bt_volume_owned() && !phone_sink_owns_controls(),
    };
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    if (peer) memcpy(scope.peer,peer,sizeof(scope.peer));
    return scope;
}
static bool bt_volume_host_managed(void) { return usb_host_volume.active || host_volume_quiet; }
// Keep the last confirmed gain separate from the host's requested value, even
// while a host lease suppresses notifications. Never select a peer in a USB IRQ.
static void bt_volume_cache_gain(void) {
    // An INTERIM captured before a SET may arrive while its ACK is pending.
    resume_gain=sink_volume.known && !sink_volume.inflight && !usb_volume_relay.readback_pending &&
        bt_volume_owned() && !phone_sink_owns_controls() ? sink_volume.confirmed : UINT8_MAX;
}
static void bt_volume_observed(void) {
    usb_volume_relay.registration.refresh=false;
    if (!++volume_observation_revision) ++volume_observation_revision;
}
// In the pinned BTstack a successful SET can still be waiting for its
// L2CAP grant. Retire only that unsent command. Leave the grant intact for
// pending notification registrations, and never rewind a sent transaction.
static bool bt_volume_unqueue(void) {
    if (!sink_volume.inflight || !sink_volume.cid) return false;
    avrcp_connection_t *c=avrcp_get_connection_for_avrcp_cid_for_role(AVRCP_CONTROLLER,sink_volume.cid);
    if (!c || !c->wait_to_send || c->state!=AVCTP_W2_SEND_COMMAND ||
        c->transaction_id!=sink_volume.label || c->command_opcode!=AVRCP_CMD_OPCODE_VENDOR_DEPENDENT ||
        c->command_type!=AVRCP_CTYPE_CONTROL || c->pdu_id!=AVRCP_PDU_ID_SET_ABSOLUTE_VOLUME) return false;
    c->state=AVCTP_CONNECTION_OPENED;
    return true;
}
static void bt_volume_cancel_unsent(void) {
    if (bt_volume_unqueue()) sink_volume.inflight=false;
}
static bool bt_volume_request(uint8_t level,bool phone,uint32_t requested_at) {
    if (sink_volume.sent!=level || sink_volume.phone_request!=phone) bt_volume_cancel_unsent();
    // A SET after CHANGED cannot be satisfied by the pre-change level.
    if (usb_volume_relay.readback_pending) sink_volume.known=false;
    return volume_sync_request(&sink_volume,level,phone,requested_at);
}
// A USB session or lease can end while the same AVRCP registration, SET
// response or stem gesture is still outstanding. Retire only the host intent.
static void bt_volume_reset_host(uint32_t generation,bool deferred) {
    if (!sink_volume.phone_request && !deferred) {
        bt_volume_cancel_unsent();
        sink_volume.pending=false;
    }
    usb_volume_relay.generation=generation;
    // On USB resume, CHANGED and even INTERIM can beat the first poll.
    // Keep an observation that already belongs to this new session.
    if (usb_volume_relay.native_generation!=generation) {
        usb_volume_relay.native_fence=false;
        usb_volume_relay.standby_generation=0;
    }
    usb_volume_relay.set_revision=usb_volume_set_revision();
    usb_volume_relay.host_pending=usb_volume_relay.host_deferred=usb_volume_relay.host_exact=deferred;
    if (!deferred) {
        usb_volume_relay.host_level=0;
        usb_volume_relay.host_since=0;
    }
}
PRIVATE_UNLESS_HOST_TEST void bt_volume_relay_reset(bool peer_changed) {
    uint32_t generation=usb_media_generation();
    if (peer_changed || usb_volume_relay.cid!=sink_volume.cid) {
        resume_gain=UINT8_MAX;
        if (peer_changed || usb_volume_relay.cid)
            atomic_fetch_add(&volume_channel_epoch,1u);
        // A fresh SET received before AVRCP opens can wait for that first
        // channel. Never move a request from an old channel onto a new one.
        bool deferred=!peer_changed && !usb_volume_relay.cid && sink_volume.cid &&
            usb_volume_relay.generation==generation && usb_volume_relay.host_pending &&
            (bt_volume_owned() || usb_volume_relay.host_deferred) &&
            usb_volume_relay.set_revision==usb_volume_set_revision() && usb_volume_set_generation()==generation;
        uint8_t host_level=usb_volume_relay.host_level;
        uint32_t host_since=usb_volume_relay.host_since;
        memset(&usb_volume_relay,0,sizeof(usb_volume_relay));
        usb_volume_relay.cid=sink_volume.cid;
        bt_volume_reset_host(generation,deferred);
        if (deferred) {
            usb_volume_relay.host_level=host_level;
            usb_volume_relay.host_since=host_since;
        }
    } else if (usb_volume_relay.generation!=generation) {
        bt_volume_reset_host(generation,false);
        // A cancelled USB SET must not leave the host reading its old maximum.
        if (sink_volume.known && !sink_volume.inflight && !sink_volume.pending)
            _bt_sink_volume_changed=true;
    }
}
static void bt_volume_host_end(void) {
    bt_volume_reset_host(usb_media_generation(),false);
    host_volume_quiet=true; // A lost bridge cannot prove that Android restored software volume.
    _bt_sink_volume_changed=false;
}
static void bt_volume_authority_poll(void) {
    if (!usb_host_volume.active && !host_volume_quiet) return;
    volume_authority_scope_t scope=bt_volume_authority_scope();
    if (volume_authority_poll(&usb_host_volume,&scope,btstack_run_loop_get_time_ms()))
        bt_volume_host_end();
    if (host_volume_quiet && usb_host_volume.scope.usb_generation!=scope.usb_generation)
        host_volume_quiet=false;
}
void dongle_volume_client_disconnect(uint8_t client) {
    if (volume_authority_disconnect(&usb_host_volume,client)) bt_volume_host_end();
}
uint16_t dongle_volume_snapshot(uint8_t client,uint8_t *out,uint16_t capacity) {
    if (!out || capacity<VOLUME_AUTHORITY_SNAPSHOT_SIZE) return 0;
    volume_authority_scope_t scope=bt_volume_authority_scope();
    uint32_t now=btstack_run_loop_get_time_ms();
    bool active=volume_authority_current(&usb_host_volume,&scope,now);
    bool observed=sink_volume.selected && sink_volume.known && !usb_volume_relay.readback_pending;
    memset(out,0,VOLUME_AUTHORITY_SNAPSHOT_SIZE);
    out[DONGLE_PHYSICAL_VOLUME_OFFSET_VERSION]=DONGLE_PHYSICAL_VOLUME_VERSION;
    out[DONGLE_PHYSICAL_VOLUME_OFFSET_FLAGS]=(observed ? DONGLE_PHYSICAL_VOLUME_FLAG_KNOWN_PHYSICAL_GAIN : 0) |
        (sink_volume.pending ? DONGLE_PHYSICAL_VOLUME_FLAG_PENDING_REQUEST : 0) |
        (sink_volume.inflight ? DONGLE_PHYSICAL_VOLUME_FLAG_IN_FLIGHT_REQUEST : 0) |
        (active ? DONGLE_PHYSICAL_VOLUME_FLAG_ACTIVE_AUTHORITY : 0) |
        (volume_authority_scope_ready(&scope) ? DONGLE_PHYSICAL_VOLUME_FLAG_ELIGIBLE_USB_SCOPE : 0);
    out[DONGLE_PHYSICAL_VOLUME_OFFSET_CONFIRMED_LEVEL]=observed ? sink_volume.confirmed : DONGLE_PHYSICAL_VOLUME_LEVEL_UNKNOWN;
    out[DONGLE_PHYSICAL_VOLUME_OFFSET_DESIRED_LEVEL]=sink_volume.pending || sink_volume.inflight ?
        sink_volume.desired : DONGLE_PHYSICAL_VOLUME_LEVEL_UNKNOWN;
    dongle_put32(out+DONGLE_PHYSICAL_VOLUME_OFFSET_OBSERVATION_REVISION,volume_observation_revision);
    if (volume_authority_owner(&usb_host_volume,client,&scope,now))
        dongle_put32(out+DONGLE_PHYSICAL_VOLUME_OFFSET_AUTHORITY_TOKEN,usb_host_volume.token);
    dongle_put32(out+DONGLE_PHYSICAL_VOLUME_OFFSET_REMAINING_LEASE_MILLISECONDS,
        volume_authority_remaining(&usb_host_volume,&scope,now));
    dongle_put32(out+DONGLE_PHYSICAL_VOLUME_OFFSET_USB_MEDIA_GENERATION,scope.usb_generation);
    return VOLUME_AUTHORITY_SNAPSHOT_SIZE;
}
uint8_t dongle_volume_request(uint8_t client,const uint8_t *p,uint16_t size,
                              uint8_t *out,uint16_t capacity,uint16_t *length) {
    if (!volume_authority_request_valid(p,size) || !out || !length ||
        capacity<VOLUME_AUTHORITY_SNAPSHOT_SIZE) return DONGLE_MALFORMED;
    uint8_t action=p[DONGLE_VOLUME_AUTHORITY_OFFSET_ACTION],level=p[DONGLE_VOLUME_AUTHORITY_OFFSET_LEVEL];
    uint32_t token=dongle_u32(p+DONGLE_VOLUME_AUTHORITY_OFFSET_TOKEN);
    if (client!=DONGLE_CLIENT_USB) return DONGLE_UNSUPPORTED;
    bt_volume_authority_poll();
    volume_authority_scope_t scope=bt_volume_authority_scope();
    if (!volume_authority_scope_ready(&scope)) return DONGLE_DISCONNECTED;
    if (action==DONGLE_VOLUME_AUTHORITY_ACTION_ACQUIRE && (sink_volume.pending || sink_volume.inflight ||
            !sink_volume.known || usb_volume_relay.readback_pending)) return DONGLE_BUSY;
    uint8_t result=volume_authority_manage(&usb_host_volume,client,&scope,action,
        token,level,btstack_run_loop_get_time_ms());
    if (result!=DONGLE_ACCEPTED) return result;
    if (action==DONGLE_VOLUME_AUTHORITY_ACTION_ACQUIRE) {
        bt_volume_reset_host(scope.usb_generation,false);
        host_volume_quiet=false;
        _bt_sink_volume_changed=false;
    } else if (action==DONGLE_VOLUME_AUTHORITY_ACTION_RELEASE) bt_volume_host_end();
    else if (action==DONGLE_VOLUME_AUTHORITY_ACTION_SET_LEVEL) {
        (void)bt_volume_request(level,false,btstack_run_loop_get_time_ms());
    }
    *length=dongle_volume_snapshot(client,out,capacity);
    return DONGLE_ACCEPTED;
}

static volume_trace_t volume_history;
uint32_t bt_volume_trace_control(bool arm) {
    if (arm) {
        volume_trace_arm(&volume_history,time_us_32());
        return 0;
    }
    return volume_trace_freeze(&volume_history);
}

bool bt_volume_trace_take(uint32_t out[4]) {
    return volume_trace_take(&volume_history,out);
}
static void bt_volume_trace(uint8_t kind,uint8_t ctype,uint8_t label,uint8_t level,uint8_t before,uint8_t status) {
    if (!volume_history.armed) return;
    uint32_t flags=(unsigned)usb_volume_relay.host_pending<<3 |
        (unsigned)usb_volume_relay.readback_pending<<4;
    volume_trace_record(&volume_history,time_us_32(),kind | (uint32_t)(ctype&15)<<4 |
        (uint32_t)(label&15)<<8 | flags<<12 | (uint32_t)status<<24,
        level | (uint32_t)before<<8 | (uint32_t)sink_volume.desired<<16 | (uint32_t)sink_volume.sent<<24,
        0);
}
void bt_volume_select_peer(void) {
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    if (sink_volume.selected && (!peer || memcmp(peer,sink_volume.peer,6))) bt_volume_cancel_unsent();
    bool changed=volume_sync_select(&sink_volume,peer);
    if (changed)
        phone_sink_volume_invalidated();
    bt_volume_relay_reset(changed);
}
static bool bt_volume_usb_owned(void) {
    return bt_volume_owned() && usb_host_active() && !phone_sink_owns_controls();
}
bool bt_volume_usb_ready(void) {
    // Keep the confirmed GET_CUR cache current during USB suspend. UAC will
    // defer the host notification until the bus is active again.
    return !bt_volume_host_managed() && bt_volume_owned() && !phone_sink_owns_controls() &&
        !usb_volume_relay.readback_pending &&
        usb_volume_relay.set_revision==usb_volume_set_revision();
}
bool bt_volume_native_readback_pending(void) {
    // A native change belongs to the AVRCP channel across USB resume.
    // A fresh INTERIM may still need the earlier SET's ACK to identify an echo.
    return usb_volume_relay.cid==sink_volume.cid &&
        (usb_volume_relay.readback_pending || usb_volume_relay.change_pending);
}
void bt_volume_report(diagnostic_write_t write, unsigned row) {
    if (row == 0) write("[VOLUME] usb=%lu active=%u playback=%u mic=%u set=%lu session=%lu receipt=0 sent=0 relay=0 waiting=0 owned=%u anchor=0 restoring=0 readback=%u epoch=%lu\n",
        (unsigned long)usb_media_generation(),(unsigned)usb_host_active(),(unsigned)get_usb_streaming(),
        (unsigned)usb_mic_requested(),(unsigned long)usb_volume_set_revision(),(unsigned long)usb_volume_set_generation(),
        (unsigned)bt_volume_usb_owned(),(unsigned)usb_volume_relay.readback_pending,
        (unsigned long)usb_volume_relay.physical_generation);
    else if (row == 1) write("[VOLUME] cid=%04x selected=%u known=%u confirmed=%u pending=%u inflight=%u desired=%u attempts=%u target_up=%lu target_down=%lu changed=%lu interim=%lu ack=%lu target_set=%lu target_known=%u target_level=%u\n",
        (unsigned)sink_volume.cid,(unsigned)sink_volume.selected,(unsigned)sink_volume.known,(unsigned)sink_volume.confirmed,
        (unsigned)sink_volume.pending,(unsigned)sink_volume.inflight,(unsigned)sink_volume.desired,(unsigned)sink_volume.attempts,
        (unsigned long)volume_operations_up,(unsigned long)volume_operations_down,(unsigned long)volume_changed_reports,
        (unsigned long)volume_interim_reports,(unsigned long)volume_ack_reports,(unsigned long)volume_target_requests,
        (unsigned)usb_volume_relay.target_known,(unsigned)usb_volume_relay.target_level);
}
static void bt_volume_publish(void) {
    bt_volume_cache_gain();
    if (!bt_volume_owned() || bt_volume_host_managed()) return;
    uint8_t level;
    if (volume_sync_get(&sink_volume, &level)) {
#if AIRPODS_LEGACY_PHONE_RELAY
        if (phone_sink_owns_controls()) {
            if (!get_usb_streaming() && !usb_mic_requested()) phone_sink_volume_changed(level);
            return;
        }
#endif
        // Keep the host's finer dB value when AVRCP confirms its coarser mapping.
        if (usb_volume_relay.host_exact && usb_volume_relay.generation==usb_media_generation() &&
            usb_volume_relay.set_revision==usb_volume_set_revision() && level==usb_volume_relay.host_level) return;
        usb_volume_relay.host_exact=false;
        _bt_sink_volume_changed = true;
    } else if (!sink_volume.pending && !sink_volume.inflight) {
        phone_sink_volume_invalidated();
    }
}
void bt_volume_cancel_phone(void) {
    if (sink_volume.phone_request) bt_volume_cancel_unsent();
    volume_sync_cancel_phone(&sink_volume);
}
bool get_bt_volume(uint8_t *level) {
    bt_volume_select_peer();
    return !usb_volume_relay.readback_pending && volume_sync_get(&sink_volume, level);
}
void set_bt_volume(int16_t db256) {
    bt_volume_select_peer();
    if (bt_volume_request(usb_volume_to_bt(db256),false,btstack_run_loop_get_time_ms()) && !sink_volume.pending)
        bt_volume_publish();
}
void set_bt_volume_from_usb(int16_t db256,uint32_t revision,uint32_t generation,uint32_t received_ms) {
    if (revision!=usb_volume_set_revision() || generation!=usb_media_generation() || !usb_host_active()) return;
    uint32_t epoch=bt_volume_channel_epoch();
    bt_volume_select_peer();
    if (bt_volume_channel_epoch()!=epoch) return; // Newly selected peer did not receive this USB SET.
    bt_volume_authority_poll();
    if (usb_volume_relay.native_fence && generation==usb_volume_relay.native_generation &&
        revision==usb_volume_relay.native_revision) {
        // A later AirPods observation won the race with this undelivered UAC SET.
        usb_volume_relay.native_fence=false;
        usb_volume_relay.set_revision=revision;
        usb_volume_relay.host_pending=usb_volume_relay.host_deferred=usb_volume_relay.host_exact=false;
        _bt_sink_volume_changed=true;
        return;
    }
    usb_volume_relay.native_fence=false;
    if (bt_volume_host_managed() || !media_session_accepts_incoming() || phone_sink_owns_controls()) {
        usb_volume_relay.set_revision=revision;
        return; // UAC cannot compete with the host bridge or a released route.
    }
    bt_volume_trace(VOLUME_TRACE_HOST,0,0,usb_volume_to_bt(db256),sink_volume.confirmed,0);
    usb_volume_relay.set_revision=revision;
    usb_volume_relay.host_since=received_ms;
    usb_volume_relay.host_pending=true;
    usb_volume_relay.host_exact=true;
    _bt_sink_volume_changed=false;
    usb_volume_relay.readback_pending=false;
    usb_volume_relay.host_level=usb_volume_to_bt(db256);
    usb_volume_relay.host_deferred=!aacp_audio_owned();
    if (!usb_volume_relay.host_deferred) set_bt_volume(db256);
}
static void bt_volume_readback(uint32_t after,uint32_t now) {
    resume_gain=UINT8_MAX;
    usb_volume_relay.readback_pending=true;
    usb_volume_relay.readback_after=after;
    usb_volume_relay.readback_since=now;
}
static void bt_volume_command_done(void) {
    if (sink_volume.pending || sink_volume.inflight || usb_volume_relay.host_deferred) return;
    // A SET response contains the actually applied gain. It does not consume
    // the native volume notification subscription; replacing that subscription
    // after every SET stranded AirPods readback.
    usb_volume_relay.host_pending=false;
}
static void bt_volume_retire_older_request(void) {
    if (sink_volume.request_revision!=usb_volume_relay.change_revision) return;
    bt_volume_cancel_unsent();
    sink_volume.pending=false;
    usb_volume_relay.host_pending=usb_volume_relay.host_deferred=usb_volume_relay.host_exact=false;
}
static void bt_volume_native_supersedes_usb(uint32_t generation,uint32_t revision) {
    usb_volume_relay.native_generation=generation;
    usb_volume_relay.native_revision=revision;
    usb_volume_relay.native_fence=true;
}
static bool bt_volume_change_resolve(void) {
    if (!usb_volume_relay.change_pending || usb_volume_relay.change_wait_ack || !usb_volume_relay.change_interim) return false;
    // A clamped SET echo is not a later gesture; a differing accessory observation is.
    if (!usb_volume_relay.change_accepted || usb_volume_relay.change_level!=usb_volume_relay.change_ack_level) {
        bt_volume_retire_older_request();
        bt_volume_native_supersedes_usb(usb_volume_relay.changed_usb_generation,
                                        usb_volume_relay.changed_usb_revision);
    }
    sink_volume.confirmed=usb_volume_relay.change_level;
    sink_volume.known=true;
    usb_volume_relay.change_pending=false;
    bt_volume_command_done();
    bt_volume_publish();
    return true;
}
static void bt_volume_standby(void) {
    bt_volume_cancel_unsent();
    if (!usb_volume_relay.host_deferred) usb_volume_relay.host_pending=false;
    sink_volume.pending=false;
    // A second takeover can precede the previous return's reply or follow a timeout.
    if (sink_volume.known || usb_volume_relay.physical_generation || usb_volume_relay.acknowledged_generation)
        usb_volume_relay.registration.refresh=true;
    sink_volume.known=false;
    // CHANGED is still awaiting its fresh INTERIM on this same channel.
    // Releasing this hold here would drain an older USB SET on the next poll.
    resume_gain=UINT8_MAX;
    usb_volume_relay.change_pending=false;
    _bt_sink_volume_changed=false;
}

void bluetooth_volume_ownership_lost(void) {
    // Both ownership edges can arrive before the next poll on the same AVRCP link.
    bt_volume_authority_poll();
    usb_volume_relay.set_revision=usb_volume_set_revision();
    usb_volume_relay.host_deferred=false;
    usb_volume_relay.host_exact=false;
    usb_volume_relay.standby_generation=0;
    bt_volume_standby();
    sink_volume.inflight=false; // A late ACK belongs to the previous owner visit.
}

static bool bt_volume_usb_current(uint32_t now) {
    return usb_host_active() && !phone_sink_owns_controls() &&
        usb_volume_relay.generation==usb_media_generation() &&
        usb_volume_relay.set_revision==usb_volume_set_revision() &&
        (uint32_t)(now-usb_volume_relay.host_since)<BT_VOLUME_REQUEST_MS;
}

// BTstack can grant immediately inside the setter or later, after a USB IRQ.
// Validate the pending request in both cases, before starting its ACK timer.
static bool bt_volume_can_send(uint16_t cid,uint8_t level) {
    if (cid!=sink_volume.cid || level!=sink_volume.desired || !sink_volume.pending) return false;
    uint32_t now=btstack_run_loop_get_time_ms();
    const uint8_t *peer=(const uint8_t *)get_device_addr();
    bool valid=peer && bluetooth_volume_peer_matches(peer) && bt_volume_owned() &&
        (uint32_t)(now-sink_volume.requested_at)<BT_VOLUME_REQUEST_MS;
    if (sink_volume.phone_request) {
        valid=valid && phone_sink_owns_controls() && !get_usb_streaming() && !usb_mic_requested() && !aacp_mic_requested();
    } else if (usb_host_volume.active) {
        volume_authority_scope_t scope=bt_volume_authority_scope();
        valid=valid && volume_authority_current(&usb_host_volume,&scope,now);
    } else if (usb_volume_relay.host_pending) {
        valid=valid && bt_volume_usb_current(now);
    }
    if (valid) {
        resume_gain=UINT8_MAX; // The command can now change gain before its ACK.
        sink_volume.sent_at=now; // Give the ACK its full window without renewing the request.
    }
    else sink_volume.inflight=sink_volume.pending=false;
    return valid;
}

static void bt_volume_relay_poll(uint32_t now) {
    // If both deadlines expire in the same poll, let the SET timeout resolve
    // an already received INTERIM before considering the observation lost.
    if (usb_volume_relay.change_pending && !usb_volume_relay.change_interim &&
        (uint32_t)(now-usb_volume_relay.readback_since)>=1000u) {
        bt_volume_retire_older_request();
        bt_volume_native_supersedes_usb(usb_volume_relay.changed_usb_generation,
                                        usb_volume_relay.changed_usb_revision);
        usb_volume_relay.change_pending=false;
        usb_volume_relay.readback_pending=false;
        sink_volume.known=false;
    }
    if (usb_volume_relay.readback_pending && (uint32_t)(now-usb_volume_relay.readback_since)>=500u &&
        !usb_volume_relay.change_pending && !sink_volume.pending && !sink_volume.inflight) {
        // A missing INTERIM cannot make an earlier physical gain current on lease release.
        bt_volume_native_supersedes_usb(usb_volume_relay.changed_usb_generation,
                                        usb_volume_relay.changed_usb_revision);
        usb_volume_relay.readback_pending=false;
        sink_volume.known=false;
    }
    if (bt_volume_host_managed()) return;
    // Measure freshness from the USB SET itself, including time spent
    // waiting for ownership or an AVRCP channel.
    if (usb_volume_relay.host_pending && !bt_volume_usb_current(now)) {
        usb_volume_relay.host_pending=usb_volume_relay.host_deferred=usb_volume_relay.host_exact=false;
        if (!sink_volume.phone_request) {
            bt_volume_cancel_unsent();
            sink_volume.pending=false;
            if (bt_volume_usb_owned() && sink_volume.known) bt_volume_publish();
        }
    }
    if (!bt_volume_owned()) {
        bt_volume_standby();
        return;
    }
    if (usb_volume_relay.host_deferred && !sink_volume.inflight) {
        usb_volume_relay.host_deferred=false;
        if (usb_volume_relay.set_revision==usb_volume_set_revision() &&
            usb_volume_set_generation()==usb_media_generation() && usb_host_active()) {
            set_bt_volume(bt_volume_to_usb(usb_volume_relay.host_level));
        } else {
            usb_volume_relay.host_pending=false;
        }
    }
    if (usb_volume_relay.standby_generation) {
        // A confirmed gain observed on this same AVRCP link can update Windows after takeover.
        if (usb_volume_relay.standby_generation==dongle_control_client_generation(DONGLE_CLIENT_USB) &&
            bt_volume_usb_owned() && !usb_volume_relay.host_pending && !sink_volume.pending && !sink_volume.inflight) {
            sink_volume.known=true;
            bt_volume_observed();
            bt_volume_publish();
        }
        usb_volume_relay.standby_generation=0;
    }
    bt_volume_command_done();
}
static void bt_volume_notification(uint16_t cid,uint8_t ctype,uint8_t level,uint32_t epoch,uint8_t label) {
    uint32_t now=btstack_run_loop_get_time_ms();
    bt_volume_trace(VOLUME_TRACE_NOTIFY,ctype,label,level,sink_volume.confirmed,(uint8_t)epoch);
    if (!epoch || level>127 || cid!=sink_volume.cid) return;
    if (ctype==AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
        ++volume_changed_reports;
        if (usb_volume_relay.physical_generation && (int32_t)(epoch-usb_volume_relay.physical_generation)<0) return;
        if (usb_volume_relay.changed_generation && (int32_t)(epoch-usb_volume_relay.changed_generation)<=0) return;
        usb_volume_relay.changed_generation=epoch;
        // The old subscription has been consumed. Let BTstack replace it.
        usb_volume_relay.registration.refreshing=false;
        // Make an IRQ read of the old USB level unverified before sampling
        // the revision that separates older edits from new host requests.
        bt_volume_readback(epoch,now);
        usb_volume_relay.changed_usb_generation=usb_media_generation();
        usb_volume_relay.changed_usb_revision=usb_volume_set_revision();
        usb_volume_relay.standby_generation=0;
        // A later native change supersedes an unsent standby SET. Only the
        // following INTERIM can supply the actual gain, even on takeover.
        if (usb_volume_relay.host_deferred)
            usb_volume_relay.host_pending=usb_volume_relay.host_deferred=usb_volume_relay.host_exact=false;
        if (!bt_volume_owned()) {
            // Ownership may return before INTERIM, when the old gain is unknown.
            bt_volume_native_supersedes_usb(usb_volume_relay.changed_usb_generation,
                                            usb_volume_relay.changed_usb_revision);
            sink_volume.known=false;
            return;
        }
        if (sink_volume.pending || sink_volume.inflight || usb_volume_relay.change_pending) {
            // Wait for the fresh INTERIM before committing an unsent SET
            // across a possible newer stem gesture.
            bt_volume_cancel_unsent();
            usb_volume_relay.change_pending=true;
            usb_volume_relay.change_interim=false;
            usb_volume_relay.change_wait_ack=sink_volume.inflight;
            usb_volume_relay.change_accepted=!sink_volume.inflight && sink_volume.known;
            usb_volume_relay.change_ack_level=sink_volume.confirmed;
            usb_volume_relay.change_revision=sink_volume.request_revision;
            usb_volume_relay.change_epoch=epoch;
        }
        return; // AOSP model: CHANGED triggers a fresh INTERIM; its payload is not a gesture.
    }
    ++volume_interim_reports;
    // A new return is due while the previous return's registration is still outstanding.
    if (usb_volume_relay.registration.refresh && usb_volume_relay.registration.refreshing) return;
    // A registration sent before a newer SET ACK may still contain the old gain.
    if (usb_volume_relay.acknowledged_generation &&
        (int32_t)(epoch-usb_volume_relay.acknowledged_generation)<=0) return;
    if ((usb_volume_relay.physical_generation && (int32_t)(epoch-usb_volume_relay.physical_generation)<=0) ||
        (usb_volume_relay.readback_pending && (int32_t)(epoch-usb_volume_relay.readback_after)<=0)) return;
    if (usb_volume_relay.changed_generation && (int32_t)(epoch-usb_volume_relay.changed_generation)<=0) return;
    usb_volume_relay.standby_generation=0;
    if (!bt_volume_owned()) {
        sink_volume.known=false;
        usb_volume_relay.readback_pending=false;
        if (!bt_volume_host_managed() && !sink_volume.inflight && !usb_volume_relay.host_pending) {
            sink_volume.confirmed=level;
            usb_volume_relay.physical_generation=epoch;
            usb_volume_relay.standby_generation=dongle_control_client_generation(DONGLE_CLIENT_USB);
            bt_volume_native_supersedes_usb(usb_volume_relay.changed_usb_generation,
                                            usb_volume_relay.changed_usb_revision);
        }
        return;
    }
    // Keep receive order: a later accepted SET ACK supersedes this observation.
    bool known=sink_volume.known;
    uint8_t previous=sink_volume.confirmed;
    if (!volume_sync_notification(&sink_volume,cid,level)) return;
    // Only a known unchanged level proves an echo. With no baseline,
    // honor a fresh CHANGED readback but leave a first INTERIM alone.
    if ((known ? previous!=level : usb_volume_relay.readback_pending) &&
        !sink_volume.pending && !sink_volume.inflight &&
        !usb_volume_relay.change_pending)
        bt_volume_native_supersedes_usb(usb_volume_relay.readback_pending ?
                                            usb_volume_relay.changed_usb_generation : usb_media_generation(),
                                        usb_volume_relay.readback_pending ?
                                            usb_volume_relay.changed_usb_revision : usb_volume_set_revision());
    bt_volume_observed();
    usb_volume_relay.physical_generation=epoch;
    usb_volume_relay.readback_pending=false;
    bt_volume_cache_gain();
    if (usb_volume_relay.change_pending && (int32_t)(epoch-usb_volume_relay.change_epoch)>0) {
        usb_volume_relay.change_interim=true;
        usb_volume_relay.change_level=level;
        if (bt_volume_change_resolve()) return;
    }
    bt_volume_command_done();
    if (bt_volume_host_managed()) {
        _bt_sink_volume_changed=false;
        return; // Raw readback reaches the host bridge without a duplicate HID step or gain repair.
    }
    // Preserve the accessory's native step; the UAC hardware-volume notification updates the host.
    if (!known || previous!=level) bt_volume_publish();
}
void bt_volume_poll(void) {
    bt_volume_select_peer();
    bt_volume_authority_poll();
    bt_volume_relay_poll(btstack_run_loop_get_time_ms());
    if (!bt_volume_owned()) {
        uint8_t unused;
        (void)volume_sync_due(&sink_volume,btstack_run_loop_get_time_ms(),&unused);
        return; // Expire an old in-flight receipt without sending anything from standby.
    }
#if AIRPODS_LEGACY_PHONE_RELAY
    if (get_usb_streaming() || aacp_mic_requested() || !phone_sink_owns_controls()) bt_volume_cancel_phone();
#endif
    bool active=sink_volume.pending || sink_volume.inflight;
    uint32_t now=btstack_run_loop_get_time_ms();
    if (sink_volume.cid && now-usb_volume_relay.registration_checked>=50u &&
        !sink_volume.inflight && get_a2dp_connected_flag()) {
        usb_volume_relay.registration_checked=now;
        avrcp_connection_t *c=avrcp_get_connection_for_avrcp_cid_for_role(AVRCP_CONTROLLER,sink_volume.cid);
        if (c && (!usb_volume_relay.registration.refresh || (!sink_volume.pending && bt_volume_usb_owned())))
            volume_registration_poll(&usb_volume_relay.registration,c,now);
    }
    uint8_t level;
    // An expired grant did not change gain. A missing ACK might have.
    if (sink_volume.inflight && (uint32_t)(now-sink_volume.sent_at)>=BT_VOLUME_ACK_MS &&
        bt_volume_unqueue()) volume_sync_timeout(&sink_volume,now,false);
    bool due=volume_sync_due(&sink_volume,now,&level);
    if (usb_volume_relay.change_pending && usb_volume_relay.change_wait_ack && !sink_volume.inflight) {
        usb_volume_relay.change_wait_ack=false;
        usb_volume_relay.change_accepted=false;
        (void)bt_volume_change_resolve();
    }
    if (bt_volume_owned() && due && sink_volume.pending && !usb_volume_relay.change_pending) {
        avrcp_connection_t *connection=avrcp_get_connection_for_avrcp_cid_for_role(AVRCP_CONTROLLER,sink_volume.cid);
        if (connection) connection->controller_volume_can_send=bt_volume_can_send;
        sink_volume.sent_at=now; // Bound the grant wait. A synchronous grant can replace this immediately.
        uint8_t status=avrcp_controller_set_absolute_volume(sink_volume.cid,level);
        if (sink_volume.pending)
            volume_sync_send(&sink_volume,sink_volume.sent_at,status==ERROR_CODE_SUCCESS && connection!=NULL,
                             connection?connection->transaction_id:0);
        bt_volume_trace(VOLUME_TRACE_TX,0,connection?connection->transaction_id:0,level,sink_volume.confirmed,status);
    }
    if (active && !sink_volume.pending && !sink_volume.inflight) {
        bt_volume_command_done();
        bt_volume_publish();
    }
}
bool bt_volume_controller_event(const uint8_t *packet,uint16_t size) {
    if (!packet || size<5 || packet[1]+2u!=size || !sink_volume.cid || little_endian_read_16(packet,3)!=sink_volume.cid) return false;
    avrcp_connection_t *connection=avrcp_get_connection_for_avrcp_cid_for_role(AVRCP_CONTROLLER,sink_volume.cid);
    switch(packet[2]) {
        case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
            if (size!=7 || packet[6]>127 || (packet[5]!=AVRCP_CTYPE_RESPONSE_INTERIM && packet[5]!=AVRCP_CTYPE_RESPONSE_CHANGED_STABLE)) break;
            if (connection) bt_volume_notification(sink_volume.cid,packet[5],packet[6],
                avrcp_controller_volume_event_generation(sink_volume.cid),connection->controller_last_confirmed_transaction_id);
            break;
        case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE:
            if (size!=7 || (packet[5]!=AVRCP_CTYPE_RESPONSE_ACCEPTED && packet[5]!=AVRCP_CTYPE_RESPONSE_REJECTED &&
                packet[5]!=AVRCP_CTYPE_RESPONSE_NOT_IMPLEMENTED)) break;
            bt_volume_trace(VOLUME_TRACE_ACK,packet[5],connection?connection->controller_last_confirmed_transaction_id:0,
                packet[6],sink_volume.confirmed,0);
            bool overlap=usb_volume_relay.change_pending && usb_volume_relay.change_wait_ack;
            if (connection && volume_sync_response(&sink_volume,sink_volume.cid,connection->controller_last_confirmed_transaction_id,
                    packet[5]==AVRCP_CTYPE_RESPONSE_ACCEPTED,packet[6])) {
                usb_volume_relay.standby_generation=0;
                if (overlap) {
                    usb_volume_relay.change_wait_ack=false;
                    usb_volume_relay.change_accepted=packet[5]==AVRCP_CTYPE_RESPONSE_ACCEPTED;
                    usb_volume_relay.change_ack_level=packet[6];
                    sink_volume.known=usb_volume_relay.change_interim;
                    if (sink_volume.known) sink_volume.confirmed=usb_volume_relay.change_level;
                }
                if (packet[5]==AVRCP_CTYPE_RESPONSE_ACCEPTED) {
                    if (!overlap) bt_volume_observed();
                    // Fence only an INTERIM still in transit; an already observed gesture keeps its ordering.
                    if (!overlap && connection->controller_volume_active && !connection->controller_volume_interim) {
                        usb_volume_relay.acknowledged_generation=connection->controller_volume_generation;
                        if (usb_volume_relay.readback_pending &&
                            (int32_t)(usb_volume_relay.acknowledged_generation-usb_volume_relay.readback_after)>0)
                            usb_volume_relay.readback_pending=false;
                    }
                    if (bt_volume_host_managed() && (!overlap || usb_volume_relay.change_interim)) {
                        usb_volume_relay.readback_pending=false;
                    }
                }
                ++volume_ack_reports;bt_volume_command_done();
                if (!bt_volume_owned()) sink_volume.known=false;
                if (bt_volume_change_resolve()) break;
                bt_volume_publish();
            }
            break;
        default:return false;
    }
    return true;
}
bool bt_volume_target_event(const uint8_t *packet,uint16_t size) {
    if (!packet || size!=7 || packet[1]!=5 || packet[2]!=AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED ||
        packet[5]!=AVRCP_CTYPE_NOTIFY || packet[6]>127 || !sink_volume.selected || !sink_volume.cid ||
        little_endian_read_16(packet,3)!=sink_volume.cid) return false;
    ++volume_target_requests;usb_volume_relay.target_known=true;usb_volume_relay.target_level=packet[6];
    return true; // Source gain intent is observed separately, never physical readback or a duplicate key.
}

#if AIRPODS_LEGACY_PHONE_RELAY
bool bridge_phone_volume(uint8_t volume,uint32_t requested_at) {
    if (volume > 127 || get_usb_streaming() || aacp_mic_requested() || !media_session_accepts_incoming()) return false;
    bt_volume_select_peer();
    bool accepted = bt_volume_request(volume,true,requested_at);
    if (accepted && !sink_volume.pending) bt_volume_publish();
    return accepted;
}

bool bridge_phone_get_volume(uint8_t *volume) { return get_bt_volume(volume); }
#endif

static void bt_volume_step(bool increase) {
    bt_volume_select_peer();
    if (!bt_volume_native_readback_pending())
        volume_sync_step(&sink_volume, increase, btstack_run_loop_get_time_ms());
}

void increase_vol_by_key(void) { bt_volume_step(true); }
void decrease_vol_by_key(void) { bt_volume_step(false); }

// getter returns a pointer to that storage
bool * get_is_bt_sink_volume_changed_ptr(void){
    return &_bt_sink_volume_changed;
}

bool bluetooth_volume_peer_matches(const uint8_t address[6]) {
    return sink_volume.selected && !memcmp(address, sink_volume.peer, 6);
}

void bluetooth_volume_connection_changed(uint16_t avrcp_cid) {
    bt_volume_cancel_unsent();
    bool replacement=sink_volume.cid!=0;
    if (replacement) dongle_volume_client_disconnect(DONGLE_CLIENT_USB);
    volume_sync_connection(&sink_volume, avrcp_cid, btstack_run_loop_get_time_ms());
    bt_volume_relay_reset(replacement);
}

void bluetooth_volume_record_operation(uint8_t operation_id) {
    if (operation_id == AVRCP_OPERATION_ID_VOLUME_UP) ++volume_operations_up;
    if (operation_id == AVRCP_OPERATION_ID_VOLUME_DOWN) ++volume_operations_down;
}
