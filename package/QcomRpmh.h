/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* RPMh for a remote processor's proxy votes: find a resource in the AOP command database (cmd-db) and turn a level into the index the
 * ARC resource takes, and describe the register writes of one active-only request in a TCS of the application processor's RSC, for
 * both register layouts (the RSC's major version 3 moved the TCS registers). Nothing here touches hardware: the owner applies the
 * writes and waits for the TCS done interrupt. */
#ifndef QCOM_RPMH_H
#define QCOM_RPMH_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_CMD_DB_MAGIC 0x0c0330dbu
#define QCOM_RPMH_MAX_LEVELS 16u
#define QCOM_RPMH_MAX_TCS_CMDS 16u
#define QCOM_APPS_RSC_TCS_OFFSET 0xd00u

/* BCM_TCS_CMD(commit, valid, vote_x, vote_y) per Linux include/soc/qcom/tcs.h */
#define QCOM_BCM_TCS_CMD(commit, valid, vx, vy) \
    (((uint32_t)(commit) ? (1u << 30) : 0u) | \
     ((uint32_t)(valid)  ? (1u << 29) : 0u) | \
     (((uint32_t)(vx) & 0x3fffu) << 14) | \
     ((uint32_t)(vy) & 0x3fffu))

typedef struct {
    uint32_t address;
    uint16_t levels[QCOM_RPMH_MAX_LEVELS];
    unsigned level_count;
    uint32_t bcm_unit;
    uint16_t bcm_width;
    uint8_t  bcm_vcd;
} QcomRpmhResource;

enum {QcomRpmhOk = 0, QcomRpmhNoDb = -1, QcomRpmhMissing = -2, QcomRpmhCorrupt = -3, QcomRpmhNoLevel = -4, QcomRpmhArgument = -5};

/* Looks name (up to 8 characters) up in a copy of the command database; levels are the ARC's voltage levels (aux data) when it has
 * them. */
int qcom_cmd_db_find(const uint8_t *db, size_t bytes, const char *name, QcomRpmhResource *out);
/* The ARC level index for a request of at least level (the highest index when level is above all of them; 0 turns the vote off). */
int qcom_rpmh_level_index(const QcomRpmhResource *r, uint32_t level, uint32_t *index);

typedef struct {uint32_t offset, value;} QcomRpmhWrite;

/* The register layout of an RSC DRV; offsets are relative to the TCS block (DRV base + tcs-offset). */
typedef struct {
    uint32_t tcs_stride, cmd_stride, irq_status, irq_clear, wait_for_cmpl, control, status, cmd_enable, cmd_msgid, cmd_addr, cmd_data;
} QcomRscLayout;

/* The layout for a DRV whose id register reads drv_id (major version in bits 23:16). */
QcomRscLayout qcom_rsc_layout(uint32_t drv_id);
/* The writes of an active request of count (<= 4) data commands in TCS tcs, in order, ending with the trigger. Returns the number of
 * writes, 0 on bad arguments. */
unsigned qcom_rpmh_active_request(const QcomRscLayout *l, unsigned tcs, const uint32_t *addresses, const uint32_t *values, unsigned count,
                                  QcomRpmhWrite *writes, unsigned capacity);
/* The writes that return the TCS to idle after its done interrupt. */
unsigned qcom_rpmh_finish(const QcomRscLayout *l, unsigned tcs, QcomRpmhWrite *writes, unsigned capacity);
/* The writes that invalidate a SLEEP or WAKE TCS (CMD_ENABLE=0, CONTROL=0; never touches ACTIVE_MODE/TRIGGER). */
unsigned qcom_rpmh_tcs_invalidate(const QcomRscLayout *l, unsigned tcs, QcomRpmhWrite *writes, unsigned capacity);
/* The writes that program a SLEEP (wait_for_compl=0, MSGID=0x10008) or WAKE (wait_for_compl=1, MSGID=0x10108) TCS with
 * count (1..QCOM_RPMH_MAX_TCS_CMDS) commands, matching mainline Linux drivers/soc/qcom/rpmh-rsc.c __tcs_buffer_write().
 * Never sets CONTROL_ACTIVE_MODE or CONTROL_TRIGGER. Returns the number of writes, 0 on bad arguments. */
unsigned qcom_rpmh_sleep_wake_write(const QcomRscLayout *l, unsigned tcs, unsigned wait_for_compl, const uint32_t *addresses,
                                    const uint32_t *values, unsigned count, QcomRpmhWrite *writes, unsigned capacity);

/* Extract hardware commands-per-TCS (ncpt) from DRV_PRNT_CHLD_CONFIG (bits 31:27). */
static inline unsigned qcom_apps_rsc_ncpt(uint32_t prnt_chld_cfg)
{
    const unsigned ncpt = (prnt_chld_cfg >> 27) & 0x1fu;
    if (ncpt == 0u) return 4u;
    return ncpt > QCOM_RPMH_MAX_TCS_CMDS ? QCOM_RPMH_MAX_TCS_CMDS : ncpt;
}

/* Returns 1 if ACTIVE TCSes [first, first + count) all report CONTROLLER_IDLE (bit 0 == 1). */
static inline int qcom_apps_rsc_active_idle_n(const volatile uint8_t *rsc_base, const QcomRscLayout *l,
                                              unsigned first, unsigned count)
{
    if (!rsc_base || !l || !count) return 0;
    const volatile uint8_t *tbase = rsc_base + QCOM_APPS_RSC_TCS_OFFSET;
    for (unsigned t = first; t < first + count; ++t) {
        const uint32_t st = *(const volatile uint32_t *)(tbase + l->tcs_stride * t + l->status);
        if ((st & 1u) == 0u) return 0;
    }
    return 1;
}

static inline int qcom_apps_rsc_active_idle(const volatile uint8_t *rsc_base, const QcomRscLayout *l)
{
    return qcom_apps_rsc_active_idle_n(rsc_base, l, 0u, 3u);
}

#ifdef __cplusplus
}
#endif
#endif
