// SPDX-License-Identifier: GPL-3.0-only
#include "btstack.h"
#include "dongle_finder.h"
#include "btstack_ble_scan.h"
#include "btstack_aacp.h"
#include "btstack_hci.h"
#include "case_find.h"
#include "../tinyusb/dongle_protocol.h"
#include "../tinyusb/dongle_client.h"
#include <limits.h>

#define LEASE_MS ((unsigned)DONGLE_NEARBY_FINDER_LEASE_MILLISECONDS)
#define RECENT_MS ((unsigned)DONGLE_NEARBY_FINDER_OLD_READING_AFTER_MILLISECONDS)
static bool active,heard;
static uint8_t owner,pair[6],irk[16];
static uint32_t session,matches;
static uint64_t lease,heard_at;
static int16_t readings[7];
static int32_t smoothed,history[5];
static unsigned reading_count,reading_next,history_count,history_next;
typedef struct { uint64_t at;uint32_t count;uint8_t address[6];bool valid; } seen_t;
static seen_t seen[BLE_SCAN_CACHE_SIZE];

// Independent of the bud scan session. The Windows client owns the 24-hour
// deadline. If it disappears this short lease ends even with the lid open.
static struct {
    uint64_t renewed, next_attempt;
    uint32_t session, matches, successes, attempts;
    uint8_t pair[6], bound[6];
    bool active;
    ble_scan_report_t last;
} search;

static void case_record_success(uint64_t now) {
    uint32_t successes = case_find_successes();
    if (successes == search.successes) return;
    search.successes = successes;
    search.next_attempt = now + 480000u;
}
static void case_clear_reading(void) {
    case_find_cancel();
    search.matches = 0;
    memset(&search.last,0,sizeof(search.last));
}
static void case_stop(void) {
    // A link can complete immediately before USB loss or a Stop request.
    if (search.active) case_record_success(dongle_uptime_ms());
    case_clear_reading();
    search.active = false;
}
uint32_t dongle_case_finder_lease(void) {
    if (!search.active || dongle_uptime_ms() - search.renewed >= DONGLE_CASE_FINDER_LEASE_MILLISECONDS ||
        !bt_hci_selected_bond(search.pair)) return 0;
    return search.session;
}
static bool case_current(void) {
    uint8_t address[6];
    if (!aacp_case_address(address)) {
        // A temporary loss of identification must not reset this case's cooldown.
        if (search.matches) case_clear_reading();
        return false;
    }
    if (memcmp(address,search.bound,6)) {
        case_clear_reading();
        memcpy(search.bound,address,6);
        search.successes = case_find_successes();
        search.next_attempt = 0;
    }
    return true;
}
void dongle_case_setup_report(const ble_scan_report_t *report) {
    if (!dongle_case_finder_lease() || report->address_type != 0 || !report->rssi_valid ||
        report->rssi < -126 || report->rssi > 20 || !case_current() ||
        memcmp(search.bound,report->address,6) || (search.matches && report->received_ms <= search.last.received_ms) ||
        dongle_uptime_ms() - report->received_ms >= DONGLE_CASE_FINDER_OLD_READING_AFTER_MILLISECONDS) return;
    search.last = *report;
    if (search.matches != UINT32_MAX) ++search.matches;
}
static void case_poll(void) {
    if (!search.active) {
        if (case_find_busy()) case_find_poll(false);
        return;
    }
    if (!dongle_case_finder_lease()) { case_stop(); return; }
    bool allowed = case_current() && ble_scan_observing();
    case_find_poll(allowed);
    uint64_t now = dongle_uptime_ms();
    case_record_success(now);
    if (!allowed || !search.matches || search.last.received_ms < search.next_attempt || case_find_busy() ||
        now - search.last.received_ms > 2000u || search.last.event_type != 0) return;
    // Busy audio and route changes defer an attempt without consuming a retry.
    if (!bt_hci_case_available(search.last.address)) { search.next_attempt = now + 2000u; return; }
    search.next_attempt = now + 60000u;
    ++search.attempts;
    case_find_start(&search.last);
}
void dongle_case_finder_report(diagnostic_write_t write) {
    uint8_t address[6];
    bool known = aacp_case_address(address);
    bool live = known && dongle_case_finder_lease() && search.matches &&
        !memcmp(address,search.last.address,6);
    write("[FIND] lease=%lu known=%u matches=%lu age_ms=%lu links=%lu attempts=%lu busy=%u\n",
          (unsigned long)dongle_case_finder_lease(), (unsigned)known,
          (unsigned long)(live ? search.matches : 0),
          (unsigned long)(live ? dongle_age_ms(dongle_uptime_ms(),search.last.received_ms) : UINT32_MAX),
          (unsigned long)case_find_successes(), (unsigned long)search.attempts, (unsigned)case_find_busy());
}
uint8_t dongle_case_finder_request(uint8_t action, uint8_t *out) {
    if (action > DONGLE_CASE_FINDER_ACTION_STOP || !out) return DONGLE_MALFORMED;
    uint64_t now = dongle_uptime_ms();
    if (search.active && !dongle_case_finder_lease()) case_stop();
    if (action == DONGLE_CASE_FINDER_ACTION_STOP) case_stop();
    if (action == DONGLE_CASE_FINDER_ACTION_RENEW) {
        const uint8_t *selected = (const uint8_t *)get_device_addr();
        if (!selected || !bt_hci_selected_bond(selected)) return DONGLE_UNSUPPORTED;
        if (!search.active) {
            if (memcmp(search.pair,selected,6)) {
                search.next_attempt = 0;
                search.successes = case_find_successes();
            }
            memcpy(search.pair,selected,6);
            if (!++search.session) ++search.session;
            search.active = true;
        }
        search.renewed = now;
    }
    bool known = case_current();
    ble_scan_stats_t stats;
    ble_scan_get_stats(&stats);
    uint32_t age = search.matches ? dongle_age_ms(now,search.last.received_ms) : DONGLE_NEARBY_FINDER_AGE_UNKNOWN;
    uint8_t state = !search.active || !known ? DONGLE_NEARBY_FINDER_STATE_STOPPED :
        !ble_scan_observing() ? DONGLE_NEARBY_FINDER_STATE_PAUSED :
        !search.matches ? DONGLE_NEARBY_FINDER_STATE_LISTENING :
        age >= DONGLE_CASE_FINDER_OLD_READING_AFTER_MILLISECONDS ? DONGLE_NEARBY_FINDER_STATE_OLD_READING :
        DONGLE_NEARBY_FINDER_STATE_HEARD;
    memset(out,0,DONGLE_NEARBY_FINDER_SIZE);
    out[DONGLE_NEARBY_FINDER_OFFSET_VERSION] = DONGLE_NEARBY_FINDER_VERSION;
    out[DONGLE_NEARBY_FINDER_OFFSET_STATE] = state | (known ? DONGLE_NEARBY_FINDER_IDENTITY_AVAILABLE_FLAG : 0) |
        (search.active && known ? DONGLE_CASE_FINDER_LEASE_FLAG : 0);
    out[DONGLE_NEARBY_FINDER_OFFSET_RSSI] = search.matches ? (uint8_t)search.last.rssi : DONGLE_NEARBY_FINDER_RSSI_UNKNOWN;
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_LAST_HEARD_AGE_MILLISECONDS,age);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_MATCHED_REPORTS,search.matches);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_PAUSE_FLAGS,stats.pause_reasons);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_SESSION,search.session);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_SMOOTHED_RSSI,(uint32_t)DONGLE_NEARBY_FINDER_SMOOTHED_RSSI_UNKNOWN);
    return DONGLE_ACCEPTED;
}

static void clear_readings(void) {
    reading_count=reading_next=history_count=history_next=0;
    smoothed=DONGLE_NEARBY_FINDER_SMOOTHED_RSSI_UNKNOWN;
}
static void clear(void) {
    active=heard=false;matches=0;clear_readings();memset(seen,0,sizeof(seen));
    volatile uint8_t *key=irk;for(unsigned i=0;i<sizeof(irk);i++)key[i]=0;
    memset(pair,0,sizeof(pair));
}
static bool selected_key(uint8_t address[6],uint8_t key[16]) {
    const uint8_t *selected=(const uint8_t *)get_device_addr();
    return selected && aacp_pair_irk(address,key) && !memcmp(selected,address,6);
}
// Control requests can arrive before the next scan poll. Retire the old session
// before checking ownership, reporting its readings or extending its lease.
static bool finder_identity(uint64_t now,uint8_t address[6],uint8_t key[16]) {
    bool valid=selected_key(address,key);
    if(active && (now-lease>=LEASE_MS || !valid || memcmp(address,pair,6) || memcmp(key,irk,16)))clear();
    return valid;
}
static bool check_session(uint64_t now) {
    uint8_t address[6],key[16];
    bool valid=finder_identity(now,address,key);
    memset(key,0,sizeof(key));
    return valid;
}
bool dongle_finder_active(void) { return active || dongle_case_finder_lease(); }
uint8_t dongle_finder_start(uint8_t client) {
    if(client>=DONGLE_CLIENT_COUNT)return DONGLE_MALFORMED;
    uint64_t now=dongle_uptime_ms();
    uint8_t address[6],key[16];
    if(!finder_identity(now,address,key)){memset(key,0,sizeof(key));return DONGLE_UNSUPPORTED;}
    if(active && owner!=client){memset(key,0,sizeof(key));return DONGLE_BUSY;}
    clear();memcpy(pair,address,6);memcpy(irk,key,16);memset(key,0,sizeof(key));
    owner=client;active=true;lease=now;
    if(!++session)++session;
    return DONGLE_ACCEPTED;
}
uint8_t dongle_finder_stop(uint8_t client) {
    if(client>=DONGLE_CLIENT_COUNT)return DONGLE_MALFORMED;
    if(active)check_session(dongle_uptime_ms());
    if(active && owner!=client)return DONGLE_BUSY;
    clear();return DONGLE_ACCEPTED;
}
void dongle_finder_disconnect(uint8_t client) {
    if (client==DONGLE_CLIENT_USB) case_stop();
    if(active && owner==client)clear();
}
static const uint8_t *proximity(const ble_scan_report_t *r) {
    const uint8_t *record=NULL;
    for(unsigned at=0;at<r->data_length;){
        unsigned n=r->data[at++];
        if (!n) {
            while (at<r->data_length) if (r->data[at++]) return NULL;
            break;
        }
        if(n>r->data_length-at)return NULL;
        if(n>=3 && r->data[at]==0xff && r->data[at+1]==0x4c && r->data[at+2]==0){
            for(unsigned p=at+3;p<at+n;){
                if(at+n-p<2)return NULL;
                unsigned size=r->data[p+1];
                if(size>at+n-p-2)return NULL;
                if(r->data[p]==7) {
                    if (record || size!=25 || r->data[p+2]!=1) return NULL;
                    record=r->data+p;
                }
                p+=size+2;
            }
        }
        at+=n;
    }
    return record;
}
static bool resolves(const ble_scan_report_t *r,const uint8_t identity[16]) {
    if((r->address_type!=1 && r->address_type!=3) || (r->address[0]&0xc0)!=0x40)return false;
    uint8_t key[16],input[16]={0},output[16];
    for(unsigned i=0;i<16;i++)key[i]=identity[15-i];
    memcpy(input+13,r->address,3);btstack_aes128_calc(key,input,output);
    return !memcmp(output+13,r->address+3,3);
}
void dongle_bud_proximity_report(const ble_scan_report_t *report) {
    const uint8_t *p=proximity(report);
    if (!p || p[3]!=0x27 || p[4]!=0x20) return; // Pro 3 bud layout, excluding the separate case advertisement.
    bool activity=aacp_bud_activity_wanted(), lid=(p[5]&0x44)!=0;
    if (!activity && !lid) return;
    uint8_t address[6],key[16];
    if (selected_key(address,key) && resolves(report,key)) {
        // The lid can be visible before the control socket reconnects. Only routing needs that socket.
        if (lid) aacp_pair_lid_observe(p[8],report->received_ms);
        if (activity && aacp_secure_control_peer(address)) aacp_bud_activity(p[10],p[5]);
    }
    memset(key,0,sizeof(key));
}
static void observe(const ble_scan_report_t *r,unsigned slot,void *context) {
    uint64_t now=*(uint64_t *)context;
    if(slot>=BLE_SCAN_CACHE_SIZE || r->data_length>BLE_SCAN_DATA_MAX)return;
    seen_t *s=&seen[slot];
    if(s->valid && s->count==r->reports && s->at==r->received_ms && !memcmp(s->address,r->address,6))return;
    s->valid=true;s->count=r->reports;s->at=r->received_ms;memcpy(s->address,r->address,6);
    if(!r->rssi_valid || r->rssi < -126 || r->rssi > 20 ||
        now-r->received_ms>RECENT_MS || !proximity(r) || !resolves(r,irk))return;
    if(heard && r->received_ms<heard_at)return;
    if(!heard || r->received_ms-heard_at>10000)clear_readings();
    readings[reading_next]=r->rssi;reading_next=(reading_next+1)%7;
    if(reading_count<7)++reading_count;
    int16_t sorted[7];memcpy(sorted,readings,reading_count*sizeof(*sorted));
    for(unsigned i=1;i<reading_count;i++){
        int16_t value=sorted[i];unsigned j=i;
        while(j && sorted[j-1]>value){sorted[j]=sorted[j-1];--j;}sorted[j]=value;
    }
    int32_t median=(int32_t)sorted[reading_count/2]*256;
    smoothed=smoothed==DONGLE_NEARBY_FINDER_SMOOTHED_RSSI_UNKNOWN?median:(smoothed*7+median*3)/10;
    history[history_next]=smoothed;history_next=(history_next+1)%5;
    if(history_count<5)++history_count;
    heard=true;heard_at=r->received_ms;++matches;
}
void dongle_finder_poll(void) {
    case_poll();
    if(!active)return;
    uint64_t now=dongle_uptime_ms();
    check_session(now);
    if(!active || !ble_scan_observing())return;
    ble_scan_visit(observe,&now);
}
uint16_t dongle_finder_snapshot(uint8_t client,uint8_t *out,uint16_t cap) {
    if(!out || cap<DONGLE_NEARBY_FINDER_SIZE || client>=DONGLE_CLIENT_COUNT)return 0;
    uint64_t now=dongle_uptime_ms();
    bool identity=check_session(now);
    if(active && owner!=client)return 0;
    if(active)lease=now;
    ble_scan_stats_t stats;ble_scan_get_stats(&stats);
    memset(out,0,DONGLE_NEARBY_FINDER_SIZE);out[DONGLE_NEARBY_FINDER_OFFSET_VERSION]=DONGLE_NEARBY_FINDER_VERSION;
    uint64_t age=heard?now-heard_at:UINT64_MAX;
    uint8_t *state=out+DONGLE_NEARBY_FINDER_OFFSET_STATE;
    *state=!active?DONGLE_NEARBY_FINDER_STATE_STOPPED:!ble_scan_observing()?DONGLE_NEARBY_FINDER_STATE_PAUSED:
        !heard?DONGLE_NEARBY_FINDER_STATE_LISTENING:age>RECENT_MS?DONGLE_NEARBY_FINDER_STATE_OLD_READING:
        DONGLE_NEARBY_FINDER_STATE_HEARD;
    out[DONGLE_NEARBY_FINDER_OFFSET_RSSI]=heard?(uint8_t)readings[(reading_next+6)%7]:DONGLE_NEARBY_FINDER_RSSI_UNKNOWN;
    if(*state==DONGLE_NEARBY_FINDER_STATE_HEARD && age<=10000 && history_count==5){
        int32_t delta=smoothed-history[history_next];
        out[DONGLE_NEARBY_FINDER_OFFSET_TREND]=delta>=768?DONGLE_NEARBY_FINDER_TREND_STRONGER:
            delta<=-768?DONGLE_NEARBY_FINDER_TREND_WEAKER:DONGLE_NEARBY_FINDER_TREND_STEADY;
    }
    if(identity)*state|=DONGLE_NEARBY_FINDER_IDENTITY_AVAILABLE_FLAG;
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_LAST_HEARD_AGE_MILLISECONDS,
        heard?dongle_age_ms(now,heard_at):DONGLE_NEARBY_FINDER_AGE_UNKNOWN);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_MATCHED_REPORTS,matches);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_PAUSE_FLAGS,stats.pause_reasons);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_SESSION,session);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_SMOOTHED_RSSI,(uint32_t)smoothed);
    return DONGLE_NEARBY_FINDER_SIZE;
}
