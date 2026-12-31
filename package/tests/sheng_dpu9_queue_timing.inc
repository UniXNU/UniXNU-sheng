// SPDX-License-Identifier: BSD-2-Clause-Patent
    // The legacy phase-1 record and v1 cumulative measurements refer to the
    // same validation, submission and confirmed latch even after a retry.
    Phase1DisplayLatchRecord records[kPhase1LatchRingCap]{};
    IOLock phaseLock{};
    gPhase1LatchLock = &phaseLock;
    gPhase1LatchRing = records;
    d.phase1 = true;
    auto timingClear = [&] {
        assert(!d.obsValidatedUs && !d.pendingFlipSubmitUs && !d.pendingFenceWaitUs);
        assert(!d.pendingE1.valid && !d.pendingE1.fenceWaitUs);
    };
    auto record = [&] () -> const Phase1DisplayLatchRecord & {
        assert(gPhase1LatchWritten);
        return records[(gPhase1LatchWritten-1) % kPhase1LatchRingCap];
    };
    const auto start = snapshot();
    const auto validation = gNowUs;
    ++target[0]; submit(desk); d.kickSwapQueue();
    const auto initialSlow = native_legacy_direct[12];
    gNowUs += 249999; d.fenceTick(false);
    assert(native_legacy_direct[12] == initialSlow && !d.current);
    ++gNowUs; d.fenceTick(false); d.fenceTick(false);
    assert(native_legacy_direct[12] == initialSlow+1 && !d.current && d.fenceFor == &desk);
    done[0] = target[0]; d.fenceTick(true);
    assert(d.current == &desk && d.pendingFenceWaitUs == 250000);
    tick(173); empty(); timingClear();
    auto stats = snapshot();
    assert(stats[0] == start[0]+1 && stats[13] == start[13]+1);
    assert(stats[19]-start[19] == 250000 && stats[20]-start[20] == 173 && stats[21]-start[21] == 250173);
    assert(record().validated_us == validation && record().flip_submit_us == validation+250000);
    assert(record().latch_confirm_us == validation+250173 && record().fence_wait_us == 250000);
    // Background-only programming bypasses gpuWroteLayers entirely.
    OSObject *none[4]{};
    auto bg = makeMlReq(none, rect, rect, 0x8000000fu, 0x8000000fu, 0xff445566, 1024, 768);
    const auto bgStamp = gNowUs;
    submit(bg); gNowUs += 37; d.kickSwapQueue();
    assert(d.current == &bg && !d.pendingFenceWaitUs && !d.pendingE1.valid);
    tick(303); empty(); timingClear();
    auto afterBg = snapshot();
    assert(afterBg[15] == stats[15]+1 && afterBg[25]-stats[25] == 37);
    assert(afterBg[26]-stats[26] == 303 && afterBg[27]-stats[27] == 340);
    assert(record().validated_us == bgStamp && record().flip_submit_us == bgStamp+37 && !record().fence_wait_us);
    gB.presentForceFail = true;
    submit(bg); d.kickSwapQueue(); empty(); timingClear();
    assert(snapshot()[18] == afterBg[18]+1);
    gB.presentForceFail = false;
    submit(first); d.kickSwapQueue(); tick(); empty();
    assert(!record().fence_wait_us);
    d.phase1 = false;
    gPhase1LatchLock = nullptr; gPhase1LatchRing = nullptr;
    std::puts("PASS 37-word snapshot, 250 ms producer wait, phase-1 timing, background and zero wait");

    for (unsigned delay : {49999u, 50000u, 50001u}) for (bool poll : {false, true}) {
        const auto late = native_legacy_direct[3];
        auto move = frame(8, x++);
        submit(move); d.kickSwapQueue();
        const auto prev = d.shownSlot, armed = d.pendingSlot;
        gNowUs += delay;
        if (poll) {
            d.latchTick(); d.latchTick();
            assert(d.current == &move && d.isSlotPinned(prev) && d.isSlotPinned(armed));
            assert(native_legacy_direct[3] == late + (delay >= 50000));
        }
        tick(0); empty(); timingClear();
        assert(native_legacy_direct[3] == late + (delay >= 50000));
    }
    for (bool crossed : {false, true}) {
        auto move = frame(8, x++);
        const auto late = native_legacy_direct[3];
        submit(move); d.kickSwapQueue();
        gNowUs += crossed ? 50000 : 49999; d.latchTick();
        d.sleeping = true; d.latchTick();
        assert(d.latchSuspended && d.current == &move && d.wakePollArmed);
        gNowUs += 600000; d.sleeping = false; d.wakePollTick();
        gNowUs += 49999; d.latchTick();
        assert(native_legacy_direct[3] == late + crossed);
        ++gNowUs; d.latchTick(); tick(); empty();
        assert(native_legacy_direct[3] == late+1);
    }
    std::puts("PASS direct/pending 49999/50000/50001 us, repeated poll, suspend/restart, one late per flip");
    const unsigned bounds[] = {100,250,500,1000,2000,4000,8000,16000,16001};
    for (unsigned bin = 0; bin < 9; ++bin) {
        auto move = frame(8, x++);
        const auto old = snapshot();
        submit(move); gNowUs += 17; d.kickSwapQueue(); tick(bounds[bin]-17); empty();
        const auto now = snapshot();
        assert(now[22]-old[22] == 17 && now[23]-old[23] == bounds[bin]-17 && now[24]-old[24] == bounds[bin]);
        for (unsigned i = 0; i < 9; ++i) assert(now[28+i]-old[28+i] == (i == bin));
    }
    std::puts("PASS cursor histogram inclusive bounds and overflow");
