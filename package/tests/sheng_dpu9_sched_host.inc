// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adversarial ASan/UBSan test suite for the sheng single-owner
// deadline-aware display scheduler, strict cursorRunGen barrier, pre-MMIO
// atomic direct-splice ownership claim, and bounded post-latch cursor drain.
{
    auto schedSnap = [] {
        std::array<uint64_t, sheng_sched::Words> w;
        w.fill(~0ull);
        assert(sheng_swap_sched_snapshot_v1(w.data(), w.size()) == 1);
        return w;
    };
    auto swapSnap = [] {
        std::array<uint64_t, sheng_swap::Words> w;
        w.fill(~0ull);
        assert(sheng_swap_snapshot_v1(w.data(), w.size()) == 1);
        return w;
    };
    {
        std::array<uint64_t, sheng_sched::Words> bad;
        bad.fill(77);
        assert(!sheng_swap_sched_snapshot_v1(nullptr, sheng_sched::Words));
        assert(!sheng_swap_sched_snapshot_v1(bad.data(), sheng_sched::Words - 1));
        assert(!sheng_swap_sched_snapshot_v1(bad.data(), sheng_sched::Words + 1));
        for (auto v : bad) assert(v == 77);
    }

    // Fresh display with scheduler enabled (dpu-sched=1 is the default).
    gDpuBackendOps = &v2Ops;
    gB.ubwcReady = true;
    Display sd{};
    Display::MultiLayerState ss{};
    ss.maxLayers = 4;
    ss.dedicatedCursor = true;
    ss.ubwcEnabled = true;
    ss.schedEnabled = true;
    ss.slotMask = kDefaultSlotMaskMultiDpSafe;
    ss.planLock = &lock;
    for (unsigned l = 0; l < 4; ++l)
        ss.shownSlots[l] = ss.pendingSlots[l] = ss.stagedSlots[l] = -1;
    sd.ml = &ss;
    sd.bootMapping = &bootMap;
    sd.directPagesCap = 16384u;
    sd.backendActive = sd.gopSurfaceFence = sd.gopFenceIrq = true;
    sd.dispW = 1024; sd.dispH = 768;
    sd.vsyncInterval = 8333ULL * 24ULL; // 120 Hz panel
    sd.vsyncArmed = true;

    IOMemoryDescriptor sA(0xc0100000, 4096 * 768), sB(0xc1100000, 4096 * 768), sB2(0xc2400000, 4096 * 768);
    IOMemoryDescriptor sUbwcComp(0xc1800000, 65536 + 4096 * 768);
    IOMemoryDescriptor sCurA(0xc2100000, 64 * 64 * 4), sCurB(0xc2200000, 64 * 64 * 4), sCurReadyMem(0xc1f00000, 64 * 64 * 4);
    FakeSurface sFront(&sA, 1024, 768, 4096, sA.len, kFmtBgra8, 0);
    FakeSurface sBack(&sB, 1024, 768, 4096, sB.len, kFmtBgra8, 0);
    FakeSurface sBackRing1(&sB2, 1024, 768, 4096, sB2.len, kFmtBgra8, 0);
    FakeSurface sCursorA(&sCurA, 64, 64, 256, sCurA.len, kFmtBgra8, 0);
    FakeSurface sCursorB(&sCurB, 64, 64, 256, sCurB.len, kFmtBgra8, 0);
    FakeSurface sCurReady(&sCurReadyMem, 64, 64, 256, sCurReadyMem.len, kFmtBgra8, 0);

    uint32_t sRect[4][4] = {{0, 0, 1024, 768}, {}, {}, {0, 0, 64, 64}};
    auto sFrame = [&](unsigned mask, unsigned cx, FakeSurface *base = nullptr, FakeSurface *cur = nullptr) {
        OSObject *imgs[4] = {base, nullptr, nullptr, (mask & 8) ? (cur ? cur : &sCursorA) : nullptr};
        uint32_t dst[4][4] = {{0, 0, 1024, 768}, {}, {}, {cx, 20, 64, 64}};
        return makeMlReq(imgs, sRect, dst, mask, mask, 0, 1024, 768);
    };
    auto sSubmit = [&](OriginalLegacySwapRequest &r, bool prio = false) {
        assert(sd.validateSwapMultiLayer(&r));
        sd.insert(&r, prio);
    };
    auto sTick = [&](unsigned elapsedUs = 8333) {
        ++gB.fc; gB.ctlFlushReg = 0; gNowUs += elapsedUs;
        sd.vsyncPllAnchor = mach_absolute_time();
        sd.hwVblankTick();
    };
    auto sEmpty = [&] {
        sd.check({});
        assert(!sd.current && !sd.latchRequest && !sd.fenceFor && !ss.activeRequest);
        assert(!ss.reservedSlotMask && !sd.fenceWatchArmed && !sd.fenceTimer->armed);
        assert(!ss.desktopGrant.active && !ss.pendingSupersedeCount && !ss.retireDepth);
    };

    // Bootstrap active desktop + cursor.
    done[0] = target[0]; done[1] = target[1];
    unsigned sx = 40;
    auto sInit = sFrame(9, sx++, &sFront);
    sSubmit(sInit);
    sd.kickSwapQueue();
    assert(sd.current == &sInit && ss.activeRequest == &sInit && sd.latchRequest == &sInit);
    sTick(); sEmpty();

    // 1. Checked promotion of UBWC desktop behind priority cursor + alternating turn fairness.
    {
        gB.ubwcAnchor = sB.basePa; gB.ubwcComp = &sUbwcComp;
        gB.ubwcTotal = uint32_t(sUbwcComp.len); gB.ubwcOff = 65536; gB.ubwcPitch = 4096; gB.ubwcFlag = 256;
        const auto pre = schedSnap();
        auto desk1 = sFrame(1, 0, &sBack), cur1 = sFrame(8, sx++);
        sSubmit(desk1, false);
        sSubmit(cur1, true);
        sd.check({&cur1, &desk1});
        const uint64_t preComb1 = swapSnap()[sheng_swap::Combined];
        sd.kickSwapQueue();
        // Desktop promoted directly from behind cur1 via atomic direct splice, folding cur1 into 1 vblank!
        assert(sd.current == &desk1 && ss.activeRequest == &desk1 && sd.latchRequest == &desk1);
        sd.check({&cur1});
        assert(ss.cursorTurn == false);
        assert(swapSnap()[sheng_swap::Combined] == preComb1 + 1u);
        sTick();
        // cur1 was folded into desk1 and drained unshown on desk1's latch!
        sEmpty();
        const auto post = schedSnap();
        assert(post[sheng_sched::DesktopPromoted] == pre[sheng_sched::DesktopPromoted] + 1);
        assert(post[sheng_sched::UbwcDesktopPromoted] == pre[sheng_sched::UbwcDesktopPromoted] + 1);
        assert(ss.curLayerState[0].ubwc.active);

        // Next competing pair while cursorTurn is false -> desktop promotes again; test cursor yield when cursorTurn=true.
        ss.cursorTurn = true;
        auto desk2 = sFrame(1, 0, &sFront), cur2 = sFrame(8, sx++);
        sSubmit(desk2, false);
        sSubmit(cur2, true);
        sd.kickSwapQueue();
        assert(sd.current == &cur2 && ss.cursorTurn == false);
        sTick();
        assert(sd.current == &desk2);
        sTick(); sEmpty();
        assert(schedSnap()[sheng_sched::CursorYielded] == pre[sheng_sched::CursorYielded] + 1);
        gB.ubwcAnchor = 0; gB.ubwcComp = nullptr;
        std::puts("PASS sched 1: UBWC desktop promotion, atomic direct splice, alternating turn fairness");
    }

    // 2. Future-timed desktop stays gated while untimed cursor proceeds immediately.
    {
        auto deskF = sFrame(1, 0, &sBack), curU = sFrame(8, sx++);
        sd.gopTimedPresent = sd.vsyncWantedFlag = true;
        sd.vsyncPllAnchor = mach_absolute_time();
        const uint64_t futureDue = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
        std::memcpy(deskF.raw + kRequestSwapInfoA, &futureDue, sizeof(futureDue));
        const auto prePromo = schedSnap()[sheng_sched::DesktopPromoted];
        sSubmit(deskF, false);
        sSubmit(curU, true);
        sd.kickSwapQueue();
        assert(sd.current == &curU);
        assert(schedSnap()[sheng_sched::DesktopPromoted] == prePromo);
        sTick(8333);
        assert(!sd.current && sd.timedKickDeferred);
        gNowUs += 34000;
        sd.hwVblankTick();
        assert(sd.current == &deskF);
        sTick(8333); sEmpty();
        sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        std::puts("PASS sched 2: future-timed desktop not promoted early; untimed cursor proceeds");
    }

    // 3. Bounded 2 ms desktop fence protection + capped IRQ watchdog + expiry yield.
    {
        const auto pre = schedSnap();
        auto deskW = sFrame(1, 0, &sFront), curA = sFrame(8, sx++), curB = sFrame(8, sx++);
        ++target[0];
        sSubmit(deskW, false);
        sd.kickSwapQueue();
        assert(sd.fenceFor == &deskW && ss.desktopGrant.active && sd.fenceWatchArmed);
        // Priority cursor arrives while desktop is fencing; GPU finishes at 800 us (< 2 ms).
        sSubmit(curA, true);
        gNowUs += 400;
        sd.fenceTick(false); // still busy, protected -> timer MUST be capped <= remaining budget (<12000 us)!
        assert(sd.fenceFor == &deskW && ss.desktopGrant.active);
        assert(sd.fenceTimer->lastTimeoutUs <= 3650u);
        sSubmit(curB, true); // second cursor must NOT extend protectUntilAbs
        gNowUs += 400;
        done[0] = target[0];
        sd.fenceTick(true); // IRQ fires within 4 ms budget -> desktop promotes & folds curB+curA!
        assert(sd.current == &deskW && !ss.desktopGrant.active);
        sTick(); // deskW latches -> folded curB & older curA both drain unshown in 1 vblank!
        sEmpty();
        const auto mid = schedSnap();
        assert(mid[sheng_sched::FenceProtected] > pre[sheng_sched::FenceProtected]);
        assert(mid[sheng_sched::FenceBudgetExpired] == pre[sheng_sched::FenceBudgetExpired]);
        assert(mid[sheng_sched::CursorSuperseded] >= pre[sheng_sched::CursorSuperseded] + 2);
        assert(mid[sheng_sched::CursorDrained] >= pre[sheng_sched::CursorDrained] + 2);

        // Now force GPU to exceed 4 ms protection budget -> must expire cleanly and yield to cursor!
        auto deskSlow = sFrame(1, 0, &sBack), curY = sFrame(8, sx++);
        ++target[0];
        sSubmit(deskSlow, false);
        sd.kickSwapQueue();
        assert(sd.fenceFor == &deskSlow && ss.desktopGrant.active);
        sSubmit(curY, true);
        gNowUs += 3000; // within 4000 us budget -> STILL protected!
        sd.fenceTick(false);
        assert(sd.fenceFor == &deskSlow && ss.desktopGrant.active);
        gNowUs += 1200; // 4200 us -> past 4000 us budget -> expires cleanly!
        sd.fenceTick(false);
        assert(sd.current == &curY && !sd.fenceFor && !ss.desktopGrant.active);
        assert(schedSnap()[sheng_sched::FenceBudgetExpired] == mid[sheng_sched::FenceBudgetExpired] + 1);
        sTick();
        // Now deskSlow retries wait; finish GPU and drain.
        done[0] = target[0];
        sd.fenceTick(true);
        assert(sd.current == &deskSlow);
        sTick(); sEmpty();
        std::puts("PASS sched 3: bounded 4 ms fence protection, capped IRQ watchdog, clean expiry yield");
    }

    // 4. Pre-MMIO ownership boundary: afterPresent race closed + NotClaimedRetry no-fallback/no-retire + blank(true) refusal.
    {
        auto deskR = sFrame(1, 0, &sFront), curLate = sFrame(8, sx++);
        sSubmit(deskR, false);
        afterPresent = [&] { sSubmit(curLate, true); };
        sd.kickSwapQueue();
        afterPresent = nullptr;
        // Pre-MMIO claim ALREADY moved deskR into current+activeRequest before presentWithHook ran!
        assert(sd.current == &deskR && ss.activeRequest == &deskR && sd.latchRequest == &deskR);
        sd.check({&curLate});
        sTick();
        assert(sd.current == &curLate);
        sTick(); sEmpty();

        // Inject NotClaimedRetry (claimOwner fails): ZERO HW writes, ZERO retirement, ZERO fallback!
        const auto preRej = schedSnap()[sheng_sched::OwnerReject];
        uint64_t preObjRej = 0, postObjRej = 0;
        assert(sheng_dpu_owner_rejects_v1(&preObjRej) == 1u);
        const auto prePres = gB.presentCalls;
        const auto preComp = sd.completed.size();
        auto deskRetry = sFrame(1, 0, &sBack);
        sSubmit(deskRetry, false);
        ss.cursorTurn = true;
        checkedPresentHook = [](ShengClaimOwnerFn, void *) { return false; };
        sd.kickSwapQueue();
        checkedPresentHook = nullptr;
        assert(!sd.current && !sd.latchRequest && !ss.activeRequest);
        assert(gB.presentCalls == prePres && sd.completed.size() == preComp);
        assert(ss.cursorTurn == true); // turn preserved on NotClaimedRetry
        assert(ss.drainContinuationArmed && sd.latchTimer->armed);
        assert(schedSnap()[sheng_sched::OwnerReject] == preRej + 1);
        assert(sheng_dpu_owner_rejects_v1(&postObjRej) == 1u && postObjRej == preObjRej + 1);
        sd.check({&deskRetry});
        // Continuation timer fires -> retries cleanly and submits!
        sd.latchTick();
        assert(sd.current == &deskRetry && sd.latchRequest == &deskRetry);
        sTick(); sEmpty();

        // !inGate() rejects at kickSwapQueue() entry with ZERO queue/fence/reservation/backend side effects!
        const auto preGateRej = schedSnap()[sheng_sched::OwnerReject];
        const auto preGatePres = gB.presentCalls;
        auto deskGate = sFrame(1, 0, &sFront);
        sSubmit(deskGate, false);
        ++target[0];
        sd.hostInGate = false;
        sd.kickSwapQueue();
        sd.hostInGate = true;
        assert(!sd.current && !sd.fenceFor && !ss.reservedSlotMask && !ss.desktopGrant.active);
        assert(gB.presentCalls == preGatePres && schedSnap()[sheng_sched::OwnerReject] == preGateRej + 1);
        done[0] = target[0];
        sd.kickSwapQueue();
        assert(sd.current == &deskGate);
        sTick(); sEmpty();

        // blank(true) refusal: must NOT wipe directBoot or retire early!
        const PE_Video savedVideo = gVideo;
        gVideo = PE_Video{0xd4000000ULL, 1024 * 4, 1024, 768, 32, 1, 0};
        const auto preBlankRej = schedSnap()[sheng_sched::BlankReject];
        auto blankReq = makeMlReq(none, sRect, sRect, 15, 15, 0, 1024, 768);
        sSubmit(blankReq, false);
        auto origBlank = v2Ops.blank;
        v2Ops.blank = [](void *, bool on) -> bool { return !on; };
        sd.kickSwapQueue();
        v2Ops.blank = origBlank;
        assert(!sd.directBoot && sd.wakePollArmed && schedSnap()[sheng_sched::BlankReject] == preBlankRej + 1);
        sd.check({&blankReq});
        sd.wakePollArmed = false;
        sd.kickSwapQueue();
        assert(sd.directBoot);
        gVideo = savedVideo;
        sEmpty();
        // Restore live desktop+cursor after blank.
        auto sRest = sFrame(9, sx++, &sFront);
        sSubmit(sRest); sd.kickSwapQueue(); sTick(); sEmpty();
        std::puts("PASS sched 4: pre-MMIO race closed, NotClaimedRetry no-fallback/no-retire, !inGate, blank refusal");
    }

    // 5. Strict cursorRunGen barriers (hide/show, image change, desktop, rejected swap, same-coord return, late arrival).
    {
        // Same-coord return: move(100) -> move(110) -> move(100) stays in same run and supersedes stale 110!
        auto m100a = sFrame(8, 100);
        sSubmit(m100a, true); sd.kickSwapQueue(); sTick(); sEmpty();
        const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
        auto m110 = sFrame(8, 110), m100b = sFrame(8, 100);
        sSubmit(m110, true);
        sSubmit(m100b, true); // head = m100b, next = m110
        sd.kickSwapQueue();
        assert(sd.current == &m100b);
        sTick(); sEmpty();
        assert(ss.curLayerState[3].geom.dx == 100); // never jumped backwards to 110!
        assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup + 1);

        // Intervening hide/show barrier: move(A1) -> hide -> show(A) -> move(A2) MUST NOT supersede A1!
        const auto preBar = schedSnap()[sheng_sched::BarrierBreaks];
        const auto preSup2 = schedSnap()[sheng_sched::CursorSuperseded];
        auto cA1 = sFrame(8, 120);
        auto cHide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
        auto cShow = sFrame(8, 122);
        auto cA2 = sFrame(8, 124);
        sSubmit(cA1, true);
        sSubmit(cHide, false);
        sSubmit(cShow, false);
        sSubmit(cA2, true); // head = cA2, next = cA1 (cA2 has newer cursorRunGen than cA1!)
        sd.kickSwapQueue();
        assert(sd.current == &cA2);
        sTick();
        // cA1 MUST NOT have been superseded because hide/show broke cursorRunGen!
        assert(schedSnap()[sheng_sched::BarrierBreaks] > preBar);
        assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup2);
        assert(sd.current == &cA1);
        sTick();
        assert(sd.current == &cHide);
        sTick();
        assert(sd.current == &cShow);
        sTick(); sEmpty();

        // Active cursor image change stays in the same cursorActiveEpoch:
        // move(A,130) -> image(B,131) -> image(A,132) -> move(A,133) supersedes all 3 older active cursors!
        const auto preSup3 = schedSnap()[sheng_sched::CursorSuperseded];
        auto iA1 = sFrame(8, 130), iB = sFrame(8, 131, nullptr, &sCursorB), iA2 = sFrame(8, 132), iA3 = sFrame(8, 133);
        sSubmit(iA1, true); sSubmit(iB, false); sSubmit(iA2, false); sSubmit(iA3, true);
        sd.kickSwapQueue();
        assert(sd.current == &iA3 && ss.pendingSupersedeCount == 3);
        sTick(); sEmpty();
        assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup3 + 3);
        assert(ss.curLayerState[3].geom.dx == 133);

        // Cancel before latch MUST clear pendingSupersede (never supersede on canceled commit)!
        const auto preSup4 = schedSnap()[sheng_sched::CursorSuperseded];
        auto cOld = sFrame(8, 140), cNew = sFrame(8, 145);
        sSubmit(cOld, true); sSubmit(cNew, true);
        sd.kickSwapQueue();
        assert(sd.current == &cNew && ss.pendingSupersedeCount == 1);
        sd.clear_up_swap_queue_gated();
        assert(!ss.pendingSupersedeCount && schedSnap()[sheng_sched::CursorSuperseded] == preSup4);
        gB.ctlFlushReg = 0; (void)mockPollLatched(nullptr, nullptr);
        sd.unconfirmedSlotMask = 0;
        sEmpty();
        std::puts("PASS sched 5: cursorRunGen barriers (hide/show, image, same-coord, cancel-before-latch)");
    }

    // 6. TAILQ corruption defense (corrupt tail, broken prev with exact n2 seq, 2-node cycle claim,
    //    adopted self-cycle rejection, non-desktop non-head claim rejection -> 0 byte mutations).
    {
        auto n1 = sFrame(8, 150), n2 = sFrame(8, 151);
        sSubmit(n1, false); sSubmit(n2, false);
        Display::ValidatedPlan p1{}, p2{};
        assert(sd.mlCopyValidatedPlan(&n1, &p1) && sd.mlCopyValidatedPlan(&n2, &p2));
        auto snapLinks = [&]() {
            return std::array<const void *, 7>{
                sd.current, sd.head, sd.tail,
                Display::at(Display::nextCell(&n1)), Display::at(Display::prevCell(&n1)),
                Display::at(Display::nextCell(&n2)), Display::at(Display::prevCell(&n2))
            };
        };
        // Corrupt tail
        void *savedTail = sd.tail;
        sd.tail = &sd.head;
        auto beforeTail = snapLinks();
        assert(!sd.shengValidateQueueLocked().valid && !sd.shengValidateQueueLocked().truncated);
        assert(!sd.shengAtomicClaimLocked(&n1, p1.seq, false, false));
        assert(snapLinks() == beforeTail && !ss.activeRequest);
        sd.tail = savedTail;
        // Break prev link of n2 (claim n2 with its own exact p2.seq!)
        const void *savedPrev = Display::at(Display::prevCell(&n2));
        Display::link(Display::prevCell(&n2), &sd.head);
        auto beforePrev = snapLinks();
        assert(!sd.shengValidateQueueLocked().valid);
        assert(!sd.shengAtomicClaimLocked(&n2, p2.seq, false, false, false, 1024, 768));
        assert(snapLinks() == beforePrev && !ss.activeRequest);
        Display::link(Display::prevCell(&n2), savedPrev);
        // 2-node cycle: attempt BOTH tracked claim AND adopted head claim -> 0 byte mutations!
        Display::link(Display::nextCell(&n2), &n1);
        auto beforeCycle = snapLinks();
        assert(!sd.shengValidateQueueLocked().valid && !sd.shengValidateQueueLocked().truncated);
        assert(!sd.shengAtomicClaimLocked(&n1, p1.seq, false, false));
        assert(!sd.shengAtomicClaimHeadLocked(&n1));
        assert(snapLinks() == beforeCycle && !ss.activeRequest);
        Display::link(Display::nextCell(&n2), nullptr);
        assert(sd.shengValidateQueueLocked().valid);
        sd.clear_up_swap_queue_gated();
        sEmpty();

        // Adopted head self-cycle (node.next == node) AND exact-64-node cycle (node63.next == node0) MUST be rejected!
        auto selfCyc = sFrame(8, 152);
        sd.insert(&selfCyc, false);
        Display::link(Display::nextCell(&selfCyc), &selfCyc);
        assert(!sd.shengAtomicClaimHeadLocked(&selfCyc));
        assert(!sd.current && !ss.activeRequest && sd.head == &selfCyc);
        Display::link(Display::nextCell(&selfCyc), nullptr);
        sd.clear_up_swap_queue_gated();
        sEmpty();
        {
            std::vector<OriginalLegacySwapRequest> cyc64(64);
            for (unsigned i = 0; i < 64; ++i) { cyc64[i] = sFrame(8, 160 + i); sSubmit(cyc64[i], false); }
            Display::ValidatedPlan pCyc0{};
            assert(sd.mlCopyValidatedPlan(&cyc64[0], &pCyc0));
            // Close a cycle at the exact walk limit (node 63 -> node 0) with valid prev on node 0..63!
            Display::link(Display::nextCell(&cyc64[63]), &cyc64[0]);
            const auto qCyc = sd.shengValidateQueueLocked();
            assert(!qCyc.valid && !qCyc.truncated);
            assert(!sd.shengAtomicClaimLocked(&cyc64[0], pCyc0.seq, false, false));
            assert(!sd.shengAtomicClaimHeadLocked(&cyc64[0]));
            assert(!sd.current && !ss.activeRequest && sd.head == &cyc64[0]);
            Display::link(Display::nextCell(&cyc64[63]), nullptr);
            sd.clear_up_swap_queue_gated();
            sEmpty();
        }

        // Non-desktop target (solid background update) behind a pure cursor MUST NOT be promoted!
        auto pureC = sFrame(8, 153);
        auto bgOnly = makeMlReq(none, sRect, sRect, 0x8000000fu, 15u, 0xff112233u, 1024, 768);
        sSubmit(bgOnly, false);
        sSubmit(pureC, true);
        Display::ValidatedPlan pBg{};
        assert(sd.mlCopyValidatedPlan(&bgOnly, &pBg));
        assert(!sd.shengAtomicClaimLocked(&bgOnly, pBg.seq, false, true, false, 1024, 768));
        assert(!sd.shengAtomicClaimLocked(&bgOnly, pBg.seq, false, false, false, 1024, 768));
        assert(!sd.current && !ss.activeRequest);
        sd.clear_up_swap_queue_gated();
        sEmpty();
        std::puts("PASS sched 6: TAILQ corruption (tail, exact-seq prev, 2-node/self-cycle, non-desktop reject) 0 mutations");
    }

    // 7. 4-drain per outer kick cap + continuation timer + retireDepth reentry guard +
    //    SnapshotPin strict blocking (0 shown ts in both legacy-swap-time=1 and =0) + SwapInfo ring headroom.
    {
        // Build 8 pure-position cursors: c7 (head) + c6..c0 (7 older superseded targets).
        std::vector<OriginalLegacySwapRequest> burst(8);
        for (unsigned i = 0; i < 8; ++i) {
            burst[i] = sFrame(8, 200 + i);
            sSubmit(burst[i], true);
        }
        const auto preThrot = schedSnap()[sheng_sched::DrainThrottled];
        const auto preReent = schedSnap()[sheng_sched::ReentryDeferred];
        const auto preDrained = schedSnap()[sheng_sched::CursorDrained];
        const auto prePres = gB.presentCalls;
        // Put a non-zero family swap_info_time to verify unshownRetire forces word0 == 0 even with legacy-swap-time=0!
        const uint64_t fakeFamilyTs = 0x123456789ull;
        std::memcpy(reinterpret_cast<unsigned char *>(&sd) + kLegacySwapInfoTime, &fakeFamilyTs, sizeof(fakeFamilyTs));
        sd.hostLegacySwapTime = true;
        sd.kickSwapQueue();
        assert(sd.current == &burst[7] && ss.pendingSupersedeCount == 7);
        bool reentered = false;
        sd.duringCompletion = [&] {
            if (!reentered) {
                reentered = true;
                sd.kickSwapQueue();
            }
        };
        const size_t w0Start = sd.swapInfoWords0.size();
        sTick(); // latches burst[7] (shown -> word0 != 0) -> marks 7 superseded -> drains AT MOST 4 (all word0 == 0)!
        sd.duringCompletion = nullptr;
        assert(sd.swapInfoWords0.size() == w0Start + 5);
        assert(sd.swapInfoWords0[w0Start] != 0); // burst[7] really shown
        for (size_t i = w0Start + 1; i < w0Start + 5; ++i) assert(sd.swapInfoWords0[i] == 0); // 4 unshown drains
        assert(schedSnap()[sheng_sched::ReentryDeferred] >= preReent + 1);
        assert(schedSnap()[sheng_sched::DrainThrottled] == preThrot + 1);
        assert(schedSnap()[sheng_sched::CursorDrained] == preDrained + 4);
        assert(ss.drainContinuationArmed && sd.latchTimer->armed);
        assert(gB.presentCalls == prePres + 1);
        // Hold SnapshotPin across continuation AND across an explicit kickSwapQueue()!
        // Superseded head MUST stay blocked (never enter normal submit or failure retire!).
        const auto prePinDef = schedSnap()[sheng_sched::DrainPinDeferred];
        assert(sd.snapshotPin.begin(sd.shownSlot, &sA));
        gB.presentForceFail = true;
        sd.latchTick();
        sd.kickSwapQueue();
        gB.presentForceFail = false;
        assert(ss.pinDeferredDrain && schedSnap()[sheng_sched::DrainPinDeferred] >= prePinDef + 1);
        assert(schedSnap()[sheng_sched::CursorDrained] == preDrained + 4);
        assert(sd.swapInfoWords0.size() == w0Start + 5); // ZERO premature retirements while pinned!
        // Switch to legacy-swap-time=0 and release SnapshotPin -> remaining 3 drain with word0 == 0!
        sd.hostLegacySwapTime = false;
        sd.finishSnapshot();
        sEmpty();
        sd.hostLegacySwapTime = true;
        assert(schedSnap()[sheng_sched::CursorDrained] == preDrained + 7);
        assert(sd.swapInfoWords0.size() == w0Start + 8);
        for (size_t i = w0Start + 5; i < w0Start + 8; ++i) assert(sd.swapInfoWords0[i] == 0);
        assert(gB.presentCalls == prePres + 1);

        // Held SwapInfo ring headroom: with held=1 and 4 of 5 slots already occupied,
        // superseded drain throttles instead of evicting the oldest held shown SwapInfo record!
        const uint16_t heldOne = 1, heldZero = 0;
        std::memcpy(reinterpret_cast<unsigned char *>(&sd) + kLegacySwapInfoHeld, &heldOne, sizeof(heldOne));
        sd.swapInfoRead = 0; sd.swapInfoWrite = 4; // freeSlots = 5 - 4 = 1 <= 1
        auto hc0 = sFrame(8, 220), hc1 = sFrame(8, 221);
        sSubmit(hc0, true); sSubmit(hc1, true);
        sd.kickSwapQueue();
        assert(sd.current == &hc1 && ss.pendingSupersedeCount == 1);
        const auto preHeldThrot = schedSnap()[sheng_sched::DrainThrottled];
        sTick(); // latches hc1 (uses slot 4 -> write=5, read=0 -> free=0 -> throttles hc0 drain!)
        assert(schedSnap()[sheng_sched::DrainThrottled] >= preHeldThrot + 1);
        assert(sd.head == &hc0); // hc0 NOT drained while held ring full
        // Unhold and drain hc0 cleanly!
        std::memcpy(reinterpret_cast<unsigned char *>(&sd) + kLegacySwapInfoHeld, &heldZero, sizeof(heldZero));
        sd.swapInfoRead = sd.swapInfoWrite = 0;
        sd.latchTick();
        sEmpty();
        std::puts("PASS sched 7: 4-drain cap, retireDepth guard, SnapshotPin block (both swap-time modes), SwapInfo headroom");
    }

    // 8. 65- and 66-entry queues (both tail and priority insertion) drain to completion WITHOUT cancellation
    //    (BLOCKING 1 & MAJOR 2 regression)!
    {
        for (bool usePriority : {false, true}) {
            const auto preDeg = schedSnap()[sheng_sched::PlanCapacityDegraded];
            const unsigned N = usePriority ? 66u : 65u;
            std::vector<OriginalLegacySwapRequest> qN(N);
            for (unsigned i = 0; i < N; ++i) {
                qN[i] = sFrame(8, 300 + i);
                sSubmit(qN[i], usePriority);
            }
            assert(ss.planCapacityDegraded);
            assert(schedSnap()[sheng_sched::PlanCapacityDegraded] >= preDeg + 1);
            // Verify queue drains ALL N requests to completion without stalling or canceling!
            const size_t compBefore = sd.completed.size();
            unsigned steps = 0;
            while ((sd.head || sd.latchRequest || ss.drainContinuationArmed) && steps < N + 10) {
                if (!sd.transferred && sd.head) sd.kickSwapQueue();
                if (sd.latchRequest || ss.drainContinuationArmed) sTick();
                ++steps;
            }
            sEmpty();
            assert(!ss.planCapacityDegraded);
            assert(sd.completed.size() == compBefore + N);
        }
        std::puts("PASS sched 8: 65-tail and 66-priority queues degrade safely and drain 100% to completion");
    }

    // 8b. Additional Review A regressions:
    //   - Late priority cursor shortens 12 ms IRQ watchdog WITHOUT manual fenceTick (MAJOR 4) + 300 us slack returns 0 (Minor 1)
    //   - Protected grant mappingSerial / recoveryEpoch mismatch invalidates & recaptures fence (MAJOR 5)
    //   - 20-cursor burst supersedes ALL 19 stale moves so C0 never displays after C19 (MAJOR 11)
    //   - Fenced same-coord return move(A)->move(B)->move(A) still supersedes B after fence completes (MAJOR 12)
    //   - Hide->show(A)->move(A) and image(B)->image(A)->move(A): show/image itself is NEVER superseded (MAJOR 13)
    //   - Cancellation immediately after successful claim does NOT resurrect canceled latch (MAJOR 10)
    //   - dpu-sched=0 rollback equivalence: 32-slot cap, legacy blank(true), non-checked submit (MAJOR 14)
    {
        // (a) Late priority cursor arrival shortens 12 ms IRQ watchdog immediately inside kickSwapQueue()!
        auto dWatch = sFrame(1, 0, &sBack), cLateW = sFrame(8, 500);
        ++target[0];
        sSubmit(dWatch, false);
        sd.kickSwapQueue();
        assert(sd.fenceFor == &dWatch && sd.fenceWatchArmed && sd.fenceTimer->lastTimeoutUs == 12000u);
        gNowUs += 100;
        sSubmit(cLateW, true);
        sd.kickSwapQueue(); // transferred==true -> MUST shorten 12 ms watchdog to <= 1900 us!
        assert(sd.fenceTimer->lastTimeoutUs <= 3950u);
        done[0] = target[0];
        sd.fenceTick(true);
        sTick(); sEmpty();

        // (a2) 300 us remaining to vblank edge (< 500 us margin) returns 0 protection budget!
        sd.vsyncPllAnchor = mach_absolute_time() - (sd.vsyncInterval - 300ULL * 24ULL);
        assert(sd.shengComputeProtectBudgetAbs() == 0);
        sd.vsyncPllAnchor = mach_absolute_time();

        // (b) Protected grant mappingSerial / recoveryEpoch change invalidates stale fence & recaptures new target!
        auto dEpoch = sFrame(1, 0, &sFront), cEp = sFrame(8, 501);
        ++target[0];
        const uint32_t oldTarget = target[0];
        sSubmit(dEpoch, false);
        sd.kickSwapQueue();
        assert(sd.fenceFor == &dEpoch && ss.desktopGrant.active && ss.desktopGrant.slots[0] >= 0);
        const uint64_t oldSerial = ss.desktopGrant.mappingSerials[0];
        assert(sd.e1SurfTarget[0] == oldTarget);
        sSubmit(cEp, true);
        ++target[0]; // new GPU work on replacement mapping!
        const uint32_t newTarget = target[0];
        ++ss.mappingSerial[ss.desktopGrant.slots[0]]; // simulate surface remap!
        bool exp = false;
        assert(!sd.shengKeepProtectedDesktopWait(&exp));
        assert(!exp);
        sd.fenceTick(false); // MUST invalidate stale grant and recapture newTarget with new mappingSerial!
        assert(sd.fenceFor == &dEpoch && ss.desktopGrant.active);
        assert(ss.desktopGrant.mappingSerials[0] == oldSerial + 1u);
        assert(sd.e1SurfTarget[0] == newTarget);
        // Completing ONLY the old target MUST NOT prematurely authorize scanout of the remapped surface!
        done[0] = oldTarget;
        sd.fenceTick(true);
        assert(!sd.current && sd.fenceFor == &dEpoch);
        // Completing the new target submits dEpoch cleanly!
        done[0] = newTarget;
        sd.fenceTick(true);
        assert(sd.current == &dEpoch);
        sTick(); sEmpty();

        // (c) 20-cursor burst (C19 head .. C0 oldest): ALL 19 stale moves superseded; cursor stays at C19!
        std::vector<OriginalLegacySwapRequest> burst20(20);
        for (unsigned i = 0; i < 20; ++i) {
            burst20[i] = sFrame(8, 600 + i);
            sSubmit(burst20[i], true);
        }
        const auto preSup20 = schedSnap()[sheng_sched::CursorSuperseded];
        const auto prePres20 = gB.presentCalls;
        sd.kickSwapQueue();
        assert(sd.current == &burst20[19] && ss.pendingSupersedeCount == 19);
        sTick();
        for (unsigned k = 0; k < 10 && ss.drainContinuationArmed; ++k) sd.latchTick();
        sEmpty();
        assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup20 + 19);
        assert(gB.presentCalls == prePres20 + 1); // ONLY C19 hit hardware; C0 NEVER jumped back!
        assert(ss.curLayerState[3].geom.dx == 619);

        // (d) Fenced same-coord return: move(700) -> move(710) -> move(700 with GPU wait) supersedes 710!
        auto m700a = sFrame(8, 700);
        sSubmit(m700a, true); sd.kickSwapQueue(); sTick(); sEmpty();
        auto m710 = sFrame(8, 710), m700b = sFrame(8, 700);
        sSubmit(m710, true);
        ++target[1]; // cursor sCurA (0xc2100000) maps to ring 1!
        sSubmit(m700b, true);
        sd.kickSwapQueue();
        assert(sd.fenceFor == &m700b); // waited on GPU fence
        gNowUs += 300;
        done[1] = target[1];
        const auto preSupFenced = schedSnap()[sheng_sched::CursorSuperseded];
        sd.fenceTick(true); // producer ready now -> commits m700b and captures m710!
        assert(sd.current == &m700b && ss.pendingSupersedeCount == 1);
        sTick(); sEmpty();
        assert(schedSnap()[sheng_sched::CursorSuperseded] == preSupFenced + 1);
        assert(ss.curLayerState[3].geom.dx == 700);

        // (e) Show/image transition barrier: hide -> show(A) -> move(A) MUST NOT supersede show(A)!
        auto sHide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
        auto sShowA = sFrame(8, 720);
        auto sMoveA = sFrame(8, 725);
        const auto preSupShow = schedSnap()[sheng_sched::CursorSuperseded];
        sSubmit(sHide, false);
        sSubmit(sShowA, true);
        sSubmit(sMoveA, true); // queue: [sMoveA, sShowA, sHide]
        Display::ValidatedPlan pShowA{}, pMoveA{};
        assert(sd.mlCopyValidatedPlan(&sShowA, &pShowA) && sd.mlCopyValidatedPlan(&sMoveA, &pMoveA));
        assert(!pShowA.cursorPositionCandidate && pShowA.cursorRunGen == 0); // show(A) is non-supersedable barrier!
        assert(pMoveA.cursorPositionCandidate && pMoveA.cursorRunGen != 0);
        sd.kickSwapQueue();
        assert(sd.current == &sMoveA && ss.pendingSupersedeCount == 0); // MUST NOT capture sShowA!
        sTick(); assert(schedSnap()[sheng_sched::CursorSuperseded] == preSupShow);
        sTick(); sTick(); sEmpty();
        // sHide ran last above; restore active cursor on screen for subsequent tests.
        auto sReShow = sFrame(8, 726);
        sSubmit(sReShow, false); sd.kickSwapQueue(); sTick(); sEmpty();
        assert(ss.curLayerState[3].active && ss.valCursorActive);

        // (f) Cancel immediately after successful claim (inside afterPresent) MUST NOT resurrect latchRequest!
        auto dCanc = sFrame(1, 0, &sBack);
        sSubmit(dCanc, false);
        afterPresent = [&] { sd.clear_up_swap_queue_gated(); };
        sd.kickSwapQueue();
        afterPresent = nullptr;
        assert(!sd.latchRequest && !ss.claimedInFlight && !ss.pendingSupersedeCount);
        assert(sd.unconfirmedSlotMask != 0u); // hardware slots remain protected!
        gB.ctlFlushReg = 0; (void)mockPollLatched(nullptr, nullptr);
        sd.unconfirmedSlotMask = 0u;
        sEmpty();

        // (g) Authorized sleep-transition presentation succeeds when MMIO stays ready, fails closed when not (MAJOR 6).
        {
            auto dSleep = sFrame(1, 0, &sFront);
            sSubmit(dSleep, false);
            sd.sleeping = true;
            gHostStandbyMmioReady = true;
            Display::ValidatedPlan pSlp{};
            assert(sd.mlCopyValidatedPlan(&dSleep, &pSlp));
            Display::ShengClaimContext slpDenied = {&sd, &dSleep, pSlp.seq, ss.cancelGen, 1024, 768, 0, true, false, false, false};
            assert(!sd.shengPreMmioClaimOwnerImpl(slpDenied)); // unauthorized sleep swap MUST be refused
            gHostStandbyMmioReady = false;
            Display::ShengClaimContext slpNoMmio = {&sd, &dSleep, pSlp.seq, ss.cancelGen, 1024, 768, 0, true, false, true, false};
            assert(!sd.shengPreMmioClaimOwnerImpl(slpNoMmio)); // MMIO-gated sleep swap MUST be refused
            gHostStandbyMmioReady = true;
            Display::ShengClaimContext slpOk = {&sd, &dSleep, pSlp.seq, ss.cancelGen, 1024, 768, 0, true, false, true, false};
            assert(sd.shengPreMmioClaimOwnerImpl(slpOk) && slpOk.claimed && sd.current == &dSleep);
            ss.claimedInFlight = false; ss.claimedRequest = nullptr; ss.claimedSlotMask = 0;
            sd.latchRequest = &dSleep; sd.transferred = true;
            sd.sleeping = false;
            sd.clear_up_swap_queue_gated();
            sd.unconfirmedSlotMask = 0;
            sEmpty();
        }

        // (h) dpu-sched=0 rollback equivalence: 32-slot cap, 64-hop mlIsQueuedSwap, non-boot mlRemoveValidated
        //     + subsequent unrelated validation preserving incremental valLayerState, legacy blank(true), non-checked submit.
        ss.schedEnabled = false;
        const unsigned preCheckedCalls = checkedPresentCalls;
        auto dOff = sFrame(1, 0, &sFront);
        sSubmit(dOff, false);
        sd.kickSwapQueue();
        assert(checkedPresentCalls == preCheckedCalls); // did NOT use checked present when dpu-sched=0!
        sTick(); sEmpty();
        assert(sd.mlPlanCap() == 32u);
        {
            auto m = sFrame(8, 123);
            sSubmit(m, false);
            assert(ss.valLayerState[3].geom.dx == 123);
            sd.removeValidated(&m);
            assert(ss.valLayerState[3].geom.dx == 123); // with the scheduler off, non-boot removal preserves valLayerState
            // Subsequent unrelated Layer-0 desktop validation MUST ALSO preserve cursor dx=123 (incremental update)!
            auto dUnrel = sFrame(1, 0, &sBack);
            sSubmit(dUnrel, false);
            assert(ss.valLayerState[3].geom.dx == 123);
            sd.clear_up_swap_queue_gated();
            std::vector<OriginalLegacySwapRequest> mvs(33);
            for (unsigned i = 0; i < 32; ++i) { mvs[i] = sFrame(8, 123 + i); sSubmit(mvs[i], true); }
            mvs[32] = sFrame(8, 190);
            sd.insert(&mvs[32], true);
            assert(sd.mlIsValidated(&mvs[0]) && sd.mlIsQueuedSwap(&mvs[0]));
            gNowUs += 22000;
            sd.mlPruneStaleValidated();
            assert(sd.mlIsValidated(&mvs[0])); // 64-hop mlIsQueuedSwap protects 33rd queued plan
            sd.clear_up_swap_queue_gated();
            sEmpty();
        }
        ss.schedEnabled = true;

        // (i) Head UBWC companion slot swap AND recovery-epoch-only change during active head fence wait!
        {
            auto dw = sFrame(1, 0, &sBack);
            ++target[0];
            sSubmit(dw, false);
            sd.kickSwapQueue();
            assert(sd.fenceFor == &dw && ss.desktopGrant.active);
            const int oldSlot = ss.desktopGrant.slots[0];
            done[0] = target[0]++; // old target satisfied, NEW GPU work (target[0]) in flight on companion!
            gB.ubwcAnchor = sB.basePa; gB.ubwcComp = &sUbwcComp;
            gB.ubwcTotal = uint32_t(sUbwcComp.len); gB.ubwcOff = 65536; gB.ubwcPitch = 4096; gB.ubwcFlag = 256;
            sd.fenceTick(false);
            assert(!sd.latchRequest && sd.fenceFor == &dw && ss.desktopGrant.slots[0] != oldSlot);
            assert(sd.e1SurfTarget[0] == target[0]); // recaptured NEW target, did NOT present early!
            // Now keep slot & mappingSerial identical, but advance GPU recovery epoch ONLY!
            const int keepSlot = ss.desktopGrant.slots[0];
            const uint64_t keepSerial = ss.desktopGrant.mappingSerials[0];
            done[0] = target[0]++;
            ++epoch;
            sd.fenceTick(false);
            assert(!sd.latchRequest && sd.fenceFor == &dw && ss.desktopGrant.slots[0] == keepSlot &&
                   ss.desktopGrant.mappingSerials[0] == keepSerial);
            assert(sd.e1SurfEpoch == epoch && sd.e1SurfTarget[0] == target[0]); // recaptured on epoch-only change!
            done[0] = target[0];
            sd.fenceTick(true);
            assert(sd.latchRequest == &dw);
            sTick(); sEmpty();
            gB.ubwcAnchor = 0; gB.ubwcComp = nullptr;
        }

        // (j) Reentrant cancel during ops->reserveScanout(nullptr, 0) after Submitted MUST NOT resurrect latchRequest!
        {
            auto dLate = sFrame(1, 0, &sBack);
            sSubmit(dLate, false);
            const uint64_t cg = ss.cancelGen;
            auto saveReserve = v2Ops.reserveScanout;
            static Display *gCancelVictim = nullptr;
            static unsigned gReserveCancelCalls = 0;
            gCancelVictim = &sd;
            gReserveCancelCalls = 0;
            v2Ops.reserveScanout = [](void *ctx, const native_dpu::SurfaceKey *keys, uint32_t n) {
                mockReserveScanout(ctx, keys, n);
                if (!keys && !n && gCancelVictim && gCancelVictim->current && !gCancelVictim->latchRequest) {
                    ++gReserveCancelCalls;
                    gCancelVictim->clear_up_swap_queue_gated();
                }
            };
            sd.kickSwapQueue();
            v2Ops.reserveScanout = saveReserve;
            assert(gReserveCancelCalls == 1 && ss.cancelGen != cg);
            assert(!sd.latchRequest && !sd.current && !sd.head && sd.pendingSlot == -1 && !ss.pendingCommitSeq);
            assert(sd.unconfirmedSlotMask != 0u);
            gB.ctlFlushReg = 0; (void)mockPollLatched(nullptr, nullptr);
            sd.unconfirmedSlotMask = 0u;
            sEmpty();
        }

        // (k) Queue >64 overflow during active cursor latch (BOTH tail insertion AND priority insertions pushing
        //     captured oldest cursor past position 64!) MUST still mark & drain superseded cursor without backward jump!
        {
            std::vector<OriginalLegacySwapRequest> m(66);
            for (unsigned j = 0; j < 2; ++j) { m[j] = sFrame(8, 70 + j); sSubmit(m[j], true); }
            sd.kickSwapQueue();
            assert(sd.current == &m[1] && ss.pendingSupersedeCount == 1);
            // Push 64 priority moves AHEAD of m[0], shoving m[0] to position 65 (> walk cap)!
            for (unsigned j = 2; j < 66; ++j) { m[j] = sFrame(8, 200 + j); sSubmit(m[j], true); }
            const auto preC = schedSnap()[sheng_sched::CursorSuperseded];
            sTick(); // m[1] latches -> m[0] is at pos 65 -> MUST STILL be marked cursorSuperseded=true!
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preC + 1);
            Display::ValidatedPlan pM0{};
            assert(sd.mlCopyValidatedPlan(&m[0], &pM0) && pM0.cursorSuperseded);
            sd.clear_up_swap_queue_gated();
            gB.ctlFlushReg = 0; (void)mockPollLatched(nullptr, nullptr);
            sd.unconfirmedSlotMask = 0u;
            sEmpty();
        }

        // (l) Hide -> canceledShow -> cancel -> realShow (plus same-request revalidation of show(A)!) -> move1 -> move2:
        //     valCursorActive resets on cancel, and revalidated show(A) stays a non-supersedable barrier!
        {
            auto hide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto canceledShow = sFrame(8, 100), realShow = sFrame(8, 101), move1 = sFrame(8, 102), move2 = sFrame(8, 103);
            sSubmit(hide, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[3].active && !ss.valCursorActive);
            sSubmit(canceledShow, false);
            assert(ss.valCursorActive);
            sd.clear_up_swap_queue_gated();
            assert(!ss.curLayerState[3].active && !ss.valCursorActive); // MUST reset on cancel!
            // Validate realShow TWICE at the same request address (revalidation MUST NOT erase show barrier)!
            assert(sd.validateSwapMultiLayer(&realShow));
            assert(sd.validateSwapMultiLayer(&realShow));
            sd.insert(&realShow, true);
            sSubmit(move1, true); sSubmit(move2, true);
            Display::ValidatedPlan pS{};
            assert(sd.mlCopyValidatedPlan(&realShow, &pS));
            assert(!pS.cursorPositionCandidate && pS.cursorRunGen == 0); // realShow is STILL non-supersedable barrier!
            const auto preShowSup = schedSnap()[sheng_sched::CursorSuperseded];
            sd.kickSwapQueue();
            // hidden-cursor show barrier realShow promotes ahead of [move2, move1] in chronological order!
            assert(sd.current == &realShow && ss.pendingSupersedeCount == 0);
            sTick();
            assert(ss.curLayerState[3].active);
            // Now move2 runs and supersedes only move1; realShow was never superseded.
            assert(sd.current == &move2 && ss.pendingSupersedeCount == 1);
            sTick(); sEmpty();
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preShowSup + 1);
        }

        // (m) Failed superseded claim (corrupted head prev on superseded cursor) fails closed via continuation timer,
        //     never spinning synchronously via rekick!
        {
            auto f0 = sFrame(8, 800), f1 = sFrame(8, 801);
            sSubmit(f0, true); sSubmit(f1, true);
            sd.kickSwapQueue();
            assert(sd.current == &f1 && ss.pendingSupersedeCount == 1);
            // Make f0 fail claim by marking f0 superseded first via latch while holding SnapshotPin, then corrupt prev!
            assert(sd.snapshotPin.begin(sd.shownSlot, &sA));
            sTick(); // marks f0 superseded, blocked by SnapshotPin
            assert(sd.head == &f0);
            Display::ValidatedPlan pF0{};
            assert(sd.mlCopyValidatedPlan(&f0, &pF0) && pF0.cursorSuperseded);
            const void *savedF0Prev = Display::at(Display::prevCell(&f0));
            Display::link(Display::prevCell(&f0), &sd.tail); // corrupt prev so claim fails!
            const auto preFailThrot = schedSnap()[sheng_sched::DrainThrottled];
            sd.finishSnapshot(); // MUST terminate cleanly (no infinite rekick spin!) and arm continuation!
            assert(sd.head == &f0 && ss.drainContinuationArmed &&
                   schedSnap()[sheng_sched::DrainThrottled] >= preFailThrot + 1);
            Display::link(Display::prevCell(&f0), savedF0Prev);
            sd.latchTick(); // repaired -> drains cleanly as unshown!
            sEmpty();
        }
        std::puts("PASS sched 8b: watchdog cap, epoch/serial/companion guard, 20-burst, fenced same-coord, show+cancel barrier, post-claim+reserve cancel, overflow-latch, dpu-sched=0");
    }

    // 9. Sustained 10-second closed-loop stress: 60 Hz UBWC desktop (600 frames, 600-1200 us GPU waits)
    //    + 120 Hz priority cursor moves (1,200 moves) at 120 Hz panel refresh (1,200 vblanks).
    {
        gB.ubwcAnchor = sB.basePa; gB.ubwcComp = &sUbwcComp;
        gB.ubwcTotal = uint32_t(sUbwcComp.len); gB.ubwcOff = 65536; gB.ubwcPitch = 4096; gB.ubwcFlag = 256;
        const auto pre = schedSnap();
        const auto preComp = sd.completed.size();
        const unsigned kVblanks = 1200; // 10 seconds @ 120 Hz
        std::vector<OriginalLegacySwapRequest> deskPool(600);
        std::vector<OriginalLegacySwapRequest> curPool(1200);
        unsigned dIssued = 0, cIssued = 0, maxLiveQ = 0;
        uint64_t maxDeskLatencyUs = 0;
        std::array<uint64_t, 600> deskSubmitUs{};

        for (unsigned v = 0; v < kVblanks; ++v) {
            // Every vblank (120 Hz): priority cursor arrives!
            curPool[cIssued] = sFrame(8, 100 + (cIssued % 600));
            sSubmit(curPool[cIssued], true);
            ++cIssued;
            // Every other vblank (60 Hz): UBWC desktop frame arrives with 900 us GPU render time!
            if ((v & 1u) == 0u) {
                deskPool[dIssued] = sFrame(1, 0, (dIssued & 1u) ? &sFront : &sBack);
                deskSubmitUs[dIssued] = gNowUs;
                ++target[0];
                sSubmit(deskPool[dIssued], false);
                ++dIssued;
            }
            const auto qSnap = sd.shengValidateQueueLocked();
            if (qSnap.count > maxLiveQ) maxLiveQ = qSnap.count;
            sd.kickSwapQueue();
            // Advance 900 us: GPU completes desktop fence and IRQ wakes display!
            gNowUs += 900;
            done[0] = target[0];
            if (sd.fenceFor) sd.fenceTick(true);
            // Advance remainder of 8333 us vblank and latch!
            sTick(7433);
            if (ss.drainContinuationArmed && !sd.latchRequest) sd.latchTick();
        }
        // Drain any tail frames after the 10 s window stops submitting.
        for (unsigned tail = 0; tail < 20 && (sd.head || sd.latchRequest || sd.fenceFor || ss.drainContinuationArmed); ++tail) {
            if (sd.fenceFor) { done[0] = target[0]; sd.fenceTick(true); }
            if (sd.latchRequest || ss.drainContinuationArmed) sTick(8333);
            if (!sd.transferred && sd.head) sd.kickSwapQueue();
        }
        sEmpty();
        gB.ubwcAnchor = 0; gB.ubwcComp = nullptr;
        assert(sd.completed.size() == preComp + 1800);
        // Measure max validate-to-latch latency across all 600 desktop frames (from sd.times/completed).
        for (size_t i = preComp; i < sd.completed.size(); ++i) {
            for (unsigned j = 0; j < 600; ++j) {
                if (sd.completed[i] == &deskPool[j]) {
                    const uint64_t latUs = (sd.times[i] / 24ULL) - deskSubmitUs[j];
                    if (latUs > maxDeskLatencyUs) maxDeskLatencyUs = latUs;
                    break;
                }
            }
        }
        const auto post = schedSnap();
        const uint64_t promoted = post[sheng_sched::DesktopPromoted] - pre[sheng_sched::DesktopPromoted];
        const uint64_t drained = post[sheng_sched::CursorDrained] - pre[sheng_sched::CursorDrained];
        assert(promoted >= 500);
        assert(drained >= 400);
        assert(maxLiveQ <= 4);
        assert(maxDeskLatencyUs <= 25000); // < 25 ms instead of seconds with strict head order
        std::printf("PASS sched 9 (10s 60Hz UBWC desktop + 120Hz cursor): 600/600 desktops 1200/1200 cursors promoted=%llu drained=%llu max_live_q=%u max_desk_lat=%lluus\n",
                    (unsigned long long)promoted, (unsigned long long)drained,
                    maxLiveQ, (unsigned long long)maxDeskLatencyUs);
    }

    // 11. cross-cursorRunGen LIFO supersede + untimed mixed 0x9 grant & cursor-order-guarded promotion.
    {
        // Prime active cursor A at x=490.
        auto primeA = sFrame(8, 490, nullptr, &sCursorA);
        sSubmit(primeA, true);
        sd.kickSwapQueue();
        sTick(); sEmpty();
        assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 490);
        assert(ss.slots[ss.shownSlots[3]].surface == &sCursorA);

        // 11a. Exact window-edge LIFO bug: [C2(B, x=515, seq=N+2), S(B, x=502, seq=N+1), C1(A, x=500, seq=N)].
        // Latching C2 MUST supersede BOTH S and C1 unshown (zero backward jump, zero old-icon flash).
        {
            const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
            const auto preDrained = schedSnap()[sheng_sched::CursorDrained];
            auto c1 = sFrame(8, 500, nullptr, &sCursorA);
            auto sImg = sFrame(8, 502, nullptr, &sCursorB);
            auto c2 = sFrame(8, 515, nullptr, &sCursorB);
            sSubmit(c1, true);
            sSubmit(sImg, true);
            sSubmit(c2, true); // TAILQ: [c2, sImg, c1]
            sd.kickSwapQueue();
            assert(sd.current == &c2 && ss.pendingSupersedeCount == 2);
            sTick(); sEmpty();
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup + 2);
            assert(schedSnap()[sheng_sched::CursorDrained] == preDrained + 2);
            assert(ss.curLayerState[3].geom.dx == 515);
            assert(ss.slots[ss.shownSlots[3]].surface == &sCursorB);
        }

        // 11b. Image-change S at head: [S(A, x=525), C1(B, x=520)] supersedes C1 unshown!
        {
            const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
            auto c1 = sFrame(8, 520, nullptr, &sCursorB);
            auto sImg = sFrame(8, 525, nullptr, &sCursorA);
            sSubmit(c1, true);
            sSubmit(sImg, true); // TAILQ: [sImg, c1]
            sd.kickSwapQueue();
            assert(sd.current == &sImg && ss.pendingSupersedeCount == 1);
            sTick(); sEmpty();
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup + 1);
            assert(ss.curLayerState[3].geom.dx == 525);
            assert(ss.slots[ss.shownSlots[3]].surface == &sCursorA);
        }

        // 11c. Strict non-supersede invariants: hide, timed cursor, mixed 0x9 barrier, and newer seq behind head.
        {
            // (i) Hide (!active) behind active cursor is NEVER superseded.
            const auto preSup1 = schedSnap()[sheng_sched::CursorSuperseded];
            auto hHide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto hCur = sFrame(8, 530, nullptr, &sCursorA);
            sSubmit(hCur, true);
            sSubmit(hHide, false); // TAILQ: [hCur, hHide]
            sd.kickSwapQueue();
            assert(sd.current == &hCur && ss.pendingSupersedeCount == 0);
            sTick();
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup1);
            assert(sd.current == &hHide);
            sTick(); sEmpty();
            // Restore active cursor A.
            auto rShow = sFrame(8, 532, nullptr, &sCursorA);
            sSubmit(rShow, false); sd.kickSwapQueue(); sTick(); sEmpty();

            // (ii) Timed cursor (requested != 0) is NEVER superseded and stops capture behind it.
            const auto preSup2 = schedSnap()[sheng_sched::CursorSuperseded];
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t futureDue = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
            auto tOld = sFrame(8, 534, nullptr, &sCursorA);
            auto tTimed = sFrame(8, 536, nullptr, &sCursorB);
            std::memcpy(tTimed.raw + kRequestSwapInfoA, &futureDue, sizeof(futureDue));
            auto tNew = sFrame(8, 538, nullptr, &sCursorB);
            sSubmit(tOld, false);
            sSubmit(tTimed, true);
            sSubmit(tNew, true); // TAILQ: [tNew, tTimed, tOld]
            sd.kickSwapQueue();
            assert(sd.current == &tNew && ss.pendingSupersedeCount == 0);
            sTick(8333);
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup2);
            gNowUs += 34000;
            sd.hwVblankTick();
            assert(sd.current == &tTimed);
            sTick(8333); // tTimed latches at 536; stale tOld(534, seq < tTimed.seq) drains cleanly without regressing 536 -> 534!
            sEmpty();
            assert(ss.curLayerState[3].geom.dx == 536);
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;

            // (iii) Mixed 0x9 (Desktop+Cursor) behind active cursor is NEVER superseded (and stops capture).
            const auto preSup3 = schedSnap()[sheng_sched::CursorSuperseded];
            auto mOld = sFrame(8, 540, nullptr, &sCursorA);
            auto mMix = sFrame(9, 542, &sFront, &sCursorB);
            auto mNew = sFrame(8, 544, nullptr, &sCursorB);
            ss.cursorTurn = true; // let mNew run first at head
            sSubmit(mOld, false);
            sSubmit(mMix, true);
            sSubmit(mNew, true); // TAILQ: [mNew, mMix, mOld]
            sd.kickSwapQueue();
            // older mixed 0x9 (mMix) promotes ahead of newer mNew even on cursorTurn==true, and is NEVER superseded.
            assert(sd.current == &mMix && ss.pendingSupersedeCount == 0);
            sTick(); // mMix latches (x=542); stale mOld(540, seq < mMix.seq) is marked stale and drained safely!
            assert(ss.curLayerState[3].geom.dx == 542);
            assert(sd.current == &mNew && ss.pendingSupersedeCount == 0);
            sTick(); sEmpty();
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup3 + 1u); // only stale mOld drained; mMix NEVER superseded!
            assert(ss.curLayerState[3].geom.dx == 544); // strict 542 -> 544, never regressed to 540!

            // (iv) Newer seq behind older head is NEVER superseded (p->seq >= headPlan.seq).
            const auto preSup4 = schedSnap()[sheng_sched::CursorSuperseded];
            auto nOld = sFrame(8, 550, nullptr, &sCursorA);
            auto nNew = sFrame(8, 555, nullptr, &sCursorB);
            sSubmit(nOld, false);
            sSubmit(nNew, false); // TAILQ: [nOld(seq=N), nNew(seq=N+1)]
            sd.kickSwapQueue();
            assert(sd.current == &nOld && ss.pendingSupersedeCount == 0);
            sTick();
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup4);
            assert(sd.current == &nNew);
            sTick(); sEmpty();
        }

        // 11d. Untimed mixed 0x9 (Desktop+Cursor) gets 2 ms desktopGrant protection against
        // incoming priority cursor moves (even on the new cursor image B!), finishing in forward order!
        {
            const auto preFence = schedSnap()[sheng_sched::FenceProtected];
            const auto preExp = schedSnap()[sheng_sched::FenceBudgetExpired];
            auto mixW = sFrame(9, 600, &sBack, &sCursorB);
            auto curMove = sFrame(8, 615, nullptr, &sCursorB);
            ++target[0];
            sSubmit(mixW, false);
            sd.kickSwapQueue();
            assert(sd.fenceFor == &mixW && ss.desktopGrant.active && ss.desktopGrant.contentMask == 0x9u);
            // Incoming priority cursor move on image B arrives while mixed 0x9 is waiting on GPU fence.
            sSubmit(curMove, true); // TAILQ: [curMove(seq=N+1), mixW(seq=N)]
            gNowUs += 500;
            sd.fenceTick(false); // within 2 ms budget -> MUST keep waiting!
            assert(sd.fenceFor == &mixW && ss.desktopGrant.active);
            assert(sd.fenceTimer->lastTimeoutUs <= 3550u);
            gNowUs += 400;
            done[0] = target[0];
            sd.fenceTick(true); // GPU ready within 2 ms -> mixW submits FIRST (x=600), zero abandon!
            assert(sd.current == &mixW && !ss.desktopGrant.active);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 600);
            assert(sd.current == &curMove);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 615);
            assert(schedSnap()[sheng_sched::FenceProtected] > preFence);
            assert(schedSnap()[sheng_sched::FenceBudgetExpired] == preExp);
        }

        // 11e. Fairness promotion of untimed mixed 0x9 respects cursor sequence order!
        {
            // Case 1: M(seq=N, x=620) arrived before C(seq=N+1, x=630) -> queue [C(N+1), M(N)].
            // Promoting M restores chronological order (620 -> 630, zero backward jump).
            const auto prePromo = schedSnap()[sheng_sched::DesktopPromoted];
            ss.cursorTurn = false;
            auto mixOld = sFrame(9, 620, &sFront, &sCursorA);
            auto curNew = sFrame(8, 630, nullptr, &sCursorA);
            sSubmit(mixOld, false);
            sSubmit(curNew, true); // TAILQ: [curNew(N+1), mixOld(N)]
            sd.kickSwapQueue();
            assert(sd.current == &mixOld);
            assert(schedSnap()[sheng_sched::DesktopPromoted] == prePromo + 1u);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 620);
            assert(sd.current == &curNew);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 630);

            // Case 2: C_old(seq=N, x=640) at head, M_new(seq=N+1, x=650) behind it -> queue [C_old(N), M_new(N+1)].
            // Promoting M_new would regress cursor 650 -> 640, so M_new MUST NOT be promoted!
            const auto prePromo2 = schedSnap()[sheng_sched::DesktopPromoted];
            ss.cursorTurn = false;
            auto curOld = sFrame(8, 640, nullptr, &sCursorA);
            auto mixNew = sFrame(9, 650, &sBack, &sCursorB);
            sSubmit(curOld, true);
            sSubmit(mixNew, false); // TAILQ: [curOld(N), mixNew(N+1)]
            sd.kickSwapQueue();
            assert(sd.current == &curOld);
            assert(schedSnap()[sheng_sched::DesktopPromoted] == prePromo2);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 640);
            assert(sd.current == &mixNew);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 650);
        }

        // 11f. Bounded progress for [C3(N+2), C1(N), M2(N+1)]: promotes older cursor predecessor C1
        //      on !cursorTurn so C1 and M2 never starve under sustained priority cursor traffic.
        {
            const auto prePromo = schedSnap()[sheng_sched::DesktopPromoted];
            auto c1 = sFrame(8, 660, nullptr, &sCursorA);
            auto m2 = sFrame(9, 662, &sFront, &sCursorB);
            auto c3 = sFrame(8, 670, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(c1, true);
            sSubmit(m2, false);
            sSubmit(c3, true); // TAILQ: [c3(N+2), c1(N), m2(N+1)]
            sd.kickSwapQueue();
            assert(sd.current == &c1); // promoted older cursor predecessor C1 (x=660)
            assert(schedSnap()[sheng_sched::DesktopPromoted] == prePromo + 1u);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 660);
            assert(sd.current == &m2); // predecessor kept !cursorTurn -> M2 (x=662) runs BEFORE C3 (x=670)!
            sTick();
            assert(ss.curLayerState[3].geom.dx == 662);
            assert(sd.current == &c3); // C3 (x=670) runs last -> strict forward 660 -> 662 -> 670!
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 670);
        }

        // 11g. Revalidating a middle captured entry as a hide barrier stops supersede commit at that barrier.
        {
            const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
            auto rOld = sFrame(8, 680, nullptr, &sCursorA);
            auto rMid = sFrame(8, 682, nullptr, &sCursorB);
            auto rNew = sFrame(8, 690, nullptr, &sCursorB);
            sSubmit(rOld, true);
            sSubmit(rMid, true);
            sSubmit(rNew, true); // TAILQ: [rNew, rMid, rOld]
            sd.kickSwapQueue();
            assert(sd.current == &rNew && ss.pendingSupersedeCount == 2);
            // Revalidate rMid as a hide barrier before rNew latches.
            auto rMidHide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            std::memcpy(rMid.raw, rMidHide.raw, kRequestNext);
            assert(sd.validateSwapMultiLayer(&rMid));
            sTick(); // rNew latches; rMid fails identity check -> MUST break and NOT supersede rOld!
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup);
            assert(sd.current == &rMid);
            sTick(); // The hide latches -> rOld is older than it and drains instead of showing the cursor again.
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup + 1u);
            sEmpty();
            assert(!ss.curLayerState[3].active);
            auto rShow = sFrame(8, 692, nullptr, &sCursorB);
            sSubmit(rShow, true); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 692);
        }

        // 11f2. Same [C3(710), C1(700), M2(702)] starting with cursorTurn=true (e.g. right after a desktop promotion):
        //       C1 still promotes in chronological order -> 700 -> 702 -> 710 (zero backward jump)!
        {
            auto c1 = sFrame(8, 700, nullptr, &sCursorA);
            auto m2 = sFrame(9, 702, &sBack, &sCursorB);
            auto c3 = sFrame(8, 710, nullptr, &sCursorB);
            ss.cursorTurn = true;
            sSubmit(c1, true);
            sSubmit(m2, false);
            sSubmit(c3, true); // TAILQ: [c3(N+2), c1(N), m2(N+1)]
            sd.kickSwapQueue();
            assert(sd.current == &c1);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 700);
            assert(sd.current == &m2);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 702);
            assert(sd.current == &c3);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 710);
        }

        // 11h. Show-after-hide barrier S1 behind C3 with inactive hardware cursor (!curLayerState[3].active):
        //      S1 promotes ahead of C3 so [C3, S1, D2] runs S1 -> D2 -> C3 without backward jump or starvation.
        {
            auto h = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            sSubmit(h, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[3].active);
            auto s1 = sFrame(8, 720, nullptr, &sCursorA);
            auto d2 = sFrame(1, 0, &sFront);
            auto c3 = sFrame(8, 730, nullptr, &sCursorA);
            ss.cursorTurn = false;
            sSubmit(s1, true);
            sSubmit(d2, false);
            sSubmit(c3, true); // TAILQ: [c3(N+2), s1(N, epoch=0), d2(N+1)]
            sd.kickSwapQueue();
            assert(sd.current == &s1);
            sTick();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 720);
            assert(sd.current == &d2);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 730);
        }

        // 11i. Fence-blocked promoted predecessor C1 (ring 1) yields immediately to GPU-ready head cursor C3 (ring 0),
        //      C3 submits in the SAME kick, and neither C1 nor M2 ever replays stale coordinates (740 / 742).
        {
            auto c1 = sFrame(8, 740, nullptr, &sCursorA);      // ring 1 (0xc2100000): blocked
            auto m2 = sFrame(9, 742, &sBack, &sCurReady);      // ring 0: ready content + older cursor
            auto c3 = sFrame(8, 750, nullptr, &sCurReady);     // ring 0 (0xc1f00000): GPU-ready!
            ++target[1]; // block ONLY ring 1 (sCursorA); ring 0 (sCurReady & sBack) is ready!
            ss.cursorTurn = false;
            sSubmit(c1, true);
            sSubmit(m2, false);
            sSubmit(c3, true); // TAILQ: [c3(750), c1(740), m2(742)]
            sd.kickSwapQueue();
            // c1 yielded immediately and c3 submitted during the ORIGINAL kick with zero watchdog stall!
            assert(sd.current == &c3 && sd.latchRequest == &c3 && sd.fenceFor == nullptr);
            sTick(); // c3 latches at x=750 -> latchedCursorSeq = c3.seq
            assert(ss.curLayerState[3].geom.dx == 750);
            // c1 retired unshown without regressing to 740; m2 submits sBack while keeping cursor at 750!
            assert(sd.current == &m2);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 750); // M2 presented content, cursor NEVER regressed to 740 or 742!
            assert(ss.shownSlots[0] >= 0 && ss.slots[ss.shownSlots[0]].surface == &sBack);
            done[1] = target[1];
            sEmpty();
        }

        // 11j. Per-plan grantProtectUntilAbs survives both intervening GPU-ready requests AND a second displaced grant.
        {
            // Two simultaneous displaced grants (d1 on ring 0, d2 on ring 1) must preserve
            // separate per-plan deadlines without clobbering each other.
            auto d1 = sFrame(1, 0, &sFront);      // ring 0
            auto d2 = sFrame(1, 0, &sBackRing1);  // ring 1
            ++target[0];
            ++target[1];
            sSubmit(d1, false);
            sd.kickSwapQueue();
            assert(sd.fenceFor == &d1 && ss.desktopGrant.active);
            const uint64_t dl1 = ss.desktopGrant.protectUntilAbs;
            // Displace d1 with d2 at head so d2 acquires its own independent later grant dl2.
            gNowUs += 400;
            sSubmit(d2, true); // TAILQ: [d2, d1]
            sd.fenceTick(false); // abandons d1, kicks d2 -> d2 arms its own grant!
            assert(sd.fenceFor == &d2 && ss.desktopGrant.active);
            const uint64_t dl2 = ss.desktopGrant.protectUntilAbs;
            assert(dl2 > dl1);
            // Displace d2 with a hide barrier h2 -> after h2 latches, d2 recaptures dl2!
            auto h2 = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            sSubmit(h2, true); // TAILQ: [h2, d2, d1]
            gNowUs += 300;
            sd.fenceTick(false);
            assert(sd.current == &h2);
            sTick(); // h2 latches -> d2 recaptures its exact original deadline dl2!
            assert(sd.fenceFor == &d2 && ss.desktopGrant.active && ss.desktopGrant.protectUntilAbs == dl2);
            done[1] = target[1];
            sd.fenceTick(true); // d2 submits
            assert(sd.current == &d2);
            sTick(); // d2 latches -> d1 recaptures its exact original deadline dl1!
            assert(sd.fenceFor == &d1 && ss.desktopGrant.active && ss.desktopGrant.protectUntilAbs == dl1);
            done[0] = target[0];
            sd.fenceTick(true);
            while (sd.current) sTick();
            sEmpty();
            auto rShow2 = sFrame(8, 766, nullptr, &sCursorA);
            sSubmit(rShow2, false); sd.kickSwapQueue(); sTick(); sEmpty();
        }

        // 11k. P0: Failed promoted predecessor (predecessor-only mapping failure AND backend presentForceFail)
        //      must NEVER infinite-loop synchronously; predecessor-only failure immediately submits head c3!
        {
            IOMemoryDescriptor badDesc(0xc2900000, 64 * 64 * 4);
            FakeSurface badCursor(&badDesc, 64, 64, 256, badDesc.len, kFmtBgra8, 0);
            auto c1Bad = sFrame(8, 768, nullptr, &badCursor);
            auto m2 = sFrame(9, 770, &sFront, &sCursorB);
            auto c3 = sFrame(8, 776, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(c1Bad, true);
            sSubmit(m2, false);
            sSubmit(c3, true); // TAILQ: [c3, c1Bad, m2]
            badCursor.mem = nullptr; // Fail mapping ONLY for promoted predecessor c1Bad!
            sd.kickSwapQueue(); // c1Bad fails mapping -> sets predecessorYieldSeq -> immediately submits c3!
            assert(sd.current == &c3);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 776);
            while (sd.current) sTick();
            sEmpty();
            // Also verify backend presentForceFail path terminates synchronously without looping.
            auto c1Fail = sFrame(8, 772, nullptr, &sCursorA);
            auto m2b = sFrame(9, 774, &sFront, &sCursorB);
            auto c3b = sFrame(8, 778, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(c1Fail, true);
            sSubmit(m2b, false);
            sSubmit(c3b, true);
            gB.presentForceFail = true;
            sd.kickSwapQueue();
            gB.presentForceFail = false;
            while (sd.current) sTick();
            sEmpty();
        }

        // 11l. Ready older mixed request M2 still promotes on cursorTurn==true ([C3, D1, M2] -> D1 -> M2 -> C3).
        {
            auto d1 = sFrame(1, 0, &sFront);
            auto m2 = sFrame(9, 780, &sBack, &sCursorB);
            auto c3 = sFrame(8, 790, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(d1, false);
            sSubmit(m2, false);
            sSubmit(c3, true); // TAILQ: [c3(790), d1, m2(780)]
            sd.kickSwapQueue();
            assert(sd.current == &d1);
            sTick(); // D1 latches and sets cursorTurn = true!
            assert(ss.cursorTurn == true);
            // Remaining [c3(790), m2(780)] MUST promote M2 even on cursorTurn==true!
            assert(sd.current == &m2);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 780);
            assert(sd.current == &c3);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 790);
        }

        // 11m. Show-after-hide barrier S1 with NO trailing content ([C2(810), S1(800)]) still promotes S1 -> C2.
        {
            auto h = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            sSubmit(h, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[3].active);
            auto s1 = sFrame(8, 800, nullptr, &sCursorA);
            auto c2 = sFrame(8, 810, nullptr, &sCursorA);
            ss.cursorTurn = true;
            sSubmit(s1, true);
            sSubmit(c2, true); // TAILQ: [c2(810), s1(800, epoch=0)] with NO trailing content!
            sd.kickSwapQueue();
            assert(sd.current == &s1);
            sTick();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 800);
            assert(sd.current == &c2);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 810);
        }

        // 11n. Yielded show barrier S1 in [C3, S1, D2] with C4 arriving before C3 latches ->
        //      S1 is marked stale on C3 latch and drained from non-head position by shengDrainSupersededIfAny(),
        //      unblocking D2 immediately even under sustained priority cursor traffic!
        {
            auto h = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            sSubmit(h, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[3].active);
            auto s1 = sFrame(8, 812, nullptr, &sCursorA);  // ring 1: blocked
            auto d2 = sFrame(1, 0, &sFront);               // ring 0: ready desktop!
            auto c3 = sFrame(8, 816, nullptr, &sCurReady); // ring 0: ready cursor!
            auto c4 = sFrame(8, 818, nullptr, &sCurReady); // arrives before C3 latches
            ++target[1]; // block ONLY S1 on ring 1
            ss.cursorTurn = false;
            sSubmit(s1, true);
            sSubmit(d2, false);
            sSubmit(c3, true); // TAILQ: [c3, s1, d2]
            sd.kickSwapQueue();
            assert(sd.current == &c3 && sd.fenceFor == nullptr); // S1 yielded immediately -> C3 submitted!
            sSubmit(c4, true); // Queue is now [c4, s1, d2] while C3 is latching!
            sTick(); // C3 latches -> S1 marked stale & drained behind C4 -> D2 promotes ahead of C4!
            assert(sd.current == &d2);
            sTick();
            done[1] = target[1];
            sEmpty();
            assert(ss.curLayerState[3].geom.dx == 818);
        }

        // 11o. Ordinary fairness [C4(830), D1, D2, M3(820)] -> D1 -> C4 -> D2 -> M3 preserves cursor at 830!
        {
            auto d1 = sFrame(1, 0, &sFront);
            auto d2 = sFrame(1, 0, &sBack);
            auto m3 = sFrame(9, 820, &sFront, &sCursorA);
            auto c4 = sFrame(8, 830, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(d1, false);
            sSubmit(d2, false);
            sSubmit(m3, false);
            sSubmit(c4, true); // TAILQ: [c4(830), d1, d2, m3(820)]
            sd.kickSwapQueue();
            assert(sd.current == &d1);
            sTick(); // D1 latches, sets cursorTurn = true
            assert(sd.current == &c4);
            sTick(); // C4 latches at 830 -> advances latchedCursorSeq!
            assert(ss.curLayerState[3].geom.dx == 830);
            assert(sd.current == &d2);
            sTick();
            assert(sd.current == &m3);
            sTick(); sEmpty();
            // M3 presented sFront while keeping C4's newer cursor at 830 (never regressed to 820)!
            assert(ss.curLayerState[3].geom.dx == 830);
            assert(ss.shownSlots[0] >= 0 && ss.slots[ss.shownSlots[0]].surface == &sFront);
        }

        // 11p. Timed cursor barrier T2 is NEVER suppressed by latchedCursorSeq after desktop grant expiry.
        {
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            auto d1 = sFrame(1, 0, &sFront);
            auto t2 = sFrame(8, 835, nullptr, &sCursorA);
            const uint64_t dueAbs = mach_absolute_time() + 4000ULL * 24ULL;
            std::memcpy(t2.raw + kRequestSwapInfoA, &dueAbs, sizeof(dueAbs));
            auto c3 = sFrame(8, 840, nullptr, &sCurReady);
            ++target[0]; // block ONLY d1 on ring 0? Wait: use sCursorB (ring 1) for c3? No, sCurReady is ring 0 so use sCursorB (ring 1) for ready c3!
            done[1] = target[1];
            auto c3Ready = sFrame(8, 840, nullptr, &sCursorB); // ring 1: ready!
            sSubmit(d1, false);
            sd.kickSwapQueue();
            assert(sd.fenceFor == &d1 && ss.desktopGrant.active);
            sSubmit(t2, false);
            sSubmit(c3Ready, true); // TAILQ: [c3Ready(840), d1, t2(835, timed)]
            gNowUs += 4500; // expire d1's 4 ms grant -> c3Ready submits & latches!
            sd.fenceTick(false);
            assert(sd.current == &c3Ready);
            sTick(); // c3Ready latches at 840 -> advances latchedCursorSeq!
            assert(ss.curLayerState[3].geom.dx == 840);
            done[0] = target[0];
            if (sd.fenceFor) sd.fenceTick(true);
            while (sd.current == &d1) sTick();
            // Advance past T2's requested presentation time -> T2 MUST still present (NOT dropped as stale)!
            gNowUs += 5000;
            sd.kickSwapQueue();
            assert(sd.current == &t2);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 835);
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
            (void)c3;
        }

        // 11q. Later timed request T5 in [C4, S1, D2, T5] does NOT prevent stale S1 drain on C3 latch!
        {
            auto h = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            sSubmit(h, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[3].active);
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            auto s1 = sFrame(8, 842, nullptr, &sCursorA);  // ring 1: blocked
            auto d2 = sFrame(1, 0, &sFront);               // ring 0: ready desktop!
            auto c3 = sFrame(8, 846, nullptr, &sCurReady); // ring 0: ready cursor!
            auto c4 = sFrame(8, 848, nullptr, &sCurReady);
            auto t5 = sFrame(1, 0, &sBack);
            const uint64_t t5Due = mach_absolute_time() + 10000ULL * 24ULL;
            std::memcpy(t5.raw + kRequestSwapInfoA, &t5Due, sizeof(t5Due));
            ++target[1];
            ss.cursorTurn = false;
            sSubmit(s1, true);
            sSubmit(d2, false);
            sSubmit(c3, true); // TAILQ: [c3, s1, d2]
            sd.kickSwapQueue();
            assert(sd.current == &c3);
            sSubmit(c4, true);
            sSubmit(t5, false); // TAILQ: [c4, s1, d2, t5] with t5.seq > c3.seq!
            sTick(); // C3 latches -> S1 drained despite later T5 -> D2 promotes immediately!
            assert(sd.current == &d2);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 848);
            gNowUs += 12000;
            sd.kickSwapQueue();
            assert(sd.current == &t5);
            sTick();
            done[1] = target[1];
            sEmpty();
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }

        // 11r. Multiple timed barriers T1 -> C2 -> T3 -> C4 ([C4, C2, T1, T3]):
        //      T3 in (C2.seq, C4.seq) MUST prevent C2 from being marked superseded when C4 latches!
        {
            const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t t1Due = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
            const uint64_t t3Due = sd.vsyncPllAnchor + 8 * sd.vsyncInterval;
            auto t1 = sFrame(1, 0, &sFront);
            auto c2 = sFrame(8, 852, nullptr, &sCursorA);
            auto t3 = sFrame(9, 854, &sBack, &sCursorA);
            auto c4 = sFrame(8, 856, nullptr, &sCursorB);
            std::memcpy(t1.raw + kRequestSwapInfoA, &t1Due, sizeof(t1Due));
            std::memcpy(t3.raw + kRequestSwapInfoA, &t3Due, sizeof(t3Due));
            sSubmit(t1, false);
            sSubmit(c2, true);
            sSubmit(t3, false);
            sSubmit(c4, true); // TAILQ: [c4, c2, t1, t3]
            sd.kickSwapQueue();
            assert(sd.current == &c4);
            sTick(); // C4 latches; T3 separates C2 and C4 -> C2 MUST NOT be superseded!
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup);
            assert(sd.current == &c2);
            sTick();
            gNowUs += 80000;
            sd.hwVblankTick();
            while (sd.current) sTick();
            sEmpty();
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }

        // 11s. Solid-background display (!anyContentActive && !hwCursorActive):
        //      [C2(866), S1(862)] still promotes show-after-hide barrier S1 ahead of C2!
        {
            const uint64_t wmBeforeBgHide = ss.latchedCursorSeq;
            // Transition to non-black solid background with zero active layers (both desktop and cursor disabled).
            const uint32_t solidBg = 0xff224466u;
            auto bgOnly = makeMlReq(none, sRect, sRect, 0x8000000fu, 0xfu, solidBg, 1024, 768);
            sSubmit(bgOnly, false);
            Display::ValidatedPlan bgPlan = {};
            assert(sd.mlCopyValidatedPlan(&bgOnly, &bgPlan));
            const uint64_t bgSeq = bgPlan.seq;
            assert(bgSeq > wmBeforeBgHide);
            sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[0].active && !ss.curLayerState[3].active);
            const uint64_t wmAfterBgHide = ss.latchedCursorSeq;
            assert(wmAfterBgHide == bgSeq && wmAfterBgHide > wmBeforeBgHide);

            auto s1 = sFrame(8, 862, nullptr, &sCursorA);
            auto c2 = sFrame(8, 866, nullptr, &sCursorA);
            ss.cursorTurn = true;
            sSubmit(s1, true);
            sSubmit(c2, true); // TAILQ: [c2(866), s1(862)] on solid-background display!
            sd.kickSwapQueue();
            assert(sd.current == &s1);
            sTick();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 862);
            assert(sd.current == &c2);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 866);
        }

        // 11t. Stale mixed swap disabling last content layer after a newer cursor hide:
        //      stripping stale active cursor before activeMask=0u cleanly routes to zero-layer background commit!
        {
            auto restore = sFrame(9, 870, &sFront, &sCursorA);
            sSubmit(restore, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(ss.curLayerState[0].active && ss.curLayerState[3].active);

            // Submit mixed mDisable (disables desktop layer 0, stale active cursor at 872, non-black solid bg),
            // then priority hide hNew (hides cursor) -> hNew runs first and advances latchedCursorSeq!
            OSObject *mSurfs[4] = {nullptr, nullptr, nullptr, &sCursorA};
            uint32_t mD[4][4] = {{0,0,1024,768},{0,0,0,0},{0,0,0,0},{872,100,64,64}};
            const uint32_t solidBg2 = 0xff335577u;
            auto mDisable = makeMlReq(mSurfs, sRect, mD, 0x80000009u, 0x9u, solidBg2, 1024, 768);
            auto mStale2 = makeMlReq(mSurfs, sRect, mD, 0x80000009u, 0x9u, solidBg2, 1024, 768);
            auto hNew = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            ss.cursorTurn = true;
            sSubmit(mDisable, false);
            sSubmit(mStale2, false);
            sSubmit(hNew, true); // TAILQ: [hNew, mDisable, mStale2]
            sd.kickSwapQueue();
            assert(sd.current == &hNew);
            sTick(); // hNew hides cursor and advances latchedCursorSeq!
            assert(!ss.curLayerState[3].active);
            // Now mDisable strips its stale active cursor -> activeMask becomes 0 -> submits zero-layer background
            // AND clears the stored plan's cursor layer + resyncs validated state!
            assert(sd.current == &mDisable);
            auto sNew = sFrame(8, 874, nullptr, &sCursorA);
            auto cMove = sFrame(8, 878, nullptr, &sCursorA);
            sSubmit(sNew, true);
            Display::ValidatedPlan sNewPlan = {};
            assert(sd.mlCopyValidatedPlan(&sNew, &sNewPlan));
            assert(sNewPlan.cursorActiveEpoch == 0u); // Hidden->shown barrier preserved while mDisable awaits latch!
            sSubmit(cMove, true); // TAILQ: [cMove(878), sNew(874)]
            sTick(); // mDisable latches -> sNew MUST promote ahead of cMove even with mStale2 still queued!
            assert(!ss.curLayerState[0].active && !ss.curLayerState[3].active);
            assert(ss.curBackground == solidBg2);
            assert(sd.current == &sNew);
            sTick();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 874);
            // Without its stale cursor mStale2 is older content only: it goes next and folds cMove.
            assert(sd.current == &mStale2);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 878);

            // Restore active desktop + cursor for subsequent tests.
            auto re = sFrame(9, 880, &sFront, &sCursorA);
            sSubmit(re, false); sd.kickSwapQueue(); sTick(); sEmpty();
        }

        // 11u. Intervening timed barrier [C4, S1, D2, T3] with hidden hw cursor:
        //      S1 yields on fence -> C4 latches -> T3 preserves S1 -> continuous priority cursors
        //      C5, C6 MUST NOT starve S1 or D2 (bounded fairness service of preserved predecessor).
        {
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            auto bgStart = makeMlReq(none, sRect, sRect, 0x8000000fu, 0xfu, 0xff112233u, 1024, 768);
            sSubmit(bgStart, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[0].active && !ss.curLayerState[3].active);
            auto s1 = sFrame(8, 882, nullptr, &sCursorA);  // ring 1: initially blocked
            auto d2 = sFrame(1, 0, &sFront);               // ring 0: ready desktop
            auto t3 = sFrame(9, 882, &sBack, &sCursorA);   // ring 0: future-timed cursor-touching barrier
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t t3Due = sd.vsyncPllAnchor + 8 * sd.vsyncInterval;
            std::memcpy(t3.raw + kRequestSwapInfoA, &t3Due, sizeof(t3Due));
            auto c4 = sFrame(8, 884, nullptr, &sCurReady); // ring 0: ready priority cursor
            auto c5 = sFrame(8, 886, nullptr, &sCurReady); // ring 0: continuous priority cursor
            auto c6 = sFrame(8, 888, nullptr, &sCurReady); // ring 0: continuous priority cursor
            ++target[1]; // block ONLY S1 on ring 1
            ss.cursorTurn = false;
            sSubmit(s1, true);
            sSubmit(d2, false);
            sSubmit(t3, false);
            sSubmit(c4, true); // TAILQ: [c4, s1, d2, t3]
            sd.kickSwapQueue();
            assert(sd.current == &c4 && sd.fenceFor == nullptr); // S1 yielded -> C4 submitted
            sSubmit(c5, true); // Queue: [c5, s1, d2, t3] while C4 latches
            const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
            done[1] = target[1]; // S1 becomes ready before C4 latches
            sTick(); // C4 latches -> T3 preserves S1 (0 supersede), bounded fairness promotes S1 ahead of C5!
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup);
            assert(sd.current == &s1);
            sSubmit(c6, true); // Continuous priority cursor arrives while S1 latches
            sTick(); // S1 latches (cursorTurn stays false for promotedPredecessor) -> D2 promotes ahead of C6!
            assert(sd.current == &d2);
            sTick(); // D2 latches -> C6 runs next!
            assert(sd.current == &c6);
            sTick();
            gNowUs += 80000;
            sd.hwVblankTick();
            while (sd.current) sTick();
            sEmpty();
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }

        // 11v. Older hide followed by mixed show [C3, H1, M2]:
        //      C3 latches (wm=3), H1 hides cursor (sets wm=1), M2 (seq=2 > 1) MUST keep its active cursor!
        {
            auto init = sFrame(9, 890, &sFront, &sCursorA);
            sSubmit(init, false); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(ss.curLayerState[0].active && ss.curLayerState[3].active);
            auto h1 = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto m2 = sFrame(9, 892, &sBack, &sCursorB);
            auto c3 = sFrame(8, 896, nullptr, &sCursorA);
            ss.cursorTurn = true;
            sSubmit(h1, false);
            sSubmit(m2, false);
            sSubmit(c3, true); // TAILQ: [c3, h1, m2]
            sd.kickSwapQueue();
            assert(sd.current == &c3);
            sTick(); // Isolated replay check: c3 latches, h1 pending with only m2 behind it!
            assert(sd.current == &h1);
            assert(ss.valCursorActive); // Replay across pending h1 -> m2 alone preserves m2's active cursor!
            auto c4 = sFrame(8, 898, nullptr, &sCursorA);
            sSubmit(c4, true); // Continuous priority cursor arrives while h1 latches: [c4, m2]
            sTick(); // h1 latches (sets wm=h1.seq, cursorTurn=false) -> m2 MUST promote ahead of c4!
            assert(!ss.curLayerState[3].active);
            assert(sd.current == &m2);
            sTick();
            assert(ss.curLayerState[0].active && ss.curLayerState[3].active);
            assert(ss.curLayerState[3].geom.dx == 892);
            while (sd.current) sTick();
            sEmpty();

            // Continuous priority cursors arriving before c3 latches: [c4b, h1c, m2c] promotes h1c!
            auto h1c = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto m2c = sFrame(9, 893, &sBack, &sCursorB);
            auto c3c = sFrame(8, 895, nullptr, &sCursorA);
            auto c4c = sFrame(8, 897, nullptr, &sCursorA);
            ss.cursorTurn = true;
            sSubmit(h1c, false); sSubmit(m2c, false); sSubmit(c3c, true);
            sd.kickSwapQueue();
            assert(sd.current == &c3c);
            sSubmit(c4c, true);
            sTick(); // c3c latches -> h1c promotes ahead of c4c!
            assert(sd.current == &h1c);
            sTick(); // h1c latches -> m2c promotes ahead of c4c!
            assert(sd.current == &m2c);
            sTick();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 893);
            while (sd.current) sTick();
            sEmpty();

            // [H3, H1, M2] — older hide H1 MUST NOT lower latchedCursorHideSeq below H3!
            auto h1b = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto m2b = sFrame(9, 894, &sFront, &sCursorA);
            auto h3b = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            sSubmit(h1b, false);
            sSubmit(m2b, false);
            sSubmit(h3b, true); // TAILQ: [h3b, h1b, m2b]
            sd.kickSwapQueue();
            assert(sd.current == &h3b);
            sTick(); // h3b latches (hideSeq=h3b.seq, wm=h3b.seq), h1b now pending
            assert(sd.current == &h1b);
            assert(!ss.valCursorActive); // Replay keeps m2b's stale cursor suppressed!
            sTick(); // h1b latches -> hideSeq stays h3b.seq -> m2b strips stale cursor!
            assert(sd.current == &m2b);
            sTick(); sEmpty();
            assert(ss.curLayerState[0].active && !ss.curLayerState[3].active);
        }

        // 11w. Black-background blanking in [hNew, mDisable(black), mStale2(desktop+stale cursor)]:
        //      blanking must preserve latchedCursorSeq so mStale2's older active cursor is still stripped!
        {
            const PE_Video savedVideo = gVideo;
            gVideo = PE_Video{0xd4000000ULL, 1024 * 4, 1024, 768, 32, 1, 0};
            auto init = sFrame(9, 900, &sFront, &sCursorA);
            sSubmit(init, false); sd.kickSwapQueue(); sTick(); sEmpty();
            OSObject *mSurfs[4] = {nullptr, nullptr, nullptr, &sCursorA};
            uint32_t mD[4][4] = {{0,0,1024,768},{0,0,0,0},{0,0,0,0},{902,100,64,64}};
            auto mDisableBlk = makeMlReq(mSurfs, sRect, mD, 0x80000009u, 0x9u, 0xff000000u, 1024, 768);
            auto mStaleRestore = sFrame(9, 904, &sBack, &sCursorB);
            auto mStaleRestore2 = sFrame(9, 906, &sFront, &sCursorA);
            auto hNew = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            ss.cursorTurn = true;
            sSubmit(mDisableBlk, false);
            sSubmit(mStaleRestore, false);
            sSubmit(mStaleRestore2, false);
            sSubmit(hNew, true); // TAILQ: [hNew, mDisableBlk, mStaleRestore, mStaleRestore2]
            Display::ValidatedPlan hNewPlan = {};
            assert(sd.mlCopyValidatedPlan(&hNew, &hNewPlan));
            const uint64_t hNewSeq = hNewPlan.seq;
            assert(hNewSeq > 0u);
            sd.kickSwapQueue();
            assert(sd.current == &hNew);
            // Block mStaleRestore on ring 0 so we can inspect state right after mDisableBlk blanks!
            ++target[0];
            sTick(); // hNew hides cursor -> mDisableBlk strips stale cursor -> black blank -> mStaleRestore waits on fence!
            assert(sd.directBoot && ss.latchedCursorSeq == hNewSeq && ss.latchedCursorHideSeq == hNewSeq);
            assert(!ss.valCursorActive); // mStaleRestore's stale cursor excluded during replay after blank!
            done[0] = target[0];
            sd.fenceTick(true);
            assert(sd.current == &mStaleRestore);
            assert(!ss.valCursorActive); // mStaleRestore2 (not yet submitted!) also excluded by replay!
            sTick();
            assert(sd.current == &mStaleRestore2);
            sTick(); sEmpty();
            assert(ss.curLayerState[0].active && !ss.curLayerState[3].active);
            gVideo = savedVideo;
            // Restore active cursor for subsequent tests.
            auto re = sFrame(9, 908, &sFront, &sCursorA);
            sSubmit(re, false); sd.kickSwapQueue(); sTick(); sEmpty();
        }

        // 11x. [C2, C1, M3] coalescing — when head C2 already precedes M3,
        //      head C2 runs directly and supersedes C1 (2 latches total, not C1 -> C2 -> M3).
        {
            const auto preSup = schedSnap()[sheng_sched::CursorSuperseded];
            auto c1 = sFrame(8, 912, nullptr, &sCursorA);
            auto c2 = sFrame(8, 916, nullptr, &sCursorA);
            auto m3 = sFrame(9, 920, &sBack, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(c1, true);
            sSubmit(c2, true);
            sSubmit(m3, false); // TAILQ: [c2, c1, m3]
            sd.kickSwapQueue();
            assert(sd.current == &c2); // C2 runs directly (does NOT promote C1!)
            sTick(); // C2 latches and supersedes C1; M3 runs next!
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup + 1u);
            assert(sd.current == &m3);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 920);

            // [C4, C2, C1, M3] — newest coalescible predecessor C2 runs (not C1!),
            //           draining C1 unshown on latch -> order is C2 -> M3 -> C4!
            const auto preSup2 = schedSnap()[sheng_sched::CursorSuperseded];
            auto ca1 = sFrame(8, 922, nullptr, &sCursorA);
            auto ca2 = sFrame(8, 924, nullptr, &sCursorA);
            auto ma3 = sFrame(9, 926, &sFront, &sCursorB);
            auto ca4 = sFrame(8, 928, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(ca1, true);
            sSubmit(ca2, true);
            sSubmit(ma3, false);
            sSubmit(ca4, true); // TAILQ: [ca4, ca2, ca1, ma3]
            sd.kickSwapQueue();
            assert(sd.current == &ca2); // Newest predecessor C2 selected (not C1!)
            sTick(); // C2 latches -> C1 marked stale & drained -> M3 promotes!
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSup2 + 1u);
            assert(sd.current == &ma3);
            sTick();
            assert(sd.current == &ca4);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 928);
        }

        // 11y. ([C4, C1, H2, M3] older cursor before hide) &
        //      (solid-background promoted hide [C4, H2, D1, M3] zero-layer claim).
        {
            // (i) [C4, C1, H2, M3] with continuous C5: C1 promotes -> H2 promotes -> M3 promotes!
            auto c1 = sFrame(8, 932, nullptr, &sCursorA);
            auto h2 = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto m3 = sFrame(9, 934, &sBack, &sCursorB);
            auto c4 = sFrame(8, 936, nullptr, &sCursorB);
            auto c5 = sFrame(8, 938, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(c1, true);
            sSubmit(h2, false);
            sSubmit(m3, false);
            sSubmit(c4, true); // TAILQ: [c4, c1, h2, m3]
            sd.kickSwapQueue();
            assert(sd.current == &c1); // C1 promoted ahead of C4!
            sSubmit(c5, true); // Continuous priority cursor: [c5, c4, h2, m3]
            sTick(); // C1 latches (cursorTurn stays false) -> H2 promoted ahead of C5!
            assert(sd.current == &h2);
            sTick(); // H2 latches (cursorTurn stays false) -> M3 promoted ahead of C5!
            assert(!ss.curLayerState[3].active);
            assert(sd.current == &m3);
            sTick();
            assert(ss.curLayerState[3].active && ss.curLayerState[3].geom.dx == 934);
            while (sd.current) sTick();
            sEmpty();

            // (ii) Cursor over non-black solid background -> [C4, H2, D1, M3]:
            //      promoted H2 resolves to zero-layer background and atomically claims without retry loop!
            auto bgSolid = makeMlReq(none, sRect, sRect, 0x8000000fu, 0xfu, 0xff224466u, 1024, 768);
            sSubmit(bgSolid, false); sd.kickSwapQueue(); sTick(); sEmpty();
            auto curOnBg = sFrame(8, 940, nullptr, &sCursorA);
            sSubmit(curOnBg, true); sd.kickSwapQueue(); sTick(); sEmpty();
            assert(!ss.curLayerState[0].active && ss.curLayerState[3].active);

            auto d1 = sFrame(1, 0, &sFront);
            auto h2s = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
            auto m3s = sFrame(9, 942, &sBack, &sCursorB);
            auto c4s = sFrame(8, 944, nullptr, &sCursorB);
            ss.cursorTurn = false;
            sSubmit(d1, false);
            sSubmit(h2s, true);
            sSubmit(m3s, false);
            sSubmit(c4s, true); // TAILQ: [c4s, h2s, d1, m3s]
            sd.kickSwapQueue();
            assert(sd.current == &h2s); // Promoted hide claimed cleanly on zero-layer non-black bg!
            sTick();
            assert(!ss.curLayerState[0].active && !ss.curLayerState[3].active);
            assert(sd.current == &d1);
            sTick();
            while (sd.current) sTick();
            sEmpty();
            assert(ss.curLayerState[0].active && ss.curLayerState[3].active);
        }

        std::puts("PASS sched 11: cross-runGen LIFO supersede + mixed 0x9 grant, cursor-order guard, predecessor/show progress, immediate yield & carry deadline");
    }

    // 10. 3-layer, 4-layer video/mixed content and underlay 3-layer scheduler isolation.
    {
        IOMemoryDescriptor sVidA(0xc0800000, 640 * 360 * 4), sVidB(0xc1500000, 640 * 360 * 4);
        FakeSurface sVideo1(&sVidA, 640, 360, 640 * 4, sVidA.len, kFmtBgra8, 0);
        FakeSurface sVideo2(&sVidB, 640, 360, 640 * 4, sVidB.len, kFmtBgra8, 0);
        IOMemoryDescriptor sNewA(0xc2300000, 64 * 64 * 4), sNewB(0xc2340000, 64 * 64 * 4);
        FakeSurface sNewCursorA(&sNewA, 64, 64, 256, sNewA.len, kFmtBgra8, 0);
        FakeSurface sNewCursorB(&sNewB, 64, 64, 256, sNewB.len, kFmtBgra8, 0);
        uint32_t mSrc[4][4] = {{0, 0, 1024, 768}, {0, 0, 640, 360}, {0, 0, 640, 360}, {0, 0, 64, 64}};
        auto mReq = [&](unsigned updMask, unsigned actMask, unsigned cx,
                        FakeSurface *l0, FakeSurface *l1, FakeSurface *l2, FakeSurface *l3 = nullptr) {
            OSObject *imgs[4] = {l0, l1, l2, (updMask & 8u) ? (l3 ? l3 : &sCursorA) : nullptr};
            uint32_t dst[4][4] = {{0, 0, 1024, 768}, {40, 40, 640, 360}, {300, 300, 640, 360}, {cx, 20, 64, 64}};
            return makeMlReq(imgs, mSrc, dst, updMask, actMask, 0, 1024, 768);
        };

        // 10a. 3-layer & 4-layer content submits preserve cursorRunGen (0 BarrierBreaks),
        //      get promoted behind priority cursor, and arm multi-slot desktopGrant under GPU fence.
        const auto preBar = schedSnap()[sheng_sched::BarrierBreaks];
        const auto prePromo = schedSnap()[sheng_sched::DesktopPromoted];
        const auto preFence = schedSnap()[sheng_sched::FenceProtected];

        // Establish 3-layer active state (desktop + slot 2 content + cursor).
        auto init3 = mReq(0xdu, 0xdu, sx++, &sFront, nullptr, &sVideo1);
        sSubmit(init3, false);
        sd.kickSwapQueue();
        sTick(); sEmpty();

        // Prime a cursor run, then submit slot-2-only (3-layer) and dual-slot 1+2 (4-layer) content frames.
        auto cRun1 = sFrame(8, sx++);
        sSubmit(cRun1, true);
        sd.kickSwapQueue();
        sTick(); sEmpty();
        const auto barAfterPrime = schedSnap()[sheng_sched::BarrierBreaks];

        // 3-layer slot-2 content waiting behind priority cursor: promoted + GPU fence protected!
        ss.cursorTurn = false;
        auto v3 = mReq(0x4u, 0x4u, 0, nullptr, nullptr, &sVideo2);
        auto cPrio1 = sFrame(8, sx++);
        ++target[0];
        sSubmit(v3, false);
        sSubmit(cPrio1, true);
        assert(schedSnap()[sheng_sched::BarrierBreaks] == barAfterPrime);
        sd.kickSwapQueue();
        assert(sd.fenceFor == &v3 && ss.desktopGrant.active && ss.desktopGrant.contentMask == 0x4u);
        assert(ss.desktopGrant.slots[2] >= 0 && ss.desktopGrant.slots[0] == -1);
        gNowUs += 400;
        sd.fenceTick(false);
        assert(sd.fenceFor == &v3 && ss.desktopGrant.active);
        assert(schedSnap()[sheng_sched::FenceProtected] > preFence);
        // Complete GPU fence -> v3 latches as promoted content, then cPrio1 latches!
        done[0] = target[0];
        sd.fenceTick(true);
        assert(sd.current == &v3);
        assert(schedSnap()[sheng_sched::DesktopPromoted] >= prePromo + 1u);
        sTick(); sEmpty();

        // 4-layer dual-slot (1+2) content frame behind priority cursor: promoted + 0 BarrierBreaks!
        ss.cursorTurn = false;
        auto v4 = mReq(0x6u, 0x6u, 0, nullptr, &sVideo1, &sVideo2);
        auto cPrio2 = sFrame(8, sx++);
        sSubmit(v4, false);
        sSubmit(cPrio2, true);
        assert(schedSnap()[sheng_sched::BarrierBreaks] == barAfterPrime);
        sd.kickSwapQueue();
        assert(sd.current == &v4);
        sTick(); sEmpty();
        assert(schedSnap()[sheng_sched::DesktopPromoted] >= prePromo + 2u);

        // 10a2: Future-timed slot-2 content request MUST break cursorRunGen so C2 cannot supersede C1!
        {
            const auto preTimedBar = schedSnap()[sheng_sched::BarrierBreaks];
            const auto preTimedSup = schedSnap()[sheng_sched::CursorSuperseded];
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t futureDue = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
            auto cT1 = sFrame(8, sx++);
            auto vTimed = mReq(0x4u, 0x4u, 0, nullptr, nullptr, &sVideo1);
            std::memcpy(vTimed.raw + kRequestSwapInfoA, &futureDue, sizeof(futureDue));
            auto cT2 = sFrame(8, sx++);
            sSubmit(cT1, true);
            sSubmit(vTimed, false);
            sSubmit(cT2, true);
            assert(schedSnap()[sheng_sched::BarrierBreaks] == preTimedBar);
            sd.kickSwapQueue();
            assert(sd.current == &cT2);
            sTick(8333);
            assert(schedSnap()[sheng_sched::CursorSuperseded] > preTimedSup);
            gNowUs += 34000;
            sd.hwVblankTick();
            assert(sd.current == &vTimed);
            sTick(8333); sEmpty();
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }

        // 10b. Underlay 3-layer (slot 0 inactive, slots 1+2+3 active): scheduler still promotes content!
        auto initUnderlay = mReq(0xfu, 0xeu, sx++, nullptr, &sVideo1, &sVideo2);
        sSubmit(initUnderlay, false);
        sd.kickSwapQueue();
        sTick(); sEmpty();
        assert(!ss.curLayerState[0].active && ss.curLayerState[1].active &&
               ss.curLayerState[2].active && ss.curLayerState[3].active);
        const auto promoUnderlay = schedSnap()[sheng_sched::DesktopPromoted];
        ss.cursorTurn = false;
        auto uVid = mReq(0x4u, 0x4u, 0, nullptr, nullptr, &sVideo1);
        auto cPrio3 = sFrame(8, sx++);
        sSubmit(uVid, false);
        sSubmit(cPrio3, true);
        const uint64_t preCombU = swapSnap()[sheng_swap::Combined];
        sd.kickSwapQueue();
        assert(sd.current == &uVid);
        assert(schedSnap()[sheng_sched::DesktopPromoted] == promoUnderlay + 1u);
        assert(swapSnap()[sheng_swap::Combined] == preCombU + 1u);
        sTick(); sEmpty();

        // Restore slot 0 active before stopQueue.
        auto restore = mReq(0xfu, 0x9u, sx++, &sFront, nullptr, nullptr);
        sSubmit(restore, false);
        sd.kickSwapQueue();
        sTick(); sEmpty();
        assert(barAfterPrime >= preBar);
        std::puts("PASS sched 10: 3-layer, 4-layer video/mixed & underlay cursorRunGen, promotion and multi-slot grant");

        // 12a. Timed mixed content+cursor swaps (0x9 / 3-layer 0xD, requested != 0):
        //      future-timed is NOT promoted early; due timed mixed gets fairness promotion & desktopGrant!
        {
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t futureDue = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
            const auto prePromo = schedSnap()[sheng_sched::DesktopPromoted];
            auto mixFut = mReq(0xdu, 0xdu, 700, &sFront, nullptr, &sVideo1);
            std::memcpy(mixFut.raw + kRequestSwapInfoA, &futureDue, sizeof(futureDue));
            auto curAhead = sFrame(8, 710);
            ss.cursorTurn = false;
            sSubmit(mixFut, false);
            sSubmit(curAhead, true);
            sd.kickSwapQueue();
            assert(sd.current == &curAhead);
            assert(schedSnap()[sheng_sched::DesktopPromoted] == prePromo);
            sTick(8333);
            gNowUs += 34000;
            sd.hwVblankTick();
            assert(sd.current == &mixFut);
            sTick(8333); sEmpty();

            // Due timed mixed 3-layer 0xD behind priority cursor -> promoted + protected by 4ms desktopGrant!
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t dueNow = sd.vsyncPllAnchor;
            const auto prePromoDue = schedSnap()[sheng_sched::DesktopPromoted];
            const auto preFenceDue = schedSnap()[sheng_sched::FenceProtected];
            const auto preExpDue = schedSnap()[sheng_sched::FenceBudgetExpired];
            auto mixDue = mReq(0xdu, 0xdu, 720, &sBack, nullptr, &sVideo2);
            std::memcpy(mixDue.raw + kRequestSwapInfoA, &dueNow, sizeof(dueNow));
            auto curPrio = sFrame(8, 730);
            ++target[0];
            ss.cursorTurn = false;
            sSubmit(mixDue, false);
            sSubmit(curPrio, true); // TAILQ: [curPrio(N+1), mixDue(N)]
            sd.kickSwapQueue();
            assert(sd.fenceFor == &mixDue && ss.desktopGrant.active);
            // Survives 3 ms GPU fence under raised 4 ms desktopGrant budget!
            gNowUs += 3000;
            sd.fenceTick(false);
            assert(sd.fenceFor == &mixDue && ss.desktopGrant.active);
            gNowUs += 200;
            done[0] = target[0];
            sd.fenceTick(true);
            assert(sd.current == &mixDue && !ss.desktopGrant.active);
            assert(schedSnap()[sheng_sched::DesktopPromoted] == prePromoDue + 1u);
            assert(schedSnap()[sheng_sched::FenceProtected] > preFenceDue);
            assert(schedSnap()[sheng_sched::FenceBudgetExpired] == preExpDue);
            sTick(8333);
            assert(ss.curLayerState[3].geom.dx == 720);
            assert(sd.current == &curPrio);
            sTick(8333); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 730);
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }

        // 12b. Timed cursor-touching swap STILL breaks cursorActiveEpoch and acts as a timed barrier
        //      (contrasting with timed pure-content in 10a which preserves cursorActiveEpoch).
        {
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t futureDue = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
            const auto preBar = schedSnap()[sheng_sched::BarrierBreaks];
            auto cB1 = sFrame(8, 740);
            auto cTimedCur = sFrame(8, 745);
            std::memcpy(cTimedCur.raw + kRequestSwapInfoA, &futureDue, sizeof(futureDue));
            auto cB2 = sFrame(8, 750);
            sSubmit(cB1, true);
            sSubmit(cTimedCur, false);
            sSubmit(cB2, true);
            assert(schedSnap()[sheng_sched::BarrierBreaks] > preBar);
            sd.kickSwapQueue();
            assert(sd.current == &cB2);
            sTick(8333);
            assert(sd.current == &cB1);
            sTick(8333);
            gNowUs += 34000;
            sd.hwVblankTick();
            assert(sd.current == &cTimedCur);
            sTick(8333); sEmpty();
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }

        // 12c. Frontend cursor+content single-vblank combining + safe rollback on backend submit failure.
        {
            const uint64_t preComb = swapSnap()[sheng_swap::Combined];
            auto vFold = mReq(0x5u, 0x5u, 0, &sFront, nullptr, &sVideo1);
            auto cOld = sFrame(8, 760);
            auto cHead = sFrame(8, 777);
            ss.cursorTurn = false;
            sSubmit(vFold, false);
            sSubmit(cOld, true);
            sSubmit(cHead, true); // TAILQ: [cHead(777), cOld(760), vFold]
            // First force backend failure -> Combined must NOT increment and folded state must roll back cleanly!
            const auto preSupFail = schedSnap()[sheng_sched::CursorSuperseded];
            gB.presentForceFail = true;
            sd.kickSwapQueue();
            gB.presentForceFail = false;
            assert(swapSnap()[sheng_swap::Combined] == preComb);
            assert(!ss.pendingCursorFolded && !ss.pendingSupersedeCount);
            assert(schedSnap()[sheng_sched::CursorSuperseded] == preSupFail);
            while (sd.current || sd.head) {
                if (sd.current) sTick();
                else sd.kickSwapQueue();
            }
            sEmpty();

            // Now normal submit -> cNew1 + cNew2 folded into vFold2 in ONE single vblank!
            auto vFold2 = mReq(0x5u, 0x5u, 0, &sBack, nullptr, &sVideo2);
            auto cNew1 = sFrame(8, 780);
            auto cNew2 = sFrame(8, 792);
            ss.cursorTurn = false;
            sSubmit(vFold2, false);
            sSubmit(cNew1, true);
            sSubmit(cNew2, true); // TAILQ: [cNew2(792), cNew1(780), vFold2]
            sd.kickSwapQueue();
            assert(sd.current == &vFold2);
            assert(swapSnap()[sheng_swap::Combined] == preComb + 1u);
            sTick();
            assert(ss.curLayerState[3].geom.dx == 792);
            sEmpty();
        }
        // 12d. Review P1 #1: Fenced head cursor (ring 1 busy) MUST NOT be folded into ready ring-0 content!
        {
            const uint64_t preComb = swapSnap()[sheng_swap::Combined];
            auto dReady = sFrame(1, 0, &sFront);               // ring 0: ready
            auto cFenced = sFrame(8, 796, nullptr, &sCursorA); // ring 1 (0xc2100000): GPU busy!
            ++target[1];
            ss.cursorTurn = false;
            sSubmit(dReady, false);
            sSubmit(cFenced, true);
            sd.kickSwapQueue();
            assert(sd.current == &dReady);
            assert(swapSnap()[sheng_swap::Combined] == preComb); // NOT folded while ring 1 is busy!
            sTick();
            assert(sd.fenceFor == &cFenced); // cFenced waits properly on ring 1 instead of being dropped!
            done[1] = target[1];
            sd.fenceTick(true);
            assert(sd.current == &cFenced);
            sTick(); sEmpty();
            assert(ss.curLayerState[3].geom.dx == 796);
        }

        // 12e. Review P1 #3: Due timed mixed M2 below latchedCursorSeq behind C1 ([C4, C1, M2, T3])
        //      MUST NOT bypass C1 and regress cursor order.
        {
            sd.gopTimedPresent = sd.vsyncWantedFlag = true;
            sd.vsyncPllAnchor = mach_absolute_time();
            const uint64_t dueNow = sd.vsyncPllAnchor;
            const uint64_t t3Fut = sd.vsyncPllAnchor + 8 * sd.vsyncInterval;
            auto c1 = sFrame(8, 801, nullptr, &sCursorA);      // ring 1: initially blocked
            auto m2 = sFrame(9, 805, &sBack, &sCurReady);      // ring 0: due timed mixed
            std::memcpy(m2.raw + kRequestSwapInfoA, &dueNow, sizeof(dueNow));
            auto t3 = sFrame(8, 807, nullptr, &sCurReady);     // future timed cursor barrier
            std::memcpy(t3.raw + kRequestSwapInfoA, &t3Fut, sizeof(t3Fut));
            auto c4 = sFrame(8, 811, nullptr, &sCurReady);     // ring 0: ready priority cursor
            ++target[1];
            ss.cursorTurn = false;
            sSubmit(c1, true);
            sSubmit(m2, false);
            sSubmit(t3, false);
            sSubmit(c4, true); // TAILQ: [c4, c1, m2, t3]
            sd.kickSwapQueue();
            assert(sd.current == &c4); // c1 yielded immediately -> c4 runs
            done[1] = target[1];       // c1 ready before c4 latches
            sTick();                   // c4 latches -> t3 preserves c1; c1 MUST run before m2 (never m2 before c1!)
            assert(sd.current == &c1);
            sTick();
            assert(sd.current == &m2);
            sTick();
            gNowUs += 80000;
            sd.hwVblankTick();
            while (sd.current) sTick();
            sEmpty();
            sd.gopTimedPresent = sd.vsyncWantedFlag = false;
        }
        std::puts("PASS sched 12: timed mixed, timed cursor barrier, single-vblank fold & rollback, 4 ms grant");

        // 13. Content frames that carry background, layer-off or empty updates commute with pure
        //     cursor moves. Each case reports on its own so one run lists every starved shape.
        {
            unsigned failed13 = 0;
            auto expect = [&](const char *name, bool ok) {
                if (!ok) { ++failed13; std::printf("FAIL sched 13 %s\n", name); std::fflush(stdout); }
            };
            auto settle = [&] {
                for (unsigned n = 0; n < 400 && (sd.head || sd.latchRequest || sd.fenceFor || ss.drainContinuationArmed); ++n) {
                    done[0] = target[0]; done[1] = target[1];
                    if (sd.fenceFor) sd.fenceTick(true);
                    if (!sd.transferred && sd.head) sd.kickSwapQueue();
                    sTick();
                }
                sEmpty();
            };
            using namespace sheng_sched;
            auto cls = [] {
                std::array<uint64_t, AllWords> w{};
                assert(sheng_swap_class_snapshot_v1(w.data() + Words, ClassWords) == 1);
                return w;
            };
            // Counters that moved since a snapshot, bypass time excluded.
            auto moved = [&](const std::array<uint64_t, AllWords> &from, std::initializer_list<std::pair<unsigned, uint64_t>> want) {
                const auto now = cls();
                bool ok = true;
                for (unsigned i = Words; i < AllWords; ++i) {
                    if (i == BypassMaxUs) continue;
                    uint64_t delta = 0;
                    for (auto &[index, n] : want) if (index == i) delta = n;
                    if (now[i] - from[i] != delta) {
                        ok = false;
                        std::printf("     counter %u moved by %llu, expected %llu\n", i - Words,
                                    (unsigned long long)(now[i] - from[i]), (unsigned long long)delta);
                    }
                }
                return ok;
            };
            {
                uint64_t none13[AllWords];
                assert(!sheng_swap_class_snapshot_v1(nullptr, ClassWords));
                assert(!sheng_swap_class_snapshot_v1(none13, ClassWords - 1) && !sheng_swap_class_snapshot_v1(none13, ClassWords + 1));
            }
            // Any layer holding a full-screen surface covers the display; video surfaces keep their window.
            auto req = [&](uint32_t upd, FakeSurface *l0, FakeSurface *l1, FakeSurface *l2,
                           uint32_t bg = 0, unsigned l0h = 768) {
                FakeSurface *in[3] = {l0, l1, l2};
                OSObject *imgs[4] = {l0, l1, l2, nullptr};
                uint32_t src[4][4] = {{0, 0, 1024, l0h}, {0, 0, 640, 360}, {0, 0, 640, 360}, {0, 0, 64, 64}};
                uint32_t dst[4][4] = {{0, 0, 1024, l0h}, {40, 40, 640, 360}, {300, 300, 640, 360}, {}};
                uint32_t off = 0;
                for (unsigned l = 0; l < 3; ++l) {
                    if ((upd & (1u << l)) && !in[l]) off |= 1u << l;
                    if (l && (in[l] == &sFront || in[l] == &sBack)) {
                        const uint32_t full[4] = {0, 0, 1024, 768};
                        std::memcpy(src[l], full, sizeof(full)); std::memcpy(dst[l], full, sizeof(full));
                    }
                }
                return makeMlReq(imgs, src, dst, upd, off, bg, 1024, 768);
            };
            auto move = [&](unsigned serial, uint32_t extra = 0) {
                OSObject *imgs[4] = {nullptr, nullptr, nullptr, &sCursorA};
                uint32_t dst[4][4] = {{}, {}, {}, {serial % 900, 20 + serial / 900 * 64, 64, 64}};
                return makeMlReq(imgs, sRect, dst, 8u | extra, 0, 0, 1024, 768);
            };
            auto mixed = [&](uint32_t upd, uint32_t off, unsigned serial, FakeSurface *l0, OSObject *cur) {
                OSObject *imgs[4] = {l0, nullptr, nullptr, cur};
                uint32_t src[4][4] = {{0, 0, 1024, 768}, {}, {}, {0, 0, 64, 64}};
                uint32_t dst[4][4] = {{0, 0, 1024, 768}, {}, {}, {serial % 900, 20 + serial / 900 * 64, 64, 64}};
                return makeMlReq(imgs, src, dst, upd, off, 0, 1024, 768);
            };
            auto shownSerial = [&] {
                const auto &g = ss.curLayerState[3].geom;
                return unsigned((g.dy - 20) / 64 * 900 + g.dx);
            };
            auto layout = [&](FakeSurface *l0, FakeSurface *l1, FakeSurface *l2) {
                auto base = req(0x80000007u, l0, l1, l2);
                auto cur = move(1);
                sSubmit(base); sSubmit(cur);
                sd.kickSwapQueue(); settle();
                assert(ss.curLayerState[0].active == !!l0 && ss.curLayerState[1].active == !!l1 &&
                       ss.curLayerState[2].active == !!l2 && ss.curLayerState[3].active);
            };

            // 13a. Each shape is promoted from behind [new move, old move] and folds both into one flush.
            struct Shape { const char *name; FakeSurface *base[3]; OriginalLegacySwapRequest frame; unsigned active; uint32_t bg; std::vector<unsigned> counts; };
            const uint32_t kBlue = 0xff203040u;
            Shape shapes[] = {
                {"plain desktop control", {&sFront, nullptr, nullptr}, req(1, &sBack, nullptr, nullptr), 0x9, 0, {}},
                {"unchanged background", {&sFront, nullptr, nullptr}, req(0x80000001u, &sBack, nullptr, nullptr), 0x9, 0, {BgSame}},
                {"idle layers switched off again", {&sFront, nullptr, nullptr}, req(7, &sBack, nullptr, nullptr), 0x9, 0, {OffNoop}},
                {"background and idle layers", {&sFront, nullptr, nullptr}, req(0x80000007u, &sBack, nullptr, nullptr), 0x9, 0, {BgSame, OffNoop}},
                {"underlay with layer 0 off", {nullptr, &sFront, &sVideo1}, req(7, nullptr, &sBack, &sVideo2), 0xe, 0, {OffNoop}},
                {"underlay with background", {nullptr, &sFront, &sVideo1}, req(0x80000007u, nullptr, &sBack, &sVideo2), 0xe, 0, {BgSame, OffNoop}},
                {"desktop to underlay", {&sFront, nullptr, nullptr}, req(7, nullptr, &sBack, &sVideo2), 0xe, 0, {OffReal}},
                {"underlay to desktop", {nullptr, &sFront, &sVideo1}, req(7, &sBack, nullptr, nullptr), 0x9, 0, {OffReal}},
                {"video layer switched off", {&sFront, nullptr, &sVideo1}, req(5, &sBack, nullptr, nullptr), 0x9, 0, {OffReal}},
                {"partial layer 0", {&sFront, nullptr, nullptr}, req(1, &sBack, nullptr, nullptr, 0, 700), 0x9, 0, {}},
                {"background only", {&sFront, nullptr, nullptr}, req(0x80000000u, nullptr, nullptr, nullptr), 0x9, 0, {BgSame}},
                {"empty update", {&sFront, nullptr, nullptr}, req(0, nullptr, nullptr, nullptr), 0x9, 0, {}},
                {"changed background", {&sFront, nullptr, nullptr}, req(0x80000001u, &sBack, nullptr, nullptr, kBlue), 0x9, kBlue, {BgChange}},
            };
            for (auto &s : shapes) {
                layout(s.base[0], s.base[1], s.base[2]);
                auto older = move(10), newer = move(20);
                const auto breaks = schedSnap()[sheng_sched::BarrierBreaks];
                const auto combined = swapSnap()[sheng_swap::Combined];
                const unsigned presents = gB.presentCalls;
                const auto before = cls();
                ss.cursorTurn = false;
                sSubmit(older, true); sSubmit(s.frame); sSubmit(newer, true);
                sd.check({&newer, &older, &s.frame});
                const bool sameRun = schedSnap()[sheng_sched::BarrierBreaks] == breaks;
                sd.kickSwapQueue();
                const bool first = sd.current == &s.frame;
                const bool folded = swapSnap()[sheng_swap::Combined] == combined + 1u;
                sTick();
                const bool oneFlush = !sd.head && !sd.current && gB.presentCalls == presents + 1u && shownSerial() == 20;
                settle();
                unsigned active = 0;
                for (unsigned l = 0; l < 4; ++l) if (ss.curLayerState[l].active) active |= 1u << l;
                const bool state = active == s.active && ss.curBackground == s.bg && shownSerial() == 20;
                if (!sameRun || !first || !folded || !oneFlush || !state)
                    std::printf("     %s: same_run=%d first=%d folded=%d one_flush=%d active=%x bg=%x cursor=%u\n",
                                s.name, sameRun, first, folded, oneFlush, active, ss.curBackground, shownSerial());
                bool counted = cls()[ContentSwaps] == before[ContentSwaps] + 1u;
                for (unsigned i = BgSame; i <= FoldMissOrder; ++i) {
                    if (i == BypassMaxUs) continue;
                    const bool want = std::find(s.counts.begin(), s.counts.end(), i) != s.counts.end();
                    counted &= cls()[i] - before[i] == want;
                }
                expect(s.name, sameRun && first && folded && oneFlush && state && counted);
                if (s.bg) {
                    auto restore = req(0x80000000u, nullptr, nullptr, nullptr);
                    sSubmit(restore); sd.kickSwapQueue(); settle();
                    assert(!ss.curBackground);
                }
            }

            // 13a2. A younger content frame behind the promoted one does not stop the fold either.
            {
                layout(&sFront, nullptr, nullptr);
                auto first = req(1, &sBack, nullptr, nullptr), second = req(0x80000007u, &sFront, nullptr, nullptr), head = move(21);
                const auto combined = swapSnap()[sheng_swap::Combined];
                ss.cursorTurn = false;
                sSubmit(first); sSubmit(second); sSubmit(head, true);
                sd.kickSwapQueue();
                const bool ok = sd.current == &first && swapSnap()[sheng_swap::Combined] == combined + 1u;
                sTick();
                expect("fold with a background frame queued behind", ok && sd.current == &second && shownSerial() == 21);
                settle();
            }

            // 13b. A background-only or empty frame must not block the content queued behind it.
            for (uint32_t upd : {0x80000000u, 0u}) {
                layout(&sFront, nullptr, nullptr);
                auto idle = req(upd, nullptr, nullptr, nullptr), frame = req(1, &sBack, nullptr, nullptr);
                std::vector<OriginalLegacySwapRequest> moves(12);
                moves[0] = move(30);
                sSubmit(idle); sSubmit(frame); sSubmit(moves[0], true);
                unsigned ticks = 0;
                const auto isDone = [&] { return std::find(sd.completed.begin(), sd.completed.end(), &frame) != sd.completed.end(); };
                sd.completed.clear(); sd.times.clear();
                while (++ticks < moves.size() && !isDone()) {
                    // The next move is queued before the current flush latches, as during a drag.
                    sd.kickSwapQueue();
                    moves[ticks] = move(30 + ticks);
                    sSubmit(moves[ticks], true);
                    sTick();
                }
                expect(upd ? "background-only frame ahead of content" : "empty frame ahead of content", isDone() && ticks <= 4);
                settle();
            }

            // 13c. A timed content frame does not move the cursor, so it cannot keep an older cursor alive.
            //      A rejected swap splits the epochs here, which leaves only the latch-time cleanup.
            for (uint32_t extra : {0u, 0x80000000u}) {
                layout(&sFront, nullptr, nullptr);
                sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                sd.vsyncPllAnchor = mach_absolute_time();
                const uint64_t due = sd.vsyncPllAnchor + 6 * sd.vsyncInterval;
                auto older = move(40), later = req(1u | extra, &sBack, nullptr, nullptr), newer = move(50);
                auto invalid = req(0x100u, nullptr, nullptr, nullptr);
                std::memcpy(later.raw + kRequestSwapInfoA, &due, sizeof(due));
                sSubmit(older, true);
                assert(!sd.validateSwapMultiLayer(&invalid));
                sSubmit(later); sSubmit(newer, true);
                sd.kickSwapQueue();
                assert(sd.current == &newer); // Not due, so it never overtakes the cursor.
                bool backward = false, early = false;
                for (unsigned n = 0; n < 3; ++n) {
                    sTick();
                    backward |= shownSerial() != 50;
                    early |= sd.current == &later;
                }
                expect(extra ? "stale cursor behind timed background frame" : "stale cursor behind timed frame control", !backward && !early);
                gNowUs += 60000; sd.hwVblankTick(); settle();
                sd.gopTimedPresent = sd.vsyncWantedFlag = false;
            }

            // 13c2. Each reason for a wait or a missed fold is counted once, on its own.
            {
                layout(&sFront, nullptr, nullptr);
                auto run = [&](const char *name, OriginalLegacySwapRequest frame, OriginalLegacySwapRequest cursor, bool turn,
                               std::initializer_list<std::pair<unsigned, uint64_t>> want) {
                    const auto from = cls();
                    ss.cursorTurn = turn;
                    sSubmit(frame); sSubmit(cursor, true);
                    gNowUs += 700;
                    sd.kickSwapQueue();
                    const bool ok = moved(from, want);
                    settle();
                    expect(name, ok);
                };
                const auto desk = req(1, &sBack, nullptr, nullptr);
                run("fairness yield counter", desk, move(51), true, {{ContentSwaps, 1}, {Bypass, 1}});
                assert(cls()[BypassMaxUs] >= 700u);
                auto image = move(52);
                OSObject *other = &sCursorB;
                std::memcpy(image.raw + kRequestSurfaces + 3 * sizeof(OSObject *), &other, sizeof(other));
                run("new cursor image counter", desk, image, false, {{ContentSwaps, 1}, {FoldMissImage, 1}});
                layout(&sFront, nullptr, nullptr);
                ++target[1]; // The cursor surface has unfinished work on ring 1.
                run("cursor fence counter", desk, move(53), false, {{ContentSwaps, 1}, {FoldMissFence, 1}});
                auto hideFirst = makeMlReq(std::array<OSObject *, 4>{&sBack, nullptr, nullptr, nullptr}.data(),
                                           sRect, sRect, 9, 8, 0, 1024, 768);
                run("hidden cursor counter", hideFirst, move(54), false, {{ContentSwaps, 1}, {Bypass, 1}, {RejHide, 1}});
                layout(&sFront, nullptr, nullptr);
                {
                    // The head move is older than the cursor inside the mixed swap, so it goes first.
                    auto head = move(56), behind = mixed(9, 0, 57, &sBack, &sCursorA);
                    const auto from = cls();
                    ss.cursorTurn = false;
                    sSubmit(head, true); sSubmit(behind);
                    sd.kickSwapQueue();
                    expect("cursor order counter", sd.current == &head && moved(from, {{ContentSwaps, 1}, {Bypass, 1}, {RejOrder, 1}}));
                    settle();
                }
                {
                    // Polling the fence of the same cursor swap is one decision, however often it is picked.
                    auto frame = desk, head = move(58);
                    const auto from = cls();
                    ++target[1];
                    ss.cursorTurn = true;
                    sSubmit(frame); sSubmit(head, true);
                    sd.kickSwapQueue();
                    assert(sd.fenceFor == &head);
                    for (unsigned n = 0; n < 5; ++n) { gNowUs += 200; sd.fenceTick(false); }
                    expect("polled cursor fence counter", !sd.current && moved(from, {{ContentSwaps, 1}, {Bypass, 1}}) && cls()[BypassMaxUs] >= 1000u);
                    settle();
                }
                sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                sd.vsyncPllAnchor = mach_absolute_time();
                const uint64_t due = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
                auto later = desk;
                std::memcpy(later.raw + kRequestSwapInfoA, &due, sizeof(due));
                run("future frame counter", later, move(55), false, {{ContentSwaps, 1}, {TimedContent, 1}, {RejFuture, 1}});
                sd.vsyncPllAnchor = mach_absolute_time();
                const uint64_t due2 = sd.vsyncPllAnchor + 4 * sd.vsyncInterval;
                std::memcpy(later.raw + kRequestSwapInfoA, &due2, sizeof(due2));
                run("future frame behind a hide counter", later, makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768), false,
                    {{ContentSwaps, 1}, {TimedContent, 1}, {RejFuture, 1}});
                sd.gopTimedPresent = sd.vsyncWantedFlag = false;
            }

            // 13d. Frames that hide the cursor, blank the panel or would leave no plane stay behind the head.
            {
                layout(&sFront, nullptr, nullptr);
                Display::ValidatedPlan plan{};
                auto eligible = [&](OriginalLegacySwapRequest &r) {
                    assert(sd.mlCopyValidatedPlan(&r, &plan));
                    return sd.shengEligibleDesktopPlanLocked(plan, 1024, 768, true);
                };
                auto hideMixed = makeMlReq(std::array<OSObject *, 4>{&sBack, nullptr, nullptr, nullptr}.data(),
                                           sRect, sRect, 0x80000009u, 8, 0, 1024, 768);
                sSubmit(hideMixed);
                assert(!eligible(hideMixed));
                sd.kickSwapQueue(); settle();
                assert(!ss.curLayerState[3].active);

                // Hardware cursor hidden. The frame was validated after a show, so its plan is not blank,
                // yet submitting it now would take the destructive black path from behind the head.
                auto show = move(60), allOff = req(7, nullptr, nullptr, nullptr), next = move(61);
                const unsigned blanks = gB.blankCalls;
                sSubmit(show, true); sSubmit(allOff); sSubmit(next, true);
                assert(!eligible(allOff) && !plan.blank);
                const auto from = cls();
                sd.kickSwapQueue();
                assert(sd.current == &show);
                expect("no lit plane counter", moved(from, {{Bypass, 1}, {RejBlank, 1}}));
                sTick();
                assert(ss.curLayerState[3].active && gB.blankCalls == blanks);
                expect("all content off over a visible cursor", eligible(allOff));
                settle();
                assert(gB.blankCalls == blanks && !ss.curLayerState[0].active && ss.curLayerState[3].active);

                // An older mixed swap whose cursor a newer hide made stale: stripped of it, nothing is
                // left lit. The show goes first, then the swap resolves over a visible cursor.
                layout(&sFront, nullptr, nullptr);
                {
                    auto stale = makeMlReq(std::array<OSObject *, 4>{nullptr, nullptr, nullptr, &sCursorA}.data(),
                                           sRect, sRect, 0x80000009u, 1, 0, 1024, 768);
                    auto hideNow = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
                    auto showAgain = move(62), after = move(63);
                    sSubmit(stale); sSubmit(hideNow, true);
                    sd.kickSwapQueue();
                    assert(sd.current == &hideNow);
                    sSubmit(showAgain, true); sSubmit(after, true);
                    const unsigned before = gB.blankCalls;
                    sTick();
                    expect("stale mixed swap that leaves no plane", sd.current == &showAgain && gB.blankCalls == before);
                    settle();
                    assert(gB.blankCalls == before && shownSerial() == 63 && !ss.curLayerState[0].active);
                }

                // Real black blank: never eligible, even with a cursor queued in front.
                auto hide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
                auto back = req(1, &sFront, nullptr, nullptr);
                sSubmit(back); sSubmit(hide); sd.kickSwapQueue(); settle();
                auto black = req(0x80000007u, nullptr, nullptr, nullptr);
                assert(sd.validateSwapMultiLayer(&black));
                assert(!eligible(black) && plan.blank);
                sd.removeValidated(&black);

                // A move that also writes the background is still a cursor barrier.
                layout(&sFront, nullptr, nullptr);
                const auto breaks = schedSnap()[sheng_sched::BarrierBreaks];
                auto m1 = move(70), m2 = move(71, 0x80000000u);
                sSubmit(m1, true); sSubmit(m2, true);
                assert(!eligible(m2) && !plan.cursorActiveEpoch);
                assert(schedSnap()[sheng_sched::BarrierBreaks] == breaks + 1u);
                settle();
            }

            // 13d2. A mixed swap that updates no active content gets no fence grant. It must neither hold the
            //       head for its cursor's unfinished work nor keep the content behind it waiting.
            //       Content that also hides the cursor loses that part once a newer move is on screen.
            struct Mixed { const char *name; uint32_t upd, off; FakeSurface *l0; } mixes[] = {
                {"layer off with an unfinished cursor", 0xau, 2u, nullptr},
                {"background with an unfinished cursor", 0x80000008u, 0u, nullptr},
                {"content with a hidden cursor", 9u, 8u, &sBack},
                {"layer off with a hidden cursor", 0x8000000au, 0xau, nullptr}};
            for (auto &m : mixes) for (bool turn : {false, true}) {
                layout(&sFront, nullptr, nullptr);
                auto swap = mixed(m.upd, m.off, 64, m.l0, m.off & 8u ? nullptr : &sCursorA), frame = req(1, &sBack, nullptr, nullptr);
                std::vector<OriginalLegacySwapRequest> moves(8);
                OSObject *ready = &sCurReady;
                const auto next = [&](unsigned n) {
                    moves[n] = move(65 + n);
                    std::memcpy(moves[n].raw + kRequestSurfaces + 3 * sizeof(OSObject *), &ready, sizeof(ready));
                    sSubmit(moves[n], true);
                };
                sd.completed.clear(); sd.times.clear();
                ++target[1]; // Only sCursorA is on ring 1, and it stays unfinished throughout.
                ss.cursorTurn = turn;
                sSubmit(swap); sSubmit(frame); next(0);
                sd.kickSwapQueue();
                bool backward = sd.current != &moves[0];
                const auto isDone = [&] { return std::find(sd.completed.begin(), sd.completed.end(), &frame) != sd.completed.end(); };
                unsigned ticks = 0, last = 0;
                while (++ticks < moves.size() && !isDone()) {
                    next(ticks);
                    sTick();
                    backward |= !ss.curLayerState[3].active || shownSerial() < last || shownSerial() == 64;
                    last = shownSerial();
                    if (!sd.transferred && sd.head) sd.kickSwapQueue();
                }
                if (backward || !isDone() || ticks > 5) std::printf("     turn=%d backward=%d done=%d ticks=%u\n", turn, backward, isDone(), ticks);
                settle();
                const unsigned end = shownSerial();
                expect(m.name, !backward && isDone() && ticks <= 5 && ss.curLayerState[3].active && end >= last);
            }

            // 13d3. Only an untimed swap over live content loses its stale hide. A timed one still hides the
            //       cursor when due, and a full blank still blanks the panel.
            {
                layout(&sFront, nullptr, nullptr);
                sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                sd.vsyncPllAnchor = mach_absolute_time();
                const uint64_t due = sd.vsyncPllAnchor + 6 * sd.vsyncInterval;
                auto timed = mixed(9, 8, 0, &sBack, nullptr), shown = move(80);
                std::memcpy(timed.raw + kRequestSwapInfoA, &due, sizeof(due));
                sSubmit(timed); sSubmit(shown, true);
                sd.kickSwapQueue();
                assert(sd.current == &shown);
                sTick();
                const bool visible = ss.curLayerState[3].active;
                gNowUs += 60000; sd.hwVblankTick(); settle();
                expect("timed hide keeps its cursor", visible && !ss.curLayerState[3].active);
                sd.gopTimedPresent = sd.vsyncWantedFlag = false;

                layout(&sFront, nullptr, nullptr);
                // The panel blank itself needs the boot framebuffer, so check the latch-time cleanup alone.
                auto dark = makeMlReq(none, sRect, sRect, 0x8000000fu, 0xf, 0, 1024, 768);
                Display::ValidatedPlan plan{};
                sSubmit(dark);
                assert(sd.mlCopyValidatedPlan(&dark, &plan) && plan.blank);
                const uint64_t latchedSeq = ss.latchedCursorSeq;
                ss.latchedCursorSeq = plan.seq + 1;
                sd.shengMarkStaleCursorsOnLatchLocked();
                expect("full blank keeps its hide", sd.mlCopyValidatedPlan(&dark, &plan) && plan.layers[3].updated);
                ss.latchedCursorSeq = latchedSeq;
                sd.clear_up_swap_queue_gated();
                sd.removeValidated(&dark);
                sEmpty();
            }

            // 13d4. Neighbours of those swaps keep validation order: the newest cursor state wins.
            {
                // [move, show, hide, layer off + move]: the hide and the swap run before the newer show.
                layout(&sFront, nullptr, nullptr);
                auto off = mixed(0xa, 2, 20, nullptr, &sCursorA);
                auto hide = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
                auto show = move(30), newest = move(40);
                ss.cursorTurn = false;
                sSubmit(off); sSubmit(hide, true); sSubmit(show, true); sSubmit(newest, true);
                sd.kickSwapQueue(); settle();
                expect("hide ahead of a layer-off swap", ss.curLayerState[3].active && shownSerial() == 40);

                // A hide newer than every queued swap latches first. The older hides behind it still count.
                layout(&sFront, nullptr, nullptr);
                auto first = mixed(9, 8, 0, &sBack, nullptr), third = mixed(9, 8, 0, &sFront, nullptr);
                auto show2 = move(32), show4 = move(34);
                auto hide5 = makeMlReq(none, sRect, sRect, 8, 8, 0, 1024, 768);
                ++target[0];
                sSubmit(first);
                sd.kickSwapQueue();
                assert(sd.fenceFor == &first);
                sSubmit(show2, true); sSubmit(third); sSubmit(show4, true); sSubmit(hide5, true);
                sd.check({&hide5, &show4, &show2, &first, &third});
                sd.fenceTick(false);
                settle();
                expect("older hides behind the newest hide", !ss.curLayerState[3].active);
            }

            // 13d5. A due timed swap never gets a stale cursor, so it goes as soon as its cursor is finished.
            for (bool unfinished : {false, true}) {
                layout(&sFront, nullptr, nullptr);
                sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                sd.vsyncPllAnchor = mach_absolute_time();
                const uint64_t due = sd.vsyncPllAnchor;
                auto swap = mixed(0xa, 2, 64, nullptr, &sCursorA), frame = req(1, &sBack, nullptr, nullptr);
                std::memcpy(swap.raw + kRequestSwapInfoA, &due, sizeof(due));
                std::vector<OriginalLegacySwapRequest> moves(12);
                OSObject *ready = &sCurReady;
                const auto next = [&](unsigned n) {
                    moves[n] = move(65 + n);
                    std::memcpy(moves[n].raw + kRequestSurfaces + 3 * sizeof(OSObject *), &ready, sizeof(ready));
                    sSubmit(moves[n], true);
                };
                const auto done13 = [&](const OriginalLegacySwapRequest &r) {
                    return std::find(sd.completed.begin(), sd.completed.end(), &r) != sd.completed.end();
                };
                sd.completed.clear(); sd.times.clear();
                if (unfinished) ++target[1];
                ss.cursorTurn = false;
                sSubmit(swap); sSubmit(frame); next(0);
                sd.kickSwapQueue();
                bool held = false;
                unsigned ticks = 0;
                while (++ticks < moves.size() && !done13(frame)) {
                    if (unfinished && ticks <= 4) held |= !sd.current || sd.fenceFor == &swap;
                    if (unfinished && ticks == 4) done[1] = target[1];
                    next(ticks);
                    sTick();
                    if (!sd.transferred && sd.head) sd.kickSwapQueue();
                }
                if (held || !done13(frame)) std::printf("     unfinished=%d held=%d done=%d ticks=%u\n", unfinished, held, done13(frame), ticks);
                expect(unfinished ? "timed layer off with an unfinished cursor" : "timed layer off with a finished cursor",
                       !held && done13(swap) && done13(frame) && ticks <= (unfinished ? 9u : 5u));
                settle();
                sd.gopTimedPresent = sd.vsyncWantedFlag = false;
            }

            // 13d6. The fence of a cursor image that is not mapped yet is unknown. An untimed swap lets the
            //       head go first; a timed one must go, since no later move makes its cursor stale.
            for (bool timed : {false, true}) {
                layout(&sFront, nullptr, nullptr);
                if (timed) {
                    sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                    sd.vsyncPllAnchor = mach_absolute_time();
                }
                auto swap = mixed(0xa, 2, 64, nullptr, timed ? &sNewCursorA : &sNewCursorB), head = move(65);
                const uint64_t due = sd.vsyncPllAnchor;
                if (timed) std::memcpy(swap.raw + kRequestSwapInfoA, &due, sizeof(due));
                OSObject *ready = &sCurReady;
                std::memcpy(head.raw + kRequestSurfaces + 3 * sizeof(OSObject *), &ready, sizeof(ready));
                if (!timed) ++target[1];
                ss.cursorTurn = false;
                sSubmit(swap); sSubmit(head, true);
                sd.kickSwapQueue();
                expect(timed ? "timed swap with a new cursor image" : "untimed swap with a new cursor image",
                       sd.current == (timed ? &swap : &head));
                settle();
                assert(ss.curLayerState[3].active && shownSerial() == 65);
                sd.gopTimedPresent = sd.vsyncWantedFlag = false;
            }

            // 13d7. With active content the grant bounds the wait, cursor included, so nothing changes for it.
            {
                layout(&sFront, nullptr, nullptr);
                auto swap = mixed(9, 0, 64, &sBack, &sCursorA), head = move(65);
                OSObject *ready = &sCurReady;
                std::memcpy(head.raw + kRequestSurfaces + 3 * sizeof(OSObject *), &ready, sizeof(ready));
                ++target[1];
                ss.cursorTurn = false;
                sSubmit(swap); sSubmit(head, true);
                sd.kickSwapQueue();
                const bool granted = sd.fenceFor == &swap && ss.desktopGrant.active;
                gNowUs += 4500;
                sd.fenceTick(false);
                expect("content with an unfinished cursor keeps its grant", granted && sd.current == &head);
                settle();
                assert(shownSerial() == 65);
            }

            // 13e. Ten seconds of 60 Hz content cycling through the shapes above, 120 Hz moves and 3 ms GPU work.
            //      Moves arrive either right after a latch or while a flush is still pending.
            //      The last two runs submit content on every refresh, so each one must take a move along.
            for (unsigned run = 0; run < 4; ++run) {
                const bool late = run & 1u;
                const unsigned every = run < 2 ? 2 : 1;
                layout(&sFront, nullptr, nullptr);
                sd.completed.clear(); sd.times.clear();
                constexpr unsigned kVblanks = 1200;
                const unsigned kFrames = kVblanks / every;
                std::vector<OriginalLegacySwapRequest> frames(kFrames), moves(kVblanks);
                std::vector<uint64_t> at(kFrames);
                __atomic_store_n(&counters[BypassMaxUs], 0u, __ATOMIC_RELAXED);
                const auto from = cls();
                unsigned issued = 0, seen = 0, latched = 0, lastShown = shownSerial(), maxLag = 0;
                uint64_t maxUs = 0;
                bool backward = false, reordered = false, starved = false;
                const auto account = [&] {
                    for (; seen < sd.completed.size(); ++seen) {
                        const auto *r = static_cast<const OriginalLegacySwapRequest *>(sd.completed[seen]);
                        if (r < frames.data() || r >= frames.data() + kFrames) continue;
                        const unsigned n = unsigned(r - frames.data());
                        reordered |= n != latched++;
                        maxUs = std::max(maxUs, sd.times[seen] / 24u - at[n]);
                    }
                };
                for (unsigned v = 0; v < kVblanks && !starved; ++v) {
                    if (v % every == 0) {
                        auto *full = (issued & 1u) ? &sFront : &sBack;
                        auto *vid = (issued & 1u) ? &sVideo1 : &sVideo2;
                        const uint32_t color = (issued / 8u) & 1u ? kBlue : 0u;
                        switch (issued % 8u) {
                        case 0: frames[issued] = req(0x80000001u, full, nullptr, nullptr, color); break;
                        case 1: frames[issued] = req(7, full, nullptr, nullptr); break;
                        case 2: frames[issued] = req(7, nullptr, full, vid); break;
                        case 3: frames[issued] = req(0x80000007u, nullptr, full, vid, color); break;
                        case 4: frames[issued] = req(6, nullptr, full, vid); break;
                        case 5: frames[issued] = req(7, full, nullptr, vid); break;
                        case 6: frames[issued] = req(5, full, nullptr, nullptr); break;
                        default: frames[issued] = req(issued & 8u ? 0u : 0x80000000u, nullptr, nullptr, nullptr, color); break;
                        }
                        at[issued] = gNowUs;
                        ++target[0];
                        sSubmit(frames[issued++]);
                    }
                    moves[v] = move(2 + v);
                    if (!late) sSubmit(moves[v], true);
                    sd.kickSwapQueue();
                    gNowUs += 3000;
                    done[0] = target[0];
                    if (sd.fenceFor) sd.fenceTick(true);
                    if (late) sSubmit(moves[v], true);
                    sTick(5333);
                    if (ss.drainContinuationArmed && !sd.latchRequest) sd.latchTick();
                    account();
                    const unsigned shown = shownSerial();
                    backward |= shown < lastShown;
                    lastShown = shown;
                    maxLag = std::max(maxLag, 2 + v - shown);
                    starved = latched < issued && gNowUs - at[latched] > 250000u;
                }
                settle(); account();
                const auto to = cls();
                expect("no content is refused in steady state",
                       to[RejOrder] == from[RejOrder] && to[RejBlank] == from[RejBlank] &&
                       to[RejOther] == from[RejOther] && to[BypassMaxUs] <= 2u * 8333u);
                std::printf("     sched 13 sim (%s moves, content every %u): content %u/%u, max latency %lluus, cursor lag %u moves, bypass %llu (max %lluus)\n",
                            late ? "late" : "early", every, latched, kFrames, (unsigned long long)maxUs, maxLag,
                            (unsigned long long)(to[Bypass] - from[Bypass]), (unsigned long long)to[BypassMaxUs]);
                expect(late ? "sustained mixed content, late moves" : "sustained mixed content, early moves",
                       !starved && !backward && !reordered && latched == kFrames && maxUs <= 2 * 8333u && maxLag <= (late ? 2u : 1u));
            }
            // 13f. A hide goes to the queue head, so older moves can still be waiting behind it.
            //      They must not bring the cursor back once the hide is the newest state shown.
            {
                auto cursorOff = [&] {
                    OSObject *imgs[4] = {};
                    return makeMlReq(imgs, sRect, sRect, 8, 8, 0, 1024, 768);
                };
                auto show = [&](unsigned serial) {
                    auto m = move(serial); sSubmit(m, true); sd.kickSwapQueue(); settle();
                    assert(ss.curLayerState[3].active && shownSerial() == serial);
                };
                const auto superseded = [&] { return schedSnap()[CursorSuperseded]; };
                const auto completedOnce = [&](const OriginalLegacySwapRequest &r) {
                    return std::count(sd.completed.begin(), sd.completed.end(), &r) == 1;
                };
                {
                    show(100);
                    auto m1 = move(101), m2 = move(102); auto h3 = cursorOff();
                    sd.completed.clear(); sd.times.clear();
                    const auto before = superseded();
                    sSubmit(m1, true); sSubmit(m2, true); sSubmit(h3, true); // [h3, m2, m1]
                    sd.kickSwapQueue(); settle();
                    expect("moves older than the newest hide stay hidden", !ss.curLayerState[3].active);
                    expect("both older moves are drained", superseded() - before == 2);
                    expect("drained moves are completed", completedOnce(m1) && completedOnce(m2) && completedOnce(h3));
                }
                {
                    show(110);
                    auto m1 = move(111), m2 = move(112); auto h3 = cursorOff();
                    sSubmit(m1, true); sd.kickSwapQueue();
                    assert(sd.current == &m1);
                    sSubmit(m2, true); sSubmit(h3, true); // m1 latching, [h3, m2]
                    settle();
                    expect("hide arriving while a move latches stays hidden", !ss.curLayerState[3].active);
                }
                {
                    show(120);
                    auto m1 = move(121); auto h2 = cursorOff(); auto m3 = move(123);
                    sSubmit(m1, true); sSubmit(h2, true); sd.kickSwapQueue();
                    assert(sd.current == &h2);
                    sSubmit(m3, true); // newer than the hide: [m3, m1]
                    settle();
                    expect("a move newer than the hide shows the cursor",
                           ss.curLayerState[3].active && shownSerial() == 123);
                }
                {
                    show(130);
                    auto d1 = req(1, &sBack, nullptr, nullptr); auto m2 = move(132); auto h3 = cursorOff();
                    sSubmit(d1, false); sSubmit(m2, true); sSubmit(h3, true); // [h3, m2, d1]
                    sd.kickSwapQueue(); settle();
                    expect("content behind a drained move still shows",
                           !ss.curLayerState[3].active && ss.slots[ss.shownSlots[0]].surface == &sBack);
                }
                {
                    show(140);
                    sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                    sd.vsyncPllAnchor = mach_absolute_time();
                    auto t1 = move(141); auto h2 = cursorOff();
                    const uint64_t due = sd.vsyncPllAnchor;
                    std::memcpy(t1.raw + kRequestSwapInfoA, &due, sizeof(due));
                    const auto before = superseded();
                    sSubmit(t1, true); sSubmit(h2, true); // [h2, t1]
                    sd.kickSwapQueue(); settle();
                    expect("a timed move is never drained", superseded() == before && ss.curLayerState[3].active);
                    sd.gopTimedPresent = sd.vsyncWantedFlag = false;
                }
                {
                    // A timed move behind the newest hide still runs, so the older hide that follows it
                    // must keep its cursor part. Only a newer visible cursor may cancel that hide.
                    show(145);
                    sd.gopTimedPresent = sd.vsyncWantedFlag = true;
                    sd.vsyncPllAnchor = mach_absolute_time();
                    auto t1 = move(146); auto x2 = mixed(9, 8, 0, &sBack, nullptr); auto h3 = cursorOff();
                    const uint64_t due = sd.vsyncPllAnchor;
                    std::memcpy(t1.raw + kRequestSwapInfoA, &due, sizeof(due));
                    sSubmit(t1, false); sSubmit(x2, false); sSubmit(h3, true); // [h3, t1, x2]
                    sd.kickSwapQueue(); settle();
                    expect("an older hide behind a timed move still hides",
                           !ss.curLayerState[3].active && ss.slots[ss.shownSlots[0]].surface == &sBack);
                    sd.gopTimedPresent = sd.vsyncWantedFlag = false;
                }
                {
                    // An even older hide, still queued with content, must not let the move in between flash.
                    show(148);
                    auto x1 = mixed(9, 8, 0, &sFront, nullptr); auto s2 = move(149); auto h3 = cursorOff();
                    ss.cursorTurn = false;
                    sSubmit(x1, false); sSubmit(s2, true); sSubmit(h3, true); // [h3, s2, x1]
                    sd.kickSwapQueue();
                    assert(sd.current == &h3);
                    sTick();
                    bool flashed = ss.curLayerState[3].active;
                    for (unsigned n = 0; n < 20 && (sd.head || sd.latchRequest || ss.drainContinuationArmed); ++n) {
                        done[0] = target[0]; done[1] = target[1];
                        if (!sd.transferred && sd.head) sd.kickSwapQueue();
                        sTick();
                        flashed |= ss.curLayerState[3].active;
                    }
                    settle();
                    expect("a move between two hides never flashes", !flashed);
                    expect("content of the older hide still shows", ss.slots[ss.shownSlots[0]].surface == &sFront);
                }
                show(150);
            }
            std::fflush(stdout);
            assert(!failed13);
            std::puts("PASS sched 13: background, layer-off, partial and empty content commute with cursor moves");
        }
        sd.stopQueue();
        for (auto *mem : {&sVidA, &sVidB, &sNewA, &sNewB})
            assert(!mem->prepared && mem->prepareCount == mem->completeCount && mem->retains == 1);
    }

    for (auto *mem : {&sA, &sB, &sUbwcComp, &sCurA, &sCurB})
        assert(!mem->prepared && mem->prepareCount == mem->completeCount && mem->retains == 1);
}
