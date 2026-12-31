// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the shipping backend with the same MMIO model as the board suite.
// Change the two hardware counters independently; manually clearing CTL
// does not imply either interface advanced.
#define main sheng_general_backend_tests
#include "sheng_dpu9_backend_host.cpp"
#undef main

static constexpr auto leftBase = sm8550_dpu9::kIntf1Base;
static constexpr auto rightBase = sm8550_dpu9::kIntf2Base;
static bool crossDuringWrite;
static void edgeWrite(void *ctx, uint32_t offset, uint32_t value) {
    mWrMdp(ctx, offset, value);
    if (crossDuringWrite && offset == kCtlFlushOff) {
        auto &m = *static_cast<MockRegs *>(ctx);
        ++m.mdp[leftBase + kIntfFrameCount];
        ++m.mdp[rightBase + kIntfFrameCount];
        crossDuringWrite = false;
    }
}

int main() {
    MockRegs m;
    failAlloc = 2;
    sheng_dpu9_backend_probe();
    const NativeDpuBackendOps *ops = sheng_dpu9_backend_ops();
    assert(registrations == 1 && nativeDpuBackendHasV2(ops));
    m.mdp[sm8550_dpu9::lmBase(1) + sm8550_dpu9::kLmOpMode] = 1u << 31;
    m.mdp[sm8550_dpu9::vigBase(1) + sm8550_dpu9::kSsppOutXy] = 1524;
    m.mdp[leftBase + kIntfTimingEn] = m.mdp[rightBase + kIntfTimingEn] = 1;
    auto &left = m.mdp[leftBase + kIntfFrameCount];
    auto &right = m.mdp[rightBase + kIntfFrameCount];
    left = 42;
    right = 41;
    gDpu9.io = {&m, mRdMdss, mWrMdss, mRdMdp, edgeWrite, mRdDsi, mWrDsi, mNow, mHbb, mBar,
                mNsToAbs, mSleepMs, mSchedDeferred, mCancelDeferred};
#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR)
    assert(ops->capabilities & native_dpu::kCapDedicatedCursor);
    assert(ops->capabilities & native_dpu::kCapCursorPosition);
    assert(ops->capabilities & native_dpu::kCapWakeCounters);
    assert(ops->capabilities & native_dpu::kCapOpaqueRgbBase);
    assert(nativeDpuBackendDefaultLayers(ops) == 4);
#endif
#if defined(NATIVE_DPU_HAS_VIDEO_CPU_STORE)
    assert(ops->capabilities & native_dpu::kCapVideoCpuStore);
#endif
    auto *ctx = ops->context;
    assert(ops->start(ctx, 3048, 2032, 120));
    native_dpu::LayerDesc video{}, rgb{};
    video.active = true;
    video.format = native_dpu::kFmtNv12Video;
    video.iova = 0x20000000u;
    video.geom = {0, 0, 1920, 1080, 0, 0, 3048, 2032};
    video.video = {0, 2073600, 1920, 1920, 3114784, 709, false, false, 0};
    video.surface = {0x910000000ull, 0x910100000ull, 0x910200000ull, video.iova, 763u, 3u, 0x910000000ull};
    rgb.active = true;
    rgb.format = native_dpu::kFmtBgra8;
    rgb.iova = 0x10000000u;
    rgb.stride = 3048u*4u;
    rgb.geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    rgb.surface = {0x900000000ull, 0x900800000ull, 0x901000000ull, rgb.iova, 6049u, 1u, 0x900000000ull};
    auto present = [&](native_dpu::LayerDesc &d, bool fast = false) {
        assert(ops->present(ctx, &d, 1u, fast, nullptr));
        assert(gDpu9.pendingFlushMask);
    };
    auto poll = [&] { return ops->pollLatched(ctx, nullptr); };
    auto done = [&] { assert(poll()); assert(!poll()); };
    const unsigned base = native_dpu9_layer_stats[1][1];
    assert(ops->frameCounter(ctx) == 41);
    present(video);
    m.hwLatchClearAll();
    ++right;
    assert(ops->frameCounter(ctx) == 42);
    // A lagging interface has only caught up to its peer.
    assert(!poll() && "left did not advance after the video flush");
    assert(native_dpu9_video_stats[VideoLeftWait]==1);
    assert(native_dpu9_video_stats[VideoFalseMinimum]==1);
    assert(!ops->present(ctx, &rgb, 1, false, nullptr) && !ops->blank(ctx, true));
    assert(native_dpu9_layer_stats[1][1] == base);
    m.nowNs += 51000000;
    assert(!poll());
    assert(native_dpu9_video_stats[VideoLeftWait]==1);
    assert(native_dpu9_video_stats[VideoFalseMinimum]==1);
    ++left;
    done();
    assert(native_dpu9_layer_stats[1][1] == base+1);

    // Reverse skew, fast flip, and a VBlank between the first CPU
    // sample and the store to CTL_FLUSH.
    left = 48; right = 49;
    present(video, true);
    ++left;
    m.hwLatchClearAll();
    assert(!poll());
    ++right;
    done();
    crossDuringWrite = true;
    present(video, true);
    assert(!crossDuringWrite);
    m.hwLatchClearAll();
    assert(!poll());
    ++left; ++right;
    done();

    // The CTL mask is independent. A gated read cannot satisfy either test.
    present(video);
    ++right; ++left;
    assert(!poll());
    m.hwLatchClearAll();
    const auto accesses = gHostMmioAccesses;
    gHostMmioAllow = false;
    assert(!poll() && gHostMmioAccesses == accesses);
    gHostMmioAllow = true;
    done();

    present(video);
    m.hwLatchClearAll();
    m.mdp[rightBase + kIntfTimingEn] = 0;
    ++left;
    assert(!poll());
    m.mdp[rightBase + kIntfTimingEn] = 1;
    ++right;
    assert(!poll()); // first restored pair is only a new baseline
    ++right;
    assert(!poll());
    ++left;
    done();

    present(video);
    m.hwLatchClearAll();
    left=5; right=1;
    assert(!poll());
    ++left; ++right;
    done();

    left=UINT32_MAX; right=UINT32_MAX;
    present(video);
    m.hwLatchClearAll();
    left=1; right=2;
    done(); // positive modular movement on both links
    present(video);
    m.hwLatchClearAll();
    left=0; ++right;
    assert(!poll());
    left=3;
    assert(!poll());
    ++left; ++right;
    done();

    present(rgb);
    m.hwLatchClearAll();
    ++left;
    assert(!poll()); // exit from video to desktop
    ++right;
    done();
    present(rgb);
    m.hwLatchClearAll();
    done(); // unchanged desktop-only behavior
    present(video);
    ++left; ++right; m.hwLatchClearAll(); done();
    assert(ops->blank(ctx, true));
    m.hwLatchClearAll();
    ++right;
    assert(!poll());
    ++left;
    done();
    // Stop runs out of its 50 ms budget on an unresolved video->RGB.
    // A combined detach needs its own sample, even if the outstanding
    // exit had already seen both links advance before the detach write.
    for (bool restart : {false, true}) {
        present(video);
        ++left; ++right; m.hwLatchClearAll(); done();
        present(rgb);
        ++left; ++right;
        const auto ticks = m.sleepCalls;
        ops->stop(ctx);
        assert(m.sleepCalls-ticks == 50u);
        const auto epoch = gDpu9.lifecycleEpoch;
        assert(gDpu9.stopPendingClear && gDpu9.blankPendingClear && gDpu9.video.pending);
        m.hwLatchClearAll();
        if (restart) {
            assert(ops->start(ctx,3048,2032,120));
            assert(gDpu9.stopPendingClear && gDpu9.video.pending);
            assert(!ops->present(ctx,&rgb,1u,false,nullptr));
            ++right;
            assert(!poll());
            ++left;
            assert(poll() && !gDpu9.stopPendingClear && !gDpu9.video.pending);
            assert(dpu9RunDeferredStop(&gDpu9,epoch));
        } else {
            assert(!dpu9RunDeferredStop(&gDpu9,epoch));
            ++left;
            assert(!dpu9RunDeferredStop(&gDpu9,epoch));
            ++right;
            assert(dpu9RunDeferredStop(&gDpu9,epoch));
            assert(!gDpu9.stopPendingClear && !gDpu9.video.pending);
            assert(ops->start(ctx,3048,2032,120));
        }
    }
    std::puts("PASS video exit superseded by stop, deferred stop and restart");
    // A new layout can remove both DMA4/5 while the previous layout
    // still owns them. DP must wait even if the latest plan is empty.
    for (bool toBlank : {false, true}) {
        native_dpu::LayerDesc planes[4] = {video,rgb,rgb,rgb};
        for (unsigned i=1; i<4; ++i) {
            planes[i].iova += i*0x2000000u;
            planes[i].surface.iova = planes[i].iova;
            planes[i].surface.first += i*0x2000000u;
            planes[i].surface.anchorPa = planes[i].surface.first;
        }
        assert(ops->present(ctx,planes,4u,false,nullptr));
        ++left; ++right; m.hwLatchClearAll(); done();
        assert(gDpu9.usedPipeMask & kDma45PipeMask);
        if (toBlank) assert(ops->blank(ctx,true));
        else present(rgb);
        assert(gDpu9.video.pending && (gDpu9.usedPipeMask & kDma45PipeMask));
        assert(!(gDpu9.lastPlan.pipeMask & kDma45PipeMask));
        const auto writes = m.mdpWrites;
        m.hwLatchClearAll();
        ++left;
        assert(!sheng_dpu9_release_dma45());
        assert(m.mdpWrites == writes && !gDpu9.dma45DetachPending);
        assert(gDpu9.video.pending && !poll());
        ++right;
        assert(sheng_dpu9_release_dma45());
        assert(!gDpu9.video.pending && !(gDpu9.usedPipeMask & kDma45PipeMask));
        done();
    }
    std::puts("PASS DP waits on the old DMA4/5 route across video exit and blank");
    assert(!gHostMmioActive && gHostMmioEnters==gHostMmioExits);
    assert(native_dpu9_video_stats[VideoRightWait] >= 1);
    assert(native_dpu9_video_stats[VideoUnavailable] == 2);
    assert(native_dpu9_video_stats[VideoReset] == 1);
    assert(native_dpu9_video_stats[VideoSuperseded] == 2);
    assert(native_dpu9_video_stats[VideoExit] >= 5);
    assert(native_dpu9_video_stats[VideoArmed] == native_dpu9_video_stats[VideoDone]+2);
    present(video);
    ++left; ++right; m.hwLatchClearAll(); done();
    for (unsigned step : {1u, 2u, 3u, 4u, 8u}) {
        const unsigned bucket = VideoPeriod1 + (step < 4 ? step-1 : 3);
        const auto before = native_dpu9_video_stats[bucket];
        present(video,true);
        left += step; right += step + 1;
        m.hwLatchClearAll(); done();
        assert(native_dpu9_video_stats[bucket] == before+1);
    }
    assert(native_dpu9_video_stats[VideoArmed] == native_dpu9_video_stats[VideoDone]+2);
    std::puts("PASS split video latch: skew, submission edge, CTL, timing reset, wrap, gated MMIO, desktop and blank");

    // Backend input only. A compositor may combine the two videos before submission.
    native_dpu::LayerDesc planes[4] = {rgb, video, video, rgb};
    planes[2].iova = 0x24000000u;
    planes[2].surface = {0x920000000ull, 0x920100000ull, 0x920200000ull,
                         planes[2].iova, 763u, 4u, 0x920000000ull};
    planes[2].geom = {0, 0, 1920, 1080, 1200, 80, 768, 432};
    planes[3].iova = 0x28000000u;
    planes[3].stride = 64u * 4u;
    planes[3].surface = {0x930000000ull, 0x930002000ull, 0x930003000ull,
                         planes[3].iova, 4u, 5u, 0x930000000ull};
    planes[3].geom = {0, 0, 64, 64, 100, 20, 64, 64};
    const auto four = native_dpu9_layer_stats[1][4];
    assert(ops->canScanout(ctx, planes, 4u));
    assert(ops->present(ctx, planes, 4u, false, nullptr));
    const auto &plan = gDpu9.lastPlan;
    assert(plan.activeMask == 0xfu);
    unsigned vigMask = 0;
    for (unsigned i = 0; i < plan.count; ++i) {
        const auto &a = plan.items[i];
        if (a.layer != 1 && a.layer != 2) continue;
        assert(sm8550_dpu9::rm::isVig(a.pipe));
        vigMask |= 1u << a.pipe;
    }
    assert(vigMask == 0xfu);
    m.hwLatchClearAll();
    ++right;
    assert(!poll() && native_dpu9_layer_stats[1][4] == four);
    ++left;
    done();
    assert(native_dpu9_layer_stats[1][4] == four + 1u);
#if defined(NATIVE_DPU_HAS_DEDICATED_CURSOR)
    // Pure cursor move under 4-layer active video must NOT re-arm dual-DSI video latch gate.
    {
        const auto armedBefore = native_dpu9_video_stats[VideoArmed];
        const auto fastBefore = gDpu9.fastFlips;
        planes[3].geom.dx += 16u;
        assert(ops->present(ctx, planes, 4u, true, nullptr));
        assert(gDpu9.fastFlips == fastBefore + 1u);
        assert(!gDpu9.video.pending && gDpu9.video.active);
        assert(native_dpu9_video_stats[VideoArmed] == armedBefore);
        m.hwLatchClearAll();
        // Latches immediately on CTL_FLUSH without waiting for INTF_1/INTF_2 frame increments.
        assert(poll() && !poll());
        // Concurrent video IOVA flip + cursor move MUST arm dual-DSI video latch gate.
        planes[2].iova = 0x26000000u;
        planes[2].surface.iova = planes[2].iova;
        planes[2].surface.first = 0x921000000ull;
        planes[2].surface.anchorPa = 0x921000000ull;
        planes[3].geom.dx += 16u;
        assert(ops->present(ctx, planes, 4u, true, nullptr));
        assert(gDpu9.fastFlips == fastBefore + 2u);
        assert(gDpu9.video.pending && native_dpu9_video_stats[VideoArmed] == armedBefore + 1u);
        m.hwLatchClearAll();
        ++left;
        assert(!poll());
        ++right;
        done();
    }
#endif
    assert(!gHostMmioActive && gHostMmioEnters == gHostMmioExits);
    std::puts("PASS four-layer latch: desktop, two split NV12 surfaces on four VIGs and cursor");
    return 0;
}
