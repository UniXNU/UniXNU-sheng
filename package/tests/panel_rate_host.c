// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the panel rate switch (ShengPanelRate.h) against a model of the two interface timing engines and DSI controllers:
// free-running line and frame counters, timing registers that only take effect at a frame start after their flush, and injected faults.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengPanelRate.h"

static unsigned g_checks;
#define CHECK(expr) do { \
    if (!(expr)) {fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); exit(1);} \
    ++g_checks; \
} while (0)

#define MDP_WORDS (0x37000u / 4u)
typedef struct {
    uint64_t now, last;            // ns
    uint32_t mdp[MDP_WORDS];
    uint32_t dsi[2][0x100];
    uint32_t live_period[2], live_dsi_total[2];
    uint64_t pos[2], part[2];      // pixel clock position inside the frame, and the part of a clock
    uint32_t frames[2], start60[2];
    int off;                       // the display is down: enter refuses
    int go_off_at_enter, enters;   // enter number from which the display is down
    int depth, exclusive, irq_off;
    int writes, locked_writes;
    uint32_t write_line_min, write_line_max;
    // faults
    int never_latch, slave_ignores, underrun_at_60, halt_at_60, slow_at_60, slave_late, short_frame_at_60;
    int flip_pending_us;
} Hw;
static Hw hw;

#define M(off) hw.mdp[(off) / 4u]
static const uint32_t kBase[2] = {SHENG_PANEL_RATE_INTF1, SHENG_PANEL_RATE_INTF2};

static uint32_t h_of(unsigned i) {return M(kBase[i] + SHENG_PANEL_RATE_HSYNC) >> 16;}

static void hw_advance(uint64_t to)
{
    while (hw.last < to) {
        const uint64_t step = to - hw.last > 1000u ? 1000u : to - hw.last;   // 1 us: a quarter of a line
        hw.last += step;
        for (unsigned i = 0; i < 2; ++i) {
            const int at60 = hw.live_period[i] > 2198u * h_of(i);
            if (at60 && hw.halt_at_60) continue;
            // 198.348 MHz for the fitted panel: 752 * 2198 * 120.
            hw.part[i] += (uint64_t)h_of(i) * 2198u * (at60 && hw.slow_at_60 ? 108u : 120u) * step;
            hw.pos[i] += hw.part[i] / 1000000000ull;
            hw.part[i] %= 1000000000ull;
            if (at60 && hw.short_frame_at_60 && hw.frames[i] - hw.start60[i] == 10u) {hw.pos[i] += hw.live_period[i] / 4u; hw.start60[i] += 1000u;}
            if (hw.pos[i] < hw.live_period[i]) continue;
            hw.pos[i] -= hw.live_period[i];
            ++hw.frames[i];
            if ((M(SHENG_PANEL_RATE_CTL_FLUSH) & (1u << 31)) && !hw.never_latch &&
                (M(SHENG_PANEL_RATE_CTL_INTF_FLUSH) & (2u << i)) && !(i == 1 && hw.slave_late && hw.slave_late-- > 0)) {
                hw.start60[i] = hw.frames[i];
                if (!(i == 1 && hw.slave_ignores)) hw.live_period[i] = M(kBase[i] + SHENG_PANEL_RATE_VPERIOD);
                hw.live_dsi_total[i] = hw.dsi[i][SHENG_PANEL_RATE_DSI_TOTAL / 4u];
                M(SHENG_PANEL_RATE_CTL_INTF_FLUSH) &= ~(2u << i);
                if (!(M(SHENG_PANEL_RATE_CTL_INTF_FLUSH) & 6u)) M(SHENG_PANEL_RATE_CTL_FLUSH) &= ~(1u << 31);
            }
            if (at60 && hw.underrun_at_60) M(SHENG_PANEL_RATE_INTR_STATUS) |= SHENG_PANEL_RATE_UNDERRUN;
        }
    }
}

static int io_enter(void *c, int exclusive)
{
    (void)c;
    ++hw.enters;
    if (hw.go_off_at_enter && hw.enters >= hw.go_off_at_enter) hw.off = 1;
    if (hw.off) return -1;
    CHECK(hw.depth == 0);
    hw.depth = 1; hw.exclusive = exclusive;
    return 0;
}
static void io_leave(void *c, int exclusive) {(void)c; CHECK(hw.depth == 1 && hw.exclusive == exclusive); hw.depth = 0; hw.exclusive = 0;}
static uint32_t io_read(void *c, unsigned block, uint32_t off)
{
    (void)c;
    CHECK(hw.depth == 1);   // never touch a register while the display may be gated
    hw.now += 100;
    hw_advance(hw.now);
    if (block) return hw.dsi[block - 1u][off / 4u];
    for (unsigned i = 0; i < 2; ++i) {
        if (off == kBase[i] + SHENG_PANEL_RATE_FRAMES) return hw.frames[i];
        if (off == kBase[i] + SHENG_PANEL_RATE_LINE) return (uint32_t)(hw.pos[i] / h_of(i));
    }
    if (off == SHENG_PANEL_RATE_CTL_FLUSH && hw.flip_pending_us && hw.now / 1000u < (uint64_t)hw.flip_pending_us) return M(off) | 3u;
    return M(off);
}
static void io_write(void *c, unsigned block, uint32_t off, uint32_t v)
{
    (void)c;
    CHECK(hw.depth == 1 && hw.exclusive);   // every write excludes flips and standby
    ++hw.writes;
    hw.now += 100;
    hw_advance(hw.now);
    if (block) {hw.dsi[block - 1u][off / 4u] = v; return;}
    if (off == SHENG_PANEL_RATE_INTR_CLEAR) {
        CHECK((v & ~SHENG_PANEL_RATE_UNDERRUN) == 0);   // the vblank interrupts belong to their handler
        M(SHENG_PANEL_RATE_INTR_STATUS) &= ~v;
        return;
    }
    if (off == SHENG_PANEL_RATE_CTL_FLUSH) {
        CHECK(v == (1u << 31));
        const uint32_t line = (uint32_t)(hw.pos[0] / h_of(0));
        CHECK(hw.irq_off);
        if (line < hw.write_line_min) hw.write_line_min = line;
        if (line > hw.write_line_max) hw.write_line_max = line;
        M(off) |= v;
        return;
    }
    M(off) = v;
}
static uint64_t io_now(void *c) {(void)c; hw_advance(hw.now); return hw.now;}
static void io_delay(void *c, uint32_t us) {(void)c; CHECK(!hw.irq_off || us < 100u); hw.now += (uint64_t)us * 1000u + 37000u; hw_advance(hw.now);}
static uint32_t io_irq_off(void *c) {(void)c; CHECK(!hw.irq_off); hw.irq_off = 1; return 1;}
static void io_irq_on(void *c, uint32_t s) {(void)c; CHECK(s == 1 && hw.irq_off); hw.irq_off = 0;}
static const ShengPanelRateIo kIo = {NULL, io_enter, io_leave, io_read, io_write, io_now, io_delay, io_irq_off, io_irq_on};

// What the boot loader leaves: the live reading of the fitted panel (hsync 0x2f00002, vsync period 1652896, link 2 two lines ahead).
static void boot(uint32_t hfp)
{
    const uint32_t h = 508u + hfp + 46u + 2u;
    memset(&hw, 0, sizeof hw);
    hw.write_line_min = UINT32_MAX;
    for (unsigned i = 0; i < 2; ++i) {
        M(kBase[i] + SHENG_PANEL_RATE_TIMING_EN) = 1;
        M(kBase[i] + SHENG_PANEL_RATE_CONFIG) = 1u << 31;
        M(kBase[i] + SHENG_PANEL_RATE_HSYNC) = h << 16 | 2u;
        M(kBase[i] + SHENG_PANEL_RATE_VPERIOD) = hw.live_period[i] = 2198u * h;
        M(kBase[i] + SHENG_PANEL_RATE_VEND) = 2172u * h - 1u;
        M(kBase[i] + SHENG_PANEL_RATE_FETCH) = 2197u * h + 1u;
        hw.dsi[i][SHENG_PANEL_RATE_DSI_TOTAL / 4u] = hw.live_dsi_total[i] = 2197u << 16 | (h - 1u);
        hw.pos[i] = (uint64_t)h * (1000u + 2u * i);
    }
    M(SHENG_PANEL_RATE_CTL_INTF_ACTIVE) = 6u;
    M(SHENG_PANEL_RATE_INTR_STATUS) = SHENG_PANEL_RATE_UNDERRUN | (1u << 27);   // left over from the boot loader
}

static void expect_mode(uint32_t hz, uint32_t h)
{
    const uint32_t vt = hz == 60u ? 4396u : 2198u;
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(hw.live_period[i] == vt * h);
        CHECK(M(kBase[i] + SHENG_PANEL_RATE_VPERIOD) == vt * h);
        CHECK(M(kBase[i] + SHENG_PANEL_RATE_FETCH) == (vt - 1u) * h + 1u);
        CHECK(M(kBase[i] + SHENG_PANEL_RATE_HSYNC) == (h << 16 | 2u));
        CHECK(M(kBase[i] + SHENG_PANEL_RATE_VEND) == 2172u * h - 1u);
        CHECK(hw.live_dsi_total[i] == ((vt - 1u) << 16 | (h - 1u)));
        CHECK(hw.dsi[i][SHENG_PANEL_RATE_DSI_DB_MODE / 4u] == 0u);
    }
    const uint32_t l0 = (uint32_t)(hw.pos[0] / h), l1 = (uint32_t)(hw.pos[1] / h), ahead = (l1 + vt - l0) % vt;
    CHECK(ahead >= 1u && ahead <= 3u);   // both links scan the same frame, two lines apart as the boot loader set them
}

static ShengPanelRateState start(uint32_t want)
{
    ShengPanelRateState s;
    memset(&s, 0, sizeof s);
    s.want_hz = want;
    return s;
}

static void test_stock_numbers(void)
{
    // timing@120 lists 120 and 60; dfps_immediate_porch_mode_vfp stretches only the vertical front porch.
    CHECK(sheng_panel_rate_vtotal(120) == 2032u + 26u + 2u + 138u);
    CHECK(sheng_panel_rate_vtotal(60) == 2032u + 2224u + 2u + 138u);
    CHECK(sheng_panel_rate_vtotal(60) * 60u == sheng_panel_rate_vtotal(120) * 120u);
    CHECK(sheng_panel_rate_vtotal(90) == 0 && sheng_panel_rate_vtotal(144) == 0 && sheng_panel_rate_vtotal(0) == 0);
}

static void test_switch(uint32_t hfp, int variant)
{
    const uint32_t h = 508u + hfp + 48u;
    boot(hfp);
    ShengPanelRateState s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0);
    CHECK(s.phase == ShengPanelRateReady && s.variant == variant && s.hz == 60u && !s.fallback && s.reason == ShengPanelRateOk);
    expect_mode(60, h);
    CHECK(s.now.mhz[0] > 59900u && s.now.mhz[0] < 60100u && s.now.mhz[1] > 59900u && s.now.mhz[1] < 60100u);
    CHECK(s.boot.mhz[0] > 119800u && s.boot.mhz[0] < 120200u);
    CHECK(s.now.skew >= 1 && s.now.skew <= 3);
    CHECK(s.switches == 1 && s.reverts == 0);
    // The flush lands inside the picture, as the stock driver waits for, so both links take it at the same frame.
    CHECK(hw.write_line_min > 142u && hw.write_line_max < 142u + 1524u);
    CHECK(M(SHENG_PANEL_RATE_INTR_STATUS) & (1u << 27));
    // Nothing to do: no further write.
    const int writes = hw.writes;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && hw.writes == writes);
    // And back at run time.
    s.want_hz = 120;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 120u && !s.fallback);
    expect_mode(120, h);
}

static void refused(int reason, const ShengPanelRateState *s)
{
    CHECK(s->phase == ShengPanelRateRefused && s->reason == reason && s->hz == 0u);
    CHECK(hw.writes == 0);
}

static void test_refusals(void)
{
    ShengPanelRateState s;
#define REFUSE(setup, why) do {boot(196); setup; s = start(60); CHECK(sheng_panel_rate_service(&kIo, &s) == 0); refused(why, &s);} while (0)
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_HSYNC) = M(kBase[1] + SHENG_PANEL_RATE_HSYNC) = 700u << 16 | 2u, ShengPanelRateUnknownPanel);
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_HSYNC) = M(kBase[1] + SHENG_PANEL_RATE_HSYNC) = 752u << 16 | 3u, ShengPanelRateUnknownPanel);
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_HSYNC) = M(kBase[1] + SHENG_PANEL_RATE_HSYNC) = 627u << 16 | 2u, ShengPanelRateUnknownPanel);   // 144 Hz
    REFUSE(M(kBase[1] + SHENG_PANEL_RATE_HSYNC) = 696u << 16 | 2u, ShengPanelRateLinksDiffer);
    REFUSE(M(kBase[1] + SHENG_PANEL_RATE_TIMING_EN) = 0, ShengPanelRateNotRunning);
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_VPERIOD) = 2199u * 752u, ShengPanelRateNotStockTiming);
    REFUSE(M(kBase[1] + SHENG_PANEL_RATE_VPERIOD) = 4396u * 752u, ShengPanelRateNotStockTiming);
    REFUSE(hw.dsi[1][SHENG_PANEL_RATE_DSI_TOTAL / 4u] = 2198u << 16 | 751u, ShengPanelRateDsiTiming);
    REFUSE(M(SHENG_PANEL_RATE_CTL_INTF_ACTIVE) = 2u, ShengPanelRateCtl);
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_TEAR_EN) = 1, ShengPanelRateCommandMode);
    REFUSE(M(kBase[1] + SHENG_PANEL_RATE_AUTOREFRESH) = 1u << 31, ShengPanelRateCommandMode);
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_AVR) = 1, ShengPanelRateAvr);
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_FETCH) = 2000u * 752u, ShengPanelRateFetch);   // inside the picture
    REFUSE(M(kBase[0] + SHENG_PANEL_RATE_FETCH) = 2200u * 752u, ShengPanelRateFetch);   // past the frame
#undef REFUSE
    // Without a programmed fetch the start register is not looked at and stays as it was.
    boot(196);
    for (unsigned i = 0; i < 2; ++i) {M(kBase[i] + SHENG_PANEL_RATE_CONFIG) = 0; M(kBase[i] + SHENG_PANEL_RATE_FETCH) = 7;}
    s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u);
    CHECK(M(kBase[0] + SHENG_PANEL_RATE_FETCH) == 7u && M(kBase[1] + SHENG_PANEL_RATE_FETCH) == 7u);
    // A panel that is not really running at 120 Hz is left alone, whatever its registers say.
    boot(196);
    hw.live_period[0] = hw.live_period[1] = 2300u * 752u;
    s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0);
    refused(ShengPanelRateInterval, &s);
}

static void test_faults_return_to_120(void)
{
    ShengPanelRateState s;
#define FAULT(field, why) do { \
        boot(196); hw.field = 1; s = start(60); \
        CHECK(sheng_panel_rate_service(&kIo, &s) == 0); \
        CHECK(s.phase == ShengPanelRateReady && s.hz == 120u && s.fallback && s.reason == why && s.reverts == 1); \
        expect_mode(120, 752); \
        {const int w = hw.writes; s.recheck = 1; CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 120u && s.reason == why && hw.writes == w + 1);} \
    } while (0)
    FAULT(underrun_at_60, ShengPanelRateUnderrun);
    FAULT(slow_at_60, ShengPanelRateInterval);
    FAULT(short_frame_at_60, ShengPanelRateInterval);   // one frame a quarter short: inside the average's tolerance
    FAULT(slave_late, ShengPanelRateLinkSkew);   // the links switch one frame apart
    FAULT(slave_ignores, ShengPanelRateInterval);
#undef FAULT
    // Asking again at run time tries once more; the fault is gone.
    hw.slave_ignores = 0;
    s.want_hz = 60; s.fallback = 0;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u && s.reason == ShengPanelRateOk);
    expect_mode(60, 752);
    // A flush that never latches: the registers go back to 120 Hz, which the panel never left.
    boot(196); hw.never_latch = 1; s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0);
    CHECK(s.fallback && s.reason == ShengPanelRateLatch && s.hz == 120u);
    CHECK(hw.live_period[0] == 2198u * 752u && M(kBase[0] + SHENG_PANEL_RATE_VPERIOD) == 2198u * 752u);
    CHECK(M(kBase[1] + SHENG_PANEL_RATE_VPERIOD) == 2198u * 752u && hw.dsi[1][SHENG_PANEL_RATE_DSI_TOTAL / 4u] == (2197u << 16 | 751u));
    // Counters that stop at 60 Hz and cannot come back are a fault, not a success.
    boot(196); hw.halt_at_60 = 1; s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0);
    CHECK(s.phase == ShengPanelRateFault && s.fallback && s.hz == 0u);
}

static void test_flip_exclusion(void)
{
    // A frame waiting to latch goes first (the display gives one up after 50 ms).
    boot(196); hw.flip_pending_us = 555000; ShengPanelRateState s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u);
    // One that never latches: no write at all, still 120 Hz.
    boot(196); hw.flip_pending_us = 2000000000; s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0);
    CHECK(s.fallback && s.reason == ShengPanelRateBusy && s.hz == 120u && hw.writes == 0);
    expect_mode(120, 752);
}

static void test_sleep_and_wake(void)
{
    // The display goes down before, during the baseline, and during the confirmation: try again later, never count it as a failure.
    ShengPanelRateState s;
    int enters;
    boot(196); s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u);
    enters = hw.enters;
    for (int at = 1; at <= enters; ++at) {
        boot(196); hw.go_off_at_enter = at; s = start(60);
        CHECK(sheng_panel_rate_service(&kIo, &s) > 0);
        CHECK(s.phase != ShengPanelRateRefused && s.phase != ShengPanelRateFault && !s.fallback && s.reverts == 0);
        hw.go_off_at_enter = 0; hw.off = 0;
        CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u && !s.fallback);
        expect_mode(60, 752);
    }
    // Wake with the registers kept: only confirmed.
    boot(196); s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u && s.rechecks == 0);
    int writes = hw.writes;
    M(SHENG_PANEL_RATE_INTR_STATUS) |= SHENG_PANEL_RATE_UNDERRUN;   // from the wake itself
    s.recheck = 1;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u && s.restores == 0 && s.rechecks == 1);
    CHECK(hw.writes - writes == 1);   // only that status
    // Wake with the boot loader's 120 Hz registers back: put 60 Hz back.
    boot(196); s.recheck = 1;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u && s.restores == 1);
    expect_mode(60, 752);
    // Only the DSI side was reset.
    for (unsigned i = 0; i < 2; ++i) hw.dsi[i][SHENG_PANEL_RATE_DSI_TOTAL / 4u] = hw.live_dsi_total[i] = 2197u << 16 | 751u;
    s.recheck = 1;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.hz == 60u && s.restores == 2);
    expect_mode(60, 752);
    // A different horizontal timing after the wake is not ours to change.
    writes = hw.writes;
    M(kBase[0] + SHENG_PANEL_RATE_HSYNC) = M(kBase[1] + SHENG_PANEL_RATE_HSYNC) = 700u << 16 | 2u;
    s.recheck = 1;
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0 && s.phase == ShengPanelRateRefused && hw.writes == writes);
}

static void test_row(void)
{
    char row[256];
    boot(196); ShengPanelRateState s = start(60);
    CHECK(sheng_panel_rate_service(&kIo, &s) == 0);
    CHECK(sheng_panel_rate_row(&s, row, sizeof row) > 0);
    CHECK(strstr(row, "[panel rate] want=60 now=60 phase=ready reason=ok panel=36-02-0a") == row);
    CHECK(strstr(row, " i1=60.0") || strstr(row, " i1=59.9"));
    CHECK(sheng_panel_rate_row(&s, row, 8) < 8);
}

int main(void)
{
    test_stock_numbers();
    test_switch(196, 1);
    test_switch(140, 2);
    test_refusals();
    test_faults_return_to_120();
    test_flip_exclusion();
    test_sleep_and_wake();
    test_row();
    printf("panel_rate_host: %u checks PASS\n", g_checks);
    return 0;
}
