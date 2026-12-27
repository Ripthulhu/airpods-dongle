// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#include "../src/tinyusb/dongle_features.c"
#if AIRPODS_RADIO_STUDY
uint16_t radio_returns_pack(uint8_t *out, uint16_t capacity) {
    if (capacity<20) return 0;
    out[0]=1;
    return 20;
}
uint16_t radio_study_pack(uint8_t *out, uint16_t capacity) {
    (void)out; (void)capacity; return 0;
}
uint16_t bt_hci_radio_timing(uint8_t *out, uint16_t capacity, uint8_t selector) {
    if (capacity<1) return 0;
    out[0]=selector;
    return 1;
}
#endif
#if AIRPODS_HEAD_TRACKING
head_motion_status_t head_motion_status(void) {
    return (head_motion_status_t){1023, 990, 41, 5, 16, 2, 2, 30, 50, true};
}
usb_motion_counts_t usb_motion_counts(void) {return (usb_motion_counts_t){985, 960, 950};}
#endif

static unsigned setting_writes, profile_writes, game_writes, starts, stops, polls;
static unsigned legacy_snapshots,extended_snapshots;
static dongle_readback_t battery_readback;
void aacp_mic_timing_snapshot(uint8_t *out) {
    memset(out,0,DONGLE_MIC_TIMING_SIZE);
    out[0]=1;
    out[DONGLE_MIC_TIMING_SIZE-1]=0x4e;
}
void aacp_primary_snapshot(uint8_t *primary, uint32_t *revision) {
    *primary = 2;
    *revision = 41;
}
static bool battery_ready;
static uint32_t battery_session;
static aacp_stem_state_t stem_status;
static unsigned stem_renewals, stem_stops, stem_previous;
aacp_stem_state_t aacp_stem_state(void) { return stem_status; }
bool aacp_stem_renew(uint32_t session, uint32_t owner, uint32_t ack) {
    assert(session == stem_status.session && owner);
    if (owner != stem_status.owner) return false;
    ++stem_renewals;
    if (ack == stem_status.sequence) stem_status.event = 0;
    return true;
}
uint8_t aacp_stem_previous(uint32_t session, uint32_t owner, uint32_t ack) {
    assert(session == stem_status.session && owner && ack);
    if (owner != stem_status.owner || ack != stem_status.sequence || !stem_status.event)
        return DONGLE_RPC_ERROR_STALE;
    ++stem_previous;
    stem_status.event=0;
    return 0;
}
void aacp_stem_stop(uint32_t owner) {
    assert(owner && owner == stem_status.owner);
    ++stem_stops;
    stem_status.owner = 0;
    stem_status.flags = 3;
}
static uint64_t battery_now;
bool aacp_control_ready(void) {return battery_ready;}
uint32_t aacp_control_session(void) {return battery_session;}
const dongle_readback_t *aacp_control_readback(void) {return &battery_readback;}
uint64_t dongle_uptime_ms(void) {return battery_now;}
static uint8_t result=DONGLE_ACCEPTED;
static uint8_t expected_setting_id=0x28;
static bool diagnostic_scan_paused;
static bool inspection_active;
static unsigned volume_reads,volume_writes,volume_disconnects;
static unsigned flush_comparison_calls;
static bool flush_comparison_active,flush_comparison_ready=true;
static unsigned priority_reads;
void bt_hci_priority_snapshot(uint8_t out[9]) {++priority_reads;memset(out,0,9);out[0]=3;out[6]=UINT8_MAX;}
void bt_hci_priority_transition(enum priority_reason reason) {assert(reason==PRIORITY_USB_LOST);}
uint32_t btstack_run_loop_get_time_ms(void) {return 12345;}
static unsigned radio_reads,adaptive_reads;
static unsigned routing_reads,routing_writes;
static unsigned policy_queries,policy_changes;
static bool automatic_reconnect;
static unsigned game_buffer_calls;
static uint8_t saved_game_buffer=30;
uint8_t dongle_playback_game_buffer(bool set,uint8_t ms,uint8_t *current) {
    ++game_buffer_calls;
    if(result!=DONGLE_ACCEPTED)return result;
    if(set)saved_game_buffer=ms;
    else assert(!ms);
    *current=saved_game_buffer;
    return DONGLE_ACCEPTED;
}
uint8_t dongle_reconnect_policy(bool set,bool automatic,bool *current) {
    if(set)++policy_changes;else ++policy_queries;
    if(result!=DONGLE_ACCEPTED)return result;
    if(set)automatic_reconnect=automatic;
    *current=automatic_reconnect;return DONGLE_ACCEPTED;
}
uint16_t dongle_routing_snapshot(uint8_t *out,uint16_t capacity) {
    ++routing_reads;if(capacity<32)return 0;
    memset(out,0,32);out[0]=1;out[1]=32;return 32;
}
uint8_t dongle_routing_request(uint8_t action,uint32_t expected,uint32_t nonce) {
    assert(action==1 && expected==17 && nonce==999);++routing_writes;return result;
}
bool bt_hci_radio_diagnostics(bt_hci_radio_diagnostics_t *out) {
    ++radio_reads;memset(out,0,sizeof(*out));
    out->epoch=17;out->handle=0x123;out->active=true;out->pending=true;
    out->valid=31;out->failed=2;out->unavailable=8;out->rssi=-12;out->quality=200;
    out->tx_power=-4;out->max_tx_power=9;out->afh_mode=1;out->afh_map[0]=0x55;
    for(unsigned i=0;i<5;++i)out->age_ms[i]=i?i*100:UINT32_MAX;
    out->flush_events=5;out->completed_packets=987;return true;
}
uint16_t dongle_playback_adaptive_snapshot(uint8_t *out,uint16_t capacity) {
    ++adaptive_reads;assert(capacity==64);
    memset(out,0,64);out[0]=1;out[1]=3;dongle_put32(out+4,192000);return 64;
}
bool bt_hci_airpods_flush_comparison(bool enabled) {
    ++flush_comparison_calls;
    if(enabled && !flush_comparison_ready)return false;
    flush_comparison_active=enabled;return true;
}
uint16_t dongle_volume_snapshot(uint8_t client,uint8_t *out,uint16_t capacity) {
    assert(client<2);++volume_reads;
    if(capacity<24)return 0;
    memset(out,0,24);out[0]=1;out[2]=47;return 24;
}
uint8_t dongle_volume_request(uint8_t client,const uint8_t *p,uint16_t size,
                             uint8_t *out,uint16_t capacity,uint16_t *length) {
    assert(client==0 && size==7 && p[0]==17 && capacity>=24);
    uint8_t action=p[1],level=p[6];uint32_t token=dongle_u32(p+2);
    ++volume_writes;
    if(result!=DONGLE_ACCEPTED)return result;
    memset(out,0,24);out[0]=1;out[2]=level;
    out[3]=action;dongle_put32(out+8,token);*length=24;
    return result;
}
void dongle_volume_client_disconnect(uint8_t client) {assert(client<2);++volume_disconnects;}
#if AIRPODS_LEGACY_PHONE_RELAY
uint16_t phone_sink_diagnostics(uint8_t *out,uint16_t cap) {
    if(cap<64)return 0;
    memset(out,0,64);out[0]=2;out[3]=15;return 64;
}
#endif
void dongle_playback_inspect_enable(bool active) {inspection_active=active;}
uint16_t dongle_playback_inspect(uint8_t *out,uint16_t cap) {
    if(cap<400)return 0;
    memset(out,0,400);out[0]=1;return 400;
}
void ble_scan_diagnostic_pause(bool paused) {diagnostic_scan_paused=paused;}
static uint32_t expected_setting_value=UINT32_C(0x89abcdef);
uint8_t aacp_setting_write(uint8_t id,uint32_t value) {
    assert(id==expected_setting_id && value==expected_setting_value);setting_writes++;return result;
}
uint16_t aacp_settings_snapshot(uint8_t *out,uint16_t cap) {
    ++legacy_snapshots;
    if(cap<2)return 0;
    out[0]=1;out[1]=0;return 2;
}
uint16_t aacp_settings_snapshot_extended(uint8_t *out,uint16_t cap) {
    ++extended_snapshots;
    if(cap<15)return 0;
    memset(out,0,15);out[0]=1;out[1]=1;out[2]=0x37;return 15;
}
uint8_t dongle_playback_configure(uint8_t codec,uint8_t mode,uint32_t bitrate) {
    assert(codec==3 && mode==1 && bitrate==174000);profile_writes++;return result;
}
uint8_t dongle_playback_game_mode(bool enabled) {assert(enabled);game_writes++;return result;}
static unsigned restart_writes, restart_reads;
uint8_t dongle_playback_restart_audio(bool start, uint32_t request_id, uint8_t out[8]) {
    assert(request_id == UINT32_C(0xa1b2c3d4));
    if (start) ++restart_writes;
    else ++restart_reads;
    if (result != DONGLE_ACCEPTED) return result;
    const uint8_t status[] = {1, start ? 1 : 4, 2, 0};
    memcpy(out, status, sizeof(status));
    dongle_put32(out + sizeof(status), request_id);
    return result;
}
uint16_t dongle_playback_status(uint8_t *out,uint16_t cap) {
    if(cap<20)return 0;
    memset(out,0,20);out[0]=1;return 20;
}
uint16_t dongle_playback_diagnostics(uint8_t *out,uint16_t cap) {
    if(cap<64)return 0;
    memset(out,0,64);out[0]=1;return 64;
}
uint16_t dongle_playback_trace(uint8_t *out,uint16_t cap) {
    if(cap<512)return 0;
    memset(out,0,512);out[0]=1;return 512;
}
uint16_t dongle_playback_incident(uint8_t *out,uint16_t cap) {
    if(cap<8)return 0;
    memset(out,0,8);out[0]=1;out[1]=16;return 8;
}
uint16_t dongle_playback_usb_queue(uint8_t *out,uint16_t cap) {
    if(cap<12)return 0;
    memset(out,0,12);out[0]=1;return 12;
}
uint16_t dongle_playback_late_packet(bool arm,uint8_t *out,uint16_t cap) {
    if (cap<76) return 0;
    memset(out,0,76);out[0]=1;out[1]=arm?1:2;return 76;
}
uint8_t dongle_finder_start(uint8_t client) {assert(client==1);starts++;return result;}
uint8_t dongle_finder_stop(uint8_t client) {assert(client==1);stops++;return result;}
uint16_t dongle_finder_snapshot(uint8_t client,uint8_t *out,uint16_t cap) {
    assert(client==1);if(cap<24)return 0;memset(out,0,24);out[0]=1;return 24;
}
void dongle_playback_poll(void) {polls++;}
void dongle_finder_poll(void) {polls++;}
uint8_t dongle_case_finder_request(uint8_t action,uint8_t *out) {
    assert(action==1);
    memset(out,0,24);
    out[0]=1;
    return DONGLE_ACCEPTED;
}
void dongle_finder_disconnect(uint8_t client) {assert(client<2);stops++;}

static void battery_state_feature(void) {
    uint8_t request[2] = {28, 0}, out[64];
    uint16_t length = 99;
    dongle_readback_clear(&battery_readback);
    memset(out, 0xa5, sizeof(out));
    battery_session = 42;
    battery_ready = false;
    assert(dongle_features_request(0, request, 1, out, sizeof(out), &length) == DONGLE_RPC_ERROR_DISCONNECTED && !length);
    assert(out[0] == 0xa5);
    battery_ready = true;
    battery_session = 0;
    assert(dongle_features_request(1, request, 1, out, sizeof(out), &length) == DONGLE_RPC_ERROR_DISCONNECTED && !length);
    battery_session = 42;
    assert(dongle_features_request(0, request, 2, out, sizeof(out), &length) == DONGLE_RPC_ERROR_MALFORMED && !length);
    assert(dongle_features_request(0, request, 1, out, 43, &length) == DONGLE_RPC_ERROR_MALFORMED && !length);
    assert(!dongle_features_request(0, request, 1, out, sizeof(out), &length) && length == 44);
    const uint8_t empty[] = {
        1,44,3,0,42,0,0,0,
        255,255,0,0,255,255,255,255,0,0,0,0,
        255,255,0,0,255,255,255,255,0,0,0,0,
        255,255,0,0,255,255,255,255,0,0,0,0,
    };
    assert(!memcmp(out, empty, sizeof(empty)) && out[44] == 0xa5);

    const uint8_t policy_report[] = {4,0,4,0,4,0,2, 4,1,80,5,0, 2,1,79,6,0};
    dongle_readback_packet(&battery_readback, policy_report, sizeof(policy_report), 100);
    battery_now = 200;
    dongle_readback_t before = battery_readback;
    for (uint8_t client = 0; client < 2; ++client) {
        out[0] = 28;
        assert(!dongle_features_request(client, out, 1, out, sizeof(out), &length) && length == 44);
        assert(out[0] == 1 && out[1] == 44 && out[2] == 3 && !out[3] && dongle_u32(out+4) == 42);
        assert(out[8] == 80 && out[9] == 5 && out[10] == 1 && !out[11]);
        assert(out[20] == 79 && out[21] == 6 && out[22] == 1 && !out[23]);
        assert(dongle_u32(out+12) == 100u+client && dongle_u32(out+16) == 1);
        assert(dongle_u32(out+24) == 100u+client && dongle_u32(out+28) == 1);
        assert(!memcmp(out+32, empty+32, 12));
        assert(!memcmp(&battery_readback, &before, sizeof(before)));
        ++battery_now;
    }
    const uint8_t unknown_report[] = {4,0,4,0,4,0,2, 4,1,88,4,0, 8,1,255,255,0};
    dongle_readback_packet(&battery_readback, unknown_report, sizeof(unknown_report), 300);
    battery_now = 350;
    assert(!dongle_features_request(1, request, 1, out, sizeof(out), &length));
    assert(out[8] == 88 && out[9] == 4 && out[10] == 1 && dongle_u32(out+12) == 50 && dongle_u32(out+16) == 2);
    assert(out[32] == 255 && out[33] == 255 && out[34] == 1 && dongle_u32(out+36) == 50 && dongle_u32(out+40) == 1);
    assert(dongle_u32(out+24) == 250 && dongle_u32(out+28) == 1);
    battery_now = UINT64_C(1) << 33;
    assert(!dongle_features_request(0, request, 1, out, sizeof(out), &length));
    assert(dongle_u32(out+12) == UINT32_MAX-1u && dongle_u32(out+24) == UINT32_MAX-1u && dongle_u32(out+36) == UINT32_MAX-1u);
    battery_ready = false;
    assert(dongle_features_request(0, request, 1, out, sizeof(out), &length) == DONGLE_RPC_ERROR_DISCONNECTED && !length);
}

static void stem_shortcuts_feature(void) {
    // Same frames as the Rust client fixtures. The report-3 worker reuses the request buffer.
    uint8_t probe[14] = {35}, renew[14] = {35,1,42,0,0,0,0x78,0x56,0x34,0x12,9};
    uint8_t expected[18] = {1,15,7,1,42,0,0,0,0x78,0x56,0x34,0x12,10,0,0,0,44,1};
    uint8_t out[18], visible[18] = {1,3,0,0,42};
    uint16_t n = 0;
    battery_session = 42;
    stem_status = (aacp_stem_state_t){.session=42, .owner=0x12345678, .sequence=10,
        .age_ms=300, .event=7, .bud=1, .flags=15};
    battery_ready = false;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_DISCONNECTED && !n);
    battery_ready = true;
    assert(dongle_features_request(1,renew,14,out,18,&n)==DONGLE_RPC_ERROR_UNSUPPORTED);
    assert(dongle_features_request(0,renew,13,out,18,&n)==DONGLE_RPC_ERROR_MALFORMED);
    assert(dongle_features_request(0,renew,14,out,17,&n)==DONGLE_RPC_ERROR_MALFORMED);
    assert(!dongle_features_request(0,probe,14,out,18,&n) && n==18 && !memcmp(out,visible,n));
    probe[6] = 9;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_MALFORMED && !n);
    probe[1] = 4;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_MALFORMED);
    probe[1] = 1;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_MALFORMED);
    probe[2] = 41;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_STALE);
    probe[2] = 42;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_BUSY);
    probe[1] = 2;
    assert(dongle_features_request(0,probe,14,out,18,&n)==DONGLE_RPC_ERROR_STALE);
    assert(!stem_renewals && !stem_stops);
    for (unsigned i = 0; i < 2; ++i) {
        memcpy(out,renew,14);
        assert(!dongle_features_request(0,out,14,out,18,&n) && n==18 && !memcmp(out,expected,n));
    }
    renew[10] = 10;
    assert(!dongle_features_request(0,renew,14,out,18,&n) && n==18 && stem_renewals==3);
    assert(!out[2] && !out[3] && !dongle_u32(out+12) && !out[16] && !out[17]);
    renew[1] = 3;
    stem_status.sequence=11;stem_status.event=7;
    assert(dongle_features_request(0,renew,14,out,18,&n)==DONGLE_RPC_ERROR_STALE);
    renew[10] = 0;
    assert(dongle_features_request(0,renew,14,out,18,&n)==DONGLE_RPC_ERROR_MALFORMED);
    renew[10] = 11;
    assert(dongle_features_request(1,renew,14,out,18,&n)==DONGLE_RPC_ERROR_UNSUPPORTED);
    assert(!stem_previous);
    memcpy(out,renew,14);
    assert(!dongle_features_request(0,out,14,out,18,&n) && n==18 && !memcmp(out,visible,n));
    assert(stem_previous==1 && stem_renewals==3 && !stem_stops);
    renew[1] = 2;
    assert(dongle_features_request(0,renew,14,out,18,&n)==DONGLE_RPC_ERROR_MALFORMED && !stem_stops);
    renew[10] = 0;
    assert(!dongle_features_request(0,renew,14,out,18,&n) && n==18 && !memcmp(out,visible,n));
    assert(stem_stops==1);
    battery_ready = false;
    battery_session = 0;
}

static unsigned heart_requests;
static aacp_heart_rate_state_t heart_status;
uint8_t aacp_heart_rate_request(uint8_t action, uint32_t session, uint32_t owner,
                                aacp_heart_rate_state_t *out) {
    ++heart_requests;
    if (action == 0) assert(!session && !owner);
    else if (session != heart_status.session || owner != heart_status.owner) return DONGLE_RPC_ERROR_STALE;
    *out = heart_status;
    return 0;
}
static void heart_rate_feature(void) {
    uint8_t cmd[20] = {37}, out[20];
    uint16_t n = 99;
    assert(dongle_features_request(1,cmd,10,out,20,&n)==DONGLE_RPC_ERROR_UNSUPPORTED && !n);
    assert(dongle_features_request(0,cmd,9,out,20,&n)==DONGLE_RPC_ERROR_MALFORMED && !n);
    assert(dongle_features_request(0,cmd,11,out,20,&n)==DONGLE_RPC_ERROR_MALFORMED && !n);
    assert(dongle_features_request(0,cmd,10,out,19,&n)==DONGLE_RPC_ERROR_MALFORMED && !n);
    for (unsigned action = 0; action <= 4; ++action) {
        cmd[1] = action;
        for (unsigned fields = 0; fields < 4; ++fields) {
            cmd[2] = fields & 1;
            cmd[6] = fields & 2;
            if (action == 0 ? !fields : action <= 3 && fields == 3) continue;
            assert(dongle_features_request(0,cmd,10,out,20,&n)==DONGLE_RPC_ERROR_MALFORMED && !n);
        }
    }
    assert(!heart_requests);
    // Even if the source supplies a full active sample, only Renew may expose it.
    heart_status = (aacp_heart_rate_state_t){.session=0x44332211, .owner=0x88776655, .sequence=9,
                                             .age_ms=2499, .flags=7, .bpm=220};
    for (unsigned action = 0; action <= 3; ++action) {
        memset(cmd,0,sizeof(cmd));
        cmd[0]=37;cmd[1]=action;
        uint8_t expected[20]={1,20,1,0,0x11,0x22,0x33,0x44};
        if (action) { dongle_put32(cmd+2,heart_status.session);dongle_put32(cmd+6,heart_status.owner); }
        if (action==1 || action==2) { expected[2]=3;dongle_put32(expected+8,heart_status.owner); }
        if (action==2) { expected[2]=7;expected[3]=220;expected[12]=9;expected[16]=0xc3;expected[17]=9; }
        assert(!dongle_features_request(0,cmd,10,cmd,20,&n) && n==20 && !memcmp(cmd,expected,20));
    }
    uint8_t renew[10]={37,2,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88};
    for (unsigned i=0;i<5;++i) {
        heart_status.bpm=i==0 ? 29 : i==1 ? 221 : 30;
        heart_status.age_ms=i==2 ? 2500 : 0;
        heart_status.sequence=i==3 ? 0 : 9;
        heart_status.flags=i==4 ? 3 : 7;
        assert(!dongle_features_request(0,renew,10,out,20,&n) && n==20 && out[2]==3);
        assert(!out[3] && !dongle_u32(out+12) && !dongle_u32(out+16));
    }
    ++renew[6];
    assert(dongle_features_request(0,renew,10,out,20,&n)==DONGLE_RPC_ERROR_STALE && !n);
}

int main(void) {
    {
        uint8_t cmd[24]={36,1};uint16_t size=0;
        assert(dongle_features_request(1,cmd,2,cmd,24,&size)==DONGLE_RPC_ERROR_UNSUPPORTED);
        assert(dongle_features_request(0,cmd,1,cmd,24,&size)==DONGLE_RPC_ERROR_MALFORMED);
        assert(dongle_features_request(0,cmd,2,cmd,23,&size)==DONGLE_RPC_ERROR_MALFORMED);
        assert(!dongle_features_request(0,cmd,2,cmd,24,&size) && size==24 && cmd[0]==1);
    }
    heart_rate_feature();
    stem_shortcuts_feature();
    battery_state_feature();
    uint8_t out[64],p[64]={1,0x28,0xef,0xcd,0xab,0x89};uint16_t n=99;
    uint8_t priority_request[9]={25};
    assert(dongle_features_request(1,priority_request,1,out,64,&n)==7 && !n);
    assert(dongle_features_request(0,priority_request,1,out,8,&n)==1 && !n);
    for(unsigned value=0;value<=1;++value) {
        priority_request[1]=(uint8_t)value;
        assert(dongle_features_request(0,priority_request,2,out,64,&n)==7 && !n);
    }
    assert(!priority_reads);
    assert(!dongle_features_request(0,priority_request,1,priority_request,sizeof(priority_request),&n));
    assert(n==9 && priority_request[0]==3 && priority_request[6]==255 && priority_reads==1);
    assert(dongle_features_request(1,NULL,1,out,64,&n)==1);
    assert(dongle_features_request(1,p,0,out,64,&n)==1);
    assert(dongle_features_request(1,p,6,out,64,NULL)==1);
    for(unsigned size=1;size<6;size++)assert(dongle_features_request(1,p,size,out,64,&n)==1);
    assert(!setting_writes);
    assert(dongle_features_request(1,p,6,p,64,&n)==0 && n==0 && setting_writes==1);
    const uint8_t results[]={DONGLE_BUSY,DONGLE_STALE,DONGLE_DISCONNECTED,DONGLE_UNSUPPORTED,DONGLE_MALFORMED};
    const uint8_t errors[]={2,3,4,7,1};
    for(unsigned i=0;i<sizeof(results);i++){
        result=results[i];assert(dongle_features_request(1,p,6,out,64,&n)==errors[i] && n==0);
    }
    result=DONGLE_ACCEPTED;
    const uint8_t hold_cycle[]={1,0x1a,11,0,0,0};
    expected_setting_id=0x1a;expected_setting_value=11;
    for(uint8_t client=0;client<2;++client)
        assert(dongle_features_request(client,hold_cycle,sizeof(hold_cycle),out,64,&n)==0 && !n);
    assert(setting_writes==8);
    uint8_t profile[]={3,3,1,0xb0,0xa7,2,0};
    assert(dongle_features_request(1,profile,7,out,19,&n)==1 && !profile_writes);
    assert(dongle_features_request(1,profile,7,out,64,&n)==0 && n==20 && profile_writes==1);
    uint8_t game[]={4,1};
    assert(dongle_features_request(1,game,2,out,19,&n)==1 && !game_writes);
    game[1]=2;assert(dongle_features_request(1,game,2,out,64,&n)==1 && !game_writes);
    game[1]=1;assert(dongle_features_request(1,game,2,out,64,&n)==0 && n==20 && game_writes==1);
    p[0]=6;assert(dongle_features_request(1,p,1,out,23,&n)==1 && !starts);
    assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==24 && starts==1);
    p[0]=7;assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==24 && starts==1);
    p[0]=8;assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==0 && stops==1);
    p[0]=2;assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==2 && out[0]==1);
    assert(legacy_snapshots==1 && !extended_snapshots);
    const uint8_t extended[]={2,1};
    assert(dongle_features_request(1,extended,2,out,64,&n)==0 && n==15 && out[1]==1 && out[2]==0x37);
    assert(legacy_snapshots==1 && extended_snapshots==1);
    assert(dongle_features_request(1,extended,2,out,14,&n)==7 && !n);
    assert(dongle_features_request(1,p,1,out,1,&n)==7 && !n);
    unsigned old_legacy=legacy_snapshots,old_extended=extended_snapshots;
    const uint8_t bad_selectors[][3]={{2,0,0},{2,2,0},{2,255,0},{2,1,0}};
    for(unsigned i=0;i<sizeof(bad_selectors)/sizeof(*bad_selectors);++i)
        assert(dongle_features_request(1,bad_selectors[i],i==3 ? 3 : 2,out,64,&n)==1 && !n);
    assert(legacy_snapshots==old_legacy && extended_snapshots==old_extended);
    memcpy(p,extended,sizeof(extended));
    assert(dongle_features_request(1,p,2,p,64,&n)==0 && n==15 && p[0]==1 && p[1]==1 && p[2]==0x37);
    p[0]=5;assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==64);
    p[0]=9;assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==20);
    uint8_t trace[512];p[0]=11;
    assert(dongle_features_request(1,p,1,trace,511,&n)==7 && !n);
    assert(dongle_features_request(1,p,1,trace,512,&n)==0 && n==512 && trace[0]==1);
    for (unsigned selector=1;selector<=2;++selector) {
        p[1]=(uint8_t)selector;
        assert(dongle_features_request(1,p,2,trace,512,&n)==7 && !n);
        assert(dongle_features_request(0,p,2,trace,75,&n)==7 && !n);
        assert(dongle_features_request(0,p,2,trace,76,&n)==0 && n==76 && trace[1]==3-selector);
    }
    p[1]=3;
    assert(dongle_features_request(1,p,2,trace,12,&n)==7 && !n);
    assert(dongle_features_request(0,p,2,trace,11,&n)==7 && !n);
    assert(dongle_features_request(0,p,2,trace,12,&n)==0 && n==12 && trace[0]==1);
    p[1]=4;
    assert(dongle_features_request(1,p,2,trace,8,&n)==7 && !n);
    assert(dongle_features_request(0,p,2,trace,7,&n)==7 && !n);
    assert(dongle_features_request(0,p,2,trace,8,&n)==0 && n==8 && trace[0]==1 && trace[1]==16);
    assert(dongle_features_request(0,p,3,trace,8,&n)==1 && !n);
    p[1]=8;
    assert(dongle_features_request(0,p,3,trace,512,&n)==1 && !n);
#if AIRPODS_RADIO_STUDY
    assert(dongle_features_request(1,p,2,trace,512,&n)==7 && !n);
    assert(dongle_features_request(0,p,2,trace,19,&n)==7 && !n);
    assert(dongle_features_request(0,p,2,trace,512,&n)==0 && n==20 && trace[0]==1);
#else
    assert(dongle_features_request(0,p,2,trace,512,&n)==1 && !n);
#endif
    for (p[1]=9;p[1]<=15;++p[1]) {
        assert(dongle_features_request(0,p,3,trace,512,&n)==1 && !n);
#if AIRPODS_RADIO_STUDY
        assert(dongle_features_request(1,p,2,trace,512,&n)==7 && !n);
        assert(!dongle_features_request(0,p,2,trace,512,&n) && n==1 && trace[0]==p[1]);
#else
        assert(dongle_features_request(0,p,2,trace,512,&n)==1 && !n);
#endif
    }
    p[1]=16;
    assert(dongle_features_request(0,p,2,trace,512,&n)==1 && !n);
    p[1]=0;
    assert(dongle_features_request(0,p,2,trace,76,&n)==1 && !n);
    const uint8_t scan_off[]={12,0},scan_on[]={12,1},bad_scan[]={12,2};
    assert(dongle_features_request(1,scan_off,2,out,64,&n)==0 && !n && diagnostic_scan_paused);
    assert(dongle_features_request(1,scan_on,2,out,64,&n)==0 && !diagnostic_scan_paused);
    assert(dongle_features_request(1,bad_scan,2,out,64,&n)==1);
    p[0]=13;assert(dongle_features_request(1,p,1,trace,399,&n)==7 && !n);
    assert(dongle_features_request(1,p,1,trace,400,&n)==0 && n==400 && trace[0]==1);
    const uint8_t enable[]={14,1},disable[]={14,0},bad_enable[]={14,2};
    assert(dongle_features_request(1,enable,2,out,64,&n)==0 && inspection_active && !n);
    assert(dongle_features_request(1,disable,2,out,64,&n)==0 && !inspection_active);
    assert(dongle_features_request(1,bad_enable,2,out,64,&n)==1);
    p[0]=15;
    assert(dongle_features_request(1,p,1,out,63,&n)==7 && n==0);
    assert(dongle_features_request(1,p,2,out,64,&n)==1 && n==0);
#if AIRPODS_LEGACY_PHONE_RELAY
    assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==64 && out[0]==2 && out[3]==15);
#else
    assert(dongle_features_request(DONGLE_CLIENT_USB,p,1,out,64,&n)==DONGLE_RPC_ERROR_UNSUPPORTED && !n);
#endif
    p[0]=16;
    assert(dongle_features_request(1,p,2,out,64,&n)==1 && !volume_reads);
    assert(dongle_features_request(1,p,1,out,23,&n)==1 && !volume_reads);
    assert(dongle_features_request(1,p,1,out,64,&n)==0 && n==24 && out[2]==47 && volume_reads==1);
    uint8_t acquire[]={17,0,0,0,0,0,0};
    for(unsigned size=1;size<7;++size)
        assert(dongle_features_request(0,acquire,size,out,64,&n)==1 && !volume_writes);
    assert(dongle_features_request(0,acquire,7,out,23,&n)==1 && !volume_writes);
    assert(dongle_features_request(1,acquire,7,out,64,&n)==7 && !volume_writes);
    assert(dongle_features_request(0,acquire,7,out,64,&n)==0 && n==24 && volume_writes==1);
    const uint8_t bad[][7]={{17,4,1,0,0,0,0},{17,0,1,0,0,0,0},{17,0,0,0,0,0,1},
        {17,1,0,0,0,0,0},{17,2,1,0,0,0,1},{17,3,1,0,0,0,128}};
    for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i)
        assert(dongle_features_request(0,bad[i],7,out,64,&n)==1 && volume_writes==1);
    uint8_t absolute[]={17,3,0x78,0x56,0x34,0x12,127};
    for(unsigned i=0;i<sizeof(results);++i){
        result=results[i];
        assert(dongle_features_request(0,absolute,7,out,64,&n)==errors[i] && n==0);
    }
    result=DONGLE_ACCEPTED;
    memcpy(p,absolute,sizeof(absolute));
    assert(dongle_features_request(0,p,7,p,64,&n)==0 && n==24 && p[2]==127 &&
        p[3]==3 && dongle_u32(p+8)==UINT32_C(0x12345678));
    uint8_t comparison[]={18,1};
    assert(dongle_features_request(0,comparison,1,out,64,&n)==1 && !flush_comparison_calls);
    assert(dongle_features_request(0,comparison,3,out,64,&n)==1 && !flush_comparison_calls);
    comparison[1]=2;
    assert(dongle_features_request(0,comparison,2,out,64,&n)==1 && !flush_comparison_calls);
    comparison[1]=1;
    assert(dongle_features_request(1,comparison,2,out,64,&n)==7 && !flush_comparison_calls);
    flush_comparison_ready=false;
    assert(dongle_features_request(0,comparison,2,out,64,&n)==2 && !n && !flush_comparison_active);
    flush_comparison_ready=true;
    assert(dongle_features_request(0,comparison,2,comparison,2,&n)==0 && !n && flush_comparison_active);
    comparison[1]=0;
    assert(dongle_features_request(0,comparison,2,out,64,&n)==0 && !n && !flush_comparison_active);
    p[0]=0;assert(dongle_features_request(1,p,1,out,64,&n)==7 && n==0);
    p[0]=19;
    assert(dongle_features_request(0,p,2,trace,128,&n)==1 && !radio_reads);
    assert(dongle_features_request(0,p,1,trace,127,&n)==7 && !radio_reads);
    for(uint8_t client=0;client<2;++client) {
        trace[0]=19;
        assert(dongle_features_request(client,trace,1,trace,128,&n)==0 && n==128);
        assert(trace[0]==1 && trace[1]==128 && trace[2]==7 && trace[3]==31);
        assert(dongle_u32(trace+4)==12345 && dongle_u32(trace+8)==17);
        assert(trace[12]==0x23 && trace[13]==1 && trace[14]==2 && trace[15]==8);
        assert((int8_t)trace[16]==-12 && trace[17]==200 && (int8_t)trace[18]==-4);
        assert(trace[19]==9 && trace[20]==1 && trace[21]==0x55 && trace[31]==0);
        assert(dongle_u32(trace+32)==UINT32_MAX && dongle_u32(trace+48)==400);
        assert(dongle_u32(trace+52)==5 && dongle_u32(trace+56)==987 && !dongle_u32(trace+60));
        assert(trace[64]==1 && trace[65]==3 && dongle_u32(trace+68)==192000);
    }
    assert(radio_reads==2 && adaptive_reads==2);
    dongle_features_poll();dongle_features_disconnect(1);
    assert(polls==2 && stops==2 && volume_disconnects==1);
    comparison[1]=1;
    assert(dongle_features_request(0,comparison,2,out,64,&n)==0 && flush_comparison_active);
    dongle_features_disconnect(0);
    assert(!flush_comparison_active && stops==3 && volume_disconnects==2);
    p[0]=20;
    assert(dongle_features_request(0,p,2,out,64,&n)==1);
    assert(dongle_features_request(0,p,1,out,31,&n)==7);
    assert(dongle_features_request(0,p,1,out,32,&n)==0 && n==32 && out[1]==32);
    uint8_t route[32]={21,1,17,0,0,0,0xe7,3,0,0};
    for(unsigned size=1;size<10;++size)assert(dongle_features_request(0,route,size,out,64,&n)==1);
    assert(!routing_writes);
    assert(dongle_features_request(0,route,10,out,31,&n)==1 && !routing_writes);
    assert(dongle_features_request(0,route,10,route,32,&n)==0 && n==32 && routing_writes==1);
    uint8_t route_busy[]={21,1,17,0,0,0,0xe7,3,0,0};result=DONGLE_BUSY;
    assert(dongle_features_request(1,route_busy,10,out,64,&n)==2 && !n && routing_writes==2);
    assert(routing_reads==3);
    uint8_t reserved[]={22};
    assert(dongle_features_request(0,reserved,1,out,64,&n)==7 && !policy_queries);
    uint8_t policy[3]={23,1,0};result=DONGLE_ACCEPTED;
    assert(dongle_features_request(0,policy,3,out,64,&n)==1 && !policy_changes);
    assert(dongle_features_request(0,policy,2,out,1,&n)==1 && !policy_changes);
    policy[1]=2;assert(dongle_features_request(0,policy,2,out,64,&n)==1 && !policy_changes);
    policy[1]=1;
    assert(dongle_features_request(0,policy,1,out,64,&n)==0 && n==2 && out[0]==1 && !out[1]);
    assert(dongle_features_request(1,policy,2,policy,2,&n)==0 && n==2 && policy[0]==1 && policy[1]==1);
    policy[0]=23;policy[1]=0;
    assert(dongle_features_request(0,policy,2,out,64,&n)==0 && n==2 && !out[1]);
    assert(policy_changes==2 && policy_queries==1);
    const uint8_t policy_failures[]={DONGLE_BUSY,DONGLE_UNSUPPORTED,DONGLE_TRANSPORT};
    const uint8_t policy_errors[]={2,7,6};
    for(unsigned i=0;i<sizeof(policy_failures);++i) {
        result=policy_failures[i];assert(dongle_features_request(0,policy,2,out,64,&n)==policy_errors[i] && !n);
    }
    uint8_t buffer[]={29,60,0};
    for(unsigned size=1;size<=2;++size) {
        assert(dongle_features_request(1,buffer,size,out,64,&n)==7 && !n);
        assert(dongle_features_request(0,buffer,size,out,1,&n)==1 && !n);
    }
    assert(dongle_features_request(0,buffer,3,out,64,&n)==1 && !n);
    for(unsigned ms=0;ms<=255;++ms) {
        if(ms==15 || ms==30 || ms==60)continue;
        buffer[1]=(uint8_t)ms;
        assert(dongle_features_request(0,buffer,2,out,64,&n)==1 && !n);
    }
    assert(!game_buffer_calls);
    result=DONGLE_ACCEPTED;
    assert(dongle_features_request(0,buffer,1,out,2,&n)==0 && n==2 && out[0]==1 && out[1]==30);
    for(unsigned ms=15;ms<=60;ms*=2) {
        buffer[0]=29;buffer[1]=(uint8_t)ms;
        assert(dongle_features_request(0,buffer,2,buffer,2,&n)==0 && n==2 && buffer[0]==1 && buffer[1]==ms);
        buffer[0]=29;
        assert(dongle_features_request(0,buffer,1,out,2,&n)==0 && n==2 && out[0]==1 && out[1]==ms);
    }
    buffer[1]=15;
    for(unsigned i=0;i<sizeof(policy_failures);++i) {
        result=policy_failures[i];assert(dongle_features_request(0,buffer,2,out,64,&n)==policy_errors[i] && !n);
        assert(saved_game_buffer==60);
    }
    uint8_t timing[DONGLE_MIC_TIMING_SIZE]={32};
    battery_ready=false;
    assert(dongle_features_request(1,timing,1,timing,sizeof(timing),&n)==7 && !n);
    assert(dongle_features_request(0,timing,1,timing,sizeof(timing),&n)==4 && !n);
    battery_ready=true;
    assert(dongle_features_request(0,timing,2,timing,sizeof(timing),&n)==1 && !n);
    assert(dongle_features_request(0,timing,1,timing,sizeof(timing)-1,&n)==1 && !n);
    assert(!dongle_features_request(0,timing,1,timing,sizeof(timing),&n));
    assert(n==sizeof(timing) && timing[0]==1 && timing[n-1]==0x4e);
    uint8_t role[12] = {DONGLE_FEATURE_PRIMARY_STATUS};
    battery_ready=false;
    assert(dongle_features_request(0,role,1,out,64,&n)==4 && !n);
    battery_ready=true; battery_session=42;
    assert(dongle_features_request(1,role,1,out,64,&n)==7 && !n);
    assert(dongle_features_request(0,role,2,out,64,&n)==1 && !n);
    assert(dongle_features_request(0,role,1,out,11,&n)==1 && !n);
    assert(!dongle_features_request(0,role,1,role,sizeof(role),&n) && n==sizeof(role));
    assert(!memcmp(role,(uint8_t[]){1,2,0,0,41,0,0,0,42,0,0,0},sizeof(role)));
    uint8_t motion[]={30};
    assert(dongle_features_request(1,motion,1,out,64,&n)==7 && !n);
#if AIRPODS_HEAD_TRACKING
    battery_ready=false;
    assert(dongle_features_request(0,motion,1,out,64,&n)==4 && !n);
    battery_ready=true; battery_session=42;
    assert(dongle_features_request(0,motion,1,out,31,&n)==1 && !n);
    assert(!dongle_features_request(0,motion,1,out,64,&n) && n==32);
    assert(!memcmp(out,(uint8_t[]){1,2,16,2,30,1,50,0},8));
    assert(dongle_u32(out+8)==41 && dongle_u32(out+12)==1023 && dongle_u32(out+16)==990);
    assert(dongle_u32(out+20)==985 && dongle_u32(out+24)==5 && dongle_u32(out+28)==42);
#else
    assert(dongle_features_request(0,motion,1,out,64,&n)==7 && !n);
#endif
    uint8_t info[8]={24,9};
    assert(dongle_features_request(0,info,2,out,64,&n)==1 && !n);
    assert(dongle_features_request(0,info,1,out,5,&n)==1 && !n);
    assert(dongle_features_request(1,info,1,info,8,&n)==0 && n==6 && info[0]==1 &&
        info[1]==AIRPODS_DONGLE_VERSION_MAJOR && info[2]==AIRPODS_DONGLE_VERSION_MINOR &&
        (info[3]|info[4]<<8)==AIRPODS_DONGLE_VERSION_PATCH && info[5]==AIRPODS_DONGLE_VARIANT);
    uint8_t restart[8] = {DONGLE_FEATURE_RESTART_AUDIO, 1, 0xd4, 0xc3, 0xb2, 0xa1};
    assert(dongle_features_request(1,restart,6,out,64,&n)==7 && !n);
    assert(dongle_features_request(0,restart,5,out,64,&n)==1 && !n);
    assert(dongle_features_request(0,restart,6,out,7,&n)==1 && !n);
    restart[1]=2;
    assert(dongle_features_request(0,restart,6,out,64,&n)==1 && !n && !restart_writes);
    restart[1]=0;
    result=DONGLE_BUSY;
    assert(dongle_features_request(0,restart,6,out,64,&n)==2 && !n && restart_reads==1);
    result=DONGLE_ACCEPTED;
    assert(dongle_features_request(0,restart,6,out,64,&n)==0 && n==8 && out[1]==4 && out[2]==2);
    restart[1]=1;
    assert(dongle_features_request(0,restart,6,restart,sizeof(restart),&n)==0 && n==8);
    assert(restart_writes==1 && restart_reads==2 && restart[1]==1 && dongle_u32(restart+4)==UINT32_C(0xa1b2c3d4));
    puts("typed features: validation, exact integer values, aliased buffers, bounded responses and result mapping passed");
}
