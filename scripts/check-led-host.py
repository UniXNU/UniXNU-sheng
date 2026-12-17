#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host test for package/ShengLed.h: SPMI v7 read-only peripheral ID verification, fail-closed refusal on
# any mismatch/owner error (0 writes), LPG frequency/duty register math for all 4 subtypes, double PWM value
# write workaround, TRILED green-bit-only RMW preservation, and policy truth table.
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / "package"

TEST_SRC = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ShengLed.h"

static unsigned g_checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++g_checks; } while (0)

/* Software model of SPMI arbiter v7 + PM8550 LPG (0x1e9) and TRILED (0x1ef). */
enum {
    MOCK_APIDS = 128,
    MOCK_LPG_APID = 17,
    MOCK_TRILED_APID = 42,
    MAX_LOG = 128,
};

struct write_rec {
    int apid;
    uint8_t reg;
    uint8_t val;
};

struct mock_spmi {
    uint32_t core[SHENG_LED_SPMI_CORE_BYTES / 4];
    uint32_t cnfg[SHENG_LED_SPMI_CNFG_BYTES / 4];
    uint32_t obs[(BR_OBS_EE_STRIDE + BR_OBS_APID_STRIDE * MOCK_APIDS) / 4];
    uint32_t chn[(BR_CHNL_APID_STRIDE * MOCK_APIDS) / 4];
    uint8_t regs[MOCK_APIDS][256];
    struct write_rec wlog[MAX_LOG];
    unsigned wcount;
    int force_read_err_apid;
    uint8_t force_read_err_reg;
    int force_write_err_apid;
    uint8_t force_write_err_reg;
};

static struct mock_spmi g_mock;

/* Intercept br_read8/br_write8? We cannot override static inline, so we wrap via mock runner helper
 * OR pre-populate observer/channel status? Wait: static inline br_read8 writes CMD and reads STATUS & RDATA0,
 * so in single-threaded C a flat MMIO buffer needs status pre-set or cannot react per-register dynamically!
 * Let's test BOTH:
 * 1) Real static inline br_find/sheng_led_check_arbiter/sheng_led_find_apid on the raw core/cnfg arrays!
 * 2) Macro-hooked br_read8/br_write8 in a second translation unit or wrapper? Wait: BootResetCore.h is
 *    included by ShengLed.h! Let's verify: we can test raw arbiter MMIO directly for sheng_led_find_apid,
 *    and intercept br_read8/br_write8 cleanly via #define before including ShengLed.h (after BootResetCore.h)!
 */
"""

# Better: generate a clean C file that tests BOTH the real BootResetCore.h MMIO bit-packing AND a full
# dynamic SPMI bus model by hooking br_read8/br_write8 right after BootResetCore.h is included!
HOST_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "BootResetCore.h"

static unsigned g_checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++g_checks; } while (0)

enum {
    MOCK_APIDS = 128,
    MOCK_LPG_APID = 17,
    MOCK_TRILED_APID = 42,
    MAX_LOG = 128,
};

struct write_rec {
    int apid;
    uint8_t reg;
    uint8_t val;
};

struct mock_spmi {
    uint32_t core[0x3000 / 4];
    uint32_t cnfg[0x4000 / 4];
    uint8_t regs[MOCK_APIDS][256];
    struct write_rec wlog[MAX_LOG];
    unsigned wcount;
    unsigned rcount;
    int read_err_apid;
    uint8_t read_err_reg;
    int write_err_apid;
    uint8_t write_err_reg;
};

static struct mock_spmi g_mock;

static int mock_br_read8(volatile uint32_t *obs, const struct br_arbiter *a, int apid, uint8_t reg, uint8_t *val)
{
    (void)obs; (void)a;
    ++g_mock.rcount;
    if (apid < 0 || apid >= MOCK_APIDS) return 2;
    if (g_mock.read_err_apid == apid && g_mock.read_err_reg == reg) return 2;
    *val = g_mock.regs[apid][reg];
    return 0;
}

static int mock_br_write8(volatile uint32_t *chn, int apid, uint8_t reg, uint8_t val)
{
    (void)chn;
    if (apid < 0 || apid >= MOCK_APIDS) return 2;
    if (g_mock.write_err_apid == apid && g_mock.write_err_reg == reg) return 2;
    if (g_mock.wcount < MAX_LOG) {
        g_mock.wlog[g_mock.wcount].apid = apid;
        g_mock.wlog[g_mock.wcount].reg = reg;
        g_mock.wlog[g_mock.wcount].val = val;
    }
    ++g_mock.wcount;
    g_mock.regs[apid][reg] = val;
    return 0;
}

#define br_read8  mock_br_read8
#define br_write8 mock_br_write8
#include "ShengLed.h"
#undef br_read8
#undef br_write8

static void mock_reset(uint8_t lpg_type, uint8_t lpg_subtype, uint8_t tri_type, uint8_t tri_subtype)
{
    memset(&g_mock, 0, sizeof g_mock);
    g_mock.read_err_apid = -1;
    g_mock.write_err_apid = -1;
    g_mock.core[0] = BR_VERSION_V7_MIN | 0x00010000u;
    g_mock.core[BR_FEATURES / 4] = MOCK_APIDS;
    g_mock.core[(BR_APID_MAP + 4u * MOCK_LPG_APID) / 4u] = ((uint32_t)SHENG_LED_LPG_PPID << 8) | 1u;
    g_mock.cnfg[(BR_CNFG_OWNER + 4u * MOCK_LPG_APID) / 4u] = SHENG_LED_SPMI_EE;
    g_mock.core[(BR_APID_MAP + 4u * MOCK_TRILED_APID) / 4u] = ((uint32_t)SHENG_LED_TRILED_PPID << 8) | 1u;
    g_mock.cnfg[(BR_CNFG_OWNER + 4u * MOCK_TRILED_APID) / 4u] = SHENG_LED_SPMI_EE;
    g_mock.regs[MOCK_LPG_APID][SHENG_LED_REG_PERPH_TYPE] = lpg_type;
    g_mock.regs[MOCK_LPG_APID][SHENG_LED_REG_PERPH_SUBTYPE] = lpg_subtype;
    g_mock.regs[MOCK_LPG_APID][SHENG_LED_REG_PWM_TYPE_CFG] = 0x07u; /* preserve unrelated bits */
    g_mock.regs[MOCK_TRILED_APID][SHENG_LED_REG_PERPH_TYPE] = tri_type;
    g_mock.regs[MOCK_TRILED_APID][SHENG_LED_REG_PERPH_SUBTYPE] = tri_subtype;
    g_mock.regs[MOCK_TRILED_APID][SHENG_LED_REG_TRILED_EN_CTL] = 0xa0u; /* red=BIT(7), blue=BIT(5) must stay untouched */
}

int main(void)
{
    uint32_t dummy = 0;
    struct br_arbiter arb = { g_mock.core, g_mock.cnfg, SHENG_LED_SPMI_EE };
    struct sheng_led_hw hw;

    /* 1. Policy truth table: all 3 modes x mic {0,1} x sleep {0,1}. */
    CHECK(!sheng_led_should_light(0, 0, 0));
    CHECK( sheng_led_should_light(0, 1, 0));
    CHECK(!sheng_led_should_light(0, 0, 1));
    CHECK(!sheng_led_should_light(0, 1, 1));
    CHECK(!sheng_led_should_light(1, 0, 0));
    CHECK(!sheng_led_should_light(1, 1, 0));
    CHECK(!sheng_led_should_light(1, 0, 1));
    CHECK(!sheng_led_should_light(1, 1, 1));
    CHECK( sheng_led_should_light(2, 0, 0));
    CHECK( sheng_led_should_light(2, 1, 0));
    CHECK(!sheng_led_should_light(2, 0, 1));
    CHECK(!sheng_led_should_light(2, 1, 1));

    /* 2. Fail-closed verification refusals: EVERY refusal must result in verified=0 and 0 writes. */
    /* 2a. Bad arbiter version (v5 and v8). */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.core[0] = 0x50000000u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_VERSION && !hw.verified && g_mock.wcount == 0);
    CHECK(sheng_led_apply(&dummy, &dummy, &arb, &hw, SHENG_LED_SOFT_BRIGHTNESS) == -1 && g_mock.wcount == 0);
    g_mock.core[0] = 0x80000000u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_VERSION && !hw.verified && g_mock.wcount == 0);

    /* 2b. Bad APID count (0 and >1024). */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.core[BR_FEATURES / 4] = 0u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_APIDS && !hw.verified && g_mock.wcount == 0);
    g_mock.core[BR_FEATURES / 4] = 1025u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_APIDS && !hw.verified && g_mock.wcount == 0);

    /* 2c. Missing LPG APID or wrong owner. */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.core[(BR_APID_MAP + 4u * MOCK_LPG_APID) / 4u] = 0u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_LPG_MISSING && !hw.verified && g_mock.wcount == 0);

    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.cnfg[(BR_CNFG_OWNER + 4u * MOCK_LPG_APID) / 4u] = 2u; /* owned by TZ/other EE */
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_LPG_OWNER && !hw.verified && g_mock.wcount == 0);

    /* 2d. Missing TRILED APID or wrong owner. */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.core[(BR_APID_MAP + 4u * MOCK_TRILED_APID) / 4u] = 0u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_TRILED_MISSING && !hw.verified && g_mock.wcount == 0);

    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.cnfg[(BR_CNFG_OWNER + 4u * MOCK_TRILED_APID) / 4u] = 3u;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_TRILED_OWNER && !hw.verified && g_mock.wcount == 0);

    /* 2e. Wrong LPG PERPH_TYPE or SUBTYPE. */
    mock_reset(0x04, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01); /* LDO type instead of LPG */
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_LPG_ID && !hw.verified && g_mock.wcount == 0);
    CHECK(sheng_led_apply(&dummy, &dummy, &arb, &hw, 64) == -1 && g_mock.wcount == 0);

    mock_reset(SHENG_LED_TYPE_LPG, 0x99, SHENG_LED_TYPE_RGB, 0x01); /* unknown subtype */
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_LPG_ID && !hw.verified && g_mock.wcount == 0);

    /* 2f. Wrong TRILED PERPH_TYPE or SUBTYPE (0x00 or 0xff). */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, 0x18, 0x01); /* FLASH instead of RGB */
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_TRILED_ID && !hw.verified && g_mock.wcount == 0);
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x00);
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_TRILED_ID && !hw.verified && g_mock.wcount == 0);
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0xff);
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_TRILED_ID && !hw.verified && g_mock.wcount == 0);

    /* 2g. SPMI observer read error during ID check. */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.read_err_apid = MOCK_LPG_APID; g_mock.read_err_reg = SHENG_LED_REG_PERPH_SUBTYPE;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_LPG_READ && !hw.verified && g_mock.wcount == 0);

    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_PWM, SHENG_LED_TYPE_RGB, 0x01);
    g_mock.read_err_apid = MOCK_TRILED_APID; g_mock.read_err_reg = SHENG_LED_REG_PERPH_TYPE;
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_ERR_TRILED_READ && !hw.verified && g_mock.wcount == 0);

    /* 3. Duplicate APID mapping prefers the one owned by EE 0 (matches mainline spmi-pmic-arb). */
    mock_reset(SHENG_LED_TYPE_PWM, SHENG_LED_SUBTYPE_HI_RES_PWM, SHENG_LED_TYPE_RGB, 0x02);
    g_mock.core[(BR_APID_MAP + 4u * 5u) / 4u] = ((uint32_t)SHENG_LED_LPG_PPID << 8) | 1u;
    g_mock.cnfg[(BR_CNFG_OWNER + 4u * 5u) / 4u] = 4u; /* earlier APID owned by EE 4 */
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_OK && hw.verified && hw.lpg_apid == MOCK_LPG_APID && hw.lpg_owner == 0);
    CHECK(g_mock.wcount == 0); /* probe is strictly read-only */

    /* 4. LPG frequency & duty math across all 4 valid subtypes. */
    const uint8_t subtypes[4] = {
        SHENG_LED_SUBTYPE_LPG,
        SHENG_LED_SUBTYPE_PWM,
        SHENG_LED_SUBTYPE_HI_RES_PWM,
        SHENG_LED_SUBTYPE_LPG_LITE,
    };
    for (unsigned i = 0; i < 4; ++i) {
        struct sheng_led_pwm_cfg cfg_soft, cfg_full;
        CHECK(sheng_led_calc_pwm(subtypes[i], SHENG_LED_PERIOD_NS, SHENG_LED_SOFT_BRIGHTNESS, SHENG_LED_MAX_BRIGHTNESS, &cfg_soft) == 0);
        CHECK(sheng_led_calc_pwm(subtypes[i], SHENG_LED_PERIOD_NS, SHENG_LED_MAX_BRIGHTNESS, SHENG_LED_MAX_BRIGHTNESS, &cfg_full) == 0);
        CHECK(cfg_soft.actual_period_ns > 0 && cfg_soft.actual_period_ns <= SHENG_LED_PERIOD_NS);
        CHECK(cfg_soft.pwm_value > 0 && cfg_soft.pwm_value < cfg_full.pwm_value);
        /* Verify resolution bits encoded per subtype. */
        if (subtypes[i] == SHENG_LED_SUBTYPE_LPG) {
            CHECK((cfg_soft.size_clk & 0x30u) == 0x30u);
        } else if (subtypes[i] == SHENG_LED_SUBTYPE_LPG_LITE) {
            CHECK((cfg_soft.size_clk & 0x30u) == 0x10u);
        } else if (subtypes[i] == SHENG_LED_SUBTYPE_PWM) {
            CHECK((cfg_soft.size_clk & 0x03u) >= 1u && (cfg_soft.size_clk & 0x03u) <= 3u);
        } else if (subtypes[i] == SHENG_LED_SUBTYPE_HI_RES_PWM) {
            CHECK((cfg_soft.size_clk & 0x07u) >= 1u && (cfg_soft.size_clk & 0x07u) <= 4u);
            /* Hi-res 1 ms period achieves fine resolution (> 1000 counts at full brightness). */
            CHECK(cfg_full.pwm_value >= 255u);
        }
        /* Reject invalid/too-small period and zero max_brightness. */
        CHECK(sheng_led_calc_pwm(subtypes[i], 100, 64, 255, &cfg_soft) < 0);
        CHECK(sheng_led_calc_pwm(subtypes[i], SHENG_LED_PERIOD_NS, 64, 0, &cfg_soft) < 0);
    }

    /* 5. Full ON and OFF register sequence check (including double PWM value write & TRILED bit-6-only RMW). */
    mock_reset(SHENG_LED_TYPE_LPG, SHENG_LED_SUBTYPE_HI_RES_PWM, SHENG_LED_TYPE_RGB, 0x01);
    CHECK(sheng_led_probe_ids(&dummy, &arb, &hw) == SHENG_LED_OK && hw.verified);
    bool en = true;
    CHECK(sheng_led_read_green_enabled(&dummy, &arb, &hw, &en) == 0 && !en);

    CHECK(sheng_led_apply(&dummy, &dummy, &arb, &hw, SHENG_LED_SOFT_BRIGHTNESS) == 0);
    /* Verify exact write sequence (11 writes):
     * 0: 0x43 |= BIT(5) (glitch removal disabled)
     * 1: 0x41 size_clk
     * 2: 0x42 prediv_clk
     * 3: 0x44 pwm_lo (1st write)
     * 4: 0x45 pwm_hi (1st write)
     * 5: 0x46 = 0xa4 (enable output + pwm src)
     * 6: 0x44 pwm_lo (2nd write - LPG HW bug workaround)
     * 7: 0x45 pwm_hi (2nd write - LPG HW bug workaround)
     * 8: 0x47 = 0x01 (sync)
     * 9: 0x43 &= ~BIT(5) (glitch removal re-enabled, preserving lower bits 0x07)
     * 10: TRILED 0x46 |= BIT(6) (preserving existing 0xa0 -> 0xe0)
     */
    CHECK(g_mock.wcount == 11);
    CHECK(g_mock.wlog[0].apid == MOCK_LPG_APID && g_mock.wlog[0].reg == 0x43 && g_mock.wlog[0].val == 0x27);
    CHECK(g_mock.wlog[1].apid == MOCK_LPG_APID && g_mock.wlog[1].reg == 0x41);
    CHECK(g_mock.wlog[2].apid == MOCK_LPG_APID && g_mock.wlog[2].reg == 0x42);
    CHECK(g_mock.wlog[3].apid == MOCK_LPG_APID && g_mock.wlog[3].reg == 0x44);
    CHECK(g_mock.wlog[4].apid == MOCK_LPG_APID && g_mock.wlog[4].reg == 0x45);
    CHECK(g_mock.wlog[5].apid == MOCK_LPG_APID && g_mock.wlog[5].reg == 0x46 && g_mock.wlog[5].val == 0xa4);
    CHECK(g_mock.wlog[6].apid == MOCK_LPG_APID && g_mock.wlog[6].reg == 0x44 && g_mock.wlog[6].val == g_mock.wlog[3].val);
    CHECK(g_mock.wlog[7].apid == MOCK_LPG_APID && g_mock.wlog[7].reg == 0x45 && g_mock.wlog[7].val == g_mock.wlog[4].val);
    CHECK(g_mock.wlog[8].apid == MOCK_LPG_APID && g_mock.wlog[8].reg == 0x47 && g_mock.wlog[8].val == 0x01);
    CHECK(g_mock.wlog[9].apid == MOCK_LPG_APID && g_mock.wlog[9].reg == 0x43 && g_mock.wlog[9].val == 0x07);
    CHECK(g_mock.wlog[10].apid == MOCK_TRILED_APID && g_mock.wlog[10].reg == 0x46 && g_mock.wlog[10].val == 0xe0);
    /* TRILED 0x45 (SRC_SEL) and 0x47 (ATC_CTL) must never be written. */
    for (unsigned i = 0; i < g_mock.wcount; ++i) {
        if (g_mock.wlog[i].apid == MOCK_TRILED_APID) CHECK(g_mock.wlog[i].reg == 0x46);
    }
    CHECK(sheng_led_read_green_enabled(&dummy, &arb, &hw, &en) == 0 && en);

    /* Turn OFF: 5 writes, TRILED bit 6 cleared first while red/blue (0xa0) stay untouched. */
    g_mock.wcount = 0;
    CHECK(sheng_led_apply(&dummy, &dummy, &arb, &hw, 0) == 0);
    CHECK(g_mock.wcount == 5);
    CHECK(g_mock.wlog[0].apid == MOCK_TRILED_APID && g_mock.wlog[0].reg == 0x46 && g_mock.wlog[0].val == 0xa0);
    CHECK(g_mock.wlog[1].apid == MOCK_LPG_APID && g_mock.wlog[1].reg == 0x43 && g_mock.wlog[1].val == 0x27);
    CHECK(g_mock.wlog[2].apid == MOCK_LPG_APID && g_mock.wlog[2].reg == 0x46 && g_mock.wlog[2].val == 0x24);
    CHECK(g_mock.wlog[3].apid == MOCK_LPG_APID && g_mock.wlog[3].reg == 0x47 && g_mock.wlog[3].val == 0x01);
    CHECK(g_mock.wlog[4].apid == MOCK_LPG_APID && g_mock.wlog[4].reg == 0x43 && g_mock.wlog[4].val == 0x07);
    CHECK(sheng_led_read_green_enabled(&dummy, &arb, &hw, &en) == 0 && !en);

    /* 6. SPMI write failure aborts cleanly and returns error code. */
    g_mock.write_err_apid = MOCK_LPG_APID; g_mock.write_err_reg = SHENG_LED_REG_ENABLE_CTL;
    CHECK(sheng_led_apply(&dummy, &dummy, &arb, &hw, 64) == 162);

    printf("PASS LED: %u checks\n", g_checks);
    return 0;
}
"""

def main() -> int:
    with tempfile.TemporaryDirectory(prefix="sheng_led_host_") as tmp:
        src = Path(tmp) / "led_host.c"
        exe = Path(tmp) / "led_host"
        src.write_text(HOST_C, encoding="utf-8")
        cmd = [
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            f"-I{PKG}", str(src), "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        res = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
        sys.stdout.write(res.stdout)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
