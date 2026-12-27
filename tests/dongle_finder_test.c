// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#ifdef FINDER_REAL_AES
#include "rijndael.h"
#endif
#include "../src/btstack/dongle_finder.c"
static uint8_t selected_peer[6]={1,2,3,4,5,6};
static uint8_t key_fixture[16]={0x79,4,0x65,0x1e,0xe2,0xcc,0xd9,0x26,0xf2,0x6e,0x20,0xee,0x3e,0xcc,0xde,0x79};
static bool identity=true;
static bool standby=true,secure=true;
static unsigned activities,lid_reports;
bool aacp_bud_activity_wanted(void) {return standby;}
bool aacp_secure_control_peer(const uint8_t addr[6]) {return secure && !memcmp(addr,selected_peer,6);}
void aacp_bud_activity(uint8_t state,uint8_t wear) {assert(state==4 && wear==0x2a);++activities;}
static uint64_t now=100;
static ble_scan_stats_t scan={.controller_ready=true,.le_supported=true,.scan_requested=true};
static bool linked, case_known, case_busy;
bool bt_hci_case_available(const uint8_t addr[6]) {(void)addr;return !case_busy;}
static unsigned links, successes;
static uint8_t case_addr[6]={0x10,2,3,4,5,6};
bool aacp_case_address(uint8_t out[6]) {memcpy(out,case_addr,6);return case_known;}
bool bt_hci_selected_bond(const uint8_t addr[6]) {return !memcmp(selected_peer,addr,6);}
bool ble_scan_observing(void){return scan.scan_requested && !scan.pause_reasons;}
bool case_find_start(const ble_scan_report_t *r) {
    assert(!linked && !memcmp(r->address,case_addr,6));
    linked=true; ++links;return true;
}
void case_find_cancel(void){linked=false;}
void case_find_poll(bool allowed){if (!allowed) case_find_cancel();}
bool case_find_busy(void){return linked;}
uint32_t case_find_successes(void){return successes;}
void aacp_pair_lid_observe(uint8_t lid,uint64_t received_ms) {
    assert(lid==0x89 && received_ms==now);
    ++lid_reports;
}
static ble_scan_report_t records[8];static unsigned record_count;
uint32_t btstack_run_loop_get_time_ms(void){return (uint32_t)now;}
uint64_t dongle_uptime_ms(void){return now;}
bd_addr_t *get_device_addr(void){return (bd_addr_t *)&selected_peer;}
bool aacp_pair_irk(uint8_t address[6],uint8_t key[16]){if(!identity)return false;memcpy(address,selected_peer,6);memcpy(key,key_fixture,16);return true;}
void ble_scan_get_stats(ble_scan_stats_t *out){*out=scan;}
void ble_scan_visit(void(*visit)(const ble_scan_report_t *,unsigned,void *),void *ctx){for(unsigned i=0;i<record_count;i++)visit(&records[i],i,ctx);}
void btstack_aes128_calc(const uint8_t *key,const uint8_t *input,uint8_t *out){
#ifdef FINDER_REAL_AES
    uint32_t schedule[44];int rounds=rijndaelSetupEncrypt(schedule,key,128);rijndaelEncrypt(schedule,rounds,input,out);
#else
    // Deterministic fixture cipher for policy tests; --real test uses pinned AES.
    memset(out,0,16);out[13]=(uint8_t)(key[0]^input[13]^0xb2);
    out[14]=(uint8_t)(key[1]^input[14]^0x19);out[15]=(uint8_t)(key[2]^input[15]^0x2a);
#endif
}
static void address_for(uint8_t out[6],uint8_t prand){
    uint8_t key[16],input[16]={0},cipher[16];
    for(unsigned i=0;i<16;i++)key[i]=key_fixture[15-i];
    input[13]=prand;input[14]=0x16;input[15]=0x2b;
    btstack_aes128_calc(key,input,cipher);memcpy(out,input+13,3);memcpy(out+3,cipher+13,3);
}
static void report(unsigned slot,uint8_t prand,int8_t rssi){
    ble_scan_report_t *r=&records[slot];memset(r,0,sizeof(*r));address_for(r->address,prand);
    r->address_type=1;r->rssi=rssi;r->rssi_valid=true;r->received_ms=now;r->reports=1;
    const uint8_t header[]={30,0xff,0x4c,0,7,25,1};memcpy(r->data,header,sizeof(header));r->data_length=31;
    if(record_count<=slot)record_count=slot+1;
}
static uint32_t field(const uint8_t *p,unsigned at){return dongle_u32(p+at);}
static void check_paired_lid_before_control(void) {
    report(0,0x5a,-60);
    ble_scan_report_t bud=records[0];
    bud.data[7]=0x27;bud.data[8]=0x20;bud.data[12]=0x89;
    standby=secure=false;
    dongle_bud_proximity_report(&bud);assert(!lid_reports); // Both buds out.
    bud.data[9]=0x04;dongle_bud_proximity_report(&bud);
    bud.data[9]=0x40;dongle_bud_proximity_report(&bud);
    assert(lid_reports==2 && !activities && !dongle_finder_active());
    identity=false;dongle_bud_proximity_report(&bud);identity=true;
    bud.address[5]^=1;dongle_bud_proximity_report(&bud);bud.address[5]^=1;
    bud.data[7]=0x24;dongle_bud_proximity_report(&bud);bud.data[7]=0x27;
    bud.data[6]=6;dongle_bud_proximity_report(&bud);bud.data[6]=1;
    bud.data_length--;dongle_bud_proximity_report(&bud);
    assert(lid_reports==2 && !activities);
    standby=secure=true;
}
static void check_reads_before_poll(void) {
    uint8_t out[24];
    for(unsigned change=0;change<4;++change) {
        assert(dongle_finder_start(0)==DONGLE_ACCEPTED);
        report(0,0x5a,-60);dongle_finder_poll();
        assert(dongle_finder_snapshot(0,out,24)==24 && field(out,8)==1);
        if(change==0) {
            now+=LEASE_MS-1;
            assert(dongle_finder_snapshot(0,out,24)==24 && field(out,8)==1);
            now+=LEASE_MS-1;
            assert(!dongle_finder_snapshot(1,out,24)); // A different client cannot renew it.
            ++now;
        } else if(change==1)selected_peer[0]++;
        else if(change==2)key_fixture[0]^=1;
        else identity=false;
        assert(dongle_finder_snapshot(0,out,24)==24);
        assert(!dongle_finder_active() && !(out[1]&0x7f) && out[2]==127 && !field(out,8));
        if(change==1)selected_peer[0]--;
        if(change==2)key_fixture[0]^=1;
        identity=true;
    }
    assert(dongle_finder_start(0)==DONGLE_ACCEPTED);
    now+=LEASE_MS;
    assert(dongle_finder_start(1)==DONGLE_ACCEPTED);
    assert(dongle_finder_stop(1)==DONGLE_ACCEPTED);
}
static void check_case_signal(void) {
    uint8_t reply[24];
    ble_scan_report_t r={.rssi=-51,.rssi_valid=true,.received_ms=now};
    memcpy(r.address,case_addr,6);
    assert(dongle_case_finder_request(3,reply)==DONGLE_MALFORMED);
    assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED && !reply[1]);
    dongle_case_setup_report(&r);dongle_finder_poll();assert(!links);
    case_known=true;
    r.address[5]++;dongle_case_setup_report(&r);r.address[5]--;
    r.address_type=1;dongle_case_setup_report(&r);r.address_type=0;
    assert(dongle_case_finder_request(0,reply)==DONGLE_ACCEPTED && reply[1]==0xc1 && reply[2]==127);
    case_busy=true;
    dongle_case_setup_report(&r);dongle_finder_poll();assert(!links);
    case_busy=false;
    now+=2000;dongle_finder_poll();assert(!links); // Need a new sighting after deferral.
    r.received_ms=now;dongle_case_setup_report(&r);dongle_finder_poll();assert(links==1);
    assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED && reply[1]==0xc2 && (int8_t)reply[2]==-51);
    ++successes;linked=false;dongle_finder_poll();
    // Losing the component match hides all readings. Reidentifying this same
    // case must not allow another link before the eight-minute deadline.
    case_known=false;
    assert(dongle_case_finder_request(0,reply)==DONGLE_ACCEPTED && !reply[1] && !field(reply,8));
    case_known=true;
    assert(dongle_case_finder_request(0,reply)==DONGLE_ACCEPTED && reply[1]==0xc1);
    dongle_case_setup_report(&r);dongle_finder_poll();assert(links==1);
    scan.scan_requested=false; // Controller stopped without an explicit pause flag.
    assert(dongle_case_finder_request(0,reply)==DONGLE_ACCEPTED && reply[1]==0xc4 && !field(reply,12));
    scan.scan_requested=true;
    for (unsigned i=0;i<120;++i) {
        now+=4000;
        assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED);
        if (i==4) assert(reply[1]==0xc3);
        dongle_finder_poll();
        assert(links==1); // Old scan data never extends the beacon.
    }
    r.received_ms=now;dongle_case_setup_report(&r);dongle_finder_poll();assert(links==2);
    now+=4999;assert(dongle_case_finder_request(0,reply)==DONGLE_ACCEPTED && linked);
    ++now;dongle_finder_poll();assert(!linked && !dongle_case_finder_lease());
    assert(dongle_case_finder_request(0,reply)==DONGLE_ACCEPTED && reply[1]==0x80 && reply[2]==127);
    assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED && reply[1]==0xc1);
    now+=60001;dongle_finder_poll();assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED);
    r.received_ms=now;dongle_case_setup_report(&r);dongle_finder_poll();assert(links==3);
    // Unknown or replacement components must never inherit another case's retry budget.
    ++successes;
    ++case_addr[5]; ++r.address[5]; ++now; r.received_ms=now;
    dongle_case_setup_report(&r);dongle_finder_poll();assert(linked && links==4 && search.matches==1);
    ++successes;
    selected_peer[1]++;dongle_finder_poll();assert(!linked && !dongle_case_finder_lease());
    assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED && reply[1]==0xc1);
    dongle_case_setup_report(&r);dongle_finder_poll();assert(linked && links==5);
    // A USB disconnect can land between link completion and the next poll.
    // Reopening Find after eight minutes must not start a second cooldown.
    ++successes;linked=false;dongle_finder_disconnect(DONGLE_CLIENT_USB);
    now+=480000; r.received_ms=now;
    assert(dongle_case_finder_request(1,reply)==DONGLE_ACCEPTED && reply[1]==0xc1);
    dongle_case_setup_report(&r);dongle_finder_poll();assert(linked && links==6);
    assert(dongle_case_finder_request(2,reply)==DONGLE_ACCEPTED && !linked && !dongle_finder_active());
    selected_peer[1]--;case_addr[5]--;
    case_known=false;now=100;
}
static void check_unavailable_scanner(void) {
    uint8_t out[24];
    assert(dongle_finder_start(0)==DONGLE_ACCEPTED);
    for (unsigned i=0;i<5;++i) {
        ++now;report(0,0x5a,-60);dongle_finder_poll();
    }
    assert(dongle_finder_snapshot(0,out,24)==24 && out[1]==0x82 && out[3]);
    scan.scan_requested=false;
    assert(dongle_finder_snapshot(0,out,24)==24 && out[1]==0x84 && !out[3] && !field(out,12));
    scan.scan_requested=true;
    assert(dongle_finder_snapshot(0,out,24)==24 && out[1]==0x82 && out[3]);
    assert(dongle_finder_stop(0)==DONGLE_ACCEPTED);
}
int main(void){
    check_case_signal();
    check_unavailable_scanner();
    check_paired_lid_before_control();
    uint8_t out[24];assert(dongle_finder_snapshot(0,out,24)==24 && out[1]==0x80 && out[2]==127);
    identity=false;assert(dongle_finder_start(0)==DONGLE_UNSUPPORTED);identity=true;
    assert(dongle_finder_start(0)==DONGLE_ACCEPTED);assert(dongle_finder_start(1)==DONGLE_BUSY);
    report(0,0x5a,-70);
    ble_scan_report_t bud=records[0];
    bud.data[7]=0x27;bud.data[8]=0x20;bud.data[9]=0x2a;bud.data[14]=4;
    dongle_bud_proximity_report(&bud);assert(activities==1);
    standby=false;dongle_bud_proximity_report(&bud);standby=true;
    bud.address[5]^=1;dongle_bud_proximity_report(&bud);bud.address[5]^=1;
    bud.data[6]=6;dongle_bud_proximity_report(&bud);bud.data[6]=1;
    bud.data[7]=0x24;dongle_bud_proximity_report(&bud);bud.data[7]=0x27;
    bud.data_length--;dongle_bud_proximity_report(&bud);assert(activities==1);
#ifdef FINDER_REAL_AES
    const uint8_t capod_fixture[]={0x5a,0x16,0x2b,0x91,0xd1,0xcd};assert(!memcmp(records[0].address,capod_fixture,6));
#endif
    dongle_finder_poll();assert(dongle_finder_snapshot(0,out,24)==24 && out[1]==0x82 && field(out,8)==1 && field(out,20)==(uint32_t)(-70*256));
    report(1,0x5a,-10);records[1].address[5]^=1;dongle_finder_poll();dongle_finder_snapshot(0,out,24);assert(field(out,8)==1);
    now++;report(1,0x5b,-65);dongle_finder_poll();dongle_finder_poll();dongle_finder_snapshot(0,out,24);assert(field(out,8)==2);
    assert(!dongle_finder_snapshot(1,out,24) && dongle_finder_stop(1)==DONGLE_BUSY);
    for(unsigned i=0;i<5;i++){now+=20000;dongle_finder_snapshot(0,out,24);dongle_finder_poll();}
    dongle_finder_snapshot(0,out,24);assert((out[1]&0x7f)==3 && out[3]==0 && field(out,8)==2);
    scan.pause_reasons=BLE_SCAN_PAUSE_MIC;now++;report(0,0x5c,-30);dongle_finder_poll();dongle_finder_snapshot(0,out,24);
    assert((out[1]&0x7f)==4 && field(out,8)==2);
    scan.pause_reasons=0;dongle_finder_poll();dongle_finder_snapshot(0,out,24);assert(field(out,8)==3 && field(out,20)==(uint32_t)(-30*256));
    identity=false;dongle_finder_poll();assert(!dongle_finder_active());identity=true;
    assert(dongle_finder_start(0)==1);dongle_finder_disconnect(1);assert(dongle_finder_active());
    selected_peer[0]++;dongle_finder_poll();assert(!dongle_finder_active());
    assert(dongle_finder_start(0)==1);now+=30000;dongle_finder_poll();assert(!dongle_finder_active());
    assert(dongle_finder_start(0)==1);dongle_finder_disconnect(0);assert(!dongle_finder_active());
    assert(dongle_finder_stop(0)==1 && !dongle_finder_snapshot(0,out,23));
    now=UINT32_MAX-10;assert(dongle_finder_start(0)==1);now=(UINT64_C(1)<<32)+20;dongle_finder_poll();assert(dongle_finder_active());
    report(0,0x5d,-40);dongle_finder_poll();dongle_finder_snapshot(0,out,24);
    assert((out[1]&0x7f)==2 && field(out,4)==0);
    now+=UINT64_C(1)<<32;lease=now-1; // Isolate age saturation from lease expiry.
    dongle_finder_snapshot(0,out,24);dongle_finder_poll();
    dongle_finder_snapshot(0,out,24);assert((out[1]&0x7f)==3 && field(out,4)==UINT32_MAX-1u);
    dongle_finder_stop(0);for(unsigned i=0;i<16;i++)assert(irk[i]==0);
    check_reads_before_poll();
    puts("finder: selected IRK, address rotation, two pairs, long gaps, HQ mic pause, cancellation, lease and wrap passed");
}
