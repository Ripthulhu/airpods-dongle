// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static void *test_rx_calloc(size_t count, size_t size);
static void test_rx_free(void *allocation);
#define calloc test_rx_calloc
#define free test_rx_free
#include "../src/tinyusb/airpods_update.c"
#undef calloc
#undef free

static const uint8_t address[6]={1,2,3,4,5,6};
static uint32_t now=10,session=71,gen=19;
static uint16_t mtu=1691,out_len;
static unsigned schedules,submissions;
static bool bonded=true,busy,other_host_active,owned,refuse,disconnect_during_send;
static bool allocation_fails, att_unavailable;
static void *live_rx;
static unsigned allocation_attempts,allocations,frees,acquisitions,releases;
static bool cdc_connected, via_cdc;
static uint32_t cdc_generation;
static uint8_t tx_store[1024],request[512],out[512],expected[1024];
static unsigned expected_len;
static void *test_rx_calloc(size_t count, size_t size) {
    assert(count==UARP_RX_BYTES && size==1 && owned && !airpods_update_active() && !live_rx);
    ++allocation_attempts;
    if (allocation_fails) return NULL;
    live_rx=calloc(count,size);
    assert(live_rx);
    ++allocations;
    return live_rx;
}
static void test_rx_free(void *allocation) {
    // Retirement is visible before releasing storage; a late callback cannot read it.
    assert(allocation && allocation==live_rx && owned && !airpods_update_active() && !update.rx);
    free(allocation);
    live_rx=NULL;
    ++frees;
}
uint32_t btstack_run_loop_get_time_ms(void) {return now;}
uint32_t aacp_control_session(void) {return session;}
bool aacp_control_address(uint8_t p[6]) {memcpy(p,address,6);return bonded;}
bool dongle_rpc_usb_current(uint32_t generation) {return gen==generation;}
uint16_t aacp_update_mtu(const uint8_t p[6]) {return bonded && !memcmp(p,address,6)?mtu:0;}
bool dongle_audio_busy(void) {return busy;}
bool aacp_other_host_audio_active(void) {return other_host_active;}
bool debug_cdc_terminal_connected(void) {return cdc_connected;}
uint32_t debug_cdc_terminal_generation(void) {return cdc_generation;}
bool debug_cdc_arm_update(uint32_t token,uint32_t *epoch) {
    assert(token && owned);if(!cdc_connected)return false;*epoch=cdc_generation;return true;
}
uint8_t *dongle_att_acquire_update_storage(void) {
    if(owned || att_unavailable)return NULL;
    owned=true;++acquisitions;return tx_store;
}
void dongle_att_release_update_storage(void) {
    assert(owned && !live_rx && !update.rx && !airpods_update_active());
    owned=false;++releases;
}
void aacp_update_schedule(void) {++schedules;}
bool aacp_update_submit(uint8_t *p,uint16_t n) {
    assert(owned && n==expected_len && !memcmp(expected,p,n));
    if(refuse)return false;
    ++submissions;
    if(disconnect_during_send)airpods_update_cancel();
    return true;
}
static uint8_t command(uint8_t action,uint16_t size) {
    request[0]=DONGLE_FEATURE_AIRPODS_UPDATE_TRANSPORT;request[1]=action;
    return airpods_update_request(DONGLE_CLIENT_USB,via_cdc,request,size,out,sizeof(out),&out_len);
}
static uint8_t open_request(void) {
    request[2]=1;memcpy(request+3,address,6);dongle_put32(request+9,gen);
    return command(UARP_OPEN,13);
}
static uint32_t start(void) {
    assert(!open_request() && out_len==10 && out[0]==1 && get_le16(out+5)==1024 &&
           get_le16(out+7)==1024 && out[9]==8);
    uint32_t token=dongle_u32(out+1);
    assert(token && owned && live_rx==update.rx && airpods_update_active());
    dongle_put32(request+2,token);return token;
}
static void frame(uint8_t *p,uint16_t n,bool downstream) {
    assert(n>=22);
    for(unsigned i=0;i<n;++i)p[i]=(uint8_t)(i^n);
    memcpy(p,(uint8_t[]){4,0,4,0,0x4f,0},6);
    put_le16(p+6,n-8);p[8]=0;p[9]=downstream?0x1b:7;
    p[10]=(uint8_t)((n-14)>>8);p[11]=(uint8_t)(n-14);
    if(downstream){p[14]=0;p[15]=1;p[16]=0;p[17]=7;p[18]=(uint8_t)((n-22)>>8);p[19]=(uint8_t)(n-22);}
}
static uint8_t chunk(uint32_t sequence,uint16_t at,uint16_t n) {
    dongle_put32(request+6,sequence);put_le16(request+10,expected_len);put_le16(request+12,at);
    memcpy(request+14,expected+at,n);return command(UARP_SEND,14+n);
}
static void stage(uint32_t sequence) {
    expected_len=1005;frame(expected,expected_len,true);
    assert(!chunk(sequence,0,498) && !chunk(sequence,0,498));
    assert(chunk(sequence,500,2)==DONGLE_RPC_ERROR_MALFORMED);
    expected[25]^=1;assert(chunk(sequence,0,30)==DONGLE_RPC_ERROR_MALFORMED);expected[25]^=1;
    assert(!chunk(sequence,498,498) && !chunk(sequence,996,9));
}
static void check_received(uint32_t seq,uint8_t *p,uint16_t n) {
    assert(!command(UARP_STATUS,6) && out_len==18 && dongle_u32(out+11)==seq && get_le16(out+15)==n);
    for(uint16_t at=0;at<n;at+=out_len) {
        dongle_put32(request+6,seq);put_le16(request+10,at);
        assert(!command(UARP_READ,12) && out_len && out_len<=n-at && !memcmp(out,p+at,out_len));
    }
    dongle_put32(request+6,seq+1);assert(command(UARP_ACK,10)==DONGLE_RPC_ERROR_STALE);
    dongle_put32(request+6,seq);assert(!command(UARP_ACK,10) && !command(UARP_ACK,10));
}
static void test_rx_allocation_lifetime(void) {
    assert(!live_rx && !airpods_update_active() && allocations==frees && acquisitions==releases);
    unsigned attempts=allocation_attempts;
    att_unavailable=true;
    assert(open_request()==DONGLE_RPC_ERROR_BUSY && !owned && !live_rx);
    att_unavailable=false;
    assert(allocation_attempts==attempts);

    uint32_t previous_token=update.token,previous_counter=token_counter;
    uint8_t previous_fault=update.fault;
    unsigned prior_acquisitions=acquisitions,prior_frees=frees;
    allocation_fails=true;
    assert(open_request()==DONGLE_RPC_ERROR_BUSY && !out_len && !owned && !live_rx && !airpods_update_active());
    allocation_fails=false;
    assert(allocation_attempts==attempts+1 && acquisitions==prior_acquisitions+1 && acquisitions==releases);
    assert(frees==prior_frees && update.token==previous_token && token_counter==previous_counter && update.fault==previous_fault);

    uint8_t packet[32];frame(packet,sizeof(packet),false);
    for(unsigned i=0;i<32;++i) {
        uint32_t token=start();
        assert(!update.count && !update.used && !update.rx_ack);
        airpods_update_receive(packet,sizeof(packet));
        assert(update.count==1 && update.used==sizeof(packet));
        assert(!command(UARP_CLOSE,6) && !owned && !live_rx && allocations==frees && acquisitions==releases);
        unsigned released=frees;
        airpods_update_cancel();airpods_update_poll();airpods_update_receive(packet,sizeof(packet));
        assert(!airpods_update_can_send() && frees==released && !live_rx);
        dongle_put32(request+2,token);
        assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_STALE && frees==released);
    }

    uint32_t token=start();void *retained=live_rx;unsigned released=frees;
    airpods_update_receive(packet,sizeof(packet));
    dongle_put32(request+2,token+1u);
    assert(command(UARP_CLOSE,6)==DONGLE_RPC_ERROR_STALE);
    dongle_put32(request+2,token);
    via_cdc=true;
    assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_BUSY);
    assert(command(UARP_CLOSE,6)==DONGLE_RPC_ERROR_UNSUPPORTED);
    via_cdc=false;
    assert(command(UARP_READ,11)==DONGLE_RPC_ERROR_MALFORMED);
    assert(owned && airpods_update_active() && live_rx==retained && frees==released);
    check_received(1,packet,sizeof(packet));
    assert(!command(UARP_CLOSE,6) && !live_rx && allocations==frees && acquisitions==releases);
}
int main(void) {
    assert(!command(0,2) && out_len==5 && dongle_u32(out+1)==session && !owned);
    assert(airpods_update_request(1,false,request,2,out,sizeof(out),&out_len)==DONGLE_RPC_ERROR_UNSUPPORTED);
    bonded=false;assert(open_request()==DONGLE_RPC_ERROR_DISCONNECTED);bonded=true;
    busy=true;assert(open_request()==DONGLE_RPC_ERROR_BUSY);busy=false;
    other_host_active=true;
    assert(open_request()==DONGLE_RPC_ERROR_BUSY && !owned);
    assert(!command(0,2) && out_len==5 && dongle_u32(out+1)==session);
    other_host_active=false;
    assert(!allocation_attempts && !owned);
    test_rx_allocation_lifetime();
    uint32_t original=start();
    assert(open_request()==DONGLE_RPC_ERROR_BUSY);
    dongle_put32(request+2,original);
    stage(1);assert(schedules==1);
    refuse=true;assert(airpods_update_can_send() && schedules==2 && !submissions);
    assert(!command(UARP_STATUS,6) && !dongle_u32(out+1) && dongle_u32(out+5)==1 && get_le16(out+9)==1005);
    refuse=false;assert(airpods_update_can_send() && submissions==1 && !airpods_update_can_send());
    assert(!chunk(1,996,9) && !airpods_update_can_send() && submissions==1);
    assert(!command(UARP_STATUS,6) && dongle_u32(out+1)==1 && !dongle_u32(out+5));
    uint8_t a[630],b[360],c[652];
    frame(a,sizeof(a),false);frame(b,sizeof(b),true);frame(c,sizeof(c),false);
    airpods_update_receive(a,sizeof(a));airpods_update_receive(b,sizeof(b));check_received(1,a,sizeof(a));
    airpods_update_receive(c,sizeof(c));check_received(2,b,sizeof(b));check_received(3,c,sizeof(c));
    for(unsigned i=0;i<3;i++)airpods_update_receive(b,sizeof(b));
    assert(!owned && command(UARP_STATUS,6)==DONGLE_RPC_ERROR_TRANSPORT);
    uint8_t short_frame[32];frame(short_frame,sizeof(short_frame),false);
    start();
    for(unsigned i=0;i<UARP_RX_DEPTH;i++)airpods_update_receive(short_frame,sizeof(short_frame));
    assert(!command(UARP_STATUS,6) && out[17]==UARP_RX_DEPTH);
    airpods_update_receive(short_frame,sizeof(short_frame));
    assert(!owned && command(UARP_STATUS,6)==DONGLE_RPC_ERROR_TRANSPORT);
    uint32_t second=start();assert(second!=original);
    dongle_put32(request+2,original);assert(command(UARP_CLOSE,6)==DONGLE_RPC_ERROR_STALE && owned);
    dongle_put32(request+2,second);
    stage(1);++gen;
    assert(!airpods_update_can_send() && !owned && submissions==1);
    assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_STALE);
    start();stage(1);++session;
    assert(!airpods_update_can_send() && !owned);
    start();stage(1);mtu=512;
    assert(!airpods_update_can_send() && command(UARP_STATUS,6)==DONGLE_RPC_ERROR_TRANSPORT);mtu=1691;
    start();stage(1);busy=true;
    assert(!airpods_update_can_send() && !owned);busy=false;
    start();stage(1);other_host_active=true;
    assert(!airpods_update_can_send() && !owned && submissions==1);
    assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_BUSY);
    other_host_active=false;
    start();stage(1);now+=3000;
    assert(!airpods_update_can_send() && command(UARP_STATUS,6)==DONGLE_RPC_ERROR_TIMEOUT);
    start();stage(1);disconnect_during_send=true;
    assert(airpods_update_can_send() && !owned && submissions==2);disconnect_during_send=false;
    start();now+=4900;assert(!command(UARP_STATUS,6));now+=5000;
    assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_TIMEOUT && !owned);
    start();for(unsigned i=0;i<999;i++) {now+=3600;assert(!command(UARP_STATUS,6));}
    now+=3600;assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_TIMEOUT);
    start();expected_len=64;frame(expected,64,true);expected[19]--;
    assert(chunk(1,0,64)==DONGLE_RPC_ERROR_MALFORMED && !owned);
    start();expected_len=64;frame(expected,64,false);expected[4]=9;
    assert(chunk(1,0,64)==DONGLE_RPC_ERROR_MALFORMED && !owned);
    start();assert(!command(UARP_CLOSE,6) && !owned);
    start();assert(command(UARP_ARM_CDC,6)==DONGLE_RPC_ERROR_BUSY && owned);
    cdc_connected=true;assert(!command(UARP_ARM_CDC,6));
    assert(command(UARP_STATUS,6)==DONGLE_RPC_ERROR_BUSY);
    via_cdc=true;assert(!command(UARP_STATUS,6) && command(UARP_CLOSE,6)==DONGLE_RPC_ERROR_UNSUPPORTED);
    stage(1);++cdc_generation;
    assert(!airpods_update_can_send() && !owned && submissions==2);
    assert(!live_rx && !update.rx && allocations==frees && acquisitions==releases);
    puts("UARP transport: pinned peer, retry, wrapped FIFO, ACK, MTU, role/session loss, lease and nested framing passed");
    return 0;
}
