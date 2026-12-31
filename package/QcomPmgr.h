/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SoC-agnostic Qualcomm Power Manager (QcomPMGR) pure-C11 engine.
 *
 * Zero kernel headers and zero chip- or board-specific enums, offsets, or names.
 * SoC tables come from QcomPmgrSocDesc (e.g. Sm8550Pmgr.c) and board tables
 * from QcomPmgrBoardDesc (e.g. ShengPmgr.c). Compiles standalone under host
 * ASan/UBSan tests.
 */
#ifndef QCOM_PMGR_H
#define QCOM_PMGR_H

#include <stddef.h>
#include <stdint.h>
#include "QcomRpmh.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Engine capacities ---- */
#define QCOM_PMGR_MAX_DOMAINS      8u
#define QCOM_PMGR_MAX_GDSCS        24u
#define QCOM_PMGR_MAX_SLEEP_CLKS   32u
#define QCOM_PMGR_RPMH_MAX_RES     48u
#define QCOM_PMGR_RPMH_MAX_CLIENTS 8u
#define QCOM_PMGR_TCS_MAX_CMDS     32u
#define QCOM_PMGR_TCS_MAX_WRITES   256u
#define QCOM_PMGR_MAX_BATCH_CMDS   8u
#define QCOM_PMGR_VCD_NONE         0xffu

/* ---- Standard Qualcomm GDSC & CBCR register bits ---- */
#define QCOM_PMGR_GDSC_PWR_ON            (1u << 31)
#define QCOM_PMGR_GDSC_CFG_PWR_UP_DONE   (1u << 16)
#define QCOM_PMGR_GDSC_CFG_PWR_DN_DONE   (1u << 15)
#define QCOM_PMGR_GDSC_RETAIN_MEM        (1u << 14)
#define QCOM_PMGR_GDSC_RETAIN_PERIPH     (1u << 13)
#define QCOM_PMGR_GDSC_RETAIN_FF_ENABLE  (1u << 11)
#define QCOM_PMGR_GDSC_SW_COLLAPSE       (1u << 0)
#define QCOM_PMGR_GDSC_POLL_US           2000u

#define QCOM_PMGR_CBCR_CLK_OFF           (1u << 31)
#define QCOM_PMGR_CBCR_HW_CTL            (1u << 1)
#define QCOM_PMGR_CBCR_CLK_ENABLE        (1u << 0)

/* ---- Operating modes (kern.unixnu_pmgr_mode) ---- */
typedef enum {
    QCOM_PMGR_MODE_OFF = 0,  /* baseline: TCS 3..6 clear, no mol release, no SMP2P sleep, no atomic gate */
    QCOM_PMGR_MODE_S3  = 1,  /* default clean S3: QMP mol + SMP2P + SYNC_ZERO + SLEEP/WAKE TCS + atomic gate */
    QCOM_PMGR_MODE_MAX = 1
} QcomPmgrMode;

/* ---- Return codes ---- */
enum {
    QcomPmgrOk                =  0,
    QcomPmgrErrArg            = -1,
    QcomPmgrErrIo             = -2,
    QcomPmgrErrTimeout        = -3,
    QcomPmgrErrNoSlot         = -4,
    QcomPmgrErrRetOnProtected = -5,  /* PWRSTS_RET_ON GDSC refused suspend collapse */
    QcomPmgrErrCoupledRail    = -6,  /* COUPLED_SRC dropped without COUPLED_DST */
    QcomPmgrErrTcsOverflow    = -7,  /* VCD group > ncpt or total cmds > TCS capacity */
    QcomPmgrErrNotFound       = -8
};

/* ---- Abstract MMIO I/O callbacks ---- */
typedef struct {
    void *ctx;
    int (*read32)(void *ctx, uint32_t dom, uint32_t off, uint32_t *out);
    int (*write32)(void *ctx, uint32_t dom, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
} QcomPmgrIo;

/* ---- Register domain descriptor ---- */
typedef struct {
    uint32_t    id;
    const char *name;
    uint64_t    phys_base;
    uint32_t    size;
    int32_t     parent_dom;       /* < 0 if always accessible */
    uint32_t    parent_ahb_cbcr;  /* parent CBCR checked before accessing this domain */
} QcomPmgrDomainDesc;

/* ---- GDSC descriptor & state ---- */
#define QCOM_PMGR_GDSC_F_VOTABLE         (1u << 0)
#define QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR  (1u << 1)
#define QCOM_PMGR_GDSC_F_POLL_HW_CTRL    (1u << 2)
#define QCOM_PMGR_GDSC_F_RETAIN_FF       (1u << 3)
#define QCOM_PMGR_GDSC_F_RETAIN_MEM      (1u << 4)
#define QCOM_PMGR_GDSC_F_RET_ON          (1u << 5)

typedef struct {
    uint32_t    id;
    const char *name;
    uint32_t    domain;
    uint32_t    gdscr;
    uint32_t    status_reg;
    uint32_t    collapse_ctrl;
    uint32_t    collapse_mask;
    uint32_t    flags;
} QcomPmgrGdscDesc;

typedef struct {
    uint32_t refcount;
    uint32_t enables;
    uint32_t disables;
    uint32_t ret_on_skips;
    uint32_t timeouts;
    uint32_t last_gdscr;
    uint32_t last_status;
    uint8_t  hw_on;
    uint8_t  hw_probed;
} QcomPmgrGdscState;

/* ---- Atomic-sleep-gated clock / CLKREF descriptor ---- */
typedef struct {
    const char *name;
    uint32_t    domain;
    uint32_t    reg;
    uint8_t     is_clkref;  /* 0 = CBCR (pass 1 enter / pass 2 exit), 1 = CLKREF (pass 2 enter / pass 1 exit) */
    uint16_t    settle_us;
} QcomPmgrSleepClkDesc;

/* ---- RPMh resource spec & runtime state ---- */
typedef enum {
    QCOM_PMGR_RPMH_ARC = 0,
    QCOM_PMGR_RPMH_BCM = 1,
    QCOM_PMGR_RPMH_VRM = 2
} QcomPmgrRpmhKind;

#define QCOM_PMGR_RPMH_F_SLEEP_DROP     (1u << 0)
#define QCOM_PMGR_RPMH_F_ENABLE_MASK    (1u << 1)  /* BCM uses bitwise-OR val_y, val_x=0 */
#define QCOM_PMGR_RPMH_F_SYNC_ZERO      (1u << 2)  /* peerless ARC: one-time ACTIVE=0 + SLEEP=0 */
#define QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF  (1u << 3)  /* VRM writes addr+0x4=0 in SLEEP, +0x4=1 in WAKE */
#define QCOM_PMGR_RPMH_F_COUPLED_SRC    (1u << 4)  /* dropping requires every COUPLED_DST to drop */
#define QCOM_PMGR_RPMH_F_COUPLED_DST    (1u << 5)

typedef struct {
    const char      *name;
    QcomPmgrRpmhKind kind;
    uint16_t         flags;
    int16_t          guard_gdsc;    /* < 0 if none; skip sleep drop while GDSC is hw_on */
    uint16_t         sleep_floor_x;
    uint16_t         sleep_floor_y;
    uint16_t         wake_floor_x;  /* ARC: vlvl (0xffff = max level); BCM: vote_x */
    uint16_t         wake_floor_y;  /* BCM: vote_y */
} QcomPmgrRpmhSpec;

typedef struct {
    uint8_t  active;
    uint8_t  client_id;
    uint8_t  allow_sleep_drop;
    uint8_t  mode;      /* VRM mode (e.g. 7=HPM) */
    uint32_t val_x;     /* ARC level_idx, VRM mv, or BCM vote_x */
    uint32_t val_y;     /* BCM vote_y, or VRM enable (0/1) */
} QcomPmgrClientVote;

typedef struct {
    char               name[12];
    uint32_t           address;
    uint8_t            kind;
    uint8_t            vcd;
    uint8_t            bound;
    uint8_t            hw_valid;
    uint16_t           flags;
    int16_t            guard_gdsc;
    uint16_t           sleep_floor_x;
    uint16_t           sleep_floor_y;
    uint16_t           wake_floor_x;  /* resolved ARC index or BCM vote_x */
    uint16_t           wake_floor_y;  /* BCM vote_y */
    uint32_t           bcm_unit;
    uint16_t           bcm_width;
    uint16_t           level_count;
    uint32_t           hw_x;
    uint32_t           hw_y;
    uint8_t            hw_mode;
    QcomPmgrClientVote votes[QCOM_PMGR_RPMH_MAX_CLIENTS];
} QcomPmgrRpmhRes;

/* ---- Active RPMh command pair ---- */
typedef struct {
    uint32_t addr;
    uint32_t val;
} QcomPmgrRpmhCmd;

/* ---- Unified SLEEP/WAKE TCS plan with VCD grouping ---- */
typedef struct {
    uint32_t sleep_addr[QCOM_PMGR_TCS_MAX_CMDS];
    uint32_t sleep_data[QCOM_PMGR_TCS_MAX_CMDS];
    uint8_t  sleep_vcd[QCOM_PMGR_TCS_MAX_CMDS];   /* QCOM_PMGR_VCD_NONE for ARC/VRM */
    unsigned sleep_count;

    uint32_t wake_addr[QCOM_PMGR_TCS_MAX_CMDS];
    uint32_t wake_data[QCOM_PMGR_TCS_MAX_CMDS];
    uint8_t  wake_vcd[QCOM_PMGR_TCS_MAX_CMDS];    /* QCOM_PMGR_VCD_NONE for ARC/VRM */
    unsigned wake_count;
} QcomPmgrTcsPlan;

/* ---- SoC description table (Layer 2a: reusable across boards on the same SoC) ---- */
typedef struct {
    const char                 *soc_name;
    const QcomPmgrDomainDesc   *domains;
    uint32_t                    domain_count;
    const QcomPmgrGdscDesc     *gdscs;
    uint32_t                    gdsc_count;
    const QcomPmgrSleepClkDesc *sleep_clks;
    uint32_t                    sleep_clk_count;
    const QcomPmgrRpmhSpec     *rpmh_specs;
    uint32_t                    rpmh_spec_count;
    const char *const          *aoss_qmp_init_cmds;
    uint32_t                    aoss_qmp_init_count;
    uint8_t                     has_sleep_vote_reg;
    uint32_t                    sleep_vote_dom;
    uint32_t                    sleep_vote_reg;
    uint32_t                    rsc_active_first;
    uint32_t                    rsc_active_count;
    uint32_t                    rsc_sleep_first;
    uint32_t                    rsc_sleep_count;
    uint32_t                    rsc_wake_first;
    uint32_t                    rsc_wake_count;
} QcomPmgrSocDesc;

/* ---- Board description table (Layer 2b: board PMIC supplies and driver client names) ---- */
typedef struct {
    const char             *board_name;
    const QcomPmgrRpmhSpec *rpmh_specs;
    uint32_t                rpmh_spec_count;
    const char *const      *client_names;
    uint32_t                client_count;
} QcomPmgrBoardDesc;

/* ---- Complete pure-C state container ---- */
typedef struct {
    const QcomPmgrSocDesc   *soc;
    const QcomPmgrBoardDesc *board;
    uint8_t                  boot_sleep_vote_sanitized;
    uint32_t                 boot_sleep_vote_before;
    uint32_t                 boot_sleep_vote_after;
    uint32_t                 cmd_db_bound_count;

    QcomPmgrGdscState        gdsc[QCOM_PMGR_MAX_GDSCS];
    QcomPmgrRpmhRes          rpmh[QCOM_PMGR_RPMH_MAX_RES];
    uint32_t                 rpmh_count;

    uint32_t                 atomic_gated_mask;
    uint32_t                 atomic_enters;
    uint32_t                 atomic_exits;

    uint32_t                 gdsc_guard_skips;
    uint32_t                 sleep_synth_ok;
    uint32_t                 sleep_synth_refused;
    int32_t                  last_synth_rc;
} QcomPmgrState;

/* ---- Lifecycle & cmd-db binding ---- */
void qcom_pmgr_init(QcomPmgrState *st, const QcomPmgrSocDesc *soc, const QcomPmgrBoardDesc *board);
int  qcom_pmgr_bind_cmd_db(QcomPmgrState *st, const uint8_t *cmd_db, size_t cmd_db_bytes);
int  qcom_pmgr_sanitize_boot_votes(QcomPmgrState *st, const QcomPmgrIo *io);
const char *qcom_pmgr_client_name(const QcomPmgrState *st, uint32_t client_id);

/* ---- GDSC power domains ---- */
int qcom_pmgr_gdsc_probe(QcomPmgrState *st, const QcomPmgrIo *io, uint32_t id);
int qcom_pmgr_gdsc_probe_all(QcomPmgrState *st, const QcomPmgrIo *io);
int qcom_pmgr_gdsc_get(QcomPmgrState *st, const QcomPmgrIo *io, uint32_t id);
int qcom_pmgr_gdsc_put(QcomPmgrState *st, const QcomPmgrIo *io, uint32_t id, int for_suspend);

/* ---- Table-driven atomic sleep clock gating (CPU0, IRQs masked) ---- */
uint32_t qcom_pmgr_atomic_sleep_enter(QcomPmgrState *st, const QcomPmgrIo *io);
uint32_t qcom_pmgr_atomic_sleep_exit(QcomPmgrState *st, const QcomPmgrIo *io);

/* ---- RPMh active vote ledger & command builders ---- */
int qcom_pmgr_rpmh_find(const QcomPmgrState *st, const char *name);
uint32_t qcom_pmgr_kbps_to_bcm_vote(const QcomPmgrRpmhRes *r, uint64_t kbps, uint32_t buswidth);
int qcom_pmgr_rpmh_aggregate(const QcomPmgrState *st, int res_idx,
                             uint32_t *out_x, uint32_t *out_y, uint8_t *out_mode,
                             int *out_all_allow_sleep);

/* Updates client vote and outputs active RSC commands (0 if aggregated HW state unchanged). */
int qcom_pmgr_arc_update(QcomPmgrState *st, int res_idx, uint32_t client_id,
                         uint32_t level_idx, int allow_sleep_drop, int force,
                         QcomPmgrRpmhCmd *out_cmds, unsigned max_cmds, unsigned *out_count);

int qcom_pmgr_vrm_update(QcomPmgrState *st, int res_idx, uint32_t client_id,
                         uint32_t mv, uint8_t mode, int enable, int allow_sleep_drop, int force,
                         QcomPmgrRpmhCmd *out_cmds, unsigned max_cmds, unsigned *out_count);

typedef struct {
    int      res_idx;
    uint32_t val_x;
    uint32_t val_y;
    int      allow_sleep_drop;
} QcomPmgrBcmVoteReq;

int qcom_pmgr_bcm_batch_update(QcomPmgrState *st, uint32_t client_id,
                               const QcomPmgrBcmVoteReq *reqs, unsigned req_count, int force,
                               QcomPmgrRpmhCmd *out_cmds, unsigned max_cmds, unsigned *out_count);

/* ---- Unified SLEEP/WAKE TCS synthesis & VCD-preserving emitter ---- */
int qcom_pmgr_build_sleep_tcs(QcomPmgrState *st, QcomPmgrMode mode, unsigned ncpt,
                              QcomPmgrTcsPlan *plan);
unsigned qcom_pmgr_emit_clear_tcs(const QcomPmgrSocDesc *soc, const QcomRscLayout *l,
                                  QcomRpmhWrite *writes, unsigned capacity);
unsigned qcom_pmgr_emit_sleep_tcs(const QcomPmgrSocDesc *soc, const QcomRscLayout *l,
                                  unsigned ncpt, const QcomPmgrTcsPlan *plan,
                                  QcomRpmhWrite *writes, unsigned capacity);

/* ---- Audit formatters ---- */
size_t qcom_pmgr_format_audit(const QcomPmgrState *st, QcomPmgrMode mode, unsigned ncpt,
                              char *out, size_t cap);
size_t qcom_pmgr_format_sleep_audit(const QcomPmgrState *st, const QcomPmgrTcsPlan *plan,
                                    QcomPmgrMode mode, unsigned ncpt, int rc,
                                    char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_PMGR_H */
