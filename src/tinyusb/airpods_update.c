// SPDX-License-Identifier: GPL-3.0-only
#include "airpods_update.h"
#include "dongle_protocol.h"
#include "dongle_rpc.h"
#include "debug_cdc.h"
#include "../btstack/btstack_aacp.h"
#include "../btstack/btstack_att.h"
#include "../btstack/btstack_avdtp_source.h"
#include "btstack_run_loop.h"
#include <stdlib.h>

enum { UARP_TX_BYTES = DONGLE_ATT_MAX * 2, UARP_RX_BYTES = 1024, UARP_RX_DEPTH = 8 };
enum { UARP_OPEN = 1, UARP_STATUS, UARP_SEND, UARP_READ, UARP_ACK, UARP_CLOSE, UARP_ARM_CDC };
enum { UARP_LEASE_MS = 5000, UARP_SEND_TIMEOUT_MS = 3000, UARP_MAX_SESSION_MS = 3600000 };
static uint32_t token_counter;
static struct {
    uint8_t *tx, *rx;
    uint32_t token, generation, channel_session, finalized, staged, rx_ack, started, touched, staged_at, cdc_epoch;
    uint16_t total, filled, max_tx, rx_sizes[UARP_RX_DEPTH], read_at, used;
    uint8_t peer[6], head, count, fault;
    bool cdc_armed;
} update;
// Keep the full RX capacity only while an idle-audio update session owns it.
_Static_assert(sizeof(update) + sizeof(token_counter) <= 128, "Inactive updater state must stay small");

static uint16_t get_le16(const uint8_t *p) { return p[0] | ((uint16_t)p[1] << 8); }
static uint16_t get_be16(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static void put_le16(uint8_t *p, uint16_t value) { p[0]=(uint8_t)value; p[1]=(uint8_t)(value>>8); }
static uint32_t next_number(uint32_t value) { return value == UINT32_MAX ? 1u : value + 1u; }

static bool valid_frame(const uint8_t *p, uint16_t n) {
    static const uint8_t header[] = {4,0,4,0,0x4f,0};
    if (n < 14 || memcmp(p,header,sizeof(header)) || get_le16(p+6) != n-8 || get_be16(p+10) != n-14)
        return false;
    if (get_be16(p+8) != 0x1b) return true;
    return n >= 22 && get_be16(p+14) && get_be16(p+14) != UINT16_MAX &&
           get_be16(p+16) != 0x1b && get_be16(p+18) == n-22;
}
bool airpods_update_active(void) { return update.tx != NULL; }
static bool update_audio_busy(void) { return dongle_audio_busy() || aacp_other_host_audio_active(); }
static void stop(uint8_t reason) {
    if (!update.tx) return;
    uint8_t *rx = update.rx;
    update.tx = update.rx = NULL;
    update.fault = reason;
    free(rx);
    dongle_att_release_update_storage();
}
void airpods_update_cancel(void) { stop(DONGLE_RPC_ERROR_STALE); }
void airpods_update_poll(void) {
    if (!update.tx) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (!dongle_rpc_usb_current(update.generation) || aacp_control_session() != update.channel_session ||
        !aacp_update_mtu(update.peer)) stop(DONGLE_RPC_ERROR_STALE);
    else if (update.cdc_armed && (!debug_cdc_terminal_connected() || debug_cdc_terminal_generation()!=update.cdc_epoch))
        stop(DONGLE_RPC_ERROR_STALE);
    else if (update_audio_busy()) stop(DONGLE_RPC_ERROR_BUSY);
    else if (now-update.touched >= UARP_LEASE_MS || now-update.started >= UARP_MAX_SESSION_MS ||
             (update.staged && update.filled == update.total && now-update.staged_at >= UARP_SEND_TIMEOUT_MS))
        stop(DONGLE_RPC_ERROR_TIMEOUT);
}
static uint8_t open_session(const uint8_t *p, uint16_t n, uint8_t *out, uint16_t cap, uint16_t *len) {
    if (n != 13 || cap < 10 || p[2] != 1) return DONGLE_RPC_ERROR_MALFORMED;
    if (update.tx || update_audio_busy()) return DONGLE_RPC_ERROR_BUSY;
    uint32_t gen = dongle_u32(p+9);
    if (!gen || !dongle_rpc_usb_current(gen)) return DONGLE_RPC_ERROR_STALE;
    uint16_t mtu = aacp_update_mtu(p+3);
    if (!mtu) return DONGLE_RPC_ERROR_DISCONNECTED;
    if (mtu < 14) return DONGLE_RPC_ERROR_UNSUPPORTED;
    uint8_t *tx = dongle_att_acquire_update_storage();
    if (!tx) return DONGLE_RPC_ERROR_BUSY;
    uint8_t *rx = calloc(UARP_RX_BYTES, sizeof(*rx));
    if (!rx) {
        dongle_att_release_update_storage();
        return DONGLE_RPC_ERROR_BUSY;
    }
    memset(&update,0,sizeof(update));
    update.rx = rx;
    update.max_tx = mtu < UARP_TX_BYTES ? mtu : UARP_TX_BYTES;
    update.token = token_counter = next_number(token_counter);
    update.generation = gen;
    update.channel_session = aacp_control_session();
    update.started = update.touched = btstack_run_loop_get_time_ms();
    memcpy(update.peer,p+3,6);
    out[0]=1; dongle_put32(out+1,update.token); put_le16(out+5,update.max_tx);
    put_le16(out+7,UARP_RX_BYTES); out[9]=UARP_RX_DEPTH; *len=10;
    update.tx = tx; // Publish ownership only after both buffers and metadata exist.
    return 0;
}
static uint8_t send_chunk(const uint8_t *p, uint16_t n) {
    if (n <= 14) return DONGLE_RPC_ERROR_MALFORMED;
    uint32_t seq = dongle_u32(p+6);
    uint16_t total=get_le16(p+10), offset=get_le16(p+12), bytes=n-14;
    if (!seq || total < 14 || total > update.max_tx || offset >= total || bytes > total-offset)
        return DONGLE_RPC_ERROR_MALFORMED;
    // Keep the accepted packet until the next message begins. A lost final USB reply is harmless.
    if (seq == update.finalized && !update.staged)
        return total==update.total && !memcmp(update.tx+offset,p+14,bytes) ? 0 : DONGLE_RPC_ERROR_MALFORMED;
    if (seq != next_number(update.finalized)) return DONGLE_RPC_ERROR_STALE;
    if (!update.staged) {
        if (offset) return DONGLE_RPC_ERROR_MALFORMED;
        update.staged=seq; update.total=total; update.filled=0;
    }
    if (total!=update.total || offset>update.filled) return DONGLE_RPC_ERROR_MALFORMED;
    if (offset<update.filled)
        return bytes<=update.filled-offset && !memcmp(update.tx+offset,p+14,bytes) ? 0 : DONGLE_RPC_ERROR_MALFORMED;
    memcpy(update.tx+offset,p+14,bytes);
    update.filled+=bytes;
    if (update.filled==total) {
        if (!valid_frame(update.tx,total)) { stop(DONGLE_RPC_ERROR_MALFORMED); return update.fault; }
        update.staged_at=btstack_run_loop_get_time_ms();
        aacp_update_schedule();
    }
    return 0;
}
bool airpods_update_can_send(void) {
    if (!update.tx || !update.staged || update.filled!=update.total) return false;
    airpods_update_poll();
    if (!update.tx) return false;
    if (update.total>aacp_update_mtu(update.peer)) { stop(DONGLE_RPC_ERROR_TRANSPORT); return false; }
    uint32_t token=update.token, seq=update.staged;
    bool accepted=aacp_update_submit(update.tx,update.total);
    // BTstack callbacks may synchronously invalidate the connection during submission.
    if (update.tx && update.token==token && update.staged==seq) {
        if (accepted) { update.finalized=seq; update.staged=0; }
        else aacp_update_schedule();
    }
    return true;
}
void airpods_update_receive(const uint8_t *p, uint16_t n) {
    if (!update.tx) return;
    airpods_update_poll();
    if (!update.tx) return;
    if (n>UARP_RX_BYTES-update.used || update.count==UARP_RX_DEPTH || !valid_frame(p,n)) {
        stop(DONGLE_RPC_ERROR_TRANSPORT); return;
    }
    uint16_t at=(update.read_at+update.used)%UARP_RX_BYTES;
    uint16_t first=n<UARP_RX_BYTES-at ? n : UARP_RX_BYTES-at;
    memcpy(update.rx+at,p,first);
    memcpy(update.rx,p+first,n-first);
    update.rx_sizes[(update.head+update.count)%UARP_RX_DEPTH]=n;
    update.used+=n; ++update.count;
}
uint8_t airpods_update_request(uint8_t client,bool cdc,const uint8_t *p,uint16_t n,
                               uint8_t *out,uint16_t cap,uint16_t *len) {
    *len=0;
    if (client!=DONGLE_CLIENT_USB) return DONGLE_RPC_ERROR_UNSUPPORTED;
    if (n<2) return DONGLE_RPC_ERROR_MALFORMED;
    airpods_update_poll();
    bool data_action=p[1]>=UARP_STATUS && p[1]<=UARP_ACK;
    if (cdc && !data_action) return DONGLE_RPC_ERROR_UNSUPPORTED;
    if (p[1]==0) {
        uint8_t address[6];
        if (n!=2 || cap<5) return DONGLE_RPC_ERROR_MALFORMED;
        if (!aacp_control_address(address) || !aacp_update_mtu(address)) return DONGLE_RPC_ERROR_DISCONNECTED;
        out[0]=1; dongle_put32(out+1,aacp_control_session()); *len=5; return 0;
    }
    if (p[1]==UARP_OPEN) return open_session(p,n,out,cap,len);
    if (n<6) return DONGLE_RPC_ERROR_MALFORMED;
    if (!update.token || dongle_u32(p+2)!=update.token) return DONGLE_RPC_ERROR_STALE;
    if (!update.tx) return update.fault;
    if (data_action && cdc!=update.cdc_armed) return DONGLE_RPC_ERROR_BUSY;
    update.touched=btstack_run_loop_get_time_ms();
    uint16_t head_size=update.count?update.rx_sizes[update.head]:0;
    uint32_t head_number=update.count?next_number(update.rx_ack):0;
    switch (p[1]) {
        case UARP_STATUS:
            if (n!=6 || cap<18) break;
            out[0]=1; dongle_put32(out+1,update.finalized); dongle_put32(out+5,update.staged);
            put_le16(out+9,update.staged?update.filled:0); dongle_put32(out+11,head_number);
            put_le16(out+15,head_size); out[17]=update.count; *len=18; return 0;
        case UARP_SEND: return send_chunk(p,n);
        case UARP_READ: {
            if (n!=12) break;
            if (!head_number || dongle_u32(p+6)!=head_number) return DONGLE_RPC_ERROR_STALE;
            uint16_t offset=get_le16(p+10);
            if (offset>=head_size || !cap) break;
            *len=head_size-offset<cap?head_size-offset:cap;
            uint16_t at=(update.read_at+offset)%UARP_RX_BYTES;
            uint16_t first=*len<UARP_RX_BYTES-at?*len:UARP_RX_BYTES-at;
            memcpy(out,update.rx+at,first);
            memcpy(out+first,update.rx,*len-first); return 0;
        }
        case UARP_ACK: {
            if (n!=10) break;
            uint32_t seq=dongle_u32(p+6);
            if (seq && seq==update.rx_ack) return 0;
            if (!head_number || seq!=head_number) return DONGLE_RPC_ERROR_STALE;
            update.read_at=(update.read_at+head_size)%UARP_RX_BYTES;
            update.used-=head_size; update.head=(update.head+1)%UARP_RX_DEPTH;
            --update.count; update.rx_ack=seq; return 0;
        }
        case UARP_CLOSE:
            if (n!=6) break;
            airpods_update_cancel(); return 0;
        case UARP_ARM_CDC:
            if (n!=6) break;
            if (!debug_cdc_arm_update(update.token,&update.cdc_epoch)) return DONGLE_RPC_ERROR_BUSY;
            update.cdc_armed=true;return 0;
    }
    return DONGLE_RPC_ERROR_MALFORMED;
}
