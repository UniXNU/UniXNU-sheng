// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the fixed-point 48 kHz speaker EQ, excursion HPF and coupled stereo peak limiter (package/ShengAudioDsp.c).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengAudioDsp.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static unsigned checks;
#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
    ++checks; \
} while (0)

/* Measures steady-state gain in dB at freq_hz using a -12 dBFS (amplitude 8192) stereo sine wave so the peak limiter stays at unity. */
static double measure_gain_db(uint32_t mode, double freq_hz)
{
    enum { SettleFrames = 9600, MeasureFrames = 9600, Chunk = 480 };
    ShengAudioDsp dsp;
    sheng_audio_dsp_init(&dsp, mode);
    int16_t buf[Chunk * 2];
    double in_sq = 0.0, out_sq = 0.0;
    const double amp = 8192.0;

    for (uint32_t base = 0; base < SettleFrames + MeasureFrames; base += Chunk) {
        for (uint32_t i = 0; i < Chunk; ++i) {
            const double phase = 2.0 * M_PI * freq_hz * (double)(base + i) / (double)SHENG_AUDIO_DSP_RATE;
            const int16_t s = (int16_t)lrint(amp * sin(phase));
            buf[2u * i] = s;
            buf[2u * i + 1u] = (int16_t)(-s);
            if (base >= SettleFrames) in_sq += (double)s * (double)s;
        }
        sheng_audio_dsp_process(&dsp, mode, buf, Chunk);
        if (base >= SettleFrames) {
            for (uint32_t i = 0; i < Chunk; ++i) {
                const double l = (double)buf[2u * i];
                const double r = (double)buf[2u * i + 1u];
                out_sq += 0.5 * (l * l + r * r);
                /* Symmetric L = -R input must yield near-exact L = -R output. */
                CHECK(abs((int)buf[2u * i] + (int)buf[2u * i + 1u]) <= 2);
            }
        }
    }
    CHECK(dsp.gain_q15 == SHENG_AUDIO_DSP_UNITY_Q15);
    return 10.0 * log10(out_sq / in_sq);
}

/* Measures steady-state 1 kHz THD+N ratio (in dB relative to fundamental) after filter/limiter settling using coherent DFT projection. */
static double measure_thdn_1khz_db(uint32_t mode, double amplitude)
{
    enum { Settle = 12000, Window = 9600, Chunk = 480 };   /* 9600 @ 48 kHz = exact 200 cycles of 1 kHz */
    ShengAudioDsp dsp;
    sheng_audio_dsp_init(&dsp, mode);
    int16_t buf[Chunk * 2];
    double re = 0.0, im = 0.0, total_sq = 0.0;

    for (uint32_t base = 0; base < Settle + Window; base += Chunk) {
        for (uint32_t i = 0; i < Chunk; ++i) {
            const double ph = 2.0 * M_PI * 1000.0 * (double)(base + i) / (double)SHENG_AUDIO_DSP_RATE;
            const double raw = amplitude * sin(ph);
            /* Clamp only when testing <= full-scale input; for +6 dB internal boost test use 210 Hz or feed clamped int16. */
            const int32_t c = (int32_t)lrint(raw > 32767.0 ? 32767.0 : raw < -32768.0 ? -32768.0 : raw);
            buf[2u * i] = buf[2u * i + 1u] = (int16_t)c;
        }
        sheng_audio_dsp_process(&dsp, mode, buf, Chunk);
        if (base >= Settle) {
            for (uint32_t i = 0; i < Chunk; ++i) {
                const uint32_t n = (base - Settle) + i;
                const double ph = 2.0 * M_PI * 1000.0 * (double)n / (double)SHENG_AUDIO_DSP_RATE;
                const double y = (double)buf[2u * i];
                re += y * cos(ph);
                im += y * sin(ph);
                total_sq += y * y;
            }
        }
    }
    const double fund_amp = 2.0 * hypot(re, im) / (double)Window;
    const double fund_sq = 0.5 * fund_amp * fund_amp * (double)Window;
    double dist_sq = total_sq - fund_sq;
    if (dist_sq < 1e-9) dist_sq = 1e-9;
    return 10.0 * log10(dist_sq / fund_sq);
}

int main(void)
{
    /* 1. Mode validation & bypass bit-exactness across full int16_t range [-32768, 32767]. */
    CHECK(sheng_audio_dsp_valid_mode(SHENG_AUDIO_EQ_BYPASS));
    CHECK(sheng_audio_dsp_valid_mode(SHENG_AUDIO_EQ_BALANCED));
    CHECK(sheng_audio_dsp_valid_mode(SHENG_AUDIO_EQ_PROTECT_ONLY));
    CHECK(!sheng_audio_dsp_valid_mode(-1) && !sheng_audio_dsp_valid_mode(3));

    ShengAudioDsp dsp;
    sheng_audio_dsp_init(&dsp, SHENG_AUDIO_EQ_BYPASS);
    int16_t sweep[1024 * 2], orig[1024 * 2];
    for (int i = 0; i < 1024; ++i) {
        const int16_t l = (int16_t)(-32768 + i * 64);
        const int16_t r = (i == 1023) ? 32767 : (int16_t)(32767 - i * 64);
        sweep[2 * i] = orig[2 * i] = l;
        sweep[2 * i + 1] = orig[2 * i + 1] = r;
    }
    sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BYPASS, sweep, 1024);
    CHECK(memcmp(sweep, orig, sizeof sweep) == 0);
    ShengAudioDspStats st;
    sheng_audio_dsp_snapshot(&dsp, &st);
    CHECK(st.mode == SHENG_AUDIO_EQ_BYPASS && st.frames_processed == 1024u);
    CHECK(st.pre_peak == 32768u && st.post_peak == 32768u && st.limiter_frames == 0u);

    /* 2. Frequency response of Balanced 6-Speaker EQ + Excursion HPF (Profile 1). */
    const double g25_eq = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, 25.0);
    const double g50_eq = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, 50.0);
    const double g210_eq = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, 210.0);
    const double g1k_eq = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, 1000.0);
    const double g3k5_eq = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, 3500.0);
    const double g12k_eq = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, 12000.0);

    CHECK(g25_eq < -21.5 && g25_eq > -25.0);    /* sub-bass cone-excursion cutoff (~-23.2 dB @ 25 Hz) */
    CHECK(g50_eq < -10.0 && g50_eq > -13.0);    /* ~-11.3 dB @ 50 Hz */
    CHECK(g210_eq > 1.6 && g210_eq < 2.4);      /* baffle-step warmth compensation (~+2.01 dB @ 210 Hz) */
    CHECK(g1k_eq > -0.4 && g1k_eq < 0.2);       /* 1 kHz reference unity (~-0.11 dB) */
    CHECK(g3k5_eq < -3.4 && g3k5_eq > -4.2);    /* anti-harshness upper-mid cut (~-3.82 dB @ 3.5 kHz) */
    CHECK(g12k_eq < -1.1 && g12k_eq > -1.9);    /* smooth high-treble sibilance shelf (~-1.46 dB @ 12 kHz) */

    /* 3. Frequency response of Excursion HPF + Limiter Only (Profile 2: flat passband >= 200 Hz). */
    const double g25_hpf = measure_gain_db(SHENG_AUDIO_EQ_PROTECT_ONLY, 25.0);
    const double g210_hpf = measure_gain_db(SHENG_AUDIO_EQ_PROTECT_ONLY, 210.0);
    const double g1k_hpf = measure_gain_db(SHENG_AUDIO_EQ_PROTECT_ONLY, 1000.0);
    const double g3k5_hpf = measure_gain_db(SHENG_AUDIO_EQ_PROTECT_ONLY, 3500.0);
    const double g12k_hpf = measure_gain_db(SHENG_AUDIO_EQ_PROTECT_ONLY, 12000.0);

    CHECK(g25_hpf < -21.5 && g25_hpf > -25.0);
    CHECK(g210_hpf > -0.45 && g210_hpf < 0.10);
    CHECK(fabs(g1k_hpf) < 0.10);
    CHECK(fabs(g3k5_hpf) < 0.10);
    CHECK(fabs(g12k_hpf) < 0.10);

    /* 4. DC offset rejection & zero limit-cycle decay into silence. */
    sheng_audio_dsp_init(&dsp, SHENG_AUDIO_EQ_BALANCED);
    int16_t block[480 * 2];
    for (unsigned p = 0; p < 30; ++p) {
        for (unsigned i = 0; i < 480; ++i) {
            block[2 * i] = 18000;
            block[2 * i + 1] = -18000;
        }
        sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BALANCED, block, 480);
    }
    /* After 300 ms of pure DC, HPF output must reject DC to within +-2 LSB. */
    for (unsigned i = 400; i < 480; ++i) {
        CHECK(abs((int)block[2 * i]) <= 2);
        CHECK(abs((int)block[2 * i + 1]) <= 2);
    }
    /* Feed 1.5 s of silence after a full-scale transient and verify zero limit-cycle oscillation (exact 0). */
    for (unsigned i = 0; i < 480; ++i) {
        block[2 * i] = (i & 16u) ? 32767 : -32768;
        block[2 * i + 1] = (i & 16u) ? -32768 : 32767;
    }
    sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BALANCED, block, 480);
    for (unsigned p = 0; p < 150; ++p) {
        memset(block, 0, sizeof block);
        sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BALANCED, block, 480);
    }
    for (unsigned i = 0; i < 480; ++i) {
        CHECK(block[2 * i] == 0 && block[2 * i + 1] == 0);
    }

    /* 5. Overload limiting, zero brick-wall clipping, stereo image L/R ratio lock, and smooth unity recovery. */
    sheng_audio_dsp_init(&dsp, SHENG_AUDIO_EQ_BALANCED);
    for (unsigned p = 0; p < 40; ++p) {
        for (unsigned i = 0; i < 480; ++i) {
            /* 210 Hz full-scale sine (+2 dB EQ boost pushes internal peak > 41000) with L = 2 * R stereo panning. */
            const double ph = 2.0 * M_PI * 210.0 * (double)(p * 480u + i) / 48000.0;
            const double s = sin(ph);
            block[2 * i] = (int16_t)lrint(32767.0 * s);
            block[2 * i + 1] = (int16_t)lrint(16383.5 * s);
        }
        sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BALANCED, block, 480);
        for (unsigned i = 0; i < 480; ++i) {
            const int l = block[2 * i], r = block[2 * i + 1];
            /* Ceiling strictly respected (<= 30901 with +-1 rounding LSB) and stereo 2:1 panning preserved. */
            CHECK(abs(l) <= SHENG_AUDIO_DSP_LIMIT_S16 + 1);
            CHECK(abs(r) <= (SHENG_AUDIO_DSP_LIMIT_S16 / 2) + 2);
            if (p >= 5) CHECK(abs(l - 2 * r) <= 4);
        }
    }
    sheng_audio_dsp_snapshot(&dsp, &st);
    CHECK(st.limiter_frames > 1000u);
    CHECK(st.min_gain_q15 < 29000u && st.min_gain_q15 >= SHENG_AUDIO_DSP_MIN_GAIN_Q15);
    CHECK(st.post_peak <= (uint32_t)(SHENG_AUDIO_DSP_LIMIT_S16 + 1));

    /* Smooth release back to exact unity 32768 during quiet -26 dBFS playback. */
    for (unsigned p = 0; p < 60; ++p) {
        for (unsigned i = 0; i < 480; ++i) {
            const double ph = 2.0 * M_PI * 1000.0 * (double)(p * 480u + i) / 48000.0;
            block[2 * i] = block[2 * i + 1] = (int16_t)lrint(1500.0 * sin(ph));
        }
        sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BALANCED, block, 480);
    }
    CHECK(dsp.gain_q15 == SHENG_AUDIO_DSP_UNITY_Q15);

    /* 6. Live runtime mode switch & diagnostic string formatting / truncation bounds. */
    const uint64_t before_frames = dsp.frames_processed;
    memset(block, 0, sizeof block);
    sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_PROTECT_ONLY, block, 480);
    sheng_audio_dsp_snapshot(&dsp, &st);
    CHECK(st.mode == SHENG_AUDIO_EQ_PROTECT_ONLY && st.frames_processed == before_frames + 480u);

    const uint8_t gains[6] = {18, 15, 18, 15, 18, 18};
    char text[SHENG_AUDIO_DSP_DIAG_TEXT];
    const size_t len = sheng_audio_dsp_diag_text(&st, gains, 2u, text, sizeof text);
    CHECK(len > 40u && len == strlen(text));
    CHECK(strstr(text, "mode=2 ") == text);
    CHECK(strstr(text, "amps=18/15/18/15/18/18 stepdowns=2") != NULL);

    for (size_t cap = 1; cap <= 32; ++cap) {
        char tiny[33];
        memset(tiny, 0x5a, sizeof tiny);
        const size_t n = sheng_audio_dsp_diag_text(&st, gains, 1u, tiny, cap);
        CHECK(n < cap && tiny[n] == '\0' && (unsigned char)tiny[cap] == 0x5au);
    }
    CHECK(sheng_audio_dsp_diag_text(&st, gains, 0u, NULL, 10u) == 0u);
    CHECK(sheng_audio_dsp_diag_text(&st, gains, 0u, text, 0u) == 0u);

    /* 7. 32-band 20 Hz..20 kHz smoothness audit, 1 kHz THD+N transparency, and SMPTE 60 Hz + 3.5 kHz multi-tone IMD check. */
    double prev_low_db = -100.0;
    for (unsigned b = 0; b < 32; ++b) {
        const double f = 20.0 * pow(1000.0, (double)b / 31.0);   /* 20 Hz .. 20 kHz log grid */
        const double gdb = measure_gain_db(SHENG_AUDIO_EQ_BALANCED, f);
        CHECK(gdb > -30.0 && gdb < 2.6);                         /* bounded everywhere, zero anomalous resonance */
        if (f <= 180.0) {
            CHECK(gdb > prev_low_db - 0.05);                     /* strictly monotonic rise from 20 Hz through 180 Hz */
            prev_low_db = gdb;
        }
    }

    /* Audiophile fixed-point SNR/THD+N at -12 dBFS 1 kHz: Q27/Q28 + 1st-order noise shaping must stay below -78 dB (< 0.013%). */
    const double thdn_1k = measure_thdn_1khz_db(SHENG_AUDIO_EQ_BALANCED, 8192.0);
    CHECK(thdn_1k < -78.0);

    /* Multi-tone SMPTE-style IMD + excursion stress: 60 Hz (-3 dBFS, 23170) + 3500 Hz (-9 dBFS, 11626).
     * Unfiltered sum peaks at 34796 (> 32767 -> hard brick-wall clipping on every bass beat!).
     * With ShengAudioDsp Balanced EQ+HPF, 60 Hz excursion is attenuated ~-8.8 dB and 3.5 kHz harshness ~-3.8 dB BEFORE the limiter,
     * so composite output stays cleanly below ceiling with ZERO limiter pumping (gain_q15 == 32768) and ZERO clipping. */
    sheng_audio_dsp_init(&dsp, SHENG_AUDIO_EQ_BALANCED);
    uint32_t raw_clips = 0, out_peak_imd = 0;
    for (unsigned p = 0; p < 30; ++p) {
        for (unsigned i = 0; i < 480; ++i) {
            const uint32_t t = p * 480u + i;
            const double s60 = 23170.0 * sin(2.0 * M_PI * 60.0 * (double)t / 48000.0);
            const double s3500 = 11626.0 * sin(2.0 * M_PI * 3500.0 * (double)t / 48000.0);
            const double sum = s60 + s3500;
            if (fabs(sum) > 32767.0) ++raw_clips;
            const int32_t clamped = (int32_t)lrint(sum > 32767.0 ? 32767.0 : sum < -32768.0 ? -32768.0 : sum);
            block[2 * i] = block[2 * i + 1] = (int16_t)clamped;
        }
        sheng_audio_dsp_process(&dsp, SHENG_AUDIO_EQ_BALANCED, block, 480);
        if (p >= 10) {
            for (unsigned i = 0; i < 480; ++i) {
                const uint32_t a = (uint32_t)abs((int)block[2 * i]);
                if (a > out_peak_imd) out_peak_imd = a;
            }
        }
    }
    CHECK(raw_clips > 500u);
    CHECK(out_peak_imd > 12000u && out_peak_imd < 24000u);
    CHECK(dsp.gain_q15 == SHENG_AUDIO_DSP_UNITY_Q15);

    printf("PASS audio_dsp: %u checks (25Hz=%.1fdB 210Hz=%+.2fdB 1kHz=%+.2fdB 3.5kHz=%.2fdB 12kHz=%.2fdB THD+N=%.1fdB)\n",
           checks, g25_eq, g210_eq, g1k_eq, g3k5_eq, g12k_eq, thdn_1k);
    return 0;
}
