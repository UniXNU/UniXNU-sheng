// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef SHENG_DPU9_QUEUE_HOST_TEST
#define SHENG_DPU9_QUEUE_HOST_TEST 1
#endif
#include <array>
#include <functional>
#include <initializer_list>
#include <cstddef>

using Request = const OriginalLegacySwapRequest *;
static constexpr unsigned kLegacyCurrentSwap = 8192, kRequestNext = 4040;
// 26C5035r queue cells, following the convention exercised in GOP b76f371.
struct IOMobileFramebufferLegacy {
    unsigned char prefix[kLegacyCurrentSwap]{};
    Request current = nullptr, head = nullptr;
    void *tail = &head;
    unsigned char suffix[0x23a0 - 8216]{};
#include "family.inc"
    static void *nextCell(Request r) { return const_cast<unsigned char *>(r->raw) + kRequestNext; }
    static void *prevCell(Request r) { return const_cast<unsigned char *>(r->raw) + 4048; }
    static void link(void *cell, const void *p) { std::memcpy(cell, &p, sizeof(p)); }
    static const void *at(void *cell) { const void *p; std::memcpy(&p, cell, sizeof(p)); return p; }
    void insert(Request r, bool priority) {
        void *cell = priority ? &head : tail;
        Request after = priority ? head : nullptr;
        link(prevCell(r), cell);
        link(nextCell(r), after);
        if (after) link(prevCell(after), nextCell(r));
        else tail = nextCell(r);
        link(cell, r);
    }
    void check(std::initializer_list<Request> expected) {
        void *cell = &head;
        for (auto r : expected) {
            assert(at(cell) == r && at(prevCell(r)) == cell);
            cell = nextCell(r);
        }
        assert(!at(cell) && cell == tail);
    }
    void clear_up_swap_queue_gated() { current = head = nullptr; tail = &head; }
    void completeCurrentSwap();
};
static_assert(sizeof(IOMobileFramebufferLegacy) == 0x23a0);
static_assert(offsetof(IOMobileFramebufferLegacy, head) == 8200 && offsetof(IOMobileFramebufferLegacy, tail) == 8208);

static uint64_t native_legacy_latchup_broken, native_legacy_e1_stats[16], native_legacy_last_display_wait;
static uint32_t native_legacy_scan_return[3], native_legacy_swap_timeouts;
static void *gDirectDisplay;
static void native_legacy_retirement_observed(void *) {}
enum { GpuTraceDisplayFence = 22 };
static bool (*queryRings)(uint32_t *,uint32_t *,uint32_t *,uint32_t *);
static bool (*detail)(uint32_t *,uint32_t *,uint32_t *);
static bool (*globalQuery)(uint32_t *,uint32_t *);
static bool (*lockFree)(uint32_t *,uint32_t *);
static void (*waitNote)();
#define native_adreno_both_rings_fences (*queryRings)
#define native_adreno_fences_detail (*::detail)
#define native_adreno_fences (*globalQuery)
#define native_adreno_ring_done_lockfree (*lockFree)
#define sheng_gpu_note_display_wait (*waitNote)
#define IOLog std::printf
static unsigned queries, disarms;
static bool known = true, globalBusy = false;
static uint32_t target[2] = {1, 1}, done[2] = {1, 1}, epoch = 1, watched[2];
static bool native_adreno_surface_fence(uint64_t first, uint64_t, uint64_t, NativeAdrenoSurfaceFenceInfo *s) {
    ++queries;
    if (!known) return false;
    const unsigned ring = first >= 0xc2000000;
    *s = {};
    s->global_submitted = s->surf_target[ring] = target[ring];
    s->global_retired = globalBusy ? 0 : done[ring];
    s->ring_done[0] = done[0]; s->ring_done[1] = done[1];
    s->flags = 2u << ring;
    s->recovery_epoch = epoch;
    return true;
}
static void native_adreno_arm_display_watch(uint32_t a, uint32_t b, uint32_t, bool) {
    watched[0] = a; watched[1] = b;
}
static void native_adreno_disarm_display_watch() { ++disarms; }
static bool gHostStandbyMmioReady = true;
static bool sheng_display_standby_mmio_ready(void) { return gHostStandbyMmioReady; }

// Test the boundary between hardware acceptance and the family takeover.
static std::function<void()> afterPresent;
static std::function<bool(ShengClaimOwnerFn, void *)> checkedPresentHook;
static bool forceCheckedUnsupported = false;
static unsigned checkedPresentCalls = 0, checkedOwnerRejects = 0;
static bool presentWithHook(void *ctx, const native_dpu::LayerDesc *desc, uint32_t count,
                            uint32_t background, bool fast, uint64_t *when) {
    if (!mockPresentBg(ctx, desc, count, background, fast, when)) return false;
    if (afterPresent) afterPresent();
    return true;
}
extern "C" ShengPresentResult sheng_dpu9_present_checked(
    const NativeDpuBackendOps *ops, const native_dpu::LayerDesc *layers,
    uint32_t layerCount, uint32_t backgroundArgb, bool fastFlip,
    uint64_t *outLatchHint, ShengClaimOwnerFn claimOwner, void *claimCookie) {
    ++checkedPresentCalls;
    if (forceCheckedUnsupported || !ops) return ShengPresentResult::Unsupported;
    if (gB.presentForceFail) return ShengPresentResult::Failed;
    if (checkedPresentHook) {
        if (!checkedPresentHook(claimOwner, claimCookie)) {
            ++checkedOwnerRejects;
            return ShengPresentResult::NotClaimedRetry;
        }
    } else if (claimOwner && !claimOwner(claimCookie)) {
        ++checkedOwnerRejects;
        return ShengPresentResult::NotClaimedRetry;
    }
    return presentWithHook(ops->context, layers, layerCount, backgroundArgb, fastFlip, outLatchHint)
               ? ShengPresentResult::Submitted
               : ShengPresentResult::Failed;
}
extern "C" unsigned sheng_dpu_owner_rejects_v1(uint64_t *value) {
    if (!value) return 0u;
    *value = checkedOwnerRejects;
    return 1u;
}

static constexpr unsigned kLegacySwapInfoTime = 264;
static constexpr unsigned kLegacySwapInfoHeld = 9114;

struct Display : IOMobileFramebufferLegacy {
#include "mocks.inc"
    static constexpr uint32_t kVig[2] = {0x4000, 0x6000};
    static constexpr unsigned kSwapInfoRing = 6;
    unsigned swapInfoRead = 0, swapInfoWrite = 0;
    bool hostLegacySwapTime = true;
    unsigned lastFenceWaitUs = 0, stagedStride = 0;
    bool gpuBypassNext = false, traceGpuComplete = false;
    Request gpuRequest = nullptr;
    uint64_t vblankOwnerId = 1;
    Timer wake, *wakeTimer = &wake;
    void *fenceWakeSource = this;
    bool panelPowerOff = false, standbyRequested = false, displayAwakeConfirmed = true;
    bool stopDetachPending = false;
    bool hostInGate = true;
    unsigned pmWakeInFlight = 0;
    static constexpr unsigned kMaxWakePollAttempts = 3;
    bool isStoppingOrStopped() const { return !directOn; }
    bool isBlankIntentAuthorized() const { return directOn; }
    bool armWakePoll() { wakePollArmed = true; wakeTimer->setTimeoutUS(10000); return true; }
    void armVsync() { vsyncArmed = vsyncWanted(); }
    void advanceStagedFence() { std::abort(); }
    void tryStageNext() { std::abort(); }
    void flipStagedNow() { std::abort(); }
    void cancelGpuSwap() { assert(!gpuRequest); }
    void confirmObservedLatch(uint64_t) { assert(phase1); }
    std::vector<Request> completed;
    std::vector<uint64_t> times;
    std::vector<uint64_t> swapInfoWords0;
    std::function<void()> duringCompletion;
#include "queue-methods.inc"
};
void IOMobileFramebufferLegacy::completeCurrentSwap() {
    auto &display = *static_cast<Display *>(this);
    assert(current);
    // Mirror collectCompletionReports() word[0] selection for both legacy-swap-time modes.
    uint64_t word0 = 0;
    if (display.ml && display.ml->unshownRetire) {
        word0 = 0;
    } else if (display.hostLegacySwapTime) {
        word0 = display.pendingSwapTime;
    } else {
        std::memcpy(&word0, reinterpret_cast<const unsigned char *>(this) + kLegacySwapInfoTime, sizeof(word0));
    }
    display.swapInfoWords0.push_back(word0);
    uint16_t held = 0;
    std::memcpy(&held, reinterpret_cast<const unsigned char *>(this) + kLegacySwapInfoHeld, sizeof(held));
    if (held) {
        const unsigned next = (display.swapInfoWrite + 1) % Display::kSwapInfoRing;
        if (next == display.swapInfoRead) display.swapInfoRead = (display.swapInfoRead + 1) % Display::kSwapInfoRing;
        display.swapInfoWrite = next;
    }
    display.completed.push_back(current);
    display.times.push_back(display.pendingSwapAbsTime);
    current = nullptr;
    if (display.duringCompletion) display.duringCompletion();
}
