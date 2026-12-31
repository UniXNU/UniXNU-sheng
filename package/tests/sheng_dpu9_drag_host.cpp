// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the physical sheng backend. Every measured frame must produce the
// same register image as a forced full present of the same inputs.
#define main sheng_general_backend_tests
#include "sheng_dpu9_backend_host.cpp"
#undef main

static unsigned flushes;
static void traceWrite(void *ctx, uint32_t reg, uint32_t value) {
    if (reg == kCtlFlushOff) ++flushes;
    mWrMdp(ctx, reg, value);
}

static native_dpu::LayerDesc desktopFrame(unsigned slot, bool compressed) {
    native_dpu::LayerDesc d{};
    d.active = true;
    d.format = native_dpu::kFmtBgra8;
    d.stride = compressed ? 12288 : 3048 * 4;
    d.iova = 0x10000000u + slot * 0x04000000u;
    d.geom = {0, 0, 3048, 2032, 0, 0, 3048, 2032};
    uint64_t pa = 0x900000000ull + slot * 0x04000000ull;
    d.surface = {pa, pa + 0x800000, pa + 0x1000000, d.iova, compressed ? 6120u : 6049u,
                 slot + 1u, compressed ? pa + 0x90000000u : pa};
    if (compressed) d.ubwc = {true, 98304u, 12288u, 192u, 25067520u};
    return d;
}

static native_dpu::LayerDesc pointerFrame(uint32_t x, uint32_t y) {
    native_dpu::LayerDesc c{};
    c.active = c.mrEligible = true;
    c.format = native_dpu::kFmtBgra8;
    c.stride = 128 * 4;
    c.iova = 0x30000000u;
    c.geom = {0, 0, 128, 128, x, y, 128, 128};
    c.surface = {0xa00000000ull, 0xa00008000ull, 0xa0000f000ull, c.iova, 16, 8, 0xa00000000ull};
    return c;
}

int main() {
    MockRegs m;
    m.mdss[kMdssUbwcDecHwVer] = 0x40030001u;
    failAlloc = 2;
    sheng_dpu9_backend_probe();
    const auto *ops = sheng_dpu9_backend_ops();
    assert(registrations == 1 && nativeDpuBackendHasV2(ops));
    m.mdp[sm8550_dpu9::lmBase(1) + sm8550_dpu9::kLmOpMode] = 1u << 31;
    m.mdp[sm8550_dpu9::vigBase(1) + sm8550_dpu9::kSsppOutXy] = 1524;
    gDpu9.io = {&m, mRdMdss, mWrMdss, mRdMdp, traceWrite, mRdDsi, mWrDsi, mNow, mHbb, mBar,
                mNsToAbs, mSleepMs, mSchedDeferred, mCancelDeferred};
    auto *ctx = ops->context;
    assert(ops->start(ctx, 3048, 2032, 120));
    native_dpu::LayerDesc layer[4]{};
    auto &desk = layer[0];
    auto &cur = layer[3];
    unsigned layers = 4;
    auto present = [&](bool fast) {
        flushes = m.mdpWrites = 0;
        assert(ops->presentWithBackground(ctx, layer, layers, 0, fast, nullptr));
        assert(gDpu9.pendingFlushMask && gDpu9.pendingFlushMask == m.mdp[kCtlFlushOff]);
        assert(flushes == 1 && gDpu9.pendingLatchAcks == 1 && !ops->pollLatched(ctx, nullptr));
        if (desk.ubwc.active) assert(ops->scanoutBusy(ctx, desk.surface.anchorPa));
        return m.mdpWrites;
    };
    auto latch = [&] {
        m.hwLatchClearAll();
        assert(ops->pollLatched(ctx, nullptr) && !ops->pollLatched(ctx, nullptr));
        assert(!gDpu9.pendingFlushMask && !gDpu9.pendingLatchAcks);
    };
    auto mustFull = [&](bool fast = true) {
        unsigned before = gDpu9.fullPrograms;
        const auto snap = dpuSnapshot();
        present(fast);
        expectPresent(snap, 5, fast);
        assert(gDpu9.fullPrograms == before + 1 && (gDpu9.pendingFlushMask & kCtlNonSsppBits));
        latch();
    };
    for (bool ubwc : {false, true}) for (bool dp : {false, true}) {
        gHostDpActive = dp;
        unsigned baseline = 0, candidate = 0, fast = 0;
        desk = desktopFrame(0, ubwc);
        cur = pointerFrame(32, 2);
        mustFull(false);
        for (unsigned i = 1; i <= 240; ++i) {
            if (i == 121) {
                cur = pointerFrame(1600, 2);
                mustFull(); // another mixer
            }
            auto prev = desk;
            desk = desktopFrame(i % 3, ubwc);
            cur.geom.dx = 32 + i % 120 * 10 + (i > 120 ? 1568 : 0);
            cur.geom.dy = 2 + i;
            unsigned before = gDpu9.fastFlips;
            const auto snap = dpuSnapshot();
            candidate += present(true);
            expectPresent(snap, 3);
            if (gDpu9.fastFlips != before) {
                ++fast;
                uint32_t expected = 0;
                const auto &plan = gDpu9.lastPlan;
                assert(plan.activeMask == 9 && plan.count == 3);
                for (unsigned j = 0; j < plan.count; ++j) {
                    const auto &a = plan.items[j];
                    expected |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
                    assert(a.layer == 0 || a.layer == 3);
                    if (a.layer != 0) continue;
                    uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
                    assert(m.mdp.at(base + sm8550_dpu9::kSsppSrc0Addr) == desk.iova + desk.ubwc.pixelOffset);
                    if (ubwc) assert(m.mdp.at(base + sm8550_dpu9::kSsppSrc2Addr) == desk.iova);
                }
                assert(gDpu9.pendingFlushMask == expected);
                if (ubwc) assert(ops->scanoutBusy(ctx, prev.surface.anchorPa));
                // A cleared cursor bit alone must never complete a desktop rotation.
                m.hwLatchClear(expected & (0u - expected));
                assert(!ops->pollLatched(ctx, nullptr));
                unsigned writes = m.mdpWrites;
                assert(!ops->present(ctx, layer, 4, true, nullptr) && m.mdpWrites == writes);
            }
            latch();
            if (ubwc) assert(!ops->scanoutBusy(ctx, prev.surface.anchorPa));
            const auto actual = m.mdp;
            baseline += present(false);
            latch();
            assert(m.mdp == actual);
        }
        std::printf("DRAG ubwc=%d dp=%d frames=240 fast=%u full=%u writes=%u reference=%u\n",
                    ubwc, dp, fast, 240-fast, candidate, baseline);
        std::fflush(stdout);
        assert(fast == 240 && candidate * 4 < baseline);

        // WindowServer also alternates a desktop-only swap with an inherited
        // cursor, then a position-only swap with the shown desktop.
        unsigned flipWrites = 0, moveWrites = 0;
        for (unsigned i = 1; i <= 120; ++i) {
            desk = desktopFrame(i % 3, ubwc);
            const auto swap = dpuSnapshot();
            flipWrites += present(true);
            expectPresent(swap, 1);
            latch();
            auto expected = m.mdp;
            present(false);
            latch();
            assert(m.mdp == expected);
            ++cur.geom.dy;
            const auto move = dpuSnapshot();
            moveWrites += present(true);
            expectPresent(move, 2);
            latch();
            expected = m.mdp;
            present(false);
            latch();
            assert(m.mdp == expected);
        }
        std::printf("SEPARATE ubwc=%d dp=%d pairs=120 flip_writes=%u move_writes=%u\n",
                    ubwc, dp, flipWrites, moveWrites);
        assert(flipWrites == 120 * (ubwc ? 6u : 4u) && moveWrites == 240);

        ++cur.geom.dx;
        unsigned writes = present(true);
        assert(writes == 2);
        latch();
        ++desk.surface.mappingSerial;
        ++cur.geom.dx;
        mustFull(); // same address rebound
        desk = desktopFrame(1, ubwc);
        ++cur.surface.mappingSerial;
        ++cur.geom.dx;
        mustFull(); // image changed
        desk = desktopFrame(2, ubwc);
        cur.geom.dx = 1499;
        mustFull(); // routing split
        unsigned splitWrites = 0, splitReference = 0;
        for (unsigned x = 1397; x < 1524; ++x) {
            cur.geom.dx = x;
            ++cur.geom.dy;
            desk = desktopFrame(x % 3, ubwc);
            splitWrites += present(true);
            assert(!(gDpu9.pendingFlushMask & kCtlNonSsppBits));
            latch();
            auto expected = m.mdp;
            splitReference += present(false);
            latch();
            assert(m.mdp == expected);
        }
        std::printf("SPLIT ubwc=%d dp=%d frames=127 writes=%u reference=%u\n",
                    ubwc, dp, splitWrites, splitReference);
        assert(splitWrites * 4 < splitReference);
        ++cur.geom.dy;
        assert(present(true) == 3); // no new horizontal crop
        latch();
        desk = desktopFrame(1, ubwc);
        cur.geom.dx = 112;
        mustFull();
        cur.geom.dx = 113;
        desk = desktopFrame(0, ubwc);
        sheng_dpu9_invalidate_layout();
        mustFull();
        cur.geom.dx = 114;
        desk = desktopFrame(1, ubwc);
        mustFull(false); // a forced redraw is authoritative
        cur.geom.dx = 115;
        desk = desktopFrame(2, ubwc);
        --desk.surface.pages;
        m.mdpWrites = 0;
        assert(!ops->present(ctx, layer, 4, true, nullptr) && !m.mdpWrites);
    }
    const auto *stats = native_dpu9_motion_stats;
    assert(stats[0] + stats[1] + stats[2] == gDpu9.fastFlips && stats[3] == gDpu9.fullPrograms);
    assert(stats[2] >= 960 && stats[4] == 508 && stats[5] && stats[5] <= stats[3]);
    std::puts("PASS drag rotations, mixer transitions, mapping changes, DP, busy retirement and redraw");
    // Simulate WindowServer's desktop in slot 1 and video in slot 2.
    // Compare the complete MDP state before advancing the two clocks.
    const uint32_t left = sm8550_dpu9::kIntf1Base + kIntfFrameCount;
    const uint32_t right = sm8550_dpu9::kIntf2Base + kIntfFrameCount;
    m.mdp[sm8550_dpu9::kIntf1Base + kIntfTimingEn] = 1;
    m.mdp[sm8550_dpu9::kIntf2Base + kIntfTimingEn] = 1;
    m.mdp[left] = m.mdp[right] = 100;
    auto videoLatch = [&](bool rightFirst) {
        m.hwLatchClearAll();
        ++m.mdp[rightFirst ? right : left];
        assert(!ops->pollLatched(ctx, nullptr));
        ++m.mdp[rightFirst ? left : right];
        assert(ops->pollLatched(ctx, nullptr) && !ops->pollLatched(ctx, nullptr));
    };
    auto movie = [](bool ten, unsigned slot, unsigned x, unsigned y) {
        native_dpu::LayerDesc d{};
        d.active = true;
        d.format = ten ? native_dpu::kFmtP010Video : native_dpu::kFmtNv12Video;
        d.iova = 0x40000000u + slot * 0x04000000u;
        const uint32_t pitch = ten ? 2560u : 1280u;
        const uint32_t bytes = pitch * 1080;
        d.geom = {0, 0, 1280, 720, x, y, 960, 540};
        d.stride = pitch;
        d.video = {0, pitch * 720u, pitch, pitch, bytes, 709, ten, false, 0};
        const uint64_t pa = 0xb00000000ull + slot * 0x04000000ull;
        d.surface = {pa, pa + 0x80000, pa + 0x100000, d.iova, (bytes+4095)/4096, 23u+slot, pa};
        return d;
    };
    auto videoFull = [&](bool fast) {
        const auto full = gDpu9.fullPrograms;
        present(fast);
        assert(gDpu9.fullPrograms == full + 1);
        videoLatch(false);
    };
    desk = {};
    for (bool ten : {false, true}) for (bool dp : {false, true}) {
        gHostDpActive = dp;
        unsigned writes = 0, reference = 0;
        const unsigned count = native_dpu9_motion_stats[6];
        for (unsigned region = 0; region < 3; ++region) {
            const unsigned x = region == 0 ? 160 : region == 1 ? 1760 : 1044;
            layer[1] = desktopFrame(0, dp);
            layer[2] = movie(ten, 0, x, 130);
            cur = pointerFrame(166, 52);
            videoFull(false);
            for (unsigned n = 1; n <= 80; ++n) {
                layer[1] = desktopFrame(n % 3, dp);
                // Vertical moves preserve both halves of a split source.
                layer[2] = movie(ten, n % 2, x + (region == 2 ? 0 : 2 * n), 130 + 2 * n);
                cur.geom.dx = 166 + n * 2;
                cur.geom.dy = 52 + n;
                const auto snap = dpuSnapshot();
                writes += present(true);
                expectPresent(snap, 4);
                assert(!(gDpu9.pendingFlushMask & kCtlNonSsppBits));
                videoLatch(n % 2);
                auto expected = m.mdp;
                reference += present(false);
                expected[kCtlFlushOff] = m.mdp[kCtlFlushOff];
                assert(m.mdp == expected);
                videoLatch(!(n % 2));
            }
        }
        std::printf("MOVIE p010=%d dp=%d frames=240 writes=%u reference=%u\n", ten, dp, writes, reference);
        assert(native_dpu9_motion_stats[6] == count + 240 && writes * 4 < reference);
        // Sweep the actual panel seam at every destination pixel, including
        // a one-pixel sliver. A moving split must refresh both QSEED phases,
        // UV/Y edge taps, preload and widths. Check all registers on each
        // simulated latch, then compare to the forced full program.
        const uint32_t seam = 1524;
        for (unsigned width : {960u, 1280u, 1500u}) {
            auto put = [&](unsigned left, unsigned step) {
                layer[1] = desktopFrame(step % 3, dp);
                layer[2] = movie(ten, step % 2, seam - left, 130 + (step & 63u));
                layer[2].geom.dw = width;
                layer[2].geom.dh = width * 9u / 16u;
                cur = pointerFrame(1400 + (step % 121u), 52 + (step & 63u));
            };
            put(1, 0);
            videoFull(false);
            const auto start = gDpu9.fastFlips, startCrop = stats[4];
            unsigned split = 0, ref = 0;
            for (unsigned step = 1; step < width - 1; ++step) {
                put(step + 1, step);
                split += present(true);
                uint32_t pipes = 0;
                for (unsigned i = 0; i < gDpu9.lastPlan.count; ++i)
                    pipes |= sm8550_dpu9::rm::ctlFlushBit(gDpu9.lastPlan.items[i].pipe);
                assert(gDpu9.pendingFlushMask == pipes && !(pipes & kCtlNonSsppBits));
                videoLatch(step % 2);
                auto expected = m.mdp;
                ref += present(false);
                expected[kCtlFlushOff] = m.mdp[kCtlFlushOff];
                assert(m.mdp == expected);
                videoLatch(!(step % 2));
            }
            std::printf("MOVIE_SEAM p010=%d dp=%d width=%u frames=%u fast=%u writes=%u reference=%u\n",
                        ten, dp, width, width - 2, gDpu9.fastFlips - start, split, ref);
            assert(gDpu9.fastFlips - start == width - 2 && stats[4] - startCrop == width - 2);
            assert(split * 2 < ref);
            // A color-space change, missing CSC state, or a forced redraw
            // cannot retain the previous color configuration.
            put(width - 2, 1);
            layer[2].video.matrix = 601;
            videoFull(true);
            put(width - 3, 2);
            videoFull(true);
            gDpu9.cscPipeMask = 0;
            put(width - 4, 3);
            videoFull(true);
            put(width - 5, 4);
            sheng_dpu9_invalidate_layout();
            videoFull(true);
            // Leaving the split changes the route and needs a full program.
            put(width, 3);
            videoFull(true);
        }
        ++layer[2].surface.mappingSerial;
        layer[2].geom.dy += 2;
        videoFull(true);
        layer[2].geom.dw -= 8;
        ++cur.geom.dx;
        videoFull(true);
        ++cur.surface.mappingSerial;
        ++cur.geom.dx;
        videoFull(true);
        layer[2].surface.pages = 1;
        ++cur.geom.dx;
        m.mdpWrites = 0;
        assert(!ops->present(ctx, layer, 4, true, nullptr) && !m.mdpWrites);
    }
    // A three-slot submission has no dedicated cursor. The fourth entry
    // must be ignored even if its backing changes between frames.
    assert(nativeDpuBackendDefaultLayers(ops) == 4);
    layers = 3;
    layer[1] = desktopFrame(0, false);
    layer[2] = movie(false, 0, 1100, 120);
    videoFull(false);
    const unsigned translated = stats[6];
    layer[2] = movie(false, 1, 1102, 124);
    cur.surface.pages = 0;
    present(true);
    assert(stats[6] == translated + 1);
    videoLatch(true);
    auto expected = m.mdp;
    present(false);
    expected[kCtlFlushOff] = m.mdp[kCtlFlushOff];
    assert(m.mdp == expected);
    videoLatch(false);
    // Changing color metadata invalidates the hint, even with identical geometry.
    layer[2].video.matrix = 601;
    layer[2].geom.dy += 2;
    videoFull(true);
    assert(stats[6] == translated + 1);
    assert(stats[0] + stats[1] + stats[2] + stats[6] == gDpu9.fastFlips &&
           stats[3] == gDpu9.fullPrograms && stats[3] + gDpu9.fastFlips == gDpu9.presents);
    const auto snap = dpuSnapshot();
    assert(snap[1] == stats[0] && snap[2] == stats[1] && snap[3] == stats[2] && snap[4] == stats[6]);
    assert(snap[5] == gDpu9.fullPrograms && snap[6] == stats[5]);
    assert(snap[7] == 4 * 240 && snap[11] == 8 && snap[0] == gDpu9.presents + snap[7] + snap[11]);
    // Every attempt took the lock. Only successful full programs produced
    // a full sample, including a zero-duration program on the test clock.
    assert(snap[16] == snap[0] && snap[25] == snap[0] && snap[34] == snap[5]);
    for (unsigned i = 1; i < 9; ++i) assert(!snap[16+i] && !snap[25+i] && !snap[34+i]);
    std::printf("PASS swap dpu v1 attempts=%llu full=%llu fallback=%llu rejected=%llu\n",
                (unsigned long long)snap[0], (unsigned long long)snap[5],
                (unsigned long long)snap[6], (unsigned long long)(snap[7] + snap[11]));
    std::puts("PASS video drag, dual-link waits, two pitches, QSEED crop changes and rejected remaps");

    // 3-layer (0xd), 4-layer (0xf), and underlay 3-layer (0xe) cursor isolation:
    // - pure cursor move (in-slice & x=1524 split-crop) takes DpuCursor, flushes ONLY cursor pipes,
    //   does NOT arm VideoArmed / st.video.pending, and matches a forced full present register-for-register.
    // - concurrent RGB desktop flip + cursor move takes DpuCombined without arming VideoArmed.
    // - concurrent NV12 video IOVA flip + cursor move takes DpuCombined, updates SRC0+SRC1, and DOES arm VideoArmed.
    {
        gHostDpActive = false;
        layers = 4;
        auto pipeMaskFor = [&](uint32_t layerMask) {
            uint32_t mask = 0u;
            for (unsigned i = 0; i < gDpu9.lastPlan.count; ++i) {
                const auto &a = gDpu9.lastPlan.items[i];
                if (layerMask & (1u << a.layer)) mask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
            }
            return mask;
        };
        auto checkPureCursor = [&](uint32_t expectedActive, uint32_t dx, uint32_t dy, bool expectSplit) {
            const auto armed0 = native_dpu9_video_stats[VideoArmed];
            const auto full0 = gDpu9.fullPrograms;
            const auto fast0 = gDpu9.fastFlips;
            const auto crop0 = stats[4];
            cur.geom.dx = dx;
            cur.geom.dy = dy;
            present(true);
            assert(gDpu9.lastPlan.activeMask == expectedActive);
            assert(gDpu9.fullPrograms == full0 && gDpu9.fastFlips == fast0 + 1u);
            assert(stats[4] == crop0 + (expectSplit ? 1u : 0u));
            assert(gDpu9.pendingFlushMask == pipeMaskFor(1u << 3u));
            assert(!gDpu9.video.pending && gDpu9.video.active);
            assert(native_dpu9_video_stats[VideoArmed] == armed0);
            // Latches immediately on CTL_FLUSH without waiting for INTF_1/INTF_2.
            latch();
            auto expected = m.mdp;
            present(false);
            expected[kCtlFlushOff] = m.mdp[kCtlFlushOff];
            assert(m.mdp == expected);
            videoLatch(true);
        };

        // Case A: 3-layer (slot 0 desktop + slot 2 NV12 video + slot 3 cursor, activeMask == 0xd)
        layer[0] = desktopFrame(0, false);
        layer[1] = {};
        layer[2] = movie(false, 0, 200, 140);
        layer[2].geom.dw = 960; layer[2].geom.dh = 540;
        layer[3] = pointerFrame(1460, 100); // straddles x=1524 (1460..1588)
        videoFull(false);
        assert(gDpu9.lastPlan.activeMask == 0xdu);
        checkPureCursor(0xdu, 1472, 108, true); // split-crop in 3-layer!
        checkPureCursor(0xdu, 1472, 124, false); // y-only move while straddling split

        // Concurrent desktop flip + cursor move in 3-layer: DpuCombined, NO VideoArmed!
        {
            const auto armed0 = native_dpu9_video_stats[VideoArmed];
            const auto comb0 = stats[2];
            layer[0] = desktopFrame(1, false);
            cur.geom.dx = 1480; cur.geom.dy = 132;
            present(true);
            assert(stats[2] == comb0 + 1u);
            assert(gDpu9.pendingFlushMask == pipeMaskFor((1u << 0u) | (1u << 3u)));
            assert(!gDpu9.video.pending && native_dpu9_video_stats[VideoArmed] == armed0);
            latch();
        }

        // Concurrent NV12 video IOVA flip + cursor move in 3-layer: DpuCombined, DOES arm VideoArmed!
        {
            const auto armed0 = native_dpu9_video_stats[VideoArmed];
            const auto comb0 = stats[2];
            layer[2] = movie(false, 1, 200, 140);
            layer[2].geom.dw = 960; layer[2].geom.dh = 540;
            cur.geom.dx = 1488; cur.geom.dy = 140;
            present(true);
            assert(stats[2] == comb0 + 1u);
            assert(gDpu9.pendingFlushMask == pipeMaskFor((1u << 2u) | (1u << 3u)));
            assert(gDpu9.video.pending && native_dpu9_video_stats[VideoArmed] == armed0 + 1u);
            for (unsigned i = 0; i < gDpu9.lastPlan.count; ++i) {
                const auto &a = gDpu9.lastPlan.items[i];
                if (a.layer != 2u) continue;
                const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
                assert(m.mdp.at(base + sm8550_dpu9::kSsppSrc0Addr) == layer[2].iova + layer[2].video.yBase);
                assert(m.mdp.at(base + sm8550_dpu9::kSsppSrc1Addr) == layer[2].iova + layer[2].video.uvBase);
            }
            videoLatch(true);
        }

        // Case B: 4-layer (slot 0 desktop + slot 1 NV12 + slot 2 NV12 + slot 3 cursor, activeMask == 0xf)
        layer[0] = desktopFrame(0, false);
        layer[1] = movie(false, 0, 100, 100);
        layer[1].geom.dw = 960; layer[1].geom.dh = 540;
        layer[2] = movie(false, 1, 1800, 100);
        layer[2].iova = 0x26000000u;
        layer[2].surface = {0x980000000ull, 0x980100000ull, 0x980200000ull,
                            layer[2].iova, 763u, 11u, 0x980000000ull};
        layer[2].geom.dw = 960; layer[2].geom.dh = 540;
        layer[3] = pointerFrame(1460, 200);
        videoFull(false);
        assert(gDpu9.lastPlan.activeMask == 0xfu);
        checkPureCursor(0xfu, 1468, 212, true); // split-crop in 4-layer!

        // Case B2: 4-layer with scaled RGB on slot 1 (assigned to VIG) + active NV12 on slot 2:
        // rotating slot 1 IOVA concurrently with cursor writes VIG pipes and MUST arm VideoArmed!
        {
            layer[0] = desktopFrame(0, false);
            layer[1] = desktopFrame(1, false);
            layer[1].stride = 1280u * 4u;
            layer[1].geom = {0, 0, 1280, 720, 930, 100, 960, 540};
            layer[1].surface.pages = 900u;
            layer[2] = movie(false, 0, 1800, 700);
            layer[2].geom.dw = 960; layer[2].geom.dh = 540;
            layer[3] = pointerFrame(1460, 200);
            videoFull(false);
            const auto armed0 = native_dpu9_video_stats[VideoArmed];
            layer[1].iova = 0x1c000000u;
            layer[1].surface.iova = layer[1].iova;
            layer[1].surface.first = 0x990000000ull;
            layer[1].surface.anchorPa = 0x990000000ull;
            cur.geom.dx = 1472;
            present(true);
            assert(gDpu9.video.pending && native_dpu9_video_stats[VideoArmed] == armed0 + 1u);
            videoLatch(true);
        }

        // Case C: Underlay 3-layer (slot 0 inactive, slot 1 RGB + slot 2 NV12 + slot 3 cursor, activeMask == 0xe)
        layer[0] = {};
        layer[1] = desktopFrame(0, false);
        layer[2] = movie(false, 0, 1000, 140);
        layer[2].geom.dw = 960; layer[2].geom.dh = 540;
        layer[3] = pointerFrame(1460, 300);
        videoFull(false);
        assert(gDpu9.lastPlan.activeMask == 0xeu);
        checkPureCursor(0xeu, 1476, 308, true); // split-crop in underlay 3-layer!

        // Case D: Same-size cursor image change (new IOVA, same dw x dh) takes DpuCombined fast path
        // (zero fallback, updates cursor DMA SRC0_ADDR + OUT_XY, does NOT arm VideoArmed), while same-IOVA
        // remap still stays on DpuFull.
        {
            layer[0] = desktopFrame(0, false);
            layer[1] = {};
            layer[2] = movie(false, 0, 1800, 100);
            layer[2].geom.dw = 960; layer[2].geom.dh = 540;
            layer[3] = pointerFrame(400, 200);
            videoFull(false);

            // (i) In-slice same-size cursor image change + move -> DpuCombined, fallback unchanged, VideoArmed unchanged.
            const auto comb0 = stats[2], curStat0 = stats[1], full0 = stats[3], fb0 = stats[5];
            const auto armed0 = native_dpu9_video_stats[VideoArmed];
            cur.iova = 0x34000000u;
            cur.surface.iova = cur.iova;
            cur.surface.first = 0x9b0000000ull;
            cur.surface.anchorPa = 0x9b0000000ull;
            cur.surface.mappingSerial = 21u;
            cur.geom.dx = 412; cur.geom.dy = 208;
            present(true);
            assert(stats[2] == comb0 + 1u && stats[3] == full0 && stats[5] == fb0);
            assert(gDpu9.pendingFlushMask == pipeMaskFor(1u << 3u));
            assert(!gDpu9.video.pending && native_dpu9_video_stats[VideoArmed] == armed0);
            for (unsigned i = 0; i < gDpu9.lastPlan.count; ++i) {
                const auto &a = gDpu9.lastPlan.items[i];
                if (a.layer != 3u) continue;
                const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
                assert(m.mdp.at(base + sm8550_dpu9::kSsppSrc0Addr) == cur.iova);
                assert(m.mdp.at(base + sm8550_dpu9::kSsppOutXy) == ((208u << 16) | 412u));
            }
            latch();

            // Subsequent pure move on the new cursor image -> DpuCursor (lastSurface[3] was updated!).
            cur.geom.dx = 420; cur.geom.dy = 210;
            present(true);
            assert(stats[1] == curStat0 + 1u && stats[5] == fb0);
            latch();

            // (ii) Split-crop (x=1524) same-size cursor image change + move -> DpuCombined + split-crop on both halves.
            cur.geom.dx = 1460; cur.geom.dy = 220;
            videoFull(false);
            const auto comb1 = stats[2], sc1 = stats[4], fb1 = stats[5], armed1 = native_dpu9_video_stats[VideoArmed];
            cur.iova = 0x35000000u;
            cur.surface.iova = cur.iova;
            cur.surface.first = 0x9b1000000ull;
            cur.surface.anchorPa = 0x9b1000000ull;
            cur.surface.mappingSerial = 22u;
            cur.geom.dx = 1472; cur.geom.dy = 224;
            present(true);
            assert(stats[2] == comb1 + 1u && stats[4] == sc1 + 1u && stats[5] == fb1);
            assert(gDpu9.pendingFlushMask == pipeMaskFor(1u << 3u));
            assert(!gDpu9.video.pending && native_dpu9_video_stats[VideoArmed] == armed1);
            unsigned curPipes = 0;
            for (unsigned i = 0; i < gDpu9.lastPlan.count; ++i) {
                const auto &a = gDpu9.lastPlan.items[i];
                if (a.layer != 3u) continue;
                ++curPipes;
                assert(m.mdp.at(sm8550_dpu9::ssppBase(a.pipe) + sm8550_dpu9::kSsppSrc0Addr) == cur.iova);
            }
            assert(curPipes == 2u);
            latch();

            // (iii) Same-IOVA remap (++mappingSerial, same iova) MUST still stay on DpuFull!
            const auto full2 = stats[3], fb2 = stats[5];
            ++cur.surface.mappingSerial;
            cur.geom.dx = 1476;
            present(true);
            assert(stats[3] == full2 + 1u && stats[5] == fb2 + 1u);
            videoLatch(true);
        }
        std::puts("PASS 3-layer, 4-layer, underlay and same-size cursor image change fast-path, split-crop, concurrent content flip and VideoArmed decoupling");
    }
    return 0;
}
