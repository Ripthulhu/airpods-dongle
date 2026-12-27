// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/btstack/volume_sync.h"
#include "btstack.h"
#include "../src/btstack/btstack_hci.h"
#include "../src/btstack/btstack_aacp.h"
#include "../src/btstack/phone_call.h"
#include "../src/tinyusb/uac.h"
#include "../src/btstack/phone_sink.h"
#include "../src/btstack/btstack_avdtp_source.h"
#include "../src/btstack/bluetooth_volume.h"
#include "../src/btstack/media_session.h"
// The production unit src/btstack/avrcp_connection.c is linked; its state is test-visible.
#include "../src/btstack/avrcp_connection.h"
#include "../src/btstack/avrcp_connection_internal.h"

static bool a2dp_accept_incoming, a2dp_is_connected_flag, profile_pending, phone_event;
static bd_addr_t cur_active_device, selected;
static const bd_addr_t peer={1,2,3,4,5,6}, other={6,5,4,3,2,1};
static struct {uint16_t avdtp_cid;} media_tracker;
static volume_sync_t sink_volume;
static uint32_t now;
static unsigned connects, disconnects, notifications, invalidations;
static uint16_t next_cid, last_disconnected;
static uint8_t connect_result;
static bool setup_already_active;
static bool media_owned, program_playing, usb_host, relay, usb_out, call;
static unsigned status_queries, status_changes;
static bool refuse_status;
static avrcp_playback_status_t queried, published;
static avrcp_connection_t target;
static unsigned target_requests;
avrcp_connection_t *avrcp_get_connection_for_avrcp_cid_for_role(uint8_t role,uint16_t cid) {
    assert(role==AVRCP_TARGET && cid && cid==avrcp_cid && !avrcp_retry.pending);
    return &target;
}
void avrcp_request_can_send_now(avrcp_connection_t *connection,uint16_t cid) {
    assert(connection==&target && cid==9);
    ++target_requests;target.wait_to_send=true;
}
bool aacp_media_controls_owned(void) {return media_owned;}
bool media_session_program_playing(void) {return program_playing;}
bool usb_host_active(void) {return usb_host;}
bool phone_sink_owns_controls(void) {return relay;}
bool get_usb_streaming(void) {return usb_out;}
bool phone_call_active(void) {return call;}
uint8_t avrcp_target_play_status(uint16_t cid, uint32_t length, uint32_t position, avrcp_playback_status_t value) {
    assert(cid==avrcp_cid && length==UINT32_MAX && position==UINT32_MAX);
    ++status_queries;queried=value;return ERROR_CODE_SUCCESS;
}
uint8_t avrcp_target_set_playback_status(uint16_t cid,avrcp_playback_status_t value) {
    assert(cid && cid==avrcp_cid && !avrcp_retry.pending);
    if(refuse_status)return 1;
    target.target_playback_status=value;
    if (target.notifications_enabled & (1u<<AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED)) {
        target.target_playback_status_changed=true;
        avrcp_request_can_send_now(&target,target.l2cap_signaling_cid);
    }
    ++status_changes;published=value;return ERROR_CODE_SUCCESS;
}
uint16_t media_session_cid(void) {return media_tracker.avdtp_cid;}
bool media_session_accepts_incoming(void) {return a2dp_accept_incoming;}
bool media_session_profile_change_pending(void) {return profile_pending;}
const uint8_t *media_session_active_device(void) {return cur_active_device;}
bool get_a2dp_connected_flag(void) {return a2dp_is_connected_flag;}
uint32_t btstack_run_loop_get_time_ms(void) {return now;}
bd_addr_t *get_device_addr(void) {return &selected;}
uint8_t avrcp_connect(bd_addr_t address,uint16_t *cid) {
    assert(!memcmp(address,peer,6));++connects;
    if (!connect_result && !setup_already_active) *cid=next_cid++;
    return connect_result;
}
uint8_t avrcp_disconnect(uint16_t cid) {assert(cid);++disconnects;last_disconnected=cid;return 0;}
bool phone_sink_handle_avrcp(uint8_t type,uint16_t channel,uint8_t *packet,uint16_t size) {
    (void)type;(void)channel;(void)packet;(void)size;return phone_event;
}
void bt_volume_select_peer(void) {sink_volume.selected=true;memcpy(sink_volume.peer,selected,6);}
bool bluetooth_volume_peer_matches(const uint8_t address[6]) {return sink_volume.selected && !memcmp(address,sink_volume.peer,6);}
void bluetooth_volume_connection_changed(uint16_t cid) {volume_sync_connection(&sink_volume,cid,btstack_run_loop_get_time_ms());}
void phone_sink_volume_invalidated(void) {++invalidations;}
uint8_t avrcp_target_support_event(uint16_t cid,uint8_t event) {assert(cid);(void)event;return 0;}
uint8_t avrcp_target_set_now_playing_info(uint16_t cid,const avrcp_track_t *info,uint16_t count) {assert(cid && !info && count==1);return 0;}
uint8_t avrcp_controller_enable_notification(uint16_t cid,uint8_t event) {assert(cid);(void)event;++notifications;return 0;}

static void opened(uint16_t cid,uint8_t status,const uint8_t *address) {
    if (!status && !memcmp(address,peer,6))
        target=(avrcp_connection_t){.state=AVCTP_CONNECTION_OPENED,.l2cap_signaling_cid=9};
    uint8_t packet[14]={HCI_EVENT_AVRCP_META,12,AVRCP_SUBEVENT_CONNECTION_ESTABLISHED,status,
        (uint8_t)cid,(uint8_t)(cid>>8)};
    for (unsigned i=0;i<6;++i)packet[6+i]=address[5-i];
    avrcp_packet_handler(HCI_EVENT_PACKET,0,packet,sizeof(packet));
}
static void released(uint16_t cid) {
    uint8_t packet[]={HCI_EVENT_AVRCP_META,3,AVRCP_SUBEVENT_CONNECTION_RELEASED,(uint8_t)cid,(uint8_t)(cid>>8)};
    avrcp_packet_handler(HCI_EVENT_PACKET,0,packet,sizeof(packet));
}
static void fixture(void) {
    avrcp_reconnect_reset();memset(&sink_volume,0,sizeof(sink_volume));
    memcpy(cur_active_device,peer,6);memcpy(selected,peer,6);
    media_tracker.avdtp_cid=10;avrcp_cid=0;
    a2dp_accept_incoming=a2dp_is_connected_flag=true;profile_pending=phone_event=false;
    now=connects=disconnects=notifications=invalidations=0;
    next_cid=8;last_disconnected=connect_result=0;setup_already_active=false;
    opened(7,0,peer);
    assert(avrcp_cid==7 && sink_volume.cid==7 && notifications==2);
}
static void due(void) {now+=AVRCP_RETRY_MS;avrcp_reconnect_poll(now);}

static void query_status(uint16_t cid) {
    uint8_t query[]={HCI_EVENT_AVRCP_META,3,AVRCP_SUBEVENT_PLAY_STATUS_QUERY,(uint8_t)cid,(uint8_t)(cid>>8)};
    avrcp_target_packet_handler(HCI_EVENT_PACKET,0,query,sizeof(query));
}
static void check_status(avrcp_playback_status_t expected) {
    unsigned previous=status_changes, queries=status_queries;
    bool changed=expected!=published;
    query_status(avrcp_cid);
    assert(queried==expected && status_queries==queries+1);
    now+=25;avrcp_playback_poll(now);
    assert(published==expected && status_changes==previous+changed);
    now+=50;avrcp_playback_poll(now);
    assert(status_changes==previous+changed);
}
static void test_playback_status(void) {
    media_owned=program_playing=usb_host=usb_out=true;
    fixture();
    assert(status_changes==1 && published==AVRCP_PLAYBACK_STATUS_PLAYING);
    query_status(8);assert(!status_queries);
    check_status(AVRCP_PLAYBACK_STATUS_PLAYING);
    // The phone takes the buds directly while USB OUT and PC music continue.
    // A queued INTERIM takes the one outstanding grant before CHANGED.
    target.notifications_enabled=1u<<AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED;
    target.wait_to_send=true;target.state=AVCTP_W2_SEND_RESPONSE;
    media_owned=false;check_status(AVRCP_PLAYBACK_STATUS_STOPPED);
    assert(target_requests==1 && target.target_playback_status_changed);
    target.wait_to_send=false;now+=25;avrcp_playback_poll(now);assert(target_requests==1);
    target.state=AVCTP_CONNECTION_OPENED;
    check_status(AVRCP_PLAYBACK_STATUS_STOPPED);assert(target_requests==2 && target.wait_to_send);
    target.target_playback_status_changed=target.wait_to_send=false;
    target.notifications_enabled=0; // One registration delivered.
    media_owned=true;check_status(AVRCP_PLAYBACK_STATUS_PLAYING);
    assert(target_requests==2);
    program_playing=false;check_status(AVRCP_PLAYBACK_STATUS_PAUSED);
    // A suspended relay keeps Play. Losing the relay leaves an idle control HID.
    usb_out=usb_host=false;relay=true;check_status(AVRCP_PLAYBACK_STATUS_PAUSED);
    program_playing=true;check_status(AVRCP_PLAYBACK_STATUS_PLAYING);
    call=true;check_status(AVRCP_PLAYBACK_STATUS_STOPPED);
    call=false;usb_out=true;check_status(AVRCP_PLAYBACK_STATUS_STOPPED);
    usb_out=relay=false;check_status(AVRCP_PLAYBACK_STATUS_STOPPED);
    usb_host=usb_out=true;refuse_status=true;now+=25;avrcp_playback_poll(now);
    assert(published==AVRCP_PLAYBACK_STATUS_STOPPED);
    refuse_status=false;check_status(AVRCP_PLAYBACK_STATUS_PLAYING);
    // A recycled CID is not established until AVRCP opens. Seed it even if
    // the same program happened to be playing when the old channel closed.
    unsigned published_before=status_changes;
    released(7);next_cid=7;due();assert(avrcp_retry.pending && avrcp_retry.setup_cid==7 && !avrcp_cid);
    avrcp_playback_poll(now);assert(status_changes==published_before);
    opened(7,0,peer);
    assert(status_changes==published_before+1 && published==AVRCP_PLAYBACK_STATUS_PLAYING);
    a2dp_is_connected_flag=false;check_status(AVRCP_PLAYBACK_STATUS_STOPPED);
    media_owned=program_playing=usb_host=usb_out=false;
}

static void test_loss_recovers_without_media_reconnect(void) {
    fixture();
    for (unsigned i=0;i<6;++i) {
        uint16_t previous=avrcp_cid;
        released(previous);
        assert(!sink_volume.cid && !avrcp_cid && avrcp_retry.media_cid==10);
        now+=AVRCP_RETRY_MS-1;avrcp_reconnect_poll(now);assert(connects==i);
        avrcp_reconnect_poll(++now);assert(connects==i+1 && avrcp_retry.pending);
        uint16_t current=avrcp_retry.setup_cid;
        opened(current,0,peer);
        assert(sink_volume.cid==current && !avrcp_retry.media_cid);
        released(previous);assert(avrcp_cid==current);
        assert(a2dp_is_connected_flag && media_tracker.avdtp_cid==10 && !disconnects);
    }
    assert(notifications==14 && invalidations==13);
}

static void test_failures_are_bounded(void) {
    fixture();released(7);connect_result=0x0c;
    for (unsigned i=1;i<=AVRCP_RETRY_ATTEMPTS;++i) {due();assert(connects==i && !avrcp_retry.pending);}
    now+=60000;avrcp_reconnect_poll(now);assert(connects==AVRCP_RETRY_ATTEMPTS);

    fixture();released(7);
    for (unsigned i=1;i<=AVRCP_RETRY_ATTEMPTS;++i) {
        due();assert(connects==i && avrcp_retry.pending);
        uint16_t cid=avrcp_retry.setup_cid;
        opened(cid,0x08,peer);assert(!avrcp_cid && !avrcp_retry.pending);
    }
    due();assert(connects==AVRCP_RETRY_ATTEMPTS);
    opened(20,0,peer);released(20);due();assert(connects==AVRCP_RETRY_ATTEMPTS+1);
}

static void test_session_and_stale_event_fences(void) {
    for (unsigned reason=0;reason<5;++reason) {
        fixture();released(7);
        switch(reason) {
            case 0:a2dp_is_connected_flag=false;break;
            case 1:a2dp_accept_incoming=false;break;
            case 2:++media_tracker.avdtp_cid;break;
            case 3:memcpy(selected,other,6);break;
            case 4:memcpy(cur_active_device,other,6);break;
        }
        due();assert(!connects && !avrcp_retry.media_cid);
    }
    fixture();released(7);avrcp_reconnect_reset();due();assert(!connects); // Actual A2DP release cancels even reused media IDs.
    fixture();released(7);due();uint16_t cid=avrcp_retry.setup_cid;
    opened(cid,0x08,other);opened(cid+1,0x08,peer);released(cid+1);
    assert(avrcp_retry.pending && avrcp_retry.setup_cid==cid);
    opened(cid+1,0,other);assert(disconnects==1 && last_disconnected==cid+1);
    assert(avrcp_retry.pending && avrcp_retry.setup_cid==cid);
    phone_event=true;released(cid);opened(cid,0x08,peer);phone_event=false;
    assert(avrcp_retry.pending && avrcp_retry.setup_cid==cid);
    opened(cid,0,peer);assert(!avrcp_retry.media_cid && sink_volume.cid==cid);
    opened(cid,0x08,peer);assert(avrcp_cid==cid && sink_volume.cid==cid);
}

static void test_late_setup_failure_after_media_release(void) {
    fixture();released(7);due();assert(connects==1 && avrcp_retry.pending);
    uint16_t setup=avrcp_retry.setup_cid;
    avrcp_reconnect_reset();
    a2dp_is_connected_flag=false;
    opened(setup,0x08,peer);
    a2dp_is_connected_flag=true;
    ++media_tracker.avdtp_cid;
    avrcp_reconnect_schedule(true);avrcp_reconnect_poll(now);
    assert(connects==2 && avrcp_retry.pending);
    assert(!avrcp_connection_cid());
    unsigned queries=status_queries;
    setup=avrcp_retry.setup_cid;
    query_status(setup);assert(status_queries==queries);
    opened(setup,0,peer);
    assert(avrcp_connection_cid()==setup && sink_volume.cid==setup);
}

static void test_sdk_setup_is_not_restarted(void) {
    fixture();avrcp_cid=0;volume_sync_connection(&sink_volume,0,now);
    setup_already_active=true;
    avrcp_reconnect_schedule(true);avrcp_reconnect_poll(now); // Initial A2DP media-open path, not a previous AVRCP loss.
    assert(connects==1 && avrcp_retry.pending && !avrcp_cid);
    opened(40,0x08,peer);setup_already_active=false;due();
    assert(connects==2 && avrcp_retry.pending && avrcp_retry.setup_cid==8);
    opened(8,0,peer);assert(sink_volume.cid==8);
    fixture();released(7);setup_already_active=true;due();
    assert(connects==1 && avrcp_retry.pending && !avrcp_cid);
    for (unsigned i=0;i<60;++i)due();
    assert(connects==1 && !disconnects); // No invalid disconnect of the SDP-stage L2CAP CID zero.
    opened(40,0x08,peer);setup_already_active=false;due();
    assert(connects==2 && avrcp_retry.pending && avrcp_retry.setup_cid==8);
    opened(8,0,peer);assert(sink_volume.cid==8);
    fixture();now=UINT32_MAX-500u;released(7);due();assert(connects==1);
    avrcp_reconnect_schedule(true);avrcp_reconnect_poll(now);
    assert(connects==1 && avrcp_retry.setup_cid==8);
    released(8);due();assert(connects==2 && avrcp_retry.setup_cid==9);
}

int main(void) {
    test_playback_status();
    test_loss_recovers_without_media_reconnect();test_failures_are_bounded();
    test_session_and_stale_event_fences();test_late_setup_failure_after_media_release();
    test_sdk_setup_is_not_restarted();
    puts("AVRCP-only recovery: bounded retries, current-peer/media session fences and preserved audio passed");
}
