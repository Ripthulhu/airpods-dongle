// Real Start/PCM priming/send receipt and the production Game policy block.
#define USB_GAME_VERIFICATION_TEST
#define main existing_idle_suite_main
#include "playback_idle_test.c"
#undef main

enum { ABOVE_TARGET_ADJUSTS = PLAYBACK_GAME_TARGET_MS == 60 };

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
#define DONGLE_ACCEPTED 0
static bool aacp_mic_uplink_active(void) {return false;}
static uint32_t aacp_receive_buffer_serial(void) {return buffer_serial;}
static uint16_t aacp_receive_buffer_last(void) {return buffer_last;}
static void actual_send(void) {
    assert(queued_target==PLAYBACK_GAME_TARGET_MS || queued_target==150);
    buffer_last=queued_target;++buffer_serial;queued_target=0;
    playback_game_observe_send(&playback_game,now,buffer_serial,buffer_last,delay_revision);
    playback_usb_verify_sent();
}
static unsigned aacp_receive_buffer(uint16_t target) {
    assert(target==PLAYBACK_GAME_TARGET_MS || target==150);
    ++admission_attempts;if(admission_busy)return 1;
    ++request_count;if(target==PLAYBACK_GAME_TARGET_MS)++requests_game;else ++requests_150;
    queued_target=target;if(!defer_send)actual_send();return DONGLE_ACCEPTED;
}
static void playback_adjust_cancel_stream(a2dp_media_sending_context_t *context,uint32_t time,uint8_t interval) {
    assert(context==&media_tracker);(void)time;(void)interval;
    playback_adjust_cancel(&playback_adjust);
}
#include "usb_game_verification.inc"

static void reset_test(void) {
    fixture();playback_usb_verify_cancel();
    control_session=1;delay_revision=buffer_serial=request_count=requests_game=requests_150=0;
    mic_prepare_serial=0;reported_delay=UINT16_MAX;buffer_last=queued_target=0;
    defer_send=admission_busy=false;control_ready=selected_bonded=game_eligible=true;admission_attempts=0;
}
static void fresh_report(uint16_t delay) {
    reported_delay=delay;++delay_revision;delay_arrived_ms=++now;production_game_poll();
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
        if(game) {
            assert(!request_count);now+=500;production_game_poll();
            assert(requests_game==1 && !requests_150);
        } else assert(requests_150==1 && !requests_game);
        assert(playback_game.waiting_report && !playback_game.failed);
        uint32_t sent=playback_game.sent_since;
        fresh_report(0); // The pre-media zero report never confirms or renews a command.
        assert(playback_game.waiting_report && playback_game.sent_since==sent);
        fresh_report(game?1380:1500);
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
        assert(request_count==1 && starts==1 && !suspends && !closes);
    }
}
static void claiming_defers_old_restoration_without_faking_receipt(void) {
    const uint16_t targets[] = {PLAYBACK_GAME_TARGET_MS, 150};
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
static void automatic_return_defers_only_a_slow_owned_refill(void) {
    for (unsigned automatic=0;automatic<2;++automatic) {
        claim_game_fixture(true);
        accept(AVDTP_SI_START,5);
        audio_owned=true;claim_pending=false;
        if (automatic) dongle_playback_handoff_returned();
        dongle_playback_ownership_changed(true);production_game_poll();
        prime_with_real_packet_receipts();now+=500;production_game_poll();
        assert(requests_game==1 && playback_game.waiting_report);
        unsigned deficit = ABOVE_TARGET_ADJUSTS ? 26u : 12u;
        fresh_report((PLAYBACK_GAME_TARGET_MS-deficit)*10u);
        assert(playback_adjust.pending && playback_adjust.interval==9 &&
               playback_adjust.goal_frames==(deficit-10u)*48u && playback_adjust.automatic_refill==(automatic!=0));
        playback_adjust_start(&playback_adjust,now);
        for (unsigned n=0;n<45 && playback_adjust.running;++n) {
            now+=10;playback_adjust_sent(&playback_adjust,480,now,true);
        }
        if (!automatic) {assert(playback_adjust.running && !playback_adjust.deferred);continue;}
        assert(playback_adjust.deferred && !playback_adjust.failed && !playback_adjust.running);
        production_game_poll();now+=11000;production_game_poll();
        assert(playback_game.phase==GAME_CONFIRMED && low_latency_flush && requests_game==1 && !requests_150);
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
        prime_with_real_packet_receipts();fresh_report(250); // Prior owner's delay.
        if (outcome==NO_SEND) defer_send=true;
        now+=500;production_game_poll();
        assert(requests_game==1 && !low_latency_flush);
        now+=2000;production_game_poll();
        assert(requests_150==1 && requests_game==1 && !low_latency_flush);
        if (outcome==NO_SEND) {assert(playback_game.failed);continue;}
        assert(!playback_game.failed && playback_game.waiting_report);
        if (outcome==NO_NORMAL_REPORT) {
            now+=2000;production_game_poll();
            assert(playback_game.failed && playback_game.restore_failed && requests_game==1);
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
        fresh_report(250); // A valid new receipt can carry the same numeric delay.
        if (outcome==BUSY_GAME_QUEUE) {
            assert(requests_game==1 && !playback_game.failed);
            now+=2000;production_game_poll();assert(playback_game.failed);
            admission_busy=false;now+=100;production_game_poll();
            assert(requests_game==1 && !low_latency_flush);
            continue;
        }
        assert(requests_game==2 && requests_150==1 && playback_game.waiting_report);
        assert(!playback_adjust_busy(&playback_adjust) && !low_latency_flush);
        if (outcome==NO_GAME_REPORT) {
            now+=2000;production_game_poll();
            assert(playback_game.failed && requests_game==2 && requests_150==2);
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
        production_game_poll();now+=500;production_game_poll();fresh_report(PLAYBACK_GAME_TARGET_MS*10);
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
        fresh_report((PLAYBACK_GAME_TARGET_MS-12u)*10u);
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
        playback_game=(playback_game_t){.requested=true,.changed=true,.target=PLAYBACK_GAME_TARGET_MS,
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
        if (cycle==2) {
            assert(requests_150==1 && playback_game.repairing_receiver && playback_game.waiting_report);
            fresh_report(0);assert(playback_game.waiting_report);
            fresh_report(1500);assert(!playback_game.repairing_receiver);
            production_game_poll();
        } else assert(!requests_150);
        now+=499;production_game_poll();assert(requests_game==cycle-1);
        ++now;production_game_poll();assert(requests_game==cycle && playback_game.waiting_report);
        fresh_report(0);assert(!low_latency_flush && playback_game.waiting_report);
        fresh_report(PLAYBACK_GAME_TARGET_MS*10);assert(low_latency_flush && playback_game.phase==GAME_CONFIRMED);
        // Retaining the running AVDTP stream across a brief player pause keeps its receipt.
        set_usb_streaming(false);production_game_poll();set_usb_streaming(true);production_game_poll();
        now+=600;production_game_poll();assert(requests_game==cycle && requests_150==cycle-1 && low_latency_flush);
        if (cycle==1) {
            set_usb_streaming(false);production_game_poll();now+=1000;production_game_poll();
            assert(suspends==1 && playback_idle_phase==PLAYBACK_SUSPENDING);
            accept(AVDTP_SI_SUSPEND,5);production_game_poll();
            assert(!low_latency_flush && playback_game.repairing_receiver && !requests_150);
            now+=4000;production_game_poll();assert(request_count==1);
            set_usb_streaming(true);
        }
    }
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
static void suspend_during_explicit_release_preserves_its_normal_write(void) {
    for (unsigned sent_first=0;sent_first<2;++sent_first) {
        reset_test();set_usb_streaming(true);
        playback_game_request(&playback_game,true);production_game_poll();
        now+=500;production_game_poll();fresh_report(PLAYBACK_GAME_TARGET_MS*10);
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
    playback_game=(playback_game_t){.requested=true,.changed=true,.target=PLAYBACK_GAME_TARGET_MS,.phase=GAME_CONFIRMED};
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
    const unsigned attempts=admission_attempts;admission_busy=false;
    now+=5000;production_game_poll();assert(admission_attempts==attempts && requests_game==1);
    relay_prepared_before_usb_start();prime_with_real_packet_receipts();
    now+=2000;production_game_poll();assert(playback_game.failed && requests_game==2);
    now+=2000;production_game_poll();now+=5000;production_game_poll();assert(requests_game==2 && requests_150<=1);
}
static void normal_refill_respects_receiver_receipt_and_sender_capacity(void) {
    enum { NEW_NORMAL, LEAVING_GAME, MISSING_REPORT, HEALTHY };
    for (unsigned path=NEW_NORMAL;path<=HEALTHY;++path) {
        reset_test();set_usb_streaming(true);playback_media_sent();
        if (path==LEAVING_GAME) {
            playback_game=(playback_game_t){.changed=true,.target=PLAYBACK_GAME_TARGET_MS,.low_latency_confirmed=true};
        }
        production_game_poll();assert(requests_150==1 && playback_game.waiting_report);
        if (path==MISSING_REPORT) {
            now+=2001;production_game_poll();
            assert(playback_game.restore_failed && playback_game.phase==GAME_FAILED);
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
    now+=2000;production_game_poll();assert(playback_game.restore_failed);

    audio_owned=false;dongle_playback_ownership_changed(false);
    assert(playback_game.repairing_receiver && !playback_game.restore_failed);
    fresh_report(1100);assert(requests_150==1 && playback_game.changed);
    if (relay) {set_usb_streaming(false);phone_opened=phone_active=true;}
    audio_owned=true;dongle_playback_ownership_changed(true);
    // Both paths can already be sending when the repaired control session opens.
    media_tracker.streaming=is_streaming=true;playback_idle_phase=PLAYBACK_RUNNING;
    playback_pcm.primed_on_wire=true;
    selected_bonded=false;production_game_poll();assert(requests_150==1);
    selected_bonded=true;endpoint.l2cap_media_cid=0;production_game_poll();assert(requests_150==1);
    endpoint.l2cap_media_cid=0x40;cur_active_device[0]^=1;production_game_poll();assert(requests_150==1);
    cur_active_device[0]^=1;defer_send=true;production_game_poll();
    assert(requests_150==2 && playback_game.waiting_tx);
    fresh_report(1100);assert(playback_game.waiting_tx);
    actual_send();assert(playback_game.waiting_report);
    fresh_report(0);fresh_report(UINT16_MAX);fresh_report(7000);
    assert(playback_game.changed && playback_game.waiting_report);
    // Arrived within the deadline; the worker did not run until after it.
    reported_delay=1100;++delay_revision;delay_arrived_ms=now+100;now+=2500;
    production_game_poll();
    assert(!playback_game.changed && !playback_game.low_sent && !playback_game.repairing_receiver);
    assert(playback_game.phase==GAME_OFF && !playback_adjust_busy(&playback_adjust));
    for(unsigned i=0;i<5;++i){now+=500;production_game_poll();}
    assert(requests_150==2 && requests_game==1);
}
static void high_game_report_keeps_nominal_source_cadence(void) {
#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
    const uint16_t reports[] = {5260,UINT16_MAX-1u};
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
int main(void) {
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
    suspend_during_explicit_release_preserves_its_normal_write();
    warm_phone_to_usb_gets_one_verification();
    interrupted_verification_never_uses_old_proof();
    cancellation_and_missing_receipts_are_bounded();
    puts("USB Game verification: real Start/4800-frame priming/send receipts, fresh reports, once-only live adjustment and epoch cancellation passed");
    return 0;
}
