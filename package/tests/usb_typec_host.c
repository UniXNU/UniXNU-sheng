/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host unit tests for QcomUsbPolicy.h and QcomUcsi.h:
 * - UCSI partner / DisplayPort Alt-Mode / MiPPS SET_UOR / pre-UCSI VBUS role resolution
 * - Live 180-deg Type-C orientation flip planning & same-role core soft-reset resync
 * - Transient boot/hot-plug SuperSpeed failure self-healing and QSCRATCH PIPE3 <-> UTMI glitch-free clock mux
 * - 4-lane DisplayPort Alt-Mode USB 2.0 host preservation & PS5169/QMP lane protection
 * - Platform sleep quiesce & post-wake orientation-flip / reconnect / xHCI HSE|HCE fault rebounce
 * - Freestanding bounded diagnostic string formatting across all buffer capacities. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../drivers/QcomDwc3/QcomUcsi.h"
#include "../../drivers/QcomDwc3/QcomUsbPolicy.h"

static unsigned g_checks = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            exit(1);                                                                \
        }                                                                           \
        ++g_checks;                                                                 \
    } while (0)

static void test_role_resolution(void) {
    struct QusbPolicyState p;
    qusb_policy_init(&p);
    CHECK(p.role_mode == QUSB_MODE_AUTO);

    /* Mode validation bounds. */
    CHECK(!qusb_mode_valid(-2));
    CHECK(qusb_mode_valid(QUSB_MODE_AUTO));
    CHECK(qusb_mode_valid(QUSB_MODE_NONE));
    CHECK(qusb_mode_valid(QUSB_MODE_DEVICE));
    CHECK(qusb_mode_valid(QUSB_MODE_HOST));
    CHECK(!qusb_mode_valid(3));

    /* Pre-UCSI fallback follows VBUS online. */
    CHECK(qusb_resolve_role(&p, 0, -1, 0, 0, 0, 0, 0) == QUSB_ROLE_NONE);
    CHECK(qusb_resolve_role(&p, 0, 0, 0, 0, 0, 0, 0) == QUSB_ROLE_NONE);
    CHECK(qusb_resolve_role(&p, 0, 1, 0, 0, 0, 0, 0) == QUSB_ROLE_DEVICE);

    /* UCSI DFP: Mac/PC USB host (usb=1) -> DEVICE; USB-PD wall charger (usb=0) -> NONE. */
    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerDfp, 1, 0) == QUSB_ROLE_DEVICE);
    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerDfp, 0, 0) == QUSB_ROLE_NONE);

    /* UCSI UFP / CableUFP:
     * 1) Standard USB peripheral / hub (usb=1, alt=0) -> HOST + SuperSpeed wanted.
     * 2) 2-lane DP Alt-Mode + 2-lane USB3 dock (usb=1, alt=1) -> HOST + SuperSpeed wanted.
     * 3) 4-lane DP Alt-Mode dock / monitor with USB 2.0 hub/HID/Billboard (usb=0, alt=1) -> HOST + UTMI hold!
     * 4) Xiaomi MiPPS wall brick after SET_UOR data-role swap (partner=UFP, usb=0, alt=0) -> NONE (no spurious xHCI!). */
    CHECK(qusb_resolve_role(&p, 0, 0, 1, 1, kUcsiPartnerUfp, 1, 0) == QUSB_ROLE_HOST);
    CHECK(qusb_wants_superspeed(&p, 1, 1, 1, 0) == 1);

    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerCableUfp, 1, 1) == QUSB_ROLE_HOST);
    CHECK(qusb_wants_superspeed(&p, 1, 1, 1, 1) == 1);

    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerUfp, 0, 1) == QUSB_ROLE_HOST);
    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerCableUfp, 0, 1) == QUSB_ROLE_HOST);
    CHECK(qusb_wants_superspeed(&p, 1, 1, 0, 1) == 0);

    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerUfp, 0, 0) == QUSB_ROLE_NONE);

    /* Audio accessory with USB data vs pure analog accessory, and disconnected cable. */
    CHECK(qusb_resolve_role(&p, 0, 0, 1, 1, kUcsiPartnerAudio, 1, 0) == QUSB_ROLE_HOST);
    CHECK(qusb_resolve_role(&p, 0, 0, 1, 1, kUcsiPartnerAudio, 0, 0) == QUSB_ROLE_NONE);
    CHECK(qusb_resolve_role(&p, 0, 1, 1, 0, kUcsiPartnerUfp, 1, 1) == QUSB_ROLE_NONE);

    /* Runtime role overrides (-1..2) and unattended boot force-host priority. */
    p.role_mode = QUSB_MODE_HOST;
    CHECK(qusb_resolve_role(&p, 0, 0, 1, 0, 0, 0, 0) == QUSB_ROLE_HOST);
    CHECK(qusb_wants_superspeed(&p, 1, 1, 0, 1) == 1); /* explicit host override forces full USB3 attempt */
    p.role_mode = QUSB_MODE_DEVICE;
    CHECK(qusb_resolve_role(&p, 0, 0, 1, 1, kUcsiPartnerUfp, 1, 0) == QUSB_ROLE_DEVICE);
    p.role_mode = QUSB_MODE_NONE;
    CHECK(qusb_resolve_role(&p, 0, 1, 1, 1, kUcsiPartnerDfp, 1, 0) == QUSB_ROLE_NONE);
    CHECK(qusb_resolve_role(&p, 1, 1, 1, 1, kUcsiPartnerDfp, 1, 0) == QUSB_ROLE_HOST);
}

static void test_orientation_flips_and_self_recovery(void) {
    struct QusbPolicyState p;
    qusb_policy_init(&p);

    /* Scenario A: Boot succeeds in normal orientation (reverse=0). */
    qusb_policy_record_boot_phy(&p, 1, 0);
    CHECK(p.ss_active == 1 && p.utmi_selected == 0 && p.applied_reverse == 0 && p.ss_ever_up == 1);

    /* Plug in normal orientation (reverse=0) in DEVICE role (core already DEVICE): no PHY reinit needed. */
    struct QusbPhyPlan plan = qusb_plan_enter_role(&p, QUSB_ROLE_DEVICE, 0, 1, 1, 1, 0);
    CHECK(plan.phy_op == QUSB_PHY_KEEP && plan.force_core_reset == 0);
    struct QusbPhyCommit commit = qusb_commit_phy_result(&p, &plan, 1, 1);
    CHECK(commit.select_utmi == 0 && commit.select_pipe == 0 && commit.force_core_reset == 0);
    CHECK(p.orientation_flips == 0 && p.ss_reinits == 0 && p.core_resyncs == 0);

    /* Unplug from Mac, flip plug 180 deg (reverse=1), plug back into Mac (same core role = DEVICE!):
     * MUST reinit PS5169+QMP for reverse=1 AND force DWC3 GCTL core soft-reset! */
    plan = qusb_plan_enter_role(&p, QUSB_ROLE_DEVICE, 1, 1, 1, 1, 0);
    CHECK(plan.phy_op == QUSB_PHY_REINIT_SS && plan.target_reverse == 1 && plan.force_core_reset == 1);
    commit = qusb_commit_phy_result(&p, &plan, 1, /*same_core_role=*/1);
    CHECK(commit.force_core_reset == 1 && commit.select_utmi == 0 && commit.select_pipe == 0);
    CHECK(p.applied_reverse == 1 && p.ss_active == 1);
    CHECK(p.orientation_flips == 1 && p.ss_reinits == 1 && p.core_resyncs == 1 && p.ss_recoveries == 0);

    /* Scenario B: Transient bouncy insertion causes PS5169 I2C NACK (ss_init_ok=0) on flip back to reverse=0:
     * falls back cleanly to UTMI (480 Mbps), then self-heals to 10 Gbps SuperSpeed + PIPE3 mux on next clean plug! */
    plan = qusb_plan_enter_role(&p, QUSB_ROLE_HOST, 0, 1, 1, 1, 0);
    CHECK(plan.phy_op == QUSB_PHY_REINIT_SS && plan.target_reverse == 0);
    commit = qusb_commit_phy_result(&p, &plan, /*ss_init_ok=*/0, /*same_core_role=*/0);
    CHECK(commit.select_utmi == 1 && commit.select_pipe == 0 && commit.force_core_reset == 1);
    CHECK(p.ss_active == 0 && p.utmi_selected == 1 && p.ss_fallbacks == 1);

    /* Next plug (even in reverse=1 or reverse=0): because !p.ss_active, it retries SuperSpeed and restores PIPE3 clock! */
    plan = qusb_plan_enter_role(&p, QUSB_ROLE_HOST, 0, 1, 1, 1, 0);
    CHECK(plan.phy_op == QUSB_PHY_REINIT_SS && plan.target_reverse == 0);
    commit = qusb_commit_phy_result(&p, &plan, /*ss_init_ok=*/1, /*same_core_role=*/1);
    CHECK(commit.select_pipe == 1 && commit.select_utmi == 0 && commit.force_core_reset == 1);
    CHECK(p.ss_active == 1 && p.utmi_selected == 0 && p.applied_reverse == 0);
    CHECK(p.ss_recoveries == 1 && p.core_resyncs == 2);

    /* Scenario C: Boot SuperSpeed failed (ss_ok=0 at boot), later hot-plug self-heals to 10 Gbps! */
    qusb_policy_init(&p);
    qusb_policy_record_boot_phy(&p, 0, 0);
    CHECK(p.ss_active == 0 && p.utmi_selected == 1 && p.ss_fallbacks == 1 && p.ss_ever_up == 0);
    plan = qusb_plan_enter_role(&p, QUSB_ROLE_DEVICE, 1, 1, 1, 1, 0);
    CHECK(plan.phy_op == QUSB_PHY_REINIT_SS && plan.target_reverse == 1);
    commit = qusb_commit_phy_result(&p, &plan, 1, 1);
    CHECK(commit.select_pipe == 1 && commit.select_utmi == 0 && commit.force_core_reset == 1);
    CHECK(p.ss_active == 1 && p.ss_ever_up == 1 && p.applied_reverse == 1 && p.ss_recoveries == 1);
}

static void test_dp_altmode_lane_protection_and_usb3_restore(void) {
    struct QusbPolicyState p;
    qusb_policy_init(&p);
    qusb_policy_record_boot_phy(&p, 1, 0);

    /* Plugging a 4-lane DisplayPort Alt-Mode dock (alt_mode=1, usb=0):
     * Must NOT touch PS5169/QMP (QUSB_PHY_HOLD_DP_ALT_UTMI), must switch DWC3 to UTMI (eUSB2 480 Mbps),
     * and must resync DWC3 core if role matched! */
    struct QusbPhyPlan plan = qusb_plan_enter_role(&p, QUSB_ROLE_HOST, 1, 1, 1, /*usb=*/0, /*alt=*/1);
    CHECK(plan.phy_op == QUSB_PHY_HOLD_DP_ALT_UTMI && plan.need_utmi_mux == 1 && plan.force_core_reset == 1);
    struct QusbPhyCommit commit = qusb_commit_phy_result(&p, &plan, 0, /*same_core_role=*/0);
    CHECK(commit.select_utmi == 1 && commit.select_pipe == 0 && commit.force_core_reset == 1);
    CHECK(p.dp_alt_utmi_hold == 1 && p.ss_active == 0 && p.utmi_selected == 1 && p.altmode_holds == 1);
    CHECK(p.applied_reverse == 0); /* PS5169/QMP were untouched */

    /* Unplugging the 4-lane DP dock and plugging a USB 3 SSD (usb=1, alt=0, reverse=0):
     * Must re-init SuperSpeed, switch QSCRATCH back from UTMI to PIPE3, and clear dp_alt_utmi_hold! */
    plan = qusb_plan_enter_role(&p, QUSB_ROLE_HOST, 0, 1, 1, /*usb=*/1, /*alt=*/0);
    CHECK(plan.phy_op == QUSB_PHY_REINIT_SS);
    commit = qusb_commit_phy_result(&p, &plan, 1, /*same_core_role=*/1);
    CHECK(commit.select_pipe == 1 && commit.select_utmi == 0 && commit.force_core_reset == 1);
    CHECK(p.dp_alt_utmi_hold == 0 && p.ss_active == 1 && p.utmi_selected == 0 && p.ss_recoveries == 1);
}

static void test_qscratch_clock_mux_and_sleep_wake(void) {
    /* Glitch-free QSCRATCH_GENERAL_CFG (+0x08) clock mux steps. */
    uint32_t steps[3] = {0};
    qusb_qscratch_clock_steps(0x00000020u, /*utmi=*/1, steps);
    CHECK(steps[0] == (0x20u | QUSB_QSCRATCH_CLK_DIS));
    CHECK(steps[1] == (0x20u | QUSB_QSCRATCH_CLK_DIS | QUSB_QSCRATCH_UTMI_SEL));
    CHECK(steps[2] == (0x20u | QUSB_QSCRATCH_UTMI_SEL));

    uint32_t back[3] = {0};
    qusb_qscratch_clock_steps(steps[2], /*utmi=*/0, back);
    CHECK(back[0] == (0x20u | QUSB_QSCRATCH_UTMI_SEL | QUSB_QSCRATCH_CLK_DIS));
    CHECK(back[1] == (0x20u | QUSB_QSCRATCH_CLK_DIS));
    CHECK(back[2] == 0x20u);

    /* Platform sleep/wake policy checks. */
    struct QusbPolicyState p;
    qusb_policy_init(&p);
    qusb_policy_record_boot_phy(&p, 1, 0);

    /* 1) Normal sleep/wake with unchanged orientation, unchanged UCSI generation, and normal xHCI HCHalted (bit 0): NO rebounce! */
    qusb_policy_sleep_enter(&p, 5);
    CHECK(p.sleeping == 1 && p.sleep_entries == 1);
    CHECK(qusb_policy_wake_check(&p, QUSB_ROLE_HOST, QUSB_ROLE_HOST, /*rev=*/0, /*gen=*/5, /*wants_ss=*/1, QUSB_XHCI_STS_HCH) == 0);
    CHECK(p.sleeping == 0 && p.wake_resumes == 1 && p.wake_rebounce == 0 && p.wake_rebounces == 0);

    /* 2) User flips USB-C cable 180 deg while tablet is asleep (rev 0 -> 1, same role): MUST rebounce! */
    qusb_policy_sleep_enter(&p, 5);
    CHECK(qusb_policy_wake_check(&p, QUSB_ROLE_DEVICE, QUSB_ROLE_DEVICE, /*rev=*/1, /*gen=*/5, /*wants_ss=*/1, 0) == 1);
    CHECK(p.wake_rebounce == 1 && p.wake_rebounces == 1);
    p.wake_rebounce = 0;

    /* 3) UCSI connection generation bumped while asleep (coalesced unplug/replug): MUST rebounce! */
    qusb_policy_sleep_enter(&p, 5);
    CHECK(qusb_policy_wake_check(&p, QUSB_ROLE_HOST, QUSB_ROLE_HOST, /*rev=*/0, /*gen=*/6, /*wants_ss=*/1, 0) == 1);
    CHECK(p.wake_rebounce == 1 && p.wake_rebounces == 2);
    p.wake_rebounce = 0;

    /* 4) xHCI latched Host System Error (HSE) or Host Controller Error (HCE) across sleep: MUST rebounce! */
    qusb_policy_sleep_enter(&p, 6);
    CHECK(qusb_policy_wake_check(&p, QUSB_ROLE_HOST, QUSB_ROLE_HOST, /*rev=*/0, /*gen=*/6, /*wants_ss=*/1, QUSB_XHCI_STS_HSE) == 1);
    CHECK(p.wake_rebounce == 1 && p.wake_rebounces == 3);
}

static void test_diag_formatter_bounds(void) {
    struct QusbDiagSnapshot s;
    memset(&s, 0, sizeof s);
    s.stage = 12;
    s.applied_role = QUSB_ROLE_HOST;
    s.wanted_role = QUSB_ROLE_HOST;
    s.core_role = QUSB_ROLE_HOST;
    s.role_mode = QUSB_MODE_AUTO;
    s.ss_active = 1;
    s.applied_reverse = 1;
    s.ucsi_state = 9;
    s.ucsi_connected = 1;
    s.ucsi_partner = kUcsiPartnerUfp;
    s.ucsi_usb = 1;
    s.ucsi_alt_mode = 0;
    s.ucsi_pwr_opmode = 3;
    s.ucsi_pwr_direction = 1;
    s.ucsi_generation = 4;
    s.orientation_flips = 2;
    s.ss_reinits = 3;
    s.ss_recoveries = 1;
    s.ss_fallbacks = 1;
    s.core_resyncs = 2;
    s.altmode_holds = 1;
    s.xhci_devices = 2;
    s.xhci_last_vid_pid = 0x0bda8153u;
    s.sleep_entries = 3;
    s.wake_resumes = 3;
    s.wake_rebounces = 1;

    char full[256];
    const unsigned len = qusb_format_diag(&s, full, sizeof full);
    CHECK(len > 80 && len < 184 && strlen(full) == len);
    CHECK(strstr(full, "st=12 role=host(auto) spd=ss-10g rev=1 flips=2 reinit=3 rec=1 fb=1 resync=2") != NULL);
    CHECK(strstr(full, "ucsi=9/ufp usb=1 alt=0 op=3 dir=1 gen=4 hold=1 dev=2 last=0bda:8153 slp=3/3/1") != NULL);

    /* Negative stage & 4-lane DP Alt-Mode label & truncation safety across every buffer size 0..200. */
    s.stage = -16;
    s.ss_active = 0;
    s.dp_alt_utmi_hold = 1;
    s.ucsi_partner = kUcsiPartnerCableUfp;
    s.ucsi_usb = 0;
    s.ucsi_alt_mode = 1;
    const unsigned len2 = qusb_format_diag(&s, full, sizeof full);
    CHECK(len2 > 80 && strstr(full, "st=-16") != NULL && strstr(full, "spd=dp4-hs") != NULL);
    CHECK(strstr(full, "ucsi=9/cable-ufp usb=0 alt=1") != NULL);

    CHECK(qusb_format_diag(&s, NULL, 64) == 0);
    CHECK(qusb_format_diag(&s, full, 0) == 0);
    CHECK(qusb_format_diag(&s, full, 1) == 0);
    for (unsigned cap = 2; cap <= 200; ++cap) {
        char guard[208];
        memset(guard, 0x5a, sizeof guard);
        const unsigned n = qusb_format_diag(&s, guard, cap);
        CHECK(n < cap);
        CHECK(guard[n] == '\0');
        CHECK((uint8_t)guard[cap] == 0x5au);
    }
}

int main(void) {
    test_role_resolution();
    test_orientation_flips_and_self_recovery();
    test_dp_altmode_lane_protection_and_usb3_restore();
    test_qscratch_clock_mux_and_sleep_wake();
    test_diag_formatter_bounds();
    printf("PASS usb_typec_host: %u checks\n", g_checks);
    return 0;
}
