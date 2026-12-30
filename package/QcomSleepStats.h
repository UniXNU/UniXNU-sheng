/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read-only Qualcomm SM8550 RPMh/AOSS/CXSD/DDR & SMEM subsystem sleep stats + APPS RSC TCS inspector.
 * Addresses and record layouts follow mainline Linux v6.12 drivers/soc/qcom/qcom_stats.c,
 * drivers/soc/qcom/rpmh-rsc.c, and arch/arm64/boot/dts/qcom/sm8550.dtsi:
 *   - RPMh SoC stats SRAM: 0x0c3f0000 (size 0x400), 3 x 32-byte records at offset 0x48 (AOSD, CXSD, DDR)
 *   - SMEM subsystem stats: 0x81d00000 (size 0x200000), parsed via QcomSmem.h
 *   - APPS RSC DRV 2: 0x17a20000 (size 0x10000), TCS base +0xd00, 3 ACTIVE + 2 SLEEP + 2 WAKE TCSes */
#ifndef QCOM_SLEEP_STATS_H
#define QCOM_SLEEP_STATS_H

#include <stddef.h>
#include <stdint.h>
#include "QcomSmem.h"
#include "QcomRpmh.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_RPMH_STATS_PHYS      0x0c3f0000ULL
#define QCOM_RPMH_STATS_MAP_SIZE  0x1000u
#define QCOM_RPMH_STATS_OFFSET    0x48u
#define QCOM_RPMH_STATS_RECORDS   3u

#define QCOM_SMEM_PHYS_ADDR       0x81d00000ULL
#define QCOM_SMEM_MAP_SIZE        0x200000u

#define QCOM_APPS_RSC_DRV2_PHYS   0x17a20000ULL
#define QCOM_APPS_RSC_MAP_SIZE    0x10000u
#define QCOM_APPS_RSC_TCS_OFFSET  0xd00u
#define QCOM_APPS_RSC_TCS_COUNT   7u  /* 0..2 ACTIVE, 3..4 SLEEP, 5..6 WAKE */

#define QCOM_CMD_DB_PHYS_ADDR     0x81c60000ULL
#define QCOM_CMD_DB_MAP_SIZE      0x20000u

#define QCOM_PDC_PHYS_ADDR        0x0b220000ULL
#define QCOM_PDC_MAP_SIZE         0x2000u
#define QCOM_PDC_VERSION_OFF      0x1000u
#define QCOM_PDC_IRQ_CFG_OFF      0x0110u
#define QCOM_PDC_PIN_POWER        1u    /* SPMI periph_irq -> SPI 481 */
#define QCOM_PDC_PIN_LID          120u  /* TLMM GPIO 171 -> SPI 635 */

/* Raw 32-byte record shared by RPMh SRAM (AOSD/CXSD/DDR) and SMEM subsystem items. */
typedef struct {
    uint32_t stat_type;
    uint32_t count;
    uint64_t last_entered_at;
    uint64_t last_exited_at;
    uint64_t accumulated;
} QcomSleepStatRecord;

typedef struct {
    const char *name;
    uint16_t host;
    uint16_t remote;
    uint16_t item;
} QcomSubsysStatDesc;

#define QCOM_SUBSYS_STAT_COUNT 8u

static inline const QcomSubsysStatDesc *qcom_subsys_stat_table(void)
{
    static const QcomSubsysStatDesc kTable[QCOM_SUBSYS_STAT_COUNT] = {
        {"apss",     QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, 631u},
        {"adsp",     QCOM_SMEM_HOST_APPS,   2u,                    606u},
        {"adsp_isl", QCOM_SMEM_HOST_APPS,   2u,                    613u},
        {"cdsp",     QCOM_SMEM_HOST_APPS,   5u,                    607u},
        {"gpu",      QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, 609u},
        {"disp",     QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, 610u},
        {"mpss",     QCOM_SMEM_HOST_APPS,   1u,                    605u},
        {"wpss",     QCOM_SMEM_HOST_APPS,   13u,                   605u},
    };
    return kTable;
}

static inline void qcom_sleep_stat_tag(uint32_t stat_type, char out[5])
{
    unsigned w = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        const uint8_t c = (uint8_t)((stat_type >> (i * 8u)) & 0xffu);
        if (c >= 0x21u && c <= 0x7eu) out[w++] = (char)c;
    }
    if (w == 0u) {
        out[0] = '?';
        w = 1u;
    }
    out[w] = '\0';
}

static inline uint64_t qcom_sleep_stat_effective_ticks(const QcomSleepStatRecord *r, uint64_t now_ticks)
{
    if (!r) return 0u;
    uint64_t acc = r->accumulated;
    if (r->last_entered_at > r->last_exited_at && now_ticks >= r->last_entered_at) {
        acc += (now_ticks - r->last_entered_at);
    }
    return acc;
}

static inline uint64_t qcom_sleep_stat_ticks_to_ms(uint64_t ticks, uint64_t freq_hz)
{
    if (!freq_hz) return 0u;
    const uint64_t ticks_per_ms = freq_hz / 1000u;
    return ticks_per_ms ? (ticks / ticks_per_ms) : 0u;
}

static inline void qcom_sleep_stat_read_mmio(const volatile uint8_t *base, uint32_t offset, QcomSleepStatRecord *out)
{
    const volatile uint32_t *w = (const volatile uint32_t *)(base + offset);
    out->stat_type = w[0];
    out->count = w[1];
    out->last_entered_at = (uint64_t)w[2] | ((uint64_t)w[3] << 32);
    out->last_exited_at  = (uint64_t)w[4] | ((uint64_t)w[5] << 32);
    out->accumulated     = (uint64_t)w[6] | ((uint64_t)w[7] << 32);
}

static inline int qcom_sleep_stat_read_subsys(const QcomSmem *smem, const QcomSubsysStatDesc *desc,
                                              QcomSleepStatRecord *out)
{
    if (!smem || !smem->base || !desc || !out) return 0;
    QcomSmemPartition part;
    uint32_t off = 0, sz = 0;
    if (qcom_smem_partition(smem, desc->host, desc->remote, &part) == QcomSmemOk &&
        qcom_smem_find(smem, &part, desc->item, &off, &sz) == QcomSmemOk &&
        sz >= sizeof(QcomSleepStatRecord)) {
        qcom_sleep_stat_read_mmio(smem->base, off, out);
        return 1;
    }
    /* Fallback: some SoC firmwares store gpu/disp/apss in (APPS, APPS) or global partition. */
    if (desc->host == QCOM_SMEM_HOST_GLOBAL && desc->remote == QCOM_SMEM_HOST_GLOBAL) {
        if (qcom_smem_partition(smem, QCOM_SMEM_HOST_APPS, QCOM_SMEM_HOST_APPS, &part) == QcomSmemOk &&
            qcom_smem_find(smem, &part, desc->item, &off, &sz) == QcomSmemOk &&
            sz >= sizeof(QcomSleepStatRecord)) {
            qcom_sleep_stat_read_mmio(smem->base, off, out);
            return 1;
        }
    }
    return 0;
}

typedef struct {
    uint32_t control;
    uint32_t status;
    uint32_t cmd_enable;
    uint32_t cmd_msgid[QCOM_RPMH_MAX_TCS_CMDS];
    uint32_t cmd_addr[QCOM_RPMH_MAX_TCS_CMDS];
    uint32_t cmd_data[QCOM_RPMH_MAX_TCS_CMDS];
} QcomRscTcsSnapshot;

typedef struct {
    uint32_t drv_id;
    uint32_t solver_cfg;
    uint32_t prnt_chld_cfg;
    QcomRscTcsSnapshot tcs[QCOM_APPS_RSC_TCS_COUNT];
} QcomAppsRscSnapshot;

static inline void qcom_apps_rsc_read_snapshot(const volatile uint8_t *rsc_base, QcomAppsRscSnapshot *out)
{
    if (!rsc_base || !out) return;
    const volatile uint32_t *r = (const volatile uint32_t *)rsc_base;
    out->drv_id = r[0];
    out->solver_cfg = r[0x04u / 4u];
    out->prnt_chld_cfg = r[0x0cu / 4u];
    const QcomRscLayout l = qcom_rsc_layout(out->drv_id);
    const volatile uint8_t *tbase = rsc_base + QCOM_APPS_RSC_TCS_OFFSET;
    for (unsigned t = 0; t < QCOM_APPS_RSC_TCS_COUNT; ++t) {
        const uint32_t base = l.tcs_stride * t;
        out->tcs[t].control    = *(const volatile uint32_t *)(tbase + base + l.control);
        out->tcs[t].status     = *(const volatile uint32_t *)(tbase + base + l.control + 4u);
        out->tcs[t].cmd_enable = *(const volatile uint32_t *)(tbase + base + l.cmd_enable);
        for (unsigned c = 0; c < QCOM_RPMH_MAX_TCS_CMDS; ++c) {
            const uint32_t coff = base + l.cmd_stride * c;
            out->tcs[t].cmd_msgid[c] = *(const volatile uint32_t *)(tbase + coff + l.cmd_msgid);
            out->tcs[t].cmd_addr[c]  = *(const volatile uint32_t *)(tbase + coff + l.cmd_addr);
            out->tcs[t].cmd_data[c]  = *(const volatile uint32_t *)(tbase + coff + l.cmd_data);
        }
    }
}

static inline uint16_t qcom_cmd_db_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t qcom_cmd_db_le32(const uint8_t *p)
{
    return (uint32_t)qcom_cmd_db_le16(p) | ((uint32_t)qcom_cmd_db_le16(p + 2) << 16);
}

/* Reverse-lookup a cmd-db resource name by RPMh address (exact match first, then VRM base addr & ~0xfu).
 * Writes up to 8 chars (+ NUL) into out[12]; for VRM sub-offsets writes "+4"/"+8" suffix. Returns 1 if found. */
static inline int qcom_cmd_db_name_for_addr(const uint8_t *db, size_t bytes, uint32_t addr, char out[12])
{
    if (!db || !out || !addr || bytes < 144u || qcom_cmd_db_le32(db + 4u) != QCOM_CMD_DB_MAGIC) return 0;
    const uint32_t vrm_base = addr & ~0xfu;
    const uint8_t *vrm_match = NULL;
    for (unsigned s = 0; s < 8u; ++s) {
        const uint8_t *slave = db + 8u + 16u * s;
        if (!qcom_cmd_db_le16(slave)) break;
        const size_t heads = 144u + qcom_cmd_db_le16(slave + 2u);
        const size_t count = qcom_cmd_db_le16(slave + 6u);
        if (heads > bytes || count * 24u > bytes - heads) return 0;
        for (size_t e = 0; e < count; ++e) {
            const uint8_t *entry = db + heads + 24u * e;
            const uint32_t eaddr = qcom_cmd_db_le32(entry + 16u);
            if (eaddr == addr) {
                unsigned n = 0;
                while (n < 8u && entry[n] >= 0x20u && entry[n] <= 0x7eu) { out[n] = (char)entry[n]; ++n; }
                out[n] = '\0';
                return n > 0u;
            }
            if (!vrm_match && eaddr == vrm_base) vrm_match = entry;
        }
    }
    if (vrm_match) {
        unsigned n = 0;
        while (n < 8u && vrm_match[n] >= 0x20u && vrm_match[n] <= 0x7eu) { out[n] = (char)vrm_match[n]; ++n; }
        const uint32_t sub = addr & 0xfu;
        if (n > 0u && n + 2u < 12u) {
            static const char kHex[] = "0123456789abcdef";
            out[n++] = '+';
            out[n++] = kHex[sub];
        }
        out[n] = '\0';
        return n > 0u;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif
