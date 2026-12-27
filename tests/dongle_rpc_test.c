// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#include "../src/tinyusb/dongle_rpc.c"
static bool simulated_update;
bool airpods_update_active(void) { return simulated_update; }
void airpods_update_poll(void) {}
uint8_t airpods_update_request(uint8_t client,bool cdc,const uint8_t *p,uint16_t n,uint8_t *out,uint16_t cap,uint16_t *len) {
    assert(!cdc);
    (void)p;(void)n;(void)out;(void)cap;*len=0; return client?DONGLE_RPC_ERROR_UNSUPPORTED:0;
}
static uint32_t clock_ms=1, connection=10;
static unsigned att_sent, aacp_sent, cancellations;
static unsigned critical_sections, att_polls;
static uint8_t last_cache_slot;
static int att_result, aacp_result, setting_result;
static bool microphone, check_unpublished;
uint32_t save_and_disable_interrupts(void) {++critical_sections;return 0;}
void restore_interrupts(uint32_t value) {(void)value;}
uint32_t btstack_run_loop_get_time_ms(void) {return clock_ms;}
uint32_t dongle_control_generation(void) {return connection;}
uint32_t dongle_control_client_generation(uint8_t client) {(void)client;return connection;}
void dongle_features_disconnect(uint8_t client) {(void)client;}
static uint32_t heart_epoch;
static unsigned heart_renewals;
static bool heart_eligible=true, revoke_before_publish, unplug_before_publish;
uint32_t aacp_heart_rate_epoch(void) {return heart_epoch;}
bool aacp_heart_rate_current(uint32_t epoch) {return heart_eligible && epoch==heart_epoch;}
void aacp_heart_rate_disconnect(void) {++heart_epoch;}
uint8_t dongle_features_request(uint8_t client,const uint8_t *p,uint16_t n,uint8_t *out,uint16_t cap,uint16_t *len) {
    *len=0;
    if (p[0] == DONGLE_FEATURE_HEART_RATE) {
        assert(client==0 && n==10 && cap>=20);
        bool renew=p[1]==2;
        uint8_t status[20]={1,20,1,0,9};
        if (renew) {
            ++heart_renewals;
            status[2]=7;status[3]=75;status[8]=42;status[12]=11;status[16]=100;
        }
        memcpy(out,status,20);*len=20;
    }
    return 0;
}
bool usb_mic_requested(void) {return microphone;}
bool aacp_mic_active(void) {return false;}
bool dongle_att_request(const uint8_t *p,uint16_t n) {assert(p && n);att_sent++;att_result=0;return true;}
void dongle_att_poll(void) {
    ++att_polls;
    if (clients[0].heart_rate && clients[0].phase==COMPLETE) {
        if (revoke_before_publish) {revoke_before_publish=false;++heart_epoch;}
        if (unplug_before_publish) {unplug_before_publish=false;dongle_rpc_available(false);}
    }
    if (check_unpublished) {
        uint8_t data[64];
        check_unpublished = false;
        assert(!dongle_rpc_client_get(DONGLE_CLIENT_USB, data));
    }
}
void dongle_att_cancel(void) {cancellations++;att_result=0;}
dongle_att_result_t dongle_att_take(uint8_t *out,uint16_t cap,uint16_t *n) {
    (void)cap;if(att_result==1){out[0]=0x0b;out[1]=7;*n=2;}return att_result;
}
static unsigned charge_requests;
uint8_t aacp_charge_start(uint32_t session,const uint8_t clock_body[35]) {
    assert(session==9 && clock_body[0]==42 && dongle_rpc_transport_current());
    ++charge_requests;return 0;
}
int aacp_charge_take(uint8_t *sent) {*sent=2;return aacp_result;}
bool aacp_research_send(const uint8_t *p,uint16_t n) {assert(p && n==140);aacp_sent++;return true;}
int aacp_research_take(void) {return aacp_result;}
void aacp_research_cancel(void) {aacp_result=0;}
int aacp_setting_take(void) {int value=setting_result;setting_result=0;return value;}
void aacp_setting_cancel(void) {setting_result=0;}
uint16_t aacp_research_cached(uint8_t slot,uint8_t *out,uint16_t cap) {
    assert((slot==4 || slot==7 || slot==DONGLE_CACHED_REPORT_CASE_INFORMATION || slot==DONGLE_CACHED_REPORT_HEARING_SUPPORT) && cap>=144);
    last_cache_slot=slot;
    unsigned size=slot==4 ? 144 : slot==7 ? 21 : 39;
    for(unsigned i=0;i<size;i++)out[i]=(uint8_t)i;
    return (uint16_t)size;
}
static void send_packet(uint8_t op,uint32_t seq,uint16_t size,uint16_t offset,const uint8_t *data,uint8_t n) {
    // These fragmentation tests enter a workflow directly; lease tests use full wire requests.
    if((op==1 || op==2) && lease_owner<0){
        uint8_t p[6]={10},out[5];uint16_t length=0;
        assert(!lease_request(0,p,sizeof(p),out,&length,clock_ms));
    }
    uint8_t b[64]={3,'A','P','D','G',1,64};b[7]=op;
    dongle_put32(b+8,connection);dongle_put32(b+12,seq);put16(b+16,size);put16(b+18,offset);b[20]=n;
    if(n) memcpy(b+22,data,n);
    dongle_rpc_set(b+1,63);dongle_rpc_poll();
}
static void send_phone(uint8_t op,uint32_t seq,uint16_t size,uint16_t offset,const uint8_t *data,uint8_t n) {
    if((op==1 || op==2) && lease_owner<0){
        uint8_t p[6]={10},out[5];uint16_t length=0;
        assert(!lease_request(1,p,sizeof(p),out,&length,clock_ms));
    }
    uint8_t b[64]={3,'A','P','D','G',1,64};b[7]=op;
    dongle_put32(b+8,connection);dongle_put32(b+12,seq);put16(b+16,size);put16(b+18,offset);b[20]=n;
    if(n)memcpy(b+22,data,n);
    assert(dongle_rpc_client_set(DONGLE_CLIENT_PHONE,b));dongle_rpc_poll();
}
static void quiet_polls(unsigned count) {
    unsigned before=critical_sections,polled=att_polls;
    uint8_t published[DONGLE_CLIENT_COUNT][64];
    for(unsigned i=0;i<DONGLE_CLIENT_COUNT;i++)memcpy(published[i],clients[i].published,64);
    for(unsigned i=0;i<count;i++){++clock_ms;dongle_rpc_poll();}
    // Queue draining and ATT progress remain live, without any report publication.
    assert(critical_sections==before+count*DONGLE_CLIENT_COUNT);
    assert(att_polls==polled+count);
    for(unsigned i=0;i<DONGLE_CLIENT_COUNT;i++)assert(!memcmp(published[i],clients[i].published,64));
}
static void heart_command(uint8_t action) {
    uint8_t heart[10]={37,action,9,0,0,0,42};
    uint32_t seq=clients[0].sequence+1;
    send_packet(7,seq,10,0,heart,10);send_packet(6,seq,0,0,NULL,0);
}
static void expect_retired(void) {
    uint8_t report[64];
    assert(dongle_rpc_client_get(0,report) && report[21]==FAILED && report[22]==STALE);
    assert(dongle_u32(report+8)==connection && dongle_u32(report+12)==clients[0].sequence);
    assert(get16(report+16)==1 && !get16(report+18) && report[20]==1);
    for (unsigned i=23;i<64;++i) assert(!report[i]);
}
static void test_heart_report(void) {
    uint8_t report[64], heart[10]={37,2,9,0,0,0,42};
    dongle_rpc_available(true);dongle_rpc_poll();
    uint32_t seq=clients[1].sequence+1;
    send_phone(7,seq,10,0,heart,10);send_phone(6,seq,0,0,NULL,0);
    assert(clients[1].failure==UNSUPPORTED && !heart_renewals);
    clock_ms=UINT32_MAX-200;
    heart_command(2);
    assert(heart_renewals==1 && !memcmp(clients[0].payload,(uint8_t[20]){0},20));
    clock_ms+=2399;
    send_packet(4,1,0,3,NULL,0); // No partial page and no extension of sample age.
    assert(!dongle_rpc_get(report+1,62)); // TinyUSB passes the report body without its ID.
    assert(dongle_rpc_get(report+1,63)==63 && report[21]==COMPLETE && !get16(report+18));
    assert(report[24]==7 && report[25]==75 && dongle_u32(report+38)==2499);
    expect_retired();
    send_packet(6,1,0,0,NULL,0);send_packet(4,1,0,1,NULL,0);
    expect_retired();assert(heart_renewals==1);
    for (unsigned poll=0;poll<=1;++poll) {
        heart_command(2);clock_ms+=2400;
        if (poll) {dongle_rpc_poll();assert(!clients[0].published[25]);}
        assert(dongle_rpc_client_get(0,report) && report[21]==COMPLETE && report[24]==3);
        assert(!report[25] && !dongle_u32(report+34) && !dongle_u32(report+38));
        heart_command(2);clock_ms+=2500;
        if (poll) {dongle_rpc_poll();assert(!clients[0].published[25]);}
        expect_retired();
        heart_command(2);++heart_epoch;
        if (poll) {dongle_rpc_poll();assert(!clients[0].published[25]);}
        expect_retired();
    }
    heart_command(2);heart_eligible=false; // USB capture changed before the next Bluetooth poll.
    expect_retired();heart_eligible=true;
    revoke_before_publish=true;
    heart_command(2);assert(!revoke_before_publish && !clients[0].published[25]);
    expect_retired();
    heart_command(2);send_packet(5,clients[0].sequence,0,0,NULL,0);expect_retired();
    unplug_before_publish=true;
    heart_command(2);
    assert(!unplug_before_publish && !clients[0].published[25] && !clients[0].payload[3]);
    dongle_rpc_available(true);dongle_rpc_poll();
    heart_command(2);
    uint32_t epoch=heart_epoch;
    ++connection;assert(!dongle_rpc_client_get(0,report));dongle_rpc_poll();
    assert(heart_epoch!=epoch && clients[0].phase==IDLE && !clients[0].published[25]);
    heart_command(2);dongle_rpc_available(false);
    assert(!dongle_rpc_client_get(0,report) && !clients[0].published[25]);
    dongle_rpc_available(true);dongle_rpc_poll();
    uint8_t acquire[]={10,0,0,0,0,0};
    send_phone(7,1,6,0,acquire,6);send_phone(6,1,0,0,NULL,0);
    assert(lease_owner==1);
    heart_command(1);assert(clients[0].failure==BUSY);
    heart_command(2);assert(clients[0].failure==BUSY);
    send_phone(1,2,3,0,heart,3);send_phone(6,2,0,0,NULL,0);
    assert(transport_owner==1);
    heart_command(3);assert(clients[0].phase==COMPLETE && lease_owner==1 && transport_owner==1);
}
int main(void) {
    uint8_t buffer[512];for(unsigned i=0;i<512;i++)buffer[i]=(uint8_t)i;
    dongle_rpc_available(true);dongle_rpc_poll();assert(clients[0].phase==IDLE);
    assert(clients[0].published[21]==IDLE && clients[1].published[0]==0);
    quiet_polls(2000);
    for(unsigned i=0;i<140;i+=42){unsigned n=140-i;if(n>42)n=42;send_packet(2,1,140,i,buffer+i,n);}
    assert(clients[0].received==140 && !aacp_sent);send_packet(6,1,0,0,NULL,0);assert(aacp_sent==1 && clients[0].phase==RUNNING);
    assert(clients[0].published[21]==RUNNING);
    quiet_polls(20);
    send_packet(6,1,0,0,NULL,0);assert(aacp_sent==1);
    aacp_result=1;dongle_rpc_poll();assert(clients[0].phase==COMPLETE && clients[0].total==0);
    assert(clients[0].published[21]==COMPLETE);
    quiet_polls(2000);
    uint8_t slot=4;send_packet(3,2,1,0,&slot,1);send_packet(6,2,0,0,NULL,0);assert(clients[0].total==144 && clients[0].phase==COMPLETE);
    for(unsigned i=0;i<144;i+=42){send_packet(4,2,0,i,NULL,0);assert(get16(clients[0].published+18)==i);assert(clients[0].published[22]==(uint8_t)i);}
    unsigned before=critical_sections;
    send_packet(4,2,0,126,NULL,0);assert(critical_sections==before+DONGLE_CLIENT_COUNT);
    send_packet(1,3,100,0,buffer,42);send_packet(1,3,100,43,buffer+43,42);assert(clients[0].phase==FAILED && !att_sent);
    send_packet(1,4,3,0,buffer,3);send_packet(1,4,3,0,buffer,3);assert(clients[0].received==3); // identical fragment
    send_packet(6,4,0,0,NULL,0);assert(att_sent==1);send_packet(5,4,0,0,NULL,0);assert(clients[0].phase==FAILED && clients[0].failure==CANCELLED);
    assert(clients[0].published[21]==FAILED && clients[0].published[22]==CANCELLED);
    quiet_polls(2000);
    send_packet(1,5,3,0,buffer,3);clock_ms+=3500;dongle_rpc_poll();assert(clients[0].phase==FAILED && clients[0].failure==TIMEOUT && att_sent==1);
    assert(clients[0].published[21]==FAILED && clients[0].published[22]==TIMEOUT);
    send_packet(1,6,3,0,buffer,3);connection++;dongle_rpc_poll();send_packet(6,6,0,0,NULL,0);assert(!clients[0].sequence && att_sent==1);
    assert(dongle_u32(clients[0].published+8)==connection && clients[0].published[21]==IDLE);
    send_packet(1,7,3,0,buffer,3);dongle_rpc_available(false);dongle_rpc_poll();assert(clients[0].phase==IDLE);
    dongle_rpc_available(true);dongle_rpc_poll();microphone=true;
    send_packet(1,8,3,0,buffer,3);send_packet(6,8,0,0,NULL,0);assert(clients[0].phase==FAILED && clients[0].failure==BUSY && att_sent==1);
    microphone=false;send_packet(1,9,3,0,buffer,3);send_packet(6,9,0,0,NULL,0);att_result=1;dongle_rpc_poll();
    assert(clients[0].phase==COMPLETE && clients[0].total==2 && clients[0].published[22]==0x0b);
    send_packet(4,9,0,2,NULL,0);assert(clients[0].phase==COMPLETE && clients[0].published[20]==0 && get16(clients[0].published+18)==2);
    send_packet(1,8,3,0,buffer,3);assert(clients[0].sequence==9 && clients[0].phase==COMPLETE); // old clients[0].sequence
    send_packet(1,10,513,0,buffer,42);assert(clients[0].sequence==9 && clients[0].phase==COMPLETE);
    send_packet(1,10,3,0,buffer,3);
    uint8_t malformed[64]={3,'A','P','D','G',1,64};
    malformed[7]=6;dongle_put32(malformed+8,connection);dongle_put32(malformed+12,10);malformed[63]=1;
    dongle_rpc_set(malformed+1,63);dongle_rpc_poll();assert(clients[0].phase==FAILED && clients[0].failure==MALFORMED && att_sent==2);
    clients[0].sequence=UINT32_MAX;send_packet(1,1,3,0,buffer,3);assert(clients[0].sequence==1 && clients[0].phase==ASSEMBLING);
    send_packet(5,1,0,0,NULL,0);
    assert(cancellations>0);
    dongle_rpc_client_available(DONGLE_CLIENT_PHONE,true);dongle_rpc_poll();
    uint8_t phone_report[64];assert(dongle_rpc_client_get(1,phone_report) && phone_report[21]==IDLE);
    quiet_polls(2000);
    send_packet(1,2,3,0,buffer,3);send_packet(6,2,0,0,NULL,0);
    assert(transport_owner==0 && clients[0].phase==RUNNING);
    unsigned cancelled_before=cancellations;
    send_phone(1,1,3,0,buffer+3,3);send_phone(6,1,0,0,NULL,0);
    assert(clients[1].phase==FAILED && clients[1].failure==BUSY && transport_owner==0);
    send_phone(5,1,0,0,NULL,0);assert(transport_owner==0 && cancellations==cancelled_before);
    dongle_rpc_available(false);assert(!dongle_rpc_client_get(0,phone_report));dongle_rpc_poll();
    assert(transport_owner==-1 && cancellations==cancelled_before+1 && clients[1].phase==FAILED);
    send_phone(1,2,3,0,buffer+3,3);send_phone(6,2,0,0,NULL,0);assert(transport_owner==1);
    dongle_rpc_available(true);dongle_rpc_poll();assert(transport_owner==1);
    att_result=1;dongle_rpc_poll();assert(clients[1].phase==COMPLETE && clients[1].payload[0]==0x0b);
    assert(clients[1].published[21]==COMPLETE && clients[1].published[22]==0x0b);
    slot=4;send_packet(3,1,1,0,&slot,1);send_packet(6,1,0,0,NULL,0);
    assert(clients[0].total==144 && clients[1].total==2 && clients[1].payload[0]==0x0b);
    send_phone(7,3,1,0,buffer,1);send_phone(6,3,0,0,NULL,0);assert(clients[1].phase==COMPLETE);
    dongle_rpc_client_available(1,false);dongle_rpc_poll();assert(!clients[1].payload[0] && !clients[1].sequence);
    quiet_polls(2000);
    clock_ms=UINT32_MAX-10u;
    send_packet(1,2,3,0,buffer,3);send_packet(6,2,0,0,NULL,0);
    quiet_polls(20);assert(clients[0].phase==RUNNING);
    clock_ms+=3500;dongle_rpc_poll();
    assert(clients[0].published[21]==FAILED && clients[0].published[22]==TIMEOUT);
    send_packet(1,3,3,0,buffer,3);send_packet(6,3,0,0,NULL,0);
    att_result=2;dongle_rpc_poll();
    assert(clients[0].published[21]==FAILED && clients[0].published[22]==TRANSPORT);
    slot=7;send_packet(3,4,1,0,&slot,1);send_packet(6,4,0,0,NULL,0);
    assert(last_cache_slot==7 && clients[0].phase==COMPLETE && clients[0].total==21 && clients[0].payload[20]==20);
    slot=DONGLE_CACHED_REPORT_CASE_INFORMATION;send_packet(3,5,1,0,&slot,1);send_packet(6,5,0,0,NULL,0);
    assert(last_cache_slot==slot && clients[0].phase==COMPLETE && clients[0].total==39 && clients[0].payload[38]==38);
    ++slot;send_packet(3,6,1,0,&slot,1);send_packet(6,6,0,0,NULL,0);
    assert(last_cache_slot==DONGLE_CACHED_REPORT_HEARING_SUPPORT && clients[0].phase==COMPLETE);
    ++slot;send_packet(3,7,1,0,&slot,1);send_packet(6,7,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==UNSUPPORTED);
    ++connection;
    assert(!dongle_rpc_client_get(DONGLE_CLIENT_USB, buffer));
    dongle_rpc_available(false);
    dongle_rpc_available(true);
    check_unpublished = true;
    dongle_rpc_poll();
    assert(dongle_rpc_client_get(DONGLE_CLIENT_USB, buffer) && buffer[21] == IDLE);
    assert(dongle_rpc_usb_current(connection));
    simulated_update=true;
    assert(dongle_rpc_busy());
    uint8_t edit[]={DONGLE_FEATURE_SET_GAME_MODE,1};
    send_packet(7,1,sizeof(edit),0,edit,sizeof(edit));send_packet(6,1,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==BUSY);
    simulated_update=false;
    dongle_rpc_client_available(1,true);dongle_rpc_poll();
    slot=DONGLE_CACHED_REPORT_HEARING_SUPPORT;
    send_phone(3,1,1,0,&slot,1);send_phone(6,1,0,0,NULL,0);
    assert(clients[1].phase==FAILED && clients[1].failure==UNSUPPORTED);
    uint8_t acquire[]={DONGLE_FEATURE_SETTINGS_WORKFLOW_LEASE,0,0,0,0,0};
    send_phone(7,2,sizeof(acquire),0,acquire,sizeof(acquire));send_phone(6,2,0,0,NULL,0);
    assert(lease_owner==1);
    uint8_t probe[]={DONGLE_FEATURE_AIRPODS_UPDATE_TRANSPORT,0};
    send_packet(7,2,sizeof(probe),0,probe,sizeof(probe));send_packet(6,2,0,0,NULL,0);
    assert(clients[0].phase==COMPLETE && lease_owner==1);
    probe[1]=1;send_packet(7,3,sizeof(probe),0,probe,sizeof(probe));send_packet(6,3,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==BUSY);
    uint8_t restart[]={DONGLE_FEATURE_RESTART_AUDIO,DONGLE_RESTART_AUDIO_ACTION_START,1,0,0,0};
    send_packet(7,4,sizeof(restart),0,restart,sizeof(restart));send_packet(6,4,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==BUSY && lease_owner==1);
    restart[1]=DONGLE_RESTART_AUDIO_ACTION_QUERY;
    send_packet(7,5,sizeof(restart),0,restart,sizeof(restart));send_packet(6,5,0,0,NULL,0);
    assert(clients[0].phase==COMPLETE && lease_owner==1);
    uint8_t game_buffer[]={DONGLE_FEATURE_GAME_BUFFER,60};
    send_packet(7,6,2,0,game_buffer,2);send_packet(6,6,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==BUSY && lease_owner==1);
    send_packet(7,7,1,0,game_buffer,1);send_packet(6,7,0,0,NULL,0);
    assert(clients[0].phase==COMPLETE && lease_owner==1);
    uint8_t mtic[]={DONGLE_FEATURE_MTIC_READ,1,1,1,2,3,4,5,6,10,0,0,0};
    send_packet(7,8,sizeof(mtic),0,mtic,sizeof(mtic));send_packet(6,8,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==BUSY && lease_owner==1);
    uint8_t charge[40]={DONGLE_FEATURE_CHARGE_TO_FULL,9,0,0,0,42};
    send_packet(7,9,40,0,charge,40);send_packet(6,9,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==BUSY && !charge_requests);
    release_lease();
    send_phone(7,3,40,0,charge,40);send_phone(6,3,0,0,NULL,0);
    assert(clients[1].phase==FAILED && clients[1].failure==UNSUPPORTED && !charge_requests);
    send_packet(7,10,39,0,charge,39);send_packet(6,10,0,0,NULL,0);
    assert(clients[0].phase==FAILED && clients[0].failure==MALFORMED && !charge_requests);
    aacp_result=0;
    send_packet(7,11,40,0,charge,40);send_packet(6,11,0,0,NULL,0);
    assert(clients[0].phase==RUNNING && charge_requests==1);
    aacp_result=1;dongle_rpc_poll();
    assert(clients[0].phase==COMPLETE && clients[0].total==1 && clients[0].payload[0]==2);
    assert(transport_owner<0);
    send_packet(5,11,0,0,NULL,0); // A late cancel cannot erase an already published write receipt.
    assert(clients[0].published[21]==COMPLETE && clients[0].published[22]==2 && charge_requests==1);
    send_packet(7,12,40,0,charge,40);
    dongle_put32(malformed+8,connection-1);dongle_put32(malformed+12,12);
    dongle_rpc_set(malformed+1,63);dongle_rpc_poll();
    assert(clients[0].phase==ASSEMBLING); // Bad padding in an old generation cannot abort this one.
    clock_ms+=3500;
    send_packet(6,12,0,0,NULL,0); // The commit is queued before the watchdog gets its next poll.
    assert(clients[0].phase==FAILED && clients[0].failure==TIMEOUT && charge_requests==1);
    dongle_rpc_available(false);assert(!dongle_rpc_usb_current(connection));
    test_heart_report();
    puts("dongle RPC: dirty publication, live transport/deadlines, fragments, pages, replay, cancellation and generation fencing passed");
    return 0;
}
