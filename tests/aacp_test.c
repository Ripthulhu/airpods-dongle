#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "../src/btstack/btstack_aacp.c"
static bool update_test_bond=true;
static unsigned update_cancelled,update_ingress;
bool bt_hci_selected_bond(const uint8_t address[6]) {(void)address; return update_test_bond;}
void airpods_update_receive(const uint8_t *p,uint16_t n) { assert(p && n>=6); ++update_ingress; }
void airpods_update_cancel(void) { ++update_cancelled; }
bool airpods_update_can_send(void) { return false; }

static uint32_t now;
static uint32_t usb_generation;
static bool media_host, phone_media, phone_pending, phone_controls, headset_call, stem_grant;
static unsigned button_zero, mask_zero, mask_triple, security_checks;
static unsigned previous_keys, previous_lifetime, previous_cancels;
static bool previous_busy;
static bd_addr_t media_device;
bool usb_host_active(void) {return (usb_generation & 1u) != 0;}
uint32_t usb_media_generation(void) {return usb_generation;}
bool usb_media_enqueue_stem_previous(uint32_t generation,uint32_t mic,uint16_t remaining_ms) {
    assert(generation==usb_generation && mic==usb_mic_request_generation() && remaining_ms);
    if(previous_busy)return false;
    ++previous_keys;previous_lifetime=remaining_ms;return true;
}
void playback_accessory_cancel_automatic_media(void) {++previous_cancels;}
bool get_a2dp_connected_flag(void) {return media_host;}
bool media_session_accepts_incoming(void) {return media_host;}
bool media_session_profile_change_pending(void) {return false;}
const uint8_t *media_session_active_device(void) {return media_device;}
bool phone_sink_active(void) {return phone_media;}
bool phone_sink_start_pending(void) {return phone_pending;}
bool phone_sink_owns_controls(void) {return phone_controls;}
bool phone_call_active(void) {return headset_call;}
int l2cap_can_send_packet_now(uint16_t cid) {assert(cid && cid==aacp_cid);return stem_grant;}
#ifndef AACP_RPC_INTEGRATION_TEST
bool airpods_update_active(void) {return false;}
#endif
#if AIRPODS_HEAD_TRACKING
#include "../src/tinyusb/motion_usb.h"
#include "head_motion_announcement.inc"
#include "heart_rate_announcement.inc"
static bool motion_lease;
static uint8_t sensor_tx[30];
static unsigned sensor_size, heart_starts, heart_stops, heart_enables, heart_disables;
#ifndef AACP_RPC_INTEGRATION_TEST
static uint32_t rpc_generation = 1;
uint32_t dongle_control_client_generation(uint8_t client) {assert(client==DONGLE_CLIENT_USB);return rpc_generation;}
bool dongle_rpc_usb_current(uint32_t generation) {return generation==rpc_generation;}
#endif
uint32_t time_us_32(void) {return now*1000u;}
bool dongle_playback_game_timing(void) {return true;}
void usb_motion_invalidate(void) {}
uint32_t usb_motion_lease(uint8_t *rate) {*rate=motion_lease?100:0;return motion_lease;}
void usb_motion_publish(uint32_t lease,const uint8_t report[USB_MOTION_SIZE]) {
    (void)lease;(void)report;assert(false); // Status observation never starts a motion lease.
}
#endif
static uint32_t program_stamp;
static bool standby_watch;
static bool scan_observing=true;
static bool cold_scan;
static bool tick_in_routing;
bool ble_scan_observing(void) {return scan_observing;}
void ble_scan_cold_window(bool wanted) {
    cold_scan=wanted;
    if (tick_in_routing) {tick_in_routing=false; ++now;}
}
bool dongle_playback_auto_standby(const uint8_t peer[6]) {return peer && standby_watch;}
uint32_t dongle_playback_return_signal(const uint8_t peer[6],uint32_t time) {
    assert(peer);
    return program_stamp && time-(program_stamp-1u)<150u ? program_stamp : 0;
}
static uint16_t next_cid, last_disconnected;
static bool model_channel_pool;
static struct {uint16_t cid;uint8_t state;} channel_pool[11]; // 1 pending, 2 open, 3 stranded before ACL.
static unsigned connects, disconnects, sends, starts, stops, decoded, resets;
static unsigned modern_init_sends,legacy_init_sends,capability_sends;
static unsigned close_response_attempts,close_response_sends;
static bool expect_peer_retirement;
static unsigned setting_sends;
static unsigned accessory_events;
void dongle_playback_accessory_event(const uint8_t *p,uint16_t n) {(void)p;(void)n;++accessory_events;}
static unsigned buffer_send_callbacks;
static uint8_t create_result, send_result;
static uint16_t remote_mtu = 512;
static bool decoder_ready = true, decode_ok = true;
static bool decoder_reset_done = true, complete_on_submit = true;
static uint32_t valid_frames, completed;
static bool pcm_queue_full;
static bool usb_capture_wanted;
static uint32_t usb_capture_epoch;
static bool usb_playback_wanted, usb_native_stream;
static bool call_capture_wanted, pcm_irq, pcm_switch_owner;
static unsigned pcm_available, pcm_reads, mic_request_changes;
static bool pcm_reading;
bool phone_call_mic_requested(void) {return call_capture_wanted && !usb_capture_wanted && !usb_playback_wanted;}
void dongle_playback_mic_request_changed(void) {++mic_request_changes;}
static bool transport_current;
static bool playback_mic_ready=true, playback_recover_auto=true, playback_recover_accept=true;
static uint32_t playback_recovery_revision;
static unsigned playback_repairs, playback_aborts;
bool dongle_playback_mic_ready(void) {return playback_mic_ready;}
bool dongle_playback_mic_recover(void) {
    ++playback_repairs;
    if (playback_recover_accept && playback_recover_auto) ++playback_recovery_revision;
    return playback_recover_accept;
}
uint32_t dongle_playback_mic_recovery_revision(void) {return playback_recovery_revision;}
void dongle_playback_mic_recovery_abort(void) {++playback_aborts;aacp_mic_recovery_failed();aacp_disconnect();}
static bd_addr_t peer = {1, 2, 3, 4, 5, 6};
static hci_connection_t fixture_acl;
static unsigned fixture_security;
hci_connection_t *hci_connection_for_bd_addr_and_type(const uint8_t *addr,unsigned type) {
    return type==BD_ADDR_TYPE_ACL && !memcmp(addr,peer,6) ? &fixture_acl : NULL;
}
unsigned gap_security_level(uint16_t handle) {
    assert(handle==fixture_acl.con_handle);++security_checks;return fixture_security;
}
static const uint8_t local_host[6] = {10,11,12,13,14,15};
static unsigned ownership_changes, route_claims, route_media, route_hijacks, can_send_requests;
static unsigned handoff_completions;
static bool takeover_pause_pending;
void usb_media_cancel_pause(void) {
    if (takeover_pause_pending) assert(!aacp_audio_owned()); // USB can run as soon as the PC regains ownership.
    takeover_pause_pending=false;
}
void dongle_playback_handoff_returned(void) { ++handoff_completions; }
void gap_local_bd_addr(bd_addr_t address) {memcpy(address,local_host,6);}
void dongle_playback_ownership_changed(bool owned) {
    if (expect_peer_retirement) {
        assert(!owned && !aacp_cid && !aacp_control_ready() && !aacp_session);
        assert(!settings.profile && !control_readback.anc);
    }
    ++ownership_changes;
}
static unsigned connect_requests;
void dongle_playback_connect_requested(void) {++connect_requests;}

void btstack_run_loop_remove_timer(btstack_timer_source_t *timer) { timer->active = false; }
void btstack_run_loop_set_timer_handler(btstack_timer_source_t *timer,
                                      void (*handler)(btstack_timer_source_t *)) {
    timer->handler = handler;
}
void btstack_run_loop_set_timer(btstack_timer_source_t *timer, uint32_t delay) { timer->delay = delay; }
void btstack_run_loop_add_timer(btstack_timer_source_t *timer) { timer->active = true; }
uint32_t btstack_run_loop_get_time_ms(void) { return now; }
uint64_t dongle_uptime_ms(void) { return now; }
uint8_t l2cap_create_channel(btstack_packet_handler_t handler, bd_addr_t addr,
                             uint16_t psm, uint16_t mtu, uint16_t *cid) {
    (void)handler; (void)addr; (void)mtu;
    assert(psm == AACP_PSM);
    connects++;
    if (create_result == 0) *cid = next_cid++;
    if (model_channel_pool && !create_result) {
        for (unsigned i=0;i<11;i++) if (!channel_pool[i].state) {
            channel_pool[i].cid=*cid;channel_pool[i].state=1;return 0;
        }
        return 0x56;
    }
    return create_result;
}
void l2cap_disconnect(uint16_t cid) {
    disconnects++;last_disconnected=cid;
    if (model_channel_pool) for (unsigned i=0;i<11;i++) if (channel_pool[i].cid==cid)
        channel_pool[i].state=channel_pool[i].state==1 ? 3 : 0;
}
void l2cap_request_can_send_now_event(uint16_t cid) { assert(cid != 0);++can_send_requests; }
static bool refresh_current;
bool dongle_playback_refresh_current(void) {return refresh_current;}
void dongle_playback_receive_buffer_sent(uint32_t sent_at) {
    assert(sent_at==now && aacp_receive_buffer_serial()!=0);
    ++buffer_send_callbacks;
}
uint16_t l2cap_get_remote_mtu_for_local_cid(uint16_t cid) { assert(cid != 0); return remote_mtu; }
static bool revoke_off_on_send;
static void setting_report(uint8_t id, uint32_t value);
uint8_t l2cap_send(uint16_t cid, uint8_t *data, uint16_t len) {
    assert(len != 0);
    if (closing_aacp_cid && cid==closing_aacp_cid) {
        static const uint8_t response[]={3,0,4,0,0,0};
        assert(len==sizeof(response) && !memcmp(data,response,sizeof(response)));
        assert(!aacp_cid && !aacp_connected && !aacp_session && !aacp_tx_count);
        assert(!aacp_control_ready() && !aacp_audio_owned() && !aacp_mic_active());
        ++close_response_attempts;
        if (send_result==0) ++close_response_sends;
    } else assert(cid == aacp_cid);
    if (send_result != 0) return send_result;
    sends++;
#if AIRPODS_HEAD_TRACKING
    sensor_size = len;
    if (len <= sizeof(sensor_tx)) memcpy(sensor_tx, data, len);
    if (len == 11 && !memcmp(data,AACP_CONTROL_COMMAND_HEADER,6) && data[6]==0x30) {
        assert(!data[8] && !data[9] && !data[10]);
        if (data[7]==1) ++heart_enables;
        else {assert(data[7]==2); ++heart_disables;}
    }
    if (len==29 && data[4]==0x17 && data[14]==16 && data[15]==2) {
        assert(data[19]==84 && data[24]==1);
        if (dongle_u32(data+25)==1000000) ++heart_starts;
        else {assert(!dongle_u32(data+25)); ++heart_stops;}
    }
#endif
    if (len >= 7 && !memcmp(data,AACP_CONTROL_COMMAND_HEADER,6) && (data[6]==5 || data[6]==0x39)) {
        assert(stem_grant && len==11 && !data[8] && !data[9] && !data[10]);
        if (data[6]==5) {assert(!data[7]); ++button_zero;}
        else if (!data[7]) ++mask_zero;
        else {assert(data[7]==4); ++mask_triple;}
    }
    if (data==aacp_handshake) ++modern_init_sends;
    if (data==aacp_handshake_legacy) ++legacy_init_sends;
    if (data==aacp_request_capabilities) ++capability_sends;
    if (data == aacp_mic_start_bytes) starts++;
    if (data == aacp_mic_stop_bytes) stops++;
    if (data == setting_tx) setting_sends++;
    if (revoke_off_on_send && data == setting_tx) {
        revoke_off_on_send=false;
        setting_report(DONGLE_SETTING_ALLOW_OFF,DONGLE_SETTING_ALLOW_OFF_OFF);
    }
    if (data == routing.tx) {
        if (routing.tx_kind==AACP_ROUTE_OWN)++route_claims;
        if (routing.tx_kind==AACP_ROUTE_MEDIA)++route_media;
        if (routing.tx_kind==AACP_ROUTE_HIJACK)++route_hijacks;
    }
    return 0;
}
bool aacp_mic_dec_ready(void) { return decoder_ready; }
bool usb_mic_requested(void) { return usb_capture_wanted; }
uint32_t usb_mic_request_generation(void) { return usb_capture_epoch | (uint32_t)usb_capture_wanted; }
#ifndef AACP_RPC_INTEGRATION_TEST
bool dongle_rpc_transport_current(void) { return transport_current; }
#endif
bool aacp_mic_dec_reset(void) { resets++; return decoder_ready; }
bool aacp_mic_dec_reset_done(void) { return decoder_reset_done; }
uint32_t aacp_mic_dec_completed(void) { return completed; }
uint32_t aacp_mic_dec_valid_frames(void) { return valid_frames; }
void aacp_mic_dec_reset_stats(void) {}
void aacp_mic_dec_report(void) {}
void aacp_mic_pcm_reset(void) {pcm_available=0;}
uint32_t aacp_mic_pcm_read(int16_t *pcm,uint32_t frames) {
    assert(!pcm_reading);pcm_reading=true;++pcm_reads;
    if(pcm_irq) {pcm_irq=false;int16_t irq[2];assert(!aacp_mic_usb_read(irq,2));}
    if(pcm_switch_owner) {
        pcm_switch_owner=false;usb_capture_wanted=!usb_capture_wanted;call_capture_wanted=!usb_capture_wanted;
        assert(aacp_mic_update_owner(false));
    }
    if(frames>pcm_available)frames=pcm_available;
    for(unsigned i=0;i<frames;++i)pcm[i]=1234;
    pcm_available-=frames;pcm_reading=false;return frames;
}
bool aacp_mic_dec_submit(const uint8_t *au, uint16_t len) {
    assert(au != NULL && len != 0);
    decoded++;
    if(usb_native_stream)pcm_available+=480;
    if (decode_ok && complete_on_submit) {
        valid_frames++;
        if (!pcm_queue_full) completed++;
    }
    return decode_ok;
}

static void fire(btstack_timer_source_t *timer) {
    assert(timer->active);
    timer->active = false;
    timer->handler(timer);
}
static void event(uint8_t type, uint16_t cid) {
    uint8_t p[] = {type, 2, (uint8_t)cid, (uint8_t)(cid >> 8)};
    aacp_packet_handler(HCI_EVENT_PACKET, 0, p, sizeof(p));
}
static void opened(uint16_t cid, uint8_t status, bd_addr_t addr) {
    if (model_channel_pool) for(unsigned i=0;i<11;i++) if(channel_pool[i].cid==cid && channel_pool[i].state==1)
        channel_pool[i].state=status ? 0 : 2; // Page failure only reclaims pending channels.
    uint8_t p[26] = {L2CAP_EVENT_CHANNEL_OPENED, 24, status};
    for (unsigned i = 0; i < 6; ++i) p[3 + i] = addr[5 - i];
    p[13] = (uint8_t)cid;
    p[14] = (uint8_t)(cid >> 8);
    aacp_packet_handler(HCI_EVENT_PACKET, 0, p, sizeof(p));
}
static void control(uint16_t cid) {
    uint8_t p[] = {4, 0, 4, 0, 9, 0, 0x0d, 3, 0, 0, 0};
    aacp_packet_handler(L2CAP_DATA_PACKET, cid, p, sizeof(p));
    uint8_t ownership[]={4,0,4,0,9,0,6,1,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,ownership,sizeof(ownership));
}
static void drain(void) {
    unsigned limit = 20;
    while (aacp_tx_count != 0 && limit-- != 0) event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
    assert(aacp_tx_count == 0);
}
static void quiet_after_stop(void) {
    now += AACP_MIC_QUIET_MS;
    aacp_poll();
    drain();
    if (playback_recover_auto) {
        aacp_poll(); // Observe the asynchronous media Start receipt.
        now += AACP_MIC_QUIET_MS;
        aacp_poll();
        drain();
    }
}
static void fixture(void) {
    expect_peer_retirement=false;
    usb_generation=0;
    media_host=phone_media=phone_pending=phone_controls=headset_call=stem_grant=false;
    button_zero=mask_zero=mask_triple=0;
    previous_keys=previous_lifetime=previous_cancels=0;previous_busy=false;
    memcpy(media_device,peer,6);
    program_stamp=0;
    standby_watch=false;
    model_channel_pool=false;
    fixture_acl=(hci_connection_t){OPEN,12};fixture_security=LEVEL_2;
    aacp_init();
    retiring_aacp_cid=0; // The fixture starts with a freshly reset controller.
    aacp_research_cancel();
    aacp_setting_cancel();
    remote_mtu = 512;
    now = 0;
    next_cid = 0x40;
    last_disconnected = 0;
    connects = disconnects = sends = starts = stops = decoded = resets = 0;
    modern_init_sends=legacy_init_sends=capability_sends=0;
    close_response_attempts=close_response_sends=0;
    setting_sends = 0;
    ownership_changes=route_claims=route_media=route_hijacks=can_send_requests=handoff_completions=0;
    atomic_store(&audio_authority,true); // Existing capture fixtures assume a resolved sole host.
    buffer_send_callbacks = 0;
    create_result = send_result = 0;
    decoder_ready = decode_ok = true;
    decoder_reset_done = complete_on_submit = true;
    valid_frames = completed = 0;
    pcm_queue_full = false;
    usb_capture_wanted = false;
    usb_playback_wanted=usb_native_stream=false;
    call_capture_wanted=pcm_irq=pcm_switch_owner=pcm_reading=false;
    pcm_available=pcm_reads=mic_request_changes=0;
    atomic_store(&mic_owner,AACP_MIC_NONE);atomic_flag_clear(&mic_reader);
    atomic_store(&rejected_usb_request,0);
    transport_current = true;
    playback_mic_ready=playback_recover_auto=playback_recover_accept=true;
    playback_recovery_revision=playback_repairs=playback_aborts=0;
}
static void request_capture(void) {
    usb_capture_wanted = true;
    assert(aacp_mic_update_owner(true));
    aacp_mic_start();
}
static void close_capture(void) {
    usb_capture_wanted = false;
    assert(aacp_mic_update_owner(true));
}
static void connect_open(void) {
    aacp_connect(peer);
    fire(&aacp_connect_timer);
    opened(aacp_cid, 0, peer);
}
static void ready(void) {
    connect_open();
    drain();
    control(aacp_cid);
}
static void capture(void) {
    ready();
    request_capture();
    drain();
    assert(aacp_mic_active());
}

static void service_response(uint16_t cid,uint8_t version) {
    uint8_t response[18]={1,0,4,0,0,0,1,0,version,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,response,sizeof(response));
}
static void test_startup_wire_and_service_acceptance(void) {
    static const uint8_t modern[]={0,0,4,0,1,0,3,0,0,0,0,0,0,0,0,0};
    static const uint8_t legacy[]={0,0,4,0,1,0,2,0,0,0,0,0,0,0,0,0};
    static const uint8_t flags[]={4,0,4,0,0x4d,0,0xff,0,0,0,0,0,0,0};
    static const uint8_t capabilities[]={4,0,4,0,1,0,8};
    assert(sizeof(aacp_handshake)==sizeof(modern) && !memcmp(aacp_handshake,modern,sizeof(modern)));
    assert(sizeof(aacp_handshake_legacy)==sizeof(legacy) && !memcmp(aacp_handshake_legacy,legacy,sizeof(legacy)));
    assert(sizeof(aacp_set_feature_flags)==sizeof(flags) && !memcmp(aacp_set_feature_flags,flags,sizeof(flags)));
    assert(sizeof(aacp_request_capabilities)==sizeof(capabilities) && !memcmp(aacp_request_capabilities,capabilities,sizeof(capabilities)));
    fixture();connect_open();
    const uint8_t *order[]={aacp_handshake,aacp_set_feature_flags,aacp_request_notifications,
                            aacp_request_capabilities,aacp_request_keys};
    const uint16_t lengths[]={sizeof(aacp_handshake),sizeof(aacp_set_feature_flags),
        sizeof(aacp_request_notifications),sizeof(aacp_request_capabilities),sizeof(aacp_request_keys)};
    assert(aacp_tx_count==5 && aacp_tx_count<=AACP_TX_QUEUE_LEN-2);
    for(unsigned i=0;i<5;++i) {
        aacp_pkt_t packet=aacp_tx_get((aacp_tx_head+i)%AACP_TX_QUEUE_LEN);
        assert(packet.data==order[i] && packet.len==lengths[i]);
    }
    service_response(aacp_cid,3);
    assert(aacp_got_control && !aacp_control_ready()); // Peer acceptance cannot replace local setup.
    for(unsigned i=0;i<4;++i) {
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
        assert(!aacp_control_ready()); // Capability/key setup belongs to this publication too.
    }
    drain();assert(aacp_control_ready() && modern_init_sends==1 && capability_sends==1);
    assert(!aacp_audio_owned() && !route_claims && !route_media && !route_hijacks && !starts);
    now=AACP_INIT_RETRY_MS;aacp_poll();
    assert(!aacp_init_retried && !aacp_tx_count && !legacy_init_sends);
    uint8_t failure[18]={1,0,4,0,0x85,0,1,0,3,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,failure,sizeof(failure));
    assert(aacp_control_ready()); // A later duplicate rejection cannot revoke accepted service.

    fixture();connect_open();drain();service_response(aacp_cid,2);
    assert(aacp_control_ready() && !aacp_audio_owned());
}
static void test_startup_rejects_unparsed_readiness(void) {
    fixture();connect_open();drain();
    uint8_t response[19]={1,0,4,0,0,0,1,0,3,0};
    for(unsigned n=0;n<18;++n)aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,response,(uint16_t)n);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,response,sizeof(response));
    for(unsigned byte=0;byte<10;++byte) {
        uint8_t bad[18];memcpy(bad,response,sizeof(bad));bad[byte]^=0x80;
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,bad,sizeof(bad));
    }
    assert(!aacp_got_control && !aacp_control_ready());
    uint8_t unknown[]={4,0,4,0,0xfe,0,1};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,unknown,sizeof(unknown));
    uint8_t caps[]={4,0,4,0,2,0,2,6,1,2,3,4,0x11,1};
    for(unsigned n=6;n<sizeof(caps);++n)
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,caps,(uint16_t)n);
    uint8_t unknown_cap[]={4,0,4,0,2,0,1,0xfe,1};
    uint8_t duplicate[]={4,0,4,0,2,0,2,0x11,1,0x11,1};
    uint8_t trailing[]={4,0,4,0,2,0,1,0x11,1,0};
    uint8_t invalid_control[]={4,0,4,0,9,0,0x0d,99,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,unknown_cap,sizeof(unknown_cap));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,duplicate,sizeof(duplicate));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,trailing,sizeof(trailing));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,invalid_control,sizeof(invalid_control));
    assert(!aacp_got_control && !starts && !aacp_audio_owned());
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,caps,sizeof(caps));
    assert(aacp_control_ready() && !aacp_audio_owned());

    fixture();connect_open();drain();
    uint8_t battery[]={4,0,4,0,4,0,1,4,0,98,1,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,battery,sizeof(battery));
    assert(aacp_control_ready() && !aacp_audio_owned());

    fixture();connect_open();drain();
    uint8_t holds[]={4,0,4,0,9,0,0x16,2,5,0,0xff};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,holds,sizeof(holds));
    assert(!aacp_control_ready()); // Masking metadata must not admit invalid current actions.
    holds[7]=1; // Actual received 04000400090016010500ff report.
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,holds,sizeof(holds));
    assert(aacp_control_ready() && setting_report_is(&settings,0x16,0x0501));
    assert(!setting_value_valid(0x16,0xff000501));
    assert(aacp_setting_write(0x16,0xff000501)==DONGLE_MALFORMED && !aacp_tx_count);
    now=AACP_INIT_RETRY_MS;aacp_poll();
    assert(aacp_control_ready() && !aacp_init_retried && !aacp_tx_count);
}
static void test_startup_fallback_is_bounded_and_preserves_queue_room(void) {
    fixture();connect_open();drain();
    now=AACP_INIT_RETRY_MS-1;aacp_poll();assert(!aacp_init_retried && !aacp_tx_count);
    ++now;aacp_poll();assert(aacp_init_retried && aacp_tx_count==4);
    const aacp_pkt_t retry[]={
        {aacp_handshake_legacy,sizeof(aacp_handshake_legacy)},
        {aacp_set_feature_flags,sizeof(aacp_set_feature_flags)},
        {aacp_request_notifications,sizeof(aacp_request_notifications)},
        {aacp_request_capabilities,sizeof(aacp_request_capabilities)}
    };
    assert(aacp_tx_head==5); // This complete fallback batch crosses the ring boundary.
    for(unsigned i=0;i<4;++i) {
        aacp_pkt_t packet=aacp_tx_get((aacp_tx_head+i)%AACP_TX_QUEUE_LEN);
        assert(packet.data==retry[i].data && packet.len==retry[i].len);
    }
    drain();assert(legacy_init_sends==1 && capability_sends==2 && !aacp_got_control);
    ++now;aacp_poll();assert(!aacp_tx_count && legacy_init_sends==1);
    service_response(aacp_cid,2);assert(aacp_control_ready());
    now=AACP_CHANNEL_TIMEOUT_MS;aacp_poll();assert(aacp_control_ready());

    fixture();connect_open();drain();
    for(unsigned i=0;i<3;++i)assert(aacp_tx_enqueue(control_anc,sizeof(control_anc)));
    now=AACP_INIT_RETRY_MS;aacp_poll();assert(!aacp_init_retried && aacp_tx_count==3);
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);aacp_poll();
    assert(aacp_init_retried && aacp_tx_count==6); // Four retries plus two retained controls, two slots free.
    assert(aacp_tx_enqueue(aacp_mic_stop_bytes,sizeof(aacp_mic_stop_bytes)) && !playback_aborts);
    drain();assert(stops==1 && legacy_init_sends==1);

    fixture();connect_open();drain();
    assert(aacp_tx_enqueue(aacp_mic_stop_bytes,sizeof(aacp_mic_stop_bytes)));
    now=AACP_INIT_RETRY_MS;aacp_poll();assert(aacp_tx_count==5);
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(stops==1 && !legacy_init_sends); // Retried discovery never jumps a queued Stop.
    drain();assert(legacy_init_sends==1 && !playback_aborts);

    fixture();connect_open();drain();now=AACP_INIT_RETRY_MS;aacp_poll();
    service_response(aacp_cid,3);drain();
    assert(aacp_control_ready() && !legacy_init_sends); // Do not renegotiate after a late modern success.

    fixture();connect_open();drain();now=AACP_INIT_RETRY_MS;aacp_poll();drain();
    now=AACP_CHANNEL_TIMEOUT_MS;aacp_poll();
    assert(!aacp_connected && !aacp_cid && aacp_connect_timer.active && legacy_init_sends==1);
}
static void test_startup_retired_channel_cannot_accept_or_retry(void) {
    fixture();connect_open();drain();uint16_t previous=aacp_cid;
    now=AACP_INIT_RETRY_MS;aacp_poll();assert(aacp_init_retried);
    aacp_disconnect();service_response(previous,3);aacp_poll();
    event(L2CAP_EVENT_CAN_SEND_NOW,previous);
    assert(!aacp_got_control && !aacp_init_retried && !aacp_tx_count && !legacy_init_sends);
    connect_open();uint16_t current=aacp_cid;
    service_response(previous,3);assert(!aacp_got_control && aacp_tx_count==5);
    drain();service_response(current,3);assert(aacp_control_ready());
    event(L2CAP_EVENT_CHANNEL_CLOSED,previous);assert(aacp_control_ready());
}
static unsigned audio(uint8_t *p, uint16_t cid, unsigned size) {
    aacp_packet_handler(L2CAP_DATA_PACKET, cid, p, (uint16_t)size);
    aacp_poll();
    return decoded;
}


static unsigned audio(uint8_t *,uint16_t,unsigned);
static void test_playback_gate_and_repair_receipt(void) {
    fixture(); ready(); playback_mic_ready=false; request_capture();
    aacp_poll(); assert(!starts && !aacp_mic_start_queued());
    now=2999; aacp_poll(); assert(!aacp_mic_failed);
    now=3000; aacp_poll(); assert(aacp_mic_failed && !starts);
    playback_mic_ready=true; aacp_poll(); assert(!aacp_mic_start_queued());
    close_capture(); request_capture(); assert(aacp_mic_start_queued());
    // A delayed send must recheck the normal-buffer receipt, not just the click.
    playback_mic_ready=false; drain(); assert(!starts && !aacp_mic_start_queued());
    playback_mic_ready=true; aacp_poll(); drain(); assert(starts==1);
    playback_recover_auto=false; close_capture(); drain();
    request_capture(); // A rapid reopen cannot bypass the previous Stop/repair.
    now+=499; aacp_poll(); assert(!playback_repairs && starts==1);
    ++now; aacp_poll(); assert(playback_repairs==1 && aacp_mic_active());
    assert(!aacp_mic_uplink_active() && !aacp_mic_start_queued());
    aacp_poll(); assert(playback_repairs==1 && starts==1);
    ++playback_recovery_revision; aacp_poll();
    now+=499; aacp_poll(); assert(aacp_mic_active() && starts==1);
    ++now; aacp_poll(); assert(!aacp_mic_active() && aacp_mic_start_queued());
    drain(); assert(starts==2 && aacp_mic_active());
    assert(!playback_aborts);
}
static void test_repair_failure_and_late_uplink_are_bounded(void) {
    fixture(); capture(); playback_recover_auto=false;
    close_capture(); drain(); now+=500; aacp_poll();
    assert(playback_repairs==1 && aacp_mic_restore_started);
    aacp_disconnect(); // A rejected/missing media receipt must not retry a held capture.
    assert(aacp_mic_failed && !aacp_mic_want && !aacp_mic_active());
    usb_capture_wanted=true; ready(); aacp_poll(); drain(); assert(starts==1);
    close_capture(); request_capture(); drain(); assert(starts==2);
    fixture(); capture(); playback_recover_auto=false;
    close_capture(); drain(); now+=500; aacp_poll();
    ++playback_recovery_revision; aacp_poll();
    uint8_t p[29]={4,0,4,0,0x58,0,1,0};p[26]=2;p[27]=1;p[28]=2;
    for (unsigned i=0;i<4;++i) {
        now+=499; audio(p,aacp_cid,sizeof(p));
        assert(aacp_mic_active());
    }
    now+=4; audio(p,aacp_cid,sizeof(p));
    assert(playback_aborts==1 && !aacp_mic_active() && aacp_mic_failed);
    fixture(); capture();
    // A full control queue cannot silently lose the only Stop.
    while(aacp_tx_count<AACP_TX_QUEUE_LEN)assert(aacp_tx_enqueue(aacp_handshake,sizeof(aacp_handshake)));
    close_capture(); assert(playback_aborts==1 && !aacp_mic_active() && aacp_mic_failed);
    fixture(); capture(); playback_recover_auto=false; playback_recover_accept=false;
    close_capture(); drain(); now+=500; aacp_poll();
    now+=7500; aacp_poll(); assert(playback_aborts==1 && aacp_mic_failed);
}

static void test_failed_repair_retires_only_the_held_usb_request(void) {
    for (unsigned order = 0; order < 4; ++order) {
        bool reopened = order & 1u;
        bool poll_while_away = order & 2u;
        fixture();
        capture();
        playback_recover_auto = false;
        close_capture();
        drain();
        usb_capture_epoch += 4;
        request_capture();
        now += AACP_MIC_QUIET_MS;
        aacp_poll();
        assert(aacp_mic_restore_started && !aacp_mic_running);
        if (reopened) {
            usb_capture_epoch += 4;
            request_capture(); // Main has already accepted the newer open.
        }
        aacp_disconnect(); // Media repair failed without a Start receipt.
        if (poll_while_away) assert(aacp_mic_update_owner(false));
        ready();
        assert(aacp_mic_requested() == reopened);
        if (!reopened) {
            if (!poll_while_away) assert(aacp_mic_update_owner(false));
            assert(!aacp_mic_update_owner(false));
            usb_capture_epoch += 4;
        }
        assert(aacp_mic_update_owner(!reopened));
        aacp_mic_start();
        drain();
        assert(starts == 2 && aacp_mic_running && !aacp_mic_update_owner(false));
    }

    // When no repair can start, its timeout still belongs to the old capture.
    fixture();
    capture();
    playback_recover_accept = false;
    close_capture();
    drain();
    now = AACP_MIC_QUIET_MS;
    aacp_poll();
    usb_capture_epoch += 4;
    request_capture();
    now = 8000;
    aacp_poll();
    assert(playback_aborts == 1 && aacp_mic_update_owner(false));
    ready();
    assert(aacp_mic_requested() && aacp_mic_update_owner(false));
}

static void test_revoked_repair_does_not_wait_on_a_cancelled_receipt(void) {
    fixture();
    capture();
    playback_recover_auto = false;
    close_capture();
    drain();
    now += AACP_MIC_QUIET_MS;
    aacp_poll();
    assert(aacp_mic_restore_started);
    uint32_t session = aacp_control_session();
    usb_capture_epoch += 4;
    request_capture();
    // Playback drops the in-flight repair on loss of authority. No receipt
    // will arrive even if ownership returns on the same link before poll.
    routing_authority(false);
    routing_authority(true);
    aacp_poll();
    assert(!aacp_mic_restore_required && !playback_recovery_revision);
    assert(aacp_mic_update_owner(false));
    aacp_mic_start();
    drain();
    assert(starts == 2 && stops == 1 && aacp_control_session() == session);
    // Another yield and return must not let USB read across visits before
    // main republishes capture, even with no change to the USB request.
    pcm_available = 4;
    routing_authority(false);
    routing_authority(true);
    assert(!aacp_mic_usb_read((int16_t[4]){0}, 4));
    assert(aacp_mic_update_owner(false) && !pcm_available);
}

static void test_handshake_and_decoder_gate(void) {
    fixture();
    decoder_ready = false;
    request_capture();
    connect_open();
    control(aacp_cid);
    assert(starts == 0 && !aacp_mic_active());
    drain();
    aacp_poll();
    assert(starts == 0);
    decoder_ready = true;
    aacp_poll();
    assert(aacp_tx_count == 1 && !aacp_mic_active());
    drain();
    assert(starts == 1 && aacp_mic_active());
}

static void test_usb_cancel_and_stop_are_not_lost(void) {
    fixture();
    ready();
    request_capture();
    close_capture();
    drain();
    quiet_after_stop();
    assert(starts == 0 && stops == 0 && !aacp_mic_active());
    request_capture();
    drain();
    close_capture();
    assert(aacp_mic_active()); // STOP has not left the queue yet.
    request_capture();
    close_capture();
    drain();
    quiet_after_stop();
    assert(starts == 1 && stops == 1 && !aacp_mic_active());
    aacp_poll();
    assert(aacp_tx_count == 0);
}

static void test_stale_channel_events(void) {
    fixture();
    connect_open();
    uint16_t old = aacp_cid;
    bd_addr_t second = {7, 8, 9, 10, 11, 12};
    aacp_connect(second);
    fire(&aacp_connect_timer);
    uint16_t current = aacp_cid;
    opened(old, 0, peer);
    assert(aacp_cid == current && !aacp_connected && last_disconnected == old);
    opened(current, 0, second);
    event(L2CAP_EVENT_CHANNEL_CLOSED, old);
    event(L2CAP_EVENT_CAN_SEND_NOW, old);
    control(old);
    assert(aacp_cid == current && aacp_connected && !aacp_got_control && sends == 0);
    aacp_disconnect();
    opened(current, 0, second);
    assert(aacp_cid == 0 && !aacp_connected && !aacp_connect_timer.active);
}

static void test_explicit_connect_rearms_exhausted_control_channel(void) {
    for (unsigned async=0;async<2;++async) {
        fixture();
        create_result=!async;
        aacp_connect(peer);
        for (unsigned i=0;i<AACP_MAX_ATTEMPTS;++i) {
            fire(&aacp_connect_timer);
            if (async) opened(aacp_cid,4,peer);
        }
        now+=20000;
        aacp_connect(peer);
        assert(!aacp_cid && !aacp_connect_timer.active && aacp_session);
        assert(aacp_takeover_request(peer));
        assert(aacp_connect_timer.active && !aacp_attempts);
        create_result=0;
        fire(&aacp_connect_timer);
        uint16_t cid=aacp_cid;
        assert(cid && connects==AACP_MAX_ATTEMPTS+1);
        assert(aacp_takeover_request(peer));
        assert(aacp_cid==cid && !aacp_connect_timer.active && aacp_attempts==1);
        opened(cid,0,peer);
        assert(aacp_takeover_request(peer));
        assert(aacp_connected && aacp_cid==cid && !aacp_connect_timer.active);
    }
}

static void test_bounded_connect_and_send_timeouts(void) {
    fixture();
    create_result = 1;
    aacp_connect(peer);
    for (unsigned i = 0; i < AACP_MAX_ATTEMPTS; ++i) fire(&aacp_connect_timer);
    assert(connects == AACP_MAX_ATTEMPTS && !aacp_connect_timer.active);
    fixture();
    connect_open();
    send_result = 1;
    event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
    assert(sends == 0);
    now = AACP_CHANNEL_TIMEOUT_MS;
    aacp_poll();
    assert(!aacp_connected && aacp_cid == 0 && aacp_connect_timer.active);
    aacp_disconnect();
    assert(!aacp_connect_timer.active);
    fixture();
    aacp_connect(peer);
    fire(&aacp_connect_timer);
    now = AACP_CHANNEL_TIMEOUT_MS;
    aacp_poll();
    assert(aacp_cid && !disconnects && !aacp_connect_timer.active); // Paging is still owned by BTstack.
    opened(aacp_cid,0x04,peer);
    assert(!aacp_cid && !disconnects && aacp_connect_timer.active);
}

static void send_clock_batch(uint32_t header, uint32_t first) {
    uint8_t p[50] = {4,0,4,0,0x58,0,1,0};
    dongle_put32(p+18, header);
    for (unsigned i=0; i<4; ++i) {
        dongle_put32(p+22+7*i,first+180u*i);
        p[26+7*i]=2;
    }
    audio(p,aacp_cid,sizeof(p));
}

static uint32_t primary_revision_for(uint8_t expected) {
    uint8_t primary;
    uint32_t revision;
    aacp_primary_snapshot(&primary, &revision);
    assert(primary==expected && revision);
    return revision;
}

static void test_primary_swap_breaks_mic_clock_once_per_boundary(void) {
    fixture();ready();
    uint8_t role[]={4,0,4,0,8,0,1,0,1,0}, swap[]={4,0,4,0,0x47,0};
    uint32_t initial=primary_revision_for(0);
    audio(role,aacp_cid,sizeof(role));
    uint32_t left=primary_revision_for(1);
    assert(left!=initial);
    request_capture();drain();
    send_clock_batch(15,1000);
    audio(swap,aacp_cid+1,sizeof(swap));
    audio(role,aacp_cid,sizeof(role));
    assert(primary_revision_for(1)==left && mic_timing.have_position);
    audio(swap,aacp_cid,sizeof(swap));
    uint32_t first=primary_revision_for(0);
    assert(first!=left && !mic_timing.have_arrival && !mic_timing.have_position);
    send_clock_batch(10,100);
    swap[4]=0x48;
    audio(swap,aacp_cid,sizeof(swap));
    uint32_t second=primary_revision_for(0);
    assert(second!=first && !mic_timing.have_arrival && !mic_timing.have_position);
    send_clock_batch(5,10);
    role[6]=2;
    audio(role,aacp_cid,sizeof(role));
    uint32_t right=primary_revision_for(2);
    assert(right!=second && !mic_timing.have_arrival && !mic_timing.have_position);
    send_clock_batch(1,1);
    assert(mic_timing.role_changes==1 && !mic_timing.packet_pairs &&
           !mic_timing.header_backwards && !mic_timing.across_uneven);
    // A re-announcement of the same bud still retires stale diagnostic data.
    audio(swap,aacp_cid,sizeof(swap));
    audio(role,aacp_cid,sizeof(role));
    assert(primary_revision_for(2)!=right && mic_timing.role_changes==1);
    role[6]=1;
    audio(role,aacp_cid,sizeof(role));
    uint32_t back=primary_revision_for(1);
    assert(mic_timing.role_changes==2);
    aacp_disconnect();
    assert(primary_revision_for(0)!=back);
}

static void test_microphone_wire_timing(void) {
    fixture();
    ready();
    uint8_t before[DONGLE_MIC_TIMING_SIZE], status[DONGLE_MIC_TIMING_SIZE];
    aacp_mic_timing_snapshot(status);
    assert(status[0]==1 && !status[1] && !dongle_u32(status+8));
    now=UINT32_MAX-14;
    request_capture();
    drain();
    uint32_t id=mic_timing.mic_session;
    assert(id && mic_timing.running && mic_timing.owner==AACP_MIC_USB);
    // Header, receipt time and position all cross their 32-bit wrap.
    send_clock_batch(UINT32_MAX-20,UINT32_MAX-400);
    now+=42;
    send_clock_batch(9,319);
    assert(mic_timing.packets==2 && mic_timing.units==8 && mic_timing.packet_pairs==1);
    assert(mic_timing.arrival_last_ms==42 && mic_timing.header_last_ms==30 &&
           mic_timing.max_spacing_difference_ms==12 && !mic_timing.header_backwards);
    assert(!mic_timing.within_uneven && !mic_timing.across_uneven && !mic_timing.irregular_batches);
    now+=18;
    send_clock_batch(39,1219); // +360 across packets, normal +180 within each one.
    assert(mic_timing.first_uneven_packet==3 && !mic_timing.first_uneven_slot &&
           mic_timing.first_uneven_ticks==360 && mic_timing.first_uneven_arrival_ms==18 &&
           mic_timing.first_uneven_header_ms==30);
    assert(mic_timing.across_uneven==1 && mic_timing.within_uneven==0);
    int16_t pcm[3];
    assert(!aacp_mic_usb_read(pcm,3));
    aacp_mic_timing_snapshot(status);
    aacp_mic_timing_snapshot(before);
    assert(!memcmp(before,status,sizeof(status)) && status[1] && status[2]==1 && !status[3]);
    assert(dongle_u32(status+4)==aacp_control_session() && dongle_u32(status+8)==id);
    assert(dongle_u32(status+12)==60 && dongle_u32(status+16)==3 && dongle_u32(status+20)==12);
    assert(dongle_u32(status+DONGLE_MIC_TIMING_OFFSET_DECODED)==12);
    assert(dongle_u32(status+DONGLE_MIC_TIMING_OFFSET_PUBLISHED)==12);
    assert(dongle_u32(status+DONGLE_MIC_TIMING_OFFSET_USB_ZERO_FRAMES)==3);
    uint8_t p[43]={4,0,4,0,0x58,0,1,0};
    dongle_put32(p+18,39);
    dongle_put32(p+22,1939);dongle_put32(p+29,1939);dongle_put32(p+36,1849);
    p[26]=p[33]=p[40]=2;
    assert(audio(p,aacp_cid+1,sizeof(p))==12);
    now+=31;
    decode_ok=false;
    assert(audio(p,aacp_cid,sizeof(p))==15);
    assert(mic_timing.irregular_batches==1 && mic_timing.header_repeats==1 &&
           mic_timing.within_uneven==2 && mic_timing.repeated_units==1 && mic_timing.backward_units==1);
    assert(mic_timing.submit_rejected==3 && mic_timing.first_reject_packet==4 &&
           mic_timing.first_reject_elapsed_ms==91 && mic_timing.first_reject_arrival_ms==31);
    decode_ok=true;
    send_clock_batch(8,2029);
    assert(mic_timing.header_backwards==1 && mic_timing.header_max_ms==30 &&
           mic_timing.within_max_ticks==180 && mic_timing.across_max_ticks==360);
    // No false inter-packet step across invalid input or a new primary.
    assert(audio(p,aacp_cid,sizeof(p)-1)==19);
    assert(mic_timing.malformed==1 && !mic_timing.have_position);
    send_clock_batch(9,98765);
    uint8_t primary[]={4,0,4,0,8,0,1,0,1,0};
    audio(primary,aacp_cid,sizeof(primary));
    send_clock_batch(6,5);
    assert(mic_timing.role_changes==1 && mic_timing.packet_pairs==4 && mic_timing.across_uneven==1);
    close_capture();
    aacp_mic_timing_snapshot(before);
    now+=100;
    send_clock_batch(442,1);
    aacp_mic_timing_snapshot(status);
    assert(!status[1] && !memcmp(before,status,sizeof(status)));
    drain();quiet_after_stop();request_capture();drain();
    assert(mic_timing.running && mic_timing.mic_session!=id && !mic_timing.units);
    send_clock_batch(3123,7777);
    assert(!mic_timing.packet_pairs && !mic_timing.within_uneven && !mic_timing.across_uneven);
    aacp_disconnect();
    assert(!mic_timing.mic_session && !mic_timing.packets);
}

static void test_audio_requires_complete_current_requested_sdu(void) {
    fixture();
    capture();
    uint8_t p[64] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2; p[27] = 0x11; p[28] = 0x22;
    assert(audio(p, aacp_cid, 29) == 1);
    unsigned valid_last = mic_stats.last_decode_ms;
    // A type-58 control message between audio packets must preserve the decoder and timing.
    unsigned before = resets;
    uint8_t control_packet[sizeof(aacp_mic_stop_bytes)];
    memcpy(control_packet, aacp_mic_stop_bytes, sizeof(control_packet));
    assert(audio(control_packet, aacp_cid, sizeof(control_packet)) == 1);
    assert(resets == before && !mic_timing.malformed && mic_timing.have_position);
    for (unsigned len = 0; len < 29; ++len) {
        assert(audio(p, aacp_cid, len) == 1);
    }
    // A valid first AU followed by a truncated second AU rejects the whole SDU.
    p[33] = 3;
    assert(audio(p, aacp_cid, 35) == 1);
    p[33] = 1; // Length matches the tail, but a mono ELD unit cannot fit.
    before = resets;
    assert(audio(p, aacp_cid, 35) == 1 && resets == before + 1);
    p[1] = 1;
    assert(audio(p, aacp_cid, 29) == 1);
    p[1] = 0; p[3] = 1;
    assert(audio(p, aacp_cid, 29) == 1);
    p[3] = 0; p[26] = 0;
    assert(audio(p, aacp_cid, 27) == 1);
    p[26] = 2;
    now = 500;
    decode_ok = false;
    assert(audio(p, aacp_cid, 29) == 2);
    assert(mic_stats.last_decode_ms == valid_last);
    decode_ok = true;
    assert(audio(p, aacp_cid + 1, 29) == 2);
    close_capture();
    assert(audio(p, aacp_cid, 29) == 2);
}

static void test_watchdog_is_bounded_and_cancelable(void) {
    fixture();
    capture();
    now = 2000;
    fire(&aacp_mic_stats_timer);
    aacp_poll();
    drain();
    quiet_after_stop();
    assert(starts == 2 && stops == 1);
    now += 2000;
    fire(&aacp_mic_stats_timer);
    aacp_poll();
    drain();
    quiet_after_stop();
    assert(starts == 2 && stops == 2 && aacp_mic_failed);
    aacp_poll();
    assert(aacp_tx_count == 0);
    close_capture();
    request_capture();
    drain();
    assert(starts == 3);
    now += 2000;
    fire(&aacp_mic_stats_timer);
    aacp_poll();
    close_capture();
    drain();
    quiet_after_stop();
    assert(starts == 3 && stops == 3 && !aacp_mic_stats_timer.active);
}

static void test_recovery_budget_counts_consecutive_failures(void) {
    fixture();ready();
    for (unsigned recovery=0;recovery<6;++recovery) {
        uint16_t previous=aacp_cid;
        event(L2CAP_EVENT_CHANNEL_CLOSED,previous);
        assert(aacp_connect_timer.active && !aacp_audio_owned());
        fire(&aacp_connect_timer);opened(aacp_cid,0,peer);drain();control(aacp_cid);
        assert(aacp_control_ready() && aacp_attempts==1 && !starts);
        event(L2CAP_EVENT_CHANNEL_CLOSED,previous);
        assert(aacp_control_ready() && !aacp_connect_timer.active); // A stale close cannot reset this session.
    }
    event(L2CAP_EVENT_CHANNEL_CLOSED,aacp_cid);
    for (unsigned failure=1;failure<=AACP_MAX_ATTEMPTS;++failure) {
        assert(aacp_connect_timer.active);fire(&aacp_connect_timer);
        opened(aacp_cid,0,peer);drain();
        assert(!aacp_control_ready()); // An open without a received control packet is not verified success.
        now+=AACP_CHANNEL_TIMEOUT_MS;aacp_poll();
        assert(aacp_attempts==failure && !aacp_connected);
    }
    assert(!aacp_connect_timer.active);
    unsigned before=connects;
    now+=60000;aacp_poll();assert(connects==before);

    fixture();connect_open();control(aacp_cid); // Input alone cannot erase an unsent-init failure.
    assert(!aacp_control_ready());
    event(L2CAP_EVENT_CHANNEL_CLOSED,aacp_cid);
    assert(aacp_attempts==1 && aacp_connect_timer.active);
    aacp_disconnect();
    assert(!aacp_connect_timer.active);
    aacp_connect_timer.handler(&aacp_connect_timer); // Canceled callback is harmless after explicit disconnect.
    assert(connects==1 && !aacp_session);
}

static void test_reconnect_never_invents_microphone_demand(void) {
    fixture();
    ready();
    event(L2CAP_EVENT_CHANNEL_CLOSED, aacp_cid);
    fire(&aacp_connect_timer);
    opened(aacp_cid, 0, peer);
    drain();
    control(aacp_cid);
    aacp_poll();
    assert(starts == 0);
    request_capture();
    drain();
    event(L2CAP_EVENT_CHANNEL_CLOSED, aacp_cid);
    close_capture();
    fire(&aacp_connect_timer);
    opened(aacp_cid, 0, peer);
    drain();
    control(aacp_cid);
    aacp_poll();
    assert(starts == 1 && !aacp_mic_want);
}

static void test_unwanted_uplink_retries_stop_then_closes(void) {
    fixture();
    ready();
    uint8_t p[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2;
    assert(audio(p, aacp_cid, sizeof(p)) == 0);
    drain();
    assert(stops == 1 && starts == 0 && aacp_mic_stopping);
    for (now = 100; now <= 2000; now += 100) {
        audio(p, aacp_cid, sizeof(p));
        aacp_poll();
    }
    drain();
    assert(stops == 2 && starts == 0 && aacp_mic_stopping);
    for (unsigned i = 0; i < 20; ++i) {
        now += 100;
        audio(p, aacp_cid, sizeof(p));
        aacp_poll();
    }
    assert(aacp_cid == 0 && !aacp_mic_active() && decoded == 0);
    assert(!aacp_connect_timer.active && !aacp_mic_want && aacp_mic_failed && playback_aborts==1);
}

static void test_gap_and_wrap_clear_predictor_history(void) {
    fixture();
    capture();
    uint8_t p[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2;
    unsigned before = resets;
    p[26] = 0;
    audio(p, aacp_cid, sizeof(p));
    assert(resets == before + 1 && decoded == 0);
    p[26] = 2;
    mic_stats.last_decode_ms = UINT32_MAX - 999;
    now = 1000;
    audio(p, aacp_cid, sizeof(p));
    assert(resets == before + 2 && decoded == 1 && mic_stats.last_decode_ms == now);
}

static void test_short_events_cannot_change_channel(void) {
    fixture();
    connect_open();
    uint16_t cid = aacp_cid;
    for (unsigned n = 0; n < 21; ++n) {
        uint8_t p[26] = {L2CAP_EVENT_CHANNEL_OPENED};
        p[1] = n >= 2 ? (uint8_t)(n - 2) : 0;
        aacp_packet_handler(HCI_EVENT_PACKET, 0, p, (uint16_t)n);
        assert(aacp_cid == cid && aacp_connected);
    }
    for (unsigned n = 0; n < 4; ++n) {
        uint8_t p[4] = {L2CAP_EVENT_CHANNEL_CLOSED};
        p[1] = n >= 2 ? (uint8_t)(n - 2) : 0;
        aacp_packet_handler(HCI_EVENT_PACKET, 0, p, (uint16_t)n);
        assert(aacp_cid == cid && aacp_connected);
    }
}

static void test_usb_irq_cancel_precedes_main_loop_notification(void) {
    fixture();
    ready();
    request_capture();
    assert(aacp_mic_start_queued());
    usb_capture_wanted = false; // USB IRQ closes capture; main has not polled yet.
    drain();
    assert(starts == 0 && !aacp_mic_want && !aacp_mic_active());

    fixture();
    capture();
    uint8_t p[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2;
    usb_capture_wanted = false;
    assert(audio(p, aacp_cid, sizeof(p)) == 0);
    drain();
    quiet_after_stop();
    assert(stops == 1 && !aacp_mic_active());

    fixture();
    capture();
    usb_capture_wanted = false;
    aacp_poll();
    drain();
    quiet_after_stop();
    assert(stops == 1 && !aacp_mic_active() && !aacp_mic_want);

    fixture();
    capture();
    usb_capture_wanted = false;
    now = 2000;
    fire(&aacp_mic_stats_timer);
    drain();
    quiet_after_stop();
    assert(starts == 1 && stops == 1 && !aacp_mic_active());
}

static void test_reopened_usb_cancels_the_old_start(void) {
    for (unsigned step = 0; step < 3; ++step) {
        fixture();
        ready();
        decoder_reset_done = step != 0;
        request_capture();
        assert(aacp_mic_start_queued() == (step != 0));
        if (step == 2) {
            send_result = 1;
            event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
            send_result = 0;
            assert(aacp_mic_start_queued() && !starts);
        }
        // The IRQ closed and reopened USB before main could republish the owner.
        usb_capture_epoch += 4;
        decoder_reset_done = true;
        assert(aacp_mic_requested() && !mic_owner_current(AACP_MIC_USB));
        aacp_poll();
        if (!step) assert(!aacp_mic_start_queued());
        drain();
        aacp_poll();
        assert(!starts && !stops && !aacp_mic_active() && !aacp_mic_start_queued());
        assert(aacp_mic_update_owner(true));
        aacp_mic_start();
        drain();
        assert(starts == 1 && !stops && !playback_repairs && aacp_mic_running);
    }
}

static void test_reopened_usb_retires_running_capture_before_main(void) {
    uint8_t packet[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    packet[26] = 2;
    for (unsigned first = 0; first < 3; ++first) {
        fixture();
        capture();
        usb_capture_epoch += 4;
        if (first == 0) assert(audio(packet, aacp_cid, sizeof(packet)) == 0);
        if (first == 1) fire(&aacp_mic_stats_timer);
        if (first == 2) aacp_poll();
        assert(!aacp_mic_running && !aacp_mic_want && !aacp_mic_stats_timer.active);
        request_capture();
        drain();
        assert(stops == 1 && starts == 1 && !decoded);
        quiet_after_stop();
        assert(starts == 2 && playback_repairs == 1 && aacp_mic_running);
        assert(audio(packet, aacp_cid, sizeof(packet)) == 1);
    }
}

static void test_close_has_one_stop_and_preserves_drain_retry(void) {
    uint8_t p[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2;
    for (unsigned sent = 0; sent <= 1; ++sent) {
        fixture();
        capture();
        usb_capture_wanted = false;
        assert(!audio(p, aacp_cid, sizeof(p))); // Last uplink observes USB close.
        assert(aacp_tx_count == 1);
        if (sent) drain();
        now = 100;
        assert(aacp_mic_update_owner(true)); // Main sees that same close.
        assert(aacp_tx_count == 1 - sent && aacp_tx_since_ms == 0);
        drain();
        assert(stops == 1 && aacp_mic_stop_since_ms == (sent ? 0u : now));

        // An uplink still transmitting at the drain deadline gets its one retry.
        now = aacp_mic_stop_since_ms + AACP_MIC_DRAIN_MS;
        assert(!audio(p, aacp_cid, sizeof(p)));
        assert(aacp_tx_count == 1 && aacp_mic_stop_retries == 1);
        aacp_mic_stop();
        drain();
        assert(stops == 2 && aacp_mic_stop_retries == 1);
        quiet_after_stop();
        assert(!aacp_mic_active() && playback_repairs == 1 && !playback_aborts);
    }
}

static void test_late_stop_retry_cannot_drain_reopened_mic(void) {
    uint8_t p[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2;
    for (unsigned grant_first = 0; grant_first <= 1; ++grant_first) {
        fixture();
        capture();
        close_capture();
        drain();
        for (now = 100; now <= AACP_MIC_DRAIN_MS; now += 100)
            assert(!audio(p, aacp_cid, sizeof(p)));
        assert(stops == 1 && aacp_tx_count == 1 && aacp_mic_stop_retries == 1);
        request_capture();
        unsigned before = capability_sends;
        assert(aacp_tx_enqueue(aacp_request_capabilities, sizeof(aacp_request_capabilities)));
        now = AACP_MIC_DRAIN_MS + AACP_MIC_QUIET_MS - 1;
        send_result = 1;
        event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
        send_result = 0;
        assert(aacp_tx_count == 2 && aacp_mic_stopping);

        ++now; // The original Stop has now worked, but its retry is still queued.
        if (grant_first) event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
        aacp_poll();
        assert(!aacp_mic_stopping && stops == 1 && aacp_tx_count == 1);
        assert(aacp_tx_get(aacp_tx_head).data == aacp_request_capabilities);
        aacp_poll();
        now += AACP_MIC_QUIET_MS;
        aacp_poll();
        drain();
        assert(capability_sends == before + 1 && starts == 2 && stops == 1);
        assert(aacp_mic_running && !aacp_mic_stopping);
        for (unsigned i = 0; i < 12; ++i) {
            now += 100;
            assert(audio(p, aacp_cid, sizeof(p)) == i + 1);
        }
        assert(playback_repairs == 1 && aacp_mic_active());
        close_capture();
        drain();
        assert(stops == 2 && aacp_mic_stopping && !playback_aborts);
    }
}

static void test_late_uplink_before_reopen_grant(void) {
    uint8_t packet[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    packet[26] = 2;
    for (unsigned deferred = 0; deferred < 2; ++deferred) {
        fixture();
        capture();
        uint32_t session = aacp_control_session();
        close_capture();
        usb_capture_epoch += 4;
        request_capture();
        now += 100; // Stop is still waiting on its send grant.
        drain();
        assert(stops == 1 && starts == 1);
        now += AACP_MIC_QUIET_MS;
        aacp_poll();
        aacp_poll();
        now += AACP_MIC_QUIET_MS;
        aacp_poll();
        assert(aacp_mic_start_queued() && !aacp_mic_running);
        if (deferred) {
            decoder_reset_done = false;
            event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
            assert(aacp_mic_start_waiting_for_reset);
        }
        // A complete SDU from the previous uplink beats the new Start.
        assert(!audio(packet, aacp_cid + 1, sizeof(packet)) && aacp_mic_start_queued());
        assert(!audio(packet, aacp_cid, sizeof(packet)) && !aacp_mic_start_queued());
        assert(aacp_mic_want && !aacp_mic_start_waiting_for_reset);
        decoder_reset_done = true;
        drain();
        assert(starts == 1 && stops == 2 && aacp_mic_stopping);
        quiet_after_stop();
        assert(starts == 2 && aacp_mic_running && !playback_aborts);
        assert(aacp_control_session() == session && audio(packet, aacp_cid, sizeof(packet)) == 1);
    }
}

static void test_worker_reset_ack_and_timeout(void) {
    fixture();
    ready();
    decoder_reset_done = false;
    unsigned before = resets;
    request_capture();
    for (unsigned i = 0; i < 20; ++i) aacp_poll();
    assert(resets == before + 1 && starts == 0 && !aacp_mic_start_queued());
    decoder_reset_done = true;
    aacp_poll();
    drain();
    assert(starts == 1);

    fixture();
    ready();
    decoder_reset_done = false;
    request_capture();
    now = AACP_MIC_PREPARE_TIMEOUT_MS;
    aacp_poll();
    assert(aacp_mic_failed && starts == 0 && !aacp_mic_start_queued());
    decoder_reset_done = true;
    aacp_poll();
    assert(starts == 0);
    close_capture();
    request_capture();
    drain();
    assert(starts == 1);
}

static void test_queued_frames_do_not_feed_decode_watchdog(void) {
    fixture();
    capture();
    complete_on_submit = false;
    uint8_t p[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    p[26] = 2;
    now = 1500;
    audio(p, aacp_cid, sizeof(p));
    assert(decoded == 1 && mic_stats.last_decode_ms == 0);
    now = 2000;
    fire(&aacp_mic_stats_timer);
    assert(!aacp_mic_running); // arrivals cannot hide a stalled worker

    fixture();
    capture();
    now = 1500;
    valid_frames++;
    completed++;
    aacp_poll();
    assert(mic_stats.last_decode_ms == 1500);
    now = 2000;
    fire(&aacp_mic_stats_timer);
    assert(aacp_mic_running);
    close_capture();
    valid_frames++;
    completed++;
    aacp_poll();
    assert(mic_stats.last_decode_ms == 1500);
}

static void test_full_pcm_queue_does_not_restart_capture(void) {
    fixture();
    ready();
    usb_capture_wanted = true;
    assert(aacp_mic_update_owner(false));
    aacp_mic_start();
    drain();
    receive_buffer_last = 150;
    uint8_t sdu[29] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    sdu[26] = 2;
    audio(sdu, aacp_cid, sizeof(sdu));
    aacp_poll();
    uint32_t previous = completed;
    assert(previous && aacp_mic_usb_receiving());

    pcm_queue_full = true;
    for (now = 10; now <= 5000; now += 10) {
        audio(sdu, aacp_cid, sizeof(sdu));
        aacp_poll();
        if (now % 1000 == 0) fire(&aacp_mic_stats_timer);
    }
    assert(aacp_mic_running && !aacp_mic_failed && starts == 1 && !stops);
    assert(valid_frames > previous && completed == previous);
    assert(!aacp_mic_usb_receiving());

    pcm_queue_full = false;
    audio(sdu, aacp_cid, sizeof(sdu));
    aacp_poll();
    assert(completed == previous + 1 && aacp_mic_usb_receiving());
}

static void test_worker_fault_and_reset_after_start_queued(void) {
    fixture();
    ready();
    decoder_reset_done = false;
    request_capture();
    decoder_ready = false;
    aacp_poll();
    assert(aacp_mic_failed && !aacp_mic_preparing && starts == 0);

    fixture();
    ready();
    request_capture();
    assert(aacp_mic_start_queued());
    decoder_reset_done = false;
    event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
    assert(starts == 0 && aacp_mic_start_waiting_for_reset);
    aacp_poll();
    assert(starts == 0);
    decoder_reset_done = true;
    aacp_poll();
    assert(!aacp_mic_start_waiting_for_reset);
    drain();
    assert(starts == 1);

    fixture();
    ready();
    request_capture();
    decoder_ready = decoder_reset_done = false;
    drain();
    assert(starts == 0 && aacp_mic_failed && !aacp_mic_start_queued());
}

static void test_queued_start_reset_releases_the_channel(void) {
    enum { TIMEOUT, FAULT, CANCEL };
    for (unsigned end = TIMEOUT; end <= CANCEL; ++end) {
        fixture();
        ready();
        now = UINT32_MAX - 500;
        call_capture_wanted = true;
        assert(aacp_mic_update_owner(false));
        aacp_mic_start();
        assert(aacp_mic_start_queued());
        // A call mute can reset PCM while Start is waiting for its grant.
        decoder_reset_done = false;
        event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid);
        assert(aacp_mic_start_waiting_for_reset);
        unsigned before = capability_sends;
        assert(aacp_tx_enqueue(aacp_request_capabilities, sizeof(aacp_request_capabilities)));
        if (end == FAULT) decoder_ready = false;
        if (end == CANCEL) {
            call_capture_wanted = false;
            aacp_mic_call_changed();
        }
        if (end == TIMEOUT) {
            now += AACP_MIC_PREPARE_TIMEOUT_MS - 1;
            event(L2CAP_EVENT_CAN_SEND_NOW, aacp_cid); // No extension on another grant.
            aacp_poll();
            assert(!aacp_mic_failed && aacp_mic_start_queued());
            ++now;
        }
        unsigned requests = can_send_requests;
        aacp_poll();
        assert(aacp_mic_failed == (end != CANCEL));
        assert(!aacp_mic_start_waiting_for_reset && !aacp_mic_start_queued());
        assert(can_send_requests > requests && aacp_tx_count == 1);
        drain();
        decoder_ready = decoder_reset_done = true;
        now += AACP_CHANNEL_TIMEOUT_MS;
        aacp_poll();
        assert(!starts && !disconnects && aacp_control_ready() && !aacp_mic_start_queued());
        assert(capability_sends == before + 1);
        request_capture();
        drain();
        assert(starts == 1 && aacp_mic_running);
    }
}

static void test_host_controls_preserve_mic_capacity_and_readback(void) {
    fixture();
    assert(!aacp_control_ready() && !aacp_control_anc(2));
    ready();
    assert(aacp_control_ready() && aacp_control_readback()->anc == 3);
    uint8_t report[] = {4,0,4,0,9,0,0x0d,3,0,0,0};
    audio(report, aacp_cid, sizeof(report));
    assert(aacp_control_readback()->anc == 3);
    assert(!aacp_control_anc(4));
    assert(aacp_control_anc(2));
    assert(!aacp_control_anc(3)); // bounded host queue leaves STOP room
    assert(aacp_control_readback()->anc == 3); // acceptance is not confirmation
    drain();
    assert(aacp_control_readback()->anc == 3);
    report[7] = 2; audio(report, aacp_cid, sizeof(report));
    assert(aacp_control_readback()->anc == 2);
    uint32_t session = aacp_control_session();
    aacp_disconnect();
    assert(aacp_control_session() != session && !aacp_control_readback()->anc);
    assert(!aacp_control_anc(3));
}

static void test_research_lifecycle_and_cache(void) {
    fixture();
    uint8_t hearing[] = {4,0,4,0,9,0,0x2c,1,1,0,0};
    uint8_t output[512];
    assert(!aacp_research_send(hearing, sizeof(hearing)));
    ready();
    bd_addr_t address;
    assert(aacp_control_address(address) && memcmp(address, peer, 6) == 0);
    assert(aacp_research_send(hearing, sizeof(hearing)));
    assert(!aacp_research_send(hearing, sizeof(hearing)));
    assert(aacp_research_take() == 0);
    aacp_research_cancel();
    assert(aacp_tx_count == 0);
    assert(aacp_research_send(hearing, sizeof(hearing)));
    drain();
    assert(aacp_research_take() == 1 && aacp_research_take() == 0);
    assert(aacp_research_cached(2, output, sizeof(output)) == 0);
    audio(hearing, aacp_cid, sizeof(hearing));
    now = 123;
    assert(aacp_research_cached(2, output, sizeof(output)) == 19);
    assert(dongle_u32(output) == 123 && dongle_u32(output + 4) == 1 &&
           memcmp(output + 8, hearing, sizeof(hearing)) == 0);
    audio(hearing, aacp_cid, sizeof(hearing));
    assert(aacp_research_cached(2, output, sizeof(output)) == 19);
    assert(dongle_u32(output) == 0 && dongle_u32(output + 4) == 2);
    uint8_t oversized[12] = {4,0,4,0,9,0,0x2c};
    audio(oversized, aacp_cid, sizeof(oversized));
    assert(aacp_research_cached(2, output, sizeof(output)) == 0);
    assert(reports[1].revision == 3);
    audio(hearing, aacp_cid, sizeof(hearing));
    assert(aacp_research_cached(2, output, sizeof(output)) == 19 && dongle_u32(output + 4) == 4);
    reports[1].revision = UINT32_MAX;
    audio(hearing, aacp_cid, sizeof(hearing));
    assert(aacp_research_cached(2, output, sizeof(output)) == 19 && dongle_u32(output + 4) == 1);
    assert(!aacp_research_send(aacp_mic_start_bytes, sizeof(aacp_mic_start_bytes)));
    remote_mtu = 10;
    assert(!aacp_research_send(hearing, sizeof(hearing)));
    remote_mtu = 512;
    for (unsigned i = 0; i < 6; ++i) assert(aacp_tx_enqueue(control_anc, sizeof(control_anc)));
    assert(!aacp_research_send(hearing, sizeof(hearing)));
    drain();
    assert(aacp_research_send(hearing, sizeof(hearing)));
    now += 3000;
    aacp_poll();
    assert(aacp_research_take() == 2 && aacp_tx_count == 0 && aacp_control_ready());
    assert(aacp_research_send(hearing, sizeof(hearing)));
    aacp_disconnect();
    assert(aacp_research_take() == 2);
    assert(aacp_research_cached(2, output, sizeof(output)) == 0);
    assert(reports[1].revision == 0);
}
static void test_silent_mode_write_retires_only_its_baseline(void) {
    fixture(); ready();
    uint8_t mode[] = {4,0,4,0,9,0,0x2c,1,1,0,0};
    uint8_t gate[] = {4,0,4,0,9,0,0x33,1,0,0,0};
    uint8_t out[32];
    audio(mode,aacp_cid,sizeof(mode));
    audio(gate,aacp_cid,sizeof(gate));
    mode[8]=2;
    assert(aacp_research_send(mode,sizeof(mode)));
    aacp_research_cancel();
    assert(aacp_research_cached(2,out,sizeof(out))==19);
    assert(aacp_research_send(mode,sizeof(mode)));
    drain(); assert(aacp_research_take()==1);
    assert(!aacp_research_cached(2,out,sizeof(out)) && reports[1].revision==1);
    assert(aacp_research_cached(3,out,sizeof(out))==19);
    gate[7]=2;
    assert(aacp_research_send(gate,sizeof(gate)));
    drain(); assert(aacp_research_take()==1);
    assert(!aacp_research_cached(3,out,sizeof(out)) && reports[2].revision==1);
    audio(mode,aacp_cid,sizeof(mode));
    assert(aacp_research_cached(2,out,sizeof(out))==19 && dongle_u32(out+4)==2 && out[16]==2);
    assert(!aacp_research_cached(3,out,sizeof(out)));
    audio(gate,aacp_cid,sizeof(gate));
    assert(aacp_research_cached(3,out,sizeof(out))==19 && dongle_u32(out+4)==2 && out[15]==2);
}
static void test_research_allowed_packets(void) {
    fixture(); ready();
    uint8_t pme[140] = {4,0,4,0,0x53,0,0x84,0,2,1,1,2};
    assert(aacp_research_send(pme, sizeof(pme)));
    drain(); assert(aacp_research_take() == 1);
    pme[8] = 1;
    assert(!aacp_research_send(pme, sizeof(pme)));
    uint8_t clock[41] = {4,0,4,0,0x1b,0};
    clock[14] = 25;
    memcpy(clock + 16, "2026-10-22T15:34:02+00:00", 25);
    assert(aacp_research_send(clock, sizeof(clock)));
    drain(); assert(aacp_research_take() == 1);
    clock[36] = '1';
    assert(!aacp_research_send(clock, sizeof(clock)));
    assert(aacp_research_send(aacp_request_notifications, sizeof(aacp_request_notifications)));
    drain(); assert(aacp_research_take() == 1);
}

static void setting_report(uint8_t id, uint32_t value) {
    uint8_t packet[]={4,0,4,0,9,0,id,0,0,0,0}; dongle_put32(packet+7,value);
    audio(packet,aacp_cid,sizeof(packet));
}
static void model_report_for(const char *model, const char *firmware) {
    const char *fields[]={"AirPods",model,"Apple Inc.","EXAMPLE",firmware,"","1","com.apple.accessory.updater","LEFT","RIGHT",""};
    uint8_t packet[384]={4,0,4,0,0x1d,0,2,0,0,4,0}; unsigned n=11;
    for (unsigned i=0;i<11;++i) {
        unsigned count=(unsigned)strlen(fields[i])+1; memcpy(packet+n,fields[i],count); n+=count;
    }
    audio(packet,aacp_cid,n);
}

static void test_settings_exclude_heart_rate(void) {
    fixture(); ready();
    model_report_for("A3063","9A348");
#if !AIRPODS_HEAD_TRACKING
    aacp_heart_rate_state_t state;
    assert(aacp_heart_rate_request(DONGLE_HEART_RATE_ACTION_START, control_session, 3, &state) ==
           DONGLE_RPC_ERROR_UNSUPPORTED);
#endif
    const uint8_t enable[]={4,0,4,0,9,0,0x30,1,0,0,0};
    uint8_t start[]={4,0,4,0,0x17,0,0,0,0x10,0,17,0,8,1,16,2,
                     0x42,11,8,84,16,2,0x1a,5,1,0x40,0x42,0x0f,0};
    assert(aacp_setting_write(0x30,1)==DONGLE_UNSUPPORTED);
    assert(!aacp_research_send(enable,sizeof(enable)));
    assert(!aacp_research_send(start,sizeof(start)));
    start[19]=19;
    assert(!aacp_research_send(start,sizeof(start)));

    // Synthetic live report from the NTPods hr.rs fixture, service 20.
    uint8_t sample[40]={4,0,4,0,0x17,0,0,0,0x10,0,28,0,8,1,16,1,
                        0x3a,22,8,20,0x1a,18,1,72,160,[37]=0x10};
    enum { slots=DONGLE_CACHED_REPORT_HEARING_SUPPORT+1 };
    uint8_t before[slots][DONGLE_RPC_MAXIMUM_PAYLOAD_LENGTH],after[sizeof(before[0])];
    uint16_t length[slots];
    for (unsigned slot=1;slot<slots;++slot)
        length[slot]=aacp_research_cached(slot,before[slot],sizeof(before[slot]));
    assert(length[DONGLE_CACHED_REPORT_MODEL_METADATA]);
    audio(sample,aacp_cid,sizeof(sample));
    for (unsigned slot=1;slot<slots;++slot) {
        assert(aacp_research_cached(slot,after,sizeof(after))==length[slot]);
        assert(!memcmp(before[slot],after,length[slot]));
    }
}

static void test_read_only_hearing_support(void) {
    fixture(); ready();
    uint8_t raw[20],slot=DONGLE_CACHED_REPORT_HEARING_SUPPORT;
    assert(!aacp_research_cached(slot,raw,sizeof(raw)));
    setting_report(AACP_CONTROL_HEARING_SUPPORT,0x44332211);
    assert(aacp_research_cached(slot,raw,sizeof(raw))==19 && dongle_u32(raw+15)==0x44332211);
    assert(!aacp_research_send(raw+8,11));
    assert(aacp_setting_write(AACP_CONTROL_HEARING_SUPPORT,0)==DONGLE_UNSUPPORTED);
    control_reset();
    assert(!aacp_research_cached(slot,raw,sizeof(raw)));
}

static void test_charge_window_is_scoped_to_one_live_control_session(void) {
    fixture(); ready();
    uint8_t body[35]={0},sent=99;
    const uint32_t start=1792683242u;
    dongle_put32(body,start); body[8]=25;
    memcpy(body+10,"2026-10-22T15:34:02+00:00",25);
    uint32_t session=aacp_control_session();
    model_report_for("A3063","9B47");
    assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_STALE);
    setting_report(DONGLE_SETTING_OPTIMIZED_CHARGING,1);
    assert(aacp_charge_start(session+1,body)==DONGLE_RPC_ERROR_STALE);
    dongle_put32(body,UINT32_MAX-14399u);
    assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_MALFORMED);
    dongle_put32(body,start);
    body[34]='X'; assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_MALFORMED); body[34]='0';
    model_report_for("A3063","9B47a");
    assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_UNSUPPORTED);
    model_report_for("A3047","9B47");
    assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_UNSUPPORTED);
    model_report_for("A3063","9B47");
    assert(!aacp_charge_start(session,body));
    assert(research_tx[4]==0x1b && !memcmp(research_tx+6,body,sizeof(body)));
    assert(!aacp_charge_take(&sent));
    drain(); assert(!aacp_charge_take(&sent) && sent==1);
    const uint8_t clear[21]={4,0,4,0,0x17,0,0,0,2,0,9,0,1};
    assert(!memcmp(research_tx,clear,sizeof(clear)));
    drain(); assert(!aacp_charge_take(&sent) && sent==2);
    uint8_t window[25]={4,0,4,0,0x59,0,17,0,1};
    dongle_put32(window+9,start); dongle_put32(window+17,start+14400u);
    assert(!memcmp(research_tx,window,sizeof(window)));
    drain(); assert(aacp_charge_take(&sent)==1 && sent==3);
    assert(!aacp_research_send(clear,sizeof(clear)) && !aacp_research_send(window,sizeof(window)));
    assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_BUSY);
    for (unsigned failure=0;failure<5;failure++) {
        now+=5001;
        model_report_for("A3063","9B47");
        setting_report(DONGLE_SETTING_OPTIMIZED_CHARGING,1);
        assert(!aacp_charge_start(session,body));
        drain(); assert(!aacp_charge_take(&sent));
        unsigned before=sends;
        if (!failure) setting_report(DONGLE_SETTING_OPTIMIZED_CHARGING,2);
        if (failure==1) model_report_for("A3063","9B47");
        if (failure==2) now+=3000;
        if (failure==3) {
            uint8_t swap[6]={4,0,4,0,0x47,0};
            audio(swap,aacp_cid,sizeof(swap));
        }
        if (failure==4) control_reset();
        drain(); assert(sends==before && aacp_charge_take(&sent)==1 && sent==1);
        assert(!charge.active && !research_pending && !research_result);
        if (failure==3) {
            // A new charge window cannot reuse pre-swap knowledge before a
            // valid selector arrives, even if the old request was retired.
            assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_STALE);
            uint8_t end[]={4,0,4,0,0x48,0}, role[]={4,0,4,0,8,0,0,0,1,0};
            audio(end,aacp_cid,sizeof(end));
            audio(role,aacp_cid,sizeof(role));
            assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_STALE);
            role[6]=2;
            audio(role,aacp_cid+1,sizeof(role));
            assert(aacp_charge_start(session,body)==DONGLE_RPC_ERROR_STALE);
            drain();assert(sends==before && !charge.active);
            audio(role,aacp_cid,sizeof(role));
            assert(!aacp_charge_start(session,body));
            drain();assert(!aacp_charge_take(&sent) && sent==1);
            drain();assert(!aacp_charge_take(&sent) && sent==2);
            drain();assert(aacp_charge_take(&sent)==1 && sent==3);
        }
    }
}

static void test_case_information_is_current_and_read_only(void) {
    fixture(); ready();
    const uint8_t slot = DONGLE_CACHED_REPORT_CASE_INFORMATION;
    uint8_t request[] = {4,0,4,0,0x22,0,0};
    uint8_t report[] = {4,0,4,0,0x23,0,3,0x4c,0,2,0x32,0xc,0,1,0,0,
                        0x19,0x50,1,'0',0,0,2,0,0,0,0,0,0,0,0};
    uint8_t output[64];
    assert(!aacp_research_cached(slot,output,sizeof(output)));
    assert(!aacp_research_send(request,6));
    model_report_for("A3063","8B34");
    assert(!aacp_research_send(request,sizeof(request)));
    request[4] = 0x23;
    assert(!aacp_research_send(request,6));
    request[4] = 0x22;
    assert(aacp_research_send(request,6));
    drain(); assert(aacp_research_take()==1);
    assert(!aacp_research_cached(slot,output,sizeof(output))); // A send is not a reply.
    audio(report,aacp_cid+1,sizeof(report));
    assert(!aacp_research_cached(slot,output,sizeof(output)));
    audio(report,aacp_cid,sizeof(report));
    now += 20;
    assert(aacp_research_cached(slot,output,sizeof(output))==39 && dongle_u32(output)==20 &&
        dongle_u32(output+4)==1 && !memcmp(output+8,report,sizeof(report)));
    assert(!aacp_research_cached(slot,output,38));
    uint8_t bad[sizeof(report)]; memcpy(bad,report,sizeof(report));
    for (unsigned n=6; n<sizeof(report); ++n) audio(report,aacp_cid,n);
    bad[18] = 255; audio(bad,aacp_cid,sizeof(bad));
    bad[18] = 0; bad[19] = 0; audio(bad,aacp_cid,sizeof(bad));
    bad[18] = 1; bad[19] = 0x80; audio(bad,aacp_cid,sizeof(bad));
    bad[19] = '0'; bad[20] = 1; audio(bad,aacp_cid,sizeof(bad));
    assert(aacp_research_cached(slot,output,sizeof(output))==39 &&
        dongle_u32(output+4)==1 && !memcmp(output+8,report,sizeof(report)));
    // Another valid report on this channel advances the revision. Reset retires both.
    report[16] = 0x1f; audio(report,aacp_cid,sizeof(report));
    assert(aacp_research_cached(slot,output,sizeof(output))==39 &&
        dongle_u32(output+4)==2 && !memcmp(output+8,report,sizeof(report)));
    control_reset();
    assert(!aacp_research_cached(slot,output,sizeof(output)) && !aacp_research_send(request,6));
}

static void test_eq_cache_and_guarded_writes(void) {
    fixture(); ready();
    uint8_t report[]={4,0,4,0,0x63,0,5,0,1,1,25,50,75}, output[512], desired[13];
    assert(!aacp_research_cached(7,output,sizeof(output)));
    assert(!aacp_research_send(report,sizeof(report)));
    audio(report,aacp_cid+1,sizeof(report));
    assert(!aacp_research_cached(7,output,sizeof(output)));
    audio(report,aacp_cid,sizeof(report));
    now=123;
    assert(aacp_research_cached(7,output,sizeof(output))==21 && dongle_u32(output)==123 &&
        dongle_u32(output+4)==1 && !memcmp(output+8,report,sizeof(report)));
    assert(!aacp_research_cached(7,output,20) && !aacp_research_cached(7,NULL,sizeof(output)));
    assert(!aacp_research_cached(8,output,sizeof(output)));
    assert(!aacp_research_send(report,sizeof(report))); // Unknown model: report is readable, never writable.
    model_report_for("A3063","9A348");
    memcpy(desired,report,sizeof(desired)); desired[9]=2; desired[10]=80;
    for (unsigned i=0;i<9;++i) {
        uint8_t bad[13]; memcpy(bad,desired,sizeof(bad)); ++bad[i];
        assert(!aacp_research_send(bad,sizeof(bad)));
    }
    for (unsigned i=9;i<13;++i) {
        uint8_t bad[13]; memcpy(bad,desired,sizeof(bad)); bad[i]=i==9 ? 3 : 101;
        assert(!aacp_research_send(bad,sizeof(bad)));
    }
    uint8_t oversized[14]; memcpy(oversized,desired,sizeof(desired)); oversized[13]=0;
    assert(!aacp_research_send(desired,12) && !aacp_research_send(oversized,sizeof(oversized)));
    assert(aacp_research_send(desired,sizeof(desired)));
    assert(research_tx[9]==2 && research_tx[10]==80 && research_tx[11]==50 && research_tx[12]==75);
    drain(); assert(aacp_research_take()==1);
    assert(aacp_research_cached(7,output,sizeof(output))==21 && dongle_u32(output+4)==1 &&
        !memcmp(output+8,report,sizeof(report))); // Local send does not manufacture confirmation.
    audio(desired,aacp_cid,sizeof(desired));
    assert(aacp_research_cached(7,output,sizeof(output))==21 && dongle_u32(output+4)==2 &&
        !memcmp(output+8,desired,sizeof(desired)));
    assert(aacp_research_cached(6,output,sizeof(output))==15 && output[2]==0x0d);
    for (unsigned i=5;i<13;++i) {
        audio(report,aacp_cid,sizeof(report));
        uint8_t bad[13]; memcpy(bad,report,sizeof(bad)); bad[i]=i>=10 ? 101 : i==9 ? 0 : 255;
        uint32_t revision=reports[5].revision;
        audio(bad,aacp_cid,sizeof(bad));
        assert(reports[5].revision==revision+1 && !aacp_research_cached(7,output,sizeof(output)));
        assert(!aacp_research_send(desired,sizeof(desired)));
    }
    audio(report,aacp_cid,sizeof(report));
    audio(report,aacp_cid,12);
    assert(!aacp_research_cached(7,output,sizeof(output)));
    audio(report,aacp_cid,sizeof(report));
    audio(oversized,aacp_cid,sizeof(oversized));
    assert(!aacp_research_cached(7,output,sizeof(output)));
    reports[5].revision=UINT32_MAX; audio(report,aacp_cid,sizeof(report));
    assert(aacp_research_cached(7,output,sizeof(output))==21 && dongle_u32(output+4)==1);
    aacp_disconnect();
    assert(!reports[5].length && !reports[5].revision && !aacp_research_cached(7,output,sizeof(output)));
    assert(!aacp_research_send(desired,sizeof(desired)));
}
static void test_queued_eq_cannot_overwrite_a_replaced_or_invalidated_baseline(void) {
    for (unsigned replacement=0;replacement<4;++replacement) {
        fixture(); ready(); model_report_for("A3063","9A348");
        uint8_t report[]={4,0,4,0,0x63,0,5,0,1,1,25,50,75}, desired[13];
        audio(report,aacp_cid,sizeof(report));
        memcpy(desired,report,sizeof(desired)); desired[10]=80;
        assert(aacp_research_send(desired,sizeof(desired)));
        if (replacement==0) { report[12]=90; audio(report,aacp_cid,sizeof(report)); }
        if (replacement==1) audio(report,aacp_cid,sizeof(report)); // Identical reports still carry a fresh receipt.
        if (replacement==2) { report[9]=0; audio(report,aacp_cid,sizeof(report)); }
        if (replacement==3) model_report_for("A0000","9A348");
        unsigned before=sends;
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
        assert(sends==before && !aacp_tx_count && aacp_research_take()==2);
    }
}
static void test_typed_settings_and_confirmation(void) {
    fixture();
    assert(aacp_setting_write(0x28,1)==DONGLE_DISCONNECTED);
    ready();
    uint8_t out[512];
    assert(aacp_setting_write(0xff,1)==DONGLE_UNSUPPORTED);
    assert(aacp_setting_write(0x28,0x0101)==DONGLE_MALFORMED);
    assert(aacp_setting_write(0x28,1)==DONGLE_UNSUPPORTED);
    assert(aacp_setting_write(0x0d,4)==DONGLE_UNSUPPORTED);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    assert(aacp_setting_write(0x0d,3)==DONGLE_BUSY);
    assert(aacp_control_readback()->anc==3);
    assert(aacp_research_cached(6,out,sizeof(out))==15 && out[2]==0x0d && dongle_u32(out+11)==3);
    drain();
    assert(aacp_setting_take()==1 && aacp_setting_take()==0);
    assert(aacp_control_readback()->anc==3);
    model_report_for("A3063","9A348");
    assert(aacp_setting_write(1,0)==DONGLE_ACCEPTED); // Explicit unreported preference.
    assert(!settings.reports[setting_index(1)].known);
    drain();
    assert(aacp_setting_take()==1);
    assert(aacp_setting_write(0x28,1)==DONGLE_UNSUPPORTED);
    setting_report(0x28,2);
    assert(aacp_setting_write(0x28,1)==DONGLE_ACCEPTED);
    drain();
    assert(aacp_setting_take()==1);
    assert(setting_report_is(&settings,0x28,2)); // Sending is not device confirmation.
    setting_report(0x28,1);
    assert(setting_report_is(&settings,0x28,1));
    assert(aacp_setting_write(0x0d,1)==DONGLE_UNSUPPORTED);
    assert(aacp_setting_write(0x34,1)==DONGLE_ACCEPTED);
    assert(!settings.reports[setting_index(0x34)].known);
    assert(settings.allow_off_requested==-1);
    drain();
    assert(aacp_setting_take()==1);
    assert(settings.allow_off_requested==1);
    assert(aacp_setting_write(0x0d,1)==DONGLE_ACCEPTED);
    drain();
    assert(aacp_setting_take()==1);
    assert(aacp_control_readback()->anc==3);
    assert(aacp_setting_write(0x0d,4)==DONGLE_ACCEPTED);
    drain();
    assert(aacp_setting_take()==1);
    assert(aacp_setting_write(0x16,0x0501)==DONGLE_ACCEPTED);
    assert(setting_tx[7]==1 && setting_tx[8]==5 && !setting_tx[9] && !setting_tx[10]);
    drain();
    assert(aacp_setting_take()==1);
    assert(aacp_setting_write(0x16,0x01050501)==DONGLE_MALFORMED);
    usb_capture_wanted=true;
    assert(aacp_setting_write(1,1)==DONGLE_BUSY);
    usb_capture_wanted=false;
    for (unsigned i=0;i<6;++i) assert(aacp_tx_enqueue(control_anc,sizeof(control_anc)));
    assert(aacp_setting_write(1,1)==DONGLE_BUSY);
    drain();
    remote_mtu=10;
    assert(aacp_setting_write(1,1)==DONGLE_UNSUPPORTED);
    remote_mtu=512;
    assert(aacp_setting_write(1,1)==DONGLE_ACCEPTED);
    aacp_disconnect();
    assert(aacp_setting_take()==2 && aacp_setting_take()==0);
    assert(!aacp_tx_count && !aacp_settings_snapshot(out,sizeof(out)) && !settings.profile);
}
static void test_default_and_cached_snapshots_keep_legacy_ids(void) {
    fixture(); ready(); model_report_for("A3063","9A348");
    setting_report(0x28,2); setting_report(0x37,1); setting_report(0x2f,2);
    uint8_t legacy[64], cached[64], full[64];
    assert(aacp_settings_snapshot(legacy,sizeof(legacy))==28 && legacy[1]==2 && legacy[2]==0x0d && legacy[15]==0x28);
    assert(aacp_research_cached(6,cached,sizeof(cached))==28 && !memcmp(legacy,cached,28));
    assert(aacp_settings_snapshot_extended(full,sizeof(full))==54 && full[1]==4 && full[28]==0x37 && full[41]==0x2f);
    assert(!memcmp(legacy+2,full+2,26));
    assert(!aacp_settings_snapshot_extended(full,53));
    aacp_disconnect();
    assert(!aacp_settings_snapshot(legacy,sizeof(legacy)) && !aacp_settings_snapshot_extended(full,sizeof(full)));
}
static void test_accessory_choices_before_metadata(void) {
    fixture();ready();assert(!aacp_settings_model_known());
    unsigned before=accessory_events;
    setting_report(0x0a,1);assert(accessory_events==before+1);
    setting_report(0x28,2);assert(accessory_events==before+2);
    model_report_for("A3063","9A348");assert(aacp_settings_model_known());
    model_report_for("A0000","9A348");assert(!aacp_settings_model_known());
}
static void test_typed_setting_owner_lifecycle(void) {
    fixture();ready();
    assert(aacp_setting_take()==0);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    assert(aacp_setting_take()==0 && !setting_sends);
    assert(aacp_setting_write(0x0d,3)==DONGLE_BUSY && dongle_u32(setting_tx+7)==2);
    aacp_setting_cancel(); // RPC owner disconnected/cancelled before CAN_SEND.
    assert(!aacp_tx_count && aacp_setting_take()==0);
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(!setting_sends && aacp_control_readback()->anc==3);

    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(setting_sends==1 && !setting_pending && !aacp_tx_count);
    assert(aacp_control_readback()->anc==3); // Local send remains separate from readback.
    assert(aacp_setting_write(0x0d,3)==DONGLE_BUSY); // Receipt still belongs to its original owner.
    assert(aacp_setting_take()==1 && aacp_setting_take()==0);
    assert(aacp_setting_write(0x0d,3)==DONGLE_ACCEPTED);
    aacp_setting_cancel();
    assert(setting_sends==1 && aacp_setting_take()==0);

    // Removing a wrapped middle entry must retain unrelated control and MIC Stop ordering.
    aacp_tx_head=AACP_TX_QUEUE_LEN-1;
    assert(aacp_tx_enqueue(control_anc,sizeof(control_anc)));
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    assert(aacp_tx_enqueue(aacp_mic_stop_bytes,sizeof(aacp_mic_stop_bytes)));
    assert(aacp_tx_enqueue(aacp_request_notifications,sizeof(aacp_request_notifications)));
    static const uint8_t bulk[512]={4,0,4,0,0xfe,0};
    assert(aacp_tx_enqueue(bulk,sizeof(bulk)));
    aacp_setting_cancel();
    assert(aacp_tx_count==4 && aacp_tx_get(aacp_tx_head).data==control_anc);
    assert(aacp_tx_get(0).data==aacp_mic_stop_bytes && aacp_tx_get(1).data==aacp_request_notifications);
    assert(aacp_tx_get(aacp_tx_head).len==sizeof(control_anc));
    assert(aacp_tx_get(0).len==sizeof(aacp_mic_stop_bytes));
    assert(aacp_tx_get(1).len==sizeof(aacp_request_notifications));
    assert(aacp_tx_get(2).data==bulk && aacp_tx_get(2).len==sizeof(bulk));
    drain();assert(setting_sends==1 && stops==1);
}
static void test_hold_cycle_wire_and_assignments(void) {
    const uint8_t masks[]={3,5,6,7,9,10,11,12,13,14,15};
    fixture(); ready(); model_report_for("A3063","9A348");
    setting_report(0x34,1); setting_report(0x16,0x0501); setting_report(0x1a,6);
    uint8_t previous=6;
    for (unsigned i=0;i<sizeof(masks);++i) {
        assert(aacp_setting_write(0x1a,masks[i])==DONGLE_ACCEPTED);
        const uint8_t expected[]={4,0,4,0,9,0,0x1a,masks[i],0,0,0};
        assert(sizeof(setting_tx)==sizeof(expected) && !memcmp(setting_tx,expected,sizeof(expected)));
        assert(setting_report_is(&settings,0x1a,previous)); // Send is not a report.
        assert(setting_report_is(&settings,0x16,0x0501));
        drain(); assert(aacp_setting_take()==1);
        setting_report(0x1a,masks[i]); previous=masks[i];
        assert(setting_report_is(&settings,0x1a,previous) && setting_report_is(&settings,0x16,0x0501));
    }
    assert(aacp_setting_write(0x1a,8)==DONGLE_MALFORMED);
    assert(aacp_setting_write(0x1a,0x1000b)==DONGLE_MALFORMED);
    setting_report(0x34,2);
    assert(aacp_setting_write(0x1a,11)==DONGLE_UNSUPPORTED);
    model_report_for("A2083","6F21");
    assert(aacp_setting_write(0x1a,10)==DONGLE_UNSUPPORTED);
    assert(setting_report_is(&settings,0x16,0x0501));
}
static void test_host_writes_recheck_owner_and_microphone(void) {
    for(unsigned route=0;route<4;++route) {
        fixture();ready();model_report_for("A3063","9A348");
        assert(aacp_setting_write(0x34,1)==DONGLE_ACCEPTED);
        if(route==0)transport_current=false;
        if(route==1)usb_capture_wanted=true;
        if(route==2)aacp_mic_remote_active=true;
        if(route==3)now+=3000u;
        assert(aacp_tx_enqueue(aacp_mic_stop_bytes,sizeof(aacp_mic_stop_bytes)));
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
        assert(!setting_sends && aacp_setting_take()==2 && aacp_setting_take()==0);
        assert(settings.allow_off_requested==-1 && aacp_tx_count==1);
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
        assert(stops==1 && !aacp_tx_count); // MIC Stop is never removed by a host cancellation.
    }
    fixture();ready();model_report_for("A3063","9A348");
    assert(aacp_setting_write(0x34,1)==DONGLE_ACCEPTED);
    send_result=1;event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(!setting_sends && aacp_setting_take()==0 && setting_pending);
    send_result=0;usb_capture_wanted=true;
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(!setting_sends && aacp_setting_take()==2 && settings.allow_off_requested==-1);

    const uint8_t hearing[]={4,0,4,0,9,0,0x2c,1,1,0,0};
    for(unsigned route=0;route<4;++route) {
        fixture();ready();
        unsigned before=sends;
        assert(aacp_research_send(hearing,sizeof(hearing)));
        if(route==0)transport_current=false;
        if(route==1)usb_capture_wanted=true;
        if(route==2)aacp_mic_remote_active=true;
        if(route==3)now+=3000u;
        event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
        assert(sends==before && !aacp_tx_count && aacp_research_take()==2);
    }
    fixture();ready();assert(aacp_research_send(hearing,sizeof(hearing)));
    unsigned before=sends;send_result=1;
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);assert(aacp_research_take()==0);
    send_result=0;transport_current=false;
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(sends==before && aacp_research_take()==2);
}
static void test_typed_setting_timeout_reset_and_retry(void) {
    fixture();ready();now=UINT32_MAX-10u;
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    assert(aacp_tx_enqueue(control_transparency,sizeof(control_transparency)));
    now+=2999u;aacp_poll();
    assert(setting_pending && aacp_setting_take()==0 && aacp_tx_count==2);
    ++now;aacp_poll();
    assert(!setting_pending && aacp_setting_take()==2 && aacp_tx_count==1 && aacp_control_ready());
    drain();assert(!setting_sends);

    fixture();ready();assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    send_result=1;event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(aacp_setting_take()==0 && setting_pending);
    send_result=0;event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(setting_sends==1 && aacp_setting_take()==1);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    uint16_t old_cid=aacp_cid;
    event(L2CAP_EVENT_CHANNEL_CLOSED,old_cid);
    assert(!setting_pending && !aacp_tx_count);
    fire(&aacp_connect_timer);opened(aacp_cid,0,peer);drain();control(aacp_cid);
    assert(aacp_setting_write(0x0d,3)==DONGLE_BUSY); // A failed old-session receipt cannot be overwritten.
    assert(aacp_setting_take()==2 && aacp_setting_take()==0);
    assert(aacp_setting_write(0x0d,3)==DONGLE_ACCEPTED);
    event(L2CAP_EVENT_CAN_SEND_NOW,old_cid);assert(setting_sends==1 && setting_pending);
    drain();assert(setting_sends==2);
    aacp_disconnect();assert(aacp_setting_take()==2); // Reset invalidates an unconsumed sent receipt too.
    aacp_setting_cancel();assert(aacp_setting_take()==0);
}
static void test_settings_invalid_replacement_and_stale_ear_events(void) {
    fixture(); ready(); uint8_t out[512];
    uint8_t bad_anc[]={4,0,4,0,9,0,0x0d,0};
    audio(bad_anc,aacp_cid,sizeof(bad_anc));
    assert(!aacp_control_readback()->anc);
    assert(aacp_settings_snapshot(out,sizeof(out))==2 && !out[1]);
    setting_report(0x0d,3);
    uint8_t ears[]={4,0,4,0,6,0,0,1};
    audio(ears,aacp_cid+1,sizeof(ears));
    assert(!aacp_research_cached(5,out,sizeof(out)));
    audio(ears,aacp_cid,sizeof(ears));
    now=25;
    assert(aacp_research_cached(5,out,sizeof(out))==16 && dongle_u32(out)==25 && dongle_u32(out+4)==1);
    audio(ears,aacp_cid,sizeof(ears));
    assert(aacp_research_cached(5,out,sizeof(out))==16 && dongle_u32(out)==0 && dongle_u32(out+4)==2);
    uint8_t oversized[33]={4,0,4,0,6,0,0,1};
    audio(oversized,aacp_cid,sizeof(oversized));
    assert(!aacp_research_cached(5,out,sizeof(out)) && reports[4].revision==3);
    audio(ears,aacp_cid,sizeof(ears));
    assert(aacp_research_cached(5,out,sizeof(out))==16 && dongle_u32(out+4)==4);
    aacp_disconnect();
    assert(!aacp_research_cached(5,out,sizeof(out)) && !reports[4].revision);
}
static void keys_report(uint8_t packet[48]) {
    const uint8_t prefix[]={4,0,4,0,0x31,0,2,1,0,16,0};
    memset(packet,0,48); memcpy(packet,prefix,sizeof(prefix));
    for (unsigned i=0;i<16;++i) packet[11+i]=(uint8_t)(i+1);
    packet[27]=4; packet[29]=16;
    for (unsigned i=0;i<16;++i) packet[31+i]=(uint8_t)(i+33);
}
static void test_lid_edges_survive_only_the_same_pair(void) {
    fixture(); ready();
    const uint16_t idle=DONGLE_CAPABILITY_CASE_LID_EVENTS;
    const uint16_t open=idle|DONGLE_CAPABILITY_CASE_LID_OPEN;
    const uint16_t closed=idle|DONGLE_CAPABILITY_CASE_LID_CLOSED;
    uint8_t packet[48], other[6]={7,8,9,10,11,12};
    uint64_t t=UINT32_MAX-10u;
    keys_report(packet); audio(packet,aacp_cid,47);
    assert(!aacp_pair_lid_status(peer,t));
    model_report_for("A3063","9B47");
    assert(aacp_pair_lid_status(peer,t)==idle);
    aacp_disconnect();
    aacp_pair_lid_observe(0x87,t);
    assert(aacp_pair_lid_status(peer,t)==open && !aacp_pair_lid_status(other,t));
    aacp_pair_lid_observe(7,t+1100);
    aacp_pair_lid_observe(15,t+1000); // Delayed close cannot replace a newer opening.
    assert(aacp_pair_lid_status(peer,t+1499)==open && aacp_pair_lid_status(peer,t+1500)==idle);
    aacp_pair_lid_observe(0,t+1600); // Missed close, wrapped opening count.
    assert(aacp_pair_lid_status(peer,t+1600)==(open|DONGLE_CAPABILITY_CASE_LID_OPEN_TOGGLE));
    aacp_pair_lid_observe(0,t+1601);
    assert(aacp_pair_lid_status(peer,t+1601)==(open|DONGLE_CAPABILITY_CASE_LID_OPEN_TOGGLE));
    aacp_pair_lid_observe(1,t+1602); // A second distinct opening while the last pulse is high.
    assert(aacp_pair_lid_status(peer,t+1602)==open);
    ready(); audio(packet,aacp_cid,47);
    assert(aacp_pair_lid_status(peer,t+1603)==open);
    aacp_pair_lid_observe(8,t+1700);
    aacp_pair_lid_observe(9,t+2100);
    assert(aacp_pair_lid_status(peer,t+2100)==closed && aacp_pair_lid_status(peer,t+3200)==idle);
    aacp_pair_lid_observe(1,t+3201);
    aacp_pair_lid_observe(1,t+33201);
    assert(aacp_pair_lid_status(peer,t+33201)==open);
    packet[11]^=1; audio(packet,aacp_cid,47);
    assert(aacp_pair_lid_status(peer,t+33201)==idle);
    aacp_pair_lid_observe(9,t+33202);
    audio(packet,aacp_cid,46);
    assert(!aacp_pair_lid_status(peer,t+33203));
    audio(packet,aacp_cid,47);
    assert(aacp_pair_lid_status(peer,t+33203)==idle);
    aacp_pair_lid_observe(2,t+33204);
    model_report_for("A2084","6A326");
    assert(!aacp_pair_lid_status(peer,t+33205));
    model_report_for("A3064","9B47");
    assert(aacp_pair_lid_status(peer,t+33205)==idle);
    aacp_connect(other);
    assert(!aacp_pair_lid_status(peer,t+33206) && !aacp_pair_lid_status(other,t+33206));
}
static void test_pair_keys_and_receive_buffer_policy(void) {
    fixture(); ready();
    uint8_t address[6], key[16], packet[48];
    assert(!aacp_pair_irk(address,key)); keys_report(packet);
    audio(packet,aacp_cid,47);
    assert(aacp_pair_irk(address,key) && memcmp(address,peer,6)==0 && memcmp(key,packet+11,16)==0);
    assert(!aacp_pair_case_key(address,key));
    model_report_for("A3063","9A348");
    assert(aacp_pair_case_key(address,key) && !memcmp(key,packet+31,16));
    assert(!aacp_pair_case_key(NULL,key) && !aacp_pair_case_key(address,NULL));
    aacp_disconnect(); assert(aacp_pair_case_key(address,key));
    ready(); model_report_for("A2084","6A326");
    assert(!aacp_pair_case_key(address,key));
    model_report_for("A3064","9A348");
    assert(aacp_pair_case_key(address,key));
    uint8_t invalid_model_header[]={4,0,4,0,0x1d,1};
    audio(invalid_model_header,aacp_cid,sizeof(invalid_model_header));
    assert(!aacp_pair_case_key(address,key));
    model_report_for("A3063","9A348");
    assert(aacp_pair_case_key(address,key));
    assert(!aacp_pair_irk(NULL,key) && !aacp_pair_irk(address,NULL));
    aacp_disconnect(); assert(aacp_pair_irk(address,key));
    ready(); assert(aacp_pair_irk(address,key));
    for (unsigned n=6;n<47;++n) {
        keys_report(packet); audio(packet,aacp_cid,47);
        audio(packet,aacp_cid,n); assert(!aacp_pair_irk(address,key) && !aacp_pair_case_key(address,key));
    }
    const unsigned corrupt[]={5,6,7,8,9,10,27,28,29,30};
    for (unsigned i=0;i<sizeof(corrupt)/sizeof(*corrupt);++i) {
        keys_report(packet); audio(packet,aacp_cid,47);
        packet[corrupt[i]]^=0xff; audio(packet,aacp_cid,47);
        assert(!aacp_pair_irk(address,key));
    }
    keys_report(packet); packet[27]=1; audio(packet,aacp_cid,47); assert(!aacp_pair_irk(address,key));
    keys_report(packet); memset(packet+31,0,16); audio(packet,aacp_cid,47); assert(!aacp_pair_irk(address,key));
    keys_report(packet); memset(packet+11,0,16); audio(packet,aacp_cid,47); assert(!aacp_pair_irk(address,key));
    keys_report(packet); audio(packet,aacp_cid,48); assert(!aacp_pair_irk(address,key));
    keys_report(packet);
    uint8_t first[20]; memcpy(first,packet+7,20); memcpy(packet+7,packet+27,20); memcpy(packet+27,first,20);
    audio(packet,aacp_cid,47); assert(aacp_pair_irk(address,key) && memcmp(key,packet+31,16)==0);
    bd_addr_t next={7,8,9,10,11,12}; aacp_connect(next);
    assert(!aacp_pair_irk(address,key) && !aacp_pair_case_key(address,key));
    fixture(); ready();
    assert(!aacp_model_game_supported() && aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS)==DONGLE_UNSUPPORTED);
    model_report_for("A3063","9A348"); assert(aacp_model_game_supported());
    assert(aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS + 1)==DONGLE_MALFORMED);
    assert(aacp_receive_buffer(0)==DONGLE_MALFORMED && aacp_receive_buffer(0x10f)==DONGLE_MALFORMED);
    uint32_t serial=aacp_receive_buffer_serial();
    assert(aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS)==DONGLE_ACCEPTED && aacp_receive_buffer_serial()==serial);
    assert(dongle_u32(receive_buffer_tx+AACP_CONTROL_COMMAND_OFFSET_VALUE)==PLAYBACK_GAME_DEFAULT_MS);
    assert(aacp_receive_buffer(150)==DONGLE_BUSY);
    drain(); assert(aacp_receive_buffer_serial()!=serial && aacp_receive_buffer_last()==PLAYBACK_GAME_DEFAULT_MS);
    assert(buffer_send_callbacks==1);
    assert(aacp_refresh_normal_buffer()==DONGLE_STALE && !aacp_tx_count);
    usb_capture_wanted=true;
    assert(aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS)==DONGLE_BUSY && aacp_receive_buffer(150)==DONGLE_ACCEPTED);
    drain(); assert(aacp_receive_buffer_last()==150 && buffer_send_callbacks==2);
    usb_capture_wanted=false;
    refresh_current=false;
    assert(aacp_refresh_normal_buffer()==DONGLE_ACCEPTED);
    assert(aacp_tx_count==1);
    drain(); assert(buffer_send_callbacks==2); // route changed before the grant
    refresh_current=true;
    serial=aacp_receive_buffer_serial();
    assert(aacp_tx_enqueue(aacp_request_capabilities,sizeof(aacp_request_capabilities)));
    assert(aacp_refresh_normal_buffer()==DONGLE_BUSY && aacp_tx_count==1);
    drain(); assert(aacp_receive_buffer_serial()==serial && buffer_send_callbacks==2);
    assert(aacp_refresh_normal_buffer()==DONGLE_ACCEPTED && aacp_tx_count==1);
    assert(aacp_receive_buffer_serial()==serial && aacp_refresh_normal_buffer()==DONGLE_BUSY);
    drain(); assert(buffer_send_callbacks==3 && aacp_receive_buffer_last()==150);
    assert(aacp_receive_buffer_serial()!=serial);
    assert(aacp_refresh_normal_buffer()==DONGLE_ACCEPTED); // a real request preempts the unsent refresh
    for (unsigned ms=15;ms<=60;ms*=2) {
        assert(aacp_receive_buffer(ms)==DONGLE_ACCEPTED);
        assert(dongle_u32(receive_buffer_tx+AACP_CONTROL_COMMAND_OFFSET_VALUE)==ms);
        drain(); assert(aacp_receive_buffer_last()==ms);
    }
    assert(buffer_send_callbacks==6);
    refresh_current=false;
}

static void test_game_buffer_rechecks_route_before_send(void) {
    for(unsigned route=0;route<4;++route) {
        fixture();ready();model_report_for("A3063","9B47");
        unsigned before=sends;
        uint32_t serial=aacp_receive_buffer_serial();
        assert(aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS)==DONGLE_ACCEPTED);
        send_result=1;event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);send_result=0;
        if(route==0)usb_capture_wanted=true;
        if(route==1)call_capture_wanted=true;
        if(route==2)aacp_mic_remote_active=true;
        if(route==3)routing_authority(false);
        assert(aacp_tx_enqueue(aacp_mic_stop_bytes,sizeof(aacp_mic_stop_bytes)));
        drain();
        assert(sends==before+1 && stops==1 && !buffer_send_callbacks && aacp_receive_buffer_serial()==serial);
        assert(aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS)==DONGLE_BUSY);
        if(route==3)assert(aacp_receive_buffer(150)==DONGLE_BUSY);
        else {
            assert(aacp_receive_buffer(150)==DONGLE_ACCEPTED);drain();
            assert(aacp_receive_buffer_last()==150 && buffer_send_callbacks==1);
        }
    }
}

static void test_microphone_consumer_ownership(void) {
    fixture();ready();
    int16_t pcm[8];
    call_capture_wanted=true;
    assert(aacp_mic_update_owner(false) && aacp_mic_requested());
    pcm_available=8;pcm_irq=true;
    assert(aacp_mic_call_read(pcm,4)==4 && pcm_reads==1 && !pcm_reading);
    assert(aacp_mic_usb_read(pcm,4)==0 && pcm_available==4);
    aacp_mic_call_changed();assert(!pcm_available && atomic_load(&mic_owner)==AACP_MIC_NONE);
    assert(aacp_mic_update_owner(false)); // A coalesced call end/start must claim fresh PCM.
    usb_capture_wanted=true;
    assert(!aacp_mic_call_read(pcm,4)); // Immediate USB priority precedes main-loop claim.
    assert(aacp_mic_update_owner(false) && !pcm_available);
    pcm_available=8;
    assert(aacp_mic_usb_read(pcm,4)==4 && !aacp_mic_call_read(pcm,4));
    aacp_mic_call_changed();assert(pcm_available==4 && atomic_load(&mic_owner)==AACP_MIC_USB);
    pcm_switch_owner=true;
    assert(!aacp_mic_usb_read(pcm,4) && !pcm_available); // Claim changed during the IRQ read.
    pcm_available=8;pcm_irq=pcm_switch_owner=true;
    assert(!aacp_mic_call_read(pcm,4) && !pcm_available); // IRQ plus call-to-USB handoff.
    assert(atomic_load(&mic_owner)==AACP_MIC_USB);
    pcm_available=8;
    assert(aacp_mic_update_owner(true) && !pcm_available); // Coalesced USB close/open.
    usb_capture_wanted=call_capture_wanted=false;
    assert(aacp_mic_update_owner(false) && !aacp_mic_requested());
    pcm_available=8;
    assert(!aacp_mic_usb_read(pcm,4) && !aacp_mic_call_read(pcm,4));
}

static void test_call_capture_wire_flow(void) {
    fixture();ready();call_capture_wanted=true;
    assert(aacp_mic_update_owner(false));
    aacp_mic_start();drain();
    assert(!usb_capture_wanted && starts==1 && aacp_mic_active());
    uint8_t packet[64]={4,0,4,0,0x58,0,1,0};
    packet[26]=2;packet[27]=0x11;packet[28]=0x22;
    assert(audio(packet,aacp_cid,29)==1);
    call_capture_wanted=false;aacp_mic_call_changed();aacp_mic_update_owner(false);
    aacp_poll();drain();
    assert(stops==1 && audio(packet,aacp_cid,29)==1);
    assert(!aacp_mic_call_read((int16_t[8]){0},8));
}

#define USB_MIC_SAMPLE_RATE 64000
#define TU_ARRAY_SIZE(a) (sizeof(a)/sizeof(*(a)))
static int16_t usb_host_pcm[64];
static unsigned usb_mic_frames;
bool usb_audio_available(void) {return true;}
typedef struct { uint16_t remaining; } tu_fifo_t;
static tu_fifo_t *tud_audio_get_ep_in_ff(void) {
    static tu_fifo_t fifo = {sizeof(usb_host_pcm)};
    return &fifo;
}
static uint16_t tu_fifo_remaining(tu_fifo_t *fifo) { return fifo->remaining; }
static uint16_t tud_audio_write(const void *pcm,uint16_t bytes) {
    assert(bytes==sizeof(usb_host_pcm));memcpy(usb_host_pcm,pcm,bytes);++usb_mic_frames;return bytes;
}
#include "uac_mic_callback.inc"

static void test_usb_duplex_native_cadence(void) {
    fixture();ready();usb_playback_wanted=call_capture_wanted=true;
    assert(!aacp_mic_requested()); // A competing Bluetooth request cannot claim USB playback.
    usb_capture_wanted=true;assert(aacp_mic_update_owner(false));aacp_mic_start();drain();
    assert(starts==1 && atomic_load(&mic_owner)==AACP_MIC_USB);
    uint8_t packet[50]={4,0,4,0,0x58,0,1,0};
    for(unsigned pos=26;pos<sizeof(packet);pos+=7) {
        packet[pos]=2;packet[pos+1]=0x11;packet[pos+2]=0x22;
    }
    usb_native_stream=true;
    usb_mic_frames=0;
    for(now=0;now<1000;++now) {
        // The wire capture delivers four 480-sample AUs in each 30 ms SDU.
        if(now%30u==0)audio(packet,aacp_cid,sizeof(packet));
        assert(tud_audio_tx_done_pre_load_cb(0,2,0x82,1));
        for(unsigned i=0;i<64;++i)assert(usb_host_pcm[i]==1234);
        assert(pcm_available<4*480 && usb_playback_wanted && !phone_call_mic_requested());
    }
    assert(decoded==34*4 && usb_mic_frames==1000 && atomic_load(&mic_owner)==AACP_MIC_USB);
    // Close and reopen the mic before the main loop consumes either request.
    usb_capture_epoch+=4;
    aacp_mic_pcm_reset();
    audio(packet,aacp_cid,sizeof(packet)); // Late audio from the previous capture.
    assert(tud_audio_tx_done_pre_load_cb(0,2,0x82,1));
    for(unsigned i=0;i<64;++i)assert(!usb_host_pcm[i]);
    usb_capture_wanted=false;assert(aacp_mic_update_owner(false));drain();quiet_after_stop();
    assert(usb_playback_wanted && !aacp_mic_active() && playback_repairs==1);
    assert(!aacp_mic_call_read((int16_t[64]){0},64));
}
static void test_usb_duplex_headroom_scope(void) {
    uint8_t packet[29]={4,0,4,0,0x58,0,1,0};
    packet[26]=2;
    fixture();ready();model_report_for("A3063","9A348");
    assert(aacp_receive_buffer(PLAYBACK_GAME_DEFAULT_MS)==DONGLE_ACCEPTED);drain();
    usb_capture_wanted=true;assert(aacp_mic_update_owner(false));aacp_mic_start();drain();
    assert(!aacp_mic_usb_receiving());
    audio(packet,aacp_cid,sizeof(packet));
    assert(!aacp_mic_usb_receiving());
    assert(aacp_receive_buffer(150)==DONGLE_ACCEPTED);drain();
    complete_on_submit=false;audio(packet,aacp_cid,sizeof(packet));
    assert(!aacp_mic_usb_receiving()); // USB open and compressed arrival alone do not qualify.
    complete_on_submit=true;audio(packet,aacp_cid,sizeof(packet));
    assert(aacp_mic_usb_receiving());
    now+=149;assert(aacp_mic_usb_receiving());
    ++now;assert(!aacp_mic_usb_receiving());
    audio(packet,aacp_cid,sizeof(packet));assert(aacp_mic_usb_receiving());
    atomic_store(&audio_authority,false);assert(!aacp_mic_usb_receiving());
    atomic_store(&audio_authority,true);
    usb_capture_epoch+=4;
    assert(!aacp_mic_usb_receiving());
    assert(aacp_mic_update_owner(true) && !aacp_mic_usb_receiving());
    usb_capture_wanted=false;
    assert(!aacp_mic_usb_receiving());
    uint32_t previous_receipt=aacp_receive_buffer_serial();
    aacp_disconnect();
    assert(!aacp_mic_usb_receiving() && !aacp_receive_buffer_last());
    assert(aacp_receive_buffer_serial()==previous_receipt);
    ready();usb_capture_wanted=true;
    aacp_mic_update_owner(false);aacp_mic_start();drain();
    audio(packet,aacp_cid,sizeof(packet));
    assert(!aacp_mic_usb_receiving()); // A new connection has not sent the normal target yet.
}

static void route_owned(bool owned) {
    uint8_t packet[]={4,0,4,0,9,0,6,(uint8_t)owned,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,sizeof(packet));
}
static void route_devices(bool include_other) {
    uint8_t packet[25]={4,0,4,0,0x2e,0,0,0,include_other?2:1};
    memcpy(packet+9,local_host,6);
    if(include_other)memcpy(packet+17,"\x14\x15\x16\x17\x18\x19",6);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,include_other?25:17);
}
static void route_steps(void) {for(unsigned i=0;i<8;++i){aacp_poll();drain();}}
static void pc_play_for(uint32_t elapsed) {now+=elapsed;program_stamp=now+1;route_steps();}
static void route_source(const uint8_t source[6],uint8_t type) {
    uint8_t packet[]={4,0,4,0,0x0e,0,0,0,0,0,0,0,type};
    if(source)for(unsigned i=0;i<6;++i)packet[6+i]=source[5-i];
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,sizeof(packet));
}
static void standby_subscription_fixture(void) {
    fixture(); connect_open(); drain(); service_response(aacp_cid,3);
    assert(aacp_control_ready() && !aacp_audio_owned());
    standby_watch=true; route_steps(); now+=299; route_steps(); assert(!source_read.subscribed);
    ++now;route_steps();assert(source_read.subscribed && !source_read.count);
}
static void cold_read_fixture(void) {
    standby_subscription_fixture();
    now+=SOURCE_REPLY_MS;program_stamp=now+1;route_steps();
    assert(source_read.count==1 && source_read.awaiting && !route_claims);
    assert(sizeof(aacp_request_source)==6 && !memcmp(aacp_request_source,(uint8_t[]){4,0,4,0,13,0},6));
}
static void test_solicited_source_snapshot_and_topology(void) {
    const uint8_t phone[]={20,21,22,23,24,25}, wrong[]={30,31,32,33,34,35};
    uint8_t list[17]={4,0,4,0,0x2e,0,0,0,1};
    memcpy(list+9,phone,6);
    standby_subscription_fixture();now+=18;route_source(local_host,0);now+=2;route_devices(true);
    now++;program_stamp=now+1;route_steps();
    assert(routing.remote==REMOTE_UNKNOWN && source_read.count==0 && !route_claims);
    assert(!aacp_other_host_audio_active());
    standby_subscription_fixture();now+=18;route_source(phone,2);now+=2;route_devices(true);
    assert(routing.remote==REMOTE_ACTIVE && !route_claims);
    assert(aacp_other_host_audio_active());
    now+=SOURCE_REPLY_MS;route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS);
    assert(route_claims==1 && !source_read.count); // Ordinary notification release works without polling.
    assert(!aacp_other_host_audio_active());
    for (unsigned first=0;first<2;++first) {
        cold_read_fixture();
        if(first) aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
        now+=58; route_source(phone,0); now+=4;
        if(!first) aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
        assert(routing.remote==REMOTE_IDLE && !routing.pending && !route_claims);
        pc_play_for(AUTO_IDLE_SETTLE_MS);
        assert(route_claims==1 && routing.automatic_returns==1 && !aacp_audio_owned());
    }
    for (unsigned n=0;n<6;++n) {
        cold_read_fixture();
        if(n==0)route_source(NULL,0);
        if(n==1)route_source(local_host,0);
        if(n==2)route_source(wrong,0);
        if(n>=3)route_source(phone,0);
        if(n==3)now+=SOURCE_REPLY_MS;
        if(n==4){aacp_disconnect();connect_open();drain();service_response(aacp_cid,3);}
        if(n==5)route_source(phone,1); // A newer call wins before the list arrives.
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
        if(n==5)route_source(phone,0); // Delayed response within the old read window cannot end this call.
        pc_play_for(AUTO_IDLE_SETTLE_MS);
        assert(!route_claims && !routing.pending && (n!=5 || foreign_call));
    }
    cold_read_fixture();
    now+=12000;route_steps();assert(source_read.count==1); // Paused PC sends no periodic requests.
    program_stamp=now+1;route_steps();assert(source_read.count==2 && !route_claims);
    now+=39;route_source(phone,2);now+=4;route_devices(true);
    assert(routing.remote==REMOTE_ACTIVE && !route_claims);
    ++now;route_source(NULL,0);assert(routing.remote==REMOTE_ACTIVE);
    now+=SOURCE_REPLY_MS;route_source(NULL,0);assert(routing.remote==REMOTE_IDLE);
    pc_play_for(AUTO_IDLE_SETTLE_MS);assert(route_claims==1);
    route_owned(true);route_steps();assert(aacp_audio_owned());
    now+=SOURCE_REFRESH_MS;program_stamp=now+1;route_steps();assert(source_read.count==2);
    cold_read_fixture(); now+=SOURCE_REFRESH_MS;program_stamp=now+1;aacp_poll();
    assert(source_read.queued);standby_watch=false;program_stamp=0;drain();
    assert(source_read.count==1 && !source_read.queued); // Release/pause before actual transmission.
}
static void test_cold_bud_idle(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    for (unsigned interrupt=0;interrupt<18;++interrupt) {
        cold_read_fixture();route_devices(true);route_source(local_host,0);
        for (unsigned i=0;i<=20;++i) {
            now+=200;program_stamp=now+1;
            if (interrupt==3 && i==18) program_stamp=0;
            if (interrupt==10 && i<20) continue; // A single observation cannot qualify.
            if (interrupt==11 && i>=8 && i<=16) continue; // Receiver lost several advertisements.
            uint8_t activity=4;
            if (interrupt==4 && i==16) activity=7; // Late ringing after provisional idle.
            if (interrupt==5) activity=5;
            if (interrupt==6) activity=6;
            if (interrupt==7) activity=9;
            if (interrupt==8) activity=0xff;
            aacp_bud_activity(activity,interrupt==9 ? 0x44 : 0x2a);
            if (i!=20) route_steps();
        }
        assert(!route_claims && !route_media && !route_hijacks);
        if (interrupt==13) { now+=BUD_FRESH_MS+1;program_stamp=now+1; }
        // Ask for a new source snapshot, after the pre-intent response expired.
        route_steps();assert(source_read.awaiting);
        route_source(local_host,0);aacp_poll();
        if (interrupt==1) route_source(phone,1);
        if (interrupt==2) aacp_bud_activity(5,0x2a);
        if (interrupt==12) scan_observing=false;
        if (interrupt==14) route_devices(false);
        if (interrupt==15) { now+=BUD_FRESH_MS+1;program_stamp=now+1; }
        if (interrupt==16) aacp_media_disconnected();
        drain();route_steps();scan_observing=true;
        bool sent=interrupt==0 || interrupt==3 || interrupt==17; // A brief PC gap does not erase peer-idle evidence.
        assert(route_claims==sent && !route_media && !route_hijacks);
        if (sent) {
            pc_play_for(300);assert(routing.stage==3 && !route_hijacks && !route_media && !aacp_audio_owned());
            if (interrupt==17) {
                pc_play_for(SOURCE_REPLY_MS);route_owned(true);route_steps();
                assert(!routing.pending && !aacp_audio_owned());
            } else { route_owned(true);route_steps();assert(aacp_audio_owned() && routing.automatic_returns==1); }
        }
    }
}

static void test_two_host_bud_idle(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    enum { WAIT, CLAIM, CALL_BEFORE_SEND, WEAR_BEFORE_SEND };
    const struct { uint8_t first,wear,last,last_wear;bool scan;unsigned outcome; } examples[]={
        {8,0x0b,8,0x0b,true,CLAIM}, {8,0x2b,8,0x2b,true,CLAIM},
        {8,0x0b,8,0x0b,true,CALL_BEFORE_SEND}, {8,0x2b,8,0x2b,true,WEAR_BEFORE_SEND},
        {8,0x2a,8,0x2a,false,WAIT}, {8,0x15,8,0x15,false,WAIT},
        {10,0x0b,10,0x0b,false,WAIT}, {11,0x2b,11,0x2b,false,WAIT},
        {4,0x0b,8,0x0b,true,WAIT}, {8,0x0b,4,0x0b,true,WAIT},
        {8,0x0b,8,0x2b,true,WAIT},
    };
    for (unsigned e=0;e<sizeof(examples)/sizeof(examples[0]);++e) {
        cold_read_fixture();route_devices(true);route_source(local_host,0);
        for (unsigned i=0;i<=20;++i) {
            now+=200;program_stamp=now+1;
            aacp_bud_activity(i<10 ? examples[e].first : examples[e].last,
                              i<10 ? examples[e].wear : examples[e].last_wear);
            route_steps();
            if (!i) assert(cold_scan==examples[e].scan);
        }
        assert(source_read.awaiting && !route_claims);
        route_source(local_host,0);aacp_poll();
        assert(routing.pending==(examples[e].outcome!=WAIT));
        if (routing.pending) {
            assert(!cold_scan);
            if (examples[e].outcome==CALL_BEFORE_SEND) route_source(phone,1);
            if (examples[e].outcome==WEAR_BEFORE_SEND) aacp_bud_activity(8,0x0b);
        }
        drain();route_steps();
        if (examples[e].outcome==CLAIM) {
            assert(route_claims==1 && !aacp_audio_owned());
            route_owned(true);route_steps();
            assert(aacp_audio_owned());
        } else assert(!routing.pending && !route_claims);
        assert(!route_hijacks && !route_media);
    }
}

static void test_cold_scan_expires_without_another_advertisement(void) {
    standby_subscription_fixture();route_devices(true);
    uint32_t started=now;
    aacp_bud_activity(8,0x0b);pc_play_for(0);
    assert(cold_scan && bud_activity.pc_since==started);
    pc_play_for(SOURCE_REPLY_MS);
    assert(source_read.awaiting);
    route_source(local_host,0);
    pc_play_for(BUD_GAP_MS-SOURCE_REPLY_MS);
    assert(cold_scan && bud_activity.collecting && bud_activity.local_none);
    pc_play_for(1);
    assert(!cold_scan && !bud_activity.collecting && !route_claims);
    assert(bud_activity.pc_active && bud_activity.pc_since==started);
    assert(bud_activity.local_none && now-bud_activity.none_at<SOURCE_REPLY_MS);
    aacp_bud_activity(8,0x0b);route_steps();
    assert(cold_scan && bud_activity.first==now && !route_claims);

    // A pre-Play sample can age out across wrap without a new report.
    standby_subscription_fixture();route_devices(true);
    now=UINT32_MAX-900u;
    aacp_bud_activity(8,0x0b);route_steps();
    assert(bud_activity.collecting && !cold_scan);
    pc_play_for(BUD_GAP_MS+1);
    assert(!cold_scan && !bud_activity.collecting);
    for (unsigned i=0;i<40;++i) {
        pc_play_for(500);
        assert(!cold_scan && !route_claims);
    }
}

static void test_cold_idle_through_pc_quiet(void) {
    cold_read_fixture();program_stamp=0;route_devices(true);
    for (unsigned i=0;i<26;++i) {
        now+=200;aacp_bud_activity(8,0x0b);route_steps();
        assert(!cold_scan && !route_claims);
    }
    assert(bud_activity.collecting && !bud_activity.pc_active);
    // An idle history before Play cannot grant immediate ownership. The PC then
    // plays speech with a 400 ms gap while the advertised state remains steady.
    for (unsigned i=0;i<21;++i) {
        now+=200;
        program_stamp=(i==9 || i==10 || i==20)?0:now+1;
        aacp_bud_activity(8,0x0b);route_steps();
        if (source_read.awaiting) route_source(local_host,0);
        assert(!route_claims && cold_scan==(program_stamp!=0));
    }
    // Four seconds have elapsed, but the most recent PCM is quiet.
    assert(!cold_proven(now) && bud_activity.collecting);
    now+=200;program_stamp=now+1;aacp_bud_activity(8,0x0b);route_steps();
    if (source_read.awaiting) route_source(local_host,0);
    route_steps();
    assert(route_claims==1 && !route_media && !route_hijacks);

    cold_read_fixture();route_devices(true);
    for (unsigned i=0;i<20;++i) {
        now+=200;program_stamp=now+1;aacp_bud_activity(8,0x0b);route_steps();
    }
    // A real pause expires the PC intent even while the independent, continuous
    // earbud history grows. Fresh PC audio must start its own four-second clock.
    program_stamp=0;
    for (unsigned i=0;i<6;++i) {
        now+=200;aacp_bud_activity(8,0x0b);route_steps();
    }
    assert(!bud_activity.pc_active && bud_activity.collecting && !cold_scan);
    for (unsigned i=0;i<20;++i) {
        now+=200;program_stamp=now+1;aacp_bud_activity(8,0x0b);route_steps();
        if (source_read.awaiting) route_source(local_host,0);
        assert(!route_claims && !cold_proven(now));
    }
    assert(bud_activity.gap_ms==200);
}

static void test_automatic_multipoint(void) {
    const uint8_t phone[6]={20,21,22,23,24,25}, unknown[6]={40,41,42,43,44,45};
    fixture();ready();route_devices(true);route_source(phone,2);route_source(NULL,0);
    pc_play_for(161);assert(!route_claims);route_source(phone,2);pc_play_for(600);
    assert(!route_claims && routing.remote==REMOTE_ACTIVE); // Lock sound during the first quiet interval.
    route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS);assert(route_claims==1 && !route_hijacks && !route_media);
    assert(!handoff_completions);
    pc_play_for(83);route_owned(true);route_steps();assert(aacp_audio_owned() && !route_hijacks && !route_media);
    assert(handoff_completions==1);
    pc_play_for(78);route_source(phone,2);assert(!aacp_audio_owned() && !routing.pending);
    route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS);assert(route_claims==2 && !route_hijacks && !route_media);
    route_owned(true);route_steps();assert(aacp_audio_owned() && routing.automatic_returns==2);
    assert(handoff_completions==2);
    fixture();ready();route_devices(true);route_source(phone,2);route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS);
    pc_play_for(249);assert(route_claims==1 && !route_media && !route_hijacks);
    pc_play_for(1);assert(route_media==1 && route_hijacks==1 && routing.stage==3); // Bounded fallback.
    for (unsigned end=0;end<4;++end) {
        fixture();ready();route_devices(true);
        route_source(phone,end==3?1:2);assert(!aacp_audio_owned() && aacp_secure_control_peer(peer));
        now=100;program_stamp=now+1;route_steps();
        assert(!route_claims); // Playing PC cannot take over a busy phone, including a call.
        ++now;
        if (end==2) route_devices(false);
        else route_source(end==1?phone:NULL,0);
        assert(aacp_secure_control_peer(peer));
        route_steps();assert(!route_claims); // Last packet predates remote release.
        if (end==1) now+=10000; // PC was paused, then starts a new track on the existing connection.
        pc_play_for(AUTO_IDLE_SETTLE_MS);assert(route_claims==1);
        route_owned(true);route_steps();assert(aacp_audio_owned() && !routing.pending && routing.automatic_returns==1);
        route_source(NULL,0);route_steps();assert(route_claims==1);
    }
    for(unsigned interrupt=0;interrupt<5;++interrupt) {
        fixture();ready();route_devices(true);route_source(phone,2);route_source(NULL,0);
        now+=AUTO_IDLE_SETTLE_MS;program_stamp=now+1;aacp_poll();assert(routing.queued);
        if (interrupt==0) route_source(phone,2);
        if (interrupt==1) route_source(phone,1);
        if (interrupt==2) { now+=150; aacp_poll(); }
        if (interrupt==3) aacp_routing_override();
        if (interrupt==4) aacp_media_disconnected();
        drain();route_steps();assert(!route_claims && !routing.pending && !aacp_audio_owned());
    }
    fixture();ready();route_owned(false);route_devices(true);route_source(NULL,0);
    ++now;program_stamp=now+1;route_steps();assert(!route_claims && aacp_secure_control_peer(peer));
    route_source(unknown,2);route_source(NULL,0);++now;program_stamp=now+1;route_steps();assert(!route_claims);
    route_source(phone,2);route_source(unknown,0);++now;program_stamp=now+1;route_steps();assert(!route_claims);
    route_source(phone,1);route_source(local_host,0);route_source(unknown,0);
    ++now;program_stamp=now+1;route_steps();assert(!route_claims && foreign_call && aacp_secure_control_peer(peer));
    uint8_t hijack[144];unsigned length=aacp_route_build(hijack,sizeof(hijack),AACP_ROUTE_HIJACK,local_host,phone);
    assert(length);hijack[4]=0x11;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,hijack,(uint16_t)length);
    assert(routing.remote==REMOTE_HANDOFF);
    route_source(NULL,0);++now;program_stamp=now+1;route_steps();assert(!route_claims);
    aacp_channel_failed();ready();route_devices(true);route_source(NULL,0);
    ++now;program_stamp=now+1;route_steps();assert(!route_claims);
}

static void test_late_automatic_grant_skips_unsent_fallback(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    for (unsigned stage=1;stage<=2;++stage) {
        fixture();ready();route_devices(true);route_source(phone,2);route_source(NULL,0);
        pc_play_for(AUTO_IDLE_SETTLE_MS);
        now+=250;program_stamp=now+1;aacp_poll();
        if (stage==2) { drain();aacp_poll(); }
        assert(routing.stage==stage && routing.queued && route_claims==1);
        if (stage==1) route_owned(true);
        else route_source(local_host,2);
        drain();route_steps();
        assert(!route_hijacks && route_media==stage-1);
        assert(!routing.pending && aacp_audio_owned() && handoff_completions==1);
    }
}

static void test_peer_idle_cannot_end_an_unlisted_stream(void) {
    const uint8_t old[]={20,21,22,23,24,25}, phone[]={30,31,32,33,34,35};
    uint8_t list[25]={4,0,4,0,0x2e,0,0,0,2};
    memcpy(list+9,local_host,6);memcpy(list+17,phone,6);
    for (unsigned polled=0;polled<2;++polled) {
        fixture();ready();route_devices(true);route_source(phone,2);
        if (polled) {
            standby_watch=true;route_steps();pc_play_for(300);pc_play_for(SOURCE_REPLY_MS);
            assert(source_read.count==1 && source_read.awaiting);
        }
        route_source(old,0);pc_play_for(AUTO_IDLE_SETTLE_MS);
        assert(!route_claims && !routing.pending && aacp_other_host_audio_active());
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
        assert(routing.remote==REMOTE_ACTIVE);
        route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS);
        assert(route_claims==1 && !aacp_audio_owned());
    }
}

static void test_short_sound_after_idle_supersedes_queued_source_read(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    standby_subscription_fixture();route_devices(true);
    now+=SOURCE_REPLY_MS;route_source(phone,2);program_stamp=now+1;aacp_poll();
    assert(source_read.queued);
    route_source(NULL,0);drain();
    assert(!source_read.queued && !source_read.count);
    now+=20;route_source(phone,2);now+=90;route_source(NULL,0);
    pc_play_for(AUTO_IDLE_SETTLE_MS-1);assert(!route_claims);
    pc_play_for(1);assert(route_claims==1 && !aacp_audio_owned());
}

static void test_phone_takeover_after_media_keeps_release_evidence(void) {
    enum { PHONE_HIJACK, PHONE_REVERSE, UNRELATED_MEDIA };
    const uint8_t phone[6]={20,21,22,23,24,25}, unrelated[6]={30,31,32,33,34,35};
    for (unsigned scenario=PHONE_HIJACK;scenario<=UNRELATED_MEDIA;++scenario) {
        fixture();ready();route_devices(true);
        route_source(scenario==UNRELATED_MEDIA ? unrelated : phone,2);
        ++now;
        uint8_t notice[AACP_ROUTE_MAX_PACKET];
        size_t length=aacp_route_build(notice,sizeof(notice),
            scenario==PHONE_REVERSE ? AACP_ROUTE_REVERSE : AACP_ROUTE_HIJACK,local_host,phone);
        assert(length);notice[4]=0x11;
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,notice,(uint16_t)length);
        route_source(local_host,0);pc_play_for(650);
        assert(!aacp_audio_owned() && !route_claims);
        route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS-1);assert(!route_claims);
        pc_play_for(1);
        if (scenario==UNRELATED_MEDIA) { assert(!route_claims && !routing.pending); continue; }
        assert(route_claims==1 && !aacp_audio_owned());
        route_owned(true);route_steps();
        assert(aacp_audio_owned() && handoff_completions==1);
    }
}

static void test_short_phone_sound_return_crosses_tick(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    for (unsigned replay=0;replay<2;++replay) {
        fixture();ready();route_devices(true);
        if (replay) now=1872344u;
        else now=UINT32_MAX-100u-AUTO_IDLE_SETTLE_MS+5u;
        route_source(phone,2);
        if (replay) {
            // Same phone twice, then the global release in the missed PC return.
            now=1872431u;route_source(phone,2);
            now=1875946u;
        } else now+=100;
        route_source(NULL,0);
        assert(routing.remote==REMOTE_IDLE);
        now+=AUTO_IDLE_SETTLE_MS;
        program_stamp=now+1;
        // The AACP poll samples its clock first. A tick inside admission must not
        // turn a new return into a ten-second timeout, including across wrap.
        const uint32_t poll_at=now;
        tick_in_routing=true;
        aacp_poll(); // CAN_SEND deferred past the outer channel timeout check.
        assert(now==poll_at+1 && aacp_control_ready() && aacp_tx_count==1);
        assert(routing.since==poll_at && routing.automatic_returns==1 && routing.pending && routing.queued);
        drain();
        assert(route_claims==1 && routing.stage==1);
        route_owned(true);route_steps();
        assert(!routing.pending && aacp_audio_owned() && handoff_completions==1);
    }
}

static void test_short_sound_across_notification_refresh(void) {
    const uint8_t phone[]={20,21,22,23,24,25},other[]={30,31,32,33,34,35};
    enum { SNAPSHOT, NEWER_MEDIA, NEW_CALL, OTHER_HOST, BUSY_AT_SUBSCRIPTION, NO_MATCH };
    for (unsigned kind=SNAPSHOT;kind<=NO_MATCH;++kind) {
        fixture();ready();route_devices(true);standby_watch=true;
        if (kind==NO_MATCH) route_owned(false);
        else route_source(phone,kind==BUSY_AT_SUBSCRIPTION ? 1 : 2);
        route_steps();pc_play_for(300);
        assert(source_read.subscribed && !source_read.count && source_read.awaiting);
        now+=18;route_source(phone,kind==BUSY_AT_SUBSCRIPTION ? 1 : 2);
        if (kind==NEWER_MEDIA) route_source(phone,2);
        if (kind==NEW_CALL) route_source(phone,1);
        if (kind==OTHER_HOST) route_source(other,2);
        now+=90;route_source(NULL,0);
        pc_play_for(AUTO_IDLE_SETTLE_MS-1);assert(!route_claims);
        pc_play_for(1);
        if (kind==SNAPSHOT) {
            assert(route_claims==1 && !aacp_audio_owned() && !route_media && !route_hijacks);
            route_owned(true);route_steps();
            assert(aacp_audio_owned() && handoff_completions==1);
        } else {
            assert(!route_claims && !routing.pending && !aacp_audio_owned());
            if (kind==NEW_CALL || kind==BUSY_AT_SUBSCRIPTION) assert(foreign_call);
        }
    }
}

static void test_named_media_precedes_host_list(void) {
    const uint8_t phone[]={20,21,22,23,24,25},other[]={30,31,32,33,34,35};
    enum { MEDIA, CALL, OTHER_PHONE, LOCAL_IDLE, NEWER_CALL, NEW_SESSION };
    for (unsigned kind=MEDIA;kind<=NEW_SESSION;++kind) {
        fixture();ready();
        route_source(kind==OTHER_PHONE ? other : phone,kind==CALL ? 1 : 2);
        if (kind==NEW_SESSION) { aacp_disconnect();ready();route_owned(false); }
        ++now;route_devices(true);
        pc_play_for(400);assert(!route_claims && !aacp_audio_owned());
        if (kind==NEWER_CALL) route_source(other,1);
        route_source(kind==LOCAL_IDLE ? local_host : NULL,0);
        pc_play_for(AUTO_IDLE_SETTLE_MS-1);assert(!route_claims);
        pc_play_for(1);
        if (kind==MEDIA || kind==CALL) {
            assert(route_claims==1 && !aacp_audio_owned() && !aacp_other_host_audio_active());
            route_owned(true);route_steps();
            assert(aacp_audio_owned() && handoff_completions==1);
        } else {
            assert(!route_claims && !routing.pending && !aacp_audio_owned());
            if (kind==NEWER_CALL) assert(foreign_call);
        }
    }
}

static void test_pause_soon_after_same_phone_media_snapshot(void) {
    const uint8_t phone[]={20,21,22,23,24,25}, other[]={30,31,32,33,34,35};
    for (unsigned interrupt=0;interrupt<4;++interrupt) {
        standby_subscription_fixture();route_devices(true);route_source(phone,interrupt==3 ? 1 : 2);
        pc_play_for(SOURCE_REPLY_MS);assert(source_read.count==1 && source_read.awaiting);
        now+=62;route_source(phone,interrupt==3 ? 1 : 2); // Same named source as before the poll.
        assert(!source_read.awaiting && source_read.reply_class==SOURCE_PEER);
        now+=38;
        if(interrupt==1)route_source(phone,1);
        if(interrupt==2)route_source(other,2);
        now+=100;route_source(NULL,0); // +200 ms from 0D, well inside its 800 ms window.
        pc_play_for(AUTO_IDLE_SETTLE_MS-1);assert(!route_claims && !routing.pending);
        pc_play_for(1);
        if (!interrupt)assert(route_claims==1 && routing.automatic_returns==1);
        else assert(!route_claims && !routing.pending && !aacp_audio_owned());
        if(interrupt==1 || interrupt==3)assert(foreign_call);
    }
    // A second source event could be a newer phone stream. Ignore an ambiguous
    // late NONE, then accept the next confirmed release from that phone.
    standby_subscription_fixture();route_devices(true);route_source(phone,2);
    pc_play_for(SOURCE_REPLY_MS);
    now+=62;route_source(phone,2);
    now+=83;route_source(phone,2);
    now+=55;route_source(NULL,0);
    pc_play_for(AUTO_IDLE_SETTLE_MS);
    assert(!route_claims && routing.remote==REMOTE_ACTIVE && !routing.pending);
    pc_play_for(SOURCE_REFRESH_MS);
    assert(source_read.count==2 && source_read.awaiting);
    now+=60;route_source(phone,0);
    pc_play_for(AUTO_IDLE_SETTLE_MS);
    assert(route_claims==1 && routing.automatic_returns==1);
}

static void test_cold_link_attaches_without_claiming_the_only_listed_phone(void) {
    const uint8_t phone[]={20,21,22,23,24,25}, replacement[]={30,31,32,33,34,35};
    uint8_t list[17]={4,0,4,0,0x2e,0,0,0,1};
    for (unsigned call=0;call<2;call++) {
        fixture();
        assert(!aacp_secure_control_peer(peer));aacp_connect(peer);
        fire(&aacp_connect_timer);opened(aacp_cid,0,peer);drain();control(aacp_cid);
        fixture_security=0;assert(!aacp_secure_control_peer(peer));fixture_security=LEVEL_2;
        route_owned(false);memcpy(list+9,phone,6);
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
        assert(routing.topology==TOPO_FOREIGN_ONLY && !routing.pending && !route_claims);
        assert(aacp_secure_control_peer(peer));
        route_source(phone,0);route_source(NULL,0);++now;program_stamp=now+1;route_steps();
        assert(!route_claims && routing.remote==REMOTE_UNKNOWN); // A single-host snapshot alone cannot prove an end.
        route_source(phone,call?1:2);++now;program_stamp=now+1;route_steps();
        assert(!route_claims && !aacp_audio_owned() && aacp_secure_control_peer(peer));
        if (call) {
            memcpy(list+9,replacement,6);aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
            route_source(NULL,0);route_source(replacement,0);route_steps();
            assert(foreign_call && !routing.pending && !route_claims);
        } else {
            route_source(NULL,0);now+=200;route_steps();assert(!route_claims);
            pc_play_for(AUTO_IDLE_SETTLE_MS);assert(route_claims==1 && !aacp_audio_owned());
            route_owned(true);route_steps();assert(aacp_audio_owned());
        }
    }
}
static void test_source_none_is_known_without_ownership(void) {
    fixture();atomic_store(&audio_authority,false);connect_open();drain();
    uint8_t anc[]={4,0,4,0,9,0,0x0d,3,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,anc,sizeof(anc));
    assert(aacp_control_ready() && !routing.known && !aacp_audio_owned());
    uint8_t none[]={4,0,4,0,0x0e,0,0,0,0,0,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid+1,none,sizeof(none));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,none,sizeof(none)-1);
    none[5]=1;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,none,sizeof(none));
    assert(!routing.known && !aacp_audio_owned() && !routing.pending);
    unsigned before=sends,changes=ownership_changes,requests=connect_requests;
    route_source(NULL,0);route_devices(true);route_steps();
    assert(routing.known && !aacp_audio_owned() && !routing.pending && !routing.queued);
    assert(sends==before && ownership_changes==changes && connect_requests==requests);
    assert(aacp_takeover_request(peer));route_steps();
    assert(routing.stage==3 && routing.pending && route_claims==1 && !aacp_audio_owned());
    route_owned(true);aacp_poll();assert(aacp_audio_owned());
    assert(!handoff_completions);

    const uint8_t phone[6]={20,21,22,23,24,25};
    route_source(phone,2);assert(!aacp_audio_owned());
    assert(aacp_takeover_request(peer));route_steps();
    assert(!handoff_completions);route_owned(true);route_steps();
    assert(handoff_completions==1 && aacp_audio_owned());

    fixture();ready();before=sends;changes=ownership_changes;
    route_source(NULL,0);route_steps();
    assert(routing.known && aacp_audio_owned() && !routing.pending && sends==before && ownership_changes==changes);

    fixture();ready();route_source(phone,1);changes=ownership_changes;before=sends;
    route_source(NULL,0);route_steps();
    assert(routing.known && !foreign_call && routing.relinquished && !aacp_audio_owned() && !routing.pending);
    assert(sends==before && ownership_changes==changes);
    assert(aacp_takeover_request(peer)); // A fresh explicit request is allowed after the call ends.
}
static void test_update_protects_named_media_before_first_device_list(void) {
    const uint8_t phone[6]={20,21,22,23,24,25}, other[6]={30,31,32,33,34,35}, invalid[6]={255,255,255,255,255,255};
    fixture();ready();
    route_source(NULL,2);route_source(invalid,2);
    assert(!aacp_other_host_audio_active());
    route_source(phone,2);
    assert(!routing_peer_listed() && routing.remote==REMOTE_UNKNOWN && aacp_other_host_audio_active());
    route_source(NULL,0);route_source(other,0);route_source(invalid,0);
    assert(aacp_other_host_audio_active());
    route_source(phone,0);assert(!aacp_other_host_audio_active());
    route_source(phone,2);route_source(other,2);route_source(phone,0);
    assert(aacp_other_host_audio_active());
    route_source(local_host,2);assert(!aacp_other_host_audio_active());
    route_source(phone,2);route_devices(true);assert(aacp_other_host_audio_active());
    route_source(NULL,0);assert(!aacp_other_host_audio_active());
    route_source(other,2);route_devices(true);assert(!aacp_other_host_audio_active());
    route_source(other,2);route_devices(false);assert(!aacp_other_host_audio_active());
    route_source(phone,2);aacp_disconnect();assert(!aacp_other_host_audio_active());
}
static void test_foreign_call_protects_current_peer(void) {
    const uint8_t phone[6]={20,21,22,23,24,25};
    fixture();ready();route_devices(true);
    route_source(phone,1);
    unsigned requests=connect_requests;
    uint32_t revision=routing_revision;
    assert(foreign_call && !aacp_audio_owned() && routing.relinquished);
    assert(aacp_other_host_audio_active());
    assert(!aacp_takeover_request(peer) && !aacp_takeover_pending(peer));
    assert(connect_requests==requests && routing_revision==revision && !aacp_tx_count);
    route_owned(true);assert(!aacp_audio_owned());
    uint8_t packet[]={4,0,4,0,0x0e,0,0x19,0x18,0x17,0x16,0x15,0x14,0};
    for(unsigned size=0;size<sizeof(packet);++size) {
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,(uint16_t)size);
        assert(foreign_call);
    }
    packet[12]=3;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,sizeof(packet));
    assert(foreign_call);
    packet[12]=1;memset(packet+6,0xff,6);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,sizeof(packet));assert(foreign_call);
    memset(packet+6,0,6);packet[12]=0;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid+1,packet,sizeof(packet));assert(foreign_call);
    uint8_t list[33]={4,0,4,0,0x2e,0,0,0,3};
    memcpy(list+9,local_host,6);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));assert(foreign_call);
    list[8]=0;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,9);assert(foreign_call);
    const uint8_t new_phone[6]={30,31,32,33,34,35};
    route_source(new_phone,1); // The call can precede the updated connected-host list.
    list[8]=2;memcpy(list+17,new_phone,6);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,25);assert(foreign_call);
    route_devices(false);
    assert(!foreign_call && !aacp_audio_owned() && !routing.pending);
    assert(!aacp_other_host_audio_active());
    route_owned(true);route_steps();assert(!aacp_audio_owned() && !route_claims);
    assert(aacp_takeover_request(peer));route_steps();route_owned(true);aacp_poll();assert(aacp_audio_owned());

    for(unsigned end=0;end<3;++end) {
        fixture();ready();route_devices(true);route_source(phone,1);
        route_source(end==0?NULL:end==1?phone:local_host,end==0?0:2);
        assert(!foreign_call && !aacp_audio_owned() && !routing.pending);
        route_steps();assert(!route_claims);
        assert(aacp_takeover_request(peer));
    }
    fixture();ready();route_source(local_host,1);
    assert(!foreign_call && aacp_audio_owned()); // A call on this host is not a foreign call.
}
static void test_only_confirmed_replacement_music_retires_departed_caller(void) {
    const uint8_t phone[]={20,21,22,23,24,25}, replacement[]={30,31,32,33,34,35};
    uint8_t list[25]={4,0,4,0,0x2e,0,0,0,2};
    memcpy(list+9,local_host,6);memcpy(list+17,replacement,6);
    fixture();ready();route_devices(true);route_source(phone,1);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list)-1);
    route_source(replacement,2);
    assert(foreign_call && !aacp_takeover_request(peer)); // Truncated list, stranger's music.
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
    route_source(replacement,0);route_source(NULL,0);
    assert(foreign_call && !aacp_takeover_request(peer)); // Neither idle event is a takeover.
    now+=1000;route_source(replacement,2);
    assert(!foreign_call && aacp_other_host_audio_active() && !aacp_audio_owned());
    now+=1000;route_source(replacement,0);route_source(NULL,0);
    assert(!aacp_other_host_audio_active() && aacp_takeover_request(peer));

    fixture();ready();route_devices(true);route_source(replacement,1);
    route_source(phone,2); // The next caller is still missing from the list.
    assert(foreign_call && !aacp_takeover_request(peer));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,list,sizeof(list));
    route_source(phone,2);
    assert(foreign_call && !aacp_takeover_request(peer)); // Old music cannot retire the new caller.
}

static void test_foreign_call_cancels_queued_takeover(void) {
    const uint8_t phone[6]={20,21,22,23,24,25};
    for(unsigned stage=0;stage<=3;++stage) {
        fixture();ready();route_owned(false);route_devices(true);
        assert(aacp_takeover_request(peer));
        for(unsigned sent=0;sent<stage;++sent){aacp_poll();drain();}
        aacp_poll();assert(routing.pending && routing.stage==stage && routing.queued==(stage<3));
        assert(aacp_tx_enqueue(aacp_request_notifications,sizeof(aacp_request_notifications)));
        unsigned claims=route_claims,media=route_media,hijacks=route_hijacks;
        route_source(phone,1);
        assert(foreign_call && !routing.pending && !routing.queued && !routing.confirmed && !aacp_audio_owned());
        assert(aacp_tx_count==1 && aacp_tx_get(aacp_tx_head).data==aacp_request_notifications);
        drain();route_owned(true);route_steps();assert(!aacp_audio_owned() && !aacp_takeover_request(peer));
        route_source(phone,2);route_steps();
        assert(!foreign_call && !routing.pending && !aacp_audio_owned());
        assert(route_claims==claims && route_media==media && route_hijacks==hijacks);
        assert(aacp_takeover_request(peer));route_steps();route_owned(true);aacp_poll();
        assert(aacp_audio_owned() && !routing.pending);
    }
}
static void test_foreign_call_resets_with_control_peer(void) {
    const uint8_t phone[6]={20,21,22,23,24,25};
    bd_addr_t replacement={7,8,9,10,11,12};
    fixture();ready();assert(aacp_audio_owned());
    unsigned changes=ownership_changes;
    uint32_t epoch=aacp_audio_ownership_epoch();
    assert(aacp_takeover_request(replacement));
    assert(!aacp_audio_owned() && ownership_changes==changes+1 && aacp_audio_ownership_epoch()==epoch+1);
    routing_authority(false);routing_authority(true);
    assert(aacp_audio_owned() && aacp_audio_ownership_epoch()==epoch+1);
    fixture();ready();route_source(phone,1);
    uint32_t session=control_session;
    aacp_disconnect();assert(!foreign_call && control_session!=session && !aacp_audio_owned());
    ready();assert(!foreign_call && !aacp_audio_owned() && aacp_takeover_request(peer));
    route_source(phone,1);assert(foreign_call && !routing.pending);
    assert(aacp_takeover_request(replacement) && foreign_call);
    assert(!aacp_takeover_request(peer)); // Choosing a different pair cannot erase this call report.
    route_source(phone,1);assert(aacp_takeover_pending(replacement));
    uint16_t old_cid=aacp_cid;
    aacp_connect(replacement);fire(&aacp_connect_timer);opened(aacp_cid,0,replacement);drain();
    assert(!foreign_call && !aacp_audio_owned());
    uint8_t old_call[]={4,0,4,0,0x0e,0,0x19,0x18,0x17,0x16,0x15,0x14,1};
    aacp_packet_handler(L2CAP_DATA_PACKET,old_cid,old_call,sizeof(old_call));
    assert(!foreign_call && !aacp_audio_owned());
    control(aacp_cid);assert(!aacp_audio_owned());
    route_steps();route_owned(true);aacp_poll();assert(aacp_audio_owned()); // Fresh replacement claim/evidence.
}
static void test_cancelled_unowned_request_rejects_late_ownership(void) {
    for(unsigned kind=0;kind<3;++kind) {
        fixture();atomic_store(&audio_authority,false);connect_open();drain();
        uint8_t anc[]={4,0,4,0,9,0,0x0d,3,0,0,0};
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,anc,sizeof(anc));
        if(kind==1)route_owned(false);
        route_devices(true);assert(!aacp_audio_owned() && aacp_takeover_request(peer));
        route_steps();assert(routing.pending && routing.stage==3);
        if(kind==2){route_owned(true);assert(routing.confirmed && !aacp_audio_owned());}
        aacp_routing_override();
        assert(routing.relinquished && !routing.pending && !routing.queued);
        route_owned(true);route_source(local_host,2);route_devices(false);route_steps();
        assert(!aacp_audio_owned());
        assert(aacp_takeover_request(peer));route_steps();route_owned(true);aacp_poll();assert(aacp_audio_owned());
    }
    fixture();ready();assert(aacp_takeover_request(peer));aacp_poll();assert(routing.queued);
    aacp_routing_override();assert(aacp_audio_owned() && !routing.relinquished && !routing.pending && !routing.queued);
}
static void test_routing_send_rechecks_intent(void) {
    for(unsigned failure=0;failure<4;++failure)for(unsigned wrap=0;wrap<2;++wrap)
        for(unsigned stage=0;stage<3;++stage) {
            fixture();ready();route_owned(false);route_devices(true);
            now=wrap?UINT32_MAX-4999u:0;
            assert(aacp_takeover_request(peer));
            uint32_t since=routing.since;
            for(unsigned sent=0;sent<stage;++sent){aacp_poll();drain();}
            aacp_poll();assert(routing.queued && routing.stage==stage);
            assert(aacp_tx_enqueue(aacp_request_notifications,sizeof(aacp_request_notifications)));
            unsigned before=sends, requests=can_send_requests;
            if(failure==0)now=since+AACP_TAKEOVER_MS;
            else if(failure==1)aacp_addr[0]^=0x80;
            else if(failure==2)aacp_routing_override();
            else now=since+AACP_TAKEOVER_MS-1u;
            event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid); // Intentionally before aacp_poll().
            assert(routing.since==since && !aacp_audio_owned());
            if(failure==2) {
                assert(!routing.pending && !routing.queued && !aacp_tx_count && sends==before+1);
                continue;
            }
            if(failure==3) {
                assert(routing.pending && !routing.queued && routing.stage==stage+1 && sends==before+1);
                ++before;
            } else {
                assert(!routing.pending && !routing.queued && routing.relinquished && sends==before);
            }
            assert(aacp_tx_count==1 && aacp_tx_get(aacp_tx_head).data==aacp_request_notifications);
            assert(can_send_requests==requests+1);
            event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
            assert(!aacp_tx_count && sends==before+1);
            if(failure<2){route_owned(true);assert(!aacp_audio_owned());}
        }
    fixture();ready();assert(aacp_audio_owned() && !routing.relinquished);
    assert(aacp_takeover_request(peer));aacp_poll();assert(routing.queued);
    now=routing.since+AACP_TAKEOVER_MS;
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    assert(!routing.pending && !routing.queued && !aacp_tx_count && !route_claims);
    assert(aacp_audio_owned() && !routing.relinquished);
}
static void route_passive_negative(unsigned kind) {
    if(!kind)route_owned(false);
    else {
        uint8_t packet[]={4,0,4,0,0x0e,0,0x19,0x18,0x17,0x16,0x15,0x14,2};
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,sizeof(packet));
    }
}
static void test_takeover_intent_survives_passive_reports(void) {
    for(unsigned kind=0;kind<2;++kind) {
        fixture();ready();route_owned(false);route_devices(true);
        assert(aacp_takeover_request(peer));
        uint32_t since=routing.since;
        aacp_poll();drain();assert(routing.stage==1 && route_claims==1);
        route_passive_negative(kind);
        assert(routing.pending && !routing.confirmed && !aacp_audio_owned());
        route_owned(true);assert(routing.confirmed);
        aacp_poll();assert(routing.queued);
        route_passive_negative(kind);
        assert(routing.pending && routing.queued && !routing.confirmed && !aacp_audio_owned());
        assert(routing.since==since);
        drain();route_steps();
        assert(routing.stage==3 && routing.pending && !aacp_audio_owned());
        assert(route_claims==1 && route_media==1 && route_hijacks==1);
        // The relay may reach the phone before the buds report the new owner.
        route_owned(true);assert(routing.confirmed);
        route_passive_negative(kind);aacp_poll();
        assert(routing.pending && !routing.confirmed && !aacp_audio_owned());
        ++now;route_owned(true);aacp_poll();
        assert(aacp_audio_owned() && !routing.pending && !routing.relinquished);
        route_passive_negative(kind);route_steps();
        assert(!aacp_audio_owned() && !routing.pending);
        assert(route_claims==1 && route_media==1 && route_hijacks==1);

        for(unsigned wrap=0;wrap<2;++wrap) {
            fixture();ready();route_owned(false);route_devices(true);
            now=wrap?UINT32_MAX-4999u:0;
            assert(aacp_takeover_request(peer));since=routing.since;
            aacp_poll();drain();
            now=since+AACP_TAKEOVER_MS;
            route_passive_negative(kind);
            assert(!routing.pending && !routing.queued && !aacp_audio_owned());
            route_owned(true);route_steps();
            assert(!aacp_audio_owned() && route_claims==1 && !route_media && !route_hijacks);
        }
    }
    const aacp_route_kind_t kinds[]={AACP_ROUTE_HIJACK,AACP_ROUTE_REVERSE};
    for(unsigned i=0;i<sizeof(kinds)/sizeof(*kinds);++i) {
        fixture();ready();route_owned(false);route_devices(true);
        assert(aacp_takeover_request(peer));aacp_poll();drain();
        aacp_poll();assert(routing.queued && routing.stage==1);
        uint8_t packet[AACP_ROUTE_MAX_PACKET];
        uint16_t size=(uint16_t)aacp_route_build(packet,sizeof(packet),kinds[i],local_host,routing.other);
        assert(size);packet[4]=0x11;
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,packet,size);
        assert(!routing.pending && !routing.queued && !aacp_audio_owned());
        route_owned(true);route_steps();
        assert(!aacp_audio_owned() && route_claims==1 && !route_media && !route_hijacks);
    }
}
static void test_routing_authority_and_explicit_takeover(void) {
    fixture();atomic_store(&audio_authority,false);
    connect_open();drain();
    uint8_t anc[]={4,0,4,0,9,0,0x0d,3,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,anc,sizeof(anc));
    assert(aacp_control_ready() && !aacp_audio_owned());
    unsigned passive_sends=sends;
    route_devices(true);route_steps();
    assert(!aacp_audio_owned() && sends==passive_sends); // Standby never advertises a takeover score.
    assert(aacp_is_connected() && aacp_control_readback()->anc==3);
    route_owned(true);assert(aacp_audio_owned());
    route_owned(false);assert(!aacp_audio_owned() && routing.relinquished);
    takeover_pause_pending=true; // The USB endpoint was busy when the phone took over.
    unsigned transitions=ownership_changes;
    route_owned(false);assert(ownership_changes==transitions);
    route_owned(true);route_devices(false);route_steps();
    assert(!aacp_audio_owned()); // Losing host never auto-reclaims when the other leaves.
    route_devices(true);
    assert(aacp_takeover_request(peer));
    uint32_t deadline_start=routing.since;
    route_steps();
    assert(route_claims==1 && route_media==1 && route_hijacks==1);
    assert(!aacp_audio_owned() && routing.pending); // A write alone is not a positive receipt.
    now+=100;assert(aacp_takeover_request(peer) && routing.since==deadline_start);
    assert(takeover_pause_pending);
    route_owned(true);aacp_poll();
    assert(!takeover_pause_pending);
    assert(aacp_audio_owned() && !routing.pending && !routing.relinquished);
    route_steps();assert(route_claims==1 && route_hijacks==1);
    // A matched other-host relay wins once, keeps control up and cancels old claim work.
    uint8_t hijack[AACP_ROUTE_MAX_PACKET];
    uint16_t size=(uint16_t)aacp_route_build(hijack,sizeof(hijack),AACP_ROUTE_HIJACK,local_host,routing.other);
    assert(size);hijack[4]=0x11;
    hijack[6]^=1;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,hijack,size);
    assert(aacp_audio_owned());
    hijack[6]^=1;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,hijack,size);
    assert(!aacp_audio_owned() && routing.relinquished && aacp_control_ready());
    transitions=ownership_changes;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,hijack,size);
    assert(ownership_changes==transitions && !disconnects);
    aacp_disconnect();ready();route_devices(false);
    assert(!aacp_audio_owned()); // Same saved pair reconnect retains explicit yield.
    bd_addr_t replacement={7,8,9,10,11,12};
    aacp_connect(replacement);fire(&aacp_connect_timer);opened(aacp_cid,0,replacement);drain();control(aacp_cid);
    assert(aacp_audio_owned() && !routing.relinquished); // Pair change resets old host ownership.

    for (unsigned requested=0;requested<2;++requested) {
        fixture();atomic_store(&audio_authority,false);connect_open();drain();
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,anc,sizeof(anc));
        if (requested) { assert(aacp_takeover_request(peer));route_steps(); }
        route_devices(true);assert(!aacp_audio_owned() && !routing.known);
        route_devices(false);route_steps();
        assert(aacp_audio_owned() && aacp_routing_state().flags==3); // Known and owned in USB feature 20.
    }
    fixture();ready();route_owned(false);route_devices(true);
    assert(aacp_takeover_request(peer));route_steps();
    now=AACP_TAKEOVER_MS;aacp_poll();
    assert(!routing.pending && !aacp_audio_owned());
    route_steps();assert(route_claims==1); // No retry loop or implicit reconnect.
    usb_capture_wanted=true;assert(!aacp_takeover_request(peer));usb_capture_wanted=false;
    call_capture_wanted=true;assert(!aacp_takeover_request(peer));

    fixture();ready();assert(aacp_audio_owned());transitions=ownership_changes;
    aacp_channel_failed();assert(!aacp_audio_owned() && ownership_changes==transitions+1);
    fire(&aacp_connect_timer);opened(aacp_cid,0,peer);drain();control(aacp_cid);
    assert(aacp_audio_owned() && !routing.relinquished);
    aacp_disconnect();assert(!aacp_audio_owned());
    // USB IRQ cannot consume old mic PCM before main notices revoked authority.
    usb_capture_wanted=true;atomic_store(&mic_owner,AACP_MIC_USB);pcm_available=2;
    int16_t mic_pcm[2];assert(!aacp_mic_usb_read(mic_pcm,2) && pcm_available==2);

    fixture();ready();transitions=ownership_changes;
    assert(aacp_takeover_request(peer));route_steps();
    assert(!routing.pending && aacp_audio_owned() && ownership_changes==transitions+1);
    fixture();ready();route_owned(false);route_devices(true);
    assert(aacp_takeover_request(peer));aacp_poll();drain();assert(routing.stage==1);
    aacp_poll();assert(routing.queued); // Old-target media packet must not survive the list change.
    route_devices(false);route_steps();
    assert(aacp_audio_owned() && !routing.pending && route_claims==1 && !route_media && !route_hijacks);
    // A failed claim from UNKNOWN cannot be resurrected by its delayed positive reply.
    fixture();atomic_store(&audio_authority,false);connect_open();drain();
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,anc,sizeof(anc));
    assert(!routing.relinquished && aacp_takeover_request(peer));route_steps();
    now=AACP_TAKEOVER_MS;aacp_poll();assert(!routing.pending && routing.relinquished);
    route_owned(true);aacp_poll();assert(!aacp_audio_owned());
    assert(aacp_takeover_request(peer));route_steps();route_owned(true);aacp_poll();
    assert(aacp_audio_owned());
}

static void test_connection_permission_is_peer_bound_and_expires(void) {
    fixture();
    aacp_routing_state_t state=aacp_routing_state();assert(state.revision && !state.nonce && !state.action);
    uint32_t revision=state.revision;
    assert(!aacp_takeover_pending(peer) && !aacp_takeover_pending(NULL));
    now=UINT32_MAX-4999u;
    assert(aacp_takeover_request(peer) && aacp_takeover_pending(peer));
    assert(aacp_routing_state().revision==revision+1 && connect_requests);
    aacp_routing_receipt(77,2);
    state=aacp_routing_state();assert(state.nonce==77 && state.action==2 && (state.flags&4));
    aacp_disconnect();
    assert(aacp_routing_state().nonce==77 && aacp_routing_state().revision==revision+1);
    assert(aacp_takeover_request(peer));
    assert(!aacp_routing_state().nonce && !aacp_routing_state().action);
    revision=aacp_routing_state().revision;
    aacp_routing_receipt(88,1);
    assert(aacp_takeover_request(peer) && aacp_routing_state().revision==revision+1);
    assert(!aacp_routing_state().nonce && !aacp_routing_state().action);
    aacp_routing_override();
    assert(!aacp_takeover_pending(peer) && aacp_routing_state().revision==revision+2);
    assert(aacp_takeover_request(peer));
    const uint8_t other[6]={9,8,7,6,5,4};
    assert(!aacp_takeover_pending(other));
    now=4999;assert(aacp_takeover_pending(peer));
    assert(aacp_takeover_request(peer) && routing.since==UINT32_MAX-4999u);
    now=5000;assert(!aacp_takeover_pending(peer)); // Expiry works before the next main-loop poll.
    assert(aacp_takeover_request(peer) && routing.since==5000 && aacp_takeover_pending(peer));
    aacp_poll();now+=AACP_TAKEOVER_MS;aacp_poll();
    assert(!aacp_takeover_pending(peer));
    // An old media release may race the button/Pair request for its replacement.
    fixture();ready();assert(aacp_takeover_request(peer));
    uint32_t since=routing.since;++now;
    aacp_media_disconnected();
    assert(aacp_takeover_pending(peer) && routing.since==since);
    now=since+AACP_TAKEOVER_MS;
    aacp_media_disconnected();assert(!aacp_takeover_pending(peer));
    fixture();ready();assert(aacp_takeover_request(peer));aacp_poll();drain();
    assert(routing.stage==1);
    aacp_media_disconnected();assert(!aacp_takeover_pending(peer)); // Never replay an already-sent claim.
    assert(aacp_takeover_request(peer));aacp_disconnect();
    assert(!aacp_takeover_pending(peer)); // Explicit Pair/cancel still clears the request.
    routing_revision=UINT32_MAX;aacp_routing_receipt(99,1);aacp_routing_override();
    assert(aacp_routing_state().revision==1 && !aacp_routing_state().nonce);
}
static void test_preopen_l2cap_is_retired_only_after_the_stack_completes(void) {
    fixture();model_channel_pool=true;memset(channel_pool,0,sizeof(channel_pool));
    for (unsigned trial=0;trial<24;trial++) {
        aacp_connect(peer);fire(&aacp_connect_timer);
        uint16_t cid=aacp_cid;assert(cid && !retiring_aacp_cid);
        unsigned allocations=connects,closes=disconnects;
        now+=30000;aacp_poll();
        assert(aacp_cid==cid && connects==allocations && disconnects==closes);
        if (trial%2) {
            aacp_media_disconnected();aacp_connect(peer);fire(&aacp_connect_timer);
            assert(!aacp_cid && retiring_aacp_cid==cid && connects==allocations && disconnects==closes);
            bool late_success=(trial%4)==1;
            opened(cid,late_success ? 0 : 4,peer);
            assert(!retiring_aacp_cid && !aacp_connected && disconnects==closes+(unsigned)late_success);
        } else {
            opened(cid,4,peer);assert(!aacp_cid && disconnects==closes);
        }
        aacp_disconnect();
        for(unsigned i=0;i<11;i++)assert(!channel_pool[i].state);
    }
    assert(now>600000);ready();assert(aacp_control_ready());
    aacp_disconnect();model_channel_pool=false;
}
static void peer_close(uint16_t cid) {
    uint8_t request[]={2,0,4,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,request,sizeof(request));
}
static void test_peer_close_releases_cold_scan_before_response(void) {
    cold_read_fixture();route_devices(true);
    aacp_bud_activity(8,0x0b);route_steps();
    assert(cold_scan);
    uint16_t cid=aacp_cid;
    peer_close(cid);
    assert(closing_aacp_cid==cid && !close_response_attempts && !cold_scan);
    now+=AACP_SERVICE_CLOSE_MS;aacp_poll();
    assert(!closing_aacp_cid && !cold_scan);
}
static void test_peer_close_retires_before_the_only_response(void) {
    fixture();ready();model_report_for("A3063","9B47");
    uint8_t hearing[]={4,0,4,0,9,0,0x2c,1,1,0,0},out[512];
    uint8_t battery[]={4,0,4,0,4,0,1,4,1,80,1,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,hearing,sizeof(hearing));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,battery,sizeof(battery));
    assert(aacp_research_cached(2,out,sizeof(out)) && control_readback.known[0]);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    assert(aacp_research_send(hearing,sizeof(hearing)));
    request_capture();assert(aacp_mic_start_queued());
    uint16_t cid=aacp_cid;
    uint32_t session=aacp_control_session();
    unsigned before=sends,cancelled=update_cancelled,ingress=update_ingress;
    expect_peer_retirement=true;
    peer_close(cid);
    expect_peer_retirement=false;
    assert(!aacp_cid && closing_aacp_cid==cid && !aacp_session && !aacp_is_connected());
    assert(aacp_control_session()!=session && update_cancelled==cancelled+1);
    assert(!aacp_control_ready() && !aacp_audio_owned() && !aacp_connect_timer.active);
    assert(!aacp_mic_want && !aacp_mic_start_queued() && !aacp_tx_count);
    assert(aacp_setting_take()==2 && aacp_research_take()==2);
    assert(!aacp_research_cached(2,out,sizeof(out)) && !control_readback.known[0]);
    assert(!settings.profile && !settings.reports[setting_index(0x0d)].known);
    assert(!aacp_control_anc(3) && aacp_setting_write(0x0d,2)==DONGLE_DISCONNECTED);
    assert(!aacp_update_submit(hearing,sizeof(hearing)));
    control(cid);service_response(cid,3);peer_close(cid);
    uint8_t update[]={4,0,4,0,0x4f,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,update,sizeof(update));
    assert(!aacp_control_ready() && !control_readback.anc && update_ingress==ingress);
    aacp_poll();event(L2CAP_EVENT_CAN_SEND_NOW,cid+1);
    assert(sends==before && !close_response_attempts && !disconnects);
    event(L2CAP_EVENT_CAN_SEND_NOW,cid);
    assert(sends==before+1 && close_response_sends==1 && close_response_attempts==1);
    assert(!closing_aacp_cid && disconnects==1 && last_disconnected==cid);
    event(L2CAP_EVENT_CAN_SEND_NOW,cid);event(L2CAP_EVENT_CHANNEL_CLOSED,cid);
    now+=AACP_CHANNEL_TIMEOUT_MS;aacp_poll();
    assert(sends==before+1 && !aacp_connect_timer.active && connects==1);
    ready(); // An explicit new connection can establish a fresh service.
    assert(aacp_control_ready() && aacp_cid!=cid);
    event(L2CAP_EVENT_CHANNEL_CLOSED,cid);peer_close(cid);
    assert(aacp_control_ready() && close_response_sends==1);
}
static void test_peer_close_retires_active_microphone_without_stop(void) {
    fixture();capture();
    uint16_t cid=aacp_cid;
    unsigned before=sends;
    pcm_available=480;
    assert(aacp_mic_stats_timer.active);
    peer_close(cid);
    assert(!aacp_mic_active() && !aacp_mic_running && !aacp_mic_want && !pcm_available);
    assert(!aacp_mic_stats_timer.active && !aacp_mic_start_waiting_for_reset);
    uint8_t sdu[29]={4,0,4,0,0x58,0,1,0};sdu[26]=2;sdu[27]=1;sdu[28]=2;
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,sdu,sizeof(sdu));
    aacp_poll();event(L2CAP_EVENT_CAN_SEND_NOW,cid);
    assert(!decoded && !stops && starts==1 && sends==before+1 && close_response_sends==1);
    assert(!aacp_connect_timer.active && !playback_repairs && !playback_aborts);
}
static void test_peer_close_validates_framing_and_preserves_opaque_word(void) {
    fixture();ready();
    uint16_t cid=aacp_cid;
    uint8_t request[7]={2,0,4,0,0xff,0xa5,0};
    for (unsigned n=0;n<6;++n)
        aacp_packet_handler(L2CAP_DATA_PACKET,cid,request,(uint16_t)n);
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,request,sizeof(request));
    for (unsigned i=0;i<4;++i) {
        request[i]^=0x80;
        aacp_packet_handler(L2CAP_DATA_PACKET,cid,request,6);
        request[i]^=0x80;
    }
    aacp_packet_handler(L2CAP_DATA_PACKET,cid+1,request,6);
    assert(aacp_control_ready() && !closing_aacp_cid && !disconnects && !close_response_attempts);
    aacp_packet_handler(L2CAP_DATA_PACKET,cid,request,6);
    event(L2CAP_EVENT_CAN_SEND_NOW,cid);
    assert(close_response_sends==1 && !aacp_control_ready() && !aacp_connect_timer.active);

    fixture();connect_open();cid=aacp_cid;
    assert(aacp_tx_count && !aacp_control_ready());
    peer_close(cid);event(L2CAP_EVENT_CAN_SEND_NOW,cid);
    assert(close_response_sends==1 && sends==1 && !modern_init_sends && !aacp_tx_count);
    assert(!aacp_connect_timer.active);
}
static void test_peer_close_finishes_on_failure_timeout_and_replacement(void) {
    fixture();ready();uint16_t cid=aacp_cid;
    send_result=1;peer_close(cid);event(L2CAP_EVENT_CAN_SEND_NOW,cid);
    assert(close_response_attempts==1 && !close_response_sends && disconnects==1);
    assert(!closing_aacp_cid && !aacp_connect_timer.active);

    fixture();ready();cid=aacp_cid;peer_close(cid);
    now=AACP_SERVICE_CLOSE_MS-1;aacp_poll();assert(closing_aacp_cid==cid && !disconnects);
    ++now;aacp_poll();assert(!closing_aacp_cid && disconnects==1 && !close_response_attempts);
    event(L2CAP_EVENT_CAN_SEND_NOW,cid);assert(!close_response_attempts && !aacp_connect_timer.active);

    fixture();ready();cid=aacp_cid;now=UINT32_MAX-99u;peer_close(cid);
    now=149;aacp_poll();assert(closing_aacp_cid==cid);
    now=150;event(L2CAP_EVENT_CAN_SEND_NOW,cid); // Expired grants cannot bypass the deadline.
    assert(!closing_aacp_cid && disconnects==1 && !close_response_attempts);

    fixture();ready();cid=aacp_cid;peer_close(cid);
    event(L2CAP_EVENT_CHANNEL_CLOSED,cid);event(L2CAP_EVENT_CAN_SEND_NOW,cid);
    assert(!closing_aacp_cid && !disconnects && !close_response_attempts && !aacp_connect_timer.active);

    fixture();ready();cid=aacp_cid;remote_mtu=5;peer_close(cid);
    assert(!closing_aacp_cid && disconnects==1 && !close_response_attempts);

    fixture();ready();cid=aacp_cid;peer_close(cid);aacp_disconnect();
    assert(!closing_aacp_cid && disconnects==1 && !aacp_connect_timer.active);
    event(L2CAP_EVENT_CAN_SEND_NOW,cid);assert(!close_response_attempts);

    fixture();ready();cid=aacp_cid;peer_close(cid);connect_open();
    uint16_t replacement=aacp_cid;
    assert(replacement!=cid && !closing_aacp_cid && disconnects==1);
    event(L2CAP_EVENT_CAN_SEND_NOW,cid);event(L2CAP_EVENT_CHANNEL_CLOSED,cid);peer_close(cid);
    assert(!close_response_attempts && aacp_cid==replacement && aacp_tx_count==5);
    drain();control(replacement);assert(aacp_control_ready());
}
static void stem_role(uint8_t primary) {
    uint8_t role[]={4,0,4,0,8,0,primary,0,1,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,role,sizeof(role));
}
static void stem_press(uint8_t bud) {
    uint8_t triple[]={4,0,4,0,0x19,0,7,bud};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,triple,sizeof(triple));
}
static void stem_fixture(const char *model) {
    fixture();ready();
    usb_generation=1;media_host=stem_grant=update_test_bond=true;
    model_report_for(model,"9B47");
    stem_role(1);
    previous_cancels=0; // Ignore the primary change during setup.
}
static void test_gain_swipe_idle_requires_live_hearing_controls(void) {
    uint8_t mode[] = {4,0,4,0,9,0,0x2c,1,1,0,0}, cache[32];
    stem_fixture("A3063"); // USB controls owned, Transparency.
    setting_report(0x33,1); // Media Assist can open this gate independently.
    setting_report(0x2f,1);
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x2c,0x0102); // Not enrolled.
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x2c,0x0201);
    assert(aacp_research_send(mode,sizeof(mode)));
    assert(!aacp_gain_swipe_idle_enabled()); // Queued isn't sent.
    aacp_research_cancel();
    assert(!aacp_gain_swipe_idle_enabled());
    assert(aacp_research_send(mode,sizeof(mode)));
    drain(); assert(aacp_research_take()==1 && aacp_gain_swipe_idle_enabled());
    assert(!aacp_research_cached(2,cache,sizeof(cache)));
    assert(aacp_setting_write(0x2f,2)==DONGLE_ACCEPTED);
    assert(aacp_gain_swipe_idle_enabled());
    drain(); assert(aacp_setting_take()==1 && !aacp_gain_swipe_idle_enabled());
    assert(setting_report_is(&settings,0x2f,1)); // USB still sees the real report.
    setting_report(0x2f,2);
    assert(aacp_setting_write(0x2f,1)==DONGLE_ACCEPTED);
    drain(); assert(aacp_setting_take()==1 && aacp_gain_swipe_idle_enabled());
    assert(setting_report_is(&settings,0x2f,2));
    setting_report(0x2f,2);
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x2f,1);
    setting_report(0x0d,2);
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x0d,3);
    assert(aacp_gain_swipe_idle_enabled());
    setting_report(0x33,2);
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x33,1);
    mode[8]=2;
    assert(aacp_research_send(mode,sizeof(mode)));
    drain(); assert(aacp_research_take()==1 && !aacp_gain_swipe_idle_enabled());
    mode[8]=1;
    assert(aacp_research_send(mode,sizeof(mode)));
    drain(); assert(aacp_research_take()==1 && aacp_gain_swipe_idle_enabled());
    audio(mode,aacp_cid,sizeof(mode)-1); // A malformed replacement retires the silent choice.
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x2c,0x0101);
    setting_report(0x2f,0x101);
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x2f,1);
    assert(aacp_gain_swipe_idle_enabled());
    phone_controls=true;
    assert(!aacp_gain_swipe_idle_enabled());
    phone_controls=false;
    assert(aacp_gain_swipe_idle_enabled());
    aacp_disconnect();
    assert(!aacp_gain_swipe_idle_enabled());
    stem_fixture("A3049");
    setting_report(0x2c,0x0101);
    assert(!aacp_gain_swipe_idle_enabled());
    setting_report(0x2f,1);
    assert(aacp_gain_swipe_idle_enabled());
    model_report_for("A3056","9B47");
    assert(!aacp_gain_swipe_idle_enabled());
}

static void test_delayed_setting_guards(void) {
    stem_fixture("A3063");
    setting_report(0x28,2);
    assert(aacp_setting_write(0x28,1)==DONGLE_ACCEPTED);
    usb_capture_epoch+=4; // USB capture opened and closed before the grant.
    drain(); assert(aacp_setting_take()==2 && !setting_sends);
    setting_report(0x34,1);
    assert(aacp_setting_write(0x0d,1)==DONGLE_ACCEPTED);
    send_result=1;
    event(L2CAP_EVENT_CAN_SEND_NOW,aacp_cid);
    send_result=0;
    setting_report(0x34,2); // Off withdrawn before retry.
    drain(); assert(aacp_setting_take()==2 && !setting_sends);
    assert(aacp_setting_write(0x34,1)==DONGLE_ACCEPTED);
    revoke_off_on_send=true;
    drain(); assert(aacp_setting_take()==1 && !settings_allow_off(&settings));
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    setting_report(0x0d,4);
    drain(); assert(aacp_setting_take()==2 && setting_sends==1);
    setting_report(0x2e,42);
    assert(aacp_setting_write(0x2e,55)==DONGLE_ACCEPTED);
    setting_report(0x0d,3);
    drain(); assert(aacp_setting_take()==2 && setting_sends==1);
    assert(aacp_setting_write(0x2e,55)==DONGLE_UNSUPPORTED);
    setting_report(0x0d,4);
    assert(aacp_setting_write(0x2e,55)==DONGLE_ACCEPTED);
    setting_report(0x0d,3);
    setting_report(0x0d,4); // Returning to Adaptive must not revive the old drag.
    drain(); assert(aacp_setting_take()==2 && setting_sends==1);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    stem_role(2); stem_role(1);
    drain(); assert(aacp_setting_take()==2 && setting_sends==1);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    setting_report(0x2e,50); // An independent setting is harmless.
    drain(); assert(aacp_setting_take()==1 && setting_sends==2);
    unsigned before=sends;
    assert(aacp_control_anc(2));
    setting_report(0x0d,4);
    drain(); assert(sends==before);
    assert(aacp_setting_write(0x0d,2)==DONGLE_ACCEPTED);
    model_report_for("A3053","9B47");
    drain(); assert(aacp_setting_take()==2 && !aacp_control_anc(2) && sends==before);
}
static void test_delayed_hearing_guards(void) {
    uint8_t mode[]={4,0,4,0,9,0,0x2c,1,1,0,0};
    uint8_t gate[]={4,0,4,0,9,0,0x33,1,0,0,0};
    uint8_t pme[140]={4,0,4,0,0x53,0,0x84,0,2,1,1,2};
    fixture(); ready(); model_report_for("A3063","9B47");
    unsigned before=sends;
    mode[7]=2; assert(!aacp_research_send(mode,sizeof(mode)));
    mode[7]=1;
    setting_report(0x2c,0x0201);
    assert(aacp_research_send(mode,sizeof(mode)));
    setting_report(0x2c,0x0002); // Fitting withdrawn while queued.
    drain(); assert(aacp_research_take()==2 && !aacp_research_send(mode,sizeof(mode)));
    setting_report(0x2c,0x0201);
    assert(aacp_research_send(mode,sizeof(mode)));
    aacp_media_controls_release();
    drain(); assert(aacp_research_take()==2);
    assert(aacp_research_send(mode,sizeof(mode)));
    usb_capture_epoch+=4;
    drain(); assert(aacp_research_take()==2);
    assert(aacp_research_send(gate,sizeof(gate)));
    setting_report(0x33,2);
    drain(); assert(aacp_research_take()==2);
    dongle_put32(pme+12,0xff800000u); assert(!aacp_research_send(pme,sizeof(pme)));
    dongle_put32(pme+12,0);
    dongle_put32(pme+136,0x7fc00000u); assert(!aacp_research_send(pme,sizeof(pme)));
    dongle_put32(pme+136,0);
    assert(aacp_research_send(pme,sizeof(pme)));
    pme[11]=1;
    audio(pme,aacp_cid,sizeof(pme));
    drain(); assert(aacp_research_take()==2 && sends==before);
    assert(aacp_research_send(pme,sizeof(pme)));
    drain(); assert(aacp_research_take()==1 && sends==before+1);
    model_report_for("A3056","9B47");
    assert(!aacp_research_send(mode,sizeof(mode)) && !aacp_research_send(gate,sizeof(gate)));
}

static void test_shared_start_rejection(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    stem_fixture("A3063");
    route_devices(false);
    uint32_t controls=aacp_media_controls_epoch();
    assert(!aacp_yield_rejected_start(peer,false));
    route_devices(true);
    assert(aacp_shared_media_route() && controls!=aacp_media_controls_epoch());
    controls=aacp_media_controls_epoch();
    route_devices(true);
    assert(controls==aacp_media_controls_epoch());
    // A truncated list cannot turn shared keys back into single-host toggles.
    uint8_t short_list[]={4,0,4,0,0x2e,0,0,0,2};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,short_list,sizeof(short_list));
    assert(!aacp_media_controls_owned() && controls!=aacp_media_controls_epoch());
    route_devices(true);
    controls=aacp_media_controls_epoch();
    assert(!aacp_yield_rejected_start(phone,false));
    fixture_security=0;
    assert(!aacp_yield_rejected_start(peer,false));
    fixture_security=LEVEL_2;
    update_test_bond=false;
    assert(!aacp_yield_rejected_start(peer,false));
    update_test_bond=true;
    headset_call=true;
    assert(!aacp_yield_rejected_start(peer,false));
    headset_call=false;
    assert(!aacp_yield_rejected_start(peer,true)); // no repair in flight
    assert(aacp_media_controls_owned());
    assert(aacp_yield_rejected_start(peer,false));
    assert(!aacp_audio_owned() && !aacp_media_controls_owned() && !routing.pending);
    assert(controls!=aacp_media_controls_epoch() && aacp_control_ready());
    route_owned(true); // late grant
    pc_play_for(12000);
    assert(!aacp_audio_owned() && !route_claims && !route_media && !route_hijacks);
    route_source(phone,2);pc_play_for(500);
    assert(!route_claims);
    route_source(NULL,0);pc_play_for(AUTO_IDLE_SETTLE_MS);
    assert(route_claims==1);
    route_owned(true);route_steps();
    assert(aacp_audio_owned() && !playback_aborts && !disconnects);

    stem_fixture("A3063");route_devices(true);
    uint8_t packet[29]={4,0,4,0,0x58,0,1,0};
    packet[26]=2;
    audio(packet,aacp_cid,sizeof(packet));drain();
    assert(stops==1 && !starts && aacp_mic_stopping);
    assert(aacp_mic_standby_drain() && aacp_media_controls_owned());
    assert(!aacp_yield_rejected_start(peer,false));
    quiet_after_stop();
    assert(!playback_repairs && !aacp_mic_active() && aacp_audio_owned());
    assert(!aacp_mic_standby_drain());

    playback_recover_auto=false;
    request_capture();drain();
    assert(starts==1 && !aacp_yield_rejected_start(peer,true));
    close_capture();drain();usb_capture_epoch+=2;request_capture();
    now+=AACP_MIC_QUIET_MS;aacp_poll();
    assert(aacp_mic_restore_started && playback_repairs==1);
    assert(!aacp_yield_rejected_start(peer,false));
    assert(aacp_yield_rejected_start(peer,true));
    assert(!aacp_audio_owned() && !aacp_mic_active() && aacp_mic_failed);
    assert(aacp_mic_update_owner(false));
    routing_authority(true);
    assert(!aacp_mic_requested() && !aacp_mic_update_owner(false));
    aacp_poll();drain();
    assert(starts==1 && !playback_aborts && !disconnects);
    usb_capture_epoch+=2; // real close/open, not the old recording
    request_capture();drain();
    assert(starts==2);

    stem_fixture("A3063");route_devices(true);
    playback_recover_auto=false;
    request_capture();drain();close_capture();drain();
    now+=AACP_MIC_QUIET_MS;aacp_poll();
    assert(aacp_mic_restore_started);
    usb_capture_epoch+=2;request_capture();
    assert(aacp_yield_rejected_start(peer,true));
    assert(aacp_mic_update_owner(false));
    routing_authority(true);
    assert(aacp_mic_requested()); // newer request survives rejection of the old repair
    assert(aacp_mic_update_owner(false));
    aacp_mic_start();drain();
    assert(starts==2 && !playback_aborts);
}
static void test_mic_repair_idle_probe(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    enum { GRANT, EXPIRE, MEDIA_REJECT, CALL_REPAIR, REOPEN, PHONE_MUSIC, PHONE_CALL, NEW_CAPTURE, DENIED, HIJACK };
    for (unsigned scenario=GRANT;scenario<=HIJACK;scenario++) {
        stem_fixture("A3063");route_devices(true);
        playback_recover_auto=false;
        if (scenario!=MEDIA_REJECT) {
            if (scenario==CALL_REPAIR) {
                call_capture_wanted=true;assert(aacp_mic_update_owner(false));
                aacp_mic_start();drain();
                call_capture_wanted=false;assert(aacp_mic_update_owner(false));
            } else {
                request_capture();drain();close_capture();
            }
            drain();now+=AACP_MIC_QUIET_MS;aacp_poll();
            assert(aacp_mic_restore_started && playback_repairs==1);
            if (scenario==REOPEN) {usb_capture_epoch+=2;request_capture();}
        }
        assert(aacp_yield_rejected_start(peer,scenario!=MEDIA_REJECT));
        standby_watch=true;pc_play_for(1);pc_play_for(300);pc_play_for(SOURCE_REPLY_MS);
        assert(source_read.awaiting);
        route_source(local_host,0);route_owned(true);route_steps();
        assert(!aacp_audio_owned() && !route_claims); // Local NONE and a late grant are insufficient.
        if (scenario==DENIED) route_owned(false);
        if (scenario==HIJACK) {
            uint8_t hijack[144];
            uint16_t n=aacp_route_build(hijack,sizeof(hijack),AACP_ROUTE_HIJACK,local_host,phone);
            assert(n);hijack[4]=0x11;
            aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,hijack,n);
        }
        for (unsigned i=0;i<=20;i++) {
            aacp_bud_activity(8,0x0b);pc_play_for(200);
        }
        assert(!route_claims && !routing.pending && source_read.awaiting); // First NONE expired.
        route_source(local_host,0);aacp_poll();
        if (scenario==PHONE_CALL) route_source(phone,1);
        if (scenario==PHONE_MUSIC) route_source(phone,2);
        if (scenario==NEW_CAPTURE) usb_capture_epoch+=4; // Open/close before queued OWN can leave.
        drain();route_steps();
        assert(route_claims==(scenario==GRANT || scenario==EXPIRE) && !aacp_audio_owned());
        if (scenario==GRANT) {
            pc_play_for(250);assert(routing.stage==3 && !aacp_audio_owned());
            route_owned(true);route_steps();
            assert(aacp_audio_owned() && !routing.pending && starts==1);
        } else {
            pc_play_for(SOURCE_REPLY_MS);route_owned(true);route_steps();
            assert(!aacp_audio_owned() && !routing.pending);
            if (scenario==EXPIRE) {
                program_stamp=0;route_steps();
                for (unsigned i=0;i<45;i++) {
                    aacp_bud_activity(8,0x0b);pc_play_for(200);
                    if (source_read.awaiting) route_source(local_host,0);
                }
                assert(route_claims==1 && !routing.pending && routing.remote==REMOTE_HANDOFF);
                now+=SOURCE_REPLY_MS;route_source(phone,0); // A later peer release still qualifies.
                pc_play_for(AUTO_IDLE_SETTLE_MS);
                assert(route_claims==2 && !aacp_audio_owned());
                route_owned(true);route_steps();assert(aacp_audio_owned());
            }
        }
        assert(!route_hijacks && !route_media && !playback_aborts && !disconnects);
    }
}
static void test_case_binding(void) {
    stem_fixture("A3063");
    const char *names[]={"LEFT","RIGHT","EXAMPLE"};
    uint8_t list[115]={12,1,3}, addr[6];
    for (unsigned i=0;i<3;++i) {
        unsigned role=2-i;
        uint8_t *row=list+3+28*i;
        memcpy(row,names[role],strlen(names[role]));
        row[20]=0x10;row[25]=i+1;row[26]=role;row[27]=role==2;
    }
    uint32_t token=aacp_case_lookup_epoch();
    assert(token && !aacp_case_address(addr));
    assert(!aacp_case_accept(token,list,114));
    const unsigned corrupt[]={0,1,2,3,23,29,30,31,59,86,87,114};
    for (unsigned i=0;i<sizeof(corrupt)/sizeof(corrupt[0]);++i) {
        list[corrupt[i]]^=1;
        assert(!aacp_case_accept(token,list,115));
        list[corrupt[i]]^=1;
    }
    list[56]=1;
    assert(!aacp_case_accept(token,list,115));
    list[56]=2;
    stem_role(2);
    assert(!aacp_case_accept(token,list,115));
    stem_fixture("A3063");
    assert(aacp_case_accept(aacp_case_lookup_epoch(),list,115));
    assert(!aacp_case_lookup_epoch() && aacp_case_address(addr) && !memcmp(addr,list+23,6));
    update_test_bond=false;
    assert(!aacp_case_address(addr));
    update_test_bond=true;
    model_report_for("A3063","9B47a");
    assert(!aacp_case_address(addr) && !aacp_case_lookup_epoch());
}
static void stem_arm(void) {
    stem_fixture("A3063");
    assert(!usb_playback_wanted && aacp_stem_state().flags==3); // Idle, locally owned USB.
    assert(aacp_stem_renew(control_session,42,0) && aacp_stem_state().flags==7);
    aacp_poll();assert(button_zero==1 && !mask_triple);
    stem_press(1);assert(!aacp_stem_state().event);
    aacp_poll();assert(mask_triple==1 && !mask_zero && aacp_stem_state().flags==15);
}
static void test_extended_source_masks_retire_keys_without_claiming_audio(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    const uint8_t masks[]={3,4,6,8,16,32,0x22,0x3f};
    for (unsigned i=0;i<sizeof(masks);++i) {
        stem_arm();route_source(local_host,2);route_devices(true);aacp_poll();stem_press(1);
        assert(aacp_media_controls_owned() && aacp_stem_state().event==7);
        uint32_t epoch=aacp_media_controls_epoch();
        route_source(phone,masks[i]);
        assert(!aacp_media_controls_owned() && !aacp_stem_state().event);
        assert(aacp_media_controls_epoch()!=epoch && aacp_audio_owned() && !foreign_call);
        epoch=aacp_media_controls_epoch();
        route_source(phone,masks[i]);
        assert(aacp_media_controls_epoch()==epoch);
        route_source(local_host,6);
        assert(!aacp_media_controls_owned());
        route_source(phone,2);
        assert(!aacp_audio_owned() && !aacp_media_controls_owned());
        route_source(local_host,0x22);
        assert(!aacp_audio_owned() && !routing.pending);
    }
    cold_read_fixture();route_devices(true);route_source(phone,0x22);
    ++now;route_source(phone,0); // Delayed snapshot in the same source-read window.
    pc_play_for(AUTO_IDLE_SETTLE_MS);
    assert(!route_claims && !routing.pending && aacp_other_host_audio_active());
    now+=SOURCE_REPLY_MS;route_source(phone,0);
    assert(!aacp_other_host_audio_active() && !aacp_audio_owned() && !routing.pending);
    route_source(phone,1);route_source(phone,0x03);route_source(local_host,0x22);
    assert(foreign_call && !aacp_media_controls_owned() && !aacp_audio_owned());
}
static char stem_row[256];
static int stem_capture(const char *format, ...) {
    va_list args;
    va_start(args,format);
    int n=vsnprintf(stem_row,sizeof(stem_row),format,args);
    va_end(args);
    assert(n>0 && (size_t)n<sizeof(stem_row));
    return n;
}
static void test_stem_diagnostics(void) {
    stem_arm(); // one report before the mask was sent, not queued
    stem_press(0); // invalid bud
    stem_press(1);
    uint32_t seq=stem.sequence;
    aacp_route_history_report(stem_capture,2);
    assert(strstr(stem_row,"lease=1 mask=2 changes=1 rx=2 queued=1 ack=0 "));
    assert(strstr(stem_row," bud=1 mode_rev=0 gate_rev=0"));
    assert(stem.count==1 && aacp_stem_renew(control_session,42,seq));
    assert(aacp_stem_renew(control_session,42,seq));
    aacp_stem_stop(42);
    aacp_poll();
    stem_press(2);
    aacp_route_history_report(stem_capture,2);
    assert(strstr(stem_row,"lease=0 mask=1 changes=2 rx=3 queued=1 ack=1 "));
    aacp_disconnect();
    aacp_route_history_report(stem_capture,2);
    assert(strstr(stem_row,"lease=0 mask=0 changes=0 rx=0 queued=0 ack=0 last_ms=0 bud=0 "));
}
static void test_shared_unrequested_uplink(void) {
    stem_fixture("A3063");route_devices(true);
    uint8_t packet[29]={4,0,4,0,0x58,0,1,0};
    packet[26]=2;
    now=3000;
    aacp_route_key_event(0x46,true);
    now=3100;
    audio(packet,aacp_cid,sizeof(packet));drain();
    assert(aacp_mic_standby_drain());
    for (unsigned i=0;i<2;++i) {
        now+=AACP_MIC_DRAIN_MS;
        audio(packet,aacp_cid,sizeof(packet));aacp_poll();drain();
    }
    assert(stops==2 && !starts && !decoded && !playback_aborts && !playback_repairs);
    assert(!aacp_cid && aacp_connect_timer.active && !aacp_mic_active());
    aacp_route_history_report(stem_capture,3);
    assert(strstr(stem_row,"key_ms=3000 op=70 owned=1 ") && strstr(stem_row," stray_ms=3100 "));

    stem_fixture("A3063");route_devices(true);
    now=9000;request_capture();now+=35;drain();
    assert(starts==1 && !aacp_mic_standby_drain());
    aacp_route_history_report(stem_capture,3);
    assert(strstr(stem_row,"usb_open_ms=9000 mic_start_ms=9035 owner=1 "));
    close_capture();drain();quiet_after_stop();
    assert(playback_repairs==1);
}
static void test_stem_selective_wire_and_lease(void) {
    stem_fixture("A3056"); // Conversation Awareness alone does not support both actions.
    aacp_poll();assert(!aacp_stem_state().flags && !aacp_stem_renew(control_session,42,0));
    assert(!button_zero && !mask_zero && !mask_triple);
    for (unsigned i=0;i<2;++i) {
        stem_fixture(i ? "A3049" : "A2699"); // Pro 2 variants: selective control only.
        assert(aacp_stem_renew(control_session,42,0));aacp_poll();
        assert(!button_zero && mask_triple==1);
        aacp_stem_stop(42);aacp_poll();assert(mask_zero==1);
    }
    stem_fixture("A3063");
    // A cold boot cannot assume firmware cleared the previous USB client's mask.
    aacp_poll();aacp_poll();assert(button_zero==1 && mask_zero==1 && !mask_triple);
    for(unsigned i=0;i<100;++i) {now+=25;aacp_poll();}
    assert(button_zero==1 && mask_zero==1 && !mask_triple);
    assert(!aacp_stem_renew(control_session,0,0) && !aacp_stem_renew(control_session+1,42,0));
    assert(aacp_stem_renew(control_session,42,0));aacp_poll();
    assert(mask_triple==1 && button_zero==1 && !aacp_tx_count);
    unsigned before=security_checks;
    for(unsigned i=0;i<24;++i) {++now;aacp_poll();}
    assert(security_checks==before);
    ++now;aacp_poll();assert(security_checks==before+1);
    now+=2700;assert(aacp_stem_renew(control_session,42,0));aacp_poll();
    assert(mask_triple==1 && !setting_sends && !setting_pending && !research_pending);
    stem_press(1);
    now+=2999;aacp_poll();assert(aacp_stem_state().owner==42 && mask_zero==1);
    ++now;aacp_poll();assert(!aacp_stem_state().owner && mask_zero==2);
    stem_press(2);now+=3000;aacp_poll();assert(!aacp_stem_state().sequence && mask_zero==2);
}
static void test_stem_exact_reports_and_fifo(void) {
    stem_arm();
    uint8_t p[]={4,0,4,0,0x19,0,7,1,0};
    for (unsigned n=0;n<8;++n) aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,p,n);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,p,9);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid+1,p,8);
    for (unsigned i=0;i<6;++i) {
        p[i]^=0x80;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,p,8);p[i]^=0x80;
    }
    for (unsigned i=0;i<10;++i) if(i!=7) {
        p[6]=i;aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,p,8);
    }
    stem_press(0);stem_press(3);assert(!aacp_stem_state().event);
    now=UINT32_MAX-100;
    assert(aacp_stem_renew(control_session,42,0));aacp_poll();aacp_poll();
    stem.sequence=UINT32_MAX;
    stem_press(1);now+=120;stem_press(2);stem_press(1);stem_press(2);stem_press(2);
    aacp_stem_state_t first=aacp_stem_state();
    assert(first.event==7 && first.bud==1 && first.sequence==1 && first.age_ms==120);
    assert(!aacp_stem_renew(control_session,43,first.sequence));aacp_stem_stop(43);
    assert(aacp_stem_renew(control_session,42,0) && aacp_stem_state().sequence==first.sequence);
    for (unsigned i=0;i<4;++i) {
        aacp_stem_state_t head=aacp_stem_state();
        assert(head.event==7 && head.bud==1+i%2 && head.sequence==i+1);
        assert(aacp_stem_renew(control_session,42,head.sequence));
        assert(aacp_stem_renew(control_session,42,head.sequence)); // Lost USB response and retry.
    }
    aacp_stem_state_t empty=aacp_stem_state();
    assert(!empty.event && !empty.bud && !empty.sequence && !empty.age_ms);
    stem_press(1);now+=1000;stem_press(2);
    now+=499;assert(aacp_stem_state().age_ms==1499);
    ++now;assert(aacp_stem_state().bud==2 && aacp_stem_state().age_ms==500);
    now+=1000;assert(!aacp_stem_state().event && aacp_stem_state().owner==42);
}
static void test_stem_previous(void) {
    const uint8_t phone[]={20,21,22,23,24,25};
    stem_arm();stem_press(1);stem_press(2);
    uint32_t first=aacp_stem_state().sequence;
    assert(aacp_stem_previous(control_session,42,0)==DONGLE_RPC_ERROR_STALE);
    assert(aacp_stem_previous(control_session,43,first)==DONGLE_RPC_ERROR_STALE);
    assert(aacp_stem_previous(control_session+1,42,first)==DONGLE_RPC_ERROR_STALE);
    assert(aacp_stem_previous(control_session,42,first+1)==DONGLE_RPC_ERROR_STALE);
    assert(!previous_keys && !previous_cancels && aacp_stem_state().sequence==first);
    now+=1499;
    assert(!aacp_stem_previous(control_session,42,first));
    assert(previous_keys==1 && previous_cancels==1 && previous_lifetime==1);
    uint32_t second=aacp_stem_state().sequence;
    assert(second && second!=first && aacp_stem_state().bud==2);
    assert(aacp_stem_previous(control_session,42,first)==DONGLE_RPC_ERROR_STALE);
    ++now;
    assert(aacp_stem_previous(control_session,42,second)==DONGLE_RPC_ERROR_STALE);
    assert(previous_keys==1 && previous_cancels==1);
    now+=1499;stem_press(2);
    assert(!aacp_stem_previous(control_session,42,aacp_stem_state().sequence));
    assert(previous_keys==2 && previous_lifetime==1);
    ++now;assert(!aacp_stem_state().owner); // Previous never extended the lease.

    stem_arm();route_devices(true);aacp_poll();stem_press(1);
    first=aacp_stem_state().sequence;assert(first);
    route_devices(true);assert(aacp_stem_state().sequence==first);
    route_devices(false); // The PC keeps the lease, but the old press belongs to the two-host route.
    assert(aacp_stem_previous(control_session,42,first)==DONGLE_RPC_ERROR_STALE);
    assert(!previous_keys && !aacp_stem_state().event && aacp_stem_state().owner==42);
    stem_press(2);second=aacp_stem_state().sequence;assert(second && second!=first);
    assert(!aacp_stem_previous(control_session,42,second) && previous_keys==1);

    for(unsigned change=0;change<7;change++) {
        stem_arm();now+=2500;stem_press(2);first=aacp_stem_state().sequence;assert(first);
        switch(change) {
            case 0: now+=500;break; // Lease expired while the press itself is still fresh.
            case 1: usb_generation+=2;break;
            case 2: usb_capture_epoch+=2;break;
            case 3: phone_controls=true;break;
            case 4: headset_call=true;break;
            case 5: route_source(phone,2);break;
            case 6: stem_role(2);break;
        }
        unsigned cancels=previous_cancels;
        assert(aacp_stem_previous(control_session,42,first)==DONGLE_RPC_ERROR_STALE);
        assert(!previous_keys && previous_cancels==cancels);
    }
}
static void test_stem_grants_and_route_fences(void) {
    stem_fixture("A3063");
    assert(aacp_setting_write(1,0)==DONGLE_ACCEPTED);
    assert(aacp_stem_renew(control_session,42,0));aacp_poll();
    assert(aacp_tx_count==1 && !button_zero);
    drain();assert(aacp_setting_take()==1);
    now+=25;aacp_poll();assert(button_zero==1);
    stem_grant=false;aacp_poll();assert(!mask_triple && !aacp_tx_count);
    stem_grant=true;send_result=1;now+=25;aacp_poll();stem_press(1);
    assert(!mask_triple && !aacp_stem_state().event && !aacp_tx_count);
    send_result=0;now+=25;aacp_poll();assert(mask_triple==1 && button_zero==1);
    stem_grant=false;now+=3000;aacp_poll();assert(!aacp_stem_state().owner);
    assert(aacp_stem_renew(control_session,99,0));
    stem_press(1);assert(!aacp_stem_state().event);
    stem_grant=true;aacp_poll();assert(mask_zero==1 && mask_triple==1);
    aacp_poll();assert(mask_triple==2 && !aacp_stem_state().event);

    stem_fixture("A3063");assert(aacp_stem_renew(control_session,42,0));aacp_poll();
    // Handoff in the gap between the two controls cannot activate a stale mask.
    route_owned(false);aacp_poll();assert(!mask_triple && !aacp_stem_state().owner);
    for (unsigned kind=0;kind<11;++kind) {
        stem_arm();stem_press(1);
        switch(kind) {
            case 0: usb_generation+=2;break; // Removed and returned between polls.
            case 1: usb_capture_epoch+=4;break;
            case 2: headset_call=true;break;
            case 3: phone_media=true;break;
            case 4: phone_pending=true;break;
            case 5: phone_controls=true;break;
            case 6: usb_capture_wanted=true;break;
            case 7: route_source(local_host,1);break;
            case 8: media_host=false;break;
            case 9: ++media_device[5];break;
            case 10: usb_generation=2;break;
        }
        stem_press(2);aacp_poll();assert(mask_zero==1 && !aacp_stem_state().owner);
        assert(!aacp_stem_state().event && !aacp_stem_renew(control_session,42,1));
    }
    stem_arm();route_source(local_host,2);stem_press(1);
    route_devices(true); // A second host can select its own 0x39 without acquiring media.
    assert(!aacp_stem_state().event && aacp_stem_state().flags==7);
    aacp_poll();assert(mask_triple==2 && !mask_zero && aacp_media_controls_owned());
    for(unsigned i=0;i<5;++i) {
        now+=50;route_devices(true);route_source(local_host,2);aacp_poll();
        assert(mask_triple==2 && !route_claims && !route_hijacks);
    }
    stem_press(1);
    assert(aacp_stem_state().event==7 && !aacp_other_host_audio_active());
    const uint8_t phone[]={20,21,22,23,24,25};
    route_source(phone,2);aacp_poll();stem_press(2);
    assert(mask_zero==1 && !aacp_stem_state().owner && !aacp_stem_renew(control_session,42,0));
    assert(!aacp_stem_state().event && !route_claims && !route_hijacks);
    route_source(phone,0);
    assert(!aacp_stem_renew(control_session,42,0)); // Phone silence is not a grant.
    assert(aacp_takeover_request(peer));route_steps();
    route_source(local_host,2);aacp_poll(); // Local Media alone confirms a pending PC return.
    assert(aacp_audio_owned() && !aacp_other_host_audio_active() && aacp_stem_state().flags==3);
    stem_press(2);assert(aacp_stem_renew(control_session,42,0));aacp_poll();
    assert(mask_triple==3 && !aacp_stem_state().event); // New lease, no old or unarmed presses.
    stem_press(1);assert(aacp_stem_state().bud==1);
}
static void test_stem_control_boundaries(void) {
    stem_fixture("A3063");
    usb_capture_wanted=true;
    atomic_store(&rejected_usb_request,usb_mic_request_generation());
    assert(!aacp_mic_requested()); // Failed start, but the host still wants capture.
    assert(!aacp_stem_renew(control_session,42,0));
    stem_arm();stem_press(1);
    uint32_t visit=aacp_media_controls_epoch();
    uint8_t foreign[]={4,0,4,0,0x2e,0,0,0,1,20,21,22,23,24,25,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,foreign,sizeof(foreign));
    assert(aacp_audio_owned() && !aacp_media_controls_owned() && !aacp_stem_state().owner);
    assert(previous_cancels==1);
    assert(aacp_media_controls_epoch()!=visit && !route_claims && !route_hijacks);
    route_source(local_host,2);aacp_poll();
    assert(aacp_media_controls_owned() && mask_zero==1 && !aacp_stem_state().event);
    visit=aacp_media_controls_epoch();assert(aacp_takeover_request(peer));
    assert(aacp_audio_owned() && !aacp_media_controls_owned() && aacp_media_controls_epoch()!=visit);
    stem_fixture("A3063");stem_role(0);
    assert(!aacp_stem_renew(control_session,42,0));stem_role(1);
    update_test_bond=false;assert(!aacp_stem_renew(control_session,42,0));update_test_bond=true;
    fixture_security=0;assert(!aacp_stem_renew(control_session,42,0));fixture_security=LEVEL_2;
    remote_mtu=10;assert(!aacp_stem_renew(control_session,42,0));
    stem_arm();stem_press(1);
    uint8_t swap[]={4,0,4,0,0x47,0};
    audio(swap,aacp_cid,sizeof(swap));swap[4]=0x48;audio(swap,aacp_cid,sizeof(swap));
    stem_press(2);aacp_poll();assert(!aacp_stem_state().owner && !mask_zero);
    stem_role(1); // The same primary returned. Re-establish the baseline and clear first.
    assert(aacp_stem_renew(control_session,42,0));aacp_poll();assert(button_zero==2);
    aacp_poll();assert(mask_zero==1 && mask_triple==1);aacp_poll();
    assert(mask_triple==2 && !aacp_stem_state().event);
    stem_press(2);stem_role(2);assert(!aacp_stem_state().owner && !aacp_stem_state().event);
    stem_arm();stem_press(1);uint32_t old=control_session;
    uint16_t old_cid=aacp_cid;
    event(L2CAP_EVENT_CHANNEL_CLOSED,old_cid);
    assert(!aacp_stem_state().flags && !aacp_stem_state().owner && !mask_zero);
    next_cid=old_cid;fire(&aacp_connect_timer);opened(aacp_cid,0,peer);drain();control(aacp_cid);
    model_report_for("A3063","9B47");stem_role(1);
    assert(old_cid==aacp_cid && old!=control_session && !aacp_stem_renew(old,42,0));
    stem_press(2);aacp_poll();aacp_poll();
    assert(button_zero==2 && mask_zero==1 && !aacp_stem_state().event);
    assert(aacp_stem_renew(control_session,42,0));aacp_poll();
    assert(mask_triple==2 && !aacp_stem_state().event);aacp_disconnect();
    assert(mask_zero==2 && !aacp_stem_state().owner);
}
#if AIRPODS_HEAD_TRACKING
#ifndef AACP_RPC_INTEGRATION_TEST
static void heart_fixture(void) {
    motion_lease = false;
    stem_fixture("A3063");
    aacp_poll(); aacp_poll(); // Complete the unrelated stem baseline first.
    heart_starts = heart_stops = heart_enables = heart_disables = 0;
}

static void heart_activate(unsigned owner, bool bind) {
    aacp_heart_rate_state_t state;
    unsigned before = sends;
    assert(!aacp_heart_rate_request(DONGLE_HEART_RATE_ACTION_START, control_session, owner, &state));
    assert(state.flags==3 && state.owner==owner && !state.sequence && !state.bpm && !state.age_ms);
    assert(heart_rate_armed() && sends==before && !aacp_tx_count);
    stem_grant=false; aacp_poll(); assert(sends==before);
    stem_grant=true;
    for (unsigned step=0; step<4; ++step) {
        bool caps = step & 1;
        uint8_t expected[16]={caps?4:0,0,step<2?0:4,0,1,0,caps?0:3};
        aacp_poll();
        assert(sends==before+step+1 && sensor_size==(caps?7:16) && !memcmp(sensor_tx,expected,sensor_size));
        now += caps ? 219 : 179;
        aacp_poll(); assert(sends==before+step+1);
        ++now;
    }
    aacp_poll(); assert(heart_enables==1);
    now+=119; aacp_poll(); assert(sends==before+5);
    ++now; aacp_poll();
    assert(sensor_size==16 && sensor_tx[14]==0x22 && !sensor_tx[15] && !heart_starts);
    if (!bind) return;
    audio((uint8_t*)heart_announcement,aacp_cid,sizeof(heart_announcement));
    assert(heart_rate_bound()); aacp_poll();
    assert(heart_starts==1 && !heart_stops && !heart_disables);
}

static void test_heart_rate_lease(void) {
    aacp_heart_rate_state_t state;
    heart_fixture();
    model_report_for("A3063","8A123");
    assert(!aacp_heart_rate_request(0,0,0,&state) && !state.flags && state.session==control_session);
    assert(aacp_heart_rate_request(1,control_session,41,&state)==DONGLE_RPC_ERROR_UNSUPPORTED);
    model_report_for("A3047","9A348");
    assert(aacp_heart_rate_request(1,control_session,41,&state)==DONGLE_RPC_ERROR_UNSUPPORTED);
    model_report_for("A3063","9A348");
    assert(aacp_heart_rate_request(1,control_session+1,41,&state)==DONGLE_RPC_ERROR_STALE);
    motion_lease=true;
    assert(aacp_heart_rate_request(1,control_session,41,&state)==DONGLE_RPC_ERROR_BUSY);
    motion_lease=false;
    headset_call=true;
    assert(aacp_heart_rate_request(1,control_session,41,&state)==DONGLE_RPC_ERROR_BUSY);
    headset_call=false;
    assert(!heart_rate_armed() && !heart_enables);
    aacp_poll(); aacp_poll(); // Model change also resets the stem baseline.
    now=UINT32_MAX-500;
    heart_activate(41,true);
    uint32_t epoch=aacp_heart_rate_epoch();
    assert(aacp_heart_rate_current(epoch));
    uint8_t sample[40]={4,0,4,0,0x17,0,0,0,0x10,0,28,0,8,4,16,1,
                        0x3a,22,8,20,0x1a,18,1,72,160,[37]=0x10};
    audio(sample,aacp_cid,sizeof(sample));
    assert(!aacp_heart_rate_request(0,0,0,&state) && state.flags==1 && !state.owner && !state.sequence && !state.bpm);
    assert(aacp_heart_rate_request(1,control_session,42,&state)==DONGLE_RPC_ERROR_BUSY);
    assert(aacp_heart_rate_request(2,control_session,42,&state)==DONGLE_RPC_ERROR_STALE);
    assert(aacp_heart_rate_request(3,control_session,42,&state)==DONGLE_RPC_ERROR_STALE);
    now+=1000;
    assert(!aacp_heart_rate_request(2,control_session,41,&state));
    assert(state.flags==7 && state.owner==41 && state.sequence==1 && state.bpm==72 && state.age_ms==1000);
    now+=1499;
    assert(!aacp_heart_rate_request(2,control_session,41,&state) && state.age_ms==2499 && state.sequence==1);
    ++now;
    assert(!aacp_heart_rate_request(2,control_session,41,&state));
    assert(state.flags==3 && !state.bpm && !state.sequence && !state.age_ms);
    now+=2500;
    assert(aacp_heart_rate_request(2,control_session,41,&state)==DONGLE_RPC_ERROR_STALE);
    assert(!heart_rate_armed() && !aacp_heart_rate_current(epoch));
    stem_grant=false; aacp_poll(); assert(!heart_stops && !heart_disables);
    stem_grant=true; aacp_poll(); assert(heart_stops==1 && heart_disables==1);
    assert(aacp_heart_rate_request(1,control_session,41,&state)==DONGLE_RPC_ERROR_STALE);
    assert(!aacp_heart_rate_request(1,control_session,42,&state));
    assert(!aacp_heart_rate_request(3,control_session,42,&state));
    assert(state.flags==1 && !state.owner && !state.bpm && !state.sequence);
    aacp_poll(); assert(!heart_rate_armed() && heart_starts==1 && heart_stops==1);
}

static void test_heart_rate_revocation(void) {
    aacp_heart_rate_state_t state;
    uint8_t withdrawn[]={4,0,4,0,0x17,0,0,0,0x10,0,8,0,8,5,16,3,0x32,2,8,20};
    for (unsigned scenario=0; scenario<10; ++scenario) {
        uint32_t owner=100+scenario;
        heart_fixture();
        heart_activate(owner,true);
        uint32_t epoch=aacp_heart_rate_epoch();
        switch (scenario) {
            case 0: stem_role(2); stem_role(1); break;
            case 1: routing_authority(false); routing_authority(true); break;
            case 2: ++rpc_generation; break;
            case 3: usb_capture_epoch+=2; assert(!aacp_heart_rate_current(epoch)); break;
            case 4: motion_lease=true; assert(!aacp_heart_rate_current(epoch)); break;
            case 5: headset_call=true; break;
            case 6: audio(withdrawn,aacp_cid,sizeof(withdrawn)); break;
            case 7: assert(!aacp_heart_rate_request(3,control_session,owner,&state)); break;
            case 8: usb_generation+=2; assert(!aacp_heart_rate_current(epoch)); break;
            case 9: aacp_disconnect(); break;
        }
        aacp_poll();
        assert(!heart_rate_armed() && !aacp_heart_rate_current(epoch));
        assert(heart_stops==(scenario>=2) && heart_disables==heart_stops);
        motion_lease=headset_call=false;
        assert(aacp_heart_rate_request(2,control_session,owner,&state));
        aacp_poll(); assert(heart_starts==1 && !heart_rate_armed());
    }
    heart_fixture();
    heart_activate(200,false);
    for (now=2000; now<12000; now+=2000)
        assert(!aacp_heart_rate_request(2,control_session,200,&state) && state.flags==3);
    aacp_poll();
    assert(!heart_rate_armed() && heart_disables==1 && !heart_starts && !heart_stops);
}
#endif

static void test_motion_retirement_during_capture(void) {
    uint8_t retired[] = {4,0,4,0,0x17,0,0,0,0x10,0,8,0,8,1,16,3,0x32,2,8,16};
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        fixture(); ready(); model_report_for("A3063","9B47");
        motion_lease = stem_grant = true;
        aacp_poll();
        audio((uint8_t *)motion_announcement, aacp_cid, sizeof(motion_announcement));
        aacp_poll();
        assert(head_motion_status().service == 16 && head_motion_status().rate_hz == HEAD_MOTION_GAME_MAX_HZ);
        unsigned split = scenario == 2 ? 15 : 0;
        if (split) audio(retired, aacp_cid, split);
        usb_capture_wanted = true;
        if (scenario == 2) atomic_store(&rejected_usb_request, usb_mic_request_generation());
        if (scenario) {
            aacp_poll();
            assert(head_motion_status().stage == 4); // First stop sent.
        }
        unsigned before = sends;
        audio(retired + split, aacp_cid, sizeof(retired) - split);
        assert(!head_motion_status().service && sends == before);
        motion_lease = false;
    }
}
#endif

int main(void) {
#if AIRPODS_HEAD_TRACKING
    test_motion_retirement_during_capture();
#ifndef AACP_RPC_INTEGRATION_TEST
    test_heart_rate_lease();
    test_heart_rate_revocation();
#endif
#endif
    test_delayed_setting_guards();
    test_delayed_hearing_guards();
    test_gain_swipe_idle_requires_live_hearing_controls();
    test_shared_start_rejection();
    test_mic_repair_idle_probe();
    test_shared_unrequested_uplink();
    test_silent_mode_write_retires_only_its_baseline();
    test_extended_source_masks_retire_keys_without_claiming_audio();
    test_stem_diagnostics();
    test_case_binding();
    test_stem_selective_wire_and_lease();
    test_stem_exact_reports_and_fifo();
    test_stem_previous();
    test_stem_grants_and_route_fences();
    test_stem_control_boundaries();
    test_explicit_connect_rearms_exhausted_control_channel();
    fixture();ready();
    const uint8_t update_role_packet[]={4,0,4,0,8,0,2,0,0,0};
    uint8_t update_packet[]={4,0,4,0,0x4f,0,6,0,0,0,0,0,0,1};
    assert(!aacp_update_mtu(peer));
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,(uint8_t*)update_role_packet,sizeof(update_role_packet));
    assert(aacp_update_mtu(peer)==remote_mtu);
#if AIRPODS_HEAD_TRACKING
    uint8_t config[]={4,0,4,0,0x55,0,1,1,0,50};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid+1,config,sizeof(config));
    config[5]=1;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,config,sizeof(config));
    assert(!head_motion_status().advertised_valid);
    config[5]=0;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,config,sizeof(config));
    assert(head_motion_status().advertised_valid && head_motion_status().advertised==50);
    assert(head_motion_status().primary==2 && !head_motion_status().rate_hz);
#endif
    unsigned cancelled=update_cancelled;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,(uint8_t*)update_role_packet,sizeof(update_role_packet));
    assert(update_cancelled==cancelled);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid+1,update_packet,sizeof(update_packet));
    assert(!update_ingress);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,update_packet,sizeof(update_packet));
    assert(update_ingress==1);
    update_test_bond=false;assert(!aacp_update_mtu(peer));update_test_bond=true;
    fixture_security=0;assert(!aacp_update_mtu(peer));fixture_security=LEVEL_2;
    uint8_t swap[]={4,0,4,0,0x47,0,0,0,0,0};
    unsigned prior_sends=sends;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid+1,swap,6);
    swap[5]=1;
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,swap,6);
    assert(update_cancelled==cancelled && aacp_update_mtu(peer));
    swap[5]=0;
    for (unsigned i=0;i<2;++i) {
        swap[4]=0x47+i;
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,swap,i?10:6);
        assert(update_cancelled==cancelled+1 && !aacp_update_mtu(peer));
#if AIRPODS_HEAD_TRACKING
        assert(!head_motion_status().primary && !head_motion_status().advertised_valid);
#endif
        aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,(uint8_t*)update_role_packet,sizeof(update_role_packet));
        assert(aacp_update_mtu(peer)==remote_mtu && sends==prior_sends && !aacp_tx_count);
        cancelled=update_cancelled;
    }
    uint8_t unknown_role[]={4,0,4,0,8,0,0,0,1,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,unknown_role,sizeof(unknown_role));
    assert(!aacp_update_mtu(peer) && update_cancelled==cancelled+1);
#if AIRPODS_HEAD_TRACKING
    assert(head_motion_status().primary==2);
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,config,sizeof(config));
    assert(head_motion_status().advertised_valid);
#endif
    cancelled=update_cancelled;
    uint8_t changed_role[]={4,0,4,0,8,0,1,0,0,0};
    aacp_packet_handler(L2CAP_DATA_PACKET,aacp_cid,changed_role,sizeof(changed_role));
    assert(update_cancelled==cancelled+1);aacp_disconnect();assert(!aacp_update_mtu(peer));
#if AIRPODS_HEAD_TRACKING
    assert(!head_motion_status().primary && !head_motion_status().advertised_valid);
#endif
    test_case_information_is_current_and_read_only();
    test_late_automatic_grant_skips_unsent_fallback();
    test_peer_idle_cannot_end_an_unlisted_stream();
    test_short_sound_after_idle_supersedes_queued_source_read();
    test_phone_takeover_after_media_keeps_release_evidence();
    test_short_phone_sound_return_crosses_tick();
    test_short_sound_across_notification_refresh();
    test_named_media_precedes_host_list();
    test_pause_soon_after_same_phone_media_snapshot();
    test_solicited_source_snapshot_and_topology();
    test_cold_bud_idle();
    test_two_host_bud_idle();
    test_cold_scan_expires_without_another_advertisement();
    test_cold_idle_through_pc_quiet();
    test_preopen_l2cap_is_retired_only_after_the_stack_completes();
    test_cold_link_attaches_without_claiming_the_only_listed_phone();
    test_automatic_multipoint();
    test_startup_wire_and_service_acceptance();
    test_startup_rejects_unparsed_readiness();
    test_startup_fallback_is_bounded_and_preserves_queue_room();
    test_startup_retired_channel_cannot_accept_or_retry();
    test_peer_close_retires_before_the_only_response();
    test_peer_close_releases_cold_scan_before_response();
    test_peer_close_retires_active_microphone_without_stop();
    test_peer_close_validates_framing_and_preserves_opaque_word();
    test_peer_close_finishes_on_failure_timeout_and_replacement();
    test_connection_permission_is_peer_bound_and_expires();
    test_recovery_budget_counts_consecutive_failures();
    test_routing_send_rechecks_intent();
    test_takeover_intent_survives_passive_reports();
    test_source_none_is_known_without_ownership();
    test_update_protects_named_media_before_first_device_list();
    test_foreign_call_protects_current_peer();
    test_only_confirmed_replacement_music_retires_departed_caller();
    test_foreign_call_cancels_queued_takeover();
    test_foreign_call_resets_with_control_peer();
    test_cancelled_unowned_request_rejects_late_ownership();
    test_routing_authority_and_explicit_takeover();
    test_microphone_consumer_ownership();
    test_call_capture_wire_flow();
    test_usb_duplex_native_cadence();
    test_usb_duplex_headroom_scope();
    test_playback_gate_and_repair_receipt();
    test_repair_failure_and_late_uplink_are_bounded();
    test_failed_repair_retires_only_the_held_usb_request();
    test_revoked_repair_does_not_wait_on_a_cancelled_receipt();
    test_handshake_and_decoder_gate();
    test_usb_cancel_and_stop_are_not_lost();
    test_stale_channel_events();
    test_bounded_connect_and_send_timeouts();
    test_primary_swap_breaks_mic_clock_once_per_boundary();
    test_microphone_wire_timing();
    test_audio_requires_complete_current_requested_sdu();
    test_watchdog_is_bounded_and_cancelable();
    test_reconnect_never_invents_microphone_demand();
    test_unwanted_uplink_retries_stop_then_closes();
    test_gap_and_wrap_clear_predictor_history();
    test_short_events_cannot_change_channel();
    test_usb_irq_cancel_precedes_main_loop_notification();
    test_reopened_usb_cancels_the_old_start();
    test_reopened_usb_retires_running_capture_before_main();
    test_close_has_one_stop_and_preserves_drain_retry();
    test_late_stop_retry_cannot_drain_reopened_mic();
    test_late_uplink_before_reopen_grant();
    test_worker_reset_ack_and_timeout();
    test_queued_frames_do_not_feed_decode_watchdog();
    test_full_pcm_queue_does_not_restart_capture();
    test_worker_fault_and_reset_after_start_queued();
    test_queued_start_reset_releases_the_channel();
    test_host_controls_preserve_mic_capacity_and_readback();
    test_research_lifecycle_and_cache();
    test_research_allowed_packets();
    test_charge_window_is_scoped_to_one_live_control_session();
    test_settings_exclude_heart_rate();
    test_read_only_hearing_support();
    test_eq_cache_and_guarded_writes();
    test_queued_eq_cannot_overwrite_a_replaced_or_invalidated_baseline();
    test_typed_settings_and_confirmation();
    test_default_and_cached_snapshots_keep_legacy_ids();
    test_accessory_choices_before_metadata();
    test_typed_setting_owner_lifecycle();
    test_hold_cycle_wire_and_assignments();
    test_host_writes_recheck_owner_and_microphone();
    test_typed_setting_timeout_reset_and_retry();
    test_settings_invalid_replacement_and_stale_ear_events();
    test_lid_edges_survive_only_the_same_pair();
    test_pair_keys_and_receive_buffer_policy();
    test_game_buffer_rechecks_route_before_send();
    puts("AACP startup, lifecycle and packet validation passed");
    return 0;
}
