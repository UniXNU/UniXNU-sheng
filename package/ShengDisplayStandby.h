// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11/C++17 display standby hardware constants, KTZ8866 BL_EN helper, MSM DSI 6G
// CMD DMA short-write packer, DISP_CC CBCR gate ordering, FSM planner, and audit formatter.
// All SM8550 register bases/offsets verified against pinned ianchb/sm8550-mainline @ 42f3b40c
// (sm8550.dtsi, dpu_hw_intf.c, dsi.xml, dsi_cfg.c, dsi_host.c, dsi_manager.c, dispcc-sm8550.c,
// ktz8866.c, panel-novatek-nt36532e.c) and live cd88cc Stage 1B hardware dump.
// Zero kernel dependencies; host-tested by scripts/check-display-standby-host.py.
#ifndef SHENG_DISPLAY_STANDBY_H
#define SHENG_DISPLAY_STANDBY_H
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif
#if defined(KERNEL) || defined(XNU_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ---- KTZ8866A/B WLED backlight driver (I2C 0x11) ----
// LCD_BIAS_CFG1 (0x09, +/-5.8 V AVDD/AVEE) is intentionally NEVER touched in Stages 1A-1D
// so the Novatek NT36532E TDDI SRAM and panel registers survive screen-off / SLEEP_IN.
// The opt-in bias-off standby (TODO-3.3, kern.unixnu_panel_bias_sleep) is ShengPanelPower.cpp's: it cuts the panel's AVDD/AVEE
// enables after SLEEP_IN and re-initializes the panel from cold on the wake; nothing here or in AppleARMBacklight.cpp changes.
#define SHENG_KTZ8866_REG_BRT_LSB       0x04u
#define SHENG_KTZ8866_REG_BRT_MSB       0x05u
#define SHENG_KTZ8866_REG_BL_EN         0x08u
#define SHENG_KTZ8866_BL_EN_BIT         0x40u // BIT(6): WLED boost + backlight enable
#define SHENG_KTZ8866_BL_SINKS_MASK     0x3fu // bits 5:0: 6 LED current sinks (live hw: 0x7f)

static inline uint8_t sheng_ktz8866_bl_en_value(uint8_t initial_reg, int enable)
{
    return enable ? (uint8_t)(initial_reg | SHENG_KTZ8866_BL_EN_BIT)
                  : (uint8_t)(initial_reg & (uint8_t)(~SHENG_KTZ8866_BL_EN_BIT));
}

// ---- SM8550 MDSS / DPU 9.0 MDP / Dual DSI 6G v2.7 / DISP_CC physical map ----
#define SHENG_DISP_MDSS_BASE            UINT64_C(0x0ae00000)
#define SHENG_DISP_MDSS_SIZE            UINT64_C(0x1000)
#define SHENG_DISP_MDP_BASE             UINT64_C(0x0ae01000)
#define SHENG_DISP_MDP_SIZE             UINT64_C(0x8f000)
#define SHENG_DISP_INTF1_OFF            0x35000u
#define SHENG_DISP_INTF2_OFF            0x36000u
#define SHENG_DISP_INTF_TIMING_EN       0x000u
#define SHENG_DISP_INTF_CONFIG          0x004u
#define SHENG_DISP_INTF_HSYNC_CTL       0x008u
#define SHENG_DISP_INTF_VSYNC_PERIOD_F0 0x00cu
#define SHENG_DISP_INTF_COUNT_EN        0x0a8u
#define SHENG_DISP_INTF_FRAME_COUNT     0x0acu
#define SHENG_DISP_INTF_LINE_COUNT      0x0b0u
#define SHENG_DISP_INTF_STATUS          0x26cu
#define SHENG_DISP_INTF_STATUS_ACTIVE   0x00000001u

// SM8550 MDSS / DPU 9.0 INTF_0 (external DP) & INTF_1 (internal DSI) interrupts
// (sm8550.dtsi GIC_SPI 83, mdss.xml +0x10, dpu_hwio.h INTR_EN/STATUS/CLEAR +0x10/+0x14/+0x18,
// dpu_9_0_sm8550.h: INTF_0 underrun=bit 24, vsync=bit 25; INTF_1 vsync=bit 27).
#define SHENG_DISP_MDSS_GIC_INTID        (32u + 83u)
#define SHENG_DISP_MDSS_HW_INTR_STATUS   0x010u
#define SHENG_DISP_MDSS_INTR_MDP         (1u << 0)
#define SHENG_DISP_MDP_INTR_EN           0x010u
#define SHENG_DISP_MDP_INTR_STATUS       0x014u
#define SHENG_DISP_MDP_INTR_CLEAR        0x018u
#define SHENG_DISP_MDP_IRQ_INTF0_UNDERRUN (1u << 24)
#define SHENG_DISP_MDP_IRQ_INTF0_VSYNC   (1u << 25)
#define SHENG_DISP_MDP_IRQ_INTF1_VSYNC   (1u << 27)

// SM8550 MDSS SMMU identity-mapped 32-bit DMA range (NativeUfs.cpp bank 3 l1[2..3]).
#define SHENG_DISP_DMA_IOVA_MIN         UINT64_C(0x80000000)
#define SHENG_DISP_DMA_IOVA_MAX         UINT64_C(0x100000000)

static inline int sheng_disp_dma_pa_valid(uint64_t pa, uint64_t bytes)
{
    if (bytes == 0u || pa < SHENG_DISP_DMA_IOVA_MIN) return 0;
    if (pa > SHENG_DISP_DMA_IOVA_MAX || bytes > SHENG_DISP_DMA_IOVA_MAX - pa) return 0;
    return (pa & 3u) == 0u ? 1 : 0;
}

// SM8550 DSI 6G v2.7.0 (dsi_cfg.c sm8550_dsi_cfg.io_offset = DSI_6G_REG_SHIFT = 4):
// Raw physical +0x000 is 6G_HW_VERSION (0x20070000 on live sheng); every other dsi.xml register lies at offset + 4.
#define SHENG_DISP_DSI0_BASE            UINT64_C(0x0ae94000)
#define SHENG_DISP_DSI1_BASE            UINT64_C(0x0ae96000)
#define SHENG_DISP_DSI_SIZE             UINT64_C(0x400)
#define SHENG_DSI_6G_REG_SHIFT          4u
#define SHENG_DSI_RAW_HW_VERSION        0x000u

// Logical dsi.xml offsets (pass through sheng_dsi_reg_off() for raw MMIO access).
#define SHENG_DSI_XML_CTRL              0x000u
#define SHENG_DSI_XML_STATUS0           0x004u
#define SHENG_DSI_XML_VID_CFG0          0x00cu
#define SHENG_DSI_XML_CMD_DMA_CTRL      0x038u
#define SHENG_DSI_XML_DMA_BASE          0x044u
#define SHENG_DSI_XML_DMA_LEN           0x048u
#define SHENG_DSI_XML_TRIG_DMA          0x08cu
#define SHENG_DSI_XML_LANE_STATUS       0x0a4u
#define SHENG_DSI_XML_LANE_CTRL         0x0a8u
#define SHENG_DSI_XML_INTR_CTRL         0x10cu
#define SHENG_DSI_XML_RESET             0x114u
#define SHENG_DSI_XML_CLK_CTRL          0x118u
#define SHENG_DSI_XML_CLK_STATUS        0x11cu

// DSI_CTRL bits (dsi.xml; live sheng bootloader value: 0x1f7).
#define SHENG_DSI_CTRL_ENABLE           (1u << 0)
#define SHENG_DSI_CTRL_VID_MODE_EN      (1u << 1)
#define SHENG_DSI_CTRL_CMD_MODE_EN      (1u << 2)
#define SHENG_DSI_CTRL_ENGINES_MASK     (SHENG_DSI_CTRL_ENABLE | SHENG_DSI_CTRL_VID_MODE_EN | SHENG_DSI_CTRL_CMD_MODE_EN)

// DSI_STATUS0 bits (dsi.xml).
#define SHENG_DSI_STATUS0_CMD_BUSY      (1u << 0)
#define SHENG_DSI_STATUS0_DMA_BUSY      (1u << 1)
#define SHENG_DSI_STATUS0_VID_BUSY      (1u << 3)
#define SHENG_DSI_STATUS0_ALL_BUSY      0x1fu

// DSI_CMD_DMA_CTRL bits (dsi.xml; live sheng bootloader value: 0x14000000).
#define SHENG_DSI_CMD_DMA_LOW_POWER     (1u << 26)
#define SHENG_DSI_CMD_DMA_FROM_FB       (1u << 28)
#define SHENG_DSI_CMD_DMA_BROADCAST_EN  (1u << 31)

// DSI_INTR_CTRL bits (dsi.xml; odd bits are IRQ masks, even bits are W1C status).
#define SHENG_DSI_IRQ_CMD_DMA_DONE      (1u << 0)
#define SHENG_DSI_IRQ_VIDEO_DONE        (1u << 16)
#define SHENG_DSI_IRQ_MASK_BITS         0x02220202u

// DSI_CLK_CTRL / DSI_CLK_STATUS bits (dsi.xml; live sheng bootloader clk_ctrl=0x23f).
#define SHENG_DSI_CLK_CTRL_ENABLE_CLKS  0x23fu
#define SHENG_DSI_CLK_STATUS_PLL_UNLOCK (1u << 16)

static inline uint32_t sheng_dsi_reg_off(uint32_t xml_offset)
{
    return xml_offset + SHENG_DSI_6G_REG_SHIFT;
}

static inline uint32_t sheng_dsi_ctrl_for_lp_cmd(uint32_t saved_ctrl)
{
    return (saved_ctrl & ~SHENG_DSI_CTRL_VID_MODE_EN) |
           SHENG_DSI_CTRL_ENABLE | SHENG_DSI_CTRL_CMD_MODE_EN;
}

static inline uint32_t sheng_dsi_ctrl_paused(uint32_t saved_ctrl)
{
    return saved_ctrl & ~SHENG_DSI_CTRL_ENGINES_MASK;
}

static inline uint32_t sheng_dsi_intr_clear_word(uint32_t cur_intr, uint32_t clear_status_bits)
{
    /* Preserve IRQ mask bits verbatim; write 1 only to the requested W1C status bits. */
    return (cur_intr & SHENG_DSI_IRQ_MASK_BITS) | (clear_status_bits & ~SHENG_DSI_IRQ_MASK_BITS);
}

// MIPI DSI DCS short write data types and MSM DSI 6G DMA header flags (dsi_host.c:dsi_cmd_dma_add).
#define SHENG_MIPI_DSI_DCS_SHORT_WRITE       0x05u
#define SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM 0x15u
#define SHENG_MIPI_DCS_ENTER_SLEEP_MODE      0x10u
#define SHENG_MIPI_DCS_EXIT_SLEEP_MODE       0x11u
#define SHENG_MIPI_DCS_SET_DISPLAY_OFF       0x28u
#define SHENG_MIPI_DCS_SET_DISPLAY_ON        0x29u
#define SHENG_MSM_DSI_DMA_FLAG_LAST          0x80u
#define SHENG_MSM_DSI_DMA_FLAG_LONG          0x40u
#define SHENG_MSM_DSI_DMA_FLAG_BTA           0x20u

static inline void sheng_dsi_pack_dcs_short(
    uint8_t vc,
    uint8_t cmd,
    int has_param,
    uint8_t param,
    int last_pkt,
    uint8_t out[4])
{
    const uint8_t dt = has_param ? SHENG_MIPI_DSI_DCS_SHORT_WRITE_PARAM
                                 : SHENG_MIPI_DSI_DCS_SHORT_WRITE;
    out[0] = cmd;
    out[1] = has_param ? param : 0u;
    out[2] = (uint8_t)(((vc & 3u) << 6) | (dt & 0x3fu));
    out[3] = last_pkt ? SHENG_MSM_DSI_DMA_FLAG_LAST : 0u;
}

static inline uint32_t sheng_dsi_pack_dcs_short_u32(
    uint8_t vc,
    uint8_t cmd,
    int has_param,
    uint8_t param,
    int last_pkt)
{
    uint8_t b[4];
    sheng_dsi_pack_dcs_short(vc, cmd, has_param, param, last_pkt, b);
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

// ---- SM8550 DISP_CC (dispcc-sm8550.c @ 42f3b40c) ----
#define SHENG_DISP_CC_BASE              UINT64_C(0x0af00000)
#define SHENG_DISP_CC_SIZE              UINT64_C(0x10000)
#define SHENG_DISP_CC_PCLK0_CBCR        0x8004u
#define SHENG_DISP_CC_PCLK1_CBCR        0x8008u
#define SHENG_DISP_CC_MDP_CBCR          0x800cu
#define SHENG_DISP_CC_MDP_LUT_CBCR      0x8018u
#define SHENG_DISP_CC_VSYNC_CBCR        0x8024u
#define SHENG_DISP_CC_BYTE0_CBCR        0x8028u
#define SHENG_DISP_CC_BYTE0_INTF_CBCR   0x802cu
#define SHENG_DISP_CC_BYTE1_CBCR        0x8030u
#define SHENG_DISP_CC_BYTE1_INTF_CBCR   0x8034u
#define SHENG_DISP_CC_ESC0_CBCR         0x8038u
#define SHENG_DISP_CC_ESC1_CBCR         0x803cu
#define SHENG_DISP_CC_AHB_CBCR          0x80a4u // KEEP ON (MMIO access)
#define SHENG_DISP_CC_NON_GDSC_AHB_CBCR 0xc004u // Read-only audit
#define SHENG_DISP_CC_RSCC_AHB_CBCR     0xc00cu // KEEP ON
#define SHENG_DISP_CC_MDSS_GDSC         0x9000u // KEEP ON (power domain)

#define SHENG_DISP_CC_CBCR_ENABLE       0x00000001u
#define SHENG_DISP_CC_CBCR_CLK_OFF      0x80000000u
#define SHENG_DISP_CC_GDSC_PWR_ON       0x80000000u

// Safe gate check before touching MDP/DSI MMIO registers: MDSS_GDSC must be powered on and AHB active.
static inline int sheng_disp_mmio_clocks_ready(uint32_t mdss_gdsc, uint32_t ahb_cbcr)
{
    return ((mdss_gdsc & SHENG_DISP_CC_GDSC_PWR_ON) != 0u) &&
           ((ahb_cbcr & SHENG_DISP_CC_CBCR_CLK_OFF) == 0u);
}

static inline int sheng_disp_cbcr_is_running(uint32_t cbcr)
{
    return ((cbcr & SHENG_DISP_CC_CBCR_ENABLE) != 0u) &&
           ((cbcr & SHENG_DISP_CC_CBCR_CLK_OFF) == 0u);
}

// Stage 1D CBCR gating order (leaf pixel/byte/esc clocks first, MDP core last; never AHB or GDSC).
// Ungating on wake runs in exact reverse order.
// Note: live cd88cc Stage 1B showed mdp_lut=0x0 at boot; saved_cbcr_mask automatically skips
// any branch that was not running at baseline capture.
enum { SHENG_DISP_CC_GATE_COUNT = 11 };

static inline uint32_t sheng_disp_cc_gate_reg(unsigned index)
{
#ifdef __APPLE__
#define SHENG_DS_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_DS_RO_CONST
#endif
    static const uint32_t kGateOrder[SHENG_DISP_CC_GATE_COUNT] SHENG_DS_RO_CONST = {
        SHENG_DISP_CC_PCLK0_CBCR,
        SHENG_DISP_CC_PCLK1_CBCR,
        SHENG_DISP_CC_BYTE0_INTF_CBCR,
        SHENG_DISP_CC_BYTE1_INTF_CBCR,
        SHENG_DISP_CC_BYTE0_CBCR,
        SHENG_DISP_CC_BYTE1_CBCR,
        SHENG_DISP_CC_ESC0_CBCR,
        SHENG_DISP_CC_ESC1_CBCR,
        SHENG_DISP_CC_VSYNC_CBCR,
        SHENG_DISP_CC_MDP_LUT_CBCR,
        SHENG_DISP_CC_MDP_CBCR,
    };
    return index < SHENG_DISP_CC_GATE_COUNT ? kGateOrder[index] : 0u;
}

static inline uint32_t sheng_disp_cc_ungate_reg(unsigned index)
{
    if (index >= SHENG_DISP_CC_GATE_COUNT) return 0u;
    return sheng_disp_cc_gate_reg((SHENG_DISP_CC_GATE_COUNT - 1u) - index);
}

// ---- Display Standby FSM (pure planner for Build 1 audit + Build 2 active standby) ----
enum sheng_disp_standby_mode {
    SHENG_DISP_MODE_OFF     = 0u,
    SHENG_DISP_MODE_AUDIT   = 1u, // Read-only register audit (zero writes)
    SHENG_DISP_MODE_SOFT    = 2u, // Stage 1C: DCS 0x28/0x10 + INTF/DSI pause
    SHENG_DISP_MODE_CLKGATE = 3u, // Stage 1D: Stage 1C + DISP_CC CBCR gate
    SHENG_DISP_MODE_MAX     = 3u,
};

enum sheng_disp_standby_state {
    SHENG_DISP_STATE_AWAKE    = 0u,
    SHENG_DISP_STATE_SLEEPING = 1u,
    SHENG_DISP_STATE_ASLEEP   = 2u,
    SHENG_DISP_STATE_WAKING   = 3u,
    SHENG_DISP_STATE_FAULTED  = 4u,
};

enum sheng_disp_standby_action {
    SHENG_DISP_ACTION_NONE           = 0u,
    SHENG_DISP_ACTION_ENTER_SOFT     = 1u,
    SHENG_DISP_ACTION_ENTER_CLKGATE  = 2u,
    SHENG_DISP_ACTION_EXIT_SOFT      = 3u,
    SHENG_DISP_ACTION_EXIT_CLKGATE   = 4u,
    SHENG_DISP_ACTION_ABORT_TO_AWAKE = 5u,
};

#define SHENG_DISP_STANDBY_MAX_TIMEOUTS 3u
#define SHENG_DISP_STANDBY_DEBOUNCE_MS  500u

struct sheng_disp_standby_decision {
    uint32_t action;
    uint32_t next_state;
};

static inline struct sheng_disp_standby_decision sheng_disp_standby_plan(
    uint32_t mode,
    uint32_t state,
    int want_off,
    int in_system_sleep,
    uint32_t consec_timeouts)
{
    struct sheng_disp_standby_decision d = {SHENG_DISP_ACTION_NONE, state};
    if (state == SHENG_DISP_STATE_FAULTED) {
        return d;
    }
    if (consec_timeouts >= SHENG_DISP_STANDBY_MAX_TIMEOUTS) {
        d.next_state = SHENG_DISP_STATE_FAULTED;
        if (state != SHENG_DISP_STATE_AWAKE) {
            d.action = SHENG_DISP_ACTION_ABORT_TO_AWAKE;
        }
        return d;
    }
    if (mode < SHENG_DISP_MODE_SOFT) {
        // Runtime downgrade from mode 2/3 -> 0/1 while asleep must cleanly wake the display.
        if (state == SHENG_DISP_STATE_ASLEEP || state == SHENG_DISP_STATE_SLEEPING) {
            d.action = SHENG_DISP_ACTION_EXIT_CLKGATE;
            d.next_state = SHENG_DISP_STATE_WAKING;
        }
        return d;
    }
    const int target_sleep = (want_off || in_system_sleep) ? 1 : 0;
    if (target_sleep) {
        if (state == SHENG_DISP_STATE_AWAKE) {
            d.action = (mode >= SHENG_DISP_MODE_CLKGATE) ? SHENG_DISP_ACTION_ENTER_CLKGATE
                                                         : SHENG_DISP_ACTION_ENTER_SOFT;
            d.next_state = SHENG_DISP_STATE_SLEEPING;
        }
    } else {
        if (state == SHENG_DISP_STATE_ASLEEP || state == SHENG_DISP_STATE_SLEEPING) {
            d.action = (mode >= SHENG_DISP_MODE_CLKGATE) ? SHENG_DISP_ACTION_EXIT_CLKGATE
                                                         : SHENG_DISP_ACTION_EXIT_SOFT;
            d.next_state = SHENG_DISP_STATE_WAKING;
        }
    }
    return d;
}

// Outcome of executeExitStandby() on wake: when cold panel init failed (panel_needs_init != 0), never mark the display
// AWAKE on a transient error; stay ASLEEP for bounded recovery retries until SHENG_DISP_STANDBY_MAX_TIMEOUTS.
struct sheng_disp_exit_result {
    uint32_t next_state;
    uint32_t next_consec_timeouts;
    int need_retry;
    int clear_wait_needed;
};

static inline struct sheng_disp_exit_result sheng_disp_standby_after_exit(
    uint32_t action,
    int ok,
    int panel_needs_init,
    uint32_t consec_timeouts)
{
    struct sheng_disp_exit_result r = {SHENG_DISP_STATE_AWAKE, consec_timeouts, 0, 1};
    if (action == SHENG_DISP_ACTION_ABORT_TO_AWAKE) {
        r.next_state = SHENG_DISP_STATE_FAULTED;
        return r;
    }
    if (ok && !panel_needs_init) {
        r.next_state = SHENG_DISP_STATE_AWAKE;
        r.next_consec_timeouts = 0u;
        return r;
    }
    r.next_consec_timeouts = consec_timeouts + 1u;
    if (r.next_consec_timeouts >= SHENG_DISP_STANDBY_MAX_TIMEOUTS) {
        r.next_state = SHENG_DISP_STATE_FAULTED;
        return r;
    }
    if (panel_needs_init) {
        r.next_state = SHENG_DISP_STATE_ASLEEP;
        r.need_retry = 1;
        r.clear_wait_needed = 0;
        return r;
    }
    r.next_state = SHENG_DISP_STATE_AWAKE;
    return r;
}

// Decision for a display flip calling sheng_display_standby_wait_awake(): a late lockscreen frame arriving during
// platform sleep (in_system_sleep != 0) must never cancel in_system_sleep or wake the panel back up; instead the
// caller skips DPU MMIO and retires the swap cleanly until an explicit wake_async() clears in_system_sleep.
enum sheng_disp_wait_action {
    SHENG_DISP_WAIT_PROCEED   = 0u,
    SHENG_DISP_WAIT_WAKE      = 1u,
    SHENG_DISP_WAIT_SKIP_FLIP = 2u,
};

static inline uint32_t sheng_disp_wait_awake_plan(uint32_t mode, uint32_t state, int in_system_sleep)
{
    if (state == SHENG_DISP_STATE_FAULTED || mode < SHENG_DISP_MODE_SOFT) {
        return SHENG_DISP_WAIT_PROCEED;
    }
    if (in_system_sleep) {
        return SHENG_DISP_WAIT_SKIP_FLIP;
    }
    return state == SHENG_DISP_STATE_AWAKE ? SHENG_DISP_WAIT_PROCEED : SHENG_DISP_WAIT_WAKE;
}

// ---- Read-only hardware audit + Stage 1C/1D runtime telemetry snapshot ----
struct sheng_disp_dsi_audit {
    uint32_t hw_version;
    uint32_t ctrl;
    uint32_t status0;
    uint32_t vid_cfg0;
    uint32_t cmd_dma_ctrl;
    uint32_t lane_status;
    uint32_t lane_ctrl;
    uint32_t clk_ctrl;
    uint32_t clk_status;
    uint32_t intr_ctrl;
};

struct sheng_disp_standby_audit {
    uint32_t requested_mode;
    uint32_t active_mode;
    int32_t  stage;          // 0=off, 1=mapped, 2=sampled, 3=active-ready, <0=init error
    uint32_t mmio_ready;     // 1 if MDSS_GDSC PWR_ON && AHB !CLK_OFF
    uint32_t samples;
    // DISP_CC
    uint32_t mdss_gdsc;
    uint32_t ahb;
    uint32_t non_gdsc_ahb;
    uint32_t rscc_ahb;
    uint32_t mdp;
    uint32_t mdp_lut;
    uint32_t vsync;
    uint32_t pclk[2];
    uint32_t byte_clk[2];
    uint32_t byte_intf[2];
    uint32_t esc[2];
    // MDP / INTF1 & INTF2
    uint32_t mdp_version;
    uint32_t intf_timing_en[2];
    uint32_t intf_status[2];
    uint32_t intf_frame_count[2];
    uint32_t intf_line_count[2];
    uint32_t intf_hsync[2];
    uint32_t intf_vsync_period[2];
    // DSI0 (master) & DSI1 (slave)
    struct sheng_disp_dsi_audit dsi[2];
    // Stage 1C/1D runtime counters
    uint32_t fsm_state;
    uint32_t clocks_gated;
    uint32_t sleeps;
    uint32_t wakes;
    uint32_t dcs_tx_ok;
    uint32_t dcs_tx_fail;
    uint32_t intf_stop_fail;
    uint32_t intf_start_fail;
    uint32_t clk_gates;
    uint32_t clk_ungates;
    uint32_t clk_fail;
    uint32_t consec_timeouts;
    int32_t  last_err;
    uint32_t last_dcs_us;
    uint32_t last_wake_ms;
    uint32_t dma_pa;
    uint32_t saved_cbcr_mask;
    // Hardware DPU VBlank IRQ telemetry
    uint32_t vblank_enabled;
    uint32_t vblank_armed;
    uint32_t vblank_suspended;
    uint32_t vblank_faulted;
    uint32_t vblank_spurious;
    uint64_t vblank_irqs;
};

enum { SHENG_DISP_STANDBY_DIAG_ROWS = 6 };

static inline unsigned sheng_disp_standby_format_row(
    const struct sheng_disp_standby_audit *a,
    unsigned row_index,
    char *out,
    size_t cap)
{
    if (!a || !out || cap == 0) return 0u;
    int n = 0;
    if (row_index == 0u) {
        n = snprintf(out, cap,
            "[disp standby] req=%u mode=%u st=%d rdy=%u n=%u gdsc=0x%x ahb=0x%x rscc=0x%x mdp=0x%x lut=0x%x vs=0x%x pclk=%x/%x byte=%x/%x bintf=%x/%x esc=%x/%x",
            a->requested_mode, a->active_mode, a->stage, a->mmio_ready, a->samples,
            a->mdss_gdsc, a->ahb, a->rscc_ahb, a->mdp, a->mdp_lut, a->vsync,
            a->pclk[0], a->pclk[1], a->byte_clk[0], a->byte_clk[1],
            a->byte_intf[0], a->byte_intf[1], a->esc[0], a->esc[1]);
    } else if (row_index == 1u) {
        n = snprintf(out, cap,
            "[disp intf] mdp_ver=0x%x i1:en=0x%x st=0x%x fc=%u lc=%u hs=0x%x vp=%u | i2:en=0x%x st=0x%x fc=%u lc=%u",
            a->mdp_version,
            a->intf_timing_en[0], a->intf_status[0], a->intf_frame_count[0], a->intf_line_count[0],
            a->intf_hsync[0], a->intf_vsync_period[0],
            a->intf_timing_en[1], a->intf_status[1], a->intf_frame_count[1], a->intf_line_count[1]);
    } else if (row_index == 2u || row_index == 3u) {
        const unsigned idx = row_index - 2u;
        const struct sheng_disp_dsi_audit *d = &a->dsi[idx];
        n = snprintf(out, cap,
            "[disp dsi%u] ver=0x%x ctrl=0x%x st0=0x%x vid0=0x%x dma=0x%x lane_st=0x%x lane_ctl=0x%x clk_ctl=0x%x clk_st=0x%x intr=0x%x",
            idx, d->hw_version, d->ctrl, d->status0, d->vid_cfg0, d->cmd_dma_ctrl,
            d->lane_status, d->lane_ctrl, d->clk_ctrl, d->clk_status, d->intr_ctrl);
    } else if (row_index == 4u) {
        n = snprintf(out, cap,
            "[disp pm] fsm=%u gated=%u slp=%u wk=%u dcs=%u/%u intf_f=%u/%u clk=%u/%u/%u to=%u err=%d dcs_us=%u wk_ms=%u dma=0x%x cbcr=0x%x",
            a->fsm_state, a->clocks_gated, a->sleeps, a->wakes, a->dcs_tx_ok, a->dcs_tx_fail,
            a->intf_stop_fail, a->intf_start_fail, a->clk_gates, a->clk_ungates, a->clk_fail,
            a->consec_timeouts, a->last_err, a->last_dcs_us, a->last_wake_ms,
            a->dma_pa, a->saved_cbcr_mask);
    } else if (row_index == 5u) {
        n = snprintf(out, cap,
            "[disp vblank] en=%u armed=%u susp=%u fault=%u irqs=%llu spur=%u",
            a->vblank_enabled, a->vblank_armed, a->vblank_suspended, a->vblank_faulted,
            (unsigned long long)a->vblank_irqs, a->vblank_spurious);
    } else {
        return 0u;
    }
    if (n <= 0) {
        out[0] = '\0';
        return 0u;
    }
    return (size_t)n >= cap ? (unsigned)(cap - 1u) : (unsigned)n;
}

static inline int sheng_disp_mmio_ready_state(uint32_t state, int in_system_sleep,
                                              int clocks_gated, uint32_t audit_mmio_ready)
{
    if (in_system_sleep || clocks_gated || !audit_mmio_ready) return 0;
    return (state == SHENG_DISP_STATE_AWAKE || state == SHENG_DISP_STATE_FAULTED) ? 1 : 0;
}

void sheng_display_standby_probe(void) __attribute__((weak_import));
unsigned sheng_display_standby_diag_row(unsigned index, char *row, unsigned size) __attribute__((weak_import));
int sheng_display_standby_control(int set, int value) __attribute__((weak_import));
void sheng_display_standby_notify(bool off) __attribute__((weak_import));
bool sheng_display_standby_wait_awake(void) __attribute__((weak_import));
bool sheng_display_standby_mmio_ready(void) __attribute__((weak_import));
bool sheng_display_standby_clocks_gated(void) __attribute__((weak_import));
bool sheng_display_standby_mmio_enter(void) __attribute__((weak_import));
void sheng_display_standby_mmio_exit(void) __attribute__((weak_import));
void sheng_display_standby_sleep_quiesce(void) __attribute__((weak_import));
void sheng_display_standby_wake_async(void) __attribute__((weak_import));
void sheng_touch_post_display_wake(void) __attribute__((weak_import));
int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) __attribute__((weak_import));
// ShengPanelRate.cpp's way to the internal display's registers (block 0 MDP, 1 and 2 the DSI controllers): between a successful enter and
// its leave the display is awake with its clocks on, and no standby transition starts.
int sheng_display_live_enter(void);
void sheng_display_live_leave(void);
uint32_t sheng_display_live_read(unsigned block, uint32_t offset);
void sheng_display_live_write(unsigned block, uint32_t offset, uint32_t value);
void sheng_panel_rate_probe(void);
void sheng_panel_rate_recheck(void);
void sheng_dpu_vblank_arm(bool enable) __attribute__((weak_import));
uint64_t sheng_dpu_vblank_last_abs(void) __attribute__((weak_import));

#ifdef __cplusplus
}
#endif
#endif
