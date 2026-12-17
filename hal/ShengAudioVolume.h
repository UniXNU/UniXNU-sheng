/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_AUDIO_VOLUME_H
#define SHENG_AUDIO_VOLUME_H
#include <math.h>
#include <stdint.h>
/* Perceptual 16-step speaker volume curve for sheng without DAP Volume Leveler
 * / Media Intelligence AGC boost. The previous av4 table was concave-up in dB
 * (+2.5..+4.0 dB/step from -51 to 0 dB), leaving 50% at -31 dB (2.8% gain) and
 * 70% at -19.2 dB (11.0% gain, ~1/4 perceived loudness) while cramming 24 dB
 * into steps 10..16. Use a concave-down perceptual taper: coarse step 1 starts
 * at -40 dB (audible quiet listening), rising with non-increasing increments
 * (+5.0 down to +1.0 dB/step) through -26.5 dB (25%), -13.0 dB (50%), -6.2 dB
 * (70%, ~0.49 linear gain matching s^2 audio taper) to exact 0 dB unity at
 * 100% (never > 1.0). Sub-step-1 fine control still reaches the -72 dB floor
 * and scalar <= 0 mutes exactly. */
#define SHENG_VOLUME_MIN_DB (-72.0f)
static const float sheng_volume_db_steps[17] = {
    -72, -40, -35, -30.5f, -26.5f, -22.5f, -19, -16, -13,
    -10.5f, -8.5f, -6.5f, -5, -3.5f, -2, -1, 0
};
static inline float sheng_volume_to_db(float v) {
    if(!isfinite(v)||v<=0)return SHENG_VOLUME_MIN_DB;
    if(v>=1)return 0;
    const float step=v*16;
    const unsigned lower=(unsigned)step;
    return sheng_volume_db_steps[lower]+(sheng_volume_db_steps[lower+1]-sheng_volume_db_steps[lower])*(step-lower);
}
static inline float sheng_volume_to_scalar(float db) {
    if(!isfinite(db)||db<=SHENG_VOLUME_MIN_DB)return 0;
    if(db>=0)return 1;
    for(unsigned upper=1;upper<17;++upper)
        if(db<=sheng_volume_db_steps[upper])
            return ((upper-1)+(db-sheng_volume_db_steps[upper-1])/(sheng_volume_db_steps[upper]-sheng_volume_db_steps[upper-1]))/16;
    return 1;
}
static inline uint32_t sheng_audio_hash(uint32_t x) {x^=x>>16;x*=0x7feb352du;x^=x>>15;x*=0x846ca68bu;return x^(x>>16);}
/* TPDF dither before the 16-bit shared ring conversion. Silence stays exact zero;
 * no mutable PRNG shared between CoreAudio's independent IO contexts. */
static inline int16_t sheng_audio_quantize(float mixed,uint32_t seed,int dither) {
    if(!isfinite(mixed))return 0;
    float scaled=mixed*32767.0f;
    if(dither)scaled+=((float)(sheng_audio_hash(seed)&65535)-(float)(sheng_audio_hash(seed^0xa3c59ac3u)&65535))/65536.0f;
    if(scaled>=32767)return 32767;
    if(scaled<=-32768)return -32768;
    return (int16_t)(scaled>=0?scaled+0.5f:scaled-0.5f);
}
#endif
