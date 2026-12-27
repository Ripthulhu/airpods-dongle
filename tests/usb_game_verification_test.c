// Real Start/PCM priming/send receipt and the production Game policy block.
#define USB_GAME_VERIFICATION_TEST
#define main existing_idle_suite_main
#include "playback_idle_test.c"
#undef main

// The same 60 ms receiver target can use either sender policy.
enum { ABOVE_TARGET_ADJUSTS = !PLAYBACK_GAME_STEADY_PACING };
enum { COLD_REFILL = PLAYBACK_GAME_STEADY_PACING };

static uint8_t game_buffer_ms = PLAYBACK_GAME_DEFAULT_MS;
static uint32_t delay_revision,buffer_serial,request_count;
static uint32_t delay_arrived_ms;
static bool selected_bonded;
static bool bt_hci_selected_bond(const uint8_t peer[6]) {return selected_bonded && !memcmp(peer,selected_peer,6);}
static uint32_t requests_game,requests_150;
static uint32_t mic_prepare_serial;
static uint16_t reported_delay,buffer_last,queued_target;
static bool defer_send,admission_busy;
static unsigned admission_attempts;
static bool low_latency_flush;
static bool playback_release_pending;
static bool expect_release_close;
// The lifecycle fixture exercises the actual transport close.
static void playback_release_close(void) {
    assert(expect_release_close);expect_release_close=playback_release_pending=false;
}
static void bt_hci_airpods_flush_timeout(bool enabled) {low_latency_flush=enabled;}
static void verification_test_buffer_cancel(void) {queued_target=0;}
static bool aacp_mic_uplink_active(void) {return false;}
static uint32_t aacp_receive_buffer_serial(void) {return buffer_serial;}
static uint16_t aacp_receive_buffer_last(void) {return buffer_last;}
static void actual_send(void) {
    assert(queued_target==game_buffer_ms || queued_target==150);
    buffer_last=queued_target;++buffer_serial;queued_target=0;
    if (buffer_last==game_buffer_ms) playback_game.low_sent=true;
    playback_game_observe_send(&playback_game,now,buffer_serial,buffer_last,delay_revision);
    playback_usb_verify_sent();
}
static unsigned aacp_receive_buffer(uint16_t target) {
    assert(target==game_buffer_ms || target==150);
    ++admission_attempts;if(admission_busy || queued_target)return DONGLE_BUSY;
    ++request_count;if(target==game_buffer_ms)++requests_game;else ++requests_150;
    queued_target=target;if(!defer_send)actual_send();return DONGLE_ACCEPTED;
}
static void playback_adjust_cancel_stream(a2dp_media_sending_context_t *context,uint32_t time,uint8_t interval) {
    assert(context==&media_tracker);(void)time;(void)interval;
    playback_adjust_cancel(&playback_adjust);
}
#include "usb_game_verification.inc"

// Exercise the real Bluetooth callback before the policy poll. The callback
// can see multiple delay reports before the worker gets a turn.
static uint16_t avdtp_subevent_signaling_delay_report_get_avdtp_cid(const uint8_t *p) {return p[3]|(uint16_t)p[4]<<8;}
static uint8_t avdtp_subevent_signaling_delay_report_get_local_seid(const uint8_t *p) {return p[5];}
static uint16_t avdtp_subevent_signaling_delay_report_get_delay_100us(const uint8_t *p) {return p[6]|(uint16_t)p[7]<<8;}
#undef PB_EVENT
#define PB_EVENT(kind,a,b) ((void)0)
#include "playback_delay_report.inc"

static void reset_test(void) {
    fixture();playback_usb_verify_cancel();
    playback_adjust=(playback_adjust_t){0};
    mic_prepare_open=mic_recovery_pending=false;
    control_session=1;delay_revision=buffer_serial=request_count=requests_game=requests_150=0;
    mic_prepare_serial=0;reported_delay=UINT16_MAX;buffer_last=queued_target=0;
    defer_send=admission_busy=false;control_ready=selected_bonded=game_eligible=true;admission_attempts=0;
}
static void receive_delay(uint16_t delay) {
    uint16_t cid=media_tracker.avdtp_cid;
    uint8_t event[8]={0,6,0,(uint8_t)cid,(uint8_t)(cid>>8),media_tracker.local_seid,
                      (uint8_t)delay,(uint8_t)(delay>>8)};
    ++now;
    delay_report_received(event,sizeof(event));
}
static void fresh_report(uint16_t delay) {
    receive_delay(delay);
    production_game_poll();
}
static void relay_prepared_before_usb_start(void) {
    reset_test();a2dp_demo_timer_stop(&media_tracker);
    assert(playback_pcm_reset(&playback_pcm,7680,false));
    phone_opened=true;
    playback_game=(playback_game_t){.requested=true,.phase=GAME_PENDING};
    playback_idle_phase=PLAYBACK_SUSPENDED;
    now=0;production_game_poll();assert(!request_count && !starts);
    now=500;production_game_poll();assert(requests_game==1 && playback_game.waiting_report && !starts);
    fresh_report(920);
    assert(playback_game.phase==GAME_CONFIRMED && !playback_adjust_busy(&playback_adjust));
    assert(low_latency_flush);
    assert(starts==1 && !media_tracker.streaming);
    phone_opened=false;set_usb_streaming(true);
    accept(AVDTP_SI_START,5);
    assert(media_tracker.streaming && playback_pcm.priming==4800 && !playback_pcm_warm());
}
static void prime_with_real_packet_receipts(void) {
    int16_t pcm[960];const uint32_t before=request_count;
    for(unsigned block=0;block<10;++block) {
        now+=10;assert(playback_pcm_read(&playback_pcm,pcm,480)==0);
        if(block%2==1)playback_media_sent();
        production_game_poll();
        assert(playback_pcm_warm()==(block==9));
        if(block<9)assert(request_count==before);
    }
}
static void claim_game_fixture(bool requested) {
    reset_test();a2dp_demo_timer_stop(&media_tracker);
    audio_owned=false;claim_known=claim_pending=true;claim_stage=3;
    set_usb_streaming(true);
    playback_game=(playback_game_t){.requested=requested,.phase=requested?GAME_PENDING:GAME_OFF};
    production_game_poll();
    assert_control_only(1);
    assert(playback_claim.active && playback_idle_phase==PLAYBACK_STARTING && !request_count);
}
#if PLAYBACK_GAME_STEADY_PACING
static void finish_return_refill(unsigned gain_ms);
#endif
static void claimed_start_proves_buffer_only_after_media(void) {
    for(unsigned game=0;game<2;++game)for(unsigned owner_before_ack=0;owner_before_ack<2;++owner_before_ack) {
        claim_game_fixture(game!=0);
        if(owner_before_ack) {
            audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        }
        // Ownership can arrive before the Start ACK. Neither ordering authorizes
        // receiver-buffer commands while this control-only attempt is pending.
        now+=600;production_game_poll();assert_control_only(1);assert(!request_count);
        accept(AVDTP_SI_START,5);
        assert(playback_idle_phase==PLAYBACK_CLAIMING);
        if(!owner_before_ack) {
            ++now;production_game_poll();assert_control_only(1);assert(!request_count);
            audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        }
        ++now;production_game_poll();
        assert(starts==1 && resets==1 && media_tracker.streaming && !playback_claim.active);
        assert(!request_count && !playback_game.waiting_report && !playback_game.failed);
        assert(playback_pcm.priming==4800 && !playback_pcm_warm());
        production_game_poll();assert(!request_count); // A timer alone is not RTP progress.
        prime_with_real_packet_receipts();
        if(game && !COLD_REFILL) {
            assert(!request_count);now+=500;production_game_poll();
            assert(requests_game==1 && !requests_150);
        } else assert(requests_150==1 && !requests_game);
        assert(playback_game.waiting_report && !playback_game.failed);
        uint32_t sent=playback_game.sent_since;
        fresh_report(0); // The pre-media zero report never confirms or renews a command.
        assert(playback_game.waiting_report && playback_game.sent_since==sent);
#if PLAYBACK_GAME_STEADY_PACING
        if (game) {
            // USB was already feeding the first PC connection. The old 30 ms
            // shortcut turned this 11 ms estimate into only 432 frames of refill.
            assert(buffer_last==150 && !low_latency_flush);
            fresh_report(110);
            finish_return_refill(139);
            assert(!low_latency_flush && requests_game==1 && requests_150==1);
        }
#endif
        fresh_report(game?1570:1500);
        assert(!playback_game.waiting_report && !playback_game.failed && !playback_game.restore_failed);
        if(game) {
            assert(playback_adjust.pending == ABOVE_TARGET_ADJUSTS);
            if (playback_adjust.pending) {
                playback_adjust_start(&playback_adjust,now);now+=1000;
                playback_adjust_sent(&playback_adjust,43200,now,true);
                production_game_poll();
            }
            assert(playback_game.phase==GAME_CONFIRMED);
        } else assert(playback_game.phase==GAME_OFF && !playback_game.changed);
        assert(request_count==1u+(game && COLD_REFILL) && starts==1 && !suspends && !closes);
    }
}
static void claiming_defers_old_restoration_without_faking_receipt(void) {
    const uint16_t targets[] = {game_buffer_ms, 150};
    for (unsigned index = 0; index < sizeof(targets) / sizeof(targets[0]); ++index) {
        uint16_t target = targets[index];
        claim_game_fixture(false);
        // Real ownership loss clears this debt. Seed it explicitly to ensure
        // the existing urgent restoration path cannot bypass control-Start.
        playback_game=(playback_game_t){.changed=true,.target=(uint16_t)target,.phase=GAME_RESTORING};
        audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        now+=600;production_game_poll();assert_control_only(1);assert(!request_count);
        accept(AVDTP_SI_START,5);production_game_poll();
        assert(media_tracker.streaming && !playback_claim.active && starts==1 && !request_count);
        assert(playback_game.changed && !playback_game.waiting_report);
        // Once the normal pipeline is started, ordinary urgent restoration is
        // unchanged; it still requires a real fresh report to clear the debt.
        production_game_poll();assert(requests_150==1 && playback_game.waiting_report);
        fresh_report(0);assert(playback_game.changed && playback_game.waiting_report);
        fresh_report(1500);assert(!playback_game.changed && playback_game.phase==GAME_OFF);
    }
}
static void post_prime_verification_uses_fresh_send_and_report(void) {
    relay_prepared_before_usb_start();defer_send=true;
    prime_with_real_packet_receipts();
    assert(requests_game==2 && !requests_150 && playback_game.waiting_tx);
    assert(low_latency_flush);
    assert(!playback_adjust_busy(&playback_adjust));
    fresh_report(600); // This report predates the deferred command's real send.
    assert(playback_game.waiting_tx && !playback_adjust_busy(&playback_adjust));
    actual_send();production_game_poll();
    assert(playback_game.waiting_report && !playback_adjust_busy(&playback_adjust));
    fresh_report(920);
    if (ABOVE_TARGET_ADJUSTS) {
        assert(playback_adjust.pending && playback_adjust.interval==11 && playback_adjust.goal_frames==22u*48u);
    } else {
        assert(!playback_adjust_busy(&playback_adjust) && playback_game.phase==GAME_CONFIRMED);
    }
    assert(!playback_game.waiting_tx && !playback_game.waiting_report);
    for(unsigned i=0;i<100;++i){now+=10;production_game_poll();}
    assert(requests_game==2); // One verification, never a periodic re-tune loop.
    // The separate timing suite drives the real packet worker. Here finish the
    // production adjustment accounting so the token reaches confirmed, not canceled.
    if (playback_adjust.pending) {
        playback_adjust_start(&playback_adjust,now);now+=1000;
        playback_adjust_sent(&playback_adjust,43200,now,true);
    }
    assert(!playback_adjust_busy(&playback_adjust));
    production_game_poll();production_game_poll();
    set_usb_streaming(false);production_game_poll();set_usb_streaming(true);production_game_poll();
    assert(requests_game==2); // A completed token is not rearmed by a warm USB pause.
}
static void manual_live_on_already_uses_live_adjustment(void) {
    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);
    production_game_poll();now+=500;production_game_poll();assert(requests_game==1);
    fresh_report(920);assert(playback_adjust.pending == ABOVE_TARGET_ADJUSTS);
    for(unsigned i=0;i<100;++i){now+=10;production_game_poll();}
    assert(requests_game==1 && !requests_150);
}
static void confirm_cold_preparation(void) {
    assert(!requests_game && requests_150==COLD_REFILL);
    if (!COLD_REFILL) return;
    assert(playback_game.repairing_receiver && playback_game.waiting_report);
    fresh_report(1500);
    assert(!playback_game.repairing_receiver && !low_latency_flush);
    production_game_poll();
}
static void automatic_return_defers_only_a_slow_owned_refill(void) {
    for (unsigned automatic=0;automatic<2;++automatic) {
        claim_game_fixture(true);
        accept(AVDTP_SI_START,5);
        audio_owned=true;claim_pending=false;
        if (automatic) dongle_playback_handoff_returned();
        dongle_playback_ownership_changed(true);production_game_poll();
        prime_with_real_packet_receipts();confirm_cold_preparation();
        now+=500;production_game_poll();
        assert(requests_game==1 && playback_game.waiting_report);
        unsigned deficit = ABOVE_TARGET_ADJUSTS ? 26u : 12u;
        fresh_report((game_buffer_ms-deficit)*10u);
        assert(playback_adjust.pending && playback_adjust.interval==9 &&
               playback_adjust.goal_frames==(deficit-10u)*48u && playback_adjust.automatic_refill==(automatic!=0));
        playback_adjust_start(&playback_adjust,now);
        for (unsigned n=0;n<45 && playback_adjust.running;++n) {
            now+=10;playback_adjust_sent(&playback_adjust,480,now,true);
        }
        if (!automatic) {assert(playback_adjust.running && !playback_adjust.deferred);continue;}
        assert(playback_adjust.deferred && !playback_adjust.failed && !playback_adjust.running);
        production_game_poll();now+=11000;production_game_poll();
        assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush && requests_game==1 && requests_150==COLD_REFILL);
        assert(playback_game.handoff==GAME_HANDOFF_NONE && !playback_adjust_busy(&playback_adjust));
    }
}
static void missing_handoff_receipt_rebases_once(void) {
    enum { SUCCESS, NO_NORMAL_REPORT, OWNER_LOST, NO_GAME_REPORT, TOGGLED_OFF, NO_SEND,
           BUSY_GAME_QUEUE };
    for (unsigned outcome=SUCCESS;outcome<=BUSY_GAME_QUEUE;++outcome) {
        claim_game_fixture(true);accept(AVDTP_SI_START,5);
        audio_owned=true;claim_pending=false;dongle_playback_handoff_returned();
        dongle_playback_ownership_changed(true);production_game_poll();
        fresh_report(1500); // Prior owner's delay, before the first warm packet.
        prime_with_real_packet_receipts();confirm_cold_preparation();
        const unsigned normal=requests_150;
        if (outcome==NO_SEND) defer_send=true;
        now+=500;production_game_poll();
        assert(requests_game==1 && !low_latency_flush);
        now+=2000;production_game_poll();
        assert(requests_150==normal+1 && requests_game==1 && !low_latency_flush);
        if (outcome==NO_SEND) {assert(playback_game.failed);continue;}
        assert(!playback_game.failed && playback_game.waiting_report);
        if (outcome==NO_NORMAL_REPORT) {
            now+=2000;production_game_poll();
            assert(!playback_game.failed && requests_150==normal+2 && playback_game.waiting_report);
            now+=2000;production_game_poll();
            assert(playback_game.failed && playback_game.restore_failed && requests_game==1);
            assert(requests_150==normal+2);
            continue;
        }
        if (outcome==OWNER_LOST) {
            audio_owned=false;dongle_playback_ownership_changed(false);fresh_report(1500);
            assert(requests_game==1 && !low_latency_flush && playback_game.handoff==GAME_HANDOFF_NONE);
            continue;
        }
        if (outcome==TOGGLED_OFF) {
            playback_game_request(&playback_game,false);fresh_report(1500);
            assert(requests_game==1 && playback_game.phase==GAME_OFF && !low_latency_flush);
            continue;
        }
        fresh_report(0);assert(requests_game==1 && !low_latency_flush);
        if (outcome==BUSY_GAME_QUEUE) admission_busy=true;
        fresh_report(1500); // A valid new receipt can carry the same numeric delay.
        if (outcome==BUSY_GAME_QUEUE) {
            assert(requests_game==1 && !playback_game.failed);
            now+=2000;production_game_poll();assert(playback_game.failed);
            admission_busy=false;now+=100;production_game_poll();
            assert(requests_game==1 && !low_latency_flush);
            continue;
        }
        assert(requests_game==2 && requests_150==normal+1 && playback_game.waiting_report);
        assert(!playback_adjust_busy(&playback_adjust) && !low_latency_flush);
        if (outcome==NO_GAME_REPORT) {
            now+=2000;production_game_poll();
            assert(playback_game.failed && requests_game==2 && requests_150==normal+2);
            fresh_report(1500);now+=10000;production_game_poll();
            assert(requests_game==2 && playback_game.phase==GAME_FAILED && !low_latency_flush);
            continue;
        }
        fresh_report(600);assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
        assert(starts==1 && !suspends && !closes);
    }
}
static void automatic_handoff_survives_old_low_target_repair(void) {
    for (unsigned late_receipt=0;late_receipt<2;++late_receipt) {
        reset_test();set_usb_streaming(true);reconnect_automatic=true;
        playback_game_request(&playback_game,true);
        production_game_poll();now+=500;production_game_poll();fresh_report(game_buffer_ms*10);
        assert(low_latency_flush && playback_game.low_sent);
        audio_owned=false;dongle_playback_ownership_changed(false);
        assert(playback_game.repairing_receiver && suspends==1);
        accept(AVDTP_SI_SUSPEND,5);production_game_poll();assert(!low_latency_flush);
        claim_known=claim_pending=true;claim_stage=3;claim_since=now;++claim_revision;
        production_game_poll();assert(starts==1 && playback_claim.active);
        accept(AVDTP_SI_START,5);assert(!media_tracker.streaming && !requests_150);
        audio_owned=true;claim_pending=false;dongle_playback_handoff_returned();
        dongle_playback_ownership_changed(true);production_game_poll();
        assert(media_tracker.streaming && !requests_150);
        prime_with_real_packet_receipts();assert(requests_150==1);
        fresh_report(1500);production_game_poll();now+=500;production_game_poll();
        assert(requests_game==2 && !low_latency_flush);
        if (late_receipt) {
            fresh_report(0);now+=2000;production_game_poll();
            assert(!playback_game.failed && requests_150==2);
            fresh_report(1500);assert(requests_game==3 && !low_latency_flush);
        }
        fresh_report((game_buffer_ms-12u)*10u);
        assert(playback_adjust.pending && playback_adjust.interval==9 && playback_adjust.automatic_refill);
        playback_adjust_start(&playback_adjust,now);
        for (unsigned i=0;i<45 && playback_adjust.running;++i) {
            now+=10;playback_adjust_sent(&playback_adjust,480,now,true);
        }
        production_game_poll();
        assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush && playback_game.handoff==GAME_HANDOFF_NONE);
        assert(starts==1 && suspends==1 && !closes);
    }
}
static void automatic_handoff_off_confirms_normal_on_the_returning_stream(void) {
    for (unsigned grant_first=0;grant_first<2;++grant_first) {
        reset_test();set_usb_streaming(true);reconnect_automatic=true;
        production_game_poll();fresh_report(1500);
        assert(requests_150==1 && playback_game.phase==GAME_OFF);
        audio_owned=false;dongle_playback_ownership_changed(false);
        accept(AVDTP_SI_SUSPEND,5);production_game_poll();
        claim_known=claim_pending=true;claim_stage=3;claim_since=now;++claim_revision;
        if (!grant_first) {
            production_game_poll();accept(AVDTP_SI_START,5);
            assert(starts==1 && !media_tracker.streaming);
        }
        audio_owned=true;claim_pending=false;dongle_playback_handoff_returned();
        dongle_playback_ownership_changed(true);production_game_poll();
        assert(starts==1 && requests_150==1);
        if (grant_first) accept(AVDTP_SI_START,5);
        assert(media_tracker.streaming);
        fresh_report(1500); // Last phone report cannot prove the normal target on the PC.
        prime_with_real_packet_receipts();
        assert(requests_150==2 && !requests_game && playback_game.waiting_report);
        fresh_report(0);assert(playback_game.waiting_report);
        fresh_report(1500);now+=3000;production_game_poll();
        assert(requests_150==2 && !requests_game && playback_game.phase==GAME_OFF &&
            !playback_game.changed && playback_game.handoff==GAME_HANDOFF_NONE);
        assert(starts==1 && suspends==1 && !closes);
    }
}
static void interrupted_handoff_refill_requires_post_restart_proof(void) {
    enum { VALID, MISSING_REPORT, OWNER_CHANGED, CHANNEL_CHANGED, BUSY_QUEUE };
    for (unsigned outcome=VALID;outcome<=BUSY_QUEUE;++outcome) {
        reset_test();a2dp_demo_timer_stop(&media_tracker);
        assert(playback_pcm_reset(&playback_pcm,7680,false));set_usb_streaming(true);
        // State left by a real USB overrun during a verified handoff refill.
        playback_game=(playback_game_t){.requested=true,.changed=true,.target=game_buffer_ms,
            .phase=GAME_PENDING,.handoff=GAME_HANDOFF_VERIFY_RESTART};
        playback_idle_phase=PLAYBACK_SUSPENDED;production_game_poll();
        assert(starts==1 && !request_count && playback_game.phase==GAME_PENDING && !low_latency_flush);
        accept(AVDTP_SI_START,5);fresh_report(250);
        assert(usb_game_verification.needed && !request_count && !low_latency_flush);
        if (outcome==CHANNEL_CHANGED) {
            ++media_tracker.avdtp_cid;production_game_poll();
            assert(!requests_game && !low_latency_flush && playback_game.failed);
            continue;
        }
        if (outcome==OWNER_CHANGED) {
            audio_owned=false;dongle_playback_ownership_changed(false);fresh_report(600);
            assert(!request_count && !low_latency_flush && playback_game.handoff==GAME_HANDOFF_NONE);
            continue;
        }
        if (outcome==BUSY_QUEUE) admission_busy=true;
        prime_with_real_packet_receipts();
        if (outcome==BUSY_QUEUE) {
            now+=2000;production_game_poll();
            assert(!requests_game && playback_game.failed && !low_latency_flush);continue;
        }
        assert(requests_game==1 && playback_game.waiting_report && !low_latency_flush);
        if (outcome==MISSING_REPORT) {
            now+=2000;production_game_poll();assert(playback_game.failed && requests_150==1);
            fresh_report(1500);assert(!low_latency_flush && playback_game.phase==GAME_FAILED);continue;
        }
        fresh_report(0);assert(playback_game.waiting_report && !low_latency_flush);
        fresh_report(600);assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
        assert(starts==1 && !suspends && !closes && requests_game==1 && !requests_150);
    }
}
static void enabling_while_start_is_pending_waits_for_live_audio(void) {
    reset_test();a2dp_demo_timer_stop(&media_tracker);
    assert(playback_pcm_reset(&playback_pcm,7680,false));set_usb_streaming(true);
    playback_idle_phase=PLAYBACK_SUSPENDED;production_game_poll();
    assert(!starts && requests_150==1 && !requests_game && playback_game.waiting_report);
    fresh_report(1500);
    assert(starts==1 && playback_idle_phase==PLAYBACK_STARTING);
    // Default OFF admitted Start first; the user explicitly enables ON before its ACK.
    playback_game_request(&playback_game,true);now=500;production_game_poll();
    assert(!requests_game && !playback_game.waiting_report && !media_tracker.streaming);
    accept(AVDTP_SI_START,5);assert(playback_pcm.priming==4800);
    fresh_report(920);assert(!playback_adjust_busy(&playback_adjust));
    prime_with_real_packet_receipts();assert(!requests_game);
    now+=500;production_game_poll();assert(requests_game==1 && playback_game.waiting_report);
    fresh_report(920);assert(playback_adjust.pending == ABOVE_TARGET_ADJUSTS);
}
static void usb_game_start_and_retained_resume(void) {
    reset_test();a2dp_demo_timer_stop(&media_tracker);set_usb_streaming(true);
    playback_game_request(&playback_game,true);playback_idle_phase=PLAYBACK_SUSPENDED;
    for (unsigned cycle=1;cycle<=2;++cycle) {
        production_game_poll();
        assert(starts==cycle && !media_tracker.streaming && !low_latency_flush);
        now+=800;fresh_report(150);assert(requests_game==cycle-1);
        accept(AVDTP_SI_START,5);production_game_poll();assert(!usb_game_verification.needed);
        prime_with_real_packet_receipts();
        if (cycle==2 || COLD_REFILL) {
            assert(requests_150==cycle-1+COLD_REFILL && playback_game.repairing_receiver && playback_game.waiting_report);
            fresh_report(0);assert(playback_game.waiting_report);
            fresh_report(1500);assert(!playback_game.repairing_receiver);
            production_game_poll();
        } else assert(!requests_150);
        now+=499;production_game_poll();assert(requests_game==cycle-1);
        ++now;production_game_poll();assert(requests_game==cycle && playback_game.waiting_report);
        fresh_report(0);assert(!low_latency_flush && playback_game.waiting_report);
        fresh_report(game_buffer_ms*10);assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED);
        // Retaining the running AVDTP stream across a brief player pause keeps its receipt.
        set_usb_streaming(false);production_game_poll();set_usb_streaming(true);production_game_poll();
        now+=600;production_game_poll();assert(requests_game==cycle && requests_150==cycle-1+COLD_REFILL && low_latency_flush);
        if (cycle==1) {
            set_usb_streaming(false);production_game_poll();now+=1000;production_game_poll();
            assert(suspends==1 && playback_idle_phase==PLAYBACK_SUSPENDING);
            accept(AVDTP_SI_SUSPEND,5);production_game_poll();
            assert(!low_latency_flush && playback_game.repairing_receiver && requests_150==COLD_REFILL);
            now+=4000;production_game_poll();assert(request_count==1+COLD_REFILL);
            set_usb_streaming(true);
        }
    }
}
static void superseded_buffer_writes_leave_the_control_queue(void) {
    for (unsigned timeout=0;timeout<2;++timeout) {
        reset_test();set_usb_streaming(true);
        playback_game_request(&playback_game,true);production_game_poll();
        defer_send=true;now+=500;production_game_poll();
        assert(queued_target==game_buffer_ms && !playback_game.low_sent);
        if (timeout) now+=2000;
        else playback_game_request(&playback_game,false);
        production_game_poll();
        // The real AACP transport only accepts one pending buffer command.
        assert(queued_target==150 && requests_150==1 && playback_game.waiting_tx);
        assert(!playback_game.low_sent && playback_game.failed==timeout);
        if (timeout) {
            now+=2000;production_game_poll();
            assert(!queued_target && playback_game.restore_failed);
        } else {
            accept(AVDTP_SI_SUSPEND,5);
            assert(!queued_target && !playback_game.waiting_tx);
            fresh_report(250);
            assert(!playback_adjust_busy(&playback_adjust) && !playback_game.low_sent);
        }
    }
}
static void quick_reenable_usb_restore(void) {
    reset_test();set_usb_streaming(true);
    assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED);
    production_game_poll();now+=500;production_game_poll();
    assert(playback_game.waiting_report && requests_game==1 && usb_game_verification.queued);
    // Both commands can arrive between polls. Off cancelled the first reply.
    assert(dongle_playback_game_mode(false)==DONGLE_ACCEPTED);
    assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED);
    fresh_report(game_buffer_ms*10u);
    assert(requests_150==1 && buffer_last==150 && playback_game.waiting_report && !low_latency_flush);
}
static void quick_reenable_replaces_cancelled_usb_receipt(void) {
    quick_reenable_usb_restore();
    fresh_report(1500);now+=500;production_game_poll();
    assert(requests_game==2 && buffer_last==game_buffer_ms && playback_game.waiting_report);
    fresh_report(game_buffer_ms*10u);
    assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
    assert(!starts && !suspends && !closes);

    quick_reenable_usb_restore();
    receive_delay(390);set_usb_streaming(false);set_usb_streaming(true);
    production_game_poll();
    assert(playback_game.report_retired && playback_game.waiting_report);
    assert(!playback_adjust_busy(&playback_adjust) && requests_game==1 && !low_latency_flush);

    quick_reenable_usb_restore();
    fresh_report(0);now=playback_game.sent_since+2000;production_game_poll();
    assert(requests_150==2 && playback_game.restore_check.retried && !playback_game.failed);
    fresh_report(1500);now+=500;production_game_poll();
    assert(requests_game==2 && playback_game.waiting_report && !low_latency_flush);
}
static void enable_before_initial_usb_report_waits_for_refill(void) {
    reset_test();set_usb_streaming(true);playback_media_sent();production_game_poll();
    assert(requests_150==1 && playback_game.waiting_report);
    assert(dongle_playback_game_mode(true)==DONGLE_ACCEPTED);
    fresh_report(390);
    assert(playback_adjust.pending && playback_adjust.goal_frames==111u*48u);
    playback_adjust_start(&playback_adjust,now);
    // At 10 ms per packet the normal background refill would defer without gaining reserve.
    for (unsigned n=0;n<34+111;++n) {
        now+=n<34 ? 10 : 9;
        playback_adjust_sent(&playback_adjust,480,now,true);production_game_poll();
        assert(!requests_game && !playback_adjust.deferred && !playback_game.failed);
    }
    assert(!playback_adjust_busy(&playback_adjust));
    now+=499;production_game_poll();assert(!requests_game);
    ++now;production_game_poll();assert(requests_game==1 && playback_game.waiting_report);
}
static void usb_suspension_retires_only_the_old_receipt(void) {
    for (unsigned sent=0;sent<2;++sent) {
        reset_test();set_usb_streaming(true);
        playback_game_request(&playback_game,true);production_game_poll();
        defer_send=!sent;now+=500;production_game_poll();
        assert(requests_game==1 && playback_game.waiting_tx==!sent && playback_game.waiting_report==sent);
        accept(AVDTP_SI_SUSPEND,6);assert(playback_game.changed);
        // A send stall can stop the local timer before the actual Suspend is accepted.
        if (sent) playback_transport_recover(&media_tracker);
        accept(AVDTP_SI_SUSPEND,5);
        assert(!queued_target && !playback_game.waiting_tx && !playback_game.waiting_report);
        assert(playback_game.repairing_receiver==sent && !playback_game.low_latency_confirmed);
        fresh_report(600);assert(!low_latency_flush && requests_game==1 && !requests_150);
    }
}
static void start_game_usb(void) {
    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);production_game_poll();
    now+=500;production_game_poll();fresh_report(game_buffer_ms*10);
    assert(low_latency_flush && playback_game.low_sent);
}
enum { RETURN_GAME, REOPEN_GAME, RETURN_OFF, LIVE_OFF };
static void usb_restore_fixture(unsigned path) {
    if (path==RETURN_OFF) {
        reset_test();set_usb_streaming(true);production_game_poll();fresh_report(1500);
    } else start_game_usb();
    playback_media_sent();
    if (path==LIVE_OFF) {
        playback_game_request(&playback_game,false);production_game_poll();
    } else {
        if (path==REOPEN_GAME) {
            set_usb_streaming(false);production_game_poll();now+=1000;production_game_poll();
        } else {
            reconnect_automatic=true;audio_owned=false;dongle_playback_ownership_changed(false);
        }
        assert(suspends==1);accept(AVDTP_SI_SUSPEND,5);production_game_poll();
        now+=30000;
        if (path==REOPEN_GAME) {
            production_game_poll();set_usb_streaming(true);production_game_poll();
            assert(starts==1);accept(AVDTP_SI_START,5);
        } else {
            claim_known=claim_pending=true;claim_stage=3;claim_since=now;++claim_revision;
            production_game_poll();assert(starts==1 && playback_claim.active);
            accept(AVDTP_SI_START,5);assert(!media_tracker.streaming);
            audio_owned=true;claim_pending=false;dongle_playback_handoff_returned();
            dongle_playback_ownership_changed(true);
        }
        production_game_poll();prime_with_real_packet_receipts();
    }
    assert(requests_150==(path==RETURN_OFF ? 2u : 1u) && playback_game.waiting_report);
    assert(media_tracker.streaming && !low_latency_flush && playback_game.target==150);
}
static void batched_receiver_reports(void) {
    // Both callbacks can run before one playback poll. Keep raw telemetry
    // current, but do not discard a valid receipt for a placeholder.
    const uint16_t trailing[]={0,UINT16_MAX,6501,1100};
    for (unsigned i=0;i<sizeof(trailing)/sizeof(*trailing);++i) {
        usb_restore_fixture(LIVE_OFF);
        playback_restore_check_t c=playback_game.restore_check;
        output_continuity=(playback_continuity_t){.armed=true,.session=c.session,.generation=c.encoder_epoch};
        receive_delay(390);receive_delay(trailing[i]);production_game_poll();
        assert(reported_delay==trailing[i] && requests_150==1 && !playback_game.waiting_report);
        assert(!playback_game.restore_zero_reports && !playback_game.low_sent);
        assert(playback_adjust.pending && playback_adjust.interval==9);
        assert(playback_adjust.goal_frames==(trailing[i]==1100?40u:111u)*48u);
    }

    // The arrival time counts even if the worker polls after the deadline.
    // A changed estimate at 2,000 ms cannot start a drain or a refill.
    for(unsigned timely=0;timely<2;++timely) {
        usb_restore_fixture(LIVE_OFF);
        now=playback_game.sent_since+1998;
        if(timely)receive_delay(1600);
        now=playback_game.sent_since+1999;
        receive_delay(1100);receive_delay(UINT16_MAX);now+=250;
        production_game_poll();
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.restore_failed);
        assert(requests_150==(timely?1u:2u) && playback_game.waiting_report==!timely);
        if(!timely){
            // A recheck has its own receipt and deadline. Late positives
            // cannot reverse a failure or change the source clock.
            now=playback_game.sent_since+1999;fresh_report(390);fresh_report(1100);
            assert(playback_game.restore_failed && playback_game.low_sent && !playback_adjust_busy(&playback_adjust));
        }
    }
    usb_restore_fixture(REOPEN_GAME);
    receive_delay(390);receive_delay(UINT16_MAX);++usb_mic_generation;production_game_poll();
    assert(playback_game.waiting_report && playback_game.low_sent && !playback_adjust_busy(&playback_adjust));

    // An old normal write (with or without a reply) cannot prepare a new
    // microphone. The new write gets its own serial, receipt and deadline.
    enum { MISSING, REPLIED, RECHECK_QUEUED };
    for(unsigned state=MISSING;state<=RECHECK_QUEUED;++state) {
        usb_restore_fixture(LIVE_OFF);
        defer_send=true;
        if(state==REPLIED)receive_delay(390);
        if(state==RECHECK_QUEUED) {
            now+=2000;production_game_poll();
            assert(queued_target==150 && playback_game.waiting_tx && playback_game.restore_check.retried);
        }
        unsigned writes=requests_150;
        ++usb_mic_generation;mic_requested=mic_prepare_open=true;mic_prepare_serial=buffer_serial;
        production_game_poll();
        assert(requests_150==writes+1 && queued_target==150 && playback_game.waiting_tx);
        fresh_report(1500);assert(playback_game.waiting_tx && buffer_serial==mic_prepare_serial);
        actual_send();production_game_poll();
        assert(playback_game.waiting_report && buffer_serial!=mic_prepare_serial);
        fresh_report(1500);now+=2000;production_game_poll();
        assert(requests_150==writes+1 && !playback_game.changed && !playback_game.restore_failed);
    }

    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);production_game_poll();now+=500;production_game_poll();
    receive_delay(game_buffer_ms*10u);receive_delay(UINT16_MAX);production_game_poll();
    assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED && !playback_adjust_busy(&playback_adjust));
    playback_game_request(&playback_game,false);production_game_poll();fresh_report(0);
    assert(playback_game.waiting_report && playback_game.low_sent && playback_game.restore_zero_reports==1);
}
static void usb_restore_has_one_recheck(void) {
    for (unsigned path=RETURN_GAME;path<=LIVE_OFF;++path) {
        for (unsigned zeros=0;zeros<4;++zeros) {
            usb_restore_fixture(path);
            unsigned before=request_count,count=0;
            // Stale and duplicate reports must never manufacture two observations.
            reported_delay=0;++delay_revision;delay_arrived_ms=now-1;production_game_poll();
            assert(!playback_game.restore_zero_reports);
            for (unsigned write=0;write<2;++write) {
                uint32_t sent=playback_game.sent_since;
                if (zeros&(1u<<write)) {fresh_report(0);fresh_report(0);++count;}
                for (unsigned i=1;i<200;++i) {
                    now=sent+i*10;playback_media_sent();production_game_poll();
                }
                assert(request_count==before+write && playback_game.sent_since==sent);
                assert(playback_game.waiting_report && playback_game.restore_zero_reports==count);
                now=sent+2000;playback_media_sent();production_game_poll();
                assert(request_count==before+1 && buffer_last==150 && !low_latency_flush);
                assert(playback_game.restore_failed==(write==1));
            }
            for (unsigned i=0;i<3500;++i) {now+=10;playback_media_sent();production_game_poll();}
            assert(request_count==before+1 && playback_game.phase==GAME_FAILED);
            assert(playback_game.restore_zero_reports==count && !playback_game.zero_restart_used);
            assert(playback_game.requested==(path<=REOPEN_GAME) && !playback_adjust_busy(&playback_adjust));
            assert(starts==(path!=LIVE_OFF) && suspends==starts && !closes);
            fresh_report(UINT16_MAX);fresh_report(6501);
            assert(playback_game.restore_zero_reports==count);
            fresh_report(390);
            assert(!playback_game.restore_zero_reports && playback_game.restore_failed);
            assert(request_count==before+1 && !low_latency_flush);
        }
    }
}
#if PLAYBACK_GAME_STEADY_PACING
static void finish_return_refill(unsigned gain_ms) {
    unsigned before=request_count;
    assert(playback_adjust.pending && playback_adjust.interval==9 && playback_adjust.target==150);
    assert(!playback_adjust.automatic_refill && playback_adjust.goal_frames==gain_ms*48u);
    playback_adjust_start(&playback_adjust,now);
    for (unsigned i=0;i<gain_ms;++i) {
        assert(playback_adjust.running && !low_latency_flush);
        now+=9;playback_adjust_sent(&playback_adjust,480,now,true);production_game_poll();
    }
    assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
    now+=499;production_game_poll();
    assert(request_count==before);
    ++now;production_game_poll();
    assert(request_count==before+1 && playback_game.target==game_buffer_ms && playback_game.waiting_report);
}
static void assert_off_profile(uint8_t phase) {
    uint8_t profile[DONGLE_AUDIO_PROFILE_SIZE];
    assert(dongle_playback_status(profile,sizeof(profile))==sizeof(profile));
    assert(!profile[DONGLE_AUDIO_PROFILE_OFFSET_GAME_MODE_REQUESTED]);
    assert(profile[DONGLE_AUDIO_PROFILE_OFFSET_GAME_MODE_STATE]==phase);
}
static void cold_game_start_keeps_the_current_usb_scope(void) {
    enum { LATE_MODEL, BUSY_THEN_MIC, OWNER_LOST, REOPEN_BEFORE_REPORT,
           PAUSE_DURING_REFILL, ZERO_RECHECK, OFF_DURING_REFILL, OFF_DURING_SLOW_REFILL };
    for (unsigned scenario=LATE_MODEL;scenario<=OFF_DURING_SLOW_REFILL;++scenario) {
        claim_game_fixture(true);accept(AVDTP_SI_START,5);
        audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        production_game_poll();
        if (scenario==LATE_MODEL) game_eligible=false;
        if (scenario==BUSY_THEN_MIC) admission_busy=true;
        defer_send=true;
        prime_with_real_packet_receipts();
        if (scenario==LATE_MODEL) {
            assert(!request_count);
            game_eligible=true;production_game_poll();
        }
        if (scenario==BUSY_THEN_MIC) {
            assert(!request_count && admission_attempts);
            admission_busy=false;mic_requested=mic_prepare_open=true;
            production_game_poll();
            assert(queued_target==150 && !playback_game.repairing_receiver);
            actual_send();fresh_report(110);
            assert(!playback_adjust_busy(&playback_adjust) && !requests_game);
            continue;
        }
        assert(queued_target==150 && !requests_game && !low_latency_flush);
        fresh_report(110); // Earlier than the actual write.
        assert(playback_game.waiting_tx && !playback_adjust_busy(&playback_adjust));
        actual_send();defer_send=false;production_game_poll();
        if (scenario==OWNER_LOST) {
            audio_owned=false;dongle_playback_ownership_changed(false);
            fresh_report(110);now+=600;production_game_poll();
            assert(!playback_adjust_busy(&playback_adjust) && !requests_game);
            continue;
        }
        if (scenario==REOPEN_BEFORE_REPORT) {
            set_usb_streaming(false);set_usb_streaming(true);
            fresh_report(110);production_game_poll();
            assert(!playback_adjust_busy(&playback_adjust) && requests_150==2);
        }
        if (scenario==ZERO_RECHECK) {
            fresh_report(0);now=playback_game.sent_since+2000;production_game_poll();
            assert(requests_150==2 && !requests_game && playback_game.restore_check.retried);
        }
        fresh_report(110);
        assert(playback_adjust.goal_frames==139u*48u);
        if (scenario==OFF_DURING_REFILL || scenario==OFF_DURING_SLOW_REFILL) {
            bool slow=scenario==OFF_DURING_SLOW_REFILL;
            if (slow) playback_adjust_start(&playback_adjust,now);
            assert(dongle_playback_game_mode(false)==DONGLE_ACCEPTED);
            assert_off_profile(GAME_RESTORING); // Feature 4 replies before the next poll.
            production_game_poll();
            assert_off_profile(GAME_RESTORING);
            if (!slow) playback_adjust_start(&playback_adjust,now);
            for (unsigned i=0;i<139 && playback_adjust.running;++i) {
                now+=slow ? 12 : 9;
                playback_adjust_sent(&playback_adjust,480,now,true);
                production_game_poll();
            }
            assert(!playback_adjust_busy(&playback_adjust));
            assert_off_profile(slow ? GAME_FAILED : GAME_OFF);
            now+=600;production_game_poll();
            assert(!requests_game && requests_150==1);
            assert_off_profile(slow ? GAME_FAILED : GAME_OFF);
            continue;
        }
        if (scenario==PAUSE_DURING_REFILL) {
            playback_adjust_start(&playback_adjust,now);
            set_usb_streaming(false);production_game_poll();
            now+=200;set_usb_streaming(true);production_game_poll();
            assert(!suspends && !playback_adjust_busy(&playback_adjust));
            assert(requests_150==2 && !requests_game && playback_game.waiting_report);
            fresh_report(110);
        }
        finish_return_refill(139);
        fresh_report(1570);
        assert(low_latency_flush && requests_game==1 && !suspends && !closes);
    }
}
static void usb_reopen_between_polls_cancels_refill(void) {
    for (unsigned game=15; game<=60; game*=2) {
        game_buffer_ms=game;
        claim_game_fixture(true);
        accept(AVDTP_SI_START,5);
        audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        production_game_poll();prime_with_real_packet_receipts();
        fresh_report(110);
        assert(playback_adjust.goal_frames==139u*48u);
        playback_adjust_start(&playback_adjust,now);
        now+=9;playback_adjust_sent(&playback_adjust,480,now,true);
        production_game_poll();
        uint32_t previous=usb_playback_revision;
        set_usb_streaming(false);
        ++now;set_usb_streaming(true);
        assert(usb_playback_revision!=previous);
        production_game_poll();
        assert(!playback_adjust_busy(&playback_adjust));
        assert(requests_150==2 && !requests_game && playback_game.waiting_report);
    }
}
static void usb_reopen_retires_each_adjustment_once(void) {
    enum { NORMAL, OFF, LOW };
    for (unsigned kind=NORMAL;kind<=LOW;++kind) for (unsigned running=0;running<=1;++running) {
        game_buffer_ms=60;
        reset_test();set_usb_streaming(true);
        if (kind!=NORMAL) {
            playback_game_request(&playback_game,true);production_game_poll();
            now+=500;production_game_poll();
            if (kind==OFF) {
                fresh_report(600);
                playback_game_request(&playback_game,false);production_game_poll();
            }
        } else production_game_poll();
        fresh_report(390);
        assert(playback_adjust.pending && playback_adjust.interval==9);
        assert(playback_adjust.automatic_refill==(kind==NORMAL));
        assert(playback_adjust.usb_revision==usb_playback_revision && usb_playback_revision);
        if (running) playback_adjust_start(&playback_adjust,now);
        unsigned writes=request_count;
        set_usb_streaming(false);set_usb_streaming(true);
        production_game_poll();production_game_poll();
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        assert(request_count==writes && !suspends && !starts);
        assert(playback_game.phase==(kind==LOW ? GAME_CONFIRMED : GAME_OFF));
    }
}

static void usb_reopen_needs_a_current_live_low_receipt(void) {
    for (unsigned closed_poll=0;closed_poll<2;++closed_poll)
    for (unsigned deferred=0;deferred<2;++deferred) {
        game_buffer_ms=60;
        reset_test();usb_playback_revision=UINT32_MAX-1u;set_usb_streaming(true);
        playback_game_request(&playback_game,true);production_game_poll();
        defer_send=deferred;now+=500;production_game_poll();
        assert(requests_game==1 && playback_game.waiting_tx==deferred);
        set_usb_streaming(false);
        if (closed_poll) production_game_poll();
        set_usb_streaming(true);assert(usb_playback_revision==1);
        fresh_report(390); // Before the replacement write, even if the old write was sent.
        assert(requests_game==2 && !requests_150 && !playback_game.low_latency_confirmed);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        if (deferred) {assert(queued_target==60);actual_send();}
        production_game_poll();
        assert(playback_game.waiting_report && !playback_adjust_busy(&playback_adjust));
        fresh_report(390);
        assert(playback_adjust.pending && playback_adjust.usb_revision==usb_playback_revision);
        assert(requests_game==2 && !requests_150 && !playback_game.failed);
    }
    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);production_game_poll();
    now+=500;production_game_poll();
    set_usb_streaming(false);set_usb_streaming(true);
    admission_busy=true;fresh_report(390);
    assert(!playback_adjust_busy(&playback_adjust) && usb_game_verification.needed);
    now+=2000;production_game_poll();
    assert(playback_game.failed && !usb_game_verification.needed && !playback_game.low_latency_confirmed);
    admission_busy=false;now+=10;production_game_poll();
    assert(requests_game==1 && requests_150==1);
}
static void peer_suspend_game_return_requires_fresh_receipts(void) {
    for (unsigned peer_first=0;peer_first<2;++peer_first)
    for (unsigned owner_before_ack=0;owner_before_ack<2;++owner_before_ack) {
        start_game_usb();playback_media_sent();reconnect_automatic=true;
        // The peer's Suspend can precede ownership loss or cross our local Suspend.
        local_accept=false;
        if (peer_first) accept(AVDTP_SI_SUSPEND,5);
        audio_owned=false;dongle_playback_ownership_changed(false);
        if (!peer_first) accept(AVDTP_SI_SUSPEND,5);
        local_accept=true;
        now+=10000;fresh_report(150);
        assert_control_only(0);
        assert(suspends==!peer_first && playback_game.repairing_receiver && !low_latency_flush);
        assert(request_count==1 && !playback_game.low_latency_confirmed);

        claim_known=claim_pending=true;claim_stage=3;claim_since=now;++claim_revision;
        production_game_poll();assert_control_only(1);
        if (!owner_before_ack) accept(AVDTP_SI_START,5);
        fresh_report(150);assert_control_only(1);
        assert(request_count==1 && !low_latency_flush);
        audio_owned=true;claim_pending=false;dongle_playback_handoff_returned();
        dongle_playback_ownership_changed(true);
        if (owner_before_ack) {
            production_game_poll();assert_control_only(1);
            accept(AVDTP_SI_START,5);
        }
        production_game_poll();
        assert(media_tracker.streaming && !playback_pcm_warm() && request_count==1);
        defer_send=true;prime_with_real_packet_receipts();
        assert(queued_target==150 && requests_150==1 && requests_game==1);
        fresh_report(150); // The prior low receipt precedes the real normal-buffer write.
        actual_send();defer_send=false;production_game_poll();
        assert(buffer_last==150 && playback_game.waiting_report && !playback_adjust_busy(&playback_adjust));
        fresh_report(170); // The observed 17 ms return needs a full 133 ms refill.
        finish_return_refill(133);
        assert(buffer_last==game_buffer_ms && !low_latency_flush && !playback_game.low_latency_confirmed);
        fresh_report(1420);
        assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED);
        assert(request_count==3 && starts==1 && !closes);
    }
}
static void depleted_usb_return_before_low_latency(void) {
    for (unsigned path=RETURN_GAME;path<=REOPEN_GAME;++path) {
        // A 13 ms normal receipt followed by a confirmed low target still
        // sounded distorted. Build the measured shortfall before low entry.
        usb_restore_fixture(path);
        fresh_report(130);
        finish_return_refill(137);
        fresh_report(1180);
        assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED);
        assert(requests_game==2 && requests_150==1 && starts==1 && suspends==1 && !closes);

        usb_restore_fixture(path);
        // The PC returned with just 1 ms reported, then zero on both 15 and 150.
        fresh_report(10);
        finish_return_refill(149);
        fresh_report(0);
        now=playback_game.sent_since+2000;production_game_poll();
        assert(requests_150==2 && playback_game.restore_check.cid && !playback_game.failed);
        fresh_report(0);
        assert(playback_game.restore_zero_reports==1); // The low write does not count.
        defer_send=true;
        now=playback_game.sent_since+2000;production_game_poll();
        assert(requests_150==3 && playback_game.waiting_tx && playback_game.restore_check.retried);
        fresh_report(210);assert(!playback_adjust_busy(&playback_adjust));
        actual_send();defer_send=false;production_game_poll();
        assert(playback_game.waiting_report);
        fresh_report(210);
        finish_return_refill(129);
        fresh_report(1400);
        assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED && !playback_game.failed);
        assert(requests_game==3 && requests_150==3 && starts==1 && suspends==1 && !closes);
    }
    usb_restore_fixture(RETURN_GAME);
    ++usb_mic_generation;
    fresh_report(10);
    assert(!playback_adjust_busy(&playback_adjust)); // The departing stream cannot schedule a refill.

    usb_restore_fixture(REOPEN_GAME);
    fresh_report(1520);
    assert(!playback_adjust_busy(&playback_adjust)); // Never drain during a return.
    production_game_poll();now+=500;production_game_poll();
    assert(requests_game==2 && !low_latency_flush);

    usb_restore_fixture(RETURN_GAME);
    fresh_report(130);
    playback_adjust_start(&playback_adjust,now);
    now+=10000;production_game_poll();now+=3000;production_game_poll();
    assert(playback_game.failed && requests_game==1 && !low_latency_flush);

    usb_restore_fixture(RETURN_GAME);
    fresh_report(10);
    playback_adjust_start(&playback_adjust,now);
    playback_game_request(&playback_game,false);
    assert(playback_adjust.running && !playback_game.requested);
    now+=1341;playback_adjust_sent(&playback_adjust,149*480,now,true);
    production_game_poll();now+=3000;production_game_poll();
    assert(playback_game.phase==GAME_OFF && !playback_adjust_busy(&playback_adjust));
    assert(requests_game==1 && requests_150==1 && !low_latency_flush);
}
#endif
static void recheck_requires_a_fresh_positive_report(void) {
    for (unsigned path=RETURN_GAME;path<=LIVE_OFF;++path) {
        usb_restore_fixture(path);
        unsigned before=request_count;
        playback_game.zero_restart_used=true;
        fresh_report(0);defer_send=true;
        now=playback_game.sent_since+2000;production_game_poll();
        assert(queued_target==150 && playback_game.waiting_tx && request_count==before+1);
        fresh_report(0);fresh_report(390); // Both precede the second AACP send.
        actual_send();production_game_poll();
        assert(playback_game.waiting_report && playback_game.restore_zero_reports==1);
        fresh_report(0);assert(playback_game.restore_zero_reports==2);
        fresh_report(390);
        assert(!playback_game.waiting_report && !playback_game.failed && !playback_game.changed);
        assert(!playback_game.restore_zero_reports && !playback_game.zero_restart_used);
        if (path<=REOPEN_GAME) {
            defer_send=false;
#if PLAYBACK_GAME_STEADY_PACING
            finish_return_refill(111);
#else
            assert(!playback_adjust_busy(&playback_adjust));
            production_game_poll();now+=499;production_game_poll();
            assert(request_count==before+1 && !low_latency_flush);
            ++now;production_game_poll();
#endif
            assert(requests_game==2 && !low_latency_flush);
            fresh_report(game_buffer_ms*10);assert(low_latency_flush);
        } else {
            assert(!playback_game.requested && playback_adjust.pending);
            assert(!playback_adjust.automatic_refill); // A retry gets the same refill as explicit Off.
        }
    }
}
static void interrupted_restore_keeps_its_own_deadline(void) {
    for (unsigned path=RETURN_GAME;path<=LIVE_OFF;++path) for (unsigned second=0;second<2;++second) {
        usb_restore_fixture(path);
        if (second) {
            defer_send=true;
            now=playback_game.sent_since+2000;production_game_poll();
            assert(queued_target==150);
            now+=390;actual_send();
        }
        uint32_t sent=now, writes=buffer_serial;
        // A brief endpoint close does not stop AVDTP. A report arriving
        // *after* the first poll on the new encoder is still unproven.
        set_usb_streaming(false);set_usb_streaming(true);
        ++now;production_game_poll();fresh_report(390);
        assert(playback_game.changed && playback_game.waiting_report && !playback_game.restore_failed);
        assert(!playback_adjust_busy(&playback_adjust) && !low_latency_flush);
        uint8_t out[8];
        now=sent+1999;production_game_poll();
        atomic_store(&usb_program_stamp,now+1);
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_BUSY);
        ++now;production_game_poll();
        assert(playback_game.restore_failed && buffer_serial==writes && !queued_target);
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED);
    }
}
static void cold_restore_replacement_is_bounded(void) {
#if PLAYBACK_GAME_STEADY_PACING
    enum { CONTROL_BUSY, MIC_EDGE, USB_EDGE, UNSENT };
    for (unsigned change=CONTROL_BUSY;change<=UNSENT;++change) {
        claim_game_fixture(true);accept(AVDTP_SI_START,5);
        audio_owned=true;claim_pending=false;dongle_playback_ownership_changed(true);
        production_game_poll();defer_send=change==UNSENT;prime_with_real_packet_receipts();
        for (unsigned i=0;i<4;++i) {
            if (change==CONTROL_BUSY) control_ready=false;
            else if (change==MIC_EDGE) usb_mic_generation+=2;
            else { set_usb_streaming(false);set_usb_streaming(true); }
            ++now;production_game_poll();control_ready=true;
            ++now;production_game_poll();
        }
        assert(starts==1 && !suspends && !requests_game);
        if (change==UNSENT) {
            assert(!buffer_serial && queued_target==150);
            actual_send();defer_send=false;
            now+=2000;production_game_poll();
            assert(buffer_serial==2 && playback_game.waiting_report);
            fresh_report(1500);assert(!playback_game.changed && !playback_game.failed);
        } else {
            assert(buffer_serial==2 && playback_game.waiting_report);
            fresh_report(390);now+=2000;production_game_poll();now+=2000;production_game_poll();
            assert(buffer_serial==2 && playback_game.restore_failed && !requests_game);
        }
    }
#endif
}
static void recheck_stays_on_the_original_usb_stream(void) {
    enum { OWNER, CONTROL, MIC, USB, CID, SEID, MEDIA_CID, BOND, PROFILE, PHONE, CALL, CAPTURE };
    for (unsigned change=OWNER;change<=CAPTURE;++change) for (unsigned queued=0;queued<2;++queued) {
        usb_restore_fixture(REOPEN_GAME);fresh_report(0);
        if (queued) {
            defer_send=true;now=playback_game.sent_since+2000;production_game_poll();
            assert(queued_target==150 && playback_game.waiting_tx);
        }
        switch (change) {
            case OWNER: ++ownership_epoch;break;
            case CONTROL: ++control_session;break;
            case MIC: ++usb_mic_generation;break;
            case USB: set_usb_streaming(false);set_usb_streaming(true);break;
            case CID: ++media_tracker.avdtp_cid;break;
            case SEID: ++media_tracker.local_seid;break;
            case MEDIA_CID: ++endpoint.l2cap_media_cid;break;
            case BOND: selected_bonded=false;break;
            case PROFILE: profile_pending=true;break;
            case PHONE: phone_opened=true;break;
            case CALL: call_opened=true;break;
            case CAPTURE: mic_requested=true;break;
        }
        production_game_poll();
        assert(!queued_target && !playback_game.restore_zero_reports);
        now+=2000;production_game_poll();fresh_report(390);
        assert(requests_150==1+queued && requests_game==1 && !low_latency_flush);
    }
    usb_restore_fixture(REOPEN_GAME);
    admission_busy=true;now+=2000;production_game_poll();
    assert(playback_game.restore_failed && requests_150==1 && admission_attempts==3);
    admission_busy=false;now+=10000;production_game_poll();assert(admission_attempts==3);
    // A restart can clear old reports but cannot grant itself a second restart.
    playback_game.zero_restart_used=true;playback_game_retire_target(&playback_game);
    assert(playback_game.zero_restart_used && !playback_game.restore_zero_reports);
    playback_game_session_lost(&playback_game);assert(!playback_game.zero_restart_used);
}
static void old_usb_loss_cannot_trim_a_new_start(void) {
    const unsigned losses[]={1344,5520};
    for (unsigned i=0;i<2;++i) {
        start_game_usb();
        playback_transport_recover(&media_tracker);
        assert(manual_restart.phase==RESTART_SUSPEND && media_tracker.streaming);
        // The PC kept writing while the outgoing sender waited for Suspend.
        usb_recovery_drops=losses[i];
        playback_metrics.pcm_drops+=losses[i];
        unsigned cumulative=playback_metrics.pcm_drops;
        accept(AVDTP_SI_SUSPEND,5);production_game_poll();
        assert(starts==1 && !media_tracker.streaming);
        playback_pcm.used=PLAYBACK_USB_MIN_FRAMES;
        accept(AVDTP_SI_START,5);
        assert(manual_restart.phase==RESTART_PRIMING && media_tracker.streaming);
        assert(!usb_recovery_drops && playback_pcm.used==PLAYBACK_USB_MIN_FRAMES);
        assert(playback_metrics.pcm_drops==cumulative);
        // A duplicate acknowledgement must not erase a real new-stream loss.
        usb_recovery_drops=48;
        accept(AVDTP_SI_START,5);
        assert(usb_recovery_drops==48 && starts==1 && suspends==1);
        usb_recovery_drops=0;
    }
}
static void check_normal_repair_complete(unsigned gain_ms) {
    if (PLAYBACK_GAME_STEADY_PACING) {
        assert(playback_adjust.pending && playback_adjust.goal_frames==gain_ms*48u);
        assert(playback_game.phase==GAME_RESTORING && !playback_adjust.automatic_refill);
        playback_adjust_start(&playback_adjust,now);
        now+=gain_ms*9;playback_adjust_sent(&playback_adjust,gain_ms*480,now,true);
        production_game_poll();
    }
    assert(playback_game.phase==GAME_OFF && !playback_adjust_busy(&playback_adjust));
}
static void same_stream_repair_requires_its_own_receipt(void) {
    enum { GOOD, EARLY, ZERO_TWICE, SILENT, OWNERSHIP, BUSY };
    for (unsigned path=GOOD;path<=BUSY;++path) {
        reset_test();
        set_usb_streaming(true);
        production_game_poll();
        fresh_report(1500);
        playback_media_sent();
        now+=80000;
        receive_delay(1140);
        assert(requests_150==1 && !playback_game.waiting_report);
        playback_game_remeasure_normal(&playback_game);
        admission_busy=path==BUSY;
        defer_send=path==EARLY;
        production_game_poll();
        if (admission_busy) {
            assert(requests_150==1 && playback_game.restore_admitting);
            assert(playback_game_transport_budget_ms(&playback_game)==150);
            admission_busy=false;
            now+=10;production_game_poll();
        }
        assert(requests_150==2 && playback_game.restore_check.cid);
        if (defer_send) {
            assert(playback_game.waiting_tx);
            receive_delay(220);
            defer_send=false;
            actual_send();
        }
        now+=10;production_game_poll();
        assert(playback_game.waiting_report && !playback_adjust_busy(&playback_adjust));
        if (path==ZERO_TWICE || path==SILENT) {
            for(unsigned i=0;i<2;++i) {
                if (path==ZERO_TWICE) fresh_report(0);
                assert(playback_game.waiting_report);
                now=playback_game.sent_since+2000;
                production_game_poll();
            }
            assert(requests_150==3 && playback_game.restore_failed);
        } else if (path==OWNERSHIP) {
            ++ownership_epoch;production_game_poll();
            fresh_report(390);
            assert(!playback_adjust_busy(&playback_adjust));
        } else {
            fresh_report(390);
            check_normal_repair_complete(111);
        }
        assert(media_tracker.streaming && !suspends && !starts && !requests_game);
    }
}

static void off_recovery_rechecks_the_restarted_stream(void) {
    // The local refill failed after a fresh receipt. The fallback keeps
    // the same USB revision, so the accepted Start owes a new measurement.
    reset_test();set_usb_streaming(true);production_game_poll();fresh_report(1500);
    playback_media_sent();
    playback_game_remeasure_normal(&playback_game);
    production_game_poll();fresh_report(390);
    if (PLAYBACK_GAME_STEADY_PACING) assert(playback_adjust.pending);
    playback_adjust_cancel(&playback_adjust);
    playback_game_remeasure_normal(&playback_game);
    uint32_t revision=usb_playback_revision;
    playback_transport_recover(&media_tracker);
    assert(manual_restart.phase==RESTART_SUSPEND && suspends==1);
    accept(AVDTP_SI_SUSPEND,5);production_game_poll();
    assert(playback_game.repairing_receiver && !playback_game.failed && starts==1);
    accept(AVDTP_SI_START,5);prime_with_real_packet_receipts();
    assert(requests_150==2 && manual_restart.phase==RESTART_PRIMING);
    manual_restart.program=true;playback_restart_program_sent(true);production_game_poll();
    assert(requests_150==3 && playback_game.waiting_report && usb_playback_revision==revision);
    fresh_report(390);check_normal_repair_complete(111);

    usb_restore_fixture(RETURN_OFF);
    for (unsigned i=0;i<2;++i) {
        fresh_report(0);now=playback_game.sent_since+2000;production_game_poll();
    }
    assert(playback_game.restore_failed && playback_game.restore_zero_reports==2);
    assert(!playback_game.low_sent && !playback_game.requested);
    // The timing suite tests the independent loss gate. Enter its accepted recovery here.
    playback_game_clear_check(&playback_game);playback_game.zero_restart_used=true;
    playback_transport_recover(&media_tracker);
    assert(manual_restart.phase==RESTART_SUSPEND && suspends==2);
    accept(AVDTP_SI_SUSPEND,5);production_game_poll();
    assert(playback_game.repairing_receiver && !playback_game.restore_failed && starts==2);
    accept(AVDTP_SI_START,5);prime_with_real_packet_receipts();
    assert(requests_150==3 && manual_restart.phase==RESTART_PRIMING);
    manual_restart.program=true;playback_restart_program_sent(true);production_game_poll();
    assert(requests_150==4 && playback_game.waiting_report && playback_game.zero_restart_used);
    fresh_report(390);
    check_normal_repair_complete(111);
    assert(playback_game.phase==GAME_OFF && !playback_game.zero_restart_used && !requests_game);
}
static void live_command_preserves_usb_timing_without_clock_work(void) {
#if PLAYBACK_GAME_STEADY_PACING
    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);production_game_poll();
    output_continuity=(playback_continuity_t){.armed=true,.last_us=480000,.deficit_us=20000};
    defer_send=true;now+=500;production_game_poll();
    assert(playback_game.waiting_tx && output_continuity.armed && output_continuity.deficit_us==20000);
    actual_send();production_game_poll();
    assert(playback_game.waiting_report && output_continuity.armed && output_continuity.deficit_us==20000);
    fresh_report((game_buffer_ms+9u)*10u);
    assert(playback_game.phase==GAME_CONFIRMED && !playback_adjust_busy(&playback_adjust));
    assert(output_continuity.armed && output_continuity.last_us==480000 && output_continuity.deficit_us==20000);
    playback_continuity_reset(&output_continuity);
#endif
}
static void same_report_uses_the_configured_receiver_target(void) {
#if PLAYBACK_GAME_STEADY_PACING
    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);production_game_poll();
    now+=500;production_game_poll();
    assert(requests_game==1 && !requests_150 && buffer_last==game_buffer_ms);
    // At 30 ms this estimate needs no drain. At 60 ms it leaves 21 ms
    // to fill, including the 10 ms of entry headroom.
    fresh_report(390);
    if (game_buffer_ms==60) {
        assert(playback_adjust.pending && playback_adjust.interval==9);
        assert(playback_adjust.goal_frames==11u*48u);
    } else {
        assert(!playback_adjust_busy(&playback_adjust) && playback_game.phase==GAME_CONFIRMED);
    }
#endif
}
static void interrupted_off_requires_a_new_usb_write(void) {
    enum { OLD_REPORT, NO_REPORT, EARLY_REPORT, DEFERRED, USB_REOPENED, TOGGLE_ON };
    for(unsigned scenario=OLD_REPORT;scenario<=TOGGLE_ON;++scenario) {
        start_game_usb();
        defer_send=scenario==DEFERRED;
        playback_game_request(&playback_game,false);production_game_poll();
        assert(requests_150==1 && playback_game.waiting_tx==defer_send);
        now+=10;playback_transport_recover(&media_tracker);
        assert(manual_restart.phase==RESTART_SUSPEND);
        if(scenario==OLD_REPORT) {now+=5;fresh_report(250);} // A stale 25 ms report used to schedule 6,000 frames.
        if(scenario==USB_REOPENED) {set_usb_streaming(false);set_usb_streaming(true);}
        now+=3;accept(AVDTP_SI_SUSPEND,5);
        assert(!queued_target && !playback_game.waiting_tx && !playback_game.waiting_report);
        assert(!playback_game.requested && playback_game.low_sent && playback_game.repairing_receiver);
        ++now;production_game_poll();
        assert(starts==1 && requests_150==1 && !low_latency_flush);
        now+=12;accept(AVDTP_SI_START,5);
        if(scenario==EARLY_REPORT) fresh_report(250);
        if(scenario==TOGGLE_ON) playback_game_request(&playback_game,true);
        prime_with_real_packet_receipts();
        if(scenario!=USB_REOPENED) {
            assert(requests_150==1 && manual_restart.phase==RESTART_PRIMING);
            manual_restart.program=true;playback_restart_program_sent(true);
        }
        ++now;production_game_poll();
        assert(requests_150==2 && !playback_adjust_busy(&playback_adjust) && playback_game.low_sent);
        if(defer_send) {
            fresh_report(250);assert(playback_game.waiting_tx);
            actual_send();production_game_poll();
        }
        assert(playback_game.waiting_report && !low_latency_flush);
        fresh_report(390); // Measured delay need not equal the target.
#if PLAYBACK_GAME_STEADY_PACING
        if (scenario==TOGGLE_ON) {
            assert(!playback_game.low_sent && !playback_game.changed && !playback_game.repairing_receiver);
            finish_return_refill(111);
            assert(requests_150==2 && requests_game==2);
            continue;
        }
#endif
        if (scenario!=TOGGLE_ON) check_normal_repair_complete(111);
        else assert(!playback_adjust_busy(&playback_adjust));
        assert(!playback_game.low_sent && !playback_game.changed);
        assert(!playback_game.waiting_report && !playback_game.repairing_receiver);
        assert(playback_game.phase==(scenario==TOGGLE_ON ? GAME_PENDING : GAME_OFF));
        production_game_poll();now+=500;production_game_poll();
        assert(requests_150==2 && requests_game==(scenario==TOGGLE_ON ? 2u : 1u));
    }
}
static void interrupted_off_during_relay_or_mic_recovery(void) {
    for (unsigned relay=0;relay<=1;++relay) {
        start_game_usb();
        if(relay) {
            set_usb_streaming(false);
            phone_opened=phone_active=phone_buffer_started=true;
        } else {
            mic_requested=mic_prepare_open=true;mic_prepare_serial=buffer_serial;
        }
        playback_game_request(&playback_game,false);production_game_poll();
        assert(requests_150==1 && playback_game.waiting_report);
        playback_transport_recover(&media_tracker);
        assert(suspend_recovery_pending && !media_tracker.streaming);
        fresh_report(250);
        assert(playback_game.low_sent);
        accept(AVDTP_SI_SUSPEND,5);
        fresh_report(250);assert(starts==1 && requests_150==1);
        accept(AVDTP_SI_START,5);production_game_poll();
        assert(requests_150==2 && playback_game.waiting_report && !low_latency_flush);
        fresh_report(390);now+=600;production_game_poll();
        assert(requests_150==2 && playback_game.phase==GAME_OFF && !playback_game.low_sent);
        assert(!playback_adjust_busy(&playback_adjust));
    }
}
static void short_capture_during_normal_playback(void) {
    for (unsigned sent=0;sent<2;++sent) {
        reset_test();set_usb_streaming(true);production_game_poll();fresh_report(1500);
        assert(requests_150==1 && !playback_game.changed && !playback_game.low_sent);
        // A Windows client can release capture before mic Start, with no
        // report yet for its normal write. Then the last player closes too.
        defer_send=!sent;
        ++usb_mic_generation;mic_requested=mic_prepare_open=true;mic_prepare_serial=buffer_serial;
        production_game_poll();
        assert(requests_150==2 && (sent ? playback_game.waiting_report : playback_game.waiting_tx));
        now+=50;++usb_mic_generation;mic_requested=mic_prepare_open=false;
        set_usb_streaming(false);production_game_poll();now+=1000;production_game_poll();
        assert(suspends==1);accept(AVDTP_SI_SUSPEND,5);
        assert(playback_game.repairing_receiver && !playback_game.target && !queued_target);
        assert(playback_game_transport_budget_ms(&playback_game)==150);
        // A late reply on the retired sender cannot verify the new one.
        defer_send=false;fresh_report(1500);now+=30000;
        set_usb_streaming(true);production_game_poll();
        assert(starts==1 && requests_150==2);
        accept(AVDTP_SI_START,5);prime_with_real_packet_receipts();
        assert(requests_150==3 && playback_game.waiting_report);
        fresh_report(1500);
        assert(!playback_game.changed && !playback_game.repairing_receiver && playback_game.phase==GAME_OFF);
        assert(suspends==1 && starts==1 && !closes && !requests_game);
    }
}
static void idle_suspend_during_off_waits_for_warm_usb(void) {
    start_game_usb();
    playback_game_request(&playback_game,false);production_game_poll();
    set_usb_streaming(false);production_game_poll();now+=1000;production_game_poll();
    assert(suspends==1 && playback_idle_phase==PLAYBACK_SUSPENDING);
    fresh_report(250);
    assert(playback_game.waiting_report && playback_game.low_sent);
    accept(AVDTP_SI_SUSPEND,5);now+=3000;production_game_poll();
    assert(!starts && requests_150==1 && playback_game.repairing_receiver);
    set_usb_streaming(true);production_game_poll();
    assert(starts==1 && requests_150==1);
    accept(AVDTP_SI_START,5);prime_with_real_packet_receipts();
    assert(requests_150==2 && playback_game.waiting_report);
    fresh_report(390);
    check_normal_repair_complete(111);
}
static void suspend_during_explicit_release_preserves_its_normal_write(void) {
    for (unsigned sent_first=0;sent_first<2;++sent_first) {
        reset_test();set_usb_streaming(true);
        playback_game_request(&playback_game,true);production_game_poll();
        now+=500;production_game_poll();fresh_report(game_buffer_ms*10);
        assert(low_latency_flush && playback_game.low_sent);
        // The user requested release with this target confirmed on the current owner.
        playback_released=playback_release_pending=expect_release_close=true;
        playback_game.phase=GAME_RESTORING;
        if (sent_first) production_game_poll();
        accept(AVDTP_SI_SUSPEND,5);production_game_poll();
        assert(requests_150==1 && playback_game.waiting_report && !playback_game.repairing_receiver);
        fresh_report(0);assert(playback_release_pending && !low_latency_flush);
        fresh_report(1500);assert(!playback_release_pending && !expect_release_close);
        assert(requests_game==1 && requests_150==1 && playback_game.requested);
    }
}
static void warm_phone_to_usb_gets_one_verification(void) {
    reset_test();phone_opened=phone_active=true;
    playback_game=(playback_game_t){.requested=true,.changed=true,.target=game_buffer_ms,.phase=GAME_CONFIRMED};
    assert(a2dp_demo_timer_start(&media_tracker));
    assert(usb_game_verification.unverified && !usb_game_verification.needed);
    prime_with_real_packet_receipts();assert(!request_count);
    phone_opened=phone_active=false;set_usb_streaming(true);production_game_poll();
    assert(requests_game==1 && playback_game.waiting_report && !starts);
    fresh_report(920);assert(playback_adjust.pending == ABOVE_TARGET_ADJUSTS);
    for(unsigned i=0;i<100;++i){now+=10;production_game_poll();}
    assert(requests_game==1);
}
static void interrupted_verification_never_uses_old_proof(void) {
    relay_prepared_before_usb_start();set_usb_streaming(false);production_game_poll();
    set_usb_streaming(true);production_game_poll();prime_with_real_packet_receipts();
    assert(requests_game==2 && playback_game.waiting_report); // Incomplete need survives, bound to new USB activity.
    fresh_report(920);assert(playback_adjust.pending == ABOVE_TARGET_ADJUSTS);

    relay_prepared_before_usb_start();defer_send=true;prime_with_real_packet_receipts();
    assert(requests_game==2 && playback_game.waiting_tx);
    set_usb_streaming(false);production_game_poll();assert(!queued_target);
    set_usb_streaming(true);production_game_poll();
    assert(requests_game==3 && playback_game.waiting_tx);
    fresh_report(600);assert(playback_game.waiting_tx && !playback_adjust_busy(&playback_adjust));
    actual_send();fresh_report(920);
    assert(playback_adjust.pending == ABOVE_TARGET_ADJUSTS);

    relay_prepared_before_usb_start();audio_owned=false;dongle_playback_ownership_changed(false);
    for(unsigned i=0;i<20;++i){now+=100;production_game_poll();}
    assert(requests_game==1 && !playback_adjust_busy(&playback_adjust));
    relay_prepared_before_usb_start();++control_session;prime_with_real_packet_receipts();
    assert(requests_game==1); // The old AACP session cannot authorize a retry.
    relay_prepared_before_usb_start();selected_peer[0]=9;prime_with_real_packet_receipts();
    assert(requests_game==1); // Neither can another selected peer.
    relay_prepared_before_usb_start();media_tracker.avdtp_cid=11;prime_with_real_packet_receipts();assert(requests_game==1);
    relay_prepared_before_usb_start();media_tracker.local_seid=6;prime_with_real_packet_receipts();assert(requests_game==1);
}
static void busy_usb_game_switch_is_bounded(void) {
    // A long-running stream may be eligible immediately. Count from the
    // first actual refusal, not from when normal playback became active.
    for (unsigned blocked=0;blocked<2;++blocked) {
        reset_test();set_usb_streaming(true);now=UINT32_MAX-60900u;
        production_game_poll();fresh_report(1500);
        assert(requests_150==1 && !playback_game.changed);
        now+=60000;playback_game_request(&playback_game,true);
        admission_busy=true;production_game_poll();
        unsigned start=admission_attempts;
        assert(start==2 && !requests_game && !playback_game.failed);
        for(unsigned i=1;i<2000;++i) {
            if(!blocked && i==1990)admission_busy=false;
            ++now;production_game_poll();
        }
        assert(!playback_game.failed && admission_attempts<=start+199);
        admission_busy=false;++now;production_game_poll();
        if (blocked) {
            assert(playback_game.failed && !requests_game && !low_latency_flush);
            now+=60000;production_game_poll();
            assert(!requests_game && requests_150==1 && !playback_game.changed);
            playback_game_request(&playback_game,false);production_game_poll();
            if(playback_game.waiting_report)fresh_report(1500);
            playback_game_request(&playback_game,true);now+=500;production_game_poll();
        }
        assert(requests_game==1 && playback_game.waiting_report);
        fresh_report(game_buffer_ms*10u);
        assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
        assert(!starts && !suspends && !closes);
    }
}
static void capture_gets_the_last_restore_opportunity(void) {
    for(unsigned retained=0;retained<2;++retained) {
        if (retained) {
            relay_prepared_before_usb_start();admission_busy=true;prime_with_real_packet_receipts();
            now=usb_game_verification.since+2000u;
        } else {
            start_game_usb();playback_game_request(&playback_game,false);admission_busy=true;
        }
        production_game_poll();
        assert(playback_game.restore_admitting && playback_game.low_sent);
        for(unsigned i=1;i<=1994;++i) {
            if (i==1993) {
                ++usb_mic_generation;mic_requested=mic_prepare_open=true;
                mic_prepare_serial=buffer_serial;
            }
            ++now;production_game_poll();
        }
        assert(!requests_150 && buffer_serial==mic_prepare_serial);
        admission_busy=false;++now;production_game_poll();
        assert(requests_150==1 && buffer_serial!=mic_prepare_serial && playback_game.waiting_report);
        fresh_report(1500);now+=3000;production_game_poll();
        assert(!playback_game.restore_failed && !playback_game.low_sent && !low_latency_flush);
        assert(requests_150==1 && requests_game==1 && !closes);
    }
}
static void cancellation_and_missing_receipts_are_bounded(void) {
    relay_prepared_before_usb_start();playback_game_request(&playback_game,false);production_game_poll();
    prime_with_real_packet_receipts();assert(requests_game==1 && requests_150==1);
    relay_prepared_before_usb_start();defer_send=true;prime_with_real_packet_receipts();
    now+=2000;production_game_poll();assert(playback_game.failed && requests_game==2);
    now+=2000;production_game_poll();now+=5000;production_game_poll();assert(requests_game==2 && requests_150<=1);
    relay_prepared_before_usb_start();admission_busy=true;prime_with_real_packet_receipts();
    const unsigned initial_attempts=admission_attempts;
    for(unsigned i=0;i<30;++i){now+=100;production_game_poll();}
    assert(admission_attempts>initial_attempts && requests_game==1 && !usb_game_verification.needed);
    assert(playback_game.failed && !low_latency_flush);
    const unsigned attempts=admission_attempts;admission_busy=false;
    now+=5000;production_game_poll();assert(admission_attempts==attempts && requests_game==1);
    // Let admission return while there is still time to undo the old relay
    // setting. An expired USB check must not keep the old radio policy.
    relay_prepared_before_usb_start();admission_busy=true;prime_with_real_packet_receipts();
    now=usb_game_verification.since+2000u;production_game_poll();
    assert(playback_game.failed && !low_latency_flush && playback_game.restore_admitting);
    unsigned restore_attempts=admission_attempts;
    for (unsigned i=0;i<99;++i) {++now;production_game_poll();}
    assert(admission_attempts==restore_attempts+9 && !requests_150);
    admission_busy=false;++now;production_game_poll();
    assert(requests_150==1 && playback_game.waiting_report && !low_latency_flush);
    fresh_report(1500);now+=5000;production_game_poll();
    assert(!playback_game.changed && !playback_game.low_sent && !low_latency_flush && requests_game==1);
    relay_prepared_before_usb_start();prime_with_real_packet_receipts();
    now+=2000;production_game_poll();assert(playback_game.failed && requests_game==2);
    now+=2000;production_game_poll();now+=5000;production_game_poll();assert(requests_game==2 && requests_150<=1);
}
static void early_zero_requires_current_healthy_usb(void) {
#if AIRPODS_PIXEL_PACKET_PACING && PLAYBACK_GAME_STEADY_PACING
    // The sender deficit limit stays at 30 ms even for a 60 ms receiver.
    const uint32_t limit_us=30000u;
    enum { GOOD, LONG_PAUSE, BEFORE_WARM, EXPIRED, SUPERSEDED, LATE_SEND, OLD_GEN,
           OLD_SESSION, LATE_REPLY, MIC_CHANGE, POSITIVE, TOGGLE_OFF };
    for (unsigned scenario=GOOD;scenario<=TOGGLE_OFF;++scenario) {
        usb_restore_fixture(scenario==LONG_PAUSE ? REOPEN_GAME : RETURN_GAME);
        playback_restore_check_t scope=playback_game.restore_check;
        output_continuity=(playback_continuity_t){.armed=true,.session=scope.session,.generation=scope.encoder_epoch};
        playback_continuity_t healthy=output_continuity;
        if (scenario==LONG_PAUSE) now+=33; // First real zero arrived 33.54 ms after the write.
        if (scenario==BEFORE_WARM || scenario==EXPIRED) output_continuity.armed=false;
        if (scenario==GOOD) output_continuity.deficit_us=limit_us;
        if (scenario==LATE_SEND) output_continuity.deficit_us=limit_us+1u;
        if (scenario==OLD_GEN) ++output_continuity.generation;
        if (scenario==OLD_SESSION) ++output_continuity.session;
        if (scenario==LATE_REPLY) now+=500;
        if (scenario==MIC_CHANGE) ++usb_mic_generation;
        receive_delay(0);
        if (scenario==GOOD) receive_delay(0); // Two callbacks before the first poll.
        if (scenario==SUPERSEDED) receive_delay(1500);
        production_game_poll();
        if (scenario==BEFORE_WARM || scenario==EXPIRED) {
            assert(!playback_adjust_busy(&playback_adjust));
            now=playback_game.sent_since+(scenario==EXPIRED ? 500 : 10);
            output_continuity=healthy;
            production_game_poll();
        }
        if (scenario>=EXPIRED && scenario<=MIC_CHANGE) {
            assert(!playback_adjust_busy(&playback_adjust));
            if (scenario==LATE_SEND) assert(output_continuity.deficit_us==limit_us+1u);
            output_continuity=healthy;
            production_game_poll();
            assert(!playback_adjust_busy(&playback_adjust));
            continue;
        }
        assert(playback_game.restore_zero_reports==1);
        assert(playback_game.waiting_report && !low_latency_flush && requests_150==1);
        assert(playback_adjust.pending && playback_adjust.goal_frames==7200 && playback_adjust.interval==9);
        playback_adjust_start(&playback_adjust,now);
        if (scenario==POSITIVE) {
            fresh_report(1500);
            assert(!playback_adjust_busy(&playback_adjust) && !playback_game.waiting_report);
            continue;
        }
        for (unsigned i=0;i<150;++i) {
            assert(playback_adjust.running && playback_game.waiting_report && !low_latency_flush);
            now+=9;playback_adjust_sent(&playback_adjust,480,now,true);production_game_poll();
        }
        assert(!playback_adjust_busy(&playback_adjust));
        output_continuity=healthy;
        fresh_report(0);assert(!playback_adjust_busy(&playback_adjust));
        now=playback_game.sent_since+2000;production_game_poll();
        assert(requests_150==2 && !playback_game.failed);
        if (scenario==TOGGLE_OFF) {
            fresh_report(0);
            assert(playback_game.restore_zero_reports==2 && !playback_adjust_busy(&playback_adjust));
            now=playback_game.sent_since+2000;production_game_poll();
            assert(playback_game.restore_failed && !playback_adjust_busy(&playback_adjust));
            playback_game_request(&playback_game,false);production_game_poll();
            assert(requests_150==3 && !playback_game.requested);
            fresh_report(130);check_normal_repair_complete(137);
        } else {
            fresh_report(210);finish_return_refill(129);
            assert(!low_latency_flush);fresh_report(1180);
            assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED);
        }
    }
#endif
}
static void initial_usb_zero_gets_one_normal_refill(void) {
    reset_test();set_usb_streaming(true);playback_media_sent();
    production_game_poll();
    assert(requests_150==1 && playback_game.waiting_report);
    uint32_t first=playback_game.sent_since;
    fresh_report(0);
    now=first+1999;production_game_poll();assert(requests_150==1);
    ++now;production_game_poll();
    assert(requests_150==2 && playback_game.waiting_report && !playback_game.failed);
    fresh_report(210);
    assert(playback_adjust.pending && playback_adjust.goal_frames==6192 && !playback_adjust.automatic_refill);
    playback_adjust_start(&playback_adjust,now);
    now+=1161;playback_adjust_sent(&playback_adjust,129*480,now,true);
    production_game_poll();now+=5000;production_game_poll();
    assert(!playback_adjust_busy(&playback_adjust) && playback_game.phase==GAME_OFF);
    assert(requests_150==2 && !requests_game && !suspends && !starts);
}
static void normal_refill_respects_receiver_receipt_and_sender_capacity(void) {
    enum { NEW_NORMAL, LEAVING_GAME, MISSING_REPORT, HEALTHY };
    for (unsigned path=NEW_NORMAL;path<=HEALTHY;++path) {
        reset_test();set_usb_streaming(true);playback_media_sent();
        if (path==LEAVING_GAME) {
            playback_game=(playback_game_t){.changed=true,.target=game_buffer_ms,.low_latency_confirmed=true};
        }
        production_game_poll();assert(requests_150==1 && playback_game.waiting_report);
        if (path==MISSING_REPORT) {
            now+=2001;production_game_poll();
            assert(requests_150==2 && playback_game.waiting_report);
            now+=2001;production_game_poll();
            assert(requests_150==2 && playback_game.restore_failed && playback_game.phase==GAME_FAILED);
            continue;
        }
        // 103 ms is an illustrative initial reserve compatible with the saved
        // 82 RTP units in 874 ms. The trace did not record the initial delay.
        fresh_report(1030);
        assert(playback_adjust.pending && playback_adjust.interval==9);
        assert(playback_adjust.automatic_refill==(path!=LEAVING_GAME));
        playback_adjust_start(&playback_adjust,now);
        uint32_t start=now;
        for(unsigned n=1; n<=100 && playback_adjust.running; ++n) {
            now=start+(path==HEALTHY ? 9*n : n*874/82);
            playback_adjust_sent(&playback_adjust,480,now,true);
        }
        assert(!playback_adjust.running);
        if (path==LEAVING_GAME) {
            assert(playback_adjust.failed && now-start==874 && playback_adjust.sent_frames==39360);
            production_game_poll();assert(playback_game.phase==GAME_FAILED);
        } else {
            assert(!playback_adjust.failed && playback_adjust.deferred==(path==NEW_NORMAL));
            if (path==NEW_NORMAL) assert(now-start>=300 && now-start<360);
            else assert(playback_adjust.sent_frames-(now-start)*48>=47*48);
            production_game_poll();now+=3000;production_game_poll();
            assert(playback_game.phase==GAME_OFF && requests_150==1 && !requests_game);
        }
    }
}
static void failed_off_retries_once_on_fresh_owned_usb_playback(void) {
    reset_test();set_usb_streaming(true);playback_media_sent();
    production_game_poll();assert(requests_150==1);
    fresh_report(780);assert(playback_adjust.pending && playback_game.phase==GAME_RESTORING);
    playback_adjust_cancel(&playback_adjust);playback_adjust.failed=true;
    production_game_poll();assert(playback_game.phase==GAME_FAILED);
    for(unsigned i=0;i<20;++i){now+=10;playback_media_sent();production_game_poll();}
    assert(requests_150==1 && playback_game.phase==GAME_FAILED);

    set_usb_streaming(false);set_usb_streaming(true);
    production_game_poll();assert(requests_150==1); // A host Start alone cannot issue a retry.
    audio_owned=false;playback_media_sent();production_game_poll();
    assert(requests_150==1 && playback_game.phase==GAME_FAILED);
    audio_owned=true;defer_send=true;playback_media_sent();production_game_poll();
    assert(requests_150==2 && playback_game.waiting_tx);
    fresh_report(1500);assert(playback_game.waiting_tx);
    actual_send();production_game_poll();
    fresh_report(0);assert(playback_game.waiting_report);
    fresh_report(1100);assert(playback_adjust.pending && playback_game.phase==GAME_RESTORING);
    playback_adjust_start(&playback_adjust,now);now+=400;
    playback_adjust_sent(&playback_adjust,21200,now,true);production_game_poll();
    assert(!playback_adjust_busy(&playback_adjust) && playback_game.phase==GAME_OFF);
    for(unsigned i=0;i<20;++i){now+=10;playback_media_sent();production_game_poll();}
    assert(requests_150==2 && !requests_game);
}
static void owned_receiver_normal_repair(bool relay) {
    reset_test();set_usb_streaming(true);
    playback_game_request(&playback_game,true);
    production_game_poll();now+=500;production_game_poll();
    assert(playback_game.low_sent && requests_game==1);
    playback_game_request(&playback_game,false);
    production_game_poll();assert(requests_150==1);
    now+=2000;production_game_poll();assert(requests_150==2 && !playback_game.restore_failed);
    now+=2000;production_game_poll();assert(playback_game.restore_failed);

    audio_owned=false;dongle_playback_ownership_changed(false);
    assert(playback_game.repairing_receiver && !playback_game.restore_failed);
    fresh_report(1100);assert(requests_150==2 && playback_game.changed);
    if (relay) {set_usb_streaming(false);phone_opened=phone_active=true;}
    audio_owned=true;dongle_playback_ownership_changed(true);
    // Both paths can already be sending when the repaired control session opens.
    media_tracker.streaming=is_streaming=true;playback_idle_phase=PLAYBACK_RUNNING;
    playback_pcm.primed_on_wire=true;
    selected_bonded=false;production_game_poll();assert(requests_150==2);
    selected_bonded=true;endpoint.l2cap_media_cid=0;production_game_poll();assert(requests_150==2);
    endpoint.l2cap_media_cid=0x40;cur_active_device[0]^=1;production_game_poll();assert(requests_150==2);
    cur_active_device[0]^=1;defer_send=true;production_game_poll();
    assert(requests_150==3 && playback_game.waiting_tx);
    fresh_report(1100);assert(playback_game.waiting_tx);
    actual_send();assert(playback_game.waiting_report);
    fresh_report(0);fresh_report(UINT16_MAX);fresh_report(7000);
    assert(playback_game.changed && playback_game.waiting_report);
    // Arrived within the deadline; the worker did not run until after it.
    reported_delay=1100;++delay_revision;delay_arrived_ms=now+100;now+=2500;
    production_game_poll();
    assert(!playback_game.changed && !playback_game.low_sent && !playback_game.repairing_receiver);
    if (!relay) check_normal_repair_complete(40);
    assert(playback_game.phase==GAME_OFF && !playback_adjust_busy(&playback_adjust));
    for(unsigned i=0;i<5;++i){now+=500;production_game_poll();}
    assert(requests_150==3 && requests_game==1);
}
static void high_game_report_keeps_nominal_source_cadence(void) {
#if PLAYBACK_GAME_STEADY_PACING
    const uint16_t reports[] = {5260,(game_buffer_ms+500u)*10u+1u,UINT16_MAX-1u};
    for (unsigned i=0;i<sizeof(reports)/sizeof(*reports);++i) {
        reset_test();set_usb_streaming(true);
        playback_game_request(&playback_game,true);
        production_game_poll();now+=500;production_game_poll();
        assert(requests_game==1 && playback_game.waiting_report);
        reported_delay=reports[i];delay_arrived_ms=++now;
        production_game_poll(); // A high cached value cannot confirm the write.
        assert(playback_game.waiting_report && !low_latency_flush);
        ++delay_revision;delay_arrived_ms=playback_game.sent_since-1u;
        production_game_poll(); // Nor can a new serial with an old receipt time.
        assert(playback_game.waiting_report && !playback_adjust_busy(&playback_adjust));
        fresh_report(0);fresh_report(UINT16_MAX);
        assert(playback_game.waiting_report && !playback_game.failed);
        fresh_report(reports[i]);
        assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
        assert(playback_adjust_interval(&playback_adjust)==10 && !playback_adjust.goal_frames);
        now+=100;production_game_poll();
        assert(requests_game==1 && !requests_150 && !playback_game.failed);
        // Explicit Off still writes normal buffering and requires bounded fresh proof.
        playback_game_request(&playback_game,false);production_game_poll();
        assert(requests_150==1 && playback_game.waiting_report);
        fresh_report(6501);
        assert(playback_game.waiting_report && !playback_adjust_busy(&playback_adjust));
        fresh_report(1500);
        assert(playback_game.phase==GAME_OFF && !playback_game.failed && !low_latency_flush);
    }
#endif
}
static void local_pause_requires_normal_buffer_before_game(void) {
#if PLAYBACK_GAME_STEADY_PACING && AIRPODS_PIXEL_PACKET_PACING && AIRPODS_USB_ELD_RTP_RESTART
    start_game_usb();
    playback_media_sent();
    set_usb_streaming(false);production_game_poll();now+=1000;production_game_poll();
    assert(suspends==1);accept(AVDTP_SI_SUSPEND,5);production_game_poll();
    now+=30000;set_usb_streaming(true);production_game_poll();accept(AVDTP_SI_START,5);
    // The broken PC resume got a pre-warm zero, then a 13 ms report.
    // No receiver write may skip the full repair during silent priming.
    assert(rtp_resets==1 && request_count==1 && !queued_target && !low_latency_flush);
    fresh_report(0);
    assert(!playback_game.restore_zero_reports && !playback_adjust_busy(&playback_adjust));
    defer_send=true;prime_with_real_packet_receipts();
    assert(queued_target==150 && requests_game==1 && requests_150==1);
    fresh_report(130);assert(!playback_adjust_busy(&playback_adjust));
    actual_send();defer_send=false;production_game_poll();
    assert(playback_game.waiting_report && !playback_game.low_latency_confirmed);
    fresh_report(130);finish_return_refill(137);
    assert(requests_game==2 && !low_latency_flush);
    fresh_report(1420);assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED);
    assert(starts==1 && suspends==1 && !closes);
#endif
}
#if PLAYBACK_GAME_STEADY_PACING
static void settle_send_deficit(bool catch_up) {
    output_continuity=(playback_continuity_t){.generation=atomic_load(&encoder_job.epoch),.session=control_session};
    // One 45 ms grant gap, then either nominal cadence or a burst repaying the lost time.
    for (unsigned i=0;i<5;++i) {
        uint32_t stamp=i ? 45000u+(i-1)*(catch_up ? 5000u : 10000u) : 0;
        bool late=playback_continuity_sent_guarded(&output_continuity,stamp,10000u,30000u,30000u);
        assert(late==(i==4 && !catch_up));
    }
}
static void game_settling_checks_the_current_sender(void) {
    enum { LATE, REPAID, OLD_ENCODER, OLD_CONNECTION };
    for (unsigned reason=LATE;reason<=OLD_CONNECTION;++reason) {
        usb_restore_fixture(RETURN_GAME);
        fresh_report(1500);production_game_poll();
        now+=500;
        settle_send_deficit(reason==REPAID);
        if (reason==OLD_ENCODER) --output_continuity.generation;
        if (reason==OLD_CONNECTION) --output_continuity.session;
        production_game_poll(); // Also check the very poll that would admit Game Mode.
        if (reason==LATE) {
            assert(requests_150==2 && requests_game==1 && playback_game.waiting_report);
            assert(!low_latency_flush && !playback_adjust_busy(&playback_adjust));
            fresh_report(1500);production_game_poll();
            assert(!output_continuity.armed);
            now+=500;
            settle_send_deficit(false); // One live remeasurement per sender, never a loop.
            production_game_poll();
        }
        assert(requests_150==1u+(reason==LATE) && requests_game==2 && playback_game.waiting_report);
        fresh_report(1500);
        assert(low_latency_flush && starts==1 && suspends==1 && !closes);
        playback_continuity_reset(&output_continuity);
    }
}
static void zero_on_retained_usb_target_needs_a_new_normal_report(void) {
    relay_prepared_before_usb_start();defer_send=true;
    prime_with_real_packet_receipts();
    fresh_report(0);assert(!requests_150 && playback_game.waiting_tx);
    actual_send();production_game_poll();assert(playback_game.waiting_report && !requests_150);
    fresh_report(0);
    assert(requests_150==1 && queued_target==150 && !low_latency_flush);
    assert(!usb_game_verification.queued && !usb_game_verification.needed);
    fresh_report(1500);assert(playback_game.waiting_tx && requests_game==2);
    actual_send();defer_send=false;production_game_poll();
    assert(playback_game.waiting_report && !low_latency_flush);
    fresh_report(1500);production_game_poll();
    now+=499;production_game_poll();assert(requests_game==2);
    ++now;production_game_poll();assert(requests_game==3);
    fresh_report(1500);assert(low_latency_flush && requests_150==1 && !suspends);
}
#endif
static void restart_rechecks_unconfirmed_normal(void) {
    for (unsigned relay=0;relay<=1;++relay) for (unsigned busy=0;busy<=1;++busy) {
        reset_test();
        phone_active=phone_opened=phone_buffer_started=relay;
        is_usb_streaming=!relay;
        // Either the startup normal write timed out or a busy queue prevented
        // restoring a previously confirmed low target.
        playback_game=(playback_game_t){.changed=true,.target=busy ? game_buffer_ms : 150,
            .low_sent=busy,.low_latency_confirmed=busy,.restore_admitting=busy,.waiting_report=!busy};
        now+=2000;production_game_poll();
        assert(playback_game.restore_failed && !request_count);
        atomic_store(&usb_program_stamp,now+1);
        uint8_t out[8];
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);
        assert(playback_game.repairing_receiver && !playback_game.restore_failed);
        playback_idle_poll(++now);
        assert(starts==1 && resets==1);
        accept(AVDTP_SI_START,5);
        fresh_report(1500); // A delayed receipt from before Suspend cannot confirm a new write.
        assert(!request_count && playback_game.changed);
        prime_with_real_packet_receipts();
        manual_restart.program=true;playback_restart_program_sent(true);
        production_game_poll();
        assert(requests_150==1 && playback_game.waiting_report);
        fresh_report(1500);
        assert(!playback_game.changed && playback_game.phase==GAME_OFF);
        assert(request_count==1 && suspends==1 && !closes);
    }
}
static void usb_restart_retry_keeps_receiver_repair(void) {
    uint8_t out[8];
    for(unsigned late=0;late<=1;++late) {
        start_game_usb();
        atomic_store(&usb_program_stamp,now+1);
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);production_game_poll();
        assert(starts==1 && playback_game.repairing_receiver && !requests_150);
        if(late) {
            now+=PLAYBACK_TRANSITION_MS;production_game_poll();
            accept(AVDTP_SI_START,5);
        } else {
            uint8_t reject[8]={0,0,0,10,0,5,1,AVDTP_SI_START};
            signaling_command_rejected(reject,sizeof reject);
        }
        assert(manual_restart.phase==RESTART_UNCONFIRMED && !media_tracker.streaming);
        now=manual_restart.since+RESTART_RETRY_WINDOW_MS-1;
        atomic_store(&usb_program_stamp,now+1);production_game_poll();
        assert(!requests_150 && playback_game.phase==GAME_RESTORING);
        assert(dongle_playback_restart_audio(true,42,out)==DONGLE_ACCEPTED);
        production_game_poll();
        assert(suspends==1 && starts==(late ? 1u : 2u));
        if(!late)accept(AVDTP_SI_START,5);
        fresh_report(1500); // Nothing from before priming can confirm the deferred repair.
        assert(!requests_150 && playback_game.repairing_receiver);
        prime_with_real_packet_receipts();
        manual_restart.program=true;playback_restart_program_sent(true);production_game_poll();
        assert(manual_restart.phase==RESTART_SUBMITTED && requests_150==1 && playback_game.waiting_report);
        fresh_report(1500);production_game_poll();
        now+=499;production_game_poll();assert(requests_game==1);
        ++now;production_game_poll();assert(requests_game==2);
        fresh_report(game_buffer_ms*10u);
        assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush && !closes);
    }
}
static void suspended_relay_has_finite_game_admission(void) {
    for(unsigned blocked=0;blocked<=1;++blocked) {
        reset_test();a2dp_demo_timer_stop(&media_tracker);
        endpoint.state=AVDTP_STREAM_ENDPOINT_OPENED;
        phone_opened=true;playback_idle_phase=PLAYBACK_SUSPENDED;
        playback_game_request(&playback_game,true);production_game_poll();
        admission_busy=true;now=500;production_game_poll();
        assert(admission_attempts==1 && !starts);
        now=2499;admission_busy=blocked;production_game_poll();
        assert(!starts && !playback_game.failed);
        if(blocked) {
            ++now;production_game_poll();
            assert(playback_game.phase==GAME_FAILED && !request_count && !low_latency_flush);
        } else {
            assert(requests_game==1 && playback_game.waiting_report);
            fresh_report(game_buffer_ms*10u);
            assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
        }
        assert(starts==1 && playback_game.requested);
        accept(AVDTP_SI_START,5);prime_with_real_packet_receipts();
        assert(bridge_phone_ready() && now<3000 && !closes);
    }
}
static void relay_restart_restores_selected_game_before_start(void) {
    enum { SUCCESS, NORMAL_TIMEOUT, LOW_TIMEOUT, CHANGED_OWNER, OFF_DURING_REPAIR, QUEUE_BUSY, EXPIRED };
    for(unsigned path=SUCCESS;path<=EXPIRED;++path) {
        reset_test();
        phone_active=phone_opened=phone_buffer_started=true;is_usb_streaming=false;
        // A low request timed out, followed by a zero report on its normal restore.
        playback_game=(playback_game_t){.requested=true,.phase=GAME_SENT,.changed=true,
            .target=game_buffer_ms,.low_sent=true,.waiting_report=true};
        now+=2000;production_game_poll();assert(requests_150==1);
        fresh_report(0);now+=2000;production_game_poll();
        assert(playback_game.restore_failed);
        uint8_t out[8];
        assert(dongle_playback_restart_audio(true,41,out)==DONGLE_ACCEPTED);
        accept(AVDTP_SI_SUSPEND,5);
        assert(!media_tracker.streaming && playback_game.repairing_receiver);
        defer_send=true;
        fresh_report(1500); // A receipt predating the new send proves nothing.
        assert(!starts && requests_150==2 && !requests_game && playback_game.waiting_tx);
        actual_send();defer_send=false;production_game_poll();
        assert(!starts && playback_game.waiting_report);
        if(path==NORMAL_TIMEOUT) {
            fresh_report(0);now+=2000;production_game_poll();
            assert(playback_game.restore_failed && !requests_game);
        } else {
            if(path==OFF_DURING_REPAIR)playback_game_request(&playback_game,false);
            now+=1500;fresh_report(1500);
            if(path!=OFF_DURING_REPAIR) {
                production_game_poll();now+=499;production_game_poll();
                assert(!starts && !requests_game && !playback_game.changed);
                if(path==CHANGED_OWNER) {
                    ++ownership_epoch; ++now;production_game_poll();
                    assert(!starts && !requests_game && manual_restart.phase==RESTART_CANCELLED);
                    continue;
                }
                if(path==EXPIRED) {
                    now=manual_restart.since+RESTART_RELAY_GAME_MS;
                    production_game_poll();
                    assert(!starts && !requests_game && manual_restart.phase==RESTART_UNCONFIRMED);
                    continue;
                }
                if(path==QUEUE_BUSY)admission_busy=true;
                ++now;production_game_poll();
                if(path==QUEUE_BUSY) {
                    now+=1999;production_game_poll();assert(!starts);
                    ++now;production_game_poll();
                    assert(!requests_game && playback_game.phase==GAME_FAILED && !playback_game.changed);
                } else if(path==LOW_TIMEOUT) {
                    assert(!starts && requests_game==1 && playback_game.waiting_report);
                    now+=2000;production_game_poll();production_game_poll();
                    assert(!starts && requests_150==3 && playback_game.waiting_report);
                    fresh_report(1500);
                    assert(playback_game.phase==GAME_FAILED && !playback_game.changed);
                } else {
                    assert(!starts && requests_game==1 && playback_game.waiting_report);
                    now+=1500;fresh_report(game_buffer_ms*10u);
                    assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush);
                }
            } else assert(!requests_game && playback_game.phase==GAME_OFF);
        }
        assert(starts==1 && resets==1 && !media_tracker.streaming);
        accept(AVDTP_SI_START,5);
        prime_with_real_packet_receipts();
        manual_restart.program=true;playback_restart_program_sent(true);
        now+=60000;production_game_poll();
        assert(media_tracker.streaming && manual_restart.phase==RESTART_SUBMITTED);
        assert(starts==1 && suspends==1 && !closes);
        assert(playback_game.requested==(path!=OFF_DURING_REPAIR));
        if(path==SUCCESS)assert(playback_game.phase==GAME_CONFIRMED && requests_game==1 && low_latency_flush);
    }
}
static void exercise_game_buffer(void) {
    busy_usb_game_switch_is_bounded();
    capture_gets_the_last_restore_opportunity();
    usb_restart_retry_keeps_receiver_repair();
    suspended_relay_has_finite_game_admission();
    relay_restart_restores_selected_game_before_start();
    restart_rechecks_unconfirmed_normal();
    local_pause_requires_normal_buffer_before_game();
    early_zero_requires_current_healthy_usb();
    initial_usb_zero_gets_one_normal_refill();
    old_usb_loss_cannot_trim_a_new_start();
#if PLAYBACK_GAME_STEADY_PACING
    game_settling_checks_the_current_sender();
    zero_on_retained_usb_target_needs_a_new_normal_report();
    cold_game_start_keeps_the_current_usb_scope();
    const uint8_t saved_game_buffer_ms = game_buffer_ms;
    usb_reopen_between_polls_cancels_refill();
    usb_reopen_retires_each_adjustment_once();
    usb_reopen_needs_a_current_live_low_receipt();
    game_buffer_ms = saved_game_buffer_ms;
    peer_suspend_game_return_requires_fresh_receipts();
    depleted_usb_return_before_low_latency();
#endif
    live_command_preserves_usb_timing_without_clock_work();
    same_report_uses_the_configured_receiver_target();
    same_stream_repair_requires_its_own_receipt();
    off_recovery_rechecks_the_restarted_stream();
    batched_receiver_reports();
    usb_restore_has_one_recheck();
    recheck_requires_a_fresh_positive_report();
    recheck_stays_on_the_original_usb_stream();
    high_game_report_keeps_nominal_source_cadence();
    owned_receiver_normal_repair(false);owned_receiver_normal_repair(true);
    normal_refill_respects_receiver_receipt_and_sender_capacity();
    interrupted_handoff_refill_requires_post_restart_proof();
    missing_handoff_receipt_rebases_once();
    automatic_handoff_survives_old_low_target_repair();
    automatic_handoff_off_confirms_normal_on_the_returning_stream();
    automatic_return_defers_only_a_slow_owned_refill();
    failed_off_retries_once_on_fresh_owned_usb_playback();
    claimed_start_proves_buffer_only_after_media();
    claiming_defers_old_restoration_without_faking_receipt();
    post_prime_verification_uses_fresh_send_and_report();
    manual_live_on_already_uses_live_adjustment();
    enabling_while_start_is_pending_waits_for_live_audio();
    usb_game_start_and_retained_resume();
    usb_suspension_retires_only_the_old_receipt();
    superseded_buffer_writes_leave_the_control_queue();
    quick_reenable_replaces_cancelled_usb_receipt();
    enable_before_initial_usb_report_waits_for_refill();
    interrupted_off_requires_a_new_usb_write();
    interrupted_off_during_relay_or_mic_recovery();
    short_capture_during_normal_playback();
    idle_suspend_during_off_waits_for_warm_usb();
    suspend_during_explicit_release_preserves_its_normal_write();
    warm_phone_to_usb_gets_one_verification();
    interrupted_verification_never_uses_old_proof();
    cancellation_and_missing_receipts_are_bounded();
}
int main(void) {
    interrupted_restore_keeps_its_own_deadline();
    cold_restore_replacement_is_bounded();
    exercise_game_buffer();
#if PLAYBACK_GAME_STEADY_PACING
    game_buffer_ms=30;
    exercise_game_buffer();
    game_buffer_ms=15;
    exercise_game_buffer();
#endif
    puts("USB Game verification: real Start/4800-frame priming/send receipts, fresh reports, once-only live adjustment and epoch cancellation passed");
    return 0;
}
