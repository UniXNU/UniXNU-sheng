/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C microphone input helpers for hal/ShengAudioPlugIn.c, host-tested by package/tests/audio_mic_host.c.
 * Keeps input latency/safety offset decoupled from the 300 ms output lead, provides a software input gain
 * curve (-36 dB .. +12 dB, scalar 0 mutes, default 0.75 = 0 dB), and safely reads mono 16-bit PCM frames
 * from the shared capture ring into CoreAudio float buffers. */
#ifndef SHENG_AUDIO_MIC_H
#define SHENG_AUDIO_MIC_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include "ShengAudioAbi.h"

/* Input path latency and safety offset: 20 ms latency + 40 ms safety offset (independent of output lead_frames). */
#define SHENG_AUDIO_MIC_LATENCY_FRAMES (2u * SHENG_AUDIO_PERIOD_FRAMES)
#define SHENG_AUDIO_MIC_SAFETY_FRAMES  (4u * SHENG_AUDIO_PERIOD_FRAMES)

/* Software input gain range: -36 dB to +12 dB; scalar 0.75 corresponds to 0 dB (unity gain). */
#define SHENG_AUDIO_MIC_MIN_DB (-36.0f)
#define SHENG_AUDIO_MIC_MAX_DB (12.0f)
#define SHENG_AUDIO_MIC_DEFAULT_SCALAR (0.75f)

static inline float sheng_mic_volume_to_db(float scalar)
{
    if (scalar <= 0.0f) return SHENG_AUDIO_MIC_MIN_DB;
    if (scalar >= 1.0f) return SHENG_AUDIO_MIC_MAX_DB;
    return SHENG_AUDIO_MIC_MIN_DB + scalar * (SHENG_AUDIO_MIC_MAX_DB - SHENG_AUDIO_MIC_MIN_DB);
}

static inline float sheng_mic_db_to_scalar(float db)
{
    if (db <= SHENG_AUDIO_MIC_MIN_DB) return 0.0f;
    if (db >= SHENG_AUDIO_MIC_MAX_DB) return 1.0f;
    return (db - SHENG_AUDIO_MIC_MIN_DB) / (SHENG_AUDIO_MIC_MAX_DB - SHENG_AUDIO_MIC_MIN_DB);
}

static inline float sheng_mic_linear_gain(float scalar)
{
    if (scalar <= 0.0f) return 0.0f;
    return powf(10.0f, sheng_mic_volume_to_db(scalar) / 20.0f);
}

/* Read `frames` mono samples starting at timeline `sample_time` from `ring` (capacity `ring_frames`),
 * applying `linear_gain` with [-1.0f, 1.0f] saturation. Returns 1 if any requested frame was past
 * `in_written` or if `input_ready` is 0 (a miss), otherwise 0. Uncaptured frames are zero-filled. */
static inline uint32_t sheng_mic_read_frames(const int16_t *ring, uint32_t ring_frames, uint64_t in_written,
                                             uint32_t input_ready, uint64_t sample_time, uint32_t frames,
                                             float linear_gain, float *dst)
{
    if (!dst || !frames) return 0;
    if (!ring || !ring_frames || !input_ready) {
        for (uint32_t i = 0; i < frames; ++i) dst[i] = 0.0f;
        return 1;
    }
    const uint32_t missed = (sample_time > in_written || frames > in_written - sample_time) ? 1u : 0u;
    for (uint32_t i = 0; i < frames; ++i) {
        const uint64_t t = sample_time + i;
        if (t < in_written) {
            float v = ((float)ring[t % ring_frames] / 32768.0f) * linear_gain;
            if (v > 1.0f) v = 1.0f;
            else if (v < -1.0f) v = -1.0f;
            dst[i] = v;
        } else {
            dst[i] = 0.0f;
        }
    }
    return missed;
}

#endif
