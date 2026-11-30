// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan tests for package/ShengFingerprint.h (stock DTBO FPC1020 constants, bring-up, rollback, IRQ debounce).
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../ShengFingerprint.h"

struct MockHw {
    uint32_t rail_on;
    uint32_t rail_mv;
    uint32_t rst_high;
    uint32_t irq_level;
    uint32_t total_delay_ms;
    int fail_rail;
    int fail_reset_high;
};

static int mock_rail(void *ctx, uint32_t mv, uint32_t enable) {
    struct MockHw *m = (struct MockHw *)ctx;
    if (enable && m->fail_rail) return -5;
    m->rail_on = enable ? 1u : 0u;
    m->rail_mv = enable ? mv : 0u;
    return 0;
}
static int mock_reset(void *ctx, uint32_t high) {
    struct MockHw *m = (struct MockHw *)ctx;
    if (high && m->fail_reset_high) return -6;
    m->rst_high = high ? 1u : 0u;
    return 0;
}
static int mock_irq(void *ctx, uint32_t *level) {
    struct MockHw *m = (struct MockHw *)ctx;
    *level = m->irq_level;
    return 0;
}
static void mock_delay(void *ctx, uint32_t ms) {
    ((struct MockHw *)ctx)->total_delay_ms += ms;
}

int main(void) {
    /* Verify exact stock OS3.0.306.0.WNXCNXM dtbo.img entry 47 constants */
    assert(strcmp(SHENG_FP_SUPPLY_NAME, "ldob9") == 0);
    assert(SHENG_FP_SUPPLY_MV == 3300u);
    assert(SHENG_FP_GPIO_IRQ == 40u);
    assert(SHENG_FP_GPIO_RESET == 41u);

    /* Case 1: Clean power-on & reset sequence */
    struct MockHw hw = {0};
    ShengFpState st = {0};
    ShengFpIo io = {&hw, mock_rail, mock_reset, mock_irq, mock_delay};
    ShengFpStep up[8];
    unsigned n = sheng_fp_power_on_program(up);
    assert(n == 8);
    assert(sheng_fp_run(&io, &st, up, n) == 0);
    assert(st.stage == ShengFpStageReady);
    assert(st.powered == 1 && hw.rail_on == 1 && hw.rail_mv == 3300u);
    assert(hw.rst_high == 1 && st.reset_count == 1);
    assert(hw.total_delay_ms == SHENG_FP_POWER_SETTLE_MS + SHENG_FP_RESET_LOW_MS + SHENG_FP_RESET_HIGH_MS);

    /* Case 2: IRQ rising edge detection + 20 ms debounce */
    assert(sheng_fp_observe_irq(&st, 0, 100) == 0);
    assert(sheng_fp_observe_irq(&st, 1, 120) == 1);
    assert(st.irq_edges == 1 && st.irq_level == 1);
    assert(sheng_fp_observe_irq(&st, 1, 125) == 0); /* still high */
    assert(sheng_fp_observe_irq(&st, 0, 130) == 0);
    assert(sheng_fp_observe_irq(&st, 1, 135) == 0); /* within 20 ms debounce window */
    assert(sheng_fp_observe_irq(&st, 0, 138) == 0);
    assert(sheng_fp_observe_irq(&st, 1, 140) == 1); /* >= 20 ms since 120 */
    assert(st.irq_edges == 2);

    /* Case 3: Status formatting */
    char text[160];
    int len = sheng_fp_format_status(&st, text, sizeof(text));
    assert(len > 0 && strstr(text, "sensor=fpc1020") != NULL && strstr(text, "ldob9(3300mV)") != NULL);

    /* Case 4: Clean power-off */
    ShengFpStep down[3];
    assert(sheng_fp_run(&io, &st, down, sheng_fp_power_off_program(down)) == 0);
    assert(st.stage == ShengFpStageOff && st.powered == 0 && hw.rail_on == 0 && hw.rst_high == 0);

    /* Case 5: Mid-sequence failure safely rolls back rail & reset */
    memset(&hw, 0, sizeof(hw));
    memset(&st, 0, sizeof(st));
    hw.fail_reset_high = 1;
    assert(sheng_fp_run(&io, &st, up, n) == -6);
    assert(st.stage < 0 && st.powered == 0 && hw.rail_on == 0 && hw.rst_high == 0);

    printf("fingerprint host tests: FPC1020 stock parameters, power/reset sequence, rollback, and IRQ debounce verified\n");
    return 0;
}
