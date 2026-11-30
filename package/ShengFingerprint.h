/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Pad 6S Pro (sheng, SM8550) side-mounted FPC1020 fingerprint sensor board facts and pure state machine.
 *
 * Hardware parameters extracted from stock firmware OS3.0.306.0.WNXCNXM dtbo.img entry 47
 * (/fragment@28/__overlay__/fingerprint_fpc and /fragment@32):
 *   - Sensor: compatible = "fpc,fpc1020" ("xiaomi-fingerprint")
 *   - Supply: fp_vdd_vreg-supply = <&L9B> ("ldob9" in RPMh cmd-db), 3300000 uV (0x325aa0)
 *   - Reset GPIO: TLMM GPIO 41 (0x29), active low pulse >= 3 ms then release high >= 3 ms
 *   - IRQ GPIO:   TLMM GPIO 40 (0x28), input, rising-edge / active-high sensor interrupt
 *
 * Scope boundary: on SM8550, SPI image transfer and template matching execute inside QSEE TrustZone (fpctzapp),
 * and macOS native Touch ID (AppleMesa/BiometricKit) requires Apple SEP. This module owns only the REE-side
 * power rail, reset timing, IRQ observation, and read-only status reporting. Host-tested by fingerprint_host.c. */
#ifndef SHENG_FINGERPRINT_H
#define SHENG_FINGERPRINT_H
#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

#define SHENG_FP_SUPPLY_NAME    "ldob9"
#define SHENG_FP_SUPPLY_MV      3300u   /* dtbo.img entry 47 /fragment@32: 0x325aa0 uV */
#define SHENG_FP_SUPPLY_MODE    7u      /* RPMh LDO HPM */
#define SHENG_FP_GPIO_IRQ       40u     /* dtbo.img entry 47: fpc,gpio_irq = <&tlmm 0x28 0> */
#define SHENG_FP_GPIO_RESET     41u     /* dtbo.img entry 47: fpc,gpio_rst = <&tlmm 0x29 0> */
#define SHENG_FP_POWER_SETTLE_MS 3u
#define SHENG_FP_RESET_LOW_MS    3u
#define SHENG_FP_RESET_HIGH_MS   3u
#define SHENG_FP_IRQ_DEBOUNCE_MS 20u

enum {
    ShengFpStageOff = 0,
    ShengFpStageRailReady = 1,
    ShengFpStagePinsReady = 2,
    ShengFpStageResetDone = 3,
    ShengFpStageReady = 4,
};

enum {
    ShengFpQseeIdle = 0,
    ShengFpQseeShmReady = 1,
    ShengFpQseeClientEnv = 2,
    ShengFpQseeLoaderReady = 3,
    ShengFpQseeFwMissing = 4,
    ShengFpQseeTaLoaded = 5,
};

enum {
    ShengFpOpRailOn = 1,
    ShengFpOpRailOff = 2,
    ShengFpOpResetLow = 3,
    ShengFpOpResetHigh = 4,
    ShengFpOpDelayMs = 5,
    ShengFpOpReadIrq = 6,
};

typedef struct {
    uint8_t op;
    uint32_t arg;
} ShengFpStep;

typedef struct {
    int32_t stage;
    uint32_t powered;
    uint32_t reset_count;
    uint32_t irq_level;
    uint32_t irq_edges;
    uint32_t last_error;
    uint64_t last_irq_ms;
    int32_t qsee_stage;
    int32_t qsee_err;
    uint32_t qsee_res;
    uint32_t qsee_ta_obj;
    uint32_t qsee_fw_bytes;
} ShengFpState;

typedef struct {
    void *ctx;
    int (*rail_set)(void *ctx, uint32_t mv, uint32_t enable);
    int (*reset_set)(void *ctx, uint32_t high);
    int (*irq_read)(void *ctx, uint32_t *level);
    void (*delay_ms)(void *ctx, uint32_t ms);
} ShengFpIo;

static inline unsigned sheng_fp_power_on_program(ShengFpStep out[8])
{
    unsigned n = 0;
    out[n++] = (ShengFpStep){ShengFpOpResetLow, 0};
    out[n++] = (ShengFpStep){ShengFpOpRailOn, SHENG_FP_SUPPLY_MV};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, SHENG_FP_POWER_SETTLE_MS};
    out[n++] = (ShengFpStep){ShengFpOpResetLow, 0};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, SHENG_FP_RESET_LOW_MS};
    out[n++] = (ShengFpStep){ShengFpOpResetHigh, 0};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, SHENG_FP_RESET_HIGH_MS};
    out[n++] = (ShengFpStep){ShengFpOpReadIrq, 0};
    return n;
}

static inline unsigned sheng_fp_power_off_program(ShengFpStep out[3])
{
    unsigned n = 0;
    out[n++] = (ShengFpStep){ShengFpOpResetLow, 0};
    out[n++] = (ShengFpStep){ShengFpOpDelayMs, 1};
    out[n++] = (ShengFpStep){ShengFpOpRailOff, 0};
    return n;
}

static inline int sheng_fp_run(const ShengFpIo *io, ShengFpState *st, const ShengFpStep *steps, unsigned count)
{
    if (!io || !st || !steps || !io->rail_set || !io->reset_set || !io->irq_read || !io->delay_ms) return -1;
    for (unsigned i = 0; i < count; ++i) {
        int rc = 0;
        switch (steps[i].op) {
        case ShengFpOpRailOn:
            rc = io->rail_set(io->ctx, steps[i].arg, 1);
            if (!rc) { st->powered = 1; st->stage = ShengFpStageRailReady; }
            break;
        case ShengFpOpRailOff:
            rc = io->rail_set(io->ctx, 0, 0);
            if (!rc) { st->powered = 0; st->stage = ShengFpStageOff; }
            break;
        case ShengFpOpResetLow:
            rc = io->reset_set(io->ctx, 0);
            break;
        case ShengFpOpResetHigh:
            rc = io->reset_set(io->ctx, 1);
            if (!rc) { st->reset_count++; st->stage = ShengFpStageResetDone; }
            break;
        case ShengFpOpDelayMs:
            io->delay_ms(io->ctx, steps[i].arg);
            break;
        case ShengFpOpReadIrq: {
            uint32_t lvl = 0;
            rc = io->irq_read(io->ctx, &lvl);
            if (!rc) { st->irq_level = lvl ? 1u : 0u; st->stage = ShengFpStageReady; }
            break;
        }
        default:
            return -1;
        }
        if (rc) {
            st->last_error = (uint32_t)(i + 1u);
            if (st->powered) {
                (void)io->reset_set(io->ctx, 0);
                (void)io->rail_set(io->ctx, 0, 0);
                st->powered = 0;
            }
            st->stage = -(int32_t)(i + 1u);
            return rc;
        }
    }
    return 0;
}

/* Observe polled or interrupt-driven IRQ pin transitions with bounded debounce. Returns 1 on a new rising edge. */
static inline int sheng_fp_observe_irq(ShengFpState *st, uint32_t raw_level, uint64_t now_ms)
{
    if (!st || st->stage != ShengFpStageReady) return 0;
    const uint32_t level = raw_level ? 1u : 0u;
    const uint32_t prev = st->irq_level;
    st->irq_level = level;
    if (!prev && level) {
        if (!st->last_irq_ms || now_ms >= st->last_irq_ms + SHENG_FP_IRQ_DEBOUNCE_MS) {
            st->irq_edges++;
            st->last_irq_ms = now_ms;
            return 1;
        }
    }
    return 0;
}

static inline int sheng_fp_format_status(const ShengFpState *st, char *buf, size_t cap)
{
    if (!st || !buf || cap == 0) return -1;
    return snprintf(buf, cap,
                    "sensor=fpc1020 rail=%s(%umV) rst=%u irq=%u stage=%d powered=%u resets=%u irq_lvl=%u edges=%u err=%u qsee=%d ta=0x%x fw=%u qerr=%d qres=0x%x",
                    SHENG_FP_SUPPLY_NAME, SHENG_FP_SUPPLY_MV, SHENG_FP_GPIO_RESET, SHENG_FP_GPIO_IRQ,
                    st->stage, st->powered, st->reset_count, st->irq_level, st->irq_edges, st->last_error,
                    st->qsee_stage, st->qsee_ta_obj, st->qsee_fw_bytes, st->qsee_err, st->qsee_res);
}

#endif
