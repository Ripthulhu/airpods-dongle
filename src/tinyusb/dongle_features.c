// SPDX-License-Identifier: GPL-3.0-only
#include "dongle_features.h"
#include "dongle_protocol.h"
#include "dongle_client.h"
#include "../btstack/btstack_aacp.h"
#include "../btstack/btstack_avdtp_source.h"
#include "../btstack/btstack_hci.h"
#include "../btstack/radio_study.h"
#include "../btstack/dongle_finder.h"
#include "../btstack/btstack_ble_scan.h"
#include "../btstack/phone_relay.h"
#if AIRPODS_LEGACY_PHONE_RELAY
#include "../btstack/phone_sink.h"
#endif
#include "../btstack/volume_authority.h"
#if AIRPODS_HEAD_TRACKING
#include "../btstack/head_motion.h"
#include "motion_usb.h"
#endif

static uint8_t battery_state(uint8_t *out, uint16_t *length) {
    uint32_t session = aacp_control_session();
    if (!session || !aacp_control_ready()) return DONGLE_RPC_ERROR_DISCONNECTED;
    const dongle_readback_t *state = aacp_control_readback();
    uint64_t now = dongle_uptime_ms();
    memset(out, 0, DONGLE_BATTERY_STATE_SIZE);
    out[DONGLE_BATTERY_STATE_OFFSET_VERSION] = DONGLE_BATTERY_STATE_VERSION;
    out[DONGLE_BATTERY_STATE_OFFSET_LENGTH] = DONGLE_BATTERY_STATE_SIZE;
    out[DONGLE_BATTERY_STATE_OFFSET_COMPONENT_COUNT] = DONGLE_BATTERY_STATE_COMPONENT_COUNT;
    dongle_put32(out + DONGLE_BATTERY_STATE_OFFSET_CONTROL_SESSION, session);
    for (unsigned slot = 0; slot < DONGLE_BATTERY_STATE_COMPONENT_COUNT; ++slot) {
        uint8_t *record = out + DONGLE_BATTERY_STATE_RECORDS_OFFSET + slot * DONGLE_BATTERY_STATE_RECORD_SIZE;
        bool observed = state->known[slot];
        record[DONGLE_BATTERY_STATE_RECORD_OFFSET_RAW_LEVEL] = observed ? state->raw_level[slot] :
            DONGLE_BATTERY_STATE_RECORD_RAW_UNKNOWN;
        record[DONGLE_BATTERY_STATE_RECORD_OFFSET_RAW_STATUS] = observed ? state->raw_status[slot] :
            DONGLE_BATTERY_STATE_RECORD_RAW_UNKNOWN;
        record[DONGLE_BATTERY_STATE_RECORD_OFFSET_FLAGS] = observed ? DONGLE_BATTERY_STATE_RECORD_FLAG_OBSERVED : 0;
        dongle_put32(record + DONGLE_BATTERY_STATE_RECORD_OFFSET_AGE_MILLISECONDS,
            dongle_readback_age(state, slot, now));
        dongle_put32(record + DONGLE_BATTERY_STATE_RECORD_OFFSET_REVISION, observed ? state->revision[slot] : 0);
    }
    *length = DONGLE_BATTERY_STATE_SIZE;
    return 0;
}

static uint16_t radio_snapshot(uint8_t *out,uint16_t capacity) {
    if(capacity<128)return 0;
    bt_hci_radio_diagnostics_t radio={0};
    bool connected=bt_hci_radio_diagnostics(&radio);
    memset(out,0,128);out[0]=1;out[1]=128;
    out[2]=(connected?1u:0u)|(radio.active?2u:0u)|(radio.pending?4u:0u);
    out[3]=radio.valid;dongle_put32(out+4,btstack_run_loop_get_time_ms());
    dongle_put32(out+8,radio.epoch);
    out[12]=(uint8_t)radio.handle;out[13]=(uint8_t)(radio.handle>>8);
    out[14]=radio.failed;out[15]=radio.unavailable;
    out[16]=(uint8_t)radio.rssi;out[17]=radio.quality;
    out[18]=(uint8_t)radio.tx_power;out[19]=(uint8_t)radio.max_tx_power;
    out[20]=radio.afh_mode;memcpy(out+21,radio.afh_map,10);
    for(unsigned i=0;i<5;++i)dongle_put32(out+32+4*i,radio.age_ms[i]);
    dongle_put32(out+52,radio.flush_events);dongle_put32(out+56,radio.completed_packets);
    return dongle_playback_adaptive_snapshot(out+64,64)==64?128:0;
}

// Feature 24 reports the running firmware's version, so hosts can tell whether an update
// exists. Host test builds have no project version and report 0.0.0.
#ifndef AIRPODS_DONGLE_VERSION_MAJOR
#define AIRPODS_DONGLE_VERSION_MAJOR 0
#endif
#ifndef AIRPODS_DONGLE_VERSION_MINOR
#define AIRPODS_DONGLE_VERSION_MINOR 0
#endif
#ifndef AIRPODS_DONGLE_VERSION_PATCH
#define AIRPODS_DONGLE_VERSION_PATCH 0
#endif
#ifdef AIRPODS_EXPERIMENTAL_RADIO0076
#define AIRPODS_DONGLE_VARIANT DONGLE_FIRMWARE_VARIANT_RADIO0076
#else
#define AIRPODS_DONGLE_VARIANT DONGLE_FIRMWARE_VARIANT_STANDARD
#endif

static uint16_t firmware_info(uint8_t *out,uint16_t capacity) {
    if(capacity<DONGLE_FIRMWARE_VERSION_SIZE)return 0;
    out[DONGLE_FIRMWARE_VERSION_OFFSET_VERSION]=DONGLE_FIRMWARE_VERSION_VERSION;
    out[DONGLE_FIRMWARE_VERSION_OFFSET_MAJOR]=AIRPODS_DONGLE_VERSION_MAJOR;
    out[DONGLE_FIRMWARE_VERSION_OFFSET_MINOR]=AIRPODS_DONGLE_VERSION_MINOR;
    out[DONGLE_FIRMWARE_VERSION_OFFSET_PATCH]=(uint8_t)AIRPODS_DONGLE_VERSION_PATCH;
    out[DONGLE_FIRMWARE_VERSION_OFFSET_PATCH+1]=(uint8_t)(AIRPODS_DONGLE_VERSION_PATCH>>8);
    out[DONGLE_FIRMWARE_VERSION_OFFSET_VARIANT]=AIRPODS_DONGLE_VARIANT;
    return DONGLE_FIRMWARE_VERSION_SIZE;
}

static uint8_t stem_shortcuts(uint8_t client, const uint8_t *p, uint16_t size,
                             uint8_t *out, uint16_t capacity, uint16_t *length) {
    if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
    if (size != DONGLE_STEM_SHORTCUTS_REQUEST_SIZE || capacity < DONGLE_STEM_SHORTCUTS_STATUS_SIZE)
        return DONGLE_RPC_ERROR_MALFORMED;
    uint8_t action = p[DONGLE_STEM_SHORTCUTS_OFFSET_ACTION];
    uint32_t session = dongle_u32(p + DONGLE_STEM_SHORTCUTS_OFFSET_CONTROL_SESSION);
    uint32_t owner = dongle_u32(p + DONGLE_STEM_SHORTCUTS_OFFSET_OWNER);
    uint32_t ack = dongle_u32(p + DONGLE_STEM_SHORTCUTS_OFFSET_ACK);
    bool probe = action == DONGLE_STEM_SHORTCUTS_ACTION_PROBE;
    bool renew = action == DONGLE_STEM_SHORTCUTS_ACTION_RENEW;
    bool previous = action == DONGLE_STEM_SHORTCUTS_ACTION_PREVIOUS;
    if (action > DONGLE_STEM_SHORTCUTS_ACTION_PREVIOUS || (previous ? !ack : (!renew && ack)) ||
        (probe ? (session || owner) : (!session || !owner))) return DONGLE_RPC_ERROR_MALFORMED;
    if (!aacp_control_ready() || !aacp_control_session()) return DONGLE_RPC_ERROR_DISCONNECTED;
    aacp_stem_state_t state = aacp_stem_state();
    if (!probe) {
        if (session != state.session) return DONGLE_RPC_ERROR_STALE;
        if (renew) {
            if (!(state.flags & DONGLE_STEM_SHORTCUTS_STATUS_FLAG_SUPPORTED))
                return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (!aacp_stem_renew(session, owner, ack)) return DONGLE_RPC_ERROR_BUSY;
        } else if (previous) {
            uint8_t result = aacp_stem_previous(session, owner, ack);
            if (result) return result;
        } else {
            if (state.owner && owner != state.owner) return DONGLE_RPC_ERROR_STALE;
            aacp_stem_stop(owner);
        }
        state = aacp_stem_state();
    }

    // The request aliases the response. A probe cannot consume or reveal another client's events.
    memset(out, 0, DONGLE_STEM_SHORTCUTS_STATUS_SIZE);
    out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_VERSION] = DONGLE_STEM_SHORTCUTS_STATUS_VERSION;
    dongle_put32(out + DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_CONTROL_SESSION, state.session);
    out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_FLAGS] = state.flags &
        (DONGLE_STEM_SHORTCUTS_STATUS_FLAG_SUPPORTED | DONGLE_STEM_SHORTCUTS_STATUS_FLAG_ELIGIBLE);
    if (renew) {
        if (owner != state.owner || session != state.session) return DONGLE_RPC_ERROR_STALE;
        out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_FLAGS] = state.flags;
        dongle_put32(out + DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_OWNER, state.owner);
        if (state.event) {
            out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_EVENT] = state.event;
            out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_BUD] = state.bud;
            dongle_put32(out + DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_SEQUENCE, state.sequence);
            out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_AGE_MS] = (uint8_t)state.age_ms;
            out[DONGLE_STEM_SHORTCUTS_STATUS_OFFSET_AGE_MS + 1] = (uint8_t)(state.age_ms >> 8);
        }
    }
    *length = DONGLE_STEM_SHORTCUTS_STATUS_SIZE;
    return 0;
}

static uint8_t heart_rate(uint8_t client, const uint8_t *p, uint16_t size,
                          uint8_t *out, uint16_t capacity, uint16_t *length) {
    if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
    if (size != DONGLE_HEART_RATE_REQUEST_SIZE || capacity < DONGLE_HEART_RATE_STATUS_SIZE)
        return DONGLE_RPC_ERROR_MALFORMED;
    uint8_t action = p[DONGLE_HEART_RATE_OFFSET_ACTION];
    uint32_t session = dongle_u32(p + DONGLE_HEART_RATE_OFFSET_CONTROL_SESSION);
    uint32_t owner = dongle_u32(p + DONGLE_HEART_RATE_OFFSET_OWNER);
    bool probe = action == DONGLE_HEART_RATE_ACTION_PROBE;
    if (action > DONGLE_HEART_RATE_ACTION_STOP || (probe ? (session || owner) : (!session || !owner)))
        return DONGLE_RPC_ERROR_MALFORMED;
    aacp_heart_rate_state_t state = {0};
    uint8_t result = aacp_heart_rate_request(action, session, owner, &state);
    if (result) return result;
    bool active = action == DONGLE_HEART_RATE_ACTION_START || action == DONGLE_HEART_RATE_ACTION_RENEW;
    uint8_t flags = state.flags & DONGLE_HEART_RATE_STATUS_FLAG_SUPPORTED;
    if (!state.session || (!probe && state.session != session)) return DONGLE_RPC_ERROR_STALE;
    if (active && (!flags || !(state.flags & DONGLE_HEART_RATE_STATUS_FLAG_ACTIVE) || state.owner != owner))
        return DONGLE_RPC_ERROR_STALE;

    // Only the renewing owner can receive a sample. Probe and Stop omit even the owner.
    memset(out, 0, DONGLE_HEART_RATE_STATUS_SIZE);
    out[DONGLE_HEART_RATE_STATUS_OFFSET_VERSION] = DONGLE_HEART_RATE_STATUS_VERSION;
    out[DONGLE_HEART_RATE_STATUS_OFFSET_LENGTH] = DONGLE_HEART_RATE_STATUS_SIZE;
    dongle_put32(out + DONGLE_HEART_RATE_STATUS_OFFSET_CONTROL_SESSION, state.session);
    if (active) {
        flags |= DONGLE_HEART_RATE_STATUS_FLAG_ACTIVE;
        dongle_put32(out + DONGLE_HEART_RATE_STATUS_OFFSET_OWNER, owner);
    }
    if (action == DONGLE_HEART_RATE_ACTION_RENEW && (state.flags & DONGLE_HEART_RATE_STATUS_FLAG_VALID) &&
        state.sequence && state.age_ms < DONGLE_HEART_RATE_STATUS_MAX_AGE_MS &&
        state.bpm >= DONGLE_HEART_RATE_STATUS_MIN_BPM && state.bpm <= DONGLE_HEART_RATE_STATUS_MAX_BPM) {
        flags |= DONGLE_HEART_RATE_STATUS_FLAG_VALID;
        out[DONGLE_HEART_RATE_STATUS_OFFSET_BPM] = state.bpm;
        dongle_put32(out + DONGLE_HEART_RATE_STATUS_OFFSET_SEQUENCE, state.sequence);
        dongle_put32(out + DONGLE_HEART_RATE_STATUS_OFFSET_AGE_MILLISECONDS, state.age_ms);
    }
    out[DONGLE_HEART_RATE_STATUS_OFFSET_FLAGS] = flags;
    *length = DONGLE_HEART_RATE_STATUS_SIZE;
    return 0;
}

// Maps report-2 style results to report-3 failure codes; zero means success.
static uint8_t error(uint8_t result) {
    switch(result){
        case DONGLE_ACCEPTED:return 0;
        case DONGLE_BUSY:return DONGLE_RPC_ERROR_BUSY;
        case DONGLE_STALE:return DONGLE_RPC_ERROR_STALE;
        case DONGLE_DISCONNECTED:return DONGLE_RPC_ERROR_DISCONNECTED;
        case DONGLE_UNSUPPORTED:return DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_TRANSPORT:return DONGLE_RPC_ERROR_TRANSPORT;
        default:return DONGLE_RPC_ERROR_MALFORMED;
    }
}
uint8_t dongle_features_request(uint8_t client,const uint8_t *p,uint16_t size,
    uint8_t *out,uint16_t capacity,uint16_t *length) {
    if(!p || !size || !out || !length)return DONGLE_RPC_ERROR_MALFORMED;
    *length=0;
    // The request and response share bounded storage; consume request arguments first.
    uint8_t op=p[0],result;
    switch(op){
        case DONGLE_FEATURE_WRITE_SETTING:
            if(size!=6)return DONGLE_RPC_ERROR_MALFORMED;
            return error(aacp_setting_write(p[1],dongle_u32(p+2)));
        case DONGLE_FEATURE_READ_SETTINGS_SNAPSHOT:
            if(size!=1 && (size!=2 || p[1]!=DONGLE_SETTINGS_SNAPSHOT_EXTENDED_SELECTOR))return DONGLE_RPC_ERROR_MALFORMED;
            *length=size==2 ? aacp_settings_snapshot_extended(out,capacity) : aacp_settings_snapshot(out,capacity);
            return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_CONFIGURE_AUDIO_PROFILE:
            if(size!=DONGLE_CONFIGURE_AUDIO_PROFILE_REQUEST_SIZE || capacity<DONGLE_AUDIO_PROFILE_SIZE)return DONGLE_RPC_ERROR_MALFORMED;
            result=dongle_playback_configure(p[DONGLE_CONFIGURE_AUDIO_PROFILE_OFFSET_REQUESTED_CODEC],
                p[DONGLE_CONFIGURE_AUDIO_PROFILE_OFFSET_RATE_MODE],
                dongle_u32(p+DONGLE_CONFIGURE_AUDIO_PROFILE_OFFSET_REQUESTED_BITRATE));
            if(result!=DONGLE_ACCEPTED)return error(result);
            *length=dongle_playback_status(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_SET_GAME_MODE:
            if(size!=DONGLE_SET_GAME_MODE_REQUEST_SIZE || p[DONGLE_SET_GAME_MODE_OFFSET_ENABLED]>DONGLE_SET_GAME_MODE_MAXIMUM_ENABLED ||
                capacity<DONGLE_AUDIO_PROFILE_SIZE)return DONGLE_RPC_ERROR_MALFORMED;
            result=dongle_playback_game_mode(p[DONGLE_SET_GAME_MODE_OFFSET_ENABLED]!=0);
            if(result!=DONGLE_ACCEPTED)return error(result);
            *length=dongle_playback_status(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_READ_PERFORMANCE:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_playback_diagnostics(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_START_NEARBY_FINDER:
            if(size!=1 || capacity<DONGLE_NEARBY_FINDER_SIZE)return DONGLE_RPC_ERROR_MALFORMED;
            result=dongle_finder_start(client);
            if(result!=DONGLE_ACCEPTED)return error(result);
            *length=dongle_finder_snapshot(client,out,capacity);return *length?0:DONGLE_RPC_ERROR_BUSY;
        case DONGLE_FEATURE_READ_NEARBY_FINDER:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_finder_snapshot(client,out,capacity);return *length?0:DONGLE_RPC_ERROR_BUSY;
        case DONGLE_FEATURE_STOP_NEARBY_FINDER:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            return error(dongle_finder_stop(client));
        case DONGLE_FEATURE_READ_AUDIO_PROFILE:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_playback_status(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_READ_AUDIO_TRACE:
#if AIRPODS_RADIO_STUDY
            if (size==2 && p[1]==8) {
                if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
                *length=radio_returns_pack(out,capacity);
                return *length ? 0 : DONGLE_RPC_ERROR_UNSUPPORTED;
            }
            if (size==2 && (p[1]==TIMING_READ || p[1]==TIMING_CLOCK ||
                            p[1]==TIMING_RETRIES || p[1]==TIMING_REQUEST_RETRIES ||
                            p[1]==TIMING_DETAIL || p[1]==TIMING_REQUEST_DETAIL ||
                            p[1]==TIMING_CHANNELS || p[1]==TIMING_CHANNEL_RX ||
                            p[1]==TIMING_CHANNEL_SURVEY)) {
                if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
                *length=bt_hci_radio_timing(out,capacity,p[1]);
                return *length ? 0 : DONGLE_RPC_ERROR_UNSUPPORTED;
            }
            if (size==2 && p[1]==5) {
                if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
                *length=radio_study_pack(out,capacity);
                return *length ? 0 : DONGLE_RPC_ERROR_UNSUPPORTED;
            }
#endif
            if (size==2 && p[1]==4) {
                if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
                *length=dongle_playback_incident(out,capacity);
                return *length ? 0 : DONGLE_RPC_ERROR_UNSUPPORTED;
            }
            if (size==2 && p[1]==3) {
                if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
                *length=dongle_playback_usb_queue(out,capacity);
                return *length ? 0 : DONGLE_RPC_ERROR_UNSUPPORTED;
            }
            if (size==2 && (p[1]==1 || p[1]==2)) {
                if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
                *length=dongle_playback_late_packet(p[1]==2,out,capacity);
                return *length ? 0 : DONGLE_RPC_ERROR_UNSUPPORTED;
            }
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_playback_trace(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_SET_DIAGNOSTIC_BLE_SCAN:
            if(size!=2 || p[1]>1)return DONGLE_RPC_ERROR_MALFORMED;
            ble_scan_diagnostic_pause(p[1]==0);return 0;
        case DONGLE_FEATURE_READ_AAC_ELD_INSPECTION:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_playback_inspect(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_ENABLE_AAC_ELD_INSPECTION:
            if(size!=2 || p[1]>1)return DONGLE_RPC_ERROR_MALFORMED;
            dongle_playback_inspect_enable(p[1]!=0);return 0;
        case DONGLE_FEATURE_READ_PHONE_INPUT_COUNTERS:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
#if AIRPODS_LEGACY_PHONE_RELAY
            *length=phone_sink_diagnostics(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
#else
            return DONGLE_RPC_ERROR_UNSUPPORTED;
#endif
        case DONGLE_FEATURE_READ_PHYSICAL_VOLUME:
            if(size!=1 || capacity<DONGLE_PHYSICAL_VOLUME_SIZE)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_volume_snapshot(client,out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_USB_HOST_VOLUME_AUTHORITY:
            if(!volume_authority_request_valid(p,size) || capacity<DONGLE_PHYSICAL_VOLUME_SIZE)
                return DONGLE_RPC_ERROR_MALFORMED;
            if(client!=DONGLE_CLIENT_USB)return DONGLE_RPC_ERROR_UNSUPPORTED;
            return error(dongle_volume_request(client,p,size,out,capacity,length));
        case DONGLE_FEATURE_DIAGNOSTIC_FLUSH_COMPARISON:
            if(size!=2 || p[1]>1)return DONGLE_RPC_ERROR_MALFORMED;
            if(client!=DONGLE_CLIENT_USB)return DONGLE_RPC_ERROR_UNSUPPORTED;
            return bt_hci_airpods_flush_comparison(p[1]!=0)?0:DONGLE_RPC_ERROR_BUSY;
        case DONGLE_FEATURE_DIAGNOSTIC_A2DP_PRIORITY:
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (capacity < 9 || (size != 1 && (size != 2 || p[1] > 1))) return DONGLE_RPC_ERROR_MALFORMED;
            if (size == 2) return DONGLE_RPC_ERROR_UNSUPPORTED;
            bt_hci_priority_snapshot(out);
            *length = 9;
            return 0;
        case DONGLE_FEATURE_READ_RADIO_AND_BITRATE:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=radio_snapshot(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_READ_ROUTING_STATUS:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=dongle_routing_snapshot(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_REQUEST_ROUTING_HANDOVER:
            if(size!=10 || capacity<32)return DONGLE_RPC_ERROR_MALFORMED;
            result=dongle_routing_request(p[1],dongle_u32(p+2),dongle_u32(p+6));
            if(result!=DONGLE_ACCEPTED)return error(result);
            *length=dongle_routing_snapshot(out,capacity);return *length?0:DONGLE_RPC_ERROR_UNSUPPORTED;
        case DONGLE_FEATURE_RECONNECT_POLICY: {
            if ((size!=1 && size!=2) || capacity<2 || (size==2 && p[1]>DONGLE_RECONNECT_POLICY_AUTOMATIC)) return DONGLE_RPC_ERROR_MALFORMED;
            bool automatic=false;
            result=dongle_reconnect_policy(size==2,size==2 && p[1]!=0,&automatic);
            if (result!=DONGLE_ACCEPTED) return error(result);
            out[0]=1;out[1]=automatic?DONGLE_RECONNECT_POLICY_AUTOMATIC:DONGLE_RECONNECT_POLICY_MANUAL;*length=2;return 0;
        }
        case DONGLE_FEATURE_MIC_TIMING:
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (size != 1 || capacity < DONGLE_MIC_TIMING_SIZE) return DONGLE_RPC_ERROR_MALFORMED;
            if (!aacp_control_ready()) return DONGLE_RPC_ERROR_DISCONNECTED;
            aacp_mic_timing_snapshot(out);
            *length = DONGLE_MIC_TIMING_SIZE;
            return 0;
        case DONGLE_FEATURE_GAME_BUFFER: {
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if ((size != 1 && size != 2) || capacity < DONGLE_GAME_BUFFER_SIZE)
                return DONGLE_RPC_ERROR_MALFORMED;
            uint8_t target = size == 2 ? p[1] : 0;
            if (size == 2 && target != DONGLE_GAME_BUFFER_TARGET_MS_15 &&
                target != DONGLE_GAME_BUFFER_TARGET_MS_30 && target != DONGLE_GAME_BUFFER_TARGET_MS_60)
                return DONGLE_RPC_ERROR_MALFORMED;
            uint8_t current;
            result = dongle_playback_game_buffer(size == 2, target, &current);
            if (result != DONGLE_ACCEPTED) return error(result);
            out[DONGLE_GAME_BUFFER_OFFSET_VERSION] = DONGLE_GAME_BUFFER_VERSION;
            out[DONGLE_GAME_BUFFER_OFFSET_TARGET] = current;
            *length = DONGLE_GAME_BUFFER_SIZE;
            return 0;
        }
        case DONGLE_FEATURE_STEM_SHORTCUTS:
            return stem_shortcuts(client, p, size, out, capacity, length);
        case DONGLE_FEATURE_HEART_RATE:
            return heart_rate(client, p, size, out, capacity, length);
        case DONGLE_FEATURE_CASE_FINDER:
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (size != DONGLE_CASE_FINDER_REQUEST_SIZE || capacity < DONGLE_NEARBY_FINDER_SIZE)
                return DONGLE_RPC_ERROR_MALFORMED;
            result = dongle_case_finder_request(p[DONGLE_CASE_FINDER_OFFSET_ACTION],out);
            if (result != DONGLE_ACCEPTED) return error(result);
            *length = DONGLE_NEARBY_FINDER_SIZE;
            return 0;
        case DONGLE_FEATURE_PRIMARY_STATUS: {
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (size != 1 || capacity < DONGLE_PRIMARY_STATUS_SIZE) return DONGLE_RPC_ERROR_MALFORMED;
            uint32_t session = aacp_control_session(), revision;
            if (!session || !aacp_control_ready()) return DONGLE_RPC_ERROR_DISCONNECTED;
            memset(out, 0, DONGLE_PRIMARY_STATUS_SIZE);
            out[DONGLE_PRIMARY_STATUS_OFFSET_VERSION] = DONGLE_PRIMARY_STATUS_VERSION;
            aacp_primary_snapshot(out + DONGLE_PRIMARY_STATUS_OFFSET_PRIMARY, &revision);
            dongle_put32(out + DONGLE_PRIMARY_STATUS_OFFSET_GENERATION, revision);
            dongle_put32(out + DONGLE_PRIMARY_STATUS_OFFSET_CONTROL_SESSION, session);
            *length = DONGLE_PRIMARY_STATUS_SIZE;
            return 0;
        }
#if AIRPODS_HEAD_TRACKING
        case DONGLE_FEATURE_MOTION_STATUS: {
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (size != 1 || capacity < DONGLE_MOTION_STATUS_SIZE) return DONGLE_RPC_ERROR_MALFORMED;
            if (!aacp_control_ready()) return DONGLE_RPC_ERROR_DISCONNECTED;
            head_motion_status_t motion = head_motion_status();
            out[0] = DONGLE_MOTION_STATUS_VERSION;
            out[1] = motion.primary;
            out[2] = motion.service;
            out[3] = motion.stage;
            out[4] = motion.rate_hz;
            out[5] = motion.advertised_valid;
            out[6] = motion.advertised;
            out[7] = 0;
            dongle_put32(out + 8, motion.generation);
            dongle_put32(out + 12, motion.envelopes);
            dongle_put32(out + 16, motion.poses);
            dongle_put32(out + 20, usb_motion_counts().queued);
            dongle_put32(out + 24, motion.withheld);
            dongle_put32(out + 28, aacp_control_session());
            *length = DONGLE_MOTION_STATUS_SIZE;
            return 0;
        }
#endif
        case DONGLE_FEATURE_READ_FIRMWARE_VERSION:
            if(size!=1)return DONGLE_RPC_ERROR_MALFORMED;
            *length=firmware_info(out,capacity);return *length?0:DONGLE_RPC_ERROR_MALFORMED;
        case DONGLE_FEATURE_READ_BATTERY_STATE:
            if(size!=1 || capacity<DONGLE_BATTERY_STATE_SIZE)return DONGLE_RPC_ERROR_MALFORMED;
            return battery_state(out,length);
        case DONGLE_FEATURE_RESTART_AUDIO: {
            if (client != DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
            if (size != DONGLE_RESTART_AUDIO_REQUEST_SIZE || capacity < DONGLE_RESTART_AUDIO_STATUS_SIZE ||
                p[DONGLE_RESTART_AUDIO_OFFSET_ACTION] > DONGLE_RESTART_AUDIO_ACTION_START)
                return DONGLE_RPC_ERROR_MALFORMED;
            uint32_t request_id = dongle_u32(p + DONGLE_RESTART_AUDIO_OFFSET_REQUEST_ID);
            if (!request_id) return DONGLE_RPC_ERROR_MALFORMED;
            uint8_t action = p[DONGLE_RESTART_AUDIO_OFFSET_ACTION];
            result = dongle_playback_restart_audio(action == DONGLE_RESTART_AUDIO_ACTION_START, request_id, out);
            if (result != DONGLE_ACCEPTED) return error(result);
            *length = DONGLE_RESTART_AUDIO_STATUS_SIZE;
            return 0;
        }
        default:return DONGLE_RPC_ERROR_UNSUPPORTED;
    }
}
void dongle_features_disconnect(uint8_t client) {
    dongle_finder_disconnect(client);dongle_volume_client_disconnect(client);
    if(client==DONGLE_CLIENT_USB) {
        (void)bt_hci_airpods_flush_comparison(false);
        bt_hci_priority_transition(PRIORITY_USB_LOST);
    }
}
void dongle_features_poll(void) { dongle_playback_poll();dongle_finder_poll(); }
