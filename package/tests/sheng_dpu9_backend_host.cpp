// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test for package/ShengDpu9Backend.cpp against GopFramebuffer NativeDpuBackend.h
// and UniXNU-sm8550-common Sm8550Dpu9*.h.
#define SHENG_DPU9_HOST_TEST 1
#include "../ShengDpu9Backend.cpp"

extern "C" bool sheng_dp_dpu_is_active(void) { return false; }

#include <cassert>
#include <cstdio>
#include <unordered_map>

namespace {

struct MockRegs {
    std::unordered_map<uint32_t, uint32_t> mdss;
    std::unordered_map<uint32_t, uint32_t> mdp;
    std::unordered_map<uint32_t, uint32_t> dsi[2];
    uint64_t ticks = 1000u;
    uint32_t hbb = 15u;
    uint32_t barriers = 0u;
};

uint32_t mRdMdss(void *c, uint32_t o) { auto *m = static_cast<MockRegs *>(c); return m->mdss[o]; }
void     mWrMdss(void *c, uint32_t o, uint32_t v) { static_cast<MockRegs *>(c)->mdss[o] = v; }
uint32_t mRdMdp(void *c, uint32_t o) { auto *m = static_cast<MockRegs *>(c); return m->mdp[o]; }
void     mWrMdp(void *c, uint32_t o, uint32_t v) { static_cast<MockRegs *>(c)->mdp[o] = v; }
uint32_t mRdDsi(void *c, unsigned i, uint32_t o) { return static_cast<MockRegs *>(c)->dsi[i][o]; }
void     mWrDsi(void *c, unsigned i, uint32_t o, uint32_t v) { static_cast<MockRegs *>(c)->dsi[i][o] = v; }
uint64_t mNow(void *c) { return ++static_cast<MockRegs *>(c)->ticks; }
uint32_t mHbb(void *c) { return static_cast<MockRegs *>(c)->hbb; }
void     mBar(void *c) { ++static_cast<MockRegs *>(c)->barriers; }

} // namespace

int main() {
    MockRegs mock;
    // Live bootloader MDSS_UBWC_DEC_HW_VERSION = UBWC 4.3 (0x40030001), FDT overrides HBB to 15.
    mock.mdss[kMdssUbwcDecHwVer] = 0x40030001u;
    mock.mdss[kMdssUbwcStaticReg] = 0u;
    mock.mdss[kMdssUbwcCtrl2Reg] = 0u;
    mock.mdss[kMdssUbwcPredModeReg] = 0u;
    mock.mdp[sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppSrcFormat] = 0x237ffu;
    mock.mdp[sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppSrcUnpackPat] = 0x03020001u;

    gDpu9.io = {&mock, mRdMdss, mWrMdss, mRdMdp, mWrMdp, mRdDsi, mWrDsi, mNow, mHbb, mBar};
    const NativeDpuBackendOps *ops = sheng_dpu9_backend_ops();
    assert(nativeDpuBackendOpsValid(ops));
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(gDpu9.topo.mixers == 2u && gDpu9.topo.sliceWidth() == 1524u);
    assert(gDpu9.ubwc.highestBankBit == 15u);
    assert(native_dpu_ubwc_ready() && native_adreno_dpu_ubwc_ready());
    assert(native_dpu_ubwc_hbb() == 15u);
    // Mainline msm_mdss_6x_setup_ubwc(): swizzle=6 | bank_spread=1<<3 | (hbb-13)=2<<4 | macrotile=1<<12
    assert(mock.mdss[kMdssUbwcStaticReg] == (6u | (1u << 3) | (2u << 4) | (1u << 12)));
    assert(mock.mdss[kMdssUbwcCtrl2Reg] == 2u);
    assert(mock.mdss[kMdssUbwcPredModeReg] == 1u);

    // 1. Fullscreen BGRA layer + overlay SmartDMA-eligible layer.
    native_dpu::LayerDesc layers[2]{};
    layers[0].active = true;
    layers[0].mrEligible = true;
    layers[0].format = native_dpu::kFmtBgra8;
    layers[0].stride = 3048u * 4u;
    layers[0].iova = 0x10000000u;
    layers[0].geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    layers[0].surface = {0x900000000ull, 0x900800000ull, 0x901000000ull, 0x10000000u, 6048u, 1u};

    layers[1].active = true;
    layers[1].mrEligible = true;
    layers[1].format = native_dpu::kFmtL10r;
    layers[1].stride = 400u * 4u;
    layers[1].iova = 0x12000000u;
    layers[1].geom = {0, 0, 400, 200, 100, 100, 400, 200};
    layers[1].surface = {0x902000000ull, 0x902040000ull, 0x902080000ull, 0x12000000u, 80u, 2u};

    assert(ops->canScanout(ops->context, layers, 2u));
    uint64_t hint = 0u;
    assert(ops->present(ops->context, layers, 2u, false, &hint));
    assert(hint > 1000u && gDpu9.fullPrograms == 1u && gDpu9.fastFlips == 0u);
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));

    // Pending flush prevents early latch; clearing CTL_FLUSH latches and updates activeScanoutKeys.
    uint64_t confirm = 0u;
    assert(!ops->pollLatched(ops->context, &confirm));
    mock.mdp[sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush] = 0u;
    assert(ops->pollLatched(ops->context, &confirm));
    assert(confirm > hint && gDpu9.latches == 1u);
    native_dpu::SurfaceKey live[4]{};
    assert(ops->activeScanoutKeys(ops->context, live, 4u) == 2u);

    // 2. Same-layout fast flip updates addresses without full program.
    layers[0].iova = 0x14000000u;
    assert(ops->present(ops->context, layers, 2u, true, &hint));
    assert(gDpu9.fastFlips == 1u && gDpu9.fullPrograms == 1u);

    // 3. Scaled NV12 video layer with CSC10 + QSEED4 v3.2.
    native_dpu::LayerDesc vid{};
    vid.active = true;
    vid.format = native_dpu::kFmtNv12Video;
    vid.iova = 0x20000000u;
    vid.geom = {0, 0, 1920, 1080, 0, 0, 3048, 2032};
    vid.video = {0u, 1920u * 1088u, 1920u, 1920u, 1920u * 1088u * 3u / 2u, 709u, false, false, 0u};
    vid.surface = {0x910000000ull, 0x910100000ull, 0x910200000ull, 0x20000000u, 768u, 3u};
    assert(ops->canScanout(ops->context, &vid, 1u));
    assert(ops->present(ops->context, &vid, 1u, false, &hint));
    assert(gDpu9.fullPrograms == 2u);
    assert(mock.mdp[sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppCsc10Offset] == 3u);
    assert((mock.mdp[sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppQseed4OpMode] & 1u) == 1u);

    // 4. Fence query delegates to GopFramebuffer OPT-E1 (native_adreno_surface_fence),
    //    refresh rate, VFP-scheduled DCS, and blank/stop.
    assert(ops->querySurfaceFences == nullptr);
    assert(ops->setRefreshRate(ops->context, 144u) && ops->getRefreshRate(ops->context) == 144u);
    assert(!ops->setRefreshRate(ops->context, 75u));

    const uint8_t dcs[2] = {0x51u, 0xffu};
    assert(ops->scheduleVfpDcs(ops->context, dcs, sizeof(dcs), 0u));
    const uint32_t wantSched = (1u << 28) | (kNt36532eVpw + kNt36532eVbp + 2032u + 1u);
    assert(mock.dsi[0][kDsiDmaSchedCtrl] == wantSched && mock.dsi[1][kDsiDmaSchedCtrl] == wantSched);

    // 5. Mainline UBWC 4.0 fullscreen BGRA scanout (3048x2032) + registry hooks + return to linear.
    native_dpu::LayerDesc ubwcLayer{};
    ubwcLayer.active = true;
    ubwcLayer.mrEligible = false;
    ubwcLayer.format = native_dpu::kFmtBgra8;
    ubwcLayer.stride = 12288u;
    ubwcLayer.iova = 0x30000000u;
    ubwcLayer.geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    ubwcLayer.ubwc = {true, 98304u, 12288u, 192u, 25067520u};
    ubwcLayer.surface = {0x920000000ull, 0x920800000ull, 0x921000000ull, 0x30000000u, 6120u, 4u};
    assert(ops->canScanout(ops->context, &ubwcLayer, 1u));
    assert(ops->present(ops->context, &ubwcLayer, 1u, false, &hint));
    const uint32_t v0 = sm8550_dpu9::vigBase(0u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc0Addr] == 0x30000000u + 98304u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc1Addr] == 0u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc2Addr] == 0x30000000u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc3Addr] == 0u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcYstride0] == 12288u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcYstride1] == 192u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcFormat] == 0x800237ffu);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcUnpackPat] == 0x03010002u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] == (1u << 30));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppFetchConfig] == (0x87u | (2u << 18)));
    assert((mock.mdp[v0 + sm8550_dpu9::kSsppSrcOpMode] & (kMdpOpBwcEn | kMdpOpPeOverride)) == (kMdpOpBwcEn | kMdpOpPeOverride));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcSize] == ((2032u << 16) | 1524u));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcImgSize] == ((2032u << 16) | 3048u));
    assert(mock.mdp[v0 + kSsppSwPixExtC0Req] == ((2032u << 16) | 1524u));
    assert(native_dpu9_ubwc_diag[5] == 1u);

    // UBWC fast flip updates addresses only.
    ubwcLayer.iova = 0x32000000u;
    assert(ops->present(ops->context, &ubwcLayer, 1u, true, &hint));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc0Addr] == 0x32000000u + 98304u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc2Addr] == 0x32000000u);
    assert(native_dpu9_ubwc_diag[5] == 2u);

    // Switching back to linear clears UBWC pipe state.
    assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] == 0u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppFetchConfig] == 0x87u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcYstride1] == 0u);
    assert((mock.mdp[v0 + sm8550_dpu9::kSsppSrcOpMode] & kMdpOpBwcEn) == 0u);

    // Registry + DPUQ slot hooks (internal slots 0..3 and external DP slots 4..6).
    native_dpu_set_scanout_slot(0u, 0x930000000ull);
    native_dpu_set_scanout_slot(4u, 0x950000000ull);
    native_dpu_set_scanout_slot(6u, 0x960000000ull);
    assert(native_adreno_is_dpu_scanout_surface(0x930000000ull));
    assert(native_adreno_is_dpu_scanout_surface(0x950000000ull));
    assert(native_adreno_is_dpu_scanout_surface(0x960000000ull));
    assert(!native_adreno_is_dpu_scanout_surface(0x940000000ull));
    assert(native_adreno_note_ubwc_surface(0x930000000ull, 25067520u, 98304u, 12288u, 192u));
    void *compOut = nullptr;
    uint32_t uTotal = 0, uOff = 0, uPitch = 0, uFlag = 0;
    assert(native_dpu_retain_ubwc_companion(0x930000000ull, &compOut, &uTotal, &uOff, &uPitch, &uFlag));
    assert(compOut == nullptr && uTotal == 25067520u && uOff == 98304u && uPitch == 12288u && uFlag == 192u);
    assert(native_dpu_ubwc_companion_matches(0x930000000ull, nullptr, true));
    native_adreno_clear_ubwc_surface(0x930000000ull);
    assert(native_dpu_ubwc_companion_matches(0x930000000ull, nullptr, false));

    int dummyComp = 0;
    assert(native_adreno_note_ubwc_companion(0x931000000ull, &dummyComp, 25067520u, 98304u, 12288u, 192u));
    assert(native_dpu_retain_ubwc_companion(0x931000000ull, &compOut, &uTotal, &uOff, &uPitch, &uFlag));
    assert(compOut == &dummyComp);
    assert(native_dpu_ubwc_companion_matches(0x931000000ull, &dummyComp, true));
    assert(!native_dpu_ubwc_companion_matches(0x931000000ull, nullptr, true));
    native_adreno_clear_ubwc_by_companion(&dummyComp);
    assert(native_dpu_ubwc_companion_matches(0x931000000ull, &dummyComp, false));
    native_dpu_set_scanout_slot(0u, 0u);
    native_dpu_set_scanout_slot(4u, 0u);
    native_dpu_set_scanout_slot(6u, 0u);
    assert(!native_adreno_is_dpu_scanout_surface(0x930000000ull));
    assert(!native_adreno_is_dpu_scanout_surface(0x950000000ull));
    assert(!native_adreno_is_dpu_scanout_surface(0x960000000ull));

    assert(ops->blank(ops->context, true));
    assert(!ops->scanoutBusy(ops->context, layers[0].surface.first));
    ops->stop(ops->context);
    assert(!gDpu9.started && !native_dpu_ubwc_ready());

    // 6. Verify UBWC 4.0 (0x40000000) maps ctrl2=2 (not 3).
    mock.mdss[kMdssUbwcDecHwVer] = 0x40000000u;
    mock.hbb = 16u;
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(native_dpu_ubwc_ready());
    assert(native_dpu_ubwc_hbb() == 16u);
    assert(mock.mdss[kMdssUbwcStaticReg] == 0x103eu);
    assert(mock.mdss[kMdssUbwcCtrl2Reg] == 2u);
    assert(mock.mdss[kMdssUbwcPredModeReg] == 1u);
    ops->stop(ops->context);

    // 7. Owned UBWC companion lifecycle, descriptor refcount/prepare balance, alias PA collision, and layout guards.
    {
        struct MockCompDesc {
            uint64_t pa = 0u;
            int refs = 0;
            int prepares = 0;
            bool failPrepare = false;
        };
        gHostCompPaFn = [](void *p) -> uint64_t { return static_cast<MockCompDesc *>(p)->pa; };
        gHostCompRetainFn = [](void *p) { ++static_cast<MockCompDesc *>(p)->refs; };
        gHostCompReleaseFn = [](void *p) {
            auto *d = static_cast<MockCompDesc *>(p);
            assert(d->refs > 0);
            --d->refs;
        };
        gHostCompPrepareFn = [](void *p) -> bool {
            auto *d = static_cast<MockCompDesc *>(p);
            if (d->failPrepare) return false;
            ++d->prepares;
            return true;
        };

        const uint64_t ownerA = 101u, ownerB = 202u;
        const uint64_t anchor = 0xa8000000ull;
        MockCompDesc compA{0xb1000000ull, 0, 0, false};
        MockCompDesc compB{0xb2000000ull, 0, 0, false};
        MockCompDesc compC{0xb3000000ull, 0, 0, false};
        MockCompDesc compAliasA{0xb1000000ull, 0, 0, false}; // distinct descriptor, same PA as compA
        MockCompDesc compZeroPa{0u, 0, 0, false};
        uint32_t outBytes = 0, outOff = 0, outPitch = 0, outFlag = 0;
        void *outComp = nullptr;
        const uint32_t m0 = 0x10000u, m1 = 3072u, m2 = 256u, total = m0 + m1 * 2048u;

        assert(native_adreno_ubwc_companion_state_ready());
        // Zero owner, zero generation, or failed PA query rejected with zero retained ref leak.
        assert(!native_adreno_note_ubwc_companion_pending_owned(0u, anchor, &compA, total, m0, m1, m2, 1u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 0u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compZeroPa, total, m0, m1, m2, 1u));
        assert(!native_adreno_note_ubwc_companion(anchor, &compZeroPa, total, m0, m1, m2));
        assert(compA.refs == 0 && compZeroPa.refs == 0);

        // Store pending (ownerA, anchor, compA, gen=1): retained once, invisible to query/retain/ready/matches.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 1u));
        assert(compA.refs == 1);
        assert(!native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2));
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        assert(!native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && !outComp);
        assert(!native_dpu_ubwc_companion_matches(anchor, &compA, true));
        assert(native_dpu_ubwc_companion_matches(anchor, nullptr, false));

        // Cross-owner replace / commit / invalidate rejected; same (ownerA, gen=1) with different compDesc rejected.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerB, anchor, &compB, total, m0, m1, m2, 1u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compC, total, m0, m1, m2, 1u));
        assert(compB.refs == 0 && compC.refs == 0 && compA.refs == 1);
        assert(!native_adreno_commit_ubwc_companion_owned(ownerB, anchor, &compA, 1u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compB, 1u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 99u));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerB, anchor, &compA, 1u));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compB, 1u));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compA, 99u));

        // Matching 4-tuple commit -> now visible to query, retain, ready-hook, and matches.
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 1u));
        assert(native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compB.pa, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor + 4096u, compA.pa, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(0u, compA.pa, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, 0u, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compA.pa, total + 4096u, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0 + 4096u, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1 + 256u, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2 + 64u));

        // Distinct descriptor with identical PA on another anchor rejected (true PA-collision test).
        assert(&compAliasA != &compA && compAliasA.pa == compA.pa);
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor + 0x100000ull, &compAliasA, total, m0, m1, m2, 5u));
        assert(!native_adreno_note_ubwc_companion(anchor + 0x100000ull, &compAliasA, total, m0, m1, m2));
        assert(compAliasA.refs == 0);

        // Null out_comp must be rejected without leaking a retain or prepare.
        assert(!native_dpu_retain_ubwc_companion(anchor, nullptr, &outBytes, &outOff, &outPitch, &outFlag));
        assert(compA.refs == 1 && compA.prepares == 0);

        // Failed prepare() must release the temporary caller retain and fail cleanly.
        compA.failPrepare = true;
        assert(!native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && !outComp);
        assert(compA.refs == 1 && compA.prepares == 0);
        compA.failPrepare = false;

        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag) && outBytes == total);
        assert(native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && outComp == &compA);
        assert(compA.refs == 2 && compA.prepares == 1);
        gHostCompReleaseFn(outComp); // caller drops its retained reference
        assert(compA.refs == 1);
        assert(native_dpu_ubwc_companion_matches(anchor, &compA, true));

        // Higher-gen same-descriptor layout-changing replacement must be rejected (prevents stale cached layout).
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total + 4096u, m0, m1, m2, 2u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0 + 4096u, m1, m2, 2u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1 + 256u, m2, 2u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2 + 64u, 2u));
        assert(compA.refs == 1 && native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2));

        // Same-descriptor higher-gen replacement with identical layout resets ready=false while keeping refcount=1.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 2u));
        assert(compA.refs == 1 && !native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2));
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 2u));
        assert(native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2));

        // Replace by same owner with distinct descriptor (compB, gen=3): releases compA, retains compB, invisible until commit.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1, m2, 3u));
        assert(compA.refs == 0 && compB.refs == 1);
        assert(!native_adreno_ubwc_companion_ready(anchor, compA.pa, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compB.pa, total, m0, m1, m2));
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compA, 2u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 2u));
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compB, 3u));
        assert(native_adreno_ubwc_companion_ready(anchor, compB.pa, total, m0, m1, m2));
        assert(native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && outComp == &compB);
        gHostCompReleaseFn(outComp);
        assert(compB.refs == 1);

        // Stale pending registration (gen=2 < current gen=3) must NOT overwrite or hide gen=3.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 2u));
        assert(compA.refs == 0 && compB.refs == 1);
        // Identical tuple with conflicting layout metadata rejected; exact parity stays idempotent & Ready.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total + 4096u, m0, m1, m2, 3u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0 + 4096u, m1, m2, 3u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1 + 256u, m2, 3u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1, m2 + 64u, 3u));
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1, m2, 3u));
        assert(compB.refs == 1 && native_adreno_ubwc_companion_ready(anchor, compB.pa, total, m0, m1, m2));

        // Matching 4-tuple invalidate removes gen=3 and releases compB cleanly.
        assert(native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compB, 3u));
        assert(compB.refs == 0);
        assert(!native_adreno_ubwc_companion_ready(anchor, compB.pa, total, m0, m1, m2));

        // Clear-by-companion removes a truly PENDING owned entry and releases its descriptor.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 4u));
        assert(compA.refs == 1 && !native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        native_adreno_clear_ubwc_by_companion(&compA);
        assert(compA.refs == 0 && !native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 4u));

        // Legacy clear_ubwc_by_anchor() and legacy note_ubwc_companion() must not remove/overwrite owned entries.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 5u));
        assert(!native_adreno_note_ubwc_companion(anchor, &compC, total, m0, m1, m2));
        assert(compC.refs == 0);
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 5u));
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        // Clear-by-companion removes the committed owned entry cleanly.
        native_adreno_clear_ubwc_by_companion(&compA);
        assert(compA.refs == 0 && !native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));

        // Legacy clear_ubwc_by_anchor() removes unowned (ownerId == 0) companion entries, but preserves direct surfaces.
        assert(native_adreno_note_ubwc_companion(anchor, &compC, total, m0, m1, m2));
        assert(compC.refs == 1 && native_adreno_ubwc_companion_ready(anchor, compC.pa, total, m0, m1, m2));
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(compC.refs == 0 && !native_adreno_ubwc_companion_ready(anchor, compC.pa, total, m0, m1, m2));
        assert(native_adreno_note_ubwc_surface(anchor, total, m0, m1, m2));
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        native_adreno_clear_ubwc_surface(anchor);
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));

        // Full capacity (64 entries): 65th insert fails cleanly with zero ref leak.
        MockCompDesc capDescs[kUbwcMaxEntries + 1u]{};
        for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
            capDescs[i].pa = 0xc0000000ull + uint64_t(i) * 0x10000ull;
            assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, 0xd0000000ull + uint64_t(i) * 0x10000ull,
                                                                   &capDescs[i], total, m0, m1, m2, uint64_t(i + 1u)));
            assert(capDescs[i].refs == 1);
        }
        capDescs[kUbwcMaxEntries].pa = 0xcff00000ull;
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, 0xdff00000ull,
                                                                &capDescs[kUbwcMaxEntries], total, m0, m1, m2, 999u));
        assert(capDescs[kUbwcMaxEntries].refs == 0);
        for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
            assert(native_adreno_invalidate_ubwc_companion_owned(ownerA, 0xd0000000ull + uint64_t(i) * 0x10000ull,
                                                                 &capDescs[i], uint64_t(i + 1u)));
            assert(capDescs[i].refs == 0);
        }
        assert(compA.refs == 0 && compB.refs == 0 && compC.refs == 0 && compAliasA.refs == 0 && compZeroPa.refs == 0);
        gHostCompPaFn = nullptr;
        gHostCompRetainFn = nullptr;
        gHostCompReleaseFn = nullptr;
        gHostCompPrepareFn = nullptr;
    }

    std::printf("PASS: ShengDpu9Backend host test (2-LM 3048x2032, mainline UBWC 4.0/4.3 HBB/ctrl2/pred/WZYX/PE, registry hooks, owned UBWC companion lifecycle, multi-layer, fast-flip, NV12+QSEED4, VFP DCS)\n");
    return 0;
}
