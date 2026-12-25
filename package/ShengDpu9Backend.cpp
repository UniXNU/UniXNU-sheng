// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPU 9.0 Multi-Layer Display Backend for Xiaomi Pad 6S Pro (sheng, NT36532E 3048x2032).
//
// Registers with GopFramebuffer's NativeDpuBackend.h (ABI v2) interface and uses the shared
// SM8550 DPU 9.0 kit (Sm8550Dpu9Catalog/Planes/Color/Sync.h), aligned with
// breezeczz/UniXNU-caihong and QcomDpu9FuxiScanout to provide:
//   - 2-LM dual-DSI (3048x2032, 1524 px/LM, DPU_MIXER_SOURCESPLIT detection, splash 0xb8000000)
//   - Default-on 4-layer composition (VIG0..3 + DMA0..5) with SmartDMA v2.5 Multi-Rect
//   - DP-safe SMMU slot mask (0x0f0f: slots 0..3 & 8..11; preserves DP slots 4..7 and WB slot 12)
//   - Dynamic DMA4/DMA5 release hook (sheng_dpu9_release_dma45) for external DP CTL_1 hotplug
//   - LM0+LM1 blend stages 0..3 opaque (0x400, CTL stages 2..5 incl. base layer 0) and
//     stages 4..10 premultiplied alpha-over (0x600, CTL stages 6..12) + CTL_BORDER_EN + LM_BORDER_COLOR
//     (matching PadDpuBringup.h:42-47; sheng UEFI leaves LM_BLEND3 uninitialized at 0x0)
//   - VIG0 QoS/LUT/CDP/CLK snapshot copied to newly enabled VIG1..3 and DMA0..5 pipes
//   - Full multi-LM split QSEED4 v3.2 scaling (pixel-center InitPhase + SW_PIX_EXT overfetch across x=1524)
//   - Full NV12/P010 CSC10 (coeff + pre/post clamp + pre/post bias), 10-bit l10r, FP16 RGhA (+0x200)
//   - Mainline UBWC 4.0/4.3 (MDSS_UBWC_STATIC/CTRL_2/PRED_MODE, data+meta error clearing, 128-entry registry)
//   - 3-stage preparing -> armed -> shown scanout-busy handoff + INTF_1 frameCounter latch gate
//   - Same-layout FetchLayout fast-flip (address + CTL_FLUSH only)
//   - VFP-scheduled DSI DCS (DSI_DMA_SCHEDULE_CTRL @ DSI + 0x100)
//
// All MMIO mappings align down to PAGE_SIZE so this driver works identically on
// 16 KiB CPU + 4 KiB GPU hybrid kernels and 4 KiB CPU kernels.

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "NativeDpuBackend.h"
#include "dpu/Sm8550Dpu9Catalog.h"
#include "dpu/Sm8550Dpu9Planes.h"
#include "dpu/Sm8550Dpu9Color.h"
#include "dpu/Sm8550Dpu9Sync.h"

extern "C" {
bool sheng_dp_dpu_is_active(void) __attribute__((weak_import));
void native_adreno_scanout_released(void) __attribute__((weak_import));
}

#ifndef SHENG_DPU9_HOST_TEST
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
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
constexpr uint32_t kIntfFrameCount       = 0x00acu;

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

struct KernelMmio {
    MmioRegion mdss;
    MmioRegion mdp;
    MmioRegion dsi[2];

    bool mapAll() {
        return mdss.mapPhys(sm8550_dpu9::kMdssPhysBase, sm8550_dpu9::kMdssRegionSize) &&
               mdp.mapPhys(sm8550_dpu9::kMdpPhysBase, sm8550_dpu9::kMdpRegionSize) &&
               dsi[0].mapPhys(sm8550_dpu9::kDsi0PhysBase, 0x1000u) &&
               dsi[1].mapPhys(sm8550_dpu9::kDsi1PhysBase, 0x1000u);
    }

    void unmapAll() {
        dsi[1].unmap();
        dsi[0].unmap();
        mdp.unmap();
        mdss.unmap();
    }
};

KernelMmio gKernelMmio;
IOLock *gDpu9HwLock = nullptr;

inline void hwLock() {
    if (gDpu9HwLock) IOLockLock(gDpu9HwLock);
}
inline void hwUnlock() {
    if (gDpu9HwLock) IOLockUnlock(gDpu9HwLock);
}

uint32_t kRdMdss(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdss.rd32(off); }
void     kWrMdss(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdss.wr32(off, v); }
uint32_t kRdMdp(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdp.rd32(off); }
void     kWrMdp(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdp.wr32(off, v); }
uint32_t kRdDsi(void *c, unsigned i, uint32_t off) { return i < 2u ? static_cast<KernelMmio *>(c)->dsi[i].rd32(off) : 0u; }
void     kWrDsi(void *c, unsigned i, uint32_t off, uint32_t v) { if (i < 2u) static_cast<KernelMmio *>(c)->dsi[i].wr32(off, v); }
uint64_t kNowAbs(void *) { return mach_absolute_time(); }
void     kBarrier(void *) { __asm__ volatile("dsb sy" ::: "memory"); }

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
#else
inline void hwLock() {}
inline void hwUnlock() {}
#endif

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
struct ScanoutBusyTracker {
    static constexpr unsigned kCap = native_dpu::kMaxLayers * 2u;
    volatile uint32_t seq = 0u;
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
        __atomic_store_n(&seq, s, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_ACQ_REL);
        return s;
    }
    void writeEnd(uint32_t s) {
        __atomic_store_n(&seq, s + 1u, __ATOMIC_RELEASE);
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

    void setPreparing(const native_dpu::SurfaceKey *keys, uint32_t count) {
        uint64_t tmp[kCap] = {};
        const uint32_t n = (keys && count) ? packPAs(keys, count, tmp) : 0u;
        const uint32_t s = writeBegin();
        storeSet(prep, prepCount, tmp, n);
        writeEnd(s);
    }

    void arm(const native_dpu::SurfaceKey *keys, uint32_t count) {
        uint64_t tmp[kCap] = {};
        const uint32_t n = (keys && count) ? packPAs(keys, count, tmp) : 0u;
        const uint32_t s = writeBegin();
        armedKeyCount = count < native_dpu::kMaxLayers ? count : native_dpu::kMaxLayers;
        for (uint32_t i = 0; i < armedKeyCount; ++i) armedKeys[i] = keys[i];
        storeSet(armed, armedCount, tmp, n);
        // Once armed is published, preparing reservation is superseded.
        storeSet(prep, prepCount, tmp, 0u);
        writeEnd(s);
    }

    bool promoteArmedToShown() {
        const uint32_t ac = __atomic_load_n(&armedCount, __ATOMIC_ACQUIRE);
        const bool hadShown = __atomic_load_n(&shownCount, __ATOMIC_ACQUIRE) != 0u;
        uint64_t tmp[kCap] = {};
        for (uint32_t i = 0; i < ac && i < kCap; ++i) {
            tmp[i] = __atomic_load_n(&armed[i], __ATOMIC_RELAXED);
        }
        const uint32_t s = writeBegin();
        shownKeyCount = armedKeyCount;
        for (uint32_t i = 0; i < shownKeyCount; ++i) shownKeys[i] = armedKeys[i];
        armedKeyCount = 0u;
        storeSet(shown, shownCount, tmp, ac);
        storeSet(armed, armedCount, tmp, 0u);
        __atomic_store_n(&activeCount, shownKeyCount, __ATOMIC_RELEASE);
        writeEnd(s);
        return hadShown;
    }

    bool clearAll() {
        const bool had = (__atomic_load_n(&prepCount, __ATOMIC_ACQUIRE) |
                          __atomic_load_n(&armedCount, __ATOMIC_ACQUIRE) |
                          __atomic_load_n(&shownCount, __ATOMIC_ACQUIRE)) != 0u;
        uint64_t z[kCap] = {};
        const uint32_t s = writeBegin();
        shownKeyCount = 0u;
        armedKeyCount = 0u;
        storeSet(prep, prepCount, z, 0u);
        storeSet(armed, armedCount, z, 0u);
        storeSet(shown, shownCount, z, 0u);
        __atomic_store_n(&activeCount, 0u, __ATOMIC_RELEASE);
        writeEnd(s);
        return had;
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
        for (unsigned attempt = 0; attempt < 64u; ++attempt) {
            const uint32_t s0 = __atomic_load_n(&seq, __ATOMIC_ACQUIRE);
            if (s0 & 1u) {
#if defined(__aarch64__)
                __asm__ volatile("yield" ::: "memory");
#endif
                continue;
            }
            // Reverse lifecycle scan (prep -> armed -> shown) + seqlock consistency check.
            const bool hit = scan(prep, prepCount) || scan(armed, armedCount) || scan(shown, shownCount);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&seq, __ATOMIC_ACQUIRE) == s0) return hit;
#if defined(__aarch64__)
            __asm__ volatile("yield" ::: "memory");
#endif
        }
        return scan(prep, prepCount) || scan(armed, armedCount) || scan(shown, shownCount);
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
    bool srcSplit = false;
    bool lmBlendInited = false;
    bool hasAppliedBg = false;
    uint32_t appliedBg = 0u;
    uint32_t bootLm0Op = 0u, bootLm1Op = 0u;
    uint32_t bootLm0B3Op = 0u, bootLm0B3Const = 0u;
    uint32_t bootVig1OutXy = 0u, bootCtl0L0 = 0u, bootCtl0L1 = 0u;
    uint32_t lastCtl0L0 = 0u, lastCtl0L1 = 0u;
    uint32_t curLm0B3Op = 0u, curLm0B4Op = 0u;
    uint32_t bootVig0Fmt = 0u, bootVig0Op = 0u;
    uint32_t refreshHz = kShengDefaultHz;
    uint32_t defaultBgraFmt = 0x000237ffu;
    uint32_t defaultBgraPat = 0x03020001u;
    Vig0QosSnapshot vig0Qos{};
    uint32_t qseedOpSaved[sm8550_dpu9::kVigCount] = {};

    bool hasLayout = false;
    native_dpu::FetchLayout lastLayout{};
    sm8550_dpu9::rm::Plan lastPlan{};
    uint32_t pendingFlushMask = 0u;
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
};

Dpu9State gDpu9;

inline bool dpUsesDma45() {
    return (&sheng_dp_dpu_is_active != nullptr) && sheng_dp_dpu_is_active();
}

inline void notifyGpuScanoutReleased() {
#ifndef SHENG_DPU9_HOST_TEST
    if (&native_adreno_scanout_released) native_adreno_scanout_released();
#endif
}

inline uint32_t pairX0(const Dpu9State &st, unsigned slice) {
    const uint32_t sliceW = st.topo.sliceWidth();
    return st.srcSplit ? ((slice / 2u) * 2u * sliceW) : (slice * sliceW);
}

inline uint32_t allLmFlushMask(const Dpu9State &st) {
    return st.topo.mixers >= 2u ? (kCtlFlushLm0 | kCtlFlushLm1) : kCtlFlushLm0;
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

static bool validateAndPlan(const Dpu9State &st, const native_dpu::LayerDesc *layers,
                            uint32_t layerCount, sm8550_dpu9::rm::Plan &outPlan) {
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
        if (L.video.enabled()) {
            if (L.ubwc.active || !native_dpu::isVideoFormat(L.format)) return false;
            vid[l] = {L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                      L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
        } else {
            sm8550_dpu9::PixelFormat pf{};
            if (!sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf))
                return false;
            if (L.ubwc.active) {
                if (!st.ubwcReady || pf.isFp16 || pf.is10Bit) return false;
                if (!sm8550_dpu9::ubwcCovers(L.ubwc.totalBytes, L.ubwc.pixelOffset,
                                             L.ubwc.pixelPitch, L.ubwc.flagPitch,
                                             uint64_t(L.geom.sx) + L.geom.sw,
                                             uint64_t(L.geom.sy) + L.geom.sh))
                    return false;
            } else {
                if (!L.stride || L.stride > 0xffffu || (L.stride & 3u) ||
                    uint64_t(L.geom.sx + L.geom.sw) * pf.bpp > L.stride)
                    return false;
            }
            caps[l].mrEligible = L.mrEligible && !L.ubwc.active && !pf.isFp16 && !geom[l].scaled() && L.transfer == 0u;
        }
    }
    if (!anyActive) return true; // zero active layers -> border background fill

    const bool allowDma45 = !dpUsesDma45();
    return sm8550_dpu9::rm::allocate(st.topo, active, geom, vid, caps, allowDma45, true, outPlan, st.srcSplit);
}

static void programPipeAddresses(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                                 const native_dpu::LayerDesc &L, bool pipeHasMr) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    if (a.rect == 1u) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova);
        return;
    }
    if (L.video.enabled()) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.video.yBase);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova + L.video.uvBase);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    } else if (L.ubwc.active) {
        // UBWC 4.0: SRC0 = compressed pixel payload, SRC2 = metadata flag buffer.
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.ubwc.pixelOffset);
        if (!pipeHasMr) st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, L.iova);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    } else {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova);
        if (!pipeHasMr) st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    }
}

static void programPipeRec0(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                            const native_dpu::LayerDesc &L, bool pipeHasMr) {
    initPipeFromVig0Qos(st, a.pipe);

    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    const uint32_t pBit = 1u << a.pipe;
    const bool isVig = sm8550_dpu9::rm::isVig(a.pipe);
    const bool yuv = L.video.enabled();
    const bool geomScaled = L.geom.scaled();
    const bool scaled = isVig && (geomScaled || yuv);

    const uint32_t outX = uint32_t(a.ox0) - pairX0(st, a.slice);
    const uint32_t outY = uint32_t(a.oy0);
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
        // Multi-LM split QSEED4 v3.2 math (ported verbatim from caihong PadDpuScanout.inc:2588-2703):
        // computes exact pixel-center initial phase and SW_PIX_EXT overfetch across LM0/LM1 seam.
        stepX = static_cast<uint32_t>((uint64_t(L.geom.sw) << 21) / L.geom.dw);
        stepY = static_cast<uint32_t>((uint64_t(L.geom.sh) << 21) / L.geom.dh);
        const int64_t gInitX = ((int64_t(stepX) - (1LL << 21)) >> 1) + 0x4000LL;
        const int64_t gInitY = ((int64_t(stepY) - (1LL << 21)) >> 1) + 0x4000LL;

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

        srcX = L.geom.sx + relX0;
        srcW = relX1 - relX0;

        const int64_t pipeInitX = p0 - (int64_t(relX0) << 21);
        initX = static_cast<uint32_t>(pipeInitX & 0x1fffffLL);
        initY = static_cast<uint32_t>(gInitY & 0x1fffffLL);

        const int32_t leftExt = qseedLeftExt(pipeInitX, 5);
        const int32_t rightExt = qseedRightExt(pipeInitX, outW, stepX, srcW, 5);
        const int32_t availLeft = static_cast<int32_t>(relX0);
        const int32_t availRight = static_cast<int32_t>(L.geom.sw - relX1);
        int32_t leftFtch = (leftExt > 0) ? (leftExt < availLeft ? leftExt : availLeft) : leftExt;
        int32_t rightFtch = (rightExt > 0) ? (rightExt < availRight ? rightExt : availRight) : rightExt;
        if (leftFtch < -int32_t(srcW - 1u)) leftFtch = -int32_t(srcW - 1u);
        if (rightFtch < -int32_t(srcW - 1u)) rightFtch = -int32_t(srcW - 1u);
        if (int32_t(srcW) + leftFtch + rightFtch < 1) { leftFtch = 0; rightFtch = 0; }
        reqW = static_cast<uint32_t>(int32_t(srcW) + leftFtch + rightFtch);
        peLr = ((static_cast<uint32_t>(rightFtch) & 0xffu) << 24) |
               ((static_cast<uint32_t>(leftFtch) & 0xffu) << 8);

        const int32_t topExt = qseedLeftExt(gInitY, 1);
        peTb = 0u;
        reqH = srcH;

        int32_t plX = leftFtch - leftExt + 12;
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
    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutXy,      (outY << 16) | outX);

    // Apply VIG0 opModeBase ONLY to VIG0..3 (matching PadDpuScanout.inc:2397 & QcomDpu9FuxiScanout.cpp:555);
    // DMA0..5 start from 0u | kMdpOpPeOverride so VIG-only bits never leak onto overlay/cursor DMA pipes.
    uint32_t opMode = (isVig ? st.vig0Qos.opModeBase : 0u) | kMdpOpPeOverride;
    bool isDx = false;

    if (yuv) {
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
    programPipeAddresses(st, a, L, pipeHasMr);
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
                              bool blank, uint32_t bgArgb, uint32_t extraFlushMask) {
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
    st.lastCtl0L0 = ext[0][0];
    st.lastCtl0L1 = ext[1][0];
    const uint32_t lm0 = sm8550_dpu9::lmBase(0u);
    st.curLm0B3Op = st.io.rdMdp(st.io.cookie, lm0 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset);
    st.curLm0B4Op = st.io.rdMdp(st.io.cookie, lm0 + kLmBlendBase + 4u * kLmBlendStride + kLmBlendOpOffset);
}

static bool dpu9Start(void *ctx, uint32_t width, uint32_t height, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    hwLock();

    st->topo = {
        width ? width : kShengPanelWidth,
        height ? height : kShengPanelHeight,
        kShengPanelMixers,
    };
    if (!st->topo.valid()) { hwUnlock(); return false; }

#ifndef SHENG_DPU9_HOST_TEST
    if (!st->io.rdMdp) {
        if (!gKernelMmio.mapAll()) { hwUnlock(); return false; }
        st->io = {&gKernelMmio, kRdMdss, kWrMdss, kRdMdp, kWrMdp, kRdDsi, kWrDsi, kNowAbs, kFdtHbb, kBarrier};
    }
#else
    if (!st->io.rdMdp) { hwUnlock(); return false; }
#endif

    // Configure global MDSS UBWC 4.0 decoder registers with readback verification
    // (mainline msm_mdss_6x_setup_ubwc: MDSS+0x144/0x150/0x154).
    const uint32_t decVer = st->io.rdMdss(st->io.cookie, kMdssUbwcDecHwVer);
    const uint32_t fdtHbb = st->io.fdtHbb ? st->io.fdtHbb(st->io.cookie) : 0u;
    const uint32_t hbb = (fdtHbb >= 14u && fdtHbb <= 16u) ? fdtHbb : sm8550_dpu9::kUbwcDefaultHbb;
    st->ubwc = {sm8550_dpu9::kUbwcVersion, hbb, sm8550_dpu9::kUbwcDefaultSwizzle,
                1u, 1u, sm8550_dpu9::kUbwcMinAccLength};
    st->ubwcErrors.reset();
    st->ubwcReady = false;
    st->ubwcPipeMask = 0u;
    st->cscPipeMask = 0u;
    st->cpPipeMask = 0u;
    st->usedPipeMask = 0x3u;   // UEFI boot scans on VIG0 + VIG1
    st->usedMrMask = 0u;
    st->initedPipeMask = 0x3u; // VIG0 + VIG1 are pre-initialized by UEFI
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

    // Detect live UEFI DPU_MIXER_SOURCESPLIT (VIG1_OUT_XY.x == sliceWidth or LM1_OP_MODE BIT 31).
    const uint32_t vig0 = sm8550_dpu9::vigBase(0u);
    const uint32_t vig1 = sm8550_dpu9::vigBase(1u);
    const uint32_t lm0 = sm8550_dpu9::lmBase(0u);
    const uint32_t ctl0 = sm8550_dpu9::ctlBase(0u);
    const uint32_t vig1OutXy = st->io.rdMdp(st->io.cookie, vig1 + sm8550_dpu9::kSsppOutXy) & 0xffffu;
    const uint32_t lm0Op = st->io.rdMdp(st->io.cookie, lm0 + sm8550_dpu9::kLmOpMode);
    const uint32_t lm1Op = st->io.rdMdp(st->io.cookie, sm8550_dpu9::lmBase(1u) + sm8550_dpu9::kLmOpMode);
    st->bootLm0Op = lm0Op;
    st->bootLm1Op = lm1Op;
    st->bootLm0B3Op = st->io.rdMdp(st->io.cookie, lm0 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset);
    st->bootLm0B3Const = st->io.rdMdp(st->io.cookie, lm0 + kLmBlendBase + 3u * kLmBlendStride + kLmBlendConstAlphaOff);
    st->bootVig1OutXy = vig1OutXy;
    st->bootCtl0L0 = st->io.rdMdp(st->io.cookie, ctl0 + sm8550_dpu9::kCtlLayer0);
    st->bootCtl0L1 = st->io.rdMdp(st->io.cookie, ctl0 + sm8550_dpu9::kCtlLayer0 + 4u);
    st->srcSplit = (st->topo.mixers >= 2u) &&
                   (vig1OutXy == st->topo.sliceWidth() || (lm1Op & (1u << 31)) != 0u);

    // Snapshot live UEFI VIG0 format and QoS/LUT/CDP/CLK once for initializing VIG2..3 and DMA0..5.
    // Enforce BGRA8888 with ALPHA_ENABLE (BIT 8, 0x000237ff): UEFI BGRX splash (e.g. 0x236ff, ALPHA_ENABLE=0)
    // would otherwise force fg_alpha=0xff on DMA overlays staged at LM_BLEND4=0x600 (opaque black box over L0).
    const uint32_t liveFmt = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppSrcFormat) & ~(3u << 30);
    const uint32_t livePat = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppSrcUnpackPat);
    const uint32_t liveOp  = st->io.rdMdp(st->io.cookie, vig0 + sm8550_dpu9::kSsppSrcOpMode);
    st->bootVig0Fmt = liveFmt;
    st->bootVig0Op = liveOp;
    st->defaultBgraFmt = (liveFmt && ((liveFmt & 0x3ffffu) == 0x237ffu)) ? liveFmt : 0x000237ffu;
    st->defaultBgraPat = livePat ? livePat : 0x03020001u;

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

    st->refreshHz = (hz == 60u || hz == 90u || hz == 120u || hz == 144u) ? hz : kShengDefaultHz;
    st->started = true;
    st->blanked = false;
    st->hasLayout = false;
    st->pendingFlushMask = 0u;
    syncUbwcDiag();
    hwUnlock();
    return true;
}

static void dpu9Stop(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return;
    hwLock();
    st->started = false;
    st->hasLayout = false;
    st->ubwcReady = false;
    st->lmBlendInited = false;
    st->hasAppliedBg = false;
    st->ubwcPipeMask = 0u;
    st->cscPipeMask = 0u;
    st->cpPipeMask = 0u;
    st->usedPipeMask = 0u;
    st->usedMrMask = 0u;
    st->initedPipeMask = 0u;
    st->pendingFlushMask = 0u;
    const bool wake = st->busy.clearAll();
    syncUbwcDiag();
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
}

static bool dpu9CanScanout(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    sm8550_dpu9::rm::Plan plan{};
    return st && validateAndPlan(*st, layers, layerCount, plan);
}

static bool dpu9PresentWithBackground(void *ctx, const native_dpu::LayerDesc *layers,
                                      uint32_t layerCount, uint32_t backgroundArgb,
                                      bool fastFlip, uint64_t *outLatchHint) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    hwLock();
    if (!st->started) { hwUnlock(); return false; }

    const native_dpu::FetchLayout fl = native_dpu::FetchLayout::fromLayers(layers, layerCount, backgroundArgb);
    const bool dpActive = dpUsesDma45();
    const bool reusePlan = fastFlip && st->hasLayout && !st->blanked &&
                           fl.matches(st->lastLayout) &&
                           !(st->lastPlan.usesDma45 && dpActive);

    sm8550_dpu9::rm::Plan plan{};
    if (reusePlan) {
        plan = st->lastPlan;
    } else {
        if (!validateAndPlan(*st, layers, layerCount, plan)) {
            hwUnlock();
            return false;
        }
    }

    initLmBlendStages(*st);

    // Collect active surface keys for armed scanout-busy tracking.
    // Matches caihong PadDpuScanout.inc:3053-3056 (v404): ONLY block GPU writes on scaled layers
    // or UBWC companion descriptors (first != anchorPa); never block WindowServer's in-place '&BGA'
    // desktop or unscaled linear cursor layers, which would stall WindowServer up to 250 ms -> kIOReturnTimeout.
    native_dpu::SurfaceKey keys[native_dpu::kMaxLayers]{};
    uint32_t keyCount = 0u;
    bool anyUbwc = false;
    for (unsigned l = 0; l < layerCount && l < native_dpu::kMaxLayers; ++l) {
        if (!layers || !layers[l].active) continue;
        if (layers[l].ubwc.active) anyUbwc = true;
        const bool hasCompanion = layers[l].surface.anchorPa != 0u && layers[l].surface.first != 0u &&
                                  layers[l].surface.first != layers[l].surface.anchorPa;
        if (!layers[l].video.enabled() && (layers[l].geom.scaled() || hasCompanion)) {
            if (layers[l].surface.first || layers[l].surface.anchorPa) {
                keys[keyCount++] = layers[l].surface;
            }
        }
    }
    st->busy.arm(keys, keyCount);

    if (reusePlan) {
        // Same-layout fast flip: address writes + CTL_FLUSH only (2 passes: REC0 then REC1).
        uint32_t flushMask = 0u;
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.rect != 0u) continue;
            const bool pipeHasMr = (plan.mrPipeMask & (1u << a.pipe)) != 0u;
            programPipeAddresses(*st, a, layers[a.layer], pipeHasMr);
            if (layers[a.layer].ubwc.active) {
                observeAndClearPipeUbwcErrors(*st, a.pipe, true);
            }
            flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.rect != 1u) continue;
            programPipeAddresses(*st, a, layers[a.layer], true);
            flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
        const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
        st->io.barrier(st->io.cookie);
        st->io.wrMdp(st->io.cookie, ctl + sm8550_dpu9::kCtlFlush, flushMask);
        st->io.barrier(st->io.cookie);
        st->pendingFlushMask |= flushMask;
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

        programCtl0Mixers(*st, plan, plan.count == 0u, backgroundArgb, extraFlush);
        st->lastPlan = plan;
        st->lastLayout = fl;
        st->hasLayout = (plan.count != 0u);
        st->usedPipeMask = plan.pipeMask;
        st->usedMrMask = plan.mrPipeMask;
        ++st->fullPrograms;
    }

    if (anyUbwc) ++st->ubwcFlips;
    st->blanked = false;
    ++st->presents;
    if (outLatchHint && st->io.nowAbs) *outLatchHint = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    hwUnlock();
    return true;
}

static bool dpu9Present(void *ctx, const native_dpu::LayerDesc *layers,
                        uint32_t layerCount, bool fastFlip, uint64_t *outLatchHint) {
    return dpu9PresentWithBackground(ctx, layers, layerCount, 0u, fastFlip, outLatchHint);
}

static bool dpu9Blank(void *ctx, bool blankOn) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    hwLock();
    if (!st->started) { hwUnlock(); return false; }
    st->blanked = blankOn;
    bool wake = false;
    if (blankOn) {
        const sm8550_dpu9::rm::Plan empty{};
        uint32_t extraFlush = 0u;
        cleanupRemovedPipes(*st, 0u, 0u, dpUsesDma45(), extraFlush);
        programCtl0Mixers(*st, empty, true, 0u, extraFlush);
        st->lastPlan = empty;
        st->usedPipeMask = 0u;
        st->usedMrMask = 0u;
        st->hasLayout = false;
        wake = st->busy.clearAll();
    } else {
        st->hasLayout = false;
    }
    syncUbwcDiag();
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return true;
}

static bool dpu9PollLatched(void *ctx, uint64_t *outConfirmAbs) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    hwLock();
    if (!st->started) { hwUnlock(); return false; }
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    const uint32_t flush = st->io.rdMdp(st->io.cookie, ctl + sm8550_dpu9::kCtlFlush);
    if (flush & st->pendingFlushMask) {
        hwUnlock();
        return false;
    }
    const bool hadPending = (st->pendingFlushMask != 0u);
    if (hadPending) {
        st->pendingFlushMask = 0u;
        ++st->latches;
    }
    const bool wake = hadPending ? st->busy.promoteArmedToShown() : false;
    if (outConfirmAbs && st->io.nowAbs) *outConfirmAbs = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    hwUnlock();
    if (wake) notifyGpuScanoutReleased();
    return true;
}

static uint32_t dpu9FrameCounter(void *ctx) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st || !st->started || st->blanked || !st->io.rdMdp) return 0u;
    const uint32_t en1 = st->io.rdMdp(st->io.cookie, sm8550_dpu9::kIntf1Base + kIntfTimingEn);
    if ((en1 & 1u) == 0u) return 0u;
    const uint32_t fc1 = st->io.rdMdp(st->io.cookie, sm8550_dpu9::kIntf1Base + kIntfFrameCount);
    if (st->topo.mixers >= 2u) {
        const uint32_t en2 = st->io.rdMdp(st->io.cookie, sm8550_dpu9::kIntf2Base + kIntfTimingEn);
        if ((en2 & 1u) == 0u) return 0u;
        const uint32_t fc2 = st->io.rdMdp(st->io.cookie, sm8550_dpu9::kIntf2Base + kIntfFrameCount);
        if (!fc1 || !fc2) return 0u;
        return (int32_t(fc2 - fc1) >= 0) ? fc1 : fc2;
    }
    return fc1;
}

static void dpu9ReserveScanout(void *ctx, const native_dpu::SurfaceKey *keys, uint32_t count) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return;
    hwLock();
    st->busy.setPreparing(keys, count);
    hwUnlock();
}

static bool dpu9ScanoutBusy(void *ctx, uint64_t surfaceKey) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st && st->busy.isBusy(surfaceKey);
}

static void dpu9ScanoutReleased(void *ctx) {
    (void)ctx;
    notifyGpuScanoutReleased();
}

static uint32_t dpu9ActiveScanoutKeys(void *ctx, native_dpu::SurfaceKey *outKeys, uint32_t maxKeys) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return 0u;
    hwLock();
    const uint32_t n = st->busy.copyActive(outKeys, maxKeys);
    hwUnlock();
    return n;
}

static bool dpu9SetRefreshRate(void *ctx, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    if (hz != 60u && hz != 90u && hz != 120u && hz != 144u) return false;
    st->refreshHz = hz;
    return true;
}

static uint32_t dpu9GetRefreshRate(void *ctx) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st ? st->refreshHz : kShengDefaultHz;
}

static bool dpu9ScheduleVfpDcs(void *ctx, const uint8_t *packet, uint32_t length, uint32_t flags) {
    (void)flags;
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started || !packet || !length || length > 256u) return false;
    const uint32_t sched = sm8550_dpu9::computeVfpDcsSchedule(kNt36532eVpw, kNt36532eVbp,
                                                              st->topo.height, !st->blanked);
    if (!sched) return false;
    for (unsigned d = 0; d < st->topo.mixers && d < 2u; ++d) {
        st->io.wrDsi(st->io.cookie, d, kDsiDmaSchedCtrl, sched);
    }
    st->io.barrier(st->io.cookie);
    st->lastDsiSched = sched;
    ++st->vfpDcsCount;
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
};

UbwcRegistryEntry gUbwcEntries[kUbwcMaxEntries];
uint64_t gScanoutSlotPa[kScanoutMaxSlots];
uint32_t gUbwcEntryCount = 0u;
#ifndef SHENG_DPU9_HOST_TEST
IOLock *gUbwcLock = nullptr;

void ubwcLock() {
    if (!gUbwcLock) return;
    IOLockLock(gUbwcLock);
}
void ubwcUnlock() {
    if (!gUbwcLock) return;
    IOLockUnlock(gUbwcLock);
}
#else
void ubwcLock() {}
void ubwcUnlock() {}
#endif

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
#ifndef SHENG_DPU9_HOST_TEST
    // Retain BEFORE publishing into gUbwcEntries so a concurrent native_adreno_clear_ubwc_by_companion()
    // cannot release compDesc before our retain runs (eliminates post-unlock UAF race).
    if (compDesc) static_cast<IOMemoryDescriptor *>(compDesc)->retain();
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
            if (compDesc && e.compDesc == compDesc) { matched = true; break; }
            continue;
        }
        matched = true;
        if (e.compDesc == compDesc && e.totalBytes == totalBytes &&
            e.pixelOffset == pixelOffset && e.pixelPitch == pixelPitch &&
            e.flagPitch == flagPitch && e.users != UINT32_MAX) {
            if (!e.compDesc) ++e.users;
            ok = true;
        }
        break;
    }
    if (!matched && emptyIdx >= 0) {
        auto &e = gUbwcEntries[emptyIdx];
        e = {physical, compDesc, totalBytes, pixelOffset, pixelPitch, flagPitch, 1u};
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
}

// Called by ShengDp.cpp before external DP takes over DMA4/DMA5 on CTL_1.
// Synchronously detaches DMA4/DMA5 from CTL_0 (LM0/LM1) and waits for CTL_FLUSH clear.
void sheng_dpu9_release_dma45(void) {
    hwLock();
    if (!gDpu9.started) { hwUnlock(); return; }
    constexpr uint32_t kDma45PipeMask = (1u << 8) | (1u << 9);
    const bool hadDma45 = (gDpu9.usedPipeMask & kDma45PipeMask) != 0u;
    gDpu9.hasLayout = false;
    gDpu9.initedPipeMask &= ~kDma45PipeMask;
    if (!hadDma45) {
        gDpu9.usedMrMask &= ~kDma45PipeMask;
        gDpu9.ubwcPipeMask &= ~kDma45PipeMask;
        gDpu9.cpPipeMask &= ~kDma45PipeMask;
        hwUnlock();
        return;
    }

    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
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
            gDpu9.usedMrMask &= ~bit;
        }
        if (gDpu9.cpPipeMask & bit) {
            gDpu9.io.wrMdp(gDpu9.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, 0u);
            gDpu9.cpPipeMask &= ~bit;
        }
        if (gDpu9.ubwcPipeMask & bit) {
            resetPipeUbwcState(gDpu9, pi);
        }
    }

    const uint32_t dma45Flush = sm8550_dpu9::rm::ctlFlushBit(8u) | sm8550_dpu9::rm::ctlFlushBit(9u);
    const uint32_t mask = dma45Flush | kCtlFlushCtl | allLmFlushMask(gDpu9);
    gDpu9.io.barrier(gDpu9.io.cookie);
    gDpu9.io.wrMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlFlush, mask);
    gDpu9.io.barrier(gDpu9.io.cookie);

    for (unsigned t = 0; t < 35u; ++t) {
        if ((gDpu9.io.rdMdp(gDpu9.io.cookie, ctl + sm8550_dpu9::kCtlFlush) & dma45Flush) == 0u) break;
#ifndef SHENG_DPU9_HOST_TEST
        IOSleep(1);
#endif
    }

    gDpu9.usedPipeMask &= ~kDma45PipeMask;
    gDpu9.pendingFlushMask &= ~dma45Flush;
    ++gDpu9.dma45Releases;
    hwUnlock();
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
        if (e.physical == anchor_pa) {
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
        if (e.physical == anchor_pa) {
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

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const IOMemoryDescriptor *comp_desc, bool cur_active) {
#else
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const void *comp_desc, bool cur_active) {
#endif
    if (!anchor_pa) return !cur_active;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return !cur_active;
#endif
    bool found = false;
    const void *cur = nullptr;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa) {
            found = true;
            cur = e.compDesc;
            break;
        }
    }
    ubwcUnlock();
    return (found == cur_active) && (!found || cur == comp_desc);
}

void sheng_dpu9_backend_probe(void) {
#ifndef SHENG_DPU9_HOST_TEST
    unsigned enabled = 1u;
    if (PE_parse_boot_argn("dpu9", &enabled, sizeof(enabled)) && enabled == 0u) return;
    unsigned scanout = 2u;
    PE_parse_boot_argn("dpu-scanout", &scanout, sizeof(scanout));
    if (scanout < 2u) return;
    if (!gUbwcLock) gUbwcLock = IOLockAlloc();
    if (!gDpu9HwLock) gDpu9HwLock = IOLockAlloc();
    unsigned ubwcMode = 2u;
    PE_parse_boot_argn("dpu-ubwc", &ubwcMode, sizeof(ubwcMode));
    if (ubwcMode <= 2u) {
        __atomic_store_n(&native_dpu9_ubwc_mode, int32_t(ubwcMode), __ATOMIC_RELEASE);
    }
    if (!native_dpu_register_backend) {
        native_dpu9_stats[0] = -1;
        return;
    }
    const int rc = native_dpu_register_backend(&gShengDpu9Ops);
    native_dpu9_stats[0] = (rc == 0) ? 1 : -2;
#endif
}

const NativeDpuBackendOps *sheng_dpu9_backend_ops(void) {
    return &gShengDpu9Ops;
}
}
