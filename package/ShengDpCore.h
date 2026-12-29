// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11/C++17 DisplayPort Alt-Mode, FSA4480/PS5169 mux planner, DPCD/EDID
// parser, and SM8550 hardware constants for Xiaomi Pad 6S Pro (sheng).
//
// SM8550 register bases and offsets verified against mainline Linux:
//   - arch/arm64/boot/dts/qcom/sm8550.dtsi (mdss_dp0 @ 0x0ae90000, usb_dp_qmpphy @ 0x088e8000, i2c_hub_2 @ 0x00988000)
//   - ianchb/sm8550-mainline arch/arm64/boot/dts/qcom/sm8550-xiaomi-sheng.dts (ps5169 @ i2c0 0x28, fsa4480 @ i2c_hub_2 0x42)
//   - drivers/clk/qcom/dispcc-sm8550.c (DISP_CC_MDSS_DPTX0_* & MDSS_GDSC)
//   - drivers/gpu/drm/msm/dp/dp_reg.h
//   - drivers/phy/qualcomm/phy-qcom-qmp-combo.c (sm8550_usb3dpphy_cfg, qmp_combo_offsets_v3, qmp_v4_dp_aux_init)
//   - drivers/soc/qcom/pmic_glink_altmode.c
//   - drivers/usb/typec/mux/fsa4480.c & ps5169.c
// Architecture inspired by breezeczz/UniXNU-caihong (PadDp / PadExternalDisplay).
// Zero kernel dependencies; host-tested by package/tests/sheng_dp_core_host.c.
#ifndef SHENG_DP_CORE_H
#define SHENG_DP_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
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

// ---- PMIC GLINK AltMode protocol (owner 32780 on PMIC_RTR_ADSP_APPS) ----
#define SHENG_DP_ALTMODE_OWNER          32780u
#define SHENG_DP_ALTMODE_MSG_REQ_RESP   1u
#define SHENG_DP_ALTMODE_MSG_NOTIFY     2u
#define SHENG_DP_ALTMODE_OP_SC8180X_IND 0x13u
#define SHENG_DP_ALTMODE_OP_WRITE_REQ   0x15u
#define SHENG_DP_ALTMODE_OP_NOTIFY_IND  0x16u
#define SHENG_DP_ALTMODE_CMD_PAN_EN     0x10u
#define SHENG_DP_ALTMODE_CMD_PAN_ACK    0x11u
#define SHENG_DP_ALTMODE_REQ_BYTES      24u

#define SHENG_DP_SVID                   0xff01u
#define SHENG_DP_MUX_NO_CONN            0u
#define SHENG_DP_MUX_USB3_ONLY          1u
#define SHENG_DP_MUX_DP4LN              2u
#define SHENG_DP_MUX_USB3_DP            3u
#define SHENG_DP_MUX_TUNNELING          4u

#define SHENG_DP_ORI_NORMAL             0u
#define SHENG_DP_ORI_REVERSE            1u
#define SHENG_DP_ORI_NONE               2u

#define SHENG_DP_PIN_HPD_OUT            0u
#define SHENG_DP_PIN_A                  1u
#define SHENG_DP_PIN_B                  2u
#define SHENG_DP_PIN_C                  3u
#define SHENG_DP_PIN_D                  4u
#define SHENG_DP_PIN_E                  5u
#define SHENG_DP_PIN_F                  6u

// ---- Board I2C Type-C mux / retimer (sheng) ----
// FSA4480 on i2c_hub_2 (0x00988000, shared with ktz8866b backlight @ 0x11)
#define SHENG_FSA4480_I2C_ADDR          0x42u
#define SHENG_FSA4480_REG_DEVICE_ID     0x00u
#define SHENG_FSA4480_REG_SWITCH_ENABLE 0x04u
#define SHENG_FSA4480_REG_SWITCH_SELECT 0x05u
#define SHENG_FSA4480_REG_SWITCH_STAT1  0x07u
#define SHENG_FSA4480_ENABLE_DEVICE     0x80u
#define SHENG_FSA4480_ENABLE_SBU        0x60u
#define SHENG_FSA4480_ENABLE_USB        0x18u
#define SHENG_FSA4480_SEL_SBU_REVERSE   0x60u
#define SHENG_FSA4480_SEL_USB           0x18u

// PS5169 retimer on i2c0 (0x00a80000, reset TLMM GPIO 7 active-low)
#define SHENG_PS5169_I2C_ADDR           0x28u
#define SHENG_PS5169_REG_MODE           0x40u
#define SHENG_PS5169_REG_DP_CFG0        0xa0u
#define SHENG_PS5169_REG_DP_CFG1        0xa1u
#define SHENG_PS5169_REG_CHIP_ID        0xacu
#define SHENG_PS5169_CHIP_ID            0x6987u

enum ShengPs5169Mode {
    SHENG_PS5169_SAFE    = 0,
    SHENG_PS5169_USB     = 1,
    SHENG_PS5169_DP4     = 2,
    SHENG_PS5169_USB_DP2 = 3
};

// ---- SM8550 QMP v6 Combo PHY (0x088e8000, size 0x3000, qmp_combo_offsets_v3) ----
#define SHENG_QMP_PHY_BASE              UINT64_C(0x088e8000)
#define SHENG_QMP_PHY_SIZE              UINT64_C(0x3000)
#define SHENG_QMP_COM_OFF               0x0000u
#define SHENG_QMP_DP_SERDES_OFF         0x2000u
#define SHENG_QMP_DP_TX0_OFF            0x2200u
#define SHENG_QMP_DP_TX1_OFF            0x2600u
#define SHENG_QMP_DP_PHY_OFF            0x2a00u

// QMP COM registers (relative to SHENG_QMP_COM_OFF)
#define SHENG_QMP_COM_PHY_MODE_CTRL     0x000u
#define SHENG_QMP_COM_SW_RESET          0x004u
#define SHENG_QMP_COM_POWER_DOWN_CTRL   0x008u
#define SHENG_QMP_COM_SWI_CTRL          0x00cu
#define SHENG_QMP_COM_TYPEC_CTRL        0x010u
#define SHENG_QMP_COM_RESET_OVRD_CTRL   0x01cu

// QMP DP SERDES / TX / DP PHY registers (verified against Linux phy-qcom-qmp-dp-phy{,-v4,-v6}.h & com/txrx-v6.h)
#define SHENG_QMP_SERDES_BIAS_CLKBUF    0x0dcu
#define SHENG_QMP_SERDES_RESETSM_CNTRL  0x118u
#define SHENG_QMP_SERDES_CMN_STATUS     0x1d0u
#define SHENG_QMP_SERDES_C_READY_STATUS 0x1f8u

#define SHENG_QMP_TX_EMP_POST1_LVL      0x00cu
#define SHENG_QMP_TX_DRV_LVL            0x014u
#define SHENG_QMP_TX_TRANS_BIAS_EN      0x054u
#define SHENG_QMP_TX_HIGHZ_DRVR_EN      0x058u
#define SHENG_QMP_TX_POL_INV            0x05cu

#define SHENG_QMP_DP_PHY_CFG            0x010u
#define SHENG_QMP_DP_PHY_CFG1           0x014u
#define SHENG_QMP_DP_PHY_PD_CTL         0x018u
#define SHENG_QMP_DP_PHY_MODE           0x01cu
#define SHENG_QMP_DP_PHY_AUX_CFG0       0x020u
#define SHENG_QMP_DP_PHY_AUX_CFG1       0x024u
#define SHENG_QMP_DP_PHY_AUX_CFG2       0x028u
#define SHENG_QMP_DP_PHY_AUX_CFG3       0x02cu
#define SHENG_QMP_DP_PHY_AUX_CFG4       0x030u
#define SHENG_QMP_DP_PHY_AUX_CFG5       0x034u
#define SHENG_QMP_DP_PHY_AUX_CFG6       0x038u
#define SHENG_QMP_DP_PHY_AUX_CFG7       0x03cu
#define SHENG_QMP_DP_PHY_AUX_CFG8       0x040u
#define SHENG_QMP_DP_PHY_AUX_CFG9       0x044u
#define SHENG_QMP_DP_PHY_AUX_INT_MASK   0x054u
#define SHENG_QMP_DP_PHY_AUX_INT_CLR    0x058u
#define SHENG_QMP_DP_PHY_VCO_DIV        0x070u
#define SHENG_QMP_DP_PHY_TX01_LANE_CTL  0x078u
#define SHENG_QMP_DP_PHY_TX23_LANE_CTL  0x09cu
#define SHENG_QMP_DP_PHY_SPARE0         0x0c8u
#define SHENG_QMP_DP_PHY_AUX_INT_STAT   0x0e0u
#define SHENG_QMP_DP_PHY_STATUS         0x0e4u

// ---- SM8550 GCC / DISPCC DPTX0 clocks (dispcc-sm8550.c) ----
#define SHENG_GCC_USB3_COM_AUX_PA       UINT64_C(0x00139000)
#define SHENG_GCC_USB3_COM_AUX_OFF      0x060u
#define SHENG_DISPCC_BASE               UINT64_C(0x0af00000)
#define SHENG_DISPCC_SIZE               UINT64_C(0x10000)
#define SHENG_DISPCC_DPTX0_LINK_CBCR    0x8040u
#define SHENG_DISPCC_DPTX0_ROUTER_CBCR  0x8044u
#define SHENG_DISPCC_DPTX0_INTF_CBCR    0x8048u
#define SHENG_DISPCC_DPTX0_CRYPTO_CBCR  0x804cu
#define SHENG_DISPCC_DPTX0_PIXEL0_CBCR  0x8050u
#define SHENG_DISPCC_DPTX0_AUX_CBCR     0x8058u
#define SHENG_DISPCC_DPTX0_LINK_RCG     0x8170u
#define SHENG_DISPCC_DPTX0_LINK_DIV     0x8188u
#define SHENG_DISPCC_DPTX0_PIXEL0_RCG   0x818cu
#define SHENG_DISPCC_DPTX0_AUX_RCG      0x81bcu
#define SHENG_DISPCC_MDSS_GDSC          0x9000u

// ---- SM8550 DisplayPort 1.4 Controller (mdss_dp0 @ 0x0ae90000, sm8550.dtsi) ----
#define SHENG_DP_MMIO_BASE              UINT64_C(0x0ae90000)
#define SHENG_DP_MMIO_SIZE              UINT64_C(0x2000)
#define SHENG_DP_AHB_OFF                0x0000u
#define SHENG_DP_AUX_OFF                0x0200u
#define SHENG_DP_LINK_OFF               0x0400u
#define SHENG_DP_P0_OFF                 0x1000u
#define SHENG_DP_P1_OFF                 0x1400u

// DP AHB offsets (relative to SHENG_DP_AHB_OFF)
#define SHENG_DP_HW_VERSION             0x000u
#define SHENG_DP_SW_RESET               0x010u
#define SHENG_DP_PHY_CTRL               0x014u
#define SHENG_DP_INTR_STATUS            0x020u
#define SHENG_DP_INTR_STATUS2           0x024u

// DP AUX offsets (relative to SHENG_DP_AUX_OFF)
#define SHENG_DP_HPD_CTRL               0x000u
#define SHENG_DP_HPD_INT_MASK           0x00cu
#define SHENG_DP_HPD_REFTIMER           0x018u
#define SHENG_DP_HPD_EVENT_TIME_0       0x01cu
#define SHENG_DP_HPD_EVENT_TIME_1       0x020u
#define SHENG_DP_AUX_CTRL               0x030u
#define SHENG_DP_AUX_DATA               0x034u
#define SHENG_DP_AUX_TRANS_CTRL         0x038u
#define SHENG_DP_AUX_TIMEOUT_CNT        0x03cu
#define SHENG_DP_AUX_LIMITS             0x040u

// DP LINK offsets (relative to SHENG_DP_LINK_OFF = 0x0400, Linux dp_reg.h)
#define SHENG_DP_MAINLINK_CTRL          0x000u
#define SHENG_DP_STATE_CTRL             0x004u
#define SHENG_DP_CONFIG_CTRL            0x008u
#define SHENG_DP_SW_MVID                0x010u
#define SHENG_DP_SW_NVID                0x018u
#define SHENG_DP_TOTAL_HOR_VER          0x01cu
#define SHENG_DP_START_HOR_VER          0x020u
#define SHENG_DP_HSYNC_VSYNC_POL        0x024u
#define SHENG_DP_ACTIVE_HOR_VER         0x028u
#define SHENG_DP_MISC1_MISC0            0x02cu
#define SHENG_DP_VALID_BOUNDARY         0x030u
#define SHENG_DP_VALID_BOUNDARY2        0x034u
#define SHENG_DP_LANE_MAPPING           0x038u
#define SHENG_DP_MAINLINK_READY         0x040u
#define SHENG_DP_MAINLINK_LEVELS        0x044u
#define SHENG_DP_TU                     0x04cu
#define SHENG_DP_HBR2_SCRAM_RESET       0x054u
#define SHENG_DP_MISR_CTRL              0x0d0u
#define SHENG_DP_MISR_R                 0x0d4u
#define SHENG_DP_MISR_G                 0x0d8u
#define SHENG_DP_MISR_B                 0x0dcu
#define SHENG_DP_SRC_CRC_RG             0x154u
#define SHENG_DP_SRC_CRC_B              0x158u
#define SHENG_DP_SRC_CRC_CTRL           0x15cu
#define SHENG_DP_COMP_MODE_CTRL         0x180u

// DP P0 offsets (relative to SHENG_DP_P0_OFF = 0x1000)
#define SHENG_DP_P0_BIST_ENABLE         0x000u
#define SHENG_DP_P0_TIMING_ENG_EN       0x010u
#define SHENG_DP_P0_INTF_CONFIG         0x014u
#define SHENG_DP_P0_INTF_HSYNC_CTL      0x018u
#define SHENG_DP_P0_INTF_VSYNC_PER_F0   0x01cu
#define SHENG_DP_P0_INTF_VSYNC_PER_F1   0x020u
#define SHENG_DP_P0_INTF_VSYNC_PW_F0    0x024u
#define SHENG_DP_P0_INTF_VSYNC_PW_F1    0x028u
#define SHENG_DP_P0_DISP_VSTART_F0      0x02cu
#define SHENG_DP_P0_DISP_VSTART_F1      0x030u
#define SHENG_DP_P0_DISP_VEND_F0        0x034u
#define SHENG_DP_P0_DISP_VEND_F1        0x038u
#define SHENG_DP_P0_ACTIVE_VSTART_F0    0x03cu
#define SHENG_DP_P0_ACTIVE_VSTART_F1    0x040u
#define SHENG_DP_P0_ACTIVE_VEND_F0      0x044u
#define SHENG_DP_P0_ACTIVE_VEND_F1      0x048u
#define SHENG_DP_P0_DISP_HCTL           0x04cu
#define SHENG_DP_P0_ACTIVE_HCTL         0x050u
#define SHENG_DP_P0_POLARITY_CTL        0x058u
#define SHENG_DP_P0_TPG_MAIN_CTRL       0x060u
#define SHENG_DP_P0_TPG_VIDEO_CFG       0x064u
#define SHENG_DP_P0_DSC_DTO             0x07cu
#define SHENG_DP_P0_STREAM_CFG          0x088u

#define SHENG_DP_LANE_MAP_STRAIGHT      0xe4u
#define SHENG_DP_LANE_MAP_REVERSED      0x1bu

// DP INTR_STATUS bits (status = bit 3*k, ack = bit 3*k+1, mask = bit 3*k+2)
#define SHENG_DP_INTR_AUX_DONE          (1u << 3)
#define SHENG_DP_INTR_WRONG_ADDR        (1u << 6)
#define SHENG_DP_INTR_TIMEOUT           (1u << 9)
#define SHENG_DP_INTR_NACK_DEFER        (1u << 12)
#define SHENG_DP_INTR_WRONG_CNT         (1u << 15)
#define SHENG_DP_INTR_I2C_NACK          (1u << 18)
#define SHENG_DP_INTR_I2C_DEFER         (1u << 21)
#define SHENG_DP_INTR_AUX_ERR           (1u << 27)
#define SHENG_DP_INTR_AUX_ALL           (SHENG_DP_INTR_AUX_DONE | SHENG_DP_INTR_WRONG_ADDR | \
                                         SHENG_DP_INTR_TIMEOUT | SHENG_DP_INTR_NACK_DEFER | \
                                         SHENG_DP_INTR_WRONG_CNT | SHENG_DP_INTR_I2C_NACK | \
                                         SHENG_DP_INTR_I2C_DEFER | SHENG_DP_INTR_AUX_ERR)

// ---- SM8550 DPU 9.0 External Scanout Pipeline (verified against Linux dpu_9_0_sm8550.h) ----
// All offsets are relative to MDSS base 0x0ae00000 (= catalog MDP offset + 0x1000).
// 100% disjoint from internal Dual-DSI (CTL_0=0x16000, VIG0-1, DMA0-1, LM_0-1, PP_0-1, INTF_1-2).
#define SHENG_DPU_MDSS_BASE             UINT64_C(0x0ae00000)
#define SHENG_DPU_MDSS_SIZE             UINT64_C(0x80000)
#define SHENG_DPU_VIG0                  0x05000u // Read-only QoS/LUT/CDP/CLK source from firmware
#define SHENG_DPU_CTL1                  0x17000u // CTL_1 (catalog 0x16000 + 0x1000)
#define SHENG_DPU_DMA4                  0x2d000u // SSPP_DMA4 (catalog 0x2c000 + 0x1000, len 0x344)
#define SHENG_DPU_DMA5                  0x2f000u // SSPP_DMA5 (catalog 0x2e000 + 0x1000, len 0x344)
#define SHENG_DPU_INTF0                 0x35000u // INTF_0 (INTF_DP, catalog 0x34000 + 0x1000)
#define SHENG_DPU_INTF_TIMING_EN        0x000u   // INTF_TIMING_ENGINE_EN
#define SHENG_DPU_INTF_STATUS           0x26cu   // INTF_STATUS (bit 0 = ACTIVE)
#define SHENG_DPU_INTF_STATUS_ACTIVE    0x00000001u
#define SHENG_DPU_LM4                   0x49000u // LM_4 (catalog 0x48000 + 0x1000)
#define SHENG_DPU_LM5                   0x4a000u // LM_5 (catalog 0x49000 + 0x1000)
#define SHENG_DPU_MERGE3D2              0x51000u // MERGE_3D_2 (catalog 0x50000 + 0x1000)
#define SHENG_DPU_PP4                   0x6e000u // PINGPONG_4 (catalog 0x6d000 + 0x1000)
#define SHENG_DPU_PP5                   0x6f000u // PINGPONG_5 (catalog 0x6e000 + 0x1000)

// CTL_1 flush bits (verified against mainline Linux dpu_hw_ctl.c)
#define SHENG_DPU_FLUSH_LM4             (1u << 10)
#define SHENG_DPU_FLUSH_DMA4            (1u << 13)
#define SHENG_DPU_FLUSH_DMA5            (1u << 14)
#define SHENG_DPU_FLUSH_CTL             (1u << 17)
#define SHENG_DPU_FLUSH_LM5             (1u << 20)
#define SHENG_DPU_FLUSH_MERGE3D         (1u << 23)
#define SHENG_DPU_FLUSH_PERIPH          (1u << 30)
#define SHENG_DPU_FLUSH_INTF            (1u << 31)

// SM8550 DPU 9.0 SSPP (DMA4/DMA5) register offsets & UBWC 4.0 bitfields
// (strictly aligned with ShengDpu9Backend.cpp and mainline dpu_hw_sspp.c).
#define SHENG_DPU_SSPP_SRC_SIZE          0x000u
#define SHENG_DPU_SSPP_SRC_IMG_SIZE      0x004u
#define SHENG_DPU_SSPP_SRC_XY            0x008u
#define SHENG_DPU_SSPP_OUT_SIZE          0x00cu
#define SHENG_DPU_SSPP_OUT_XY            0x010u
#define SHENG_DPU_SSPP_SRC0_ADDR         0x014u
#define SHENG_DPU_SSPP_SRC1_ADDR         0x018u
#define SHENG_DPU_SSPP_SRC2_ADDR         0x01cu
#define SHENG_DPU_SSPP_SRC3_ADDR         0x020u
#define SHENG_DPU_SSPP_SRC_YSTRIDE0      0x024u
#define SHENG_DPU_SSPP_SRC_YSTRIDE1      0x028u
#define SHENG_DPU_SSPP_SRC_FORMAT        0x030u
#define SHENG_DPU_SSPP_SRC_UNPACK_PAT    0x034u
#define SHENG_DPU_SSPP_SRC_OP_MODE       0x038u
#define SHENG_DPU_SSPP_SRC_CONST_COLOR   0x03cu
#define SHENG_DPU_SSPP_UBWC_STATIC_CTRL  0x044u
#define SHENG_DPU_SSPP_FETCH_CONFIG      0x048u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C0_LR  0x100u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C0_TB  0x104u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C0_REQ 0x108u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C1_LR  0x110u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C1_TB  0x114u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C1_REQ 0x118u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C3_LR  0x120u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C3_TB  0x124u
#define SHENG_DPU_SSPP_SW_PIX_EXT_C3_REQ 0x128u
#define SHENG_DPU_SSPP_UBWC_ERROR_STATUS 0x138u

#define SHENG_DPU_FETCH_CFG_RESET        0x00000087u
#define SHENG_DPU_OP_BWC_EN              (1u << 0)
#define SHENG_DPU_OP_SOLID_FILL          (1u << 22)
#define SHENG_DPU_OP_PE_OVERRIDE         (1u << 31)
#define SHENG_DPU_FMT_BGRA8888           0x000237ffu
#define SHENG_DPU_FMT_UBWC_FETCH         (2u << 30)
#define SHENG_DPU_UNPACK_BGRA            0x03020001u
#define SHENG_DPU_UNPACK_UBWC_WZYX       0x03010002u
#define SHENG_DPU_UBWC_STATIC_RGB40      (1u << 30)
#define SHENG_DPU_UBWC_ERR_CLEAR         (1u << 31)
#define SHENG_DPU_UBWC_DEFAULT_HBB       16u

// ---- Structures ----

enum ShengDpAltDecodeResult {
    SHENG_DP_ALT_IGNORED = 0,
    SHENG_DP_ALT_ACK     = 1,
    SHENG_DP_ALT_NOTIFY  = 2
};

struct ShengDpAltmodeEvent {
    uint16_t svid;
    uint16_t vid;
    uint8_t  port_idx;
    uint8_t  orientation; // 0=normal(CC1), 1=reverse(CC2), 2=none
    uint8_t  mux_ctrl;    // 0=NO_CONN, 1=USB3_ONLY, 2=DP4LN, 3=USB3_DP, 4=TUNNELING
    uint8_t  pin_assign;  // DPAM_HPD_* (0..6)
    uint8_t  hpd_state;   // 0 or 1
    uint8_t  hpd_irq;     // 0 or 1
    uint8_t  is_legacy;   // 1 if decoded from SC8180X_NOTIFY_IND (0x13)
};

struct ShengDpRegWrite {
    uint8_t reg;
    uint8_t val;
};

struct ShengDpFsaPlan {
    uint8_t need_pre_disable;
    uint8_t pre_enable;
    uint8_t sel;
    uint8_t enable;
    uint8_t need_post_delay;
};

struct ShengDpDpcdCaps {
    uint8_t  rev;
    uint8_t  bw_code;
    uint32_t max_link_rate_khz;
    uint8_t  max_lanes;
    uint8_t  enhanced_frame;
    uint8_t  tps3_supported;
    uint8_t  tps4_supported;
    uint8_t  downspread;
    uint8_t  downstream_present;
};

#define SHENG_DP_MAX_MODES 16u

struct ShengDpTiming {
    uint32_t pixel_clock_khz;
    uint16_t h_active;
    uint16_t h_blank;
    uint16_t h_front_porch;
    uint16_t h_sync_width;
    uint16_t v_active;
    uint16_t v_blank;
    uint16_t v_front_porch;
    uint16_t v_sync_width;
    uint16_t refresh_hz;
    uint8_t  h_sync_neg;
    uint8_t  v_sync_neg;
    uint8_t  preferred;
};

struct ShengDpEdidInfo {
    uint8_t  valid;
    char     mfg[4];
    uint16_t product_id;
    uint8_t  width_cm;
    uint8_t  height_cm;
    char     name[16];
    uint8_t  audio_supported;
    uint8_t  audio_max_ch;
    uint8_t  audio_lpcm_48k;
    uint8_t  mode_count;
    struct ShengDpTiming modes[SHENG_DP_MAX_MODES];
};

struct ShengDpTuParams {
    uint32_t tu_size;
    uint32_t valid_upper;
    uint32_t delay_start;
    uint32_t valid_boundary;
    uint32_t valid_boundary2;
    uint32_t mvid;
    uint32_t nvid;
};

struct ShengDpDpuPlan {
    uint32_t width;
    uint32_t height;
    uint8_t  dual_lm;
    uint32_t slice_left;
    uint32_t slice_right;
    uint32_t h_total_wide;
    uint32_t v_total;
    uint32_t hsync_ctl;
    uint32_t vsync_per_f0;
    uint32_t vsync_pw_f0;
    uint32_t disp_hctl;
    uint32_t disp_vstart_f0;
    uint32_t disp_vend_f0;
    uint32_t act_vstart_f0;
    uint32_t act_vend_f0;
    uint32_t pol_ctl;
    uint32_t fetch_pipe_active;
    uint32_t merge_3d_active;
    uint32_t ctl_flush_start;
    uint32_t ctl_flush_flip;
};

struct ShengDpUbwc {
    uint8_t  active;
    uint32_t pixel_offset;
    uint32_t pixel_pitch;
    uint32_t flag_pitch;
    uint32_t total_bytes;
};

struct ShengDpSsppFrameRegs {
    uint32_t src_size;
    uint32_t src_img_size;
    uint32_t src_xy;
    uint32_t out_size;
    uint32_t out_xy;
    uint32_t src0_addr;
    uint32_t src1_addr;
    uint32_t src2_addr;
    uint32_t src3_addr;
    uint32_t ystride0;
    uint32_t ystride1;
    uint32_t src_format;
    uint32_t unpack_pattern;
    uint32_t op_mode;
    uint32_t const_color;
    uint32_t ubwc_static_ctrl;
    uint32_t fetch_config;
    uint32_t pe_req_size;
    uint8_t  ubwc_active;
};

struct ShengDpStatusSnapshot {
    uint8_t  enabled;
    uint8_t  dp_level;       // boot-arg dp=<1|2|3>
    uint8_t  stage;          // 0=off, 1=idle, 2=altmode_rx, 3=mux_ready, 4=aux_ready, 5=edid_ready, 6=trained, 7=streaming
    uint8_t  alt_valid;
    uint8_t  dp_active;
    uint8_t  four_lane;
    uint8_t  reverse;
    uint8_t  hpd_state;
    uint8_t  pin_assign;
    uint8_t  mux_ctrl;
    uint16_t svid;
    uint32_t alt_count;
    // PMIC GLINK AltMode PAN handshake telemetry
    uint8_t  pan_en_sent;
    uint8_t  pan_en_acked;
    uint8_t  pan_en_retries;
    uint32_t pan_rx_count;
    uint32_t pan_ack_sent;
    uint32_t pan_last_op;
    uint32_t pan_last_len;
    uint32_t pan_last_res;
    uint8_t  fsa_ok;
    uint8_t  fsa_id;
    uint8_t  ps5169_ok;
    uint16_t ps5169_id;
    uint32_t dp_hw_version;
    uint32_t usb_com_aux;
    uint32_t disp_gdsc;
    uint32_t disp_aux_cbcr;
    uint32_t aux_ok;
    uint32_t aux_err;
    uint32_t aux_last_stat;
    uint8_t  dpcd_ok;
    uint8_t  base_rev, base_bw, base_lanes, base_aux;
    uint8_t  ext_state, ext_rev, ext_bw, ext_lanes, hbr3_failed;
    struct ShengDpDpcdCaps dpcd;
    uint8_t  sink_count;
    uint32_t edid_bytes;
    struct ShengDpEdidInfo edid;
    // Phase 2: Link Training & stream/TPG telemetry
    uint8_t  trained;
    uint8_t  cr_ok;
    uint8_t  eq_ok;
    uint8_t  train_v;
    uint8_t  train_p;
    uint8_t  link_lanes;
    uint8_t  tpg_enabled;
    uint8_t  mainlink_ready;
    uint8_t  lane_map;
    uint32_t link_rate_khz;
    uint32_t phy_cready;
    uint32_t phy_cmn;
    uint32_t phy_stat;
    uint32_t mainlink_ready_raw;
    uint32_t pixel_m;
    uint32_t pixel_n;
    uint32_t mvid;
    uint32_t nvid;
    uint8_t  active_mode_valid;
    struct ShengDpTiming active_mode;
    // Phase 3: DPU 9.0 INTF_0 scanout telemetry
    uint8_t  dpu_active;
    uint8_t  dpu_dual;
    uint8_t  dpu_ubwc_active;
    uint32_t dpu_flips;
    uint32_t dpu_ubwc_flips;
    uint32_t dpu_ubwc_errors;
    uint32_t dpu_ubwc_last_err;
    uint32_t dpu_frames;
    uint32_t ext_vblanks;
    uint32_t ext_underruns;
};

// ---- Pure-C helpers ----

static inline uint16_t sheng_dp_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t sheng_dp_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void sheng_dp_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t sheng_dp_altmode_encode_write_req(uint8_t out[SHENG_DP_ALTMODE_REQ_BYTES],
                                                         uint32_t cmd, uint32_t arg)
{
    sheng_dp_put32(out + 0u, SHENG_DP_ALTMODE_OWNER);
    sheng_dp_put32(out + 4u, SHENG_DP_ALTMODE_MSG_REQ_RESP);
    sheng_dp_put32(out + 8u, SHENG_DP_ALTMODE_OP_WRITE_REQ);
    sheng_dp_put32(out + 12u, cmd);
    sheng_dp_put32(out + 16u, arg);
    sheng_dp_put32(out + 20u, 0u);
    return SHENG_DP_ALTMODE_REQ_BYTES;
}

static inline uint32_t sheng_dp_altmode_encode_pan_en(uint8_t out[SHENG_DP_ALTMODE_REQ_BYTES])
{
    return sheng_dp_altmode_encode_write_req(out, SHENG_DP_ALTMODE_CMD_PAN_EN, 0u);
}

static inline uint32_t sheng_dp_altmode_encode_pan_ack(uint8_t out[SHENG_DP_ALTMODE_REQ_BYTES],
                                                       uint32_t port_idx)
{
    return sheng_dp_altmode_encode_write_req(out, SHENG_DP_ALTMODE_CMD_PAN_ACK, port_idx);
}

static inline int sheng_dp_altmode_decode(const uint8_t *data, uint32_t len,
                                          struct ShengDpAltmodeEvent *out)
{
    if (!data || !out || len < 12u) return SHENG_DP_ALT_IGNORED;
    if (sheng_dp_le32(data + 0u) != SHENG_DP_ALTMODE_OWNER) return SHENG_DP_ALT_IGNORED;

    const uint32_t opcode_word = sheng_dp_le32(data + 8u);
    const uint32_t op = opcode_word & 0xffu;
    const uint16_t hdr_svid = (uint16_t)(opcode_word >> 16);

    if (op == SHENG_DP_ALTMODE_OP_WRITE_REQ) {
        return SHENG_DP_ALT_ACK;
    }

    memset(out, 0, sizeof(*out));
    out->orientation = SHENG_DP_ORI_NONE;
    if (op == SHENG_DP_ALTMODE_OP_NOTIFY_IND) {
        // Accept any USBC_NOTIFY_IND >= 12 B so short non-DP / disconnect notices are decoded
        // and still receive ALTMODE_PAN_ACK (skipping PAN_ACK stalls the ADSP PAN queue).
        if (len >= 13u) out->port_idx = data[12];
        if (len >= 14u) out->orientation = (data[13] <= 1u) ? data[13] : SHENG_DP_ORI_NONE;
        if (len >= 15u) out->mux_ctrl = data[14];
        if (len >= 18u) out->vid = sheng_dp_le16(data + 16u);
        const uint16_t body_svid = (len >= 20u) ? sheng_dp_le16(data + 18u) : 0u;
        out->svid = hdr_svid ? hdr_svid : body_svid;
        if (out->svid == SHENG_DP_SVID && len >= 21u) {
            const uint8_t dp_byte = data[20];
            out->pin_assign = dp_byte & 0x3fu;
            out->hpd_state = (dp_byte >> 6) & 1u;
            out->hpd_irq = (dp_byte >> 7) & 1u;
        }
        return SHENG_DP_ALT_NOTIFY;
    }

    if (op == SHENG_DP_ALTMODE_OP_SC8180X_IND) {
        if (len >= 16u) {
            const uint32_t n = sheng_dp_le32(data + 12u);
            out->port_idx = (uint8_t)(n & 0xffu);
            const uint8_t ori = (uint8_t)((n >> 8) & 0xffu);
            out->orientation = (ori <= 1u) ? ori : SHENG_DP_ORI_NONE;
            out->mux_ctrl = (uint8_t)((n >> 16) & 0xffu);
            out->pin_assign = (uint8_t)((n >> 24) & 0x3fu);
            out->hpd_state = (uint8_t)((n >> 30) & 1u);
            out->hpd_irq = (uint8_t)((n >> 31) & 1u);
            out->svid = hdr_svid ? hdr_svid : ((out->mux_ctrl == SHENG_DP_MUX_DP4LN ||
                                                out->mux_ctrl == SHENG_DP_MUX_USB3_DP) ? SHENG_DP_SVID : 0u);
        } else {
            if (len >= 13u) out->port_idx = data[12];
            out->svid = hdr_svid;
        }
        out->is_legacy = 1u;
        return SHENG_DP_ALT_NOTIFY;
    }

    return SHENG_DP_ALT_IGNORED;
}

static inline int sheng_dp_altmode_is_dp_active(const struct ShengDpAltmodeEvent *ev,
                                                int *out_four_lane, int *out_reverse)
{
    if (!ev) return 0;
    const int active = (ev->svid == SHENG_DP_SVID) &&
                       (ev->mux_ctrl == SHENG_DP_MUX_DP4LN || ev->mux_ctrl == SHENG_DP_MUX_USB3_DP);
    if (out_four_lane) {
        if (ev->mux_ctrl == SHENG_DP_MUX_DP4LN) *out_four_lane = 1;
        else if (ev->mux_ctrl == SHENG_DP_MUX_USB3_DP) *out_four_lane = 0;
        else *out_four_lane = (ev->pin_assign == SHENG_DP_PIN_C || ev->pin_assign == SHENG_DP_PIN_E) ? 1 : 0;
    }
    if (out_reverse) {
        *out_reverse = (ev->orientation == SHENG_DP_ORI_REVERSE) ? 1 : 0;
    }
    return active;
}

// Plans FSA4480 register writes matching mainline drivers/usb/typec/mux/fsa4480.c.
static inline void sheng_dp_plan_fsa4480(int dp_active, int reverse, uint8_t cur_enable,
                                         struct ShengDpFsaPlan *out)
{
    memset(out, 0, sizeof(*out));
    uint8_t enable = (uint8_t)(SHENG_FSA4480_ENABLE_DEVICE | SHENG_FSA4480_ENABLE_USB);
    uint8_t sel = SHENG_FSA4480_SEL_USB;

    if (dp_active) {
        enable |= SHENG_FSA4480_ENABLE_SBU;
        if (reverse) sel |= SHENG_FSA4480_SEL_SBU_REVERSE;
        out->need_post_delay = 1u;
    }
    if (cur_enable & SHENG_FSA4480_ENABLE_SBU) {
        out->need_pre_disable = 1u;
        out->pre_enable = (uint8_t)(cur_enable & (uint8_t)(~SHENG_FSA4480_ENABLE_SBU));
    }
    out->sel = sel;
    out->enable = enable;
}

// Plans PS5169 register writes matching drivers/usb/typec/mux/ps5169.c (ps5169_set).
static inline unsigned sheng_dp_plan_ps5169(enum ShengPs5169Mode mode, int reverse,
                                            struct ShengDpRegWrite out[3])
{
    if (!out) return 0u;
    switch (mode) {
    case SHENG_PS5169_SAFE:
        out[0].reg = SHENG_PS5169_REG_MODE;    out[0].val = 0x80u;
        out[1].reg = SHENG_PS5169_REG_DP_CFG0; out[1].val = 0x02u;
        out[2].reg = SHENG_PS5169_REG_DP_CFG1; out[2].val = 0x00u;
        return 3u;
    case SHENG_PS5169_USB:
        out[0].reg = SHENG_PS5169_REG_MODE;    out[0].val = reverse ? 0xd0u : 0xc0u;
        return 1u;
    case SHENG_PS5169_DP4:
        out[0].reg = SHENG_PS5169_REG_MODE;    out[0].val = reverse ? 0xb0u : 0xa0u;
        out[1].reg = SHENG_PS5169_REG_DP_CFG0; out[1].val = 0x00u;
        out[2].reg = SHENG_PS5169_REG_DP_CFG1; out[2].val = 0x04u;
        return 3u;
    case SHENG_PS5169_USB_DP2:
        out[0].reg = SHENG_PS5169_REG_MODE;    out[0].val = reverse ? 0xf0u : 0xe0u;
        out[1].reg = SHENG_PS5169_REG_DP_CFG0; out[1].val = 0x00u;
        out[2].reg = SHENG_PS5169_REG_DP_CFG1; out[2].val = 0x04u;
        return 3u;
    }
    return 0u;
}

static inline uint32_t sheng_dp_bw_code_to_khz(uint8_t code)
{
    if (code >= 0x1eu) return 810000u;
    if (code >= 0x14u) return 540000u;
    if (code >= 0x0au) return 270000u;
    if (code >= 0x06u) return 162000u;
    return 0u;
}

static inline uint8_t sheng_dp_khz_to_bw_code(uint32_t rate_khz)
{
    if (rate_khz >= 810000u) return 0x1eu;
    if (rate_khz >= 540000u) return 0x14u;
    if (rate_khz >= 270000u) return 0x0au;
    return 0x06u;
}

static inline void sheng_dp_rational_approx(uint64_t num, uint64_t den,
                                            uint32_t max_m, uint32_t max_n,
                                            uint32_t *out_m, uint32_t *out_n)
{
    if (!den || !num || !max_m || !max_n) {
        if (out_m) *out_m = 1u;
        if (out_n) *out_n = 1u;
        return;
    }
    if (num >= den) {
        if (out_m) *out_m = 1u;
        if (out_n) *out_n = 1u;
        return;
    }
    uint64_t n0 = 0u, d0 = 1u, n1 = 1u, d1 = 0u;
    uint64_t a = num, b = den;
    while (b != 0u) {
        const uint64_t q = a / b;
        const uint64_t r = a % b;
        const uint64_t n2 = n0 + q * n1;
        const uint64_t d2 = d0 + q * d1;
        if (n2 > max_m || d2 > max_n) {
            uint64_t k_m = n1 ? (max_m - n0) / n1 : 0u;
            uint64_t k_d = d1 ? (max_n - d0) / d1 : 0u;
            uint64_t k = k_m < k_d ? k_m : k_d;
            if (k > 0u) {
                const uint64_t nc = n0 + k * n1;
                const uint64_t dc = d0 + k * d1;
                if (dc && nc <= max_m && dc <= max_n) {
                    const uint64_t e_cur = (n1 * den > num * d1) ? (n1 * den - num * d1) : (num * d1 - n1 * den);
                    const uint64_t e_cand = (nc * den > num * dc) ? (nc * den - num * dc) : (num * dc - nc * den);
                    if (e_cand * d1 < e_cur * dc) {
                        n1 = nc;
                        d1 = dc;
                    }
                }
            }
            break;
        }
        n0 = n1; d0 = d1;
        n1 = n2; d1 = d2;
        a = b; b = r;
    }
    if (!n1 || !d1) { n1 = 1u; d1 = 1u; }
    if (out_m) *out_m = (uint32_t)n1;
    if (out_n) *out_n = (uint32_t)d1;
}

static inline uint32_t sheng_dp_max_pclk_for_link(uint32_t link_rate_khz, uint8_t lanes)
{
    // 8b/10b link bandwidth: link_rate_khz is already symbol rate (kSym/s = kBytes/s per lane);
    // 24bpp RGB. HBR3 x2 carries 540 MHz raw. Admit reduced blanking up to
    // 527.85 MHz (at least 2% spare), never a 533.25 or 594 MHz timing.
    if (link_rate_khz == 810000u && lanes == 2u) return 527850u;
    // Retain the original 5% guard for every other link.
    return (uint32_t)(((uint64_t)link_rate_khz * (uint64_t)lanes * 1000ULL) / 3150ULL);
}

static inline uint32_t sheng_dp_choose_link_rate(const struct ShengDpTiming *m,
                                                 uint8_t lanes, uint32_t max_rate_khz)
{
    static const uint32_t kRates[4] = {162000u, 270000u, 540000u, 810000u};
    if (!m || !lanes) return max_rate_khz ? max_rate_khz : 270000u;
    for (unsigned i = 0; i < 4u; ++i) {
        if (kRates[i] > max_rate_khz) break;
        if (m->pixel_clock_khz <= sheng_dp_max_pclk_for_link(kRates[i], lanes)) return kRates[i];
    }
    return max_rate_khz ? max_rate_khz : 270000u;
}

static inline int sheng_dp_pick_best_mode(const struct ShengDpEdidInfo *edid,
                                          uint8_t max_lanes, uint32_t max_rate_khz,
                                          struct ShengDpTiming *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    const uint32_t cap_khz = sheng_dp_max_pclk_for_link(max_rate_khz, max_lanes);
    if (edid && edid->valid && edid->mode_count > 0u) {
        // 1. Prefer EDID preferred mode if within link budget
        for (unsigned i = 0; i < edid->mode_count; ++i) {
            if (edid->modes[i].preferred && edid->modes[i].pixel_clock_khz <= cap_khz) {
                *out = edid->modes[i];
                return 1;
            }
        }
        // 2. Otherwise highest pixel throughput mode within budget
        int best = -1;
        uint64_t best_score = 0u;
        for (unsigned i = 0; i < edid->mode_count; ++i) {
            const struct ShengDpTiming *m = &edid->modes[i];
            if (m->pixel_clock_khz > cap_khz) continue;
            const uint64_t score = (uint64_t)m->h_active * m->v_active * m->refresh_hz;
            if (score > best_score) { best_score = score; best = (int)i; }
        }
        if (best >= 0) {
            *out = edid->modes[best];
            return 1;
        }
    }
    // Fallback standard 1080p60
    out->pixel_clock_khz = 148500u;
    out->h_active = 1920u; out->h_blank = 280u; out->h_front_porch = 88u; out->h_sync_width = 44u;
    out->v_active = 1080u; out->v_blank = 45u;  out->v_front_porch = 4u;  out->v_sync_width = 5u;
    out->refresh_hz = 60u; out->preferred = 1u;
    return 1;
}

static inline int sheng_dp_check_cr(const uint8_t st[6], uint8_t lanes)
{
    if (!st || !lanes || lanes > 4u) return 0;
    for (uint8_t i = 0; i < lanes; ++i) {
        const uint8_t s = (uint8_t)((st[i / 2u] >> ((i & 1u) * 4u)) & 0x0fu);
        if (!(s & 0x01u)) return 0;
    }
    return 1;
}

static inline int sheng_dp_check_eq(const uint8_t st[6], uint8_t lanes)
{
    if (!st || !lanes || lanes > 4u) return 0;
    if (!(st[2] & 0x01u)) return 0; // INTERLANE_ALIGN_DONE
    for (uint8_t i = 0; i < lanes; ++i) {
        const uint8_t s = (uint8_t)((st[i / 2u] >> ((i & 1u) * 4u)) & 0x0fu);
        if ((s & 0x07u) != 0x07u) return 0; // CR | EQ | SYMBOL_LOCK
    }
    return 1;
}

// What to do about a short HPD pulse, from DPCD 0x200..0x207 read waited_ms after it. A dock whose HDMI output follows a new mode answers
// "no display" or "link not locked" for a moment. Taken for an unplug, that made macOS lose the mode it had just set, so an answer has to
// stay bad for SHENG_DP_IRQ_SETTLE_MS. A display that is there but has lost the link does not find it again without a training, so that is
// given up after SHENG_DP_LINK_SETTLE_MS. A cable that is really pulled is told by the Alt-Mode event, without this wait.
#define SHENG_DP_IRQ_POLL_MS 50u
#define SHENG_DP_IRQ_SETTLE_MS 1500u
#define SHENG_DP_LINK_SETTLE_MS 200u
enum { SHENG_DP_IRQ_KEEP = 0, SHENG_DP_IRQ_WAIT = 1, SHENG_DP_IRQ_LOST = 2 };
static inline int sheng_dp_irq_action(int read_ok, const uint8_t status[8], uint8_t lanes, uint32_t waited_ms)
{
    const int sink = read_ok && status && (status[0] & 0x3fu) != 0u;
    if (sink && sheng_dp_check_cr(status + 2, lanes) && sheng_dp_check_eq(status + 2, lanes)) return SHENG_DP_IRQ_KEEP;
    return waited_ms < (sink ? SHENG_DP_LINK_SETTLE_MS : SHENG_DP_IRQ_SETTLE_MS) ? SHENG_DP_IRQ_WAIT : SHENG_DP_IRQ_LOST;
}

// The place of a mode in what a display offers, or -1.
static inline int sheng_dp_find_mode(const struct ShengDpTiming *modes, unsigned count, const struct ShengDpTiming *want)
{
    if (!modes || !want) return -1;
    for (unsigned i = 0; i < count; ++i) {
        if (modes[i].h_active == want->h_active && modes[i].v_active == want->v_active &&
            modes[i].refresh_hz == want->refresh_hz && modes[i].pixel_clock_khz == want->pixel_clock_khz) {
            return (int)i;
        }
    }
    return -1;
}

// Whether a display that lost its link comes back in the mode it was showing. Not when that mode had just been brought back this way and
// lost the link again within SHENG_DP_RESUME_GUARD_MS: then the display gets its preferred mode instead of going dark over and over.
#define SHENG_DP_RESUME_GUARD_MS 10000u
static inline int sheng_dp_resume_again(int resumed, uint32_t shown_ms)
{
    return !resumed || shown_ms >= SHENG_DP_RESUME_GUARD_MS;
}

static inline void sheng_dp_adjust_levels(const uint8_t st[6], uint8_t lanes, uint8_t *v, uint8_t *p)
{
    if (!st || !v || !p || !lanes || lanes > 4u) return;
    uint8_t max_v = 0u, max_p = 0u;
    for (uint8_t i = 0; i < lanes; ++i) {
        const uint8_t req = (uint8_t)((st[4u + i / 2u] >> ((i & 1u) * 4u)) & 0x0fu);
        const uint8_t rv = req & 0x03u;
        const uint8_t rp = (req >> 2) & 0x03u;
        if (rv > max_v) max_v = rv;
        if (rp > max_p) max_p = rp;
    }
    if (max_v + max_p > 3u) max_p = (uint8_t)(3u - max_v);
    *v = max_v;
    *p = max_p;
}

// Exact Q32.32 fixed-point helpers (zero float, zero 128-bit division libcalls).
static inline uint64_t sheng_dp_u64_div_q32(uint64_t num, uint64_t den)
{
    if (!den) return 0ULL;
    const uint64_t ipart = num / den;
    uint64_t rem = num % den;
    uint64_t fpart = 0ULL;
    for (unsigned bit = 32u; bit-- > 0u; ) {
        rem <<= 1;
        if (rem >= den) {
            rem -= den;
            fpart |= (UINT64_C(1) << bit);
        }
    }
    return (ipart << 32) | fpart;
}

static inline int64_t sheng_dp_fp_from_frac(int64_t a, int64_t b)
{
    if (!b) return 0;
    const int neg = (a < 0) ^ (b < 0);
    const uint64_t ua = (a < 0) ? (uint64_t)(-(a + 1)) + 1ULL : (uint64_t)a;
    const uint64_t ub = (b < 0) ? (uint64_t)(-(b + 1)) + 1ULL : (uint64_t)b;
    const uint64_t mag = sheng_dp_u64_div_q32(ua, ub);
    return neg ? -(int64_t)mag : (int64_t)mag;
}

static inline int64_t sheng_dp_fp_mul(int64_t a, int64_t b)
{
    const int neg = (a < 0) ^ (b < 0);
    const uint64_t ua = (a < 0) ? (uint64_t)(-(a + 1)) + 1ULL : (uint64_t)a;
    const uint64_t ub = (b < 0) ? (uint64_t)(-(b + 1)) + 1ULL : (uint64_t)b;
    // Exact 64x64->128 >> 32 using 32-bit limbs (portable C11/C++17, zero compiler-rt calls).
    const uint64_t a_hi = ua >> 32, a_lo = ua & 0xffffffffULL;
    const uint64_t b_hi = ub >> 32, b_lo = ub & 0xffffffffULL;
    const uint64_t p0 = a_lo * b_lo;
    const uint64_t p1 = a_lo * b_hi;
    const uint64_t p2 = a_hi * b_lo;
    const uint64_t p3 = a_hi * b_hi;
    const uint64_t mag = (p3 << 32) + p1 + p2 + (p0 >> 32);
    return neg ? -(int64_t)mag : (int64_t)mag;
}

static inline int64_t sheng_dp_fp_div(int64_t a, int64_t b)
{
    if (!b) return 0;
    const int neg = (a < 0) ^ (b < 0);
    const uint64_t ua = (a < 0) ? (uint64_t)(-(a + 1)) + 1ULL : (uint64_t)a;
    const uint64_t ub = (b < 0) ? (uint64_t)(-(b + 1)) + 1ULL : (uint64_t)b;
    const uint64_t mag = sheng_dp_u64_div_q32(ua, ub);
    return neg ? -(int64_t)mag : (int64_t)mag;
}

static inline uint32_t sheng_dp_fp2u32(int64_t v)
{
    return (v <= 0) ? 0u : (uint32_t)((uint64_t)v >> 32);
}

static inline uint32_t sheng_dp_fp2u32_ceil(int64_t v)
{
    if (v <= 0) return 0u;
    const uint64_t u = (uint64_t)v;
    return (uint32_t)((u + 0xffffffffULL) >> 32);
}

static inline int sheng_dp_tu_param_cmp(int64_t a, int64_t b)
{
    const int64_t d = (a >= b) ? (a - b) : (b - a);
    if (d <= (int64_t)0x8000) return 0; // equal within ~1e-5 (Linux _tu_param_compare)
    return (a > b) ? 1 : 2;
}

// Port of mainline Linux drivers/gpu/drm/msm/dp/dp_ctrl.c:_dp_ctrl_calc_tu() (24bpp RGB, SST,
// synchronous clock): searches tu_size in [32..64] and (u, l) in [1..15] while strictly enforcing
// n_err >= 0 and n_n_err >= 0 so the DP TX video FIFO never overflows mid-scanline.
static inline int sheng_dp_calc_tu(const struct ShengDpTiming *m, uint32_t link_rate_khz,
                                   uint8_t lanes, struct ShengDpTuParams *out)
{
    if (!m || !out || !m->pixel_clock_khz || !m->h_active || !link_rate_khz || !lanes || lanes > 4u) return 0;
    memset(out, 0, sizeof(*out));
    const uint64_t pclk_bytes = (uint64_t)m->pixel_clock_khz * 3ULL;
    const uint64_t link_bytes = (uint64_t)link_rate_khz * (uint64_t)lanes;
    if (pclk_bytes >= link_bytes) return 0;

    const int64_t fp_one = (int64_t)(UINT64_C(1) << 32);
    const int64_t lclk_fp = sheng_dp_fp_from_frac((int64_t)link_rate_khz, 1000);
    const int64_t pclk_fp = sheng_dp_fp_from_frac((int64_t)m->pixel_clock_khz, 1000);
    const int64_t lwidth_fp = sheng_dp_fp_from_frac((int64_t)m->h_active, 1);
    const int64_t hbp_fp = sheng_dp_fp_from_frac((int64_t)m->h_blank, 1);
    const int64_t lanes_fp = sheng_dp_fp_from_frac((int64_t)lanes, 1);
    const int64_t bpp_bytes_fp = sheng_dp_fp_from_frac(3, 1); // 24bpp / 8 = 3 bytes/px
    const int64_t inv_bpp_fp = sheng_dp_fp_from_frac(1, 3);   // 8 / 24
    const int64_t lclk_over_pclk_fp = sheng_dp_fp_div(lclk_fp, pclk_fp);

    int64_t ratio_fp = sheng_dp_fp_div(sheng_dp_fp_div(sheng_dp_fp_mul(pclk_fp, bpp_bytes_fp), lanes_fp), lclk_fp);
    const int64_t orig_ratio_fp = ratio_fp;
    if (ratio_fp <= 0 || ratio_fp >= fp_one) return 0;

    if ((m->h_active % lanes) != 0u && sheng_dp_fp2u32(ratio_fp) == 0u) {
        ratio_fp = sheng_dp_fp_mul(ratio_fp, sheng_dp_fp_from_frac(1001, 1000));
        if (sheng_dp_fp2u32(ratio_fp) != 0u) ratio_fp = fp_one;
    }

    const uint32_t init_extra_buf = sheng_dp_fp2u32_ceil(sheng_dp_fp_mul(sheng_dp_fp_from_frac(4, 1), lclk_over_pclk_fp));

    int64_t err_fp = sheng_dp_fp_from_frac(1000, 1);
    uint32_t tu_size_desired = 64u;
    for (uint32_t tu_sz = 32u; tu_sz <= 64u; ++tu_sz) {
        const int64_t t2 = sheng_dp_fp_mul(ratio_fp, sheng_dp_fp_from_frac((int64_t)tu_sz, 1));
        const uint32_t c = sheng_dp_fp2u32_ceil(t2);
        const int64_t n_err = sheng_dp_fp_from_frac((int64_t)c, 1) - t2;
        if (n_err < err_fp) {
            err_fp = n_err;
            tu_size_desired = tu_sz;
        }
    }

    uint32_t valid_boundary_link = sheng_dp_fp2u32_ceil(
        sheng_dp_fp_mul(ratio_fp, sheng_dp_fp_from_frac((int64_t)tu_size_desired, 1)));
    const int64_t lwidth_bytes_fp = sheng_dp_fp_mul(lwidth_fp, bpp_bytes_fp);
    const int64_t n_tus_fp = sheng_dp_fp_div(lwidth_bytes_fp, sheng_dp_fp_from_frac((int64_t)valid_boundary_link, 1));
    uint32_t n_tus = sheng_dp_fp2u32(n_tus_fp);
    if (((uint64_t)n_tus_fp & 0xffffffffULL) > 0xfffff000ULL) ++n_tus;
    const uint32_t even_legacy = ((n_tus % lanes) == 0u) ? 1u : 0u;

    const int64_t ex_bytes_fp = sheng_dp_fp_mul(
        sheng_dp_fp_from_frac((int64_t)(n_tus + 1u), 1),
        sheng_dp_fp_from_frac((int64_t)valid_boundary_link, 1) -
            sheng_dp_fp_mul(orig_ratio_fp, sheng_dp_fp_from_frac((int64_t)tu_size_desired, 1)));
    const uint32_t extra_bytes = (sheng_dp_fp2u32(ex_bytes_fp) && ex_bytes_fp > 0) ? sheng_dp_fp2u32_ceil(ex_bytes_fp) : 0u;
    const int64_t ex_pclk_fp = sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)extra_bytes, 1), inv_bpp_fp);
    const uint32_t extra_pclk = (sheng_dp_fp2u32(ex_bytes_fp) && ex_pclk_fp > 0) ? sheng_dp_fp2u32_ceil(ex_pclk_fp) : sheng_dp_fp2u32(ex_pclk_fp);
    const int64_t ex_lclk_fp = sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)extra_pclk, 1), lclk_over_pclk_fp);
    const uint32_t extra_pclk_lclk = (ex_lclk_fp > 0) ? sheng_dp_fp2u32_ceil(ex_lclk_fp) : 0u;
    uint32_t delay_start_link = extra_pclk_lclk + (tu_size_desired - valid_boundary_link) + init_extra_buf;

    const int64_t resulting_valid_fp = sheng_dp_fp_from_frac((int64_t)valid_boundary_link, 1);
    const int64_t ratio_by_tu_fp = sheng_dp_fp_mul(ratio_fp, sheng_dp_fp_from_frac((int64_t)tu_size_desired, 1));
    const int64_t hbp_time_fp = sheng_dp_fp_div(hbp_fp - sheng_dp_fp_from_frac(4, 1), pclk_fp);
    const int64_t ds_time_fp = sheng_dp_fp_div(sheng_dp_fp_from_frac((int64_t)delay_start_link, 1), lclk_fp);
    uint32_t min_hblank_violated = (sheng_dp_tu_param_cmp(hbp_time_fp, ds_time_fp) == 2) ? 1u : 0u;
    if (sheng_dp_tu_param_cmp(sheng_dp_fp_div(lwidth_fp, pclk_fp), ds_time_fp) == 2) min_hblank_violated = 1u;

    int64_t diff_abs_fp = resulting_valid_fp - ratio_by_tu_fp;
    if (diff_abs_fp < 0) diff_abs_fp = -diff_abs_fp;
    if (sheng_dp_fp2u32(diff_abs_fp) == 0u && diff_abs_fp <= (int64_t)0xffff) diff_abs_fp = 0;

    uint32_t boundary_mod_en = 0u;
    uint32_t upper_cnt = 0u, lower_cnt = 0u, valid_lower = 0u;
    uint32_t even_bf = 0u;
    const uint32_t n_symbols = sheng_dp_fp2u32_ceil(lwidth_bytes_fp);

    if (diff_abs_fp != 0 || min_hblank_violated != 0u) {
        for (uint32_t extra_pix = 4u; extra_pix >= 1u; --extra_pix) {
            err_fp = sheng_dp_fp_from_frac(1000, 1);
            const uint32_t ebm = sheng_dp_fp2u32_ceil(
                sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)extra_pix, 1), lclk_over_pclk_fp));
            uint32_t mod_lower_err = 0u;

            for (uint32_t tu_sz = 32u; tu_sz <= 64u; ++tu_sz) {
                const int64_t tu_sz_fp = sheng_dp_fp_from_frac((int64_t)tu_sz, 1);
                const int64_t ratio_tu_fp = sheng_dp_fp_mul(ratio_fp, tu_sz_fp);
                const int64_t orig_ratio_tu_fp = sheng_dp_fp_mul(orig_ratio_fp, tu_sz_fp);
                const uint32_t new_vb = sheng_dp_fp2u32_ceil(ratio_tu_fp);
                if (new_vb <= 1u) continue;

                for (uint32_t u = 1u; u <= 15u; ++u) {
                    for (uint32_t l = 1u; l <= 15u; ++l) {
                        const int64_t avg2_fp = sheng_dp_fp_from_frac(
                            (int64_t)(u * new_vb + l * (new_vb - 1u)), (int64_t)(u + l));
                        const int64_t n_err_fp = avg2_fp - ratio_tu_fp;
                        if (n_err_fp < 0) continue;

                        const int64_t nt_fp = sheng_dp_fp_div(lwidth_bytes_fp, avg2_fp);
                        uint32_t nt = sheng_dp_fp2u32(nt_fp);
                        if (((uint64_t)nt_fp & 0xffffffffULL) > 0xfffff000ULL) ++nt;

                        const int64_t rem_sym_fp = sheng_dp_fp_div(
                            sheng_dp_fp_from_frac((int64_t)n_symbols, 1) -
                                sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)nt, 1), avg2_fp),
                            lanes_fp);
                        const uint32_t nt_lane = nt / lanes;
                        const uint32_t paired = nt_lane / (u + l);
                        const uint32_t rem_tus = nt_lane - paired * (u + l);
                        const uint32_t rem_u = (rem_tus > u) ? u : rem_tus;
                        const uint32_t rem_l = (rem_tus > u) ? (rem_tus - u) : 0u;
                        const int64_t tot_valid_fp = sheng_dp_fp_from_frac(
                            (int64_t)(paired * (u * new_vb + l * (new_vb - 1u)) +
                                      rem_u * new_vb + rem_l * (new_vb - 1u)), 1);

                        int64_t eff_fp = 0;
                        if (rem_sym_fp != 0) {
                            const int64_t last_part_fp = sheng_dp_fp_div(rem_sym_fp, tu_sz_fp);
                            const int64_t denom_fp = sheng_dp_fp_from_frac((int64_t)nt_lane, 1) + last_part_fp;
                            if (denom_fp > 0) eff_fp = sheng_dp_fp_div(tot_valid_fp + rem_sym_fp, denom_fp);
                        } else if (nt_lane > 0u) {
                            eff_fp = sheng_dp_fp_div(tot_valid_fp, sheng_dp_fp_from_frac((int64_t)nt_lane, 1));
                        }
                        const int64_t nn_err_fp = eff_fp - ratio_tu_fp;
                        if (nn_err_fp < 0) continue;

                        const uint32_t even_d = ((nt % lanes) == 0u) ? 1u : 0u;
                        const uint32_t nt_incl = sheng_dp_fp2u32_ceil(nt_fp);
                        const int64_t t1_fp = sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)nt_incl, 1),
                                                              avg2_fp - orig_ratio_tu_fp);
                        const int64_t t2_fp = sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)(u * lanes), 1),
                                                              sheng_dp_fp_from_frac((int64_t)new_vb, 1) - orig_ratio_tu_fp);
                        const uint32_t ex_b = sheng_dp_fp2u32_ceil(t1_fp) + sheng_dp_fp2u32_ceil(t2_fp);
                        const uint32_t ex_p = sheng_dp_fp2u32_ceil(
                            sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)ex_b, 1), inv_bpp_fp));
                        const uint32_t ex_l = sheng_dp_fp2u32_ceil(
                            sheng_dp_fp_mul(sheng_dp_fp_from_frac((int64_t)ex_p, 1), lclk_over_pclk_fp));
                        const uint32_t ds_tmp = ex_l + (tu_sz - new_vb + 1u) + ebm;
                        const int64_t ds_tmp_time = sheng_dp_fp_div(sheng_dp_fp_from_frac((int64_t)ds_tmp, 1), lclk_fp);

                        const int c1 = (sheng_dp_tu_param_cmp(nn_err_fp, diff_abs_fp) == 2);
                        const int c2 = (sheng_dp_tu_param_cmp(nn_err_fp, err_fp) == 2);
                        const int c3 = (sheng_dp_tu_param_cmp(hbp_time_fp, ds_tmp_time) != 2);

                        if ((even_d == 1u || (even_bf == 0u && even_legacy == 0u)) &&
                            c2 && (c1 || min_hblank_violated == 1u) && c3 && ds_tmp <= 1023u) {
                            upper_cnt = u;
                            lower_cnt = l;
                            err_fp = nn_err_fp;
                            boundary_mod_en = 1u;
                            tu_size_desired = tu_sz;
                            valid_boundary_link = new_vb;
                            valid_lower = new_vb - 1u;
                            even_bf = 1u;
                            delay_start_link = ds_tmp;
                        } else if (mod_lower_err == 0u && c1) {
                            mod_lower_err = 1u;
                        }
                    }
                }
            }
            if (boundary_mod_en || mod_lower_err == 0u) break;
        }
    }

    if (delay_start_link > 1023u) delay_start_link = 1023u;
    const uint32_t vb2 = boundary_mod_en
        ? (1u | (valid_lower << 1) | (upper_cnt << 16) | (lower_cnt << 20))
        : 0u;

    const uint32_t nvid = 0x8000u;
    const uint32_t mvid = (uint32_t)(((uint64_t)m->pixel_clock_khz * nvid + (link_rate_khz / 2u)) / link_rate_khz);

    out->tu_size = tu_size_desired;
    out->valid_upper = valid_boundary_link;
    out->delay_start = delay_start_link;
    out->valid_boundary = (delay_start_link << 16) | valid_boundary_link;
    out->valid_boundary2 = vb2;
    out->mvid = mvid;
    out->nvid = nvid;
    return 1;
}

static inline int sheng_dp_dpcd_parse(const uint8_t dpcd[16], struct ShengDpDpcdCaps *out)
{
    if (!dpcd || !out) return 0;
    memset(out, 0, sizeof(*out));
    const uint32_t rate = sheng_dp_bw_code_to_khz(dpcd[1]);
    const uint8_t lanes = dpcd[2] & 0x1fu;
    if (!dpcd[0] || !rate || !lanes || lanes > 4u) return 0;
    out->rev = dpcd[0];
    out->bw_code = dpcd[1];
    out->max_link_rate_khz = rate;
    out->max_lanes = lanes;
    out->enhanced_frame = (dpcd[2] >> 7) & 1u;
    out->tps3_supported = (dpcd[2] >> 6) & 1u;
    out->tps4_supported = (dpcd[3] >> 7) & 1u;
    out->downspread = dpcd[3] & 1u;
    out->downstream_present = dpcd[5] & 1u;
    return 1;
}

// DP 1.3+ extended receiver capability field. Never probe a legacy branch
// without the presence bit. A rejected or truncated read leaves base intact.
static inline int sheng_dp_has_ext_caps(const uint8_t base[16])
{
    return base && (base[14] & 0x80u);
}

static inline int sheng_dp_use_ext_caps(const uint8_t base[16], const uint8_t ext[16])
{
    struct ShengDpDpcdCaps caps;
    if (!sheng_dp_has_ext_caps(base) || !ext || ext[0] < base[0]) return 0;
    if (ext[0] != 0x13u && ext[0] != 0x14u && ext[0] != 0x20u && ext[0] != 0x21u) return 0;
    if (ext[1] != 6u && ext[1] != 10u && ext[1] != 20u && ext[1] != 30u) return 0;
    if (ext[1] == 30u && !(ext[3] & 0x80u)) return 0; // HBR3 requires TPS4
    if ((ext[14] & 0x7fu) > 4u) return 0;
    return sheng_dp_dpcd_parse(ext, &caps) && caps.max_lanes != 3u;
}

static inline uint32_t sheng_dp_usable_rate(uint32_t advertised, uint8_t failed)
{
    return failed && advertised == 810000u ? 540000u : advertised;
}

// Decides whether a discovered DP peer represents a live powered display rather than an
// idle/unpowered USB-C-to-DP adapter/branch chip (which answers DPCD but has no EDID or sink).
static inline int sheng_dp_sink_ready_for_display(uint8_t dp_level, uint8_t dpcd_ok,
                                                  uint8_t downstream_present, uint8_t sink_count,
                                                  uint8_t edid_valid, uint8_t edid_mode_count,
                                                  int force_probe)
{
    if (!dpcd_ok) return 0;
    if (force_probe) return 1;
    if (downstream_present && sink_count == 0u) return 0;
    if (dp_level >= 3u) return (edid_valid != 0u && edid_mode_count > 0u) ? 1 : 0;
    if (dp_level == 2u) return (sink_count > 0u || (edid_valid != 0u && edid_mode_count > 0u)) ? 1 : 0;
    return 1;
}

static inline int sheng_dp_edid_checksum_ok(const uint8_t block[128])
{
    if (!block) return 0;
    uint8_t sum = 0u;
    for (unsigned i = 0; i < 128u; ++i) sum = (uint8_t)(sum + block[i]);
    return sum == 0u;
}

static inline void sheng_dp_edid_add_mode(struct ShengDpEdidInfo *info, const struct ShengDpTiming *m)
{
    if (!m->h_active || !m->v_active || !m->pixel_clock_khz) return;
    if (m->h_active > 4096u || m->v_active > 2160u) return;
    if (!m->h_blank || !m->v_blank) return;
    if ((uint32_t)m->h_front_porch + (uint32_t)m->h_sync_width > m->h_blank) return;
    if ((uint32_t)m->v_front_porch + (uint32_t)m->v_sync_width > m->v_blank) return;
    if (m->refresh_hz < 24u || m->refresh_hz > 165u) return;

    for (unsigned i = 0; i < info->mode_count; ++i) {
        if (info->modes[i].h_active == m->h_active &&
            info->modes[i].v_active == m->v_active &&
            info->modes[i].refresh_hz == m->refresh_hz) {
            if (m->preferred) info->modes[i].preferred = 1u;
            return;
        }
    }
    if (info->mode_count < SHENG_DP_MAX_MODES) {
        info->modes[info->mode_count++] = *m;
    }
}

static inline void sheng_dp_edid_parse_dtd(struct ShengDpEdidInfo *info, const uint8_t d[18], int preferred)
{
    const uint32_t pclk10k = (uint32_t)d[0] | ((uint32_t)d[1] << 8);
    if (!pclk10k) return;
    if (d[17] & 0x80u) return; // skip interlaced

    struct ShengDpTiming m;
    memset(&m, 0, sizeof(m));
    m.pixel_clock_khz = pclk10k * 10u;
    m.h_active        = (uint16_t)(d[2] | ((d[4] & 0xf0u) << 4));
    m.h_blank         = (uint16_t)(d[3] | ((d[4] & 0x0fu) << 8));
    m.v_active        = (uint16_t)(d[5] | ((d[7] & 0xf0u) << 4));
    m.v_blank         = (uint16_t)(d[6] | ((d[7] & 0x0fu) << 8));
    m.h_front_porch   = (uint16_t)(d[8] | ((d[11] & 0xc0u) << 2));
    m.h_sync_width    = (uint16_t)(d[9] | ((d[11] & 0x30u) << 4));
    m.v_front_porch   = (uint16_t)((d[10] >> 4) | ((d[11] & 0x0cu) << 2));
    m.v_sync_width    = (uint16_t)((d[10] & 0x0fu) | ((d[11] & 0x03u) << 4));
    if ((d[17] & 0x18u) == 0x18u) {
        m.h_sync_neg = (d[17] & 0x02u) ? 0u : 1u;
        m.v_sync_neg = (d[17] & 0x04u) ? 0u : 1u;
    }
    const uint64_t h_tot = (uint64_t)m.h_active + m.h_blank;
    const uint64_t v_tot = (uint64_t)m.v_active + m.v_blank;
    if (!h_tot || !v_tot) return;
    const uint64_t denom = h_tot * v_tot;
    const uint64_t hz = ((uint64_t)m.pixel_clock_khz * 1000ULL + denom / 2ULL) / denom;
    if (hz > 0xffffu) return;
    m.refresh_hz = (uint16_t)hz;
    m.preferred = preferred ? 1u : 0u;
    sheng_dp_edid_add_mode(info, &m);
}

static inline int sheng_dp_edid_parse(const uint8_t *edid, uint32_t len, struct ShengDpEdidInfo *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!edid || len < 128u) return 0;

    static const uint8_t kMagic[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    if (memcmp(edid, kMagic, sizeof(kMagic)) != 0) return 0;
    if (!sheng_dp_edid_checksum_ok(edid)) return 0;

    out->valid = 1u;
    const uint16_t mfg = (uint16_t)(((uint16_t)edid[8] << 8) | edid[9]);
    for (unsigned i = 0; i < 3u; ++i) {
        const uint8_t ch = (uint8_t)((mfg >> (10u - 5u * i)) & 0x1fu);
        out->mfg[i] = (ch >= 1u && ch <= 26u) ? (char)('@' + ch) : '?';
    }
    out->mfg[3] = '\0';
    out->product_id = sheng_dp_le16(edid + 10u);
    out->width_cm = edid[21];
    out->height_cm = edid[22];

    for (unsigned i = 0; i < 4u; ++i) {
        const uint8_t *d = edid + 54u + i * 18u;
        if (d[0] == 0u && d[1] == 0u && d[2] == 0u && d[3] == 0xfcu) {
            unsigned p = 0u;
            for (unsigned j = 5u; j < 18u && p + 1u < sizeof(out->name); ++j) {
                const uint8_t b = d[j];
                if (b == 0x0au || b == 0x0du || b == 0x00u) break;
                out->name[p++] = (b >= 0x20u && b <= 0x7eu) ? (char)b : '?';
            }
            while (p > 0u && out->name[p - 1u] == ' ') --p;
            out->name[p] = '\0';
        } else if (d[0] != 0u || d[1] != 0u) {
            sheng_dp_edid_parse_dtd(out, d, i == 0u);
        }
    }

    for (uint32_t blk = 1u; (blk + 1u) * 128u <= len; ++blk) {
        const uint8_t *x = edid + blk * 128u;
        if (!sheng_dp_edid_checksum_ok(x)) continue;
        if (x[0] == 0x02u && x[2] >= 4u && x[2] <= 127u) {
            if (x[3] & 0x40u) {
                out->audio_supported = 1u;
                if (out->audio_max_ch < 2u) out->audio_max_ch = 2u;
                out->audio_lpcm_48k = 1u;
            }
            unsigned pos = 4u;
            const unsigned dtd_off = x[2];
            while (pos < dtd_off) {
                const uint8_t hdr = x[pos++];
                const uint8_t tag = (hdr >> 5) & 0x07u;
                const uint8_t blen = hdr & 0x1fu;
                if (pos + blen > dtd_off) break;
                if (tag == 1u) {
                    for (unsigned s = 0u; s + 3u <= blen; s += 3u) {
                        const uint8_t b0 = x[pos + s];
                        const uint8_t b1 = x[pos + s + 1u];
                        const uint8_t fmt = (b0 >> 3) & 0x0fu;
                        const uint8_t ch = (uint8_t)((b0 & 0x07u) + 1u);
                        if (fmt == 1u) {
                            out->audio_supported = 1u;
                            if (ch > out->audio_max_ch) out->audio_max_ch = ch;
                            if (b1 & 0x04u) out->audio_lpcm_48k = 1u;
                        }
                    }
                }
                pos += blen;
            }
            for (unsigned off = dtd_off; off + 18u <= 127u; off += 18u) {
                if (x[off] == 0u && x[off + 1u] == 0u) break;
                sheng_dp_edid_parse_dtd(out, x + off, 0);
            }
        }
    }

    if (out->mode_count == 0u) {
        struct ShengDpTiming fhd;
        memset(&fhd, 0, sizeof(fhd));
        fhd.pixel_clock_khz = 148500u;
        fhd.h_active = 1920u; fhd.h_blank = 280u; fhd.h_front_porch = 88u; fhd.h_sync_width = 44u;
        fhd.v_active = 1080u; fhd.v_blank = 45u;  fhd.v_front_porch = 4u;  fhd.v_sync_width = 5u;
        fhd.refresh_hz = 60u; fhd.preferred = 1u;
        sheng_dp_edid_add_mode(out, &fhd);
    }
    return 1;
}

static inline int sheng_dp_dpu_plan_mode(const struct ShengDpTiming *m,
                                         struct ShengDpDpuPlan *out)
{
    if (!m || !out) return 0;
    memset(out, 0, sizeof(*out));
    const uint32_t w = m->h_active;
    const uint32_t h = m->v_active;
    if (w < 320u || w > 3840u || (w & 1u) != 0u || h < 240u || h > 2160u) return 0;

    // SM8550 DPU 9.0 single LM handles up to 2560 px wide AND <= ~300 MHz pclk (UEFI MDP_CLK
    // floor is ~345-460 MHz). Enable dual-LM (DMA4+DMA5 -> LM4+LM5 -> PP4+PP5 -> MERGE_3D_2)
    // whenever width > 2560 OR pixel_clock_khz > 300000 (e.g. 2560x1440@120/144, 3840x2160@60).
    const uint8_t dual = (w > 2560u || m->pixel_clock_khz > 300000u) ? 1u : 0u;
    const uint32_t slice_left = dual ? (w / 2u) : w;
    const uint32_t slice_right = dual ? (w - slice_left) : 0u;

    // SM8550 INTF_DP widebus=1 (2 px/clk) timing (verified against Linux dpu_encoder_phys_vid.c
    // drm_mode_to_intf_timing_params + dpu_hw_intf.c dpu_hw_intf_setup_timing_engine):
    // shift front porches into back porches (align active window to bottom-right), then halve H.
    const uint32_t h_bp_raw = (m->h_blank > (uint32_t)m->h_front_porch + m->h_sync_width)
        ? ((uint32_t)m->h_blank - m->h_front_porch - m->h_sync_width) : 16u;
    const uint32_t v_bp_raw = (m->v_blank > (uint32_t)m->v_front_porch + m->v_sync_width)
        ? ((uint32_t)m->v_blank - m->v_front_porch - m->v_sync_width) : 4u;
    const uint32_t h_act = w >> 1;
    const uint32_t h_bp  = (h_bp_raw + m->h_front_porch) >> 1;
    const uint32_t h_fp  = 0u;
    const uint32_t h_sw  = (uint32_t)m->h_sync_width >> 1;
    const uint32_t h_tot = h_act + h_bp + h_fp + h_sw;
    const uint32_t v_bp  = v_bp_raw + m->v_front_porch;
    const uint32_t v_fp  = 0u;
    const uint32_t v_tot = h + v_bp + m->v_sync_width + v_fp;

    const uint32_t h_start = h_sw + h_bp;
    const uint32_t h_end   = h_start + h_act - 1u;
    const uint32_t disp_vstart = ((uint32_t)m->v_sync_width + v_bp) * h_tot + h_start;
    const uint32_t disp_vend   = (v_tot - v_fp) * h_tot - h_fp - 1u;
    const uint32_t act_vstart  = disp_vstart;
    const uint32_t act_vend    = act_vstart + h * h_tot - 1u;

    out->width = w;
    out->height = h;
    out->dual_lm = dual;
    out->slice_left = slice_left;
    out->slice_right = slice_right;
    out->h_total_wide = h_tot;
    out->v_total = v_tot;
    out->hsync_ctl = (h_tot << 16) | h_sw;
    out->vsync_per_f0 = v_tot * h_tot;
    out->vsync_pw_f0 = (uint32_t)m->v_sync_width * h_tot;
    out->disp_hctl = (h_end << 16) | h_start;
    out->disp_vstart_f0 = disp_vstart;
    out->disp_vend_f0 = disp_vend;
    out->act_vstart_f0 = act_vstart;
    out->act_vend_f0 = act_vend;
    out->pol_ctl = (((uint32_t)m->v_sync_neg & 1u) << 1) | ((uint32_t)m->h_sync_neg & 1u);
    out->fetch_pipe_active = dual ? ((1u << 4) | (1u << 5)) : (1u << 4);
    out->merge_3d_active = dual ? (1u << 2) : 0u;
    out->ctl_flush_start = SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_LM4 |
                           SHENG_DPU_FLUSH_INTF | SHENG_DPU_FLUSH_PERIPH | SHENG_DPU_FLUSH_CTL |
                           (dual ? (SHENG_DPU_FLUSH_DMA5 | SHENG_DPU_FLUSH_LM5 | SHENG_DPU_FLUSH_MERGE3D) : 0u);
    out->ctl_flush_flip  = SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_CTL |
                           (dual ? (SHENG_DPU_FLUSH_DMA5 | SHENG_DPU_FLUSH_LM5) : 0u);
    return 1;
}

static inline int sheng_dp_ubwc_covers(uint32_t total_bytes, uint32_t pixel_offset,
                                       uint32_t pixel_pitch, uint32_t flag_pitch,
                                       uint32_t width, uint32_t height)
{
    if (!width || !height) return 0;
    if (!total_bytes || total_bytes > (64u << 20)) return 0;
    if (pixel_offset < 4096u || pixel_offset >= total_bytes || (pixel_offset & 4095u) != 0u) return 0;
    if (!pixel_pitch || pixel_pitch > 0xffffu || (pixel_pitch & 255u) != 0u) return 0;
    if (!flag_pitch || flag_pitch > 0xffffu || (flag_pitch & 63u) != 0u) return 0;
    if (width > pixel_pitch / 4u) return 0;
    if (height > (total_bytes - pixel_offset) / pixel_pitch) return 0;
    if ((width + 15u) / 16u > flag_pitch) return 0;
    if ((height + 3u) / 4u > pixel_offset / flag_pitch) return 0;
    return 1;
}

static inline uint32_t sheng_dp_ubwc_fetch_config(uint32_t hbb)
{
    const uint32_t hbb_enc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return SHENG_DPU_FETCH_CFG_RESET | (hbb_enc << 18);
}

static inline int sheng_dp_compute_sspp_frame(uint32_t sx, uint32_t out_x,
                                              uint32_t sw, uint32_t sh,
                                              uint32_t full_w, uint32_t full_h,
                                              uint32_t iova, uint32_t stride,
                                              int solid_black,
                                              const struct ShengDpUbwc *ubwc,
                                              uint32_t hbb,
                                              uint32_t linear_fetch_cfg,
                                              struct ShengDpSsppFrameRegs *out)
{
    if (!out || !sw || !sh || !full_w || !full_h) return 0;
    if (sx > full_w || sw > full_w - sx || sh > full_h) return 0;
    memset(out, 0, sizeof(*out));

    const uint32_t slice_sz = (sh << 16) | sw;
    const uint32_t img_sz   = (full_h << 16) | full_w;
    out->src_size     = slice_sz;
    out->src_img_size = img_sz;
    out->src_xy       = sx;
    out->out_size     = slice_sz;
    out->out_xy       = out_x;
    out->pe_req_size  = slice_sz;
    out->const_color  = 0u;

    if (!solid_black && ubwc && ubwc->active) {
        if (!iova || !sheng_dp_ubwc_covers(ubwc->total_bytes, ubwc->pixel_offset,
                                           ubwc->pixel_pitch, ubwc->flag_pitch,
                                           full_w, full_h)) {
            return 0;
        }
        out->src0_addr        = iova + ubwc->pixel_offset;
        out->src1_addr        = 0u;
        out->src2_addr        = iova;
        out->src3_addr        = 0u;
        out->ystride0         = ubwc->pixel_pitch;
        out->ystride1         = ubwc->flag_pitch;
        out->src_format       = SHENG_DPU_FMT_BGRA8888 | SHENG_DPU_FMT_UBWC_FETCH;
        out->unpack_pattern   = SHENG_DPU_UNPACK_UBWC_WZYX;
        out->op_mode          = SHENG_DPU_OP_BWC_EN | SHENG_DPU_OP_PE_OVERRIDE;
        out->ubwc_static_ctrl = SHENG_DPU_UBWC_STATIC_RGB40;
        out->fetch_config     = sheng_dp_ubwc_fetch_config(hbb);
        out->ubwc_active      = 1u;
        return 1;
    }

    const uint32_t base_fetch = linear_fetch_cfg ? (linear_fetch_cfg & ~(7u << 18)) : SHENG_DPU_FETCH_CFG_RESET;
    out->src0_addr        = iova;
    out->src1_addr        = 0u;
    out->src2_addr        = 0u;
    out->src3_addr        = 0u;
    out->ystride0         = stride;
    out->ystride1         = 0u;
    out->src_format       = SHENG_DPU_FMT_BGRA8888;
    out->unpack_pattern   = SHENG_DPU_UNPACK_BGRA;
    out->op_mode          = solid_black ? (SHENG_DPU_OP_PE_OVERRIDE | SHENG_DPU_OP_SOLID_FILL) : SHENG_DPU_OP_PE_OVERRIDE;
    out->ubwc_static_ctrl = 0u;
    out->fetch_config     = base_fetch;
    out->ubwc_active      = 0u;
    return 1;
}

static inline size_t sheng_dp_format_status(char *out, size_t cap,
                                            const struct ShengDpStatusSnapshot *s)
{
    if (!out || cap == 0u || !s) return 0u;
    size_t pos = 0u;
    int n = snprintf(out + pos, cap - pos,
                     "dp en=%u(lvl=%u) stage=%u alt=%u(%u) active=%u lanes=%u rev=%u hpd=%u pin=%u mux=%u svid=%#x pan=%u/%u(r%u rx=%u ack=%u op=%#x:%u rc=%#x)\n",
                     s->enabled, s->dp_level, s->stage, s->alt_valid, s->alt_count, s->dp_active,
                     s->dp_active ? (s->four_lane ? 4u : 2u) : 0u,
                     s->reverse, s->hpd_state, s->pin_assign, s->mux_ctrl, s->svid,
                     s->pan_en_sent, s->pan_en_acked, s->pan_en_retries,
                     s->pan_rx_count, s->pan_ack_sent, s->pan_last_op, s->pan_last_len, s->pan_last_res);
    if (n < 0) { out[0] = '\0'; return 0u; }
    pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;

    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "hw fsa=%u(%#x) ps5169=%u(%#x) dpver=%#x com_aux=%#x gdsc=%#x aux_cbcr=%#x\n",
                     s->fsa_ok, s->fsa_id, s->ps5169_ok, s->ps5169_id,
                     s->dp_hw_version, s->usb_com_aux, s->disp_gdsc, s->disp_aux_cbcr);
        if (n > 0) pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;
    }

    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "aux ok=%u err=%u stat=%#x dpcd=%u(rev=%#x rate=%u lanes=%u ef=%u tps3=%u tps4=%u) sink=%u base=%x/%x/%u aux14=%x ext=%u:%x/%x/%u hbr3fail=%u\n",
                     s->aux_ok, s->aux_err, s->aux_last_stat, s->dpcd_ok,
                     s->dpcd.rev, s->dpcd.max_link_rate_khz, s->dpcd.max_lanes,
                     s->dpcd.enhanced_frame, s->dpcd.tps3_supported, s->dpcd.tps4_supported,
                     s->sink_count, s->base_rev, s->base_bw, s->base_lanes, s->base_aux,
                     s->ext_state, s->ext_rev, s->ext_bw, s->ext_lanes, s->hbr3_failed);
        if (n > 0) pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;
    }

    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "link trained=%u(cr=%u eq=%u v=%u p=%u) rate=%u lanes=%u map=%#x ready=%u(%#x) tpg=%u m/n=%u/%u mvid=%#x\n",
                     s->trained, s->cr_ok, s->eq_ok, s->train_v, s->train_p,
                     s->link_rate_khz, s->link_lanes, s->lane_map,
                     s->mainlink_ready, s->mainlink_ready_raw, s->tpg_enabled,
                     s->pixel_m, s->pixel_n, s->mvid);
        if (n > 0) pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;
    }

    if (pos + 1u < cap && (s->dpu_active || s->dpu_flips || s->ext_vblanks || s->ext_underruns)) {
        n = snprintf(out + pos, cap - pos,
                     "dpu active=%u dual=%u ubwc=%u flips=%u uflips=%u uerr=%u(%#x) frames=%u vblanks=%u ur=%u\n",
                     s->dpu_active, s->dpu_dual, s->dpu_ubwc_active,
                     s->dpu_flips, s->dpu_ubwc_flips, s->dpu_ubwc_errors, s->dpu_ubwc_last_err,
                     s->dpu_frames, s->ext_vblanks, s->ext_underruns);
        if (n > 0) pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;
    }

    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "edid ok=%u bytes=%u mfg=%s prod=%#x size=%ux%ucm name=\"%s\" audio=%u(%uch) modes=%u\n",
                     s->edid.valid, s->edid_bytes,
                     s->edid.mfg[0] ? s->edid.mfg : "-",
                     s->edid.product_id, s->edid.width_cm, s->edid.height_cm,
                     s->edid.name, s->edid.audio_supported, s->edid.audio_max_ch,
                     s->edid.mode_count);
        if (n > 0) pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;
    }

    for (unsigned i = 0; i < s->edid.mode_count && pos + 1u < cap; ++i) {
        const struct ShengDpTiming *m = &s->edid.modes[i];
        n = snprintf(out + pos, cap - pos,
                     "mode[%u] %ux%u@%u pclk=%u hb=%u hfp=%u hsw=%u vb=%u vfp=%u vsw=%u pol=%u%u%s\n",
                     i, m->h_active, m->v_active, m->refresh_hz, m->pixel_clock_khz,
                     m->h_blank, m->h_front_porch, m->h_sync_width,
                     m->v_blank, m->v_front_porch, m->v_sync_width,
                     m->h_sync_neg, m->v_sync_neg, m->preferred ? " pref" : "");
        if (n > 0) pos = ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1u;
    }
    return pos;
}

#ifdef __cplusplus
}
#endif

#endif // SHENG_DP_CORE_H
