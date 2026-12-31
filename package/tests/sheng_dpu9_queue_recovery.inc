// SPDX-License-Identifier: BSD-2-Clause-Patent
    {
        // Timed desktop stays gated. The ordinary cursor has no target and
        // is eligible immediately, including an update across the mixer seam.
        auto desktop = frame(1, 0, &front), move = frame(8, 720);
        d.gopTimedPresent = d.vsyncWantedFlag = true;
        d.vsyncPllAnchor = mach_absolute_time();
        const uint64_t due = d.vsyncPllAnchor + 4*d.vsyncInterval;
        std::memcpy(desktop.raw+kRequestSwapInfoA, &due, sizeof(due));
        const auto prior = gB.presentCalls, unknown = native_legacy_frame_lag[7];
        submit(desktop); d.kickSwapQueue();
        assert(!d.current && d.timedKickDeferred && gB.presentCalls == prior);
        submit(move, true); d.kickSwapQueue();
        assert(d.current == &move); tick();
        assert(state.curLayerState[3].geom.dx == 720 && !d.current && d.timedKickDeferred);
        assert(native_legacy_frame_lag[7] == unknown+1);
        gNowUs += 34000; d.hwVblankTick(); assert(d.current == &desktop);
        tick(); empty();
        d.gopTimedPresent = d.vsyncWantedFlag = false;
        std::puts("PASS future target, untimed cursor across seam and scheduled desktop");
    }
    IOMemoryDescriptor replacement(0xc3000000, 64*64*4);
    FakeSurface changed(&replacement, 64, 64, 256, replacement.len, kFmtBgra8, 0);
    {
        // A new image is not a position-only preemption. A mixed update
        // and hide/show are not counted as desktop or cursor motion either.
        auto desktop = frame(1, 0, &back), image = frame(8, 32);
        OSObject *surface = &changed;
        std::memcpy(image.raw+kRequestSurfaces+3*sizeof(surface), &surface, sizeof(surface));
        const auto pre = snapshot();
        ++target[0]; submit(desktop); d.kickSwapQueue(); submit(image, true);
        gNowUs += 81; d.fenceTick(true);
        assert(d.current == &image); tick();
        assert(d.fenceFor == &desktop);
        done[0] = target[0]; d.fenceTick(true); tick();
        auto hide = makeMlReq(none, rect, rect, 8, 8, 0, 1024, 768);
        submit(hide); d.kickSwapQueue(); tick();
        assert(!state.curLayerState[3].active);
        auto show = frame(8, 350), mixed = frame(9, 440, &front);
        submit(show); d.kickSwapQueue(); tick();
        submit(mixed); d.kickSwapQueue(); tick(); empty();
        auto post = snapshot();
        assert(post[2] == pre[2] && post[3] == pre[3]+1 && post[6]-pre[6] == 81);
        assert(post[13]-pre[13] == 1 && post[14] == pre[14] && post[15]-pre[15] == 4);
        std::puts("PASS changed image, other preemptor, visibility and mixed classifications");
    }
    {
        const auto prev = d.shownSlot, previousCursor = state.shownSlots[3];
        auto desktop = frame(1, 0, &back), move = frame(8, 475);
        const auto pre = snapshot();
        gB.presentForceFail = true;
        for (auto req : {&desktop, &move}) {
            submit(*req); d.kickSwapQueue(); timingClear(); empty();
            assert(d.shownSlot == prev && state.shownSlots[3] == previousCursor);
            assert(state.curLayerState[3].geom.dx == 440 && !state.pendingHasCounter);
        }
        gB.presentForceFail = false;
        const auto post = snapshot();
        assert(post[16] == pre[16]+1 && post[17] == pre[17]+1);
        for (unsigned i=13; i<=15; ++i) assert(post[i] == pre[i]);
        // The family's unvalidated request can be adopted normally, but
        // has no measured validation date and must not enter the histogram.
        d.insert(&move, true); d.kickSwapQueue(); tick(); empty();
        assert(state.curLayerState[3].geom.dx == 475 && snapshot() == post);
        std::puts("PASS rejection preserves shown layout, no validation timing for adopted plan");
    }
    {
        auto req = frame(1, 0, &back);
        ++target[0]; submit(req); d.kickSwapQueue();
        auto previous = state.waitSeq;
        done[0] = target[0]++;
        assert(d.validateSwapMultiLayer(&req));
        d.fenceTick(true);
        assert(!d.current && d.fenceFor == &req && state.waitSeq && previous != state.waitSeq);
        assert(d.e1SurfTarget[0] == target[0]);
        // A sleeping panel defers submission even after both targets clear.
        done[0] = target[0];
        d.useForcedWakeStatus = true; d.forcedWakeStatus = Display::WakeStatus::Deferred;
        d.sleeping = true; d.fenceTick(false);
        assert(d.wakePollArmed && !d.current && !state.reservedSlotMask);
        d.wakePollTick(); assert(d.wakePollArmed && !d.current);
        d.sleeping = d.useForcedWakeStatus = false; d.wakePollTick();
        assert(d.current == &req && !d.pendingFenceWaitUs); tick(); empty();
        std::puts("PASS same-address revalidation, hardware unavailable, resumed submission");
    }
    {
        const auto late = native_legacy_direct[3];
        auto desktop = frame(1, 0, &front);
        const auto n = d.completed.size();
        const auto ok = snapshot()[13];
        submit(desktop); d.kickSwapQueue();
        auto armed = d.pendingSlot;
        assert(armed >= 0 && d.shownSlot != armed && d.current == &desktop);
        gNowUs += 50000; d.latchTick();
        d.clear_up_swap_queue_gated(); d.latchTick(); d.fenceTick(true); empty(); timingClear();
        assert(d.isSlotPinned(armed) && d.completed.size() == n && snapshot()[13] == ok);
        assert(native_legacy_direct[3] == late+1 && !d.latchTimer->armed);
        gB.ctlFlushReg = 0; assert(mockPollLatched(nullptr, nullptr));
        desktop = frame(1, 0, &front); submit(desktop); d.kickSwapQueue();
        assert(d.current == &desktop && d.isSlotPinned(armed)); tick(50000); empty();
        assert(d.completed.size() == n+1 && snapshot()[13] == ok+1 && !d.unconfirmedSlotMask);
        assert(native_legacy_direct[3] == late+2);
        std::puts("PASS canceled late latch remains pinned, next generation counted independently");
    }
    // Validation sees the shown cursor. The actual submission may use a
    // replacement descriptor, even though the IOSurface object is unchanged.
    IOMemoryDescriptor companion(0xc4000000, 4096+64*64*4);
    {
        auto moved = frame(8, 491), desktop = frame(1, 0, &back);
        auto previous = state.shownSlots[3];
        const auto prior = snapshot();
        submit(desktop); submit(moved, true);
        cursor.mem = &replacement;
        d.kickSwapQueue();
        assert(d.current == &moved && state.pendingSlots[3] != previous && d.isSlotPinned(previous));
        tick();
        assert(state.slots[state.shownSlots[3]].memory == &replacement);
        tick(); empty();
        auto after = snapshot();
        assert(after[8] == prior[8] && after[14] == prior[14] && after[15] == prior[15]+1);
        for (unsigned i=28; i<37; ++i) assert(after[i] == prior[i]);

        // Keep the same descriptor and change its mapping generation in place.
        // This simulates a rebind without changing the slot index or IOVA.
        moved = frame(8, 492); submit(moved);
        previous = state.shownSlots[3];
        state.mappingSerial[previous] = ++d.directClock;
        d.kickSwapQueue(); assert(state.pendingSlots[3] == previous); tick(); empty();
        assert(snapshot()[14] == prior[14] && snapshot()[15] == prior[15]+2);
        moved = frame(8, 493); submit(moved); d.kickSwapQueue(); tick(); empty();
        assert(snapshot()[14] == prior[14]+1); // Motion on the now-confirmed mapping.

        // Register UBWC after validation. The pinned linear slot must be
        // replaced by a companion-backed mapping of the very same surface.
        moved = frame(8, 494); submit(moved);
        gB.ubwcAnchor = replacement.basePa; gB.ubwcComp = &companion;
        gB.ubwcTotal = companion.len; gB.ubwcOff = 4096; gB.ubwcPitch = 256; gB.ubwcFlag = 64;
        d.kickSwapQueue();
        assert(d.current == &moved && state.pendingSlots[3] != previous && d.isSlotPinned(previous));
        tick(); empty();
        assert(state.curLayerState[3].ubwc.active && state.slots[state.shownSlots[3]].compMemory == &companion);
        assert(snapshot()[14] == prior[14]+1 && snapshot()[15] == prior[15]+3);
        gB.ubwcAnchor = 0; gB.ubwcComp = nullptr;
        cursor.mem = &pointer;
        moved = frame(8, 495); submit(moved); d.kickSwapQueue(); tick(); empty();
        std::puts("PASS post-validation descriptor replacement, same-slot serial change and UBWC remap excluded from cursor motion");
    }
    for (bool hardReject : {false, true}) {
        const auto prior = snapshot();
        const auto presents = gB.presentCalls;
        const int shown = d.shownSlot;
        auto desktop = frame(1, 0, &front);
        ++target[0]; submit(desktop); d.kickSwapQueue();
        assert(d.fenceFor == &desktop && state.reservedSlotMask && d.fenceWatchArmed);
        if (hardReject) {
            gB.ubwcAnchor = a.basePa;
            gB.ubwcForceRetainFail = true;
        } else front.mem = nullptr;
        gNowUs += 347; d.fenceTick(false);
        gB.ubwcAnchor = 0; gB.ubwcForceRetainFail = false; front.mem = &a;
        done[0] = target[0]; d.fenceTick(true); empty(); timingClear();
        const auto after = snapshot();
        assert(!state.waitSeq && d.shownSlot == shown && gB.presentCalls == presents);
        assert(after[0] == prior[0]+1 && after[5] == prior[5]+1 && after[6] == prior[6]+347);
        for (unsigned i : {1u,2u,3u,4u,7u,13u}) assert(after[i] == prior[i]);
        assert(after[16] == prior[16]+1);
        std::printf("PASS same-head failure hard_reject=%u abandoned_us=347 head_change=0\n", hardReject);
    }
    const auto endStats = snapshot();
    assert(endStats[1] == endStats[2]+endStats[3]+endStats[4]);
    assert(!endStats[10] && !endStats[11] && !endStats[12]);
    d.stopQueue();
    for (auto *mem : {&a, &b, &pointer, &replacement, &companion})
        assert(!mem->prepared && mem->prepareCount == mem->completeCount && mem->retains == 1);
    {
        Display unready{};
        Display::MultiLayerState stopped{};
        stopped.maxLayers = 4; stopped.planLock = &lock;
        stopped.slotMask = kDefaultSlotMaskMultiDpSafe;
        for (unsigned l=0; l<4; ++l)
            stopped.shownSlots[l] = stopped.pendingSlots[l] = stopped.stagedSlots[l] = -1;
        unready.ml = &stopped; unready.dispW = 1024; unready.dispH = 768;
        unready.bootMapping = &bootMap; unready.backendActive = unready.gopSurfaceFence = true;
        auto req = frame(1, 0, &front);
        assert(unready.validateSwapMultiLayer(&req));
        unready.insert(&req, false); unready.kickSwapQueue();
        assert(unready.current == &req && a.prepared == 1);
        unready.sleeping = true; unready.stopQueue();
        unready.latchTick(); unready.fenceTick();
        assert(unready.stopDetachPending && a.prepared == 1 && !unready.latchRequest);
        assert(!unready.obsValidatedUs && !unready.pendingFlipSubmitUs && !unready.pendingFenceWaitUs);
        assert(!unready.mlValidatedCount() && unready.completed.empty() && snapshot() == endStats);
        std::puts("PASS clean stop balances mappings, sleeping stop defers detach and ignores stale callbacks");
    }
