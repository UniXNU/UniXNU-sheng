// SPDX-License-Identifier: BSD-2-Clause-Patent
    using namespace native_dpu;
    auto snapshot = [] {
        std::array<uint64_t, 37> words;
        words.fill(~0ull);
        assert(sheng_swap_snapshot_v1(words.data(), words.size()) == 1);
        return words;
    };
    auto initial = snapshot();
    for (auto value : initial) assert(value == 0);
    initial.fill(42);
    assert(!sheng_swap_snapshot_v1(nullptr, 37));
    assert(!sheng_swap_snapshot_v1(initial.data(), 36) && !sheng_swap_snapshot_v1(initial.data(), 38));
    for (auto value : initial) assert(value == 42);
    IOSimpleLock lock{};
    Display::MultiLayerState state{};
    state.maxLayers = 4;
    state.dedicatedCursor = true;
    state.slotMask = kDefaultSlotMaskMultiDpSafe;
    state.planLock = &lock;
    for (unsigned l = 0; l < 4; ++l)
        state.shownSlots[l] = state.pendingSlots[l] = state.stagedSlots[l] = -1;
    d.ml = &state;
    d.backendActive = d.gopSurfaceFence = true;
    d.dispW = 1024; d.dispH = 768;
    v2Ops.capabilities |= kCapDedicatedCursor | kCapCursorPosition;
    IOMemoryDescriptor a(0xc0000000, 4096*768), b(0xc1000000, 4096*768), pointer(0xc2000000, 64*64*4);
    FakeSurface front(&a, 1024, 768, 4096, a.len, kFmtBgra8, 0);
    FakeSurface back(&b, 1024, 768, 4096, b.len, kFmtBgra8, 0);
    FakeSurface cursor(&pointer, 64, 64, 256, pointer.len, kFmtBgra8, 0);
    uint32_t rect[4][4] = {{0,0,1024,768}, {}, {}, {0,0,64,64}};
    auto frame = [&](unsigned mask, unsigned x, FakeSurface *base = nullptr) {
        OSObject *images[4] = {base, nullptr, nullptr, (mask & 8) ? &cursor : nullptr};
        uint32_t dst[4][4] = {{0,0,1024,768}, {}, {}, {x,10,64,64}};
        return makeMlReq(images, rect, dst, mask, mask, 0, 1024, 768);
    };
    auto submit = [&](auto &req, bool priority = false) {
        assert(d.validateSwapMultiLayer(&req));
        d.insert(&req, priority);
    };
    auto tick = [&](unsigned elapsed = 1000) {
        ++gB.fc; gB.ctlFlushReg = 0; gNowUs += elapsed;
        d.hwVblankTick();
    };
    auto empty = [&] {
        d.check({});
        assert(!d.current && !d.latchRequest && !d.fenceFor && !d.mlValidatedCount());
        assert(!state.reservedSlotMask && !d.fenceWatchArmed && !d.fenceTimer->armed);
        assert(!native_legacy_scan_return[2]);
    };
    auto first = frame(9, 20, &front);
    submit(first);
    d.kickSwapQueue();
    assert(d.current == &first && d.latchRequest == &first);
    tick(); empty();
    assert(d.scanReturn.lastShown() == &a);
    unsigned x = 30;
    // A priority cursor may arrive while the desktop has never owned a fence.
    auto early = frame(8, x++), desk = frame(1, 0, &back);
    submit(desk); submit(early, true);
    d.kickSwapQueue(); d.check({&desk});
    assert(d.current == &early && !d.fenceFor);
    tick(); assert(d.current == &desk); tick(); empty();
    assert(snapshot()[8] == 1 && !snapshot()[0]);
    std::puts("PASS cursor before first wait, generated TAILQ activation, real retirement");
    for (bool irq : {false, true}) for (unsigned count : {1u, 2u, 12u}) {
        d.gopFenceIrq = irq;
        auto desktop = frame(1, 0, &front), next = frame(1, 0, &back);
        std::vector<OriginalLegacySwapRequest> moves(count);
        const unsigned before = gB.presentCalls;
        const auto completed = d.completed.size();
        const auto start = snapshot();
        submit(desktop); submit(next); ++target[0];
        d.kickSwapQueue();
        Display::ValidatedPlan plan{};
        assert(d.mlCopyValidatedPlan(&desktop, &plan) && plan.seq);
        for (auto &move : moves) {
            assert(!d.current && d.fenceFor == &desktop && state.reservedSlotMask);
            assert(d.fenceTimer->lastTimeoutUs == (irq ? 12000u : 200u));
            assert(!irq || watched[0] == target[0]);
            move = frame(8, x++);
            submit(move, true); d.check({&move, &desktop, &next});
            gNowUs += 200;
            d.fenceTick(irq);
            assert(d.current == &move && !d.fenceFor && !state.reservedSlotMask);
            d.check({&desktop, &next});
            tick();
            assert(d.completed.back() == &move && state.curLayerState[3].geom.dx == x-1);
            Display::ValidatedPlan retry{};
            assert(d.mlCopyValidatedPlan(&desktop, &retry) && retry.seq == plan.seq);
            assert(d.fenceSince == mach_absolute_time());
        }
        done[0] = target[0]; d.fenceTick(irq);
        assert(d.current == &desktop);
        const auto returned = native_legacy_scan_return[0];
        assert(d.scanReturn.peekRetired(d.seqOf(&desktop)) == &b);
        tick();
        assert(d.current == &next && native_legacy_scan_return[0] == returned+1);
        assert(!d.scanReturn.back(&b)); // Re-taken by next.
        tick(); empty();
        assert(d.completed.size() == completed + count + 2 && gB.presentCalls == before + count + 2);
        assert(d.scanReturn.back(&a) && d.scanReturn.lastShown() == &b);
        const auto end = snapshot();
        assert(end[0]-start[0] == count+1);
        for (unsigned n : {1u,2u,5u,7u,9u,14u}) assert(end[n]-start[n] == count);
        assert(end[6]-start[6] == 200*count && end[13]-start[13] == 2);
        for (unsigned n : {3u,4u,8u,10u,11u,12u}) assert(end[n] == start[n]);
        std::printf("PASS IRQ=%u inserted=%u lost_waits=%u same_plan_restarts=%u completed=%u\n",
                    irq, count, count, count, gB.presentCalls-before);
    }
    ++target[0]; submit(desk); d.kickSwapQueue();
    assert(d.fenceFor == &desk && d.fenceWatchArmed && !d.are_timings_enabled());
    d.clear_up_swap_queue_gated();
    d.fenceTick(true); d.latchTick(); empty();
    done[0] = target[0];
    std::puts("PASS cancel during wait, no late callback or active reservation");
    #include "sheng_dpu9_queue_timing.inc"
    #include "sheng_dpu9_queue_ownership.inc"
    #include "sheng_dpu9_queue_recovery.inc"
    #include "sheng_dpu9_sched_host.inc"
