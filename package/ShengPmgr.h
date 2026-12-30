/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Layer 2b: Xiaomi Pad 6S Pro (sheng) board PMGR client IDs, VRM table, and runtime API. */
#ifndef SHENG_PMGR_H
#define SHENG_PMGR_H

#include "QcomPmgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- sheng RPMh client IDs ---- */
enum {
    SHENG_PMGR_CLIENT_CPUFREQ = 0,
    SHENG_PMGR_CLIENT_VIDEO,
    SHENG_PMGR_CLIENT_WIFI,
    SHENG_PMGR_CLIENT_USB,
    SHENG_PMGR_CLIENT_AUDIO,
    SHENG_PMGR_CLIENT_KEYBOARD,
    SHENG_PMGR_CLIENT_FINGERPRINT,
    SHENG_PMGR_CLIENT_ADSP,
    SHENG_PMGR_CLIENT_COUNT
};

/* Returns the static sheng board description table (9 PMIC VRMs + 8 client names). */
const QcomPmgrBoardDesc *sheng_pmgr_board_desc(void);

/* ---- Kernel runtime API (implemented by QcomPmgr.cpp, single owner of APPS RSC DRV2) ---- */
void qcom_pmgr_boot_init(void);
uint32_t qcom_pmgr_rpmh_addr(const char *name);
int qcom_pmgr_arc_vote(const char *name, uint32_t client_id, uint32_t vlvl, int allow_sleep_drop);
int qcom_pmgr_arc_vote_idx(const char *name, uint32_t client_id, uint32_t level_idx, int allow_sleep_drop);
int qcom_pmgr_vrm_vote(const char *name, uint32_t client_id, uint32_t mv, uint8_t mode, int enable, int allow_sleep_drop);
int qcom_pmgr_bcm_vote(const char *name, uint32_t client_id, uint32_t vx, uint32_t vy, int allow_sleep_drop);
int qcom_pmgr_bcm_vote_kbps(const char *name, uint32_t client_id, uint64_t kbps_x, uint64_t kbps_y,
                            uint32_t buswidth, uint32_t *out_vote, int allow_sleep_drop);
int qcom_pmgr_bcm_batch_kbps(uint32_t client_id, const char *const *names, const uint64_t *kbps,
                             const uint32_t *enable_masks, unsigned count, uint32_t *out_votes,
                             int allow_sleep_drop);
int qcom_pmgr_gdsc_get_by_id(uint32_t id);
int qcom_pmgr_gdsc_put_by_id(uint32_t id, int for_suspend);
int qcom_pmgr_mode_control(int set, uint32_t value);
void qcom_pmgr_sleep_prepare(int lid_closed);
void qcom_pmgr_sleep_restore(void);
void qcom_pmgr_platform_sleep_enter(void);
void qcom_pmgr_platform_sleep_exit(void);
size_t qcom_pmgr_audit_format(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* SHENG_PMGR_H */
