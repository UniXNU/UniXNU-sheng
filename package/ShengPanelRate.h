// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's own refresh rate, 120 or 60 Hz (boot argument panel-hz=60, off by default). Video mode scans the panel all the time, so
// vsync=60 alone paces the clients but leaves the panel, both DSI links and the pipes' memory fetch at 120 Hz.
//
// Every number is the stock firmware's (dtbo.img and uefi.elf of OS3.0.305.0.WNXMIXM, both n81a_36_02_0a panel nodes): timing@120 is
// 1524+196+46+2 pixels per link (140 instead of 196 on the p0 panel) by 2032+26+138+2 lines, DSC 8 of 24 bits, mi,mdss-dsi-supported-fps-list
// <120 60>, and qcom,mdss-dsi-pan-fps-update "dfps_immediate_porch_mode_vfp": 60 Hz keeps the pixel clock and the line and stretches only
// the vertical front porch, 2198 * 120 / 60 - 2172 = 2224 lines. The panel commands of the two rates are the same
// (qcom,mdss-dsi-timing-switch-video-command: ff 10, b2 91, b3 40) and the boot loader's init sequence already sent them, so no command
// is sent here: the panel registers do not change.
//
// The order is the stock driver's as ianchb/sm8550-mainline @ 42f3b40c carries it (dpu_encoder.c seamless kickoff, dsi_host.c
// msm_dsi_host_seamless_mode_set, dpu_hw_intf.c, dpu_hw_ctl.c): DSI timing double buffering on, the new DSI totals and their flush, the
// interface period and fetch start, then one CTL flush for both interfaces inside the picture. Pure C, host-tested by
// tests/panel_rate_host.c; ShengPanelRate.cpp supplies the registers.
#ifndef SHENG_PANEL_RATE_H
#define SHENG_PANEL_RATE_H
#include <stddef.h>
#include <stdint.h>
#if defined(KERNEL) || defined(XNU_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif

// ---- registers: block 0 is the MDP (0xae01000), 1 and 2 the DSI controllers (raw offsets, dsi.xml + 4) ----
#define SHENG_PANEL_RATE_INTR_STATUS 0x014u
#define SHENG_PANEL_RATE_INTR_CLEAR 0x018u
#define SHENG_PANEL_RATE_UNDERRUN ((1u << 26) | (1u << 28))   // interfaces 1 and 2 (dpu_9_0_sm8550.h)
#define SHENG_PANEL_RATE_CTL_FLUSH 0x15018u
#define SHENG_PANEL_RATE_CTL_INTF_ACTIVE 0x150f4u
#define SHENG_PANEL_RATE_CTL_INTF_FLUSH 0x15110u
#define SHENG_PANEL_RATE_INTF_BITS 0x6u
#define SHENG_PANEL_RATE_FLUSH_INTF (1u << 31)
#define SHENG_PANEL_RATE_INTF1 0x35000u
#define SHENG_PANEL_RATE_INTF2 0x36000u
#define SHENG_PANEL_RATE_TIMING_EN 0x000u
#define SHENG_PANEL_RATE_CONFIG 0x004u
#define SHENG_PANEL_RATE_HSYNC 0x008u
#define SHENG_PANEL_RATE_VPERIOD 0x00cu
#define SHENG_PANEL_RATE_VEND 0x024u
#define SHENG_PANEL_RATE_FRAMES 0x0acu
#define SHENG_PANEL_RATE_LINE 0x0b0u
#define SHENG_PANEL_RATE_FETCH 0x170u
#define SHENG_PANEL_RATE_AVR 0x270u
#define SHENG_PANEL_RATE_TEAR_EN 0x284u
#define SHENG_PANEL_RATE_AUTOREFRESH 0x2b4u
#define SHENG_PANEL_RATE_DSI_TOTAL 0x02cu
#define SHENG_PANEL_RATE_DSI_FLUSH 0x1e4u
#define SHENG_PANEL_RATE_DSI_DB_MODE 0x1e8u

// ---- stock timing ----
enum {
    kShengPanelRateActive = 2032, kShengPanelRateFront120 = 26, kShengPanelRateFront60 = 2224, kShengPanelRateBack = 138,
    kShengPanelRatePulse = 2,
    kShengPanelRateLineBase = 1524 * 8 / 24 + 46 + 2,   // a link's compressed line without its horizontal front porch
};

static inline uint32_t sheng_panel_rate_vtotal(uint32_t hz)
{
    const uint32_t rest = kShengPanelRateActive + kShengPanelRateBack + kShengPanelRatePulse;
    return hz == 120u ? rest + kShengPanelRateFront120 : hz == 60u ? rest + kShengPanelRateFront60 : 0u;
}

// The two stock panels differ in their 120 Hz horizontal front porch, which the boot loader set for the one it selected. 0: neither.
static inline int sheng_panel_rate_variant(uint32_t hsync)
{
    if ((hsync & 0xffffu) != 2u) return 0;
    return hsync >> 16 == kShengPanelRateLineBase + 196u ? 1 : hsync >> 16 == kShengPanelRateLineBase + 140u ? 2 : 0;
}

typedef enum {
    ShengPanelRateOk = 0, ShengPanelRateUnknownPanel, ShengPanelRateLinksDiffer, ShengPanelRateNotRunning, ShengPanelRateNotStockTiming,
    ShengPanelRateDsiTiming, ShengPanelRateCtl, ShengPanelRateCommandMode, ShengPanelRateAvr, ShengPanelRateFetch,
    ShengPanelRateBusy, ShengPanelRateLatch, ShengPanelRateInterval, ShengPanelRateLinkSkew, ShengPanelRateUnderrun,
    ShengPanelRateDown,   // the display went down meanwhile: not a result
} ShengPanelRateReason;
typedef enum {
    ShengPanelRateWaiting = 0, ShengPanelRateReady, ShengPanelRateRefused, ShengPanelRateFault,
} ShengPanelRatePhase;

typedef struct {
    void *ctx;
    int (*enter)(void *ctx, int exclusive);   // 0 while the display is live and stays so until leave; exclusive also holds off flips
    void (*leave)(void *ctx, int exclusive);
    uint32_t (*read)(void *ctx, unsigned block, uint32_t offset);
    void (*write)(void *ctx, unsigned block, uint32_t offset, uint32_t value);
    uint64_t (*now_ns)(void *ctx);
    void (*delay_us)(void *ctx, uint32_t us);
    uint32_t (*irq_off)(void *ctx);
    void (*irq_on)(void *ctx, uint32_t state);
} ShengPanelRateIo;

typedef struct {
    uint32_t enable[2], config[2], hsync[2], period[2], vend[2], fetch[2], avr[2], tear[2], autorefresh[2], dsi_total[2], intf_active;
} ShengPanelRateRegs;
typedef struct {
    uint32_t mhz[2];   // measured on each link's own line counter, in thousandths of a hertz
    int32_t skew;      // lines link 2 is ahead of link 1
    uint32_t frames;   // frames of link 1 the measurement spans
} ShengPanelRateMeasure;
typedef struct {
    uint32_t want_hz;    // 60 or 120
    int recheck;         // a wake or a display change: look at the registers again
    int fallback;        // 60 Hz was not confirmed: stay at 120 Hz until asked again
    int phase, reason, variant;
    uint32_t hz;         // confirmed; 0: none
    ShengPanelRateRegs regs;   // as the boot loader left them
    ShengPanelRateMeasure boot, now;
    uint32_t switches, reverts, restores, rechecks;
} ShengPanelRateState;

static inline uint32_t sheng_panel_rate_intf(unsigned link) {return link ? SHENG_PANEL_RATE_INTF2 : SHENG_PANEL_RATE_INTF1;}

static inline void sheng_panel_rate_capture(const ShengPanelRateIo *io, ShengPanelRateRegs *r)
{
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t b = sheng_panel_rate_intf(i);
        r->enable[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_TIMING_EN);
        r->config[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_CONFIG);
        r->hsync[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_HSYNC);
        r->period[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_VPERIOD);
        r->vend[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_VEND);
        r->fetch[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_FETCH);
        r->avr[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_AVR);
        r->tear[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_TEAR_EN);
        r->autorefresh[i] = io->read(io->ctx, 0, b + SHENG_PANEL_RATE_AUTOREFRESH);
        r->dsi_total[i] = io->read(io->ctx, 1u + i, SHENG_PANEL_RATE_DSI_TOTAL);
    }
    r->intf_active = io->read(io->ctx, 0, SHENG_PANEL_RATE_CTL_INTF_ACTIVE);
}

// Whether the boot loader left exactly a stock 120 Hz video mode on both links.
static inline int sheng_panel_rate_check_boot(const ShengPanelRateRegs *r)
{
    const uint32_t vt = sheng_panel_rate_vtotal(120), h = r->hsync[0] >> 16;
    if (!(r->enable[0] & 1u) || !(r->enable[1] & 1u)) return ShengPanelRateNotRunning;
    if (r->hsync[0] != r->hsync[1]) return ShengPanelRateLinksDiffer;
    if (!sheng_panel_rate_variant(r->hsync[0])) return ShengPanelRateUnknownPanel;
    if (r->intf_active != SHENG_PANEL_RATE_INTF_BITS) return ShengPanelRateCtl;
    for (unsigned i = 0; i < 2; ++i) {
        if (r->period[i] != vt * h) return ShengPanelRateNotStockTiming;
        if ((r->tear[i] & 1u) || (r->autorefresh[i] >> 31)) return ShengPanelRateCommandMode;
        if (r->avr[i] & 1u) return ShengPanelRateAvr;
        // The fetch start counts from the frame start; the hardware takes one line past the period (programmable_fetch_config).
        if ((r->config[i] >> 31) && (r->fetch[i] <= r->vend[i] || r->fetch[i] > (vt + 1u) * h)) return ShengPanelRateFetch;
        if (r->dsi_total[i] != ((vt - 1u) << 16 | (h - 1u))) return ShengPanelRateDsiTiming;
    }
    return ShengPanelRateOk;
}

// The three values a rate changes. The fetch start keeps its distance from the frame's end, as the stock driver computes it.
static inline uint32_t sheng_panel_rate_period(const ShengPanelRateRegs *boot, unsigned link, uint32_t hz)
{
    return sheng_panel_rate_vtotal(hz) * (boot->hsync[link] >> 16);
}
static inline uint32_t sheng_panel_rate_fetch(const ShengPanelRateRegs *boot, unsigned link, uint32_t hz)
{
    return boot->config[link] >> 31 ? boot->fetch[link] + sheng_panel_rate_period(boot, link, hz) - boot->period[link] : boot->fetch[link];
}
static inline uint32_t sheng_panel_rate_dsi_total(const ShengPanelRateRegs *boot, unsigned link, uint32_t hz)
{
    return (sheng_panel_rate_vtotal(hz) - 1u) << 16 | (boot->dsi_total[link] & 0xffffu);
}

static inline int sheng_panel_rate_programmed(const ShengPanelRateRegs *boot, const ShengPanelRateRegs *r, uint32_t hz)
{
    for (unsigned i = 0; i < 2; ++i)
        if (r->period[i] != sheng_panel_rate_period(boot, i, hz) || r->fetch[i] != sheng_panel_rate_fetch(boot, i, hz) ||
            r->dsi_total[i] != sheng_panel_rate_dsi_total(boot, i, hz)) return 0;
    return 1;
}

// Programs one rate on both links and waits for the hardware to take it, with flips and standby held off throughout.
static inline int sheng_panel_rate_apply(const ShengPanelRateIo *io, const ShengPanelRateRegs *boot, uint32_t hz)
{
    // The stock driver's window: past the vertical back porch, before the last quarter of the picture.
    const uint32_t first = kShengPanelRateBack + 2 * kShengPanelRatePulse, last = first + kShengPanelRateActive * 3 / 4;
    int rc = ShengPanelRateBusy, written = 0;
    if (io->enter(io->ctx, 1)) return ShengPanelRateDown;
    for (unsigned tries = 0; tries < 200 && !written; ++tries) {
        const uint32_t irq = io->irq_off(io->ctx);
        const uint32_t line = io->read(io->ctx, 0, SHENG_PANEL_RATE_INTF1 + SHENG_PANEL_RATE_LINE);
        // Its own flush may still be pending from a switch that did not latch; that one must be overwritten, not waited for.
        const uint32_t flips = io->read(io->ctx, 0, SHENG_PANEL_RATE_CTL_FLUSH) & ~SHENG_PANEL_RATE_FLUSH_INTF;
        if (!flips && line > first && line < last) {
            for (unsigned i = 0; i < 2; ++i) {
                io->write(io->ctx, 1u + i, SHENG_PANEL_RATE_DSI_DB_MODE, 1u);
                io->write(io->ctx, 1u + i, SHENG_PANEL_RATE_DSI_TOTAL, sheng_panel_rate_dsi_total(boot, i, hz));
                io->write(io->ctx, 1u + i, SHENG_PANEL_RATE_DSI_FLUSH, 1u);
            }
            for (unsigned i = 0; i < 2; ++i) {
                const uint32_t b = sheng_panel_rate_intf(i);
                io->write(io->ctx, 0, b + SHENG_PANEL_RATE_VPERIOD, sheng_panel_rate_period(boot, i, hz));
                if (boot->config[i] >> 31) io->write(io->ctx, 0, b + SHENG_PANEL_RATE_FETCH, sheng_panel_rate_fetch(boot, i, hz));
            }
            io->write(io->ctx, 0, SHENG_PANEL_RATE_INTR_CLEAR, SHENG_PANEL_RATE_UNDERRUN);
            io->write(io->ctx, 0, SHENG_PANEL_RATE_CTL_INTF_FLUSH, SHENG_PANEL_RATE_INTF_BITS);
            io->write(io->ctx, 0, SHENG_PANEL_RATE_CTL_FLUSH, SHENG_PANEL_RATE_FLUSH_INTF);
            written = 1;
        }
        io->irq_on(io->ctx, irq);
        if (!written) io->delay_us(io->ctx, 500);
    }
    if (written) {
        rc = ShengPanelRateLatch;
        for (unsigned tries = 0; tries < 100 && rc; ++tries) {
            io->delay_us(io->ctx, 500);
            if (!(io->read(io->ctx, 0, SHENG_PANEL_RATE_CTL_FLUSH) & SHENG_PANEL_RATE_FLUSH_INTF)) rc = ShengPanelRateOk;
        }
        io->delay_us(io->ctx, 2000);
        for (unsigned i = 0; i < 2; ++i) io->write(io->ctx, 1u + i, SHENG_PANEL_RATE_DSI_DB_MODE, 0u);
    }
    io->leave(io->ctx, 1);
    return rc;
}

typedef struct {uint64_t ns; uint32_t line[2], frames[2];} ShengPanelRateSample;
static inline int sheng_panel_rate_sample(const ShengPanelRateIo *io, ShengPanelRateSample *s)
{
    if (io->enter(io->ctx, 0)) return ShengPanelRateDown;
    const uint32_t irq = io->irq_off(io->ctx);
    s->frames[0] = io->read(io->ctx, 0, SHENG_PANEL_RATE_INTF1 + SHENG_PANEL_RATE_FRAMES);
    s->frames[1] = io->read(io->ctx, 0, SHENG_PANEL_RATE_INTF2 + SHENG_PANEL_RATE_FRAMES);
    s->line[0] = io->read(io->ctx, 0, SHENG_PANEL_RATE_INTF1 + SHENG_PANEL_RATE_LINE);
    s->ns = io->now_ns(io->ctx);
    s->line[1] = io->read(io->ctx, 0, SHENG_PANEL_RATE_INTF2 + SHENG_PANEL_RATE_LINE);
    io->irq_on(io->ctx, irq);
    io->leave(io->ctx, 0);
    return ShengPanelRateOk;
}

// The signed distance from a to b on a circle of n lines.
static inline int32_t sheng_panel_rate_lines(uint32_t a, uint32_t b, uint32_t n)
{
    const uint32_t d = (b % n + n - a % n) % n;
    return d > n / 2u ? (int32_t)d - (int32_t)n : (int32_t)d;
}

// Follows both line counters for about half a second. Each sample must stand where the rate puts it, so one wrong frame length shows,
// and the average gives the rate. Compared from sample to sample: a spread-spectrum pixel clock would drift away from a fixed origin.
static inline int sheng_panel_rate_measure(const ShengPanelRateIo *io, uint32_t hz, ShengPanelRateMeasure *m)
{
    const uint32_t vt = sheng_panel_rate_vtotal(hz);
    ShengPanelRateSample a, b, first;
    int64_t lines[2] = {0, 0};
    if (sheng_panel_rate_sample(io, &a)) return ShengPanelRateDown;
    first = a;
    for (unsigned n = 0; n < 24; ++n) {
        io->delay_us(io->ctx, 21000);
        if (sheng_panel_rate_sample(io, &b)) return ShengPanelRateDown;
        const uint64_t expected = (b.ns - a.ns) * hz * vt / 1000000000ull;
        for (unsigned i = 0; i < 2; ++i) {
            const int32_t off = sheng_panel_rate_lines((uint32_t)((a.line[i] + expected) % vt), b.line[i], vt);
            if (off > (int32_t)vt / 16 || off < -(int32_t)vt / 16) return ShengPanelRateInterval;
            lines[i] += (int64_t)expected + off;
        }
        a = b;
    }
    const uint64_t ns = b.ns - first.ns;
    m->frames = b.frames[0] - first.frames[0];
    m->skew = sheng_panel_rate_lines(b.line[0], b.line[1], vt);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t frames = b.frames[i] - first.frames[i], whole = (uint32_t)((uint64_t)lines[i] / vt);
        m->mhz[i] = (uint32_t)((uint64_t)lines[i] * 1000000000ull / vt * 1000u / ns);
        if (m->mhz[i] < hz * 990u || m->mhz[i] > hz * 1010u || frames + 1u < whole || frames > whole + 1u) return ShengPanelRateInterval;
    }
    return ShengPanelRateOk;
}

static inline int sheng_panel_rate_confirm(const ShengPanelRateIo *io, ShengPanelRateState *s, uint32_t hz)
{
    ShengPanelRateMeasure m = {{0, 0}, 0, 0};
    const int rc = sheng_panel_rate_measure(io, hz, &m);
    if (rc == ShengPanelRateDown) return rc;
    s->now = m;
    if (rc) return rc;
    const int32_t moved = m.skew - s->boot.skew;
    if (moved > 8 || moved < -8) return ShengPanelRateLinkSkew;
    if (io->enter(io->ctx, 0)) return ShengPanelRateDown;
    const uint32_t status = io->read(io->ctx, 0, SHENG_PANEL_RATE_INTR_STATUS);
    io->leave(io->ctx, 0);
    return status & SHENG_PANEL_RATE_UNDERRUN ? ShengPanelRateUnderrun : ShengPanelRateOk;
}

// Switches and confirms; 60 Hz that is not confirmed goes back to the boot loader's 120 Hz.
static inline int sheng_panel_rate_switch(const ShengPanelRateIo *io, ShengPanelRateState *s, uint32_t hz)
{
    int rc = sheng_panel_rate_apply(io, &s->regs, hz);
    if (rc == ShengPanelRateDown) return rc;
    const int touched = rc != ShengPanelRateBusy;
    if (!rc) rc = sheng_panel_rate_confirm(io, s, hz);
    if (!rc) {s->hz = hz; s->reason = ShengPanelRateOk; ++s->switches; return rc;}
    if (rc == ShengPanelRateDown) return rc;
    s->reason = rc;
    s->fallback = 1;
    if (!touched) return rc;
    s->hz = 0;
    ++s->reverts;
    for (unsigned tries = 0; tries < 2; ++tries) {
        const int applied = sheng_panel_rate_apply(io, &s->regs, 120);
        if (applied == ShengPanelRateDown) return applied;
        const int back = sheng_panel_rate_confirm(io, s, 120);
        if (back == ShengPanelRateDown) return back;
        if (!back) {s->hz = 120; return rc;}
    }
    s->phase = ShengPanelRateFault;
    return rc;
}

// Brings the panel to the wanted rate and keeps it there. Returns the milliseconds after which to call again, 0 when it is done until
// want_hz changes or recheck is set.
static inline uint32_t sheng_panel_rate_service(const ShengPanelRateIo *io, ShengPanelRateState *s)
{
    enum {Again = 500};
    ShengPanelRateRegs live;
    if (s->phase == ShengPanelRateRefused || s->phase == ShengPanelRateFault) return 0;
    if (s->phase == ShengPanelRateWaiting) {
        if (io->enter(io->ctx, 0)) return Again;
        sheng_panel_rate_capture(io, &s->regs);
        io->leave(io->ctx, 0);
        int rc = sheng_panel_rate_check_boot(&s->regs);
        if (!rc) rc = sheng_panel_rate_measure(io, 120, &s->boot);
        if (rc == ShengPanelRateDown) return Again;
        if (rc) {s->phase = ShengPanelRateRefused; s->reason = rc; return 0;}
        s->variant = sheng_panel_rate_variant(s->regs.hsync[0]);
        s->now = s->boot;
        s->hz = 120;
        s->phase = ShengPanelRateReady;
        s->recheck = 0;
    }
    const uint32_t target = s->want_hz == 60u && !s->fallback ? 60u : 120u;
    if (s->hz == target && !s->recheck) return 0;
    if (io->enter(io->ctx, 0)) return Again;
    sheng_panel_rate_capture(io, &live);
    io->leave(io->ctx, 0);
    if (live.hsync[0] != s->regs.hsync[0] || live.hsync[1] != s->regs.hsync[1] || live.intf_active != s->regs.intf_active) {
        s->phase = ShengPanelRateRefused; s->reason = ShengPanelRateUnknownPanel; s->hz = 0;
        return 0;
    }
    int rc;
    if (!sheng_panel_rate_programmed(&s->regs, &live, target)) {
        rc = sheng_panel_rate_switch(io, s, target);
        if (!rc && s->recheck) ++s->restores;
    } else {
        // An underrun while the display came back says nothing about this rate.
        if (io->enter(io->ctx, 1)) return Again;
        io->write(io->ctx, 0, SHENG_PANEL_RATE_INTR_CLEAR, SHENG_PANEL_RATE_UNDERRUN);
        io->leave(io->ctx, 1);
        rc = sheng_panel_rate_confirm(io, s, target);
        if (!rc) {s->hz = target; if (!s->fallback) s->reason = ShengPanelRateOk;}
        else if (rc != ShengPanelRateDown) rc = sheng_panel_rate_switch(io, s, target);
    }
    if (rc == ShengPanelRateDown) {s->hz = 0; s->recheck = 1; return Again;}
    if (s->recheck) ++s->rechecks;
    s->recheck = 0;
    return 0;
}

static inline unsigned sheng_panel_rate_row(const ShengPanelRateState *s, char *out, size_t cap)
{
    static const char kPhase[4][8] = {"waiting", "ready", "refused", "fault"};
    static const char kReason[16][12] = {"ok", "panel", "links", "stopped", "timing", "dsi", "ctl", "command", "avr", "fetch", "busy", "latch",
                                         "interval", "skew", "underrun", "down"};
    static const char kPanel[3][12] = {"?", "36-02-0a", "36-02-0a-p0"};
    if (!cap) return 0;
    const int n = snprintf(out, cap,
        "[panel rate] want=%u now=%u phase=%s reason=%s panel=%s fallback=%d i1=%u.%03u i2=%u.%03u skew=%d sw=%u rev=%u wake=%u/%u "
        "regs=0x%x,%u,%u,0x%x,0x%x,0x%x",
        s->want_hz, s->hz, kPhase[s->phase & 3], kReason[s->reason & 15], kPanel[s->variant % 3], s->fallback,
        s->now.mhz[0] / 1000u, s->now.mhz[0] % 1000u, s->now.mhz[1] / 1000u, s->now.mhz[1] % 1000u, (int)s->now.skew, s->switches, s->reverts,
        s->restores, s->rechecks, s->regs.hsync[0], s->regs.period[0], s->regs.period[1], s->regs.config[0], s->regs.dsi_total[0],
        s->regs.intf_active);
    return n <= 0 ? 0u : (size_t)n >= cap ? (unsigned)(cap - 1u) : (unsigned)n;
}

#ifdef __cplusplus
}
#endif
#endif
