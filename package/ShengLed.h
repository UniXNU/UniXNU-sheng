// SPDX-License-Identifier: BSD-2-Clause-Patent
// Front camera privacy green LED on the sheng board (PM8550 SPMI SID 1 LPG channel 2 at 0xe900 + TRILED sink at 0xef00, bit 6).
// Pure freestanding C11/C++17 register-pointer core so host unit tests can drive it against a software SPMI arbiter v7 model.
// Fail-closed design: reads PERPH_TYPE (0x04) and PERPH_SUBTYPE (0x05) over the read-only observer channel and checks EE
// ownership BEFORE permitting any SPMI write.
#ifndef SHENG_LED_H
#define SHENG_LED_H

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif
#include "BootResetCore.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SHENG_LED_SPMI_CORE         = 0xc400000u,
    SHENG_LED_SPMI_CNFG         = 0xc42d000u,
    SHENG_LED_SPMI_OBS          = 0xc440000u,
    SHENG_LED_SPMI_CHN          = 0xc500000u,
    SHENG_LED_SPMI_CORE_BYTES   = 0x3000u,
    SHENG_LED_SPMI_CNFG_BYTES   = 0x4000u,
    SHENG_LED_SPMI_EE           = 0u,

    // SM8550 PM8550 (SID 1) pm8350c_pwm_data layout (sm8550-xiaomi-sheng.dts &pm8550_pwm led@2 = green):
    // channels[1] = { base = 0xe900, triled_mask = BIT(6) }, triled_base = 0xef00.
    SHENG_LED_LPG_PPID          = 0x1e9u,
    SHENG_LED_TRILED_PPID       = 0x1efu,
    SHENG_LED_TRILED_GREEN_MASK = 0x40u,

    // Qualcomm SPMI peripheral identification registers (read-only).
    SHENG_LED_REG_PERPH_TYPE    = 0x04u,
    SHENG_LED_REG_PERPH_SUBTYPE = 0x05u,

    // Qualcomm hw_module_type.h & mainline leds-qcom-lpg.c peripheral IDs.
    SHENG_LED_TYPE_LPG          = 0x13u,   // PM_HW_MODULE_LPG (19)
    SHENG_LED_TYPE_PWM          = 0x1eu,   // PM_HW_MODULE_PWM (30)
    SHENG_LED_TYPE_RGB          = 0x19u,   // PM_HW_MODULE_RGB (25)

    SHENG_LED_SUBTYPE_LPG        = 0x02u,
    SHENG_LED_SUBTYPE_PWM        = 0x0bu,
    SHENG_LED_SUBTYPE_HI_RES_PWM = 0x0cu,
    SHENG_LED_SUBTYPE_LPG_LITE   = 0x11u,

    // Mainline leds-qcom-lpg.c channel & TRILED registers (triled_has_atc_ctl = false, triled_has_src_sel = false).
    SHENG_LED_REG_SIZE_CLK       = 0x41u,
    SHENG_LED_REG_PREDIV_CLK     = 0x42u,
    SHENG_LED_REG_PWM_TYPE_CFG   = 0x43u,
    SHENG_LED_REG_PWM_VALUE_LO   = 0x44u,
    SHENG_LED_REG_PWM_VALUE_HI   = 0x45u,
    SHENG_LED_REG_ENABLE_CTL     = 0x46u,
    SHENG_LED_REG_PWM_SYNC       = 0x47u,
    SHENG_LED_REG_TRILED_EN_CTL  = 0x46u,

    SHENG_LED_GLITCH_REMOVAL     = 0x20u,   // BIT(5) in PWM_TYPE_CONFIG_REG
    SHENG_LED_ENABLE_ON          = 0xa4u,   // OUTPUT (BIT 7) | BUFFER_TRISTATE (BIT 5) | SRC_PWM (BIT 2)
    SHENG_LED_ENABLE_OFF         = 0x24u,   // BUFFER_TRISTATE (BIT 5) | SRC_PWM (BIT 2)
    SHENG_LED_SYNC_PWM           = 0x01u,   // BIT(0) in PWM_SYNC_REG

    SHENG_LED_PERIOD_NS          = 1000000u,   // 1 ms (NSEC_PER_MSEC)
    SHENG_LED_MAX_BRIGHTNESS     = 255u,
    SHENG_LED_SOFT_BRIGHTNESS    = 64u,        // ~25% soft privacy green indicator

    // Probe error codes (0 = verified).
    SHENG_LED_OK                 = 0,
    SHENG_LED_ERR_VERSION        = 1,
    SHENG_LED_ERR_APIDS          = 2,
    SHENG_LED_ERR_LPG_MISSING    = 3,
    SHENG_LED_ERR_LPG_OWNER      = 4,
    SHENG_LED_ERR_TRILED_MISSING = 5,
    SHENG_LED_ERR_TRILED_OWNER   = 6,
    SHENG_LED_ERR_LPG_READ       = 7,
    SHENG_LED_ERR_LPG_ID         = 8,
    SHENG_LED_ERR_TRILED_READ    = 9,
    SHENG_LED_ERR_TRILED_ID      = 10,
};

struct sheng_led_hw {
    uint32_t version;
    uint32_t apids;
    int lpg_apid;
    int lpg_owner;
    int triled_apid;
    int triled_owner;
    uint8_t lpg_type;
    uint8_t lpg_subtype;
    uint8_t triled_type;
    uint8_t triled_subtype;
    uint8_t verified;
};

struct sheng_led_pwm_cfg {
    uint8_t size_clk;
    uint8_t prediv_clk;
    uint16_t pwm_value;
    uint64_t actual_period_ns;
};

static inline bool sheng_led_should_light(uint32_t mode, uint32_t camera_active, uint32_t sleeping)
{
    if (sleeping != 0u) return false;
    if (mode == 1u) return false;   // SHENG_LED_MODE_OFF
    if (mode == 2u) return true;    // SHENG_LED_MODE_ON
    return camera_active != 0u;     // SHENG_LED_MODE_AUTO (0 or unknown defaults to auto)
}

static inline bool sheng_led_lpg_id_valid(uint8_t type, uint8_t subtype)
{
    if (type != SHENG_LED_TYPE_LPG && type != SHENG_LED_TYPE_PWM) return false;
    return subtype == SHENG_LED_SUBTYPE_LPG ||
           subtype == SHENG_LED_SUBTYPE_PWM ||
           subtype == SHENG_LED_SUBTYPE_HI_RES_PWM ||
           subtype == SHENG_LED_SUBTYPE_LPG_LITE;
}

static inline bool sheng_led_triled_id_valid(uint8_t type, uint8_t subtype)
{
    return type == SHENG_LED_TYPE_RGB && subtype != 0u && subtype != 0xffu;
}

static inline int sheng_led_check_arbiter(const struct br_arbiter *a, uint32_t *version_out, uint32_t *apids_out)
{
    const uint32_t ver = a->core[0];
    const uint32_t apids = a->core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
    if (version_out) *version_out = ver;
    if (apids_out) *apids_out = apids;
    if (ver < BR_VERSION_V7_MIN || ver >= BR_VERSION_V8_MIN) return SHENG_LED_ERR_VERSION;
    if (apids == 0u || apids > 1024u) return SHENG_LED_ERR_APIDS;
    return SHENG_LED_OK;
}

static inline int sheng_led_find_apid(const struct br_arbiter *a, uint32_t apids, uint32_t ppid, int *owner_out)
{
    int found = -1;
    int best_owner = -1;
    for (uint32_t i = 0; i < apids; ++i) {
        const uint32_t map = a->core[(BR_APID_MAP + 4u * i) / 4u];
        if (!map || ((map >> 8) & 0xfffu) != ppid) continue;
        const int owner = (int)(a->cnfg[(BR_CNFG_OWNER + 4u * i) / 4u] & 7u);
        if (found < 0 || owner == (int)a->ee) {
            found = (int)i;
            best_owner = owner;
        }
    }
    if (owner_out) *owner_out = best_owner;
    return found;
}

// Read-only peripheral discovery and type/subtype verification. Never performs any SPMI write.
static inline int sheng_led_probe_ids(volatile uint32_t *obs, const struct br_arbiter *a, struct sheng_led_hw *hw)
{
    hw->version = 0;
    hw->apids = 0;
    hw->lpg_apid = -1;
    hw->lpg_owner = -1;
    hw->triled_apid = -1;
    hw->triled_owner = -1;
    hw->lpg_type = 0;
    hw->lpg_subtype = 0;
    hw->triled_type = 0;
    hw->triled_subtype = 0;
    hw->verified = 0;

    int rc = sheng_led_check_arbiter(a, &hw->version, &hw->apids);
    if (rc != SHENG_LED_OK) return rc;

    hw->lpg_apid = sheng_led_find_apid(a, hw->apids, SHENG_LED_LPG_PPID, &hw->lpg_owner);
    if (hw->lpg_apid < 0) return SHENG_LED_ERR_LPG_MISSING;
    if (hw->lpg_owner != (int)a->ee) return SHENG_LED_ERR_LPG_OWNER;

    hw->triled_apid = sheng_led_find_apid(a, hw->apids, SHENG_LED_TRILED_PPID, &hw->triled_owner);
    if (hw->triled_apid < 0) return SHENG_LED_ERR_TRILED_MISSING;
    if (hw->triled_owner != (int)a->ee) return SHENG_LED_ERR_TRILED_OWNER;

    if (br_read8(obs, a, hw->lpg_apid, SHENG_LED_REG_PERPH_TYPE, &hw->lpg_type) != 0 ||
        br_read8(obs, a, hw->lpg_apid, SHENG_LED_REG_PERPH_SUBTYPE, &hw->lpg_subtype) != 0) {
        return SHENG_LED_ERR_LPG_READ;
    }
    if (!sheng_led_lpg_id_valid(hw->lpg_type, hw->lpg_subtype)) return SHENG_LED_ERR_LPG_ID;

    if (br_read8(obs, a, hw->triled_apid, SHENG_LED_REG_PERPH_TYPE, &hw->triled_type) != 0 ||
        br_read8(obs, a, hw->triled_apid, SHENG_LED_REG_PERPH_SUBTYPE, &hw->triled_subtype) != 0) {
        return SHENG_LED_ERR_TRILED_READ;
    }
    if (!sheng_led_triled_id_valid(hw->triled_type, hw->triled_subtype)) return SHENG_LED_ERR_TRILED_ID;

    hw->verified = 1;
    return SHENG_LED_OK;
}

static inline unsigned sheng_led_ilog2_u64(uint64_t x)
{
    unsigned bit = 0;
    while (x >>= 1u) ++bit;
    return bit;
}

// Mainline leds-qcom-lpg.c lpg_calc_freq + lpg_calc_duty + register field encoding.
static inline int sheng_led_calc_pwm(uint8_t subtype, uint64_t period_ns, uint32_t brightness, uint32_t max_brightness,
                                     struct sheng_led_pwm_cfg *out)
{
    static const uint32_t kClkStd[4]    = {0u, 1024u, 32768u, 19200000u};
    static const uint32_t kClkHiRes[5]  = {0u, 1024u, 32768u, 19200000u, 76800000u};
    static const uint32_t kPreDivs[4]   = {1u, 3u, 5u, 6u};
    static const uint32_t kResStd[2]    = {6u, 9u};
    static const uint32_t kResHiRes[8]  = {8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u};
    const uint64_t kNsecPerSec = 1000000000ull;

    if (!out || max_brightness == 0u) return -1;
    if (!sheng_led_lpg_id_valid(SHENG_LED_TYPE_LPG, subtype)) return -2;

    const bool hi_res = (subtype == SHENG_LED_SUBTYPE_HI_RES_PWM);
    const uint32_t *const clks = hi_res ? kClkHiRes : kClkStd;
    const unsigned clk_len = hi_res ? 5u : 4u;
    const uint32_t *const ress = hi_res ? kResHiRes : kResStd;
    const unsigned res_len = hi_res ? 8u : 2u;
    const uint64_t max_res = hi_res ? (1ull << 15) : (1ull << 9);

    const uint64_t min_period = (kNsecPerSec * ((1ull << ress[0]) - 1ull)) / clks[clk_len - 1u];
    if (period_ns <= min_period) return -3;

    const uint64_t max_period = (kNsecPerSec * max_res * 6ull * (1ull << 7)) / 1024ull;
    if (period_ns > max_period) period_ns = max_period;

    uint64_t best_err = UINT64_MAX;
    uint64_t best_period = 0;
    unsigned best_clk = 1u, best_div = 0u, best_m = 0u, best_res_sel = 0u;

    for (unsigned r = 0; r < res_len; ++r) {
        const uint64_t resolution = (1ull << ress[r]) - 1ull;
        for (unsigned c = 1u; c < clk_len; ++c) {
            const uint64_t numerator = period_ns * clks[c];
            for (unsigned d = 0; d < 4u; ++d) {
                const uint64_t denominator = kNsecPerSec * kPreDivs[d] * resolution;
                if (numerator < denominator) continue;
                const uint64_t ratio = numerator / denominator;
                unsigned m = sheng_led_ilog2_u64(ratio);
                if (m > 7u) m = 7u;
                const uint64_t actual = (denominator * (1ull << m) + clks[c] - 1u) / clks[c];
                if (actual > period_ns) continue;
                const uint64_t err = period_ns - actual;
                if (err < best_err) {
                    best_err = err;
                    best_period = actual;
                    best_clk = c;
                    best_div = d;
                    best_m = m;
                    best_res_sel = r;
                }
            }
        }
    }
    if (best_err == UINT64_MAX) return -4;

    if (brightness > max_brightness) brightness = max_brightness;
    const uint64_t duty_ns = ((uint64_t)brightness * best_period) / max_brightness;
    const uint64_t max_val = (1ull << ress[best_res_sel]) - 1ull;
    uint64_t pwm_val = (duty_ns * clks[best_clk]) / (kNsecPerSec * kPreDivs[best_div] * (1ull << best_m));
    if (pwm_val > max_val) pwm_val = max_val;

    uint8_t size_clk = (uint8_t)best_clk;
    switch (subtype) {
    case SHENG_LED_SUBTYPE_LPG:
        size_clk |= 0x30u;   // GENMASK(5, 4)
        break;
    case SHENG_LED_SUBTYPE_PWM:
        size_clk |= (uint8_t)((best_res_sel & 1u) << 2);
        break;
    case SHENG_LED_SUBTYPE_HI_RES_PWM:
        size_clk |= (uint8_t)((best_res_sel & 7u) << 4);
        break;
    case SHENG_LED_SUBTYPE_LPG_LITE:
    default:
        size_clk |= 0x10u;   // BIT(4)
        break;
    }

    out->size_clk = size_clk;
    out->prediv_clk = (uint8_t)(((best_div & 3u) << 5) | (best_m & 7u));
    out->pwm_value = (uint16_t)pwm_val;
    out->actual_period_ns = best_period;
    return 0;
}

static inline int sheng_led_read_green_enabled(volatile uint32_t *obs, const struct br_arbiter *a,
                                               const struct sheng_led_hw *hw, bool *enabled_out)
{
    if (!hw || !hw->verified || !enabled_out) return -1;
    uint8_t en = 0;
    const int rc = br_read8(obs, a, hw->triled_apid, SHENG_LED_REG_TRILED_EN_CTL, &en);
    if (rc != 0) return rc;
    *enabled_out = (en & SHENG_LED_TRILED_GREEN_MASK) != 0u;
    return 0;
}

// Applies the green privacy LED state over SPMI. Refuses all writes if !hw->verified.
static inline int sheng_led_apply(volatile uint32_t *obs, volatile uint32_t *chn, const struct br_arbiter *a,
                                  const struct sheng_led_hw *hw, uint32_t brightness)
{
    if (!hw || !hw->verified) return -1;
    if (brightness > SHENG_LED_MAX_BRIGHTNESS) brightness = SHENG_LED_MAX_BRIGHTNESS;

    uint8_t type_cfg = 0;
    uint8_t tri_en = 0;
    int rc = 0;

    if (brightness == 0u) {
        // Turn off TRILED green sink first (preserve red/blue bits), then disable LPG channel.
        if ((rc = br_read8(obs, a, hw->triled_apid, SHENG_LED_REG_TRILED_EN_CTL, &tri_en)) != 0) return 10 + rc;
        if ((rc = br_write8(chn, hw->triled_apid, SHENG_LED_REG_TRILED_EN_CTL,
                            (uint8_t)(tri_en & (uint8_t)~SHENG_LED_TRILED_GREEN_MASK))) != 0) return 20 + rc;
        if ((rc = br_read8(obs, a, hw->lpg_apid, SHENG_LED_REG_PWM_TYPE_CFG, &type_cfg)) != 0) return 30 + rc;
        if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_TYPE_CFG,
                            (uint8_t)(type_cfg | SHENG_LED_GLITCH_REMOVAL))) != 0) return 40 + rc;
        if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_ENABLE_CTL, SHENG_LED_ENABLE_OFF)) != 0) return 50 + rc;
        if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_SYNC, SHENG_LED_SYNC_PWM)) != 0) return 60 + rc;
        if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_TYPE_CFG,
                            (uint8_t)(type_cfg & (uint8_t)~SHENG_LED_GLITCH_REMOVAL))) != 0) return 70 + rc;
        return 0;
    }

    struct sheng_led_pwm_cfg cfg;
    if (sheng_led_calc_pwm(hw->lpg_subtype, SHENG_LED_PERIOD_NS, brightness, SHENG_LED_MAX_BRIGHTNESS, &cfg) != 0) {
        return -2;
    }
    const uint8_t lo = (uint8_t)(cfg.pwm_value & 0xffu);
    const uint8_t hi = (uint8_t)(cfg.pwm_value >> 8);

    if ((rc = br_read8(obs, a, hw->lpg_apid, SHENG_LED_REG_PWM_TYPE_CFG, &type_cfg)) != 0) return 100 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_TYPE_CFG,
                        (uint8_t)(type_cfg | SHENG_LED_GLITCH_REMOVAL))) != 0) return 110 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_SIZE_CLK, cfg.size_clk)) != 0) return 120 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PREDIV_CLK, cfg.prediv_clk)) != 0) return 130 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_VALUE_LO, lo)) != 0) return 140 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_VALUE_HI, hi)) != 0) return 150 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_ENABLE_CTL, SHENG_LED_ENABLE_ON)) != 0) return 160 + rc;
    // LPG hardware bug workaround (mainline leds-qcom-lpg.c lpg_apply_control): rewrite PWM value after enabling PWM.
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_VALUE_LO, lo)) != 0) return 170 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_VALUE_HI, hi)) != 0) return 180 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_SYNC, SHENG_LED_SYNC_PWM)) != 0) return 190 + rc;
    if ((rc = br_write8(chn, hw->lpg_apid, SHENG_LED_REG_PWM_TYPE_CFG,
                        (uint8_t)(type_cfg & (uint8_t)~SHENG_LED_GLITCH_REMOVAL))) != 0) return 200 + rc;
    if ((rc = br_read8(obs, a, hw->triled_apid, SHENG_LED_REG_TRILED_EN_CTL, &tri_en)) != 0) return 210 + rc;
    if ((rc = br_write8(chn, hw->triled_apid, SHENG_LED_REG_TRILED_EN_CTL,
                        (uint8_t)(tri_en | SHENG_LED_TRILED_GREEN_MASK))) != 0) return 220 + rc;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif
