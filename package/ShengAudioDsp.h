/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fixed-point 48 kHz stereo speaker equalization, sub-bass excursion high-pass filtering and coupled peak envelope limiting for the six
 * CS35L43 amplifiers of the sheng board. Compiled with -mgeneral-regs-only for XNU kernel use: strictly integer arithmetic (Q27 signal
 * path, Q28 biquad coefficients with first-order error-feedback noise shaping, Q15 stereo-linked limiter envelope), zero floating point
 * and zero dynamic allocation. */
#ifndef SHENG_AUDIO_DSP_H
#define SHENG_AUDIO_DSP_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_AUDIO_DSP_RATE 48000u
#define SHENG_AUDIO_DSP_CHANNELS 2u
#define SHENG_AUDIO_DSP_STAGES 4u
#define SHENG_AUDIO_DSP_LIMIT_S16 30900      /* -0.51 dBFS ceiling: leaves inter-sample DAC margin */
#define SHENG_AUDIO_DSP_UNITY_Q15 32768u
#define SHENG_AUDIO_DSP_MIN_GAIN_Q15 1024u   /* -30.1 dB floor */
#define SHENG_AUDIO_DSP_DIAG_TEXT 256u

enum {
    SHENG_AUDIO_EQ_BYPASS = 0,               /* bit-exact pass-through (telemetry still recorded) */
    SHENG_AUDIO_EQ_BALANCED = 1,             /* 95 Hz excursion HPF + 210 Hz warmth + 3.5 kHz anti-harshness + 8.5 kHz de-ess + limiter */
    SHENG_AUDIO_EQ_PROTECT_ONLY = 2          /* 95 Hz excursion HPF + stereo-linked peak limiter (flat >= 200 Hz) */
};

typedef struct {
    int32_t x1, x2;
    int32_t y1, y2;
    int32_t err;                             /* Q28 first-order quantization error feedback */
} ShengBiquadState;

typedef struct {
    uint32_t active_mode;
    uint32_t gain_q15;                       /* coupled L/R limiter gain in [1024, 32768] */
    ShengBiquadState stage[SHENG_AUDIO_DSP_STAGES][SHENG_AUDIO_DSP_CHANNELS];
    /* Lock-free atomic telemetry counters readable from sysctl / BootLog without blocking the audio thread. */
    uint64_t frames_processed;
    uint64_t limiter_frames;
    uint32_t pre_peak;
    uint32_t post_peak;
    uint32_t min_gain_q15;
} ShengAudioDsp;

typedef struct {
    uint32_t mode;
    uint64_t frames_processed;
    uint64_t limiter_frames;
    uint32_t pre_peak;
    uint32_t post_peak;
    uint32_t min_gain_q15;
} ShengAudioDspStats;

static inline int sheng_audio_dsp_valid_mode(int mode)
{
    return mode >= SHENG_AUDIO_EQ_BYPASS && mode <= SHENG_AUDIO_EQ_PROTECT_ONLY;
}

void sheng_audio_dsp_init(ShengAudioDsp *dsp, uint32_t mode);
/* Clears biquad delay lines and restores unity limiter gain on stream start/mode switch; preserves cumulative telemetry. */
void sheng_audio_dsp_reset(ShengAudioDsp *dsp);
void sheng_audio_dsp_process(ShengAudioDsp *dsp, uint32_t requested_mode, int16_t *pcm, uint32_t frames);
void sheng_audio_dsp_snapshot(const ShengAudioDsp *dsp, ShengAudioDspStats *out);
size_t sheng_audio_dsp_diag_text(const ShengAudioDspStats *stats, const uint8_t amp_gains[6], uint32_t amp_stepdowns,
                                 char *out, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
