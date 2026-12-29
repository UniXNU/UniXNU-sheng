// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPU 9.0 Multi-Layer Display Backend for Xiaomi Pad 6S Pro (sheng, NT36532E 3048x2032).
//
// Registers with GopFramebuffer's NativeDpuBackend.h (ABI v2) interface and uses the shared
// SM8550 DPU 9.0 kit (Sm8550Dpu9Catalog/Planes/Color/Sync.h), combining:
//   - 2-LM dual-DSI (3048x2032, 1524 px/LM, DPU_MIXER_SOURCESPLIT detection, splash 0xb8000000)
//   - 4-layer composition (VIG0..3 + DMA0..5) with SmartDMA v2.5 Multi-Rect
//   - DP-safe SMMU slot mask (0x0f0f: slots 0..3 & 8..11; preserves DP slots 4..7 and WB slot 12)
//   - Dynamic DMA4/DMA5 release hook (sheng_dpu9_release_dma45) for external DP CTL_1 hotplug
//   - LM0+LM1 blend stages 0..3 opaque (0x400, CTL stages 2..5 incl. base layer 0) and
//     stages 4..10 premultiplied alpha-over (0x600, CTL stages 6..12) + CTL_BORDER_EN + LM_BORDER_COLOR
//     (matching PadDpuBringup.h:42-47; sheng UEFI leaves LM_BLEND3 uninitialized at 0x0)
//   - VIG0 QoS/LUT/CDP/CLK snapshot copied to newly enabled VIG1..3 and DMA0..5 pipes
//   - Full multi-LM split QSEED4 v3.2 scaling (pixel-center InitPhase + SW_PIX_EXT overfetch across x=1524)
//   - Full NV12/P010 CSC10 (coeff + pre/post clamp + pre/post bias), 10-bit l10r, FP16 RGhA (+0x200)
//   - Mainline UBWC 4.0/4.3 (MDSS_UBWC_STATIC/CTRL_2/PRED_MODE, data+meta error clearing, 128-entry registry)
//   - 3-stage preparing -> armed -> shown scanout-busy handoff + INTF_1/2 frameCounter latch gate
//   - Strictly serialized submission mutex, refusal of unlatched present/blank overwrites,
//     unified 50 ms monotonic stop wait budget (dropping hwLock across sleeps), and late HW confirm
//   - Same-layout FetchLayout fast-flip (address + CTL_FLUSH only) and per-layer frame stats
//   - VFP-scheduled DSI DCS (DSI_DMA_SCHEDULE_CTRL @ DSI + 0x0390)
//
// All MMIO mappings align down to PAGE_SIZE so this driver works identically on
// 16 KiB CPU + 4 KiB GPU hybrid kernels and 4 KiB CPU kernels.

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "NativeDpuBackend.h"
#if defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
#include "display/ShengDpu9Motion.h"
#endif
#include "dpu/Sm8550Dpu9Catalog.h"
#include "dpu/Sm8550Dpu9Planes.h"
#include "dpu/Sm8550Dpu9Color.h"
#include "dpu/Sm8550Dpu9Sync.h"

static_assert(native_dpu::kMaxLayers == 4u, "Update the layer histogram in BootDiagExport.c");
extern "C" {
// Rows are successful presents and pollLatched confirmations. Column 0 is a
// background-only present. These counters persist across standby and restart.
uint32_t native_dpu9_layer_stats[2][native_dpu::kMaxLayers + 1u];
uint32_t native_dpu9_video_stats[15];
// Successful presents: address flip, cursor, combined, full. Split-crop
// and refused fast hints are subsets, not additional frames.
uint32_t native_dpu9_motion_stats[7];
uint32_t native_dpu9_refresh_diag[11];
bool sheng_dp_dpu_is_active(void) __attribute__((weak_import));
void native_adreno_scanout_released(void) __attribute__((weak_import));
bool sheng_display_standby_mmio_ready(void) __attribute__((weak_import));
bool sheng_display_standby_clocks_gated(void) __attribute__((weak_import));
bool sheng_display_standby_mmio_enter(void) __attribute__((weak_import));
void sheng_display_standby_mmio_exit(void) __attribute__((weak_import));
#if defined(SHENG_DPU9_HOST_TEST)
static int sheng_display_standby_panel_frc_pre(uint32_t, uint32_t) { return 0; }
static int sheng_display_standby_panel_frc_post(uint32_t) { return 0; }
static void sheng_touch_refresh_changed(void) {}
#else
int sheng_display_standby_panel_frc_pre(uint32_t oldHz, uint32_t newHz) __attribute__((weak_import));
int sheng_display_standby_panel_frc_post(uint32_t hz) __attribute__((weak_import));
void sheng_touch_refresh_changed(void) __attribute__((weak_import));
#endif
}

#ifndef SHENG_DPU9_HOST_TEST
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#endif

namespace {

constexpr uint32_t kShengPanelWidth  = 3048u;
constexpr uint32_t kShengPanelHeight = 2032u;
constexpr uint8_t  kShengPanelMixers = 2u;
constexpr uint32_t kShengDefaultHz   = 120u;
// SM8550 DSI 6G v2.7 DSI_DMA_SCHEDULE_CTRL (QcomDsiCmdDma.h: 0x38c + 4).
constexpr uint32_t kDsiDmaSchedCtrl  = 0x0390u;

// NT36532E video-mode vertical timing constants (vertical sync + back porch).
constexpr uint32_t kNt36532eVpw = 2u;
constexpr uint32_t kNt36532eVbp = 14u;

// SM8550 DPU 9.0 / MDSS UBWC 4.0 register offsets & bitfields (aligned with
// ianchb/sm8550-mainline: drivers/gpu/drm/msm/registers/display/mdss.xml,
// drivers/gpu/drm/msm/msm_mdss.c, drivers/gpu/drm/msm/disp/dpu1/dpu_hw_sspp.c).
constexpr uint32_t kMdssUbwcDecHwVer     = 0x0058u;
constexpr uint32_t kMdssUbwcStaticReg    = 0x0144u;
constexpr uint32_t kMdssUbwcCtrl2Reg     = 0x0150u;
constexpr uint32_t kMdssUbwcPredModeReg  = 0x0154u;

constexpr uint32_t kSsppConstColor       = 0x003cu;
constexpr uint32_t kSsppExclRec          = 0x0040u;
constexpr uint32_t kSsppDangerLut        = 0x0060u;
constexpr uint32_t kSsppSafeLut          = 0x0064u;
constexpr uint32_t kSsppQosCtrl          = 0x006cu;
constexpr uint32_t kSsppCreqLut0         = 0x0074u;
constexpr uint32_t kSsppCreqLut1         = 0x0078u;
constexpr uint32_t kSsppUbwcStatsCtrl    = 0x007cu;
constexpr uint32_t kSsppSysCache         = 0x00b4u;
constexpr uint32_t kSsppSwPixExtC0Lr     = 0x0100u;
constexpr uint32_t kSsppSwPixExtC0Tb     = 0x0104u;
constexpr uint32_t kSsppSwPixExtC0Req    = 0x0108u;
constexpr uint32_t kSsppSwPixExtC1Lr     = 0x0110u;
constexpr uint32_t kSsppSwPixExtC1Tb     = 0x0114u;
constexpr uint32_t kSsppSwPixExtC1Req    = 0x0118u;
constexpr uint32_t kSsppSwPixExtC3Lr     = 0x0120u;
constexpr uint32_t kSsppSwPixExtC3Tb     = 0x0124u;
constexpr uint32_t kSsppSwPixExtC3Req    = 0x0128u;
constexpr uint32_t kSsppUbwcMetaErr      = 0x012cu;
constexpr uint32_t kSsppClkCtrl          = 0x0330u;

// SmartDMA v2.5 REC1 & Multi-Rect offsets (sde_hw_sspp.c / PadDpuScanout.inc:2805-2815).
constexpr uint32_t kSsppRec1OutSize      = 0x0160u;
constexpr uint32_t kSsppRec1OutXy        = 0x0164u;
constexpr uint32_t kSsppRec1SrcXy        = 0x0168u;
constexpr uint32_t kSsppRec1SrcSize      = 0x016cu;
constexpr uint32_t kSsppMultirectOp      = 0x0170u;
constexpr uint32_t kSsppRec1SrcFormat    = 0x0174u;
constexpr uint32_t kSsppRec1UnpackPat    = 0x0178u;
constexpr uint32_t kSsppRec1SrcOpMode    = 0x017cu;
constexpr uint32_t kMultirectParallel    = 0x3u; // EN | PARALLEL
constexpr uint32_t kMultirectTimeMx      = 0x7u; // EN | TIME_MX

// SSPP CSC10 sub-block offsets (PadDpuVideo.inc:77-90).
constexpr uint32_t kSsppCsc10PreClamp    = 0x1a18u;
constexpr uint32_t kSsppCsc10PostClamp   = 0x1a24u;
constexpr uint32_t kSsppCsc10PreBias     = 0x1a30u;
constexpr uint32_t kSsppCsc10PostBias    = 0x1a3cu;
constexpr uint32_t kSsppVideoUnpackPat   = 0x00000201u;

// QSEED4 v3.2 offsets (pipe-relative, SM8550 DPU 9.0).
constexpr uint32_t kQseed4PhaseStepX     = 0x0a10u;
constexpr uint32_t kQseed4PhaseStepY     = 0x0a14u;
constexpr uint32_t kQseed4PhaseStepUVX   = 0x0a18u;
constexpr uint32_t kQseed4PhaseStepUVY   = 0x0a1cu;
constexpr uint32_t kQseed4Preload        = 0x0a20u;
constexpr uint32_t kQseed4SrcSizeY       = 0x0a40u;
constexpr uint32_t kQseed4SrcSizeUV      = 0x0a44u;
constexpr uint32_t kQseed4OutSize        = 0x0a48u;
constexpr uint32_t kQseed4InitPhaseX     = 0x0a90u;
constexpr uint32_t kQseed4InitPhaseY     = 0x0a94u;
constexpr uint32_t kQseed4InitPhaseUVX   = 0x0a98u;
constexpr uint32_t kQseed4InitPhaseUVY   = 0x0a9cu;

// LM blend stages 0..10 (CTL stages 2..12), matching PadDpuBringup.h:42-47 verbatim:
//   - stages 0..3 (CTL stages 2..5, including base layer 0 at CTL stage 5): opaque FG (0x00000400)
//   - stages 4..10 (CTL stages 6..12, cursor & overlays): premultiplied BGRA alpha-over (0x00000600)
// Sheng UEFI stages its splash on LM_BLEND0 and leaves LM_BLEND3 at reset (0x00000000 -> FG*0 = black)
// when CTL_BORDER_EN is enabled, so all 11 stages MUST be programmed explicitly.
constexpr uint32_t kLmBlendBase          = 0x0020u;
constexpr uint32_t kLmBlendStride        = 0x0018u;
constexpr uint32_t kLmBlendOpOffset      = 0x0000u;
constexpr uint32_t kLmBlendConstAlphaOff = 0x0004u;
constexpr uint32_t kLmBlendOpOpaque      = 0x00000400u;
constexpr uint32_t kLmBlendOpPremul      = 0x00000600u;
constexpr uint32_t kLmBlendConstPremul   = 0x00ff0000u;
constexpr unsigned kLmBlendStageFirst    = 0u;
constexpr unsigned kLmBlendStagePremul   = 4u;  // 0..3 opaque, 4..10 premultiplied alpha-over
constexpr unsigned kLmBlendStageEnd      = 11u; // exclusive (stages 0..10)

// INTF_1 (DSI0) & INTF_2 (DSI1) video-mode registers for frameCounter latch gate.
// On SM8550 DPU 9.0, INTF_TIMING_ENGINE_EN is offset 0x0000 (ShengDisplayStandby.h:49, ShengDp.cpp:1073).
constexpr uint32_t kIntfTimingEn         = 0x0000u;
constexpr uint32_t kIntfHsyncCtl         = 0x0008u;
constexpr uint32_t kIntfVsyncPeriod      = 0x000cu;
constexpr uint32_t kIntfVsyncPulseWidth  = 0x0014u;
constexpr uint32_t kIntfDisplayVStart    = 0x001cu;
constexpr uint32_t kIntfDisplayVEnd      = 0x0024u;
constexpr uint32_t kIntfFrameCount       = 0x00acu;
constexpr uint32_t kIntfProgFetchStart   = 0x0170u;
constexpr uint32_t kIntfLineCount        = 0x00b0u;
constexpr uint32_t kCtlIntfFlush         = 0x0110u;
constexpr uint32_t kCtlFlushIntfSummary  = 1u << 31;

// SM8550 DSI 6G v2.7 physical offsets (msm dsi.xml + DSI_6G_REG_SHIFT=4).
constexpr uint32_t kDsiActiveH           = 0x0024u;
constexpr uint32_t kDsiActiveV           = 0x0028u;
constexpr uint32_t kDsiTotal             = 0x002cu;
constexpr uint32_t kDsiActiveHsync       = 0x0030u;
constexpr uint32_t kDsiVsyncHpos         = 0x0034u;
constexpr uint32_t kDsiVsyncVpos         = 0x0038u;
constexpr uint32_t kDsiTimingFlush       = 0x01e4u;
constexpr uint32_t kDsiTimingDb          = 0x01e8u;

// The NT36532E modes share one compressed link pixel clock (about 198.4 MHz), so
// switching rates changes the compressed horizontal/vertical totals and DPU interface
// timings; the DSI PHY PLL is left untouched. The totals follow Linux nt36532e:
// 60/120 keep 752, 90/50/48/30 use the wider horizontal blanking (4038 -> 1003),
// and 144 uses 627. Each frame-rate-control group gets its matching B2/B3 values.
constexpr uint32_t kShengVbp             = 138u;
constexpr uint32_t kShengVsyncWidth      = 2u;
constexpr uint32_t kShengVblankLines     = kShengVsyncWidth + kShengVbp;
constexpr uint32_t kRefreshFirstLine     = kShengVblankLines; // 140
constexpr uint32_t kRefreshLastLine      = 1156u;             // first half of active 2032 lines
struct RefreshMode { uint32_t hz, htotal, vtotal; };
static constexpr RefreshMode kRefreshModes[] = {
    {30u, 1003u, 6594u},
    {48u, 1003u, 4121u},
    {50u, 1003u, 3956u},
    {60u, 752u, 4396u},
    {90u, 1003u, 2198u},
    {120u, 752u, 2198u},
    {144u, 627u, 2198u},
};
static const RefreshMode *refreshModeForHz(uint32_t hz) {
    for (unsigned i = 0u; i < sizeof(kRefreshModes) / sizeof(kRefreshModes[0]); ++i) {
        if (kRefreshModes[i].hz == hz) return &kRefreshModes[i];
    }
    return nullptr;
}
static const RefreshMode *refreshModeForTiming(uint32_t htotal, uint32_t vtotal) {
    for (unsigned i = 0u; i < sizeof(kRefreshModes) / sizeof(kRefreshModes[0]); ++i) {
        if (kRefreshModes[i].htotal == htotal && kRefreshModes[i].vtotal == vtotal) {
            return &kRefreshModes[i];
        }
    }
    return nullptr;
}
static unsigned refreshFrcGroup(uint32_t hz) {
    if (hz == 60u || hz == 120u) return 0u;
    if (hz == 30u || hz == 48u || hz == 50u || hz == 90u) return 1u;
    if (hz == 144u) return 2u;
    return 3u;
}

constexpr uint32_t kDpuFetchCfgReset     = 0x00000087u;
constexpr uint32_t kSsppDangerLutDefault = 0x0003ffffu;
constexpr uint32_t kSsppSafeLutDefault   = 0x0000fe00u;
constexpr uint32_t kMdpOpBwcEn           = 1u << 0;
constexpr uint32_t kMdpOpFlipLr          = 1u << 13;
constexpr uint32_t kMdpOpFlipUd          = 1u << 14;
constexpr uint32_t kMdpOpSolidFill       = 1u << 22;
constexpr uint32_t kMdpOpPeOverride      = 1u << 31;
constexpr uint32_t kUbwcFetchMode        = 2u << 30;
constexpr uint32_t kUbwcBgraUnpackWzyx   = 0x03010002u;
constexpr uint32_t kUbwcStaticCtrlRgb40  = 1u << 30;
constexpr uint32_t kUbwcErrClearBit      = 1u << 31;

// CTL_0 flush & border bits.
// Never set BIT(31) (CTL_INTF_FLUSH summary bit) without programming CTL_INTF_FLUSH.
constexpr uint32_t kCtlFlushLm0          = 1u << 6;
constexpr uint32_t kCtlFlushLm1          = 1u << 7;
constexpr uint32_t kCtlFlushCtl          = 1u << 17;
constexpr uint32_t kCtlBorderEn          = 1u << 24;
constexpr uint32_t kDma45PipeMask        = (1u << 8) | (1u << 9);

constexpr uint64_t kStopFlushTimeoutNs   = 50ull * 1000000ull;

// Mainline msm_mdss_6x_setup_ubwc() encoding for MDSS_UBWC_STATIC (0x144).
constexpr uint32_t encodeMainlineMdssUbwcStatic(uint32_t swizzle, uint32_t hbb,
                                                bool bankSpread, bool macrotile) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return (swizzle & 0x7u) |
           (bankSpread ? (1u << 3) : 0u) |
           ((hbbEnc & 0x7u) << 4) |
           (macrotile ? (1u << 12) : 0u);
}

// Mainline qcom_ubwc_version_tag() encoding for MDSS_UBWC_CTRL_2 (0x150).
// SM8550 uses UBWC 4.0 encoding (tag 2) even when MDSS_UBWC_DEC_HW_VERSION is 0x40030001.
constexpr uint32_t mainlineUbwcCtrl2Tag(uint32_t decHwVer) {
    (void)decHwVer;
    return 2u;
}

// Mainline dpu_hw_sspp.c SSPP_FETCH_CONFIG (0x48) encoding for UBWC fetch.
constexpr uint32_t encodeMainlineFetchConfig(uint32_t hbb) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return kDpuFetchCfgReset | (hbbEnc << 18);
}

// Pack 0xAARRGGBB into LM_BORDER_COLOR_0/1 (GBR+A, 12-bit per channel, sde_hw_lm.c).
inline void packBorderColor(uint32_t argb, uint32_t &c0, uint32_t &c1) {
    if ((argb & 0x00ffffffu) == 0u) { c0 = 0u; c1 = 0u; return; }
    auto e12 = [](uint32_t c) -> uint32_t { return ((c & 0xffu) << 4) | ((c & 0xffu) >> 4); };
    const uint32_t a = e12(argb >> 24), r = e12(argb >> 16), g = e12(argb >> 8), b = e12(argb);
    c0 = g | (b << 16);
    c1 = r | (a << 16);
}

inline int32_t qseedLeftExt(int64_t initPhase, int32_t tap) {
    const int64_t clean = initPhase & ~0x7fffLL;
    const int64_t need = clean - (int64_t(tap) << 21);
    if (need < 0) return static_cast<int32_t>((-need + 0x1fffffLL) >> 21);
    return -static_cast<int32_t>(need >> 21);
}

inline int32_t qseedRightExt(int64_t initPhase, uint32_t outLen, uint32_t step,
                             uint32_t srcLen, int32_t tap) {
    const int64_t endDiff = initPhase + int64_t(outLen - 1u) * int64_t(step) -
                            (int64_t(srcLen - 1u) << 21);
    const int64_t clean = (endDiff & ~0x7fffLL) + (int64_t(tap) << 21) +
                          ((endDiff & 0x1f8000LL) == 0 ? (1LL << 21) : 0LL);
    if (clean > 0) return static_cast<int32_t>((clean + 0x1fffffLL) >> 21);
    return -static_cast<int32_t>((-clean) >> 21);
}

extern "C" void syncUbwcDiag(void);

// MMIO abstraction (real IODeviceMemory in kernel, mock register bank in host tests).
struct MmioOps {
    void *cookie;
    uint32_t (*rdMdss)(void *cookie, uint32_t off);
    void     (*wrMdss)(void *cookie, uint32_t off, uint32_t val);
    uint32_t (*rdMdp)(void *cookie, uint32_t off);
    void     (*wrMdp)(void *cookie, uint32_t off, uint32_t val);
    uint32_t (*rdDsi)(void *cookie, unsigned dsiIdx, uint32_t off);
    void     (*wrDsi)(void *cookie, unsigned dsiIdx, uint32_t off, uint32_t val);
    uint64_t (*nowAbs)(void *cookie);
    uint32_t (*fdtHbb)(void *cookie);
    void     (*barrier)(void *cookie);
    uint64_t (*nsToAbs)(void *cookie, uint64_t ns) = nullptr;
    void     (*sleepMs)(void *cookie, uint32_t ms) = nullptr;
    void     (*scheduleDeferredStop)(void *cookie, uint64_t epoch, uint32_t delayMs) = nullptr;
    void     (*cancelDeferredStop)(void *cookie) = nullptr;
};

#ifndef SHENG_DPU9_HOST_TEST
struct MmioRegion {
    OSSharedPtr<IOMemoryMap> map;
    volatile uint8_t *va = nullptr;

    bool mapPhys(uint64_t phys, uint64_t bytes) {
        const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
        const uint64_t offset = phys & pageMask;
        const uint64_t span = (bytes + offset + pageMask) & ~pageMask;
        IODeviceMemory *mem = IODeviceMemory::withRange(phys - offset, span);
        if (!mem) return false;
        map = OSSharedPtr<IOMemoryMap>(mem->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        mem->release();
        va = map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress() + offset) : nullptr;
        return va != nullptr;
    }

    void unmap() {
        map.reset();
        va = nullptr;
    }

    uint32_t rd32(uint32_t off) const {
        return va ? *reinterpret_cast<const volatile uint32_t *>(va + off) : 0u;
    }

    void wr32(uint32_t off, uint32_t val) const {
        if (va) *reinterpret_cast<volatile uint32_t *>(va + off) = val;
    }
};

#endif

template <typename Region>
struct DisplayMappings {
    Region mdss, mdp, dsi[2];

    bool mapAll() {
        // The region handles retain their maps. Publish the entire set only
        // after success, so a failed attempt drops just its new references.
        auto next = *this;
        if ((!next.mdss.va && !next.mdss.mapPhys(sm8550_dpu9::kMdssPhysBase, sm8550_dpu9::kMdssRegionSize)) ||
            (!next.mdp.va && !next.mdp.mapPhys(sm8550_dpu9::kMdpPhysBase, sm8550_dpu9::kMdpRegionSize)) ||
            (!next.dsi[0].va && !next.dsi[0].mapPhys(sm8550_dpu9::kDsi0PhysBase, 0x1000u)) ||
            (!next.dsi[1].va && !next.dsi[1].mapPhys(sm8550_dpu9::kDsi1PhysBase, 0x1000u))) return false;
        *this = next;
        return true;
    }

    void unmapAll() {
        dsi[1].unmap();
        dsi[0].unmap();
        mdp.unmap();
        mdss.unmap();
    }
};

#ifndef SHENG_DPU9_HOST_TEST
using KernelMmio = DisplayMappings<MmioRegion>;
KernelMmio gKernelMmio;

uint32_t kRdMdss(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdss.rd32(off); }
void     kWrMdss(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdss.wr32(off, v); }
uint32_t kRdMdp(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdp.rd32(off); }
void     kWrMdp(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdp.wr32(off, v); }
uint32_t kRdDsi(void *c, unsigned i, uint32_t off) { return i < 2u ? static_cast<KernelMmio *>(c)->dsi[i].rd32(off) : 0u; }
void     kWrDsi(void *c, unsigned i, uint32_t off, uint32_t v) { if (i < 2u) static_cast<KernelMmio *>(c)->dsi[i].wr32(off, v); }
uint64_t kNowAbs(void *) { return mach_absolute_time(); }
void     kBarrier(void *) { __asm__ volatile("dsb sy" ::: "memory"); }
uint64_t kNsToAbs(void *, uint64_t ns) {
    uint64_t absTicks = 0u;
    nanoseconds_to_absolutetime(ns, &absTicks);
    return absTicks;
}
void     kSleepMs(void *, uint32_t ms) { IOSleep(ms); }

uint32_t kFdtHbb(void *) {
    static const char *const kPaths[] = {
        "/soc@0/display-subsystem@ae00000",
        "/soc/display-subsystem@ae00000",
        "/chosen",
    };
    for (const char *path : kPaths) {
        IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
        if (!entry) continue;
        OSData *prop = OSDynamicCast(OSData, entry->getProperty("qcom,highest-bank-bit"));
        if (!prop) prop = OSDynamicCast(OSData, entry->getProperty("highest-bank-bit"));
        uint32_t hbb = 0u;
        if (prop && prop->getLength() == 4u) {
            memcpy(&hbb, prop->getBytesNoCopy(), 4u);
            if (hbb < 14u || hbb > 16u) {
                const uint32_t swapped = __builtin_bswap32(hbb);
                if (swapped >= 14u && swapped <= 16u) hbb = swapped;
            }
        }
        entry->release();
        if (hbb >= 14u && hbb <= 16u) return hbb;
    }
    return 0u;
}
#endif

constexpr uint32_t kDeferredStopLatchRetryMs = 16u;
constexpr uint32_t kDeferredStopGatedRetryMs = 50u;
constexpr uint32_t kDeferredStopGatedMidMs   = 250u;
constexpr uint32_t kDeferredStopGatedMaxMs   = 1000u;

volatile uint64_t gDeferredStopEpochAtom = 0u;
volatile uint32_t gDeferredStopKickSeq = 0u;
#ifndef SHENG_DPU9_HOST_TEST
thread_call_t gDeferredStopCall = nullptr;
static bool dpu9RunDeferredStop(struct Dpu9State *st, uint64_t expectedEpoch);

static void dpu9DeferredStopTrampoline(thread_call_param_t p0, thread_call_param_t) {
    const uint64_t liveEpoch = __atomic_load_n(&gDeferredStopEpochAtom, __ATOMIC_ACQUIRE);
    if (liveEpoch != 0u) {
        (void)dpu9RunDeferredStop(static_cast<Dpu9State *>(p0), liveEpoch);
    }
}

static void kScheduleDeferredStop(void *, uint64_t epoch, uint32_t delayMs) {
    thread_call_t call = __atomic_load_n(&gDeferredStopCall, __ATOMIC_ACQUIRE);
    if (!call || epoch == 0u) return;
    if (__atomic_load_n(&gDeferredStopEpochAtom, __ATOMIC_ACQUIRE) != epoch) return;
    if (delayMs == 0u) {
        (void)thread_call_enter(call);
        return;
    }
    uint64_t deltaAbs = 0u;
    nanoseconds_to_absolutetime(uint64_t(delayMs) * 1000000ull, &deltaAbs);
    (void)thread_call_enter_delayed(call, mach_absolute_time() + deltaAbs);
}

static void kCancelDeferredStop(void *) {
    thread_call_t call = __atomic_load_n(&gDeferredStopCall, __ATOMIC_ACQUIRE);
    if (call) (void)thread_call_cancel(call);
}
#endif

IOLock *gDpu9HwLock = nullptr;
inline void hwLock() { IOLockLock(gDpu9HwLock); }
inline void hwUnlock() { IOLockUnlock(gDpu9HwLock); }

// Lock-free DISP_CC physical MMIO guard (paired with ShengDisplayStandby gateDispCcClocks()
// mmioUsers drain). Never hold across sleepOutsideHwLock() or notifyGpuScanoutReleased().
struct DpuMmioGuard {
    bool active = false;
    bool paired = false;

    DpuMmioGuard() {
        if (&sheng_display_standby_mmio_enter != nullptr &&
            &sheng_display_standby_mmio_exit != nullptr) {
            active = sheng_display_standby_mmio_enter();
            paired = active;
        } else if (&sheng_display_standby_clocks_gated != nullptr) {
            active = !sheng_display_standby_clocks_gated();
            paired = false;
        } else {
            active = true;
            paired = false;
        }
    }

    ~DpuMmioGuard() { release(); }

    bool entered() const { return active; }

    // Check the hardware audit inside the reader pin. Active presentation
    // has its own authorization, including pre-sleep replacement.
    bool deferredStopReady() const {
        return active && &sheng_display_standby_mmio_ready && sheng_display_standby_mmio_ready();
    }

    void release() {
        if (paired) {
            paired = false;
            if (&sheng_display_standby_mmio_exit != nullptr) {
                sheng_display_standby_mmio_exit();
            }
        }
        active = false;
    }

    DpuMmioGuard(const DpuMmioGuard &) = delete;
    DpuMmioGuard &operator=(const DpuMmioGuard &) = delete;
};

struct Vig0QosSnapshot {
    uint32_t fetchCfg;
    uint32_t dangerLut;
    uint32_t safeLut;
    uint32_t qosCtrl;
    uint32_t creq0;
    uint32_t creq1;
    uint32_t cdpCntl;
    uint32_t clkCtrl;
    uint32_t opModeBase;
};

// Seqlock-protected 3-stage preparing -> armed -> shown scanout-busy tracker.
// Tracks both first PA and anchor PA (for UBWC companion descriptors) so GPU
// writers never overwrite a buffer that is queued, armed, or currently scanning,
// and never observe a false-negative during arm() or promoteArmedToShown().
// All writer methods require hwLock() and return true if the caller must call
// notifyGpuScanoutReleased() AFTER dropping hwLock().
struct ScanoutBusyTracker {
    static constexpr unsigned kCap = native_dpu::kMaxLayers * 2u;
    volatile uint32_t seq = 0u;
    mutable uint32_t unstableReaders = 0u;
    volatile uint64_t prep[kCap] = {};
    volatile uint64_t armed[kCap] = {};
    volatile uint64_t shown[kCap] = {};
    volatile uint32_t prepCount = 0u;
    volatile uint32_t armedCount = 0u;
    volatile uint32_t shownCount = 0u;
    volatile uint32_t activeCount = 0u;
    native_dpu::SurfaceKey shownKeys[native_dpu::kMaxLayers] = {};
    native_dpu::SurfaceKey armedKeys[native_dpu::kMaxLayers] = {};
    uint32_t shownKeyCount = 0u;
    uint32_t armedKeyCount = 0u;

    uint32_t writeBegin() {
        const uint32_t s = __atomic_load_n(&seq, __ATOMIC_RELAXED) + 1u;
        __atomic_store_n(&seq, s, __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_ACQ_REL);
        return s;
    }
    // Publish before testing the reader flag. The caller must issue any wake
    // after dropping hwLock, since Adreno takes its own wait lock there.
    bool writeEnd(uint32_t s) {
        __atomic_store_n(&seq, s + 1u, __ATOMIC_SEQ_CST);
        return __atomic_load_n(&unstableReaders, __ATOMIC_SEQ_CST) != 0u &&
               __atomic_exchange_n(&unstableReaders, 0u, __ATOMIC_SEQ_CST) != 0u;
    }

    static uint32_t packPAs(const native_dpu::SurfaceKey *keys, uint32_t count, uint64_t out[kCap]) {
        uint32_t n = 0u;
        for (uint32_t i = 0; i < count && i < native_dpu::kMaxLayers; ++i) {
            if (keys[i].first && n < kCap) out[n++] = keys[i].first;
            if (keys[i].anchorPa && keys[i].anchorPa != keys[i].first && n < kCap) out[n++] = keys[i].anchorPa;
        }
        return n;
    }

    static void storeSet(volatile uint64_t *dst, volatile uint32_t &dstCount,
                         const uint64_t *src, uint32_t n) {
        for (uint32_t i = 0; i < n && i < kCap; ++i) {
            __atomic_store_n(&dst[i], src[i], __ATOMIC_RELAXED);
        }
        for (uint32_t i = n; i < kCap; ++i) {
            __atomic_store_n(&dst[i], 0ull, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&dstCount, n, __ATOMIC_RELEASE);
    }

    // Under hwLock. Cancellation, replacement and a change in companion
    // mapping can all release a PA without any subsequent latch interrupt.
    bool dropsReservation(const uint64_t *next, uint32_t n) const {
        const uint32_t count = __atomic_load_n(&prepCount, __ATOMIC_RELAXED);
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t pa = __atomic_load_n(&prep[i], __ATOMIC_RELAXED);
            uint32_t j = 0;
            while (j < n && next[j] != pa) ++j;
            if (j == n) return true;
        }
        return false;
    }

    bool isEmpty() const {
        return (__atomic_load_n(&prepCount, __ATOMIC_ACQUIRE) |
                __atomic_load_n(&armedCount, __ATOMIC_ACQUIRE) |
                __atomic_load_n(&shownCount, __ATOMIC_ACQUIRE)) == 0u;
    }

    bool setPreparing(const native_dpu::SurfaceKey *keys, uint32_t count) {
        uint64_t tmp[kCap] = {};
        const uint32_t n = (keys && count) ? packPAs(keys, count, tmp) : 0u;
        const bool dropped = dropsReservation(tmp, n);
        const uint32_t s = writeBegin();
        storeSet(prep, prepCount, tmp, n);
        return writeEnd(s) || dropped;
    }

    bool arm(const native_dpu::SurfaceKey *keys, uint32_t count) {
        uint64_t tmp[kCap] = {};
        const uint32_t n = (keys && count) ? packPAs(keys, count, tmp) : 0u;
        const bool dropped = dropsReservation(tmp, n);
        const uint32_t s = writeBegin();
        armedKeyCount = count < native_dpu::kMaxLayers ? count : native_dpu::kMaxLayers;
        for (uint32_t i = 0; i < armedKeyCount; ++i) armedKeys[i] = keys[i];
        storeSet(armed, armedCount, tmp, n);
        // Once armed is published, preparing reservation is superseded.
        storeSet(prep, prepCount, tmp, 0u);
        return writeEnd(s) || dropped;
    }

    bool promoteArmedToShown() {
        const uint32_t ac = __atomic_load_n(&armedCount, __ATOMIC_ACQUIRE);
        const uint32_t sc = __atomic_load_n(&shownCount, __ATOMIC_ACQUIRE);
        uint64_t tmp[kCap] = {};
        for (uint32_t i = 0; i < ac && i < kCap; ++i) {
            tmp[i] = __atomic_load_n(&armed[i], __ATOMIC_RELAXED);
        }
        bool retired = false;
        for (uint32_t i = 0; i < sc && i < kCap; ++i) {
            const uint64_t oldPa = __atomic_load_n(&shown[i], __ATOMIC_RELAXED);
            if (!oldPa) continue;
            uint32_t j = 0u;
            while (j < ac && tmp[j] != oldPa) ++j;
            if (j == ac) { retired = true; break; }
        }
        const uint32_t s = writeBegin();
        shownKeyCount = armedKeyCount;
        for (uint32_t i = 0; i < shownKeyCount; ++i) shownKeys[i] = armedKeys[i];
        armedKeyCount = 0u;
        storeSet(shown, shownCount, tmp, ac);
        storeSet(armed, armedCount, tmp, 0u);
        __atomic_store_n(&activeCount, shownKeyCount, __ATOMIC_RELEASE);
        return writeEnd(s) || retired;
    }

    bool clearAll() {
        const bool had = !isEmpty();
        uint64_t z[kCap] = {};
        const uint32_t s = writeBegin();
        shownKeyCount = 0u;
        armedKeyCount = 0u;
        storeSet(prep, prepCount, z, 0u);
        storeSet(armed, armedCount, z, 0u);
        storeSet(shown, shownCount, z, 0u);
        __atomic_store_n(&activeCount, 0u, __ATOMIC_RELEASE);
        return writeEnd(s) || had;
    }

    bool isBusy(uint64_t pa) const {
        if (!pa) return false;
        auto scan = [pa](const volatile uint64_t *arr, const volatile uint32_t &cnt) -> bool {
            const uint32_t n = __atomic_load_n(&cnt, __ATOMIC_ACQUIRE);
            for (uint32_t i = 0; i < n && i < kCap; ++i) {
                if (__atomic_load_n(&arr[i], __ATOMIC_RELAXED) == pa) return true;
            }
            return false;
        };
        constexpr unsigned retries = 64u;
        for (unsigned attempt = 0; attempt <= retries; ++attempt) {
            // Pair the final snapshot with writeEnd. Either the reader sees
            // the completed publication or a writer owes it a wake, even on
            // a promotion that retires no surfaces.
            if (attempt == retries) __atomic_store_n(&unstableReaders, 1u, __ATOMIC_SEQ_CST);
            const uint32_t s0 = __atomic_load_n(&seq, __ATOMIC_SEQ_CST);
            if (s0 & 1u) {
#if defined(__aarch64__)
                __asm__ volatile("yield" ::: "memory");
#endif
                continue;
            }
            // Reverse lifecycle scan (prep -> armed -> shown) + seqlock consistency check.
            const bool hit = scan(prep, prepCount) || scan(armed, armedCount) || scan(shown, shownCount);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&seq, __ATOMIC_SEQ_CST) == s0) return hit;
#if defined(__aarch64__)
            __asm__ volatile("yield" ::: "memory");
#endif
        }
        return true; // A torn snapshot cannot prove that a PA is idle.
    }

    uint32_t copyActive(native_dpu::SurfaceKey *out, uint32_t maxKeys) const {
        if (!out || !maxKeys) return 0u;
        const uint32_t n = shownKeyCount < maxKeys ? shownKeyCount : maxKeys;
        for (uint32_t i = 0; i < n; ++i) out[i] = shownKeys[i];
        return n;
    }
};

struct Dpu9State {
    MmioOps io{};
    sm8550_dpu9::PanelTopology topo{kShengPanelWidth, kShengPanelHeight, kShengPanelMixers};
    sm8550_dpu9::UbwcConfig ubwc{};
    sm8550_dpu9::UbwcErrorCounters ubwcErrors{};
    ScanoutBusyTracker busy{};

    bool started = false;
    bool blanked = false;
    bool blankPendingClear = false;
    bool stopPendingClear = false;
    bool stopNeedsDetach = false;
    bool dma45DetachPending = false;
    bool deferredStopScheduled = false;
    uint64_t deferredStopEpoch = 0u;
    uint32_t deferredStopGatedAttempts = 0u;
    uint32_t latchRetryMs = kDeferredStopLatchRetryMs;
    uint32_t lastStopKick = 0u;
    bool bootSrcSplitKnown = false;
    bool bootSrcSplit = false;
    bool srcSplit = false;
    bool lmBlendInited = false;
    bool hasAppliedBg = false;
    uint64_t lifecycleEpoch = 0u;
    uint32_t stopWaiters = 0u;
    uint32_t appliedBg = 0u;
    uint32_t bootLm0Op = 0u, bootLm1Op = 0u;
    uint32_t bootLm0B3Op = 0u, bootLm0B3Const = 0u;
    uint32_t bootVig1OutXy = 0u, bootCtl0L0 = 0u, bootCtl0L1 = 0u;
    uint32_t lastCtl0L0 = 0u, lastCtl0L1 = 0u;
    uint32_t curLm0B3Op = 0u, curLm0B4Op = 0u;
    uint32_t curLm1B3Op = 0u, curLm1B4Op = 0u;
    uint32_t bootVig0Fmt = 0u, bootVig0Op = 0u;
    uint32_t refreshHz = kShengDefaultHz;
    // Verified sheng GOP BGRX order with alpha enabled for compositor layers.
    // VIG0 can still contain video or compressed planes at a later start.
    static constexpr uint32_t defaultBgraFmt = 0x000237ffu;
    static constexpr uint32_t defaultBgraPat = 0x03020001u;
    Vig0QosSnapshot vig0Qos{};
    uint32_t qseedOpSaved[sm8550_dpu9::kVigCount] = {};

    bool hasLayout = false;
    native_dpu::FetchLayout lastLayout{};
    sm8550_dpu9::rm::Plan lastPlan{};
#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
    native_dpu::SurfaceKey lastSurface[native_dpu::kMaxLayers]{};
    bool lastMrEligible[native_dpu::kMaxLayers]{};
#endif
    // Video protection follows the hardware submission, not the GOP
    // request lifetime. A timeout, cancel or restart must not drop it.
    struct {
        bool active = false;
        bool pending = false;
        uint32_t observed = 0;
        uint64_t start = 0;
        uint64_t last = 0;
    } video{};
    uint32_t pendingFlushMask = 0u;
    // A submission can observe an earlier latch before the consumer polls it.
    uint32_t pendingLatchAcks = 0u;
    static constexpr unsigned kNoPresent = native_dpu::kMaxLayers + 1u;
    unsigned pendingLayers = kNoPresent;
    uint32_t usedPipeMask = 0u;
    uint32_t usedMrMask = 0u;
    uint32_t initedPipeMask = 0u;
    uint32_t ubwcPipeMask = 0u;
    uint32_t cscPipeMask = 0u;
    uint32_t cpPipeMask = 0u;
    bool ubwcReady = false;
    uint32_t ubwcDecVer = 0u;
    uint32_t ubwcMdss144 = 0u;
    uint32_t ubwcCtrl2 = 0u;
    uint32_t ubwcPred = 0u;
    uint32_t ubwcFlips = 0u;
    uint32_t ubwcMetaErrors = 0u;

    // Telemetry counters
    uint32_t presents = 0u;
    uint32_t fastFlips = 0u;
    uint32_t fullPrograms = 0u;
    uint32_t latches = 0u;
    uint32_t scaledFlips = 0u;
    uint32_t vfpDcsCount = 0u;
    uint32_t lastDsiSched = 0u;
    uint32_t dma45Releases = 0u;
    uint32_t refreshSwitches = 0u;
    uint32_t refreshFailures = 0u;
    uint32_t refreshLastErr = 0u;
    uint32_t refreshLastHz = 0u;
    uint32_t refreshLastPeriod = 0u;
    uint32_t refreshLastDsiTotal = 0u;
    uint32_t refreshFrcOk = 0u;
    uint32_t refreshFrcFail = 0u;
    uint32_t refreshFrcLastErr = 0u;
};

Dpu9State gDpu9;

inline bool dpUsesDma45() {
    return (&sheng_dp_dpu_is_active != nullptr) && sheng_dp_dpu_is_active();
}

inline void notifyGpuScanoutReleased() {
    if (&native_adreno_scanout_released) native_adreno_scanout_released();
}

inline uint32_t pairX0(const Dpu9State &st, unsigned slice) {
    const uint32_t sliceW = st.topo.sliceWidth();
    return st.srcSplit ? ((slice / 2u) * 2u * sliceW) : (slice * sliceW);
}

inline uint32_t allLmFlushMask(const Dpu9State &st) {
    return st.topo.mixers >= 2u ? (kCtlFlushLm0 | kCtlFlushLm1) : kCtlFlushLm0;
}

static uint32_t dma45DetachMask(const Dpu9State &st) {
    return sm8550_dpu9::rm::ctlFlushBit(8u) | sm8550_dpu9::rm::ctlFlushBit(9u) |
           kCtlFlushCtl | allLmFlushMask(st);
}

// Caller owns hwLock and an active MMIO guard. Never acquire either again
// from the flush test (also used for deferred stop and DP takeover).
static uint64_t readFramePairLocked(const Dpu9State &st) {
    if (!st.io.rdMdp) return 0u;
    auto read = [&](uint32_t base) -> uint32_t {
        if (!(st.io.rdMdp(st.io.cookie, base + kIntfTimingEn) & 1u)) return 0u;
        return st.io.rdMdp(st.io.cookie, base + kIntfFrameCount);
    };
    const uint32_t left = read(sm8550_dpu9::kIntf1Base);
    if (!left) return 0u;
    const uint32_t right = st.topo.mixers >= 2u ? read(sm8550_dpu9::kIntf2Base) : left;
    return right ? ((uint64_t(right) << 32) | left) : 0u;
}

#if defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
constexpr bool kVideoPairGuard = true;
#else
constexpr bool kVideoPairGuard = false;
#endif

enum VideoEvent : unsigned {
    VideoArmed, VideoDone, VideoExit, VideoSkew, VideoLeftWait, VideoRightWait,
    VideoFalseMinimum, VideoUnavailable, VideoReset, VideoBothWait,
    VideoPeriod1, VideoPeriod2, VideoPeriod3, VideoPeriod4Plus,
    VideoSuperseded, VideoEvents
};
static_assert(VideoEvents == 15u, "Keep BootDiagExport counters in sync");
static void videoEvent(VideoEvent event) {
    __atomic_fetch_add(&native_dpu9_video_stats[event], 1u, __ATOMIC_RELAXED);
}

static void armVideoLocked(Dpu9State &st, bool nextVideo) {
    if (!kVideoPairGuard || st.topo.mixers < 2u) return;
    auto &v = st.video;
    if (!nextVideo && !v.active && !v.pending) return;
    // Stop can merge a forced detach into an unresolved video exit
    // when its 50 ms budget expires. Use the latest flush as the fence.
    if (v.pending) videoEvent(VideoSuperseded);
    // Sample after the actual CTL_FLUSH write and its barrier. An edge
    // while constructing a request cannot qualify the new surface.
    v.start = readFramePairLocked(st);
    v.pending = true;
    v.active = nextVideo;
    v.observed = 0;
    videoEvent(VideoArmed);
    if (!nextVideo) videoEvent(VideoExit);
    if (uint32_t(v.start) != uint32_t(v.start >> 32)) videoEvent(VideoSkew);
}

static bool videoLatchedLocked(Dpu9State &st) {
    auto &v = st.video;
    if (!kVideoPairGuard || !v.pending) return true;
    const auto once = [&](VideoEvent event) {
        if (!(v.observed & (1u << event))) {
            v.observed |= 1u << event;
            videoEvent(event);
        }
    };
    const uint64_t now = readFramePairLocked(st);
    const int32_t a = int32_t(uint32_t(now) - uint32_t(v.start));
    const int32_t b = int32_t(uint32_t(now >> 32) - uint32_t(v.start >> 32));
    if (!now || !v.start || a < 0 || b < 0) {
        once(!now || !v.start ? VideoUnavailable : VideoReset);
        v.start = now;
        v.last = 0;
        return false;
    }
    if (!a || !b) {
        once(!a && !b ? VideoBothWait : (!a ? VideoLeftWait : VideoRightWait));
        // Count requests for which a minimum alone would have advanced.
        const auto lagging = [](uint64_t p) {
            const auto left = uint32_t(p), right = uint32_t(p >> 32);
            return int32_t(right - left) >= 0 ? left : right;
        };
        if (int32_t(lagging(now)-lagging(v.start)) > 0) once(VideoFalseMinimum);
        return false;
    }
    if (v.active && v.last) {
        // Histogram of the slower link's progress between consecutive
        // confirmed video layouts. Includes inherited layers and cursor moves.
        const int32_t l = int32_t(uint32_t(now) - uint32_t(v.last));
        const int32_t r = int32_t(uint32_t(now >> 32) - uint32_t(v.last >> 32));
        const int32_t step = l < r ? l : r;
        if (step > 0)
            videoEvent(step == 1 ? VideoPeriod1 : step == 2 ? VideoPeriod2 :
                       step == 3 ? VideoPeriod3 : VideoPeriod4Plus);
    }
    v.last = v.active ? now : 0u;
    v.pending = false;
    videoEvent(VideoDone);
    return true;
}

static bool flushLatched(Dpu9State &st) {
    const uint32_t mask = st.pendingFlushMask | (st.dma45DetachPending ? dma45DetachMask(st) : 0u);
    if (mask) {
        if (!st.io.rdMdp) return false;
        const uint32_t pending = st.io.rdMdp(st.io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush);
        if (pending & mask) return false;
    }
    return videoLatchedLocked(st);
}

static bool flushLatchedGuarded(Dpu9State &st, bool *mmioBlockedOut = nullptr) {
    if (!st.pendingFlushMask && !st.dma45DetachPending && !st.video.pending) return true;
    DpuMmioGuard mmio;
    if (!mmio.entered()) {
        if (mmioBlockedOut) *mmioBlockedOut = true;
        return false;
    }
    return flushLatched(st);
}

// Routing alone neither arms a new frame nor retires the current scanout.
static void completeDma45DetachLocked(Dpu9State &st) {
    if (!st.dma45DetachPending) return;
    st.dma45DetachPending = false;
    st.usedPipeMask &= ~kDma45PipeMask;
    st.usedMrMask &= ~kDma45PipeMask;
    ++st.dma45Releases;
}

static void retireClearedSlotsLocked(Dpu9State &st, bool &wakeOut) {
    st.video = {};
    if (st.busy.clearAll()) wakeOut = true;
    st.blankPendingClear = false;
    st.stopPendingClear = false;
    st.stopNeedsDetach = false;
    st.deferredStopScheduled = false;
    st.deferredStopEpoch = 0u;
    st.deferredStopGatedAttempts = 0u;
    __atomic_store_n(&gDeferredStopEpochAtom, 0u, __ATOMIC_RELEASE);
    completeDma45DetachLocked(st);
    st.usedPipeMask = st.usedMrMask = 0u;
    st.pendingFlushMask = 0u;
    st.pendingLayers = Dpu9State::kNoPresent;
}

static void completeLatchedCommitLocked(Dpu9State &st, bool &wakeOut) {
    if (st.blankPendingClear || st.stopPendingClear) {
        retireClearedSlotsLocked(st, wakeOut);
        return;
    }
    completeDma45DetachLocked(st);
    st.pendingFlushMask = 0u;
    if (st.pendingLayers != Dpu9State::kNoPresent) {
        st.usedPipeMask &= st.lastPlan.pipeMask;
        __atomic_fetch_add(&native_dpu9_layer_stats[1][st.pendingLayers], 1u, __ATOMIC_RELAXED);
        st.pendingLayers = Dpu9State::kNoPresent;
        if (st.busy.promoteArmedToShown()) wakeOut = true;
    }
}

static uint64_t stopBudgetAbs(const Dpu9State &st, uint64_t budgetNs) {
    if (st.io.nsToAbs) return st.io.nsToAbs(st.io.cookie, budgetNs);
#ifndef SHENG_DPU9_HOST_TEST
    uint64_t absTicks = 0u;
    nanoseconds_to_absolutetime(budgetNs, &absTicks);
    return absTicks;
#else
    return budgetNs;
#endif
}

struct WaitSnap {
    void *cookie = nullptr;
    uint64_t (*nowAbs)(void *) = nullptr;
    void (*sleepMs)(void *, uint32_t) = nullptr;
};

static void sleepOutsideHwLock(const WaitSnap &snap) {
    hwUnlock();
    if (snap.sleepMs) {
        snap.sleepMs(snap.cookie, 1u);
    } else {
#ifndef SHENG_DPU9_HOST_TEST
        IOSleep(1);
#endif
    }
    hwLock();
}

// Requires hwLock() held on entry and returns with hwLock() held.
// Drops hwLock() across sleeps so concurrent pollLatched()/frameCounter()/reserveScanout()
// are never blocked behind a 50 ms stop wait. Acquires DpuMmioGuard only around each register
// poll, never across sleeps. Returns false if lifecycleEpoch changed while sleeping.
static bool waitForFlushLatchedUnlocked(Dpu9State &st, uint64_t myEpoch,
                                        uint64_t startAbs, uint64_t budgetAbs,
                                        bool &outLatched, bool *mmioBlockedOut = nullptr) {
    bool blocked = false;
    if (flushLatchedGuarded(st, &blocked)) { outLatched = true; return true; }
    if (blocked) {
        if (mmioBlockedOut) *mmioBlockedOut = true;
        outLatched = false;
        return true;
    }
    if (!st.io.nowAbs || budgetAbs == 0u) { outLatched = false; return true; }
#ifdef SHENG_DPU9_HOST_TEST
    if (!st.io.sleepMs) { outLatched = false; return true; }
#endif
    for (;;) {
        const uint64_t now = st.io.nowAbs(st.io.cookie);
        if ((now - startAbs) >= budgetAbs) {
            outLatched = flushLatchedGuarded(st, &blocked);
            if (blocked && mmioBlockedOut) *mmioBlockedOut = true;
            return true;
        }
        const WaitSnap snap{st.io.cookie, st.io.nowAbs, st.io.sleepMs};
        sleepOutsideHwLock(snap);
        if (st.lifecycleEpoch != myEpoch) {
            outLatched = false;
            return false;
        }
        if (flushLatchedGuarded(st, &blocked)) { outLatched = true; return true; }
        if (blocked) {
            if (mmioBlockedOut) *mmioBlockedOut = true;
            outLatched = false;
            return true;
        }
        if (!st.io.nowAbs) { outLatched = false; return true; }
        const uint64_t after = st.io.nowAbs(st.io.cookie);
        if (after == now) {
            outLatched = flushLatchedGuarded(st, &blocked);
            if (blocked && mmioBlockedOut) *mmioBlockedOut = true;
            return true;
        }
    }
}

static void initLmBlendStages(Dpu9State &st) {
    if (st.lmBlendInited) return;
    for (unsigned lm = 0; lm < st.topo.mixers && lm < 2u; ++lm) {
        const uint32_t base = sm8550_dpu9::lmBase(lm);
        for (unsigned stage = kLmBlendStageFirst; stage < kLmBlendStageEnd; ++stage) {
            const uint32_t off = base + kLmBlendBase + stage * kLmBlendStride;
            st.io.wrMdp(st.io.cookie, off + kLmBlendConstAlphaOff, kLmBlendConstPremul);
            st.io.wrMdp(st.io.cookie, off + kLmBlendOpOffset,
                        stage >= kLmBlendStagePremul ? kLmBlendOpPremul : kLmBlendOpOpaque);
        }
    }
    st.lmBlendInited = true;
}

static void applyBorderColor(Dpu9State &st, uint32_t argb, bool force) {
    if (!force && st.hasAppliedBg && st.appliedBg == argb) return;
    uint32_t c0 = 0u, c1 = 0u;
    packBorderColor(argb, c0, c1);
    for (unsigned lm = 0; lm < st.topo.mixers && lm < 2u; ++lm) {
        const uint32_t base = sm8550_dpu9::lmBase(lm);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kLmBorderColor0, c0);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kLmBorderColor1, c1);
    }
    st.appliedBg = argb;
    st.hasAppliedBg = true;
}

static void initPipeFromVig0Qos(Dpu9State &st, unsigned pipe) {
    if (pipe >= sm8550_dpu9::kPipeCount) return;
    const uint32_t bit = 1u << pipe;
    if (st.initedPipeMask & bit) return;
    const uint32_t base = sm8550_dpu9::ssppBase(pipe);
    const auto &q = st.vig0Qos;
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
    st.io.wrMdp(st.io.cookie, base + kSsppUbwcMetaErr, kUbwcErrClearBit);
    if (sm8550_dpu9::rm::isVig(pipe)) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10Offset, 0u);
    }
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig, q.fetchCfg ? q.fetchCfg : kDpuFetchCfgReset);
    st.io.wrMdp(st.io.cookie, base + kSsppDangerLut, q.dangerLut ? q.dangerLut : kSsppDangerLutDefault);
    st.io.wrMdp(st.io.cookie, base + kSsppSafeLut,   q.safeLut   ? q.safeLut   : kSsppSafeLutDefault);
    if (q.qosCtrl)   st.io.wrMdp(st.io.cookie, base + kSsppQosCtrl,   q.qosCtrl);
    if (q.creq0)     st.io.wrMdp(st.io.cookie, base + kSsppCreqLut0,  q.creq0);
    if (q.creq1)     st.io.wrMdp(st.io.cookie, base + kSsppCreqLut1,  q.creq1);
    if (q.cdpCntl)   st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCdpCntl, q.cdpCntl);
    if (q.clkCtrl)   st.io.wrMdp(st.io.cookie, base + kSsppClkCtrl,   q.clkCtrl);
    st.io.wrMdp(st.io.cookie, base + kSsppSysCache, 0u);
    st.io.wrMdp(st.io.cookie, base + kSsppConstColor, 0u);
    st.io.wrMdp(st.io.cookie, base + kSsppExclRec, 0u);
    st.io.wrMdp(st.io.cookie, base + kSsppMultirectOp, 0u);
    st.initedPipeMask |= bit;
}

static void writeSwPixExtFull(Dpu9State &st, uint32_t base,
                              uint32_t peLr, uint32_t peTb, uint32_t reqSize,
                              uint32_t uvPeLr, uint32_t uvReqSize) {
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Lr,  peLr);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Tb,  peTb);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Req, reqSize);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Lr,  uvPeLr);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Tb,  peTb);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Req, uvReqSize);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Lr,  peLr);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Tb,  peTb);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Req, reqSize);
}

static void observeAndClearPipeUbwcErrors(Dpu9State &st, unsigned pipe, bool record) {
    const uint32_t base = sm8550_dpu9::ssppBase(pipe);
    const uint32_t dataErr = st.io.rdMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus);
    const uint32_t metaErr = st.io.rdMdp(st.io.cookie, base + kSsppUbwcMetaErr);
    if (dataErr) {
        if (record) (void)st.ubwcErrors.observe(pipe, dataErr);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
    }
    if (metaErr) {
        if (record) {
            ++st.ubwcMetaErrors;
            (void)st.ubwcErrors.observe(pipe, metaErr);
        }
        st.io.wrMdp(st.io.cookie, base + kSsppUbwcMetaErr, kUbwcErrClearBit);
    }
}

static void resetPipeUbwcState(Dpu9State &st, unsigned pipe) {
    const uint32_t base = sm8550_dpu9::ssppBase(pipe);
    observeAndClearPipeUbwcErrors(st, pipe, (st.ubwcPipeMask & (1u << pipe)) != 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig,
                st.vig0Qos.fetchCfg ? st.vig0Qos.fetchCfg : kDpuFetchCfgReset);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, 0u);
    st.ubwcPipeMask &= ~(1u << pipe);
}

enum class PlanMode { Query, Submit, Reuse };

static uint64_t fetchCapacity(const native_dpu::LayerDesc &layer, PlanMode mode) {
    const auto &key = layer.surface;
    if (!layer.iova || key.pages > native_dpu::kMaxSlotPages) return 0u;
    uint64_t bytes = uint64_t(key.pages) * 4096u;
    if (!bytes) {
        if (key.iova || key.first || key.middle || key.last || key.anchorPa || key.mappingSerial) return 0u;
        // The boot framebuffer has no SMMU slot. Bound it by the board's
        // reserved splash region in dts/sheng.dts.
        if (layer.iova == 0xb8000000u && layer.format == native_dpu::kFmtBgra8 && !layer.ubwc.active)
            return 0x02b00000u;
        // The family also queries prospective layouts before mapping. Only
        // canScanout may use the slot ceiling for a completely empty key.
        if (mode != PlanMode::Query) return 0u;
        bytes = uint64_t(native_dpu::kMaxSlotPages) * 4096u;
    } else if (key.iova != layer.iova) {
        return 0u;
    }
    return bytes <= (1ull << 32) - layer.iova ? bytes : 0u;
}

struct QseedHorizontal {
    uint32_t step, srcX, srcW, reqW, peLr;
    int64_t pipeInit;
    int32_t availLeft, availRight, preload;
};

// Called after allocation has clipped the output to a nonempty mixer slice.
// The fetch limit applies to the actual per-pipe span including filter taps.
static QseedHorizontal qseedHorizontal(const sm8550_dpu9::rm::Assign &a,
                                       const native_dpu::LayerDesc &L) {
    const bool yuv = L.video.enabled();
    const uint32_t outW = uint32_t(a.ox1 - a.ox0);
    // Multi-LM split QSEED4 v3.2 math (ported verbatim from caihong PadDpuScanout.inc:2588-2703):
    // computes exact pixel-center initial phase and SW_PIX_EXT overfetch across LM0/LM1 seam.
    const uint32_t stepX = static_cast<uint32_t>((uint64_t(L.geom.sw) << 21) / L.geom.dw);
    const int64_t gInitX = ((int64_t(stepX) - (1LL << 21)) >> 1) + 0x4000LL;

    const uint32_t m0 = uint32_t(a.ox0) - L.geom.dx;
    const uint32_t m1 = uint32_t(a.ox1) - L.geom.dx;
    const int64_t p0 = gInitX + int64_t(m0) * int64_t(stepX);
    int64_t relX0s = p0 >> 21;
    if (relX0s < 0) relX0s = 0;
    if (relX0s >= int64_t(L.geom.sw)) relX0s = int64_t(L.geom.sw) - 1;
    if (yuv) relX0s &= ~1LL;
    const uint32_t relX0 = static_cast<uint32_t>(relX0s);

    const int64_t pEnd = gInitX + int64_t(m1 - 1u) * int64_t(stepX);
    int64_t relX1s = (pEnd >> 21) + 1;
    if (relX1s <= relX0s) relX1s = relX0s + 1;
    if (yuv) relX1s = (relX1s + 1) & ~1LL;
    if (relX1s > int64_t(L.geom.sw)) relX1s = int64_t(L.geom.sw);
    const uint32_t relX1 = static_cast<uint32_t>(relX1s);

    const uint32_t srcX = L.geom.sx + relX0;
    const uint32_t srcW = relX1 - relX0;

    const int64_t pipeInitX = p0 - (int64_t(relX0) << 21);

    const int32_t leftExt = qseedLeftExt(pipeInitX, 5);
    const int32_t rightExt = qseedRightExt(pipeInitX, outW, stepX, srcW, 5);
    const int32_t availLeft = static_cast<int32_t>(relX0);
    const int32_t availRight = static_cast<int32_t>(L.geom.sw - relX1);
    int32_t leftFtch = (leftExt > 0) ? (leftExt < availLeft ? leftExt : availLeft) : leftExt;
    int32_t rightFtch = (rightExt > 0) ? (rightExt < availRight ? rightExt : availRight) : rightExt;
    if (leftFtch < -int32_t(srcW - 1u)) leftFtch = -int32_t(srcW - 1u);
    if (rightFtch < -int32_t(srcW - 1u)) rightFtch = -int32_t(srcW - 1u);
    if (int32_t(srcW) + leftFtch + rightFtch < 1) { leftFtch = 0; rightFtch = 0; }
    const uint32_t reqW = static_cast<uint32_t>(int32_t(srcW) + leftFtch + rightFtch);
    const uint32_t peLr = ((static_cast<uint32_t>(rightFtch) & 0xffu) << 24) |
           ((static_cast<uint32_t>(leftFtch) & 0xffu) << 8);
    return {stepX, srcX, srcW, reqW, peLr, pipeInitX, availLeft, availRight, leftFtch - leftExt + 12};
}

static bool withinLineLimits(const native_dpu::LayerDesc *layers, unsigned count,
                             const sm8550_dpu9::rm::Plan &plan) {
    constexpr auto limit = sm8550_dpu9::kMaxSsppLineWidth;
    for (unsigned i = 0; i < plan.count; ++i) {
        const auto &a = plan.items[i];
        if (a.layer >= count || a.ox0 >= a.ox1 || uint32_t(a.ox1 - a.ox0) > limit) return false;
        const auto &l = layers[a.layer];
        if (!l.active || !l.geom.dw || a.ox0 < l.geom.dx || a.ox1 - l.geom.dx > l.geom.dw) return false;
        // The filter clamps overfetch to the crop. Narrow inputs always fit.
        if (l.geom.sw <= limit || (!l.geom.scaled() && !l.video.enabled())) continue;
        const auto h = qseedHorizontal(a, l);
        if (h.srcW > limit || h.reqW > limit) return false;
    }
    return true;
}

static bool validateAndPlan(const Dpu9State &st, const native_dpu::LayerDesc *layers,
                            uint32_t layerCount, PlanMode mode, sm8550_dpu9::rm::Plan &outPlan) {
    outPlan = {};
    if (!st.started || layerCount > native_dpu::kMaxLayers) return false;
    if (layerCount == 0u) return true;
    if (!layers) return false;

    bool active[sm8550_dpu9::kMaxLayers]{};
    sm8550_dpu9::Geometry geom[sm8550_dpu9::kMaxLayers]{};
    sm8550_dpu9::Video vid[sm8550_dpu9::kMaxLayers]{};
    sm8550_dpu9::rm::LayerCaps caps[sm8550_dpu9::kMaxLayers]{};
    unsigned anyActive = 0u;

    for (unsigned l = 0; l < layerCount; ++l) {
        const auto &L = layers[l];
        if (!L.active) continue;
        ++anyActive;
        active[l] = true;
        geom[l] = {L.geom.sx, L.geom.sy, L.geom.sw, L.geom.sh,
                   L.geom.dx, L.geom.dy, L.geom.dw, L.geom.dh};
        const uint64_t capacity = fetchCapacity(L, mode);
        const uint64_t right = uint64_t(L.geom.sx) + L.geom.sw;
        const uint64_t bottom = uint64_t(L.geom.sy) + L.geom.sh;
        if (!capacity || !L.geom.sw || !L.geom.sh) return false;
        if (L.video.enabled()) {
            if (L.ubwc.active || !native_dpu::isVideoFormat(L.format)) return false;
            const auto &v = L.video;
            const bool ten = L.format == native_dpu::kFmtP010Video || L.format == native_dpu::kFmtP010Full;
            const uint64_t row = right * (ten ? 2u : 1u);
            if (v.tenBit != ten || ((L.geom.sx | L.geom.sy | L.geom.sw | L.geom.sh) & 1u) ||
                ((v.yBase | v.uvBase) & 63u) || ((v.yPitch | v.uvPitch) & 15u) ||
                v.yPitch > 0xffffu || v.uvPitch > 0xffffu || row > v.yPitch || row > v.uvPitch ||
                v.bytes > capacity || v.yBase + bottom * v.yPitch > v.uvBase ||
                v.uvBase + (bottom / 2u) * v.uvPitch > v.bytes)
                return false;
            vid[l] = {L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                      L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
        } else {
            sm8550_dpu9::PixelFormat pf{};
            if (!sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf))
                return false;
            if (L.ubwc.active) {
                if (!st.ubwcReady || pf.isFp16 || pf.is10Bit || L.ubwc.totalBytes > capacity) return false;
                if (!sm8550_dpu9::ubwcCovers(L.ubwc.totalBytes, L.ubwc.pixelOffset,
                                             L.ubwc.pixelPitch, L.ubwc.flagPitch, right, bottom))
                    return false;
            } else {
                if (!L.stride || L.stride > 0xffffu || (L.stride & 3u) ||
                    right * pf.bpp > L.stride || bottom * L.stride > capacity)
                    return false;
            }
            caps[l].mrEligible = L.mrEligible && !L.ubwc.active && !pf.isFp16 && !geom[l].scaled() && L.transfer == 0u;
        }
    }
    if (!anyActive) return true; // zero active layers -> border background fill
    if (mode == PlanMode::Reuse) {
        outPlan = st.lastPlan;
    } else {
        const bool allowDma45 = !dpUsesDma45();
        if (!sm8550_dpu9::rm::allocate(st.topo, active, geom, vid, caps, allowDma45, true, outPlan, st.srcSplit))
            return false;
    }
    return withinLineLimits(layers, layerCount, outPlan);
}

struct CursorMotion {
    unsigned layer = native_dpu::kMaxLayers;
    bool desktopFlip = false;
    bool splitCrop = false;
    bool valid() const { return layer < native_dpu::kMaxLayers; }
};

#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
static bool sameMotionRoute(const Dpu9State &st, const native_dpu::FetchLayout &fl,
                            const sm8550_dpu9::rm::Plan &plan) {
    const auto &prev = st.lastPlan;
    return st.lmBlendInited && st.hasAppliedBg && st.appliedBg == fl.background &&
           plan.count == prev.count && plan.activeMask == prev.activeMask &&
           plan.pipeMask == prev.pipeMask && plan.pipeMask == st.usedPipeMask &&
           !(plan.pipeMask & ~st.initedPipeMask) && !(plan.pipeMask & kDma45PipeMask) &&
           !plan.usesMr && !prev.usesMr && !st.usedMrMask;
}

static bool sameAssignment(const Dpu9State &st, const native_dpu::FetchLayout &fl,
                           const sm8550_dpu9::rm::Assign &a, const sm8550_dpu9::rm::Assign &b) {
    return a.pipe == b.pipe && a.slice == b.slice && a.layer == b.layer && a.stage == b.stage &&
           !a.rect && !b.rect && a.mrMode == sm8550_dpu9::rm::kSolo && a.mrMode == b.mrMode &&
           bool(st.ubwcPipeMask & (1u << a.pipe)) == fl.ubwc[a.layer].active;
}

static bool sameBacking(const native_dpu::SurfaceKey &a, const native_dpu::SurfaceKey &b) {
    return a.iova == b.iova && a.pages == b.pages && a.mappingSerial == b.mappingSerial &&
           a.anchorPa == b.anchorPa && a.first == b.first && a.middle == b.middle && a.last == b.last;
}

#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR) && defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
// A translation usually only changes OUT_XY. If the split cuts a different
// source column, keep both solo pipes and recompute all crop-dependent
// registers, including the luma/chroma phase and extension taps.
static uint32_t videoPositionUpdate(const Dpu9State &st, const native_dpu::LayerDesc *layers,
                                    const native_dpu::FetchLayout &fl, const sm8550_dpu9::rm::Plan &plan,
                                    uint32_t &cropMask) {
    const uint32_t changed = shengVideoMotionMask(fl, st.lastLayout);
    if (!changed || !sameMotionRoute(st, fl, plan)) return 0;
    for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
        if (!fl.active[l]) continue;
        const auto &next = layers[l].surface, &old = st.lastSurface[l];
        if (!next.first || !old.first || !next.mappingSerial || !old.mappingSerial ||
            layers[l].mrEligible != st.lastMrEligible[l]) return 0;
        // A cursor image replacement and a same-address remap both take
        // the normal path. A rotating video or desktop gets new addresses.
        if ((l == 3u || next.iova == old.iova) && !sameBacking(next, old)) return 0;
    }
    uint32_t routed = 0, left = 0, right = 0;
    const auto split = st.topo.sliceWidth();
    const auto spans = [split](const sm8550_dpu9::rm::Assign &a, const native_dpu::Geometry &g) {
        return g.dx < split && g.dw > split - g.dx && a.oy0 == g.dy && a.oy1 - g.dy == g.dh &&
               (a.slice ? (a.ox0 == split && a.ox1 - g.dx == g.dw) : (a.ox0 == g.dx && a.ox1 == split));
    };
    for (unsigned i = 0; i < plan.count; ++i) {
        const auto &a = plan.items[i], &b = st.lastPlan.items[i];
        if (!sameAssignment(st, fl, a, b)) return 0;
        const auto &g = fl.geom[a.layer], &old = st.lastLayout.geom[a.layer];
        if (a.ox0 < g.dx || a.oy0 < g.dy || b.ox0 < old.dx || b.oy0 < old.dy ||
            a.oy0 - g.dy != b.oy0 - old.dy || a.oy1 - g.dy != b.oy1 - old.dy) return 0;
        const uint32_t bit = 1u << a.layer;
        if (a.ox0 - g.dx != b.ox0 - old.dx || a.ox1 - g.dx != b.ox1 - old.dx) {
            if (!(changed & bit) || st.topo.mixers != 2u || a.slice > 1u ||
                !spans(a, g) || !spans(b, old)) return 0;
            if (fl.video[a.layer].enabled()) {
                const uint32_t pipe = 1u << a.pipe;
                if (!sm8550_dpu9::rm::isVig(a.pipe) || !(st.cscPipeMask & pipe) ||
                    ((st.ubwcPipeMask | st.cpPipeMask) & pipe)) return 0;
            } else if (a.layer != 3u || sm8550_dpu9::rm::isVig(a.pipe)) {
                return 0;
            }
            auto &half = a.slice ? right : left;
            if (half & bit) return 0;
            half |= bit;
        }
        routed |= bit;
    }
    if ((changed & ~routed) || left != right) return 0;
    cropMask = left;
    return changed;
}
#endif

// The allocator must prove all pipes, slices and stages identical. A cursor
// may move inside an existing split. Entering or leaving the split is a
// routing change and still requires a complete program.
static CursorMotion cursorPositionUpdate(
        const Dpu9State &st, const native_dpu::LayerDesc *layers,
        const native_dpu::FetchLayout &fl, const sm8550_dpu9::rm::Plan &plan) {
    const auto &prev = st.lastPlan;
#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR)
    const unsigned idx = fl.cursorMovedFrom(st.lastLayout, 3u) ? 3u : 1u;
    if (idx == 1u && !fl.cursorMovedFrom(st.lastLayout)) return {};
#else
    const unsigned idx = 1u;
    if (!fl.cursorMovedFrom(st.lastLayout)) return {};
#endif
    if (fl.geom[idx].sx || fl.geom[idx].sy ||
        (fl.format[idx] != native_dpu::kFmtBgra8 && fl.format[idx] != 0x26424741u) ||
        !sameMotionRoute(st, fl, plan)) return {};

#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR) && defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
    const bool dedicated = idx == 3u && plan.activeMask == 0x9u && st.topo.mixers == 2u &&
                           fl.geom[idx].dw <= 256u && fl.geom[idx].dh <= 256u;
#else
    constexpr bool dedicated = false;
#endif
    // Layout equality deliberately excludes source addresses and mapping generations.
    // A drag can rotate the desktop buffer at the same time as the pointer moves.
    // Only the dedicated 0+3 layout may change its full-panel RGB base here.
    // Rebinding the same IOVA or changing the cursor image stays on the full path.
    bool rotate = false;
    for (unsigned l = 0; l < native_dpu::kMaxLayers; ++l) {
        if (!fl.active[l]) continue;
        const auto &key = layers[l].surface, &old = st.lastSurface[l];
        if (!key.first || !key.mappingSerial || layers[l].mrEligible != st.lastMrEligible[l]) return {};
        if (sameBacking(key, old)) continue;
        const auto &g = fl.geom[l];
        if (dedicated && l == 0u && old.first && old.mappingSerial && old.iova && key.iova != old.iova &&
            !fl.video[l].enabled() && !g.scaled() && !g.sx && !g.sy && !g.dx && !g.dy &&
            g.dw == st.topo.width && g.dh == st.topo.height) {
            rotate = true;
            continue;
        }
        return {};
    }

    const auto &g = fl.geom[idx];
    uint32_t slices = 0, covered = 0;
    for (unsigned i = 0; i < plan.count; ++i) {
        const auto &a = plan.items[i], &b = prev.items[i];
        if (!sameAssignment(st, fl, a, b)) return {};
        if (a.layer == idx) {
            if (sm8550_dpu9::rm::isVig(a.pipe) || a.slice >= st.topo.mixers ||
                (slices & (1u << a.slice)) || a.ox0 < g.dx || a.ox1 - g.dx > g.dw ||
                a.oy0 != g.dy || uint32_t(a.oy1 - a.oy0) != g.dh ||
                a.oy1 - a.oy0 != b.oy1 - b.oy0) return {};
            slices |= 1u << a.slice;
            covered += a.ox1 - a.ox0;
        } else if (a.ox0 != b.ox0 || a.ox1 != b.ox1 || a.oy0 != b.oy0 || a.oy1 != b.oy1) {
            return {};
        }
    }
    if (!slices || covered != g.dw) return {};
    const bool split = (slices & (slices - 1u)) != 0;
    if (split && (!dedicated || slices != 3u)) return {};
    return {idx, rotate, split && g.dx != st.lastLayout.geom[idx].dx};
}
#endif

static void programRec0Position(Dpu9State &st, const sm8550_dpu9::rm::Assign &a) {
    const uint32_t x = uint32_t(a.ox0) - pairX0(st, a.slice);
    st.io.wrMdp(st.io.cookie, sm8550_dpu9::ssppBase(a.pipe) + sm8550_dpu9::kSsppOutXy,
                (uint32_t(a.oy0) << 16) | x);
}

// Both cursor halves stay on their original, unscaled RGB DMA pipes.
// Moving the split changes the source crop and pixel-extension request
// sizes as well as OUT_XY. Image extent, stride and addresses are fixed.
static void programCursorCrop(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                              const native_dpu::Geometry &g) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    const uint32_t size = (g.dh << 16) | uint32_t(a.ox1 - a.ox0);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcSize, size);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcXy, a.ox0 - g.dx);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutSize, size);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Req, size);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Req, size);
    st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Req, size);
}

static void programPipeAddresses(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                                 const native_dpu::LayerDesc &L, bool pipeHasMr, bool sameFetch = false) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    if (a.rect == 1u) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova);
        return;
    }
    // A proven same-format REC0 flip retains the zeroed, unused address
    // registers. Always publish every live address, including UBWC metadata.
    // The full program still clears stale planes after a format/route change.
    if (L.video.enabled()) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.video.yBase);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova + L.video.uvBase);
        if (sameFetch) return;
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    } else if (L.ubwc.active) {
        // UBWC 4.0: SRC0 = compressed pixel payload, SRC2 = metadata flag buffer.
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.ubwc.pixelOffset);
        if (!sameFetch && !pipeHasMr) st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, L.iova);
        if (!sameFetch) st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    } else {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova);
        if (sameFetch) return;
        if (!pipeHasMr) st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    }
}

static void programPipeRec0(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                            const native_dpu::LayerDesc &L, bool pipeHasMr, bool videoCrop = false) {
    initPipeFromVig0Qos(st, a.pipe);

    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    const uint32_t pBit = 1u << a.pipe;
    const bool isVig = sm8550_dpu9::rm::isVig(a.pipe);
    const bool yuv = L.video.enabled();
    const bool geomScaled = L.geom.scaled();
    const bool scaled = isVig && (geomScaled || yuv);

    const uint32_t outW = uint32_t(a.ox1 - a.ox0);
    const uint32_t outH = uint32_t(a.oy1 - a.oy0);

    uint32_t srcX = L.geom.sx + (uint32_t(a.ox0) - L.geom.dx);
    const uint32_t srcY = L.geom.sy;
    uint32_t srcW = outW;
    const uint32_t srcH = L.geom.sh;

    uint32_t stepX = 1u << 21, stepY = 1u << 21;
    uint32_t initX = 0u, initY = 0u;
    uint32_t peLr = 0u, peTb = 0u, reqW = srcW, reqH = srcH;
    uint32_t preloadX = 4u, preloadY = 2u;
    uint32_t uvPhaseX = 0u, uvPhaseY = 0u, uvPeLr = 0u, uvSize = 0u, uvLoadX = 0u, uvLoadY = 0u;

    if (scaled) {
        const auto horizontal = qseedHorizontal(a, L);
        stepX = horizontal.step;
        srcX = horizontal.srcX;
        srcW = horizontal.srcW;
        reqW = horizontal.reqW;
        peLr = horizontal.peLr;
        const int64_t pipeInitX = horizontal.pipeInit;
        const int32_t availLeft = horizontal.availLeft;
        const int32_t availRight = horizontal.availRight;
        stepY = static_cast<uint32_t>((uint64_t(L.geom.sh) << 21) / L.geom.dh);
        const int64_t gInitY = ((int64_t(stepY) - (1LL << 21)) >> 1) + 0x4000LL;
        initX = static_cast<uint32_t>(pipeInitX & 0x1fffffLL);
        initY = static_cast<uint32_t>(gInitY & 0x1fffffLL);
        const int32_t topExt = qseedLeftExt(gInitY, 1);
        peTb = 0u;
        reqH = srcH;

        int32_t plX = horizontal.preload;
        int32_t plY = -topExt + 4;
        if (plX < 1) plX = 1;
        if (plX > 127) plX = 127;
        if (plY < 1) plY = 1;
        if (plY > 127) plY = 127;
        preloadX = static_cast<uint32_t>(plX);
        preloadY = static_cast<uint32_t>(plY);

        if (yuv) {
            const int64_t ux = (pipeInitX >> 1) - (1LL << 19);
            const int64_t uy = (gInitY >> 1) - (1LL << 19);
            uvPhaseX = static_cast<uint32_t>(ux) & 0x1fffffu;
            uvPhaseY = static_cast<uint32_t>(uy) & 0x1fffffu;
            const int32_t le = qseedLeftExt(ux, 5);
            const int32_t re = qseedRightExt(ux, outW, stepX / 2u, srcW / 2u, 5);
            const int32_t qLeft = le < 0 ? 0 : (le < availLeft / 2 ? le : availLeft / 2);
            const int32_t qRight = re < 0 ? 0 : (re < availRight / 2 ? re : availRight / 2);
            uvPeLr = (static_cast<uint32_t>(qLeft) << 8) | (static_cast<uint32_t>(qRight) << 24);
            uvSize = ((srcH / 2u) << 16) | (srcW / 2u + static_cast<uint32_t>(qLeft + qRight));
            int32_t ulX = 12 + qLeft - le;
            int32_t ulY = 4 - qseedLeftExt(uy, 1);
            if (ulX < 1) ulX = 1;
            if (ulX > 127) ulX = 127;
            if (ulY < 1) ulY = 1;
            if (ulY > 127) ulY = 127;
            uvLoadX = static_cast<uint32_t>(ulX);
            uvLoadY = static_cast<uint32_t>(ulY);
        }
    }

    const uint32_t srcPacked = (srcH << 16) | srcW;
    const uint32_t dstPacked = (outH << 16) | outW;
    const uint32_t reqPacked = (reqH << 16) | reqW;
    const uint32_t imgW = L.geom.sx + L.geom.sw;
    const uint32_t imgH = L.geom.sy + L.geom.sh;

    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcSize,    srcPacked);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcImgSize, (imgH << 16) | imgW);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcXy,      (srcY << 16) | srcX);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutSize,    dstPacked);
    programRec0Position(st, a);

    // Apply VIG0 opModeBase ONLY to VIG0..3 (matching PadDpuScanout.inc:2397 & QcomDpu9FuxiScanout.cpp:555);
    // DMA0..5 start from 0u | kMdpOpPeOverride so VIG-only bits never leak onto overlay/cursor DMA pipes.
    uint32_t opMode = (isVig ? st.vig0Qos.opModeBase : 0u) | kMdpOpPeOverride;
    bool isDx = false;

    if (videoCrop && yuv) {
        // The validated format, pitch, CSC, transfer and VIG ownership are
        // unchanged. Share all scaler math and writes with the full path.
        isDx = L.video.tenBit;
    } else if (yuv) {
        if (st.ubwcPipeMask & pBit) resetPipeUbwcState(st, a.pipe);
        const sm8550_dpu9::Video v{L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                                   L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
        isDx = v.ten;
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, sm8550_dpu9::encodeVideoSrcFormat(v));
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, kSsppVideoUnpackPat);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, (v.uvPitch << 16) | (v.yPitch & 0xffffu));
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig,
                    st.vig0Qos.fetchCfg ? st.vig0Qos.fetchCfg : kDpuFetchCfgReset);

        // Complete CSC10 programming: coeff[0..4], preClamp[0..2], postClamp[0..2], preBias[0..2], postBias[0..2], opMode.
        const auto csc = sm8550_dpu9::encodeCsc10Regs(v);
        for (unsigned j = 0; j < 5u; ++j)
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10CoeffBase + j * 4u, csc.coeff[j]);
        for (unsigned j = 0; j < 3u; ++j) {
            st.io.wrMdp(st.io.cookie, base + kSsppCsc10PreClamp  + j * 4u, csc.preClamp[j]);
            st.io.wrMdp(st.io.cookie, base + kSsppCsc10PostClamp + j * 4u, csc.postClamp[j]);
            st.io.wrMdp(st.io.cookie, base + kSsppCsc10PreBias   + j * 4u, csc.preBias[j]);
            st.io.wrMdp(st.io.cookie, base + kSsppCsc10PostBias  + j * 4u, csc.postBias[j]);
        }
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10Offset, csc.opMode);
        st.cscPipeMask |= pBit;

        if (st.cpPipeMask & pBit) {
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, 0u);
            st.cpPipeMask &= ~pBit;
        }
    } else {
        if (isVig && (st.cscPipeMask & pBit)) {
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10Offset, 0u);
            st.cscPipeMask &= ~pBit;
        }
        sm8550_dpu9::PixelFormat pf{};
        (void)sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf);
        isDx = pf.is10Bit || pf.isFp16;

        if (L.ubwc.active) {
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, L.ubwc.pixelPitch);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, L.ubwc.flagPitch);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, pf.srcFormat | kUbwcFetchMode);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, kUbwcBgraUnpackWzyx);
            const bool scaledUbwcStats = isVig && scaled;
            if (scaledUbwcStats) {
                st.io.wrMdp(st.io.cookie, base + kSsppUbwcStatsCtrl, 0u);
            }
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl,
                        kUbwcStaticCtrlRgb40 | (scaledUbwcStats ? (1u << 24) : 0u));
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig,
                        encodeMainlineFetchConfig(st.ubwc.highestBankBit));
            opMode |= kMdpOpBwcEn;
            const bool wasUbwc = (st.ubwcPipeMask & pBit) != 0u;
            st.ubwcPipeMask |= pBit;
            observeAndClearPipeUbwcErrors(st, a.pipe, wasUbwc);
            if (st.cpPipeMask & pBit) {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, 0u);
                st.cpPipeMask &= ~pBit;
            }
        } else {
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, pf.srcFormat);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, pf.unpackPattern);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, L.stride & 0xffffu);
            if (st.ubwcPipeMask & pBit) {
                resetPipeUbwcState(st, a.pipe);
            }
            const auto srcTr = static_cast<sm8550_dpu9::Transfer>(L.transfer);
            const uint32_t fpOp = pf.isFp16 ? sm8550_dpu9::fp16OpMode(srcTr, sm8550_dpu9::Transfer::Sdr) : 0u;
            if (fpOp || (st.cpPipeMask & pBit)) {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, fpOp);
                if (fpOp) st.cpPipeMask |= pBit;
                else st.cpPipeMask &= ~pBit;
            }
        }
    }

    // Program SW_PIX_EXT (required with PE_OVERRIDE on every active pipe) and VIG QSEED4.
    if (isVig) {
        if (scaled) {
            writeSwPixExtFull(st, base, peLr, peTb, reqPacked,
                              yuv ? uvPeLr : peLr, yuv ? uvSize : reqPacked);
            const uint32_t preloadReg = ((yuv ? uvLoadY : preloadY) << 24) |
                                        ((yuv ? uvLoadX : preloadX) << 16) |
                                        (preloadY << 8) | preloadX;
            st.io.wrMdp(st.io.cookie, base + kQseed4InitPhaseX,   initX & 0x1fffffu);
            st.io.wrMdp(st.io.cookie, base + kQseed4InitPhaseY,   initY & 0x1fffffu);
            st.io.wrMdp(st.io.cookie, base + kQseed4InitPhaseUVX, yuv ? uvPhaseX : (initX & 0x1fffffu));
            st.io.wrMdp(st.io.cookie, base + kQseed4InitPhaseUVY, yuv ? uvPhaseY : (initY & 0x1fffffu));
            st.io.wrMdp(st.io.cookie, base + kQseed4PhaseStepX,   stepX & 0xffffffu);
            st.io.wrMdp(st.io.cookie, base + kQseed4PhaseStepY,   stepY & 0xffffffu);
            st.io.wrMdp(st.io.cookie, base + kQseed4PhaseStepUVX, yuv ? (stepX / 2u) : (stepX & 0xffffffu));
            st.io.wrMdp(st.io.cookie, base + kQseed4PhaseStepUVY, yuv ? (stepY / 2u) : (stepY & 0xffffffu));
            st.io.wrMdp(st.io.cookie, base + kQseed4Preload,      preloadReg);
            st.io.wrMdp(st.io.cookie, base + kQseed4SrcSizeY,     reqPacked);
            st.io.wrMdp(st.io.cookie, base + kQseed4SrcSizeUV,    yuv ? uvSize : reqPacked);
            st.io.wrMdp(st.io.cookie, base + kQseed4OutSize,      dstPacked);
            // EN | BIL(3)<<16 | NON_DX(BIT14) | YUV(BIT12 | UV_BIL(3)<<24) or RGB(ALPHA_EN(BIT10) | ALPHA_BIL(1)<<29)
            const uint32_t qOp = 1u | (3u << 16) | (isDx ? 0u : (1u << 14)) |
                                 (yuv ? ((1u << 12) | (3u << 24)) : ((1u << 10) | (1u << 29)));
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4OpMode, qOp);
            ++st.scaledFlips;
        } else {
            writeSwPixExtFull(st, base, 0u, 0u, srcPacked, 0u, srcPacked);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4OpMode, 0u);
        }
    } else {
        writeSwPixExtFull(st, base, 0u, 0u, srcPacked, 0u, srcPacked);
    }

    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcOpMode, opMode);
    if (!pipeHasMr) {
        st.io.wrMdp(st.io.cookie, base + kSsppMultirectOp, 0u);
    }
    programPipeAddresses(st, a, L, pipeHasMr, videoCrop && yuv);
}

// SmartDMA v2.5 REC1 programming (PadDpuScanout.inc:2792-2816).
// MUST run after ALL REC0 items so YSTRIDE0[15:0] is already programmed.
static void programPipeRec1(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                            const native_dpu::LayerDesc &L) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    const uint32_t outX = uint32_t(a.ox0) - pairX0(st, a.slice);
    const uint32_t outW = uint32_t(a.ox1 - a.ox0);
    const uint32_t outH = uint32_t(a.oy1 - a.oy0);
    const uint32_t srcX = L.geom.sx + (uint32_t(a.ox0) - L.geom.dx);
    const uint32_t sz = (outH << 16) | outW;

    sm8550_dpu9::PixelFormat pf{};
    (void)sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf);

    st.io.wrMdp(st.io.cookie, base + kSsppRec1OutSize,   sz);
    st.io.wrMdp(st.io.cookie, base + kSsppRec1OutXy,     (uint32_t(a.oy0) << 16) | outX);
    st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcSize,   sz);
    st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcXy,     (L.geom.sy << 16) | srcX);
    st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcFormat, pf.srcFormat);
    st.io.wrMdp(st.io.cookie, base + kSsppRec1UnpackPat, pf.unpackPattern);
    st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcOpMode, kMdpOpPeOverride);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova);
    const uint32_t curYstride0 = st.io.rdMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0);
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0,
                (curYstride0 & 0xffffu) | ((L.stride & 0xffffu) << 16));
    const uint32_t mrCtl = (a.mrMode == sm8550_dpu9::rm::kTimeMx) ? kMultirectTimeMx : kMultirectParallel;
    st.io.wrMdp(st.io.cookie, base + kSsppMultirectOp, mrCtl);
}

static void cleanupRemovedPipes(Dpu9State &st, uint32_t newPipeMask, uint32_t newMrMask,
                                bool dpActive, uint32_t &extraFlushMask) {
    for (unsigned pi = 0; pi < sm8550_dpu9::kPipeCount; ++pi) {
        if (sm8550_dpu9::rm::isDma45(pi) && dpActive) continue;
        const uint32_t bit = 1u << pi;
        if ((st.usedMrMask & bit) && !(newMrMask & bit)) {
            st.io.wrMdp(st.io.cookie, sm8550_dpu9::ssppBase(pi) + kSsppMultirectOp, 0u);
            extraFlushMask |= sm8550_dpu9::rm::ctlFlushBit(pi);
        }
        if ((st.usedPipeMask & bit) && !(newPipeMask & bit)) {
            const uint32_t base = sm8550_dpu9::ssppBase(pi);
            if (sm8550_dpu9::rm::isVig(pi)) {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4OpMode, 0u);
                if (st.cscPipeMask & bit) {
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10Offset, 0u);
                    st.cscPipeMask &= ~bit;
                }
            }
            if (st.cpPipeMask & bit) {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, 0u);
                st.cpPipeMask &= ~bit;
            }
            if (st.ubwcPipeMask & bit) {
                resetPipeUbwcState(st, pi);
            }
            extraFlushMask |= sm8550_dpu9::rm::ctlFlushBit(pi);
        }
    }
}

static void programCtl0Mixers(Dpu9State &st, const sm8550_dpu9::rm::Plan &plan,
                              bool blank, uint32_t bgArgb, uint32_t extraFlushMask, bool nextVideo = false) {
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    uint32_t fetchActive = 0u;
    uint32_t flushMask = kCtlFlushCtl | allLmFlushMask(st) | extraFlushMask;
    uint32_t ext[2][5] = {};
    for (unsigned s = 0; s < st.topo.mixers && s < 2u; ++s) {
        ext[s][0] = kCtlBorderEn; // Always enable border layer on LM0/LM1
    }

    if (!blank) {
        applyBorderColor(st, bgArgb, false);
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.slice >= 2u) continue;
            if (st.srcSplit && st.topo.mixers >= 2u) {
                // DPU_MIXER_SOURCESPLIT: every pipe in the LM0+LM1 pair stages into BOTH mixers.
                const unsigned baseLm = (a.slice / 2u) * 2u;
                sm8550_dpu9::rm::encodeStage(a.pipe, a.rect, a.stage, ext[baseLm]);
                sm8550_dpu9::rm::encodeStage(a.pipe, a.rect, a.stage, ext[baseLm + 1u]);
            } else {
                sm8550_dpu9::rm::encodeStage(a.pipe, a.rect, a.stage, ext[a.slice]);
            }
            fetchActive |= sm8550_dpu9::rm::fetchActiveBit(a.pipe);
            flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
    } else {
        applyBorderColor(st, bgArgb, true);
    }

    for (unsigned s = 0; s < st.topo.mixers && s < 2u; ++s) {
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayer0    + s * 4u, ext[s][0]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt0 + s * 4u, ext[s][1]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt1 + s * 4u, ext[s][2]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt2 + s * 4u, ext[s][3]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt4 + s * 4u, ext[s][4]);
    }
    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFetchPipeActive, fetchActive);
    st.io.barrier(st.io.cookie);
    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush, flushMask);
    st.io.barrier(st.io.cookie);
    st.pendingFlushMask |= flushMask;
    armVideoLocked(st, nextVideo);
    st.lastCtl0L0 = ext[0][0];
    st.lastCtl0L1 = ext[1][0];
    const uint32_t lm0 = sm8550_dpu9::lmBase(0u);
    st.curLm0B3Op = st.io.rdMdp(st.io.cookie, lm0 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset);
    st.curLm0B4Op = st.io.rdMdp(st.io.cookie, lm0 + kLmBlendBase + 4u * kLmBlendStride + kLmBlendOpOffset);
    if (st.topo.mixers >= 2u) {
        const uint32_t lm1 = sm8550_dpu9::lmBase(1u);
        st.curLm1B3Op = st.io.rdMdp(st.io.cookie, lm1 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset);
        st.curLm1B4Op = st.io.rdMdp(st.io.cookie, lm1 + kLmBlendBase + 4u * kLmBlendStride + kLmBlendOpOffset);
    } else {
        st.curLm1B3Op = 0u;
        st.curLm1B4Op = 0u;
    }
}

static bool dpu9Start(void *ctx, uint32_t width, uint32_t height, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    bool wake = false;
    hwLock();

    const sm8550_dpu9::PanelTopology candTopo{
        width ? width : kShengPanelWidth,
        height ? height : kShengPanelHeight,
        kShengPanelMixers,
    };
    const bool resumingUndetached = st->stopNeedsDetach;
    // A live pair of mixers must retire before changing its coordinate space.
    if (!candTopo.valid() || (resumingUndetached &&
        (st->topo.width != candTopo.width || st->topo.height != candTopo.height ||
         st->topo.mixers != candTopo.mixers))) {
        hwUnlock();
        return false;
    }

    // Reject while clocks are already physically gated before mapping regions or mutating state.
    if (&sheng_display_standby_clocks_gated != nullptr && sheng_display_standby_clocks_gated()) {
        hwUnlock();
        return false;
    }

#ifndef SHENG_DPU9_HOST_TEST
    bool mappedNow = false;
    if (!st->io.rdMdp) {
        if (!gKernelMmio.mapAll()) { hwUnlock(); return false; }
        st->io = {&gKernelMmio, kRdMdss, kWrMdss, kRdMdp, kWrMdp, kRdDsi, kWrDsi, kNowAbs, kFdtHbb, kBarrier, kNsToAbs, kSleepMs,
                  kScheduleDeferredStop, kCancelDeferredStop};
        mappedNow = true;
    }
#else
    if (!st->io.rdMdp) { hwUnlock(); return false; }
#endif

    DpuMmioGuard mmio;
    if (!mmio.entered()) {
#ifndef SHENG_DPU9_HOST_TEST
        if (mappedNow && !st->started && !st->stopPendingClear && !st->stopNeedsDetach &&
            st->stopWaiters == 0u && st->io.cookie == &gKernelMmio) {
            gKernelMmio.unmapAll();
            st->io = {};
        }
#endif
        hwUnlock();
        return false;
    }

    st->topo = candTopo;
    // Bump lifecycle epoch and cancel any deferred stop continuation from a retiring activation.
    ++st->lifecycleEpoch;
    const bool hadDeferredStop = st->deferredStopScheduled || st->deferredStopEpoch != 0u;
    st->deferredStopScheduled = false;
    st->deferredStopEpoch = 0u;
    st->deferredStopGatedAttempts = 0u;
    __atomic_store_n(&gDeferredStopEpochAtom, 0u, __ATOMIC_RELEASE);
    if (hadDeferredStop && st->io.cancelDeferredStop) {
        st->io.cancelDeferredStop(st->io.cookie);
    }

    // Configure global MDSS UBWC 4.0 decoder registers with readback verification
    // (mainline msm_mdss_6x_setup_ubwc: MDSS+0x144/0x150/0x154).
    const uint32_t decVer = st->io.rdMdss(st->io.cookie, kMdssUbwcDecHwVer);
    const uint32_t fdtHbb = st->io.fdtHbb ? st->io.fdtHbb(st->io.cookie) : 0u;
    const uint32_t hbb = (fdtHbb >= 14u && fdtHbb <= 16u) ? fdtHbb : sm8550_dpu9::kUbwcDefaultHbb;
    st->ubwc = {sm8550_dpu9::kUbwcVersion, hbb, sm8550_dpu9::kUbwcDefaultSwizzle,
                1u, 1u, sm8550_dpu9::kUbwcMinAccLength};
    st->ubwcErrors.reset();
    st->ubwcReady = false;
    if (!resumingUndetached) {
        st->ubwcPipeMask = 0u;
        st->cscPipeMask = 0u;
        st->cpPipeMask = 0u;
        st->initedPipeMask = 0x3u; // VIG0 + VIG1 are pre-initialized by UEFI
    } else {
        // Hardware pipes were never detached during a gated stop: preserve live format/UBWC/CSC/CP
        // masks so the first subsequent present or cleanup explicitly resets stale hardware blocks.
        st->initedPipeMask |= 0x3u;
    }
    st->usedPipeMask |= 0x3u; // UEFI boot scans on VIG0 + VIG1. Preserve unconfirmed routes across restart.
    st->lmBlendInited = false;
    st->hasAppliedBg = false;
    st->appliedBg = 0u;
    st->ubwcMetaErrors = 0u;
    st->ubwcDecVer = decVer;
    st->ubwcMdss144 = st->io.rdMdss(st->io.cookie, kMdssUbwcStaticReg);
    st->ubwcCtrl2 = st->io.rdMdss(st->io.cookie, kMdssUbwcCtrl2Reg);
    st->ubwcPred = st->io.rdMdss(st->io.cookie, kMdssUbwcPredModeReg);

    if ((decVer >> 24) == 0x40u) {
        const uint32_t bootRegs[3] = {st->ubwcMdss144, st->ubwcCtrl2, st->ubwcPred};
        const uint32_t targetRegs[3] = {
            encodeMainlineMdssUbwcStatic(st->ubwc.swizzle, hbb, true, true),
            mainlineUbwcCtrl2Tag(decVer),
            1u,
        };
        if (bootRegs[0] == targetRegs[0] && bootRegs[1] == targetRegs[1] && bootRegs[2] == targetRegs[2]) {
            st->ubwcReady = true;
        } else {
            st->io.wrMdss(st->io.cookie, kMdssUbwcStaticReg, targetRegs[0]);
            st->io.wrMdss(st->io.cookie, kMdssUbwcCtrl2Reg, targetRegs[1]);
            st->io.wrMdss(st->io.cookie, kMdssUbwcPredModeReg, targetRegs[2]);
            st->io.barrier(st->io.cookie);
            const uint32_t rb0 = st->io.rdMdss(st->io.cookie, kMdssUbwcStaticReg);
            const uint32_t rb1 = st->io.rdMdss(st->io.cookie, kMdssUbwcCtrl2Reg);
            const uint32_t rb2 = st->io.rdMdss(st->io.cookie, kMdssUbwcPredModeReg);
            if (rb0 == targetRegs[0] && rb1 == targetRegs[1] && rb2 == targetRegs[2]) {
                st->ubwcMdss144 = rb0;
                st->ubwcCtrl2 = rb1;
                st->ubwcPred = rb2;
                st->ubwcReady = true;
            } else {
                st->io.wrMdss(st->io.cookie, kMdssUbwcStaticReg, bootRegs[0]);
                st->io.wrMdss(st->io.cookie, kMdssUbwcCtrl2Reg, bootRegs[1]);
                st->io.wrMdss(st->io.cookie, kMdssUbwcPredModeReg, bootRegs[2]);
                st->io.barrier(st->io.cookie);
            }
        }
    }

    const uint32_t vig0 = sm8550_dpu9::vigBase(0u);
    const uint32_t lm0 = sm8550_dpu9::lmBase(0u);
    const uint32_t ctl0 = sm8550_dpu9::ctlBase(0u);
    const uint32_t lm0Op = st->io.rdMdp(st->io.cookie, lm0 + sm8550_dpu9::kLmOpMode);
    const uint32_t lm1Op = st->io.rdMdp(st->io.cookie, sm8550_dpu9::lmBase(1u) + sm8550_dpu9::kLmOpMode);
    st->bootLm0Op = lm0Op;
    st->bootLm1Op = lm1Op;
    st->bootLm0B3Op = st->io.rdMdp(st->io.cookie, lm0 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset);
    st->bootLm0B3Const = st->io.rdMdp(st->io.cookie, lm0 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendConstAlphaOff);
    st->bootCtl0L0 = st->io.rdMdp(st->io.cookie, ctl0 + sm8550_dpu9::kCtlLayer0);
    st->bootCtl0L1 = st->io.rdMdp(st->io.cookie, ctl0 + sm8550_dpu9::kCtlLayer0 + 4u);
    // Only the first start sees UEFI geometry. Detach leaves the last layer's X in VIG1.
    const bool lm1Split = (lm1Op & (1u << 31)) != 0u;
    if (!st->bootSrcSplitKnown) {
        const uint32_t vig1 = sm8550_dpu9::vigBase(1u);
        st->bootVig1OutXy = st->io.rdMdp(st->io.cookie, vig1 + sm8550_dpu9::kSsppOutXy) & 0xffffu;
        st->bootSrcSplit = st->topo.mixers >= 2u && (st->bootVig1OutXy == st->topo.sliceWidth() || lm1Split);
        st->bootSrcSplitKnown = true;
    }
    if (!resumingUndetached) {
        st->srcSplit = st->topo.mixers >= 2u && (st->bootSrcSplit || lm1Split);
    }

    // Read the current VIG0 state for diagnostics and QoS only.
    const uint32_t liveFmt = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppSrcFormat) & ~(3u << 30);
    const uint32_t liveOp  = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppSrcOpMode);
    st->bootVig0Fmt = liveFmt;
    st->bootVig0Op = liveOp;

    st->vig0Qos.fetchCfg   = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppFetchConfig) & ~(7u << 18);
    st->vig0Qos.dangerLut  = st->io.rdMdp(st->io.cookie, vig0 + kSsppDangerLut);
    st->vig0Qos.safeLut    = st->io.rdMdp(st->io.cookie, vig0 + kSsppSafeLut);
    st->vig0Qos.qosCtrl    = st->io.rdMdp(st->io.cookie, vig0 + kSsppQosCtrl);
    st->vig0Qos.creq0      = st->io.rdMdp(st->io.cookie, vig0 + kSsppCreqLut0);
    st->vig0Qos.creq1      = st->io.rdMdp(st->io.cookie, vig0 + kSsppCreqLut1);
    st->vig0Qos.cdpCntl    = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppCdpCntl);
    st->vig0Qos.clkCtrl    = st->io.rdMdp(st->io.cookie, vig0 + kSsppClkCtrl);
    st->vig0Qos.opModeBase = liveOp & ~(kMdpOpBwcEn | kMdpOpFlipLr | kMdpOpFlipUd | kMdpOpSolidFill | kMdpOpPeOverride);
    for (unsigned v = 0; v < sm8550_dpu9::kVigCount; ++v) {
        st->qseedOpSaved[v] = st->io.rdMdp(st->io.cookie, sm8550_dpu9::vigBase(v) + sm8550_dpu9::kSsppQseed4OpMode);
    }

    // Preserve any unlatched stop/blank/present protection across restart: if hardware has
    // now latched the prior mask, retire/promote it; otherwise keep pendingFlushMask and
    // slot protection intact so present/poll cannot drop protection on a still-scanning buffer.
    st->refreshHz = refreshModeForHz(hz) ? hz : kShengDefaultHz;
    st->started = true;
    st->hasLayout = false;
    if (st->stopNeedsDetach) {
        // Prior stop could not detach mixers while DISP_CC clocks were gated; starting resumes
        // ownership while preserving any live scanout-busy keys until replaced by present/blank.
        st->stopNeedsDetach = false;
        st->stopPendingClear = false;
    }
    if (st->stopPendingClear || st->pendingFlushMask || st->blankPendingClear || st->dma45DetachPending) {
        if (st->io.rdMdp && flushLatched(*st)) {
            completeLatchedCommitLocked(*st, wake);
        }
    } else {
        st->pendingLayers = Dpu9State::kNoPresent;
    }
    st->blanked = st->blankPendingClear || st->stopPendingClear;
    syncUbwcDiag();
    mmio.release();
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return true;
}

// Both the timer and a late framebuffer poll can advance a stopped display.
// Hold hwLock and the audited MMIO pin through the old flush and detach.
static bool pollDeferredDetachLocked(Dpu9State &st, bool &wake) {
    if (!st.stopNeedsDetach) return flushLatched(st);
    if (!st.io.rdMdp || !st.io.wrMdp) return false;
    if (st.pendingFlushMask || st.dma45DetachPending) {
        if (!flushLatched(st)) return false;
        st.stopPendingClear = false;
        completeLatchedCommitLocked(st, wake);
    }
    const sm8550_dpu9::rm::Plan empty{};
    uint32_t extraFlush = 0u;
    cleanupRemovedPipes(st, 0u, 0u, dpUsesDma45(), extraFlush);
    programCtl0Mixers(st, empty, true, 0u, extraFlush);
    st.latchRetryMs = kDeferredStopLatchRetryMs;
    st.lastPlan = empty;
    st.hasLayout = false;
    st.blanked = true;
    st.blankPendingClear = true;
    st.stopPendingClear = true;
    st.stopNeedsDetach = false;
    st.pendingLayers = Dpu9State::kNoPresent;
    st.ubwcPipeMask = 0u;
    st.cscPipeMask = 0u;
    st.cpPipeMask = 0u;
    st.initedPipeMask = 0u;
    return flushLatched(st);
}

static bool dpu9RunDeferredStop(Dpu9State *st, uint64_t expectedEpoch) {
    if (!st || !gDpu9HwLock || expectedEpoch == 0u) return false;
    bool wake = false;
    bool reschedule = false;
    uint32_t retryMs = kDeferredStopLatchRetryMs;
    hwLock();
    if (st->deferredStopEpoch == expectedEpoch) {
        st->deferredStopScheduled = false;
    }
    // Exit cleanly if a successor lifecycle took over or cleanup already completed.
    if (st->started || st->lifecycleEpoch != expectedEpoch ||
        (!st->stopPendingClear && !st->stopNeedsDetach)) {
        hwUnlock();
        return true;
    }
    if (!st->io.rdMdp || !st->io.wrMdp) {
        hwUnlock();
        return false;
    }
    const uint32_t kick = __atomic_load_n(&gDeferredStopKickSeq, __ATOMIC_ACQUIRE);
    if (kick != st->lastStopKick) {
        st->lastStopKick = kick;
        st->latchRetryMs = kDeferredStopLatchRetryMs;
        st->deferredStopGatedAttempts = 0u;
    }
    DpuMmioGuard mmio;
    if (!mmio.deferredStopReady()) {
        reschedule = true;
        st->latchRetryMs = kDeferredStopLatchRetryMs;
        if (st->deferredStopGatedAttempts < 7u) ++st->deferredStopGatedAttempts;
        retryMs = st->deferredStopGatedAttempts <= 2u ? kDeferredStopGatedRetryMs :
                  (st->deferredStopGatedAttempts <= 6u ? kDeferredStopGatedMidMs : kDeferredStopGatedMaxMs);
    } else {
        st->deferredStopGatedAttempts = 0u;
        if (pollDeferredDetachLocked(*st, wake)) {
            retireClearedSlotsLocked(*st, wake);
            ++st->latches;
            syncUbwcDiag();
        } else {
            reschedule = true;
            retryMs = st->latchRetryMs;
            st->latchRetryMs = retryMs < kDeferredStopGatedMaxMs / 2u ? retryMs * 2u : kDeferredStopGatedMaxMs;
        }
    }
    mmio.release();
#ifndef SHENG_DPU9_HOST_TEST
    if (!st->started && !st->stopPendingClear && !st->stopNeedsDetach &&
        st->stopWaiters == 0u && st->io.cookie == &gKernelMmio) {
        gKernelMmio.unmapAll();
        st->io = {};
    }
#endif
    if (reschedule && !st->deferredStopScheduled) {
        st->deferredStopScheduled = true;
        st->deferredStopEpoch = expectedEpoch;
        __atomic_store_n(&gDeferredStopEpochAtom, expectedEpoch, __ATOMIC_RELEASE);
        if (st->io.scheduleDeferredStop) {
            st->io.scheduleDeferredStop(st->io.cookie, expectedEpoch, retryMs);
            // Don't let a delayed self-enqueue supersede a concurrent wake.
            if (__atomic_load_n(&gDeferredStopKickSeq, __ATOMIC_ACQUIRE) != kick)
                st->io.scheduleDeferredStop(st->io.cookie, expectedEpoch, 0u);
        }
    }
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return !reschedule;
}

static void dpu9Stop(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return;
    bool wake = false;
    hwLock();
    const uint64_t myEpoch = ++st->lifecycleEpoch;
    ++st->stopWaiters;
    const bool wasStarted = st->started;
    st->started = false;
    st->pendingLatchAcks = 0u; // Cancel the retiring activation's presentation acknowledgments.

    // Linear desktop, cursor and video fetches need no GPU writer exclusion.
    // Only detached routing with no outstanding flush proves the hardware is idle.
    bool stoppedReading = !st->usedPipeMask && !st->usedMrMask && !st->hasLayout &&
                          !st->pendingFlushMask && !st->dma45DetachPending && !st->stopNeedsDetach &&
                          (!wasStarted || st->blanked) && !st->blankPendingClear && !st->stopPendingClear;
    bool epochOk = true;
    bool mmioBlocked = false;
    if (!stoppedReading && st->io.wrMdp && st->io.rdMdp) {
        const uint64_t startAbs = st->io.nowAbs ? st->io.nowAbs(st->io.cookie) : 0u;
        const uint64_t budgetAbs = stopBudgetAbs(*st, kStopFlushTimeoutNs);
        // Phase 1: if an earlier present is still unlatched, wait within the unified 50 ms
        // monotonic deadline (outside hwLock during sleeps) so its SSPP flush bits can latch
        // before detaching mixers.
        if ((st->pendingFlushMask || st->dma45DetachPending) && !st->blankPendingClear &&
            (!st->stopPendingClear || st->stopNeedsDetach)) {
            bool latched = false;
            epochOk = waitForFlushLatchedUnlocked(*st, myEpoch, startAbs, budgetAbs, latched, &mmioBlocked);
            if (epochOk && latched) {
                st->stopPendingClear = false;
                completeLatchedCommitLocked(*st, wake);
            }
        }
        // Phase 2: detach mixers; programCtl0Mixers ORs CTL | LM0 | LM1 into pendingFlushMask so any
        // residual unlatched SSPP bits remain tracked until hardware clears them all.
        if (epochOk && !mmioBlocked) {
            if (!st->blanked || st->stopNeedsDetach ||
                (!st->blankPendingClear && (st->usedPipeMask || st->usedMrMask || st->hasLayout))) {
                DpuMmioGuard mmio;
                if (mmio.entered()) {
                    const sm8550_dpu9::rm::Plan empty{};
                    uint32_t extraFlush = 0u;
                    cleanupRemovedPipes(*st, 0u, 0u, dpUsesDma45(), extraFlush);
                    programCtl0Mixers(*st, empty, true, 0u, extraFlush);
                    st->lastPlan = empty;
                    st->hasLayout = false;
                    st->blanked = true;
                    st->blankPendingClear = true;
                    st->stopPendingClear = true;
                    st->stopNeedsDetach = false;
                    st->pendingLayers = Dpu9State::kNoPresent;
                } else {
                    mmioBlocked = true;
                }
            } else if (st->pendingFlushMask != 0u) {
                st->stopPendingClear = true;
                st->blankPendingClear = true;
            }
            if (!mmioBlocked) {
                bool latched = false;
                epochOk = waitForFlushLatchedUnlocked(*st, myEpoch, startAbs, budgetAbs, latched, &mmioBlocked);
                if (epochOk && latched) {
                    stoppedReading = true;
                }
            }
        }
    }

    if (epochOk) {
        st->hasLayout = false;
        st->ubwcReady = false;
        st->lmBlendInited = false;
        st->hasAppliedBg = false;
        if (stoppedReading) {
            st->ubwcPipeMask = 0u;
            st->cscPipeMask = 0u;
            st->cpPipeMask = 0u;
            st->initedPipeMask = 0u;
            const bool hadDeferred = st->deferredStopScheduled || st->deferredStopEpoch != 0u;
            retireClearedSlotsLocked(*st, wake);
            if (hadDeferred && st->io.cancelDeferredStop) {
                st->io.cancelDeferredStop(st->io.cookie);
            }
        } else {
            st->stopPendingClear = true;
            if (!st->blanked) {
                // Mixers were not detached while DISP_CC clocks were gated; defer cleanup & detach.
                st->stopNeedsDetach = true;
            } else {
                st->ubwcPipeMask = 0u;
                st->cscPipeMask = 0u;
                st->cpPipeMask = 0u;
                st->initedPipeMask = 0u;
                st->blankPendingClear = true;
            }
            // Arm provider-owned deferred continuation under hwLock() so newer epochs
            // strictly overwrite older schedules without a post-unlock reordering window.
            st->deferredStopScheduled = true;
            st->deferredStopEpoch = myEpoch;
            st->lastStopKick = __atomic_load_n(&gDeferredStopKickSeq, __ATOMIC_ACQUIRE);
            st->latchRetryMs = kDeferredStopLatchRetryMs;
            st->deferredStopGatedAttempts = 0u;
            __atomic_store_n(&gDeferredStopEpochAtom, myEpoch, __ATOMIC_RELEASE);
            if (st->io.scheduleDeferredStop) {
                st->io.scheduleDeferredStop(st->io.cookie, myEpoch,
                                            mmioBlocked ? kDeferredStopGatedRetryMs : kDeferredStopLatchRetryMs);
            }
        }
        syncUbwcDiag();
    }

    if (st->stopWaiters) --st->stopWaiters;
#ifndef SHENG_DPU9_HOST_TEST
    if (!st->started && !st->stopPendingClear && !st->stopNeedsDetach && st->stopWaiters == 0u && st->io.cookie == &gKernelMmio) {
        gKernelMmio.unmapAll();
        st->io = {};
    }
#endif
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
}

static bool dpu9CanScanout(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st) return false;
    hwLock();
    sm8550_dpu9::rm::Plan plan{};
    const bool ok = validateAndPlan(*st, layers, layerCount, PlanMode::Query, plan);
    hwUnlock();
    return ok;
}

static bool dpu9PresentWithBackground(void *ctx, const native_dpu::LayerDesc *layers,
                                      uint32_t layerCount, uint32_t backgroundArgb,
                                      bool fastFlip, uint64_t *outLatchHint) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || layerCount > native_dpu::kMaxLayers || (layerCount && !layers)) return false;
    bool wake = false;
    hwLock();
    if (!st->started) { hwUnlock(); return false; }

    DpuMmioGuard mmio;
    if (!mmio.entered()) { hwUnlock(); return false; }

    // Never overwrite an unlatched staged or blank flush: if hardware has already latched it,
    // promote/retire it first; if CTL_FLUSH is still pending, refuse the new commit so the
    // previously staged buffer stays protected until hardware latches.
    if (st->pendingFlushMask || st->dma45DetachPending) {
        if (!flushLatched(*st)) {
            mmio.release();
            hwUnlock();
            return false;
        }
        completeLatchedCommitLocked(*st, wake);
    }

    const native_dpu::FetchLayout fl = native_dpu::FetchLayout::fromLayers(layers, layerCount, backgroundArgb);
    const bool dpActive = dpUsesDma45();
    const bool mayReuse = fastFlip && st->hasLayout && !st->blanked &&
                          !(st->lastPlan.usesDma45 && dpActive);
    const bool reusePlan = mayReuse && fl.matches(st->lastLayout);

    sm8550_dpu9::rm::Plan plan{};
    // Layout equality says nothing about the new mapping's length.
    if (!validateAndPlan(*st, layers, layerCount, reusePlan ? PlanMode::Reuse : PlanMode::Submit, plan)) {
        mmio.release();
        hwUnlock();
        if (wake) notifyGpuScanoutReleased();
        return false;
    }

    uint32_t videoMoves = 0, videoCrops = 0;
    CursorMotion move{};
#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
    if (mayReuse && !reusePlan) {
        move = cursorPositionUpdate(*st, layers, fl, plan);
#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR) && defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
        if (!move.valid()) videoMoves = videoPositionUpdate(*st, layers, fl, plan, videoCrops);
#endif
    }
#endif
    initLmBlendStages(*st);

    // Collect active surface keys for armed scanout-busy tracking.
    // Matches caihong PadDpuScanout.inc:3053-3056 (v404): ONLY block GPU writes on scaled layers
    // or UBWC companion descriptors (first != anchorPa); never block WindowServer's in-place '&BGA'
    // desktop or unscaled linear cursor layers, which would stall WindowServer up to 250 ms -> kIOReturnTimeout.
    native_dpu::SurfaceKey keys[native_dpu::kMaxLayers]{};
    uint32_t keyCount = 0u;
    unsigned activeLayers = 0u;
    bool nextVideo = false;
    bool anyUbwc = false;
    for (unsigned l = 0; l < layerCount && l < native_dpu::kMaxLayers; ++l) {
        if (!layers || !layers[l].active) continue;
#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
        st->lastSurface[l] = layers[l].surface;
        st->lastMrEligible[l] = layers[l].mrEligible;
#endif
        ++activeLayers;
        if (layers[l].video.enabled()) nextVideo = true;
        if (layers[l].ubwc.active) anyUbwc = true;
        const bool hasCompanion = layers[l].surface.anchorPa != 0u && layers[l].surface.first != 0u &&
                                  layers[l].surface.first != layers[l].surface.anchorPa;
        if (!layers[l].video.enabled() && (layers[l].geom.scaled() || hasCompanion)) {
            if (layers[l].surface.first || layers[l].surface.anchorPa) {
                keys[keyCount++] = layers[l].surface;
            }
        }
    }
    // Publish armed surface keys BEFORE writing CTL_FLUSH so concurrent GPU producers observe
    // the new buffer as busy before hardware can latch or read it.
    if (st->busy.arm(keys, keyCount)) wake = true;
    st->blankPendingClear = false;
    st->io.barrier(st->io.cookie);

    if (reusePlan || move.valid() || videoMoves) {
        // A position-only update touches just the cursor DMA. If the desktop
        // rotated too, arm both slices and the cursor in the same CTL flush.
        // Keep sampling UBWC errors even on pipes whose addresses did not change.
#if defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
        const bool sameFetch = !plan.usesMr && !st->usedMrMask && !plan.mrPipeMask &&
            !(plan.pipeMask & kDma45PipeMask) && plan.pipeMask == st->usedPipeMask &&
            !(plan.pipeMask & ~st->initedPipeMask) && st->hasAppliedBg && st->lmBlendInited;
#else
        constexpr bool sameFetch = false;
#endif
        uint32_t flushMask = 0u;
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.rect != 0u) continue;
            // Allow a moving movie and freshly decoded pixels in the same
            // commit. All video and desktop addresses precede the shared flush.
            const bool addressFlip = reusePlan || videoMoves || (move.desktopFlip && a.layer == 0u);
            const bool recrop = (videoCrops & (1u << a.layer)) != 0;
            if (recrop && layers[a.layer].video.enabled()) {
                programPipeRec0(*st, a, layers[a.layer], false, true);
                flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
                continue;
            }
            if (addressFlip) {
                const bool pipeHasMr = (plan.mrPipeMask & (1u << a.pipe)) != 0u;
                programPipeAddresses(*st, a, layers[a.layer], pipeHasMr, sameFetch);
            }
            if (move.layer == a.layer || (videoMoves & (1u << a.layer))) {
                if (move.splitCrop || recrop) programCursorCrop(*st, a, layers[a.layer].geom);
                programRec0Position(*st, a);
            }
            if (layers[a.layer].ubwc.active) {
                observeAndClearPipeUbwcErrors(*st, a.pipe, true);
            }
            if (addressFlip || move.layer == a.layer) flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
        for (unsigned i = 0; reusePlan && i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.rect != 1u) continue;
            programPipeAddresses(*st, a, layers[a.layer], true);
            flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
        const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
        st->io.barrier(st->io.cookie);
        st->io.wrMdp(st->io.cookie, ctl + sm8550_dpu9::kCtlFlush, flushMask);
        st->io.barrier(st->io.cookie);
        st->pendingFlushMask = flushMask;
        armVideoLocked(*st, nextVideo);
        ++st->fastFlips;
    } else {
        uint32_t extraFlush = 0u;
        cleanupRemovedPipes(*st, plan.pipeMask, plan.mrPipeMask, dpActive, extraFlush);

        // Pass 1: program all REC0 items (VIG + DMA) so YSTRIDE0[15:0] is finalized first.
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.rect != 0u) continue;
            const bool pipeHasMr = (plan.mrPipeMask & (1u << a.pipe)) != 0u;
            programPipeRec0(*st, a, layers[a.layer], pipeHasMr);
        }
        // Pass 2: program all SmartDMA v2.5 REC1 items (updates YSTRIDE0[31:16] + REC1_* + MULTIRECT_OP).
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.rect != 1u) continue;
            programPipeRec1(*st, a, layers[a.layer]);
        }

        programCtl0Mixers(*st, plan, plan.count == 0u, backgroundArgb, extraFlush, nextVideo);
        // A pipe removed by this present still belongs to CTL_0 until routing latches.
        st->usedPipeMask = plan.pipeMask | (st->usedPipeMask & kDma45PipeMask);
        st->usedMrMask = plan.mrPipeMask;
        ++st->fullPrograms;
    }
    if (!reusePlan) {
        st->lastPlan = plan;
        st->lastLayout = fl;
        st->hasLayout = (plan.count != 0u);
    }

    if (anyUbwc) ++st->ubwcFlips;
    st->blanked = false;
    ++st->presents;
    const unsigned motionKind = reusePlan ? 0u :
                                videoMoves ? 6u :
                                move.desktopFlip ? 2u :
                                move.valid() ? 1u : 3u;
    __atomic_fetch_add(&native_dpu9_motion_stats[motionKind], 1u, __ATOMIC_RELAXED);
    if (move.splitCrop || videoCrops)
        __atomic_fetch_add(&native_dpu9_motion_stats[4], 1u, __ATOMIC_RELAXED);
    if (motionKind == 3u && fastFlip) __atomic_fetch_add(&native_dpu9_motion_stats[5], 1u, __ATOMIC_RELAXED);
    st->pendingLayers = activeLayers;
    ++st->pendingLatchAcks;
    __atomic_fetch_add(&native_dpu9_layer_stats[0][activeLayers], 1u, __ATOMIC_RELAXED);
    if (outLatchHint && st->io.nowAbs) *outLatchHint = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    mmio.release();
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return true;
}

static bool dpu9Present(void *ctx, const native_dpu::LayerDesc *layers,
                        uint32_t layerCount, bool fastFlip, uint64_t *outLatchHint) {
    return dpu9PresentWithBackground(ctx, layers, layerCount, 0u, fastFlip, outLatchHint);
}

static bool dpu9Blank(void *ctx, bool blankOn) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    bool wake = false;
    hwLock();
    if (!st->started) { hwUnlock(); return false; }
    if (blankOn) {
        // Idempotent repeat blank: confirm latch if already blanked without dropping protection early.
        if (st->blanked) {
            if (!st->pendingLatchAcks) ++st->pendingLatchAcks;
            if (st->blankPendingClear || st->stopPendingClear) {
                DpuMmioGuard mmio;
                if (mmio.entered() && flushLatched(*st)) {
                    retireClearedSlotsLocked(*st, wake);
                }
            }
            syncUbwcDiag();
            hwUnlock();
            if (wake) notifyGpuScanoutReleased();
            return true;
        }
        DpuMmioGuard mmio;
        if (!mmio.entered()) {
            hwUnlock();
            return false;
        }
        // Never overwrite an unlatched prior present's SSPP flush mask.
        if (st->pendingFlushMask || st->dma45DetachPending) {
            if (!flushLatched(*st)) {
                mmio.release();
                hwUnlock();
                return false;
            }
            completeLatchedCommitLocked(*st, wake);
        }
        st->pendingLayers = Dpu9State::kNoPresent;
        const sm8550_dpu9::rm::Plan empty{};
        uint32_t extraFlush = 0u;
        cleanupRemovedPipes(*st, 0u, 0u, dpUsesDma45(), extraFlush);
        programCtl0Mixers(*st, empty, true, 0u, extraFlush);
        st->lastPlan = empty;
        st->hasLayout = false;
        st->blanked = true;
        st->blankPendingClear = true;
        ++st->pendingLatchAcks;
        // Only clear scanout protection after CTL_FLUSH confirms hardware has detached mixers.
        if (flushLatched(*st)) {
            retireClearedSlotsLocked(*st, wake);
        }
        mmio.release();
    } else {
        st->blanked = false;
        st->hasLayout = false; // force full re-program on next present
    }
    syncUbwcDiag();
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return true;
}

static bool dpu9PollLatched(void *ctx, uint64_t *outConfirmAbs) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    bool wake = false;
    hwLock();
    if (!st->started && !st->stopPendingClear) { hwUnlock(); return false; }
    const bool acknowledge = st->pendingLatchAcks || st->stopPendingClear;
    if (!acknowledge && !st->pendingFlushMask && !st->dma45DetachPending && !st->stopNeedsDetach) {
        hwUnlock();
        return false;
    }
    DpuMmioGuard mmio;
    const bool latched = st->started
        ? mmio.entered() && flushLatched(*st)
        : mmio.deferredStopReady() && pollDeferredDetachLocked(*st, wake);
    if (!latched) {
        mmio.release();
        hwUnlock();
        if (wake) notifyGpuScanoutReleased();
        return false;
    }
    const bool hadDeferred = st->deferredStopScheduled || st->deferredStopEpoch != 0u;
    completeLatchedCommitLocked(*st, wake);
    if (hadDeferred && !st->deferredStopScheduled && !st->stopPendingClear && !st->stopNeedsDetach &&
        st->io.cancelDeferredStop) {
        st->io.cancelDeferredStop(st->io.cookie);
    }
    if (acknowledge) {
        if (st->pendingLatchAcks) --st->pendingLatchAcks;
        ++st->latches;
        if (outConfirmAbs && st->io.nowAbs) *outConfirmAbs = st->io.nowAbs(st->io.cookie);
    }
    syncUbwcDiag();
    mmio.release();
#ifndef SHENG_DPU9_HOST_TEST
    if (!st->started && !st->stopPendingClear && !st->stopNeedsDetach && st->stopWaiters == 0u && st->io.cookie == &gKernelMmio) {
        gKernelMmio.unmapAll();
        st->io = {};
    }
#endif
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return acknowledge;
}

static uint64_t dpu9FrameCounters(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return 0u;
    hwLock();
    uint64_t fc = 0u;
    if (st->started && !st->blanked && st->io.rdMdp) {
        DpuMmioGuard mmio;
        if (mmio.entered()) fc = readFramePairLocked(*st);
    }
    hwUnlock();
    return fc;
}

static uint32_t dpu9FrameCounter(void *ctx) {
    const uint64_t pair = dpu9FrameCounters(ctx);
    const uint32_t a = uint32_t(pair), b = uint32_t(pair >> 32);
    return int32_t(b - a) >= 0 ? a : b;
}

static void dpu9ReserveScanout(void *ctx, const native_dpu::SurfaceKey *keys, uint32_t count) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return;
    hwLock();
    const bool wake = st->busy.setPreparing(keys, count);
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
}

static bool dpu9ScanoutBusy(void *ctx, uint64_t surfaceKey) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st && st->busy.isBusy(surfaceKey);
}

// Invoked BY native_dpu_scanout_released() (via ops->scanoutReleased), which then
// wakes the Adreno waiters itself. Calling native_dpu_scanout_released() here
// would recurse back into this hook and overflow the kernel stack on first latch.
static void dpu9ScanoutReleased(void *ctx) {
    (void)ctx;
}

static uint32_t dpu9ActiveScanoutKeys(void *ctx, native_dpu::SurfaceKey *outKeys, uint32_t maxKeys) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return 0u;
    hwLock();
    const uint32_t n = st->busy.copyActive(outKeys, maxKeys);
    hwUnlock();
    return n;
}

static void refreshSpin() {
#if defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#endif
}

static uint64_t refreshBudgetAbs(const Dpu9State &st, uint64_t ns) {
    return st.io.nsToAbs ? st.io.nsToAbs(st.io.cookie, ns) : ns;
}

static bool refreshElapsed(const Dpu9State &st, uint64_t start, uint64_t budgetNs) {
    if (!st.io.nowAbs) return false;
    const uint64_t now = st.io.nowAbs(st.io.cookie);
    const uint64_t budget = refreshBudgetAbs(st, budgetNs);
    return now >= start && (now - start) >= budget;
}

static bool refreshWaitLineLocked(const Dpu9State &st) {
    const uint64_t start = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : 0u;
    for (unsigned spins = 0u; spins < 20000000u; ++spins) {
        const uint32_t line = st.io.rdMdp(st.io.cookie, sm8550_dpu9::kIntf1Base + kIntfLineCount);
        if (line >= kRefreshFirstLine && line <= kRefreshLastLine) return true;
        if (refreshElapsed(st, start, 50000000ull)) return false;
        refreshSpin();
    }
    return false;
}

static bool refreshWaitFrameEdgeLocked(const Dpu9State &st, uint64_t startFrame) {
    const uint64_t start = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : 0u;
    for (unsigned spins = 0u; spins < 20000000u; ++spins) {
        const uint64_t pair = readFramePairLocked(st);
        if (pair && pair != startFrame) return true;
        if (refreshElapsed(st, start, 50000000ull)) return false;
        refreshSpin();
    }
    return false;
}

static bool refreshDelayLocked(const Dpu9State &st, uint64_t ns) {
    if (!st.io.nowAbs) return true;
    const uint64_t start = st.io.nowAbs(st.io.cookie);
    for (unsigned spins = 0u; spins < 20000000u; ++spins) {
        if (refreshElapsed(st, start, ns)) return true;
        refreshSpin();
    }
    return false;
}

static bool refreshWaitFlushClearLocked(const Dpu9State &st, uint32_t ctl, uint64_t budgetNs) {
    const uint64_t start = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : 0u;
    for (unsigned spins = 0u; spins < 20000000u; ++spins) {
        if (!(st.io.rdMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush) & kCtlFlushIntfSummary)) return true;
        if (refreshElapsed(st, start, budgetNs)) return false;
        refreshSpin();
    }
    return false;
}

// Video-mode refresh switch: the NT36532E modes share one compressed link clock, so
// programming a new rate means changing the compressed htotal/vtotal in both DSI links
// and the matching DPU INTF timing words. Staged in the first half of the active frame
// and latched by CTL_INTF_FLUSH + CTL_FLUSH. The panel B2/B3 post command is sent by
// dpu9SetRefreshRate right after this kickoff, while DSI timing DB is still enabled;
// dpu9FinishRefreshLocked then waits for the latch and disables TIMING_DB_MODE.
struct RefreshLatch {
    bool pending;
    uint64_t frame0;
    uint32_t ctl;
    unsigned links;
    bool preCalled;
    int preRc;
};
static uint32_t dpu9SwitchRefreshLocked(Dpu9State &st, const RefreshMode &target, uint32_t oldHz,
                                        bool frcGroupChanged, RefreshLatch &latch) {
    latch = {};
    if (!st.io.rdMdp || !st.io.wrMdp || !st.io.rdDsi || !st.io.wrDsi) return 2u;
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    const bool dual = st.topo.mixers >= 2u;
    const unsigned links = dual ? 2u : 1u;

    // Wait for any previous CTL flush to latch.
    const uint64_t flushStart = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : 0u;
    for (unsigned spins = 0u; spins < 20000000u; ++spins) {
        if (st.io.rdMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush) == 0u) break;
        if (refreshElapsed(st, flushStart, 50000000ull)) return 4u;
        refreshSpin();
    }
    if (st.io.rdMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush) != 0u) return 4u;

    const uint32_t base1 = sm8550_dpu9::kIntf1Base;
    const uint32_t hsync = st.io.rdMdp(st.io.cookie, base1 + kIntfHsyncCtl);
    const uint32_t currentHtotal = hsync >> 16;
    const uint32_t period = st.io.rdMdp(st.io.cookie, base1 + kIntfVsyncPeriod);
    if (!currentHtotal || !period || period % currentHtotal) return 5u;
    const uint32_t currentVtotal = period / currentHtotal;
    if (!refreshModeForTiming(currentHtotal, currentVtotal)) return 5u;
    for (unsigned l = 0u; l < links; ++l) {
        const uint32_t total = st.io.rdDsi(st.io.cookie, l, kDsiTotal);
        if (((total & 0xffffu) + 1u) != currentHtotal || ((total >> 16) + 1u) != currentVtotal) return 5u;
    }
    if (dual) {
        const uint32_t h2 = st.io.rdMdp(st.io.cookie, sm8550_dpu9::kIntf2Base + kIntfHsyncCtl) >> 16;
        const uint32_t p2 = st.io.rdMdp(st.io.cookie, sm8550_dpu9::kIntf2Base + kIntfVsyncPeriod);
        if (h2 != currentHtotal || p2 != period) return 5u;
    }
    if (currentHtotal == target.htotal && currentVtotal == target.vtotal) return 0u;

    if (!refreshWaitLineLocked(st)) return 6u;
    uint64_t frame0 = readFramePairLocked(st);

    // Linux dpu_encoder_seamless_kickoff_pre(): wait for the active window,
    // send the optional 60 Hz pre command, then wait one vblank/active window
    // before arming the DSI/DPU timing update.
    if (frcGroupChanged && oldHz == 60u && target.hz != 120u) {
        latch.preCalled = true;
        latch.preRc = -5;
        if (&sheng_display_standby_panel_frc_pre) {
            latch.preRc = sheng_display_standby_panel_frc_pre(oldHz, target.hz);
        }
        if (!refreshWaitFrameEdgeLocked(st, frame0)) return 7u;
        if (!refreshWaitLineLocked(st)) return 6u;
        frame0 = readFramePairLocked(st);
    }

    uint32_t dsiActiveH[2]{}, dsiActiveV[2]{}, dsiTotal[2]{}, dsiActiveHsync[2]{}, dsiVsyncHpos[2]{}, dsiVsyncVpos[2]{};
    for (unsigned l = 0u; l < links; ++l) {
        dsiActiveH[l] = st.io.rdDsi(st.io.cookie, l, kDsiActiveH);
        dsiActiveV[l] = st.io.rdDsi(st.io.cookie, l, kDsiActiveV);
        dsiTotal[l] = st.io.rdDsi(st.io.cookie, l, kDsiTotal);
        dsiActiveHsync[l] = st.io.rdDsi(st.io.cookie, l, kDsiActiveHsync);
        dsiVsyncHpos[l] = st.io.rdDsi(st.io.cookie, l, kDsiVsyncHpos);
        dsiVsyncVpos[l] = st.io.rdDsi(st.io.cookie, l, kDsiVsyncVpos);
        if (((dsiTotal[l] & 0xffffu) + 1u) != currentHtotal || ((dsiTotal[l] >> 16) + 1u) != currentVtotal) {
            for (unsigned c = 0u; c < l; ++c) {
                st.io.wrDsi(st.io.cookie, c, kDsiTimingFlush, 0u);
                st.io.wrDsi(st.io.cookie, c, kDsiTimingDb, 0u);
            }
            return 5u;
        }
        st.io.wrDsi(st.io.cookie, l, kDsiTimingDb, 1u);
        if (st.io.barrier) st.io.barrier(st.io.cookie);
        st.io.wrDsi(st.io.cookie, l, kDsiActiveH, dsiActiveH[l]);
        st.io.wrDsi(st.io.cookie, l, kDsiActiveV, dsiActiveV[l]);
        st.io.wrDsi(st.io.cookie, l, kDsiTotal, ((target.vtotal - 1u) << 16) | (target.htotal - 1u));
        st.io.wrDsi(st.io.cookie, l, kDsiActiveHsync, dsiActiveHsync[l]);
        st.io.wrDsi(st.io.cookie, l, kDsiVsyncHpos, dsiVsyncHpos[l]);
        st.io.wrDsi(st.io.cookie, l, kDsiVsyncVpos, dsiVsyncVpos[l]);
        st.io.wrDsi(st.io.cookie, l, kDsiTimingFlush, 1u);
    }

    for (unsigned i = 0u; i < links; ++i) {
        const uint32_t base = i ? sm8550_dpu9::kIntf2Base : sm8550_dpu9::kIntf1Base;
        const uint32_t savedHsync = st.io.rdMdp(st.io.cookie, base + kIntfHsyncCtl);
        const uint32_t savedPeriod = st.io.rdMdp(st.io.cookie, base + kIntfVsyncPeriod);
        if ((savedHsync >> 16) != currentHtotal || savedPeriod != period) {
            for (unsigned l = 0u; l < links; ++l) {
                st.io.wrDsi(st.io.cookie, l, kDsiTimingFlush, 0u);
                st.io.wrDsi(st.io.cookie, l, kDsiTimingDb, 0u);
            }
            return 5u;
        }
    }
    const uint32_t vsyncPulse = kShengVsyncWidth * target.htotal;
    const uint32_t displayVStart = kShengVblankLines * target.htotal;
    const uint32_t displayVEnd = (kShengPanelHeight + kShengVblankLines) * target.htotal - 1u;
    const uint32_t progFetchStart = (target.vtotal - 1u) * target.htotal + 1u;
    for (unsigned i = 0u; i < links; ++i) {
        const uint32_t base = i ? sm8550_dpu9::kIntf2Base : sm8550_dpu9::kIntf1Base;
        const uint32_t savedHsync = st.io.rdMdp(st.io.cookie, base + kIntfHsyncCtl);
        st.io.wrMdp(st.io.cookie, base + kIntfHsyncCtl, (target.htotal << 16) | (savedHsync & 0xffffu));
        st.io.wrMdp(st.io.cookie, base + kIntfVsyncPeriod, target.vtotal * target.htotal);
        st.io.wrMdp(st.io.cookie, base + kIntfVsyncPulseWidth, vsyncPulse);
        st.io.wrMdp(st.io.cookie, base + kIntfDisplayVStart, displayVStart);
        st.io.wrMdp(st.io.cookie, base + kIntfDisplayVEnd, displayVEnd);
        st.io.wrMdp(st.io.cookie, base + kIntfProgFetchStart, progFetchStart);
    }
    if (st.io.barrier) st.io.barrier(st.io.cookie);
    st.io.wrMdp(st.io.cookie, ctl + kCtlIntfFlush, dual ? ((1u << 1) | (1u << 2)) : (1u << 1));
    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush, kCtlFlushIntfSummary);
    if (st.io.barrier) st.io.barrier(st.io.cookie);
    latch.pending = true;
    latch.frame0 = frame0;
    latch.ctl = ctl;
    latch.links = links;
    return 0u;
}

static uint32_t dpu9FinishRefreshLocked(Dpu9State &st, const RefreshLatch &latch) {
    if (!latch.pending) return 0u;
    bool ok = true;
    // Linux complete_seamless_mode() runs strictly after wait_flush(); wait for
    // the frame latch, apply the vendor 2 ms DFPS delay, then disable timing DB.
    if (!refreshWaitFrameEdgeLocked(st, latch.frame0)) ok = false;
    if (ok && !refreshWaitFlushClearLocked(st, latch.ctl, 50000000ull)) ok = false;
    if (ok && !refreshDelayLocked(st, 2000000ull)) ok = false;
    for (unsigned l = 0u; l < latch.links; ++l) {
        st.io.wrDsi(st.io.cookie, l, kDsiTimingDb, 0u);
    }
    if (st.io.barrier) st.io.barrier(st.io.cookie);
    if (!ok) return 7u;
    st.refreshLastPeriod = st.io.rdMdp(st.io.cookie, sm8550_dpu9::kIntf1Base + kIntfVsyncPeriod);
    st.refreshLastDsiTotal = st.io.rdDsi(st.io.cookie, 0u, kDsiTotal);
    return 0u;
}

static bool dpu9SetRefreshRate(void *ctx, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    hwLock();
    const RefreshMode *target = refreshModeForHz(hz);
    const bool allowed = st->started && target != nullptr;
    const uint32_t oldHz = st->refreshHz;
    hwUnlock();
    if (!allowed) {
        hwLock();
        ++st->refreshFailures;
        st->refreshLastErr = 1u;
        st->refreshLastHz = hz;
        native_dpu9_refresh_diag[0] = st->refreshSwitches + st->refreshFailures;
        native_dpu9_refresh_diag[1] = st->refreshSwitches;
        native_dpu9_refresh_diag[2] = st->refreshFailures;
        native_dpu9_refresh_diag[3] = st->refreshLastErr;
        native_dpu9_refresh_diag[4] = st->refreshLastHz;
        native_dpu9_refresh_diag[5] = st->refreshLastPeriod;
        native_dpu9_refresh_diag[6] = st->refreshLastDsiTotal;
        native_dpu9_refresh_diag[7] = st->refreshHz;
        native_dpu9_refresh_diag[8] = st->refreshFrcOk;
        native_dpu9_refresh_diag[9] = st->refreshFrcFail;
        native_dpu9_refresh_diag[10] = st->refreshFrcLastErr;
        hwUnlock();
        return false;
    }

    const bool switching = hz != oldHz;
    const bool frcGroupChanged = switching && refreshFrcGroup(oldHz) != refreshFrcGroup(hz);

    hwLock();
    bool ok = true;
    uint32_t err = 0u;
    RefreshLatch latch{};
    int postRc = 0;
    bool postCalled = false;
    {
        DpuMmioGuard mmio;
        if (switching) {
            if (!mmio.entered()) {
                err = 2u;
                ok = false;
            } else {
                err = dpu9SwitchRefreshLocked(*st, *target, oldHz, frcGroupChanged, latch);
                ok = (err == 0u);
            }
        }
        if (ok && frcGroupChanged) {
            postCalled = true;
            postRc = -5;
            if (&sheng_display_standby_panel_frc_post) {
                postRc = sheng_display_standby_panel_frc_post(hz);
            }
        }
        if (ok && latch.pending) {
            if (!mmio.entered()) {
                err = 2u;
                ok = false;
            } else {
                err = dpu9FinishRefreshLocked(*st, latch);
                ok = (err == 0u);
            }
        }
    }
    const bool currentMatchesOld = st->refreshHz == oldHz;
    if (ok) {
        if (switching && currentMatchesOld) ++st->refreshSwitches;
        st->refreshHz = hz;
    } else {
        ++st->refreshFailures;
    }
    st->refreshLastErr = ok ? 0u : (err ? err : 8u);
    st->refreshLastHz = hz;
    if (latch.preCalled) {
        if (latch.preRc == 0) ++st->refreshFrcOk;
        else {
            ++st->refreshFrcFail;
            st->refreshFrcLastErr = latch.preRc < 0 ? uint32_t(-latch.preRc) : uint32_t(latch.preRc);
        }
    }
    if (postCalled) {
        if (postRc == 0) ++st->refreshFrcOk;
        else {
            ++st->refreshFrcFail;
            st->refreshFrcLastErr = postRc < 0 ? uint32_t(-postRc) : uint32_t(postRc);
        }
    }
    native_dpu9_refresh_diag[0] = st->refreshSwitches + st->refreshFailures;
    native_dpu9_refresh_diag[1] = st->refreshSwitches;
    native_dpu9_refresh_diag[2] = st->refreshFailures;
    native_dpu9_refresh_diag[3] = st->refreshLastErr;
    native_dpu9_refresh_diag[4] = st->refreshLastHz;
    native_dpu9_refresh_diag[5] = st->refreshLastPeriod;
    native_dpu9_refresh_diag[6] = st->refreshLastDsiTotal;
    native_dpu9_refresh_diag[7] = st->refreshHz;
    native_dpu9_refresh_diag[8] = st->refreshFrcOk;
    native_dpu9_refresh_diag[9] = st->refreshFrcFail;
    native_dpu9_refresh_diag[10] = st->refreshFrcLastErr;
    hwUnlock();

    if (ok && switching && &sheng_touch_refresh_changed) {
        sheng_touch_refresh_changed();
    }
    return ok;
}

static uint32_t dpu9GetRefreshRate(void *ctx) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st) return kShengDefaultHz;
    hwLock();
    const uint32_t hz = st->refreshHz;
    hwUnlock();
    return hz;
}

static bool dpu9ScheduleVfpDcs(void *ctx, const uint8_t *packet, uint32_t length, uint32_t flags) {
    (void)flags;
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !packet || !length || length > 256u) return false;
    hwLock();
    if (!st->started || !st->io.wrDsi) { hwUnlock(); return false; }
    DpuMmioGuard mmio;
    if (!mmio.entered()) { hwUnlock(); return false; }
    const uint32_t sched = sm8550_dpu9::computeVfpDcsSchedule(kNt36532eVpw, kNt36532eVbp,
                                                              st->topo.height, !st->blanked);
    if (!sched) { mmio.release(); hwUnlock(); return false; }
    for (unsigned d = 0; d < st->topo.mixers && d < 2u; ++d) {
        st->io.wrDsi(st->io.cookie, d, kDsiDmaSchedCtrl, sched);
    }
    st->io.barrier(st->io.cookie);
    st->lastDsiSched = sched;
    ++st->vfpDcsCount;
    mmio.release();
    hwUnlock();
    return true;
}

const NativeDpuBackendOps gShengDpu9Ops = {
    native_dpu::kBackendAbiVersionV2,
    sizeof(NativeDpuBackendOps),
    native_dpu::kCapMultiLayer |
        native_dpu::kCapDefaultMultiLayer |
        native_dpu::kCapSmartDma |
        native_dpu::kCapQseed4 |
        native_dpu::kCapYuvNv12P010 |
        native_dpu::kCap10BitL10r |
        native_dpu::kCapFp16Rgha |
        native_dpu::kCapUbwcDirect |
        native_dpu::kCapUbwcCompanion |
        native_dpu::kCapFastFlip |
#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
        native_dpu::kCapCursorPosition |
#endif
#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR) && defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
        // The fourth plane blends above both content planes on both mixers.
        native_dpu::kCapDedicatedCursor |
#endif
#if defined(NATIVE_DPU_HAS_VIDEO_CPU_STORE) && defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY
        native_dpu::kCapVideoCpuStore |
#endif
#if defined(NATIVE_DPU_HAS_OPAQUE_RGB_BASE)
        // Layer zero uses CTL stage 5 (opaque LM stage 3) on both mixers.
        native_dpu::kCapOpaqueRgbBase |
#endif
#if defined(NATIVE_DPU_HAS_WAKE_COUNTERS)
        native_dpu::kCapWakeCounters |
#endif
        native_dpu::kCapSmmuLeafAudit |
        native_dpu::kCapDynamicRefresh |
        native_dpu::kCapVfpDcs,
    "sm8550-dpu9-sheng",
    &gDpu9,
    dpu9Start,
    dpu9Stop,
    dpu9CanScanout,
    dpu9Present,
    dpu9Blank,
    dpu9PollLatched,
    // Delegate per-surface producer fence waiting to NativeLegacyDisplay's OPT-E1
    // native_adreno_surface_fence() path (with lock-free ring-done fallback and IRQ wakes).
    nullptr,
    dpu9ScanoutBusy,
    dpu9ScanoutReleased,
    dpu9ActiveScanoutKeys,
    dpu9SetRefreshRate,
    dpu9GetRefreshRate,
    dpu9ScheduleVfpDcs,
    dpu9PresentWithBackground,
    dpu9FrameCounter,
    dpu9ReserveScanout,
    native_dpu::kDefaultSlotMaskMultiDpSafe, // slots 0..3 & 8..11 (preserves DP slots 4..7 and WB slot 12)
    native_dpu::kMaxLayers,
};

} // namespace

#if defined(NATIVE_DPU_HAS_WAKE_COUNTERS)
extern "C" uint64_t native_dpu_wake_counters(const NativeDpuBackendOps *ops) {
    return ops == &gShengDpu9Ops ? dpu9FrameCounters(ops->context) : 0ull;
}
#endif

// Fixed-size UBWC surface/companion registry (mirrors PadDpuUbwc.h: 128 entries, never evicts
// an active entry mid-stream; direct entries are refcounted; companion descriptors are unique
// and retained while registered).
namespace {
constexpr unsigned kUbwcMaxEntries  = 128u;
constexpr unsigned kScanoutMaxSlots = 16u;

struct UbwcRegistryEntry {
    uint64_t physical = 0u;
    void *compDesc = nullptr;
    uint32_t totalBytes = 0u;
    uint32_t pixelOffset = 0u;
    uint32_t pixelPitch = 0u;
    uint32_t flagPitch = 0u;
    uint32_t users = 0u;
    uint64_t compGen = 0u;
    uint64_t ownerId = 0u;
    bool ready = true;
    uint64_t compPa = 0u;
};

UbwcRegistryEntry gUbwcEntries[kUbwcMaxEntries];
uint64_t gScanoutSlotPa[kScanoutMaxSlots];
uint32_t gUbwcEntryCount = 0u;
IOLock *gUbwcLock = nullptr;

void ubwcLock() {
    if (!gUbwcLock) return;
    IOLockLock(gUbwcLock);
}
void ubwcUnlock() {
    if (!gUbwcLock) return;
    IOLockUnlock(gUbwcLock);
}

bool ubwcStoreEntry(uint64_t physical, void *compDesc, uint32_t totalBytes,
                    uint32_t pixelOffset, uint32_t pixelPitch, uint32_t flagPitch) {
    if (!physical || (physical & 4095u) ||
        !sm8550_dpu9::ubwcCovers(totalBytes, pixelOffset, pixelPitch, flagPitch, pixelPitch / 4u, 1u))
        return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    bool addedComp = false;
    uint64_t compPa = 0u;
#ifndef SHENG_DPU9_HOST_TEST
    // Retain BEFORE publishing into gUbwcEntries so a concurrent native_adreno_clear_ubwc_by_companion()
    // cannot release compDesc before our retain runs (eliminates post-unlock UAF race).
    if (compDesc) {
        auto *md = static_cast<IOMemoryDescriptor *>(compDesc);
        md->retain();
        IOByteCount seg0Len = 0;
        compPa = md->getPhysicalSegment(0, &seg0Len, kIOMemoryMapperNone);
        if (seg0Len == 0 || compPa == 0u) {
            md->release();
            return false;
        }
    }
#else
    if (compDesc) compPa = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(compDesc));
#endif
    ubwcLock();
    int emptyIdx = -1;
    bool matched = false;
    for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
        auto &e = gUbwcEntries[i];
        if (!e.physical) {
            if (emptyIdx < 0) emptyIdx = int(i);
            continue;
        }
        if (e.physical != physical) {
            if (compDesc && (e.compDesc == compDesc || (compPa && e.compPa == compPa))) { matched = true; break; }
            continue;
        }
        matched = true;
        // Legacy unowned writes must never match, increment, or overwrite an owner-bound entry.
        if (e.ownerId == 0u && e.compDesc == compDesc && e.compPa == compPa && e.totalBytes == totalBytes &&
            e.pixelOffset == pixelOffset && e.pixelPitch == pixelPitch &&
            e.flagPitch == flagPitch && e.users != UINT32_MAX) {
            if (!e.compDesc) ++e.users;
            ok = true;
        }
        break;
    }
    if (!matched && emptyIdx >= 0) {
        auto &e = gUbwcEntries[emptyIdx];
        e = {physical, compDesc, totalBytes, pixelOffset, pixelPitch, flagPitch, 1u, 0u, 0u, true, compPa};
        ++gUbwcEntryCount;
        addedComp = (compDesc != nullptr);
        ok = true;
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (compDesc && !addedComp) static_cast<IOMemoryDescriptor *>(compDesc)->release();
#endif
    (void)addedComp;
    return ok;
}

} // namespace

extern "C" {
// [0] registered (1=yes, 0=off, -1=failed), [1] presents, [2] fastFlips, [3] fullPrograms,
// [4] latches, [5] ubwcHbb, [6] ubwcErrorEvents, [7] vfpDcsCount
volatile int32_t native_dpu9_stats[8];
// [0] ready, [1] decVer, [2] mdss144, [3] ctrl2, [4] pred,
// [5] ubwcFlips, [6] uerrEvents, [7] lastErr, [8] regEntries, [9] hbb
volatile uint32_t native_dpu9_ubwc_diag[10];
volatile uint32_t native_dpu9_live_diag[16];
volatile uint32_t native_dpu9_lm1_diag[2];
volatile int32_t native_dpu9_ubwc_mode = 0;

void syncUbwcDiag(void) {
    native_dpu9_stats[1] = int32_t(gDpu9.presents);
    native_dpu9_stats[2] = int32_t(gDpu9.fastFlips);
    native_dpu9_stats[3] = int32_t(gDpu9.fullPrograms);
    native_dpu9_stats[4] = int32_t(gDpu9.latches);
    native_dpu9_stats[5] = int32_t(gDpu9.ubwc.highestBankBit);
    native_dpu9_stats[6] = int32_t(gDpu9.ubwcErrors.totalEvents);
    native_dpu9_stats[7] = int32_t(gDpu9.vfpDcsCount);
    native_dpu9_ubwc_diag[0] = gDpu9.ubwcReady ? 1u : 0u;
    native_dpu9_ubwc_diag[1] = gDpu9.ubwcDecVer;
    native_dpu9_ubwc_diag[2] = gDpu9.ubwcMdss144;
    native_dpu9_ubwc_diag[3] = gDpu9.ubwcCtrl2;
    native_dpu9_ubwc_diag[4] = gDpu9.ubwcPred;
    native_dpu9_ubwc_diag[5] = gDpu9.ubwcFlips;
    native_dpu9_ubwc_diag[6] = gDpu9.ubwcErrors.totalEvents;
    native_dpu9_ubwc_diag[7] = gDpu9.ubwcErrors.lastMask;
    native_dpu9_ubwc_diag[8] = __atomic_load_n(&gUbwcEntryCount, __ATOMIC_RELAXED);
    native_dpu9_ubwc_diag[9] = gDpu9.ubwc.highestBankBit;
    native_dpu9_live_diag[0] = gDpu9.srcSplit ? 1u : 0u;
    native_dpu9_live_diag[1] = gDpu9.bootLm0Op;
    native_dpu9_live_diag[2] = gDpu9.bootLm1Op;
    native_dpu9_live_diag[3] = gDpu9.bootLm0B3Op;
    native_dpu9_live_diag[4] = gDpu9.bootLm0B3Const;
    native_dpu9_live_diag[5] = gDpu9.bootVig1OutXy;
    native_dpu9_live_diag[6] = gDpu9.bootCtl0L0;
    native_dpu9_live_diag[7] = gDpu9.bootCtl0L1;
    native_dpu9_live_diag[8] = gDpu9.lastCtl0L0;
    native_dpu9_live_diag[9] = gDpu9.lastCtl0L1;
    native_dpu9_live_diag[10] = gDpu9.lastPlan.activeMask;
    native_dpu9_live_diag[11] = gDpu9.lastPlan.pipeMask;
    native_dpu9_live_diag[12] = gDpu9.curLm0B3Op;
    native_dpu9_live_diag[13] = gDpu9.curLm0B4Op;
    native_dpu9_live_diag[14] = gDpu9.bootVig0Fmt;
    native_dpu9_live_diag[15] = gDpu9.bootVig0Op;
    native_dpu9_lm1_diag[0] = gDpu9.curLm1B3Op;
    native_dpu9_lm1_diag[1] = gDpu9.curLm1B4Op;
}

// Called by ShengDp.cpp before external DP takes over DMA4/DMA5 on CTL_1.
// Synchronously detaches DMA4/DMA5 from CTL_0 (LM0/LM1) and waits for CTL_FLUSH clear
// (dropping hwLock across sleeps).
bool sheng_dpu9_release_dma45(void) {
    if (!gDpu9HwLock) return false;
    hwLock();
    if (!gDpu9.started || !gDpu9.io.rdMdp || !gDpu9.io.wrMdp) { hwUnlock(); return false; }
    // CTL_FLUSH merges writes. Changing routing before the frame latches
    // would acknowledge a presentation that never included these layers.
    bool wake = false;
    // A new plan can omit the DMA pair while the old video still
    // owns it. Do not let a blank or an exit hand the route to DP early.
    const bool videoOwnsRoute = gDpu9.video.pending && (gDpu9.usedPipeMask & kDma45PipeMask);
    if (videoOwnsRoute ||
        (gDpu9.pendingFlushMask && gDpu9.pendingLayers != Dpu9State::kNoPresent &&
         (gDpu9.lastPlan.pipeMask & kDma45PipeMask))) {
        DpuMmioGuard preMmio;
        if (!preMmio.entered() || !flushLatched(gDpu9)) {
            preMmio.release();
            hwUnlock();
            return false;
        }
        completeLatchedCommitLocked(gDpu9, wake);
    }
    const bool hadDma45 = (gDpu9.usedPipeMask & kDma45PipeMask) != 0u;
    if (!hadDma45 && !gDpu9.dma45DetachPending) {
        gDpu9.hasLayout = false;
        gDpu9.initedPipeMask &= ~kDma45PipeMask;
        gDpu9.usedMrMask &= ~kDma45PipeMask;
        gDpu9.ubwcPipeMask &= ~kDma45PipeMask;
        gDpu9.cpPipeMask &= ~kDma45PipeMask;
        hwUnlock();
        if (wake) notifyGpuScanoutReleased();
        return true;
    }

    const uint64_t myEpoch = gDpu9.lifecycleEpoch;
    ++gDpu9.stopWaiters;
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    const uint32_t mask = dma45DetachMask(gDpu9);
    bool mmioBlocked = false;
    if (!gDpu9.dma45DetachPending) {
        DpuMmioGuard detachMmio;
        if (!detachMmio.entered()) {
            mmioBlocked = true;
        } else {
            gDpu9.hasLayout = false;
            gDpu9.initedPipeMask &= ~kDma45PipeMask;
            for (unsigned s = 0; s < gDpu9.topo.mixers && s < 2u; ++s) {
                gDpu9.io.wrMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt4 + s * 4u, 0u);
            }
            const uint32_t curFetch = gDpu9.io.rdMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlFetchPipeActive);
            const uint32_t dma45Fetch = sm8550_dpu9::rm::fetchActiveBit(8u) | sm8550_dpu9::rm::fetchActiveBit(9u);
            gDpu9.io.wrMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlFetchPipeActive, curFetch & ~dma45Fetch);

            for (unsigned pi = 8u; pi <= 9u; ++pi) {
                const uint32_t bit = 1u << pi;
                const uint32_t base = sm8550_dpu9::ssppBase(pi);
                if (gDpu9.usedMrMask & bit) {
                    gDpu9.io.wrMdp(gDpu9.io.cookie, base + kSsppMultirectOp, 0u);
                }
                if (gDpu9.cpPipeMask & bit) {
                    gDpu9.io.wrMdp(gDpu9.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, 0u);
                    gDpu9.cpPipeMask &= ~bit;
                }
                if (gDpu9.ubwcPipeMask & bit) {
                    resetPipeUbwcState(gDpu9, pi);
                }
            }

            gDpu9.io.barrier(gDpu9.io.cookie);
            gDpu9.io.wrMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlFlush, mask);
            gDpu9.io.barrier(gDpu9.io.cookie);
            gDpu9.dma45DetachPending = true;
        }
    }

    bool released = false;
    for (unsigned t = 0; !mmioBlocked && gDpu9.lifecycleEpoch == myEpoch && gDpu9.started; ++t) {
        if (!gDpu9.dma45DetachPending) {
            // A concurrent poll may have completed the same detach.
            released = !(gDpu9.usedPipeMask & kDma45PipeMask);
            break;
        }
        bool cleared = false;
        {
            DpuMmioGuard pollMmio;
            if (!pollMmio.entered()) break;
            cleared = !(gDpu9.io.rdMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlFlush) & mask);
        }
        if (cleared) {
            completeDma45DetachLocked(gDpu9);
            released = true;
            break;
        }
        if (t == 35u) break;
#ifdef SHENG_DPU9_HOST_TEST
        if (!gDpu9.io.sleepMs) break;
#endif
        const WaitSnap snap{gDpu9.io.cookie, gDpu9.io.nowAbs, gDpu9.io.sleepMs};
        sleepOutsideHwLock(snap);
    }

    if (gDpu9.stopWaiters) --gDpu9.stopWaiters;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gDpu9.started && !gDpu9.stopPendingClear && gDpu9.stopWaiters == 0u && gDpu9.io.cookie == &gKernelMmio) {
        gKernelMmio.unmapAll();
        gDpu9.io = {};
    }
#endif
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return released;
}

void sheng_dpu9_invalidate_layout(void) {
#ifndef SHENG_DPU9_HOST_TEST
    if (!gDpu9HwLock) return;
#endif
    hwLock();
    gDpu9.hasLayout = false;
    gDpu9.lmBlendInited = false;
    gDpu9.hasAppliedBg = false;
    gDpu9.initedPipeMask = 0u;
    gDpu9.ubwcPipeMask = 0u;
    gDpu9.cscPipeMask = 0u;
    gDpu9.cpPipeMask = 0u;
    hwUnlock();
}

// Lock-free wake kick called by ShengDisplayStandby after DISP_CC clocks are restored so
// any deferred stop continuation runs immediately without acquiring gDpu9HwLock here.
void sheng_dpu9_kick_deferred_stop(void) {
    const uint64_t ep = __atomic_load_n(&gDeferredStopEpochAtom, __ATOMIC_ACQUIRE);
    if (ep == 0u) return;
    __atomic_add_fetch(&gDeferredStopKickSeq, 1u, __ATOMIC_RELEASE);
#ifndef SHENG_DPU9_HOST_TEST
    kScheduleDeferredStop(nullptr, ep, 0u);
#else
    if (gDpu9.io.scheduleDeferredStop) gDpu9.io.scheduleDeferredStop(gDpu9.io.cookie, ep, 0u);
#endif
}

bool native_dpu_ubwc_ready(void) {
    return __atomic_load_n(&gDpu9.ubwcReady, __ATOMIC_ACQUIRE);
}

bool native_adreno_dpu_ubwc_ready(void) {
    return native_dpu_ubwc_ready();
}

uint32_t native_dpu_ubwc_hbb(void) {
    return __atomic_load_n(&gDpu9.ubwcReady, __ATOMIC_ACQUIRE)
        ? gDpu9.ubwc.highestBankBit
        : sm8550_dpu9::kUbwcDefaultHbb;
}

void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical) {
    if (slot < kScanoutMaxSlots) __atomic_store_n(&gScanoutSlotPa[slot], physical, __ATOMIC_RELEASE);
}

// Called under the slot owner's gate, before completing either descriptor.
// An old retirement must never withdraw a successor's publication.
void native_dpu_clear_scanout_slot_if_matches(unsigned slot, uint64_t physical) {
    if (slot < kScanoutMaxSlots && physical)
        __atomic_compare_exchange_n(&gScanoutSlotPa[slot], &physical, 0ull, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

bool native_adreno_is_dpu_scanout_surface(uint64_t first_pa) {
    if (!first_pa) return false;
    for (unsigned i = 0; i < kScanoutMaxSlots; ++i) {
        if (__atomic_load_n(&gScanoutSlotPa[i], __ATOMIC_ACQUIRE) == first_pa) return true;
    }
    return false;
}

bool native_adreno_note_ubwc_surface(uint64_t first_pa, uint32_t bytes,
                                     uint32_t m0, uint32_t m1, uint32_t m2) {
    const bool ok = ubwcStoreEntry(first_pa, nullptr, bytes, m0, m1, m2);
    syncUbwcDiag();
    return ok;
}

bool native_adreno_note_ubwc_companion(uint64_t anchor_pa, void *companion_desc,
                                       uint32_t bytes, uint32_t m0, uint32_t m1, uint32_t m2) {
    const bool ok = companion_desc && ubwcStoreEntry(anchor_pa, companion_desc, bytes, m0, m1, m2);
    syncUbwcDiag();
    return ok;
}

bool native_adreno_ubwc_companion_state_ready(void) {
    return true;
}

bool native_adreno_note_ubwc_companion_pending_owned(uint64_t owner_id, uint64_t anchor_pa,
                                                     void *companion_desc, uint32_t bytes,
                                                     uint32_t m0, uint32_t m1, uint32_t m2,
                                                     uint64_t gen) {
    if (!owner_id || !anchor_pa || (anchor_pa & 4095u) || !companion_desc || gen == 0u ||
        !sm8550_dpu9::ubwcCovers(bytes, m0, m1, m2, m1 / 4u, 1u))
        return false;
    uint64_t compPa = 0u;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
    {
        auto *md = static_cast<IOMemoryDescriptor *>(companion_desc);
        md->retain();
        IOByteCount seg0Len = 0;
        compPa = md->getPhysicalSegment(0, &seg0Len, kIOMemoryMapperNone);
        if (seg0Len == 0 || compPa == 0u) {
            md->release();
            return false;
        }
    }
#else
    compPa = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(companion_desc));
#endif
    bool ok = false;
    bool addedComp = false;
    void *oldComp = nullptr;
    ubwcLock();
    int emptyIdx = -1;
    int anchorIdx = -1;
    bool conflict = false;
    for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
        auto &e = gUbwcEntries[i];
        if (!e.physical) {
            if (emptyIdx < 0) emptyIdx = int(i);
            continue;
        }
        if (e.ownerId == owner_id && e.compGen == gen && e.compDesc != companion_desc) {
            conflict = true;
            break;
        }
        if (e.physical == anchor_pa) {
            anchorIdx = int(i);
        } else if (e.compDesc == companion_desc || (compPa && e.compPa == compPa)) {
            conflict = true;
            break;
        }
    }
    if (!conflict) {
        if (anchorIdx >= 0) {
            auto &e = gUbwcEntries[anchorIdx];
            if (e.ownerId == owner_id && e.compDesc != nullptr) {
                if (e.compDesc == companion_desc && e.compGen == gen) {
                    // Idempotent re-registration requires exact layout metadata and physical address parity.
                    if (e.compPa == compPa && e.totalBytes == bytes && e.pixelOffset == m0 &&
                        e.pixelPitch == m1 && e.flagPitch == m2) {
                        ok = true;
                    }
                } else if (gen > e.compGen) {
                    // Same-owner replacement requires strictly monotonic generation (stale gen cannot overwrite newer).
                    oldComp = e.compDesc;
                    e = {anchor_pa, companion_desc, bytes, m0, m1, m2, 1u, gen, owner_id, false, compPa};
                    addedComp = true;
                    ok = true;
                }
            }
        } else if (emptyIdx >= 0) {
            auto &e = gUbwcEntries[emptyIdx];
            e = {anchor_pa, companion_desc, bytes, m0, m1, m2, 1u, gen, owner_id, false, compPa};
            ++gUbwcEntryCount;
            addedComp = true;
            ok = true;
        }
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (oldComp) static_cast<IOMemoryDescriptor *>(oldComp)->release();
    if (!addedComp) static_cast<IOMemoryDescriptor *>(companion_desc)->release();
#endif
    (void)oldComp;
    (void)addedComp;
    syncUbwcDiag();
    return ok;
}

bool native_adreno_commit_ubwc_companion_owned(uint64_t owner_id, uint64_t anchor_pa,
                                               void *companion_desc, uint64_t gen) {
    if (!owner_id || !anchor_pa || !companion_desc || gen == 0u) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.ownerId == owner_id && e.physical == anchor_pa &&
            e.compDesc == companion_desc && e.compGen == gen) {
            e.ready = true;
            ok = true;
            break;
        }
    }
    ubwcUnlock();
    if (ok) syncUbwcDiag();
    return ok;
}

bool native_adreno_invalidate_ubwc_companion_owned(uint64_t owner_id, uint64_t anchor_pa,
                                                   void *companion_desc, uint64_t gen) {
    if (!owner_id || !anchor_pa || !companion_desc || gen == 0u) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    void *oldComp = nullptr;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.ownerId == owner_id && e.physical == anchor_pa &&
            e.compDesc == companion_desc && e.compGen == gen) {
            oldComp = e.compDesc;
            e = {};
            if (gUbwcEntryCount) --gUbwcEntryCount;
            break;
        }
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (oldComp) static_cast<IOMemoryDescriptor *>(oldComp)->release();
#endif
    if (oldComp) syncUbwcDiag();
    return oldComp != nullptr;
}

bool native_adreno_ubwc_companion_ready(uint64_t anchor_pa, uint64_t comp_pa,
                                        uint32_t bytes, uint32_t m0,
                                        uint32_t m1, uint32_t m2) {
    if (!anchor_pa || !comp_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready && e.compDesc != nullptr &&
            e.compPa == comp_pa && e.totalBytes == bytes &&
            e.pixelOffset == m0 && e.pixelPitch == m1 && e.flagPitch == m2) {
            ok = true;
            break;
        }
    }
    ubwcUnlock();
    return ok;
}

bool native_dpu_query_ubwc_surface(uint64_t anchor_pa, uint32_t *out_total_bytes,
                                   uint32_t *out_pixel_offset, uint32_t *out_pixel_pitch,
                                   uint32_t *out_flag_pitch) {
    if (!anchor_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool found = false;
    uint32_t total = 0u, off = 0u, pitch = 0u, flag = 0u;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready) {
            total = e.totalBytes;
            off = e.pixelOffset;
            pitch = e.pixelPitch;
            flag = e.flagPitch;
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (!found) return false;
    if (out_total_bytes) *out_total_bytes = total;
    if (out_pixel_offset) *out_pixel_offset = off;
    if (out_pixel_pitch) *out_pixel_pitch = pitch;
    if (out_flag_pitch) *out_flag_pitch = flag;
    return true;
}

void native_adreno_clear_ubwc_surface(uint64_t first_pa) {
    if (!first_pa) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.physical == first_pa && !e.compDesc && e.users) {
            if (!--e.users) { e = {}; if (gUbwcEntryCount) --gUbwcEntryCount; }
            break;
        }
    }
    ubwcUnlock();
    syncUbwcDiag();
}

void native_adreno_clear_ubwc_by_companion(void *companion_desc) {
    if (!companion_desc) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    bool found = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.compDesc == companion_desc) {
            e = {};
            if (gUbwcEntryCount) --gUbwcEntryCount;
            found = true;
            break;
        }
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (found) static_cast<IOMemoryDescriptor *>(companion_desc)->release();
#endif
    (void)found;
    syncUbwcDiag();
}

void native_adreno_clear_ubwc_by_anchor(uint64_t anchor_pa) {
    if (!anchor_pa) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    void *comp = nullptr;
    bool changed = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa) {
            // Restrict legacy anchor-wide clear strictly to unowned entries (ownerId == 0).
            if (e.ownerId == 0u && e.compDesc) {
                comp = e.compDesc;
                e = {};
                if (gUbwcEntryCount) --gUbwcEntryCount;
                changed = true;
            }
            break;
        }
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (comp) static_cast<IOMemoryDescriptor *>(comp)->release();
#endif
    (void)comp;
    if (changed) syncUbwcDiag();
}

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, IOMemoryDescriptor **out_comp,
                                      uint32_t *out_total_bytes, uint32_t *out_pixel_offset,
                                      uint32_t *out_pixel_pitch, uint32_t *out_flag_pitch) {
    if (out_comp) *out_comp = nullptr;
#else
bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, void **out_comp,
                                      uint32_t *out_total_bytes, uint32_t *out_pixel_offset,
                                      uint32_t *out_pixel_pitch, uint32_t *out_flag_pitch) {
    if (out_comp) *out_comp = nullptr;
#endif
    if (!anchor_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool found = false;
    void *comp = nullptr;
    uint32_t total = 0u, off = 0u, pitch = 0u, flag = 0u;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready) {
            comp = e.compDesc;
            total = e.totalBytes;
            off = e.pixelOffset;
            pitch = e.pixelPitch;
            flag = e.flagPitch;
#ifndef SHENG_DPU9_HOST_TEST
            if (comp) static_cast<IOMemoryDescriptor *>(comp)->retain();
#endif
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (!found) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (comp) {
        auto *md = static_cast<IOMemoryDescriptor *>(comp);
        if (!out_comp) {
            md->release();
        } else if (md->prepare() != kIOReturnSuccess) {
            md->release();
            return false;
        } else {
            *out_comp = md;
        }
    }
#else
    if (out_comp) *out_comp = comp;
#endif
    if (out_total_bytes) *out_total_bytes = total;
    if (out_pixel_offset) *out_pixel_offset = off;
    if (out_pixel_pitch) *out_pixel_pitch = pitch;
    if (out_flag_pitch) *out_flag_pitch = flag;
    syncUbwcDiag();
    return true;
}

// Check descriptor and geometry in the same registry snapshot. Keep the
// original identity-only hook for existing internal display clients.
static bool companionMatches(uint64_t anchor_pa, const void *comp_desc, bool cur_active,
                             bool checkLayout, uint32_t total, uint32_t offset, uint32_t pitch, uint32_t flag) {
    if (!anchor_pa) return !cur_active;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return !cur_active;
#endif
    bool found = false;
    bool matches = false;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready) {
            found = true;
            matches = e.compDesc == comp_desc &&
                      (!checkLayout || (e.totalBytes == total && e.pixelOffset == offset &&
                                        e.pixelPitch == pitch && e.flagPitch == flag));
            break;
        }
    }
    ubwcUnlock();
    return (found == cur_active) && (!found || matches);
}

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const IOMemoryDescriptor *comp_desc, bool cur_active) {
#else
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const void *comp_desc, bool cur_active) {
#endif
    return companionMatches(anchor_pa, comp_desc, cur_active, false, 0, 0, 0, 0);
}

bool native_dpu_ubwc_companion_matches_layout(uint64_t anchor, const void *comp, bool active,
                                             uint32_t total, uint32_t offset, uint32_t pitch, uint32_t flag) {
    return companionMatches(anchor, comp, active, true, total, offset, pitch, flag);
}

void sheng_dpu9_backend_probe(void) {
#ifndef SHENG_DPU9_HOST_TEST
    unsigned enabled = 1u;
    if (PE_parse_boot_argn("dpu9", &enabled, sizeof(enabled)) && enabled == 0u) return;
    unsigned scanout = 0u;
    if (!PE_parse_boot_argn("dpu-scanout", &scanout, sizeof(scanout)) || scanout < 2u) return;
#endif
    if (!native_dpu_register_backend) {
        native_dpu9_stats[0] = -1;
        return;
    }
    // The board probe runs once. Publish neither lock on partial allocation.
    if (!gDpu9HwLock) {
        IOLock *registry = IOLockAlloc();
        IOLock *hardware = registry ? IOLockAlloc() : nullptr;
#ifndef SHENG_DPU9_HOST_TEST
        thread_call_t stopCall = hardware
            ? thread_call_allocate_with_options(dpu9DeferredStopTrampoline, &gDpu9,
                                                THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE)
            : nullptr;
        if (!stopCall) {
            if (hardware) IOLockFree(hardware);
            if (registry) IOLockFree(registry);
            native_dpu9_stats[0] = -1;
            return;
        }
        __atomic_store_n(&gDeferredStopCall, stopCall, __ATOMIC_RELEASE);
#else
        if (!hardware) {
            if (registry) IOLockFree(registry);
            native_dpu9_stats[0] = -1;
            return;
        }
#endif
        gUbwcLock = registry;
        gDpu9HwLock = hardware;
    }
#ifndef SHENG_DPU9_HOST_TEST
    unsigned ubwcMode = 0u;
    if (PE_parse_boot_argn("dpu-ubwc", &ubwcMode, sizeof(ubwcMode)) && ubwcMode <= 2u) {
        __atomic_store_n(&native_dpu9_ubwc_mode, int32_t(ubwcMode), __ATOMIC_RELEASE);
    }
#endif
    const int rc = native_dpu_register_backend(&gShengDpu9Ops);
    native_dpu9_stats[0] = (rc == 0) ? 1 : -2;
}

const NativeDpuBackendOps *sheng_dpu9_backend_ops(void) {
    return gDpu9HwLock && gUbwcLock ? &gShengDpu9Ops : nullptr;
}
}
