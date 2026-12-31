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

    // Priority cursor swaps ahead of a desktop drag swap coalesce into one
    // DPU flip so high-rate cursor moves cannot starve layer 0 (#366).
    IOMemoryDescriptor rgb2(0xc4000000, 4096*768);
    FakeSurface ui2(&rgb2, 1024, 768, 4096, rgb2.len, kFmtBgra8, 0);
    OSObject *dragImgs[4] = {&ui2, nullptr, nullptr, &cursor};
    auto dragBase = makeMlReq(dragImgs, crop, dst, 0x0f, 0x06, 0, 1024, 768);
    submit(dragBase);
    tick();

    OSObject *dragNextImgs[4] = {&ui, nullptr, nullptr, &cursor};
    auto dragD = makeMlReq(dragNextImgs, crop, dst, 0x01, 0, 0, 1024, 768);
    assert(panel.validateSwapMultiLayer(&dragD));
    assert(!panel.mlIsCursorOnlySwap(&dragD));
    dst[3][0] += 8;
    auto cursorC1 = makeMlReq(dragNextImgs, crop, dst, 0x08, 0, 0, 1024, 768);
    assert(panel.validateSwapMultiLayer(&cursorC1));
    assert(panel.mlIsCursorOnlySwap(&cursorC1));
    dst[3][0] += 8;
    auto cursorC2 = makeMlReq(dragNextImgs, crop, dst, 0x08, 0, 0, 1024, 768);
    assert(panel.validateSwapMultiLayer(&cursorC2));
    assert(panel.mlIsCursorOnlySwap(&cursorC2));
    const OriginalLegacySwapRequest *cursorChain[2] = {&cursorC2, &cursorC1};
    const unsigned retiresBefore = panel.retireCalls;
    const unsigned presentsBefore = gB.presentCalls;
    panel.gpuLayersReady = false;
    assert(panel.kickOnceMultiLayer(&dragD, cursorChain, 2));
    assert(!panel.latchRequest && panel.transferred && panel.retireCalls == retiresBefore);
    assert(gB.presentCalls == presentsBefore);
    panel.gpuLayersReady = true;
    panel.transferred = false;
    assert(panel.kickOnceMultiLayer(&dragD, cursorChain, 2));
    assert(gB.presentCalls == presentsBefore + 1 && gB.lastFastFlip && gB.lastActiveMask == 0x09);
    assert(panel.retireCalls == retiresBefore + 2);
    assert(!panel.mlIsValidated(&cursorC1) && !panel.mlIsValidated(&cursorC2));
    assert(panel.latchRequest == &dragD && slots.nextLayerState[3].geom.dx == dst[3][0]);
    tick();
    assert(!panel.latchRequest && slots.curLayerState[3].geom.dx == dst[3][0]);

    auto dragFail = makeMlReq(dragImgs, crop, dst, 0x01, 0, 0, 1024, 768);
    assert(panel.validateSwapMultiLayer(&dragFail));
    dst[3][0] += 4;
    auto cursorFail = makeMlReq(dragImgs, crop, dst, 0x08, 0, 0, 1024, 768);
    assert(panel.validateSwapMultiLayer(&cursorFail));
    const OriginalLegacySwapRequest *failChain[1] = {&cursorFail};
    const unsigned failRetires = panel.retireCalls;
    const unsigned failFinishes = panel.finishCalls;
    gB.presentForceFail = true;
    assert(!panel.kickOnceMultiLayer(&dragFail, failChain, 1));
    gB.presentForceFail = false;
    assert(!panel.latchRequest && panel.retireCalls == failRetires && panel.finishCalls == failFinishes);
    assert(slots.reservedSlotMask == 0 && panel.mlIsValidated(&cursorFail) && panel.mlIsValidated(&dragFail));
    panel.removeValidated(&cursorFail);
    panel.removeValidated(&dragFail);

    for (auto &slot : slots.slots) if (slot.memory) slot.memory->complete();
    gDpuBackendOps = &v2Ops;
    std::puts("PASS sheng desktop + NV12 + P010 + cursor, store rejection, cursor move, coalesced drag and split wake");
}
