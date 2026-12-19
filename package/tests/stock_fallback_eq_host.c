// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test for SharkyWOA 1:1 7-stage Q5.27 speaker fallback EQ + soft-clipper.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengStockFallbackEq.h"

int main(void)
{
    ShengFbEqState st;
    sheng_fb_eq_reset(&st);

    // 1. Silence stays silence.
    int16_t buf[256 * 2];
    memset(buf, 0, sizeof buf);
    sheng_fb_eq_process(&st, buf, 256);
    for (int i = 0; i < 512; ++i) assert(buf[i] == 0);

    // 2. Soft-clipper linearity below knee, monotonic asymptotic cap above knee.
    assert(sheng_fb_softclip(0) == 0);
    assert(sheng_fb_softclip(28672) == 28672);
    assert(sheng_fb_softclip(-28672) == -28672);
    int16_t c1 = sheng_fb_softclip(30000);
    int16_t c2 = sheng_fb_softclip(100000);
    assert(c1 > 28672 && c1 < c2 && c2 <= 32767);
    assert(sheng_fb_softclip(-100000) == -c2);

    // 3. Full-scale impulse remains bounded and decays (Jury-stable).
    memset(buf, 0, sizeof buf);
    buf[0] = 32767; buf[1] = -32767;
    sheng_fb_eq_process(&st, buf, 256);
    for (int i = 0; i < 512; ++i) assert(buf[i] >= -32767 && buf[i] <= 32767);
    int32_t peak_tail = 0;
    for (int i = 400; i < 512; ++i) {
        int32_t a = buf[i] < 0 ? -buf[i] : buf[i];
        if (a > peak_tail) peak_tail = a;
    }
    assert(peak_tail < 4000);

    printf("PASS stock_fallback_eq: tail_peak=%d c1=%d c2=%d\n", peak_tail, c1, c2);
    return 0;
}
