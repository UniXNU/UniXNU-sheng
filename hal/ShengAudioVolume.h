/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_AUDIO_VOLUME_H
#define SHENG_AUDIO_VOLUME_H
#include <math.h>
#include <stdint.h>
/* Adapt the sheng speaker range to macOS's 16 coarse key steps after disabling
 * DAP Volume Leveler / Media Intelligence AGC in av3. On av3 without AGC boost,
 * steps 1..4 (-60..-54 dB) were nearly inaudible and step 5 (-51 dB) was the
 * first normal quiet level. Start step 1 at -51 dB with 2.5 dB increments
 * through step 4 (0.625 dB per quarter step), widening smoothly through 3.0 and
 * 3.5 dB to 4.0 dB per coarse step up to 0 dB. Sub-step-1 fine control still
 * reaches the -72 dB floor and zero scalar mutes exactly. */
#define SHENG_VOLUME_MIN_DB (-72.0f)
static const float sheng_volume_db_steps[17] = {
    -72, -51, -48.5f, -46, -43.5f, -40.5f, -37.5f, -34.5f, -31,
    -27.5f, -24, -20, -16, -12, -8, -4, 0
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
