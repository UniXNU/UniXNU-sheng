/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Layer 2b: Xiaomi Pad 6S Pro (sheng) board-specific PMIC VRM supplies and client names. */
#include "ShengPmgr.h"

/* 9 sheng board VRM supplies (sleep-drop writes addr + 0x4 = 0, wake writes addr + 0x4 = 1). */
static const QcomPmgrRpmhSpec kShengVrmSpecs[] = {
    {"ldob9",  QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"ldob15", QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"smpg5",  QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"smpg2",  QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"smpe4",  QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"smpg4",  QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"smpg6",  QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"ldob12", QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
    {"ldob13", QCOM_PMGR_RPMH_VRM, QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF, -1, 0u, 0u, 0u, 0u},
};

static const char *const kShengClientNames[SHENG_PMGR_CLIENT_COUNT] = {
    "cpufreq", "video", "wifi", "usb", "audio", "kbd", "fp", "adsp"
};

static const QcomPmgrBoardDesc kShengBoardDesc = {
    .board_name      = "sheng",
    .rpmh_specs      = kShengVrmSpecs,
    .rpmh_spec_count = sizeof kShengVrmSpecs / sizeof kShengVrmSpecs[0],
    .client_names    = kShengClientNames,
    .client_count    = sizeof kShengClientNames / sizeof kShengClientNames[0],
};

const QcomPmgrBoardDesc *sheng_pmgr_board_desc(void)
{
    return &kShengBoardDesc;
}
