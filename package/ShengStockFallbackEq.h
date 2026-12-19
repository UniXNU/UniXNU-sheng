/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exact 1:1 integer Q5.27 port of SharkyWOA qcom_spk_eq.h (official Xiaomi sheng
 * odm/etc/dolby/dax-default.xml speaker_landscape, 48 kHz 7-stage biquad fit,
 * -2.16 dB pre-gain, and transparent asymptotic soft-clipper above -1.16 dBFS).
 *
 * Used strictly on the legacy no-manifest I2S bypass route (!gAudio.stockGraphs).
 * Never run on the stock AudioReach route, which already executes official Dolby DAP. */
#ifndef SHENG_STOCK_FALLBACK_EQ_H
#define SHENG_STOCK_FALLBACK_EQ_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_FB_EQ_STAGES 7u
#define SHENG_FB_EQ_QSHIFT 27u
#define SHENG_FB_EQ_PREGAIN_Q15 25566u /* round(10^(-2.16/20) * 32768) */
#define SHENG_FB_EQ_SOFTCLIP_KNEE 28672LL
#define SHENG_FB_EQ_SOFTCLIP_HEADROOM 4095LL

typedef struct {
    int32_t b0, b1, b2, ma1, ma2; /* ma1 = -a1, ma2 = -a2 */
} ShengFbBiquadQ27;

typedef struct {
    int64_t z1[2][SHENG_FB_EQ_STAGES];
    int64_t z2[2][SHENG_FB_EQ_STAGES];
} ShengFbEqState;

#ifdef __APPLE__
#define SHENG_FBEQ_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_FBEQ_RO_CONST
#endif
static const ShengFbBiquadQ27 kShengFbEqStages[SHENG_FB_EQ_STAGES] SHENG_FBEQ_RO_CONST = {
    {  133699076, -267398152,  133699076,  267396132, -133182445 }, /* HP   42 Hz  0.0 dB Q=0.71 */
    {  134517870, -265150748,  130733088,  265150748, -131033231 }, /* PK  210 Hz +1.5 dB Q=1.05 */
    {  130837764, -254640066,  124348676,  254640066, -120968712 }, /* PK  500 Hz -6.2 dB Q=0.90 */
    {  138808099, -230535313,  102100665,  230535313, -106691036 }, /* PK 2250 Hz +2.5 dB Q=1.10 */
    {  130433312, -193827722,  106651152,  193827722, -102866736 }, /* PK 4688 Hz -2.4 dB Q=2.50 */
    {  119062578,  -78000018,   84761292,   78000018,  -69606142 }, /* PK 9000 Hz -5.5 dB Q=2.00 */
    {   77894100,  -30176782,   21924668,  114080307,  -49504565 }, /* HS 8200 Hz -7.2 dB Q=0.85 */
};

static inline void sheng_fb_eq_reset(ShengFbEqState *st)
{
    uint8_t *p = (uint8_t *)st;
    for (size_t i = 0; i < sizeof(*st); ++i) p[i] = 0u;
}

static inline int64_t sheng_fb_rshift_round(int64_t v, unsigned shift)
{
    const int64_t half = (int64_t)1 << (shift - 1u);
    if (v >= 0) return (int64_t)(((uint64_t)v + (uint64_t)half) >> shift);
    const uint64_t mag = (uint64_t)(-(v + 1)) + 1ULL;
    return -(int64_t)((mag + (uint64_t)half) >> shift);
}

static inline int64_t sheng_fb_biquad_step(const ShengFbBiquadQ27 *c, int64_t x, int64_t *z1, int64_t *z2)
{
    const int64_t y = sheng_fb_rshift_round((int64_t)c->b0 * x, SHENG_FB_EQ_QSHIFT) + *z1;
    const int64_t nz1 = sheng_fb_rshift_round((int64_t)c->b1 * x + (int64_t)c->ma1 * y, SHENG_FB_EQ_QSHIFT) + *z2;
    const int64_t nz2 = sheng_fb_rshift_round((int64_t)c->b2 * x + (int64_t)c->ma2 * y, SHENG_FB_EQ_QSHIFT);
    *z1 = nz1;
    *z2 = nz2;
    return y;
}

static inline int16_t sheng_fb_softclip(int64_t x)
{
    if (x > SHENG_FB_EQ_SOFTCLIP_KNEE) {
        const int64_t d = x - SHENG_FB_EQ_SOFTCLIP_KNEE;
        const int64_t out = SHENG_FB_EQ_SOFTCLIP_KNEE + (d * SHENG_FB_EQ_SOFTCLIP_HEADROOM) / (d + SHENG_FB_EQ_SOFTCLIP_HEADROOM);
        return (int16_t)(out > 32767LL ? 32767LL : out);
    }
    if (x < -SHENG_FB_EQ_SOFTCLIP_KNEE) {
        const int64_t d = (-x) - SHENG_FB_EQ_SOFTCLIP_KNEE;
        const int64_t out = -(SHENG_FB_EQ_SOFTCLIP_KNEE + (d * SHENG_FB_EQ_SOFTCLIP_HEADROOM) / (d + SHENG_FB_EQ_SOFTCLIP_HEADROOM));
        return (int16_t)(out < -32767LL ? -32767LL : out);
    }
    return (int16_t)x;
}

/* Process interleaved 16-bit stereo 48 kHz frames in-place. */
static inline void sheng_fb_eq_process(ShengFbEqState *st, int16_t *pcm, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; ++i) {
        for (unsigned ch = 0; ch < 2u; ++ch) {
            /* Scale S16 to Q16 and apply -2.16 dB pre-gain. */
            int64_t x = (int64_t)pcm[2u * i + ch] * (int64_t)SHENG_FB_EQ_PREGAIN_Q15 * 2LL;
            for (unsigned s = 0; s < SHENG_FB_EQ_STAGES; ++s) {
                x = sheng_fb_biquad_step(&kShengFbEqStages[s], x, &st->z1[ch][s], &st->z2[ch][s]);
            }
            pcm[2u * i + ch] = sheng_fb_softclip(sheng_fb_rshift_round(x, 16u));
        }
    }
}

#ifdef __cplusplus
}
#endif
#endif
