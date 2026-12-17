// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan tests for hal/ShengAudioMic.h (input latency/safety offset, gain curve, ring wrap, underrun silence).
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "../../hal/ShengAudioMic.h"

int main(void)
{
    /* Input latency & safety offset stay decoupled from 300 ms output lead */
    assert(SHENG_AUDIO_MIC_LATENCY_FRAMES == 960u);
    assert(SHENG_AUDIO_MIC_SAFETY_FRAMES == 1920u);

    /* Gain curve: 0 -> mute, 0.75 -> 0 dB (1.0x), 1.0 -> +12 dB (~3.98x) */
    assert(sheng_mic_linear_gain(0.0f) == 0.0f);
    assert(fabsf(sheng_mic_volume_to_db(SHENG_AUDIO_MIC_DEFAULT_SCALAR) - 0.0f) < 1e-5f);
    assert(fabsf(sheng_mic_linear_gain(SHENG_AUDIO_MIC_DEFAULT_SCALAR) - 1.0f) < 1e-5f);
    assert(fabsf(sheng_mic_volume_to_db(1.0f) - 12.0f) < 1e-5f);
    assert(fabsf(sheng_mic_db_to_scalar(0.0f) - 0.75f) < 1e-5f);
    assert(sheng_mic_db_to_scalar(-40.0f) == 0.0f);
    assert(sheng_mic_db_to_scalar(20.0f) == 1.0f);

    /* Ring wrap-around & saturation */
    int16_t ring[8] = {0, 16384, -16384, 32767, -32768, 8192, -8192, 4096};
    float out[6] = {0};
    /* Start at timeline 6 (ring[6], ring[7], ring[0], ring[1]) with in_written=10 -> no miss */
    uint32_t miss = sheng_mic_read_frames(ring, 8, 10, 1, 6, 4, 1.0f, out);
    assert(miss == 0);
    assert(fabsf(out[0] - (-0.25f)) < 1e-4f);
    assert(fabsf(out[1] - 0.125f) < 1e-4f);
    assert(fabsf(out[2] - 0.0f) < 1e-4f);
    assert(fabsf(out[3] - 0.5f) < 1e-4f);

    /* Saturation at +12 dB (~3.98x) clamps to [-1.0, 1.0] */
    float gain_hi = sheng_mic_linear_gain(1.0f);
    miss = sheng_mic_read_frames(ring, 8, 8, 1, 1, 4, gain_hi, out);
    assert(miss == 0);
    assert(out[0] == 1.0f);   /* +0.5 * 3.98 -> +1.0 */
    assert(out[1] == -1.0f);  /* -0.5 * 3.98 -> -1.0 */
    assert(out[2] == 1.0f);
    assert(out[3] == -1.0f);

    /* Partial underrun: frames >= in_written are zero-filled and miss=1 */
    miss = sheng_mic_read_frames(ring, 8, 9, 1, 7, 4, 1.0f, out);
    assert(miss == 1);
    assert(fabsf(out[0] - 0.125f) < 1e-4f);
    assert(fabsf(out[1] - 0.0f) < 1e-4f);
    assert(out[2] == 0.0f && out[3] == 0.0f);

    /* Not ready -> silence and miss=1 */
    out[0] = 0.9f;
    miss = sheng_mic_read_frames(ring, 8, 100, 0, 0, 4, 1.0f, out);
    assert(miss == 1);
    for (int i = 0; i < 4; ++i) assert(out[i] == 0.0f);

    printf("audio mic host tests: latency, gain curve, wrap-around, saturation and underrun silence verified\n");
    return 0;
}
