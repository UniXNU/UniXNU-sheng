/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PMK8550 SPMI ADC5_GEN3 board thermistor reader for the sheng board (SM8550).
 *
 * Hardware layout (from SM8550 / sheng device tree & PMK8550 ADC5_GEN3 register map):
 *   - SPMI PMIC Arbiter v7: core 0xc400000, cnfg 0xc42d000, obsrvr 0xc440000, chnls 0xc500000, EE 0.
 *   - First ADC5_GEN3 SDAM peripheral: SID 0, base 0x9000 (PPID 0x090, PERPH_TYPE 0x04 == 0x2e).
 *     Channel 0 of SDAM 0 is reserved for immediate on-demand conversions.
 *   - Board 100k pull-up ratiometric NTC thermistors (NTCG104EF104, hw_settle = 200 us, decimation = 85):
 *       quiet_therm    : SID 1, ch 0x44 (pm8550_quiet_therm)
 *       cpu_therm      : SID 1, ch 0x46 (pm8550_msm_therm)
 *       wifi_therm     : SID 1, ch 0x4d (pm8550_wifi_therm)
 *       charger_therm0 : SID 7, ch 0x49 (pm8550b_charger_therm)
 *       usb_therm      : SID 7, ch 0x47 (pm8550b_usb_therm)
 *
 * Pure freestanding C11/C++17 header: no floating point, no heap allocation, fail-closed on APID
 * ownership (EE 0 required) and peripheral type checks. Lookup table lives in __DATA_CONST,__const
 * in kernel builds so __PRELINK_TEXT stays compact. */
#ifndef SHENG_ADC5_GEN3_H
#define SHENG_ADC5_GEN3_H

#include <stdint.h>
#include "BootResetCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__) && defined(KERNEL)
#define SHENG_ADC5_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_ADC5_RO_CONST
#endif

enum {
    SHENG_ADC5_PPID               = 0x090u, /* PMK8550 SID 0, SDAM 0x9000 (adc@9000) */
    SHENG_ADC5_REG_PERPH_TYPE     = 0x04u,
    SHENG_ADC5_PERPH_TYPE_SDAM    = 0x2eu,

    /* ADC5_GEN3 SDAM register offsets (qcom-spmi-adc5-gen3.c). */
    SHENG_ADC5_REG_HS             = 0x45u,
    SHENG_ADC5_HS_BUSY            = 0x80u,
    SHENG_ADC5_HS_READY           = 0x01u,

    SHENG_ADC5_REG_STATUS1        = 0x46u,
    SHENG_ADC5_STATUS1_CONV_FAULT = 0x80u,
    SHENG_ADC5_STATUS1_EOC        = 0x01u,

    SHENG_ADC5_REG_EOC_STS        = 0x4au,
    SHENG_ADC5_EOC_CHAN_0         = 0x01u,
    SHENG_ADC5_REG_EOC_CLR        = 0x4bu,

    SHENG_ADC5_REG_CONV_ERR_CLR   = 0x4eu,
    SHENG_ADC5_CONV_ERR_CLR_REQ   = 0x01u,

    SHENG_ADC5_REG_SID            = 0x4fu,
    SHENG_ADC5_SID_MASK           = 0x0fu,
    SHENG_ADC5_REG_PERPH_CH       = 0x50u,
    SHENG_ADC5_CHAN_CONV_REQ      = 0x80u,
    SHENG_ADC5_REG_TIMER_SEL      = 0x51u,
    SHENG_ADC5_TIME_IMMEDIATE     = 0x01u,
    SHENG_ADC5_REG_DIG_PARAM      = 0x52u,
    SHENG_ADC5_DIG_CAL_MASK       = 0x30u,
    SHENG_ADC5_DIG_CAL_RATIOMETRIC = 0x10u, /* ADC5_RATIOMETRIC_CAL (1) << 4 */
    SHENG_ADC5_DIG_DEC_MASK       = 0x0cu,
    SHENG_ADC5_DIG_DEC_85         = 0x00u, /* VADC_DEF_DECIMATION (0) << 2 */
    SHENG_ADC5_REG_FAST_AVG       = 0x53u,
    SHENG_ADC5_FAST_AVG_EN        = 0x80u,
    SHENG_ADC5_FAST_AVG_MASK      = 0x07u,
    SHENG_ADC5_REG_CH_SEL_CTL     = 0x54u,
    SHENG_ADC5_REG_DELAY_CTL      = 0x55u,
    SHENG_ADC5_DELAY_MASK         = 0x0fu,
    SHENG_ADC5_DELAY_200US        = 0x02u, /* hw_settle_1[2] == 200 us */

    SHENG_ADC5_REG_CH0_DATA0      = 0x5cu,
    SHENG_ADC5_REG_CH0_DATA1      = 0x5du,
    SHENG_ADC5_REG_CONV_REQ       = 0xe5u,
    SHENG_ADC5_CONV_REQ_REQ       = 0x01u,

    /* Scaling constants (qcom-vadc-common.h: SCALE_HW_CALIB_THERM_100K_PU_PM7). */
    SHENG_ADC5_USR_DATA_CHECK     = 0x8000u,
    SHENG_ADC5_RATIO_MAX_ADC7     = 16384u, /* BIT(14) */
    SHENG_ADC5_R_PU_100K          = 100000u,

    /* Bounded poll limits. */
    SHENG_ADC5_HS_RETRIES         = 150u,
    SHENG_ADC5_HS_DELAY_US        = 100u,
    SHENG_ADC5_EOC_RETRIES        = 60u,
    SHENG_ADC5_EOC_DELAY_US       = 200u,

    /* Valid board thermistor range in millidegrees C (-30 C .. 110 C). */
    SHENG_ADC5_TEMP_MIN_MC        = -30000,
    SHENG_ADC5_TEMP_MAX_MC        = 110000,

    /* Board thermistor channels from sheng device tree (adc@9000). */
    SHENG_ADC5_QUIET_SID          = 1u,
    SHENG_ADC5_QUIET_CH           = 0x44u,
    SHENG_ADC5_CPU_SID            = 1u,
    SHENG_ADC5_CPU_CH             = 0x46u,
    SHENG_ADC5_WIFI_SID           = 1u,
    SHENG_ADC5_WIFI_CH            = 0x4du,
    SHENG_ADC5_CHG0_SID           = 7u,
    SHENG_ADC5_CHG0_CH            = 0x49u,
    SHENG_ADC5_USB_SID            = 7u,
    SHENG_ADC5_USB_CH             = 0x47u,

    /* Board thermistor validity bitmask. */
    SHENG_ADC5_BIT_QUIET          = 1u << 0,
    SHENG_ADC5_BIT_CPU            = 1u << 1,
    SHENG_ADC5_BIT_WIFI           = 1u << 2,
    SHENG_ADC5_BIT_CHG0           = 1u << 3,
    SHENG_ADC5_BIT_USB            = 1u << 4,
    SHENG_ADC5_MASK_VIRTUAL       = SHENG_ADC5_BIT_QUIET | SHENG_ADC5_BIT_CPU |
                                    SHENG_ADC5_BIT_WIFI | SHENG_ADC5_BIT_CHG0
};

typedef void (*sheng_adc5_delay_us_fn)(void *ctx, uint32_t us);

struct sheng_adc5_found {
    uint32_t version;
    uint32_t apids;
    int apid;
    int owner;
};

struct sheng_adc5_dev {
    /* obs_ch points directly to this EE's observer slot (obs_base + 0x8000*ee + 0x20*apid).
     * wr_ch points directly to this APID's write channel (chn_base + 0x1000*apid). */
    volatile uint32_t *obs_ch;
    volatile uint32_t *wr_ch;
    int apid;
    int owner;
    uint8_t ready;
    uint8_t perph_type;
};

struct sheng_adc5_board_therms {
    int32_t quiet_mc;
    int32_t cpu_mc;
    int32_t wifi_mc;
    int32_t charger0_mc;
    int32_t usb_mc;
    uint32_t valid_mask;
    uint32_t faults;
};

struct sheng_adc5_map_pt {
    int32_t r_ohm;
    int32_t temp_mc;
};

/* Resistance-to-temperature LUT for 100k pull-up NTCG104EF104 (qcom-vadc-common.c adcmap7_100k). */
static const struct sheng_adc5_map_pt kShengAdcmap7_100k[168] SHENG_ADC5_RO_CONST = {
    { 4250657, -40960 }, { 3962085, -39936 }, { 3694875, -38912 }, { 3447322, -37888 },
    { 3217867, -36864 }, { 3005082, -35840 }, { 2807660, -34816 }, { 2624405, -33792 },
    { 2454218, -32768 }, { 2296094, -31744 }, { 2149108, -30720 }, { 2012414, -29696 },
    { 1885232, -28672 }, { 1766846, -27648 }, { 1656598, -26624 }, { 1553884, -25600 },
    { 1458147, -24576 }, { 1368873, -23552 }, { 1285590, -22528 }, { 1207863, -21504 },
    { 1135290, -20480 }, { 1067501, -19456 }, { 1004155, -18432 }, {  944935, -17408 },
    {  889550, -16384 }, {  837731, -15360 }, {  789229, -14336 }, {  743813, -13312 },
    {  701271, -12288 }, {  661405, -11264 }, {  624032, -10240 }, {  588982,  -9216 },
    {  556100,  -8192 }, {  525239,  -7168 }, {  496264,  -6144 }, {  469050,  -5120 },
    {  443480,  -4096 }, {  419448,  -3072 }, {  396851,  -2048 }, {  375597,  -1024 },
    {  355598,      0 }, {  336775,   1024 }, {  319052,   2048 }, {  302359,   3072 },
    {  286630,   4096 }, {  271806,   5120 }, {  257829,   6144 }, {  244646,   7168 },
    {  232209,   8192 }, {  220471,   9216 }, {  209390,  10240 }, {  198926,  11264 },
    {  189040,  12288 }, {  179698,  13312 }, {  170868,  14336 }, {  162519,  15360 },
    {  154622,  16384 }, {  147150,  17408 }, {  140079,  18432 }, {  133385,  19456 },
    {  127046,  20480 }, {  121042,  21504 }, {  115352,  22528 }, {  109960,  23552 },
    {  104848,  24576 }, {  100000,  25600 }, {   95402,  26624 }, {   91038,  27648 },
    {   86897,  28672 }, {   82965,  29696 }, {   79232,  30720 }, {   75686,  31744 },
    {   72316,  32768 }, {   69114,  33792 }, {   66070,  34816 }, {   63176,  35840 },
    {   60423,  36864 }, {   57804,  37888 }, {   55312,  38912 }, {   52940,  39936 },
    {   50681,  40960 }, {   48531,  41984 }, {   46482,  43008 }, {   44530,  44032 },
    {   42670,  45056 }, {   40897,  46080 }, {   39207,  47104 }, {   37595,  48128 },
    {   36057,  49152 }, {   34590,  50176 }, {   33190,  51200 }, {   31853,  52224 },
    {   30577,  53248 }, {   29358,  54272 }, {   28194,  55296 }, {   27082,  56320 },
    {   26020,  57344 }, {   25004,  58368 }, {   24033,  59392 }, {   23104,  60416 },
    {   22216,  61440 }, {   21367,  62464 }, {   20554,  63488 }, {   19776,  64512 },
    {   19031,  65536 }, {   18318,  66560 }, {   17636,  67584 }, {   16982,  68608 },
    {   16355,  69632 }, {   15755,  70656 }, {   15180,  71680 }, {   14628,  72704 },
    {   14099,  73728 }, {   13592,  74752 }, {   13106,  75776 }, {   12640,  76800 },
    {   12192,  77824 }, {   11762,  78848 }, {   11350,  79872 }, {   10954,  80896 },
    {   10574,  81920 }, {   10209,  82944 }, {    9858,  83968 }, {    9521,  84992 },
    {    9197,  86016 }, {    8886,  87040 }, {    8587,  88064 }, {    8299,  89088 },
    {    8023,  90112 }, {    7757,  91136 }, {    7501,  92160 }, {    7254,  93184 },
    {    7017,  94208 }, {    6789,  95232 }, {    6570,  96256 }, {    6358,  97280 },
    {    6155,  98304 }, {    5959,  99328 }, {    5770, 100352 }, {    5588, 101376 },
    {    5412, 102400 }, {    5243, 103424 }, {    5080, 104448 }, {    4923, 105472 },
    {    4771, 106496 }, {    4625, 107520 }, {    4484, 108544 }, {    4348, 109568 },
    {    4217, 110592 }, {    4090, 111616 }, {    3968, 112640 }, {    3850, 113664 },
    {    3736, 114688 }, {    3626, 115712 }, {    3519, 116736 }, {    3417, 117760 },
    {    3317, 118784 }, {    3221, 119808 }, {    3129, 120832 }, {    3039, 121856 },
    {    2952, 122880 }, {    2868, 123904 }, {    2787, 124928 }, {    2709, 125952 },
    {    2633, 126976 }, {    2560, 128000 }, {    2489, 129024 }, {    2420, 130048 }
};

/* Locate PMK8550 ADC5_GEN3 SDAM 0 (PPID 0x090) in SPMI PMIC Arbiter v7.
 * Returns 0 on success (APID found and owned by a->ee); non-zero fail-closed otherwise:
 *   1 = unsupported arbiter version, 2 = invalid APID count, 3 = PPID not mapped, 4 = wrong EE owner. */
static inline int sheng_adc5_find(const struct br_arbiter *a, struct sheng_adc5_found *f)
{
    if (!a || !a->core || !a->cnfg || !f) return 1;
    f->version = a->core[0];
    f->apids = a->core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
    f->apid = -1;
    f->owner = -1;
    if (f->version < BR_VERSION_V7_MIN || f->version >= BR_VERSION_V8_MIN) return 1;
    if (!f->apids || f->apids > 1024u) return 2;
    for (uint32_t i = 0; i < f->apids; ++i) {
        const uint32_t map = a->core[(BR_APID_MAP + 4u * i) / 4u];
        if (!map || ((map >> 8) & 0xfffu) != SHENG_ADC5_PPID) continue;
        const int owner = (int)(a->cnfg[(BR_CNFG_OWNER + 4u * i) / 4u] & 7u);
        if (f->apid < 0 || owner == (int)a->ee) {
            f->apid = (int)i;
            f->owner = owner;
        }
    }
    if (f->apid < 0) return 3;
    if (f->owner != (int)a->ee) return 4;
    return 0;
}

static inline int sheng_adc5_reg_read8(const struct sheng_adc5_dev *dev, uint8_t reg, uint8_t *val)
{
    if (!dev || !dev->obs_ch || !val) return -22;
    dev->obs_ch[BR_CMD / 4] = br_cmd(BR_OP_EXT_READL, reg, 0);
    const int rc = br_wait(dev->obs_ch);
    if (rc) return -rc;
    *val = (uint8_t)dev->obs_ch[BR_RDATA0 / 4];
    return 0;
}

static inline int sheng_adc5_reg_write8(const struct sheng_adc5_dev *dev, uint8_t reg, uint8_t val)
{
    if (!dev || !dev->wr_ch) return -22;
    dev->wr_ch[BR_WDATA0 / 4] = val;
    dev->wr_ch[BR_CMD / 4] = br_cmd(BR_OP_EXT_WRITEL, reg, 0);
    const int rc = br_wait(dev->wr_ch);
    return rc ? -rc : 0;
}

/* Read-only hardware identity check before any writes: verifies SDAM PERPH_TYPE == 0x2e. */
static inline int sheng_adc5_probe(struct sheng_adc5_dev *dev)
{
    if (!dev || !dev->obs_ch || !dev->wr_ch || dev->apid < 0) return -22;
    uint8_t ptype = 0, hs = 0;
    int rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_PERPH_TYPE, &ptype);
    if (rc) return rc;
    dev->perph_type = ptype;
    if (ptype != SHENG_ADC5_PERPH_TYPE_SDAM) return -19;
    rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_HS, &hs);
    if (rc) return rc;
    dev->ready = 1u;
    return 0;
}

/* Scale raw 14-bit ratiometric ADC7 code via SCALE_HW_CALIB_THERM_100K_PU_PM7 (adcmap7_100k). */
static inline int sheng_adc5_code_to_temp_mc(uint16_t adc_code, int32_t *temp_mc_out)
{
    if (!temp_mc_out) return -22;
    if (adc_code == SHENG_ADC5_USR_DATA_CHECK || adc_code >= SHENG_ADC5_RATIO_MAX_ADC7) return -22;
    const int64_t denom = (int64_t)SHENG_ADC5_RATIO_MAX_ADC7 - (int64_t)adc_code;
    const int64_t resistance = ((int64_t)adc_code * (int64_t)SHENG_ADC5_R_PU_100K) / denom;
    const unsigned count = (unsigned)(sizeof(kShengAdcmap7_100k) / sizeof(kShengAdcmap7_100k[0]));
    unsigned i = 0;
    while (i < count && (int64_t)kShengAdcmap7_100k[i].r_ohm > resistance) ++i;
    if (i == 0u) {
        *temp_mc_out = kShengAdcmap7_100k[0].temp_mc;
    } else if (i >= count) {
        *temp_mc_out = kShengAdcmap7_100k[count - 1u].temp_mc;
    } else {
        const int64_t x0 = kShengAdcmap7_100k[i - 1u].r_ohm;
        const int64_t y0 = kShengAdcmap7_100k[i - 1u].temp_mc;
        const int64_t x1 = kShengAdcmap7_100k[i].r_ohm;
        const int64_t y1 = kShengAdcmap7_100k[i].temp_mc;
        if (x1 == x0) {
            *temp_mc_out = (int32_t)y0;
        } else {
            *temp_mc_out = (int32_t)(y0 + ((resistance - x0) * (y1 - y0)) / (x1 - x0));
        }
    }
    return 0;
}

/* Wait for PBS handshake ready (HS == 0x01 && CONV_REQ == 0). */
static inline int sheng_adc5_wait_hs(const struct sheng_adc5_dev *dev, sheng_adc5_delay_us_fn delay_us, void *delay_ctx)
{
    uint8_t hs = 0, req = 1u;
    for (unsigned n = 0; n < SHENG_ADC5_HS_RETRIES; ++n) {
        int rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_HS, &hs);
        if (rc) return rc;
        if (hs == SHENG_ADC5_HS_READY) {
            rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_CONV_REQ, &req);
            if (rc) return rc;
            if (req == 0u) return 0;
        }
        if (delay_us) delay_us(delay_ctx, SHENG_ADC5_HS_DELAY_US);
    }
    return -60; /* ETIMEDOUT */
}

/* Clear status bit (EOC_CLR or CONV_ERR_CLR) via PBS status-clear doorbell (PERPH_CH = 0, CONV_REQ = 1). */
static inline int sheng_adc5_clear_status(const struct sheng_adc5_dev *dev, uint8_t clr_reg, uint8_t clr_val)
{
    int rc = sheng_adc5_reg_write8(dev, clr_reg, clr_val);
    if (rc) return rc;
    rc = sheng_adc5_reg_write8(dev, SHENG_ADC5_REG_PERPH_CH, 0u);
    if (rc) return rc;
    return sheng_adc5_reg_write8(dev, SHENG_ADC5_REG_CONV_REQ, SHENG_ADC5_CONV_REQ_REQ);
}

/* Perform one immediate ratiometric 100k-PU conversion on SDAM 0 channel 0. */
static inline int sheng_adc5_convert_ratiometric_100k(
    const struct sheng_adc5_dev *dev,
    uint8_t sid,
    uint8_t chan,
    sheng_adc5_delay_us_fn delay_us,
    void *delay_ctx,
    uint16_t *code_out)
{
    if (!dev || !dev->ready || !code_out) return -22;
    int rc = sheng_adc5_wait_hs(dev, delay_us, delay_ctx);
    if (rc) return rc;

    uint8_t buf[7];
    for (uint8_t i = 0; i < 7u; ++i) {
        rc = sheng_adc5_reg_read8(dev, (uint8_t)(SHENG_ADC5_REG_SID + i), &buf[i]);
        if (rc) return rc;
    }

    buf[0] = (uint8_t)(sid & SHENG_ADC5_SID_MASK);
    buf[1] = (uint8_t)(SHENG_ADC5_CHAN_CONV_REQ | 0u); /* channel 0 immediate conversion */
    buf[2] = SHENG_ADC5_TIME_IMMEDIATE;
    buf[3] = (uint8_t)((buf[3] & (uint8_t)~(SHENG_ADC5_DIG_CAL_MASK | SHENG_ADC5_DIG_DEC_MASK)) |
                       SHENG_ADC5_DIG_CAL_RATIOMETRIC | SHENG_ADC5_DIG_DEC_85);
    buf[4] = (uint8_t)((buf[4] & (uint8_t)~SHENG_ADC5_FAST_AVG_MASK) | SHENG_ADC5_FAST_AVG_EN);
    buf[5] = chan;
    buf[6] = (uint8_t)((buf[6] & (uint8_t)~SHENG_ADC5_DELAY_MASK) | SHENG_ADC5_DELAY_200US);

    for (uint8_t i = 0; i < 7u; ++i) {
        rc = sheng_adc5_reg_write8(dev, (uint8_t)(SHENG_ADC5_REG_SID + i), buf[i]);
        if (rc) return rc;
    }
    rc = sheng_adc5_reg_write8(dev, SHENG_ADC5_REG_CONV_REQ, SHENG_ADC5_CONV_REQ_REQ);
    if (rc) return rc;

    uint8_t eoc = 0, st1 = 0;
    int done = 0;
    for (unsigned n = 0; n < SHENG_ADC5_EOC_RETRIES; ++n) {
        rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_EOC_STS, &eoc);
        if (rc) return rc;
        if (eoc & SHENG_ADC5_EOC_CHAN_0) {
            done = 1;
            break;
        }
        rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_STATUS1, &st1);
        if (rc) return rc;
        if (st1 & SHENG_ADC5_STATUS1_CONV_FAULT) {
            (void)sheng_adc5_clear_status(dev, SHENG_ADC5_REG_CONV_ERR_CLR, SHENG_ADC5_CONV_ERR_CLR_REQ);
            return -5; /* EIO */
        }
        if (delay_us) delay_us(delay_ctx, SHENG_ADC5_EOC_DELAY_US);
    }
    if (!done) return -60;

    uint8_t d0 = 0, d1 = 0;
    rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_CH0_DATA0, &d0);
    if (!rc) rc = sheng_adc5_reg_read8(dev, SHENG_ADC5_REG_CH0_DATA1, &d1);
    const int clr_rc = sheng_adc5_clear_status(dev, SHENG_ADC5_REG_EOC_CLR, SHENG_ADC5_EOC_CHAN_0);
    if (rc) return rc;
    if (clr_rc) return clr_rc;

    const uint16_t code = (uint16_t)(((uint16_t)d1 << 8) | d0);
    if (code == SHENG_ADC5_USR_DATA_CHECK || code >= SHENG_ADC5_RATIO_MAX_ADC7) return -22;
    *code_out = code;
    return 0;
}

static inline int sheng_adc5_read_therm_mc(
    const struct sheng_adc5_dev *dev,
    uint8_t sid,
    uint8_t chan,
    sheng_adc5_delay_us_fn delay_us,
    void *delay_ctx,
    int32_t *temp_mc_out)
{
    uint16_t code = 0;
    int rc = sheng_adc5_convert_ratiometric_100k(dev, sid, chan, delay_us, delay_ctx, &code);
    if (rc) return rc;
    int32_t mc = 0;
    rc = sheng_adc5_code_to_temp_mc(code, &mc);
    if (rc) return rc;
    if (mc < SHENG_ADC5_TEMP_MIN_MC || mc > SHENG_ADC5_TEMP_MAX_MC) return -34; /* ERANGE */
    *temp_mc_out = mc;
    return 0;
}

/* Sample the 5 sheng board thermistors (4 VIRTUAL-SENSOR inputs + usb_therm safety sensor). */
static inline void sheng_adc5_read_board_therms(
    const struct sheng_adc5_dev *dev,
    sheng_adc5_delay_us_fn delay_us,
    void *delay_ctx,
    struct sheng_adc5_board_therms *out)
{
    if (!out) return;
    out->quiet_mc = out->cpu_mc = out->wifi_mc = out->charger0_mc = out->usb_mc = 0;
    out->valid_mask = 0u;
    out->faults = 0u;
    if (!dev || !dev->ready) return;

    static const struct { uint8_t sid, ch; uint32_t bit; } kChans[5] SHENG_ADC5_RO_CONST = {
        { SHENG_ADC5_QUIET_SID, SHENG_ADC5_QUIET_CH, SHENG_ADC5_BIT_QUIET },
        { SHENG_ADC5_CPU_SID,   SHENG_ADC5_CPU_CH,   SHENG_ADC5_BIT_CPU   },
        { SHENG_ADC5_WIFI_SID,  SHENG_ADC5_WIFI_CH,  SHENG_ADC5_BIT_WIFI  },
        { SHENG_ADC5_CHG0_SID,  SHENG_ADC5_CHG0_CH,  SHENG_ADC5_BIT_CHG0  },
        { SHENG_ADC5_USB_SID,   SHENG_ADC5_USB_CH,   SHENG_ADC5_BIT_USB   },
    };
    int32_t *dst[5] = { &out->quiet_mc, &out->cpu_mc, &out->wifi_mc, &out->charger0_mc, &out->usb_mc };
    for (unsigned i = 0; i < 5u; ++i) {
        int32_t mc = 0;
        if (sheng_adc5_read_therm_mc(dev, kChans[i].sid, kChans[i].ch, delay_us, delay_ctx, &mc) == 0) {
            *dst[i] = mc;
            out->valid_mask |= kChans[i].bit;
        } else {
            out->faults++;
        }
    }
}

#ifdef __cplusplus
}
#endif
#endif
