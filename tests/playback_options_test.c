// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdio.h>
#include "../src/btstack/playback_adjust.h"
#include "../src/btstack/playback_options.h"

static uint16_t step_with_report(playback_game_t *s, bool available, bool eligible, bool active,
                                 uint32_t now, uint32_t revision, uint16_t delay) {
    bool fresh=available && playback_game_fresh_report(s,revision,delay,now);
    return playback_game_step(s,available,eligible,active,now,fresh,PLAYBACK_GAME_DEFAULT_MS);
}

static void test_profiles(void) {
    assert(playback_options_valid((playback_options_t){0,0,0}));
    assert(playback_options_valid((playback_options_t){1,0,0}));
    assert(!playback_options_valid((playback_options_t){0,1,0}));
    assert(!playback_options_valid((playback_options_t){1,0,128000}));
    assert(!playback_options_valid((playback_options_t){2,1,128000}));
    assert(!playback_options_valid((playback_options_t){2,0,256000}));
    assert(!playback_options_valid((playback_options_t){4,0,128000}));
    const uint32_t rates[]={128000,174000,192000,220000,256000};
    uint8_t cap[]={0x4c,0,0,0,1,0x80,0,0x80,0,0x84,0,0x83,0xe8,0}, out[14];
    for (unsigned i=0;i<sizeof(rates)/sizeof(*rates);++i) {
        for (unsigned mode=0;mode<2;++mode) {
            playback_options_t p={3,(uint8_t)mode,rates[i]};
            assert(playback_options_valid(p) && playback_options_eld(cap,sizeof(cap),p,out));
            assert(playback_eld_variable(out) && playback_eld_bitrate(out)==256000);
            uint32_t actual=mode ? rates[i]/800*800 : rates[i]>255200 ? 255200 : rates[i];
            assert(playback_options_eld_rate(out,sizeof(out),p)==actual);
            assert(p.rate_mode==mode && p.bitrate==rates[i]);
            assert(playback_options_eld_configuration(out,sizeof(out),p));
            assert(playback_eld_configuration_supported(out,sizeof(out),cap,sizeof(cap)));
            assert(!playback_options_eld_configuration(out,sizeof(out)-1,p));
            playback_options_t wrong=p; wrong.rate_mode^=1;
            assert(playback_options_eld_configuration(out,sizeof(out),wrong));
        }
    }
    playback_options_t requested={3,1,174000};
    cap[11]&=0x7f; assert(!playback_options_eld(cap,sizeof(cap),requested,out));
    requested.rate_mode=0; assert(playback_options_eld(cap,sizeof(cap),requested,out));
    assert(!playback_eld_variable(out) && playback_eld_bitrate(out)==174000);
    assert(playback_options_eld_rate(out,sizeof(out),requested)==174000);
    assert(playback_options_eld_configuration(out,sizeof(out),requested));
    playback_options_t variable=requested; variable.rate_mode=1;
    assert(!playback_options_eld_configuration(out,sizeof(out),variable));
    out[11]|=0x80;
    assert(!playback_eld_configuration_supported(out,sizeof(out),cap,sizeof(cap)));
    cap[11]=2; cap[12]=0x58; cap[13]=0; // Peer ceiling 153600.
    assert(!playback_options_eld(cap,sizeof(cap),requested,out));
    requested.bitrate=0;
    assert(playback_options_eld(cap,sizeof(cap),requested,out) && playback_eld_bitrate(out)==153600);
    for (unsigned n=0;n<14;++n) assert(!playback_options_eld(cap,n,requested,out));
}
static void test_eld_wire_ceiling_and_received_configuration(void) {
    uint8_t cap[]={0x4c,0,0,0,1,0x80,0,0x80,0,0x8c,0,0x83,0xe8,0}, out[14];
    playback_options_t p={3,0,256000};
    assert(playback_options_eld(cap,sizeof(cap),p,out));
    assert(playback_options_eld_rate(out,sizeof(out),p)==255200);
    assert(playback_eld_au_ceiling(255200,false)*800u<=playback_eld_bitrate(out));
    assert(playback_options_eld_configuration(out,sizeof(out),p));
    out[11]=3; // A fixed-only peer keeps the requested exact rate and cannot adapt.
    assert(playback_options_eld_configuration(out,sizeof(out),p));
    assert(playback_options_eld_rate(out,sizeof(out),p)==256000);
    out[12]=0x5b; out[13]=0x60; // Received 220000 cannot satisfy a 256000 request.
    assert(!playback_options_eld_configuration(out,sizeof(out),p));
    out[11]|=0x80;
    assert(!playback_options_eld_configuration(out,sizeof(out),p));
    p.bitrate=128000;
    cap[11]=0x81;cap[12]=0xf4;cap[13]=0; // 128000: no CBR alignment headroom.
    assert(playback_options_eld(cap,sizeof(cap),p,out));
    assert(!playback_eld_variable(out) && playback_eld_bitrate(out)==128000);
    assert(playback_options_eld_rate(out,sizeof(out),p)==128000);
    assert(playback_eld_configuration_supported(out,sizeof(out),cap,sizeof(cap)));
    out[11]|=0x80;
    assert(!playback_options_eld_configuration(out,sizeof(out),p));
    p.rate_mode=1;
    assert(playback_options_eld(cap,sizeof(cap),p,out));
    assert(playback_eld_variable(out) && playback_options_eld_rate(out,sizeof(out),p)==128000);
    p.rate_mode=0;cap[12]=0xf7;cap[13]=0x20; // 128800: exactly enough for 128000 CBR.
    assert(playback_options_eld(cap,sizeof(cap),p,out));
    assert(playback_eld_variable(out) && playback_options_eld_rate(out,sizeof(out),p)==128000);
    p.bitrate=174000;
    assert(!playback_options_eld(cap,sizeof(cap),p,out));
    for (unsigned n=0;n<14;++n) {
        assert(!playback_options_eld_configuration(out,n,p));
        assert(!playback_options_eld_rate(out,n,p));
    }
    assert(!playback_options_eld_configuration(NULL,14,p));
    assert(!playback_options_eld_configuration(out,15,p));
    p=(playback_options_t){0,0,0};cap[11]=0x80;cap[12]=cap[13]=0;
    assert(playback_options_eld(cap,sizeof(cap),p,out)); // Unspecified peer ceiling.
    assert(playback_eld_bitrate(out)==256000 && playback_options_eld_rate(out,sizeof(out),p)==255200);
    assert(playback_eld_configuration_supported(out,sizeof(out),cap,sizeof(cap)));
    p=(playback_options_t){3,0,220000};
    cap[11]=0x83;cap[12]=0xe8;cap[13]=0;
    assert(playback_options_eld(cap,sizeof(cap),p,out));
    assert(playback_options_eld_rate(out,sizeof(out),p)==220000);
    assert(playback_eld_au_ceiling(220000,false)*800u<=playback_eld_bitrate(out));
}
static void test_game_confirmation_and_restore(void) {
    const uint16_t target = PLAYBACK_GAME_DEFAULT_MS;
    playback_game_t s={0}; playback_game_request(&s,true);
    assert(!step_with_report(&s,true,true,true,100,10,1500));
    assert(!step_with_report(&s,true,true,true,599,10,1500));
    assert(step_with_report(&s,true,true,true,600,10,1500)==target);
    playback_game_queued(&s,target,600,5); assert(s.phase==GAME_PENDING);
    playback_game_observe_send(&s,601,5,target,10); assert(s.phase==GAME_PENDING);
    playback_game_observe_send(&s,602,6,target,10); assert(s.phase==GAME_SENT);
    assert(!step_with_report(&s,true,true,true,700,10,1500) && s.phase==GAME_SENT);
    assert(!step_with_report(&s,true,true,true,701,11,0) && s.phase==GAME_SENT);
    assert(!step_with_report(&s,true,true,true,702,12,600) && s.phase==GAME_CONFIRMED);
    // Microphone takeover restores while the user's preference stays on.
    assert(step_with_report(&s,true,true,false,703,12,600)==150 && s.requested);
    playback_game_queued(&s,150,703,6);
    assert(!step_with_report(&s,true,true,false,704,13,600));
    playback_game_observe_send(&s,705,7,150,13);
    assert(!step_with_report(&s,true,true,false,706,14,1500) && !s.changed && s.phase==GAME_PENDING);
    assert(!step_with_report(&s,true,true,true,800,14,1500));
    assert(step_with_report(&s,true,true,true,1300,14,1500)==target);
    playback_game_queued(&s,target,1300,7); playback_game_observe_send(&s,1301,8,target,14);
    playback_game_request(&s,false);
    assert(step_with_report(&s,true,true,true,1302,14,600)==150);
}
static void test_game_packet_timing(void) {
    const uint16_t target = PLAYBACK_GAME_DEFAULT_MS;
    playback_adjust_t a = {0};
    playback_adjust_request(&a, 1520, target); // Pixel177's fresh 152 ms On report.
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    assert(target == 60u && !playback_adjust_busy(&a) && !a.failed && !a.goal_frames);
    assert(PLAYBACK_GAME_DEFICIT_MS == 30);
    assert(playback_adjust_interval(&a) == 10);
#else
    assert(target == 60 && a.pending && a.interval == 11 && a.goal_frames == 82u * 48u);
#endif
    assert(PLAYBACK_GAME_TRANSPORT_BUDGET_MS == 60);
    playback_adjust_request(&a, target * 10, target);
    assert(!playback_adjust_busy(&a) && !a.failed);
    playback_adjust_request(&a, (target - 3) * 10, target);
    assert(a.pending && a.interval == 9 && a.goal_frames == 3u * 48u);
    playback_adjust_request(&a, 10000, target);
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    assert(!a.failed && !playback_adjust_busy(&a));
#else
    assert(a.failed && !playback_adjust_busy(&a));
#endif
    playback_adjust_request(&a, target * 10, 150);
    assert(a.pending && a.interval == 9 && a.goal_frames == (150u - target) * 48u);
}
static void test_normal_boot_preparation(void) {
    playback_game_t s={.requested=false,.phase=GAME_OFF};
    assert(!step_with_report(&s,false,true,true,0,0,600)); // No authority/readiness.
    assert(!step_with_report(&s,true,false,true,0,0,600)); // Unsupported peer.
    assert(step_with_report(&s,true,true,true,100,0,600)==150);
    assert(!s.changed && s.target==0 && s.phase==GAME_RESTORING); // No invented old60.
    playback_game_queued(&s,150,100,7);
    assert(!step_with_report(&s,true,true,true,101,1,1500) && s.waiting_tx);
    playback_game_observe_send(&s,102,8,150,1);
    assert(!step_with_report(&s,true,true,true,103,1,1500) && s.waiting_report);
    assert(!step_with_report(&s,true,true,true,104,2,1500) && !s.changed && s.phase==GAME_OFF);
    for(unsigned i=0;i<100;++i)assert(!step_with_report(&s,true,true,true,200+i,2,1500));
    playback_game_session_lost(&s);assert(s.target==0 && !s.requested);
    assert(step_with_report(&s,true,true,true,400,2,1500)==150);
    // Busy before enqueue is bounded too, rather than retrying forever.
    s=(playback_game_t){0};
    assert(step_with_report(&s,true,true,true,UINT32_MAX-999,0,600)==150);
    assert(step_with_report(&s,true,true,true,999,0,600)==150);
    assert(!step_with_report(&s,true,true,true,1000,0,600) && s.failed && s.restore_failed);
    for(unsigned i=0;i<100;++i)assert(!step_with_report(&s,true,true,true,2000+i,1,1500));
    s=(playback_game_t){0};
    assert(step_with_report(&s,true,true,true,0,0,600)==150);
    playback_game_queued(&s,150,0,0);playback_game_observe_send(&s,1,1,150,0);
    assert(!step_with_report(&s,true,true,true,2001,0,1500) && s.restore_failed);
    playback_game_request(&s,true);
    assert(s.requested && step_with_report(&s,true,true,true,2002,0,1500)==150);
    playback_game_queued(&s,150,2002,1);playback_game_observe_send(&s,2003,2,150,0);
    assert(step_with_report(&s,true,true,true,2004,1,1500)==PLAYBACK_GAME_DEFAULT_MS && !s.changed && s.requested);
}
static void test_catalog_preflight(void) {
    playback_options_t automatic={0,0,0}, aac={2,0,220000}, eld={3,1,174000};
    // Unknown/partial catalogs never turn the absence of a matching entry into
    // evidence against the requested codec. Complete catalogs can reject it.
    assert(playback_options_preflight(automatic,true,0));
    assert(playback_options_preflight(aac,false,0));
    assert(playback_options_preflight(eld,false,1u<<1));
    assert(!playback_options_preflight(aac,true,1u<<1));
    assert(!playback_options_preflight(eld,true,(1u<<1)|(1u<<2)));
    assert(playback_options_preflight(aac,true,1u<<2));
    assert(playback_options_preflight(eld,true,1u<<3));
    assert(!playback_options_preflight((playback_options_t){255,0,0},false,255));
    assert(playback_options_aac_supported(aac,0x20,8,4,256000));
    assert(playback_options_aac_supported(aac,0x40,8,4,0)); // Unspecified ceiling.
    assert(!playback_options_aac_supported(aac,0x20,8,4,192000));
    assert(!playback_options_aac_supported(aac,0x80,8,4,256000));
    assert(!playback_options_aac_supported(aac,0x20,16,4,256000));
    assert(!playback_options_aac_supported(aac,0x20,8,8,256000));
    aac.bitrate=0;
    assert(playback_options_aac_supported(aac,0x20,8,4,128000));
    assert(!playback_options_aac_supported(aac,0x20,8,4,95999));
    aac.bitrate=96000;
    assert(playback_options_aac_supported(aac,0x20,8,4,96000));
}
static void test_game_faults_wrap_and_session_loss(void) {
    const uint16_t target = PLAYBACK_GAME_DEFAULT_MS;
    playback_game_t s={0}; playback_game_request(&s,true);
    assert(!step_with_report(&s,true,false,true,0,0,UINT16_MAX) && s.phase==GAME_UNSUPPORTED);
    playback_game_queued(&s,target,UINT32_MAX-999,UINT32_MAX);
    playback_game_observe_send(&s,UINT32_MAX-998,1,target,UINT32_MAX);
    assert(!step_with_report(&s,true,true,true,0,1,600) && s.phase==GAME_CONFIRMED);
    assert(s.low_latency_confirmed);
    playback_game_session_lost(&s);
    assert(!s.low_latency_confirmed);
    assert(!step_with_report(&s,false,false,false,1,0,UINT16_MAX) && s.phase==GAME_RESTORING);
    assert(step_with_report(&s,true,true,true,100,1,600)==150);
    playback_game_queued(&s,150,100,1); playback_game_observe_send(&s,101,2,150,1);
    assert(!step_with_report(&s,true,true,true,2101,2,1500));
    assert(s.phase==GAME_FAILED && s.restore_failed && s.changed);
    // No endless retry after a missing restore confirmation.
    for (unsigned i=0;i<1000;++i) assert(!step_with_report(&s,true,true,true,2200+i,3,1500));
    playback_game_request(&s,false);
    assert(step_with_report(&s,true,true,false,4000,3,1500)==150);
    playback_game_queued(&s,150,4000,2);
    playback_game_observe_send(&s,4001,3,150,3);
    assert(!step_with_report(&s,true,true,true,4002,4,0) && s.waiting_report);
    assert(!step_with_report(&s,true,true,true,4003,5,1100));
    assert(s.phase==GAME_OFF && !s.changed && !s.failed && !s.restore_failed);
    s=(playback_game_t){0}; playback_game_request(&s,true);
    playback_game_queued(&s,target,0,1); playback_game_observe_send(&s,1,2,target,0);
    assert(step_with_report(&s,true,true,true,2001,1,600)==150 && s.failed);
    // A new report outside the bounded wait cannot confirm the expired request.
    assert(s.phase==GAME_RESTORING);
}
static void test_off_retry_rechecks_normal_buffer(void) {
    for (unsigned target=0;target<=150;target+=150) {
        // Admission failed before a write, or local timing failed after the 150 ms receipt.
        playback_game_t s={.target=(uint16_t)target,.failed=true,.phase=GAME_FAILED};
        s.restore_failed=target==0;
        playback_game_request(&s,false);
        assert(!step_with_report(&s,false,true,true,100,3,1000) && s.phase==GAME_RESTORING);
        assert(step_with_report(&s,true,true,true,200,3,1000)==150);
        playback_game_request(&s,false); // Duplicate requests cannot extend an admission timeout.
        assert(!step_with_report(&s,true,true,true,2200,3,1000) && s.restore_failed);
        assert(!step_with_report(&s,true,true,true,2300,4,1500));
        playback_game_request(&s,false);
        assert(step_with_report(&s,true,true,true,2301,4,1500)==150);
        playback_game_queued(&s,150,2301,2);
        playback_game_request(&s,false);
        assert(!step_with_report(&s,true,true,true,2302,5,1500) && s.waiting_tx);
        playback_game_observe_send(&s,2303,3,150,5);
        assert(!step_with_report(&s,true,true,true,2304,5,1500) && s.waiting_report);
        assert(!step_with_report(&s,true,true,true,2305,6,1500) && s.phase==GAME_OFF && !s.failed);
        assert(!step_with_report(&s,true,true,true,7000,7,1500));
    }
}
static void test_game_report_clock_work_budget(void) {
    // Both finite-correction paths retain their existing wire and work limits.
    const uint16_t bounded_targets[] = {60,150};
    for (unsigned i=0;i<sizeof(bounded_targets)/sizeof(*bounded_targets);++i) {
        uint16_t target=bounded_targets[i],limit=(target+500u)*10u;
        if (PLAYBACK_GAME_STEADY_PACING && playback_game_low_target(target)) continue;
        playback_game_t game={.waiting_report=true,.target=target,.sent_since=100,.report_revision=7};
        assert(playback_game_fresh_report(&game,8,limit,101));
        assert(!playback_game_fresh_report(&game,8,limit+1u,101));
        playback_adjust_t adjust={0};
        playback_adjust_request(&adjust,limit,target);
        assert(adjust.pending && !adjust.failed);
        playback_adjust_request(&adjust,limit+10u,target);
        assert(!playback_adjust_busy(&adjust) && adjust.failed);
    }
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    const uint16_t high_reports[] = {5260,UINT16_MAX-1u};
    for (unsigned i=0;i<sizeof(high_reports)/sizeof(*high_reports);++i) {
        uint16_t report=high_reports[i];
        playback_game_t game={.requested=true};
        playback_game_queued(&game,PLAYBACK_GAME_DEFAULT_MS,100,7);
        playback_game_observe_send(&game,101,8,PLAYBACK_GAME_DEFAULT_MS,10);
        assert(!playback_game_fresh_report(&game,10,report,102)); // Cached serial.
        assert(!playback_game_fresh_report(&game,11,report,100)); // Before the write.
        assert(!playback_game_fresh_report(&game,11,report,2101)); // Expired receipt.
        assert(!playback_game_fresh_report(&game,11,0,102));
        assert(!playback_game_fresh_report(&game,11,UINT16_MAX,102));
        bool fresh=playback_game_fresh_report(&game,11,report,102);
        assert(fresh);
        playback_adjust_t adjust={0};
        playback_adjust_request(&adjust,report,PLAYBACK_GAME_DEFAULT_MS);
        assert(!playback_adjust_busy(&adjust) && !adjust.failed && !adjust.goal_frames);
        assert(playback_adjust_interval(&adjust)==10);
        assert(!playback_game_step(&game,true,true,true,102,fresh,PLAYBACK_GAME_DEFAULT_MS));
        assert(game.phase==GAME_CONFIRMED && !game.failed && !game.waiting_report);
    }
#endif
}
static void test_retired_normal_target(void) {
    for (unsigned sent=0;sent<2;++sent) {
        playback_game_t game={0};
        playback_game_queued(&game,150,1,1);
        if (sent) playback_game_observe_send(&game,2,2,150,7);
        for (unsigned stop=0;stop<2;++stop) {
            playback_game_retire_target(&game);
            assert(!game.target && game.changed && game.repairing_receiver && !game.low_sent);
            assert(playback_game_transport_budget_ms(&game)==150);
            assert(!playback_game_fresh_report(&game,8,1500,3));
        }
        assert(playback_game_step(&game,true,true,true,4,false,PLAYBACK_GAME_DEFAULT_MS)==150);
        playback_game_queued(&game,150,4,2);
        playback_game_observe_send(&game,5,3,150,8);
        assert(!step_with_report(&game,true,true,true,6,9,1500));
        assert(!game.changed && !game.repairing_receiver && game.phase==GAME_OFF);
    }
}
int main(void) {
    test_retired_normal_target();
    // Off shares the same uncertain receiver state as a reconnect until a fresh 150 ms receipt.
    playback_game_t off={.requested=true};
    playback_game_queued(&off,PLAYBACK_GAME_DEFAULT_MS,1,1);
    playback_game_observe_send(&off,2,2,PLAYBACK_GAME_DEFAULT_MS,10);
    assert(!playback_game_step(&off,true,true,true,3,true,PLAYBACK_GAME_DEFAULT_MS));
    playback_game_request(&off,false);
    assert(playback_game_step(&off,true,true,true,4,false,PLAYBACK_GAME_DEFAULT_MS)==150);
    playback_game_queued(&off,150,4,2);
    assert(!off.repairing_receiver && playback_game_transport_budget_ms(&off)==PLAYBACK_GAME_TRANSPORT_BUDGET_MS);
    playback_game_observe_send(&off,5,3,150,11);
    assert(playback_game_transport_budget_ms(&off)==PLAYBACK_GAME_TRANSPORT_BUDGET_MS);
    assert(!playback_game_step(&off,true,true,true,2005,false,PLAYBACK_GAME_DEFAULT_MS) && off.restore_failed);
    assert(playback_game_transport_budget_ms(&off)==PLAYBACK_GAME_TRANSPORT_BUDGET_MS);
    playback_game_request(&off,false);
    assert(playback_game_step(&off,true,true,true,2006,false,PLAYBACK_GAME_DEFAULT_MS)==150);
    playback_game_queued(&off,150,2006,3);
    playback_game_observe_send(&off,2007,4,150,11);
    assert(step_with_report(&off,true,true,true,2008,12,1200)==0);
    assert(playback_game_transport_budget_ms(&off)==150u);
    // A queued, unsent command cannot leave the receiver in low latency.
    playback_game_t s={.requested=true};
    playback_game_queued(&s,PLAYBACK_GAME_DEFAULT_MS,0,9);
    playback_game_session_lost(&s);
    assert(!s.changed && !s.repairing_receiver && s.phase==GAME_PENDING);
    playback_game_queued(&s,PLAYBACK_GAME_DEFAULT_MS,1,9);
    playback_game_observe_send(&s,2,10,PLAYBACK_GAME_DEFAULT_MS,30);
    playback_game_session_lost(&s);
    assert(s.low_sent && s.repairing_receiver && s.changed);
    assert(playback_game_transport_budget_ms(&s)==PLAYBACK_GAME_TRANSPORT_BUDGET_MS);
    // Receipt arrived within two seconds across wrap; the worker polled later.
    playback_game_queued(&s,150,UINT32_MAX-400,10);
    playback_game_observe_send(&s,UINT32_MAX-399,11,150,31);
    assert(playback_game_transport_budget_ms(&s)==PLAYBACK_GAME_TRANSPORT_BUDGET_MS);
    assert(!playback_game_fresh_report(&s,31,1100,100));
    assert(!playback_game_fresh_report(&s,32,1100,UINT32_MAX-400));
    assert(!playback_game_fresh_report(&s,32,6501,100));
    assert(!playback_game_fresh_report(&s,32,1100,1600));
    bool fresh=playback_game_fresh_report(&s,32,1100,1599);
    assert(fresh && !playback_game_step(&s,true,true,true,2500,fresh,PLAYBACK_GAME_DEFAULT_MS));
    assert(!s.low_sent && !s.repairing_receiver && !s.changed && s.requested);
    assert(playback_game_transport_budget_ms(&s)==150);
    test_game_packet_timing();
    test_game_report_clock_work_budget();
    test_off_retry_rechecks_normal_buffer();
    test_profiles(); test_eld_wire_ceiling_and_received_configuration(); test_catalog_preflight();
    test_game_confirmation_and_restore(); test_game_faults_wrap_and_session_loss();
    test_normal_boot_preparation();
    puts("playback options: explicit codec/rate bounds, VBR negotiation, fresh Game Mode reports and restoration passed");
}
