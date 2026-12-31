// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test for package/ShengDpu9Backend.cpp (ABI v2 multi-layer + mainline lifetime guards)
// against GopFramebuffer NativeDpuBackend.h and UniXNU-sm8550-common Sm8550Dpu9*.h.
#define SHENG_DPU9_HOST_TEST 1
#include <array>
#include <cassert>
#include <cstdint>
#include <memory>

// The presentation clock is available even before start and outside hwLock.
// Advance at hardware boundaries, independently of the number of clock reads.
static constexpr uint64_t kTicksPerUs = 24;
static uint64_t presentTicks, lockDelayTicks, flushDelayTicks;
static uint64_t mach_absolute_time() { return presentTicks; }
struct IOLock { bool held; };
static IOLock locks[2]{};
static void absolutetime_to_nanoseconds(uint64_t ticks, uint64_t *ns) {
    assert(!locks[1].held);
    *ns = ticks * 1000u / kTicksPerUs;
}
static unsigned allocCalls, failAlloc, frees, registrations;
static IOLock *IOLockAlloc() {
    const unsigned index = allocCalls++;
    assert(index < 2u);
    return index == failAlloc ? nullptr : &locks[index];
}
static void IOLockFree(IOLock *lock) { assert(lock == &locks[0] && !lock->held); ++frees; }
static void IOLockLock(IOLock *lock) {
    assert(lock && !lock->held);
    if (lock == &locks[1]) presentTicks += lockDelayTicks;
    lock->held = true;
}
static void IOLockUnlock(IOLock *lock) {
    assert(lock && lock->held);
    lock->held = false;
    presentTicks += kTicksPerUs;
}
#include "../ShengDpu9Backend.cpp"

static bool gHostDpActive = false;
extern "C" bool sheng_dp_dpu_is_active(void) { return gHostDpActive; }

static bool gHostMmioAllow = true;
static bool gHostClocksGated = false;
static uint32_t gHostMmioActive = 0u;
static bool gAuditReady = true;
extern "C" bool sheng_display_standby_mmio_ready(void) {
    assert(gHostMmioActive == 1u);
    return gAuditReady;
}
static uint32_t gHostMmioEnters = 0u;
static uint32_t gHostMmioExits = 0u;
static uint32_t gHostMmioDenied = 0u;
static uint32_t gHostMmioAccesses = 0u;

extern "C" bool sheng_display_standby_clocks_gated(void) {
    return gHostClocksGated;
}

extern "C" bool sheng_display_standby_mmio_enter(void) {
    presentTicks += kTicksPerUs;
    if (!gHostMmioAllow) {
        ++gHostMmioDenied;
        return false;
    }
    ++gHostMmioEnters;
    ++gHostMmioActive;
    return true;
}

extern "C" void sheng_display_standby_mmio_exit(void) {
    presentTicks += 2 * kTicksPerUs;
    assert(gHostMmioActive > 0u);
    --gHostMmioActive;
    ++gHostMmioExits;
}

#include <cstdio>
#include <unordered_map>

extern "C" int native_dpu_register_backend(const NativeDpuBackendOps *ops) {
    assert(ops && gUbwcLock && gDpu9HwLock && ops == sheng_dpu9_backend_ops());
    ++registrations;
    return 0;
}

static unsigned gGpuWakes = 0u;
extern "C" void native_adreno_scanout_released(void) {
    assert(!gDpu9HwLock->held);
    assert(gHostMmioActive == 0u);
    assert((__atomic_load_n(&gDpu9.busy.seq, __ATOMIC_ACQUIRE) & 1u) == 0u);
    ++gGpuWakes;
}

namespace {

constexpr uint32_t kCtlFlushOff = sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush;
constexpr uint32_t kCtlNonSsppBits = kCtlFlushCtl | kCtlFlushLm0 | kCtlFlushLm1;

struct LatchEvent {
    uint64_t atNs = 0u;
    uint32_t clearMask = 0u;
    bool fired = false;
};

struct MockRegs {
    std::unordered_map<uint32_t, uint32_t> mdss;
    std::unordered_map<uint32_t, uint32_t> mdp;
    std::unordered_map<uint32_t, uint32_t> dsi[2];
    uint64_t nowNs = 1000000000ull;
    uint64_t sleepStepNs = 1000000ull;
    uint32_t sleepCalls = 0u;
    void (*duringSleep)(MockRegs &) = nullptr;
    uint32_t hbb = 15u;
    uint32_t barriers = 0u;
    uint64_t expectBusyOnFlush = 0u;
    bool flushSawBusy = false;
    LatchEvent events[4]{};
    unsigned eventCount = 0u;
    uint32_t ctlFlushReads = 0u;
    unsigned mdpWrites = 0u;
    uint32_t firstWrites[2]{};
    uint32_t vig1OutXyReads = 0u;
    uint32_t clearOnCtlFlushRead = 0u;
    uint64_t clearOnReadMinNs = 0ull;
    uint32_t deferredSchedCount = 0u;
    uint32_t deferredCancelCount = 0u;
    uint64_t deferredSchedEpoch = 0u;
    uint32_t deferredSchedDelayMs = 0u;

    void hwLatchClear(uint32_t mask) {
        mdp[kCtlFlushOff] &= ~mask;
    }

    void hwLatchClearAll() {
        mdp[kCtlFlushOff] = 0u;
    }

    void fireDueEvents() {
        for (unsigned i = 0u; i < eventCount; ++i) {
            if (!events[i].fired && nowNs >= events[i].atNs) {
                events[i].fired = true;
                hwLatchClear(events[i].clearMask);
            }
        }
    }
};

uint32_t mRdMdss(void *c, uint32_t o) {
    assert(gHostMmioActive == 1u);
    ++gHostMmioAccesses;
    auto *m = static_cast<MockRegs *>(c);
    return m->mdss[o];
}
void mWrMdss(void *c, uint32_t o, uint32_t v) {
    assert(gHostMmioActive == 1u);
    ++gHostMmioAccesses;
    static_cast<MockRegs *>(c)->mdss[o] = v;
}
uint32_t mRdMdp(void *c, uint32_t o) {
    assert(gHostMmioActive == 1u);
    ++gHostMmioAccesses;
    auto *m = static_cast<MockRegs *>(c);
    // Keep the W1C write visible for assertions without reporting it as a new fault.
    if (m->mdp[o] == kUbwcErrClearBit) {
        for (unsigned p = 0; p < sm8550_dpu9::kPipeCount; ++p) {
            const uint32_t base = sm8550_dpu9::ssppBase(p);
            if (o == base + sm8550_dpu9::kSsppUbwcErrorStatus || o == base + kSsppUbwcMetaErr) return 0u;
        }
    }
    if (o == sm8550_dpu9::vigBase(1u) + sm8550_dpu9::kSsppOutXy) ++m->vig1OutXyReads;
    if (o == kCtlFlushOff) {
        ++m->ctlFlushReads;
        m->fireDueEvents();
        if (m->clearOnCtlFlushRead != 0u && m->ctlFlushReads >= m->clearOnCtlFlushRead &&
            m->nowNs >= m->clearOnReadMinNs) {
            m->hwLatchClearAll();
            m->clearOnCtlFlushRead = 0u;
        }
    }
    return m->mdp[o];
}
void mWrMdp(void *c, uint32_t o, uint32_t v) {
    assert(gHostMmioActive == 1u);
    ++gHostMmioAccesses;
    auto *m = static_cast<MockRegs *>(c);
    if (m->mdpWrites < 2u) m->firstWrites[m->mdpWrites] = o;
    ++m->mdpWrites;
    if (o == kCtlFlushOff) {
        presentTicks += flushDelayTicks;
        if (v != 0u && m->expectBusyOnFlush != 0u) {
            assert(gDpu9.busy.isBusy(m->expectBusyOnFlush));
            m->flushSawBusy = true;
        }
        // Hardware CTL_FLUSH is write-1-to-set; bits clear only via simulated hardware latch.
        m->mdp[o] |= v;
        return;
    }
    m->mdp[o] = v;
}
uint32_t mRdDsi(void *c, unsigned i, uint32_t o) {
    assert(gHostMmioActive == 1u);
    ++gHostMmioAccesses;
    return static_cast<MockRegs *>(c)->dsi[i][o];
}
void mWrDsi(void *c, unsigned i, uint32_t o, uint32_t v) {
    assert(gHostMmioActive == 1u);
    ++gHostMmioAccesses;
    static_cast<MockRegs *>(c)->dsi[i][o] = v;
}
// Non-identity 24 MHz Mach timebase (24 ticks per microsecond) so missing nsToAbs conversion fails tests.
constexpr uint64_t kMockTicksPerNsNum = 24ull;
constexpr uint64_t kMockTicksPerNsDen = 1000ull;
uint64_t mNsToAbs(void *, uint64_t ns) {
    return (ns * kMockTicksPerNsNum + (kMockTicksPerNsDen - 1ull)) / kMockTicksPerNsDen;
}
uint64_t mNow(void *c) { return mNsToAbs(c, static_cast<MockRegs *>(c)->nowNs); }
uint32_t mHbb(void *c) { return static_cast<MockRegs *>(c)->hbb; }
void     mBar(void *c) { ++static_cast<MockRegs *>(c)->barriers; }
void     mSleepMs(void *c, uint32_t ms) {
    assert(!gDpu9HwLock->held);
    assert(gHostMmioActive == 0u);
    auto *m = static_cast<MockRegs *>(c);
    ++m->sleepCalls;
    m->nowNs += uint64_t(ms) * m->sleepStepNs;
    if (m->duringSleep) m->duringSleep(*m);
    // Do NOT fire events in sleepMs; fireDueEvents runs on mRdMdp so post-sleep and final-poll reads are exercised.
}
void     mSchedDeferred(void *c, uint64_t epoch, uint32_t delayMs) {
    auto *m = static_cast<MockRegs *>(c);
    ++m->deferredSchedCount;
    m->deferredSchedEpoch = epoch;
    m->deferredSchedDelayMs = delayMs;
}
void     mCancelDeferred(void *c) {
    auto *m = static_cast<MockRegs *>(c);
    ++m->deferredCancelCount;
    m->deferredSchedEpoch = 0u;
}

} // namespace

using DpuSnapshot = std::array<uint64_t, 43>;

static DpuSnapshot dpuSnapshot() {
    DpuSnapshot s;
    s.fill(UINT64_MAX);
    assert(sheng_dpu_snapshot_v1(s.data(), s.size()) == 1);
    assert(s[0] == s[1] + s[2] + s[3] + s[4] + s[5] + s[7] + s[8] + s[9] + s[10] + s[11] + s[12]);
    assert(s[6] <= s[5]);
    return s;
}

static void expectPresent(const DpuSnapshot &before, unsigned outcome, bool fallback = false) {
    const auto after = dpuSnapshot();
    for (unsigned i = 0; i <= 12; ++i)
        assert(after[i] == before[i] + (i == 0 || i == outcome || (fallback && i == 6)));
}

static void testPresentTiming(const NativeDpuBackendOps *ops, MockRegs &mock) {
    auto expected = dpuSnapshot();
    uint64_t waitNs = expected[13] * 1000, holdNs = expected[14] * 1000, fullNs = expected[15] * 1000;
    const auto sample = [&](bool fast, unsigned waitBin, unsigned holdBin, unsigned fullBin) {
        assert(ops->presentWithBackground(ops->context, nullptr, 0, 0, fast, nullptr));
        ++expected[0];
        ++expected[5];
        if (fast) ++expected[6];
        waitNs += lockDelayTicks * 1000 / kTicksPerUs;
        fullNs += flushDelayTicks * 1000 / kTicksPerUs;
        holdNs += flushDelayTicks * 1000 / kTicksPerUs + 3000; // enter and exit, excluding unlock
        expected[13] = waitNs / 1000;
        expected[14] = holdNs / 1000;
        expected[15] = fullNs / 1000;
        ++expected[16 + waitBin];
        ++expected[25 + holdBin];
        ++expected[34 + fullBin];
        assert(dpuSnapshot() == expected);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
    };

    // Two 500 ns costs must sum to one exported microsecond across reads,
    // including when the second full program is a successful fallback.
    lockDelayTicks = flushDelayTicks = kTicksPerUs / 2;
    sample(false, 0, 0, 0);
    sample(true, 0, 0, 0);

    // Exact inclusive limit, then one 24 MHz tick beyond. Shift the flush
    // earlier by the MMIO guard cost to hit each hold boundary separately.
    constexpr unsigned upper[] = {100, 250, 500, 1000, 2000, 4000, 8000, 16000};
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned extra : {0u, 1u}) {
            lockDelayTicks = upper[7 - i] * kTicksPerUs + extra;
            flushDelayTicks = upper[i] * kTicksPerUs + extra;
            sample(extra != 0, 7 - i + extra, i + 1, i + extra);
            flushDelayTicks -= 3 * kTicksPerUs;
            sample(extra == 0, 7 - i + extra, i + extra, i);
        }
    }
    lockDelayTicks = flushDelayTicks = 0;
    assert(dpuSnapshot() == expected);
}

struct TestRegion {
    static inline unsigned calls, failAt, live;
    struct Mapping {
        Mapping() { ++live; }
        ~Mapping() { --live; }
    };
    std::shared_ptr<Mapping> map;
    uint64_t va = 0;
    bool mapPhys(uint64_t phys, uint64_t) {
        if (++calls == failAt) return false;
        map = std::make_shared<Mapping>();
        va = phys;
        return true;
    }
    void unmap() { map.reset(); va = 0; }
};

static void testMappingFailure() {
    DisplayMappings<TestRegion> regions{};
    for (unsigned fail = 1; fail <= 4; ++fail) {
        TestRegion::calls = 0;
        TestRegion::failAt = fail;
        assert(!regions.mapAll() && TestRegion::calls == fail && TestRegion::live == 0);
        assert(!regions.mdss.va && !regions.mdp.va && !regions.dsi[0].va && !regions.dsi[1].va);
    }
    assert(regions.mdss.mapPhys(sm8550_dpu9::kMdssPhysBase, sm8550_dpu9::kMdssRegionSize));
    auto *prior = regions.mdss.map.get();
    TestRegion::failAt = TestRegion::calls + 2;
    assert(!regions.mapAll() && TestRegion::live == 1 && regions.mdss.map.get() == prior);
    assert(regions.mapAll() && TestRegion::live == 4 && regions.mdss.map.get() == prior);
    regions.unmapAll();
    assert(TestRegion::live == 0);
}

#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
static void testCursorPosition(const NativeDpuBackendOps *ops, MockRegs &mock,
                               const native_dpu::LayerDesc *desktop, const native_dpu::LayerDesc &ubwc) {
    native_dpu::LayerDesc layers[4]{desktop[0], desktop[1]};
    auto &base = layers[0];
    auto &cursor = layers[1];
    auto &g = cursor.geom;
    const auto submit = [&](bool fast = true, uint32_t bg = 0u) {
        mock.mdpWrites = 0u;
        assert(ops->presentWithBackground(ops->context, layers, 4u, bg, fast, nullptr));
        assert(gDpu9.lastLayout.geom[1] == g);
        assert(ops->scanoutBusy(ops->context, base.surface.anchorPa));
        assert(!ops->pollLatched(ops->context, nullptr));
    };
    const auto latch = [&] {
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        assert(!gDpu9.pendingFlushMask && !gDpu9.pendingLatchAcks);
    };
    const auto full = [&](bool fast = true, uint32_t bg = 0u) {
        const auto before = gDpu9.fullPrograms;
        submit(fast, bg);
        assert(gDpu9.fullPrograms == before + 1u);
        assert((mock.mdp[kCtlFlushOff] & kCtlNonSsppBits) == kCtlNonSsppBits);
        latch();
    };
    const auto move = [&](uint32_t x, uint32_t y) {
        g.dx = x;
        g.dy = y;
        const auto before = gDpu9.fastFlips;
        submit();
        const unsigned side = x / 1524u;
        const uint32_t out = sm8550_dpu9::dmaBase(side) + sm8550_dpu9::kSsppOutXy;
        if (mock.mdpWrites != 2u) std::fprintf(stderr, "cursor (%u,%u) UBWC=%d writes=%u [%x,%x] flush=%x\n",
                x, y, base.ubwc.active, mock.mdpWrites, mock.firstWrites[0], mock.firstWrites[1], mock.mdp[kCtlFlushOff]);
        assert(mock.mdpWrites == 2u && mock.firstWrites[0] == out && mock.firstWrites[1] == kCtlFlushOff);
        assert(mock.mdp[out] == ((y << 16) | (gDpu9.srcSplit ? x : x % 1524u)));
        assert(mock.mdp[kCtlFlushOff] == sm8550_dpu9::rm::ctlFlushBit(4u + side));
        assert(gDpu9.pendingFlushMask == mock.mdp[kCtlFlushOff] && gDpu9.fastFlips == before + 1u);
        // A second move cannot overtake the in-flight cursor or retire the desktop.
        ++g.dy;
        assert(!ops->present(ops->context, layers, 4u, true, nullptr));
        --g.dy;
        assert(mock.mdpWrites == 2u && gDpu9.lastLayout.geom[1] == g);
        latch();
    };

    g.dx = 8u;
    full(false);
    move(8u, 1u);
    move(8u, 0u);
    assert(ops->capabilities & native_dpu::kCapCursorPosition);
#if defined(NATIVE_DPU_HAS_VIDEO_CPU_STORE) && !(defined(SHENG_DPU_PHYSICAL_DISPLAY) && SHENG_DPU_PHYSICAL_DISPLAY)
    assert(!(ops->capabilities & native_dpu::kCapVideoCpuStore));
#endif
#if defined(NATIVE_DPU_HAS_OPAQUE_RGB_BASE)
    assert(ops->capabilities & native_dpu::kCapOpaqueRgbBase);
#endif
    g.dy = UINT32_MAX; // raw negative must be rejected before writing anything
    mock.mdpWrites = 0u;
    assert(!ops->present(ops->context, layers, 4u, true, nullptr) && !mock.mdpWrites);
    g.dx = UINT32_MAX;
    g.dy = 0u;
    assert(!ops->present(ops->context, layers, 4u, true, nullptr) && !mock.mdpWrites);
    g = {0, 1, 128, 127, 9, 0, 128, 127}; // clipped top edge changes the fetch window
    full();
    assert(mock.mdp[sm8550_dpu9::dmaBase(0u) + sm8550_dpu9::kSsppSrcXy] == (1u << 16));
    g = {1, 0, 127, 128, 0, 1, 127, 128};
    full();
    assert(mock.mdp[sm8550_dpu9::dmaBase(0u) + sm8550_dpu9::kSsppSrcXy] == 1u);
    g = {0, 0, 128, 128, 0, 0, 128, 128};
    full();
    move(1396u, 0u);
    for (uint32_t x : {1397u, 1400u, 1524u, 100u, 1524u}) {
        g.dx = x; // entering, moving inside, leaving or jumping across the seam
        full();
    }
    move(1525u, 1u);
    gDpu9.srcSplit = false; // non-source-split panels use LM-local X
    full(false);
    move(2920u, 0u);
    gDpu9.srcSplit = true;
    --g.dx;
    full(false); // caller requires redraw, even when only X changed
    sheng_dpu9_invalidate_layout();
    --g.dx;
    full();
    --g.dx;
    full(true, 0xff008800u);
    --g.dx;
    full();

    // Reusing an IOVA or changing just the cursor image must keep the normal path.
    ++base.surface.mappingSerial;
    --g.dx;
    full();
    cursor.surface.middle += 4096u;
    --g.dx;
    full();
    cursor.mrEligible = false;
    --g.dx;
    full();
    cursor.iova = cursor.surface.iova = 0x34000000u;
    --g.dx;
    full();
    base.geom = {0, 0, 3047, 2032, 1, 0, 3047, 2032};
    --g.dx;
    full();
    // An ordinary address flip must also update the identity used by the next move.
    cursor.iova = cursor.surface.iova = 0x35000000u;
    submit();
    assert(mock.mdp[sm8550_dpu9::dmaBase(1u) + sm8550_dpu9::kSsppSrc0Addr] == cursor.iova);
    latch();
    move(2048u, 1u);

    const uint32_t v0 = sm8550_dpu9::vigBase(0u);
    const uint32_t data = v0 + sm8550_dpu9::kSsppUbwcErrorStatus;
    const uint32_t meta = v0 + kSsppUbwcMetaErr;
    base = ubwc;
    full();
    move(2048u, 0u);
    ++base.surface.pages;
    base.ubwc.totalBytes += 4096u;
    --g.dx;
    full();
    base.ubwc.pixelOffset += 4096u;
    --g.dx;
    full();
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc0Addr] == base.iova + base.ubwc.pixelOffset);
    const auto errors = gDpu9.ubwcErrors.totalEvents;
    mock.mdp[data] = 1u;
    mock.mdp[meta] = 2u;
    --g.dx;
    submit();
    assert(gDpu9.ubwcErrors.totalEvents == errors + 2u);
    assert(mock.mdp[data] == kUbwcErrClearBit && mock.mdp[meta] == kUbwcErrClearBit);
    latch();
    move(2020u, 1u);
    assert(gDpu9.ubwcErrors.totalEvents == errors + 2u);
}
#endif

int main() {
    DpuSnapshot invalid;
    invalid.fill(UINT64_MAX);
    assert(!sheng_dpu_snapshot_v1(nullptr, 43));
    assert(!sheng_dpu_snapshot_v1(invalid.data(), 42));
    assert(!sheng_dpu_snapshot_v1(invalid.data(), 44));
    for (auto word : invalid) assert(word == UINT64_MAX);
    assert(dpuSnapshot() == DpuSnapshot{});
    testMappingFailure();
    for (failAlloc = 0; failAlloc < 2; ++failAlloc) {
        allocCalls = 0;
        sheng_dpu9_backend_probe();
        assert(!registrations && native_dpu9_stats[0] == -1 && !sheng_dpu9_backend_ops());
        assert(!gUbwcLock && !gDpu9HwLock && frees == failAlloc);
        assert(!sheng_dpu9_release_dma45());
    }
    allocCalls = 0;
    sheng_dpu9_backend_probe();
    assert(registrations == 1 && native_dpu9_stats[0] == 1);
    assert(!sheng_dpu9_release_dma45()); // no active epoch yet
    MockRegs mock;
    // Live bootloader MDSS_UBWC_DEC_HW_VERSION = UBWC 4.3 (0x40030001), FDT overrides HBB to 15.
    mock.mdss[kMdssUbwcDecHwVer] = 0x40030001u;
    mock.mdss[kMdssUbwcStaticReg] = 0u;
    mock.mdss[kMdssUbwcCtrl2Reg] = 0u;
    mock.mdss[kMdssUbwcPredModeReg] = 0u;
    // Live bootloader dual-LM DPU_MIXER_SOURCESPLIT state on VIG0/VIG1 & LM1 + VIG0 QoS snapshot.
    // Deliberately seed UEFI VIG0 with BGRX (0x236ff, ALPHA_ENABLE=0) + extra VIG opMode bit (0x100) + FLIP_LR (1<<13)
    // to prove dpu9Start() enforces ALPHA_ENABLE (0x237ff) for DMA overlays and isolates VIG opModeBase from DMA pipes!
    const uint32_t v0 = sm8550_dpu9::vigBase(0u);
    const uint32_t v1 = sm8550_dpu9::vigBase(1u);
    mock.mdp[v0 + sm8550_dpu9::kSsppSrcFormat] = 0x236ffu;
    mock.mdp[v0 + sm8550_dpu9::kSsppSrcUnpackPat] = 0x03020001u;
    mock.mdp[v0 + sm8550_dpu9::kSsppSrcOpMode] = 0x80002100u; // PE_OVERRIDE | FLIP_LR | bit8
    mock.mdp[v0 + sm8550_dpu9::kSsppFetchConfig] = 0x000c0087u; // HBB bits in [20:18] must be masked for linear
    mock.mdp[v0 + kSsppDangerLut] = 0x000fffffu;
    mock.mdp[v0 + kSsppSafeLut] = 0x0000fff0u;
    mock.mdp[v0 + kSsppQosCtrl] = 0x00000003u;
    mock.mdp[v0 + kSsppCreqLut0] = 0x11223344u;
    mock.mdp[v0 + kSsppCreqLut1] = 0x55667788u;
    mock.mdp[v0 + sm8550_dpu9::kSsppCdpCntl] = 0x0000001du;
    mock.mdp[v0 + kSsppClkCtrl] = 0x00000001u;
    mock.mdp[v1 + sm8550_dpu9::kSsppOutXy] = 1524u;
    mock.mdp[sm8550_dpu9::lmBase(1u) + sm8550_dpu9::kLmOpMode] = 1u << 31;
    // Live INTF_1 & INTF_2 timing enabled at REAL SM8550 offset 0x0000 + frame counters (dual-DSI lagging counter).
    static_assert(kIntfTimingEn == 0x0000u, "SM8550 INTF_TIMING_ENGINE_EN must be 0x0000");
    static_assert(kDsiDmaSchedCtrl == 0x0390u, "SM8550 DSI_DMA_SCHEDULE_CTRL must be 0x0390");
    mock.mdp[sm8550_dpu9::kIntf1Base + 0x0000u] = 1u;
    mock.mdp[sm8550_dpu9::kIntf2Base + 0x0000u] = 1u;
    mock.mdp[sm8550_dpu9::kIntf1Base + kIntfFrameCount] = 42u;
    mock.mdp[sm8550_dpu9::kIntf2Base + kIntfFrameCount] = 41u;
    // Pre-dirty DMA0 YSTRIDE1 & UBWC_STATIC_CTRL to verify initPipeFromVig0Qos() zeroes them.
    const uint32_t d0Pre = sm8550_dpu9::dmaBase(0u);
    mock.mdp[d0Pre + sm8550_dpu9::kSsppSrcYstride1] = 0xdeadbeefu;
    mock.mdp[d0Pre + sm8550_dpu9::kSsppUbwcStaticCtrl] = 0x40000000u;

    gDpu9.io = {&mock, mRdMdss, mWrMdss, mRdMdp, mWrMdp, mRdDsi, mWrDsi, mNow, mHbb, mBar, mNsToAbs, mSleepMs,
                mSchedDeferred, mCancelDeferred};
    const NativeDpuBackendOps *ops = sheng_dpu9_backend_ops();
    assert(nativeDpuBackendOpsValid(ops));
    assert(nativeDpuBackendHasV2(ops));
    assert(nativeDpuBackendDefaultLayers(ops) == 4u);
    assert(nativeDpuBackendSlotMask(ops, true) == native_dpu::kDefaultSlotMaskMultiDpSafe);
    assert(ops->internalSlotMask == 0x0f0fu);
    assert((ops->capabilities & native_dpu::kCapDefaultMultiLayer) != 0u);
    assert((ops->capabilities & native_dpu::kCapUbwcCompanion) != 0u);

    // Invalid arguments never lock. A stopped display still incurs a lock wait.
    DpuSnapshot initial{};
    assert(!ops->present(nullptr, nullptr, 0, false, nullptr));
    ++initial[0];
    ++initial[12];
    assert(dpuSnapshot() == initial);
    lockDelayTicks = 251 * kTicksPerUs;
    assert(!ops->present(ops->context, nullptr, 0, false, nullptr));
    lockDelayTicks = 0;
    ++initial[0];
    ++initial[9];
    initial[13] = 251;
    ++initial[18];
    ++initial[25];
    assert(dpuSnapshot() == initial);

    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(gDpu9.topo.mixers == 2u && gDpu9.topo.sliceWidth() == 1524u);
    assert(gDpu9.srcSplit);
    assert(gDpu9.defaultBgraFmt == 0x000237ffu); // ALPHA_ENABLE forced despite UEFI 0x236ff BGRX!
    assert(gDpu9.vig0Qos.fetchCfg == 0x87u);    // HBB bits masked off linear fetchCfg!
    assert(gDpu9.vig0Qos.opModeBase == 0x100u); // FLIP_LR and PE_OVERRIDE masked off!
    assert(native_dpu9_live_diag[14] == 0x236ffu && native_dpu9_live_diag[15] == 0x80002100u);
    assert(gDpu9.ubwc.highestBankBit == 15u);
    assert(native_dpu_ubwc_ready() && native_adreno_dpu_ubwc_ready());
    assert(native_dpu_ubwc_hbb() == 15u);
    // Dual-DSI frameCounter returns lagging INTF until both advance, and 0 if INTF_2 timing is off!
    assert(ops->frameCounter(ops->context) == 41u);
#if defined(NATIVE_DPU_HAS_WAKE_COUNTERS)
    assert(ops->capabilities & native_dpu::kCapWakeCounters);
    assert(native_dpu_wake_counters(ops) == (uint64_t(41) << 32 | 42u));
    auto other = *ops;
    assert(!native_dpu_wake_counters(&other) && !native_dpu_wake_counters(nullptr));
#endif
    mock.mdp[sm8550_dpu9::kIntf2Base + kIntfFrameCount] = 42u;
    assert(ops->frameCounter(ops->context) == 42u);
    mock.mdp[sm8550_dpu9::kIntf2Base + 0x0000u] = 0u;
    assert(ops->frameCounter(ops->context) == 0u);
#if defined(NATIVE_DPU_HAS_WAKE_COUNTERS)
    assert(!native_dpu_wake_counters(ops));
#endif
    mock.mdp[sm8550_dpu9::kIntf2Base + 0x0000u] = 1u;
    // Mainline msm_mdss_6x_setup_ubwc(): swizzle=6 | bank_spread=1<<3 | (hbb-13)=2<<4 | macrotile=1<<12
    assert(mock.mdss[kMdssUbwcStaticReg] == (6u | (1u << 3) | (2u << 4) | (1u << 12)));
    assert(mock.mdss[kMdssUbwcCtrl2Reg] == 2u);
    assert(mock.mdss[kMdssUbwcPredModeReg] == 1u);

    // 1. 3-stage preparing -> armed -> shown scanout-busy + dual-LM src_split + LM0/LM1 blend init + QoS copy.
    native_dpu::LayerDesc layers[2]{};
    layers[0].active = true;
    layers[0].mrEligible = true;
    layers[0].format = native_dpu::kFmtBgra8;
    layers[0].stride = 3048u * 4u;
    layers[0].iova = 0x10000000u;
    layers[0].geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    layers[0].surface = {0x900000000ull, 0x900800000ull, 0x901000000ull, 0x10000000u, 6049u, 1u, 0x990000000ull};

    layers[1].active = true;
    layers[1].mrEligible = true;
    layers[1].format = native_dpu::kFmtL10r;
    layers[1].stride = 400u * 4u;
    layers[1].iova = 0x12000000u;
    layers[1].geom = {0, 0, 400, 200, 100, 100, 400, 200};
    layers[1].surface = {0x902000000ull, 0x902040000ull, 0x902080000ull, 0x12000000u, 80u, 2u, 0x902000000ull};

    // Bounds apply both at layout query and at submission, before any writes.
    const auto rejectExtent = [&](const native_dpu::LayerDesc &layer) {
        const auto before = mock.mdp;
        assert(!ops->canScanout(ops->context, &layer, 1u));
        for (bool fast : {false, true})
            assert(!ops->presentWithBackground(ops->context, &layer, 1u, 0u, fast, nullptr));
        assert(mock.mdp == before && !gDpu9.pendingFlushMask);
    };
    auto shortRgb = layers[0];
    --shortRgb.surface.pages; // visible row fits, final scanline does not
    rejectExtent(shortRgb);
    shortRgb.surface.pages = 0;
    rejectExtent(shortRgb);
    shortRgb = layers[0];
    shortRgb.geom.sy = 1;
    rejectExtent(shortRgb);
    shortRgb.geom.sx = UINT32_MAX;
    shortRgb.geom.sy = 0;
    rejectExtent(shortRgb);
    shortRgb = layers[0];
    shortRgb.surface = {};
    assert(ops->canScanout(ops->context, &shortRgb, 1u)); // unmapped layout query
    assert(!ops->present(ops->context, &shortRgb, 1u, false, nullptr));
    shortRgb.iova = 0xb8000000u;
    assert(ops->canScanout(ops->context, &shortRgb, 1u)); // reserved splash
    shortRgb.stride = 32768u;
    rejectExtent(shortRgb);
    assert(!ops->present(ops->context, nullptr, 1u, true, nullptr));

    // A priority cursor can cancel the desktop's reservation before any frame is armed.
    // GPU producers waiting on either PA need a wake even when no latch will follow.
    ops->reserveScanout(ops->context, &layers[0].surface, 1u);
    ops->reserveScanout(ops->context, nullptr, 0u);
    assert(!ops->scanoutBusy(ops->context, layers[0].surface.anchorPa));
    assert(gGpuWakes == 1u);
    ops->reserveScanout(ops->context, nullptr, 0u);
    assert(gGpuWakes == 1u);

    // Pause a publisher between stores. A bounded read must not report a
    // transiently empty set as free, even after all retries are exhausted.
    auto &busy = gDpu9.busy;
    const uint32_t odd = busy.writeBegin();
    assert(!ops->scanoutBusy(ops->context, 0u));
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    assert(busy.writeEnd(odd)); // The writer owes a wake despite no PA retiring.
    assert(!ops->scanoutBusy(ops->context, layers[0].surface.first));
    const uint32_t next = busy.writeBegin();
    assert(!busy.writeEnd(next));

    // Replacing a companion must wake writers for its old PA, even if the
    // anchor stays the same. Repeating the same reservation needs no wake.
    auto replaced = layers[0].surface;
    replaced.first += 0x4000u;
    ops->reserveScanout(ops->context, &replaced, 1u);
    ops->reserveScanout(ops->context, &replaced, 1u);
    assert(gGpuWakes == 1u);

    // Reserve preparing before present()
    ops->reserveScanout(ops->context, &layers[0].surface, 1u);
    assert(gGpuWakes == 2u && !ops->scanoutBusy(ops->context, replaced.first));
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    assert(ops->scanoutBusy(ops->context, layers[0].surface.anchorPa));

    assert(ops->canScanout(ops->context, layers, 2u));
    uint64_t hint = 0u;
    mock.expectBusyOnFlush = layers[0].surface.first;
    mock.flushSawBusy = false;
    assert(ops->presentWithBackground(ops->context, layers, 2u, 0xff112233u, false, &hint));
    assert(mock.flushSawBusy);
    mock.expectBusyOnFlush = 0u;
    assert(gGpuWakes == 2u); // Reservation carried over to armed.
    ops->reserveScanout(ops->context, nullptr, 0u);
    assert(gGpuWakes == 2u); // Frontend releases its preparation after present.
    assert(hint > 1000u && gDpu9.fullPrograms == 1u && gDpu9.fastFlips == 0u);
    // Companion UBWC layer 0 (first != anchorPa) MUST be marked scanoutBusy;
    // unscaled linear/in-place layer 1 (first == anchorPa) MUST NOT be marked scanoutBusy (caihong v404)!
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    assert(ops->scanoutBusy(ops->context, layers[0].surface.anchorPa));
    assert(!ops->scanoutBusy(ops->context, layers[1].surface.first));

    // Verify LM0 and LM1 blend stages 0..3 (CTL stages 2..5, incl. base layer 0) are explicitly programmed
    // opaque (0x0400, fg=0xff), while overlay stages 4..10 (CTL stages 6..12) are premultiplied alpha-over (0x0600).
    for (unsigned lm = 0; lm < 2u; ++lm) {
        const uint32_t lb = sm8550_dpu9::lmBase(lm);
        assert(mock.mdp[lb + kLmBlendBase + 0u * kLmBlendStride + kLmBlendConstAlphaOff] == kLmBlendConstPremul);
        assert(mock.mdp[lb + kLmBlendBase + 0u * kLmBlendStride + kLmBlendOpOffset] == kLmBlendOpOpaque);
        assert(mock.mdp[lb + kLmBlendBase + 3u * kLmBlendStride + kLmBlendConstAlphaOff] == kLmBlendConstPremul);
        assert(mock.mdp[lb + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset] == kLmBlendOpOpaque);
        assert(mock.mdp[lb + kLmBlendBase + 4u * kLmBlendStride + kLmBlendConstAlphaOff] == kLmBlendConstPremul);
        assert(mock.mdp[lb + kLmBlendBase + 4u * kLmBlendStride + kLmBlendOpOffset] == kLmBlendOpPremul);
        assert(mock.mdp[lb + kLmBlendBase + 10u * kLmBlendStride + kLmBlendOpOffset] == kLmBlendOpPremul);
        assert(mock.mdp[lb + sm8550_dpu9::kLmBorderColor0] != 0u);
        assert(mock.mdp[lb + sm8550_dpu9::kLmBorderColor1] != 0u);
    }
    assert(native_dpu9_live_diag[12] == kLmBlendOpOpaque && native_dpu9_live_diag[13] == kLmBlendOpPremul);
    // Verify src_split: VIG1 OUT_XY.x == 1524 (pair-relative), BOTH LM0 and LM1 carry identical stages + BORDER_EN.
    assert((mock.mdp[v1 + sm8550_dpu9::kSsppOutXy] & 0xffffu) == 1524u);
    const uint32_t ctl0 = sm8550_dpu9::ctlBase(0u);
    assert((mock.mdp[ctl0 + sm8550_dpu9::kCtlLayer0] & kCtlBorderEn) != 0u);
    assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayer0] == mock.mdp[ctl0 + sm8550_dpu9::kCtlLayer0 + 4u]);
    assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayerExt0] == mock.mdp[ctl0 + sm8550_dpu9::kCtlLayerExt0 + 4u]);
    // Verify DMA0 inherited VIG0 QoS snapshot, zeroed dirty YSTRIDE1/UBWC_STATIC_CTRL,
    // and did NOT inherit VIG0 opModeBase (0x100)!
    const uint32_t d0 = sm8550_dpu9::dmaBase(0u);
    assert(mock.mdp[d0 + kSsppDangerLut] == 0x000fffffu);
    assert(mock.mdp[d0 + kSsppSafeLut] == 0x0000fff0u);
    assert(mock.mdp[d0 + kSsppQosCtrl] == 0x00000003u);
    assert(mock.mdp[d0 + kSsppCreqLut0] == 0x11223344u);
    assert(mock.mdp[d0 + kSsppClkCtrl] == 0x00000001u);
    assert(mock.mdp[d0 + sm8550_dpu9::kSsppSrcYstride1] == 0u);
    assert(mock.mdp[d0 + sm8550_dpu9::kSsppUbwcStaticCtrl] == 0u);
    assert(mock.mdp[d0 + sm8550_dpu9::kSsppSrcOpMode] == kMdpOpPeOverride);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcOpMode] == (0x100u | kMdpOpPeOverride));

    // Pending flush prevents early latch; clearing CTL_FLUSH latches and promotes armed -> shown.
    uint64_t confirm = 0u;
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == 2u);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(confirm > hint && gDpu9.latches == 1u);
    assert(gGpuWakes == 2u); // First promotion retired no previous shown key.
    assert(native_dpu9_layer_stats[0][2] == 1u && native_dpu9_layer_stats[1][2] == 1u);
    native_dpu::SurfaceKey live[4]{};
    assert(ops->activeScanoutKeys(ops->context, live, 4u) == 1u);
    // Idle pollLatched() after retirement returns false and does not bump latch count or wipe shownKeys.
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(gDpu9.latches == 1u);
    assert(native_dpu9_layer_stats[1][2] == 1u);
    assert(ops->activeScanoutKeys(ops->context, live, 4u) == 1u);
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));

    // 2. Same-layout fast flip with new surface key: before hardware latches CTL_FLUSH,
    //    BOTH old live key and new staged key remain busy; unlatched replace is refused;
    //    after latch, old key releases and wakes Adreno once.
    const uint64_t oldKey0 = layers[0].surface.first;
    const uint64_t newKey0 = 0x904000000ull;
    layers[0].iova = layers[0].surface.iova = 0x14000000u;
    layers[0].surface.first = newKey0;
    --layers[0].surface.pages;
    assert(!ops->presentWithBackground(ops->context, layers, 2u, 0xff112233u, true, &hint));
    ++layers[0].surface.pages;
    mock.expectBusyOnFlush = newKey0;
    mock.flushSawBusy = false;
    assert(ops->presentWithBackground(ops->context, layers, 2u, 0xff112233u, true, &hint));
    assert(mock.flushSawBusy);
    mock.expectBusyOnFlush = 0u;
    assert(gDpu9.fastFlips == 1u && gDpu9.fullPrograms == 1u);
    assert(native_dpu9_layer_stats[0][2] == 2u && native_dpu9_layer_stats[1][2] == 1u);
    assert(!ops->pollLatched(ops->context, &confirm));
    // Unlatched commit must NOT be overwritten by a subsequent present while CTL_FLUSH is still pending.
    layers[0].surface.first = 0x905000000ull;
    const auto pending = gDpu9.pendingFlushMask;
    const auto reads = mock.ctlFlushReads, writes = mock.mdpWrites;
    const auto stagedHint = hint;
    auto rejected = dpuSnapshot();
    assert(!ops->presentWithBackground(ops->context, layers, 2u, 0xff112233u, true, &hint));
    ++rejected[0];
    ++rejected[7];
    rejected[14] += 3;
    ++rejected[16];
    ++rejected[25];
    assert(dpuSnapshot() == rejected);
    assert(mock.ctlFlushReads == reads + 1 && mock.mdpWrites == writes && hint == stagedHint);
    assert(pending && gDpu9.pendingFlushMask == pending && mock.mdp[kCtlFlushOff] == pending);
    assert(ops->scanoutBusy(ops->context, oldKey0));
    assert(ops->scanoutBusy(ops->context, newKey0));
    assert(!ops->scanoutBusy(ops->context, 0x905000000ull));
    layers[0].surface.first = newKey0;
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    // An already latched frame must retire even if the next mapping fails
    // validation. The waiter wakes once, and the original ack remains due.
    --layers[0].surface.pages;
    assert(!ops->presentWithBackground(ops->context, layers, 2u, 0xff112233u, true, &hint));
    ++layers[0].surface.pages;
    expectPresent(rejected, 11);
    assert(!gDpu9.pendingFlushMask && gDpu9.pendingLatchAcks == 1 && gGpuWakes == 3u);
    assert(mock.mdpWrites == writes && hint == stagedHint);
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->scanoutBusy(ops->context, oldKey0));
    assert(ops->scanoutBusy(ops->context, newKey0));
    assert(gGpuWakes == 3u); // oldKey0 retired!
    // scanoutReleased() hook must NOT recurse back into native_adreno_scanout_released().
    ops->scanoutReleased(ops->context);
    assert(gGpuWakes == 3u);
    layers[0].surface.first = oldKey0;

    // 3. Scaled NV12 video layer spanning LM0+LM1 seam (x=1524): verify full CSC10 + split QSEED4 + SW_PIX_EXT.
    native_dpu::LayerDesc vid{};
    vid.active = true;
    vid.format = native_dpu::kFmtNv12Video;
    vid.iova = 0x20000000u;
    vid.geom = {0, 0, 1920, 1080, 0, 0, 3048, 2032};
    vid.video = {0u, 1920u * 1088u, 1920u, 1920u, 1920u * 1088u * 3u / 2u, 709u, false, false, 0u};
    vid.surface = {0x910000000ull, 0x910100000ull, 0x910200000ull, 0x20000000u, 768u, 3u, 0x910000000ull};
    for (bool ten : {false, true}) {
        auto video = vid;
        if (ten) {
            video.format = native_dpu::kFmtP010Video;
            video.video = {0u, 3840u * 1088u, 3840u, 3840u, 3840u * 1088u * 3u / 2u, 709u, true, false, 0u};
        }
        video.surface.pages = video.video.bytes / 4096u;
        assert(ops->canScanout(ops->context, &video, 1u));
        auto bad = video;
        --bad.surface.pages;
        rejectExtent(bad);
        bad = video;
        bad.video.uvBase = bad.video.yPitch * 1078u;
        rejectExtent(bad);
        bad = video;
        bad.video.bytes = bad.video.uvBase + bad.video.uvPitch * 540u - 1u;
        rejectExtent(bad);
        bad = video;
        bad.video.uvPitch -= 16u;
        rejectExtent(bad);
        bad = video;
        bad.iova = bad.surface.iova = 0xfffff000u;
        rejectExtent(bad);
    }
    // A source may exceed one SSPP when both mixers share the fetch.
    // A 4:1 scale factor alone does not make a single-sided fetch legal.
    const auto wideNv12 = [&](uint32_t width, uint32_t x) {
        auto v = vid;
        v.geom = {0, 0, width, 2880, x, 0, 1440, 720};
        v.video = {0u, width * 2880u, width, width, width * 4320u, 709u, false, false, 0u};
        v.surface.pages = (v.video.bytes + 4095u) / 4096u;
        return v;
    };
    for (auto w : {3840u, 5120u, 5760u}) {
        for (auto x : {0u, 804u, 1608u}) {
            const auto v = wideNv12(w, x);
            if (w > sm8550_dpu9::kMaxSsppLineWidth && x != 804u) {
                rejectExtent(v);
                continue;
            }
            sm8550_dpu9::rm::Plan submit{};
            assert(ops->canScanout(ops->context, &v, 1u));
            assert(validateAndPlan(gDpu9, &v, 1u, PlanMode::Submit, submit));
            assert(submit.count == (x == 804u ? 2u : 1u));
        }
    }
    // Clipping just a few destination pixels across the seam is insufficient.
    rejectExtent(wideNv12(5760u, 86u));
    // A 5118-pixel luma span on the left still needs extra filter taps.
    const auto clipped = wideNv12(5760u, 244u);
    auto savedPlan = gDpu9.lastPlan;
    gDpu9.lastPlan = {};
    gDpu9.lastPlan.count = 1;
    auto &left = gDpu9.lastPlan.items[0];
    left.ox0 = 244u;
    left.ox1 = 1524u;
    const auto fetch = qseedHorizontal(left, clipped);
    assert(fetch.srcW == 5118u && fetch.reqW > sm8550_dpu9::kMaxSsppLineWidth);
    sm8550_dpu9::rm::Plan reused{};
    assert(!validateAndPlan(gDpu9, &clipped, 1u, PlanMode::Reuse, reused));
    gDpu9.lastPlan = savedPlan;
    rejectExtent(clipped);
    std::puts("PASS: 3840/5120/5760 NV12 per-pipe fetch limits, seams, taps and reused plans");
    assert(ops->canScanout(ops->context, &vid, 1u));
    assert(ops->present(ops->context, &vid, 1u, false, &hint));
    assert(gDpu9.fullPrograms == 2u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppCsc10Offset] == 3u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcUnpackPat] == kSsppVideoUnpackPat);
    assert(mock.mdp[v0 + kSsppCsc10PreClamp] != 0u);
    assert(mock.mdp[v0 + kSsppCsc10PostClamp] != 0u);
    assert((mock.mdp[v0 + sm8550_dpu9::kSsppQseed4OpMode] & 1u) == 1u);
    assert(mock.mdp[v0 + kQseed4OutSize] == ((2032u << 16) | 1524u));
    assert(mock.mdp[v1 + kQseed4OutSize] == ((2032u << 16) | 1524u));
    assert(mock.mdp[v0 + kQseed4PhaseStepX] != 0u && mock.mdp[v0 + kQseed4PhaseStepUVX] == mock.mdp[v0 + kQseed4PhaseStepX] / 2u);
    assert(((mock.mdp[v0 + kSsppSwPixExtC0Lr] >> 24) & 0xffu) > 0u);
    assert(((mock.mdp[v1 + kSsppSwPixExtC0Lr] >> 8) & 0xffu) > 0u);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));

    // 4. SmartDMA v2.5 REC1 (0x160..0x17c) + CTL_LAYER_EXT4 (0x00b8) + sheng_dpu9_release_dma45().
    native_dpu::LayerDesc four[4]{};
    four[0].active = true; four[0].format = native_dpu::kFmtBgra8;
    four[0].stride = 1920u * 4u; four[0].iova = 0x10000000u;
    four[0].geom = {0, 0, 1920, 1080, 0, 0, 3048, 2032};
    four[0].surface = layers[0].surface;
    four[1].active = true; four[1].format = native_dpu::kFmtBgra8;
    four[1].stride = 1920u * 4u; four[1].iova = 0x11000000u;
    four[1].geom = {0, 0, 1920, 1080, 0, 0, 3048, 2032};
    four[2].active = true; four[2].mrEligible = true; four[2].format = native_dpu::kFmtBgra8;
    four[2].stride = 3048u * 4u; four[2].iova = 0x12000000u;
    four[2].geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    four[3].active = true; four[3].mrEligible = true; four[3].format = native_dpu::kFmtBgra8;
    four[3].stride = 3048u * 4u; four[3].iova = 0x13000000u;
    four[3].geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    for (auto &layer : four) {
        layer.surface.iova = layer.iova;
        layer.surface.pages = (layer.stride * layer.geom.sh + 4095u) / 4096u;
    }
    assert(ops->canScanout(ops->context, four, 4u));
    assert(ops->present(ops->context, four, 4u, false, &hint));
    assert(native_dpu9_layer_stats[0][4] == 1u && native_dpu9_layer_stats[1][4] == 0u);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));
    assert(native_dpu9_layer_stats[1][4] == 1u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppCsc10Offset] == 0u);
    assert(mock.mdp[v1 + sm8550_dpu9::kSsppCsc10Offset] == 0u);

    {
        sm8550_dpu9::rm::Plan mrPlan{};
        mrPlan.count = 3u;
        mrPlan.pipeMask = (1u << 4) | (1u << 8); // DMA0 + DMA4
        mrPlan.mrPipeMask = (1u << 4);
        mrPlan.mrMode[4] = sm8550_dpu9::rm::kTimeMx;
        mrPlan.usesDma45 = true;
        mrPlan.usesMr = true;
        mrPlan.items[0] = {4, 0, 0, 0, 5, sm8550_dpu9::rm::kTimeMx, 0, 400, 0, 100};
        mrPlan.items[1] = {4, 1, 1, 0, 6, sm8550_dpu9::rm::kTimeMx, 0, 300, 200, 300};
        mrPlan.items[2] = {8, 0, 2, 0, 7, sm8550_dpu9::rm::kSolo,   0, 200, 0, 100};
        native_dpu::LayerDesc mrL[3]{};
        mrL[0].active = true; mrL[0].mrEligible = true; mrL[0].format = native_dpu::kFmtBgra8;
        mrL[0].stride = 1600u; mrL[0].iova = 0x21000000u; mrL[0].geom = {0, 0, 400, 100, 0, 0, 400, 100};
        mrL[1].active = true; mrL[1].mrEligible = true; mrL[1].format = native_dpu::kFmtBgra8;
        mrL[1].stride = 1200u; mrL[1].iova = 0x22000000u; mrL[1].geom = {0, 0, 300, 100, 0, 200, 300, 100};
        mrL[2].active = true; mrL[2].mrEligible = true; mrL[2].format = native_dpu::kFmtBgra8;
        mrL[2].stride = 800u;  mrL[2].iova = 0x23000000u; mrL[2].geom = {0, 0, 200, 100, 0, 0, 200, 100};

        {
            DpuMmioGuard synthGuard;
            assert(synthGuard.entered());
            programPipeRec0(gDpu9, mrPlan.items[0], mrL[0], true);
            programPipeRec0(gDpu9, mrPlan.items[2], mrL[2], false);
            programPipeRec1(gDpu9, mrPlan.items[1], mrL[1]);
            programCtl0Mixers(gDpu9, mrPlan, false, 0u, 0u);
        }
        gDpu9.usedPipeMask = mrPlan.pipeMask;
        gDpu9.usedMrMask = mrPlan.mrPipeMask;

        assert(mock.mdp[d0 + kSsppRec1OutSize] == ((100u << 16) | 300u));
        assert(mock.mdp[d0 + kSsppRec1OutXy] == ((200u << 16) | 0u));
        assert(mock.mdp[d0 + kSsppRec1SrcSize] == ((100u << 16) | 300u));
        assert(mock.mdp[d0 + kSsppRec1SrcXy] == 0u);
        assert(mock.mdp[d0 + kSsppMultirectOp] == kMultirectTimeMx);
        assert(mock.mdp[d0 + kSsppRec1SrcFormat] == gDpu9.defaultBgraFmt);
        assert(mock.mdp[d0 + kSsppRec1UnpackPat] == gDpu9.defaultBgraPat);
        assert(mock.mdp[d0 + kSsppRec1SrcOpMode] == kMdpOpPeOverride);
        assert(mock.mdp[d0 + sm8550_dpu9::kSsppSrcYstride0] == ((1200u << 16) | 1600u));
        assert(mock.mdp[d0 + sm8550_dpu9::kSsppSrc1Addr] == 0x22000000u);
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayerExt4] == 7u);
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayerExt4 + 4u] == 7u);

        // Finish the synthetic mixer write without inventing a presentation.
        mock.hwLatchClearAll();
        assert(!ops->pollLatched(ops->context, nullptr));
        assert(ops->scanoutBusy(ops->context, four[0].surface.first));
        gHostDpActive = true;
        const auto wakes = gGpuWakes;
        const auto latches = gDpu9.latches;
        assert(!sheng_dpu9_release_dma45());
        const uint32_t dma45Bits = sm8550_dpu9::rm::ctlFlushBit(8u) | sm8550_dpu9::rm::ctlFlushBit(9u);
        assert(mock.mdp[kCtlFlushOff] == (dma45Bits | kCtlNonSsppBits));
        assert(gDpu9.dma45DetachPending && !gDpu9.pendingFlushMask);
        assert(gDpu9.dma45Releases == 0u);
        mock.hwLatchClear(dma45Bits | kCtlFlushLm0);
        assert(!sheng_dpu9_release_dma45()); // CTL and LM1 still pending
        mock.hwLatchClear(kCtlFlushCtl);
        assert(!sheng_dpu9_release_dma45()); // LM1 alone still owns the route
        assert(!ops->pollLatched(ops->context, nullptr));
        const auto routingOnly = dpuSnapshot();
        assert(!ops->present(ops->context, layers, 1u, false, nullptr));
        expectPresent(routingOnly, 8);
        assert(!ops->blank(ops->context, true));
        assert(gDpu9.usedPipeMask == mrPlan.pipeMask && gDpu9.dma45DetachPending);
        mock.duringSleep = [](MockRegs &m) { ++gDpu9.lifecycleEpoch; m.hwLatchClearAll(); };
        assert(!sheng_dpu9_release_dma45()); // cleared in another epoch
        mock.duringSleep = nullptr;
        assert(gDpu9.usedPipeMask == mrPlan.pipeMask && gDpu9.dma45DetachPending);
        assert(sheng_dpu9_release_dma45());
        assert(!ops->pollLatched(ops->context, nullptr));
        assert(ops->scanoutBusy(ops->context, four[0].surface.first));
        assert(gGpuWakes == wakes && gDpu9.latches == latches);
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayerExt4] == 0u);
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayerExt4 + 4u] == 0u);
        assert(gDpu9.usedPipeMask == (1u << 4) && gDpu9.dma45Releases == 1u);

        // A poll can finish a routing-only flush during the unlocked wait.
        gDpu9.usedPipeMask |= kDma45PipeMask;
        mock.duringSleep = [](MockRegs &m) {
            m.hwLatchClearAll();
            assert(!dpu9PollLatched(&gDpu9, nullptr));
        };
        assert(sheng_dpu9_release_dma45());
        mock.duringSleep = nullptr;
        assert(!gDpu9.dma45DetachPending && gDpu9.dma45Releases == 2u);
        assert(gGpuWakes == wakes && gDpu9.latches == latches);
        assert(ops->scanoutBusy(ops->context, four[0].surface.first));

        // A real staged frame keeps its own confirmation, counters and keys.
        assert(ops->present(ops->context, layers, 1u, false, &hint));
        const auto one = native_dpu9_layer_stats[1][1];
        gDpu9.usedPipeMask |= kDma45PipeMask;
        assert(!sheng_dpu9_release_dma45());
        assert(gDpu9.dma45DetachPending && gDpu9.pendingFlushMask);
        const auto bothPending = dpuSnapshot();
        assert(!ops->present(ops->context, layers, 1u, true, nullptr));
        expectPresent(bothPending, 8);
        mock.hwLatchClear(dma45Bits | kCtlNonSsppBits);
        assert(sheng_dpu9_release_dma45());
        assert(!ops->pollLatched(ops->context, nullptr));
        assert(gDpu9.pendingLayers == 1u && native_dpu9_layer_stats[1][1] == one);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        assert(native_dpu9_layer_stats[1][1] == one + 1u);
        assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        gHostDpActive = false;
    }

    // 5. Zero active layers border fill via presentWithBackground.
    assert(ops->canScanout(ops->context, nullptr, 0u));
    assert(ops->presentWithBackground(ops->context, nullptr, 0u, 0xff445566u, false, &hint));
    assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlFetchPipeActive] == 0u);
    assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayer0] == kCtlBorderEn);
    assert(mock.mdp[d0 + kSsppMultirectOp] == 0u);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));
    assert(native_dpu9_layer_stats[0][0] == 1u && native_dpu9_layer_stats[1][0] == 1u);

    // 6. Refresh rate, VFP-scheduled DCS, and querySurfaceFences delegation.
    assert(ops->querySurfaceFences == nullptr);
    assert(ops->setRefreshRate(ops->context, 144u) && ops->getRefreshRate(ops->context) == 144u);
    assert(!ops->setRefreshRate(ops->context, 75u));
    const uint8_t dcs[2] = {0x51u, 0xffu};
    assert(ops->scheduleVfpDcs(ops->context, dcs, sizeof(dcs), 0u));
    const uint32_t wantSched = (1u << 28) | (kNt36532eVpw + kNt36532eVbp + 2032u + 1u);
    assert(mock.dsi[0][kDsiDmaSchedCtrl] == wantSched && mock.dsi[1][kDsiDmaSchedCtrl] == wantSched);

    // 7. Mainline UBWC 4.0 fullscreen BGRA scanout (3048x2032) + data/meta error W1C + return to linear.
    native_dpu::LayerDesc ubwcLayer{};
    ubwcLayer.active = true;
    ubwcLayer.mrEligible = false;
    ubwcLayer.format = native_dpu::kFmtBgra8;
    ubwcLayer.stride = 12288u;
    ubwcLayer.iova = 0x30000000u;
    ubwcLayer.geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    ubwcLayer.ubwc = {true, 98304u, 12288u, 192u, 25067520u};
    ubwcLayer.surface = {0x920000000ull, 0x920800000ull, 0x921000000ull, 0x30000000u, 6120u, 4u, 0x992000000ull};
    assert(ops->canScanout(ops->context, &ubwcLayer, 1u));
    assert(ops->present(ops->context, &ubwcLayer, 1u, false, &hint));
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
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));

    auto badUbwc = ubwcLayer;
    --badUbwc.surface.pages;
    rejectExtent(badUbwc); // same layout as the displayed UBWC frame
    badUbwc = ubwcLayer;
    badUbwc.ubwc.pixelOffset -= 4096u;
    rejectExtent(badUbwc);
    badUbwc = ubwcLayer;
    ++badUbwc.ubwc.totalBytes;
    rejectExtent(badUbwc);

    // Inject UBWC data + meta errors and confirm fast-flip observes and W1C-clears both.
    mock.mdp[v0 + sm8550_dpu9::kSsppUbwcErrorStatus] = 0x1u;
    mock.mdp[v0 + kSsppUbwcMetaErr] = 0x2u;
    ubwcLayer.iova = ubwcLayer.surface.iova = 0x32000000u;
    assert(ops->present(ops->context, &ubwcLayer, 1u, true, &hint));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc0Addr] == 0x32000000u + 98304u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc2Addr] == 0x32000000u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppUbwcErrorStatus] == kUbwcErrClearBit);
    assert(mock.mdp[v0 + kSsppUbwcMetaErr] == kUbwcErrClearBit);
    assert(gDpu9.ubwcMetaErrors == 1u && gDpu9.ubwcErrors.totalEvents == 2u);
    assert(native_dpu9_ubwc_diag[5] == 2u);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));

    // Switching back to linear clears UBWC pipe state.
    assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] == 0u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppFetchConfig] == 0x87u);
    assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcYstride1] == 0u);
    assert((mock.mdp[v0 + sm8550_dpu9::kSsppSrcOpMode] & kMdpOpBwcEn) == 0u);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));

    // Replacing a slot must withdraw its old anchor before the backing
    // can be reused, without dropping another owner's publication.
    native_dpu_set_scanout_slot(8u, oldKey0);
    native_dpu_set_scanout_slot(9u, oldKey0);
    native_dpu_clear_scanout_slot_if_matches(8u, oldKey0);
    assert(native_adreno_is_dpu_scanout_surface(oldKey0));
    native_dpu_clear_scanout_slot_if_matches(9u, oldKey0);
    assert(!native_adreno_is_dpu_scanout_surface(oldKey0));
    native_dpu_set_scanout_slot(8u, newKey0);
    native_dpu_clear_scanout_slot_if_matches(8u, oldKey0);
    assert(native_adreno_is_dpu_scanout_surface(newKey0));
    native_dpu_set_scanout_slot(8u, 0u);
    assert(!native_adreno_is_dpu_scanout_surface(newKey0));

    // 8. 16-slot DPUQ registry (including slots 8..11!) + 128-entry UBWC table + native_dpu_query_ubwc_surface.
    native_dpu_set_scanout_slot(0u, 0x930000000ull);
    native_dpu_set_scanout_slot(4u, 0x950000000ull);
    native_dpu_set_scanout_slot(11u, 0x970000000ull);
    assert(native_adreno_is_dpu_scanout_surface(0x930000000ull));
    assert(native_adreno_is_dpu_scanout_surface(0x950000000ull));
    assert(native_adreno_is_dpu_scanout_surface(0x970000000ull));
    assert(!native_adreno_is_dpu_scanout_surface(0x940000000ull));

    assert(native_adreno_note_ubwc_surface(0x930000000ull, 25067520u, 98304u, 12288u, 192u));
    void *compOut = nullptr;
    uint32_t uTotal = 0, uOff = 0, uPitch = 0, uFlag = 0;
    assert(native_dpu_query_ubwc_surface(0x930000000ull, &uTotal, &uOff, &uPitch, &uFlag));
    assert(uTotal == 25067520u && uOff == 98304u && uPitch == 12288u && uFlag == 192u);
    assert(native_dpu_retain_ubwc_companion(0x930000000ull, &compOut, &uTotal, &uOff, &uPitch, &uFlag));
    assert(compOut == nullptr && uTotal == 25067520u && uOff == 98304u && uPitch == 12288u && uFlag == 192u);
    assert(native_dpu_ubwc_companion_matches(0x930000000ull, nullptr, true));
    native_adreno_clear_ubwc_surface(0x930000000ull);
    assert(!native_dpu_query_ubwc_surface(0x930000000ull, nullptr, nullptr, nullptr, nullptr));
    assert(native_dpu_ubwc_companion_matches(0x930000000ull, nullptr, false));

    int dummyComp = 0;
    assert(native_adreno_note_ubwc_companion(0x931000000ull, &dummyComp, 25067520u, 98304u, 12288u, 192u));
    assert(native_dpu_retain_ubwc_companion(0x931000000ull, &compOut, &uTotal, &uOff, &uPitch, &uFlag));
    assert(compOut == &dummyComp);
    assert(native_dpu_ubwc_companion_matches(0x931000000ull, &dummyComp, true));
    assert(!native_dpu_ubwc_companion_matches(0x931000000ull, nullptr, true));
    assert(native_dpu_ubwc_companion_matches_layout(0x931000000ull, &dummyComp, true, uTotal, uOff, uPitch, uFlag));
    assert(!native_dpu_ubwc_companion_matches_layout(0x931000000ull, &dummyComp, true, uTotal, uOff, uPitch + 256, uFlag));
    native_adreno_clear_ubwc_by_companion(&dummyComp);
    assert(native_dpu_ubwc_companion_matches(0x931000000ull, &dummyComp, false));
    native_dpu_set_scanout_slot(0u, 0u);
    native_dpu_set_scanout_slot(4u, 0u);
    native_dpu_set_scanout_slot(11u, 0u);
    assert(!native_adreno_is_dpu_scanout_surface(0x930000000ull));
    assert(!native_adreno_is_dpu_scanout_surface(0x950000000ull));
    assert(!native_adreno_is_dpu_scanout_surface(0x970000000ull));

    // 8b. Blank must keep live companion key busy until hardware confirms blank CTL_FLUSH latch!
    assert(ops->blank(ops->context, true));
    assert(native_dpu9_live_diag[10] == 0u && native_dpu9_live_diag[11] == 0u); // lastPlan reset on blank!
    assert(ops->frameCounter(ops->context) == 0u);
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    assert(!ops->pollLatched(ops->context, &confirm));
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->scanoutBusy(ops->context, layers[0].surface.first));

    // Stop while blank CTL_FLUSH stays pending must NOT prematurely clear slots.
    assert(ops->blank(ops->context, false));
    assert(!gDpu9.hasLayout);
    assert(ops->present(ops->context, layers, 2u, false, &hint));
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    ops->stop(ops->context);
    assert(gDpu9.stopPendingClear);
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    ops->stop(ops->context);
    assert(!gDpu9.started && !native_dpu_ubwc_ready());
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm)); // complete late latch from prior stop timeout!
    assert(!ops->scanoutBusy(ops->context, layers[0].surface.first));
    const uint32_t latchesBeforeIdle = gDpu9.latches;
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(gDpu9.latches == latchesBeforeIdle);

    // 8c. Separate CTL_FLUSH write-1-to-set vs hardware latch: verify BOTH clear orders
    // (LM/CTL clears first leaving residual SSPP-only bit, AND SSPP clears first leaving LM/CTL-only)
    // across stop + restart with distinct live and staged companion keys.
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    const uint64_t oldLiveKey = layers[0].surface.first;
    assert(ops->scanoutBusy(ops->context, oldLiveKey));

    native_dpu::LayerDesc stagedLayer = layers[0];
    stagedLayer.surface.first = 0x940000000ull;
    stagedLayer.surface.last = 0x940800000ull;
    stagedLayer.surface.anchorPa = 0x994000000ull;
    stagedLayer.iova = 0x14000000u;
    const uint64_t newStagedKey = stagedLayer.surface.first;
    assert(ops->present(ops->context, &stagedLayer, 1u, false, &hint));
    const uint32_t unlatchedMask = gDpu9.pendingFlushMask;
    const uint32_t ssppOnlyBits = unlatchedMask & ~kCtlNonSsppBits;
    assert(ssppOnlyBits != 0u);
    assert((mock.mdp[kCtlFlushOff] & unlatchedMask) == unlatchedMask);

    // Blank refused while SSPP flush is still pending.
    assert(!ops->blank(ops->context, true));
    assert(gDpu9.pendingFlushMask == unlatchedMask);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    assert(ops->scanoutBusy(ops->context, newStagedKey));

    // Stop while CTL_FLUSH stays set: ORs CTL|LM bits without clearing residual SSPP bits.
    const uint32_t relBeforeStop = gGpuWakes;
    ops->stop(ops->context);
    assert(gDpu9.stopPendingClear);
    assert((gDpu9.pendingFlushMask & ssppOnlyBits) == ssppOnlyBits);
    assert((gDpu9.pendingFlushMask & kCtlNonSsppBits) == kCtlNonSsppBits);
    assert(gGpuWakes == relBeforeStop);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    assert(ops->scanoutBusy(ops->context, newStagedKey));

    // Order A: Hardware clears CTL|LM bits first, leaving ONLY residual SSPP bit(s) set.
    mock.hwLatchClear(kCtlNonSsppBits);
    assert((mock.mdp[kCtlFlushOff] & kCtlNonSsppBits) == 0u);
    assert((mock.mdp[kCtlFlushOff] & ssppOnlyBits) == ssppOnlyBits);
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relBeforeStop);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    assert(ops->scanoutBusy(ops->context, newStagedKey));

    // Restart while ONLY residual SSPP bit is set: mask & both keys must survive restart.
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert((gDpu9.pendingFlushMask & ssppOnlyBits) == ssppOnlyBits);
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(!ops->present(ops->context, layers, 1u, false, &hint));
    assert(gGpuWakes == relBeforeStop);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    assert(ops->scanoutBusy(ops->context, newStagedKey));

    // Now clear the residual SSPP bit: poll retires both keys and wakes Adreno once.
    mock.hwLatchClear(ssppOnlyBits);
    assert(mock.mdp[kCtlFlushOff] == 0u);
    assert(ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relBeforeStop + 1u);
    assert(!ops->scanoutBusy(ops->context, oldLiveKey));
    assert(!ops->scanoutBusy(ops->context, newStagedKey));
    assert(!gDpu9.stopPendingClear && gDpu9.pendingFlushMask == 0u);

    // Order B (reverse clear order): SSPP clears first while CTL|LM bits remain set.
    assert(ops->blank(ops->context, false));
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(ops->present(ops->context, &stagedLayer, 1u, false, &hint));
    const uint32_t relBeforeOrderB = gGpuWakes;
    ops->stop(ops->context);
    assert(gDpu9.stopPendingClear);
    mock.hwLatchClear(ssppOnlyBits);
    assert((mock.mdp[kCtlFlushOff] & ssppOnlyBits) == 0u);
    assert((mock.mdp[kCtlFlushOff] & kCtlNonSsppBits) == kCtlNonSsppBits);
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relBeforeOrderB);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    assert(ops->scanoutBusy(ops->context, newStagedKey));
    mock.hwLatchClear(kCtlNonSsppBits);
    assert(ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relBeforeOrderB + 1u);
    assert(!ops->scanoutBusy(ops->context, oldLiveKey));
    assert(!ops->scanoutBusy(ops->context, newStagedKey));
    assert(!gDpu9.stopPendingClear && gDpu9.pendingFlushMask == 0u);

    // 8d. Monotonic 50 ms deadline in dpu9Stop():
    // (i) Scheduling delay: 15 ms per sleep exits after 4 sleeps (60 ms >= 50 ms), not 50 sleeps.
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    mock.sleepStepNs = 15000000ull;
    mock.sleepCalls = 0u;
    mock.eventCount = 0u;
    ops->stop(ops->context);
    assert(mock.sleepCalls == 4u);
    assert(gDpu9.stopPendingClear);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->scanoutBusy(ops->context, oldLiveKey));

    // (ii) Shared Phase 1 + Phase 2 50 ms deadline: Phase 1 clears at 30 ms, Phase 2 clears at exact 50 ms.
    mock.sleepStepNs = 1000000ull;
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    const uint64_t t0 = mock.nowNs;
    mock.sleepCalls = 0u;
    mock.events[0] = {t0 + 30000000ull, 0xffffffffu, false};
    mock.events[1] = {t0 + 50000000ull, 0xffffffffu, false};
    mock.eventCount = 2u;
    ops->stop(ops->context);
    assert(!gDpu9.stopPendingClear);
    assert(!ops->scanoutBusy(ops->context, oldLiveKey));
    assert(mock.sleepCalls == 50u);

    // (iii) Phase 2 clearing at 51 ms (past 50 ms deadline) times out and preserves slot protection.
    mock.eventCount = 0u;
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    const uint64_t t1 = mock.nowNs;
    mock.sleepCalls = 0u;
    mock.events[0] = {t1 + 30000000ull, 0xffffffffu, false};
    mock.events[1] = {t1 + 51000000ull, 0xffffffffu, false};
    mock.eventCount = 2u;
    ops->stop(ops->context);
    assert(gDpu9.stopPendingClear);
    assert(ops->scanoutBusy(ops->context, oldLiveKey));
    assert(mock.sleepCalls == 50u);
    mock.eventCount = 0u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->scanoutBusy(ops->context, oldLiveKey));
    assert(ops->start(ops->context, 3048u, 2032u, 120u));

    // 8e. Non-identity 24 MHz clock + dedicated final pre-exit poll test.
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    mock.sleepStepNs = 20000000ull; // 20 ms -> 3 sleeps = 60 ms >= 50 ms
    mock.sleepCalls = 0u;
    mock.ctlFlushReads = 0u;
    mock.eventCount = 0u;
    const uint64_t t2 = mock.nowNs;
    mock.clearOnCtlFlushRead = 5u;
    mock.clearOnReadMinNs = t2 + 60000000ull;
    ops->stop(ops->context);
    assert(mock.sleepCalls == 3u);
    assert(mock.ctlFlushReads == 5u);
    assert(mock.clearOnCtlFlushRead == 0u);
    assert(!gDpu9.stopPendingClear);
    assert(!ops->scanoutBusy(ops->context, oldLiveKey));
    mock.clearOnReadMinNs = 0ull;
    mock.sleepStepNs = 1000000ull;

    // 8f. Seqlock unstable-reader wakeup & zero duplicate callbacks.
    // (i) Empty-slot stop with unstable reader emits 1 wake callback.
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    __atomic_fetch_add(&gDpu9.busy.seq, 1u, __ATOMIC_SEQ_CST);
    assert(ops->scanoutBusy(ops->context, 0x99990001ull));
    __atomic_fetch_add(&gDpu9.busy.seq, 1u, __ATOMIC_SEQ_CST);
    const uint32_t relEmptyBefore = gGpuWakes;
    mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u; // UEFI VIG0/1 must detach even without keys
    ops->stop(ops->context);
    assert(gGpuWakes == relEmptyBefore + 1u);

    // (ii) Staging (dpu9Present) with unstable reader emits 1 wake callback immediately.
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    __atomic_fetch_add(&gDpu9.busy.seq, 1u, __ATOMIC_SEQ_CST);
    assert(ops->scanoutBusy(ops->context, 0x99990002ull));
    __atomic_fetch_add(&gDpu9.busy.seq, 1u, __ATOMIC_SEQ_CST);
    const uint32_t relStageBefore = gGpuWakes;
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    assert(gGpuWakes == relStageBefore + 1u);

    // (iii) Normal first promotion emits 0 wakes (nothing retired); replacing old live key and
    // blank clear each emit EXACTLY 1 callback (no duplicates!).
    const uint32_t relFirstProm = gGpuWakes;
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relFirstProm);

    const uint32_t relReplace = gGpuWakes;
    assert(ops->present(ops->context, &stagedLayer, 1u, false, &hint));
    assert(gGpuWakes == relReplace);
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relReplace + 1u);

    const uint32_t relBlank = gGpuWakes;
    assert(ops->blank(ops->context, true));
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relBlank + 1u);
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(gGpuWakes == relBlank + 1u);

    // Repeat blank(true) is idempotent and keeps protection until CTL_FLUSH clears.
    assert(ops->blank(ops->context, false));
    assert(ops->present(ops->context, layers, 1u, false, &hint));
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(ops->blank(ops->context, true));
    assert(ops->blank(ops->context, true));
    assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
    mock.nowNs += 1000u;
    mock.hwLatchClearAll();
    assert(ops->blank(ops->context, true));
    assert(!ops->scanoutBusy(ops->context, layers[0].surface.first));
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->pollLatched(ops->context, &confirm));
    assert(ops->blank(ops->context, false));
    mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
    assert(ops->blank(ops->context, true)); // immediate hardware latch
    assert(!gDpu9.blankPendingClear);
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->pollLatched(ops->context, &confirm));
    // A second submission can observe the previous latch before either is polled.
    assert(ops->present(ops->context, layers, 1u, false, nullptr));
    mock.hwLatchClearAll();
    assert(ops->blank(ops->context, true));
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, &confirm));
    assert(ops->pollLatched(ops->context, &confirm));
    assert(!ops->pollLatched(ops->context, &confirm));
    ops->stop(ops->context);
    assert(!gDpu9.started && !native_dpu_ubwc_ready());

    // 9. Verify UBWC 4.0 (0x40000000) maps ctrl2=2 (not 3).
    mock.mdss[kMdssUbwcDecHwVer] = 0x40000000u;
    mock.hbb = 16u;
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    assert(native_dpu_ubwc_ready());
    assert(native_dpu_ubwc_hbb() == 16u);
    assert(mock.mdss[kMdssUbwcStaticReg] == 0x103eu);
    assert(mock.mdss[kMdssUbwcCtrl2Reg] == 2u);
    assert(mock.mdss[kMdssUbwcPredModeReg] == 1u);

    // WindowServer passes four descriptors even for a two-layer desktop.
    // Move a 128x128 BGRA cursor across the 1524px seam with external DP active.
    gHostDpActive = true;
    native_dpu::LayerDesc desktop[4]{};
    desktop[0] = layers[0];
    desktop[0].surface.iova = desktop[0].iova;
    auto &cursor = desktop[1];
    cursor = layers[1];
    cursor.format = native_dpu::kFmtBgra8;
    cursor.stride = 128u * 4u;
    cursor.iova = cursor.surface.iova = 0x30000000u;
    cursor.geom = {0, 0, 128, 128, 0, 32, 128, 128};
    const auto latch = [&] {
        assert(!ops->pollLatched(ops->context, nullptr));
        mock.mdp[ctl0 + sm8550_dpu9::kCtlFlush] = 0u;
        assert(ops->pollLatched(ops->context, nullptr));
    };
    const uint32_t twoBefore = native_dpu9_layer_stats[1][2];
    for (uint32_t x : {1396u, 1397u, 1460u, 1523u, 1524u, 2920u}) {
        cursor.geom.dx = x;
        assert(ops->canScanout(ops->context, desktop, 4u));
        assert(ops->present(ops->context, desktop, 4u, true, nullptr));
        const auto &plan = gDpu9.lastPlan;
        assert(gDpu9.srcSplit && plan.activeMask == 3u && !plan.usesDma45);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrc0Addr] == desktop[0].iova);
        assert(mock.mdp[v1 + sm8550_dpu9::kSsppSrc0Addr] == desktop[0].iova);
        uint32_t pixels = 0;
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            if (a.layer != 1u) continue;
            assert(a.stage == 6u && a.pipe == 4u + a.slice && a.rect == 0u);
            const uint32_t dma = sm8550_dpu9::dmaBase(a.slice);
            const uint32_t width = a.ox1 - a.ox0;
            assert(a.ox0 == x + pixels && a.ox1 <= (a.slice + 1u) * 1524u);
            assert(mock.mdp[dma + sm8550_dpu9::kSsppSrcXy] == pixels);
            assert(mock.mdp[dma + sm8550_dpu9::kSsppOutXy] == ((32u << 16) | (x + pixels)));
            assert(mock.mdp[dma + sm8550_dpu9::kSsppSrcSize] == ((128u << 16) | width));
            assert(mock.mdp[dma + sm8550_dpu9::kSsppOutSize] == ((128u << 16) | width));
            assert(mock.mdp[dma + sm8550_dpu9::kSsppSrcFormat] & (1u << 8));
            pixels += width;
        }
        assert(pixels == 128u && !ops->scanoutBusy(ops->context, cursor.surface.first));
        latch();
    }
    assert(native_dpu9_layer_stats[1][2] == twoBefore + 6u);
#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
    testCursorPosition(ops, mock, desktop, ubwcLayer);
#endif
    // A sparse mask (layers 0, 1 and 3) counts three active layers, not four.
    desktop[3] = cursor;
    desktop[3].geom.dx = 32u;
    desktop[3].iova = desktop[3].surface.iova = 0x34000000u;
    assert(ops->present(ops->context, desktop, 4u, true, nullptr));
    latch();
    assert(gDpu9.lastPlan.activeMask == 0xbu);
    assert(native_dpu9_layer_stats[0][3] == 1u && native_dpu9_layer_stats[1][3] == 1u);
#if defined(NATIVE_DPU_HAS_CURSOR_POSITION)
    mock.mdpWrites = 0u;
    --cursor.geom.dx;
    assert(ops->present(ops->context, desktop, 4u, true, nullptr));
    assert(mock.mdpWrites == 2u && mock.mdp[kCtlFlushOff] == sm8550_dpu9::rm::ctlFlushBit(5u));
    latch();
#endif
    desktop[3].active = false;
    assert(ops->present(ops->context, desktop, 4u, true, nullptr));
    latch();
    // Touch hides only the cursor. Keep both desktop pipes and the panel on.
    cursor.active = false;
    const uint32_t oneBefore = native_dpu9_layer_stats[1][1];
    const auto hide = dpuSnapshot();
    assert(ops->present(ops->context, desktop, 4u, true, nullptr));
    expectPresent(hide, 5, true);
    latch();
    assert(!gDpu9.blanked && gDpu9.lastPlan.activeMask == 1u && gDpu9.lastPlan.pipeMask == 3u);
    assert(native_dpu9_layer_stats[1][1] == oneBefore + 1u);
    // Blank MUST be refused while a present flush is still pending, preserving protection
    // and counting the present confirmation (not blank) once hardware latches it.
    assert(ops->present(ops->context, desktop, 4u, true, nullptr));
    assert(!ops->blank(ops->context, true));
    assert(ops->scanoutBusy(ops->context, desktop[0].surface.first));
    latch();
    assert(native_dpu9_layer_stats[1][1] == oneBefore + 2u);
    assert(native_dpu9_layer_stats[1][0] == 1u);
    // Once latched, blank is accepted, holds protection until blank latches, and does not
    // increment frame confirmation counters.
    assert(ops->blank(ops->context, true));
    assert(ops->scanoutBusy(ops->context, desktop[0].surface.first));
    latch();
    assert(!ops->scanoutBusy(ops->context, desktop[0].surface.first));
    assert(native_dpu9_layer_stats[1][1] == oneBefore + 2u);
    assert(native_dpu9_layer_stats[1][0] == 1u);
    gHostDpActive = false;
    ops->stop(ops->context);

    // Neither in-place linear nor video scanout blocks GPU writers. Both still fetch.
    auto linear = layers[0];
    linear.surface.anchorPa = linear.surface.first;
    for (auto *layer : {&linear, &vid}) {
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, layer, 1u, false, nullptr));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        assert(gDpu9.busy.isEmpty() && !ops->scanoutBusy(ops->context, layer->surface.first));
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlFetchPipeActive]);
        mock.sleepCalls = 0;
        mock.events[0] = {mock.nowNs + 3000000u, ~kCtlFlushLm1, false};
        mock.events[1] = {mock.nowNs + 7000000u, kCtlFlushLm1, false};
        mock.eventCount = 2;
        ops->stop(ops->context);
        assert(mock.sleepCalls == 7 && !gDpu9.stopPendingClear && !gDpu9.usedPipeMask);
        assert(!mock.mdp[ctl0 + sm8550_dpu9::kCtlFetchPipeActive]);
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayer0] == kCtlBorderEn);
        assert(mock.mdp[ctl0 + sm8550_dpu9::kCtlLayer0 + 4u] == kCtlBorderEn);
        mock.eventCount = 0;
    }

    // Three full-width overlays force the last pair onto DMA4/5.
    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    four[1].geom = four[2].geom;
    four[1].stride = four[2].stride;
    four[1].surface.pages = four[2].surface.pages;
    const auto confirmedFour = native_dpu9_layer_stats[1][4];
    assert(ops->present(ops->context, four, 4u, false, nullptr));
    assert((gDpu9.lastPlan.pipeMask & kDma45PipeMask) == kDma45PipeMask);
    gHostDpActive = true;
    for (uint32_t clear : {0u, kCtlNonSsppBits}) {
        mock.hwLatchClear(clear);
        const auto before = mock.mdp;
        assert(!sheng_dpu9_release_dma45());
        assert(mock.mdp == before && !gDpu9.dma45DetachPending && gDpu9.hasLayout);
        assert(!ops->pollLatched(ops->context, nullptr) && gDpu9.pendingLayers == 4u);
        assert(native_dpu9_layer_stats[1][4] == confirmedFour);
    }
    // Hardware can latch before the family polls. The handoff may then
    // proceed and must preserve exactly one frame acknowledgment.
    mock.hwLatchClearAll();
    mock.duringSleep = [](MockRegs &m) { m.hwLatchClearAll(); };
    assert(sheng_dpu9_release_dma45());
    mock.duringSleep = nullptr;
    assert(native_dpu9_layer_stats[1][4] == confirmedFour + 1u);
    assert(!(gDpu9.usedPipeMask & kDma45PipeMask));
    assert(ops->pollLatched(ops->context, nullptr));
    assert(!ops->pollLatched(ops->context, nullptr));
    gHostDpActive = false;

    // A timed-out routing-only detach and the stop share one deadline. Neither
    // path may relinquish DMA4/5 when just the SSPP bits have cleared.
    assert(ops->present(ops->context, &linear, 1u, false, nullptr));
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));
    gDpu9.usedPipeMask |= kDma45PipeMask;
    gHostDpActive = true;
    assert(!sheng_dpu9_release_dma45());
    mock.hwLatchClear(~kCtlFlushCtl);
    mock.sleepCalls = 0;
    ops->stop(ops->context);
    assert(mock.sleepCalls == 50 && gDpu9.stopPendingClear && gDpu9.dma45DetachPending);
    assert((gDpu9.usedPipeMask & kDma45PipeMask) == kDma45PipeMask);
    assert(!mock.mdp[ctl0 + sm8550_dpu9::kCtlFetchPipeActive]);
    assert(!sheng_dpu9_release_dma45());
    mock.hwLatchClearAll();
    assert(ops->pollLatched(ops->context, nullptr));
    assert(!gDpu9.dma45DetachPending && !gDpu9.usedPipeMask && !gDpu9.stopPendingClear);
    // Restart with non-linear VIG0 state left behind, then submit a keyless GOP frame.
    gHostDpActive = false;
    auto gop = linear;
    gop.surface = {};
    for (auto *previous : {&vid, &ubwcLayer}) {
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, previous, 1u, false, nullptr));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
        ops->stop(ops->context);
        assert(!gDpu9.stopPendingClear);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcUnpackPat] ==
               (previous == &vid ? kSsppVideoUnpackPat : kUbwcBgraUnpackWzyx));
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        gop.iova = 0xd4000000u;
        assert(!ops->presentWithBackground(ops->context, &gop, 1u, 0u, false, nullptr));
        gop.iova = 0xb8000000u;
        assert(ops->presentWithBackground(ops->context, &gop, 1u, 0u, false, nullptr));
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcUnpackPat] == 0x03020001u);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppSrcFormat] == 0x237ffu);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
        ops->stop(ops->context);
    }

    // B3 + M6 + P4: explicit capability hook + owner/descriptor/gen-bound UBWC companion lifecycle
    // + sheng_dpu9_invalidate_layout() forces a full re-program on the next present.
    {
        const uint64_t ownerA = 101u, ownerB = 202u;
        const uint64_t anchor = 0xa8000000ull;
        int compA = 1, compB = 2, compC = 3;
        uint32_t outBytes = 0, outOff = 0, outPitch = 0, outFlag = 0;
        void *outComp = nullptr;
        const uint32_t m0 = 0x10000u, m1 = 3072u, m2 = 256u, total = m0 + m1 * 2048u;
        const uint64_t compPaA = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&compA));
        const uint64_t compPaB = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&compB));
        const uint64_t compPaC = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&compC));
        assert(native_adreno_ubwc_companion_state_ready());
        // Zero owner or zero generation rejected.
        assert(!native_adreno_note_ubwc_companion_pending_owned(0u, anchor, &compA, total, m0, m1, m2, 1u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 0u));
        // Store pending (ownerA, anchor, compA, gen=1): invisible to query, retain, ready-hook, and active companionMatches.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 1u));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaA, total, m0, m1, m2));
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        assert(!native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && !outComp);
        assert(!native_dpu_ubwc_companion_matches(anchor, &compA, true));
        assert(native_dpu_ubwc_companion_matches(anchor, nullptr, false));
        // Cross-owner replace / commit / invalidate rejected; same (ownerA, gen=1) with different compDesc rejected.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerB, anchor, &compB, total, m0, m1, m2, 1u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compC, total, m0, m1, m2, 1u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerB, anchor, &compA, 1u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compB, 1u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 99u));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerB, anchor, &compA, 1u));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compB, 1u));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compA, 99u));
        // Matching 4-tuple commit -> now visible to query, retain, ready-hook, and companionMatches.
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 1u));
        assert(native_adreno_ubwc_companion_ready(anchor, compPaA, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaB, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor + 4096u, compPaA, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(0u, compPaA, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, 0u, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaA, total + 4096u, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaA, total, m0 + 4096u, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaA, total, m0, m1 + 256u, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaA, total, m0, m1, m2 + 64u));
        // Cross-anchor companion PA collision rejected cleanly.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor + 0x100000ull, &compA, total, m0, m1, m2, 5u));
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag) && outBytes == total);
        assert(native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && outComp == &compA);
        assert(native_dpu_ubwc_companion_matches(anchor, &compA, true));
        // Replace by same owner with (compB, gen=2): invisible again; stale (compA, gen=1) cannot commit/invalidate gen=2.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1, m2, 2u));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaA, total, m0, m1, m2));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaB, total, m0, m1, m2));
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        assert(!native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compA, 1u));
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 1u));
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compB, 2u));
        assert(native_adreno_ubwc_companion_ready(anchor, compPaB, total, m0, m1, m2));
        assert(native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) && outComp == &compB);
        // N-M2: stale pending registration (gen=1 < current gen=2) must NOT overwrite or hide gen=2.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 1u));
        assert(native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) &&
               outComp == &compB && outBytes == total && outOff == m0 && outPitch == m1 && outFlag == m2);
        // N-M2: identical tuple with conflicting layout metadata must be rejected; exact parity stays idempotent.
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total + 4096u, m0, m1, m2, 2u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0 + 4096u, m1, m2, 2u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1 + 256u, m2, 2u));
        assert(!native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1, m2 + 64u, 2u));
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compB, total, m0, m1, m2, 2u));
        assert(native_dpu_retain_ubwc_companion(anchor, &outComp, &outBytes, &outOff, &outPitch, &outFlag) &&
               outComp == &compB && outBytes == total && outOff == m0 && outPitch == m1 && outFlag == m2);
        // Matching 4-tuple invalidate removes gen=2 cleanly.
        assert(native_adreno_invalidate_ubwc_companion_owned(ownerA, anchor, &compB, 2u));
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaB, total, m0, m1, m2));
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        // M8: legacy clear_ubwc_by_anchor() and legacy note_ubwc_companion() MUST NOT remove/overwrite ownerId != 0 entries.
        assert(native_adreno_note_ubwc_companion_pending_owned(ownerA, anchor, &compA, total, m0, m1, m2, 3u));
        assert(!native_adreno_note_ubwc_companion(anchor, &compC, total, m0, m1, m2));
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 3u));
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        // Clear-by-companion still works for pending/owned entries regardless of ready flag.
        native_adreno_clear_ubwc_by_companion(&compA);
        assert(!native_adreno_commit_ubwc_companion_owned(ownerA, anchor, &compA, 3u));
        // Legacy clear_ubwc_by_anchor() still removes unowned (ownerId == 0) companion entries.
        assert(native_adreno_note_ubwc_companion(anchor, &compC, total, m0, m1, m2));
        assert(native_adreno_ubwc_companion_ready(anchor, compPaC, total, m0, m1, m2));
        assert(native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));
        native_adreno_clear_ubwc_by_anchor(anchor);
        assert(!native_adreno_ubwc_companion_ready(anchor, compPaC, total, m0, m1, m2));
        assert(!native_dpu_query_ubwc_surface(anchor, &outBytes, &outOff, &outPitch, &outFlag));

        // sheng_dpu9_invalidate_layout() resets layout + cached HW-block masks so a post-sleep
        // fast-flip reprograms LM_BLEND0/1, border color, and pipe QoS/UBWC/CSC/CP state cleanly,
        // and clears stale CSC10/FP16/UBWC hardware blocks even when MDSS did not power-collapse.
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, &vid, 1u, false, nullptr));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        assert(gDpu9.hasLayout && gDpu9.lmBlendInited && gDpu9.hasAppliedBg && gDpu9.cscPipeMask == 0x3u);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppCsc10Offset] == 3u);
        // Simulate stale FP16/UBWC state left on hardware across a non-collapse wake.
        mock.mdp[v0 + sm8550_dpu9::kSsppFp16Rec0Offset] = 0x10u;
        mock.mdp[v1 + sm8550_dpu9::kSsppFp16Rec0Offset] = 0x10u;
        mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] = kUbwcStaticCtrlRgb40;
        mock.mdp[v0 + sm8550_dpu9::kSsppSrcYstride1] = 256u;
        // Simulate MMCX collapse wiping LM0/LM1 blend stages and border color to reset 0.
        for (unsigned lm = 0; lm < 2u; ++lm) {
            const uint32_t lb = sm8550_dpu9::lmBase(lm);
            mock.mdp[lb + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset] = 0u;
            mock.mdp[lb + kLmBlendBase + 4u * kLmBlendStride + kLmBlendOpOffset] = 0u;
            mock.mdp[lb + sm8550_dpu9::kLmBorderColor0] = 0xdeadbeefu;
        }
        const auto fullBefore = gDpu9.fullPrograms;
        sheng_dpu9_invalidate_layout();
        assert(!gDpu9.hasLayout && !gDpu9.lmBlendInited && !gDpu9.hasAppliedBg &&
               gDpu9.initedPipeMask == 0u && gDpu9.ubwcPipeMask == 0u &&
               gDpu9.cscPipeMask == 0u && gDpu9.cpPipeMask == 0u);
        assert(ops->present(ops->context, &linear, 1u, true, nullptr));
        assert(gDpu9.fullPrograms == fullBefore + 1u);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppCsc10Offset] == 0u &&
               mock.mdp[v1 + sm8550_dpu9::kSsppCsc10Offset] == 0u);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppFp16Rec0Offset] == 0u &&
               mock.mdp[v1 + sm8550_dpu9::kSsppFp16Rec0Offset] == 0u);
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] == 0u &&
               mock.mdp[v0 + sm8550_dpu9::kSsppSrcYstride1] == 0u);
        for (unsigned lm = 0; lm < 2u; ++lm) {
            const uint32_t lb = sm8550_dpu9::lmBase(lm);
            assert(mock.mdp[lb + kLmBlendBase + 3u * kLmBlendStride + kLmBlendOpOffset] == kLmBlendOpOpaque);
            assert(mock.mdp[lb + kLmBlendBase + 4u * kLmBlendStride + kLmBlendOpOffset] == kLmBlendOpPremul);
            assert(mock.mdp[lb + sm8550_dpu9::kLmBorderColor0] == 0u);
        }
        assert(gDpu9.curLm0B3Op == kLmBlendOpOpaque && gDpu9.curLm0B4Op == kLmBlendOpPremul);
        assert(gDpu9.curLm1B3Op == kLmBlendOpOpaque && gDpu9.curLm1B4Op == kLmBlendOpPremul);
        assert(native_dpu9_lm1_diag[0] == kLmBlendOpOpaque && native_dpu9_lm1_diag[1] == kLmBlendOpPremul);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, nullptr));
        mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
        ops->stop(ops->context);
    }

    // 10. PR #291 DISP_CC physical clock-gating MMIO guard: every MMIO entrypoint must skip all
    //     MDSS/MDP/DSI accesses cleanly when sheng_display_standby_mmio_enter() returns false,
    //     keep enter/exit 1:1 balanced, never hold mmio_enter across sleeps/callbacks, and defer
    //     dpu9Stop() mixer detachment safely until clocks return.
    {
        assert(gHostMmioActive == 0u && gHostMmioEnters == gHostMmioExits);
        // (i) m2: start() refused with zero MMIO AND zero topo/lifecycleEpoch mutation when gated
        //     (both via clocks_gated()==true pre-check AND racing clocks_gated()==false + mmio_enter()==false).
        const auto savedTopo = gDpu9.topo;
        const uint64_t savedEpoch = gDpu9.lifecycleEpoch;
        gHostClocksGated = true;
        gHostMmioAllow = false;
        const uint32_t accStart = gHostMmioAccesses;
        assert(!ops->start(ops->context, 1920u, 1080u, 60u));
        assert(!gDpu9.started && gHostMmioAccesses == accStart && gHostMmioActive == 0u);
        assert(gDpu9.topo.width == savedTopo.width && gDpu9.topo.height == savedTopo.height);
        assert(gDpu9.lifecycleEpoch == savedEpoch);
        gHostClocksGated = false;
        assert(!ops->start(ops->context, 1920u, 1080u, 60u));
        assert(!gDpu9.started && gHostMmioAccesses == accStart && gHostMmioActive == 0u);
        assert(gDpu9.topo.width == savedTopo.width && gDpu9.topo.height == savedTopo.height);
        assert(gDpu9.lifecycleEpoch == savedEpoch);

        // (ii) Active session with companion key + DMA4/5 route: all entrypoints skip MMIO when gated.
        gHostMmioAllow = true;
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        // An authorized pre-sleep replacement can present and latch with
        // logical readiness withdrawn as long as the physical pin succeeds.
        gAuditReady = false;
        assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        gAuditReady = true;
        assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        assert(ops->frameCounter(ops->context) > 0u);
        gDpu9.usedPipeMask |= kDma45PipeMask;

        gHostMmioAllow = false;
        const uint32_t accGated = gHostMmioAccesses;
        const uint32_t presentsBefore = gDpu9.presents;
        auto denied = dpuSnapshot();
        assert(!ops->present(ops->context, &layers[0], 1u, true, &hint));
        expectPresent(denied, 10);
        denied = dpuSnapshot();
        assert(!ops->presentWithBackground(ops->context, &layers[0], 1u, 0xff000000u, false, &hint));
        expectPresent(denied, 10);
        assert(gDpu9.presents == presentsBefore);
        assert(!ops->blank(ops->context, true) && !gDpu9.blanked);
        assert(ops->frameCounter(ops->context) == 0u);
        assert(!ops->scheduleVfpDcs(ops->context, dcs, sizeof(dcs), 0u));
        assert(!sheng_dpu9_release_dma45() && !gDpu9.dma45DetachPending);
        assert(gHostMmioAccesses == accGated);

        // (iii) dpu9Stop() while gated: ZERO MMIO, defers mixer detach (stopNeedsDetach=true),
        //       preserves companion busy key, and pollLatched while still gated does ZERO MMIO.
        ops->stop(ops->context);
        assert(!gDpu9.started && gDpu9.stopPendingClear && gDpu9.stopNeedsDetach && !gDpu9.blanked);
        assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        assert(!ops->pollLatched(ops->context, &confirm));
        assert(gHostMmioAccesses == accGated && gHostMmioActive == 0u);

        // Once clocks return, pollLatched performs deferred mixer detach, keeps key busy until blank latches,
        // then retires key & wakes Adreno cleanly on latch confirmation.
        gHostMmioAllow = true;
        const uint32_t wakesBeforeDeferred = gGpuWakes;
        assert(!ops->pollLatched(ops->context, &confirm));
        assert(!gDpu9.stopNeedsDetach && gDpu9.blanked && gDpu9.blankPendingClear && gDpu9.stopPendingClear);
        assert(gDpu9.pendingFlushMask != 0u && ops->scanoutBusy(ops->context, layers[0].surface.first));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert(!gDpu9.stopPendingClear && !gDpu9.blankPendingClear && !ops->scanoutBusy(ops->context, layers[0].surface.first));
        assert(gGpuWakes == wakesBeforeDeferred + 1u);

        // (iv) dpu9Stop() while gated with BOTH shown key A and unlatched staged key B:
        //      ungate with B already latched by HW -> first poll promotes B (retires A + wakes once)
        //      and submits deferred blank detach while keeping B busy; second poll retires B.
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert(ops->present(ops->context, &stagedLayer, 1u, false, &hint));
        assert(ops->scanoutBusy(ops->context, oldLiveKey) && ops->scanoutBusy(ops->context, newStagedKey));

        gHostMmioAllow = false;
        const uint32_t accDual = gHostMmioAccesses;
        assert(!ops->pollLatched(ops->context, &confirm));
        ops->stop(ops->context);
        assert(gHostMmioAccesses == accDual && gDpu9.stopNeedsDetach && gDpu9.stopPendingClear);
        assert(ops->scanoutBusy(ops->context, oldLiveKey) && ops->scanoutBusy(ops->context, newStagedKey));

        gHostMmioAllow = true;
        mock.hwLatchClearAll(); // HW finished latching stagedLayer before blank detach
        const uint32_t wakesDual = gGpuWakes;
        assert(!ops->pollLatched(ops->context, &confirm));
        assert(!ops->scanoutBusy(ops->context, oldLiveKey) && ops->scanoutBusy(ops->context, newStagedKey));
        assert(gGpuWakes == wakesDual + 1u && !gDpu9.stopNeedsDetach && gDpu9.stopPendingClear);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert(!ops->scanoutBusy(ops->context, newStagedKey) && !gDpu9.stopPendingClear);
        assert(gGpuWakes == wakesDual + 2u);

        // (v) Mid-sleep gating during dpu9Stop() and sheng_dpu9_release_dma45() aborts cleanly
        //     without touching MDP registers after wakeup.
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        gDpu9.usedPipeMask |= kDma45PipeMask;
        uint32_t accAtGate = 0u;
        mock.duringSleep = [](MockRegs &) { gHostMmioAllow = false; };
        assert(!sheng_dpu9_release_dma45());
        accAtGate = gHostMmioAccesses;
        assert(gDpu9.dma45DetachPending && !gHostMmioAllow && gHostMmioActive == 0u);
        // Stop while already gated aborts with zero extra MMIO.
        ops->stop(ops->context);
        assert(gHostMmioAccesses == accAtGate);
        mock.duringSleep = nullptr;
        gHostMmioAllow = true;
        // Start clears stopNeedsDetach while keeping live key busy until replaced/latched;
        // clearing the routing-only dma45DetachPending completes without inventing a frame latch ack.
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(!gDpu9.stopNeedsDetach && gDpu9.dma45DetachPending && ops->scanoutBusy(ops->context, layers[0].surface.first));
        mock.hwLatchClearAll();
        assert(!ops->pollLatched(ops->context, &confirm));
        assert(!gDpu9.dma45DetachPending && ops->scanoutBusy(ops->context, layers[0].surface.first));

        // Mid-sleep gating during dpu9Stop() Phase 2 poll exits promptly after 1 sleep with zero post-gate MMIO.
        mock.sleepCalls = 0u;
        uint32_t accWhenStopGated = 0u;
        mock.duringSleep = [](MockRegs &) { gHostMmioAllow = false; };
        ops->stop(ops->context);
        accWhenStopGated = gHostMmioAccesses;
        assert(mock.sleepCalls == 1u && !gHostMmioAllow && gDpu9.stopPendingClear && !gDpu9.stopNeedsDetach);
        assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        assert(!ops->pollLatched(ops->context, &confirm) && gHostMmioAccesses == accWhenStopGated);
        mock.duringSleep = nullptr;
        gHostMmioAllow = true;
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert(!gDpu9.stopPendingClear && !ops->scanoutBusy(ops->context, layers[0].surface.first));

        // Simulate a fresh boot with only VIG1 X indicating split mode.
        gDpu9.bootSrcSplitKnown = gDpu9.bootSrcSplit = gDpu9.srcSplit = false;
        mock.vig1OutXyReads = 0u;
        mock.mdp[sm8550_dpu9::lmBase(1u) + sm8550_dpu9::kLmOpMode] = 0u;
        mock.mdp[v1 + sm8550_dpu9::kSsppOutXy] = 1524u;
        assert(ops->start(ops->context, 3048u, 2032u, 120u) && gDpu9.srcSplit);
        auto right = layers[0];
        right.geom = {0, 0, 400, 200, 1750, 100, 400, 200};
        enum class StopPath { Undetached, Deferred, Clean };
        for (auto path : {StopPath::Undetached, StopPath::Deferred, StopPath::Clean}) {
            assert(ops->present(ops->context, &right, 1u, false, &hint));
            mock.hwLatchClearAll();
            assert(ops->pollLatched(ops->context, &confirm));
            assert(gDpu9.usedPipeMask == 2u);
            if (path == StopPath::Clean) {
                mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
                ops->stop(ops->context);
            } else {
                gHostClocksGated = true;
                gHostMmioAllow = false;
                ops->stop(ops->context);
                gHostClocksGated = false;
                gHostMmioAllow = true;
                const auto splitEpoch = gDpu9.lifecycleEpoch;
                assert(!ops->start(ops->context, 1920u, 1080u, 60u));
                assert(gDpu9.stopNeedsDetach && gDpu9.lifecycleEpoch == splitEpoch && gDpu9.deferredStopScheduled);
                if (path == StopPath::Deferred) {
                    assert(!dpu9RunDeferredStop(&gDpu9, splitEpoch));
                    mock.hwLatchClearAll();
                    assert(dpu9RunDeferredStop(&gDpu9, splitEpoch));
                }
            }
            if (path != StopPath::Undetached) {
                assert(!gDpu9.stopNeedsDetach && !gDpu9.stopPendingClear && !gDpu9.deferredStopScheduled);
            }
            assert(mock.mdp[sm8550_dpu9::lmBase(1u) + sm8550_dpu9::kLmOpMode] == 0u);
            assert((mock.mdp[v1 + sm8550_dpu9::kSsppOutXy] & 0xffffu) == 1750u);
            assert(ops->start(ops->context, 3048u, 2032u, 120u) && gDpu9.srcSplit);
            assert(mock.vig1OutXyReads == 1u && gDpu9.bootVig1OutXy == 1524u);
            assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
            assert((mock.mdp[v1 + sm8550_dpu9::kSsppOutXy] & 0xffffu) == 1524u);
            assert(gDpu9.lastCtl0L0 == gDpu9.lastCtl0L1);
            mock.hwLatchClearAll();
            assert(ops->pollLatched(ops->context, &confirm));
        }
        mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
        ops->stop(ops->context);

        // (vi) M1: gated stop preserves live NV12 CSC10 + UBWC masks across undetached restart so the
        //      next linear BGRA present explicitly disables CSC10 and resets UBWC pipe registers.
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, &vid, 1u, false, &hint));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert(gDpu9.cscPipeMask == 0x3u && mock.mdp[v0 + sm8550_dpu9::kSsppCsc10Offset] == 3u &&
               mock.mdp[v1 + sm8550_dpu9::kSsppCsc10Offset] == 3u);
        gHostClocksGated = true;
        gHostMmioAllow = false;
        ops->stop(ops->context);
        assert(gDpu9.stopNeedsDetach && gDpu9.cscPipeMask == 0x3u);
        gHostClocksGated = false;
        gHostMmioAllow = true;
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(!gDpu9.stopNeedsDetach && gDpu9.cscPipeMask == 0x3u);
        assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppCsc10Offset] == 0u &&
               mock.mdp[v1 + sm8550_dpu9::kSsppCsc10Offset] == 0u && gDpu9.cscPipeMask == 0u);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        // Same M1 regression for UBWC -> gated stop -> undetached restart -> linear BGRA.
        assert(ops->present(ops->context, &ubwcLayer, 1u, false, &hint));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert((gDpu9.ubwcPipeMask & 0x3u) == 0x3u && mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] != 0u);
        gHostClocksGated = true;
        gHostMmioAllow = false;
        ops->stop(ops->context);
        assert(gDpu9.stopNeedsDetach && (gDpu9.ubwcPipeMask & 0x3u) == 0x3u);
        gHostClocksGated = false;
        gHostMmioAllow = true;
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert((gDpu9.ubwcPipeMask & 0x3u) == 0x3u);
        assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
        assert(mock.mdp[v0 + sm8550_dpu9::kSsppUbwcStaticCtrl] == 0u &&
               mock.mdp[v1 + sm8550_dpu9::kSsppUbwcStaticCtrl] == 0u && gDpu9.ubwcPipeMask == 0u);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));

        // (vii) M2: provider-owned deferred stop continuation completes mixer detach, latch confirmation,
        //       and busy-key retirement without any further framebuffer start/poll/stop callbacks;
        //       and a successor lifecycle start cancels any pending continuation cleanly.
        mock.deferredSchedCount = 0u;
        mock.deferredCancelCount = 0u;
        mock.deferredSchedEpoch = 0u;
        gHostClocksGated = true;
        gHostMmioAllow = false;
        ops->stop(ops->context);
        const uint64_t defEpoch = gDpu9.lifecycleEpoch;
        assert(gDpu9.stopNeedsDetach && gDpu9.stopPendingClear && gDpu9.deferredStopScheduled);
        assert(mock.deferredSchedCount == 1u && mock.deferredSchedEpoch == defEpoch &&
               mock.deferredSchedDelayMs == kDeferredStopGatedRetryMs);
        assert(__atomic_load_n(&gDeferredStopEpochAtom, __ATOMIC_ACQUIRE) == defEpoch);
        assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        // Still gated: continuation does 0 MMIO and reschedules with backoff (50 -> 50 -> 250 ms).
        const uint32_t accBeforeDef = gHostMmioAccesses;
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(gHostMmioAccesses == accBeforeDef && mock.deferredSchedDelayMs == kDeferredStopGatedRetryMs);
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(gHostMmioAccesses == accBeforeDef && mock.deferredSchedDelayMs == kDeferredStopGatedRetryMs);
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(gHostMmioAccesses == accBeforeDef && mock.deferredSchedDelayMs == kDeferredStopGatedMidMs);
        // Clock restoration triggers lock-free kick with 0 ms delay.
        gHostClocksGated = false;
        gHostMmioAllow = true;
        // Soft wake with MDP halted passes physical admission but fails the audit.
        gAuditReady = false;
        assert(!ops->pollLatched(ops->context, &confirm));
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(!gHostMmioActive && gHostMmioAccesses == accBeforeDef && gDpu9.deferredStopScheduled);
        assert(gDpu9.stopNeedsDetach && ops->scanoutBusy(ops->context, layers[0].surface.first));
        gAuditReady = true;
        const uint32_t schedBeforeKick = mock.deferredSchedCount;
        sheng_dpu9_kick_deferred_stop();
        assert(mock.deferredSchedCount == schedBeforeKick + 1u && mock.deferredSchedDelayMs == 0u &&
               mock.deferredSchedEpoch == defEpoch);
        // First ungated run detaches mixers and re-arms 16 ms latch poll while keeping busy key protected.
        const uint32_t wakesBeforeDef = gGpuWakes;
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(!gDpu9.stopNeedsDetach && gDpu9.blanked && gDpu9.stopPendingClear);
        assert(mock.deferredSchedDelayMs == kDeferredStopLatchRetryMs);
        assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        // No autonomous flush reads after a failed audit, even after detach.
        const auto beforeFailedAudit = gHostMmioAccesses;
        gAuditReady = false;
        assert(!ops->pollLatched(ops->context, &confirm));
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(gHostMmioAccesses == beforeFailedAudit && !gHostMmioActive && gDpu9.stopPendingClear);
        gAuditReady = true;
        for (uint32_t delay : {16u, 32u, 64u, 128u, 256u, 512u, 1000u, 1000u}) {
            assert(!dpu9RunDeferredStop(&gDpu9, defEpoch));
            assert(mock.deferredSchedDelayMs == delay && gDpu9.deferredStopScheduled);
            assert(ops->scanoutBusy(ops->context, layers[0].surface.first));
        }
        sheng_dpu9_kick_deferred_stop();
        assert(mock.deferredSchedDelayMs == 0u);
        assert(!dpu9RunDeferredStop(&gDpu9, defEpoch) && mock.deferredSchedDelayMs == 16u);
        // After HW latches blank CTL_FLUSH, continuation retires busy key, wakes GPU, clears atom, stops rescheduling.
        mock.hwLatchClearAll();
        const uint32_t schedBeforeDone = mock.deferredSchedCount;
        assert(dpu9RunDeferredStop(&gDpu9, defEpoch));
        assert(mock.deferredSchedCount == schedBeforeDone);
        assert(!gDpu9.stopPendingClear && !gDpu9.deferredStopScheduled);
        assert(__atomic_load_n(&gDeferredStopEpochAtom, __ATOMIC_ACQUIRE) == 0u);
        assert(!ops->scanoutBusy(ops->context, layers[0].surface.first));
        assert(gGpuWakes == wakesBeforeDef + 1u);

        // Stale-epoch continuation after successor start is a pure no-op with 0 MMIO.
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(ops->present(ops->context, &layers[0], 1u, false, &hint));
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        gHostClocksGated = true;
        gHostMmioAllow = false;
        ops->stop(ops->context);
        const uint64_t staleEpoch = gDpu9.lifecycleEpoch;
        assert(gDpu9.deferredStopScheduled && staleEpoch != 0u);
        gHostClocksGated = false;
        gHostMmioAllow = true;
        const uint32_t cancelsBefore = mock.deferredCancelCount;
        assert(ops->start(ops->context, 3048u, 2032u, 120u));
        assert(mock.deferredCancelCount == cancelsBefore + 1u && !gDpu9.deferredStopScheduled);
        assert(__atomic_load_n(&gDeferredStopEpochAtom, __ATOMIC_ACQUIRE) == 0u);
        const uint32_t accBeforeStale = gHostMmioAccesses;
        assert(dpu9RunDeferredStop(&gDpu9, staleEpoch));
        assert(gHostMmioAccesses == accBeforeStale && gDpu9.started &&
               ops->scanoutBusy(ops->context, layers[0].surface.first));
        mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
        ops->stop(ops->context);
        assert(gHostMmioActive == 0u && gHostMmioEnters == gHostMmioExits && gHostMmioDenied > 0u);
    }

    assert(ops->start(ops->context, 3048u, 2032u, 120u));
    testPresentTiming(ops, mock);
    // 9. Pre-MMIO checked ownership boundary (sheng_dpu9_present_checked):
    //    - Foreign/copied ops returns Unsupported without calling claimOwner or incrementing attempts.
    //    - Null claimOwner returns Failed (reject_other) without calling hardware.
    //    - Claim rejection after prior-frame completeLatchedCommitLocked executes 0 new MMIO writes,
    //      preserves pendingLatchAcks, fires EXACTLY ONE off-lock GPU wake, counts DpuRejectOther + ownerRejects.
    //    - Claim acceptance commits cleanly and returns Submitted.
    {
        uint64_t snapBefore[DpuWords] = {};
        assert(sheng_dpu_snapshot_v1(snapBefore, DpuWords) == 1u);
        uint64_t ownerRejBefore = 0u, ownerRejNow = 0u;
        assert(sheng_dpu_owner_rejects_v1(nullptr) == 0u);
        assert(sheng_dpu_owner_rejects_v1(&ownerRejBefore) == 1u);
        NativeDpuBackendOps copiedOps = *ops;
        unsigned claimCalls = 0u;
        auto countClaim = [](void *c) -> bool { ++*static_cast<unsigned *>(c); return true; };
        // Copied ops table (even with real context) must return Unsupported.
        assert(sheng_dpu9_present_checked(&copiedOps, &layers[0], 1u, 0u, false, nullptr, countClaim, &claimCalls) ==
               ShengPresentResult::Unsupported);
        NativeDpuBackendOps foreign = *ops;
        int dummyCtx = 0;
        foreign.context = &dummyCtx;
        assert(sheng_dpu9_present_checked(&foreign, &layers[0], 1u, 0u, false, nullptr, countClaim, &claimCalls) ==
               ShengPresentResult::Unsupported);
        assert(claimCalls == 0u && sheng_dpu_owner_rejects_v1(&ownerRejNow) == 1u && ownerRejNow == ownerRejBefore);
        // Null claimOwner must be refused as Failed (counts DpuRejectOther, does not increment ownerRejects).
        assert(sheng_dpu9_present_checked(ops, &layers[0], 1u, 0u, false, nullptr, nullptr, nullptr) ==
               ShengPresentResult::Failed);
        assert(sheng_dpu_owner_rejects_v1(&ownerRejNow) == 1u && ownerRejNow == ownerRejBefore);

        // Seed two distinct busy companion frames so promoting frame B over frame A triggers an off-lock GPU wake.
        native_dpu::LayerDesc busyA = layers[0];
        busyA.surface = {0x910000000ull, 0x910800000ull, 0x911000000ull, busyA.iova, 6049u, 11u, 0x991000000ull};
        native_dpu::LayerDesc busyB = layers[0];
        busyB.surface = {0x920000000ull, 0x920800000ull, 0x921000000ull, busyB.iova, 6049u, 12u, 0x992000000ull};
        assert(sheng_dpu9_present_checked(ops, &busyA, 1u, 0u, false, nullptr, countClaim, &claimCalls) ==
               ShengPresentResult::Submitted);
        mock.hwLatchClearAll();
        assert(ops->pollLatched(ops->context, &confirm));
        assert(gDpu9.busy.isBusy(busyA.surface.first)); // busyA is now shown!

        // Submit frame B (armed) and let hardware clear CTL_FLUSH WITHOUT calling pollLatched yet.
        assert(sheng_dpu9_present_checked(ops, &busyB, 1u, 0u, true, nullptr, countClaim, &claimCalls) ==
               ShengPresentResult::Submitted);
        assert(claimCalls == 2u && gDpu9.pendingLatchAcks == 1u);
        mock.hwLatchClearAll();

        // Now submit frame C with claimOwner returning false!
        // completeLatchedCommitLocked promotes busyB over busyA -> releases busyA -> fires EXACTLY ONE off-lock GPU wake,
        // then claimOwner=false MUST abort BEFORE initLmBlendStages / SSPP / CTL MMIO!
        auto rejectClaim = [](void *c) -> bool { ++*static_cast<unsigned *>(c); return false; };
        const uint32_t mdpWritesBefore = mock.mdpWrites;
        const uint32_t presentsBefore = gDpu9.presents;
        const uint32_t acksBefore = gDpu9.pendingLatchAcks;
        const unsigned wakesBefore = gGpuWakes;
        assert(sheng_dpu9_present_checked(ops, &busyA, 1u, 0u, true, nullptr, rejectClaim, &claimCalls) ==
               ShengPresentResult::NotClaimedRetry);
        assert(claimCalls == 3u);
        assert(mock.mdpWrites == mdpWritesBefore); // ZERO new MMIO writes!
        assert(gDpu9.presents == presentsBefore);
        assert(gDpu9.pendingLatchAcks == acksBefore); // previous frame's latch ack preserved!
        assert(gGpuWakes == wakesBefore + 1u); // EXACTLY ONE off-lock GPU wake!
        assert(!gDpu9.busy.isBusy(busyA.surface.first) && gDpu9.busy.isBusy(busyB.surface.first));
        assert(sheng_dpu_owner_rejects_v1(&ownerRejNow) == 1u && ownerRejNow == ownerRejBefore + 1u);
        uint64_t snapAfter[DpuWords] = {};
        assert(sheng_dpu_snapshot_v1(snapAfter, DpuWords) == 1u);
        assert(snapAfter[DpuRejectOther] == snapBefore[DpuRejectOther] + 2u); // 1 null-claim + 1 owner-reject
        assert(ops->pollLatched(ops->context, &confirm));
        assert(gDpu9.pendingLatchAcks == 0u);
        std::puts("PASS sheng_dpu9_present_checked: Unsupported, null-claim Failed, pre-MMIO owner reject (0 MMIO, +1 off-lock GPU wake, ack preserved), Submitted");
    }
    mock.clearOnCtlFlushRead = mock.ctlFlushReads + 1u;
    ops->stop(ops->context);
    std::puts("PASS swap dpu v1, 6 rejection classes, DMA45 priority, latch wake, 32 boundary samples and 500 ns totals");

    std::printf("PASS: ShengDpu9Backend v2 host test (2-LM src_split, 4-layer, DP-safe 0x0f0f slots, LM0+1 blend, VIG0 QoS, SmartDMA REC1, CTL_LAYER_EXT4, DMA4/5 release, split QSEED4+CSC10, UBWC data+meta, 3-stage busy, mainline lifetime/deadline/clear-order guards, cursor seam, layer counters, keyless stop, routing-only flush, latch acknowledgments, lock allocation, mapped extents, pending DMA4/5, retired anchors, UBWC pending/commit/invalidate, wake layout invalidation, DISP_CC MMIO enter/exit gating)\n");
    return 0;
}
