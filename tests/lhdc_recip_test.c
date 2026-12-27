// SPDX-License-Identifier: GPL-3.0-only
// Exercise both forms with the shipped LHDC mantissas and exact float rounding.
#include <assert.h>
#include <stdio.h>
#include "../3rd-party/lhdcv5/decoder/lhdc_sns_synth.c"

int main(void) {
    for (int sf=-3000; sf<=3000; ++sf) {
        int idx=sf<0 ? (sf+0xa0f)>>4 : sf>>4;
        if (idx<0) idx=0;
        if (idx>160) idx=160;
        volatile float cached=1.0f/(float)LHDC_POW2_MANT[idx];
        float expected=cached*(sf<0 ? 0x1p30f : 0x1p20f);
        float actual=sns_band_gain_recip(sf);
        assert(memcmp(&actual,&expected,sizeof(actual))==0);
    }
    puts("LHDC: hardware division matches the cached reciprocal over every gain index");
    return 0;
}
