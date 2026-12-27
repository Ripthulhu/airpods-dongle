// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "../src/btstack/volume_sync.h"
#include "../src/btstack/volume_scale.h"
#include "../src/btstack/volume_trace.h"
#include "../src/btstack/volume_authority.h"
#include "../src/tinyusb/media_control.h"
#include "btstack.h"
#include "../src/tinyusb/dongle_control.h"
#include "../src/tinyusb/uac.h"
#include "../src/btstack/btstack_hci.h"
#include "../src/btstack/btstack_aacp.h"
#include "../src/btstack/btstack_avdtp_source.h"
#include "../src/btstack/phone_sink.h"
// The production unit src/btstack/bluetooth_volume.c is linked; its state is test-visible.
#include "../src/btstack/bluetooth_volume.h"
#include "../src/btstack/media_session.h"
#include "../src/btstack/bluetooth_volume_internal.h"
static avrcp_connection_t connection;
static bool is_usb_streaming,mic,phone_owner,hid_ready,drop_ack;
static bool transfer_pending,drop_transfer,ack_reject,ack_applied,bt_busy;
static bool hold_grant,unmount_during_set;
static uint8_t queued_level;
static int ack_clamp;
static int ack_physical;
static uint8_t transfer_report[3];
static uint32_t now,revision,set_generation;
static uint8_t peer[6]={1,2,3,4,5,6},physical;
static unsigned absolute_sets,send_attempts,keys_up,keys_down,ack_delay,host_delay,host_mode;
static uint8_t gain_writes[128];
static uint32_t gain_write_times[128],last_host_set_at;
static int host_index;
static int16_t host_db256;
static struct {uint16_t avrcp_cid;} media_tracker;
static struct {bool pending;uint32_t due;uint8_t label,level;} ack;
static struct {bool pending;uint32_t due;uint8_t level;int16_t db256;} host_update;
static struct {bool pending;uint32_t due,epoch;uint8_t level;} interim;
static uint32_t registration_generation,event_generation;
static unsigned query_delay,queries;
static unsigned clock_reads;
static bool drop_interim;
static bool audio_owned=true;
static bool accepting=true;
static bool controls_allowed=true;
bool media_session_accepts_incoming(void){return accepting;}
static bool profile_connected=true;
static uint32_t control_generation=1;
bool aacp_audio_owned(void){return audio_owned;}
bool aacp_media_controls_owned(void){return audio_owned && accepting && controls_allowed;}
uint32_t aacp_audio_ownership_epoch(void){return 1;}
uint32_t aacp_media_controls_epoch(void){return 1;}
uint32_t usb_mic_request_generation(void){return 0;}
bool get_a2dp_connected_flag(void){return profile_connected;}
bool get_usb_streaming(void){return is_usb_streaming;}
#ifndef LINKED_USB_VOLUME
bool usb_audio_available(void){return usb_media_generation()&1u;}
#endif
uint32_t dongle_control_client_generation(uint8_t client){assert(client==0);return control_generation;}
enum {SOFTWARE_HOST,HARDWARE_HOST,IGNORING_HOST,FRACTIONAL_HOST};
void dongle_control_available(bool v){(void)v;}
void dongle_rpc_available(bool v){(void)v;}
uint16_t dongle_control_get(uint8_t *p,uint16_t n){(void)p;(void)n;return 0;}
uint16_t dongle_rpc_get(uint8_t *p,uint16_t n){(void)p;(void)n;return 0;}
void dongle_control_set(const uint8_t *p,uint16_t n){(void)p;(void)n;}
void dongle_rpc_set(const uint8_t *p,uint16_t n){(void)p;(void)n;}
uint32_t time_us_32(void){++clock_reads;return now*1000u;}
void tud_hid_report_complete_cb(uint8_t,const uint8_t *,uint16_t);
bool tud_hid_ready(void){return hid_ready && !transfer_pending;}
bool tud_hid_report(uint8_t id,const void *data,uint16_t length){
 assert(id==1 && length==2 && hid_ready && !transfer_pending);
 const uint8_t *p=data;transfer_report[0]=id;transfer_report[1]=p[0];transfer_report[2]=p[1];transfer_pending=true;
 return true;
}
static void complete_report(void){
 if(!transfer_pending || drop_transfer)return;
 uint8_t report[3];memcpy(report,transfer_report,3);transfer_pending=false;
 tud_hid_report_complete_cb(0,report,3);
 const uint8_t *p=report+1;
 unsigned usage=p[0]|(unsigned)p[1]<<8;
 if(usage!=0xe9 && usage!=0xea)return;
 int step=usage==0xe9?1:-1;if(step>0)++keys_up;else ++keys_down;
 if(host_mode!=IGNORING_HOST){host_index+=step*(host_mode==HARDWARE_HOST?8:1);
  if(host_index<0)host_index=0;
  int maximum=host_mode==HARDWARE_HOST?127:25;if(host_index>maximum)host_index=maximum;}
 if(host_mode==HARDWARE_HOST){host_update.pending=true;host_update.due=now+host_delay;host_update.level=(uint8_t)host_index;}
 if(host_mode==FRACTIONAL_HOST){
  int db=(int)host_db256+step*40;
  host_db256=(int16_t)(db< -12800?-12800:db>0?0:db);
  host_update.pending=true;host_update.due=now+host_delay;host_update.db256=host_db256;
 }
 // The model applies OS effects only on completed USB transfer, never submission.
}
bd_addr_t *get_device_addr(void){return (bd_addr_t *)peer;}
#ifndef LINKED_USB_VOLUME
bool usb_host_active(void){return (usb_media_generation()&1u)!=0;}
bool usb_mic_requested(void){return mic;}
#endif
bool aacp_mic_requested(void){return mic;}
bool phone_sink_owns_controls(void){return phone_owner;}
void phone_sink_volume_invalidated(void){}
static unsigned phone_notifications;
static uint8_t phone_level;
void phone_sink_volume_changed(uint8_t n){++phone_notifications;phone_level=n;}
uint32_t btstack_run_loop_get_time_ms(void){return now;}
#ifndef LINKED_USB_VOLUME
uint32_t usb_volume_set_revision(void){return revision;}
uint32_t usb_volume_set_generation(void){return set_generation;}
#endif
static void queue_interim(void){
 if(++registration_generation==0)++registration_generation;
 connection.controller_volume_generation=registration_generation;
 connection.controller_volume_label=(uint8_t)(registration_generation%15+1);
 connection.controller_volume_active=true;connection.controller_volume_interim=false;
 interim.pending=true;interim.due=now+query_delay;interim.epoch=registration_generation;interim.level=physical;++queries;
}
uint8_t avrcp_controller_enable_notification(uint16_t cid,uint8_t event_id){
 assert(cid==sink_volume.cid && event_id==AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
 assert(!connection.controller_volume_active || connection.controller_volume_interim);
 queue_interim();
 return ERROR_CODE_SUCCESS;
}
uint32_t avrcp_controller_volume_event_generation(uint16_t cid){assert(cid==sink_volume.cid);return event_generation;}
static void submit_volume(uint8_t level){
 assert(absolute_sets<128);gain_writes[absolute_sets]=level;gain_write_times[absolute_sets]=now;++absolute_sets;
 ack_applied=false;
 ack.pending=true;ack.due=now+ack_delay;ack.level=level;ack.label=connection.transaction_id;
}
uint8_t avrcp_controller_set_absolute_volume(uint16_t cid,uint8_t level){
 assert(cid==sink_volume.cid && level<=127);++send_attempts;
 if(bt_busy || connection.state==AVCTP_W2_SEND_COMMAND)return 0x0c;
 connection.transaction_id=(uint8_t)((connection.transaction_id+1u)&15u);
 if(hold_grant) {
  connection.state=AVCTP_W2_SEND_COMMAND;connection.wait_to_send=true;
  connection.command_opcode=AVRCP_CMD_OPCODE_VENDOR_DEPENDENT;connection.command_type=AVRCP_CTYPE_CONTROL;
  connection.pdu_id=AVRCP_PDU_ID_SET_ABSOLUTE_VOLUME;queued_level=level;
 } else {
  if (unmount_during_set) usb_media_set_available(false);
  if (connection.controller_volume_can_send(cid,level)) submit_volume(level);
 }
 return 0;
}
static void grant_volume(void){
 assert(connection.wait_to_send);connection.wait_to_send=false;
 if(connection.state!=AVCTP_W2_SEND_COMMAND)return;
 if(!connection.controller_volume_can_send(sink_volume.cid,queued_level)) {
  connection.state=AVCTP_CONNECTION_OPENED;
  return;
 }
 connection.state=AVCTP_W2_RECEIVE_RESPONSE;
 submit_volume(queued_level);
}
avrcp_connection_t *avrcp_get_connection_for_avrcp_cid_for_role(unsigned role,uint16_t cid){
 assert(role==AVRCP_CONTROLLER);return cid==sink_volume.cid?&connection:NULL;
}
// Production handlers/state come from the linked bluetooth_volume.c and media_control.c units.
static void event_epoch(uint8_t subtype,uint8_t ctype,uint8_t value,uint32_t epoch){
 event_generation=epoch;
 if(subtype==AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED) {
  connection.controller_volume_event_generation=epoch;
  if(ctype==AVRCP_CTYPE_RESPONSE_INTERIM) connection.controller_volume_interim=true;
  else if(ctype==AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) connection.controller_volume_active=connection.controller_volume_interim=false;
 }
 uint8_t wire[]={0xc0,5,subtype,7,0,ctype,value};
 assert(bt_volume_controller_event(wire,7)==(sink_volume.cid==7));
}
static void event(uint8_t subtype,uint8_t ctype,uint8_t value){event_epoch(subtype,ctype,value,registration_generation);}
static void changed(uint8_t value){physical=value;event(1,AVRCP_CTYPE_RESPONSE_CHANGED_STABLE,value);queue_interim();}
static void host_set_db(int16_t db256){
 if(host_mode==FRACTIONAL_HOST)host_db256=db256;
 last_host_set_at=now;
 ++revision;set_generation=usb_media_generation();
 set_bt_volume_from_usb(db256,revision,set_generation,now);
}
static void host_set(uint8_t value){host_set_db(bt_volume_to_usb(value));}
static void advance(unsigned milliseconds){
 for(unsigned i=0;i<milliseconds;++i){++now;
  complete_report();
  if(host_update.pending && (int32_t)(now-host_update.due)>=0){
   uint8_t level=host_update.level;host_update.pending=false;
   if(host_mode==FRACTIONAL_HOST)host_set_db(host_update.db256);else host_set(level);}
  if(ack.pending && !drop_ack && (int32_t)(now-ack.due)>=0){
   uint8_t level=ack_clamp<0?ack.level:(uint8_t)ack_clamp,label=ack.label;ack.pending=false;
   if(!ack_reject && !ack_applied)physical=ack_physical<0?level:(uint8_t)ack_physical;
   connection.controller_last_confirmed_transaction_id=label;
   event(2,ack_reject?AVRCP_CTYPE_RESPONSE_REJECTED:AVRCP_CTYPE_RESPONSE_ACCEPTED,level);}
  if(interim.pending && (int32_t)(now-interim.due)>=0){
   uint8_t level=interim.level;uint32_t epoch=interim.epoch;interim.pending=false;
   if(!drop_interim)event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,level,epoch);
  }
  usb_media_task();bt_volume_poll();
  if(host_mode==FRACTIONAL_HOST && _bt_sink_volume_changed && bt_volume_usb_ready()) {
   uint8_t level;if(get_bt_volume(&level))host_db256=bt_volume_to_usb(level);
   _bt_sink_volume_changed=false;
  }
 }
}
static void fixture(uint8_t level,unsigned mode,bool baseline){
 transfer_pending=drop_transfer=false;
 usb_media_set_available(false);usb_media_set_available(true);hid_ready=true;usb_media_task();complete_report();
 memset(&sink_volume,0,sizeof(sink_volume));memset(&usb_volume_relay,0,sizeof(usb_volume_relay));
 memset(&usb_host_volume,0,sizeof(usb_host_volume));volume_observation_revision=0;host_volume_quiet=false;
 connection=(avrcp_connection_t){0};now=revision=set_generation=0;
 absolute_sets=send_attempts=keys_up=keys_down=volume_target_requests=0;ack.pending=host_update.pending=false;
 last_host_set_at=UINT32_MAX;
 ack_delay=host_delay=query_delay=1;queries=0;registration_generation=1;event_generation=0;
 connection.avrcp_cid=7;connection.controller_volume_generation=registration_generation;
 connection.controller_volume_label=1;
 connection.controller_volume_active=true;
 interim.pending=drop_interim=false;
 audio_owned=profile_connected=accepting=true;control_generation=1;
 mic=phone_owner=drop_ack=ack_reject=ack_applied=bt_busy=hold_grant=unmount_during_set=false;ack_clamp=ack_physical=-1;
 is_usb_streaming=true;peer[0]=1;_bt_sink_volume_changed=false;
 host_mode=mode;host_index=mode==HARDWARE_HOST?level:15;physical=level;
 host_db256=bt_volume_to_usb(level);
 bt_volume_select_peer();volume_sync_connection(&sink_volume,7,now);media_tracker.avrcp_cid=7;bt_volume_relay_reset(true);
 if(baseline)event(1,AVRCP_CTYPE_RESPONSE_INTERIM,level);
 bt_volume_poll();advance(5);
}
static void assert_native_volume(void) {
 assert(!keys_up && !keys_down);
}
static void native_swipes_follow_the_owner(void) {
 fixture(47,FRACTIONAL_HOST,true);phone_notifications=0;
 changed(39);advance(20);
 assert(!phone_notifications && host_db256==bt_volume_to_usb(39));
 is_usb_streaming=false;phone_owner=true;changed(31);advance(20);
 assert(phone_notifications==1 && phone_level==31 && host_db256==bt_volume_to_usb(39));
 host_set(119);advance(20);assert(!absolute_sets && physical==31);
 phone_owner=false;is_usb_streaming=true;changed(23);advance(20);
 assert(phone_notifications==1 && host_db256==bt_volume_to_usb(23) && !absolute_sets);
 controls_allowed=false;changed(15);advance(20);
 assert(phone_notifications==1 && host_db256==bt_volume_to_usb(23) && !absolute_sets);
 controls_allowed=true;
 assert_native_volume();
}
static void native_swipes_near_zero(void) {
 // 9B47 has asymmetric end steps. Preserve the exact bud readback on each route.
 const uint8_t levels[]={0,7,15,16,8,1,0};
 for(unsigned phone=0;phone<2;++phone) {
  fixture(47,FRACTIONAL_HOST,true);
  phone_notifications=0;phone_owner=phone;is_usb_streaming=!phone;
  for(unsigned i=0;i<sizeof(levels);++i) {
   changed(levels[i]);advance(250);
   assert(physical==levels[i] && !absolute_sets);
   assert(host_db256==bt_volume_to_usb(phone?47:levels[i]));
   assert(phone_notifications==(phone?i+1:0));
   if(phone)assert(phone_level==levels[i]);
   assert_native_volume();
  }
 }
}
static void accessory_steps_remain_authoritative(void) {
 fixture(47,FRACTIONAL_HOST,true);
 changed(39);advance(250);
 assert(physical==39 && sink_volume.confirmed==39 && host_db256==bt_volume_to_usb(39));
 assert(!absolute_sets && !sink_volume.pending && !sink_volume.inflight);
 is_usb_streaming=false;changed(31);advance(6000);
 assert(physical==31 && host_db256==bt_volume_to_usb(31) && !absolute_sets);
 is_usb_streaming=true;changed(39);advance(250);
 assert(physical==39 && host_db256==bt_volume_to_usb(39) && !absolute_sets);
 assert_native_volume();
 // No automatic maximum headroom write, and no feedback cue before actual bud maximum.
 fixture(127,FRACTIONAL_HOST,true);advance(6000);
 assert(physical==127 && !absolute_sets);
 changed(119);advance(250);assert(physical==119 && host_db256==bt_volume_to_usb(119));
 changed(127);advance(250);assert(physical==127 && host_db256==0 && !absolute_sets);
 fixture(0,FRACTIONAL_HOST,true);advance(6000);assert(!physical && !absolute_sets);
 changed(8);advance(250);assert(physical==8 && host_db256==bt_volume_to_usb(8));
 assert_native_volume();
}
static void host_requests_preserve_exact_db_and_actual_clamps(void) {
 fixture(121,FRACTIONAL_HOST,true);
 // Adjacent fine USB values may map to the same AVRCP level; do not round the host back up.
 host_set_db(-620);advance(20);
 assert(!absolute_sets && host_db256==-620 && !_bt_sink_volume_changed);
 for(unsigned i=1;i<=12;++i) {
  int16_t expected=(int16_t)(-620-(int)i*40);host_set_db(expected);advance(20);
  assert(host_db256==expected && physical==usb_volume_to_bt(expected));
 }
 for(unsigned i=1;i<=12;++i) {
  int16_t expected=(int16_t)(-1100+(int)i*40);host_set_db(expected);advance(20);
  assert(host_db256==expected && physical==usb_volume_to_bt(expected));
 }
 changed(113);advance(250);
 assert(physical==113 && host_db256==bt_volume_to_usb(113));
 unsigned writes=absolute_sets;advance(6000);assert(absolute_sets==writes && physical==113);
 host_set_db(-1000);advance(20);
 assert(host_db256==-1000 && physical==usb_volume_to_bt(-1000));
 event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,physical,++registration_generation);advance(1);
 assert(host_db256==-1000);
 ack_clamp=100;host_set_db(-2000);advance(20);
 assert(physical==100 && host_db256==bt_volume_to_usb(100) && !usb_volume_relay.host_exact);
 assert_native_volume();
 fixture(47,FRACTIONAL_HOST,true);ack_reject=true;host_set(20);advance(20);
 assert(physical==47 && host_db256==bt_volume_to_usb(47) && !sink_volume.pending);
 assert_native_volume();
}
static void native_observations_keep_receive_order(void) {
 for(unsigned managed=0;managed<2;++managed) {
  fixture(47,FRACTIONAL_HOST,true);ack_delay=50;
  if(managed) {
   volume_authority_scope_t scope=bt_volume_authority_scope();
   assert(volume_authority_manage(&usb_host_volume,0,&scope,0,0,0,now)==DONGLE_ACCEPTED);
  }
  host_set(70);
  if(managed) assert(volume_sync_request(&sink_volume,70,false,now));
  advance(1);assert(sink_volume.inflight);
  ack_applied=true;physical=70;
  changed(57);advance(2);
  assert(sink_volume.confirmed==57 && sink_volume.inflight);
  uint32_t observation=volume_observation_revision;advance(100);
  assert(physical==57 && sink_volume.confirmed==57 && volume_observation_revision==observation);
  assert(!usb_volume_relay.readback_pending && !sink_volume.pending && !sink_volume.inflight);
  assert_native_volume();
 }
}
static void accepted_set_fences_pending_interim(void) {
 for(unsigned initial=0;initial<2;++initial) {
  fixture(121,FRACTIONAL_HOST,!initial);query_delay=100;
  if(initial) queue_interim();else changed(121);
  host_set(80);advance(20);assert(physical==80 && sink_volume.confirmed==80);
  uint32_t observation=volume_observation_revision;advance(100);
  assert(physical==80 && sink_volume.confirmed==80 && host_db256==bt_volume_to_usb(80));
  assert(volume_observation_revision==observation && !usb_volume_relay.readback_pending);
  if(initial) {
   // Only the SET acknowledgement established gain. The first return's
   // delayed reading must still be retired on a second takeover.
   audio_owned=false;bluetooth_volume_ownership_lost();
   physical=119;audio_owned=true;advance(55);
   assert(queries==2 && interim.pending);
   audio_owned=false;bluetooth_volume_ownership_lost();
   physical=23;audio_owned=true;advance(500);
   assert(queries==3 && physical==23 && sink_volume.confirmed==23);
  }
  query_delay=1;changed(72);advance(250);
  assert(physical==72 && sink_volume.confirmed==72 && host_db256==bt_volume_to_usb(72));
  assert(absolute_sets==1);assert_native_volume();
 }
 fixture(121,FRACTIONAL_HOST,true);registration_generation=UINT32_MAX-1u;query_delay=100;
 usb_volume_relay.physical_generation=registration_generation;
 changed(121);host_set(80);advance(120);
 assert(sink_volume.confirmed==80 && usb_volume_relay.acknowledged_generation==UINT32_MAX);
 query_delay=1;changed(72);advance(250);
 assert(registration_generation==1 && physical==72 && host_db256==bt_volume_to_usb(72));
 assert_native_volume();
}
static void absent_or_stale_readback_never_restores_gain(void) {
 fixture(47,FRACTIONAL_HOST,false);drop_interim=true;advance(1000);
 assert(queries==1 && !sink_volume.known && !absolute_sets);
 // A late first reading can still establish the baseline. CHANGED alone
 // would be rejected by the controller until this registration is live.
 drop_interim=false;physical=39;event(1,AVRCP_CTYPE_RESPONSE_INTERIM,39);advance(20);
 assert(sink_volume.known && host_db256==bt_volume_to_usb(39) && !absolute_sets);
 fixture(47,FRACTIONAL_HOST,true);drop_interim=true;changed(39);advance(6000);
 assert(physical==39 && !sink_volume.known && !usb_volume_relay.readback_pending && !absolute_sets);
 drop_interim=false;event(1,AVRCP_CTYPE_RESPONSE_INTERIM,39);advance(20);
 assert(sink_volume.known && host_db256==bt_volume_to_usb(39) && !absolute_sets);
 uint32_t older=usb_volume_relay.physical_generation;changed(31);advance(20);
 event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,47,older);advance(20);
 assert(physical==31 && sink_volume.confirmed==31 && host_db256==bt_volume_to_usb(31));
 assert_native_volume();
}
static void repair_notification_without_setting_gain(void) {
 // Losing the initial INTERIM cannot leave the channel deaf until a reconnect.
 fixture(79,FRACTIONAL_HOST,false);advance(350);
 assert(queries==1 && sink_volume.known && sink_volume.confirmed==79 && !absolute_sets);
 // Lose the fresh registration after a stem gesture. A later successful
 // read must publish the actual level even when the old host level differs.
 drop_interim=true;changed(71);advance(100);assert(queries==2);
 drop_interim=false;advance(250);
 assert(queries==3 && physical==71 && sink_volume.known && sink_volume.confirmed==71);
 assert(host_db256==bt_volume_to_usb(71) && !absolute_sets);
 // Both attempts fail. Do not retry indefinitely or replay the previous gain.
 drop_interim=true;changed(63);advance(5000);
 assert(queries==5 && !sink_volume.known && physical==63 && !absolute_sets);
 fixture(79,FRACTIONAL_HOST,true);drop_interim=true;changed(71);advance(100);
 audio_owned=false;bluetooth_volume_ownership_lost();advance(600);
 assert(queries==1 && !absolute_sets);
 drop_interim=false;audio_owned=true;advance(350);
 assert(queries==2 && sink_volume.known && sink_volume.confirmed==71 && !absolute_sets);
 // Do not repair on another channel or put a setter on the wire on its behalf.
 drop_interim=true;changed(63);advance(100);bluetooth_volume_connection_changed(0);
 advance(1000);assert(queries==3 && !absolute_sets);
 assert_native_volume();
}
static void newer_host_requests_and_stale_receipts(void) {
 fixture(47,FRACTIONAL_HOST,true);ack_delay=50;
 host_set(70);advance(1);assert(sink_volume.inflight);
 host_set(20);advance(200);
 assert(physical==20 && sink_volume.confirmed==20 && absolute_sets==2);
 ++revision;uint32_t older=revision,generation=usb_media_generation();++revision;set_generation=generation;
 set_bt_volume_from_usb(-5000,older,generation,now);
 set_bt_volume_from_usb(-5000,revision,generation-2,now);
 assert(!sink_volume.pending && physical==20);
 assert_native_volume();
}
static void pause_reconnect_and_ownership_do_not_replay_gain(void) {
 fixture(47,FRACTIONAL_HOST,true);changed(39);advance(20);is_usb_streaming=false;
 advance(6000);is_usb_streaming=true;advance(20);assert(physical==39 && !absolute_sets);
 volume_sync_connection(&sink_volume,0,now);bt_volume_relay_reset(false);advance(20);
 volume_sync_connection(&sink_volume,7,now);bt_volume_relay_reset(false);
 event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,39,++registration_generation);advance(20);
 assert(physical==39 && host_db256==bt_volume_to_usb(39) && !absolute_sets);
 // A current explicit SET can await AVRCP reconnection, unlike retired automatic repairs.
 volume_sync_connection(&sink_volume,0,now);bt_volume_relay_reset(false);host_set_db(-5000);advance(20);
 assert(!absolute_sets && sink_volume.pending);
 volume_sync_connection(&sink_volume,7,now);bt_volume_relay_reset(false);advance(100);
 assert(physical==usb_volume_to_bt(-5000) && host_db256==-5000 && absolute_sets==1);
 fixture(47,FRACTIONAL_HOST,true);bt_busy=true;host_set(20);advance(20);
 audio_owned=false;volume_sync_connection(&sink_volume,0,now);bt_volume_relay_reset(false);advance(20);
 volume_sync_connection(&sink_volume,7,now);bt_volume_relay_reset(false);
 bt_busy=false;audio_owned=true;advance(6000);
 assert(!absolute_sets && physical==47);
 // An explicit request received while in standby is scoped and deferred until takeover.
 audio_owned=false;host_set(30);advance(20);audio_owned=true;advance(100);
 assert(absolute_sets==1 && physical==30);
 assert_native_volume();
}
static uint8_t host_authority_request(uint8_t client,uint8_t action,uint32_t token,uint8_t level,uint8_t out[24]) {
 uint8_t request[7]={17,action,0,0,0,0,level};dongle_put32(request+2,token);
 uint16_t length=0;uint8_t result=dongle_volume_request(client,request,sizeof(request),out,24,&length);
 if(result==DONGLE_ACCEPTED)assert(length==24);
 return result;
}
static void standby_volume_on_handoff(void) {
 fixture(87,FRACTIONAL_HOST,true);
 audio_owned=false;advance(2);changed(63);advance(20);
 assert(!sink_volume.known && host_db256==bt_volume_to_usb(87) && !absolute_sets);
 audio_owned=true;advance(20);
 assert(sink_volume.known && host_db256==bt_volume_to_usb(63) && !absolute_sets);
 changed(55);advance(20);assert(host_db256==bt_volume_to_usb(55));
 host_set(59);advance(20);assert(physical==59 && absolute_sets==1);

 fixture(87,FRACTIONAL_HOST,true);audio_owned=false;changed(63);advance(20);
 // A newer CHANGED without its corresponding INTERIM invalidates the observation.
 drop_interim=true;changed(55);advance(20);audio_owned=true;advance(20);
 assert(!sink_volume.known && host_db256==bt_volume_to_usb(87) && !absolute_sets);

 fixture(87,FRACTIONAL_HOST,true);audio_owned=false;changed(63);advance(20);
 host_set(47);advance(20);audio_owned=true;advance(20);
 assert(physical==47 && host_db256==bt_volume_to_usb(47) && absolute_sets==1);

 // Reverse the order. A newer native change wins, even if ownership returns
 // between CHANGED and INTERIM or the latter is lost.
 for(unsigned outcome=0;outcome<4;++outcome){
  fixture(87,FRACTIONAL_HOST,true);audio_owned=false;bluetooth_volume_ownership_lost();
  host_set(127);advance(1);drop_interim=outcome==2;changed(23);
  if(outcome==1)audio_owned=true;
  if(outcome==3)host_set(15);
  advance(20);audio_owned=true;advance(20);
  assert(absolute_sets==(outcome==3) && physical==(outcome==3 ? 15 : 23));
  if(outcome==2)assert(!sink_volume.known);
  else assert(sink_volume.known && host_db256==bt_volume_to_usb(physical));
 }

 fixture(87,FRACTIONAL_HOST,true);audio_owned=false;changed(63);advance(20);
 ++control_generation;audio_owned=true;advance(20);
 assert(!sink_volume.known && host_db256==bt_volume_to_usb(87) && !absolute_sets);
 assert_native_volume();
}
static uint32_t acquire_host_authority(void) {
 uint8_t out[24];assert(host_authority_request(0,0,0,0,out)==DONGLE_ACCEPTED);
 assert((out[1]&8) && dongle_u32(out+8));return dongle_u32(out+8);
}
static void request_host_volume(bool managed,uint32_t token,uint8_t level) {
 if(managed) {
  uint8_t out[24];assert(host_authority_request(0,3,token,level,out)==DONGLE_ACCEPTED);
 } else host_set(level);
}
static void native_readback_hides_the_old_level(void) {
 fixture(47,FRACTIONAL_HOST,true);
 query_delay=50;changed(23);
 decrease_vol_by_key(); // Stepping down from stale 47 would raise 23 to 37.
 advance(100);assert(!absolute_sets && physical==23);
 decrease_vol_by_key();advance(20);assert(absolute_sets==1 && physical==13);
 for(unsigned managed=0;managed<2;++managed) {
  fixture(47,FRACTIONAL_HOST,true);
  uint32_t token=managed?acquire_host_authority():0;
  query_delay=50;changed(23);
  if(managed) request_host_volume(true,token,47);
  else {
   is_usb_streaming=false;phone_owner=true;
   uint8_t stale;
   assert(!bridge_phone_get_volume(&stale));
   assert(bridge_phone_volume(47,now));
  }
  // The new explicit SET matches the pre-swipe level, not the actual gain.
  advance(100);
  assert(absolute_sets==1 && physical==47 && sink_volume.known && sink_volume.confirmed==47);
  assert_native_volume();
 }
}
static void ownership_round_trip_between_polls(void) {
 for(unsigned managed=0;managed<2;++managed) {
  fixture(47,FRACTIONAL_HOST,true);
  uint32_t token=managed?acquire_host_authority():0;
  bt_busy=true;request_host_volume(managed,token,20);advance(20);
  assert(sink_volume.pending && !absolute_sets);
  audio_owned=false;bluetooth_volume_ownership_lost();audio_owned=true;
  bt_busy=false;advance(6000);
  assert(physical==47 && !absolute_sets && !sink_volume.pending && !usb_host_volume.active);
 }
 fixture(47,FRACTIONAL_HOST,true);bt_busy=true;host_set(20);advance(20);
 audio_owned=false;bluetooth_volume_ownership_lost();
 host_set(30); // New standby intent, still before the first poll.
 audio_owned=true;bt_busy=false;advance(6000);
 assert(physical==30 && absolute_sets==1 && gain_writes[0]==30);

 fixture(47,FRACTIONAL_HOST,true);ack_delay=50;host_set(20);advance(1);
 assert(sink_volume.inflight && absolute_sets==1);
 uint32_t previous_acks=volume_ack_reports;
 // The SET applied before the phone took over and changed the physical gain.
 ack_applied=true;physical=55;query_delay=150;
 audio_owned=false;bluetooth_volume_ownership_lost();audio_owned=true;
 advance(100);assert(!sink_volume.known && !sink_volume.inflight && volume_ack_reports==previous_acks);
 advance(100);assert(queries==1);
 assert(physical==55 && host_db256==bt_volume_to_usb(55) && absolute_sets==1);
}
static void overlapping_host_and_accessory_intents(void) {
 enum {GESTURE,ECHO,CLAMPED_ECHO,BASELINE,LATE_INTERIM,LATER_HOST,SECOND_GESTURE,MISSING_INTERIM,ECHO_AFTER_ACK};
 for(unsigned managed=0;managed<2;++managed)for(unsigned kind=0;kind<9;++kind) {
  fixture(47,FRACTIONAL_HOST,true);uint32_t token=managed?acquire_host_authority():0;
  ack_delay=50;query_delay=kind==LATE_INTERIM?100:1;
  request_host_volume(managed,token,80);advance(1);assert(sink_volume.inflight);
  // Model the SET applying before the native gesture, with only its ACK delayed.
  ack_applied=true;physical=80;
  request_host_volume(managed,token,50);
  if(kind==ECHO_AFTER_ACK) {
   ack.pending=false;connection.controller_last_confirmed_transaction_id=ack.label;
   event(2,AVRCP_CTYPE_RESPONSE_ACCEPTED,80);
  }
  if(kind==BASELINE)event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,80,++registration_generation);
  else {
   uint8_t observed=kind==ECHO || kind==ECHO_AFTER_ACK?80:kind==CLAMPED_ECHO?65:45;
   if(kind==CLAMPED_ECHO)ack.level=65;
   if(kind==MISSING_INTERIM)drop_interim=true;
   uint32_t changed_epoch=registration_generation;changed(observed);advance(2);
   if(kind==LATER_HOST) {
    request_host_volume(managed,token,30);
    // A duplicate old CHANGED cannot cancel that newer explicit request.
    event_epoch(1,AVRCP_CTYPE_RESPONSE_CHANGED_STABLE,45,changed_epoch);
   } else if(kind==SECOND_GESTURE) {
    request_host_volume(managed,token,60);changed(40);advance(2);
   }
  }
  if(kind==LATE_INTERIM) {
   advance(60);assert(absolute_sets==1 && !sink_volume.inflight && usb_volume_relay.change_pending);
  }
  advance(kind==MISSING_INTERIM?1100:200);
  uint8_t expected=kind==ECHO || kind==CLAMPED_ECHO || kind==BASELINE || kind==ECHO_AFTER_ACK?50:
      kind==LATER_HOST?30:kind==SECOND_GESTURE?40:45;
  assert(physical==expected && absolute_sets==((kind==ECHO || kind==CLAMPED_ECHO || kind==BASELINE || kind==LATER_HOST || kind==ECHO_AFTER_ACK)?2u:1u));
  assert(!sink_volume.pending && !sink_volume.inflight && !usb_volume_relay.change_pending);
  if(kind!=MISSING_INTERIM)assert(sink_volume.known && sink_volume.confirmed==expected);
  else {
   assert(!sink_volume.known);
   request_host_volume(managed,token,30);advance(100);
   assert(physical==30 && absolute_sets==2);
  }
  assert_native_volume();
 }
}
static void usb_session_changes_preserve_avrcp_order(void) {
 enum { REMOUNT, ACQUIRE, RELEASE, REPLACE_CHANNEL };
 for(unsigned kind=REMOUNT;kind<=REPLACE_CHANNEL;++kind) {
  fixture(121,FRACTIONAL_HOST,true);
  uint8_t out[24];uint32_t token=kind==RELEASE?acquire_host_authority():0;
  query_delay=100;changed(121);
  request_host_volume(kind==RELEASE,token,25);advance(20);
  assert(physical==25 && sink_volume.confirmed==25);
  uint32_t observed=volume_observation_revision;
  if(kind==REMOUNT){usb_media_set_available(false);advance(5);usb_media_set_available(true);}
  if(kind==ACQUIRE)(void)acquire_host_authority();
  if(kind==RELEASE)assert(host_authority_request(0,2,token,0,out)==DONGLE_ACCEPTED);
  if(kind==REPLACE_CHANNEL) {
   // A real AVRCP replacement may reuse CID 7 and restart registration numbering.
   interim.pending=false;bluetooth_volume_connection_changed(7);
   assert(!sink_volume.known);
   physical=34;event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,34,1);
   assert(sink_volume.known && sink_volume.confirmed==34);
   continue;
  }
  advance(130);
  assert(sink_volume.known && sink_volume.confirmed==25 && volume_observation_revision==observed);
  assert(physical==25 && absolute_sets==1);
  query_delay=1;changed(19);advance(10);
  assert(sink_volume.confirmed==19 && volume_observation_revision!=observed);
 }
 // The SET was applied before the newer gesture. Only its response is late.
 fixture(47,FRACTIONAL_HOST,true);ack_delay=90;host_set(90);advance(1);
 ack_applied=true;physical=90;changed(20);advance(2);
 usb_media_set_available(false);usb_media_set_available(true);advance(120);
 assert(physical==20 && sink_volume.confirmed==20 && absolute_sets==1);
 assert(host_db256==bt_volume_to_usb(20) && !sink_volume.pending && !sink_volume.inflight);

 // USB can reconnect in control-only mode while a phone relay still owns playback.
 fixture(47,FRACTIONAL_HOST,true);is_usb_streaming=false;phone_owner=true;
 usb_media_set_available(false);advance(1);bt_busy=true;
 assert(bridge_phone_volume(117,now));advance(2);
 query_delay=100;changed(32);advance(10);
 assert(usb_volume_relay.change_pending && sink_volume.pending && sink_volume.phone_request);
 usb_media_set_available(true);bt_busy=false;advance(150);
 assert(!absolute_sets && physical==32 && sink_volume.confirmed==32 && !sink_volume.pending);
 assert(bridge_phone_volume(29,now));advance(10);
 assert(absolute_sets==1 && physical==29 && sink_volume.confirmed==29);
 assert_native_volume();
}
static void lease_release_needs_fresh_readback(void) {
 fixture(47,FRACTIONAL_HOST,true);
 uint8_t out[24];uint32_t token=acquire_host_authority();
 drop_interim=true;changed(32);advance(20);
 assert(host_authority_request(0,2,token,0,out)==DONGLE_ACCEPTED && !(out[1]&1));
 assert(host_authority_request(0,0,0,0,out)==DONGLE_BUSY);
 advance(500);
 assert(!sink_volume.known && !usb_volume_relay.readback_pending);
 assert(host_authority_request(0,0,0,0,out)==DONGLE_BUSY);
 event(1,AVRCP_CTYPE_RESPONSE_INTERIM,32);advance(1);
 assert(sink_volume.known && sink_volume.confirmed==32 && !absolute_sets);
 assert(acquire_host_authority()!=token);
}
static void lost_ack_keeps_newer_gesture(void) {
 fixture(47,FRACTIONAL_HOST,true);drop_ack=true;
 host_set(90);bt_volume_poll();assert(sink_volume.inflight);
 ack_applied=true;physical=90;
 advance(3);changed(20);advance(3);
 assert(usb_volume_relay.change_interim && sink_volume.inflight);
 // Poll late enough to cross both deadlines at once.
 now+=BT_VOLUME_ACK_MS;bt_volume_poll();advance(100);
 assert(absolute_sets==1 && physical==20 && sink_volume.known && sink_volume.confirmed==20);
 assert(host_db256==bt_volume_to_usb(20) && !sink_volume.pending && !sink_volume.inflight);
 drop_ack=false;advance(100);
 assert(absolute_sets==1 && sink_volume.confirmed==20 && !usb_volume_relay.change_pending);
}
static void explicit_host_bridge_remains_isolated(void) {
 fixture(47,FRACTIONAL_HOST,true);uint32_t token=acquire_host_authority();uint8_t out[24];
 changed(39);advance(20);
 assert(physical==39 && !absolute_sets && host_db256==bt_volume_to_usb(47));
 assert(dongle_volume_snapshot(0,out,24)==24 && (out[1]&9)==9 && out[2]==39);
 assert(host_authority_request(0,3,token,70,out)==DONGLE_ACCEPTED);advance(20);
 assert(physical==70 && absolute_sets==1 && !_bt_sink_volume_changed);
 host_set(127);advance(20);assert(physical==70 && absolute_sets==1);
 is_usb_streaming=false;assert(host_authority_request(0,1,token,0,out)==DONGLE_ACCEPTED);
 assert(host_authority_request(0,3,token,127,out)==DONGLE_ACCEPTED);advance(20);
 assert(physical==127 && absolute_sets==2);
 assert(host_authority_request(0,2,token,0,out)==DONGLE_ACCEPTED);advance(6000);
 assert(physical==127 && absolute_sets==2 && host_volume_quiet);
 changed(119);advance(20);assert(physical==119 && absolute_sets==2);
 assert_native_volume();
 // Expiry cancels unsent commands and never falls back to relative-volume repair.
 fixture(47,FRACTIONAL_HOST,true);token=acquire_host_authority();bt_busy=true;
 assert(host_authority_request(0,3,token,80,out)==DONGLE_ACCEPTED);advance(5100);bt_busy=false;advance(100);
 assert(!usb_host_volume.active && host_volume_quiet && !sink_volume.pending && !absolute_sets && physical==47);
 assert(host_authority_request(0,3,token,90,out)==DONGLE_STALE);assert_native_volume();
}
static void authority_scope_and_validation(void) {
 uint8_t out[24];
 for(unsigned kind=0;kind<5;++kind) {
  fixture(47,FRACTIONAL_HOST,true);uint32_t token=acquire_host_authority();bt_busy=true;
  assert(host_authority_request(0,3,token,80,out)==DONGLE_ACCEPTED);advance(20);
  switch(kind) {
   case 0:usb_media_set_available(false);break;
   case 1:++control_generation;break;
   case 2:volume_sync_connection(&sink_volume,9,now);break;
   case 3:peer[0]=2;break;
   case 4:audio_owned=false;break;
  }
  advance(20);bt_busy=false;advance(100);
  assert(!usb_host_volume.active && !sink_volume.pending && !absolute_sets && physical==47);
 }
 fixture(47,FRACTIONAL_HOST,true);uint32_t token=acquire_host_authority();
 volume_authority_t authority=usb_host_volume;volume_sync_t saved=sink_volume;
 assert(host_authority_request(0,3,token,128,out)==DONGLE_MALFORMED);
 assert(host_authority_request(1,3,token,30,out)==DONGLE_UNSUPPORTED);
 assert(host_authority_request(0,3,token+1,30,out)==DONGLE_STALE);
 assert(!memcmp(&authority,&usb_host_volume,sizeof(authority)) && !memcmp(&saved,&sink_volume,sizeof(saved)));
 assert(!dongle_volume_snapshot(0,out,23));dongle_volume_client_disconnect(0);advance(20);
 assert(!usb_host_volume.active && host_volume_quiet && !absolute_sets);assert_native_volume();
}
static void target_requests_are_not_physical_gain(void) {
 fixture(47,FRACTIONAL_HOST,true);volume_sync_t before=sink_volume;
 uint8_t wire[]={0xc0,5,AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED,7,0,AVRCP_CTYPE_NOTIFY,127};
 assert(bt_volume_target_event(wire,7));assert(volume_target_requests==1 && usb_volume_relay.target_known);
 assert(!memcmp(&before,&sink_volume,sizeof(before)) && !absolute_sets);
 wire[5]=13;assert(!bt_volume_target_event(wire,7));wire[5]=3;wire[6]=128;
 assert(!bt_volume_target_event(wire,7));assert_native_volume();
}
static void usb_volume_has_one_deadline_and_one_channel(void) {
 fixture(39,FRACTIONAL_HOST,true);bt_busy=true;host_set(127);advance(BT_VOLUME_REQUEST_MS);
 assert(!absolute_sets && !sink_volume.pending && host_db256==bt_volume_to_usb(39));
 for(unsigned standby=0;standby<2;++standby) {
  for(unsigned expire=0;expire<2;++expire) {
   fixture(39,FRACTIONAL_HOST,true);now=UINT32_MAX-100;
   if(standby){audio_owned=false;bluetooth_volume_ownership_lost();}
   else bluetooth_volume_connection_changed(0);
   host_set(127);advance(BT_VOLUME_REQUEST_MS-1);assert(!absolute_sets);
   if(expire)++now;
   if(standby)audio_owned=true;
   else bluetooth_volume_connection_changed(7);
   bt_volume_poll();advance(20);
   assert(absolute_sets==(expire?0u:1u) && physical==(expire?39:127));
   assert(!sink_volume.pending && !usb_volume_relay.host_deferred);
  }
 }
 for(unsigned recycle=0;recycle<2;++recycle) {
  fixture(39,FRACTIONAL_HOST,true);bt_busy=true;host_set(127);advance(10);
  assert(sink_volume.pending && !absolute_sets);
  if(!recycle)bluetooth_volume_connection_changed(0);
  bluetooth_volume_connection_changed(7);bt_busy=false;
  physical=23;event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,23,1);advance(100);
  assert(!absolute_sets && sink_volume.known && sink_volume.confirmed==23 && !sink_volume.pending);
 }
}
static void delayed_volume_grant(void) {
 // Losing every grant never put a SET on the wire. Retain the known
 // physical gain, notify USB and do not exceed the ordinary retry budget.
 fixture(39,FRACTIONAL_HOST,true);hold_grant=true;host_set(127);advance(5000);
 assert(!absolute_sets && send_attempts==BT_VOLUME_ATTEMPTS);
 assert(!sink_volume.pending && !sink_volume.inflight && sink_volume.known);
 assert(sink_volume.confirmed==39 && host_db256==bt_volume_to_usb(39) && bt_volume_resume_gain()==39);
 grant_volume();assert(!absolute_sets);
 enum {NORMAL,LOSS,USB_END,RELEASE,LOWER,TIMEOUT,PHONE_END,PEER,REUSED_CID,GESTURE};
 for(unsigned kind=NORMAL;kind<=GESTURE;++kind) {
  fixture(39,FRACTIONAL_HOST,true);hold_grant=true;
  bool managed=kind==RELEASE || kind==REUSED_CID;
  uint32_t token=managed?acquire_host_authority():0;
  if(kind==PHONE_END){is_usb_streaming=false;phone_owner=true;assert(bridge_phone_volume(127,now));}
  else request_host_volume(managed,token,127);
  bt_volume_poll();assert(sink_volume.inflight && connection.wait_to_send && !absolute_sets);
  uint8_t out[24];
  switch(kind) {
   case NORMAL:break;
   case LOSS:audio_owned=false;bluetooth_volume_ownership_lost();break;
   case USB_END:usb_media_set_available(false);bt_volume_poll();break;
   case RELEASE:assert(host_authority_request(0,2,token,0,out)==DONGLE_ACCEPTED);break;
   case LOWER:host_set(15);bt_volume_poll();break;
   case TIMEOUT:advance(BT_VOLUME_ACK_MS);break;
   case PHONE_END:phone_owner=false;bt_volume_cancel_phone();break;
   case PEER:peer[0]=2;bt_volume_poll();break;
   case REUSED_CID:
    bluetooth_volume_connection_changed(7);
    assert(host_authority_request(0,3,token,127,out)==DONGLE_STALE);break;
   case GESTURE:changed(31);break;
  }
  grant_volume();advance(5);
  if(kind==NORMAL || kind==LOWER)assert(absolute_sets==1 && physical==(kind==NORMAL?127:15));
  else assert(!absolute_sets && physical==(kind==GESTURE?31:39));
 }
 // An unrelated queued operation and a SET already transmitted belong to BTstack.
 for(unsigned kind=0;kind<3;++kind){
  fixture(39,FRACTIONAL_HOST,true);hold_grant=true;host_set(127);bt_volume_poll();
  if(kind==0)++connection.transaction_id;
  if(kind==1)connection.pdu_id=0x31;
  if(kind==2)grant_volume();
  avrcp_connection_t before=connection;
  audio_owned=false;bluetooth_volume_ownership_lost();
  assert(!memcmp(&before,&connection,sizeof(before)));
 }
}
static void released_during_receiver_restore(void) {
 for(unsigned managed=0;managed<2;++managed) {
  fixture(39,FRACTIONAL_HOST,true);hold_grant=true;
  uint32_t token=managed?acquire_host_authority():0;
  request_host_volume(managed,token,127);bt_volume_poll();
  accepting=false;bluetooth_volume_ownership_lost();
  assert(audio_owned && !usb_host_volume.active && !sink_volume.pending);
  host_set(127);bt_volume_poll();grant_volume();
  is_usb_streaming=false;phone_owner=true;assert(!bridge_phone_volume(127,now));phone_owner=false;
  uint8_t out[24];
  assert(host_authority_request(0,0,0,0,out)==DONGLE_DISCONNECTED);
  advance(20);accepting=true;advance(20);
  assert(!absolute_sets && !sink_volume.pending && physical==39);
 }
}
static void trace_and_reports_remain_passive(void) {
 fixture(47,FRACTIONAL_HOST,true);clock_reads=0;
 event(1,AVRCP_CTYPE_RESPONSE_INTERIM,47);assert(!clock_reads);
 assert(bt_volume_trace_control(true)==0);
 for(unsigned i=0;i<24;++i){changed(i&1?47:39);advance(20);}
 assert(!absolute_sets);uint32_t total=bt_volume_trace_control(false),row[4];unsigned rows=0;
 while(bt_volume_trace_take(row))++rows;
 assert(total>0 && rows>0 && rows<=VOLUME_TRACE_EVENTS && rows<=total);
 volume_sync_t saved=sink_volume;uint8_t state[sizeof(usb_volume_relay)];memcpy(state,&usb_volume_relay,sizeof(state));
 bt_volume_report(printf,0);bt_volume_report(printf,1);assert(!memcmp(&saved,&sink_volume,sizeof(saved)) && !memcmp(state,&usb_volume_relay,sizeof(state)));
 assert_native_volume();
}
static void grant_validates_the_latest_usb_and_phone_request(void) {
 fixture(39,FRACTIONAL_HOST,true);hold_grant=true;ack_delay=3;
 host_set(127);bt_volume_poll();uint32_t queued=now;
 now+=BT_VOLUME_ACK_MS-1;grant_volume();
 assert(sink_volume.sent_at==now && sink_volume.requested_at==queued);
 advance(3);assert(sink_volume.known && sink_volume.confirmed==127 && !sink_volume.pending);
 advance(100);assert(!sink_volume.inflight && absolute_sets==1 && send_attempts==1);
 for(unsigned phone=0;phone<2;++phone) {
  fixture(39,FRACTIONAL_HOST,true);hold_grant=true;
  if(phone) {is_usb_streaming=false;phone_owner=true;assert(bridge_phone_volume(127,now));}
  else host_set(127);
  bt_volume_poll();assert(sink_volume.inflight);
  peer[0]=2;grant_volume(); // Selection changed after enqueue, before the next poll.
  assert(!absolute_sets && !sink_volume.inflight && !sink_volume.pending);
 }
 for(unsigned managed=0;managed<2;++managed)for(unsigned late=0;late<2;++late){
  fixture(39,FRACTIONAL_HOST,true);
  uint32_t token=managed?acquire_host_authority():0;
  hold_grant=late;unmount_during_set=!late;
  request_host_volume(managed,token,127);bt_volume_poll();
  if(late) {
   assert(sink_volume.inflight);
   usb_media_set_available(false);usb_media_set_available(true);
   grant_volume(); // The grant can precede the next volume poll.
  }
  assert(!sink_volume.inflight && !sink_volume.pending && !absolute_sets);
  advance(100);assert(physical==39 && !absolute_sets);
 }
 for(unsigned late=0;late<2;++late) {
  fixture(39,FRACTIONAL_HOST,true);hold_grant=late;host_set(127);
  if(late)bt_volume_poll();
  ++revision; // IRQ received a lower SET before the main loop consumes it.
  if(late)grant_volume();else bt_volume_poll();
  assert(!absolute_sets && !sink_volume.inflight && !sink_volume.pending);
  hold_grant=false;
  set_bt_volume_from_usb(bt_volume_to_usb(15),revision,set_generation,now);
  advance(20);assert(absolute_sets==1 && physical==15);
 }
 for(unsigned capture=0;capture<2;++capture){
  fixture(39,FRACTIONAL_HOST,true);is_usb_streaming=false;phone_owner=hold_grant=true;
  assert(bridge_phone_volume(127,now-(BT_VOLUME_REQUEST_MS-1)));bt_volume_poll();
  assert(sink_volume.inflight);
  if(capture)mic=true;else ++now;
  grant_volume();advance(20);
  assert(!sink_volume.inflight && !sink_volume.pending && !absolute_sets);
 }
}
static void native_change_fences_undrained_usb_set(void) {
 for(unsigned owned=0;owned<2;++owned) {
  fixture(63,FRACTIONAL_HOST,true);
  if(!owned) {audio_owned=false;bluetooth_volume_ownership_lost();}
  // The USB IRQ accepted maximum, but the control task has not drained it.
  ++revision;set_generation=usb_media_generation();
  changed(23);
  assert(bt_volume_native_readback_pending());
  advance(1); // TinyUSB defers SET until the fresh INTERIM is resolved.
  set_bt_volume_from_usb(0,revision,set_generation,now);
  advance(20);audio_owned=true;advance(20);
  assert(!absolute_sets && physical==23 && sink_volume.confirmed==23);

  fixture(63,FRACTIONAL_HOST,true);
  changed(23);
  // A genuinely newer USB SET still takes precedence.
  ++revision;set_generation=usb_media_generation();
  advance(1);
  set_bt_volume_from_usb(0,revision,set_generation,now);
  advance(20);
  assert(absolute_sets==1 && physical==127);

  fixture(63,FRACTIONAL_HOST,true);
  ++revision;set_generation=usb_media_generation();
  changed(63); // An old SET echo leaves the confirmed physical level unchanged.
  advance(1);
  set_bt_volume_from_usb(0,revision,set_generation,now);
  advance(20);
  assert(absolute_sets==1 && physical==127);
 }
}
int main(void) {
 native_readback_hides_the_old_level();
 native_swipes_follow_the_owner();
 repair_notification_without_setting_gain();
 native_change_fences_undrained_usb_set();
 grant_validates_the_latest_usb_and_phone_request();
 native_swipes_near_zero();accessory_steps_remain_authoritative();
 host_requests_preserve_exact_db_and_actual_clamps();
 native_observations_keep_receive_order();accepted_set_fences_pending_interim();
 absent_or_stale_readback_never_restores_gain();newer_host_requests_and_stale_receipts();
 pause_reconnect_and_ownership_do_not_replay_gain();standby_volume_on_handoff();ownership_round_trip_between_polls();explicit_host_bridge_remains_isolated();
 overlapping_host_and_accessory_intents();
 usb_session_changes_preserve_avrcp_order();lease_release_needs_fresh_readback();lost_ack_keeps_newer_gesture();
 authority_scope_and_validation();target_requests_are_not_physical_gain();trace_and_reports_remain_passive();
 usb_volume_has_one_deadline_and_one_channel();delayed_volume_grant();released_during_receiver_restore();
 puts("Native USB volume: accessory steps, UAC readback, exact host dB, epochs, pause/reconnect and leased host bridge passed; no HID volume or anchor repair");
 return 0;
}
