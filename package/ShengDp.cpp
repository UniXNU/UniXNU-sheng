// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi Pad 6S Pro (sheng / SM8550) USB-C DisplayPort Alt-Mode driver.
//   - Phase 1 (dp>=1): PMIC GLINK AltMode (owner 32780), FSA4480 SBU AUX switch (shared i2c_hub_2),
//     PS5169 retimer / QMP v6 Combo DP PHY coordination, DISPCC AUX clock, polled DPTX0 AUX/DPCD/EDID.
//   - Phase 2 (dp>=2 or ctrl=4): QMP v6 DP SERDES PLL, SM8550 v5/v6 swing & pre-emphasis,
//     DISPCC DPTX0 link/pixel0 clocks, DP 1.4 CR+EQ Link Training, MSA/TU/MVID/NVID, P0 hardware TPG.
//   - Phase 3 (dp>=3): SM8550 DPU 9.0 CTL_1/INTF_0 scanout pipeline & ShengExternalDisplay hotplug.
// Strictly gated behind boot-arg dp=<1|2|3>; zero side effects when unset or 0.

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "ShengDp.h"
#include "ShengDpCore.h"
#include "ShengQmpDpTables.h"

#ifdef __APPLE__
#define SHENG_DP_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_DP_RO_CONST
#endif

extern "C" {
int sheng_i2c_hub2_xfer(uint8_t addr, uint8_t reg, uint8_t *val, int is_write) __attribute__((weak_import));
int qcom_ps5169_set_mode(uint8_t mode, bool reverse, uint16_t *outId) __attribute__((weak_import));
int qcom_qmp_set_dp_mode(bool dpActive, bool fourLane, bool reverse) __attribute__((weak_import));
void sheng_ext_vblank_enable(bool on) __attribute__((weak_import));
uint32_t sheng_ext_vblank_count(void) __attribute__((weak_import));
uint32_t sheng_ext_underrun_count(void) __attribute__((weak_import));
bool sheng_display_standby_wait_awake(void) __attribute__((weak_import));
bool sheng_dpu9_dp_scaler(bool acquire) __attribute__((weak_import));
void sheng_ext_display_stats(uint32_t out[18]) __attribute__((weak_import));
bool native_dpu_ubwc_ready(void) __attribute__((weak_import));
uint32_t native_dpu_ubwc_hbb(void) __attribute__((weak_import));
void sheng_battery_pan_reenable(void) __attribute__((weak_import));
}

namespace {

struct RegPair {
    uint16_t off;
    uint8_t val;
};

// Linux drivers/phy/qualcomm/phy-qcom-qmp-combo.c: qmp_v4_dp_aux_init (sm8550_usb3dpphy_cfg).
static const RegPair kQmpV4AuxCfg[10] SHENG_DP_RO_CONST = {
    {SHENG_QMP_DP_PHY_AUX_CFG0, 0x00u},
    {SHENG_QMP_DP_PHY_AUX_CFG1, 0x13u},
    {SHENG_QMP_DP_PHY_AUX_CFG2, 0xa4u},
    {SHENG_QMP_DP_PHY_AUX_CFG3, 0x00u},
    {SHENG_QMP_DP_PHY_AUX_CFG4, 0x0au},
    {SHENG_QMP_DP_PHY_AUX_CFG5, 0x26u},
    {SHENG_QMP_DP_PHY_AUX_CFG6, 0x0au},
    {SHENG_QMP_DP_PHY_AUX_CFG7, 0x03u},
    {SHENG_QMP_DP_PHY_AUX_CFG8, 0xb7u},
    {SHENG_QMP_DP_PHY_AUX_CFG9, 0x03u},
};

static const uint8_t kAuxCfg1Cal[3] SHENG_DP_RO_CONST = {0x13u, 0x23u, 0x1du};

struct MmioWin {
    IOMemoryMap *map;
    uintptr_t va;
};

struct ShengDpState {
    IOLock *lock;
    MmioWin gcc39;
    MmioWin qmpPhy;
    MmioWin dispCc;
    MmioWin dpMmio;
    MmioWin mdss;

    uint8_t dpLevel; // 1=AUX/EDID, 2=Link+TPG, 3=Full DPU+ExternalDisplay
    bool dirty;
    bool reprobeReq;
    bool diagProbeReq;
    bool teardownReq;
    bool tpgOnReq;
    bool tpgOffReq;
    bool toggleLaneMapReq;
    bool cycleModeReq;

    bool auxClkOn;
    bool linkClkOn;
    bool pixelClkOn;
    bool phyAuxReady;
    bool phyPowered;
    bool dpuActive;
    bool dpuStopping;        // stop in progress; blocks flips and keeps ownership until poll succeeds
    bool dpuDetachSubmitted; // Stage 1 detach register writes submitted under live pixel clock
    bool dpuDetachLatched;   // Stage 1 pipe/LM detach latched while INTF_0 stayed attached
    bool dpuCtlResetPending; // Stage 2 CTL_SW_RESET issued, awaiting bit 0 clear
    uint8_t dpuStopTimeoutLogged; // bit 0: stop poll timeout, bit 1: reset poll timeout
    bool pendingTeardown;    // incomplete hardware teardown carried across sleep/retry without consuming dirty
    bool pendingTeardownUsbOnly;
    bool pendingTeardownReverse;
    bool pendingTeardownSinkD3;
    bool dpuDual;
    bool scaled;
    bool scalerHeld; // Keep ownership across mode flips until confirmed CTL1 teardown.
    bool dpuUbwcActive;
    volatile uint32_t dpuActiveFlag;
    volatile uint32_t dpActiveFlag;
    bool systemSleeping;
    bool wakePending;
    bool appliedActive;
    bool appliedFourLane;
    bool appliedReverse;
    uint32_t dpuWidth;
    uint32_t dpuHeight;
    uint32_t dpuIova;
    uint32_t dpuStride;
    uint32_t dpuLinearFetchCfg;
    uint8_t auxCfgIdx;
    uint8_t fsaCurEnable;
    bool fsaProbed;
    uint8_t laneMap; // SHENG_DP_LANE_MAP_STRAIGHT (0xe4) or REVERSED (0x1b)
    unsigned modeIdx;
    int lastCtrl;

    uint32_t irqWaitedMs;    // how long an HPD pulse has been looked at without a verdict, 0 none pending
    bool dpuRestarting;      // the display stopped its scanout to start it again in another mode
    bool keepValid;          // keepMode was shown by the display of keepEdid, and the cable has been attached since
    bool keepResumed;        // it was brought back after a lost link
    bool resumeTaken;
    uint64_t keepSince;      // when it was started
    ShengDpTiming keepMode;
    uint8_t keepEdid[128];

    ShengDpHotplugCb hotplugCb;
    void *hotplugCtx;
    ShengDpHotplugRefCb hotplugRetain;
    ShengDpHotplugRefCb hotplugRelease;
    uint64_t hotplugEventSeq;
    bool hotplugReported;

    ShengDpAltmodeEvent alt;
    uint8_t dpcdRaw[16];
    uint8_t edidRaw[512];
    ShengDpStatusSnapshot snap;
};

// Keep static __DATA minimal; ShengDpState is allocated with IOMallocData when dp>=1.
static ShengDpState *volatile gDp = nullptr;
static volatile uint32_t gDpLevel = 0u;
static volatile uint32_t gPanEnSent = 0u;
static volatile uint32_t gPanEnAcked = 0u;
static volatile uint32_t gPanEnRetries = 0u;
static volatile uint32_t gPanRxCount = 0u;
static volatile uint32_t gPanAckSent = 0u;
static volatile uint32_t gPanLastOp = 0u;
static volatile uint32_t gPanLastLen = 0u;
static volatile uint32_t gPanLastRes = 0u;
static volatile uint32_t gEarlyAltValid = 0u;
static ShengDpAltmodeEvent gEarlyAlt = {};

inline uint32_t rd32(uintptr_t base, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

inline void wr32(uintptr_t base, uint32_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t *>(base + off) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

bool waitMask(uintptr_t base, uint32_t off, uint32_t mask, uint32_t want, unsigned tries, unsigned delayUs) {
    for (unsigned i = 0; i < tries; ++i) {
        if ((rd32(base, off) & mask) == want) return true;
        IODelay(delayUs);
    }
    return (rd32(base, off) & mask) == want;
}

bool mapWin(MmioWin &w, uint64_t pa, uint64_t size) {
    if (w.va) return true;
    IODeviceMemory *mem = IODeviceMemory::withRange(pa, size);
    if (!mem) return false;
    w.map = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    w.va = w.map ? static_cast<uintptr_t>(w.map->getVirtualAddress()) : 0u;
    return w.va != 0u;
}

uint32_t dpBootArgLevel() {
    unsigned v = 0u;
    return (PE_parse_boot_argn("dp", &v, sizeof(v)) && v != 0u) ? (v > 3u ? 3u : v) : 0u;
}

// ---- Board I2C: FSA4480 SBU AUX switch over shared i2c_hub_2 ----

bool fsaReadReg(uint8_t reg, uint8_t *out) {
    if (!&sheng_i2c_hub2_xfer || !out) return false;
    return sheng_i2c_hub2_xfer(SHENG_FSA4480_I2C_ADDR, reg, out, 0) == 0;
}

bool fsaWriteReg(uint8_t reg, uint8_t val) {
    if (!&sheng_i2c_hub2_xfer) return false;
    return sheng_i2c_hub2_xfer(SHENG_FSA4480_I2C_ADDR, reg, &val, 1) == 0;
}

bool fsaEnsureProbed(ShengDpState *st) {
    if (st->fsaProbed) return st->snap.fsa_ok != 0u;
    uint8_t id = 0u, en = 0u;
    const bool okId = fsaReadReg(SHENG_FSA4480_REG_DEVICE_ID, &id);
    const bool okEn = okId && fsaReadReg(SHENG_FSA4480_REG_SWITCH_ENABLE, &en);
    st->fsaProbed = okId;
    st->snap.fsa_ok = okId ? 1u : 0u;
    st->snap.fsa_id = id;
    if (okEn) st->fsaCurEnable = en;
    else st->fsaCurEnable = (uint8_t)(SHENG_FSA4480_ENABLE_DEVICE | SHENG_FSA4480_ENABLE_USB);
    return okId;
}

bool fsaConfigure(ShengDpState *st, bool dpActive, bool reverse) {
    if (!fsaEnsureProbed(st)) return false;
    ShengDpFsaPlan plan;
    sheng_dp_plan_fsa4480(dpActive ? 1 : 0, reverse ? 1 : 0, st->fsaCurEnable, &plan);
    if (plan.need_pre_disable) {
        if (!fsaWriteReg(SHENG_FSA4480_REG_SWITCH_ENABLE, plan.pre_enable)) return false;
        IODelay(40);
    }
    if (!fsaWriteReg(SHENG_FSA4480_REG_SWITCH_SELECT, plan.sel)) return false;
    if (!fsaWriteReg(SHENG_FSA4480_REG_SWITCH_ENABLE, plan.enable)) return false;
    if (plan.need_post_delay) IODelay(20);
    st->fsaCurEnable = plan.enable;
    return true;
}

// ---- SM8550 DISPCC DPTX0 clocks (dispcc-sm8550.c) ----

bool dispccBranch(uintptr_t cc, uint32_t cbcrOff, bool enable) {
    uint32_t v = rd32(cc, cbcrOff);
    if (enable) {
        v |= 1u;
        wr32(cc, cbcrOff, v);
        return waitMask(cc, cbcrOff, 1u << 31, 0u, 2000, 5);
    }
    v &= ~1u;
    wr32(cc, cbcrOff, v);
    return true;
}

bool dispccUpdateRcg(uintptr_t cc, uint32_t cmdOff) {
    wr32(cc, cmdOff, rd32(cc, cmdOff) | 1u);
    return waitMask(cc, cmdOff, 1u, 0u, 2000, 5);
}

bool dispccEnableAuxClk(ShengDpState *st) {
    if (!mapWin(st->dispCc, SHENG_DISPCC_BASE, SHENG_DISPCC_SIZE)) return false;
    const uintptr_t cc = st->dispCc.va;
    // Internal DSI owns MDSS_GDSC; verify it is on and never turn it off.
    uint32_t gdsc = rd32(cc, SHENG_DISPCC_MDSS_GDSC);
    if (!(gdsc & (1u << 31))) {
        wr32(cc, SHENG_DISPCC_MDSS_GDSC, (gdsc & ~1u) | (1u << 11));
        waitMask(cc, SHENG_DISPCC_MDSS_GDSC, 1u << 31, 1u << 31, 2000, 50);
        gdsc = rd32(cc, SHENG_DISPCC_MDSS_GDSC);
    }
    st->snap.disp_gdsc = gdsc;
    if (!(gdsc & (1u << 31))) return false;
    wr32(cc, SHENG_DISPCC_DPTX0_AUX_RCG + 4u, 0u); // BI_TCXO src=0
    dispccUpdateRcg(cc, SHENG_DISPCC_DPTX0_AUX_RCG);
    const bool ok = dispccBranch(cc, SHENG_DISPCC_DPTX0_AUX_CBCR, true);
    st->snap.disp_aux_cbcr = rd32(cc, SHENG_DISPCC_DPTX0_AUX_CBCR);
    st->auxClkOn = ok;
    return ok;
}

bool dispccEnableLinkClks(ShengDpState *st) {
    if (!st->dispCc.va) return false;
    const uintptr_t cc = st->dispCc.va;
    // disp_cc_parent_map_7: src=1 = P_DP0_PHY_PLL_LINK_CLK
    wr32(cc, SHENG_DISPCC_DPTX0_LINK_RCG + 4u, (1u << 8) | 0u);
    dispccUpdateRcg(cc, SHENG_DISPCC_DPTX0_LINK_RCG);
    const bool ok1 = dispccBranch(cc, SHENG_DISPCC_DPTX0_LINK_CBCR, true);
    const bool ok2 = dispccBranch(cc, SHENG_DISPCC_DPTX0_INTF_CBCR, true);
    st->linkClkOn = ok1 && ok2;
    return st->linkClkOn;
}

void dispccDisableLinkClks(ShengDpState *st) {
    if (!st->dispCc.va) return;
    const uintptr_t cc = st->dispCc.va;
    if (st->pixelClkOn) {
        st->pixelClkOn = false;
        __asm__ volatile("dsb sy" ::: "memory");
        dispccBranch(cc, SHENG_DISPCC_DPTX0_PIXEL0_CBCR, false);
        (void)waitMask(cc, SHENG_DISPCC_DPTX0_PIXEL0_CBCR, 1u << 31, 1u << 31, 200, 5);
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 4u, 0u);
        dispccUpdateRcg(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG);
    }
    if (st->linkClkOn) {
        st->linkClkOn = false;
        __asm__ volatile("dsb sy" ::: "memory");
        dispccBranch(cc, SHENG_DISPCC_DPTX0_INTF_CBCR, false);
        dispccBranch(cc, SHENG_DISPCC_DPTX0_LINK_CBCR, false);
        (void)waitMask(cc, SHENG_DISPCC_DPTX0_INTF_CBCR, 1u << 31, 1u << 31, 200, 5);
        (void)waitMask(cc, SHENG_DISPCC_DPTX0_LINK_CBCR, 1u << 31, 1u << 31, 200, 5);
        wr32(cc, SHENG_DISPCC_DPTX0_LINK_RCG + 4u, 0u);
        dispccUpdateRcg(cc, SHENG_DISPCC_DPTX0_LINK_RCG);
    }
}

void dispccDisableAuxClk(ShengDpState *st) {
    if (!st->auxClkOn || !st->dispCc.va) return;
    dispccBranch(st->dispCc.va, SHENG_DISPCC_DPTX0_AUX_CBCR, false);
    st->snap.disp_aux_cbcr = rd32(st->dispCc.va, SHENG_DISPCC_DPTX0_AUX_CBCR);
    st->auxClkOn = false;
}

bool dispccEnablePixelClk(ShengDpState *st, uint32_t pclkHalfKhz, uint32_t linkRateKhz) {
    if (!st->dispCc.va || !pclkHalfKhz) return false;
    const uintptr_t cc = st->dispCc.va;
    // disp_cc_parent_map_4: src=2 = P_DP0_PHY_PLL_VCO_DIV_CLK (RBR: 810 MHz, HBR/HBR2/HBR3: 1350 MHz)
    const uint32_t vcoDivKhz = (linkRateKhz == 162000u) ? 810000u : 1350000u;
    uint32_t m = 1u, n = 1u;
    sheng_dp_rational_approx(pclkHalfKhz, vcoDivKhz, 0xffffu, 0xffffu, &m, &n);
    if (m > n) m = n;

    uint32_t cfg = (2u << 8) | 0u; // src=2, hid_div=0 (/1)
    if (m != n) {
        cfg |= (2u << 12); // DUAL_EDGE MND mode
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 0x08u, m);
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 0x0cu, (~(n - m)) & 0xffffu);
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 0x10u, (~n) & 0xffffu);
    } else {
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 0x08u, 0u);
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 0x0cu, 0u);
        wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 0x10u, 0u);
    }
    wr32(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG + 4u, cfg);
    dispccUpdateRcg(cc, SHENG_DISPCC_DPTX0_PIXEL0_RCG);
    st->snap.pixel_m = m;
    st->snap.pixel_n = n;
    st->pixelClkOn = dispccBranch(cc, SHENG_DISPCC_DPTX0_PIXEL0_CBCR, true);
    return st->pixelClkOn;
}

// ---- SM8550 QMP v6 Combo DP PHY (AUX + PLL + Swing/Pre-emphasis) ----

void phyWriteTbl(uintptr_t base, const ShengQmpDpRegPair *tbl, size_t n) {
    for (size_t i = 0; i < n; ++i) wr32(base, tbl[i].off, tbl[i].val);
}

bool dpQuiesceLinkLocked(ShengDpState *st, bool keepAux);

bool phyAuxInit(ShengDpState *st, bool fourLane, bool reverse) {
    if (!mapWin(st->gcc39, SHENG_GCC_USB3_COM_AUX_PA, 0x1000u) ||
        !mapWin(st->qmpPhy, SHENG_QMP_PHY_BASE, SHENG_QMP_PHY_SIZE) ||
        !mapWin(st->dpMmio, SHENG_DP_MMIO_BASE, SHENG_DP_MMIO_SIZE)) {
        return false;
    }
    // Never assert DP_PHY_CTRL SW_RESET_PLL or power down PHY lanes while DISPCC link/pixel0
    // clocks are still running and parented to the DP PHY PLL (causes SM8550 MDSS NOC hang).
    if (st->dpuActive || st->pixelClkOn || st->linkClkOn || st->phyPowered) {
        if (!dpQuiesceLinkLocked(st, true)) return false;
    }
    if (&qcom_qmp_set_dp_mode) {
        if (qcom_qmp_set_dp_mode(true, fourLane, reverse) != 0) return false;
    }
    st->snap.usb_com_aux = rd32(st->gcc39.va, SHENG_GCC_USB3_COM_AUX_OFF);
    if (st->snap.usb_com_aux & (1u << 31)) return false;

    const uintptr_t ahb = st->dpMmio.va + SHENG_DP_AHB_OFF;
    st->snap.dp_hw_version = rd32(ahb, SHENG_DP_HW_VERSION);

    wr32(ahb, SHENG_DP_PHY_CTRL, 0x5u); // SW_RESET | SW_RESET_PLL
    IODelay(1000);
    wr32(ahb, SHENG_DP_PHY_CTRL, 0x0u);

    const uintptr_t serdes = st->qmpPhy.va + SHENG_QMP_DP_SERDES_OFF;
    const uintptr_t dpPhy  = st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF;
    wr32(dpPhy, SHENG_QMP_DP_PHY_PD_CTL, 0x67u);
    wr32(serdes, SHENG_QMP_SERDES_BIAS_CLKBUF, 0x17u);
    for (unsigned i = 0; i < 10u; ++i) wr32(dpPhy, kQmpV4AuxCfg[i].off, kQmpV4AuxCfg[i].val);
    wr32(dpPhy, SHENG_QMP_DP_PHY_AUX_INT_MASK, 0x1fu);
    st->phyAuxReady = true;
    return true;
}

void phyCalibrateAux(ShengDpState *st) {
    if (!st->qmpPhy.va) return;
    st->auxCfgIdx = (st->auxCfgIdx + 1u) % 3u;
    wr32(st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF, SHENG_QMP_DP_PHY_AUX_CFG1, kAuxCfg1Cal[st->auxCfgIdx]);
}

bool phySetSwingPre(ShengDpState *st, uint32_t linkRateKhz, uint8_t vLevel, uint8_t pLevel) {
    if (!st->qmpPhy.va) return false;
    if (vLevel > 3u) vLevel = 3u;
    if (pLevel > 3u) pLevel = 3u;
    const bool high = (linkRateKhz > 270000u);
    const uint8_t swing = high ? kShengDpSwingHbr23[vLevel][pLevel] : kShengDpSwingHbrRbr[vLevel][pLevel];
    const uint8_t pre   = high ? kShengDpPreHbr23[vLevel][pLevel]   : kShengDpPreHbrRbr[vLevel][pLevel];
    if (swing == 0xffu || pre == 0xffu) return false;
    const uintptr_t tx0 = st->qmpPhy.va + SHENG_QMP_DP_TX0_OFF;
    const uintptr_t tx1 = st->qmpPhy.va + SHENG_QMP_DP_TX1_OFF;
    wr32(tx0, SHENG_QMP_TX_DRV_LVL, swing | 0x20u);
    wr32(tx0, SHENG_QMP_TX_EMP_POST1_LVL, pre | 0x20u);
    wr32(tx1, SHENG_QMP_TX_DRV_LVL, swing | 0x20u);
    wr32(tx1, SHENG_QMP_TX_EMP_POST1_LVL, pre | 0x20u);
    return true;
}

bool phyPllEnable(ShengDpState *st, uint32_t linkRateKhz, uint8_t lanes, bool reverse) {
    if (!st->qmpPhy.va) return false;
    const uintptr_t serdes = st->qmpPhy.va + SHENG_QMP_DP_SERDES_OFF;
    const uintptr_t tx0    = st->qmpPhy.va + SHENG_QMP_DP_TX0_OFF;
    const uintptr_t tx1    = st->qmpPhy.va + SHENG_QMP_DP_TX1_OFF;
    const uintptr_t dpPhy  = st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF;

    wr32(dpPhy, SHENG_QMP_DP_PHY_SPARE0, ((reverse ? 0x20u : 0x10u) | (lanes & 0x0fu)));
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG1, 0x0fu);
    uint32_t pdCtl = 0x01u | 0x04u | 0x20u | 0x40u; // PWRDN | AUX | PLL | CLAMP
    if (lanes == 4u || reverse)  pdCtl |= 0x08u;    // LANE_0_1
    if (lanes == 4u || !reverse) pdCtl |= 0x10u;    // LANE_2_3
    wr32(dpPhy, SHENG_QMP_DP_PHY_PD_CTL, pdCtl);

    phyWriteTbl(serdes, kShengQmpV6DpSerdes, sizeof(kShengQmpV6DpSerdes) / sizeof(kShengQmpV6DpSerdes[0]));
    uint32_t vcoDiv = 1u;
    switch (linkRateKhz) {
    case 162000u:
        phyWriteTbl(serdes, kShengQmpV6DpSerdesRbr, sizeof(kShengQmpV6DpSerdesRbr) / sizeof(kShengQmpV6DpSerdesRbr[0]));
        vcoDiv = 1u;
        break;
    case 270000u:
        phyWriteTbl(serdes, kShengQmpV6DpSerdesHbr, sizeof(kShengQmpV6DpSerdesHbr) / sizeof(kShengQmpV6DpSerdesHbr[0]));
        vcoDiv = 1u;
        break;
    case 540000u:
        phyWriteTbl(serdes, kShengQmpV6DpSerdesHbr2, sizeof(kShengQmpV6DpSerdesHbr2) / sizeof(kShengQmpV6DpSerdesHbr2[0]));
        vcoDiv = 2u;
        break;
    case 810000u:
        phyWriteTbl(serdes, kShengQmpV6DpSerdesHbr3, sizeof(kShengQmpV6DpSerdesHbr3) / sizeof(kShengQmpV6DpSerdesHbr3[0]));
        vcoDiv = 0u;
        break;
    default:
        return false;
    }

    wr32(dpPhy, SHENG_QMP_DP_PHY_VCO_DIV, vcoDiv);
    wr32(dpPhy, SHENG_QMP_DP_PHY_MODE, reverse ? 0x4cu : 0x5cu);
    wr32(dpPhy, SHENG_QMP_DP_PHY_AUX_CFG1, kAuxCfg1Cal[st->auxCfgIdx]);
    wr32(dpPhy, SHENG_QMP_DP_PHY_AUX_CFG2, 0xa4u);
    wr32(dpPhy, SHENG_QMP_DP_PHY_TX01_LANE_CTL, 0x05u);
    phyWriteTbl(tx0, kShengQmpV6DpTx, sizeof(kShengQmpV6DpTx) / sizeof(kShengQmpV6DpTx[0]));
    wr32(dpPhy, SHENG_QMP_DP_PHY_TX23_LANE_CTL, 0x05u);
    phyWriteTbl(tx1, kShengQmpV6DpTx, sizeof(kShengQmpV6DpTx) / sizeof(kShengQmpV6DpTx[0]));
    wr32(dpPhy, SHENG_QMP_DP_PHY_VCO_DIV, vcoDiv);

    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x01u);
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x05u);
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x01u);
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x09u);
    wr32(serdes, SHENG_QMP_SERDES_RESETSM_CNTRL, 0x20u);

    const bool cRdy = waitMask(serdes, SHENG_QMP_SERDES_C_READY_STATUS, 1u, 1u, 100, 200);
    const bool cmn0 = waitMask(serdes, SHENG_QMP_SERDES_CMN_STATUS, 1u, 1u, 100, 200);
    const bool cmn1 = waitMask(serdes, SHENG_QMP_SERDES_CMN_STATUS, 2u, 2u, 100, 200);
    st->snap.phy_cready = rd32(serdes, SHENG_QMP_SERDES_C_READY_STATUS);
    st->snap.phy_cmn    = rd32(serdes, SHENG_QMP_SERDES_CMN_STATUS);
    if (!cRdy || !cmn0 || !cmn1) {
        st->snap.phy_stat = rd32(dpPhy, SHENG_QMP_DP_PHY_STATUS);
        return false;
    }

    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x19u);
    const bool phy0 = waitMask(dpPhy, SHENG_QMP_DP_PHY_STATUS, 1u, 1u, 100, 200);
    const bool phy1 = waitMask(dpPhy, SHENG_QMP_DP_PHY_STATUS, 2u, 2u, 100, 200);
    st->snap.phy_stat = rd32(dpPhy, SHENG_QMP_DP_PHY_STATUS);
    if (!phy0 || !phy1) return false;

    st->phyPowered = true;
    return true;
}

bool phyConfigureLanesPostClk(ShengDpState *st, uint32_t linkRateKhz, uint8_t lanes, bool reverse) {
    const uintptr_t tx0   = st->qmpPhy.va + SHENG_QMP_DP_TX0_OFF;
    const uintptr_t tx1   = st->qmpPhy.va + SHENG_QMP_DP_TX1_OFF;
    const uintptr_t dpPhy = st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF;

    uint32_t bias0, bias1, drvr0, drvr1;
    if (lanes == 1u) {
        bias0 = reverse ? 0x3eu : 0x15u;
        bias1 = reverse ? 0x15u : 0x3eu;
        drvr0 = reverse ? 0x13u : 0x10u;
        drvr1 = reverse ? 0x10u : 0x13u;
    } else if (lanes == 2u) {
        bias0 = reverse ? 0x3fu : 0x15u;
        bias1 = reverse ? 0x15u : 0x3fu;
        drvr0 = 0x10u;
        drvr1 = 0x10u;
    } else {
        bias0 = 0x3fu;
        bias1 = 0x3fu;
        drvr0 = 0x10u;
        drvr1 = 0x10u;
    }
    wr32(tx0, SHENG_QMP_TX_HIGHZ_DRVR_EN, drvr0);
    wr32(tx0, SHENG_QMP_TX_TRANS_BIAS_EN, bias0);
    wr32(tx1, SHENG_QMP_TX_HIGHZ_DRVR_EN, drvr1);
    wr32(tx1, SHENG_QMP_TX_TRANS_BIAS_EN, bias1);

    // Sync serializer FIFO to running DISPCC link_clk.
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x18u);
    IODelay(2000);
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x19u);
    const bool ready = waitMask(dpPhy, SHENG_QMP_DP_PHY_STATUS, 2u, 2u, 100, 200);
    st->snap.phy_stat = rd32(dpPhy, SHENG_QMP_DP_PHY_STATUS);
    if (!ready) return false;

    wr32(tx0, SHENG_QMP_TX_POL_INV, 0x0au);
    wr32(tx1, SHENG_QMP_TX_POL_INV, 0x0au);
    wr32(tx0, SHENG_QMP_TX_DRV_LVL, 0x27u);
    wr32(tx1, SHENG_QMP_TX_DRV_LVL, 0x27u);
    wr32(tx0, SHENG_QMP_TX_EMP_POST1_LVL, 0x20u);
    wr32(tx1, SHENG_QMP_TX_EMP_POST1_LVL, 0x20u);
    (void)phySetSwingPre(st, linkRateKhz, 0u, 0u);
    return true;
}

void phyPowerOff(ShengDpState *st, bool keepAux) {
    if (!st->qmpPhy.va) return;
    const uintptr_t dpPhy = st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF;
    wr32(dpPhy, SHENG_QMP_DP_PHY_CFG, 0x00u);
    IODelay(100);
    wr32(dpPhy, SHENG_QMP_DP_PHY_PD_CTL, keepAux ? 0x67u : 0x02u);
    if (!keepAux) st->phyAuxReady = false;
    st->phyPowered = false;
}

// ---- SM8550 DPTX0 Polled AUX Controller (IRQ masks stay 0 -> zero MDSS SPI 83 conflict) ----

void dpAuxClearPhyIrq(ShengDpState *st) {
    const uintptr_t dpPhy = st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF;
    (void)rd32(dpPhy, SHENG_QMP_DP_PHY_AUX_INT_STAT);
    wr32(dpPhy, SHENG_QMP_DP_PHY_AUX_INT_CLR, 0x1fu);
    wr32(dpPhy, SHENG_QMP_DP_PHY_AUX_INT_CLR, 0x9fu);
    wr32(dpPhy, SHENG_QMP_DP_PHY_AUX_INT_CLR, 0x00u);
}

void dpAuxReset(ShengDpState *st) {
    const uintptr_t aux = st->dpMmio.va + SHENG_DP_AUX_OFF;
    const uint32_t ctrl = rd32(aux, SHENG_DP_AUX_CTRL);
    wr32(aux, SHENG_DP_AUX_CTRL, ctrl | 2u);
    IODelay(1000);
    wr32(aux, SHENG_DP_AUX_CTRL, ctrl & ~2u);
}

void dpAuxEnable(ShengDpState *st) {
    const uintptr_t ahb = st->dpMmio.va + SHENG_DP_AHB_OFF;
    const uintptr_t aux = st->dpMmio.va + SHENG_DP_AUX_OFF;
    wr32(ahb, SHENG_DP_INTR_STATUS, 0u);
    wr32(ahb, SHENG_DP_INTR_STATUS2, 0u);
    wr32(aux, SHENG_DP_HPD_INT_MASK, 0u);
    wr32(aux, SHENG_DP_HPD_REFTIMER, 0x00010013u);
    wr32(aux, SHENG_DP_HPD_EVENT_TIME_0, 0x03e800fau);
    wr32(aux, SHENG_DP_HPD_EVENT_TIME_1, 0x01f407d0u);
    wr32(aux, SHENG_DP_HPD_CTRL, 0x00000001u);
    wr32(aux, SHENG_DP_AUX_TIMEOUT_CNT, 0xffffu);
    wr32(aux, SHENG_DP_AUX_LIMITS, 0xffffu);
    dpAuxReset(st);
    wr32(aux, SHENG_DP_AUX_CTRL, rd32(aux, SHENG_DP_AUX_CTRL) | 1u);
}

int dpAuxTransferOnce(ShengDpState *st, bool native, bool isRead, uint32_t addr,
                      uint8_t *buf, uint8_t size, bool noSendAddr, bool noSendStop) {
    if (!size || size > 16u || !buf) return -4;
    const uintptr_t ahb = st->dpMmio.va + SHENG_DP_AHB_OFF;
    const uintptr_t aux = st->dpMmio.va + SHENG_DP_AUX_OFF;

    const uint32_t stale = rd32(ahb, SHENG_DP_INTR_STATUS) & SHENG_DP_INTR_AUX_ALL;
    if (stale) wr32(ahb, SHENG_DP_INTR_STATUS, stale << 1);

    uint8_t hdr[4];
    hdr[0] = static_cast<uint8_t>(((addr >> 16) & 0x0fu) | (isRead ? 0x10u : 0x00u));
    hdr[1] = static_cast<uint8_t>((addr >> 8) & 0xffu);
    hdr[2] = static_cast<uint8_t>(addr & 0xffu);
    hdr[3] = static_cast<uint8_t>(size - 1u);

    const unsigned txLen = isRead ? 0u : static_cast<unsigned>(size);
    for (unsigned i = 0; i < txLen + 4u; ++i) {
        const uint8_t b = (i < 4u) ? hdr[i] : buf[i - 4u];
        uint32_t reg = (static_cast<uint32_t>(b) << 8) & 0x0000ff00u;
        if (i == 0u) reg |= 0x80000000u;
        wr32(aux, SHENG_DP_AUX_DATA, reg);
    }

    wr32(aux, SHENG_DP_AUX_TRANS_CTRL, 0u);
    dpAuxClearPhyIrq(st);

    uint32_t tc = 0x200u; // GO
    if (!native) {
        tc |= 0x100u; // I2C
        if (noSendAddr) tc |= 0x400u;
        if (noSendStop) tc |= 0x800u;
    }
    wr32(aux, SHENG_DP_AUX_TRANS_CTRL, tc);

    uint32_t stat = 0u;
    for (unsigned i = 0; i < 2500u; ++i) {
        stat = rd32(ahb, SHENG_DP_INTR_STATUS) & SHENG_DP_INTR_AUX_ALL;
        if (stat) break;
        IODelay(20);
    }
    st->snap.aux_last_stat = stat;
    if (stat) wr32(ahb, SHENG_DP_INTR_STATUS, stat << 1);
    wr32(aux, SHENG_DP_AUX_TRANS_CTRL, rd32(aux, SHENG_DP_AUX_TRANS_CTRL) & ~0x200u);

    if (!stat || (stat & (SHENG_DP_INTR_TIMEOUT | SHENG_DP_INTR_AUX_ERR |
                          SHENG_DP_INTR_WRONG_ADDR | SHENG_DP_INTR_WRONG_CNT))) {
        ++st->snap.aux_err;
        dpAuxReset(st);
        return -3;
    }
    if (stat & (SHENG_DP_INTR_NACK_DEFER | SHENG_DP_INTR_I2C_DEFER)) return -2;
    if (stat & SHENG_DP_INTR_I2C_NACK) return -1;
    if (!(stat & SHENG_DP_INTR_AUX_DONE)) {
        ++st->snap.aux_err;
        return -3;
    }

    if (isRead) {
        wr32(aux, SHENG_DP_AUX_DATA, 0x80000000u | 1u);
        (void)rd32(aux, SHENG_DP_AUX_DATA);
        for (unsigned i = 0; i < size; ++i) {
            const uint32_t d = rd32(aux, SHENG_DP_AUX_DATA);
            buf[i] = static_cast<uint8_t>((d >> 8) & 0xffu);
        }
    }
    ++st->snap.aux_ok;
    return static_cast<int>(size);
}

bool dpcdRead(ShengDpState *st, uint32_t addr, uint8_t *buf, uint8_t size) {
    for (unsigned tries = 0; tries < 10u; ++tries) {
        const int rc = dpAuxTransferOnce(st, true, true, addr, buf, size, false, false);
        if (rc == static_cast<int>(size)) return true;
        if (rc == -3 && (tries == 3u || tries == 6u)) phyCalibrateAux(st);
        IODelay(rc == -2 ? 1000u : 2000u);
    }
    return false;
}

bool dpcdWrite(ShengDpState *st, uint32_t addr, const uint8_t *buf, uint8_t size) {
    uint8_t tmp[16];
    if (!buf || size > sizeof(tmp)) return false;
    memcpy(tmp, buf, size);
    for (unsigned tries = 0; tries < 10u; ++tries) {
        const int rc = dpAuxTransferOnce(st, true, false, addr, tmp, size, false, false);
        if (rc == static_cast<int>(size)) return true;
        if (rc == -3 && (tries == 3u || tries == 6u)) phyCalibrateAux(st);
        IODelay(rc == -2 ? 1000u : 2000u);
    }
    return false;
}

bool dpcdWriteByte(ShengDpState *st, uint32_t addr, uint8_t v) {
    return dpcdWrite(st, addr, &v, 1u);
}

bool dpI2cWriteByte(ShengDpState *st, uint8_t i2cAddr, uint8_t val, bool noStop) {
    for (unsigned tries = 0; tries < 8u; ++tries) {
        uint8_t b = val;
        if (dpAuxTransferOnce(st, false, false, i2cAddr, &b, 1u, false, noStop) == 1) return true;
        IODelay(1500);
    }
    return false;
}

bool dpI2cReadChunk(ShengDpState *st, uint8_t i2cAddr, uint8_t *dst, uint8_t len) {
    for (unsigned tries = 0; tries < 10u; ++tries) {
        if (dpAuxTransferOnce(st, false, true, i2cAddr, dst, len, false, false) == static_cast<int>(len)) return true;
        IODelay(1500);
    }
    return false;
}

bool dpReadEdidBlock(ShengDpState *st, unsigned blk, uint8_t out[128]) {
    const uint8_t seg = static_cast<uint8_t>(blk / 2u);
    const uint8_t baseOff = static_cast<uint8_t>((blk & 1u) * 128u);
    for (unsigned off = 0; off < 128u; off += 16u) {
        if (seg > 0u) (void)dpI2cWriteByte(st, 0x30u, seg, true);
        if (!dpI2cWriteByte(st, 0x50u, static_cast<uint8_t>(baseOff + off), true)) return false;
        if (!dpI2cReadChunk(st, 0x50u, out + off, 16u)) return false;
    }
    return sheng_dp_edid_checksum_ok(out) != 0;
}

// ---- Phase 2: SM8550 DPTX0 Link Training, MSA/TU/MVID, and P0 TPG ----

void dpCtrlSwReset(ShengDpState *st) {
    const uintptr_t ahb = st->dpMmio.va + SHENG_DP_AHB_OFF;
    const uint32_t v = rd32(ahb, SHENG_DP_SW_RESET);
    wr32(ahb, SHENG_DP_SW_RESET, v | 1u);
    IODelay(1000);
    wr32(ahb, SHENG_DP_SW_RESET, v & ~1u);
}

void dpCtrlMainlinkEnable(ShengDpState *st) {
    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    uint32_t ctrl = rd32(lnk, SHENG_DP_MAINLINK_CTRL);
    ctrl &= ~(1u | 2u | (1u << 8) | (3u << 23));
    ctrl |= (1u << 25); // FB_BOUNDARY_SEL, keep FLUSH_MODE[24:23]=0
    wr32(lnk, SHENG_DP_MAINLINK_CTRL, ctrl);
    wr32(lnk, SHENG_DP_MAINLINK_CTRL, ctrl | 2u);
    wr32(lnk, SHENG_DP_MAINLINK_CTRL, ctrl);
    wr32(lnk, SHENG_DP_MAINLINK_CTRL, ctrl | 1u);
}

void dpCtrlMainlinkDisable(ShengDpState *st) {
    if (!st->dpMmio.va) return;
    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    wr32(lnk, SHENG_DP_STATE_CTRL, 1u << 8); // PUSH_IDLE
    IODelay(2000);
    wr32(lnk, SHENG_DP_MAINLINK_CTRL, rd32(lnk, SHENG_DP_MAINLINK_CTRL) & ~1u);
    wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
    wr32(lnk, SHENG_DP_SRC_CRC_CTRL, 0u);
    wr32(lnk, SHENG_DP_MISR_CTRL, 0u);
}

void dpCtrlConfigLink(ShengDpState *st, uint8_t lanes) {
    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    wr32(lnk, SHENG_DP_LANE_MAPPING, st->laneMap);
    // Keep HBR2_COMPLIANCE_SCRAMBLER_RESET at hardware default 0x2000 (avoid ERM compliance hijack).
    wr32(lnk, SHENG_DP_HBR2_SCRAM_RESET, 0x00002000u);
    wr32(lnk, SHENG_DP_COMP_MODE_CTRL, 0u);

    uint32_t cfg = (2u << 13); // LSCLK_DIV = 1/4 LCLK
    cfg |= (static_cast<uint32_t>(lanes - 1u) << 4);
    if (st->snap.dpcd.enhanced_frame) cfg |= (1u << 6);
    cfg |= (1u << 2) | (1u << 1) | (1u << 0) | (1u << 8); // progressive | static MVID | sync clk | 8bpc
    wr32(lnk, SHENG_DP_CONFIG_CTRL, cfg);
    wr32(lnk, SHENG_DP_MISC1_MISC0, 0x01u | (1u << 5)); // sync clk + 8bpc RGB
}

bool dpCtrlSetPattern(ShengDpState *st, unsigned pat) {
    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
    if (pat >= 1u && pat <= 4u) {
        const uint32_t stateBit = 1u << (pat - 1u);
        const uint32_t readyBit = 1u << (pat + 2u);
        wr32(lnk, SHENG_DP_STATE_CTRL, stateBit);
        return waitMask(lnk, SHENG_DP_MAINLINK_READY, readyBit, readyBit, 100, 100);
    }
    return true;
}

bool dpCtrlWriteLaneSwing(ShengDpState *st, uint32_t rateKhz, uint8_t lanes, uint8_t v, uint8_t p) {
    (void)phySetSwingPre(st, rateKhz, v, p);
    uint8_t byte = static_cast<uint8_t>((v & 3u) | ((p & 3u) << 3));
    if (v >= 3u) byte |= (1u << 2);
    if (p >= 3u) byte |= (1u << 5);
    uint8_t buf[4] = {byte, byte, byte, byte};
    return dpcdWrite(st, 0x00103u, buf, lanes);
}

bool dpTrainAt(ShengDpState *st, uint32_t rateKhz, uint8_t lanes, bool reverse) {
    st->snap.trained = 0u;
    st->snap.cr_ok = 0u;
    st->snap.eq_ok = 0u;

    if (!dpQuiesceLinkLocked(st, true)) return false;
    IODelay(1000);

    (void)dpcdWriteByte(st, 0x00600u, 0x01u); // Sink D0
    IODelay(2000);

    if (!phyPllEnable(st, rateKhz, lanes, reverse)) return false;
    if (!dispccEnableLinkClks(st)) return false;
    if (!phyConfigureLanesPostClk(st, rateKhz, lanes, reverse)) return false;

    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    const uintptr_t aux = st->dpMmio.va + SHENG_DP_AUX_OFF;
    dpCtrlConfigLink(st, lanes);
    const uint32_t safeLevel = (lanes >= 4u) ? 5u : ((lanes == 2u) ? 8u : 14u);
    wr32(lnk, SHENG_DP_MAINLINK_LEVELS, (rd32(lnk, SHENG_DP_MAINLINK_LEVELS) & 0xfe0u) | safeLevel);
    dpCtrlMainlinkEnable(st);
    dpCtrlSwReset(st);
    if (!(rd32(lnk, SHENG_DP_MAINLINK_CTRL) & 1u)) {
        dpCtrlConfigLink(st, lanes);
        wr32(lnk, SHENG_DP_MAINLINK_LEVELS, (rd32(lnk, SHENG_DP_MAINLINK_LEVELS) & 0xfe0u) | safeLevel);
        dpCtrlMainlinkEnable(st);
    }
    if (!(rd32(aux, SHENG_DP_AUX_CTRL) & 1u)) dpAuxEnable(st);

    uint8_t linkCfg[2];
    linkCfg[0] = sheng_dp_khz_to_bw_code(rateKhz);
    linkCfg[1] = static_cast<uint8_t>(lanes | (st->snap.dpcd.enhanced_frame ? 0x80u : 0x00u));
    if (!dpcdWrite(st, 0x00100u, linkCfg, 2u)) return false;
    (void)dpcdWriteByte(st, 0x00107u, 0x00u);
    (void)dpcdWriteByte(st, 0x00108u, 0x01u); // ANSI 8b/10b

    // Clock Recovery (TPS1)
    uint8_t v = 0u, p = 0u;
    (void)dpCtrlSetPattern(st, 1u);
    (void)dpcdWriteByte(st, 0x00102u, 0x21u);
    (void)dpCtrlWriteLaneSwing(st, rateKhz, lanes, v, p);

    uint8_t lstat[6] = {};
    bool crOk = false;
    uint8_t sameCount = 0u;
    for (unsigned tries = 0; tries < 10u; ++tries) {
        IODelay(1000);
        if (!dpcdRead(st, 0x00202u, lstat, 6u)) break;
        if (sheng_dp_check_cr(lstat, lanes)) { crOk = true; break; }
        const uint8_t prevV = v, prevP = p;
        sheng_dp_adjust_levels(lstat, lanes, &v, &p);
        if (v == prevV && p == prevP) {
            if (++sameCount >= 5u) break;
        } else {
            sameCount = 0u;
        }
        (void)dpCtrlWriteLaneSwing(st, rateKhz, lanes, v, p);
    }
    st->snap.cr_ok = crOk ? 1u : 0u;
    st->snap.train_v = v;
    st->snap.train_p = p;
    if (!crOk) {
        (void)dpcdWriteByte(st, 0x00102u, 0x00u);
        wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
        return false;
    }

    // Channel Equalization (TPS2 / TPS3 / TPS4)
    unsigned pat = 2u;
    uint8_t dpcdPat = 0x22u;
    if (st->snap.dpcd.tps4_supported) { pat = 4u; dpcdPat = 0x07u; }
    else if (st->snap.dpcd.tps3_supported) { pat = 3u; dpcdPat = 0x23u; }
    (void)dpCtrlSetPattern(st, pat);
    (void)dpcdWriteByte(st, 0x00102u, dpcdPat);
    (void)dpCtrlWriteLaneSwing(st, rateKhz, lanes, v, p);

    const uint32_t rdUs = (st->dpcdRaw[14] & 0x7fu) ? static_cast<uint32_t>(st->dpcdRaw[14] & 0x7fu) * 4000u : 4000u;
    bool eqOk = false;
    for (unsigned tries = 0; tries < 6u; ++tries) {
        IODelay(rdUs);
        if (!dpcdRead(st, 0x00202u, lstat, 6u)) break;
        if (!sheng_dp_check_cr(lstat, lanes)) break;
        if (sheng_dp_check_eq(lstat, lanes)) { eqOk = true; break; }
        sheng_dp_adjust_levels(lstat, lanes, &v, &p);
        (void)dpCtrlWriteLaneSwing(st, rateKhz, lanes, v, p);
    }

    (void)dpcdWriteByte(st, 0x00102u, 0x00u);
    wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
    IODelay(1000);

    st->snap.eq_ok = eqOk ? 1u : 0u;
    st->snap.train_v = v;
    st->snap.train_p = p;
    if (eqOk) {
        st->snap.trained = 1u;
        st->snap.link_rate_khz = rateKhz;
        st->snap.link_lanes = lanes;
        st->snap.lane_map = st->laneMap;
        st->snap.stage = 6u;
    }
    return eqOk;
}

bool dpProgramStream(ShengDpState *st, const ShengDpTiming &m, bool enableTpg, bool sendVideo) {
    if (!st->snap.trained || !st->dpMmio.va) return false;
    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    const uintptr_t p0  = st->dpMmio.va + SHENG_DP_P0_OFF;

    // SM8550 wide_bus_supported=true (Linux dp_display.c msm_dp_desc_sc7180): PIXEL0 runs at pclk / 2.
    if (!dispccEnablePixelClk(st, m.pixel_clock_khz / 2u, st->snap.link_rate_khz)) {
        if (st->dpuActive) {
            st->dpuStopping = true;
            st->snap.trained = 0u;
        }
        return false;
    }
    wr32(p0, SHENG_DP_P0_DSC_DTO, 0u);
    dpCtrlConfigLink(st, st->snap.link_lanes);

    ShengDpTuParams tu;
    if (!sheng_dp_calc_tu(&m, st->snap.link_rate_khz, st->snap.link_lanes, &tu)) return false;
    st->snap.mvid = tu.mvid;
    st->snap.nvid = tu.nvid;
    wr32(lnk, SHENG_DP_SW_MVID, tu.mvid);
    wr32(lnk, SHENG_DP_SW_NVID, tu.nvid);

    const uint32_t hTotal = static_cast<uint32_t>(m.h_active) + m.h_blank;
    const uint32_t vTotal = static_cast<uint32_t>(m.v_active) + m.v_blank;
    const uint32_t hBackPorch = (m.h_blank > m.h_front_porch + m.h_sync_width)
        ? (static_cast<uint32_t>(m.h_blank) - m.h_front_porch - m.h_sync_width) : 16u;
    const uint32_t vBackPorch = (m.v_blank > m.v_front_porch + m.v_sync_width)
        ? (static_cast<uint32_t>(m.v_blank) - m.v_front_porch - m.v_sync_width) : 4u;
    const uint32_t hStart = m.h_sync_width + hBackPorch;
    const uint32_t vStart = m.v_sync_width + vBackPorch;

    wr32(lnk, SHENG_DP_TOTAL_HOR_VER, (vTotal << 16) | hTotal);
    wr32(lnk, SHENG_DP_START_HOR_VER, (vStart << 16) | hStart);
    wr32(lnk, SHENG_DP_HSYNC_VSYNC_POL,
         (static_cast<uint32_t>(m.v_sync_neg & 1u) << 31) |
         (static_cast<uint32_t>(m.v_sync_width) << 16) |
         (static_cast<uint32_t>(m.h_sync_neg & 1u) << 15) |
         static_cast<uint32_t>(m.h_sync_width));
    wr32(lnk, SHENG_DP_ACTIVE_HOR_VER, (static_cast<uint32_t>(m.v_active) << 16) | m.h_active);
    wr32(lnk, SHENG_DP_VALID_BOUNDARY, tu.valid_boundary);
    wr32(lnk, SHENG_DP_TU, tu.tu_size - 1u);
    wr32(lnk, SHENG_DP_VALID_BOUNDARY2, tu.valid_boundary2);

    wr32(p0, SHENG_DP_P0_STREAM_CFG, (rd32(lnk, SHENG_DP_MAINLINK_CTRL) >> 8) & 1u);
    wr32(p0, SHENG_DP_P0_INTF_CONFIG, rd32(p0, SHENG_DP_P0_INTF_CONFIG) | (1u << 4)); // DATABUS_WIDEN

    if (enableTpg) {
        const uint32_t tpgHAct = m.h_active / 2u; // widebus halves active count in P0 TPG
        const uint32_t tpgHTot = tpgHAct + hBackPorch + m.h_sync_width + m.h_front_porch;
        const uint32_t hsyncEndX = tpgHTot - m.h_front_porch - 1u;
        const uint32_t dispVStart = vStart * tpgHTot + hStart;
        const uint32_t dispVEnd = (vStart + m.v_active) * tpgHTot - m.h_front_porch - 1u;

        wr32(p0, SHENG_DP_P0_INTF_HSYNC_CTL, (tpgHTot << 16) | m.h_sync_width);
        wr32(p0, SHENG_DP_P0_INTF_VSYNC_PER_F0, vTotal * tpgHTot);
        wr32(p0, SHENG_DP_P0_INTF_VSYNC_PW_F0, m.v_sync_width * tpgHTot);
        wr32(p0, SHENG_DP_P0_INTF_VSYNC_PER_F1, 0u);
        wr32(p0, SHENG_DP_P0_INTF_VSYNC_PW_F1, 0u);
        wr32(p0, SHENG_DP_P0_DISP_HCTL, (hsyncEndX << 16) | hStart);
        wr32(p0, SHENG_DP_P0_ACTIVE_HCTL, 0u);
        wr32(p0, SHENG_DP_P0_DISP_VSTART_F0, dispVStart);
        wr32(p0, SHENG_DP_P0_DISP_VEND_F0, dispVEnd);
        wr32(p0, SHENG_DP_P0_DISP_VSTART_F1, 0u);
        wr32(p0, SHENG_DP_P0_DISP_VEND_F1, 0u);
        wr32(p0, SHENG_DP_P0_ACTIVE_VSTART_F0, 0u);
        wr32(p0, SHENG_DP_P0_ACTIVE_VEND_F0, 0u);
        wr32(p0, SHENG_DP_P0_ACTIVE_VSTART_F1, 0u);
        wr32(p0, SHENG_DP_P0_ACTIVE_VEND_F1, 0u);
        wr32(p0, SHENG_DP_P0_POLARITY_CTL, 0u);

        wr32(p0, SHENG_DP_P0_TPG_MAIN_CTRL, 0x100u); // checkered color bars
        wr32(p0, SHENG_DP_P0_TPG_VIDEO_CFG, 0x05u);  // 8-bit RGB
        wr32(p0, SHENG_DP_P0_BIST_ENABLE, 1u);
        wr32(p0, SHENG_DP_P0_TIMING_ENG_EN, rd32(p0, SHENG_DP_P0_TIMING_ENG_EN) | 0x101u);
        st->snap.tpg_enabled = 1u;
    } else {
        wr32(p0, SHENG_DP_P0_TPG_MAIN_CTRL, 0u);
        wr32(p0, SHENG_DP_P0_BIST_ENABLE, 0u);
        wr32(p0, SHENG_DP_P0_TIMING_ENG_EN, (rd32(p0, SHENG_DP_P0_TIMING_ENG_EN) & ~1u) | 0x100u);
        st->snap.tpg_enabled = 0u;
    }

    const uint32_t safeLevel = (st->snap.link_lanes >= 4u) ? 5u : ((st->snap.link_lanes == 2u) ? 8u : 14u);
    wr32(lnk, SHENG_DP_MAINLINK_LEVELS, (rd32(lnk, SHENG_DP_MAINLINK_LEVELS) & 0xfe0u) | safeLevel);
    uint32_t ml = rd32(lnk, SHENG_DP_MAINLINK_CTRL);
    ml &= ~(3u << 23);
    wr32(lnk, SHENG_DP_MAINLINK_CTRL, ml | 1u | (1u << 25));

    if (st->qmpPhy.va) {
        const uintptr_t dpPhy = st->qmpPhy.va + SHENG_QMP_DP_PHY_OFF;
        wr32(dpPhy, 0xc0u, 3u);
        wr32(dpPhy, 0xc0u, 1u);
    }
    wr32(lnk, SHENG_DP_MISR_CTRL, 0x501u);
    wr32(lnk, SHENG_DP_SRC_CRC_CTRL, 0x101u);

    if (sendVideo) {
        wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
        IODelay(200);
        wr32(lnk, SHENG_DP_STATE_CTRL, 0x80u); // SEND_VIDEO
        st->snap.mainlink_ready = waitMask(lnk, SHENG_DP_MAINLINK_READY, 1u, 1u, 100, 500) ? 1u : 0u;
        st->snap.mainlink_ready_raw = rd32(lnk, SHENG_DP_MAINLINK_READY);
        if (st->snap.mainlink_ready) st->snap.stage = 7u;
    }
    st->snap.active_mode = m;
    st->snap.active_mode_valid = 1u;
    return true;
}

// ---- Phase 3: SM8550 DPU 9.0 Second Scanout Pipeline (CTL_1 + DMA4/5 + LM4/5 + PP4/5 + MERGE_3D_2 + INTF_0) ----

void dpDpuWriteSsppFrame(uintptr_t m, uint32_t dmaBase, const ShengDpSsppFrameRegs &r, bool forceCleanLinear) {
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_SIZE,       r.src_size);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_IMG_SIZE,   r.src_img_size);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_XY,         r.src_xy);
    wr32(m, dmaBase + SHENG_DPU_SSPP_OUT_SIZE,       r.out_size);
    wr32(m, dmaBase + SHENG_DPU_SSPP_OUT_XY,         r.out_xy);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC0_ADDR,      r.src0_addr);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_YSTRIDE0,   r.ystride0);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_FORMAT,     r.src_format);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_UNPACK_PAT, r.unpack_pattern);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_CONST_COLOR, r.const_color);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C0_LR,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C0_TB,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C0_REQ, r.pe_req_size);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C1_LR,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C1_TB,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C1_REQ, r.pe_req_size);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C3_LR,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C3_TB,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SW_PIX_EXT_C3_REQ, r.pe_req_size);
    if (r.ubwc_active) {
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC1_ADDR,        0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC2_ADDR,        r.src2_addr);
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC3_ADDR,        0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_YSTRIDE1,     r.ystride1);
        wr32(m, dmaBase + SHENG_DPU_SSPP_UBWC_STATIC_CTRL, r.ubwc_static_ctrl);
        wr32(m, dmaBase + SHENG_DPU_SSPP_FETCH_CONFIG,     r.fetch_config);
    } else if (forceCleanLinear) {
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC1_ADDR,        0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC2_ADDR,        0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC3_ADDR,        0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_YSTRIDE1,     0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_UBWC_STATIC_CTRL, 0u);
        wr32(m, dmaBase + SHENG_DPU_SSPP_FETCH_CONFIG,     r.fetch_config);
        wr32(m, dmaBase + SHENG_DPU_SSPP_UBWC_ERROR_STATUS, SHENG_DPU_UBWC_ERR_CLEAR);
    }
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_OP_MODE, r.op_mode);
}

void dpDpuResetUbwcPipe(uintptr_t m, uint32_t dmaBase) {
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC1_ADDR,         0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC2_ADDR,         0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC3_ADDR,         0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_YSTRIDE1,      0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_UBWC_STATIC_CTRL,  0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_FETCH_CONFIG,      SHENG_DPU_FETCH_CFG_RESET);
    wr32(m, dmaBase + SHENG_DPU_SSPP_SRC_OP_MODE,       0u);
    wr32(m, dmaBase + SHENG_DPU_SSPP_UBWC_ERROR_STATUS, SHENG_DPU_UBWC_ERR_CLEAR);
}

void dpDpuObserveUbwcErrors(ShengDpState *st, uintptr_t m) {
    const uint32_t bases[2] = {st->scaled ? SHENG_HIDPI_VIG2 : SHENG_DPU_DMA4,
                               st->scaled ? SHENG_HIDPI_VIG3 : SHENG_DPU_DMA5};
    const unsigned count = st->dpuDual ? 2u : 1u;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t err = rd32(m, bases[i] + SHENG_DPU_SSPP_UBWC_ERROR_STATUS);
        if (err) {
            ++st->snap.dpu_ubwc_errors;
            st->snap.dpu_ubwc_last_err = err;
            wr32(m, bases[i] + SHENG_DPU_SSPP_UBWC_ERROR_STATUS, SHENG_DPU_UBWC_ERR_CLEAR);
        }
    }
}

void dpDpuProgramSspp(ShengDpState *st, uint32_t dmaBase, uint32_t sx, uint32_t outX,
                      uint32_t sw, uint32_t sh, uint32_t fullW, uint32_t fullH,
                      uint32_t iova, uint32_t stride, bool solidBlack) {
    const uintptr_t m = st->mdss.va;
    // Clone firmware-tuned SM8550 QoS/LUT/CDP/CLK defaults from VIG0 (read-only), keeping linear fetch.
    // Clear all 3 HBB bits [20:18] (UBWC 4.0 hbbEnc) when cloning VIG0 defaults for linear fetch.
    const uint32_t rawFetch  = rd32(m, SHENG_DPU_VIG0 + 0x048u) & ~(7u << 18);
    const uint32_t fetchCfg  = rawFetch ? rawFetch : SHENG_DPU_FETCH_CFG_RESET;
    st->dpuLinearFetchCfg    = fetchCfg;
    uint32_t dangerLut       = rd32(m, SHENG_DPU_VIG0 + 0x060u);
    uint32_t safeLut         = rd32(m, SHENG_DPU_VIG0 + 0x064u);
    const uint32_t qosCtrl   = rd32(m, SHENG_DPU_VIG0 + 0x06cu);
    const uint32_t creq0     = rd32(m, SHENG_DPU_VIG0 + 0x074u);
    const uint32_t creq1     = rd32(m, SHENG_DPU_VIG0 + 0x078u);
    const uint32_t cdpCntl   = rd32(m, SHENG_DPU_VIG0 + 0x134u);
    const uint32_t clkCtrl   = rd32(m, SHENG_DPU_VIG0 + 0x330u);
    if (!dangerLut) dangerLut = 0x3ffffu; // sm8550_perf_data.danger_lut_tbl[0]
    if (!safeLut)   safeLut   = 0xfe00u;  // sm8550_perf_data.safe_lut_tbl[0]

    ShengDpSsppFrameRegs regs;
    if (sheng_dp_compute_sspp_frame(sx, outX, sw, sh, fullW, fullH, iova, stride,
                                    solidBlack ? 1 : 0, nullptr, SHENG_DPU_UBWC_DEFAULT_HBB,
                                    fetchCfg, &regs)) {
        dpDpuWriteSsppFrame(m, dmaBase, regs, true);
    }
    wr32(m, dmaBase + 0x060u, dangerLut);
    wr32(m, dmaBase + 0x064u, safeLut);
    wr32(m, dmaBase + 0x06cu, qosCtrl);
    wr32(m, dmaBase + 0x074u, creq0);
    wr32(m, dmaBase + 0x078u, creq1);
    wr32(m, dmaBase + 0x0b4u, 0u);
    wr32(m, dmaBase + 0x134u, cdpCntl);
    wr32(m, dmaBase + 0x170u, 0u);          // SSPP_MULTIRECT_OPMODE = single-rect
    wr32(m, dmaBase + 0x330u, clkCtrl);     // SSPP_CLK_CTRL (DPU 9.0 DMA block ends at +0x344)
}

// QSEED 3.2 (SM8550), 8-bit RGB bilinear, no LUT or directional filtering.
// Use the regular SSPP for source crop and the scaler for the per-pipe ratio.
void dpScalePipe(uintptr_t m, uint32_t base, const ShengScalePlan &p) {
    const uint32_t q = base + 0xa00u;
    wr32(m, q + 0x90u, 0u);
    wr32(m, q + 0x94u, 0u);
    wr32(m, q + 0x98u, 0u);
    wr32(m, q + 0x9cu, 0u);
    wr32(m, q + 0x10u, p.dx);
    wr32(m, q + 0x14u, p.dy);
    wr32(m, q + 0x18u, p.dx);
    wr32(m, q + 0x1cu, p.dy);
    wr32(m, q + 0x20u, 0x02040204u);
    wr32(m, q + 0x40u, p.src);
    wr32(m, q + 0x44u, p.src);
    wr32(m, q + 0x48u, p.dst);
    wr32(m, q + 0x04u, (1u << 31) | (1u << 29) | (3u << 16) |
                        (1u << 14) | (1u << 10) | 1u);
}

// Both halves are in global output coordinates, like the R1 source split.
// One CTL flush switches both mixers, fetch masks and frame addresses together.
void dpScaleRoute(uintptr_t m, bool scale) {
    const uint32_t ctl = SHENG_DPU_CTL1;
    const uint32_t layer = scale ? SHENG_HIDPI_LAYER : (1u << 24);
    const uint32_t dma = scale ? 0u : 0x22u;
    wr32(m, ctl + 0x010u, layer);
    wr32(m, ctl + 0x024u, layer);
    wr32(m, ctl + 0x0c8u, dma);
    wr32(m, ctl + 0x0ccu, dma);
    wr32(m, ctl + 0x0fcu, scale ? SHENG_HIDPI_FETCH : (3u << 4));
}

bool dpDpuStopLocked(ShengDpState *st) {
    if (&sheng_ext_vblank_enable) sheng_ext_vblank_enable(false);
    if (!st->dpuActive) return true;
    if (!st->mdss.va) return false;
    if (!st->pixelClkOn) {
        // Block flips and invalidate training immediately; attempt bounded pixel-clock restoration
        // before touching INTF_0/CTL_1 so a failed clock transition does not wedge DPU teardown.
        st->dpuStopping = true;
        st->snap.trained = 0u;
        if (!st->snap.active_mode_valid || !st->snap.link_rate_khz ||
            !dispccEnablePixelClk(st, st->snap.active_mode.pixel_clock_khz / 2u, st->snap.link_rate_khz)) {
            return false;
        }
    }
    const uintptr_t m = st->mdss.va;
    // On SM8550 DPU 9.0, clearing CTL_INTF_ACTIVE/CTL_INTF_MASTER before
    // CTL_FLUSH disconnects CTL_1 from INTF_0's frame trigger, leaving
    // CTL_FLUSH stuck forever. Stage 1 detaches DMA4/5 and LM4/5 while
    // INTF_0, CTL_INTF_ACTIVE, CTL_INTF_MASTER, and MERGE_3D_2 stay valid so
    // the next live VSync latches the empty mixer; Stage 2 stops INTF_0,
    // resets CTL_1, clears routing, and flushes with CTL_START like Linux
    // dpu_encoder_helper_phys_cleanup().
    if (!st->dpuDetachSubmitted) {
        st->dpuStopping = true;
        st->dpuDetachSubmitted = true;
        st->dpuDetachLatched = false;
        st->dpuCtlResetPending = false;
        st->dpuStopTimeoutLogged = 0u;
        if (st->dpuUbwcActive) dpDpuObserveUbwcErrors(st, m);
        wr32(m, SHENG_DPU_CTL1 + 0x010u, 0u);            // CTL_LAYER(LM_4)
        wr32(m, SHENG_DPU_CTL1 + 0x024u, 0u);            // CTL_LAYER(LM_5)
        wr32(m, SHENG_DPU_CTL1 + 0x0c8u, 0u);            // CTL_LAYER_EXT4(LM_4)
        wr32(m, SHENG_DPU_CTL1 + 0x0ccu, 0u);            // CTL_LAYER_EXT4(LM_5)
        wr32(m, SHENG_DPU_CTL1 + 0x0fcu, 0u);            // CTL_FETCH_PIPE_ACTIVE
        if (rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN) & 1u) {
            const uint32_t detachFlush = (st->scaled ? SHENG_HIDPI_FLUSH : SHENG_DPU_FLUSH_DMA4) | SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_CTL |
                                         (st->dpuDual ? ((st->scaled ? 0u : SHENG_DPU_FLUSH_DMA5) | SHENG_DPU_FLUSH_LM5) : 0u);
            wr32(m, SHENG_DPU_CTL1 + 0x018u, detachFlush);
        } else {
            st->dpuDetachLatched = true;
        }
    }
    bool idle = false;
    for (unsigned ms = 0; ms < 80u; ++ms) {
        if (!st->dpuDetachLatched) {
            const bool flushDone = !rd32(m, SHENG_DPU_CTL1 + 0x018u) && !rd32(m, SHENG_DPU_CTL1 + 0x0fcu);
            const bool intfOff = !(rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN) & 1u) &&
                                 !(rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_STATUS) & SHENG_DPU_INTF_STATUS_ACTIVE);
            if (flushDone || intfOff) st->dpuDetachLatched = true;
        }
        if (st->dpuDetachLatched) {
            if (rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN) & 1u)
                wr32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN, 0u);
            if (!(rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN) & 1u) &&
                !(rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_STATUS) & SHENG_DPU_INTF_STATUS_ACTIVE)) {
                idle = true;
                break;
            }
        }
        IOSleep(1);
    }
    if (!idle) {
        if (!(st->dpuStopTimeoutLogged & 1u)) {
            st->dpuStopTimeoutLogged |= 1u;
            IOLog("sheng dp: dpu stop timeout d=%u ctl1=%x/%x/%x/%x i0=%x/%x\n",
                  st->dpuDetachLatched ? 1u : 0u,
                  rd32(m, SHENG_DPU_CTL1 + 0x018u), rd32(m, SHENG_DPU_CTL1 + 0x0fcu),
                  rd32(m, SHENG_DPU_CTL1 + 0x0f4u), rd32(m, SHENG_DPU_CTL1 + 0x134u),
                  rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN),
                  rd32(m, SHENG_DPU_INTF0 + SHENG_DPU_INTF_STATUS));
        }
        st->snap.trained = 0u;
        return false;
    }
    // Stage 2: INTF_0 is stopped and DMA4/5 are detached (or INTF_0 is idle).
    // Match Linux dpu_hw_ctl_reset_control() and phys_cleanup(): wait for
    // CTL_SW_RESET before programming teardown routing or releasing ownership.
    if (!st->dpuCtlResetPending) {
        st->dpuCtlResetPending = true;
        wr32(m, SHENG_DPU_CTL1 + 0x030u, 1u);            // CTL_SW_RESET
    }
    if (!waitMask(m, SHENG_DPU_CTL1 + 0x030u, 1u, 0u, 400u, 5u)) {
        if (!(st->dpuStopTimeoutLogged & 2u)) {
            st->dpuStopTimeoutLogged |= 2u;
            IOLog("sheng dp: dpu ctl1 reset timeout rst=%x\n", rd32(m, SHENG_DPU_CTL1 + 0x030u));
        }
        st->snap.trained = 0u;
        return false;
    }
    wr32(m, SHENG_DPU_CTL1 + 0x014u, 0xf0000000u);       // CTL_TOP (CTL_DEFAULT_GROUP_ID)
    wr32(m, SHENG_DPU_MERGE3D2 + 0x000u, 0u);            // MERGE_3D_MUX = 0
    wr32(m, SHENG_DPU_MERGE3D2 + 0x004u, 0u);            // MERGE_3D_MODE = 0 (precedes CTL_FLUSH)
    wr32(m, SHENG_DPU_LM5 + 0x000u, 0u);                 // clear LM_5 SPLIT_LEFT_RIGHT
    wr32(m, SHENG_DPU_LM5 + 0x004u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x010u, 0u);                // CTL_LAYER(LM_4)
    wr32(m, SHENG_DPU_CTL1 + 0x024u, 0u);                // CTL_LAYER(LM_5)
    wr32(m, SHENG_DPU_CTL1 + 0x0c8u, 0u);                // CTL_LAYER_EXT4(LM_4)
    wr32(m, SHENG_DPU_CTL1 + 0x0ccu, 0u);                // CTL_LAYER_EXT4(LM_5)
    wr32(m, SHENG_DPU_CTL1 + 0x0fcu, 0u);                // CTL_FETCH_PIPE_ACTIVE
    wr32(m, SHENG_DPU_CTL1 + 0x0e4u, 0u);                // CTL_MERGE_3D_ACTIVE
    wr32(m, SHENG_DPU_CTL1 + 0x0f4u, 0u);                // CTL_INTF_ACTIVE
    wr32(m, SHENG_DPU_CTL1 + 0x134u, 0u);                // CTL_INTF_MASTER
    wr32(m, SHENG_DPU_INTF0 + 0x25cu, 0x000f000fu);      // unbind INTF_MUX
    wr32(m, SHENG_DPU_CTL1 + 0x100u, 1u << 2);           // CTL_MERGE_3D_FLUSH (MERGE_3D_2)
    wr32(m, SHENG_DPU_CTL1 + 0x110u, 1u);                // CTL_INTF_FLUSH (INTF_0)
    wr32(m, SHENG_DPU_CTL1 + 0x128u, 1u);                // CTL_PERIPH_FLUSH (INTF_0 -> DP0)
    wr32(m, SHENG_DPU_CTL1 + 0x018u,
         SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_LM5 |
         SHENG_DPU_FLUSH_MERGE3D | SHENG_DPU_FLUSH_PERIPH | SHENG_DPU_FLUSH_INTF | SHENG_DPU_FLUSH_CTL);
    wr32(m, SHENG_DPU_CTL1 + 0x01cu, 1u);                // CTL_START
    if (st->scalerHeld) {
        wr32(m, SHENG_HIDPI_VIG2 + 0xa04u, 0u);
        wr32(m, SHENG_HIDPI_VIG3 + 0xa04u, 0u);
        dpDpuResetUbwcPipe(m, SHENG_HIDPI_VIG2);
        dpDpuResetUbwcPipe(m, SHENG_HIDPI_VIG3);
        sheng_dpu9_dp_scaler(false);
        st->scalerHeld = st->scaled = false;
    }
    st->snap.scaler_width = st->snap.scaler_height = 0;
    // Leave DMA4/DMA5 in clean linear defaults before releasing them back to ShengDpu9Backend.
    dpDpuResetUbwcPipe(m, SHENG_DPU_DMA4);
    if (st->dpuDual) dpDpuResetUbwcPipe(m, SHENG_DPU_DMA5);
    st->dpuActive = st->dpuStopping = st->dpuDetachSubmitted = st->dpuDetachLatched = st->dpuCtlResetPending = false;
    st->dpuStopTimeoutLogged = 0u;
    st->dpuDual = false;
    st->dpuUbwcActive = false;
    st->snap.dpu_active = 0u;
    st->snap.dpu_dual = 0u;
    st->snap.dpu_ubwc_active = 0u;
    __atomic_store_n(&st->dpuActiveFlag, 0u, __ATOMIC_RELEASE);
    return true;
}

bool dpQuiesceLinkLocked(ShengDpState *st, bool keepAux) {
    if (st->dpuActive && !dpDpuStopLocked(st)) return false;
    if (st->dpMmio.va) {
        // Clear P0 TPG/timing engine while pixel0_clk is still running, and disable mainlink
        // while link_clk is still running. Never touch DP_P0/DP_LINK after disabling clocks or
        // resetting the DP PHY PLL (causes immediate SM8550 MDSS NOC hang).
        if (st->pixelClkOn) {
            const uintptr_t p0 = st->dpMmio.va + SHENG_DP_P0_OFF;
            wr32(p0, SHENG_DP_P0_TPG_MAIN_CTRL, 0u);
            wr32(p0, SHENG_DP_P0_BIST_ENABLE, 0u);
            wr32(p0, SHENG_DP_P0_TIMING_ENG_EN, 0u);
        }
        if (st->linkClkOn) dpCtrlMainlinkDisable(st);
    }
    dispccDisableLinkClks(st);
    if (st->phyPowered || !keepAux) {
        phyPowerOff(st, keepAux);
    }
    return true;
}

bool dpDpuStartLocked(ShengDpState *st, const ShengDpTiming &mode, uint32_t iova, uint32_t stride, bool solidBlack) {
    if (st->systemSleeping || !st->snap.trained || !st->dpMmio.va) return false;
    if (!mapWin(st->mdss, SHENG_DPU_MDSS_BASE, SHENG_DPU_MDSS_SIZE)) return false;

    ShengDpDpuPlan plan;
    if (!sheng_dp_dpu_plan_mode(&mode, &plan)) return false;

    // A stream that was running is cut here, or was by the display's own stop just before.
    const bool cut = st->dpuActive || st->dpuRestarting;
    if (st->dpuActive && !dpDpuStopLocked(st)) return false;

    // Pause active DP stream cleanly before reprogramming PIXEL0_RCG / MSA / TU.
    const uintptr_t lnk = st->dpMmio.va + SHENG_DP_LINK_OFF;
    if (st->linkClkOn) {
        wr32(lnk, SHENG_DP_STATE_CTRL, 1u << 8); // PUSH_IDLE
        IODelay(2000);
        wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
    }

    // Train the link again after a cut: the sink loses it (a dock with an AOC 2279W: lanes=0/0 from the change of mode on) and stays dark
    // until it is trained. Also when the mode needs a higher rate than the link has.
    const uint32_t prevRate = st->snap.link_rate_khz;
    uint32_t rate = prevRate;
    if (mode.pixel_clock_khz > sheng_dp_max_pclk_for_link(prevRate, st->snap.link_lanes)) {
        const uint32_t dpcdMax = st->snap.dpcd.max_link_rate_khz;
        const uint32_t needRate = sheng_dp_choose_link_rate(&mode, st->snap.link_lanes, dpcdMax);
        if (needRate > prevRate && needRate <= dpcdMax) rate = needRate;
    }
    if (cut || rate != prevRate) {
        const uint8_t lanes = st->snap.link_lanes;
        const bool rev = st->snap.reverse != 0u;
        if (!dpTrainAt(st, rate, lanes, rev)) {
            if (rate != prevRate) (void)dpTrainAt(st, prevRate, lanes, rev);
            return false;
        }
    }

    // Program PIXEL0_RCG + MSA + TU + P0 (TPG off; defer SEND_VIDEO until INTF_0 starts streaming).
    if (!dpProgramStream(st, mode, false, false) || !st->pixelClkOn) return false;

    const uintptr_t m = st->mdss.va;
    const bool dual = plan.dual_lm != 0u;

    // 1. Disable INTF_0 timing engine while reconfiguring.
    wr32(m, SHENG_DPU_INTF0 + 0x000u, 0u);

    // 2. Program DMA4 (and DMA5 when dual-LM: width > 2560 or pclk > 300 MHz).
    // Under SM8550 DPU_MIXER_SOURCESPLIT, DMA5 takes shared-pair OUT_XY.x = slice_left.
    dpDpuProgramSspp(st, SHENG_DPU_DMA4, 0u, 0u, plan.slice_left, plan.height,
                     plan.width, plan.height, iova, stride, solidBlack);
    if (dual) {
        dpDpuProgramSspp(st, SHENG_DPU_DMA5, plan.slice_left, plan.slice_left, plan.slice_right, plan.height,
                         plan.width, plan.height, iova, stride, solidBlack);
    }

    // 3. Program LM_4 (and LM_5 when dual) with opaque Stage-0 replace blend.
    wr32(m, SHENG_DPU_LM4 + 0x000u, 0u);
    wr32(m, SHENG_DPU_LM4 + 0x004u, (plan.height << 16) | plan.slice_left);
    wr32(m, SHENG_DPU_LM4 + 0x008u, 0u);
    wr32(m, SHENG_DPU_LM4 + 0x010u, 0u);
    wr32(m, SHENG_DPU_LM4 + 0x024u, 0x00ff0000u); // BLEND0_CONST_ALPHA (fg=0xff, bg=0)
    wr32(m, SHENG_DPU_LM4 + 0x020u, 0x00000400u); // BLEND0_OP (opaque FG)
    if (dual) {
        wr32(m, SHENG_DPU_LM5 + 0x000u, 1u << 31); // right half of LM pair (SPLIT_LEFT_RIGHT)
        wr32(m, SHENG_DPU_LM5 + 0x004u, (plan.height << 16) | plan.slice_right);
        wr32(m, SHENG_DPU_LM5 + 0x008u, 0u);
        wr32(m, SHENG_DPU_LM5 + 0x010u, 0u);
        wr32(m, SHENG_DPU_LM5 + 0x024u, 0x00ff0000u);
        wr32(m, SHENG_DPU_LM5 + 0x020u, 0x00000400u);
    } else {
        wr32(m, SHENG_DPU_LM5 + 0x000u, 0u);
        wr32(m, SHENG_DPU_LM5 + 0x004u, 0u);
    }

    // 4. Program PP_4/5 & MERGE_3D_2 (BLEND_3D_H_ROW_INT = 3 when dual, 0 when single).
    wr32(m, SHENG_DPU_PP4 + 0x0e0u, 0u);
    if (dual) wr32(m, SHENG_DPU_PP5 + 0x0e0u, 0u);
    wr32(m, SHENG_DPU_MERGE3D2 + 0x000u, 0u); // MERGE_3D_MUX
    wr32(m, SHENG_DPU_MERGE3D2 + 0x004u, dual ? 3u : 0u); // MERGE_3D_MODE

    // 5. Program INTF_0 (widebus=1, verified bit-for-bit against Linux dpu_hw_intf.c).
    wr32(m, SHENG_DPU_INTF0 + 0x25cu, 0x000f0004u); // INTF_MUX = PINGPONG_4
    wr32(m, SHENG_DPU_INTF0 + 0x008u, plan.hsync_ctl);
    wr32(m, SHENG_DPU_INTF0 + 0x00cu, plan.vsync_per_f0);
    wr32(m, SHENG_DPU_INTF0 + 0x014u, plan.vsync_pw_f0);
    wr32(m, SHENG_DPU_INTF0 + 0x03cu, plan.disp_hctl);
    wr32(m, SHENG_DPU_INTF0 + 0x01cu, plan.disp_vstart_f0);
    wr32(m, SHENG_DPU_INTF0 + 0x024u, plan.disp_vend_f0);
    wr32(m, SHENG_DPU_INTF0 + 0x040u, plan.disp_hctl);
    wr32(m, SHENG_DPU_INTF0 + 0x02cu, plan.act_vstart_f0);
    wr32(m, SHENG_DPU_INTF0 + 0x034u, plan.act_vend_f0);
    wr32(m, SHENG_DPU_INTF0 + 0x044u, 0u);
    wr32(m, SHENG_DPU_INTF0 + 0x048u, 0u);
    wr32(m, SHENG_DPU_INTF0 + 0x04cu, 0u);
    wr32(m, SHENG_DPU_INTF0 + 0x050u, plan.pol_ctl);
    wr32(m, SHENG_DPU_INTF0 + 0x0a8u, 3u); // INTF_FRAME_LINE_COUNT_EN
    wr32(m, SHENG_DPU_INTF0 + 0x004u, (1u << 29) | (1u << 30)); // INTF_CONFIG (ACTIVE_H_EN | ACTIVE_V_EN)
    wr32(m, SHENG_DPU_INTF0 + 0x090u, 0x2100u);     // INTF_PANEL_FORMAT (8bpc RGB)
    wr32(m, SHENG_DPU_INTF0 + 0x060u, 0x00000011u); // INTF_CONFIG2 (DATA_HCTL_EN | DATABUS_WIDEN)
    wr32(m, SHENG_DPU_INTF0 + 0x064u, plan.disp_hctl);
    wr32(m, SHENG_DPU_INTF0 + 0x068u, 0u);

    // 6. Program CTL_1 active path (DPU 9.0 CTL_DEFAULT_GROUP_ID << 28 = 0xf0000000, video mode).
    wr32(m, SHENG_DPU_CTL1 + 0x014u, 0xf0000000u);
    wr32(m, SHENG_DPU_CTL1 + 0x0e8u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x0ecu, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x0f0u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x0e4u, plan.merge_3d_active);
    wr32(m, SHENG_DPU_CTL1 + 0x0f4u, 1u); // CTL_INTF_ACTIVE (INTF_0)
    wr32(m, SHENG_DPU_CTL1 + 0x134u, 1u); // CTL_INTF_MASTER (INTF_0)
    wr32(m, SHENG_DPU_CTL1 + 0x0fcu, plan.fetch_pipe_active);

    // Clear EXT..EXT3 for LM_4 (0x50/0x80/0xb0) & LM_5 (0x54/0x84/0xb4).
    wr32(m, SHENG_DPU_CTL1 + 0x050u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x080u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x0b0u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x054u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x084u, 0u);
    wr32(m, SHENG_DPU_CTL1 + 0x0b4u, 0u);
    // SM8550 DPU_MIXER_SOURCESPLIT: dual-LM stages BOTH DMA4 (bits 3:0) and DMA5 (bits 7:4)
    // identically into LM_4 and LM_5 (verified against Linux dpu_crtc.c:_dpu_crtc_blend_setup).
    const uint32_t ext4Pair = dual ? (2u | (2u << 4)) : 2u;
    wr32(m, SHENG_DPU_CTL1 + 0x010u, 1u << 24);               // CTL_LAYER(LM_4) = BORDER_OUT
    wr32(m, SHENG_DPU_CTL1 + 0x0c8u, ext4Pair);               // CTL_LAYER_EXT4(LM_4)
    wr32(m, SHENG_DPU_CTL1 + 0x024u, dual ? (1u << 24) : 0u); // CTL_LAYER(LM_5)
    wr32(m, SHENG_DPU_CTL1 + 0x0ccu, dual ? ext4Pair : 0u);   // CTL_LAYER_EXT4(LM_5)

    // Always flush MERGE_3D_2 and LM_5/DMA_5 on start so dual->single mode switches latch MERGE_3D_MODE=0 cleanly.
    wr32(m, SHENG_DPU_CTL1 + 0x100u, 1u << 2); // CTL_MERGE_3D_FLUSH (MERGE_3D_2)
    wr32(m, SHENG_DPU_CTL1 + 0x110u, 1u); // CTL_INTF_FLUSH (INTF_0)
    wr32(m, SHENG_DPU_CTL1 + 0x128u, 1u); // CTL_PERIPH_FLUSH (INTF_0 -> DP0)
    wr32(m, SHENG_DPU_CTL1 + 0x018u,
         plan.ctl_flush_start | SHENG_DPU_FLUSH_MERGE3D | SHENG_DPU_FLUSH_LM5 | SHENG_DPU_FLUSH_DMA5);
    wr32(m, SHENG_DPU_CTL1 + 0x01cu, 1u); // CTL_START

    // 7. Enable INTF_0 timing engine & VSync IRQ, then cleanly transition SEND_VIDEO (0 -> 0x80).
    wr32(m, SHENG_DPU_INTF0 + 0x000u, 1u);
    if (&sheng_ext_vblank_enable) sheng_ext_vblank_enable(true);

    IODelay(2000);
    wr32(lnk, SHENG_DP_STATE_CTRL, 0u);
    IODelay(200);
    wr32(lnk, SHENG_DP_STATE_CTRL, 0x80u);
    st->snap.mainlink_ready = waitMask(lnk, SHENG_DP_MAINLINK_READY, 1u, 1u, 200, 500) ? 1u : 0u;
    st->snap.mainlink_ready_raw = rd32(lnk, SHENG_DP_MAINLINK_READY);

    st->dpuActive = true;
    st->dpuStopping = st->dpuDetachSubmitted = st->dpuDetachLatched = st->dpuCtlResetPending = false;
    st->dpuStopTimeoutLogged = 0u;
    st->dpuDual = dual;
    st->scaled = false;
    st->dpuUbwcActive = false;
    st->dpuWidth = plan.width;
    st->dpuHeight = plan.height;
    st->dpuIova = iova;
    st->dpuStride = stride;
    st->snap.dpu_active = 1u;
    st->snap.dpu_dual = plan.dual_lm;
    st->snap.dpu_ubwc_active = 0u;
    st->snap.stage = 7u;
    __atomic_store_n(&st->dpuActiveFlag, 1u, __ATOMIC_RELEASE);
    IOLog("sheng dp: dpu start %ux%u@%u dual=%u rdy=%u(%x)\n",
          plan.width, plan.height, mode.refresh_hz, plan.dual_lm,
          st->snap.mainlink_ready, st->snap.mainlink_ready_raw);
    return true;
}

bool dpDpuFlipLocked(ShengDpState *st, uint32_t iova, uint32_t stride,
                     uint32_t width, uint32_t height, bool solidBlack,
                     const ShengDpUbwc *ubwc, uint32_t sw = 0, uint32_t sh = 0, uint32_t bytes = 0) {
    if (st->systemSleeping || !st->dpuActive || st->dpuStopping || !st->pixelClkOn || !st->mdss.va) return false;
    const uintptr_t m = st->mdss.va;
    const uint32_t w = width ? width : st->dpuWidth;
    const uint32_t h = height ? height : st->dpuHeight;
    const bool dual = st->dpuDual;
    const uint32_t sliceL = dual ? (w / 2u) : w;
    const bool scale = sw || sh;
    ShengScalePlan p{};
    if (scale) {
        // Check the live CTL0 route as well as the backend reservation below.
        const uint32_t busy = rd32(m, SHENG_DPU_CTL1 - 0x1000u + 0xfcu);
        if (!dual || solidBlack || w != st->dpuWidth || h != st->dpuHeight ||
            !sheng_hidpi_plan(sw, sh, w, h, stride, bytes, iova, busy, &p)) {
            ++st->snap.scaler_rejects;
            return false;
        }
    }
    const bool wasUbwc = st->dpuUbwcActive;
    const bool wantUbwc = (!solidBlack && ubwc && ubwc->active != 0u);

    if (wasUbwc) {
        dpDpuObserveUbwcErrors(st, m);
    }
    if (wantUbwc && !(&native_dpu_ubwc_ready && native_dpu_ubwc_ready())) {
        return false;
    }

    const uint32_t hbb = (wantUbwc && &native_dpu_ubwc_hbb)
        ? native_dpu_ubwc_hbb()
        : SHENG_DPU_UBWC_DEFAULT_HBB;
    const uint32_t linFetch = st->dpuLinearFetchCfg ? st->dpuLinearFetchCfg : SHENG_DPU_FETCH_CFG_RESET;

    ShengDpSsppFrameRegs regsL;
    ShengDpSsppFrameRegs regsR;
    const uint32_t srcW = scale ? sw : w, srcH = scale ? sh : h;
    const uint32_t srcL = scale ? sw / 2u : sliceL;
    if (!sheng_dp_compute_sspp_frame(0u, 0u, srcL, srcH, srcW, srcH, iova, stride,
                                     solidBlack ? 1 : 0, wantUbwc ? ubwc : nullptr,
                                     hbb, linFetch, &regsL)) {
        return false;
    }
    if (dual && !sheng_dp_compute_sspp_frame(srcL, sliceL, srcW - srcL, srcH, srcW, srcH, iova, stride,
                                             solidBlack ? 1 : 0, wantUbwc ? ubwc : nullptr,
                                             hbb, linFetch, &regsR)) {
        return false;
    }

    const bool change = st->scaled != scale;
    const bool cleanLinear = !wantUbwc && (wasUbwc || change);
    uint32_t flush = SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_CTL;
    if (scale) {
        // Acquire only after validating both halves, before writing either pipe.
        if (!st->scalerHeld) {
            if (!&sheng_dpu9_dp_scaler || !sheng_dpu9_dp_scaler(true)) {
                ++st->snap.scaler_rejects;
                return false;
            }
            st->scalerHeld = true;
        }
        if (change) {
            // Clone R1 QoS and clock settings with an inert solid fill before the first commit.
            dpDpuProgramSspp(st, SHENG_HIDPI_VIG2, 0, 0, sliceL, h, w, h, 0, 0, true);
            dpDpuProgramSspp(st, SHENG_HIDPI_VIG3, sliceL, sliceL, sliceL, h, w, h, 0, 0, true);
        }
        regsL.out_size = regsR.out_size = p.dst;
        dpDpuWriteSsppFrame(m, SHENG_HIDPI_VIG2, regsL, cleanLinear);
        dpDpuWriteSsppFrame(m, SHENG_HIDPI_VIG3, regsR, cleanLinear);
        dpScalePipe(m, SHENG_HIDPI_VIG2, p);
        dpScalePipe(m, SHENG_HIDPI_VIG3, p);
        flush |= SHENG_HIDPI_FLUSH | SHENG_DPU_FLUSH_LM5;
        ++st->snap.scaler_flips;
    } else {
        dpDpuWriteSsppFrame(m, SHENG_DPU_DMA4, regsL, cleanLinear);
        if (wantUbwc && !wasUbwc) {
            wr32(m, SHENG_DPU_DMA4 + SHENG_DPU_SSPP_UBWC_ERROR_STATUS, SHENG_DPU_UBWC_ERR_CLEAR);
        }
        flush |= SHENG_DPU_FLUSH_DMA4;
        if (dual) {
            dpDpuWriteSsppFrame(m, SHENG_DPU_DMA5, regsR, cleanLinear);
            if (wantUbwc && !wasUbwc) {
                wr32(m, SHENG_DPU_DMA5 + SHENG_DPU_SSPP_UBWC_ERROR_STATUS, SHENG_DPU_UBWC_ERR_CLEAR);
            }
            flush |= SHENG_DPU_FLUSH_DMA5 | SHENG_DPU_FLUSH_LM5;
        }
    }
    if (change) {
        dpScaleRoute(m, scale);
        flush |= SHENG_HIDPI_FLUSH | SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_DMA5;
    }
    st->scaled = scale;
    st->snap.scaler_width = sw;
    st->snap.scaler_height = sh;
    wr32(m, SHENG_DPU_CTL1 + 0x018u, flush);
    st->dpuIova = iova;
    st->dpuStride = wantUbwc ? ubwc->pixel_pitch : stride;
    st->dpuUbwcActive = wantUbwc;
    st->snap.dpu_ubwc_active = wantUbwc ? 1u : 0u;
    ++st->snap.dpu_flips;
    if (wantUbwc) ++st->snap.dpu_ubwc_flips;
    return true;
}

bool trainAndStartLocked(ShengDpState *st, bool fourLane, bool reverse, bool enableTpg, bool sendVideo) {
    if (!st->snap.dpcd_ok) return false;
    const uint8_t phyMaxLanes = fourLane ? 4u : 2u;
    const uint8_t availLanes = (st->snap.dpcd.max_lanes < phyMaxLanes) ? st->snap.dpcd.max_lanes : phyMaxLanes;
    const uint32_t maxRate = st->snap.dpcd.max_link_rate_khz ? st->snap.dpcd.max_link_rate_khz : 270000u;

    ShengDpTiming mode;
    if (st->snap.edid.valid && st->modeIdx < st->snap.edid.mode_count &&
        st->snap.edid.modes[st->modeIdx].pixel_clock_khz <= sheng_dp_max_pclk_for_link(maxRate, availLanes)) {
        mode = st->snap.edid.modes[st->modeIdx];
    } else {
        (void)sheng_dp_pick_best_mode(&st->snap.edid, availLanes, maxRate, &mode);
    }

    const uint32_t prefRate = sheng_dp_choose_link_rate(&mode, availLanes, maxRate);
    static const uint32_t kDescRates[4] SHENG_DP_RO_CONST = {810000u, 540000u, 270000u, 162000u};

    // Try preferred rate first, then walk down rates; if primary laneMap fails, auto-try reversed laneMap once.
    bool trained = dpTrainAt(st, prefRate, availLanes, reverse);
    if (!trained) {
        for (unsigned r = 0; r < 4u && !trained; ++r) {
            if (kDescRates[r] > maxRate || kDescRates[r] == prefRate) continue;
            trained = dpTrainAt(st, kDescRates[r], availLanes, reverse);
        }
    }
    if (!trained && availLanes > 2u) {
        trained = dpTrainAt(st, prefRate, 2u, reverse) || dpTrainAt(st, 270000u, 2u, reverse);
    }
    if (!trained) {
        // One automatic fallback for sheng data-lanes=<3 2 1 0> PCB lane ordering if straight 0xe4 did not train.
        const uint8_t altMap = (st->laneMap == SHENG_DP_LANE_MAP_STRAIGHT)
            ? SHENG_DP_LANE_MAP_REVERSED : SHENG_DP_LANE_MAP_STRAIGHT;
        st->laneMap = altMap;
        trained = dpTrainAt(st, prefRate, availLanes, reverse) || dpTrainAt(st, 270000u, availLanes, reverse);
        if (!trained) st->laneMap = (altMap == SHENG_DP_LANE_MAP_REVERSED) ? SHENG_DP_LANE_MAP_STRAIGHT : SHENG_DP_LANE_MAP_REVERSED;
    }

    if (!trained) {
        IOLog("sheng dp: link train failed rate=%u lanes=%u map=%x cr=%u eq=%u\n",
              prefRate, availLanes, st->laneMap, st->snap.cr_ok, st->snap.eq_ok);
        return false;
    }

    // Re-check chosen mode against actual trained link capacity.
    if (mode.pixel_clock_khz > sheng_dp_max_pclk_for_link(st->snap.link_rate_khz, st->snap.link_lanes)) {
        (void)sheng_dp_pick_best_mode(&st->snap.edid, st->snap.link_lanes, st->snap.link_rate_khz, &mode);
    }
    const bool ok = dpProgramStream(st, mode, enableTpg, sendVideo);
    IOLog("sheng dp: trained %u/%uln map=%x mode=%ux%u@%u tpg=%u rdy=%u(%x)\n",
          st->snap.link_rate_khz, st->snap.link_lanes, st->laneMap,
          mode.h_active, mode.v_active, mode.refresh_hz,
          st->snap.tpg_enabled, st->snap.mainlink_ready, st->snap.mainlink_ready_raw);
    return ok;
}

void clearSinkInfo(ShengDpState *st) {
    st->snap.dpcd_ok = 0u;
    memset(&st->snap.dpcd, 0, sizeof(st->snap.dpcd));
    memset(st->dpcdRaw, 0, sizeof(st->dpcdRaw));
    st->snap.sink_count = 0u;
    st->snap.edid_bytes = 0u;
    memset(&st->snap.edid, 0, sizeof(st->snap.edid));
    st->snap.trained = 0u;
    st->snap.cr_ok = 0u;
    st->snap.eq_ok = 0u;
    st->snap.tpg_enabled = 0u;
    st->snap.mainlink_ready = 0u;
    st->snap.mainlink_ready_raw = 0u;
    st->snap.active_mode_valid = 0u;
}

void notifyHotplugUnlocked(ShengDpState *st, bool connected) {
    IOLockLock(st->lock);
    const ShengDpHotplugCb cb = st->hotplugCb;
    void *ctx = st->hotplugCtx;
    const ShengDpHotplugRefCb ret = st->hotplugRetain;
    const ShengDpHotplugRefCb rel = st->hotplugRelease;
    if ((connected && st->systemSleeping) || st->hotplugReported == connected) {
        IOLockUnlock(st->lock);
        return;
    }
    st->hotplugReported = connected;
    ++st->hotplugEventSeq;
    if (cb && ret) ret(ctx);
    IOLockUnlock(st->lock);
    if (cb) {
        cb(connected, ctx);
        if (rel) rel(ctx);
    }
}

bool teardownDpLocked(ShengDpState *st, bool usbOnly, bool reverse, bool sendSinkD3) {
    if (!dpQuiesceLinkLocked(st, true)) return false;
    if (sendSinkD3 && st->phyAuxReady && st->snap.dpcd_ok) {
        (void)dpcdWriteByte(st, 0x00600u, 0x02u); // Sink D3 while cable still attached (sleep)
    }
    phyPowerOff(st, false);
    dispccDisableAuxClk(st);
    (void)fsaConfigure(st, false, reverse);
    if (&qcom_ps5169_set_mode) {
        uint16_t id = 0u;
        const int rc = qcom_ps5169_set_mode(usbOnly ? SHENG_PS5169_USB : SHENG_PS5169_SAFE, reverse, &id);
        st->snap.ps5169_ok = (rc == 0) ? 1u : 0u;
        if (id) st->snap.ps5169_id = id;
    }
    if (&qcom_qmp_set_dp_mode) (void)qcom_qmp_set_dp_mode(false, false, reverse);
    clearSinkInfo(st);
    st->appliedActive = false;
    st->irqWaitedMs = 0u;
    st->dpuRestarting = false;
    st->keepValid = false;
    st->snap.dp_active = 0u;
    __atomic_store_n(&st->dpActiveFlag, 0u, __ATOMIC_RELEASE);
    st->snap.stage = 1u;
    return true;
}

// Looks at the link after an HPD pulse until it is good (SHENG_DP_IRQ_KEEP) or has been bad for too long (SHENG_DP_IRQ_LOST).
// SHENG_DP_IRQ_WAIT: something newer has to be handled first; irqWaitedMs then makes the worker come back with the time already spent.
// Called with the lock held and returns with it held, but lets go of it between two looks.
int dpSettleIrqLocked(ShengDpState *st) {
    const uint8_t lanes = st->snap.link_lanes ? st->snap.link_lanes : 4u;
    uint32_t waited = st->irqWaitedMs;
    for (bool first = true;; first = false) {
        uint8_t status[8] = {};
        const bool ok = dpcdRead(st, 0x00200u, status, sizeof(status));
        const int action = sheng_dp_irq_action(ok ? 1 : 0, status, lanes, waited);
        if (action != SHENG_DP_IRQ_WAIT || first) {
            IOLog("sheng dp: hpd pulse aux=%u sink=%x irq=%x lanes=%x/%x align=%x after %u ms: %s\n",
                  ok ? 1u : 0u, status[0], status[1], status[2], status[3], status[4], waited,
                  action == SHENG_DP_IRQ_KEEP ? "keep" : (action == SHENG_DP_IRQ_WAIT ? "wait" : "lost"));
        }
        if (action != SHENG_DP_IRQ_WAIT) {
            st->irqWaitedMs = 0u;
            return action;
        }
        IOLockUnlock(st->lock);
        IOSleep(SHENG_DP_IRQ_POLL_MS);
        IOLockLock(st->lock);
        waited += SHENG_DP_IRQ_POLL_MS;
        if (st->systemSleeping || !st->phyAuxReady) {
            st->irqWaitedMs = 0u;   // the wake, or the next plug, starts over
            return SHENG_DP_IRQ_WAIT;
        }
        if (st->dirty || st->reprobeReq || st->teardownReq) {
            st->irqWaitedMs = waited;
            return SHENG_DP_IRQ_WAIT;
        }
    }
}

// Whether a notification leaves the running display alone: same lanes and orientation, the display up (or between two modes), and, after an
// HPD pulse, a link that is good or becomes good again in time.
bool dpKeepRunningLocked(ShengDpState *st, const ShengDpAltmodeEvent &ev, bool fourLane, bool reverse) {
    if (!st->appliedActive || st->appliedFourLane != fourLane || st->appliedReverse != reverse ||
        st->snap.trained == 0u || st->dpuStopping) return false;
    if (st->dpLevel >= 3u && !((st->dpuActive || st->dpuRestarting) && st->hotplugReported)) return false;
    if (!ev.hpd_irq && st->irqWaitedMs == 0u) return true;
    return st->phyAuxReady && dpSettleIrqLocked(st) != SHENG_DP_IRQ_LOST;
}

uint32_t dpMsSince(uint64_t start) {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
    const uint64_t ms = ns / 1000000ull;
    return ms > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(ms);
}

void probeHardwareReadOnly(ShengDpState *st) {
    (void)fsaEnsureProbed(st);
    if (mapWin(st->gcc39, SHENG_GCC_USB3_COM_AUX_PA, 0x1000u)) {
        st->snap.usb_com_aux = rd32(st->gcc39.va, SHENG_GCC_USB3_COM_AUX_OFF);
    }
    if (mapWin(st->dispCc, SHENG_DISPCC_BASE, SHENG_DISPCC_SIZE)) {
        st->snap.disp_gdsc = rd32(st->dispCc.va, SHENG_DISPCC_MDSS_GDSC);
        st->snap.disp_aux_cbcr = rd32(st->dispCc.va, SHENG_DISPCC_DPTX0_AUX_CBCR);
    }
    if (st->auxClkOn && mapWin(st->dpMmio, SHENG_DP_MMIO_BASE, SHENG_DP_MMIO_SIZE)) {
        st->snap.dp_hw_version = rd32(st->dpMmio.va + SHENG_DP_AHB_OFF, SHENG_DP_HW_VERSION);
    }
}

bool runDpDiscoveryLocked(ShengDpState *st, bool fourLane, bool reverse, bool hpdHigh, bool forceProbe) {
    const bool fsaOk = fsaConfigure(st, true, reverse);
    bool psOk = false;
    uint16_t psId = 0u;
    if (&qcom_ps5169_set_mode) {
        psOk = qcom_ps5169_set_mode(fourLane ? SHENG_PS5169_DP4 : SHENG_PS5169_USB_DP2, reverse, &psId) == 0;
        st->snap.ps5169_ok = psOk ? 1u : 0u;
        if (psId) st->snap.ps5169_id = psId;
    }
    if (!fsaOk || !psOk) {
        IOLog("sheng dp: mux setup failed fsa=%u(%x) ps5169=%u(%x)\n",
              fsaOk ? 1u : 0u, st->snap.fsa_id, psOk ? 1u : 0u, st->snap.ps5169_id);
        return false;
    }
    st->snap.stage = 3u;

    if (!dispccEnableAuxClk(st) || !phyAuxInit(st, fourLane, reverse)) {
        IOLog("sheng dp: aux init failed gdsc=%x cbcr=%x com=%x\n",
              st->snap.disp_gdsc, st->snap.disp_aux_cbcr, st->snap.usb_com_aux);
        return false;
    }
    dpAuxEnable(st);
    st->snap.stage = 4u;

    if (!hpdHigh && !forceProbe) {
        clearSinkInfo(st);
        return false;
    }

    IOSleep(20);
    clearSinkInfo(st);

    if (dpcdRead(st, 0x00000u, st->dpcdRaw, sizeof(st->dpcdRaw))) {
        st->snap.dpcd_ok = sheng_dp_dpcd_parse(st->dpcdRaw, &st->snap.dpcd) ? 1u : 0u;
        uint8_t sc = 0u;
        if (dpcdRead(st, 0x00200u, &sc, 1u)) st->snap.sink_count = sc & 0x3fu;
    }

    memset(st->edidRaw, 0, sizeof(st->edidRaw));
    if (dpReadEdidBlock(st, 0u, st->edidRaw)) {
        uint32_t total = 128u;
        unsigned ext = st->edidRaw[126];
        if (ext > 3u) ext = 3u;
        for (unsigned b = 1u; b <= ext; ++b) {
            if (!dpReadEdidBlock(st, b, st->edidRaw + b * 128u)) break;
            total = (b + 1u) * 128u;
        }
        st->snap.edid_bytes = total;
        if (sheng_dp_edid_parse(st->edidRaw, total, &st->snap.edid)) {
            st->snap.stage = 5u;
        }
    }

    IOLog("sheng dp: phase1 lanes=%u rev=%u dpcd=%u(r%x/%u/%uln) edid=%u(%s %u modes)\n",
          fourLane ? 4u : 2u, reverse ? 1u : 0u, st->snap.dpcd_ok, st->snap.dpcd.rev,
          st->snap.dpcd.max_link_rate_khz, st->snap.dpcd.max_lanes,
          st->snap.edid.valid, st->snap.edid.name[0] ? st->snap.edid.name : st->snap.edid.mfg,
          st->snap.edid.mode_count);
    return st->snap.dpcd_ok != 0u;
}

bool dpRunPendingTeardown(ShengDpState *st) {
    IOLockLock(st->lock);
    if (!st->pendingTeardown || st->systemSleeping) {
        const bool ok = !st->pendingTeardown;
        IOLockUnlock(st->lock);
        return ok;
    }
    const bool usbOnly = st->pendingTeardownUsbOnly;
    const bool reverse = st->pendingTeardownReverse;
    const bool sendSinkD3 = st->pendingTeardownSinkD3;
    const bool needUnplug = st->hotplugReported;
    IOLockUnlock(st->lock);
    if (needUnplug) notifyHotplugUnlocked(st, false);
    IOLockLock(st->lock);
    if (st->systemSleeping) {
        IOLockUnlock(st->lock);
        return false;
    }
    const bool ok = teardownDpLocked(st, usbOnly, reverse, sendSinkD3);
    if (ok) {
        st->pendingTeardown = false;
        st->pendingTeardownUsbOnly = false;
        st->pendingTeardownReverse = false;
        st->pendingTeardownSinkD3 = false;
    }
    IOLockUnlock(st->lock);
    return ok;
}

void dpWorker(void *param, wait_result_t) {
    auto *st = static_cast<ShengDpState *>(param);
    thread_set_thread_name(current_thread(), "sheng-dp");

    for (;;) {
        IOLockLock(st->lock);
        if (st->systemSleeping) {
            IOLockUnlock(st->lock);
            IOSleep(100);
            continue;
        }
        const bool wakePending = st->wakePending;
        if (wakePending) st->wakePending = false;
        IOLockUnlock(st->lock);

        if (wakePending) {
            if (&sheng_display_standby_wait_awake) (void)sheng_display_standby_wait_awake();
            IOSleep(150);
            IOLockLock(st->lock);
            const bool stillSleeping = st->systemSleeping;
            IOLockUnlock(st->lock);
            if (stillSleeping) continue;
        }

        // Complete any incomplete hardware teardown BEFORE consuming newer dirty/control requests.
        if (!dpRunPendingTeardown(st)) {
            IOSleep(100);
            continue;
        }

        IOLockLock(st->lock);
        if (st->systemSleeping) {
            IOLockUnlock(st->lock);
            IOSleep(100);
            continue;
        }
        const bool diagReq = st->diagProbeReq;
        const bool tearReq = st->teardownReq;
        st->diagProbeReq = false;
        bool dirty = false, reprobe = false, tpgOn = false, tpgOff = false, toggleMap = false, cycleMode = false;
        if (tearReq) {
            // Consume only teardownReq so any concurrent HPD-high dirty or control event stays queued.
            st->teardownReq = false;
        } else {
            dirty = st->dirty;
            reprobe = st->reprobeReq;
            tpgOn = st->tpgOnReq;
            tpgOff = st->tpgOffReq;
            toggleMap = st->toggleLaneMapReq;
            cycleMode = st->cycleModeReq;
            st->dirty = st->reprobeReq = false;
            st->tpgOnReq = st->tpgOffReq = st->toggleLaneMapReq = st->cycleModeReq = false;
        }
        const ShengDpAltmodeEvent ev = st->alt;
        IOLockUnlock(st->lock);

        if (diagReq) {
            IOLockLock(st->lock);
            probeHardwareReadOnly(st);
            IOLockUnlock(st->lock);
        }
        if (tearReq) {
            notifyHotplugUnlocked(st, false);
            IOLockLock(st->lock);
            if (!teardownDpLocked(st, false, false, false)) {
                st->pendingTeardown = true;
                st->pendingTeardownUsbOnly = false;
                st->pendingTeardownReverse = false;
                st->pendingTeardownSinkD3 = false;
            }
            IOLockUnlock(st->lock);
        } else if (dirty || reprobe || tpgOn || tpgOff || toggleMap || cycleMode) {
            int fourLane = 0, reverse = 0;
            const bool active = sheng_dp_altmode_is_dp_active(&ev, &fourLane, &reverse) != 0;
            bool wantHotplugOn = false, wantHotplugOff = false;

            // Skip redundant TPG-off control requests without disturbing a live stream or pixel clock.
            if (tpgOff && !dirty && !reprobe && !tpgOn && !toggleMap && !cycleMode) {
                IOLockLock(st->lock);
                const bool tpgRunning = st->snap.tpg_enabled != 0u;
                IOLockUnlock(st->lock);
                if (!tpgRunning) {
                    IOSleep(100);
                    continue;
                }
            }

            // Fast idempotent path: if DP is already trained & live with identical lane/orientation
            // (e.g. redundant PD power-role/contract notify while charging through a C2DP hub),
            // do NOT disturb the running QMP DP PHY PLL or DPU INTF_0 pipeline.
            bool skipReconfigure = false;
            if (active && ev.hpd_state != 0u && !reprobe && !tpgOn && !tpgOff && !toggleMap && !cycleMode) {
                IOLockLock(st->lock);
                skipReconfigure = dpKeepRunningLocked(st, ev, fourLane != 0, reverse != 0);
                IOLockUnlock(st->lock);
            }
            if (skipReconfigure) {
                IOSleep(100);
                continue;
            }

            // Never reset DP PHY PLL or disable/reprogram DISPCC link/pixel0 clocks while DPU INTF_0
            // is scanning out: detach ShengExternalDisplay and stop INTF_0 first before any reconfig.
            const bool needHardwareReconfig = active && (dirty || reprobe || tpgOn || tpgOff || toggleMap || cycleMode);
            if (needHardwareReconfig) {
                IOLockLock(st->lock);
                const bool liveNow = st->hotplugReported || st->dpuActive;
                IOLockUnlock(st->lock);
                if (liveNow) {
                    notifyHotplugUnlocked(st, false);
                }
            }

            IOLockLock(st->lock);
            if (st->systemSleeping) {
                st->dirty |= dirty;
                st->reprobeReq |= reprobe;
                st->tpgOnReq |= tpgOn;
                st->tpgOffReq |= tpgOff;
                st->toggleLaneMapReq |= toggleMap;
                st->cycleModeReq |= cycleMode;
                IOLockUnlock(st->lock);
                IOSleep(100);
                continue;
            }
            if (needHardwareReconfig) {
                st->irqWaitedMs = 0u;
                if (st->keepValid && !sheng_dp_resume_again(st->keepResumed ? 1 : 0, dpMsSince(st->keepSince))) st->keepValid = false;
                // Always quiesce DPU, DP_P0, DP_LINK, DISPCC link/pixel0 clocks, and PHY PLL
                // BEFORE runDpDiscoveryLocked()/phyAuxInit() can touch DP_PHY_CTRL SW_RESET_PLL.
                if (!dpQuiesceLinkLocked(st, true)) {
                    st->dirty |= dirty;
                    st->reprobeReq |= reprobe;
                    st->tpgOnReq |= tpgOn;
                    st->tpgOffReq |= tpgOff;
                    st->toggleLaneMapReq |= toggleMap;
                    st->cycleModeReq |= cycleMode;
                    IOLockUnlock(st->lock);
                    IOSleep(100);
                    continue;
                }
            }
            if (toggleMap) {
                st->laneMap = (st->laneMap == SHENG_DP_LANE_MAP_STRAIGHT)
                    ? SHENG_DP_LANE_MAP_REVERSED : SHENG_DP_LANE_MAP_STRAIGHT;
                st->snap.lane_map = st->laneMap;
            }
            if (cycleMode && st->snap.edid.mode_count > 0u) {
                st->modeIdx = (st->modeIdx + 1u) % st->snap.edid.mode_count;
            }
            if (active) {
                st->snap.dp_active = 1u;
                __atomic_store_n(&st->dpActiveFlag, 1u, __ATOMIC_RELEASE);
            }
            st->snap.four_lane = fourLane ? 1u : 0u;
            st->snap.reverse = reverse ? 1u : 0u;

            if (active) {
                const bool forceProbe = reprobe || tpgOn;
                if (!ev.hpd_state && !forceProbe && st->phyAuxReady) {
                    // HPD dropped (e.g. cable unplugging or monitor turned off): link is already
                    // safely quiesced above; keep AUX armed without resetting DP PHY PLL.
                    clearSinkInfo(st);
                    st->appliedActive = false;
                    st->snap.stage = 4u;
                    wantHotplugOff = true;
                } else {
                    if (dirty || reprobe || !st->snap.dpcd_ok) {
                        (void)runDpDiscoveryLocked(st, fourLane != 0, reverse != 0, ev.hpd_state != 0u, forceProbe);
                    }
                    const bool sinkReady = sheng_dp_sink_ready_for_display(
                        st->dpLevel, st->snap.dpcd_ok, st->snap.dpcd.downstream_present,
                        st->snap.sink_count, st->snap.edid.valid, st->snap.edid.mode_count,
                        forceProbe ? 1 : 0) != 0;
                    const bool wantTpg = tpgOn || (!tpgOff && st->dpLevel == 2u);
                    const bool wantTrain = sinkReady && (wantTpg || tpgOff || toggleMap || cycleMode || st->dpLevel >= 2u);
                    if (wantTrain) {
                        const bool sendVid = wantTpg || (st->dpLevel == 2u);
                        if (trainAndStartLocked(st, fourLane != 0, reverse != 0, wantTpg, sendVid)) {
                            st->appliedActive = true;
                            st->appliedFourLane = (fourLane != 0);
                            st->appliedReverse = (reverse != 0);
                            if (st->dpLevel >= 3u && !wantTpg) wantHotplugOn = true;
                        }
                    } else {
                        if (st->snap.dpcd_ok && !sinkReady) {
                            IOLog("sheng dp: idle sink dpcd=1 dwn=%u sink=%u edid=%u modes=%u (waiting for powered display)\n",
                                  st->snap.dpcd.downstream_present, st->snap.sink_count,
                                  st->snap.edid.valid, st->snap.edid.mode_count);
                        }
                        if (!dpQuiesceLinkLocked(st, true)) {
                            st->dirty = true;
                        } else {
                            st->appliedActive = false;
                            if (!ev.hpd_state || !sinkReady) wantHotplugOff = true;
                        }
                    }
                }
            } else if (st->phyAuxReady || st->auxClkOn || st->linkClkOn || st->pixelClkOn ||
                       st->phyPowered || st->dpuActive || st->snap.stage > 2u || st->hotplugReported) {
                wantHotplugOff = true;
            } else {
                st->appliedActive = false;
                st->snap.dp_active = 0u;
                __atomic_store_n(&st->dpActiveFlag, 0u, __ATOMIC_RELEASE);
                st->snap.stage = st->snap.alt_valid ? 2u : 1u;
            }
            IOLockUnlock(st->lock);

            if (wantHotplugOff) {
                notifyHotplugUnlocked(st, false);
                IOLockLock(st->lock);
                if (!active && !teardownDpLocked(st, ev.mux_ctrl == SHENG_DP_MUX_USB3_ONLY, reverse != 0, false)) {
                    st->pendingTeardown = true;
                    st->pendingTeardownUsbOnly = (ev.mux_ctrl == SHENG_DP_MUX_USB3_ONLY);
                    st->pendingTeardownReverse = (reverse != 0);
                    st->pendingTeardownSinkD3 = false;
                }
                IOLockUnlock(st->lock);
            } else if (wantHotplugOn) {
                notifyHotplugUnlocked(st, true);
            }
        }
        IOSleep(100);
    }
}

} // namespace

extern "C" {

void sheng_dp_probe(void) {
    const uint32_t lvl = dpBootArgLevel();
    if (!lvl) return;
    if (__atomic_load_n(&gDp, __ATOMIC_ACQUIRE)) return;

    auto *st = static_cast<ShengDpState *>(IOMallocData(sizeof(ShengDpState)));
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->lock = IOLockAlloc();
    if (!st->lock) {
        IOFreeData(st, sizeof(ShengDpState));
        return;
    }
    st->dpLevel = static_cast<uint8_t>(lvl);
    st->laneMap = SHENG_DP_LANE_MAP_STRAIGHT;
    st->snap.enabled = 1u;
    st->snap.dp_level = static_cast<uint8_t>(lvl);
    st->snap.stage = 1u;
    st->snap.lane_map = st->laneMap;
    __atomic_store_n(&gDpLevel, lvl, __ATOMIC_RELEASE);
    __atomic_store_n(&gDp, st, __ATOMIC_RELEASE);
    if (__atomic_exchange_n(&gEarlyAltValid, 0u, __ATOMIC_ACQ_REL)) {
        IOLockLock(st->lock);
        if (!st->snap.alt_valid) {
            st->alt = gEarlyAlt;
            st->snap.alt_valid = 1u;
            st->snap.alt_count = 1u;
            st->snap.svid = st->alt.svid;
            st->snap.mux_ctrl = st->alt.mux_ctrl;
            st->snap.pin_assign = st->alt.pin_assign;
            st->snap.hpd_state = st->alt.hpd_state;
            st->snap.reverse = (st->alt.orientation == SHENG_DP_ORI_REVERSE) ? 1u : 0u;
            st->snap.stage = 2u;
            st->dirty = true;
        }
        IOLockUnlock(st->lock);
    }

    thread_t th = nullptr;
    if (kernel_thread_start(dpWorker, st, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    }
}

uint32_t sheng_dp_altmode_start(uint8_t *out) {
    if (!out || (!__atomic_load_n(&gDpLevel, __ATOMIC_ACQUIRE) && !dpBootArgLevel())) return 0u;
    return sheng_dp_altmode_encode_pan_en(out);
}

bool sheng_dp_altmode_is_acked(void) {
    return __atomic_load_n(&gPanEnAcked, __ATOMIC_ACQUIRE) != 0u;
}

void sheng_dp_altmode_note_sent(uint32_t retries) {
    __atomic_store_n(&gPanEnSent, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gPanEnRetries, retries, __ATOMIC_RELEASE);
}

void sheng_dp_altmode_reset_link(void) {
    __atomic_store_n(&gPanEnSent, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gPanEnAcked, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gPanEnRetries, 0u, __ATOMIC_RELEASE);
}

uint32_t sheng_dp_altmode_receive(const uint8_t *data, uint32_t length, uint8_t *out) {
    if (!__atomic_load_n(&gDpLevel, __ATOMIC_ACQUIRE) && !dpBootArgLevel()) return 0u;
    __atomic_fetch_add(&gPanRxCount, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&gPanLastLen, length, __ATOMIC_RELEASE);
    if (data && length >= 12u) {
        __atomic_store_n(&gPanLastOp, sheng_dp_le32(data + 8u), __ATOMIC_RELEASE);
    }
    if (data && length >= 16u) {
        __atomic_store_n(&gPanLastRes, sheng_dp_le32(data + 12u), __ATOMIC_RELEASE);
    }
    ShengDpAltmodeEvent ev;
    const int kind = sheng_dp_altmode_decode(data, length, &ev);
    if (kind == SHENG_DP_ALT_ACK) {
        __atomic_store_n(&gPanEnAcked, 1u, __ATOMIC_RELEASE);
        return 0u;
    }
    if (kind != SHENG_DP_ALT_NOTIFY) return 0u;

    __atomic_store_n(&gPanEnAcked, 1u, __ATOMIC_RELEASE);
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (st && st->lock) {
        IOLockLock(st->lock);
        st->alt = ev;
        st->snap.alt_valid = 1u;
        ++st->snap.alt_count;
        st->snap.svid = ev.svid;
        st->snap.mux_ctrl = ev.mux_ctrl;
        st->snap.pin_assign = ev.pin_assign;
        st->snap.hpd_state = ev.hpd_state;
        st->snap.reverse = (ev.orientation == SHENG_DP_ORI_REVERSE) ? 1u : 0u;
        if (st->snap.stage < 2u) st->snap.stage = 2u;
        st->dirty = true;
        IOLockUnlock(st->lock);
    } else {
        gEarlyAlt = ev;
        __atomic_store_n(&gEarlyAltValid, 1u, __ATOMIC_RELEASE);
    }
    if (!out) return 0u;
    __atomic_fetch_add(&gPanAckSent, 1u, __ATOMIC_RELAXED);
    return sheng_dp_altmode_encode_pan_ack(out, ev.port_idx);
}

size_t sheng_dp_format_report(char *out, size_t capacity) {
    if (!out || capacity == 0u) return 0u;
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    ShengDpStatusSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    bool haveRegs = false;
    uint32_t dbgCtlFlush = 0u, dbgCtlFetch = 0u, dbgCtlIntf = 0u, dbgCtlMaster = 0u, dbgIntfEn = 0u, dbgIntfCfg = 0u;
    uint32_t dbgStopping = 0u, dbgDetach = 0u, dbgReset = 0u, dbgHpRep = 0u;
    if (st && st->lock) {
        IOLockLock(st->lock);
        snap = st->snap;
        dbgStopping = st->dpuStopping ? 1u : 0u;
        dbgDetach = st->dpuDetachLatched ? 1u : 0u;
        dbgReset = st->dpuCtlResetPending ? 1u : 0u;
        dbgHpRep = st->hotplugReported ? 1u : 0u;
        if (st->dpuActive && st->mdss.va && !st->systemSleeping && st->pixelClkOn) {
            snap.dpu_frames = rd32(st->mdss.va, SHENG_DPU_INTF0 + 0x0acu);
            dbgCtlFlush = rd32(st->mdss.va, SHENG_DPU_CTL1 + 0x018u);
            dbgCtlFetch = rd32(st->mdss.va, SHENG_DPU_CTL1 + 0x0fcu);
            dbgCtlIntf = rd32(st->mdss.va, SHENG_DPU_CTL1 + 0x0f4u);
            dbgCtlMaster = rd32(st->mdss.va, SHENG_DPU_CTL1 + 0x134u);
            dbgIntfEn = rd32(st->mdss.va, SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN);
            dbgIntfCfg = rd32(st->mdss.va, SHENG_DPU_INTF0 + SHENG_DPU_INTF_STATUS);
            haveRegs = true;
        }
        IOLockUnlock(st->lock);
        if (&sheng_ext_vblank_count) snap.ext_vblanks = sheng_ext_vblank_count();
        if (&sheng_ext_underrun_count) snap.ext_underruns = sheng_ext_underrun_count();
    }
    snap.pan_en_sent = __atomic_load_n(&gPanEnSent, __ATOMIC_ACQUIRE) ? 1u : 0u;
    snap.pan_en_acked = __atomic_load_n(&gPanEnAcked, __ATOMIC_ACQUIRE) ? 1u : 0u;
    snap.pan_en_retries = static_cast<uint8_t>(__atomic_load_n(&gPanEnRetries, __ATOMIC_ACQUIRE) & 0xffu);
    snap.pan_rx_count = __atomic_load_n(&gPanRxCount, __ATOMIC_ACQUIRE);
    snap.pan_ack_sent = __atomic_load_n(&gPanAckSent, __ATOMIC_ACQUIRE);
    snap.pan_last_op = __atomic_load_n(&gPanLastOp, __ATOMIC_ACQUIRE);
    snap.pan_last_len = __atomic_load_n(&gPanLastLen, __ATOMIC_ACQUIRE);
    snap.pan_last_res = __atomic_load_n(&gPanLastRes, __ATOMIC_ACQUIRE);
    size_t pos = sheng_dp_format_status(out, capacity, &snap);
    if (pos + 1u < capacity) {
        const int n = snprintf(out + pos, capacity - pos, "hidpi r2b src=%ux%u scaled=%u busy_or_bad=%u\n",
                               snap.scaler_width, snap.scaler_height, snap.scaler_flips, snap.scaler_rejects);
        if (n > 0) pos += static_cast<size_t>(n) < capacity - pos ? static_cast<size_t>(n) : capacity - pos - 1;
    }
    if (&sheng_ext_display_stats && pos + 1u < capacity) {
        uint32_t e[18] = {};
        sheng_ext_display_stats(e);
        if (e[0] || e[5] || e[6] || e[11]) {
            const int n = snprintf(out + pos, capacity - pos,
                                   "ext conn=%u %ux%u@%u val=%u/%u(r%u) flip=%u/%u vsync=%u hp=%u req=%ux%u->%ux%u dim=%ux%u\n",
                                   e[0], e[1], e[2], e[3], e[5], e[6], e[7], e[8], e[9], e[10], e[11],
                                   e[12], e[13], e[14], e[15], e[16], e[17]);
            if (n > 0) pos = (static_cast<size_t>(n) < capacity - pos) ? pos + static_cast<size_t>(n) : capacity - 1u;
        }
    }
    if (st && pos + 1u < capacity) {
        const int n = haveRegs
            ? snprintf(out + pos, capacity - pos,
                       "dbg ctl1=%x/%x/%x/%x i0=%x/%x q=%u/%u/%u/%u\n",
                       dbgCtlFlush, dbgCtlFetch, dbgCtlIntf, dbgCtlMaster, dbgIntfEn, dbgIntfCfg,
                       dbgStopping, dbgDetach, dbgReset, dbgHpRep)
            : snprintf(out + pos, capacity - pos,
                       "dbg q=%u/%u/%u/%u\n",
                       dbgStopping, dbgDetach, dbgReset, dbgHpRep);
        if (n > 0) pos = (static_cast<size_t>(n) < capacity - pos) ? pos + static_cast<size_t>(n) : capacity - 1u;
    }
    return pos;
}

int sheng_dp_control(int set, int value) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return -1;
    if (!set) return st->lastCtrl;
    if (value < 0 || value > 7) return -2;
    IOLockLock(st->lock);
    st->lastCtrl = value;
    bool needPanReenable = false;
    if (value == 1) {
        st->reprobeReq = true;
        needPanReenable = !st->snap.alt_valid || !sheng_dp_altmode_is_acked();
    }
    else if (value == 2) st->diagProbeReq = true;
    else if (value == 3) st->teardownReq = true;
    else if (value == 4) st->tpgOnReq = true;
    else if (value == 5) st->tpgOffReq = true;
    else if (value == 6) st->toggleLaneMapReq = true;
    else if (value == 7) st->cycleModeReq = true;
    IOLockUnlock(st->lock);
    if (needPanReenable && &sheng_battery_pan_reenable) sheng_battery_pan_reenable();
    return 0;
}

bool sheng_dp_is_ready(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return false;
    IOLockLock(st->lock);
    const bool ready = st->snap.trained != 0u && st->snap.dp_active != 0u;
    IOLockUnlock(st->lock);
    return ready;
}

unsigned sheng_dp_get_edid(uint8_t *out, unsigned max_bytes) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !out || !max_bytes) return 0u;
    IOLockLock(st->lock);
    unsigned n = st->snap.edid_bytes;
    if (n > sizeof(st->edidRaw)) n = sizeof(st->edidRaw);
    if (n > max_bytes) n = max_bytes;
    if (n) memcpy(out, st->edidRaw, n);
    IOLockUnlock(st->lock);
    return n;
}

unsigned sheng_dp_get_modes(struct ShengDpTiming *out, unsigned max_modes) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !out || !max_modes) return 0u;
    IOLockLock(st->lock);
    unsigned n = st->snap.edid.mode_count;
    if (n > max_modes) n = max_modes;
    for (unsigned i = 0; i < n; ++i) out[i] = st->snap.edid.modes[i];
    IOLockUnlock(st->lock);
    return n;
}

bool sheng_dp_get_active_mode(struct ShengDpTiming *out) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !out) return false;
    IOLockLock(st->lock);
    const bool ok = st->snap.active_mode_valid != 0u;
    if (ok) *out = st->snap.active_mode;
    IOLockUnlock(st->lock);
    return ok;
}

bool sheng_dp_get_resume_mode(struct ShengDpTiming *out) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !out) return false;
    IOLockLock(st->lock);
    const bool same = st->keepValid && st->snap.edid_bytes >= sizeof(st->keepEdid) &&
                      memcmp(st->keepEdid, st->edidRaw, sizeof(st->keepEdid)) == 0;
    if (same) *out = st->keepMode;
    st->resumeTaken = same;
    IOLockUnlock(st->lock);
    return same;
}

bool sheng_dp_set_mode(const struct ShengDpTiming *mode, bool enable_tpg) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !mode) return false;
    IOLockLock(st->lock);
    const bool ok = (!st->dpuActive || dpDpuStopLocked(st)) &&
                    dpProgramStream(st, *mode, enable_tpg, enable_tpg);
    IOLockUnlock(st->lock);
    return ok;
}

void sheng_dp_get_identity(char mfg_out[4], uint16_t *prod_out, uint8_t *w_cm_out,
                           uint8_t *h_cm_out, char name_out[16]) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return;
    IOLockLock(st->lock);
    if (mfg_out) memcpy(mfg_out, st->snap.edid.mfg, 4u);
    if (prod_out) *prod_out = st->snap.edid.product_id;
    if (w_cm_out) *w_cm_out = st->snap.edid.width_cm;
    if (h_cm_out) *h_cm_out = st->snap.edid.height_cm;
    if (name_out) memcpy(name_out, st->snap.edid.name, 16u);
    IOLockUnlock(st->lock);
}

bool sheng_dp_hotplug_owner(void *ctx) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return false;
    IOLockLock(st->lock);
    const bool owned = st->hotplugCtx == ctx && st->hotplugCb != nullptr;
    IOLockUnlock(st->lock);
    return owned;
}

uint64_t sheng_dp_hotplug_token(void *ctx, bool connected) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return 0u;
    IOLockLock(st->lock);
    const uint64_t tok = (st->hotplugCtx == ctx && st->hotplugCb != nullptr &&
                          st->hotplugReported == connected)
        ? st->hotplugEventSeq : 0u;
    IOLockUnlock(st->lock);
    return tok;
}

bool sheng_dp_hotplug_current(void *ctx, bool connected, uint64_t token) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || token == 0u) return false;
    IOLockLock(st->lock);
    const bool cur = st->hotplugCtx == ctx && st->hotplugCb != nullptr &&
                     st->hotplugReported == connected && st->hotplugEventSeq == token;
    IOLockUnlock(st->lock);
    return cur;
}

void sheng_dp_set_hotplug_cb_ex(ShengDpHotplugCb cb, void *ctx,
                                ShengDpHotplugRefCb retain_cb,
                                ShengDpHotplugRefCb release_cb) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return;
    IOLockLock(st->lock);
    const bool ownerChanged = (st->hotplugCtx != ctx);
    st->hotplugCb = cb;
    st->hotplugCtx = ctx;
    st->hotplugRetain = retain_cb;
    st->hotplugRelease = release_cb;
    if (!++st->hotplugEventSeq) ++st->hotplugEventSeq;
    if (!cb || ownerChanged) st->hotplugReported = false;
    const bool alreadyReady = (cb != nullptr && !st->systemSleeping && !st->dpuStopping &&
                               !st->pendingTeardown && st->dpLevel >= 3u &&
                               st->snap.trained != 0u && st->snap.dp_active != 0u &&
                               !st->snap.tpg_enabled && !st->hotplugReported &&
                               sheng_dp_sink_ready_for_display(st->dpLevel, st->snap.dpcd_ok,
                                   st->snap.dpcd.downstream_present, st->snap.sink_count,
                                   st->snap.edid.valid, st->snap.edid.mode_count, 0) != 0);
    if (alreadyReady) {
        st->hotplugReported = true;
        if (!++st->hotplugEventSeq) ++st->hotplugEventSeq;
        if (retain_cb) retain_cb(ctx);
    }
    IOLockUnlock(st->lock);
    if (alreadyReady) {
        cb(true, ctx);
        if (release_cb) release_cb(ctx);
    }
}

void sheng_dp_set_hotplug_cb(ShengDpHotplugCb cb, void *ctx) {
    sheng_dp_set_hotplug_cb_ex(cb, ctx, nullptr, nullptr);
}

void sheng_dp_clear_hotplug_cb(void *ctx) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return;
    IOLockLock(st->lock);
    if (st->hotplugCtx == ctx) {
        st->hotplugCb = nullptr;
        st->hotplugCtx = nullptr;
        st->hotplugRetain = nullptr;
        st->hotplugRelease = nullptr;
        st->hotplugReported = false;
        ++st->hotplugEventSeq;
    }
    IOLockUnlock(st->lock);
}

uint32_t sheng_dp_max_pclk_khz(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return 0u;
    IOLockLock(st->lock);
    const uint8_t lanes = st->snap.link_lanes ? st->snap.link_lanes : (st->snap.four_lane ? 4u : 2u);
    const uint32_t maxRate = st->snap.dpcd.max_link_rate_khz ? st->snap.dpcd.max_link_rate_khz : st->snap.link_rate_khz;
    const uint32_t cap = sheng_dp_max_pclk_for_link(maxRate, lanes);
    IOLockUnlock(st->lock);
    return cap;
}

bool sheng_dp_dpu_start(const struct ShengDpTiming *mode, uint32_t iova, uint32_t stride, bool solid_black) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !mode) return false;
    IOLockLock(st->lock);
    const bool restart = st->dpuActive || st->dpuRestarting;
    const bool ok = dpDpuStartLocked(st, *mode, iova, stride, solid_black);
    st->dpuRestarting = false;
    if (!ok && restart) st->dirty = true;   // no picture any more: the worker finds the display again
    if (ok) {
        st->keepMode = *mode;
        memcpy(st->keepEdid, st->edidRaw, sizeof(st->keepEdid));
        st->keepSince = mach_absolute_time();
        st->keepResumed = st->resumeTaken;
        st->resumeTaken = false;
        st->keepValid = st->snap.edid_bytes >= sizeof(st->keepEdid);
    }
    IOLockUnlock(st->lock);
    return ok;
}

bool sheng_dp_dpu_flip_ubwc(uint32_t iova, uint32_t stride, uint32_t width, uint32_t height,
                            bool solid_black, const struct ShengDpUbwc *ubwc) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return false;
    IOLockLock(st->lock);
    const bool ok = dpDpuFlipLocked(st, iova, stride, width, height, solid_black, ubwc);
    IOLockUnlock(st->lock);
    return ok;
}

bool sheng_dp_scaler_available(void) {
    return &sheng_dpu9_dp_scaler != nullptr;
}

bool sheng_dp_dpu_scale(uint32_t iova, uint32_t stride, uint32_t bytes,
                       uint32_t sw, uint32_t sh, const struct ShengDpUbwc *ubwc) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !sw || !sh) return false;
    IOLockLock(st->lock);
    const bool ok = dpDpuFlipLocked(st, iova, stride, 3840u, 2160u, false, ubwc, sw, sh, bytes);
    IOLockUnlock(st->lock);
    return ok;
}

bool sheng_dp_dpu_flip(uint32_t iova, uint32_t stride, uint32_t width, uint32_t height, bool solid_black) {
    return sheng_dp_dpu_flip_ubwc(iova, stride, width, height, solid_black, nullptr);
}

bool sheng_dp_dpu_stop(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return true;
    IOLockLock(st->lock);
    // An unplug takes hotplugReported back before the display stops, so with it still set this is a change of mode.
    const bool restarting = st->dpuActive && st->hotplugReported;
    const bool ok = dpDpuStopLocked(st);
    st->dpuRestarting = ok && restarting;
    IOLockUnlock(st->lock);
    return ok;
}

uint32_t sheng_dp_dpu_frame_count(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !__atomic_load_n(&st->dpuActiveFlag, __ATOMIC_ACQUIRE) || !st->mdss.va) return 0u;
    return rd32(st->mdss.va, SHENG_DPU_INTF0 + 0x0acu);
}

bool sheng_dp_dpu_flush_pending(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !__atomic_load_n(&st->dpuActiveFlag, __ATOMIC_ACQUIRE) || !st->mdss.va) return false;
    return (rd32(st->mdss.va, SHENG_DPU_CTL1 + 0x018u) & (SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_DMA5 | SHENG_HIDPI_FLUSH)) != 0u;
}

bool sheng_dp_dpu_is_active(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    return st && __atomic_load_n(&st->dpuActiveFlag, __ATOMIC_ACQUIRE) != 0u;
}

bool sheng_dp_is_active(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    return st && __atomic_load_n(&st->dpActiveFlag, __ATOMIC_ACQUIRE) != 0u;
}

bool sheng_dp_set_sink_power(bool on) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return false;
    IOLockLock(st->lock);
    const bool ok = !st->systemSleeping && st->phyAuxReady && st->snap.dpcd_ok &&
                    dpcdWriteByte(st, 0x00600u, on ? 0x01u : 0x02u);
    IOLockUnlock(st->lock);
    return ok;
}

void sheng_dp_sleep_quiesce(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return;
    IOLockLock(st->lock);
    st->systemSleeping = true;
    st->wakePending = false;
    const bool reverse = st->snap.reverse != 0u;
    const bool sendSinkD3 = st->alt.hpd_state != 0u;
    const bool hadHw = st->dpuActive || st->phyAuxReady || st->auxClkOn || st->linkClkOn ||
                       st->pixelClkOn || st->phyPowered || st->hotplugReported;
    IOLockUnlock(st->lock);

    if (hadHw) {
        // Detach ShengExternalDisplay synchronously (stops INTF_0, masks INTF_0 VSYNC/UNDERRUN IRQ,
        // releases SMMU slots) before tearing down DP mainlink/clocks/PHY and before ShengDisplayStandby
        // gates shared DISP_CC clocks into deep sleep.
        notifyHotplugUnlocked(st, false);
        bool quiesced = false;
        IOLockLock(st->lock);
        for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
            if (teardownDpLocked(st, false, reverse, sendSinkD3)) {
                quiesced = true;
                st->pendingTeardown = false;
                st->pendingTeardownUsbOnly = false;
                st->pendingTeardownReverse = false;
                st->pendingTeardownSinkD3 = false;
                break;
            }
        }
        if (!quiesced) {
            st->pendingTeardown = true;
            st->pendingTeardownUsbOnly = false;
            st->pendingTeardownReverse = reverse;
            st->pendingTeardownSinkD3 = false;
        }
        IOLockUnlock(st->lock);
        if (quiesced) {
            IOLog("sheng dp: sleep quiesced\n");
        } else {
            IOLog("sheng dp: sleep quiesce incomplete (dpu stop pending)\n");
        }
    }
}

void sheng_dp_sleep_wake(void) {
    ShengDpState *st = __atomic_load_n(&gDp, __ATOMIC_ACQUIRE);
    if (!st || !st->lock) return;
    IOLockLock(st->lock);
    const bool wasSleeping = st->systemSleeping;
    st->systemSleeping = false;
    if (wasSleeping) {
        st->wakePending = true;
        if (st->snap.alt_valid) st->dirty = true;
    }
    IOLockUnlock(st->lock);
}

} // extern "C"
