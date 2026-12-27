// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/btstack/playback_pcm.h"
#include "../src/btstack/playback_inspect.h"

static playback_pcm_t pcm;
static playback_resample_t work;

static int32_t quantize_double_oracle(float sample) {
    if(!isfinite(sample))return 0;
    if(sample>=1.0f)return INT32_MAX;
    if(sample<=-1.0f)return INT32_MIN;
    double scaled=(double)sample*2147483648.0;
    return (int32_t)(scaled<0?ceil(scaled-0.5):floor(scaled+0.5));
}

static void rounding_neighbors(void) {
    const float centers[]={0.0f,0.5f,1.5f,2.5f,63.5f,65535.5f,
                           4194303.5f,8388606.5f,8388607.5f,8388608.0f,
                           8388609.0f,8388611.0f,2147483520.0f};
    for(unsigned i=0;i<sizeof(centers)/sizeof(*centers);++i) {
        for(unsigned negative=0;negative<2;++negative) {
            float sample=(negative?-centers[i]:centers[i])*0x1p-31f;
            const float neighbors[]={nextafterf(sample,-INFINITY),sample,
                                     nextafterf(sample,INFINITY)};
            for(unsigned n=0;n<3;++n)
                assert(playback_pcm_quantize_q31(neighbors[n])==quantize_double_oracle(neighbors[n]));
        }
    }
    assert(playback_pcm_quantize_q31(nextafterf(0x1p-32f,0.0f))==0);
    assert(playback_pcm_quantize_q31(nextafterf(-0x1p-32f,0.0f))==0);
    assert(playback_pcm_quantize_q31(nextafterf(0x1p-32f,INFINITY))==1);
    assert(playback_pcm_quantize_q31(nextafterf(-0x1p-32f,-INFINITY))==-1);
    uint32_t bits=0x31415926;
    for(unsigned i=0;i<100000;++i) {
        bits^=bits<<13; bits^=bits>>17; bits^=bits<<5;
        float sample; memcpy(&sample,&bits,sizeof(sample));
        assert(playback_pcm_quantize_q31(sample)==quantize_double_oracle(sample));
    }
}

static void numeric_boundaries(void) {
    assert(playback_pcm_quantize_q31(NAN)==0);
    assert(playback_pcm_quantize_q31(INFINITY)==0 && playback_pcm_quantize_q31(-INFINITY)==0);
    assert(playback_pcm_quantize_q31(1)==INT32_MAX && playback_pcm_quantize_q31(2)==INT32_MAX);
    assert(playback_pcm_quantize_q31(-1)==INT32_MIN && playback_pcm_quantize_q31(-2)==INT32_MIN);
    assert(playback_pcm_quantize_q31(0x1p-32f)==1 && playback_pcm_quantize_q31(-0x1p-32f)==-1);
    assert(playback_pcm_quantize_q31(0x1p-33f)==0 && playback_pcm_quantize_q31(-0x1p-33f)==0);
    assert(playback_pcm_quantize(0x1p-20f)==0 && playback_pcm_quantize_q31(0x1p-20f)==2048);
    assert(playback_pcm_quantize_q31(0.125f+0x1p-20f)==268437504);
    const int32_t integral[]={8388607,8388608,8388609,8388611,16777218};
    for(unsigned i=0;i<sizeof(integral)/sizeof(*integral);++i) {
        float value=(float)integral[i]/2147483648.0f;
        assert(playback_pcm_quantize_q31(value)==integral[i]);
        assert(playback_pcm_quantize_q31(-value)==-integral[i]);
    }
    assert(playback_pcm_quantize_q31(8388607.5f/2147483648.0f)==8388608);
    assert(playback_pcm_quantize_q31(-8388607.5f/2147483648.0f)==-8388608);
    for(int value=INT16_MIN;value<=INT16_MAX;++value)
        assert(playback_pcm_quantize_q31((float)value/32768)==(int32_t)value*65536);
    assert(sizeof(playback_encoder_pcm_t)==4096);
}

static void ring_and_channels(void) {
    float input[1024];
    for(unsigned i=0;i<512;++i) {
        input[2*i]=(i+1)*0x1p-20f;input[2*i+1]=-(float)(i+1)*0x1p-19f;
    }
    assert(playback_pcm_reset(&pcm,1024,false));
    playback_pcm_push_float(&pcm,input,512);
    assert(pcm.samples[0]==0x1p-20f && pcm.samples[1]==-0x1p-19f);
    assert(playback_pcm_prepare_resample(&pcm,&work,480,655360));
    struct { uint32_t before;int32_t samples[960];uint32_t after; } out={.before=0x12345678,.after=0x87654321};
    playback_pcm_render_q31(&work,out.samples);
    assert(out.before==0x12345678 && out.after==0x87654321);
    for(unsigned i=0;i<480;++i) {
        int32_t n=i<PLAYBACK_FILTER_DELAY?0:(int32_t)(i-PLAYBACK_FILTER_DELAY+1);
        assert(out.samples[2*i]==n*2048 && out.samples[2*i+1]==-n*4096);
    }
    assert(pcm.used==32 && pcm.read==480 && !pcm.fraction);
    assert(playback_pcm_read_q31(&pcm,out.samples,64)==32);
    for(unsigned i=32;i<64;++i)assert(!out.samples[2*i] && !out.samples[2*i+1]);
    assert(!pcm.used);
    assert(playback_pcm_reset(&pcm,1024,true)==false);
    assert(playback_pcm_reset(&pcm,8192,true));
    assert(playback_pcm_read_q31(&pcm,out.samples,480)==0 && pcm.priming==4320);
    for(unsigned i=0;i<960;++i)assert(!out.samples[i]);
}

static void fractional_precision(void) {
    static const uint32_t rates[]={654720,655360,656000,9*65536,11*65536};
    float input[2048];
    for(unsigned i=0;i<1024;++i) {
        input[2*i]=(float)(sin(i*.13)*0x1p-20);
        input[2*i+1]=(float)(cos(i*.07)*0x1p-21);
    }
    for(unsigned rate=0;rate<sizeof(rates)/sizeof(*rates);++rate) {
        assert(playback_pcm_reset(&pcm,2048,false));
        playback_pcm_push_float(&pcm,input,1024);pcm.fraction=327680;
        assert(playback_pcm_prepare_resample(&pcm,&work,480,rates[rate]));
        int32_t output[960];playback_pcm_render_q31(&work,output);
        unsigned nonzero_low=0;
        for(unsigned i=64;i<480;++i) {
            const uint32_t denominator=655360;
            uint32_t position=work.fraction+i*work.rate;
            uint32_t phase=(position%denominator)*PLAYBACK_FILTER_PHASES;
            unsigned bin=phase/denominator;
            double blend=(double)(phase%denominator)/denominator;
            uint32_t center=PLAYBACK_FILTER_TAPS+position/denominator;
            unsigned filter=work.rate>denominator+denominator/20?1:0;
            for(unsigned ch=0;ch<2;++ch) {
                double expected=0;
                for(unsigned tap=0;tap<PLAYBACK_FILTER_TAPS;++tap) {
                    double c=playback_filter[filter][bin][tap]+blend*
                        ((double)playback_filter[filter][bin+1][tap]-playback_filter[filter][bin][tap]);
                    expected+=c*work.samples[2*(center-tap)+ch];
                }
                long long wanted=llround(expected*2147483648.0);
                assert(llabs((long long)output[2*i+ch]-wanted)<=1);
                if(output[2*i+ch] && ((uint32_t)output[2*i+ch]&65535))++nonzero_low;
            }
        }
        assert(nonzero_low>700); // An S16 intermediate would turn this quiet fixture into silence.
    }
}

static void inspect_keeps_its_q15_contract(void) {
    playback_inspect_t inspect={0};
    int32_t input[]={0,2048,-2048,INT32_MIN,INT32_MAX};
    playback_inspect_samples_q31(&inspect,input,5,123);
    assert(inspect.stats[4]==5 && inspect.stats[5]==4 && inspect.stats[6]==32768 && inspect.stats[7]==123);
    playback_inspect_samples_q31(&inspect,input+1,2,124);
    assert(inspect.stats[4]==7 && inspect.stats[5]==6 && !inspect.stats[6] && inspect.stats[7]==124);
}

// Original per-frame convolution supplies the reference for the optimized renderers.
static void check_filter_equivalence(void) {
    static playback_q31_t wide[2048];
    static int16_t narrow[2048];
    const uint32_t denominator=655360u;
    unsigned filter=work.rate>denominator+denominator/20u;
    playback_pcm_render_q31(&work,wide);
    playback_pcm_render(&work,narrow);
    for(unsigned frame=0;frame<work.frames;++frame) {
        uint32_t position=work.fraction+frame*work.rate;
        unsigned center=PLAYBACK_FILTER_TAPS+position/denominator;
        unsigned phase=(position%denominator)*PLAYBACK_FILTER_PHASES;
        unsigned bin=phase/denominator;
        float blend=(float)(phase%denominator)/denominator;
        for(unsigned ch=0;ch<2;++ch) {
            float sample=0;
            if(!filter && !phase) sample=work.samples[2*(center-PLAYBACK_FILTER_DELAY)+ch];
            else for(unsigned tap=0;tap<PLAYBACK_FILTER_TAPS;++tap) {
                float c=playback_filter[filter][bin][tap]+blend*
                    (playback_filter[filter][bin+1][tap]-playback_filter[filter][bin][tap]);
                sample+=c*work.samples[2*(center-tap)+ch];
            }
            assert(wide[2*frame+ch]==playback_pcm_quantize_q31(sample));
            assert(narrow[2*frame+ch]==playback_pcm_quantize(sample));
        }
    }
}

static void filter_equivalence(void) {
    unsigned seed=101;
    for(unsigned i=0;i<sizeof(work.samples)/sizeof(work.samples[0]);++i) {
        seed=seed*1664525u+1013904223u;
        work.samples[i]=((int)(seed>>8)-8388608)*((i&2u)?0x1p-22f:0x1p-36f);
    }
    work.frames=480;
    const unsigned phases[]={0,1,327680,634880,655359};
    for(unsigned consumed=384;consumed<=528;consumed+=3) {
        work.rate=consumed/3u*4096u;
        for(unsigned f=0;f<sizeof(phases)/sizeof(phases[0]);++f) {
            work.fraction=phases[f];
            check_filter_equivalence();
        }
    }
    const unsigned sizes[]={1,7,8,9,480,1024};
    for(unsigned direction=0;direction<2;++direction) {
        work.rate=direction?656000u:654720u;
        for(unsigned phase=0;phase<1024;++phase) {
            work.fraction=phase*640u;
            work.frames=sizes[phase%(sizeof(sizes)/sizeof(sizes[0]))];
            check_filter_equivalence();
        }
        for(unsigned f=0;f<sizeof(phases)/sizeof(phases[0]);++f) {
            work.fraction=phases[f];work.frames=480;check_filter_equivalence();
        }
    }
}

static void wrapped_history(void) {
    float input[40];
    int32_t output[32];
    for(unsigned i=0;i<20;++i) {input[2*i]=(float)(i+1)/32;input[2*i+1]=-input[2*i];}
    assert(playback_pcm_reset(&pcm,16,false));
    playback_pcm_push_float(&pcm,input,8);
    assert(playback_pcm_read_q31(&pcm,output,6)==6 && pcm.used==2);
    playback_pcm_push_float(&pcm,input+16,12);
    assert(pcm.used==14 && pcm.read==6);
    assert(!playback_pcm_consume(&pcm,15));
    assert(pcm.used==14 && pcm.read==6);
    assert(playback_pcm_consume(&pcm,10) && pcm.used==4 && pcm.read==0);
    assert(!memcmp(pcm.history+(PLAYBACK_FILTER_TAPS-16)*2,input,32*sizeof(float)));
    playback_pcm_push_float(&pcm,input,20);
    assert(pcm.used==16 && playback_pcm_limit(&pcm,4)==12);
    assert(playback_pcm_read_q31(&pcm,output,4)==4);
    for(unsigned i=0;i<4;++i) {
        assert(output[2*i]==playback_pcm_quantize_q31(input[2*(i+16)]));
        assert(output[2*i+1]==-output[2*i]);
    }
    playback_pcm_clear(&pcm,16);
    assert(!pcm.used && !pcm.fraction);
    for(unsigned i=0;i<2*PLAYBACK_FILTER_TAPS;++i)assert(!pcm.history[i]);
}

static void recovery_crossfade(void) {
    // Let the outgoing span wrap on the first stall and the retained one
    // wrap on the second. Its 34-frame trim has already been counted.
    static float input[(480+6274)*2];
    for(unsigned second=0;second<2;++second) {
        unsigned queued=second?6274:5412, prior=second?34:0, skip=queued-1920;
        unsigned start=PLAYBACK_PCM_FRAMES-23-(second?skip:0);
        assert(playback_pcm_reset(&pcm,PLAYBACK_PCM_FRAMES,false));
        pcm.read=start-480;
        for(unsigned i=0;i<480+queued;++i) {
            // Different stereo ramps, below one S16 step.
            input[2*i]=(i<480+skip?1:-1)*(float)(1+i%129)*0x1p-24f;
            input[2*i+1]=(i<480+skip?-1:1)*(float)(1+i%251)*0x1p-23f;
        }
        playback_pcm_push_float(&pcm,input,480+queued);
        pcm.fraction=second?327680:0;
        assert(playback_pcm_prepare_resample(&pcm,&work,480,655360));
        assert(playback_pcm_limit(&pcm,queued-prior)==prior);
        assert(playback_pcm_rebase(&pcm,1920,prior)==skip-prior);
        assert(pcm.read==(start+skip)%pcm.capacity && pcm.used==1920 && !pcm.dropped_pending);
        assert(playback_pcm_prepare_resample(&pcm,&work,480,655360));
        assert(work.fraction==(second?327680u:0u) && pcm.fraction==work.fraction);
        assert(!memcmp(work.samples,input+2*(480-PLAYBACK_FILTER_TAPS),sizeof(pcm.history)));
        const float *out=work.samples+2*PLAYBACK_FILTER_TAPS;
        for(unsigned i=0;i<480;++i)for(unsigned ch=0;ch<2;++ch) {
            unsigned k=2*(480+i)+ch;
            float actual=out[2*i+ch];
            if(!i)assert(actual==input[k]);
            else if(i>=96)assert(actual==input[k+2*skip]);
            else {
                double expected=(input[k]*(96.0-i)+input[k+2*skip]*i)/96.0;
                assert(fabs(actual-expected)<1e-10);
            }
        }
    }

    // A short, already charged trim can leave overlapping spans across wrap.
    // Compare every sample to the original input, including both ends of the fade.
    const unsigned losses[]={1,19,48,95,96,144,480};
    for (unsigned n=0;n<sizeof(losses)/sizeof(*losses);++n) {
        unsigned lost=losses[n];
        assert(playback_pcm_reset(&pcm,1024,false));
        pcm.read=pcm.capacity-18;
        playback_pcm_push_float(&pcm,input,480+lost);
        assert(playback_pcm_limit(&pcm,480)==lost);
        uint32_t retained=pcm.read;
        assert(!playback_pcm_rebase(&pcm,480,lost));
        assert(pcm.read==retained && pcm.used==480 && !pcm.dropped_pending);
        for (unsigned i=0;i<480;++i) for (unsigned ch=0;ch<2;++ch) {
            double t=i<96 ? i/96.0 : 1.0;
            double expected=input[2*i+ch]*(1.0-t)+input[2*(i+lost)+ch]*t;
            assert(fabs(pcm.samples[2*((retained+i)%pcm.capacity)+ch]-expected)<1e-10);
        }
    }

    // A real overwrite leaves no valid lookback beyond the ring head.
    assert(playback_pcm_reset(&pcm,512,false));
    playback_pcm_push_float(&pcm,input,546);
    uint32_t head=pcm.read;
    assert(!playback_pcm_rebase(&pcm,512,34) && pcm.read==head);
    assert(pcm.samples[2*head]==input[2*34]);
    assert(playback_pcm_rebase(&pcm,256,34)==256 && pcm.dropped_pending==34);
    assert(pcm.samples[2*pcm.read]==input[2*34]);
}

static void resampled_history(void) {
    float input[1200]={0};
    int32_t output[32];
    assert(playback_pcm_reset(&pcm,1024,false));
    playback_pcm_push_float(&pcm,input,600);
    assert(playback_pcm_prepare_resample(&pcm,&work,480,655360));
    assert(pcm.read==480 && pcm.used==120);
    assert(!playback_pcm_prepare_resample(&pcm,&work,480,9u*65536u));
    assert(pcm.read==480 && pcm.used==120);
    assert(playback_pcm_reset(&pcm,1024,false));
    playback_pcm_push_float(&pcm,input,432);
    pcm.fraction=634880;
    uint32_t missing=0;
    assert(playback_pcm_prepare_resample_fill(&pcm,&work,480,9u*65536u,&missing));
    assert(missing==1 && pcm.used==0);
    assert(pcm.fraction==634880); // A missing lookahead preserves the fractional phase.
    assert(memcmp(pcm.history,work.samples+432*2,sizeof(pcm.history))==0);
    assert(playback_pcm_reset(&pcm,1024,false));
    playback_pcm_push_float(&pcm,input,100);
    assert(playback_pcm_prepare_resample_fill(&pcm,&work,480,655360,&missing));
    assert(missing==380 && !pcm.used && pcm.read==100);
    assert(!pcm.fraction && memcmp(pcm.history,work.samples+480*2,sizeof(pcm.history))==0);
    assert(playback_pcm_reset(&pcm,8192,true));
    playback_pcm_push_float(&pcm,input,24);
    assert(playback_pcm_read_q31(&pcm,output,16)==0 && pcm.used==24);
}

static void raw_shortage(void) {
    float input[32];
    int32_t output[32];
    for(unsigned i=0;i<16;++i) {input[2*i]=(i+1)/32.0f;input[2*i+1]=-input[2*i];}
    assert(playback_pcm_reset(&pcm,64,false));
    playback_pcm_push_float(&pcm,input,16);
    assert(playback_pcm_read_q31(&pcm,output,8)==8);
    assert(playback_pcm_read_q31(&pcm,output,16)==8 && !pcm.used);
    for(unsigned i=0;i<8;++i)assert(output[2*i]==(int32_t)(i+9)*67108864 && output[2*i+1]==-output[2*i]);
    for(unsigned i=16;i<32;++i)assert(!output[i]);
    assert(memcmp(pcm.history+(PLAYBACK_FILTER_TAPS-16)*2,input,sizeof(input))==0);
    playback_pcm_push_float(&pcm,input,16);
    assert(playback_pcm_read_q31(&pcm,output,8)==8);
}

int main(void) {
    numeric_boundaries();rounding_neighbors();ring_and_channels();fractional_precision();inspect_keeps_its_q15_contract();
    wrapped_history();recovery_crossfade();resampled_history();raw_shortage();filter_equivalence();
    puts("Q31 PCM: precision, stereo, priming, FIR, scratch bound and retained FIR history and transition phase reuse passed");
    return 0;
}
