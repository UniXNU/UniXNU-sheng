// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run at the end of the public swap harness with a fresh display and slot pool.
{
    using namespace native_dpu;
    gB = {};
    gPanelBlanked = false;
    gStandbyWaitReturn = true;
    gFcRequiresVblankArmed = false;
    NativeDpuBackendOps ops = v2Ops;
    ops.capabilities |= kCapYuvNv12P010 | kCapVideoCpuStore | kCapDedicatedCursor |
                        kCapCursorPosition | kCapWakeCounters | kCapOpaqueRgbBase;
    gDpuBackendOps = &ops;
    Display panel;
    panel.bootMapping = &bootMap;
    panel.dispW = 1024;
    panel.dispH = 768;
    panel.directPagesCap = kMaxSlotPages;
    Display::MultiLayerState slots{};
    slots.maxLayers = 4;
    slots.dedicatedCursor = true;
    slots.yuvEnabled = true;
    slots.slotMask = kDefaultSlotMaskMultiDpSafe;
    slots.planLock = &lock;
    for (unsigned i = 0; i < 4; ++i)
        slots.shownSlots[i] = slots.pendingSlots[i] = slots.stagedSlots[i] = -1;
    panel.ml = &slots;
    IOMemoryDescriptor rgb(0xc0000000, 4096*768), nv(0xc1000000, 512*384),
                        ten(0xc2000000, 1024*384), pointer(0xc3000000, 64*64*4);
    FakeSurface ui(&rgb, 1024, 768, 4096, rgb.len, kFmtBgra8, 0);
    FakeSurface left(&nv, 512, 256, 512, nv.len, kFmtNv12Video, 2);
    FakeSurface right(&ten, 512, 256, 1024, ten.len, kFmtP010Full, 2);
    FakeSurface cursor(&pointer, 64, 64, 256, pointer.len, kFmtBgra8, 0);
    OSObject *images[4] = {&ui, &left, &right, &cursor};
    uint32_t crop[4][4] = {{0,0,1024,768}, {0,2,512,250}, {0,0,512,256}, {0,0,64,64}};
    uint32_t dst[4][4] = {{0,0,1024,768}, {0,2,512,250}, {512,0,512,256}, {32,10,64,64}};
    auto frame = [&](uint32_t mask) { return makeMlReq(images, crop, dst, mask, 0, 0, 1024, 768); };
    auto submit = [&](OriginalLegacySwapRequest &r) {
        assert(panel.validateSwapMultiLayer(&r));
        assert(panel.kickOnceMultiLayer(&r));
    };
    auto tick = [&] {
        ++gB.fc;
        gB.ctlFlushReg = 0;
        gNowUs += 1000;
        panel.latchTick();
    };
    for (auto &n : native_legacy_plane_stats) n = 0;
    for (auto &n : native_legacy_video_store) n = 0;
    auto first = frame(15);
    panel.gpuLayersReady = false;
    submit(first);
    assert(!gB.presentCalls && !nv.calls && !ten.calls);
    panel.gpuLayersReady = true;
    assert(panel.kickOnceMultiLayer(&first) && panel.latchRequest == &first);
    assert(nv.first == 1024 && nv.last == 512*(256+126) && nv.stored == 512*375);
    assert(ten.first == 0 && ten.stored == ten.len && !rgb.calls && !pointer.calls);
    assert(native_legacy_plane_stats[20] == 1 && !native_legacy_plane_stats[26]);
    assert(!gB.lastFastFlip && gB.lastActiveMask == 15);
    tick();
    assert(native_legacy_plane_stats[25] == 0x6f3 && native_legacy_plane_stats[26] == 1);
    assert(native_legacy_video_store[0] == 1 && native_legacy_video_store[1] == 1);

    // The same pinned cursor can move after another dry routing check. Both
    // inherited videos keep their mappings and require no additional store.
    auto cursorSlot = slots.shownSlots[3];
    assert(cursorSlot >= 0);
    auto serial = slots.mappingSerial[cursorSlot];
    ++dst[3][0];
    auto move = frame(8);
    auto calls = gB.canScanoutCalls;
    submit(move);
    assert(gB.lastFastFlip && gB.canScanoutCalls >= calls + 2 && slots.mappingSerial[cursorSlot] == serial);
    assert(native_legacy_video_store[2] == 2 && ten.stored == ten.len);
    tick();

    // Same video mapping, new contents. A failed UV write cannot reach present.
    auto refresh = frame(2);
    auto before = gB.presentCalls;
    nv.failAt = nv.calls + 33;
    submit(refresh);
    assert(nv.calls == nv.failAt && gB.presentCalls == before && !panel.latchRequest);
    assert(native_legacy_video_store[3] == 1 && slots.reservedSlotMask == 0);
    nv.failAt = 0;
    auto remote = frame(2);
    assert(panel.validateSwapMultiLayer(&remote));
    nv.flags = kIOMemoryRemote;
    assert(panel.kickOnceMultiLayer(&remote));
    assert(gB.presentCalls == before && native_legacy_video_store[3] == 2);
    nv.flags = 0;

    // Both halves must progress after a wake. Never consume pollLatched
    // for the waiting half, even when the normal 50 ms threshold expires.
    slots.needsWakeFrame = true;
    splitSample = (uint64_t(40)<<32) | 30;
    auto awake = frame(15);
    submit(awake);
    assert(!gB.lastFastFlip && gB.presentCalls == before + 1 && slots.pendingWakeFrame);
    assert(ten.stored == ten.len*2);
    const auto polls = gB.pollLatchedCalls;
    ++splitSample;
    gNowUs += 51000;
    tick();
    assert(gB.pollLatchedCalls == polls && panel.latchRequest == &awake);
    splitSample += uint64_t(1)<<32;
    tick();
    assert(gB.pollLatchedCalls == polls+1 && !panel.latchRequest && !slots.pendingWakeFrame);
    // A new descriptor after a fence, or a page operation that runs out of
    // budget, must leave the previously confirmed frame on screen.
    before = gB.presentCalls;
    static FakeSurface *changing;
    changing = &left;
    nv.onStore = [] { changing->mem = nullptr; };
    auto remap = frame(2);
    submit(remap);
    assert(native_legacy_video_store[7] == 1 && !panel.latchRequest && gB.presentCalls == before);
    left.mem = &nv;
    nv.onStore = [] { gNowUs += 51000; };
    auto slow = frame(2);
    submit(slow);
    assert(native_legacy_video_store[3] == 3 && !panel.latchRequest && gB.presentCalls == before);
    nv.onStore = nullptr;

    // An unavailable or reset sample cannot satisfy a wake confirmation.
    slots.needsWakeFrame = true;
    splitSample = 0;
    auto reset = frame(15);
    submit(reset);
    assert(panel.latchRequest == &reset);
    const auto pollsAtReset = gB.pollLatchedCalls;
    splitSample = (uint64_t(60)<<32) | 50;
    tick();
    splitSample = (uint64_t(2)<<32) | 1;
    tick();
    assert(gB.pollLatchedCalls == pollsAtReset && slots.pendingWakeFrame);
    splitSample = (uint64_t(3)<<32) | 2;
    tick();
    assert(!panel.latchRequest && !slots.pendingWakeFrame);

    // A clone of one video is not a second backing, even in a four-plane frame.
    auto distinct = native_legacy_plane_stats[26];
    images[2] = &left;
    auto clone = frame(15);
    submit(clone);
    assert(panel.latchRequest == &clone);
    tick();
    assert(native_legacy_plane_stats[25] == 0x6f3 && native_legacy_plane_stats[26] == distinct);
    // An odd 4:2:0 crop is shown one source pixel smaller at each odd edge, in the same place on the panel.
    {
        namespace why = sheng_video_why;
        images[2] = &right;
        struct Case { uint32_t src[4], want[4]; };
        const Case cases[] = {
            {{0, 2, 511, 250}, {0, 2, 510, 250}}, {{0, 2, 512, 249}, {0, 2, 512, 248}},
            {{1, 2, 510, 250}, {2, 2, 508, 250}}, {{0, 3, 512, 250}, {0, 4, 512, 248}},
            {{1, 3, 511, 253}, {2, 4, 510, 252}},
        };
        uint32_t kept[2][4];
        memcpy(kept, crop[1], sizeof(kept));
        auto shows = [&](unsigned l, const uint32_t (&want)[4]) {
            const Geometry g = {want[0], want[1], want[2], want[3], dst[l][0], dst[l][1], dst[l][2], dst[l][3]};
            return gB.lastDryLayers[l].geom == g && slots.curLayerState[l].geom == g;
        };
        for (const Case &c : cases) {
            memcpy(crop[1], c.src, sizeof(c.src));
            const uint32_t ok = native_legacy_plane_stats[8], bad = native_legacy_plane_stats[9];
            const uint32_t trims = sheng_plane_why_v1[why::Trimmed], refused = sheng_plane_why_v1[why::Crop];
            nv.calls = 0;
            nv.stored = 0;
            auto odd = frame(15);
            submit(odd);
            tick();
            assert(!panel.latchRequest && shows(1, c.want));
            assert(gB.lastDryLayers[1].video.enabled() && gB.lastDryLayers[1].geom.scaled());
            // Written back rows are exactly the rows the display fetches.
            assert(nv.first == 512 * c.want[1] && nv.last == 512 * (256 + (c.want[1] + c.want[3]) / 2));
            assert(nv.stored == 512 * (c.want[3] + c.want[3] / 2));
            assert(native_legacy_plane_stats[8] == ok + 1 && native_legacy_plane_stats[9] == bad);
            assert(sheng_plane_why_v1[why::Trimmed] == trims + 1 && sheng_plane_why_v1[why::Crop] == refused);
        }
        // The next video frame and a cursor move both keep the cheap update path.
        const uint32_t trims = sheng_plane_why_v1[why::Trimmed];
        auto again = frame(15);
        submit(again);
        assert(gB.lastFastFlip);
        tick();
        ++dst[3][0];
        auto moved = frame(8);
        submit(moved);
        assert(gB.lastFastFlip);
        tick();
        assert(shows(1, cases[4].want) && sheng_plane_why_v1[why::Trimmed] == trims + 1);
        // 10-bit video, and two trimmed planes count as one frame.
        const uint32_t tenOdd[4] = {0, 1, 511, 255}, tenWant[4] = {0, 2, 510, 254};
        memcpy(crop[2], tenOdd, sizeof(tenOdd));
        auto both = frame(15);
        submit(both);
        tick();
        assert(shows(1, cases[4].want) && shows(2, tenWant) && sheng_plane_why_v1[why::Trimmed] == trims + 2);
        // An RGB plane keeps its odd crop, and a trimmed frame refused for another reason is not counted.
        memcpy(crop[1], kept, sizeof(kept));
        uint32_t &width = crop[0][2], &shown = dst[0][2];
        width = shown = 1023;
        auto rgbOdd = frame(15);
        submit(rgbOdd);
        tick();
        assert(gB.lastDryLayers[0].geom.sw == 1023 && sheng_plane_why_v1[why::Trimmed] == trims + 2);
        width = shown = 1024;
        crop[1][2] = 511;
        left.planes = 1;
        auto other = frame(15);
        assert(!panel.validateSwapMultiLayer(&other));
        assert(sheng_plane_why_v1[why::Trimmed] == trims + 2 && sheng_plane_why_v1[why::SrcW] == 511);
        left.planes = 2;
        // A queue head taken without validation goes through the same rule.
        auto adopted = frame(15);
        assert(panel.kickOnceMultiLayer(&adopted) && panel.latchRequest == &adopted);
        tick();
        assert(!panel.latchRequest && slots.curLayerState[1].geom.sw == 510);
        crop[1][2] = 512;
        auto restored = frame(15);
        submit(restored);
        tick();
    }
    // Each refusal of a video plane names the check that failed. Nothing else about it changes.
    {
        namespace why = sheng_video_why;
        images[2] = &right;
        const uint32_t okBefore = native_legacy_plane_stats[8];
        auto refuse = [&](unsigned reason, unsigned layer) {
            uint32_t before[why::Words];
            for (unsigned i = 0; i < why::Words; ++i) before[i] = sheng_plane_why_v1[i];
            const uint32_t rejected = native_legacy_plane_stats[9], code = native_legacy_plane_stats[17];
            auto r = frame(15);
            assert(!panel.validateSwapMultiLayer(&r));
            assert(native_legacy_plane_stats[9] == rejected + 1 && native_legacy_plane_stats[17] == code + 1);
            for (unsigned i = 0; i < why::Reasons; ++i)
                assert(sheng_plane_why_v1[i] == before[i] + (i == reason));
            assert(sheng_plane_why_v1[why::SrcX] == crop[layer][0] && sheng_plane_why_v1[why::SrcY] == crop[layer][1]);
            assert(sheng_plane_why_v1[why::SrcW] == crop[layer][2] && sheng_plane_why_v1[why::SrcH] == crop[layer][3]);
            assert(sheng_plane_why_v1[why::DstW] == dst[layer][2] && sheng_plane_why_v1[why::DstH] == dst[layer][3]);
            assert(sheng_plane_why_v1[why::Format] == static_cast<FakeSurface *>(images[layer])->fmt);
            assert(sheng_plane_why_v1[why::AcceptedAt] == okBefore);
        };
        // Still refused when trimming would leave nothing or need more than 4x.
        crop[1][2] = 3; dst[1][2] = 12; refuse(why::Crop, 1); crop[1][2] = dst[1][2] = 512;
        crop[2][3] = 1; dst[2][3] = 4; refuse(why::Crop, 2); crop[2][3] = dst[2][3] = 256;
        left.planes = 1; refuse(why::Planes, 1); left.planes = 2;
        const uint64_t alloc = left.alloc;
        left.alloc = nv.len + 1; refuse(why::Memory, 1);
        left.alloc = 512; refuse(why::Layout, 1); left.alloc = alloc;
        assert(sheng_plane_why_v1[why::LayoutBits]);
        OSString odd("P22"), custom("Custom");
        videoMatrix = &odd; refuse(why::Matrix, 1);
        const uint32_t hash = sheng_plane_why_v1[why::AttrHash];
        assert(hash); videoMatrix = nullptr;
        videoTransfer = &custom; refuse(why::Transfer, 1); videoTransfer = nullptr;
        assert(sheng_plane_why_v1[why::AttrHash] && sheng_plane_why_v1[why::AttrHash] != hash);
        videoSeeds[1] = 7; refuse(why::Seed, 1); videoSeeds[1] = 0;
        uint32_t before[why::Words];
        for (unsigned i = 0; i < why::Words; ++i) before[i] = sheng_plane_why_v1[i];
        auto fine = frame(15);
        submit(fine);
        tick();
        assert(native_legacy_plane_stats[8] == okBefore + 1);
        for (unsigned i = 0; i < why::Words; ++i) assert(sheng_plane_why_v1[i] == before[i]);
    }
    for (auto &slot : slots.slots) if (slot.memory) slot.memory->complete();
    gDpuBackendOps = &v2Ops;
    std::puts("PASS sheng desktop + NV12 + P010 + cursor, store rejection, cursor move and split wake");
}
