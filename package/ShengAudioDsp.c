/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengAudioDsp.h"

/* Internal signal representation: Q27 (int16_t * 4096), giving +16 bits (+96 dB) of headroom above 0 dBFS in int32_t and 12 fractional
 * bits below 16-bit PCM LSB. Biquad coefficients are Q28 (1.0 = 268435456) so coefficients up to +-8.0 fit comfortably in int32_t and
 * 5-term Direct-Form-I 64-bit sums stay well inside +-2^61 (zero signed overflow under any adversarial waveform). */
#define DSP_SIGNAL_SCALE 4096
#define DSP_Q28_ONE 268435456LL
#define DSP_Q28_MASK 0x0fffffffULL
#define DSP_STATE_MAX_Q27 1073741823LL       /* ~8.0x full-scale internal safety clamp */
#define DSP_STATE_MIN_Q27 (-1073741824LL)
#define DSP_LIMIT_Q27 (SHENG_AUDIO_DSP_LIMIT_S16 * DSP_SIGNAL_SCALE)

typedef struct {
    int32_t b0, b1, b2, a1, a2;              /* Q28 normalized by a0: H(z) = (b0 + b1*z^-1 + b2*z^-2) / (1 + a1*z^-1 + a2*z^-2) */
} ShengBiquadCoeff;

/* 48 kHz RBJ biquad cascade tuned for sheng's six-CS35L43 direct-I2S topology (4 mid-woofers + 2 micro-tweeters, Halo DSP bypassed):
 *   Stage 0: 2nd-order Butterworth HPF, fc = 95 Hz, Q = 0.7071  (-23.2 dB @ 25 Hz: sub-bass cone-excursion & DC protection)
 *   Stage 1: Peaking bell, f0 = 210 Hz, Q = 0.90, +2.2 dB       (baffle-step lower-midrange body above excursion cutoff)
 *   Stage 2: Peaking cut,  f0 = 3500 Hz, Q = 1.20, -3.8 dB      (tames parallel woofer+tweeter 2.5-5 kHz presence harshness)
 *   Stage 3: High shelf,   f0 = 8500 Hz, Q = 0.7071, -1.5 dB    (smooths high-treble sibilant glare on direct-fed tweeters) */
static const ShengBiquadCoeff kBalancedStages[SHENG_AUDIO_DSP_STAGES] = {
    {266085395, -532170790, 266085395, -532150216, 263755908},
    {269462610, -529543939, 260281465, -529543939, 261308619},
    {250690009, -391675069, 186021969, -391675069, 168276522},
    {240543018, -118934874,  51746942, -157693272,  62612902},
};

static inline uint32_t sanitize_mode(uint32_t mode)
{
    return mode <= SHENG_AUDIO_EQ_PROTECT_ONLY ? mode : SHENG_AUDIO_EQ_BALANCED;
}

static inline uint32_t abs_s16(int16_t v)
{
    const int32_t w = (int32_t)v;
    return (uint32_t)(w < 0 ? -w : w);
}

/* Exact floor division by 2^28 with remainder in [0, 2^28 - 1] fed back to the next sample (first-order error-feedback noise shaping).
 * Uses unsigned mask extraction + exact multiple division so zero signed-shift UB occurs under -fsanitize=undefined. */
static inline int32_t biquad_step(const ShengBiquadCoeff *c, ShengBiquadState *s, int32_t x)
{
    const int64_t acc = (int64_t)c->b0 * (int64_t)x
                      + (int64_t)c->b1 * (int64_t)s->x1
                      + (int64_t)c->b2 * (int64_t)s->x2
                      - (int64_t)c->a1 * (int64_t)s->y1
                      - (int64_t)c->a2 * (int64_t)s->y2
                      + (int64_t)s->err;
    const uint32_t rem = (uint32_t)((uint64_t)acc & DSP_Q28_MASK);
    int64_t y = (acc - (int64_t)rem) / DSP_Q28_ONE;
    if (y > DSP_STATE_MAX_Q27) y = DSP_STATE_MAX_Q27;
    if (y < DSP_STATE_MIN_Q27) y = DSP_STATE_MIN_Q27;
    s->x2 = s->x1;
    s->x1 = x;
    s->y2 = s->y1;
    s->y1 = (int32_t)y;
    s->err = (int32_t)rem;
    return (int32_t)y;
}

/* Symmetrical Q27 -> int16_t rounding with final safety clamp. */
static inline int16_t q27_to_s16(int32_t v)
{
    const int32_t rounded = (v + (v >= 0 ? (DSP_SIGNAL_SCALE / 2) : -(DSP_SIGNAL_SCALE / 2))) / DSP_SIGNAL_SCALE;
    if (rounded > 32767) return 32767;
    if (rounded < -32767) return -32767;
    return (int16_t)rounded;
}

void sheng_audio_dsp_reset(ShengAudioDsp *dsp)
{
    if (!dsp) return;
    for (unsigned s = 0; s < SHENG_AUDIO_DSP_STAGES; ++s) {
        for (unsigned c = 0; c < SHENG_AUDIO_DSP_CHANNELS; ++c) {
            dsp->stage[s][c] = (ShengBiquadState){0, 0, 0, 0, 0};
        }
    }
    dsp->gain_q15 = SHENG_AUDIO_DSP_UNITY_Q15;
}

void sheng_audio_dsp_init(ShengAudioDsp *dsp, uint32_t mode)
{
    if (!dsp) return;
    *dsp = (ShengAudioDsp){0};
    dsp->active_mode = sanitize_mode(mode);
    dsp->gain_q15 = SHENG_AUDIO_DSP_UNITY_Q15;
    dsp->min_gain_q15 = SHENG_AUDIO_DSP_UNITY_Q15;
}

void sheng_audio_dsp_process(ShengAudioDsp *dsp, uint32_t requested_mode, int16_t *pcm, uint32_t frames)
{
    if (!dsp || !pcm || !frames) return;
    const uint32_t mode = sanitize_mode(requested_mode);
    if (mode != dsp->active_mode) {
        sheng_audio_dsp_reset(dsp);
        __atomic_store_n(&dsp->active_mode, mode, __ATOMIC_RELAXED);
    }

    uint32_t pre_peak = __atomic_load_n(&dsp->pre_peak, __ATOMIC_RELAXED);
    uint32_t post_peak = __atomic_load_n(&dsp->post_peak, __ATOMIC_RELAXED);
    uint32_t min_gain = __atomic_load_n(&dsp->min_gain_q15, __ATOMIC_RELAXED);
    if (min_gain == 0u || min_gain > SHENG_AUDIO_DSP_UNITY_Q15) min_gain = SHENG_AUDIO_DSP_UNITY_Q15;
    uint64_t lim_frames = 0;

    if (mode == SHENG_AUDIO_EQ_BYPASS) {
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t al = abs_s16(pcm[2u * i]);
            const uint32_t ar = abs_s16(pcm[2u * i + 1u]);
            const uint32_t p = al > ar ? al : ar;
            if (p > pre_peak) pre_peak = p;
            if (p > post_peak) post_peak = p;
        }
        __atomic_store_n(&dsp->pre_peak, pre_peak, __ATOMIC_RELAXED);
        __atomic_store_n(&dsp->post_peak, post_peak, __ATOMIC_RELAXED);
        __atomic_fetch_add(&dsp->frames_processed, (uint64_t)frames, __ATOMIC_RELAXED);
        return;
    }

    const uint32_t stage_count = (mode == SHENG_AUDIO_EQ_BALANCED) ? SHENG_AUDIO_DSP_STAGES : 1u;
    uint32_t gain_q15 = dsp->gain_q15;

    for (uint32_t i = 0; i < frames; ++i) {
        const int16_t in_l = pcm[2u * i];
        const int16_t in_r = pcm[2u * i + 1u];
        const uint32_t in_al = abs_s16(in_l);
        const uint32_t in_ar = abs_s16(in_r);
        const uint32_t in_p = in_al > in_ar ? in_al : in_ar;
        if (in_p > pre_peak) pre_peak = in_p;

        int32_t l = (int32_t)in_l * DSP_SIGNAL_SCALE;
        int32_t r = (int32_t)in_r * DSP_SIGNAL_SCALE;
        for (uint32_t s = 0; s < stage_count; ++s) {
            l = biquad_step(&kBalancedStages[s], &dsp->stage[s][0], l);
            r = biquad_step(&kBalancedStages[s], &dsp->stage[s][1], r);
        }

        /* Stereo-linked peak envelope detector: shared gain_q15 preserves exact L/R balance and stereo imaging. */
        const int32_t al = l < 0 ? -l : l;
        const int32_t ar = r < 0 ? -r : r;
        const int32_t peak_q27 = al > ar ? al : ar;

        uint32_t target_q15 = SHENG_AUDIO_DSP_UNITY_Q15;
        if (peak_q27 > DSP_LIMIT_Q27) {
            const uint64_t num = (uint64_t)DSP_LIMIT_Q27 * (uint64_t)SHENG_AUDIO_DSP_UNITY_Q15;
            uint32_t g = (uint32_t)(num / (uint64_t)peak_q27);
            if (g < SHENG_AUDIO_DSP_MIN_GAIN_Q15) g = SHENG_AUDIO_DSP_MIN_GAIN_Q15;
            target_q15 = g;
        }

        if (target_q15 < gain_q15) {
            /* Fast 2-sample soft attack for gentle peaks; instantaneous ceiling snap if current gain would exceed ceiling. */
            const uint32_t soft = (gain_q15 + target_q15) / 2u;
            const uint64_t projected = ((uint64_t)(uint32_t)peak_q27 * (uint64_t)soft) / (uint64_t)SHENG_AUDIO_DSP_UNITY_Q15;
            gain_q15 = (projected > (uint64_t)DSP_LIMIT_Q27) ? target_q15 : soft;
        } else if (gain_q15 < target_q15) {
            /* Smooth exponential release (~42.7 ms time constant at 48 kHz), never overshooting target_q15 (or 32768 unity). */
            const uint32_t step = (SHENG_AUDIO_DSP_UNITY_Q15 - gain_q15 + 2047u) / 2048u;
            gain_q15 += step;
            if (gain_q15 > target_q15) gain_q15 = target_q15;
        }

        if (gain_q15 < SHENG_AUDIO_DSP_UNITY_Q15) {
            ++lim_frames;
            if (gain_q15 < min_gain) min_gain = gain_q15;
        }

        const int64_t bias_l = l >= 0 ? 16384LL : -16384LL;
        const int64_t bias_r = r >= 0 ? 16384LL : -16384LL;
        const int32_t out_l_q27 = (int32_t)(((int64_t)l * (int64_t)gain_q15 + bias_l) / (int64_t)SHENG_AUDIO_DSP_UNITY_Q15);
        const int32_t out_r_q27 = (int32_t)(((int64_t)r * (int64_t)gain_q15 + bias_r) / (int64_t)SHENG_AUDIO_DSP_UNITY_Q15);

        const int16_t out_l = q27_to_s16(out_l_q27);
        const int16_t out_r = q27_to_s16(out_r_q27);
        pcm[2u * i] = out_l;
        pcm[2u * i + 1u] = out_r;

        const uint32_t out_al = abs_s16(out_l);
        const uint32_t out_ar = abs_s16(out_r);
        const uint32_t out_p = out_al > out_ar ? out_al : out_ar;
        if (out_p > post_peak) post_peak = out_p;
    }

    dsp->gain_q15 = gain_q15;
    __atomic_store_n(&dsp->pre_peak, pre_peak, __ATOMIC_RELAXED);
    __atomic_store_n(&dsp->post_peak, post_peak, __ATOMIC_RELAXED);
    __atomic_store_n(&dsp->min_gain_q15, min_gain, __ATOMIC_RELAXED);
    __atomic_fetch_add(&dsp->frames_processed, (uint64_t)frames, __ATOMIC_RELAXED);
    if (lim_frames) __atomic_fetch_add(&dsp->limiter_frames, lim_frames, __ATOMIC_RELAXED);
}

void sheng_audio_dsp_snapshot(const ShengAudioDsp *dsp, ShengAudioDspStats *out)
{
    if (!out) return;
    *out = (ShengAudioDspStats){0, 0, 0, 0, 0, 0};
    if (!dsp) return;
    out->mode = __atomic_load_n(&dsp->active_mode, __ATOMIC_RELAXED);
    out->frames_processed = __atomic_load_n(&dsp->frames_processed, __ATOMIC_RELAXED);
    out->limiter_frames = __atomic_load_n(&dsp->limiter_frames, __ATOMIC_RELAXED);
    out->pre_peak = __atomic_load_n(&dsp->pre_peak, __ATOMIC_RELAXED);
    out->post_peak = __atomic_load_n(&dsp->post_peak, __ATOMIC_RELAXED);
    out->min_gain_q15 = __atomic_load_n(&dsp->min_gain_q15, __ATOMIC_RELAXED);
}

static void dsp_puts(char *out, size_t limit, size_t *at, const char *s)
{
    while (*s && *at < limit) out[(*at)++] = *s++;
}

static void dsp_putu64(char *out, size_t limit, size_t *at, uint64_t v)
{
    char digits[24];
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + (unsigned)(v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL);
    while (n > 0u && *at < limit) out[(*at)++] = digits[--n];
}

size_t sheng_audio_dsp_diag_text(const ShengAudioDspStats *stats, const uint8_t amp_gains[6], uint32_t amp_stepdowns,
                                 char *out, size_t capacity)
{
    if (!out || capacity == 0u || !stats) return 0u;
    const size_t limit = capacity - 1u;
    size_t at = 0u;
    dsp_puts(out, limit, &at, "mode=");
    dsp_putu64(out, limit, &at, stats->mode);
    dsp_puts(out, limit, &at, " frames=");
    dsp_putu64(out, limit, &at, stats->frames_processed);
    dsp_puts(out, limit, &at, " pre_peak=");
    dsp_putu64(out, limit, &at, stats->pre_peak);
    dsp_puts(out, limit, &at, " post_peak=");
    dsp_putu64(out, limit, &at, stats->post_peak);
    dsp_puts(out, limit, &at, " lim_frames=");
    dsp_putu64(out, limit, &at, stats->limiter_frames);
    dsp_puts(out, limit, &at, " min_gain_q15=");
    dsp_putu64(out, limit, &at, stats->min_gain_q15);
    if (amp_gains) {
        dsp_puts(out, limit, &at, " amps=");
        for (unsigned i = 0; i < 6u; ++i) {
            if (i) dsp_puts(out, limit, &at, "/");
            dsp_putu64(out, limit, &at, amp_gains[i]);
        }
    }
    dsp_puts(out, limit, &at, " stepdowns=");
    dsp_putu64(out, limit, &at, amp_stepdowns);
    out[at] = '\0';
    return at;
}
