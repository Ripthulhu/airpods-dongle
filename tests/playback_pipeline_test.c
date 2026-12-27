// Exercise the production PCM ingress/read, timer, encoding preparation and worker together.
#include <stdlib.h>
#define PLAYBACK_PIPELINE
#include "playback_timing_test.c"
#include "../src/realtime_metrics.h"

static uint32_t generated,encoded,previous;
static uint64_t ingress_fraction;
static int drift_ppm;
static unsigned encode_cost,blocked_until;
static unsigned filter_cost,drift_extra_cost,loop_cost;
static unsigned timer_phase;
static unsigned unlocked_timer_callbacks, encode_timer_callbacks;
static unsigned request_wait,next_wait;
static void pipeline_request(void) {
    if(request_wait && now>=next_wait) {
        // Match the measured send-wait clock, which starts before the last encode.
        blocked_until=media_tracker.send_wait_start+request_wait;
        next_wait=now+500;
    }
}
static bool check_sequence,have_previous;
static bool usb_jitter,variable_cost;
static unsigned delayed_frames;
static unsigned sink_frames,sink_underruns;
static bool sink_started;
static unsigned batch_limit,batch_packets,batch_frames,last_local_send;
static bool hold_audio;
static unsigned phone_arrivals,phone_queued,phone_decode_due,phone_decoded;
static bool phone_decoding,phone_output_ready;
static unsigned phone_priming_left,phone_priming_encoded;
static bool precise_input_fixture;
static bool waveform_fixture,waveform_float,waveform_antiphase,waveform_sub_lsb;
static unsigned waveform_burst_end;
static float waveform_dither;
static double waveform_hz[2];
static float waveform_output[48000*10][2];
static unsigned waveform_frames;
static unsigned transition_cost,transition_jobs;
static unsigned transition_hundredths,waveform_encoder_hundredths;
static unsigned transition_remainder,waveform_encoder_remainder;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
static uint32_t (*host_scheduled_rate)(uint32_t request);
#endif
static int16_t encoder_sample_s16(unsigned index) {
    return cur_codec==4?playback_pcm_quantize((float)encoder_pcm.q31[index]/2147483648.0f):encoder_pcm.s16[index];
}
static bool encoder_matches_s16(const int16_t *expected,unsigned count) {
    for(unsigned i=0;i<count;++i)if(encoder_sample_s16(i)!=expected[i])return false;
    return true;
}
#ifdef PLAYBACK_REAL_PHONE
static void phone_pipeline_encoded(const int16_t *pcm,unsigned frames);
#endif

static void pipeline_received(unsigned frames) {
    last_local_send=now;
    if(batch_limit) {
        assert(frames==480 && batch_packets<batch_limit);
        ++batch_packets;batch_frames+=frames;
        if(hold_audio && batch_packets<batch_limit)return;
        if(hold_audio)frames=batch_frames;
    }
    sink_frames+=frames;
    if(sink_frames>=2880)sink_started=true; // Receiver starts with the requested 60 ms reserve.
}

static int16_t signal(uint32_t frame) {
    uint32_t phase=frame%48000u;
    return (int16_t)(phase<24000u?(int32_t)phase-12000:36000-(int32_t)phase);
}
static void ingress(unsigned frames) {
    int16_t input[100];
    assert(frames<=50);
    if(waveform_fixture) {
        float samples[100];
        for(unsigned i=0;i<frames;++i) {
            double phase=(double)generated++*6.2831853071795864769/48000.0;
            samples[2*i]=waveform_sub_lsb?0.125f+0x1p-20f:
                (float)(0.3*sin(phase*waveform_hz[0]));
            samples[2*i+1]=waveform_antiphase?-samples[2*i]:
                (float)(0.3*sin(phase*waveform_hz[1]));
            if (waveform_burst_end && (generated > waveform_burst_end || generated <= waveform_burst_end - 30u*48u)) {
                samples[2*i] = generated & 1u ? waveform_dither : -waveform_dither;
                samples[2*i+1] = -samples[2*i];
            }
            input[2*i]=playback_pcm_quantize(samples[2*i]);
            input[2*i+1]=playback_pcm_quantize(samples[2*i+1]);
        }
        if(waveform_float)audio_slot_push_float(samples,(uint16_t)frames);
        else audio_slot_push_samples(input,(uint16_t)frames);
        return;
    }
    for(unsigned i=0;i<frames;++i) {
        input[2*i]=signal(generated++);
        input[2*i+1]=(int16_t)-input[2*i];
    }
    audio_slot_push_samples(input,(uint16_t)frames);
}
static void phone_ingress(unsigned frames) {
    int16_t input[256];
    while(frames) {
        unsigned count=frames>128?128:frames;
        for(unsigned i=0;i<count;++i) {
            input[2*i]=signal(generated++);input[2*i+1]=(int16_t)-input[2*i];
        }
        playback_pcm_push_measured(input,count);frames-=count;
    }
}
static void advance(unsigned ms) {
    while(ms--) {
        ++now;
        if(sink_started) {
            if(sink_frames<48) {++sink_underruns;sink_frames=0;}
            else sink_frames-=48;
        }
        // Unlike the old locked encode, the new job lets Bluetooth timers run.
        if(!bt_locked && media_tracker.streaming &&
           (int32_t)(now-media_tracker.audio_timer.timeout-timer_phase)>=0) {
            assert(!bt_locked);++unlocked_timer_callbacks;
            if(encode_in_progress)++encode_timer_callbacks;
            bt_locked=true;avdtp_audio_timeout_handler(&media_tracker.audio_timer);bt_locked=false;
        }
        if(phone_active) {
            if(now%15u==0)++phone_arrivals; // 720-frame LHDC packets.
            if(now%20u==0) {
                phone_queued+=phone_arrivals;phone_arrivals=0;
                assert(phone_queued<=8);
            }
            if(phone_decoding && now>=phone_decode_due) {
                --phone_queued;++phone_decoded;phone_decoding=false;phone_output_ready=true;
            }
            if(!phone_decoding && !phone_output_ready && phone_queued) {
                phone_decoding=true;phone_decode_due=now+(phone_decoded%10u?8u:14u);
            }
            continue;
        }
#if AIRPODS_USB_EXPLICIT_FEEDBACK
        uint32_t host_rate = playback_usb_feedback_read(&usb_clock, time_us_32());
        if (host_scheduled_rate) host_rate = host_scheduled_rate(host_rate);
        ingress_fraction += (uint64_t)host_rate * (1000000 + drift_ppm);
        const uint64_t denominator = (uint64_t)65536 * 1000000;
        unsigned frames = (unsigned)(ingress_fraction / denominator);
        ingress_fraction %= denominator;
#else
        ingress_fraction+=(uint64_t)48*(1000000+drift_ppm);
        unsigned frames=(unsigned)(ingress_fraction/1000000u);
        ingress_fraction%=1000000u;
#endif
        delayed_frames+=frames;
        if(usb_jitter && (now%17==0 || now%29==0))continue;
        while(delayed_frames) {
            unsigned chunk=delayed_frames>49?49:delayed_frames;
            ingress(chunk);delayed_frames-=chunk;
        }
    }
}
static unsigned waveform_fractional_ms(unsigned hundredths,unsigned *remainder) {
    *remainder+=hundredths;
    unsigned whole=*remainder/100;
    *remainder%=100;
    return whole;
}
static void pipeline_encode(AACENC_BufDesc *input,AACENC_InArgs *args) {
    int16_t checked[2048];
    assert(input->bufElSizes[0]==(encoder_job.codec==4?4:2));
    assert(args->numInSamples<=2048);
    if(waveform_fixture) {
        const int32_t *wide=input->bufs[0];
        unsigned frames=args->numInSamples/2;
        assert(input->bufElSizes[0]==4 && !bt_locked && !pcm_locked);
        if(playback_adjust.running) {
            ++transition_jobs;
            advance(transition_cost+waveform_fractional_ms(transition_hundredths,&transition_remainder));
        }
        assert(waveform_frames+frames<=sizeof(waveform_output)/sizeof(waveform_output[0]));
        for(unsigned i=0;i<frames;++i)for(unsigned channel=0;channel<2;++channel)
            waveform_output[waveform_frames+i][channel]=(float)((double)wide[2*i+channel]/2147483648.0);
        waveform_frames+=frames;encoded+=frames;
        advance((variable_cost?5u+now%4u:encode_cost)+
            waveform_fractional_ms(waveform_encoder_hundredths,&waveform_encoder_remainder));
        return;
    }
    if(precise_input_fixture) {
        const int32_t *wide=input->bufs[0];
        assert(input->bufElSizes[0]==4 && input->bufSizes[0]==3840 && args->numInSamples==960);
        for(unsigned i=0;i<480;++i) {
            int32_t expected=i<PLAYBACK_FILTER_DELAY?0:268435456+((i-PLAYBACK_FILTER_DELAY)%8+1)*2048;
            assert(wide[2*i]==expected && wide[2*i+1]==-expected);
        }
        encoded+=480;
        return;
    }
    const int16_t *pcm=input->bufs[0];
    if(input->bufElSizes[0]==4) {
        const int32_t *wide=input->bufs[0];
        for(unsigned i=0;i<args->numInSamples;++i)checked[i]=playback_pcm_quantize((float)wide[i]/2147483648.0f);
        pcm=checked;
    }
#ifdef PLAYBACK_REAL_PHONE
    phone_pipeline_encoded(pcm,args->numInSamples/2);
    encoded+=args->numInSamples/2;
#else
    for(unsigned i=0;i<args->numInSamples/2;++i) {
        assert(pcm[2*i+1]==-pcm[2*i]);
        if(phone_priming_left) {
            assert(pcm[2*i]==0);--phone_priming_left;++phone_priming_encoded;
        } else if(phone_active || call_active) {
            assert(pcm[2*i]==signal(encoded-phone_priming_encoded+playback_metrics.pcm_drops));
        } else if(check_sequence) {
            int expected=encoded<PLAYBACK_FILTER_DELAY?0:signal(encoded-PLAYBACK_FILTER_DELAY);
            assert(pcm[2*i]==expected);
        } else if(have_previous && encoded>64) {
            int delta=pcm[2*i]-(int)previous;
            if(delta< -2 || delta>2)fprintf(stderr,"discontinuity ms=%u encoded=%u sample=%u delta=%d phase=%u interval=%u used=%u debt=%u drops=%u zeros=%u recoveries=%u\n",
                now,encoded,i,delta,playback_pcm.fraction,playback_adjust_interval(&playback_adjust),playback_pcm.used,
                media_tracker.samples_ready,playback_metrics.pcm_drops,playback_metrics.pcm_underflows,playback_trace.stats[TRACE_RECOVERIES]);
            assert(delta>= -2 && delta<=2);
        }
        previous=(uint32_t)(int32_t)pcm[2*i];have_previous=true;++encoded;
    }
    advance(variable_cost?5u+now%4u:encode_cost);
#endif
}
static void pipeline_filter_cost(void) {
    advance(filter_cost+(encoder_resample.rate==655360u?0:drift_extra_cost));
}
static void fixture(int ppm) {
    waveform_fixture=waveform_sub_lsb=false;
    transition_cost=transition_jobs=0;
    transition_hundredths=waveform_encoder_hundredths=0;
    transition_remainder=waveform_encoder_remainder=0;
    initialize(4,480,324,10,986);
    memset(&manual_restart,0,sizeof(manual_restart));
    owner_visit=0; game_session=control_session; control_ready=true; restart_current=false;
    is_usb_streaming=true;phone_active=phone_buffer_started=false;
    playback_game=(playback_game_t){.changed=true,.target=60};
    memset(&playback_pcm,0,sizeof(playback_pcm));
    memset(&playback_trace,0,sizeof(playback_trace));
    assert(playback_pcm_reset(&playback_pcm,audio_slot_capacity(),false));
    playback_pcm.primed_on_wire=true;
    playback_usb_clock_reset(&usb_clock);
    usb_recovery_drops=generated=encoded=previous=0;
    ingress_fraction=0;drift_ppm=ppm;encode_cost=5;blocked_until=0;
    filter_cost=drift_extra_cost=loop_cost=0;
    timer_phase=0;
    unlocked_timer_callbacks=encode_timer_callbacks=0;
    request_wait=next_wait=0;
    check_sequence=ppm==0;have_previous=false;
    usb_jitter=variable_cost=false;delayed_frames=0;
#if AIRPODS_USB_EXPLICIT_FEEDBACK
    host_scheduled_rate = NULL;
#endif
    sink_frames=sink_underruns=0;sink_started=false;
    batch_limit=batch_packets=batch_frames=last_local_send=0;hold_audio=false;
    phone_priming_left=phone_priming_encoded=0;
    for(unsigned i=0;i<20;++i)ingress(48);
    media_tracker.audio_timer.context=&media_tracker;
    media_tracker.audio_timer.timeout=10;
    playback_encoder_stamp();
}
static void pipeline_step(bool finish_pair) {
    uint32_t started=now*1000u;
    dongle_playback_encode_complete();
    if (finish_pair && dongle_playback_prepare_duplex_pair()) {
        assert(media_tracker.codec_num_frames==1 && !send_requested);
        complete_test_encode();
        assert(send_requested && media_tracker.codec_num_frames==2);
    }
    unsigned encoded_before=encode_calls;
    if(phone_active && phone_output_ready) {
        phone_ingress(720);phone_output_ready=false;
    }
    if((int32_t)(now-media_tracker.audio_timer.timeout-timer_phase)>=0)
        avdtp_audio_timeout_handler(&media_tracker.audio_timer);
    if(send_requested && (int32_t)(now-blocked_until)>=0) {
        send_requested=false;
        a2dp_demo_send_media_packet();
    }
    playback_audio_work(now);
    bt_locked=false;dongle_playback_encode_run();bt_locked=true;
    assert(encode_calls-encoded_before<=1); // Can-send callbacks cannot recursively encode.
    advance(loop_cost);
    advance(realtime_loop_idle_us(started,now*1000u,false)/1000u);
}
static void step(void) { pipeline_step(false); }
static void startup_keeps_one_filter_phase(void) {
    for(unsigned floating=0;floating<2;++floating) {
        fixture(0);
        playback_pcm_clear(&playback_pcm,7680);
        playback_pcm.priming=PLAYBACK_PRIMING_FRAMES;
        playback_pcm.primed_on_wire=false;
        for(unsigned packet=0;packet<30;++packet) {
            int16_t integer[96];float real[96];
            for(unsigned i=0;i<48;++i) {
                int16_t sample=(int16_t)((packet*48u+i+1u)*8u);
                integer[2*i]=sample;integer[2*i+1]=(int16_t)-sample;
                real[2*i]=((float)sample+0.25f)/32768.0f;real[2*i+1]=-real[2*i];
            }
            if(floating)audio_slot_push_float(real,48);
            else audio_slot_push_samples(integer,48);
        }
        playback_usb_clock_t before=usb_clock;
        for(unsigned block=0;block<10;++block) {
            audio_pcm_read(480);
            for(unsigned i=0;i<960;++i)assert(encoder_sample_s16(i)==0);
        }
        assert(!playback_pcm.priming && playback_pcm.used==1440);
        assert(memcmp(&before,&usb_clock,sizeof(before))==0);
        playback_media_sent(); // The last primer AU now gets its own send receipt.
        for(unsigned block=0;block<3;++block) {
            audio_pcm_read(480);
            for(unsigned i=0;i<480;++i) {
                unsigned position=block*480u+i;
                int16_t expected=position<PLAYBACK_FILTER_DELAY?0:
                    (int16_t)((position-PLAYBACK_FILTER_DELAY+1u)*8u);
                assert(encoder_sample_s16(2*i)==expected && encoder_sample_s16(2*i+1)==-expected);
            }
        }
        assert(!playback_metrics.pcm_underflows);
    }
}
static void fractional_shortage_keeps_filter(void) {
    static playback_pcm_t reference;
    static playback_resample_t work;
    for(unsigned floating=0;floating<2;++floating) {
        fixture(0);
        playback_pcm_clear(&playback_pcm,7680);
        playback_pcm.primed_on_wire=true;
        // This phase is reached after twelve 480-frame +976 ppm reads.
        playback_pcm.fraction=409600;
        usb_clock.rate_q16=65600;
        for(unsigned i=0;i<PLAYBACK_FILTER_TAPS;++i) {
            float value=(float)(1000+8*((int)i-(int)PLAYBACK_FILTER_TAPS))/32768.0f;
            playback_pcm.history[2*i]=value;playback_pcm.history[2*i+1]=-value;
        }
        int16_t integer[1000],expected[960],last;
        float real[1000];
        for(unsigned i=0;i<480;++i) {
            integer[2*i]=(int16_t)(1000+8*i);integer[2*i+1]=-integer[2*i];
            real[2*i]=((float)integer[2*i]+0.375f)/32768.0f;real[2*i+1]=-real[2*i];
        }
        if(floating)audio_slot_push_float(real,480);
        else audio_slot_push_samples(integer,480);
        reference=playback_pcm;
        // Independent shortage oracle: insert one explicitly counted zero input
        // frame, then use the existing strict (enough-input) FIR path.
        const int16_t zero[2]={0};
        playback_pcm_push(&reference,zero,1);
        assert(playback_pcm_prepare_resample(&reference,&work,480,65600u*10u));
        playback_pcm_render(&work,expected);
        audio_pcm_read(480);
        assert(encoder_matches_s16(expected,960));
        assert(encoder_sample_s16(0)>=876 && encoder_sample_s16(0)<=878); // Raw fallback began at 1000.
        assert(playback_pcm.used==0 && playback_pcm.fraction==reference.fraction);
        assert(memcmp(playback_pcm.history,reference.history,sizeof(reference.history))==0);
        assert(playback_metrics.pcm_underflows==1 && playback_trace.stats[TRACE_ACTIVE_ZERO]==1);
        last=encoder_sample_s16(958);
        for(unsigned i=0;i<500;++i) {
            integer[2*i]=(int16_t)(1000+8*(480+i));integer[2*i+1]=-integer[2*i];
            real[2*i]=((float)integer[2*i]+0.375f)/32768.0f;real[2*i+1]=-real[2*i];
        }
        if(floating) {
            audio_slot_push_float(real,500);playback_pcm_push_float(&reference,real,500);
        } else {
            audio_slot_push_samples(integer,500);playback_pcm_push(&reference,integer,500);
        }
        assert(playback_pcm_prepare_resample(&reference,&work,480,usb_clock.rate_q16*10u));
        playback_pcm_render(&work,expected);
        audio_pcm_read(480);
        assert(encoder_matches_s16(expected,960));
        assert(encoder_sample_s16(0)-last>=4 && encoder_sample_s16(0)-last<=12); // Former rawâ†’FIR jump was -115.
        assert(playback_metrics.pcm_underflows==1 && playback_trace.stats[TRACE_ACTIVE_ZERO]==1);
    }
}
static void measured_cpu_budget(void) {
    fixture(0);
    // Hardware reached 7.9 ms encode and 9.6 ms including PCM/other work.
    encode_cost=8;filter_cost=1;loop_cost=1;
    while(now<30000)step();
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_trace.stats[TRACE_RECOVERIES] && !sink_underruns);
    assert(encoded>=1439000u);
}
static void steady_and_stalls(void) {
    for(unsigned cost=5;cost<=8;cost+=3) {
        fixture(0);encode_cost=cost;
        for(unsigned stall=1;stall<=40;++stall) {
            unsigned end=now+200;
            while(now<end)step();
            blocked_until=now+stall;
            end=now+300;
            while(now<end)step();
            assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
            assert(!usb_recovery_drops && playback_pcm.used<=PLAYBACK_USB_ACTIVE_LIMIT);
            assert(!sink_underruns);
        }
    }
}
static void clock_drift(void) {
    const int rates[]={0,100,-100,500,-500};
    for(unsigned i=0;i<5;++i) {
        fixture(rates[i]);
        while(now<600000)step();
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
        assert(playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT && playback_pcm.used>240);
        assert(!sink_underruns);
        assert(encoded>28000000u);
    }
}
static void late_usb_worker_reclaims_drift_time(void) {
    fixture(500);
    usb_clock.fill_q8=(PLAYBACK_USB_RESERVE+480u)*256;
    usb_clock.rate_q16=65600u;
    playback_pcm.fraction=307200u;
    for (unsigned i=0;i<40;++i) ingress(48);
    const unsigned owed[]={960,720,600};
    for (unsigned i=0;i<3;++i) {
        media_tracker.samples_ready=owed[i];
        assert(audio_pcm_read(480)==480);
        assert(encoder_resample.fraction==307200u);
        assert(encoder_resample.rate==(i<2?655360u:656000u));
    }
    const int rates[]={500,-500};
    for (unsigned i=0;i<2;++i) {
        fixture(rates[i]);
        allow_recovery=true;encode_cost=6;filter_cost=1;drift_extra_cost=3;loop_cost=1;
        usb_clock.rate_q16=rates[i]>0?65600u:65472u;
        playback_pcm.fraction=307200u;
        unsigned held=0,restored=0;
        bool previous=false;
        while (now<90000 && media_tracker.streaming) {
            step();
            if (!previous && usb_clock.catching_up) ++held;
            if (previous && !usb_clock.catching_up) ++restored;
            previous=usb_clock.catching_up;
        }
        assert(held && restored);
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
        assert(!sink_underruns && !playback_metrics.recoveries);
        assert(eld_packets>=8996 && eld_packets<=9001);
    }
}
static void delayed_timer_clock(void) {
    const int rates[]={500,-500};
    for(unsigned i=0;i<2;++i) {
        fixture(rates[i]);timer_phase=3;
        while(now<600000)step();
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!sink_underruns && !playback_trace.stats[TRACE_RECOVERIES]);
    }
}
static void deferred_timer_retains_rtp_sequence(void) {
    fixture(0);
    encode_cost=4;
#ifdef PLAYBACK_SDK_RTP
    sdk_check_sequence=true;
#endif
    while(eld_packets<20 && now<300)step();
    assert(eld_packets==20);
    while(now<media_tracker.audio_timer.timeout)advance(1);
    avdtp_audio_timeout_handler(&media_tracker.audio_timer);
    assert(media_tracker.samples_ready==PLAYBACK_ELD_FRAME_SAMPLES);
    uint32_t clock_receipt=media_tracker.time_audio_data_sent;
    // USB keeps supplying PCM while the next audio timer callback is delayed.
    // The worker can consume its existing credit before that timer catches up.
    timer_phase=60;
    advance(40);
    assert(media_tracker.time_audio_data_sent==clock_receipt);
    assert(playback_pcm.used>=3u*PLAYBACK_ELD_FRAME_SAMPLES);
    while(eld_packets<21 && now<320)step();
    assert(eld_packets==21 && media_tracker.samples_ready==0);
    assert(media_tracker.time_audio_data_sent==clock_receipt);
    assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
    assert(!rtp_skipped_numbers);
    // Once the timer runs, the retained source time is still repaid by real AUs.
    timer_phase=0;
    while(eld_packets<121 && now<1500)step();
    assert(eld_packets==121 && !rtp_skipped_numbers);
    assert(!playback_metrics.recoveries && !playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
}
static void send_wait_after_encoding(void) {
    fixture(0);encode_cost=8;filter_cost=1;timer_phase=3;
    while(now<1000)step();
    request_wait=40;
    while(now<10000)step();
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!sink_underruns && !playback_trace.stats[TRACE_RECOVERIES]);
    assert(playback_trace.stats[TRACE_SEND_WAIT_US]<=41000u);
    assert(encode_timer_callbacks>0); // The production callback ran during unlocked FDK work.
}
static void usb_normal_encoder_crosses_headroom(void) {
    fixture(0);
    receiver_buffer_ms=150;
    reported_delay=1500;
    playback_game=(playback_game_t){.target=150};
    encode_cost=4;
    while (eld_packets<110 && now<1300) step();
    assert(eld_packets==110 && !send_requested);
    while (now<media_tracker.audio_timer.timeout) advance(1);
    // USB continues during a late poll. The last USB push of the 4 ms
    // unlocked encode used to discard 192 frames before publication.
    advance(70);
    step();
    assert(time_us_32()-media_last_sent_us==80000u);
    assert(atomic_load(&encoder_job.state)==ENCODE_DONE);
    assert(!playback_metrics.pcm_drops && !usb_recovery_drops);
    assert(playback_usb_finish_pending_grant(true) && !playback_usb_finish_pending_grant(false));
    ++usb_playback_revision;
    assert(!playback_usb_finish_pending_grant(true));
    --usb_playback_revision;
    reported_delay=899;
    assert(!playback_usb_finish_pending_grant(true));
    reported_delay=1500;
    while (eld_packets<211 && now<3000) step();
    assert(eld_packets==211 && !playback_metrics.recoveries && !rtp_skipped_numbers);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
}
static void usb_late_worker_start(unsigned cost, uint16_t delay, int ppm) {
    fixture(ppm);
    allow_recovery=true;
    receiver_buffer_ms=150;
    reported_delay=delay;
    playback_game=(playback_game_t){.target=150};
    encode_cost=cost;
#ifdef PLAYBACK_SDK_RTP
    sdk_check_sequence=true;
#endif
    aaceld_frame_sequence=eld_sequence=2048-110;
    while (eld_packets<110 && now<1300) step();
    assert(eld_packets==110 && eld_sequence==2048 && !send_requested);
    while (now<media_tracker.audio_timer.timeout) advance(1);
    sink_started=true;
    sink_frames=150*48;
    sink_underruns=0;
}

static void usb_normal_prepared_handoff(void) {
    enum { ON_TIME, LATE_GRANT, USB_EDGE };
    for (unsigned fault=ON_TIME;fault<=USB_EDGE;++fault) {
        usb_late_worker_start(4,1500,0);
        blocked_until=media_last_sent_us/1000u+(fault==LATE_GRANT?91u:90u);
        advance(73);
        avdtp_audio_timeout_handler(&media_tracker.audio_timer);
        // Stop after the debit, before the fixture would run the unlocked encoder.
        playback_audio_work(now);
        assert(atomic_load(&encoder_job.state)==ENCODE_PREPARED && !send_requested);
        assert(time_us_32()-media_last_sent_us==79000u);
        unsigned booked=media_tracker.samples_ready;
        if (fault==USB_EDGE) ++usb_playback_revision;
        advance(1); // USB interrupts the handoff at 80 ms.
        assert(media_tracker.samples_ready==booked && !playback_usb_finish_pending_grant(false));
        if (fault==USB_EDGE) {
            assert(!playback_usb_finish_pending_grant(true) && playback_metrics.pcm_drops);
            complete_test_encode();
            assert(encoder_job.cancelled && !send_requested && !media_tracker.codec_storage_count);
            assert(eld_packets==110);
            continue;
        }
        assert(playback_usb_finish_pending_grant(true) && !playback_metrics.pcm_drops);
        complete_test_encode();
        while (media_tracker.streaming && eld_packets<211 && now<3000) step();
        assert(!rtp_skipped_numbers);
        if (fault==LATE_GRANT) {
            assert(playback_metrics.recoveries && eld_packets==110);
        } else {
            assert(eld_packets==211 && eld_units==211 && !playback_metrics.recoveries);
            assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !sink_underruns);
        }
    }
}

static void usb_late_encode_grant(void) {
    // The encoder finishes before the next worker poll. Exercise both an
    // inline L2CAP grant and one dispatched just after publication.
    for (unsigned immediate=0;immediate<2;++immediate) {
        for (unsigned age=90;age<=96;++age) {
            usb_late_worker_start(4,1500,0);
            unsigned last=media_last_sent_us, rtp=media_tracker.rtp_timestamp;
            advance(73);
            avdtp_audio_timeout_handler(&media_tracker.audio_timer);
            playback_audio_work(now);
            assert(atomic_load(&encoder_job.state)==ENCODE_PREPARED && time_us_32()-last==79000u);
            advance(age-79u-encode_cost);
            synchronous_request=immediate;
            complete_test_encode();
            assert(time_us_32()-last==age*1000u);
            if (!immediate) {
                assert(send_requested);
                if (age==91) {
                    unsigned loss=usb_recovery_drops;
                    usb_recovery_drops=media_tracker.usb_trim_credit;
                    assert(playback_repair_grant()); // Still eligible for trim.
                    usb_recovery_drops=loss;
                    ++owner_visit;
                    assert(playback_repair_grant()); // A different ownership epoch.
                    --owner_visit;
                }
                send_requested=false;
                a2dp_demo_send_media_packet();
            }
            assert(!rtp_skipped_numbers && !playback_metrics.recoveries);
            if (age==90) {
                assert(eld_packets==111 && media_tracker.rtp_timestamp==rtp+480);
                assert(!playback_metrics.pcm_drops);
            } else {
                assert(usb_recovery_drops>media_tracker.usb_trim_credit);
                assert(eld_packets==110 && media_tracker.rtp_timestamp==rtp && media_last_sent_us==last);
                playback_audio_work(now);
                assert(eld_packets==110 && playback_metrics.recoveries==1);
            }
        }
    }
}

static void pipeline_audio_work(uint32_t time) {
    dongle_playback_encode_complete();
    playback_audio_work(time);
    complete_test_encode();
}
#define playback_audio_work pipeline_audio_work
static void usb_normal_late_timer_and_worker(void) {
    // Both timer and worker miss a poll. USB keeps arriving. Only the
    // timer can debit the clock, even when ingress retains the ninth unit.
    const struct { unsigned cost, hold, delay; } ok[]={{4,71,910},{4,73,1500},{6,75,950}};
    for (unsigned i=0;i<sizeof(ok)/sizeof(ok[0]);i++) {
        usb_late_worker_start(ok[i].cost,ok[i].delay,0);
        unsigned booked=media_tracker.samples_ready;
        advance(ok[i].hold);
        assert(media_tracker.samples_ready==booked && !playback_metrics.pcm_drops);
        while (media_tracker.streaming && eld_packets<211 && now<3000) step();
        assert(eld_packets==211 && eld_units==211 && !rtp_skipped_numbers);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_metrics.recoveries && !sink_underruns);
    }

    // USB can lead or lag by a few samples. A grant at 90 ms still
    // works across the unit wrap, a grant at 91 ms still misses.
    for (int ppm=-150;ppm<=150;ppm+=300) {
        for (unsigned gap=90;gap<=91;gap++) {
            usb_late_worker_start(4,1500,ppm);
            blocked_until=media_last_sent_us/1000u+gap;
            advance(73);
            assert(!playback_metrics.pcm_drops);
            while (media_tracker.streaming && eld_packets<211 && now<3000) step();
            if (gap==90) {
                assert(eld_packets==211 && eld_units==211 && !rtp_skipped_numbers);
                assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
                assert(!playback_metrics.recoveries && !sink_underruns);
            } else {
                assert(playback_metrics.recoveries && eld_packets==110);
            }
        }
    }

    // Check both the ordinary reserve floor and the receiver margin
    // again before the worker gets its turn.
    usb_late_worker_start(4,910,0);
    advance(71);
    const unsigned due=81*48;
    assert(playback_pcm.used==due+960 && playback_usb_normal_catchup_limit(due,false)==due);
    playback_pcm.used=due+840;
    assert(playback_usb_normal_catchup_limit(due,false)==due);
    --playback_pcm.used;
    assert(!playback_usb_normal_catchup_limit(due,false));
    playback_pcm.used=due+960;
    reported_delay=909;
    assert(!playback_usb_normal_catchup_limit(due,false));
    step();
    assert(playback_metrics.recoveries && eld_packets==110);

    enum { SHORT, RETIRED, OBSOLETE, OFFLINE, SESSION, REVISION, OWNER, MIC, GAME, BUSY, AGE };
    for (unsigned fault=SHORT;fault<=AGE;fault++) {
        usb_late_worker_start(4,1500,0);
        advance(70);
        assert(!playback_metrics.pcm_drops);
        if (fault==SHORT) reported_delay=909;
        if (fault==RETIRED) playback_game.report_retired=true;
        if (fault==OBSOLETE) playback_game.receipt_obsolete=true;
        if (fault==OFFLINE) control_ready=false;
        if (fault==SESSION) ++control_session;
        if (fault==REVISION) ++usb_playback_revision;
        if (fault==OWNER) ++owner_visit;
        if (fault==MIC) mic_usb_receiving=true;
        if (fault==GAME) playback_game.requested=true;
        if (fault==BUSY) atomic_store(&encoder_job.state,ENCODE_RUNNING);
        advance(fault==AGE ? 4 : 1);
        if (fault==BUSY) atomic_store(&encoder_job.state,ENCODE_IDLE);
        assert(playback_metrics.pcm_drops);
    }
}

// Measure from the previous send, not from the later can-send request.
// 9B47 consumes the low 11 bits of the Apple unit number on this receive path.
static void usb_normal_grant_across_unit_wrap(void) {
    const unsigned intervals[] = {80, 89, 90, 91, 125};
    for (unsigned i=0; i<sizeof(intervals)/sizeof(intervals[0]); ++i) {
        fixture(0);
        allow_recovery=true;
        receiver_buffer_ms=150;
        reported_delay=1500;
        playback_game=(playback_game_t){.target=150};
        aaceld_frame_sequence=eld_sequence=2048-110;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        encode_cost=4;
        while (eld_packets<110 && now<1300) step();
        assert(eld_packets==110 && eld_sequence==2048 && !send_requested);
        uint32_t previous_us=media_last_sent_us;
        uint32_t timestamp=media_tracker.rtp_timestamp;
        blocked_until=previous_us/1000u+intervals[i];
        while (media_tracker.streaming && eld_packets==110 && now<1500) step();
        // In this loop the grant runs before the worker's deadline check.
        if (intervals[i]<=90) {
            assert(media_last_sent_us-previous_us==intervals[i]*1000u);
            assert(eld_packets==111 && media_tracker.rtp_timestamp==timestamp+480);
            while (media_tracker.streaming && eld_packets<211 && now<3000) step();
            assert(eld_packets==211 && eld_units==211 && !playback_metrics.recoveries);
            assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        } else {
            assert(!media_tracker.streaming && playback_metrics.recoveries==1);
            assert(eld_packets==110 && eld_units==110);
        }
        assert(!rtp_skipped_numbers);
    }
}
// Hold the worker before it prepares one unit, or hold the same unit's can-send callback.
static void compare_eld_waits(void) {
    for (unsigned game = 0; game <= 1; ++game) {
        uint32_t gaps[2];
        for (unsigned after = 0; after <= 1; ++after) {
            fixture(0);
            playback_game.changed = game != 0;
            playback_game.requested = playback_game.low_latency_confirmed = game != 0;
            playback_game.target = game ? 60 : 150;
            playback_game.phase = game ? GAME_CONFIRMED : GAME_OFF;
#ifdef PLAYBACK_SDK_RTP
            // Start the outer counter near wrap; the first Apple unit is already 4095.
            sdk_check_sequence = true;
#endif
            encode_cost = 4;
            late_packet.state = LATE_PACKET_ARMED;
            while (eld_packets < 20 && now < 300) step();
            assert(eld_packets == 20 && late_packet.previous_valid && !send_requested);
            uint32_t pressure = bitrate_pressure;
            while (now < media_tracker.audio_timer.timeout) advance(1);
            assert(!playback_encoder_busy() && !media_tracker.codec_storage_count);
            if (after) {
                blocked_until = now + 100;
                while (!send_requested && now < blocked_until) step();
                assert(send_requested && media_tracker.codec_num_frames == 1);
                blocked_until = late_packet.request_us / 1000u + 40;
            } else {
                advance(40); // USB input continues while the encoder worker is unscheduled.
            }
            while (eld_packets == 20 && now < 300) step();
            assert(eld_packets == 21 && late_packet.state == LATE_PACKET_CAPTURED);
            uint32_t before_prepare = late_packet.prepare_us - late_packet.previous_us;
            uint32_t after_ready = late_packet.submitted_us - late_packet.request_us;
            gaps[after] = late_packet.submitted_us - late_packet.previous_us;
            assert(after ? (before_prepare < 10000u && after_ready == 40000u)
                         : (before_prepare >= 40000u && after_ready < 2000u));
            assert(bitrate_pressure - pressure == after); // Only the wait for a send grant counts.
            assert(late_packet.encode_end_us - late_packet.encode_start_us == 4000u);
            assert(late_packet.rtp - late_packet.previous_rtp == 480);
            if (!after) {
                // This was a late worker, not missing source audio: full old units
                // remain both in the PCM ring and on the source clock.
                assert(late_packet.debt_frames>=960 && late_packet.pcm_used>=late_packet.debt_frames);
                assert(media_tracker.samples_ready>=PLAYBACK_ELD_FRAME_SAMPLES);
                assert(!rtp_skipped_numbers && !playback_metrics.pcm_underflows);
            }
            unsigned following = eld_packets;
            while (eld_packets < following + 100 && now < 1500) step();
            assert(eld_packets == following + 100 && eld_units == eld_packets);
#ifdef PLAYBACK_SDK_RTP
            sdk_check_sequence = false;
#endif
            assert(!playback_metrics.recoveries && !playback_metrics.pcm_drops);
            printf("ELD %s 40ms %s: gap %uus, before prepare %uus, after ready %uus, "
                   "100 following packets, %u recoveries\n",
                   game ? "game" : "normal", after ? "after ready" : "before encode",
                   gaps[after], before_prepare, after_ready, playback_metrics.recoveries);
#ifdef PLAYBACK_SDK_RTP
            printf("  Pinned SDK headers verified through wrap: %u skipped outer numbers, "
                   "continuous Apple units and timestamps\n", sdk_expected_offset);
#endif
        }
        assert(gaps[0] == gaps[1]);
    }
}
#ifdef PLAYBACK_SDK_RTP
enum retry_scope { RETRY_PROMPT, RETRY_EXPIRED, RETRY_NEW_ENCODER, RETRY_NEW_SESSION, RETRY_NEW_USB };
static void sdk_refused_delayed_packet(enum retry_scope route) {
    fixture(0);
    encode_cost=4;
    while (eld_packets<20 && now<300) step();
    assert(eld_packets==20);
    while (now<media_tracker.audio_timer.timeout) advance(1);
    advance(40);
    blocked_until=now+100;
    while (!send_requested && now<blocked_until) step();
    assert(send_requested && media_tracker.codec_num_frames==1);
    assert(media_tracker.samples_ready>=PLAYBACK_ELD_FRAME_SAMPLES);
    uint32_t timestamp=media_tracker.rtp_timestamp;
    uint16_t apple=aaceld_frame_sequence;
    uint16_t payload_size=media_tracker.codec_storage_count;
    uint8_t payload[sizeof(media_tracker.codec_storage)];
    memcpy(payload,media_tracker.codec_storage,payload_size);
    sdk_check_sequence=true;
    send_requested=false;
    send_failures=1;
    a2dp_demo_send_media_packet();
    assert(!send_failures && eld_packets==20 && media_tracker.codec_ready_to_send==2);
    assert(media_tracker.rtp_timestamp==timestamp && aaceld_frame_sequence==apple);
    assert(media_tracker.codec_storage_count==payload_size &&
           !memcmp(payload,media_tracker.codec_storage,payload_size));
    uint16_t size;
    const uint8_t *wire=rtp_sdk_test_last_packet(&size);
    assert(size>=16 && ((wire[2]<<8)|wire[3])==SDK_RTP_FIRST+19);
    if (route != RETRY_PROMPT) {
        if (route == RETRY_EXPIRED) {
            advance(playback_game.target+1u);
            allow_recovery=true;
            playback_audio_work(now);
            assert(!media_tracker.streaming && playback_metrics.recoveries==1);
        } else {
            if (route == RETRY_NEW_ENCODER) playback_encoder_invalidate();
            if (route == RETRY_NEW_SESSION) ++control_session;
            if (route == RETRY_NEW_USB) ++usb_playback_revision;
            a2dp_demo_send_media_packet();
            assert(!media_tracker.codec_storage_count && !media_tracker.codec_ready_to_send);
            assert(playback_work_pending);
        }
        assert(eld_packets==20);
        assert(media_tracker.rtp_timestamp==timestamp && aaceld_frame_sequence==apple);
        assert(((wire[2]<<8)|wire[3])==SDK_RTP_FIRST+19);
        return;
    }
    advance(5);
    blocked_until=0;
    a2dp_demo_send_media_packet();
    assert(eld_packets==21 && media_tracker.rtp_timestamp==timestamp+PLAYBACK_ELD_FRAME_SAMPLES);
    wire=rtp_sdk_test_last_packet(&size);
    assert(size==12u+payload_size && !memcmp(wire+12,payload,payload_size));
    while (eld_packets<121 && now<1500) step();
    assert(eld_packets==121 && playback_metrics.send_failures==1 && !playback_metrics.recoveries);
    sdk_check_sequence=false;
}
#endif
static void seven_packets_in_a_sixty_ms_receiver_window(void) {
    for(unsigned delayed=0;delayed<2;++delayed) {
        fixture(0);encode_cost=0;
        while(eld_packets<20 && now<1000)step();
        assert(eld_packets==20 && sink_started && !sink_underruns);
        unsigned start=last_local_send,submitted=eld_packets,rtp=media_tracker.rtp_timestamp;
        // Both controllers report seven credits together after 70 ms. Only one held the audio.
        hold_audio=delayed;batch_limit=7;
        while(batch_packets<7 && now<start+80)step();
        assert(last_local_send-start==70 && batch_packets==7 && batch_frames==7*480);
        assert(eld_packets-submitted==7 && media_tracker.rtp_timestamp-rtp==7*480);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !send_failures);
        assert(!playback_trace.stats[TRACE_RECOVERIES]);
        assert(sink_underruns==(delayed?10u:0u));
    }
}
static void timer_interrupts_respect_bluetooth_lock(void) {
    fixture(0);bt_locked=true;advance(11);
    assert(!unlocked_timer_callbacks && media_tracker.audio_timer.timeout==10);
    bt_locked=false;advance(1);bt_locked=true;
    assert(unlocked_timer_callbacks==1 && media_tracker.audio_timer.timeout==20);
}
static void usb_bursts_at_steady_queue_limit(void) {
    const unsigned bursts[][3]={{5,0,2724},{22,0,2730},{46,48,2670}};
    for(unsigned i=0;i<sizeof(bursts)/sizeof(bursts[0]);++i) {
        fixture(0);encode_cost=6;filter_cost=1;
        while(now<1100)step();
        dongle_playback_encode_complete();
        while(playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT) {
            unsigned needed=PLAYBACK_USB_ACTIVE_LIMIT-playback_pcm.used;
            ingress(needed<48?needed:48);
        }
        // Recreate the three pre-recovery snapshots, including the already owed output.
        media_tracker.samples_ready=bursts[i][2];media_tracker.time_audio_data_sent=now;
        check_sequence=false; // The FIFO clock may adjust; the fixture still checks every sample for a jump.
        sink_frames=12u*48u;sink_started=true;sink_underruns=0;
        ingress(bursts[i][0]);
        if(bursts[i][1])ingress(bursts[i][1]);
        assert(playback_pcm.used==PLAYBACK_USB_ACTIVE_LIMIT+bursts[i][0]+bursts[i][1]);
        unsigned sent=emitted,end=now+450;
        while(now<end)step();
        assert(emitted-sent>=450u*48u && playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT);
        assert(!sink_underruns && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!usb_recovery_drops && !playback_metrics.recoveries && !playback_trace.stats[TRACE_DEBT_DROP]);
    }
}
static void usb_retained_debt_can_catch_up(void) {
    fixture(0);encode_cost=6;filter_cost=1;allow_recovery=true;
    while(now<1100)step();
    blocked_until=now+25;
    while(!send_requested && now<blocked_until)step();
    assert(send_requested);
    // Replay the measured mean debt per restart, with the corresponding PCM still buffered.
    for(unsigned fill=playback_pcm.used;fill<4080;fill+=48)ingress(48);
    assert(playback_pcm.used>=4080);
    media_tracker.samples_ready=2971;
    media_tracker.time_audio_data_sent=now;
    check_sequence=false;
    playback_audio_work(now);
    assert(media_tracker.streaming && media_tracker.samples_ready==2971);
    blocked_until=now;
    unsigned sent=emitted,end=now+450;
    while(now<end)step();
    assert(emitted-sent>=450u*48u && playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT);
    assert(media_tracker.samples_ready<2u*PLAYBACK_ELD_FRAME_SAMPLES);
    assert(!sink_underruns && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_trace.stats[TRACE_DEBT_DROP] && !playback_metrics.recoveries);
    assert(!playback_trace.last_usb_recovery);
}
static void usb_duplex_bursts(void) {
    const unsigned bursts[][2]={{192,3408},{288,3504},{336,3504},{480,3840}};
    for (unsigned i=0;i<sizeof(bursts)/sizeof(*bursts);++i) {
        fixture(0);allow_recovery=true;mic_usb_receiving=true;
        playback_game=(playback_game_t){.target=150};
        while(now<1100)step();
        dongle_playback_encode_complete();
        unsigned start_packets=eld_packets;
        // The PC's microphone and stereo encoder are already making progress.
        // Feed every USB sample in order, even those briefly above 4,320 frames.
        unsigned peak=4320+bursts[i][0];
        for(unsigned left=peak-playback_pcm.used;left;) {
            unsigned count=left<48?left:48;
            ingress(count);
            left-=count;
        }
        assert(playback_pcm.used==peak && !usb_recovery_drops && !playback_metrics.pcm_drops);
        media_tracker.samples_ready=bursts[i][1];
        media_tracker.time_audio_data_sent=now;
        unsigned credit=media_tracker.usb_trim_credit;
        playback_audio_work(now);
        assert(media_tracker.streaming && !playback_metrics.recoveries &&
               media_tracker.usb_trim_credit==credit);
        // The USB clock steers gently towards its target while it drains.
        // Each outgoing stereo sample is still checked for chronological continuity.
        check_sequence=false;
        unsigned end=now+400;
        while(now<end)step();
        assert(eld_packets-start_packets>=40 && playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows &&
               !playback_metrics.recoveries && !playback_trace.stats[TRACE_DEBT_DROP]);
    }
}
static void usb_duplex_limits(void) {
    enum { NO_MIC, LOW_DELAY, PRIMING, ADJUSTING, STALE, EXPIRED, RETRY,
           NO_PCM, EXCESS_DEBT, EXCESS_INPUT };
    for (unsigned fault=NO_MIC;fault<=EXCESS_INPUT;++fault) {
        fixture(0);allow_recovery=true;now=100;
        mic_usb_receiving=fault!=NO_MIC;
        playback_game=(playback_game_t){.target=fault==LOW_DELAY?60:150};
        playback_pcm.primed_on_wire=fault!=PRIMING;
        if (fault==ADJUSTING) playback_adjust_request(&playback_adjust,250,60);
        playback_transport_stale=fault==STALE;
        media_tracker.codec_ready_to_send=fault==RETRY?2:0;
        media_tracker.usb_trim_credit=0;
        media_tracker.sent_valid=true;
        media_last_sent_us=time_us_32()-(fault==EXPIRED?40000u:3000u);
        const unsigned cap=fault==PRIMING?PLAYBACK_USB_MIN_FRAMES:
            fault>=NO_PCM?4800u:4320u;
        unsigned peak=fault==NO_PCM?3407u:fault==EXCESS_DEBT?4800u:cap+1u;
        for(unsigned left=peak-playback_pcm.used;left;) {
            unsigned n=left<48?left:48;ingress(n);left-=n;
        }
        bool trimmed=peak>cap;
        assert(playback_pcm.used==(trimmed?cap:peak));
        assert(playback_metrics.pcm_drops==(trimmed?1u:0u));
        if (fault==PRIMING) {
            assert(!usb_recovery_drops && !playback_metrics.recoveries);
            continue;
        }
        media_tracker.samples_ready=fault==EXCESS_DEBT?3841u:3408u;
        playback_audio_work(now);
        assert(!media_tracker.streaming && suspend_recovery_pending &&
               playback_metrics.recoveries==1);
    }
}
static void usb_duplex_deadline_slope(void) {
    // At 48 kHz the two pre-restart captures accumulated 1,872 frames of
    // debt in 370 ms and 2,352 in 680 ms. A service interval of 11 ms per
    // 10 ms AU falls between them. The 7 ms encoder cost is the measured
    // duplex mean. The other 4 ms represent aggregate pipeline and loop work.
    for (unsigned sustained=0;sustained<2;++sustained) {
        fixture(0);allow_recovery=true;mic_usb_receiving=true;
        playback_game=(playback_game_t){.target=150};
        while(now<1100)step();
        unsigned begin=now, units=eld_units;
        encode_cost=7;filter_cost=1;loop_cost=3;
        while(now-begin<370 && media_tracker.streaming)step();
        // A grouped send can leave one encoded unit waiting at the sample boundary.
        unsigned elapsed=now-begin, produced=eld_units-units+media_tracker.codec_num_frames;
        assert(media_tracker.streaming && !playback_metrics.recoveries);
        assert(media_tracker.codec_num_frames<=1);
        assert(1000u*produced>=88u*elapsed && 1000u*produced<=94u*elapsed);
        assert(media_tracker.samples_ready>=960 && playback_pcm.used>=media_tracker.samples_ready);
        if (sustained) {
            // Once the FIFO clips, legitimate sample discontinuities are expected.
            waveform_fixture=true;waveform_frames=0;
            waveform_hz[0]=440;waveform_hz[1]=997;
            while(now-begin<2000 && media_tracker.streaming)step();
            assert(!media_tracker.streaming && suspend_recovery_pending &&
                   playback_metrics.recoveries==1 && playback_trace.stats[TRACE_DEBT_DROP]);
            waveform_fixture=false;
        } else {
            encode_cost=5;filter_cost=1;loop_cost=1;
            unsigned end=now+1000;
            while(now<end)step();
            assert(eld_units-units>=(now-begin)/10-1 && media_tracker.samples_ready<960);
            assert(media_tracker.streaming && !playback_metrics.recoveries &&
                   !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        }
    }
}
static void usb_duplex_recovery_warm(void) {
    fixture(0);allow_recovery=mic_usb_receiving=true;
    playback_game=(playback_game_t){.target=150};
    while(now<1100)step();
    unsigned sent=eld_packets;
    while(eld_packets==sent)step();
    dongle_playback_encode_complete();
    assert(media_tracker.usb_duplex_catchup);
    // Dropped source samples cause a legitimate waveform discontinuity.
    waveform_fixture=true;waveform_frames=0;encode_cost=0;
    waveform_hz[0]=440;waveform_hz[1]=997;
}

static void usb_duplex_two_stalls(unsigned cost, unsigned first, unsigned gap, unsigned second) {
    fixture(0);
    allow_recovery=mic_usb_receiving=true;
    playback_game=(playback_game_t){.target=150};
    while (eld_packets<32 && now<400) step();
    assert(eld_packets==32 && eld_units==32 && sink_started);
    sink_frames=150u*48u;
    unsigned begin=now;
    encode_cost=cost;filter_cost=1;loop_cost=3;
    blocked_until=begin+first;
    while (now-begin<first+gap && media_tracker.streaming) pipeline_step(true);
    blocked_until=begin+first+gap+second;
    while (now-begin<650 && media_tracker.streaming) pipeline_step(true);
    assert(media_tracker.streaming && !playback_metrics.recoveries && !sink_underruns);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(eld_units>=32+60 && !rtp_skipped_numbers && media_tracker.rtp_timestamp==eld_units*480u);
}

static void usb_duplex_pair_before_controls(void) {
    // As in the slope control, each 7 ms encode needs 1 ms of preparation
    // and a full control turn costs 3 ms. Allow one such turn per held pair.
    fixture(0);allow_recovery=mic_usb_receiving=true;
    playback_game=(playback_game_t){.target=150};
    while(now<1100)step();
    unsigned begin=now, units=eld_units, packets=eld_packets;
    encode_cost=7;filter_cost=1;loop_cost=3;
    while(now-begin<5000 && media_tracker.streaming) pipeline_step(true);
    assert(media_tracker.streaming && !playback_metrics.recoveries &&
           !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(eld_units-units>=495 && eld_packets-packets<eld_units-units);
    assert(media_tracker.samples_ready<4*PLAYBACK_ELD_FRAME_SAMPLES);
    // Holding another pair with only one overdue AU can bring the recovery
    // check ahead of the second grant, even when the previous pair was slow.
    usb_duplex_two_stalls(5,30,80,56);
    usb_duplex_two_stalls(7,20,115,51);
    enum { MIC_CLOSED, REPLACED, LOW_SENT, WRONG_RECEIVER, EXPIRED, OWNER_LOST, PENDING, NO_DEBT };
    for (unsigned fault=MIC_CLOSED;fault<=NO_DEBT;++fault) {
        usb_duplex_recovery_warm();
        while (playback_pcm.used<2400) ingress(48);
        media_tracker.samples_ready=1440;
        playback_audio_work(now);
        assert(!send_requested && media_tracker.codec_num_frames==1);
        if (fault==MIC_CLOSED) mic_usb_receiving=false;
        if (fault==REPLACED) ++usb_playback_revision;
        if (fault==LOW_SENT) playback_game.low_sent=true;
        if (fault==WRONG_RECEIVER) receiver_buffer_ms=60;
        if (fault==EXPIRED) packet_oldest_us=time_us_32()-12000;
        if (fault==OWNER_LOST) audio_owned=false;
        if (fault==PENDING) media_tracker.codec_ready_to_send=1;
        if (fault==NO_DEBT) media_tracker.samples_ready=959;
        unsigned before=playback_pcm.used;
        assert(!dongle_playback_prepare_duplex_pair() && !playback_encoder_busy());
        assert(playback_pcm.used==before);
    }
    fixture(0);
}

static void usb_duplex_batches_only_overdue_audio(void) {
    enum { TWO_OVERDUE, ONE_OVERDUE, MIC_CLOSED, WRONG_RECEIVER };
    for (unsigned scenario = TWO_OVERDUE; scenario <= WRONG_RECEIVER; ++scenario) {
        usb_duplex_recovery_warm();
        while (playback_pcm.used < 2400) ingress(48);
        media_tracker.samples_ready = scenario == ONE_OVERDUE ? 960 : 1440;
        media_tracker.time_audio_data_sent = now;
        if (scenario == MIC_CLOSED) mic_usb_receiving = false;
        if (scenario == WRONG_RECEIVER) receiver_buffer_ms = 60;
        playback_audio_work(now);
        assert(media_tracker.codec_num_frames == 1);
        unsigned units = scenario == TWO_OVERDUE ? 2 : 1;
        if (scenario == TWO_OVERDUE) {
            assert(!send_requested);
            playback_audio_work(now);
        }
        if (!send_requested) playback_audio_work(now);
        assert(media_tracker.codec_num_frames == units);
        assert(send_requested);
        uint32_t previous_rtp = media_tracker.rtp_timestamp, before = eld_packets;
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(media_tracker.rtp_timestamp == previous_rtp + units * 480 && eld_packets == before + 1);
    }
}
static void usb_duplex_recovery_burst(unsigned retained, unsigned lost, unsigned due) {
    assert(retained>=playback_pcm.used);
    for(unsigned n=retained+lost-playback_pcm.used;n;) {
        unsigned add=n<48?n:48;ingress(add);n-=add;
    }
    assert(playback_pcm.used==retained && usb_recovery_drops==lost);
    // Prior successful small trims may already have spent the ordinary allowance.
    // The hardware trace does not publish its current value.
    media_tracker.usb_trim_credit=0;
    media_tracker.samples_ready=due;media_tracker.time_audio_data_sent=now;
}
static void usb_duplex_publication_expires(void) {
    // Keep capture requested while the mic output FIFO stops accepting PCM.
    // Leave the full 20 ms running reserve above every outstanding deadline.
    for (unsigned retained=4752; retained<=4800; retained+=48) {
        for (unsigned age=149; age<=150; ++age) {
            usb_duplex_recovery_warm();
            mic_last_publication=now+1-age;
            usb_duplex_recovery_burst(retained,0,retained-PLAYBACK_USB_RESERVE);
            media_tracker.usb_trim_credit=480;
            ++now;
            assert(usb_mic_requested() && aacp_mic_usb_receiving()==(age==149));
            ingress(48);
            media_tracker.samples_ready+=48;
            media_tracker.time_audio_data_sent=now;
            unsigned lost=retained+48-4800;
            assert(playback_pcm.used==4800 && usb_recovery_drops==lost);
            encode_cost=5;
            playback_audio_work(now);
            assert(media_tracker.streaming && media_tracker.usb_trim_credit==480-lost);
            assert(playback_pcm.used>=media_tracker.samples_ready+PLAYBACK_USB_RESERVE);
            unsigned end=now+500;
            while (now<end && media_tracker.streaming) step();
            assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_underflows);
            assert(playback_metrics.pcm_drops==lost && playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT);
            assert(!media_tracker.usb_duplex_retained_epoch);
        }
    }

    enum { NEVER_ADMITTED, NEW_CAPTURE, NEW_STREAM, EXPIRED, OVERLOADED };
    for (unsigned fault=NEVER_ADMITTED; fault<=OVERLOADED; ++fault) {
        usb_duplex_recovery_warm();
        mic_last_publication=now-149;
        unsigned retained=fault==NEVER_ADMITTED?4320:4752;
        usb_duplex_recovery_burst(retained,0,retained-PLAYBACK_USB_RESERVE);
        if (fault==NEW_CAPTURE) ++repair_mic;
        if (fault==NEW_STREAM) playback_encoder_invalidate();
        if (fault==EXPIRED) {
            now=media_last_sent_us/1000u+40u;
            media_last_sent_us=time_us_32()-1000u; // A later send cannot extend the old deadline.
        } else ++now;
        ingress(48);
        if (fault!=OVERLOADED) {
            assert(playback_pcm.used==4320 && usb_recovery_drops==retained+48-4320);
            continue;
        }
        media_tracker.samples_ready+=48;
        media_tracker.time_audio_data_sent=now;
        encode_cost=14;
        unsigned end=now+100;
        while (now<end && media_tracker.streaming) step();
        assert(!media_tracker.streaming && playback_metrics.recoveries==1);
    }
}

static void usb_duplex_recovery_from_live_trace(void) {
    // seq 682 and 2900 of the PC's duplex trace.
    const unsigned retained[]={4800,4752}, lost[]={192,0};
    for (unsigned i=0;i<2;++i) {
        usb_duplex_recovery_warm();
        unsigned before=playback_metrics.pcm_drops;
        usb_duplex_recovery_burst(retained[i],lost[i],3888);
        playback_audio_work(now);
        assert(media_tracker.streaming && !suspend_recovery_pending && !playback_metrics.recoveries);
        assert(!media_tracker.usb_duplex_catchup);
        assert(playback_metrics.pcm_drops==before+lost[i]);
        assert(playback_trace.stats[TRACE_DEBT_DROP]==(lost[i]?48u:0u));
        unsigned matched=0;
        for(unsigned j=0;j<playback_trace.count;++j) {
            playback_trace_event_t e=playback_trace.events[j];
            if(e.kind!=TRACE_USB_DUPLEX_CATCHUP)continue;
            assert(e.a==lost[i] && e.b==3888);++matched;
        }
        assert(matched==1);
        assert(media_tracker.samples_ready==3888u-(lost[i]?48u:0u)-480u);
        unsigned finish=now+1200,sent=eld_packets;
        while(now<finish)step();
        assert(media_tracker.streaming && !playback_metrics.recoveries &&
               !playback_metrics.pcm_underflows && eld_packets>=sent+120);
    }
}
static void usb_duplex_recovery_finishes_held_pair(void) {
    enum { HELD, NO_TOKEN, GRANT_WAIT, STALE_GRANT, STALE_AU, NEW_LOSS, SHORT_PCM,
           REPLACED, LOW_TARGET, FULL_PACKET };
    for (unsigned scenario = HELD; scenario <= FULL_PACKET; ++scenario) {
        usb_duplex_recovery_warm();
        usb_duplex_recovery_burst(2400, 0, 1440);
        playback_audio_work(now);
        assert(!send_requested && media_tracker.codec_storage_count && media_tracker.codec_num_frames == 1);
        // At 84.689 s the first AU was 8 ms old, with a successful send 9 ms ago.
        usb_duplex_recovery_burst(scenario == NEW_LOSS ? 4800 : 4752, scenario == NEW_LOSS ? 48 : 0, 3936);
        media_tracker.usb_trim_credit = 19;
        packet_oldest_us = time_us_32() - (scenario == STALE_AU ? 12000u : 8000u);
        media_last_sent_us = time_us_32() - (scenario == STALE_GRANT ? 12000u : 9000u);
        if (scenario == NO_TOKEN) media_tracker.usb_duplex_catchup = 0;
        if (scenario == GRANT_WAIT) media_tracker.codec_ready_to_send = 1;
        if (scenario == SHORT_PCM) playback_pcm_limit(&playback_pcm, 3935);
        if (scenario == REPLACED) ++usb_playback_revision;
        if (scenario == LOW_TARGET) playback_game.low_sent = true;
        if (scenario == FULL_PACKET) media_tracker.codec_num_frames = 2;
        playback_audio_work(now);
        if (scenario != HELD) {
            assert(!media_tracker.streaming && playback_metrics.recoveries == 1);
            continue;
        }
        assert(media_tracker.streaming && !playback_metrics.recoveries && !media_tracker.usb_duplex_catchup);
        assert(media_tracker.usb_trim_credit == 19 && !playback_trace.stats[TRACE_DEBT_DROP]);
        assert(media_tracker.samples_ready == 3936 - 480 && playback_pcm.used >= PLAYBACK_USB_RESERVE);
        assert(send_requested && media_tracker.codec_num_frames == 2);
        uint32_t previous_rtp = media_tracker.rtp_timestamp;
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(media_tracker.rtp_timestamp == previous_rtp + 960 && !media_tracker.usb_duplex_catchup);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    }
}
static void usb_duplex_recovery_drains_after_first_send(void) {
    enum { DRAINING, GROWING, NEW_LOSS, EXPIRED };
    for (unsigned scenario = DRAINING; scenario <= EXPIRED; ++scenario) {
        usb_duplex_recovery_warm();
        usb_duplex_recovery_burst(4800, 192, 4176);
        playback_audio_work(now);
        assert(media_tracker.streaming && !media_tracker.usb_duplex_catchup);
        assert(playback_trace.stats[TRACE_DEBT_DROP] == 192);
        playback_audio_work(now);
        assert(send_requested && media_tracker.codec_storage_count);
        advance(8);
        unsigned sent = eld_packets;
        send_requested = false;
        a2dp_demo_send_media_packet();
        assert(eld_packets == sent + 1);

        // The live sender still owed 3936 frames after its next accepted AU.
        unsigned owed = scenario == GROWING ? 4032u : 3936u;
        usb_duplex_recovery_burst(4752, 0, owed);
        if (scenario == EXPIRED) advance(40);
        if (scenario == NEW_LOSS) {
            ingress(48);
            ingress(48);
            assert(usb_recovery_drops == 48);
        }
        playback_audio_work(now);
        if (scenario == DRAINING) {
            assert(media_tracker.streaming && !playback_metrics.recoveries);
            assert(playback_trace.stats[TRACE_DEBT_DROP] == 192);
            assert(media_tracker.samples_ready == 3936 - 480);
            assert(playback_metrics.pcm_drops == 192);
            unsigned end = now + 250;
            while (now < end) step();
            assert(media_tracker.streaming && !playback_metrics.recoveries);
            assert(!playback_metrics.pcm_underflows);
        } else {
            assert(!media_tracker.streaming && playback_metrics.recoveries == 1);
        }
    }
}

static void usb_duplex_recovery_requires_healthy_send(void) {
    enum { UNHEALED, HEALED, WRONG_RECEIVER, MIC_ENDED, EXPIRED, RECONFIGURED,
           TOO_MUCH_LOSS, TOO_MUCH_DEBT, MISSING_LOOKAHEAD, RESTORE_FAILED };
    for (unsigned test=UNHEALED;test<=RESTORE_FAILED;++test) {
        usb_duplex_recovery_warm();
        if (test<=HEALED) {
            usb_duplex_recovery_burst(4800,192,3888);
            playback_audio_work(now);
            assert(!media_tracker.usb_duplex_catchup && media_tracker.streaming);
            unsigned sent=eld_packets;
            while(eld_packets==sent)step();
            // A radio acceptance while still deep in backlog cannot rearm it.
            assert(!media_tracker.usb_duplex_catchup);
            if (test==HEALED) {
                unsigned end=now+400;
                while(now<end && !media_tracker.usb_duplex_catchup) step();
                assert(media_tracker.usb_duplex_catchup);
            }
            dongle_playback_encode_complete();
        }
        usb_duplex_recovery_burst(4800,test==TOO_MUCH_LOSS?481:192,
                                 test==TOO_MUCH_DEBT?4321:3888);
        if (test==WRONG_RECEIVER) receiver_buffer_ms=60;
        if (test==MIC_ENDED) mic_usb_receiving=false;
        if (test==EXPIRED) media_last_sent_us=time_us_32()-40000;
        if (test==RECONFIGURED) ++encoder_job.epoch;
        if (test==MISSING_LOOKAHEAD) {
            playback_pcm_limit(&playback_pcm,480);
            media_tracker.samples_ready=480;
        }
        if (test==RESTORE_FAILED) playback_game.restore_failed=true;
        playback_audio_work(now);
        if (test==HEALED) {
            assert(!playback_metrics.recoveries && media_tracker.streaming);
        } else {
            assert(playback_metrics.recoveries==1 && !media_tracker.streaming && suspend_recovery_pending);
        }
    }
}
static void usb_duplex_unlock_send_wake(void) {
    fixture(0);
    mic_usb_receiving=true;
    media_tracker.samples_ready=479;
    assert(!dongle_playback_usb_duplex_due());
    media_tracker.samples_ready=480;
    assert(dongle_playback_usb_duplex_due());
    phone_opened=true;
    assert(!dongle_playback_usb_duplex_due());
    phone_opened=false;
    mic_usb_receiving=false;
    assert(!dongle_playback_usb_duplex_due());

    enum { DUE, WRAP, ALREADY_PREPARED, MIC_CLOSED, YIELDED, DEBT_PAID, MISSING_LOOKAHEAD,
           PRIMING, COLD, ORDINARY, NO_DEBT, REFUSED };
    for(unsigned fault=DUE;fault<=REFUSED;++fault) {
        fixture(0);mic_usb_receiving=fault!=ORDINARY;
        playback_game=(playback_game_t){.target=150};
        if (fault==WRAP) {
            now=(1u<<29)-216u; // Deliver the next callback at time_us_32() == 0.
            media_tracker.time_audio_data_sent=now;
            media_tracker.audio_timer.timeout=now+10;
        }
        unsigned deadline=now+300;
        while(eld_packets<20 && now<deadline)step();
        assert(eld_packets==20 && !dongle_playback_take_usb_send_wake());
        blocked_until=now+100;
        while(!send_requested && now<blocked_until)step();
        assert(send_requested && media_tracker.codec_num_frames==1 && !playback_encoder_busy());
        media_tracker.samples_ready=fault==NO_DEBT?479:960;
        if(fault==REFUSED)send_failures=1;
        // Simulate AVDTP's can-send callback delivered by the outer unlock
        // after the normal locked poll has already seen an outstanding packet.
        playback_audio_work(now);
        send_requested=false;a2dp_demo_send_media_packet();
        if (fault==WRAP) assert(!media_last_sent_us && media_tracker.sent_valid);
        if(fault>=ORDINARY) {
            assert(!dongle_playback_take_usb_send_wake());
            assert(eld_packets==(fault==REFUSED?20u:21u));
            continue;
        }
        assert(eld_packets==21 && atomic_load(&encoder_job.state)==ENCODE_IDLE);
        if(fault==ALREADY_PREPARED) {
            unsigned calls=encode_calls;
            playback_audio_work(now);
            assert(encode_calls==calls+1 && media_tracker.codec_num_frames==1 &&
                   !dongle_playback_take_usb_send_wake());
            continue;
        }
        assert(dongle_playback_take_usb_send_wake() && !dongle_playback_take_usb_send_wake());
        if(fault==MIC_CLOSED)mic_usb_receiving=false;
        if(fault==YIELDED)audio_owned=false;
        if(fault==DEBT_PAID)media_tracker.samples_ready=0;
        if(fault==MISSING_LOOKAHEAD)playback_pcm.used=PLAYBACK_ELD_FRAME_SAMPLES;
        if(fault==PRIMING)playback_pcm.priming=1;
        if(fault==COLD)playback_pcm.primed_on_wire=false;
        unsigned calls=encode_calls;
        dongle_playback_encode_due();
        bool due=fault==DUE || fault==WRAP;
        assert(atomic_load(&encoder_job.state)==(due?ENCODE_PREPARED:ENCODE_IDLE));
        bt_locked=false;dongle_playback_encode_run();bt_locked=true;
        assert(encode_calls==calls+(due?1u:0u) && eld_packets==21);
    }
}
static void float_usb_signal_threshold(void) {
    const uint32_t bits[] = {0, 0x80000000u, 0x7f800000u, 0xffc00001u,
                             1, 0x80000001u, 0x39000000u, 0xb9000000u,
                             0x39000001u, 0xb9000001u};
    for (unsigned i = 0; i < sizeof(bits)/sizeof(bits[0]); ++i) {
        const uint32_t stereo[] = {0, bits[i]};
        atomic_store(&usb_signal_stamp, 0);
        atomic_store(&usb_program_stamp, 0);
        playback_accessory_signal(stereo, 1, true);
        assert((atomic_load(&usb_signal_stamp) != 0) == (i >= 4));
        assert((atomic_load(&usb_program_stamp) != 0) == (i >= 8));
    }
}

static void measure_filter_work(void) {
    fixture(0);
    memset(&playback_work_metrics,0,sizeof(playback_work_metrics));
    filter_cost=2;
    assert(audio_pcm_read(480)==480);
    assert(!playback_work_metrics.usb_drift_jobs && !playback_work_metrics.usb_drift_us);
    assert(!playback_work_metrics.usb_fixed_fir_jobs && !playback_work_metrics.usb_fixed_fir_us);
    playback_pcm.fraction=327680;
    for(unsigned packet=0;packet<10;++packet) ingress(48);
    assert(audio_pcm_read(480)==480);
    assert(playback_work_metrics.usb_fixed_fir_jobs==1 && playback_work_metrics.usb_fixed_fir_us==2000);
    assert(!playback_work_metrics.usb_drift_jobs && !playback_work_metrics.usb_drift_us);
    usb_clock.rate_q16=65600;
    assert(audio_pcm_read(480)==480);
    assert(playback_work_metrics.usb_drift_jobs==1 && playback_work_metrics.usb_drift_us==2000);
    assert(playback_work_metrics.usb_fixed_fir_jobs==1 && playback_work_metrics.usb_fixed_fir_us==2000);
}
static void usb_debt_recovery_is_bounded(void) {
    const struct { unsigned debt, retained, last_send_age_us; } cases[]={
        {3361,4080,10000}, {2971,1920,10000}, {2971,4080,60000}
    };
    for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        fixture(0);allow_recovery=true;now=100;
        for(unsigned fill=playback_pcm.used;fill<cases[i].retained;fill+=48)ingress(48);
        assert(playback_pcm.used==cases[i].retained);
        media_tracker.sent_valid=true;
        media_last_sent_us=time_us_32()-cases[i].last_send_age_us;
        media_tracker.samples_ready=cases[i].debt;
        playback_audio_work(now);
        assert(!media_tracker.streaming && suspend_recovery_pending && playback_metrics.recoveries==1);
        assert(playback_trace.stats[TRACE_DEBT_DROP]==cases[i].debt);
        assert(playback_trace.last_usb_recovery==2 && playback_trace.usb_debt_recoveries==1);
    }
}
static void usb_normal_receiver_absorbs_short_send_gaps(void) {
    // PC capture at 983875784 us: six source frames exceeded the old 4,320-frame
    // high water, followed by a 2,880-frame trim and a restart with 3,168 due.
    // A second mixed-loss capture reached 3,456 due; another lost no PCM at all.
    const struct { unsigned retained, due, send_age; } bursts[] = {
        {4326,3168,53955}, {4368,3456,42892}, {3936,2928,65000}
    };
    for (unsigned i=0; i<sizeof(bursts)/sizeof(*bursts); ++i) {
        fixture(0); allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        while (now<1100) step();
        dongle_playback_encode_complete();
        assert(media_tracker.usb_trim_credit==480 && !mic_usb_receiving);
        media_last_sent_us=time_us_32()-bursts[i].send_age;
        for (unsigned left=bursts[i].retained-playback_pcm.used; left;) {
            unsigned n=left<48?left:48;
            ingress(n); left-=n;
        }
        media_tracker.samples_ready=bursts[i].due;
        media_tracker.time_audio_data_sent=now;
        playback_audio_work(now);
        assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_drops);
        unsigned before=eld_packets, end=now+450;
        while (now<end) step();
        assert(eld_packets>=before+45 && eld_units==eld_packets && !playback_metrics.pcm_drops &&
               !playback_metrics.recoveries && !playback_metrics.pcm_underflows && !sink_underruns);
        assert(playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT && media_tracker.samples_ready<960);
    }
    // Let the real producer and timer run while the controller withholds one grant.
    fixture(0); allow_recovery=true; playback_game=(playback_game_t){.target=150};
    while (now<1100 || send_requested || !last_local_send) step();
    sink_frames=150*48; sink_started=true; sink_underruns=0;
    blocked_until=now+70;
    unsigned end=blocked_until+400;
    while (now<end && media_tracker.streaming) step();
    assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_drops &&
           !playback_metrics.pcm_underflows && !sink_underruns && !media_tracker.samples_ready);
}
static void usb_normal_burst_stays_bounded(void) {
    enum { EXPIRED, NO_SEND_CREDIT, OWNER_CHANGED, LOW_BUFFER, TRANSITION, REAL_OVERFLOW };
    for (unsigned fault=EXPIRED; fault<=REAL_OVERFLOW; ++fault) {
        fixture(0); allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        while (now<1100) step();
        dongle_playback_encode_complete();
        media_last_sent_us=time_us_32()-(fault==EXPIRED?80000u:55000u);
        if (fault==NO_SEND_CREDIT) media_tracker.usb_trim_credit=0;
        if (fault==OWNER_CHANGED) audio_owned=false;
        if (fault==LOW_BUFFER) receiver_buffer_ms=PLAYBACK_GAME_DEFAULT_MS;
        if (fault==TRANSITION) playback_game.waiting_report=true;
        unsigned cap=fault==REAL_OVERFLOW?4800:4320;
        for (unsigned left=cap+6-playback_pcm.used; left;) {
            unsigned n=left<48?left:48;
            ingress(n); left-=n;
        }
        assert(playback_pcm.used==cap && usb_recovery_drops==6);
        media_tracker.samples_ready=3168;
        media_tracker.time_audio_data_sent=now;
        // A prepared packet can be awaiting its grant or an explicit retry.
        // Check the decision values before recovery clears the packet and trims the FIFO.
        media_tracker.codec_storage_count=(fault==REAL_OVERFLOW || fault==EXPIRED) ? 320 : 0;
        media_tracker.codec_ready_to_send=fault==REAL_OVERFLOW ? 1 : fault==EXPIRED ? 2 : 0;
        packet_oldest_us=time_us_32()-42000u;
        uint16_t credit=media_tracker.usb_trim_credit;
        playback_audio_work(now);
        assert(!media_tracker.streaming && suspend_recovery_pending && playback_metrics.recoveries==1);
        const playback_usb_decision_t *d=&playback_trace.usb_decision;
        assert(d->pcm==cap && d->debt==3168 && d->lost==6 && d->credit==credit);
        assert(d->submit_age_ms==(fault==EXPIRED ? 80 : 55));
        assert(d->packet_age_ms==(fault==REAL_OVERFLOW || fault==EXPIRED ? 42 : 255));
        assert(d->packet_state==(fault==REAL_OVERFLOW ? 2 : fault==EXPIRED ? 3 : 0));
    }
}
static void usb_late_grant_replays_captured_restart(void) {
    enum { GRANT_RETURNS, GRANT_STALLS, AT_FLOOR, BELOW_FLOOR, LOW_RECEIVER };
    for (unsigned scenario=GRANT_RETURNS;scenario<=LOW_RECEIVER;++scenario) {
        fixture(0);
        allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        while (now<1100 || send_requested || !last_local_send) step();
        blocked_until=now+200;
        while (!send_requested) step();
        assert(media_tracker.codec_ready_to_send==1 && media_tracker.codec_storage_count);
        media_last_sent_us=time_us_32()-79000u;
        unsigned retained=scenario==AT_FLOOR ? 3408u+840u : scenario==BELOW_FLOOR ? 3408u+839u : 4773u;
        for (unsigned remaining=retained-playback_pcm.used; remaining;) {
            unsigned count=remaining<48 ? remaining : 48;
            ingress(count);
            remaining-=count;
        }
        assert(playback_pcm.used==retained && !usb_recovery_drops);
        media_tracker.samples_ready=3408;
        media_tracker.time_audio_data_sent=now;
        media_last_sent_us=time_us_32()-80000u;
        packet_oldest_us=time_us_32()-75000u;
        unsigned sent=eld_packets;
        uint32_t timestamp=media_tracker.rtp_timestamp;
        sink_started=true;
        sink_frames=70*48;
        reported_delay=scenario==LOW_RECEIVER ? 200 : 1500;
        playback_audio_work(now);
        reported_delay=1500;
        if (scenario==LOW_RECEIVER || scenario==BELOW_FLOOR) {
            assert(suspend_recovery_pending && playback_metrics.recoveries==1 && eld_packets==sent);
            continue;
        }
        assert(media_tracker.streaming && !playback_metrics.recoveries);
        blocked_until=now+(scenario==GRANT_STALLS ? 100u : 2u);
        unsigned deadline=now+400;
        while(now<deadline && media_tracker.streaming) step();
        if (scenario==GRANT_STALLS) {
            assert(suspend_recovery_pending && playback_metrics.recoveries==1 && eld_packets==sent);
        } else {
            assert(media_tracker.streaming && eld_packets>sent+35 && !playback_metrics.recoveries);
            assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !sink_underruns);
            assert(media_tracker.rtp_timestamp-timestamp==(eld_packets-sent)*480);
        }
    }
}
static void usb_normal_replays_overdue_grants(void) {
    // Two live Off restarts. The first grant had just returned. The second
    // packet was still waiting with all its following PCM and reserve intact.
    enum { JUST_SENT, PENDING, AT_FLOOR, ONE_SHORT, AT_TARGET, STUCK, NOT_REPAYING, TOO_LATE, TOO_MUCH, LOW_REPORT,
           UNKNOWN_REPORT, LOW_RESERVE, GAME, TRANSITION, REFUSED, LOST, NO_OWNER };
    for (unsigned scenario=JUST_SENT; scenario<=NO_OWNER; ++scenario) {
        fixture(0);
        allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1000;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        while (eld_packets<110) step();
        assert(media_tracker.usb_trim_credit==480 && !media_tracker.codec_ready_to_send);
        bool pending=scenario!=JUST_SENT;
        if (pending) {
            blocked_until=now+200;
            while (!send_requested) step();
            assert(media_tracker.codec_ready_to_send==1 && media_tracker.codec_storage_count);
            packet_oldest_us=time_us_32()-46000u;
            media_tracker.send_wait_start=now-43;
            // The next credit was observed 13.34 ms later. Grant availability
            // at 14 ms is a test input, not a reconstruction of radio delivery.
            if (scenario!=STUCK) blocked_until=now+14;
        }
        media_last_sent_us=time_us_32()-(pending ? 46000u : 2000u);
        media_tracker.samples_ready=scenario==TOO_MUCH ? 4321u : pending ? 4032u : 4080u;
        media_tracker.time_audio_data_sent=now;
        media_tracker.audio_timer.timeout=now+10;
        unsigned retained=scenario==LOW_RESERVE ? 4032u+839u : scenario==AT_FLOOR ? 4032u+840u :
                          scenario==ONE_SHORT ? 4032u+959u : scenario==AT_TARGET ? 4032u+960u :
                          scenario==TOO_MUCH ? 5281u :
                          pending ? 5135u : 5216u;
        for (unsigned left=retained-playback_pcm.used; left;) {
            unsigned n=left<48 ? left : 48;
            ingress(n);
            left-=n;
        }
        assert(playback_pcm.used==retained && !usb_recovery_drops);
        if (scenario==TOO_LATE) packet_oldest_us=time_us_32()-90000u;
        if (scenario==LOW_REPORT) reported_delay=899;
        if (scenario==UNKNOWN_REPORT) reported_delay=UINT16_MAX;
        if (scenario==GAME) {
            playback_game=(playback_game_t){.requested=true,.changed=true,.target=60,
                .phase=GAME_CONFIRMED,.low_sent=true,.low_latency_confirmed=true};
            receiver_buffer_ms=60;
        }
        if (scenario==TRANSITION) playback_game.waiting_report=true;
        if (scenario==REFUSED) media_tracker.codec_ready_to_send=2;
        if (scenario==LOST) usb_recovery_drops=1;
        if (scenario==NO_OWNER) audio_owned=false;
        unsigned start=now, sent=eld_packets;
        uint32_t timestamp=media_tracker.rtp_timestamp;
        encode_cost=4;
        step();
        if (scenario>=TOO_LATE) {
            assert(!media_tracker.streaming && playback_metrics.recoveries==1 && eld_packets==sent);
            continue;
        }
        assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_drops);
        while (media_tracker.streaming && now-start<250) {
            unsigned packets=eld_packets;
            step();
            if (scenario==NOT_REPAYING && packets!=eld_packets)
                blocked_until=media_last_sent_us/1000u+10;
        }
        if (scenario==STUCK || scenario==NOT_REPAYING) {
            assert(!media_tracker.streaming && playback_metrics.recoveries==1 && now-start<=45);
            if (scenario==STUCK) assert(eld_packets==sent);
            else assert(eld_packets>sent && now-start>=40);
        } else {
            assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_drops);
            assert(!playback_metrics.pcm_underflows && !playback_trace.stats[TRACE_DEBT_DROP]);
            assert(eld_packets>=sent+32 && media_tracker.samples_ready<480 && playback_pcm.used<1920);
            assert(eld_units==eld_packets && media_tracker.rtp_timestamp-timestamp==(eld_packets-sent)*480);
        }
    }
    audio_owned=true;
    reported_delay=1500;
}

static void usb_normal_overdue_grant_with_trim(void) {
    // Recorded Off decision: 5,280 retained, 4,224 due, 19 lost, 480 credit.
    // Exercise both orders of the USB push and the latest 480-frame timer tick.
    enum { TICK_FIRST, ELAPSED, USB_FIRST, PUSH_TICK_PUSH, PUSH_PUSH_TICK, NO_CREDIT };
    for (unsigned scenario=TICK_FIRST; scenario<=NO_CREDIT; ++scenario) {
        fixture(0);
        allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1000;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        while (eld_packets<110) step();
        blocked_until=now+200;
        while (!send_requested) step();
        media_last_sent_us=time_us_32()-24000u;
        packet_oldest_us=time_us_32()-22000u;
        media_tracker.send_wait_start=now-18;
        media_tracker.samples_ready=scenario==TICK_FIRST ? 4224 : 3744;
        // 2 ms of elapsed input reaches the 3,840-frame boundary before
        // the next tick. At 1 ms the original trim cases must still run.
        media_tracker.time_audio_data_sent=now-(scenario==ELAPSED ? 2u : 1u);
        for (unsigned left=5299-playback_pcm.used; left;) {
            unsigned n=left<48 ? left : 48;
            ingress(n);
            left-=n;
        }
        unsigned lost=scenario<=ELAPSED ? 0u : 19u;
        assert(playback_pcm.used==5299-lost && usb_recovery_drops==lost);
        if (lost) {
            // The samples already retired cannot satisfy a lossless PCM oracle.
            waveform_fixture=true;
            waveform_frames=0;
            waveform_hz[0]=440;
            waveform_hz[1]=997;
        }
        // Another 1 ms callback can arrive before the worker spends the trim.
        // The timer can make the ninth unit due on either side of that push.
        if (scenario==PUSH_TICK_PUSH || scenario==PUSH_PUSH_TICK) {
            media_tracker.time_audio_data_sent=now-9;
            ++now;
            media_tracker.audio_timer.timeout=now;
            if (scenario==PUSH_TICK_PUSH) avdtp_audio_timeout_handler(&media_tracker.audio_timer);
            ingress(48);
            if (scenario==PUSH_PUSH_TICK) {
                avdtp_audio_timeout_handler(&media_tracker.audio_timer);
                lost+=48;
            }
            assert(media_tracker.samples_ready==4224);
            assert(playback_pcm.used==5347-lost && usb_recovery_drops==lost);
        }
        if (scenario==NO_CREDIT) media_tracker.usb_trim_credit=18;
        media_tracker.samples_ready=4224;
        media_tracker.time_audio_data_sent=now;
        media_tracker.audio_timer.timeout=now+10;
        unsigned sent=eld_packets, start=now;
        blocked_until=now+14;
        encode_cost=4;
        step();
        if (scenario==NO_CREDIT) {
            assert(!media_tracker.streaming && playback_metrics.recoveries==1);
            assert(playback_trace.usb_decision.lost==19 && playback_trace.usb_decision.credit==18);
            continue;
        }
        assert(media_tracker.streaming && !usb_recovery_drops && media_tracker.usb_trim_credit==480-lost);
        while (media_tracker.streaming && now-start<250) step();
        assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_underflows);
        assert(playback_metrics.pcm_drops==lost && playback_trace.stats[TRACE_ACTIVE_DROP]==lost);
        assert(!playback_trace.stats[TRACE_DEBT_DROP] && media_tracker.samples_ready<480);
        assert(eld_packets>=sent+32 && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    }
    reported_delay=1500;
}

static void usb_normal_consecutive_send_gaps(int ppm) {
    // Let the real timer, PCM producer and sender build the entire backlog.
    // Model the 52.957 ms submitted gap, then 52.845+13.34 ms to the next credit.
    // At +250 ppm the ninth tick's USB packet arrives first with 14 extra
    // frames. On a slow clock a healthy reserve can be slightly below
    // 960 frames. Both sides of the feedback deadband must keep the PCM.
    fixture(ppm);
    check_sequence=true;
    allow_recovery=true;
    playback_game=(playback_game_t){.target=150};
    reported_delay=1000;
    encode_cost=4;
#ifdef PLAYBACK_SDK_RTP
    sdk_check_sequence=true;
#endif
    while (eld_packets<110) step();
    unsigned sent=eld_packets, start=media_last_sent_us/1000u;
    sink_frames=150*48;
    blocked_until=start+53;
    while (media_tracker.streaming && now-start<450) {
        unsigned packets=eld_packets;
        step();
        if (packets==eld_packets) continue;
        if (packets==sent) {
            assert(media_last_sent_us/1000u==start+53);
            blocked_until=start+119;
        } else if (packets==sent+1) assert(media_last_sent_us/1000u==start+119);
    }
    assert(playback_metrics.pcm_peak>5280 && playback_metrics.pcm_peak<=6240);
    assert(media_tracker.streaming && !playback_metrics.recoveries && !playback_metrics.pcm_drops);
    assert(!playback_metrics.pcm_underflows && !playback_trace.stats[TRACE_DEBT_DROP] && !sink_underruns);
    assert(eld_packets>=sent+44 && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    assert(media_tracker.samples_ready<480 && playback_pcm.used<1920);
    reported_delay=1500;
}

static void usb_normal_clock_wrap(void) {
    // At 2^29 ms a millisecond-aligned microsecond timestamp wraps to zero.
    // Hit the previous acceptance and the following preparation separately.
    const unsigned offsets[]={0,5};
    for (unsigned i=0;i<2;++i) {
        fixture(0);
        allow_recovery=true;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1500;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        unsigned start=(1u<<29)-offsets[i];
        now=start-1105u;
        media_tracker.time_audio_data_sent=now;
        media_tracker.audio_timer.timeout=now+10;
        while (eld_packets<110 && now<start+10) step();
        assert(eld_packets==110 && media_tracker.sent_valid && media_last_sent_us==start*1000u);
        sink_frames=150*48; sink_started=true; sink_underruns=0;
        blocked_until=start+85;
        while (!send_requested && now<blocked_until) step();
        assert(send_requested && packet_oldest_us==(start+5)*1000u);
        while (media_tracker.streaming && now<start+500) step();
        assert(eld_packets>=159 && !playback_metrics.recoveries && !sink_underruns);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(playback_trace.stats[TRACE_SEND_GAP_US]==85000);
        assert(playback_trace.stats[TRACE_PACKET_AGE_US]==80000);
    }
}

static void usb_normal_grant_at_drain_deadline(void) {
    // Build the Dec 19 decision (5,937 retained, 4,464 due, accepted <1 ms
    // ago) from the timer, PCM clock and grants. Only the decision was logged.
    enum { DRAIN, FLOOR, ASYNC, WAITING, NOMINAL, BLOCKED, LOW_PENDING, SLOW, LOW, UNKNOWN, OBSOLETE, OFFLINE,
           REPLACED, USB_EDGE, OWNER, BUFFER, REFUSED, LOSS, MIC, GAME };
    for (unsigned fault=DRAIN; fault<=GAME; ++fault) {
        fixture(500);
        allow_recovery=check_sequence=true;
        playback_game=(playback_game_t){.target=150};
        reported_delay=1500;
        encode_cost=fault==SLOW ? 6 : 3;
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        while (eld_packets<125 && now<1300) step();
        assert(eld_packets==125);
        unsigned start=1250, first=eld_packets;
        unsigned grants[]={43,79,114,125,fault==WAITING ? 154u : 153u};
        unsigned spacing=fault==ASYNC || fault==LOW_PENDING ? 5u :
            fault==NOMINAL ? 10u : fault==BLOCKED ? 11u : 0u;
        sink_started=true; sink_frames=150*48; sink_underruns=0;
        blocked_until=start+grants[0];
        timer_phase=3;
        while (media_tracker.streaming && now-start<1250) {
            unsigned elapsed=now-start, sent=eld_packets;
            if (elapsed>=152) timer_phase=4;
            if (elapsed==153) {
                assert(sent==first+4 && send_requested && media_tracker.usb_trim_credit==480);
                assert(media_tracker.samples_ready==4464 && playback_pcm.used==5937 && !usb_recovery_drops);
                assert(now-media_tracker.time_audio_data_sent==10);
                // 93 ms due + 10 ms accrued + one AU.
                if (fault==FLOOR) reported_delay=1130;
                if (fault==LOW) reported_delay=1129;
                if (fault==UNKNOWN) reported_delay=UINT16_MAX;
                if (fault==OBSOLETE) playback_game.receipt_obsolete=true;
                if (fault==OFFLINE) control_ready=false;
                if (fault==REPLACED) ++control_session;
                if (fault==USB_EDGE) ++usb_playback_revision;
                if (fault==OWNER) ++owner_visit;
                if (fault==BUFFER) ++playback_game.sent_since;
                if (fault==REFUSED) send_failures=1;
                if (fault==LOSS) usb_recovery_drops=1;
                if (fault==MIC) mic_usb_receiving=true;
                if (fault==GAME) playback_game.requested=true;
            }
            // At +156 the 3 ms encode has completed. Its 10 ms of audio is
            // no longer in the PCM queue and has yet to reach the receiver.
            if (elapsed==156 && fault==LOW_PENDING) reported_delay=1159;
            step();
            if (sent==eld_packets) continue;
            unsigned n=eld_packets-first;
            blocked_until=n<5 ? start+grants[n] : media_last_sent_us/1000u+spacing;
        }
        if (fault>ASYNC) {
            assert(!media_tracker.streaming && playback_metrics.recoveries==1 && now-start<=180);
            bool missed=fault==WAITING || fault==REPLACED || fault==USB_EDGE || fault==REFUSED;
            assert(eld_packets-first==(missed ? 4u : fault==SLOW ? 9u : fault==NOMINAL ? 6u : 5u));
            if (fault==LOW_PENDING) assert(now-start==157);
            if (fault==BLOCKED) assert(now-start==164);
            continue;
        }
        assert(eld_packets>=first+120 && !playback_metrics.recoveries && !sink_underruns);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_trace.stats[TRACE_DEBT_DROP] && media_tracker.samples_ready<480);
        assert(!rtp_skipped_numbers && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    }
    reported_delay=1500;
}

static void usb_restart_delayed_primer(void) {
    enum { PROMPT, MIC_CLOSED, WAIT, LONG_WAIT, INVALID, GAME, UNCONFIRMED };
    for (unsigned fault=PROMPT; fault<=UNCONFIRMED; ++fault) {
        fixture(0);
        allow_recovery=true; encode_cost=3;
        playback_game=(playback_game_t){.target=150,.requested=fault==GAME,.waiting_report=fault==UNCONFIRMED};
        if (fault==MIC_CLOSED) {
            // Suspend interrupted the mic's normal-buffer write. During
            // priming the replacement measurement cannot yet be issued.
            playback_game_queued(&playback_game,150,0,1);
            playback_game_observe_send(&playback_game,0,2,150,1);
            playback_game_retire_target(&playback_game);
            assert(playback_game.repairing_receiver && !playback_game.target);
        }
        manual_restart.source=1; manual_restart.phase=RESTART_PRIMING;
        manual_restart.encoder_epoch=atomic_load(&encoder_job.epoch);
        restart_current=fault!=INVALID;
        waveform_fixture=waveform_float=true;
        waveform_hz[0]=401; waveform_hz[1]=997; waveform_frames=0;
        assert(playback_pcm_reset(&playback_pcm,audio_slot_capacity(),true));
        for (unsigned i=0;i<30;++i) ingress(48);
        blocked_until=13u+(fault<=MIC_CLOSED ? 0u : fault==LONG_WAIT ? 140u : 70u);
#ifdef PLAYBACK_SDK_RTP
        sdk_check_sequence=true;
#endif
        while (eld_packets<11 && now<300) {
            step();
            if (eld_packets<10) assert(!playback_pcm.primed_on_wire);
        }
        assert(eld_packets==11 && manual_restart.program && playback_pcm.primed_on_wire);
        assert(!playback_metrics.recoveries && !playback_metrics.pcm_underflows);
        assert(!playback_trace.stats[TRACE_ACTIVE_DROP] && !rtp_skipped_numbers);
        for (unsigned i=0;i<playback_trace.count;i++)
            assert(playback_trace.events[i].kind!=TRACE_USB_CANCELLED_GRANT);
        if (fault>=INVALID) {
            assert(playback_trace.stats[TRACE_RECOVERIES]==1 && media_last_sent_us==183000);
            continue;
        }
        assert(!playback_trace.stats[TRACE_RECOVERIES]);
        assert(playback_trace.stats[TRACE_DEBT_DROP]==(fault<=MIC_CLOSED ? 0u : fault==WAIT ? 480u : 3840u));
        assert(media_last_sent_us==(fault<=MIC_CLOSED ? 113000u : fault==WAIT ? 123000u : 193000u));
        if (fault==MIC_CLOSED) {
            while (now<300) step();
            assert(eld_packets>=29 && !playback_transport_stale && !playback_metrics.recoveries);
            assert(!playback_trace.stats[TRACE_RECOVERIES] && !playback_trace.stats[TRACE_ACTIVE_DROP]);
        }
    }
    fixture(0);
}

static void usb_trim_preserves_progressing_eld(void) {
    enum { ONE_FRAME, ONE_MS, RETAINED_DEBT, OPTIONAL_NORMAL, TOO_LARGE, DEBT,
           OLD_SEND, FAILED_SEND, EXHAUSTED, ADJUSTING, HANDOFF_REFILL };
    for (unsigned fault=ONE_FRAME;fault<=HANDOFF_REFILL;++fault) {
        fixture(0);allow_recovery=true;
        while(now<1100)step();
        dongle_playback_encode_complete();
        // The source has a deliberate jump at the trim. The simulated receiver
        // still checks the RTP timestamp and ELD sequence of every submitted AU.
        waveform_fixture=true;waveform_frames=0;
        waveform_hz[0]=440;waveform_hz[1]=997;
        unsigned limit=PLAYBACK_USB_ACTIVE_LIMIT+PLAYBACK_ELD_FRAME_SAMPLES;
        while(playback_pcm.used<limit) {
            unsigned remaining=limit-playback_pcm.used;
            ingress(remaining<48?remaining:48);
        }
        assert(media_tracker.usb_trim_credit==PLAYBACK_ELD_FRAME_SAMPLES);
        unsigned lost=fault==ONE_FRAME?1:fault==TOO_LARGE?PLAYBACK_ELD_FRAME_SAMPLES+1u:48u;
        for (unsigned left=lost;left;) {
            unsigned n=left<48?left:48;
            ingress(n);
            left-=n;
        }
        assert(usb_recovery_drops==lost && playback_pcm.used==limit);
        media_tracker.samples_ready=fault==DEBT?4000:
            fault==RETAINED_DEBT || fault==OPTIONAL_NORMAL?3000:480;
        media_tracker.time_audio_data_sent=now;
        if (fault==RETAINED_DEBT || fault==OPTIONAL_NORMAL) media_last_sent_us=time_us_32()-30629u;
        if (fault==OLD_SEND) media_last_sent_us=time_us_32()-40000u;
        if (fault==FAILED_SEND) media_tracker.codec_ready_to_send=2;
        if (fault==EXHAUSTED) media_tracker.usb_trim_credit=lost-1;
        if (fault==OPTIONAL_NORMAL) {
            playback_adjust_request(&playback_adjust,1000,150);
            playback_adjust_start(&playback_adjust,now);
            playback_adjust.automatic_refill=true;
        }
        if (fault==ADJUSTING) playback_adjust_request(&playback_adjust,250,60);
        if (fault==HANDOFF_REFILL) {
            playback_adjust_request(&playback_adjust,250,60);
            playback_adjust.automatic_refill=true;
            playback_game.requested=playback_game.low_latency_confirmed=true;
        }
        unsigned sent=emitted,packets=eld_packets,end=now+400;
        playback_audio_work(now);
        if (fault>=TOO_LARGE) {
            assert(!media_tracker.streaming && suspend_recovery_pending && playback_metrics.recoveries==1);
            if (fault==ADJUSTING) assert(playback_game.failed);
            if (fault==HANDOFF_REFILL)
                assert(!playback_game.failed && !playback_game.low_latency_confirmed &&
                       playback_game.handoff==GAME_HANDOFF_VERIFY_RESTART && playback_game.phase==GAME_PENDING);
            continue;
        }
        assert(media_tracker.streaming && !usb_recovery_drops && !playback_adjust_busy(&playback_adjust));
        assert(!playback_game.failed);
        while(now<end)step();
        assert(emitted-sent>=39u*480u && eld_packets-packets>=39u);
        assert(playback_metrics.pcm_drops==lost && !playback_metrics.recoveries);
    }
    waveform_fixture=false;
}
static void repeated_usb_trims_follow_actual_output(void) {
    fixture(0);allow_recovery=true;
    while (now<1100) step();
    waveform_fixture=true;waveform_frames=0;
    waveform_hz[0]=440;waveform_hz[1]=997;
    const unsigned limit=PLAYBACK_USB_ACTIVE_LIMIT+PLAYBACK_ELD_FRAME_SAMPLES;
    while (playback_pcm.used<limit) {
        unsigned space=limit-playback_pcm.used;
        ingress(space<48?space:48);
    }
    unsigned start=now, packets=eld_packets, next_extra=now;
    while (now-start<3000) {
        if (now>=next_extra) {ingress(48);next_extra+=100;}
        step();
        assert(media_tracker.streaming && playback_pcm.used<=limit);
    }
    assert(eld_packets-packets>=299 && eld_packets-packets<=301);
    assert(!sink_underruns && !playback_metrics.recoveries && !playback_metrics.pcm_underflows);
    assert(playback_metrics.pcm_drops>PLAYBACK_ELD_FRAME_SAMPLES);

    // Sustained loss beyond the rate earned by delivered packets still recovers.
    unsigned end=now+2000;
    next_extra=now;
    while (now<end && media_tracker.streaming) {
        if (now>=next_extra) {ingress(48);next_extra+=20;}
        step();
    }
    assert(!media_tracker.streaming && suspend_recovery_pending);
    assert(playback_trace.last_usb_recovery==1 && playback_metrics.recoveries==1);
    waveform_fixture=false;
}
static void usb_overdue_after_recorded_fifo_losses(void) {
    // The first two rows are from the PC. Recovery would trim the 4,320-frame FIFO to 1,440.
    const struct { unsigned lost, due; bool recover; } cases[]={
        {144,3456,false}, {96,3408,false}, {48,3409,true}
    };
    for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        fixture(0);allow_recovery=true;
        playback_game=(playback_game_t){0};
        while(now<1100)step();
        dongle_playback_encode_complete();
        waveform_fixture=true;waveform_frames=0;
        waveform_hz[0]=440;waveform_hz[1]=997;
        const unsigned cap=PLAYBACK_USB_ACTIVE_LIMIT+PLAYBACK_ELD_FRAME_SAMPLES;
        for(unsigned left=cap-playback_pcm.used+cases[i].lost;left;) {
            unsigned n=left<48?left:48;
            ingress(n);left-=n;
        }
        assert(playback_pcm.used==4320 && usb_recovery_drops==cases[i].lost);
        media_tracker.samples_ready=cases[i].due;
        media_tracker.time_audio_data_sent=now;
        media_last_sent_us=time_us_32()-30648u;
        unsigned sent=emitted,end=now+450;
        playback_audio_work(now);
        if (cases[i].recover) {
            assert(!media_tracker.streaming && suspend_recovery_pending);
            continue;
        }
        assert(media_tracker.streaming && !usb_recovery_drops);
        assert(playback_trace.stats[TRACE_DEBT_DROP]==cases[i].due-
            (PLAYBACK_USB_DEBT_LIMIT+PLAYBACK_ELD_FRAME_SAMPLES));
        while(now<end)step();
        assert(emitted-sent>=450u*48u && playback_pcm.used<PLAYBACK_USB_ACTIVE_LIMIT);
        assert(playback_metrics.pcm_drops==cases[i].lost && !playback_metrics.recoveries);
        assert(!playback_metrics.pcm_underflows && !sink_underruns);
    }
    waveform_fixture=false;
}
static void usb_burst_beyond_headroom(void) {
    for(unsigned floating=0;floating<2;++floating) {
        fixture(0);
        // Ten spare physical slots distinguish ring overwrite from policy trimming.
        unsigned limit=PLAYBACK_USB_ACTIVE_LIMIT+PLAYBACK_ELD_FRAME_SAMPLES;
        assert(playback_pcm_reset(&playback_pcm,limit+10,false));
        playback_pcm.primed_on_wire=true;
        while(playback_pcm.used<limit)ingress(48);
        float zeros[48*2]={0};
        audio_slot_push_data(zeros,48,floating!=0);
        assert(playback_pcm.used==limit && !playback_pcm.dropped_pending);
        assert(usb_recovery_drops==48 && playback_metrics.pcm_drops==48 &&
               playback_trace.stats[TRACE_ACTIVE_DROP]==48);
        allow_recovery=true;
        playback_audio_work(now);
        assert(suspend_recovery_pending && !media_tracker.streaming && playback_metrics.recoveries==1);
        assert(playback_trace.last_usb_recovery==1 && playback_trace.usb_drop_recoveries==1);
    }
}
static void excessive_stall(void) {
    fixture(0);
    while(now<200)step();
    advance(100); // USB IRQ continues while Bluetooth execution is stalled.
    assert(usb_recovery_drops);
    allow_recovery=true;
    avdtp_audio_timeout_handler(&media_tracker.audio_timer);
    playback_audio_work(now);
    assert(!usb_recovery_drops && !media_tracker.samples_ready);
    assert(playback_pcm.used<=1440);
    assert(playback_trace.stats[TRACE_RECOVERIES]==1);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    unsigned encoded_before=encoded;
    unsigned end=now+1000;
    while(now<end)step();
    assert(playback_trace.stats[TRACE_RECOVERIES]==1 && !playback_metrics.pcm_underflows);
    assert(encoded==encoded_before); // Stale packets cannot resume before confirmed restart.
}
static void stale_receiver_window(void) {
    fixture(0);
    while(!emitted)step();
    blocked_until=now+1000; // Hold the callback; completion now submits immediately.
    unsigned deadline=now+100;
    while(!send_requested && now<deadline)step();
    assert(send_requested);
    now+=80; // Isolate a successful submission after the 60 ms receiver window.
    send_requested=false;a2dp_demo_send_media_packet();
    assert(playback_transport_stale);
    allow_recovery=true;playback_audio_work(now);
    assert(suspend_recovery_pending && !media_tracker.streaming && playback_metrics.recoveries==1);
    assert(playback_trace.last_usb_recovery==4 && playback_trace.usb_stale_recoveries==1);
}
static void jitter_and_live_changes(void) {
    fixture(100);usb_jitter=variable_cost=true;
    unsigned next=300;
    while(now<10000) {
        if(now>=next) {blocked_until=now+32;next=now+300;}
        step();
    }
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    const uint16_t reports[]={1500,600,1500};
    const uint16_t targets[]={60,150,60};
    for(unsigned i=0;i<3;++i) {
        playback_adjust_request(&playback_adjust,reports[i],targets[i]);
        playback_game.target=targets[i];
        unsigned end=now+3000;
        while(now<end)step();
        if(playback_adjust_busy(&playback_adjust)||playback_adjust.failed)
            fprintf(stderr,"game stuck index=%u ms=%u pending=%u running=%u failed=%u started=%u interval=%u sent=%u goal=%u debt=%u queued=%u used=%u\n",
                i,now,playback_adjust.pending,playback_adjust.running,playback_adjust.failed,playback_adjust.started,
                playback_adjust.interval,playback_adjust.sent_frames,playback_adjust.goal_frames,
                media_tracker.samples_ready,media_tracker.codec_storage_count,playback_pcm.used);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
    }
}
static void phone_send_wait_keeps_source_time(void) {
    fixture(0);
    playback_game.target=150; // Low-level overflow accounting; phone_catchup tests the live recovery poll.
    is_usb_streaming=false;phone_active=phone_opened=phone_buffer_started=true;
    assert(playback_pcm_reset(&playback_pcm,8192,false));playback_pcm.primed_on_wire=true;
    generated=encoded=0;phone_arrivals=phone_queued=phone_decode_due=phone_decoded=0;
    phone_decoding=phone_output_ready=false;
    phone_ingress(4800); // The 90 ms phone reserve plus one encoder unit.
    request_wait=100;next_wait=500;
    while(now<10000)step();
    assert(playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(playback_metrics.pcm_drops>=playback_trace.stats[TRACE_DEBT_DROP]);
    assert(playback_metrics.pcm_drops==playback_trace.stats[TRACE_ACTIVE_DROP]);
    assert(generated==encoded+playback_pcm.used+playback_metrics.pcm_drops);
    assert(playback_trace.stats[TRACE_RECOVERIES] && !playback_metrics.recoveries);
    assert(!suspend_recovery_pending && media_tracker.streaming); // This fixture omits the recovery poll.
    request_wait=0;blocked_until=0;
    unsigned end=now+1000;
    while(now<end)step();
    assert(playback_pcm.used<5760 && media_tracker.samples_ready<480);
}
static void phone_late_decode_keeps_unmatched_debt(void) {
    fixture(0);
    is_usb_streaming=false;phone_active=phone_opened=phone_buffer_started=true;
    assert(playback_pcm_reset(&playback_pcm,8192,false));generated=encoded=0;
    media_tracker.samples_ready=4800;
    media_tracker.codec_ready_to_send=1;playback_work_pending=false;
    playback_pcm.fraction=12345; // A timeline trim must not restart resampling phase.
    phone_ingress(720);
    playback_audio_work(now);
    assert(playback_pcm.used==720 && media_tracker.samples_ready==4800);
    assert(!playback_metrics.pcm_drops && !playback_trace.stats[TRACE_DEBT_DROP]);
    playback_audio_work(now); // A blocked send cannot erase retained PCM or future decode debt.
    assert(media_tracker.samples_ready==4800 && playback_pcm.used==720);
    phone_ingress(1440);playback_audio_work(now);
    assert(playback_pcm.used==2160 && media_tracker.samples_ready==4800);
    assert(!playback_metrics.pcm_drops && !playback_trace.stats[TRACE_DEBT_DROP]);
    assert(playback_pcm.fraction==12345 && !playback_trace.stats[TRACE_RECOVERIES]);
    assert(generated==playback_pcm.used+playback_metrics.pcm_drops);
    assert(!suspend_recovery_pending && media_tracker.streaming);
}
static void phone_overflow_reconciles_source_time(void) {
    fixture(0);is_usb_streaming=false;phone_active=phone_opened=phone_buffer_started=true;
    assert(playback_pcm_reset(&playback_pcm,8192,false));playback_pcm.primed_on_wire=true;
    generated=encoded=0;phone_ingress(8000);
    media_tracker.samples_ready=3500;
    media_tracker.codec_ready_to_send=1;playback_work_pending=false;
    phone_ingress(512);
    assert(playback_metrics.pcm_drops==320 && playback_pcm.dropped_pending==320);
    assert(playback_trace.stats[TRACE_ACTIVE_DROP]==320);
    playback_audio_work(now);
    assert(media_tracker.samples_ready==3180 && !playback_pcm.dropped_pending);
    assert(playback_metrics.pcm_drops==320 && playback_pcm.used==8192);
    assert(playback_trace.stats[TRACE_DEBT_DROP]==320 && playback_trace.stats[TRACE_ACTIVE_DROP]==320);
    playback_audio_work(now); // A physical loss retires its matching deadline exactly once.
    assert(playback_metrics.pcm_drops==320 && media_tracker.samples_ready==3180);
    playback_encoder_stamp();
    audio_pcm_read(480);
    for(unsigned i=0;i<480;++i) {
        assert(encoder_sample_s16(2*i)==signal(320+i));
        assert(encoder_sample_s16(2*i+1)==-signal(320+i));
    }

    playback_pcm_clear(&playback_pcm,8192);generated=0;
    phone_ingress(8192);media_tracker.samples_ready=200;
    phone_ingress(720);
    playback_audio_work(now);
    assert(media_tracker.samples_ready==200 && !playback_pcm.dropped_pending);
    media_tracker.samples_ready=480;playback_audio_work(now);
    assert(media_tracker.samples_ready==480 && !playback_pcm.dropped_pending);
    assert(playback_pcm.used==8192); // Lost source samples cannot cancel current/future output deadlines.

    playback_pcm.dropped_pending=120;playback_pcm.priming=480;
    media_tracker.samples_ready=480;playback_audio_work(now);
    assert(!playback_pcm.dropped_pending && media_tracker.samples_ready==480);
    playback_pcm.priming=0;playback_pcm.primed_on_wire=false;
    playback_pcm.dropped_pending=120;playback_audio_work(now);
    assert(!playback_pcm.dropped_pending && media_tracker.samples_ready==480);
    playback_pcm.primed_on_wire=true;phone_buffer_started=false;
    playback_pcm.dropped_pending=120;playback_audio_work(now);
    assert(!playback_pcm.dropped_pending && media_tracker.samples_ready==480);
    playback_pcm_clear(&playback_pcm,7680); // The normal source-switch reset drops old credit.
    assert(!playback_pcm.dropped_pending);
    phone_active=phone_opened=false;is_usb_streaming=true;
    playback_audio_work(now);
    assert(media_tracker.samples_ready==480 && !playback_pcm.dropped_pending);
}
static void phone_overflow_does_not_starve_output(void) {
    // Actual timer, PCM, sample reads and packet preparation. One early packet
    // must not make a full FIFO cancel every future read at a healthy 48 kHz.
    const unsigned packet_frames[]={720,960};
    for(unsigned kind=0;kind<2;++kind) {
        unsigned frames=packet_frames[kind],period=frames/48;
        for(unsigned phase=0;phase<period;++phase) {
            fixture(0);is_usb_streaming=false;phone_active=phone_opened=phone_buffer_started=true;
            playback_game.target=150;encode_cost=0;generated=encoded=0;
            assert(playback_pcm_reset(&playback_pcm,8192,false));playback_pcm.primed_on_wire=true;
            phone_ingress(8096);phone_ingress(frames);
            assert(playback_metrics.pcm_drops==frames-96);
            playback_audio_work(now);
            for(now=1;now<=1000;++now) {
                if((now+phase)%period==0)phone_ingress(frames);
                if((int32_t)(now-media_tracker.audio_timer.timeout)>=0)
                    avdtp_audio_timeout_handler(&media_tracker.audio_timer);
                if(send_requested) {send_requested=false;a2dp_demo_send_media_packet();}
                playback_audio_work(now);
            }
            assert(encoded==48000 && !playback_metrics.pcm_underflows);
            assert(!playback_trace.stats[TRACE_DEBT_DROP] && !playback_pcm.dropped_pending);
            assert(generated==encoded+playback_pcm.used+playback_metrics.pcm_drops);
            assert(playback_pcm.used<8192 && playback_metrics.pcm_drops<3*frames);
        }
    }
}
static void phone_stale_receiver_window(void) {
    fixture(0);
    is_usb_streaming=false;phone_active=phone_opened=phone_buffer_started=true;
    assert(playback_pcm_reset(&playback_pcm,8192,false));playback_pcm.primed_on_wire=true;
    generated=encoded=0;phone_arrivals=phone_queued=phone_decode_due=phone_decoded=0;
    phone_decoding=phone_output_ready=false;phone_ingress(4320);
    while(!emitted)step();
    blocked_until=now+1000;
    unsigned deadline=now+100;
    while(!send_requested && now<deadline)step();
    assert(send_requested);
    advance(80); // The real 60 ms phone receiver window is exceeded.
    send_requested=false;a2dp_demo_send_media_packet();
    assert(playback_transport_stale && !suspend_recovery_pending);
}
static void phone_reprime_then_fresh_pcm(void) {
    fixture(0);
    is_usb_streaming=false;phone_active=phone_opened=true;phone_buffer_started=false;
    assert(playback_pcm_reset(&playback_pcm,8192,true));generated=encoded=0;
    playback_encoder_stamp();
    for(unsigned unit=0;unit<10;++unit) {
        audio_pcm_read(480);
        for(unsigned i=0;i<960;++i)assert(encoder_sample_s16(i)==0);
        playback_media_sent();
    }
    assert(!playback_pcm.priming && playback_pcm.primed_on_wire && !phone_buffer_started);
    phone_ingress(4320);
    audio_pcm_read(480);
    assert(phone_buffer_started && playback_pcm.used==3840);
    for(unsigned i=0;i<480;++i) {
        assert(encoder_sample_s16(2*i)==signal(i));
        assert(encoder_sample_s16(2*i+1)==-signal(i));
    }
    assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
}
static void phone_packet_priming(void) {
    for(unsigned recovery=0;recovery<2;++recovery) {
        fixture(0);is_usb_streaming=false;phone_opened=true;phone_active=recovery!=0;
        phone_buffer_started=false;encode_cost=0;generated=encoded=0;
        assert(playback_pcm_reset(&playback_pcm,8192,true));phone_priming_left=4800;
        for(unsigned unit=0;unit<10;++unit) {
            now+=10;avdtp_audio_timeout_handler(&media_tracker.audio_timer);
            unsigned before=encode_calls;playback_audio_work(now);
            assert(encode_calls==before+1 && !playback_pcm.primed_on_wire);
            if(send_requested) {send_requested=false;a2dp_demo_send_media_packet();}
            assert(playback_pcm.primed_on_wire==(unit==9));
        }
        assert(!phone_priming_left && phone_priming_encoded==4800);
        assert(eld_packets==5 && eld_units==10 && emitted==4800 && !playback_pcm.used);
        phone_active=true;phone_ingress(4320);
        for(unsigned unit=0;unit<2;++unit) {
            now+=10;avdtp_audio_timeout_handler(&media_tracker.audio_timer);
            unsigned before=encode_calls;playback_audio_work(now);
            assert(encode_calls==before+1);
            if(send_requested) {send_requested=false;a2dp_demo_send_media_packet();}
        }
        assert(phone_buffer_started && playback_pcm.used==3360 && encoded==5760);
        assert(eld_packets==6 && eld_units==12 && emitted==5760);
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops);
    }
}
static void call_prefill_uses_call_clock(void) {
    fixture(0);is_usb_streaming=false;phone_active=false;call_active=call_opened=true;
    phone_buffer_started=false;generated=encoded=0;encode_cost=0;
    assert(playback_pcm_reset(&playback_pcm,8192,false));playback_pcm.primed_on_wire=true;
    usb_clock.rate_q16=65000;
    phone_ingress(1440);
    now+=10;avdtp_audio_timeout_handler(&media_tracker.audio_timer);playback_audio_work(now);
    assert(phone_buffer_started && playback_pcm.used==960 && encoded==480);
    assert(usb_clock.rate_q16==65000 && !playback_metrics.pcm_underflows);
    call_active=call_opened=false;
}
static void eld_low_bits_reach_encoder(void) {
    fixture(0);encode_cost=0;
    playback_pcm_clear(&playback_pcm,7680);
    float input[1024*2];
    for(unsigned i=0;i<1024;++i) {
        input[2*i]=0.125f+(i%8+1)*0x1p-20f;input[2*i+1]=-input[2*i];
    }
    audio_slot_push_float(input,1024);
    media_tracker.samples_ready=480;
    precise_input_fixture=true;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    complete_test_encode();
    precise_input_fixture=false;
    assert(encoded==480 && encode_calls==1);
}

static void waveform_start(double left,double right,bool antiphase,bool floating) {
    fixture(0);
    waveform_fixture=true;waveform_float=floating;waveform_antiphase=antiphase;
    waveform_hz[0]=left;waveform_hz[1]=right;waveform_frames=0;
    playback_pcm_clear(&playback_pcm,audio_slot_capacity());playback_pcm.primed_on_wire=true;
    generated=0;
    for(unsigned i=0;i<20;++i)ingress(48);
    while(now<600)step();
}

static void usb_trim_stereo_continuity(void) {
    const unsigned losses[]={0,1,19,48,144};
    for (unsigned target=60;target<=150;target+=90)
    for (unsigned n=0;n<sizeof(losses)/sizeof(*losses);++n) {
        waveform_start(401,997,false,true);
        playback_game=(playback_game_t){.requested=target==60,.changed=target==60,.target=target,
            .low_sent=target==60,.low_latency_confirmed=target==60,.phase=target==60?GAME_CONFIRMED:GAME_OFF};
        receiver_buffer_ms=target;
        while (eld_packets<110) step();
        unsigned cut=waveform_frames, lost=losses[n], cap=target==150?4800:4320;
        for (unsigned left=cap+lost-playback_pcm.used;left;) {
            unsigned count=left<48?left:48;
            ingress(count);
            left-=count;
        }
        assert(playback_pcm.used==cap && usb_recovery_drops==lost);
        media_tracker.samples_ready=3000;
        media_tracker.time_audio_data_sent=now;
        media_tracker.audio_timer.timeout=now+10;
        playback_audio_work(now);
        assert(!usb_recovery_drops && media_tracker.usb_trim_credit==480-lost);
        unsigned start=now;
        while (now-start<250) step();
        assert(waveform_frames>=cut+960 && media_tracker.streaming && !playback_metrics.recoveries);
        assert(playback_metrics.pcm_drops==lost && !playback_metrics.pcm_underflows && !rtp_skipped_numbers);
        assert(eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
        for (unsigned ch=0;ch<2;++ch) for (unsigned i=cut;i<cut+960;++i) {
            // A 997 Hz sine at 0.3 amplitude steps by at most 0.040. Allow
            // the 2 ms fade, then require the exact retained source phase.
            assert(fabsf(waveform_output[i][ch]-waveform_output[i-1][ch])<0.05f);
            if (!lost || i>=cut+PLAYBACK_FILTER_DELAY+96u) {
                double phase=(i+lost-PLAYBACK_FILTER_DELAY)*6.2831853071795864769/48000.0;
                assert(fabs(waveform_output[i][ch]-0.3*sin(phase*waveform_hz[ch]))<1e-6);
            }
        }
    }
    waveform_fixture=false;
}

#if AIRPODS_PIXEL_PACKET_PACING && AIRPODS_USB_EXPLICIT_FEEDBACK
static void game_off_preserves_one_burst(void) {
    // At the first splice the burst has either ended or has a 64-frame tail.
    // The last case keeps the burst beyond the test to check a steady quiet input.
    const struct { unsigned offset, receiver_ms; float dither; } cases[] = {
        {156, 70, 0}, {161, 70, 0}, {156, 60, 0x1p-15f}, {161, 60, 0x1p-20f},
        {156, 60, 0x1p-14f}, {161, 60, 0x1p-10f}, {1500, 60, 0x1p-10f}
    };
    for (unsigned n = 0; n < sizeof(cases)/sizeof(cases[0]); ++n) {
        waveform_burst_end = (620u + cases[n].offset) * 48u;
        waveform_dither = cases[n].dither;
        waveform_start(401, 997, false, true);
        sink_started = true;
        sink_frames = cases[n].receiver_ms * 48;
        playback_game.target = 150;
        playback_adjust_request(&playback_adjust, cases[n].receiver_ms * 10, 150);
        unsigned start = now;
        while (now - start < 1200) step();
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        assert(transition_jobs && sink_frames >= 140 * 48 && sink_frames <= 160 * 48);
        assert(eld_packets == eld_units && media_tracker.rtp_timestamp == eld_packets * 480);
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops &&
               !playback_metrics.recoveries && !sink_underruns && !rtp_skipped_numbers);
        for (unsigned i = 0; i < waveform_frames; ++i) {
            unsigned sample = i - PLAYBACK_FILTER_DELAY;
            bool burst = sample >= waveform_burst_end - 30u*48u && sample < waveform_burst_end;
            for (unsigned ch = 0; ch < 2; ++ch) {
                double phase = (double)sample*6.2831853071795864769/48000.0;
                if (burst) assert(fabs(waveform_output[i][ch] - 0.3*sin(phase*waveform_hz[ch])) < 1e-6);
                else if (sample < waveform_burst_end) assert(fabsf(waveform_output[i][ch]) == waveform_dither);
                else assert(fabsf(waveform_output[i][ch]) <= waveform_dither);
            }
        }
        waveform_burst_end = 0;
        waveform_dither = 0;
        waveform_fixture = false;
    }
}
#endif

// In either direction the receiver hears continuous PCM at a temporarily changed pitch.
static void waveform_check_pitch_level(unsigned first,unsigned end,double gain,double rate) {
    assert(end-first>7680);
    first+=480;end-=480;
    for(unsigned channel=0;channel<2;++channel) {
        double squares=0,first_cross=0,last_cross=0;
        unsigned crossings=0;
        for(unsigned i=first;i<end;++i) {
            double sample=waveform_output[i][channel];squares+=sample*sample;
            if(i>first && waveform_output[i-1][channel]<=0 && sample>0) {
                double previous=waveform_output[i-1][channel];
                double crossing=i-1-previous/(sample-previous);
                if(!crossings)first_cross=crossing;
                last_cross=crossing;++crossings;
            }
        }
        assert(crossings>=3);
        double measured=(crossings-1)*48000.0/(last_cross-first_cross);
        if(fabs(measured/waveform_hz[channel]-rate)>0.015)
            fprintf(stderr,"pitch channel=%u wanted=%.2f measured=%.2f factor=%.3f\n",
                channel,waveform_hz[channel]*rate,measured,rate);
        assert(fabs(measured/waveform_hz[channel]-rate)<=0.015);
        double power=squares/(end-first);
        assert(power>0.022*gain*gain && power<0.065*gain*gain);
    }
}
static void waveform_check_joins(unsigned first,unsigned end) {
    for(unsigned channel=0;channel<2;++channel) {
        double limit=0.6*sin(3.14159265358979323846*waveform_hz[channel]*1.1/48000.0)+0.012;
        for(unsigned i=first+1;i<end;++i) {
            assert(isfinite(waveform_output[i][channel]));
            assert(fabs(waveform_output[i][channel])<=0.301);
            if(fabs(waveform_output[i][channel]-waveform_output[i-1][channel])>limit)
                fprintf(stderr,"join channel=%u hz=%.1f frame=%u jump=%.6f limit=%.6f\n",channel,
                    waveform_hz[channel],i,(double)waveform_output[i][channel]-waveform_output[i-1][channel],limit);
            assert(fabs(waveform_output[i][channel]-waveform_output[i-1][channel])<=limit);
        }
    }
    if(waveform_antiphase)for(unsigned i=first;i<end;++i)
        assert(fabs(waveform_output[i][0]+waveform_output[i][1])<=0x1p-23);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_trace.stats[TRACE_RECOVERIES] && !sink_underruns);
}

static double waveform_rms(unsigned first,unsigned end,unsigned channel) {
    double squares=0;
    assert(end>first);
    for(unsigned i=first;i<end;++i) {
        double sample=waveform_output[i][channel];squares+=sample*sample;
    }
    return sqrt(squares/(end-first));
}

static void conversation_duck_reaches_actual_encoder_and_adjusted_output(void) {
    waveform_start(100,100,true,true);
    double baseline[2];
    for(unsigned channel=0;channel<2;++channel)
        baseline[channel]=waveform_rms(waveform_frames-4800,waveform_frames,channel);
    unsigned first=waveform_frames,until=now+250;
    accessory_duck_enabled=true;
    while(now<until)step();
    assert(encoder_duck.gain==PLAYBACK_DUCK_ATTENUATED && !encoder_duck.remaining);
    for(unsigned channel=0;channel<2;++channel) {
        double ratio=waveform_rms(waveform_frames-4800,waveform_frames,channel)/baseline[channel];
        assert(ratio>0.249 && ratio<0.251);
    }

    // Capture the attenuated samples delivered to the encoder during the clock change.
    unsigned transition_first=waveform_frames,adjusted_jobs=transition_jobs;
    sink_frames=150*48;sink_started=true;
    playback_adjust_request(&playback_adjust,1500,60);playback_game.target=60;
    unsigned deadline=now+2500;
    do step();while(playback_adjust_busy(&playback_adjust) && now<deadline);
    assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
    assert(transition_jobs>adjusted_jobs);
    for(unsigned i=transition_first;i<waveform_frames;++i)for(unsigned channel=0;channel<2;++channel)
        assert(fabs(waveform_output[i][channel])<=0.0751);
    waveform_check_pitch_level(transition_first,waveform_frames,0.25,1.1);

    accessory_duck_enabled=false;until=now+650;
    unsigned restored_first=waveform_frames;
    while(now<until)step();
    assert(encoder_duck.gain==PLAYBACK_DUCK_UNITY && !encoder_duck.remaining);
    for(unsigned channel=0;channel<2;++channel) {
        double ratio=waveform_rms(waveform_frames-4800,waveform_frames,channel)/baseline[channel];
        assert(ratio>0.999 && ratio<1.001);
    }
    waveform_check_pitch_level(restored_first,waveform_frames,1,1);
    waveform_check_joins(first,waveform_frames);
    waveform_fixture=false;
    puts("Conversation Awareness encoder pipeline: quarter gain, live transition attenuation, pitch, stereo, smooth restoration and zero losses passed");
}

static void game_transition_waveforms(void) {
    const double tones[][2]={
        {20,200},{40,997},{80,120},{997,1403},{100,100},
        {20,997},{30,401},{40,1403},{55,809},{80,997},{97,1103},
        {150,997},{220,1403},{997,2003},{3001,5003},{12001,14003},{16001,19001}
    };
    for(unsigned kind=0;kind<sizeof(tones)/sizeof(tones[0]);++kind) {
        waveform_start(tones[kind][0],tones[kind][1],kind==4,kind%2==0);
        for(unsigned restore=0;restore<2;++restore) {
            unsigned first=waveform_frames;
            sink_frames=(restore?60u:150u)*48u;sink_started=true;
            playback_adjust_request(&playback_adjust,restore?600:1500,restore?150:60);
            playback_game.target=restore?150:60;
            unsigned deadline=now+2500;
            do step();while(playback_adjust_busy(&playback_adjust) && now<deadline);
            assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
            unsigned end=waveform_frames;
            waveform_check_pitch_level(first,end,1,restore?0.9:1.1);
            deadline=now+250;
            while(now<deadline)step();
            waveform_check_pitch_level(end,waveform_frames,1,1);
            waveform_check_joins(first,waveform_frames);
        }
    }
    waveform_fixture=false;
}

static void game_transition_cancel_and_reverse(void) {
    waveform_start(40,997,false,true);
    sink_frames=150*48;sink_started=true;
    unsigned first=waveform_frames;
    for(unsigned change=0;change<8;++change) {
        uint8_t old=playback_adjust_interval(&playback_adjust);
        playback_adjust_cancel_stream(&media_tracker,now,old);
        playback_adjust_request(&playback_adjust,change%2?600:1500,change%2?150:60);
        playback_game.target=change%2?150:60;
        unsigned until=now+80;
        while(now<until)step();
    }
    playback_adjust_cancel_stream(&media_tracker,now,playback_adjust_interval(&playback_adjust));
    unsigned until=now+200;
    while(now<until)step();
    assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
    waveform_check_joins(first,waveform_frames);
    waveform_fixture=false;
}

static void game_transition_retains_float_precision(void) {
    waveform_start(100,100,true,true);waveform_sub_lsb=true;
    unsigned until=now+100;
    while(now<until)step();
    for(unsigned restore=0;restore<2;++restore) {
        unsigned first=waveform_frames;
        playback_adjust_request(&playback_adjust,restore?600:1500,restore?150:60);
        playback_game.target=restore?150:60;
        unsigned deadline=now+2500;
        do step();while(playback_adjust_busy(&playback_adjust) && now<deadline);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
        for(unsigned i=first;i<waveform_frames;++i) {
            assert(fabs(waveform_output[i][0]-(0.125f+0x1p-20f))<=0x1p-23f);
            assert(waveform_output[i][0]==-waveform_output[i][1]);
        }
    }
    waveform_fixture=false;
}

static void game_transition_cpu_budget(void) {
    for(unsigned encoder_ms=5;encoder_ms<=6;++encoder_ms)for(unsigned extra_ms=0;extra_ms<=2;++extra_ms) {
        waveform_start(100,100,true,true);
        encode_cost=encoder_ms;transition_cost=extra_ms;
        unsigned first=waveform_frames;
        for(unsigned restore=0;restore<2;++restore) {
            sink_frames=(restore?60u:150u)*48u;sink_started=true;
            playback_adjust_request(&playback_adjust,restore?600:1500,restore?150:60);
            playback_game.target=restore?150:60;
            unsigned deadline=now+2500;
            do step();while(playback_adjust_busy(&playback_adjust) && now<deadline);
            if(playback_adjust_busy(&playback_adjust) || playback_adjust.failed)
                fprintf(stderr,"transition budget encoder_ms=%u extra_ms=%u restore=%u failed=%u\n",
                    encoder_ms,extra_ms,restore,playback_adjust.failed);
            assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
            deadline=now+100;
            while(now<deadline)step();
        }
        assert(transition_jobs>100);
        waveform_check_joins(first,waveform_frames);
    }
    waveform_fixture=false;
}

static void game_transition_short_pcm(void) {
    waveform_start(100,100,true,true);
    dongle_playback_encode_complete();
    if(send_requested) {send_requested=false;a2dp_demo_send_media_packet();}
    unsigned previous_packets=eld_packets;
    uint32_t original_phase=playback_pcm.fraction;
    playback_adjust_request(&playback_adjust,1500,60);
    playback_adjust_start(&playback_adjust,now);
    assert(playback_pcm.used>=500);
    assert(playback_pcm_consume(&playback_pcm,playback_pcm.used-500));
    media_tracker.samples_ready=480;
    assert(fill_aac_audio_buffer(&media_tracker)==480);
    assert(playback_pcm.fraction==original_phase && playback_pcm.used==0);
    assert(playback_metrics.pcm_underflows==28 && playback_trace.stats[TRACE_ACTIVE_ZERO]==28);
    complete_test_encode();
    assert(send_requested);
    send_requested=false;a2dp_demo_send_media_packet();
    assert(eld_packets==previous_packets+1 && !playback_metrics.recoveries);
    waveform_fixture=false;
}

static unsigned changed_scope;
static void invalidate_during_filter(void) {
    assert(!pcm_locked);
    pcm_read_hook=NULL;
    switch(changed_scope) {
    case 0: ++control_session;break;
    case 1: ++usb_playback_revision;break;
    case 2: playback_encoder_invalidate();break;
    case 3: audio_owned=false;break;
    case 4: is_usb_streaming=false;break;
    }
}

static void game_transition_invalidated_during_filter(void) {
    for(changed_scope=0;changed_scope<5;++changed_scope) {
        fixture(0);
        playback_adjust_request(&playback_adjust,640,150);
        playback_adjust_start(&playback_adjust,now);
        media_tracker.samples_ready=480;
        pcm_read_hook=invalidate_during_filter;
        assert(fill_aac_audio_buffer(&media_tracker)==0);
        assert(!pcm_read_hook && !playback_encoder_busy() && encoder_job.cancelled==1);
        assert(media_tracker.samples_ready==480 && !encode_calls && !eld_packets);
        assert(!media_tracker.codec_num_frames && !send_requested && !media_tracker.rtp_timestamp);
    }
}

static void game_transition_measured_pressure(void) {
    for(unsigned encoder_fraction=0;encoder_fraction<=30;encoder_fraction+=30) {
        waveform_start(40,997,false,true);
        encode_cost=6;waveform_encoder_hundredths=encoder_fraction;
        filter_cost=1;
        playback_pcm.fraction=634880;
        for(unsigned restore=0;restore<2;++restore) {
            waveform_frames=0;
            sink_frames=(restore?64u:150u)*48u;sink_started=true;
            playback_adjust_request(&playback_adjust,restore?640:1500,restore?150:60);
            playback_game.target=restore?150:60;
            unsigned started=now,deadline=now+2500,initial_sink_frames=sink_frames,initial_emitted=emitted;
            bool stall_pending=encoder_fraction==30 && !restore;
            do {
                if(stall_pending && playback_adjust.running && now-started>=100) {
                    blocked_until=now+40;stall_pending=false;
                }
                step();
            } while(playback_adjust_busy(&playback_adjust) && now<deadline);
            fprintf(stderr,"measured transition encoder=6.%02u filter=1 restore=%u elapsed=%u failed=%u drops=%u missing=%u recoveries=%u sent=%u goal=%u used=%u C=%u ready=%u\n",
                encoder_fraction,restore,now-started,playback_adjust.failed,playback_metrics.pcm_drops,
                playback_metrics.pcm_underflows,playback_trace.stats[TRACE_RECOVERIES],playback_adjust.sent_frames,
                playback_adjust.goal_frames,playback_pcm.used,3*encoder_resample.rate/4096,media_tracker.samples_ready);
            assert(!playback_adjust_busy(&playback_adjust) && !playback_adjust.failed);
            assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
            assert(!playback_trace.stats[TRACE_RECOVERIES]);
            assert(sink_frames==initial_sink_frames+(emitted-initial_emitted)-(now-started)*48u);
            if(restore) {
                // A real reserve must accumulate in the receiver before the switch finishes.
                assert(sink_frames>=140u*48u && sink_frames<=160u*48u);
            }
            if(!encoder_fraction)waveform_check_pitch_level(0,waveform_frames,1,restore?0.9:1.1);
            deadline=now+100;
            while(now<deadline)step();
            waveform_check_joins(0,waveform_frames);
            assert(playback_pcm.used<=1920 && media_tracker.samples_ready<=960);
        }
    }
    waveform_fixture=false;
}

static void game_transition_keeps_unit_deadlines(void) {
    for (unsigned interval=9;interval<=11;interval+=2) {
        waveform_start(100,100,true,true);
        dongle_playback_encode_complete();
        if (send_requested) { send_requested=false; a2dp_demo_send_media_packet(); }
        encode_cost=0;
        for (unsigned i=0;i<45;++i) ingress(48);
        uint32_t start=UINT32_MAX-5u;
        playback_adjust_request(&playback_adjust,interval==9?600:1500,interval==9?150:60);
        playback_adjust_start(&playback_adjust,start);
        // Begin late by 1 ms, then make the original next deadline. Beyond
        // the catch-up window, the slow clock cancels and the fast clock rebases.
        unsigned stall=2*interval+PLAYBACK_ADJUST_CATCH_UP_UNITS*(interval>10?interval:10);
        const uint32_t attempts[]={1,interval-1,interval,stall,stall};
        unsigned sent=eld_packets;
        for (unsigned i=0;i<sizeof(attempts)/sizeof(*attempts);++i) {
            now=start+attempts[i];
            media_tracker.time_audio_data_sent=now;
            media_tracker.samples_ready=480;
            if (interval==11 && i==4) break;
            bool due=i==0 || i==2 || (i==3 && interval==9);
            assert(fill_aac_audio_buffer(&media_tracker)==(due?480:0));
            if (due) {
                assert(playback_adjust.running);
                complete_test_encode();
                assert(send_requested && media_tracker.codec_num_frames==1);
                send_requested=false;
                a2dp_demo_send_media_packet();
                assert(eld_packets==++sent);
            }
        }
        assert(playback_adjust.running==(interval==9) && playback_adjust.failed==(interval==11));
        assert(!playback_encoder_busy());
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    }
    waveform_fixture=false;
}

static void game_transition_ingress_debt(void) {
    static const struct { int32_t arrived; uint16_t expected; } cases[]={
        {528,528},{480,522},{30,465},{-1000,384},{1020,528}
    };
    for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        fixture(0);
        playback_adjust_request(&playback_adjust,1500,60);
        playback_adjust_start(&playback_adjust,now);
        uint32_t origin=UINT32_MAX-255u;
        playback_adjust.source_started=true;
        playback_adjust.source_cursor=origin;
        usb_ingress_frames=origin+(uint32_t)cases[i].arrived;
        media_tracker.samples_ready=960;
        unsigned used=playback_pcm.used;
        assert(fill_aac_audio_buffer(&media_tracker)==480);
        assert(used-playback_pcm.used==cases[i].expected);
        assert(playback_adjust.source_cursor==origin+cases[i].expected);
        assert(encoder_resample.rate==cases[i].expected/3u*4096u);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    }
    for(unsigned interval=9;interval<=11;interval+=2) {
        playback_adjust_t adjustment={.running=true,.interval=interval};
        uint32_t ingress=UINT32_MAX-123u;
        unsigned nominal=48*interval;
        assert(playback_adjust_source_frames(&adjustment,ingress)==nominal);
        // A steady 1 percent shortfall and alternating USB delivery jitter must remain bounded.
        unsigned total=0;
        for(unsigned unit=1;unit<=400;++unit) {
            ingress+=nominal-5+(unit%2?48:-48);
            unsigned frames=playback_adjust_source_frames(&adjustment,ingress);
            assert(frames>=384 && frames<=528 && frames%3==0);
            assert(abs((int32_t)(ingress-adjustment.source_cursor))<100);
            total+=frames;
        }
        assert(abs((int)total-(int)(400*(nominal-5)))<100);
    }
}
static void game_transition_insufficient_throughput(void) {
    waveform_start(40,997,false,true);
    encode_cost=7;transition_cost=3;
    playback_pcm.fraction=634880;
    sink_frames=60*48;sink_started=true;
    playback_adjust_request(&playback_adjust,600,150);playback_game.target=150;
    unsigned started=now,deadline=now+11000;
    do {waveform_frames=0;step();}while(playback_adjust_busy(&playback_adjust) && now<deadline);
    fprintf(stderr,"insufficient encoder throughput elapsed=%u failed=%u drops=%u missing=%u recoveries=%u\n",
        now-started,playback_game.failed,playback_metrics.pcm_drops,
        playback_metrics.pcm_underflows,playback_trace.stats[TRACE_RECOVERIES]);
    assert(!playback_adjust_busy(&playback_adjust) && playback_game.failed);
    assert(now-started>=10000 && now<deadline);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_trace.stats[TRACE_RECOVERIES]);
    waveform_frames=0;deadline=now+200;
    while(now<deadline)step();
    waveform_check_joins(0,waveform_frames);
    waveform_fixture=false;
}
static void automatic_return_refills_at_available_throughput(void) {
    const unsigned slow_start_ms[]={0,180,10000};
    for (unsigned mode=0;mode<3;++mode) {
        waveform_start(40,997,false,true);
        playback_game.failed=false;playback_pcm.fraction=634880;
        sink_frames=34u*48u;sink_started=true;sink_underruns=0;
        playback_adjust_request(&playback_adjust,340,60);playback_game.target=60;
        playback_adjust.automatic_refill=true;
        unsigned start=now,initial_emitted=emitted;
        do {
            bool slow=now-start<slow_start_ms[mode];
            encode_cost=slow?7:6;transition_cost=slow?3:0;
            step();
        } while(playback_adjust_busy(&playback_adjust) && now-start<500);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        int lead_ms=(int)((emitted-initial_emitted)/48)-(int)(now-start);
        if (mode<2) assert(lead_ms>=14 && now-start<300);
        else assert(lead_ms<5 && now-start>=300 && now-start<400);
        unsigned end=now+300;
        while(now<end)step();
        assert(!playback_metrics.pcm_underflows && !playback_metrics.pcm_drops &&
               !playback_metrics.recoveries && !sink_underruns && playback_adjust_interval(&playback_adjust)==10);
        waveform_fixture=false;
    }
}

static void losing_restore_returns_to_normal_before_receiver_underrun(bool initial_normal) {
    waveform_start(40,997,false,true);
    encode_cost=7;transition_cost=3;transition_hundredths=72;
    playback_pcm.fraction=634880;
    sink_frames=64*48;sink_started=true;sink_underruns=0;
    playback_adjust_request(&playback_adjust,640,150);playback_game.target=150;
    playback_adjust.automatic_refill=initial_normal;
    unsigned deadline=now+2000;
    do step();while(playback_adjust_busy(&playback_adjust) && now<deadline);
    assert(playback_game.failed!=initial_normal && !playback_adjust_busy(&playback_adjust) && now<deadline);
    deadline=now+500;
    while(now<deadline)step();
    assert(!sink_underruns && sink_started && media_tracker.streaming);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !playback_metrics.recoveries);
    waveform_fixture=false;
}

#ifdef PLAYBACK_SDK_RTP
#include "rtp_source_wait_cases.inc"
#endif

int main(void) {
    usb_normal_clock_wrap();
    usb_normal_grant_at_drain_deadline();
    usb_restart_delayed_primer();
    usb_normal_replays_overdue_grants();
    usb_normal_overdue_grant_with_trim();
    usb_normal_consecutive_send_gaps(0);
    usb_normal_consecutive_send_gaps(250);
    usb_normal_consecutive_send_gaps(-50);
    usb_normal_consecutive_send_gaps(-500);
    deferred_timer_retains_rtp_sequence();
    compare_eld_waits();
    usb_normal_encoder_crosses_headroom();
    usb_normal_prepared_handoff();
    usb_late_encode_grant();
    usb_normal_late_timer_and_worker();
    usb_normal_grant_across_unit_wrap();
#ifdef PLAYBACK_SDK_RTP
    sdk_refused_delayed_packet(RETRY_PROMPT);
    sdk_refused_delayed_packet(RETRY_EXPIRED);
    sdk_refused_delayed_packet(RETRY_NEW_ENCODER);
    sdk_refused_delayed_packet(RETRY_NEW_SESSION);
    sdk_refused_delayed_packet(RETRY_NEW_USB);
    repeated_source_waits();
    source_wait_cutoff_and_count();
    return 0;
#endif
    automatic_return_refills_at_available_throughput();
    conversation_duck_reaches_actual_encoder_and_adjusted_output();
    game_transition_waveforms();
    game_transition_cancel_and_reverse();
    game_transition_retains_float_precision();
    game_transition_cpu_budget();
    game_transition_short_pcm();
    game_transition_invalidated_during_filter();
    game_transition_keeps_unit_deadlines();
    game_transition_ingress_debt();
    game_transition_measured_pressure();
    game_transition_insufficient_throughput();
    losing_restore_returns_to_normal_before_receiver_underrun(false);
    losing_restore_returns_to_normal_before_receiver_underrun(true);
    eld_low_bits_reach_encoder();
    seven_packets_in_a_sixty_ms_receiver_window();
    timer_interrupts_respect_bluetooth_lock();
    usb_bursts_at_steady_queue_limit();
    usb_duplex_bursts();
    usb_duplex_batches_only_overdue_audio();
    usb_duplex_limits();
    usb_duplex_deadline_slope();
    usb_duplex_pair_before_controls();
    usb_duplex_publication_expires();
    usb_duplex_recovery_from_live_trace();
    usb_duplex_recovery_finishes_held_pair();
    usb_duplex_recovery_drains_after_first_send();
    usb_duplex_recovery_requires_healthy_send();
    usb_duplex_unlock_send_wake();
    usb_retained_debt_can_catch_up();
    float_usb_signal_threshold();
    measure_filter_work();
    late_usb_worker_reclaims_drift_time();
    usb_debt_recovery_is_bounded();
    usb_normal_receiver_absorbs_short_send_gaps();
    usb_late_grant_replays_captured_restart();
    usb_normal_burst_stays_bounded();
    usb_trim_preserves_progressing_eld();
    usb_trim_stereo_continuity();
    usb_overdue_after_recorded_fifo_losses();
    repeated_usb_trims_follow_actual_output();
    usb_burst_beyond_headroom();
    call_prefill_uses_call_clock();
    startup_keeps_one_filter_phase();
    fractional_shortage_keeps_filter();
    steady_and_stalls();clock_drift();delayed_timer_clock();send_wait_after_encoding();excessive_stall();stale_receiver_window();jitter_and_live_changes();measured_cpu_budget();
    phone_send_wait_keeps_source_time();
    phone_late_decode_keeps_unmatched_debt();
    phone_overflow_reconciles_source_time();
    phone_overflow_does_not_starve_output();
    phone_stale_receiver_window();
    phone_reprime_then_fresh_pcm();
    phone_packet_priming();
    puts("production USB pipeline: pitch, stereo, precision, cancellation, 1..40ms stalls, 10-minute clocks and bounded recovery passed");
    return 0;
}
