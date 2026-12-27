#include <assert.h>
#include <stdio.h>
#include "../src/btstack/btstack_att.c"
static uint32_t now, peer_session = 1;
static uint32_t peer_primary_revision, owner_epoch;
void aacp_primary_snapshot(uint8_t *primary, uint32_t *revision) {
    *primary = 1;
    *revision = peer_primary_revision;
}
uint32_t aacp_media_controls_epoch(void) { return owner_epoch; }
static uint32_t lease, epoch, groups, confirmations;
uint32_t dongle_case_finder_lease(void) {return lease;}
uint32_t aacp_case_lookup_epoch(void) {return epoch;}
bool aacp_case_accept(uint32_t source,const uint8_t *p,uint16_t n) {
    assert(n==115 && p[0]==12);
    if (source!=epoch) return false;
    ++groups;
    return true;
}
static bool ready = true;
static bool transport_current = true;
static uint8_t create_error, send_error;
static uint16_t next_cid = 0x40, remote_mtu = 512, last_closed;
static unsigned connects, closes, sends;
static const bd_addr_t selected = {1,2,3,4,5,6};
static uint8_t ear_packet[8], busy_routes;
static uint16_t ear_length;
static uint32_t ear_age;
uint32_t btstack_run_loop_get_time_ms(void) { return now; }
uint32_t aacp_control_session(void) { return peer_session; }
bool aacp_control_address(bd_addr_t out) { if (!ready) return false; memcpy(out, selected, 6); return true; }
bool get_usb_streaming(void) { return (busy_routes & 1) != 0; }
bool check_is_streaming(void) { return (busy_routes & 2) != 0; }
bool dongle_playback_transitioning(void) { return (busy_routes & 32) != 0; }
bool usb_mic_requested(void) { return (busy_routes & 4) != 0; }
bool aacp_mic_active(void) { return (busy_routes & 8) != 0; }
bool dongle_rpc_transport_current(void) { return transport_current; }
bool phone_sink_connected(void) { return (busy_routes & 16) != 0; }
uint16_t aacp_research_cached(uint8_t slot, uint8_t *out, uint16_t capacity) {
    assert(slot == 5 && capacity >= 16);
    if (!ear_length) return 0;
    dongle_put32(out, ear_age);
    dongle_put32(out + 4, 1);
    memcpy(out + 8, ear_packet, ear_length);
    return ear_length + 8;
}
uint8_t l2cap_create_channel(btstack_packet_handler_t handler, bd_addr_t address, uint16_t psm,
                             uint16_t mtu, uint16_t *cid) {
    assert(handler == packet_handler && psm == 0x1f && mtu == 512 && memcmp(address, selected, 6) == 0);
    connects++;
    if (!create_error) *cid = next_cid++;
    return create_error;
}
void l2cap_disconnect(uint16_t cid) { last_closed = cid; closes++; }
void l2cap_request_can_send_now_event(uint16_t cid) { assert(cid != 0); }
uint16_t l2cap_get_remote_mtu_for_local_cid(uint16_t cid) { assert(cid == att_cid); return remote_mtu; }
uint8_t l2cap_send(uint16_t cid, uint8_t *p, uint16_t n) {
    if (n==1 && *p==0x1e) {assert(cid==att_cid); ++confirmations;return send_error;}
    assert(cid == att_cid && n > 0 && p == storage.att.tx); sends++; return send_error;
}
static void event(uint8_t event, uint16_t cid) {
    uint8_t p[] = {event, 2, (uint8_t)cid, (uint8_t)(cid >> 8)};
    packet_handler(HCI_EVENT_PACKET, 0, p, sizeof(p));
}
static void open_event(uint16_t cid, uint8_t status, bool correct_peer) {
    uint8_t p[26] = {L2CAP_EVENT_CHANNEL_OPENED, 24, status};
    for (unsigned i = 0; i < 6; ++i) p[3 + i] = selected[5 - i];
    if (!correct_peer) p[3] ^= 1;
    p[13] = cid; p[14] = cid >> 8;
    packet_handler(HCI_EVENT_PACKET, 0, p, sizeof(p));
}
static void reply(const uint8_t *p, uint16_t n) { packet_handler(L2CAP_DATA_PACKET, att_cid, (uint8_t *)p, n); }
static void fixture(void) {
    dongle_att_cancel(); now = 0; peer_session++; ready = true;
    connects = closes = sends = 0; create_error = send_error = 0; remote_mtu = 512;
    memcpy(ear_packet, (uint8_t[]){4,0,4,0,6,0,2,2}, sizeof(ear_packet));
    ear_length = sizeof(ear_packet); ear_age = 0; busy_routes = 0;
    transport_current = true;
}
static void begin(void) {
    const uint8_t read[] = {0x0a, 0x14, 0};
    assert(dongle_att_request(read, sizeof(read)));
    open_event(att_cid, 0, true);
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
}
static void check_case_request(void) {
    uint8_t out[512], discovery[]={6,1,0,255,255,0,0x28,0x44,0xfd};
    uint8_t read[]={10,20,0}, group[]={18,42,0,1,11,1}, data[119]={29,42,0,1,12};
    uint16_t length;
    for (unsigned scenario=0; scenario<6; ++scenario) {
        fixture();lease=0;epoch=4;groups=confirmations=0;
        assert(!dongle_att_request(group,sizeof(group)));
        assert(dongle_att_request(discovery,sizeof(discovery)));
        open_event(att_cid,0,true);
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        reply((uint8_t[]){7,1,0,70,0},5);
        assert(dongle_att_take(out,sizeof(out),&length)==DONGLE_ATT_DONE);
        assert(!dongle_att_request(group,sizeof(group)));
        lease=3;
        assert(dongle_att_request(group,sizeof(group)));
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        reply(data,sizeof(data));
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        assert(!groups && confirmations==1);
        reply((uint8_t[]){19},1);
        assert(dongle_att_take(out,sizeof(out),&length)==DONGLE_ATT_DONE);
        if (scenario==1) ++lease;
        if (scenario==2) ++epoch;
        if (scenario==3) now+=1500;
        if (scenario==4) ++data[1];
        assert(!dongle_att_request(group,sizeof(group)));
        assert(dongle_att_request(read,sizeof(read)));
        reply(data,scenario==5 ? 118 : 119);
        data[1]=42;
        assert(groups==(scenario==0));
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        assert(confirmations==2 && !sent);
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        reply((uint8_t[]){11,44},2);
        assert(dongle_att_take(out,sizeof(out),&length)==DONGLE_ATT_DONE && out[1]==44);
    }
    send_error=1;
    reply(data,sizeof(data));
    event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
    now+=1000;
    dongle_att_poll();
    assert(!att_cid);
}
static void check_stale_att(void) {
    uint8_t out[16], write[] = {0x12, 20, 0, 7};
    uint16_t length;
    for (unsigned scenario = 0; scenario < 2; ++scenario) {
        fixture();
        write[0] = scenario ? 0x52 : 0x12;
        assert(dongle_att_request(write,sizeof(write)));
        open_event(att_cid,0,true);
        send_error = 1;
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        assert(sends == 1 && pending);
        send_error = 0;
        if (scenario) ++owner_epoch;
        else peer_primary_revision += 2; // The same ear became primary again.
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        assert(sends == 1 && !att_cid && dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    }
    fixture();
    begin();
    reply((uint8_t[]){0x0b,1},2);
    event(L2CAP_EVENT_CHANNEL_CLOSED,att_cid);
    ++peer_primary_revision;
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED && !length);
    begin();
    ++owner_epoch; // A route change alone does not invalidate a read.
    reply((uint8_t[]){0x0b,2},2);
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_DONE && out[1] == 2);
}
int main(void) {
    check_stale_att();
    check_case_request();
    uint8_t out[512]; uint16_t length;
    const uint8_t read[] = {0x0a, 0x14, 0}, response[] = {0x0b, 1, 2, 3};
    fixture(); ready = false;
    assert(!dongle_att_request(read, sizeof(read)) && connects == 0);
    ready = true;
    assert(!dongle_att_request((uint8_t[]){0x52,0,0,1}, 4));
    uint8_t *update_space=dongle_att_acquire_update_storage();
    assert(update_space && !dongle_att_request(read,sizeof(read)));
    memset(update_space,0x3c,2*DONGLE_ATT_MAX);
    dongle_att_release_update_storage();
    begin();
    assert(!dongle_att_acquire_update_storage());
    assert(!dongle_att_request(read, sizeof(read)));
    reply((uint8_t[]){0x1b,1,0,8}, 4);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT);
    reply(response, sizeof(response));
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE && length == sizeof(response));
    assert(memcmp(out, response, length) == 0);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT);
    assert(dongle_att_request((uint8_t[]){0x52,0x14,0,1},4));
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE && length == 0 && connects == 1);
    event(L2CAP_EVENT_CHANNEL_CLOSED, att_cid);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT);
    begin();
    reply(response, sizeof(response));
    assert(dongle_att_take(out, 1, &length) == DONGLE_ATT_FAILED);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT);
    fixture(); begin();
    reply((uint8_t[]){1,0x0a,0x14,0,0x0a},5);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE && length == 5);
    fixture(); begin(); reply(response, sizeof(response));
    event(L2CAP_EVENT_CHANNEL_CLOSED, att_cid);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE && length == sizeof(response));
    assert(!memcmp(out, response, length));
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT);
    begin(); assert(connects == 2); reply(response, sizeof(response));
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE);
    fixture(); begin(); reply(response, sizeof(response));
    event(L2CAP_EVENT_CHANNEL_CLOSED, att_cid); peer_session++;
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED);
    fixture(); begin(); reply(response, sizeof(response));
    event(L2CAP_EVENT_CHANNEL_CLOSED, att_cid); dongle_att_cancel();
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT);
    fixture();
    assert(dongle_att_request((uint8_t[]){0x12,0x14,0,2}, 4));
    open_event(att_cid, 0, true); event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    reply((uint8_t[]){0x13}, 1); event(L2CAP_EVENT_CHANNEL_CLOSED, att_cid);
    assert(sends == 1 && dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE && length == 1 && out[0] == 0x13);
    fixture(); begin();
    reply((uint8_t[]){0x13},1);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED && closes == 1);
    fixture(); begin();
    uint16_t old_cid = att_cid;
    dongle_att_cancel();
    packet_handler(L2CAP_DATA_PACKET, old_cid, (uint8_t *)response, sizeof(response));
    open_event(old_cid, 0, true);
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_WAIT && last_closed == old_cid);
    begin(); peer_session++;
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED);
    fixture(); begin(); now = 3000;
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED);
    fixture(); begin(); now = ATT_TIMEOUT_MS;
    reply(response, sizeof(response)); // The radio callback can precede the next timeout poll.
    assert(!att_cid && dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED);
    fixture(); begin(); now = ATT_TIMEOUT_MS - 1;
    reply(response, sizeof(response)); ++now;
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_DONE);
    fixture(); remote_mtu = 2; begin();
    assert(sends == 0 && dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED);
    fixture(); send_error = 1; begin(); now = 3000;
    assert(dongle_att_take(out, sizeof(out), &length) == DONGLE_ATT_FAILED);
    fixture(); create_error = 1;
    assert(dongle_att_request(read,sizeof(read)));
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    fixture(); assert(dongle_att_request(read,sizeof(read)));
    open_event(att_cid,0,false); now = 3000;
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    fixture(); begin();
    event(L2CAP_EVENT_CHANNEL_CLOSED,att_cid);
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    fixture(); begin();
    uint8_t large[513] = {0x0b}; reply(large,sizeof(large));
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    puts("ATT transport: bounded replies, cancellation, stale peers and failures passed");
    for(unsigned i=0;i<4;++i){
        fixture();assert(dongle_att_request(read,sizeof(read)));open_event(att_cid,0,true);
        if(i==0)transport_current=false;
        if(i==1)busy_routes=4;
        if(i==2)busy_routes=8;
        if(i==3)now=ATT_TIMEOUT_MS;
        event(L2CAP_EVENT_CAN_SEND_NOW,att_cid);
        assert(!sends && dongle_att_take(out,sizeof(out),&length)==DONGLE_ATT_FAILED);
    }

    const uint8_t self_check[] = {0x12,0x14,0,'1'};
    fixture();
    assert(dongle_att_request(self_check, sizeof(self_check)));
    open_event(att_cid, 0, true);
    ear_packet[6] = 0; // Taken out after host validation, before radio send.
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(!sends && dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    for (unsigned i = 0; i < 6; ++i) {
        fixture(); assert(dongle_att_request(self_check, sizeof(self_check)));
        open_event(att_cid, 0, true); busy_routes = (uint8_t)(1u << i);
        event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
        assert(!sends && dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    }
    for (unsigned i = 0; i < 4; ++i) {
        fixture(); assert(dongle_att_request(self_check, sizeof(self_check)));
        open_event(att_cid, 0, true);
        if (i == 0) ear_length = 0;
        if (i == 1) ear_length = 7;
        if (i == 2) ear_packet[5] = 1;
        if (i == 3) ear_age = 30001;
        event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
        assert(!sends && dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    }
    fixture(); assert(dongle_att_request(self_check, sizeof(self_check)));
    open_event(att_cid, 0, true); ear_age = 30000;
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(sends == 1); reply((uint8_t[]){0x13}, 1);
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_DONE);
    fixture(); assert(dongle_att_request(self_check, sizeof(self_check)));
    open_event(att_cid, 0, true); send_error = 1;
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(sends == 1); send_error = 0; ear_packet[7] = 1;
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(sends == 1 && dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_FAILED);
    fixture(); busy_routes = 19; ear_length = 0;
    assert(dongle_att_request((uint8_t[]){0x12,0x14,0,'1',0}, 5));
    open_event(att_cid, 0, true); event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(sends == 1); reply((uint8_t[]){0x13}, 1);
    assert(dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_DONE);
    assert(dongle_att_request((uint8_t[]){0x52,0x14,0,'1'}, 4));
    event(L2CAP_EVENT_CAN_SEND_NOW, att_cid);
    assert(sends == 2 && dongle_att_take(out,sizeof(out),&length) == DONGLE_ATT_DONE);
    puts("ATT self-check: fresh case and idle routes required at every actual send attempt");
}
