// SPDX-License-Identifier: GPL-3.0-only
#define AACP_RPC_INTEGRATION_TEST
#define main aacp_existing_main
#include "aacp_test.c"
#undef main
#include "../src/tinyusb/dongle_features.c"
#include "../src/tinyusb/dongle_rpc.c"
bool airpods_update_active(void) {return false;}
void airpods_update_poll(void) {}
uint8_t airpods_update_request(uint8_t client,bool cdc,const uint8_t *p,uint16_t n,uint8_t *out,uint16_t cap,uint16_t *len) {
    assert(!cdc);
    (void)client;(void)p;(void)n;(void)out;(void)cap;(void)len;return DONGLE_RPC_ERROR_UNSUPPORTED;
}

uint32_t save_and_disable_interrupts(void) {return 0;}
void restore_interrupts(uint32_t value) {(void)value;}
uint32_t dongle_control_client_generation(uint8_t client) {(void)client;return 1;}
bool dongle_att_request(const uint8_t *p,uint16_t n) {(void)p;(void)n;return false;}
void dongle_att_poll(void) {}
void dongle_att_cancel(void) {}
dongle_att_result_t dongle_att_take(uint8_t *p,uint16_t cap,uint16_t *n) {
    (void)p;(void)cap;*n=0;return DONGLE_ATT_WAIT;
}
uint8_t dongle_playback_configure(uint8_t c,uint8_t r,uint32_t b) {(void)c;(void)r;(void)b;return DONGLE_UNSUPPORTED;}
uint8_t dongle_playback_game_mode(bool e) {(void)e;return DONGLE_UNSUPPORTED;}
uint8_t dongle_playback_restart_audio(bool start,uint32_t id,uint8_t out[8]) {
    (void)start;(void)id;(void)out;return DONGLE_UNSUPPORTED;
}
uint16_t dongle_playback_status(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint16_t dongle_routing_snapshot(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint8_t dongle_routing_request(uint8_t a,uint32_t r,uint32_t token) {(void)a;(void)r;(void)token;return DONGLE_UNSUPPORTED;}
uint8_t dongle_reconnect_policy(bool set,bool automatic,bool *current) {(void)set;(void)automatic;(void)current;return DONGLE_UNSUPPORTED;}
uint8_t dongle_playback_game_buffer(bool set,uint8_t ms,uint8_t *current) {(void)set;(void)ms;(void)current;return DONGLE_UNSUPPORTED;}
uint16_t dongle_playback_diagnostics(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint16_t phone_sink_diagnostics(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint16_t dongle_playback_trace(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint16_t dongle_playback_incident(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint16_t dongle_playback_usb_queue(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
uint16_t dongle_playback_late_packet(bool arm,uint8_t *p,uint16_t n) {(void)arm;(void)p;(void)n;return 0;}
uint16_t dongle_playback_inspect(uint8_t *p,uint16_t n) {(void)p;(void)n;return 0;}
void dongle_playback_inspect_enable(bool active) {(void)active;}
void ble_scan_diagnostic_pause(bool paused) {(void)paused;}
bool bt_hci_airpods_flush_comparison(bool enabled) {return !enabled;}
bool bt_hci_priority_comparison(bool enabled) {return !enabled;}
void bt_hci_priority_snapshot(uint8_t out[9]) {(void)out;}
void bt_hci_priority_transition(enum priority_reason reason) {(void)reason;}
bool bt_hci_radio_diagnostics(bt_hci_radio_diagnostics_t *out) {(void)out;return false;}
uint16_t dongle_playback_adaptive_snapshot(uint8_t *out,uint16_t cap) {(void)out;(void)cap;return 0;}
void dongle_playback_poll(void) {}
uint8_t dongle_finder_start(uint8_t c) {(void)c;return DONGLE_UNSUPPORTED;}
uint8_t dongle_finder_stop(uint8_t c) {(void)c;return DONGLE_ACCEPTED;}
uint16_t dongle_finder_snapshot(uint8_t c,uint8_t *p,uint16_t n) {(void)c;(void)p;(void)n;return 0;}
void dongle_finder_disconnect(uint8_t c) {(void)c;}
uint16_t dongle_volume_snapshot(uint8_t client,uint8_t *out,uint16_t capacity) {
    (void)client;(void)out;(void)capacity;return 0;
}
uint8_t dongle_volume_request(uint8_t client,const uint8_t *p,uint16_t size,
                             uint8_t *out,uint16_t capacity,uint16_t *length) {
    (void)client;(void)p;(void)size;(void)out;(void)capacity;
    *length=0;return DONGLE_UNSUPPORTED;
}
void dongle_volume_client_disconnect(uint8_t client) {(void)client;}
void dongle_finder_poll(void) {}
uint8_t dongle_case_finder_request(uint8_t action,uint8_t *out) {(void)action;(void)out;return DONGLE_UNSUPPORTED;}
static void numbered_command(uint8_t client,uint8_t op,uint32_t sequence,const uint8_t *p,uint8_t length) {
    uint8_t report[64]={3,'A','P','D','G',1,64};report[7]=op;
    dongle_put32(report+8,1);dongle_put32(report+12,sequence);
    report[16]=report[20]=length;if(length)memcpy(report+22,p,length);
    assert(dongle_rpc_client_set(client,report));dongle_rpc_poll();
}
static void command(uint8_t client,uint8_t op,const uint8_t *p,uint8_t length) {
    numbered_command(client,op,1,p,length);
}
static void feature(uint8_t client,const uint8_t *p,uint8_t length) {
    uint32_t seq=clients[client].sequence+1;
    numbered_command(client,DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST,seq,p,length);
    numbered_command(client,DONGLE_RPC_OPERATION_COMMIT_TRANSACTION,seq,NULL,0);
}
static void test_stem_usb_rpc(void) {
    stem_fixture("A3063");
    memset(clients,0,sizeof(clients));transport_owner=lease_owner=-1;
    const uint8_t usb=DONGLE_CLIENT_USB, phone=DONGLE_CLIENT_PHONE;
    dongle_rpc_client_available(usb,true);dongle_rpc_client_available(phone,true);dongle_rpc_poll();
    uint8_t request[14]={35,1},report[64];
    dongle_put32(request+2,control_session);dongle_put32(request+6,42);
    feature(usb,request,sizeof(request));aacp_poll();aacp_poll();
    assert(mask_triple==1 && button_zero==1 && transport_owner<0);
    stem_press(1);stem_press(2);now+=318;
    feature(phone,request,sizeof(request)); // Even the correct owner token cannot read over a phone.
    assert(clients[phone].phase==FAILED && clients[phone].failure==UNSUPPORTED);
    feature(usb,request,sizeof(request));
    assert(dongle_rpc_client_get(usb,report) && clients[usb].phase==COMPLETE && report[16]==18);
    const uint8_t *result=report+DONGLE_RPC_OFFSET_PAYLOAD;
    assert(result[0]==1 && result[1]==15 && result[2]==7 && result[3]==1);
    assert(dongle_u32(result+4)==control_session && dongle_u32(result+8)==42 && get16(result+16)==318);
    uint32_t sequence=dongle_u32(result+12);assert(sequence);
    uint8_t probe[14]={35};
    feature(usb,probe,sizeof(probe));assert(dongle_rpc_client_get(usb,report));
    assert(result[1]==3 && !result[2] && !result[3] && !dongle_u32(result+8) && !dongle_u32(result+12));
    // The hearing settings workflow can hold its own lease through a stem recheck.
    uint8_t lease[]={DONGLE_FEATURE_SETTINGS_WORKFLOW_LEASE,0,0,0,0,0};
    feature(usb,lease,sizeof(lease));assert(lease_owner==usb);
    feature(usb,request,sizeof(request));assert(dongle_rpc_client_get(usb,report));
    assert(dongle_u32(result+12)==sequence && result[3]==1);
    dongle_put32(request+10,sequence);
    feature(usb,request,sizeof(request));assert(dongle_rpc_client_get(usb,report));
    assert(result[2]==7 && result[3]==2 && dongle_u32(result+12)!=sequence);
    assert(lease_owner==usb && transport_owner<0 && !setting_sends && !research_pending);
    // Return the right press as Previous. A failed enqueue leaves the same press
    // available. A lost response after acceptance cannot eat the next left press.
    stem_press(1);
    request[1]=3;sequence=dongle_u32(result+12);dongle_put32(request+10,sequence);
    previous_busy=true;feature(usb,request,sizeof(request));
    assert(clients[usb].phase==FAILED && clients[usb].failure==BUSY);
    assert(!previous_keys && !previous_cancels && aacp_stem_state().sequence==sequence);
    previous_busy=false;feature(usb,request,sizeof(request));
    assert(dongle_rpc_client_get(usb,report) && clients[usb].phase==COMPLETE && report[16]==18);
    uint8_t visible[18]={1,3};dongle_put32(visible+4,control_session);
    assert(!memcmp(result,visible,sizeof(visible)) && previous_keys==1 && previous_cancels==1);
    // A repeated commit sees the cached success. A new transaction with the
    // same acknowledgement is stale, even if another press is already queued.
    numbered_command(usb,DONGLE_RPC_OPERATION_COMMIT_TRANSACTION,clients[usb].sequence,NULL,0);
    assert(dongle_rpc_client_get(usb,report) && clients[usb].phase==COMPLETE);
    assert(!memcmp(result,visible,sizeof(visible)) && previous_keys==1 && previous_cancels==1);
    feature(usb,request,sizeof(request));
    assert(clients[usb].phase==FAILED && clients[usb].failure==STALE);
    assert(previous_keys==1 && previous_cancels==1 && aacp_stem_state().bud==1);
    assert(aacp_stem_state().owner==42 && aacp_stem_state().sequence!=sequence);
    request[1]=2;dongle_put32(request+10,0);
    feature(usb,request,sizeof(request));aacp_poll();
    assert(mask_zero==1 && !aacp_stem_state().owner && !aacp_stem_state().event);
}
static void queued(uint8_t client) {
    fixture();ready();memset(clients,0,sizeof(clients));transport_owner=lease_owner=-1;
    dongle_rpc_client_available(client,true);dongle_rpc_poll();
    const uint8_t setting[]={1,0x0d,2,0,0,0};
    command(client,7,setting,sizeof(setting));command(client,6,NULL,0);
    assert(clients[client].phase==RUNNING && transport_owner==client);
    aacp_pkt_t packet=aacp_tx_get(aacp_tx_head);
    assert(aacp_tx_count==1 && packet.data==setting_tx && packet.len==sizeof(setting_tx));
}
static void test_running_microphone_snapshot(void) {
    fixture();capture();
    memset(clients,0,sizeof(clients));transport_owner=lease_owner=-1;
    dongle_rpc_client_available(DONGLE_CLIENT_USB,true);dongle_rpc_poll();
    send_clock_batch(122,1000);
    now+=42;send_clock_batch(152,1720);
    now+=29;send_clock_batch(182,2620);
    unsigned before=sends;
    uint8_t read[]={DONGLE_FEATURE_MIC_TIMING};
    command(DONGLE_CLIENT_USB,7,read,1);command(DONGLE_CLIENT_USB,6,NULL,0);
    assert(clients[0].phase==COMPLETE && clients[0].total==DONGLE_MIC_TIMING_SIZE);
    assert(sends==before && transport_owner<0 && aacp_mic_running);
    const uint8_t *snapshot=clients[0].payload;
    assert(snapshot[1]==1 && dongle_u32(snapshot+DONGLE_MIC_TIMING_OFFSET_UNITS)==12);
    assert(dongle_u32(snapshot+DONGLE_MIC_TIMING_OFFSET_ACROSS_UNEVEN)==1);
    assert(dongle_u32(snapshot+DONGLE_MIC_TIMING_OFFSET_FIRST_UNEVEN_TICKS)==360);
    // The rest of the pages must not change as new audio arrives.
    now+=30;send_clock_batch(212,3340);
    assert(mic_timing.units==16 && dongle_u32(snapshot+DONGLE_MIC_TIMING_OFFSET_UNITS)==12);
    close_capture();drain();
}

int main(void) {
    test_stem_usb_rpc();
    test_running_microphone_snapshot();
    for(uint8_t client=0;client<DONGLE_CLIENT_COUNT;++client){
        for(unsigned poll=0;poll<2;++poll){
            queued(client);unsigned before=sends;
            dongle_rpc_client_available(client,false);
            if(poll)dongle_rpc_poll();
            event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);dongle_rpc_poll();
            assert(sends==before && !aacp_tx_count && transport_owner<0);
        }
        queued(client);unsigned before=sends;command(client,5,NULL,0);
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
        assert(sends==before && !aacp_tx_count && clients[client].failure==CANCELLED);
        queued(client);before=sends;usb_capture_wanted=true;
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);dongle_rpc_poll();
        assert(sends==before && clients[client].failure==TRANSPORT);
        queued(client);before=sends;now+=3000;
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);dongle_rpc_poll();
        assert(sends==before && clients[client].failure==TRANSPORT);
        queued(client);before=sends;send_result=1;
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);dongle_rpc_poll();
        assert(sends==before && clients[client].phase==RUNNING);
        send_result=0;event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);dongle_rpc_poll();
        assert(sends==before+1 && clients[client].phase==COMPLETE && transport_owner<0);
        command(client,6,NULL,0);assert(sends==before+1); // No duplicate write.
    }
    puts("typed setting lifecycle: USB/phone cancellation, IRQ loss, microphone, deadline, retry and send-only completion passed");
}
