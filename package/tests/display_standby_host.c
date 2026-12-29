// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ShengDisplayStandby.h (C11 & C++17 ASan/UBSan).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengDisplayStandby.h"

static unsigned g_checks = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
    ++g_checks; \
} while (0)

static void test_ktz8866_bl_en(void)
{
    // Typical bootloader BL_EN = 0x5f (bit 6 BL_EN + bits 4:0 = 5 LED sinks enabled).
    CHECK(sheng_ktz8866_bl_en_value(0x5fu, 0) == 0x1fu);
    CHECK(sheng_ktz8866_bl_en_value(0x5fu, 1) == 0x5fu);
    // Preserve reserved/high bits (bits 7, 5) and partial sink masks while toggling only bit 6.
    CHECK(sheng_ktz8866_bl_en_value(0xeau, 0) == 0xaau);
    CHECK(sheng_ktz8866_bl_en_value(0xaau, 1) == 0xeau);
    CHECK(sheng_ktz8866_bl_en_value(0x1fu, 0) == 0x1fu);
    CHECK(sheng_ktz8866_bl_en_value(0x1fu, 1) == 0x5fu);
    CHECK(SHENG_KTZ8866_REG_BL_EN == 0x08u);
    CHECK(SHENG_KTZ8866_BL_EN_BIT == 0x40u);
}

static void test_dsi_6g_offsets_and_dcs_packing(void)
{
    // Verify DSI 6G v2.7 +4 shift matches sm8550_dsi_cfg.io_offset = DSI_6G_REG_SHIFT.
    CHECK(SHENG_DSI_RAW_HW_VERSION == 0x000u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_CTRL) == 0x004u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_STATUS0) == 0x008u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_VID_CFG0) == 0x010u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_CMD_DMA_CTRL) == 0x03cu);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_DMA_BASE) == 0x048u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_DMA_LEN) == 0x04cu);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_TRIG_DMA) == 0x090u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_LANE_STATUS) == 0x0a8u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_LANE_CTRL) == 0x0acu);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_INTR_CTRL) == 0x110u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_RESET) == 0x118u);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_CLK_CTRL) == 0x11cu);
    CHECK(sheng_dsi_reg_off(SHENG_DSI_XML_CLK_STATUS) == 0x120u);

    // MSM DSI 6G DMA short-write packing (dsi_host.c:dsi_cmd_dma_add):
    // byte0=cmd, byte1=param, byte2=(vc<<6)|dt, byte3=LAST(0x80).
    uint8_t pkt[4] = {0, 0, 0, 0};
    sheng_dsi_pack_dcs_short(0u, SHENG_MIPI_DCS_SET_DISPLAY_OFF, 0, 0x99u, 1, pkt);
    CHECK(pkt[0] == 0x28u && pkt[1] == 0x00u && pkt[2] == 0x05u && pkt[3] == 0x80u);
    CHECK(sheng_dsi_pack_dcs_short_u32(0u, 0x28u, 0, 0u, 1) == 0x80050028u);

    CHECK(sheng_dsi_pack_dcs_short_u32(0u, SHENG_MIPI_DCS_ENTER_SLEEP_MODE, 0, 0u, 1) == 0x80050010u);
    CHECK(sheng_dsi_pack_dcs_short_u32(0u, SHENG_MIPI_DCS_EXIT_SLEEP_MODE, 0, 0u, 1) == 0x80050011u);
    CHECK(sheng_dsi_pack_dcs_short_u32(0u, SHENG_MIPI_DCS_SET_DISPLAY_ON, 0, 0u, 1) == 0x80050029u);

    // Parameterized short write (0x15), non-zero VC=2, batched (last_pkt=0).
    sheng_dsi_pack_dcs_short(2u, 0x51u, 1, 0x7fu, 0, pkt);
    CHECK(pkt[0] == 0x51u && pkt[1] == 0x7fu && pkt[2] == 0x95u && pkt[3] == 0x00u);
    CHECK(sheng_dsi_pack_dcs_short_u32(2u, 0x51u, 1, 0x7fu, 0) == 0x00957f51u);

    // DSI_CTRL LP CMD & paused masks (live bootloader ctrl = 0x1f7).
    CHECK(sheng_dsi_ctrl_for_lp_cmd(0x1f7u) == 0x1f5u);
    CHECK(sheng_dsi_ctrl_paused(0x1f7u) == 0x1f0u);
    // INTR_CTRL W1C helper preserves IRQ enable masks (odd bits) and sets only requested status bits.
    CHECK(sheng_dsi_intr_clear_word(0x10000u, SHENG_DSI_IRQ_CMD_DMA_DONE) == 0x1u);
    CHECK(sheng_dsi_intr_clear_word(0x02020001u, SHENG_DSI_IRQ_CMD_DMA_DONE | SHENG_DSI_IRQ_VIDEO_DONE) == 0x02030001u);
    // MDSS SMMU 32-bit identity DMA range validator [0x80000000, 0x100000000).
    CHECK(sheng_disp_dma_pa_valid(0x80000000ull, 4096u) == 1);
    CHECK(sheng_disp_dma_pa_valid(0xbab00000ull, 4096u) == 1);
    CHECK(sheng_disp_dma_pa_valid(0xfffff000ull, 4096u) == 1);
    CHECK(sheng_disp_dma_pa_valid(0x7ffff000ull, 4096u) == 0);
    CHECK(sheng_disp_dma_pa_valid(0x100000000ull, 4096u) == 0);
    CHECK(sheng_disp_dma_pa_valid(0xfffff800ull, 4096u) == 0);
    CHECK(sheng_disp_dma_pa_valid(0xbab00001ull, 4096u) == 0);
    CHECK(sheng_disp_dma_pa_valid(0xbab00000ull, 0u) == 0);
}

static void test_disp_cc_order_and_clock_guard(void)
{
    // Exact reverse symmetry between gate and ungate orders; leaf pclks gated first, mdp last.
    CHECK(sheng_disp_cc_gate_reg(0u) == SHENG_DISP_CC_PCLK0_CBCR);
    CHECK(sheng_disp_cc_gate_reg(SHENG_DISP_CC_GATE_COUNT - 1u) == SHENG_DISP_CC_MDP_CBCR);
    CHECK(sheng_disp_cc_ungate_reg(0u) == SHENG_DISP_CC_MDP_CBCR);
    CHECK(sheng_disp_cc_ungate_reg(SHENG_DISP_CC_GATE_COUNT - 1u) == SHENG_DISP_CC_PCLK0_CBCR);
    CHECK(sheng_disp_cc_gate_reg(SHENG_DISP_CC_GATE_COUNT) == 0u);
    CHECK(sheng_disp_cc_ungate_reg(SHENG_DISP_CC_GATE_COUNT) == 0u);

    for (unsigned i = 0; i < SHENG_DISP_CC_GATE_COUNT; ++i) {
        const uint32_t g = sheng_disp_cc_gate_reg(i);
        const uint32_t u = sheng_disp_cc_ungate_reg((SHENG_DISP_CC_GATE_COUNT - 1u) - i);
        CHECK(g != 0u && g == u);
        // Must NEVER gate AHB, RSCC AHB, or MDSS_GDSC.
        CHECK(g != SHENG_DISP_CC_AHB_CBCR);
        CHECK(g != SHENG_DISP_CC_RSCC_AHB_CBCR);
        CHECK(g != SHENG_DISP_CC_NON_GDSC_AHB_CBCR);
        CHECK(g != SHENG_DISP_CC_MDSS_GDSC);
        // Every entry unique.
        for (unsigned j = i + 1u; j < SHENG_DISP_CC_GATE_COUNT; ++j) {
            CHECK(g != sheng_disp_cc_gate_reg(j));
        }
    }

    // MMIO clock readiness guard: requires GDSC PWR_ON (bit 31 = 1) AND AHB CLK_OFF (bit 31 = 0).
    CHECK(sheng_disp_mmio_clocks_ready(SHENG_DISP_CC_GDSC_PWR_ON, SHENG_DISP_CC_CBCR_ENABLE) == 1);
    CHECK(sheng_disp_mmio_clocks_ready(0u, SHENG_DISP_CC_CBCR_ENABLE) == 0);
    CHECK(sheng_disp_mmio_clocks_ready(SHENG_DISP_CC_GDSC_PWR_ON, SHENG_DISP_CC_CBCR_CLK_OFF) == 0);
    CHECK(sheng_disp_mmio_clocks_ready(0u, SHENG_DISP_CC_CBCR_CLK_OFF) == 0);
    CHECK(sheng_disp_cbcr_is_running(0x1u) == 1);
    CHECK(sheng_disp_cbcr_is_running(0x0u) == 0);
    CHECK(sheng_disp_cbcr_is_running(0x80000000u) == 0);
    CHECK(sheng_disp_cbcr_is_running(0x80000001u) == 0);
}

static void test_standby_fsm_and_formatter(void)
{
    struct sheng_disp_standby_decision d;

    // OFF (0) and AUDIT (1) never emit active mutations.
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_OFF, SHENG_DISP_STATE_AWAKE, 1, 1, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_NONE && d.next_state == SHENG_DISP_STATE_AWAKE);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_AUDIT, SHENG_DISP_STATE_AWAKE, 1, 1, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_NONE && d.next_state == SHENG_DISP_STATE_AWAKE);
    // Runtime downgrade from mode 2/3 -> 0/1 while ASLEEP forces a clean wake exit.
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_AUDIT, SHENG_DISP_STATE_ASLEEP, 1, 0, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_EXIT_CLKGATE && d.next_state == SHENG_DISP_STATE_WAKING);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_OFF, SHENG_DISP_STATE_ASLEEP, 1, 0, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_EXIT_CLKGATE && d.next_state == SHENG_DISP_STATE_WAKING);

    // Stage 1C (SOFT = 2): enter on want_off or system sleep, exit on wake.
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_SOFT, SHENG_DISP_STATE_AWAKE, 1, 0, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_ENTER_SOFT && d.next_state == SHENG_DISP_STATE_SLEEPING);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_SOFT, SHENG_DISP_STATE_ASLEEP, 1, 0, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_NONE && d.next_state == SHENG_DISP_STATE_ASLEEP);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_SOFT, SHENG_DISP_STATE_ASLEEP, 0, 0, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_EXIT_SOFT && d.next_state == SHENG_DISP_STATE_WAKING);
    // System sleep alone triggers entry even if want_off == 0.
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_CLKGATE, SHENG_DISP_STATE_AWAKE, 0, 1, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_ENTER_CLKGATE && d.next_state == SHENG_DISP_STATE_SLEEPING);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_CLKGATE, SHENG_DISP_STATE_ASLEEP, 0, 0, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_EXIT_CLKGATE && d.next_state == SHENG_DISP_STATE_WAKING);

    // Repeated timeouts disarm to FAULTED and force ABORT_TO_AWAKE if asleep/sleeping.
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_SOFT, SHENG_DISP_STATE_ASLEEP, 1, 0, SHENG_DISP_STANDBY_MAX_TIMEOUTS);
    CHECK(d.action == SHENG_DISP_ACTION_ABORT_TO_AWAKE && d.next_state == SHENG_DISP_STATE_FAULTED);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_SOFT, SHENG_DISP_STATE_AWAKE, 1, 0, SHENG_DISP_STANDBY_MAX_TIMEOUTS);
    CHECK(d.action == SHENG_DISP_ACTION_NONE && d.next_state == SHENG_DISP_STATE_FAULTED);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_CLKGATE, SHENG_DISP_STATE_FAULTED, 1, 1, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_NONE && d.next_state == SHENG_DISP_STATE_FAULTED);

    // Formatter checks (rows 0..3, out-of-range row, and tiny-buffer truncation safety).
    struct sheng_disp_standby_audit a;
    memset(&a, 0, sizeof a);
    a.requested_mode = 1u;
    a.active_mode = 1u;
    a.stage = 2;
    a.mmio_ready = 1u;
    a.samples = 7u;
    a.mdss_gdsc = 0x80000001u;
    a.ahb = 0x1u;
    a.mdp_version = 0x90020000u;
    a.intf_timing_en[0] = 1u;
    a.intf_status[0] = 1u;
    a.dsi[0].hw_version = 0x20070000u;
    a.dsi[0].ctrl = 0x1f3u;
    a.dsi[1].hw_version = 0x20070000u;
    a.dsi[1].ctrl = 0x1f3u;
    a.fsm_state = SHENG_DISP_STATE_ASLEEP;
    a.clocks_gated = 1u;
    a.sleeps = 3u;
    a.wakes = 2u;
    a.dcs_tx_ok = 10u;
    a.dma_pa = 0xbab01000u;
    a.saved_cbcr_mask = 0x5ffu;

    char buf[256];
    CHECK(sheng_disp_standby_format_row(&a, 0u, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "[disp standby] req=1 mode=1 st=2 rdy=1 n=7 gdsc=0x80000001") != NULL);
    CHECK(sheng_disp_standby_format_row(&a, 1u, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "[disp intf] mdp_ver=0x90020000 i1:en=0x1 st=0x1") != NULL);
    CHECK(sheng_disp_standby_format_row(&a, 2u, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "[disp dsi0] ver=0x20070000 ctrl=0x1f3") != NULL);
    CHECK(sheng_disp_standby_format_row(&a, 3u, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "[disp dsi1] ver=0x20070000 ctrl=0x1f3") != NULL);
    CHECK(sheng_disp_standby_format_row(&a, 4u, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "[disp pm] fsm=2 gated=1 slp=3 wk=2 dcs=10/0") != NULL);
    CHECK(strstr(buf, "dma=0xbab01000 cbcr=0x5ff") != NULL);
    CHECK(sheng_disp_standby_format_row(&a, 5u, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "[disp vblank]") != NULL);
    CHECK(sheng_disp_standby_format_row(&a, 6u, buf, sizeof buf) == 0u);

    // Tiny buffer must stay NUL-terminated and never overflow.
    char tiny[12];
    memset(tiny, 0x5a, sizeof tiny);
    const unsigned n = sheng_disp_standby_format_row(&a, 0u, tiny + 1, 8u);
    CHECK(n == 7u && tiny[0] == 0x5a && tiny[8] == '\0' && tiny[9] == 0x5a);
}

static void test_vblank_constants(void)
{
    CHECK(SHENG_DISP_MDSS_GIC_INTID == 115u);
    CHECK(SHENG_DISP_MDP_IRQ_INTF0_UNDERRUN == (1u << 24));
    CHECK(SHENG_DISP_MDP_IRQ_INTF0_VSYNC == (1u << 25));
    CHECK(SHENG_DISP_MDP_IRQ_INTF1_VSYNC == (1u << 27));
}

static void test_panel_init_recovery_and_late_frame_interleavings(void)
{
    // 1. Panel cold-init failure during wake must never mark the display AWAKE; bounded retries stay ASLEEP until MAX_TIMEOUTS.
    struct sheng_disp_exit_result r = sheng_disp_standby_after_exit(SHENG_DISP_ACTION_EXIT_CLKGATE, 0, 1, 0u);
    CHECK(r.next_state == SHENG_DISP_STATE_ASLEEP && r.next_consec_timeouts == 1u && r.need_retry == 1 && r.clear_wait_needed == 0);
    r = sheng_disp_standby_after_exit(SHENG_DISP_ACTION_EXIT_CLKGATE, 0, 1, 1u);
    CHECK(r.next_state == SHENG_DISP_STATE_ASLEEP && r.next_consec_timeouts == 2u && r.need_retry == 1 && r.clear_wait_needed == 0);
    // Recovery succeeds on retry #2 -> AWAKE, resets consec_timeouts, clears wait guard.
    r = sheng_disp_standby_after_exit(SHENG_DISP_ACTION_EXIT_CLKGATE, 1, 0, 2u);
    CHECK(r.next_state == SHENG_DISP_STATE_AWAKE && r.next_consec_timeouts == 0u && r.need_retry == 0 && r.clear_wait_needed == 1);
    // Exhausted retries (3rd consecutive failure) -> FAULTED (wakes waiters, stops retry loop).
    r = sheng_disp_standby_after_exit(SHENG_DISP_ACTION_EXIT_CLKGATE, 0, 1, 2u);
    CHECK(r.next_state == SHENG_DISP_STATE_FAULTED && r.next_consec_timeouts == 3u && r.need_retry == 0 && r.clear_wait_needed == 1);
    // Even if executeExitStandby returned ok=1 somehow while panel_needs_init=1, guard refuses AWAKE.
    r = sheng_disp_standby_after_exit(SHENG_DISP_ACTION_EXIT_SOFT, 1, 1, 0u);
    CHECK(r.next_state == SHENG_DISP_STATE_ASLEEP && r.need_retry == 1 && r.clear_wait_needed == 0);
    // Explicit ABORT_TO_AWAKE always enters FAULTED and clears wait guard.
    r = sheng_disp_standby_after_exit(SHENG_DISP_ACTION_ABORT_TO_AWAKE, 0, 1, 3u);
    CHECK(r.next_state == SHENG_DISP_STATE_FAULTED && r.need_retry == 0 && r.clear_wait_needed == 1);

    // 2. Interleaving A: sleep_quiesce sets inSystemSleep=1 while state==AWAKE; late lockscreen frame arrives before worker runs.
    // wait_awake_plan must return SKIP_FLIP without clearing inSystemSleep, so standby_plan still enters CLKGATE.
    int in_sys_sleep = 1, want_off = 0;
    uint32_t state = SHENG_DISP_STATE_AWAKE;
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_CLKGATE, state, in_sys_sleep) == SHENG_DISP_WAIT_SKIP_FLIP);
    struct sheng_disp_standby_decision d = sheng_disp_standby_plan(SHENG_DISP_MODE_CLKGATE, state, want_off, in_sys_sleep, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_ENTER_CLKGATE && d.next_state == SHENG_DISP_STATE_SLEEPING);

    // 3. Interleaving B: worker is SLEEPING or ASLEEP with inSystemSleep=1; late lockscreen frame arrives.
    // wait_awake_plan returns SKIP_FLIP, inSystemSleep stays 1, standby_plan stays ASLEEP (no redundant wake + 2nd bias cut).
    state = SHENG_DISP_STATE_SLEEPING;
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_CLKGATE, state, in_sys_sleep) == SHENG_DISP_WAIT_SKIP_FLIP);
    state = SHENG_DISP_STATE_ASLEEP;
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_CLKGATE, state, in_sys_sleep) == SHENG_DISP_WAIT_SKIP_FLIP);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_CLKGATE, state, want_off, in_sys_sleep, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_NONE && d.next_state == SHENG_DISP_STATE_ASLEEP);

    // 4. Explicit wake_async (WillNotSleep / HasPoweredOn) clears inSystemSleep=0; next frame wakes display cleanly.
    in_sys_sleep = 0;
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_CLKGATE, state, in_sys_sleep) == SHENG_DISP_WAIT_WAKE);
    d = sheng_disp_standby_plan(SHENG_DISP_MODE_CLKGATE, state, 0, in_sys_sleep, 0u);
    CHECK(d.action == SHENG_DISP_ACTION_EXIT_CLKGATE && d.next_state == SHENG_DISP_STATE_WAKING);

    // 5. Normal screen-off (inSystemSleep=0): awake proceeds, asleep wakes; OFF/AUDIT/FAULTED always proceed.
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_CLKGATE, SHENG_DISP_STATE_AWAKE, 0) == SHENG_DISP_WAIT_PROCEED);
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_OFF, SHENG_DISP_STATE_AWAKE, 1) == SHENG_DISP_WAIT_PROCEED);
    CHECK(sheng_disp_wait_awake_plan(SHENG_DISP_MODE_CLKGATE, SHENG_DISP_STATE_FAULTED, 1) == SHENG_DISP_WAIT_PROCEED);

    // 6. Lock-free MMIO readiness predicate: true only for AWAKE/FAULTED with clocks ungated,
    //    not in system sleep, and hardware audit ready.
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_AWAKE, 0, 0, 1u) == 1);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_FAULTED, 0, 0, 1u) == 1);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_AWAKE, 1, 0, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_AWAKE, 0, 1, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_AWAKE, 0, 0, 0u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_SLEEPING, 0, 0, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_ASLEEP, 0, 0, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_WAKING, 0, 0, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_FAULTED, 1, 0, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_FAULTED, 0, 1, 1u) == 0);
    CHECK(sheng_disp_mmio_ready_state(SHENG_DISP_STATE_FAULTED, 0, 0, 0u) == 0);
}

int main(void)
{
    test_ktz8866_bl_en();
    test_dsi_6g_offsets_and_dcs_packing();
    test_disp_cc_order_and_clock_guard();
    test_standby_fsm_and_formatter();
    test_vblank_constants();
    test_panel_init_recovery_and_late_frame_interleavings();
    printf("display_standby_host: %u checks PASS\n", g_checks);
    return 0;
}
