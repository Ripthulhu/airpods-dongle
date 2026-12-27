// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include "../src/btstack/radio_study.c"

static uint64_t clock_us;
static uint32_t reads, writes, samples;
static int read_result, write_result;
static cybt_fw_membuf_index_t cursors;
uint32_t time_us_32(void) { return (uint32_t)clock_us; }
uint64_t time_us_64(void) { return clock_us; }
static unsigned clock_queries;
static uint16_t last_op;
static uint8_t send_error;
static bool can_send=true;
static uint16_t acl_slots=1;
uint16_t hci_number_free_acl_slots_for_connection_type(uint8_t kind) {
    assert(kind==BD_ADDR_TYPE_ACL);
    return acl_slots;
}
static bool sample_read;
static hci_connection_t link={.con_handle=11, .state=OPEN, .address_type=BD_ADDR_TYPE_ACL};
hci_connection_t *hci_connection_for_handle(uint16_t handle) {
    return handle==link.con_handle ? &link : NULL;
}
void bt_hci_radio_context(uint8_t *level, uint8_t *channels, uint32_t *age) {
    *level=1;
    *channels=58;
    *age=234;
}
static bool map_valid;
bool bt_hci_radio_map(uint8_t *mode, uint8_t map[10], uint32_t *age) {
    if (!map_valid) return false;
    *mode=1;
    *age=234;
    memset(map,0,10);
    map[1]=42;
    return true;
}
bool hci_can_send_command_packet_now(void) { return can_send; }
uint8_t hci_send_cmd(const hci_cmd_t *cmd, ...) {
    va_list ap;
    va_start(ap,cmd);
    assert(va_arg(ap,int)==11);
    if (cmd==&native_clock) assert(va_arg(ap,int)==0);
    else if (cmd==&retry_detail) assert(va_arg(ap,int)==1 && cmd->opcode==0xfced);
    else if (cmd==&packet_detail) assert(va_arg(ap,int)==1 && cmd->opcode==0xfdce);
    else assert(cmd==&peer_offset);
    va_end(ap);
    ++clock_queries;
    last_op=cmd->opcode;
    return send_error;
}
cybt_result_t __real_cybt_get_bt_buf_index(cybt_fw_membuf_index_t *p) {
    ++samples;
    *p=cursors;
    return CYBT_SUCCESS;
}
int __real_cyw43_bluetooth_hci_read(uint8_t *buf, uint32_t size, uint32_t *len) {
    (void)buf;
    if (sample_read) {
        cybt_fw_membuf_index_t observed;
        __wrap_cybt_get_bt_buf_index(&observed);
        cursors.bt2host_out_val=(cursors.bt2host_out_val+4)&4095u;
        __wrap_cybt_get_bt_buf_index(&observed);
    }
    ++reads;
    if (!read_result) *len=size;
    return read_result;
}
int __real_cyw43_bluetooth_hci_write(uint8_t *buf, size_t size) {
    (void)buf; (void)size;
    ++writes;
    return write_result;
}
static void indices(uint32_t in, uint32_t out, uint32_t reverse_in, uint32_t reverse_out) {
    cybt_fw_membuf_index_t observed;
    cursors=(cybt_fw_membuf_index_t){in,out,reverse_in,reverse_out};
    assert(__wrap_cybt_get_bt_buf_index(&observed)==CYBT_SUCCESS);
    assert(!memcmp(&cursors,&observed,sizeof(cursors)));
}
static void receive(uint8_t *p, uint32_t size) {
    uint32_t len=0;
    assert(__wrap_cyw43_bluetooth_hci_read(p,size,&len)==read_result);
    assert(read_result || len==size);
}
static void complete(uint8_t handle,uint8_t packets) {
    uint8_t event[]={0,0,0,4,0x13,5,1,handle,0,packets,0};
    receive(event,sizeof(event));
}
static void scan_enable(void) {
    uint8_t command[]={0,0,0,1,0x0c,0x20,2,1,0};
    assert(__wrap_cyw43_bluetooth_hci_write(command,sizeof(command))==write_result);
}
static void wait_for_grant(void) { radio_study_wait(20,0x80800,false,false,1,0,0); }

static void check_interrupted_gaps(void) {
    uint8_t out[512];
    radio_study_bind(11,12);
    complete(11,2);
    radio_study_interrupted();
    clock_us+=20000;
    complete(11,2);
    assert(radio_timing_pack(out,sizeof(out),TIMING_READ,1,0,0,true)==48);
    clock_us+=40000;
    complete(11,2);
    assert(radio_timing_pack(out,sizeof(out),TIMING_READ,1,0,0,true)==76);
    assert(out[48+25]==4);
    clock_us+=45000;
    complete(11,2);
    assert(gap_count==2 && !gaps[1].flags);

    // A long pause must never masquerade as a short gap with the same low bits.
    clock_us+=(UINT64_C(1)<<32)+25000;
    wait_for_grant();
    record_t *wait=window;
    clock_us+=20000;
    complete(11,2);
    assert(gap_count==2 && gap_serial==2);
    assert(!(wait->flags&BASELINE) && (wait->flags&RETURNED));
    clock_us+=45000;
    complete(11,2);
    assert(gap_count==3 && gaps[2].flags==4 && gaps[2].duration==45000);
    clock_us+=45000;
    complete(11,2);
    assert(gap_count==4 && !gaps[3].flags);

    // The representability check applies even with no wait trigger.
    clock_us+=UINT32_MAX;
    complete(11,2);
    assert(gap_count==5 && gaps[4].duration==UINT32_MAX && !gaps[4].flags);
    clock_us+=(UINT64_C(1)<<32)+45000;
    complete(11,2);
    assert(gap_count==5);
    clock_us+=40000;
    complete(11,2);
    assert(gap_count==6 && gaps[5].flags==4 && gaps[5].duration==40000);

    // A wait that itself spans the full period has no usable return timestamp.
    wait_for_grant();
    wait=window;
    clock_us+=UINT64_C(1)<<32;
    complete(11,2);
    assert(gap_count==6 && wait->flags==CLOSED);
    clock_us+=40000;
    complete(11,2);
    assert(gap_count==7 && gaps[6].flags==4);
}

static void check_first_stall_after_resume(void) {
    radio_study_bind(11,14);
    complete(11,2);
    radio_study_interrupted();
    clock_us+=20000;
    complete(11,2);
    // The short return establishes a new baseline. Only the clock fit still
    // needs to know there was a pause since the preceding long interval.
    clock_us+=90000;
    complete(11,2);
    assert(gap_count==1 && gaps[0].flags==4);
    assert(collecting==&bursts[0] && !(collecting->reports[0].flags&TAINTED));
    for (unsigned i=0;i<3;i++) { clock_us+=41000; complete(11,2); }
    assert(bursts[0].serial==1 && bursts[0].duration==90000);
    radio_study_interrupted();
    radio_study_bind(11,15);
    complete(11,2);
    clock_us+=90000;
    complete(11,2);
    assert(!gaps[0].flags && collecting==&bursts[0]);
}

static void check_probe_during_wait(void) {
    uint8_t out[512];
    uint8_t local[]={0,0,0,4,0x0e,12,1,7,0x14,0,0,0,0x01,0,0,0x0f,0,0};
    radio_study_bind(11,13);
    clock_us+=35000000;
    complete(11,2);
    clock_us+=30000;
    wait_for_grant();
    unsigned before=clock_queries;
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    radio_probe_poll(true,false);
    assert(clocks.state==WANT_NATIVE && clock_queries==before);
    clock_us+=60000;
    complete(11,2);
    // Queuing the probe didn't add any HCI traffic to the 90 ms gap.
    assert(gap_count==1 && gaps[0].duration==90000 && !gaps[0].flags);
    radio_probe_poll(true,false);
    assert(clocks.state==WAIT_NATIVE && clock_queries==before+1);
    receive(local,sizeof(local));
    wait_for_grant();
    radio_probe_poll(true,false);
    assert(clocks.state==WANT_OFFSET && clock_queries==before+1);
    clock_us+=50000;
    complete(11,2);
    assert(gap_count==2 && (gaps[1].flags&1));
    radio_probe_poll(true,false);
    assert(clocks.state==WAIT_STATUS && clock_queries==before+2);
    clock_us+=UINT64_C(1)<<32;
    radio_probe_poll(true,false);
    assert(clocks.state==FAILED && clocks.error==0xfd);
}

static void check_clocks(void) {
    uint8_t out[512];
    uint8_t local[]={0,0,0,4,0x0e,12,1,7,0x14,0,0,0,0x01,0,0,0x0f,0,0};
    uint8_t status[]={0,0,0,4,0x0f,4,0,1,0x1f,4};
    uint8_t offset[]={0,0,0,4,0x1c,5,0,11,0,0x20,0x7f};
    radio_study_bind(11,10);
    clock_us=UINT32_MAX-400;
    assert(!clock_queries);
    assert(radio_timing_pack(out,sizeof(out),TIMING_READ,1,0,0,true)==48 && !radio_probe_pending());
    assert(radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,false)==48 && !radio_probe_pending());
    assert(!radio_timing_pack(out,47,TIMING_CLOCK,1,0,0,true) && !radio_probe_pending());
    complete(11,2);
    assert(radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true)==48 && out[44]==WANT_NATIVE);
    can_send=false;
    radio_probe_poll(true,false);
    assert(!clock_queries);
    can_send=true;
    radio_probe_poll(true,false);
    assert(last_op==0x1407);
    clock_us+=900;
    receive(local,sizeof(local));
    assert(clocks.ticks==0xf000001 && clocks.native_at-clocks.start==900);
    radio_probe_poll(true,false);
    assert(last_op==0x041f);
    receive(offset,sizeof(offset));
    assert(clocks.state==WAIT_STATUS);
    receive(status,sizeof(status));
    offset[7]=12;
    receive(offset,sizeof(offset));
    assert(clocks.state==WAIT_OFFSET);
    offset[7]=11;
    clock_us+=4200;
    receive(offset,sizeof(offset));
    assert(clocks.state==VALID && clocks.offset==0x7f20 && clocks.reply-clocks.request==4200);
    clock_us+=40000;
    complete(11,2);
    assert(radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true)==76);
    assert(out[44]==VALID && out[22]==0x20 && out[23]==0x7f && (out[48+25]&1));
    assert(gaps[0].duration==45100 && gap_count==1 && !radio_probe_pending());
    // Fifteen returns leave the newest fourteen in order, even on a repeated read.
    uint32_t end=time_us_32();
    for (unsigned i=0;i<INTERVALS;i++) { clock_us+=42000+i; complete(11,2); }
    assert(radio_timing_pack(out,sizeof(out),TIMING_READ,1,0,0,true)==440);
    assert(out[2]==14 && out[12]==15);
    for (unsigned i=0;i<INTERVALS;i++) {
        interval_t gap;
        memcpy(&gap,out+48+i*sizeof(gap),sizeof(gap));
        end+=42000+i;
        assert(gap.end==end && gap.duration==42000+i && !gap.flags);
    }
    uint8_t again[440];
    assert(radio_timing_pack(again,sizeof(again),TIMING_READ,1,0,0,true)==sizeof(again));
    assert(!memcmp(out,again,sizeof(again)));
    clock_us+=35000000;
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    radio_probe_poll(true,false);
    receive(local,sizeof(local));
    radio_probe_poll(true,false);
    receive(status,sizeof(status));
    radio_study_bind(UINT16_MAX,11);
    radio_study_bind(11,11);
    receive(offset,sizeof(offset));
    assert(clock_queries==4);
    assert(radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true)==48 && out[44]==INACTIVE);
    clock_us+=35000000;
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    radio_probe_poll(false,false);
    assert(clocks.state==FAILED && clock_queries==4);
    clock_us+=35000000;
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    radio_probe_poll(true,false);
    clock_us+=1000001;
    receive(local,sizeof(local));
    assert(clocks.state==FAILED && clocks.error==0xfd);
    clock_us+=35000000;
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    send_error=1;
    radio_probe_poll(true,false);
    assert(clocks.state==FAILED && clocks.error==1);
    send_error=0;
    clock_us+=35000000;
    complete(11,2);
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    radio_probe_poll(true,false);
    uint8_t sniff[]={0,0,0,4,0x14,6,0,11,0,2,128,0};
    receive(sniff,sizeof(sniff));
    receive(local,sizeof(local));
    assert(clocks.state==FAILED && clocks.error==0xfe);
    clock_us+=45000;
    complete(11,2);
    assert((gaps[0].flags & 5)==5 && mode_interval==128);
    scan=1;
    scan_command=0;
    complete(11,2);
    scan_enable();
    uint8_t enabled[]={0,0,0,4,0x0e,4,1,0x0c,0x20,0};
    receive(enabled,sizeof(enabled));
    clock_us+=41000;
    complete(11,2);
    assert(scan==1 && gaps[1].scan==UINT8_MAX && !gaps[1].flags);
    // A long break between captures must not restart the previous cooldown.
    clock_us+=UINT64_C(1)<<32;
    radio_timing_pack(out,sizeof(out),TIMING_CLOCK,1,0,0,true);
    assert(out[44]==WANT_NATIVE);
}

static void check_returns(void) {
    uint8_t out[512], again[512];
    unsigned commands=clock_queries;
    radio_study_bind(11,21);
    assert(!radio_returns_pack(NULL,512) && !radio_returns_pack(out,19));
    assert(radio_returns_pack(out,sizeof(out))==20 && out[4]==21 && !out[2]);
    gap_serial=UINT32_MAX;
    clock_us=UINT32_MAX-40000;
    complete(11,2);
    uint8_t acl[]={0,0,0,2,11,0x20,0,0};
    clock_us+=123;
    uint32_t begin=time_us_32();
    assert(!__wrap_cyw43_bluetooth_hci_write(acl,sizeof(acl)));
    clock_us+=80000;
    assert(!__wrap_cyw43_bluetooth_hci_write(acl,sizeof(acl)));
    clock_us+=9877;
    sample_read=true;
    for (unsigned i=0;i<4;i++) {
        link.num_packets_sent=8-2*i;
        cursors=(cybt_fw_membuf_index_t){0,0,24,(4072u+12*i)&4095u};
        complete(11,2);
        clock_us+=73;
        assert(radio_returns_pack(out,sizeof(out))==124);
        assert(out[2]==1 && out[20+14]==i+1);
    }
    sample_read=false;
    burst_t saved;
    memcpy(&saved,out+20,sizeof(saved));
    assert(saved.serial==0 && saved.duration==90000 && saved.map_age_ms==234);
    assert(saved.channels==58 && saved.priority==1 && saved.closed==COMPLETE);
    assert(saved.reports[0].sent==2 && saved.reports[0].boundary_mask==4 &&
           saved.reports[0].first_tx==begin &&
           saved.reports[0].last_tx==begin+80000u);
    for (unsigned i=0;i<4;i++) {
        completion_t r=saved.reports[i];
        assert(saved.handles[i]==1);
        assert(r.outstanding==8-2*i && r.credits==2 && !r.flags);
        assert(r.delta==(i ? 73 : 0) && r.writer==24 && ((r.writer-r.reader)&4095)==48-12*i);
    }
    clock_us+=45000;
    complete(11,2);
    assert(collecting && collecting->reports[0].flags==NO_INDEX);
    complete(12,2);
    complete(11,0);
    assert(collecting->count==1);
    clock_us+=39999;
    uint8_t shared[]={0,0,0,4,0x13,9,2,12,0,2,0,11,0,3,0};
    receive(shared,sizeof(shared));
    assert(collecting->reports[1].delta==39999 && collecting->handles[1]==2);
    assert(collecting->reports[1].credits==3 && (collecting->reports[1].flags&OTHER_RX));
    radio_study_interrupted();
    assert(!collecting && bursts[1].closed==INTERRUPTED);
    clock_us+=100000;
    complete(11,2);
    assert(collecting->reports[0].flags==(NO_INDEX|TAINTED));
    for (unsigned i=0;i<7;i++) { clock_us+=45000; complete(11,2); }
    assert(radio_returns_pack(out,512)==436 && out[2]==4 && out[12]==9);
    assert(!memcmp(out+20,&saved,sizeof(saved)));
    assert(!radio_returns_pack(out,435) && radio_returns_pack(again,512)==436 && !memcmp(out,again,436));
    clock_us+=UINT64_C(1)<<32;
    complete(11,2);
    assert(!collecting && gap_serial==9);
    // Synthetic 0x21 from the controller fixture and ordinary QoS Complete.
    uint8_t flow[]={0,0,0,4,0x21,22,0,12,0,0,1,0,0xf0,10,0,0,128,0,0,0,0,0,0,0,0x80,0x38,1,0};
    receive(flow,sizeof(flow));
    flow[7]=11;
    receive(flow,sizeof(flow)-1);
    assert(!negotiation_count);
    uint8_t cmd[28]={0,0,0,1,0x10,8,21,11};
    assert(!__wrap_cyw43_bluetooth_hci_write(cmd,sizeof(cmd)));
    uint8_t priority_cmd[]={0,0,0,1,0x1a,0xfd,4,11,0,1,0};
    assert(!__wrap_cyw43_bluetooth_hci_write(priority_cmd,sizeof(priority_cmd)));
    receive(flow,sizeof(flow));
    negotiation_t e=negotiations[0];
    assert(e.latency==80000 && e.bucket==128 && e.rate==2800 && e.direction==1);
    assert(e.seen==(FLOW|PRIORITY) && e.pending==FLOW && !host_pending);
    uint8_t qos[]={0,0,0,4,0xd,21,0,11,0,0,1,0xf0,10,0,0,0,0,0,0,0x48,0xe8,1,0,0,0,0,0};
    cmd[4]=7; cmd[6]=20;
    assert(!__wrap_cyw43_bluetooth_hci_write(cmd,sizeof(cmd)-1));
    uint8_t rejected[]={0,0,0,4,0xf,4,1,1,7,8};
    receive(rejected,sizeof(rejected));
    receive(qos,sizeof(qos));
    assert(negotiations[1].latency==125000 && !negotiations[1].pending && negotiations[1].service==1);
    assert(radio_returns_pack(out,512)==500 && out[3]==2 && out[16]==2);
    assert(!radio_returns_pack(out,499));
    flow[6]=12;
    receive(flow,sizeof(flow));
    assert(negotiations[0].event==0xd && negotiations[1].status==12 && !negotiations[1].latency);
    radio_study_bind(11,22);
    assert(radio_returns_pack(out,512)==20 && !out[2] && !out[3] && !host_seen && !host_pending);
    assert(clock_queries==commands);
}

static void check_service(void) {
    uint8_t out[512];
    uint8_t stop[]={0,0,0,1,0x0c,0x20,2,0,0};
    uint8_t reply[]={0,0,0,4,0x0e,4,1,0x0c,0x20,0};
    uint8_t rssi[]={0,0,0,1,5,0x14,2,11,0};
    uint8_t adv[]={0,0,0,4,0x3e,12,2,1,0,0,1,2,3,4,5,6,0,0xd1};
    clock_us=(UINT64_C(9)<<32)-40000;
    radio_study_bind(11,25);
    unsigned commands=clock_queries;
    complete(11,2);
    for (unsigned i=0;i<15;i++) { clock_us+=40000; complete(11,2); }
    clock_us=(UINT64_C(10)<<32)-40000;
    complete(11,2);
    clock_us+=30000;
    receive(adv,sizeof(adv));
    receive(adv,sizeof(adv));
    clock_us+=10000;
    assert(!__wrap_cyw43_bluetooth_hci_write(stop,sizeof(stop)));
    assert(!__wrap_cyw43_bluetooth_hci_write(rssi,sizeof(rssi)));
    rssi[4]=6;
    assert(!__wrap_cyw43_bluetooth_hci_write(rssi,sizeof(rssi)));
    clock_us+=600;
    receive(reply,sizeof(reply));
    clock_us+=3500;
    complete(11,2);
    assert(!radio_timing_pack(out,471,TIMING_REQUEST_RETRIES,0,0,0,true));
    assert(radio_timing_pack(out,512,TIMING_RETRIES,0,0,0,true)==472 && out[2]==9);
    service_t s;
    memcpy(&s,out+48+9*28+8*16,sizeof(s));
    assert(s.commands==(STOP_SCAN|READ_RSSI|READ_AFH) && !s.stop_at && s.reply_at==600);
    assert(s.flags==STOP_REPLY && !s.status && s.advertising==2 && s.last_advertising==UINT32_MAX-9999u);
    assert(!radio_probe_pending() && clock_queries==commands);
    assert(radio_timing_pack(out,512,TIMING_READ,0,0,0,true)==440 && out[2]==14);
    assert(!__wrap_cyw43_bluetooth_hci_write(stop,sizeof(stop)));
    clock_us+=40000;
    complete(11,2);
    reply[9]=12;
    receive(reply,sizeof(reply));
    clock_us+=40000;
    complete(11,2);
    assert(radio_timing_pack(out,512,TIMING_RETRIES,0,0,0,true)==472);
    memcpy(&s,out+48+9*28+8*16,sizeof(s));
    assert(!s.commands && !s.advertising && s.status==12 && s.flags==STOP_REPLY);
}

static retry_sample_t read_retry(bool request) {
    uint8_t out[512];
    uint16_t n=radio_timing_pack(out,sizeof(out),request ? TIMING_REQUEST_RETRIES : TIMING_RETRIES,
                                 0,0,0,true);
    assert(n==48+44*out[2]+28);
    retry_sample_t value;
    memcpy(&value,out+n-28,28);
    assert(value.version==1);
    return value;
}

static void check_retries(void) {
    uint8_t out[512];
    // Replayed .0076 detail 1, Classic handle 11, four retries.
    uint8_t event[]={0,0,0,4,0x0e,16,1,0xed,0xfc,0,11,0,1,1,4,0,0,0,66,0,0,0};
    uint8_t error[]={0,0,0,4,0x0e,4,1,0xed,0xfc,0x12};
    clock_us=(UINT64_C(11)<<32)-100;
    radio_study_bind(11,23);
    unsigned commands=clock_queries;
    assert(read_retry(false).state==RETRY_IDLE);
    assert(!radio_timing_pack(out,75,TIMING_REQUEST_RETRIES,0,0,0,true));
    assert(radio_timing_pack(out,76,TIMING_REQUEST_RETRIES,0,0,0,false)==76 && !out[51]);
    assert(!radio_probe_pending());
    complete(11,2);
    wait_for_grant();
    assert(!read_retry(true).accepted);
    complete(11,2);
    assert(read_retry(true).accepted && !read_retry(true).accepted);
    acl_slots=0;
    radio_probe_poll(true,false);
    assert(retry.state==RETRY_QUEUED && clock_queries==commands);
    acl_slots=1;
    can_send=false;
    radio_probe_poll(true,false);
    can_send=true;
    wait_for_grant();
    radio_probe_poll(true,false);
    assert(retry.state==RETRY_QUEUED && clock_queries==commands);
    complete(11,2);
    radio_probe_poll(true,false);
    radio_probe_poll(true,false);
    assert(last_op==0xfced && clock_queries==commands+1);
    assert(radio_timing_pack(out,512,TIMING_CLOCK,0,0,0,true)==48 && out[44]==INACTIVE);
    clock_us+=45000;
    complete(11,2);
    assert(gaps[0].flags & 1);
    receive(event,sizeof(event));
    retry_sample_t r=read_retry(false);
    assert(r.state==RETRY_VALID && !r.accepted && r.total==4 && r.sequence==1);
    assert(r.reply_at-r.sent_at==45000 && r.start_serial==0 && r.end_serial==1);
    assert(!read_retry(true).accepted && !radio_probe_pending());
    for (unsigned i=0;i<2;++i) {
        clock_us+=45000;
        complete(11,2);
    }
    assert(gaps[1].flags&1 && !gaps[2].flags);
    for (unsigned i=10;i<=13;++i) {
        clock_us+=2000000;
        assert(read_retry(true).accepted);
        radio_probe_poll(true,false);
        event[i]^=1;
        receive(event,sizeof(event));
        event[i]^=1;
        assert(retry.state==RETRY_FAILED && retry.error==0xfc && !retry.total);
    }
    clock_us+=2000000;
    assert(read_retry(true).accepted);
    radio_probe_poll(true,false);
    receive(error,sizeof(error));
    assert(retry.error==0x12 && !retry_outstanding);
    clock_us+=2000000;
    assert(read_retry(true).accepted);
    radio_probe_poll(true,false);
    uint8_t rejected[]={0,0,0,4,0x0f,4,1,1,0xed,0xfc};
    receive(rejected,sizeof(rejected));
    assert(retry.error==1 && !retry_outstanding);
    clock_us+=2000000;
    assert(read_retry(true).accepted);
    radio_probe_poll(true,true);
    assert(retry.error==0xfe && !retry_outstanding);
    clock_us+=2000000;
    assert(read_retry(true).accepted);
    radio_probe_poll(true,false);
    clock_us+=2000000;
    radio_probe_poll(true,false);
    assert(retry.error==0xfd && retry_outstanding);
    radio_study_bind(11,24);
    assert(!read_retry(true).accepted);
    receive(event,sizeof(event)); // stale reply, even the handle is identical
    assert(read_retry(false).state==RETRY_IDLE && !retry_outstanding);
    assert(read_retry(true).accepted);
    send_error=1;
    radio_probe_poll(true,false);
    send_error=0;
    assert(retry.error==1 && !retry_outstanding);
    clock_us+=2000000;
    assert(read_retry(true).accepted);
    radio_study_interrupted();
    assert(retry.error==0xfe && !radio_probe_pending());
}

static void check_packet_detail(void) {
    // .0076 replay: four retries, adverse RX status, six NULLs, three staged 2-DH3s.
    uint8_t fc[]={0,0,0,4,0x0e,16,1,0xed,0xfc,0,11,0,1,1,4,0,0,0,66,0,0xa6,0x1c};
    uint8_t fd[4+73]={0,0,0,4,0x0e,71,1,0xce,0xfd,0,11,0,1,6,
                      [4+39]=3,[4+53]=0xc0,[4+54]=3};
    uint8_t out[512];
    clock_us=(UINT64_C(15)<<32)-100;
    radio_study_bind(11,25);
    unsigned commands=clock_queries;
    assert(!radio_timing_pack(out,187,TIMING_REQUEST_DETAIL,0,0,0,true));
    assert(radio_timing_pack(out,512,TIMING_REQUEST_DETAIL,0,0,0,false)==188);
    assert(!radio_probe_pending() && !detail.paired);
    complete(11,2);
    assert(radio_timing_pack(out,512,TIMING_REQUEST_DETAIL,0,0,0,true)==188);
    assert(out[51] && out[76]==1 && out[79]==1 && detail.requested==time_us_32());
    radio_probe_poll(true,false);
    assert(clock_queries==commands+1 && last_op==0xfced);
    receive(fd,sizeof(fd)); // unrelated reply while waiting for FCED
    assert(retry.state==RETRY_SENT && retry_outstanding==0xfced);
    clock_us+=180;
    receive(fc,sizeof(fc));
    assert(retry.state==RETRY_VALID && retry.total==4 && detail.state==RETRY_QUEUED);
    assert(detail.rx_score==7334 && detail.ratio==66 && retry.reply_at==80);
    assert(!read_retry(true).accepted && radio_probe_pending());
    acl_slots=0;
    radio_probe_poll(true,false);
    assert(clock_queries==commands+1 && !retry_outstanding);
    acl_slots=1;
    radio_probe_poll(true,false);
    assert(clock_queries==commands+2 && last_op==0xfdce && detail.state==RETRY_SENT);
    clock_us+=42000;
    complete(11,2);
    assert(gaps[0].flags&1);
    receive(fc,sizeof(fc)); // wrong opcode
    assert(retry_outstanding==0xfdce);
    receive(fd,sizeof(fd));
    assert(!radio_probe_pending() && !retry_outstanding && detail.state==RETRY_VALID);
    assert(detail.sent_at==80 && detail.reply_at==42080 && detail.start_serial==0 && detail.end_serial==1);
    assert(!memcmp(detail.histogram,fd+4+9,64));
    for (unsigned i=0;i<10;i++) { clock_us+=45000; complete(11,2); }
    map_valid=true;
    assert(!radio_timing_pack(out,495,TIMING_REQUEST_DETAIL,0,0,0,true));
    assert(radio_timing_pack(out,512,TIMING_DETAIL,0,0,0,true)==496 && out[2]==7);
    assert(out[384+97]==1 && out[384+99]==42 && out[384+92]==234);
    assert(read16(out+384+26)==7334 && read16(out+384+28)==6);
    assert(!memcmp(out+384+28,fd+4+9,64) && !radio_probe_pending());
    map_valid=false;
    radio_timing_pack(out,512,TIMING_DETAIL,0,0,0,true);
    assert(!out[384+97] && !out[384+99] && !out[384+92]);
    // The second command has the same deadline, cooldown and late-reply fence.
    for (unsigned i=0;i<7;i++) {
        clock_us+=2100000;
        radio_timing_pack(out,512,TIMING_REQUEST_DETAIL,0,0,0,true);
        assert(retry.accepted && detail.paired && !detail.rx_score && !detail.histogram[0]);
        radio_probe_poll(true,false);
        receive(fc,sizeof(fc));
        if (i==0) {
            radio_probe_poll(true,true);
            assert(detail.error==0xfe && !retry_outstanding);
        } else if (i==1) {
            send_error=1;
            radio_probe_poll(true,false);
            send_error=0;
            assert(detail.error==1 && !retry_outstanding);
        } else {
            radio_probe_poll(true,false);
            if (i<5) {
                unsigned index=i==2 ? 10 : i==3 ? 12 : 9;
                fd[index]^=1;
                receive(fd,sizeof(fd));
                fd[index]^=1;
                assert(detail.error==(i==4 ? 1 : 0xfc));
            } else if (i==5) {
                uint8_t rejected[]={0,0,0,4,0x0f,4,0x12,1,0xce,0xfd};
                receive(rejected,sizeof(rejected));
                assert(detail.error==0x12);
            } else {
                clock_us+=2100000;
                radio_probe_poll(true,false);
                assert(detail.error==0xfd && retry_outstanding==0xfdce);
                radio_study_bind(11,26);
                assert(!read_retry(true).accepted);
                receive(fd,sizeof(fd));
                assert(!retry_outstanding && !detail.paired && !detail.histogram[0]);
                return;
            }
        }
        assert(!radio_probe_pending() && !retry_outstanding && detail.state==RETRY_FAILED);
        assert(retry.state==RETRY_VALID && detail.rx_score==7334 && !detail.histogram[0]);
    }
}

cyw43_t cyw43_state;
static unsigned io_count, io_delay, io_fail;
static uint8_t io_selector=TIMING_CHANNELS;
static uint16_t io_pass=0x304;
static bool awake, moved, invalid_bank;
int cybt_awake(void) { return awake; }
int cyw43_ll_read_backplane_mem(cyw43_ll_t *ll,uint32_t addr,uint32_t size,uint8_t *bytes) {
    static const uint32_t base[]={0x19204e90,0x19204ee0,0x19205024,0x19204de0,0x19204f30,0x19204f80};
    assert(ll==&cyw43_state.cyw43_ll && !((uintptr_t)bytes&3u));
    assert(!(addr&3u) && !(size&3u) && size && size<=CYW43_BUS_MAX_BLOCK_SIZE);
    clock_us+=io_delay;
    ++io_count;
    if (io_fail==io_count) return -1;
    bool split=io_selector!=TIMING_CHANNELS;
    unsigned last=split ? 7 : 11;
    if (io_count==1 || io_count==last) {
        assert(addr==0x192050a0 && size==4);
        uint16_t pass=io_pass+(io_count==last && moved);
        bytes[2]=(uint8_t)pass;
        bytes[3]=(uint8_t)(pass>>8);
    } else {
        if (split) {
            bool rx=io_selector==TIMING_CHANNEL_RX;
            if (io_count<=4) {
                assert(addr==base[rx ? 0 : 4]+64*(io_count-2));
                assert(size==(io_count==4 ? 32u : 64u));
            } else {
                assert(addr==base[rx ? 2 : 3]+64*(io_count-5));
                assert(size==(io_count==6 ? 16u : 64u));
            }
        } else if (io_count<=6) assert(addr==base[0]+64*(io_count-2) && size==64);
        // Derive each byte from its absolute address, including crossed banks.
        for (unsigned i=0;i<size;++i) {
            unsigned b=0;
            while (b<6 && addr+i-base[b]>=80) ++b;
            assert(b<6);
            unsigned offset=addr+i-base[b];
            bytes[i]=(invalid_bank || offset==79) ? 255 : (uint8_t)(offset+b);
        }
    }
    return 0;
}

static void check_channels(void) {
    uint8_t out[512];
    radio_study_bind(11,900);
    clock_us=(uint64_t)UINT32_MAX-40;
    assert(!channel_pack(out,509,TIMING_CHANNELS,true));
    assert(channel_pack(out,sizeof(out),TIMING_CHANNELS,false)==36 && out[1]==CHANNEL_IDLE);
    assert(channel_pack(out,sizeof(out),TIMING_CHANNELS,true)==36 && out[1]==CHANNEL_BUSY);
    pending.flags=BASELINE;
    previous_credit=clock_us;
    acl_slots=2;
    assert(channel_pack(out,sizeof(out),TIMING_CHANNELS,true)==36 && out[1]==CHANNEL_BUSY);
    acl_slots=4;
    assert(!io_count && !channel_cooldown);
    retry_outstanding=0;
    assert(channel_pack(out,sizeof(out),TIMING_CHANNELS,true)==36 && out[1]==CHANNEL_ASLEEP && !io_count);
    assert(probe_overlap);
    radio_study_bind(11,901);
    assert(channel_pack(out,sizeof(out),TIMING_CHANNELS,true)==36 && out[1]==CHANNEL_COOLDOWN);
    awake=true;
    map_valid=true;
    static const struct { unsigned status, delay, fail, calls; } cases[]={
        {CHANNEL_OK,45,0,11}, {CHANNEL_IO,10,5,5}, {CHANNEL_SLOW,125,0,4},
        {CHANNEL_CHANGED,10,0,11}, {CHANNEL_INVALID,10,0,11},
        {CHANNEL_SLOW,50,0,10}, // reached deadline immediately before the final pass read
        {CHANNEL_SLOW,46,0,11}, // final pass read crossed deadline
        {CHANNEL_IO,10,11,11}
    };
    for (unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        io_count=0; io_delay=cases[i].delay; io_fail=cases[i].fail;
        moved=cases[i].status==CHANNEL_CHANGED;invalid_bank=cases[i].status==CHANNEL_INVALID;
        clock_us+=3000000;
        pending.flags=BASELINE;
        probe_overlap=false;
        previous_credit=clock_us-5001;
        assert(channel_pack(out,sizeof(out),TIMING_CHANNELS,true)==36 && out[1]==CHANNEL_BUSY && !io_count);
        previous_credit=clock_us;
        uint16_t n=radio_timing_pack(out,sizeof(out),TIMING_CHANNELS,0,0,0,true);
        assert(out[0]==1 && out[1]==cases[i].status && probe_overlap);
        assert(out[3]==1 && read16(out+4)==901 && read16(out+20)==234 && out[27]==42);
        assert(read16(out+12)==io_count*io_delay);
        assert(io_count==cases[i].calls);
        if (cases[i].status!=CHANNEL_OK) { assert(n==36);continue; }
        assert(n==510 && read16(out+24)==0x304);
        for (unsigned j=0;j<474;++j) assert(out[36+j]==j/79+j%79);
    }

    // Both halves share the full request's cooldown but use their own pass and time.
    for (unsigned half=0;half<2;++half) {
        io_selector=half ? TIMING_CHANNEL_SURVEY : TIMING_CHANNEL_RX;
        assert(io_selector==14+half);
        io_count=0;
        assert(!radio_timing_pack(out,272,io_selector,0,0,0,true));
        assert(radio_timing_pack(out,273,io_selector,0,0,0,false)==36);
        assert(out[0]==2 && out[1]==CHANNEL_IDLE);
        assert(radio_timing_pack(out,273,io_selector,0,0,0,true)==36);
        assert(out[0]==2 && out[1]==CHANNEL_COOLDOWN && !io_count);
        static const unsigned status[]={CHANNEL_OK,CHANNEL_IO,CHANNEL_SLOW,CHANNEL_CHANGED};
        for (unsigned k=0;k<5;++k) {
            unsigned expect=k==4 ? (half ? CHANNEL_OK : CHANNEL_INVALID) : status[k];
            clock_us+=3000000;
            previous_credit=clock_us;
            probe_overlap=false;
            io_count=0; io_delay=k==2 ? 72 : 71; io_fail=k==1 ? 7 : 0;
            moved=k==3;invalid_bank=k==4;
            ++io_pass;
            acl_slots=2;
            assert(radio_timing_pack(out,273,io_selector,0,0,0,true)==36);
            assert(out[0]==2 && out[1]==CHANNEL_BUSY && !io_count);
            acl_slots=4;
            uint32_t started=time_us_32();
            out[273]=0xa5;
            uint16_t n=radio_timing_pack(out,273,io_selector,0,0,0,true);
            assert(io_count==7 && probe_overlap && out[273]==0xa5);
            assert(out[0]==2 && out[1]==expect && !memcmp(out+8,&started,4));
            assert(read16(out+12)==7*io_delay && out[3]==1 && out[27]==42);
            if (expect==CHANNEL_OK) {
                assert(n==273 && read16(out+24)==io_pass);
                for (unsigned j=0;j<237;++j)
                    assert(out[36+j]==(invalid_bank ? 255 : 3*half+j/79+j%79));
            } else assert(n==36);
            assert(radio_timing_pack(out,sizeof(out),TIMING_CHANNELS,0,0,0,true)==36);
            assert(out[0]==1 && out[1]==CHANNEL_COOLDOWN && io_count==7);
        }
    }
}

int main(void) {
    uint8_t out[512];
    assert(radio_study_pack(out,sizeof(out))==8 && out[2]==0);
    wait_for_grant();
    assert(!count);
    radio_study_bind(11,7);
    write_result=1;
    scan_enable();
    assert(!scan_command);
    write_result=0;
    scan_enable();
    uint8_t scan_reply[]={0,0,0,4,0x0e,4,1,0x0c,0x20,0};
    receive(scan_reply,sizeof(scan_reply));
    assert(writes==2 && reads==1 && scan==1);
    clock_us=UINT32_MAX-99999;
    indices(4080,4080,0,0);
    complete(11,2);
    uint8_t acl[]={0,0,0,2,11,0x20,0,0};
    assert(!__wrap_cyw43_bluetooth_hci_write(acl,sizeof(acl)));
    indices(328,4080,4,4092);
    clock_us+=10000;
    receive(acl,sizeof(acl));
    for (unsigned i=0;i<9;++i) {
        clock_us+=10000;
        indices(328,328,4,4);
        receive(NULL,0);
    }
    assert(time_us_32()==0);
    wait_for_grant();
    assert(window->trigger==0 && window->scan==1 && window->peak_tx==344 && window->peak_rx==8);
    assert(window->poll_age==0 && window->max_poll_gap==10000 && window->empty==9);
    assert(window->acl_tx==1 && window->acl_rx==1 && window->consumed==344 && window->tx==0);
    assert(window->outstanding==8 && window->limit==8 && !window->free_slots);
    complete(11,0);
    complete(13,1);
    wait_for_grant();
    assert(serial==1 && window->other_rx==2 && !(window->flags&RETURNED));
    uint8_t flush[]={0,0,0,4,0x11,2,11,0};
    receive(flush,sizeof(flush));
    clock_us+=6000;
    complete(11,2);
    assert(history[0].returned-history[0].previous==106000 && history[0].credits==2);
    assert(history[0].flags==(BASELINE|RETURNED) && history[0].flushes==1);
    assert(samples==11 && writes==3 && reads==16);

    // Check an unconsumed TX packet, actual host polling gap and invalid sample.
    indices(672,328,4,4);
    clock_us+=80000;
    wait_for_grant();
    assert(window->tx==344 && window->max_poll_gap==80000 && window->poll_age==80000);
    indices(4096,0,0,0);
    indices(0,1,0,0);
    read_result=7;
    receive(NULL,0);
    read_result=0;
    radio_study_bind(UINT16_MAX,8);
    radio_study_bind(11,8);
    complete(11,3);
    assert(history[1].flags==(BASELINE|BAD_INDEX|CLOSED) && history[1].errors==1);
    assert(!history[1].returned && history[1].consumed==0);
    scan_enable();
    radio_study_wait(25,0x1080800,true,true,UINT8_MAX,2,1);
    assert(window->scan==UINT8_MAX && window->flags==(BASELINE|RESERVED|MIC|GAME));
    assert(window->epoch==8 && window->tx==UINT16_MAX);
    complete(11,1);
    for (int i=0;i<8;i++) {
        clock_us+=100000;
        wait_for_grant();
        complete(11,2);
    }
    assert(!radio_study_pack(out,455));
    assert(radio_study_pack(out,sizeof(out))==456);
    assert(out[0]==1 && out[1]==64 && out[2]==7 && out[3]==1 && out[4]==11);
    for (unsigned i=0;i<HISTORY;i++) {
        record_t r;
        memcpy(&r,out+8+64*i,sizeof(r));
        assert(r.trigger==time_us_32()-(6u-i)*100000u && r.flags==(BASELINE|RETURNED));
    }
    check_clocks();
    check_interrupted_gaps();
    check_probe_during_wait();
    check_returns();
    check_first_stall_after_resume();
    check_service();
    check_retries();
    check_packet_detail();
    check_channels();
    puts("CYW43 study: transport, wrapped clocks, reply fencing, credit attribution and reconnect passed");
    return 0;
}
