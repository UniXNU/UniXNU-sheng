// SPDX-License-Identifier: BSD-2-Clause-Patent
    v2Ops.presentWithBackground = presentWithHook;
    {
        // A new write to the *same visible cursor* still needs its own target.
        auto desktop = frame(1, 0, &back), pos = frame(8, x++);
        const auto presents = gB.presentCalls;
        ++target[0]; ++target[1]; submit(desktop); d.kickSwapQueue();
        const auto desktopTarget = d.e1SurfTarget[0];
        assert(desktopTarget == target[0] && !d.e1SurfTarget[1] && !d.current);
        submit(pos, true); gNowUs += 100; d.fenceTick(true);
        assert(!d.current && d.fenceFor == &pos && gB.presentCalls == presents);
        assert(!d.e1SurfTarget[0] && d.e1SurfTarget[1] == target[1]);
        assert(!watched[0] && watched[1] == target[1]);
        done[0] = desktopTarget; ++target[0];
        d.fenceTick(true);
        assert(!d.current && d.fenceFor == &pos && gB.presentCalls == presents);
        done[1] = target[1]; d.fenceTick(true);
        assert(d.current == &pos); tick();
        assert(!d.current && d.fenceFor == &desktop && d.e1SurfTarget[0] != desktopTarget);
        // An epoch change must fall back to the captured global target.
        ++epoch; done[0] = target[0]; globalBusy = true; d.fenceTick(false);
        assert(!d.current && gB.presentCalls == presents+1);
        globalBusy = false; d.fenceTick(false); tick(); empty();
        assert(gB.presentCalls == presents+2);
        std::puts("F03 separate waits required: cursor replaced desktop watch, desktop recaptured a newer target; epoch gated");
    }
    {
        // The same address may represent a fresh plan after family cancellation.
        auto req = frame(1, 0, &front);
        const auto pre = snapshot();
        known = false;
        submit(req); d.kickSwapQueue();
        assert(d.fenceFor == &req && !d.current && !d.fenceCaptured && d.fenceTimer->lastTimeoutUs == 200);
        const uint64_t oldSeq = state.waitSeq;
        gNowUs += 130;
        d.clear_up_swap_queue_gated(); timingClear(); empty();
        known = true; ++target[0];
        req = frame(1, 0, &front); submit(req); d.kickSwapQueue();
        assert(state.waitSeq && state.waitSeq != oldSeq);
        d.fenceTick(true); // A stale wake cannot complete a new busy producer.
        assert(d.fenceFor == &req && !d.current);
        done[0] = target[0]; gNowUs += 75; d.fenceTick(false);
        assert(d.pendingFenceWaitUs == 75); tick(); empty();
        const auto post = snapshot();
        assert(post[0]-pre[0] == 2 && post[4]-pre[4] == 1 && post[6]-pre[6] == 130 && post[7] == pre[7]);
        std::puts("PASS unknown producer, cancellation, pointer reuse, stale wake and independent generation");
    }
    {
        // Verify the normal ScanReturn + snapshot handoff before fault injection.
        auto desktop = frame(1, 0, &back);
        submit(desktop); d.kickSwapQueue();
        assert(d.snapshotPin.begin(d.shownSlot, &a));
        const auto n = d.completed.size();
        tick();
        assert(d.current == &desktop && d.completed.size() == n && d.snapshotPin.hasDeferredRetire());
        assert(!d.scanReturn.back(&a) && d.isSlotPinned(d.snapshotPin.slot));
        const auto confirmed = mach_absolute_time();
        gNowUs += 1500; d.finishSnapshot(); empty();
        assert(d.times.back() == confirmed && d.scanReturn.back(&a));
        assert(d.completed.size() == n+1);
        std::puts("PASS snapshot during latch, deferred completion timestamp and old page returned once");
    }
    {
        // Force priority insertion at the last possible point. A confirmed
        // desktop can retire only when no newer head supersedes it. Repeat
        // the same family state on every completion, without moving links.
        auto desktop = frame(1, 0, &front);
        std::vector<OriginalLegacySwapRequest> moves(16);
        unsigned inserted = 0;
        auto insert = [&] {
            auto &m = moves[inserted++]; m = frame(8, x++); submit(m, true);
        };
        const auto n = d.completed.size();
        const auto presents = gB.presentCalls;
        const auto beforeWait = snapshot()[8];
        submit(desktop);
        afterPresent = insert;
        d.kickSwapQueue();
        afterPresent = nullptr;
        assert(!d.current && d.latchRequest == &desktop && !state.activeRequest);
        d.check({&moves[0], &desktop});
        tick(); const auto confirmed = mach_absolute_time();
        assert(d.isConfirmedDeferred(&desktop) && !d.scanReturn.back(&b));
        d.duringCompletion = [&] {
            if (inserted < moves.size()) {
                insert(); d.kickSwapQueue();
            }
        };
        for (unsigned i=0; i<moves.size(); ++i) {
            d.check({&desktop});
            assert(d.current == &moves[i] && d.isConfirmedDeferred(&desktop));
            assert(d.completed.size() == n+i);
            tick();
            assert(d.completed[n+i] == &moves[i]);
            if (!i) std::printf("F03 old page returned by intervening cursor before desktop retirement=%u\n",
                                 d.scanReturn.back(&b));
        }
        d.duringCompletion = nullptr;
        empty();
        assert(d.completed.back() == &desktop && d.times.back() == confirmed);
        assert(snapshot()[8] == beforeWait); // D was already latched throughout reentry.
        assert(d.completed.size() == n+moves.size()+1 && gB.presentCalls == presents+moves.size()+1);
        assert(state.curLayerState[3].geom.dx == x-1 && d.scanReturn.lastShown() == &a);
        std::puts("F03 takeover failed after acceptance. Confirmed desktop displaced 16/16 by completion reentry, retired once after input stopped");
    }
    {
        // An occupied current prevents both the submit-time and latch-time
        // takeover. A subsequent cancel must discard the deferred generation.
        auto blocked = frame(1, 0, &back), busy = frame(8, x++);
        d.insert(&busy, false); assert(d.activateOnlyPendingSwap(&busy));
        const auto n = d.completed.size();
        submit(blocked); d.kickSwapQueue();
        assert(d.current == &busy && d.latchRequest == &blocked);
        tick();
        assert(d.isConfirmedDeferred(&blocked) && d.completed.size() == n && !d.latchRequest);
        d.clear_up_swap_queue_gated(); d.latchTick(); empty();
        assert(!d.isConfirmedDeferred(&blocked) && d.completed.size() == n);
        std::puts("F03 occupied current blocks takeover and retirement; confirmed generation cleared on cancel");
    }
    {
        // Fixed deferred storage cannot represent an unbounded chain.
        OriginalLegacySwapRequest requests[5]{};
        for (auto &req : requests) d.saveConfirmedDeferred(&req, mach_absolute_time());
        unsigned kept = 0;
        for (auto &req : requests) kept += unsigned(d.isConfirmedDeferred(&req));
        std::printf("F03 confirmed records retained=%u/5\n", kept);
        d.clear_up_swap_queue_gated(); empty();
    }
