// SPDX-License-Identifier: GPL-3.0-only
#include "dongle_rpc.h"
#include "airpods_update.h"
#include "dongle_protocol.h"
#include "dongle_control.h"
#include "dongle_features.h"
#include "uac.h"
#include "../btstack/btstack_att.h"
#include "../btstack/btstack_aacp.h"
#include "hardware/sync.h"
#include "btstack_run_loop.h"

#define RPC_LIMIT DONGLE_RPC_MAXIMUM_PAYLOAD_LENGTH
#define CHUNK DONGLE_RPC_MAXIMUM_FRAGMENT_LENGTH
#define RPC_TIMEOUT_MS 3500u
#define LEASE_IDLE_MS 5000u
#define LEASE_MAX_MS 30000u
enum { IDLE=DONGLE_RPC_PHASE_IDLE, ASSEMBLING=DONGLE_RPC_PHASE_ASSEMBLING, RUNNING=DONGLE_RPC_PHASE_RUNNING,
       COMPLETE=DONGLE_RPC_PHASE_COMPLETE, FAILED=DONGLE_RPC_PHASE_FAILED };
enum { MALFORMED=DONGLE_RPC_ERROR_MALFORMED, BUSY=DONGLE_RPC_ERROR_BUSY, STALE=DONGLE_RPC_ERROR_STALE,
       DISCONNECTED=DONGLE_RPC_ERROR_DISCONNECTED, TIMEOUT=DONGLE_RPC_ERROR_TIMEOUT,
       TRANSPORT=DONGLE_RPC_ERROR_TRANSPORT, UNSUPPORTED=DONGLE_RPC_ERROR_UNSUPPORTED,
       CANCELLED=DONGLE_RPC_ERROR_CANCELLED };
typedef struct {
    uint8_t incoming[DONGLE_REPORT_SIZE], published[DONGLE_REPORT_SIZE], payload[RPC_LIMIT];
    volatile bool queued, online;
    volatile uint32_t epoch;
    uint32_t seen_epoch, target, sequence, touched;
    uint16_t total, received, page;
    uint8_t operation, phase, failure;
    bool dirty, heart_rate;
} rpc_client_t;
static rpc_client_t clients[DONGLE_CLIENT_COUNT];
// Only the USB report can hold a sample. Publish its lifetime with the bytes under IRQ exclusion.
static struct { uint32_t epoch, at; volatile bool pending; } heart_reply;
static int transport_owner = -1;
static int lease_owner = -1;
static uint32_t lease_target, lease_token, lease_serial, lease_touched, lease_started;
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void put16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void retire_heart_reply(uint8_t *report) {
    // Keep the generation and sequence readable for the next transaction.
    memset(report + DONGLE_RPC_OFFSET_TOTAL_LENGTH, 0, DONGLE_REPORT_SIZE - DONGLE_RPC_OFFSET_TOTAL_LENGTH);
    put16(report + DONGLE_RPC_OFFSET_TOTAL_LENGTH, 1);
    report[DONGLE_RPC_OFFSET_FRAGMENT_LENGTH] = 1;
    report[DONGLE_RPC_OFFSET_RESPONSE_PHASE] = FAILED;
    report[DONGLE_RPC_OFFSET_PAYLOAD] = STALE;
    heart_reply.pending = false;
}
static void refresh_heart_reply(uint8_t *report, uint32_t now, bool reading) {
    uint32_t elapsed = now - heart_reply.at;
    uint8_t *status = report + DONGLE_RPC_OFFSET_PAYLOAD;
    bool active = status[DONGLE_HEART_RATE_STATUS_OFFSET_FLAGS] & DONGLE_HEART_RATE_STATUS_FLAG_ACTIVE;
    if (elapsed >= DONGLE_HEART_RATE_STATUS_LEASE_MS ||
        (active && !aacp_heart_rate_current(heart_reply.epoch))) {
        retire_heart_reply(report);
        return;
    }
    if (!(status[DONGLE_HEART_RATE_STATUS_OFFSET_FLAGS] & DONGLE_HEART_RATE_STATUS_FLAG_VALID)) return;
    uint8_t *age = status + DONGLE_HEART_RATE_STATUS_OFFSET_AGE_MILLISECONDS;
    uint32_t actual = dongle_u32(age) + elapsed;
    if (actual >= DONGLE_HEART_RATE_STATUS_MAX_AGE_MS) {
        status[DONGLE_HEART_RATE_STATUS_OFFSET_FLAGS] &= ~DONGLE_HEART_RATE_STATUS_FLAG_VALID;
        status[DONGLE_HEART_RATE_STATUS_OFFSET_BPM] = 0;
        dongle_put32(status + DONGLE_HEART_RATE_STATUS_OFFSET_SEQUENCE, 0);
        dongle_put32(age, 0);
    } else if (reading) dongle_put32(age, actual);
}
static void abort_operation(unsigned client) {
    if (transport_owner != (int)client) return;
    dongle_att_cancel(); aacp_research_cancel(); aacp_setting_cancel(); transport_owner = -1;
}
static void release_lease(void) { lease_owner=-1; lease_token=0; }
static void fail(unsigned client, uint8_t why) {
    abort_operation(client);
    rpc_client_t *c = &clients[client];
    c->phase=FAILED; c->failure=why; c->total=0; c->received=c->page=0;
    c->dirty=true;
}
bool dongle_rpc_busy(void) {
    if(lease_owner>=0 || airpods_update_active())return true;
    for (unsigned i=0;i<DONGLE_CLIENT_COUNT;i++)
        if (clients[i].phase==ASSEMBLING || clients[i].phase==RUNNING) return true;
    return false;
}
bool dongle_rpc_usb_current(uint32_t generation) {
    const rpc_client_t *c=&clients[DONGLE_CLIENT_USB];
    return c->online && c->seen_epoch==c->epoch && c->target==generation &&
           dongle_control_client_generation(DONGLE_CLIENT_USB)==generation;
}
static bool lease_current(uint32_t now) {
    return lease_owner>=0 && clients[lease_owner].online &&
        clients[lease_owner].seen_epoch==clients[lease_owner].epoch &&
        lease_target==dongle_control_client_generation((uint8_t)lease_owner) &&
        (uint32_t)(now-lease_touched)<LEASE_IDLE_MS &&
        (uint32_t)(now-lease_started)<LEASE_MAX_MS;
}
bool dongle_rpc_transport_current(void) {
    if(transport_owner<0)return false;
    rpc_client_t *c=&clients[transport_owner];
    if(!c->online || c->seen_epoch!=c->epoch ||
        c->target!=dongle_control_client_generation((uint8_t)transport_owner))return false;
    if(c->operation==DONGLE_RPC_OPERATION_SEND_ATT_REQUEST || c->operation==DONGLE_RPC_OPERATION_SEND_AACP_PACKET || lease_owner>=0)
        return lease_owner==transport_owner && lease_current(btstack_run_loop_get_time_ms());
    return true;
}
static uint8_t lease_request(unsigned client,const uint8_t *p,uint16_t size,
                              uint8_t *out,uint16_t *length,uint32_t now) {
    if(size!=6 || p[1]>DONGLE_SETTINGS_LEASE_RELEASE)return MALFORMED;
    uint8_t action=p[1];uint32_t token=dongle_u32(p+2);
    if(action==DONGLE_SETTINGS_LEASE_ACQUIRE){
        if(token)return MALFORMED;
        if(lease_owner>=0)return BUSY;
        lease_owner=(int)client;lease_target=clients[client].target;
        if(!++lease_serial)++lease_serial;
        lease_token=lease_serial;lease_touched=lease_started=now;
        out[0]=DONGLE_SETTINGS_LEASE_RESPONSE_VERSION;dongle_put32(out+1,lease_token);*length=5;
    }else{
        if(lease_owner!=(int)client || !token || token!=lease_token || !lease_current(now))return STALE;
        if(action==DONGLE_SETTINGS_LEASE_RENEW)lease_touched=now;
        else release_lease();
    }
    return 0;
}
void dongle_rpc_client_available(uint8_t client, bool available) {
    if (client>=DONGLE_CLIENT_COUNT) return;
    if (client == DONGLE_CLIENT_USB && heart_reply.pending) retire_heart_reply(clients[client].published);
    clients[client].online=available; clients[client].queued=false; ++clients[client].epoch;
}
void dongle_rpc_available(bool on) { dongle_rpc_client_available(DONGLE_CLIENT_USB,on); }
bool dongle_rpc_client_get(uint8_t client, uint8_t out[64]) {
    if (client>=DONGLE_CLIENT_COUNT || !out || !clients[client].online ||
        clients[client].seen_epoch!=clients[client].epoch ||
        clients[client].target!=dongle_control_client_generation(client) ||
        clients[client].published[DONGLE_HEADER_OFFSET_REPORT_ID]!=DONGLE_RPC_REPORT_ID) return false;
    uint8_t *report = clients[client].published;
    if (client == DONGLE_CLIENT_USB && heart_reply.pending)
        refresh_heart_reply(report, btstack_run_loop_get_time_ms(), true);
    memcpy(out, report, DONGLE_REPORT_SIZE);
    if (client == DONGLE_CLIENT_USB && heart_reply.pending) retire_heart_reply(report);
    return true;
}
uint16_t dongle_rpc_get(uint8_t *out,uint16_t capacity) {
    uint8_t report[DONGLE_REPORT_SIZE];
    if (!out || capacity<DONGLE_REPORT_SIZE-1 || !dongle_rpc_client_get(DONGLE_CLIENT_USB,report)) return 0;
    memcpy(out,report+1,DONGLE_REPORT_SIZE-1); return DONGLE_REPORT_SIZE-1;
}
bool dongle_rpc_client_set(uint8_t client,const uint8_t report[64]) {
    if (client>=DONGLE_CLIENT_COUNT || !report) return false;
    rpc_client_t *c=&clients[client];
    if (!c->online || c->queued) return false;
    memcpy(c->incoming,report,DONGLE_REPORT_SIZE); c->queued=true; return true;
}
void dongle_rpc_set(const uint8_t *buffer,uint16_t length) {
    if (!buffer || length!=DONGLE_REPORT_SIZE-1) return;
    uint8_t report[DONGLE_REPORT_SIZE]={DONGLE_RPC_REPORT_ID}; memcpy(report+1,buffer,DONGLE_REPORT_SIZE-1);
    (void)dongle_rpc_client_set(DONGLE_CLIENT_USB,report);
}
static void handle(unsigned client,const uint8_t *p,uint32_t now) {
    rpc_client_t *c=&clients[client];
    uint32_t seq=dongle_u32(p+DONGLE_RPC_OFFSET_TRANSACTION_SEQUENCE),gen=dongle_u32(p+DONGLE_RPC_OFFSET_CONNECTION_GENERATION);
    uint16_t size=get16(p+DONGLE_RPC_OFFSET_TOTAL_LENGTH),offset=get16(p+DONGLE_RPC_OFFSET_FRAGMENT_OFFSET);
    uint8_t op=p[DONGLE_RPC_OFFSET_OPERATION],length=p[DONGLE_RPC_OFFSET_FRAGMENT_LENGTH];
    const uint8_t *payload=p+DONGLE_RPC_OFFSET_PAYLOAD;
    bool busy=c->phase==ASSEMBLING || c->phase==RUNNING;
    if (gen!=c->target) return;
    if (!dongle_rpc_header_valid(p) || !seq) { if(seq==c->sequence && busy)fail(client,MALFORMED); return; }
    if (op==DONGLE_RPC_OPERATION_CANCEL_TRANSACTION && seq==c->sequence && !size && !offset && !length) {
        if (busy) fail(client,CANCELLED);
        else if (c->heart_rate && c->phase==COMPLETE) fail(client,STALE);
        return;
    }
    if (op==DONGLE_RPC_OPERATION_SELECT_RESPONSE_PAGE && seq==c->sequence && c->phase==COMPLETE && !size && !length && offset<=c->total) {
        if (c->heart_rate) return; // A single-read response cannot be paged or refreshed.
        if(c->page!=offset){c->page=offset;c->dirty=true;}
        c->touched=now; return;
    }
    if (op==DONGLE_RPC_OPERATION_COMMIT_TRANSACTION && seq==c->sequence && !size && !offset && !length) {
        if(c->phase!=ASSEMBLING)return;
        if(c->received!=c->total){fail(client,MALFORMED);return;}
        bool update_request=c->operation==DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST &&
                            (c->payload[0]==DONGLE_FEATURE_AIRPODS_UPDATE_TRANSPORT ||
                             c->payload[0]==DONGLE_FEATURE_MTIC_READ);
        bool update_probe=update_request && c->payload[0]==DONGLE_FEATURE_AIRPODS_UPDATE_TRANSPORT &&
                          c->total==2 && c->payload[1]==0;
        bool heart = c->operation == DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST &&
                     c->payload[0] == DONGLE_FEATURE_HEART_RATE;
        if (heart && client != DONGLE_CLIENT_USB) {fail(client,UNSUPPORTED);return;}
        if (heart && (!gen || !dongle_rpc_usb_current(gen))) {fail(client,STALE);return;}
        bool heart_stop = heart && c->total == DONGLE_HEART_RATE_REQUEST_SIZE &&
                          c->payload[DONGLE_HEART_RATE_OFFSET_ACTION] == DONGLE_HEART_RATE_ACTION_STOP;
        if(transport_owner>=0 && !update_probe && !heart_stop){fail(client,BUSY);return;}
        bool version_read=c->operation==DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST &&
                          c->payload[0]==DONGLE_FEATURE_READ_FIRMWARE_VERSION;
        if ((update_request && !update_probe && lease_owner>=0) || (airpods_update_active() && !update_request &&
            !version_read && !heart_stop && c->operation!=DONGLE_RPC_OPERATION_READ_CACHED_REPORT)) {fail(client,BUSY);return;}
        if(c->operation==DONGLE_RPC_OPERATION_SEND_ATT_REQUEST || c->operation==DONGLE_RPC_OPERATION_SEND_AACP_PACKET){
            if(client!=DONGLE_CLIENT_USB && c->operation==DONGLE_RPC_OPERATION_SEND_ATT_REQUEST &&
               c->total==6 && c->payload[0]==0x12 && !memcmp(c->payload+3,(uint8_t[]){1,0x0b,1},3)){
                fail(client,UNSUPPORTED);return;
            }
            if(lease_owner!=(int)client || !lease_current(now)){fail(client,lease_owner<0?STALE:BUSY);return;}
            lease_touched=now;
        }else if(c->operation==DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST && lease_owner>=0 &&
            (c->payload[0]==DONGLE_FEATURE_WRITE_SETTING || c->payload[0]==DONGLE_FEATURE_CHARGE_TO_FULL ||
             (heart && c->total == DONGLE_HEART_RATE_REQUEST_SIZE &&
              (c->payload[DONGLE_HEART_RATE_OFFSET_ACTION] == DONGLE_HEART_RATE_ACTION_START ||
               c->payload[DONGLE_HEART_RATE_OFFSET_ACTION] == DONGLE_HEART_RATE_ACTION_RENEW)) ||
             c->payload[0]==DONGLE_FEATURE_CONFIGURE_AUDIO_PROFILE ||
             c->payload[0]==DONGLE_FEATURE_SET_GAME_MODE || c->payload[0]==DONGLE_FEATURE_REQUEST_ROUTING_HANDOVER ||
             (c->payload[0]==DONGLE_FEATURE_RESTART_AUDIO && c->total==DONGLE_RESTART_AUDIO_REQUEST_SIZE &&
              c->payload[DONGLE_RESTART_AUDIO_OFFSET_ACTION]==DONGLE_RESTART_AUDIO_ACTION_START) ||
             ((c->payload[0]==DONGLE_FEATURE_RECONNECT_POLICY || c->payload[0]==DONGLE_FEATURE_GAME_BUFFER) &&
              c->total>1))){fail(client,BUSY);return;}
        if(c->operation!=DONGLE_RPC_OPERATION_READ_CACHED_REPORT && c->operation!=DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST &&
            (usb_mic_requested() || aacp_mic_active())){fail(client,BUSY);return;}
        c->phase=RUNNING; c->touched=now;c->dirty=true;
        if(c->operation==DONGLE_RPC_OPERATION_SEND_ATT_REQUEST){
            transport_owner=(int)client;
            if(!dongle_att_request(c->payload,c->total))fail(client,TRANSPORT);
        }else if(c->operation==DONGLE_RPC_OPERATION_SEND_AACP_PACKET){
            transport_owner=(int)client;
            if(!aacp_research_send(c->payload,c->total))fail(client,TRANSPORT);
        }else if(c->operation==DONGLE_RPC_OPERATION_READ_CACHED_REPORT && c->total==1 &&
            c->payload[0]>=DONGLE_CACHED_REPORT_MODEL_METADATA &&
            (c->payload[0]<=DONGLE_CACHED_REPORT_CASE_INFORMATION ||
             (client==DONGLE_CLIENT_USB && c->payload[0]==DONGLE_CACHED_REPORT_HEARING_SUPPORT))){
            c->total=aacp_research_cached(c->payload[0],c->payload,sizeof(c->payload));
            c->phase=COMPLETE; c->page=0;
        }else if(c->operation==DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST){
            uint16_t count=0;
            if(c->payload[0]==DONGLE_FEATURE_CHARGE_TO_FULL) {
                if(client!=DONGLE_CLIENT_USB){fail(client,UNSUPPORTED);return;}
                if(c->total!=40){fail(client,MALFORMED);return;}
                transport_owner=(int)client;
                uint8_t error=aacp_charge_start(dongle_u32(c->payload+1),c->payload+5);
                if(error)fail(client,error);
                return;
            }
            bool setting=c->payload[0]==DONGLE_FEATURE_WRITE_SETTING;
            if(setting)transport_owner=(int)client;
            uint8_t result;
            if (update_request)
                result=airpods_update_request((uint8_t)client,false,c->payload,c->total,c->payload,sizeof(c->payload),&count);
            else if (c->payload[0]==DONGLE_FEATURE_SETTINGS_WORKFLOW_LEASE)
                result=lease_request(client,c->payload,c->total,c->payload,&count,now);
            else result=dongle_features_request((uint8_t)client,c->payload,c->total,c->payload,sizeof(c->payload),&count);
            if(result)fail(client,result);
            else if (!setting) {
                c->total=count;c->phase=COMPLETE;c->page=0;c->heart_rate=heart;
                // Snapshot before another client's command can revoke the new receipt.
                if (heart) heart_reply.epoch = aacp_heart_rate_epoch();
            }
        }else fail(client,UNSUPPORTED);
        return;
    }
    if((op!=DONGLE_RPC_OPERATION_SEND_ATT_REQUEST && op!=DONGLE_RPC_OPERATION_SEND_AACP_PACKET && op!=DONGLE_RPC_OPERATION_READ_CACHED_REPORT && op!=DONGLE_RPC_OPERATION_TYPED_FEATURE_REQUEST) || !size || size>RPC_LIMIT || !length || offset>size || length>size-offset){
        if(seq==c->sequence && busy)fail(client,MALFORMED);
        return;
    }
    if(seq!=c->sequence){
        if(busy || offset || (c->sequence && (uint32_t)(seq-c->sequence)>=UINT32_C(0x80000000)))return;
        c->sequence=seq;c->operation=op;c->phase=ASSEMBLING;c->total=size;c->received=c->page=0;c->failure=0;
        c->heart_rate=false;
    }
    if(c->phase!=ASSEMBLING || c->operation!=op || c->total!=size)return;
    if(offset<c->received){
        if(offset+length>c->received || memcmp(c->payload+offset,payload,length))fail(client,MALFORMED);
        return;
    }
    if(offset!=c->received){fail(client,MALFORMED);return;}
    memcpy(c->payload+offset,payload,length);c->received+=length;c->touched=now;c->dirty=true;
}
void dongle_rpc_poll(void) {
    airpods_update_poll();
    uint32_t now=btstack_run_loop_get_time_ms();
    if(lease_owner>=0 && !lease_current(now)){
        unsigned owner=(unsigned)lease_owner;
        bool stale=!clients[owner].online || clients[owner].seen_epoch!=clients[owner].epoch ||
            lease_target!=dongle_control_client_generation((uint8_t)owner);
        fail(owner,stale?STALE:TIMEOUT);
        release_lease();
    }
    for(unsigned client=0;client<DONGLE_CLIENT_COUNT;client++){
        rpc_client_t *c=&clients[client];
        uint32_t gen=dongle_control_client_generation((uint8_t)client);
        if(c->seen_epoch!=c->epoch || c->target!=gen){
            // USB can read status while the main loop prepares the new generation.
            c->published[DONGLE_HEADER_OFFSET_REPORT_ID]=0;
            if (client == DONGLE_CLIENT_USB) {
                aacp_heart_rate_disconnect();
                if (heart_reply.pending) retire_heart_reply(c->published);
            }
            c->heart_rate=false;
            abort_operation(client);
            if(lease_owner==(int)client)release_lease();
            if(c->seen_epoch!=c->epoch)dongle_features_disconnect((uint8_t)client);
            c->seen_epoch=c->epoch;c->target=gen;c->sequence=0;
            c->phase=IDLE;c->total=c->received=c->page=0;c->failure=c->operation=0;
            c->dirty=true;
            memset(c->payload,0,sizeof(c->payload));
        }
        // A queued fragment or commit must not revive an expired assembly.
        if(c->phase==ASSEMBLING && now-c->touched>=RPC_TIMEOUT_MS)fail(client,TIMEOUT);
        uint8_t request[DONGLE_REPORT_SIZE];uint32_t irq=save_and_disable_interrupts();
        if (client == DONGLE_CLIENT_USB && heart_reply.pending) refresh_heart_reply(c->published, now, false);
        bool take=c->queued && c->online;
        if(take)memcpy(request,c->incoming,DONGLE_REPORT_SIZE);
        c->queued=false;restore_interrupts(irq);
        if(take)handle(client,request,now);
    }
    dongle_att_poll();
    if(transport_owner>=0){
        unsigned owner=(unsigned)transport_owner;rpc_client_t *c=&clients[owner];uint16_t count=0;
        int result;
        if(c->operation==DONGLE_RPC_OPERATION_SEND_ATT_REQUEST)
            result=dongle_att_take(c->payload,sizeof(c->payload),&count);
        else if(c->operation==DONGLE_RPC_OPERATION_SEND_AACP_PACKET)result=aacp_research_take();
        else if(c->payload[0]==DONGLE_FEATURE_CHARGE_TO_FULL){
            uint8_t sent=0;
            result=aacp_charge_take(&sent);
            if(result==1){c->payload[0]=sent;count=1;}
        }else result=aacp_setting_take();
        if(result==1){c->total=count;c->phase=COMPLETE;c->page=0;c->dirty=true;transport_owner=-1;}
        else if(result==2)fail(owner,TRANSPORT);
    }
    for(unsigned client=0;client<DONGLE_CLIENT_COUNT;client++){
        rpc_client_t *c=&clients[client];
        if(c->phase==RUNNING && now-c->touched>=RPC_TIMEOUT_MS)fail(client,TIMEOUT);
        // A USB loss during Commit still needs to scrub the single-read reply.
        if(!c->dirty || (!c->online && !c->heart_rate))continue;
        uint8_t report[DONGLE_REPORT_SIZE];
        dongle_header(report);report[DONGLE_HEADER_OFFSET_REPORT_ID]=DONGLE_RPC_REPORT_ID;
        report[DONGLE_RPC_OFFSET_OPERATION]=c->operation;
        dongle_put32(report+DONGLE_RPC_OFFSET_CONNECTION_GENERATION,c->target);
        dongle_put32(report+DONGLE_RPC_OFFSET_TRANSACTION_SEQUENCE,c->sequence);
        report[DONGLE_RPC_OFFSET_RESPONSE_PHASE]=c->phase;
        if(c->phase==ASSEMBLING){put16(report+DONGLE_RPC_OFFSET_TOTAL_LENGTH,c->total);put16(report+DONGLE_RPC_OFFSET_FRAGMENT_OFFSET,c->received);}
        if(c->phase==COMPLETE){
            uint16_t count=c->total-c->page;if(count>CHUNK)count=CHUNK;
            put16(report+DONGLE_RPC_OFFSET_TOTAL_LENGTH,c->total);put16(report+DONGLE_RPC_OFFSET_FRAGMENT_OFFSET,c->page);
            report[DONGLE_RPC_OFFSET_FRAGMENT_LENGTH]=(uint8_t)count;
            memcpy(report+DONGLE_RPC_OFFSET_PAYLOAD,c->payload+c->page,count);
            if (c->heart_rate) memset(c->payload, 0, count);
        }
        if(c->phase==FAILED){
            put16(report+DONGLE_RPC_OFFSET_TOTAL_LENGTH,1);report[DONGLE_RPC_OFFSET_FRAGMENT_LENGTH]=1;
            report[DONGLE_RPC_OFFSET_PAYLOAD]=c->failure;
        }
        uint32_t irq=save_and_disable_interrupts();
        memcpy(c->published,report,DONGLE_REPORT_SIZE);
        if (client == DONGLE_CLIENT_USB) {
            heart_reply.pending = c->heart_rate && c->phase == COMPLETE;
            if (heart_reply.pending) {
                heart_reply.at = c->touched;
                if (!dongle_rpc_usb_current(c->target)) retire_heart_reply(c->published);
                else refresh_heart_reply(c->published, now, false);
            }
        }
        restore_interrupts(irq);
        c->dirty=false;
    }
}
