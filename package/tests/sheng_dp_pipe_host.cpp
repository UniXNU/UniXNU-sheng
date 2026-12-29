// SPDX-License-Identifier: BSD-2-Clause-Patent
// The production pipe code of ShengDp.cpp against the part of the DPU that matters when the mode changes: registers are double buffered,
// and a block takes its new values only when a CTL flush names that block. Built by scripts/check-sheng-dp-pipe-host.py.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <vector>
#include "../ShengDpCore.h"

struct IOMemoryMap;
struct IOLock {int depth;};
typedef void (*ShengDpHotplugCb)(bool, void *);
typedef void (*ShengDpHotplugRefCb)(void *);
#include "sheng-dp-types.inc"

static unsigned checks;
#define CHECK(x) do {++checks; if (!(x)) {std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1);}} while (0)

static constexpr uintptr_t kMdss = 0x10000000, kDp = 0x20000000;
static std::map<uint32_t, uint32_t> reg;            // what software wrote
static bool latchStopped;                           // whether a flush lands while the timing engine is off
static bool timing;
static uint32_t pending, pendingMerge;
static struct {uint32_t merge, fetch, lm4, lm5, lm5Split, lm5Out;} live;   // what the hardware uses
static void latch() {
    if ((pending & SHENG_DPU_FLUSH_MERGE3D) && (pendingMerge & (1u << 2))) live.merge = reg[SHENG_DPU_MERGE3D2 + 4];
    if (pending & SHENG_DPU_FLUSH_LM4) live.lm4 = reg[SHENG_DPU_CTL1 + 0x0c8];
    if (pending & SHENG_DPU_FLUSH_LM5) {
        live.lm5 = reg[SHENG_DPU_CTL1 + 0x0cc];
        live.lm5Split = reg[SHENG_DPU_LM5 + 0x000u];
        live.lm5Out = reg[SHENG_DPU_LM5 + 0x004u];
    }
    if (pending & SHENG_DPU_FLUSH_CTL) live.fetch = reg[SHENG_DPU_CTL1 + 0x0fc];
    pending = 0;
}
static void vsync() {
    // SM8550 DPU 9.0 only latches CTL_FLUSH from a running INTF_0 while CTL_INTF_ACTIVE and CTL_INTF_MASTER stay set.
    if (timing && reg[SHENG_DPU_CTL1 + 0x0f4] == 1u && reg[SHENG_DPU_CTL1 + 0x134] == 1u) latch();
}
// Merging two halves with only one of them fetched never completes a line: the interface underruns on every frame.
static bool starved() {return live.merge == 3 && live.fetch != 0x30 && live.fetch != SHENG_HIDPI_FETCH;}

static bool ctlResetStuck, fetchStuck, pixelClkRestoreWorks = true;
static unsigned ctlResetDelay, flushDelay, activeDelay;
static unsigned ctlSwResets, ctlStartWrites, pixelClkRestoreCalls;
static bool cleanupResetSeen, cleanupPeriphSeen, cleanupIntfSeen, cleanupMergeSeen;
static bool cleanupFlushSeen, cleanupStartAfterFlush;
static uint32_t cleanupFlushMask, lastDetachFlushMask;
static unsigned mdssReads, sleepQuiescedLogs, sleepIncompleteLogs;
static void resetCleanupTrace() {
    cleanupResetSeen = cleanupPeriphSeen = cleanupIntfSeen = cleanupMergeSeen = false;
    cleanupFlushSeen = cleanupStartAfterFlush = false;
    cleanupFlushMask = 0u;
    lastDetachFlushMask = 0u;
}
static uint32_t rd32(uintptr_t base, uint32_t off) {
    if (base != kMdss) return 1u;
    ++mdssReads;
    if (off == SHENG_DPU_CTL1 + 0x030u) {
        if (reg[off] & 1u) {
            if (ctlResetStuck) return 1u;
            if (ctlResetDelay) { --ctlResetDelay; return 1u; }
            reg[off] = 0u;
        }
        return 0u;
    }
    if (off == SHENG_DPU_CTL1 + 0x018) return pending;
    if (off == SHENG_DPU_CTL1 + 0x0fc && fetchStuck) return 0x30u;
    if (off == SHENG_DPU_INTF0 + SHENG_DPU_INTF_STATUS) return (timing || activeDelay) ? SHENG_DPU_INTF_STATUS_ACTIVE : 0u;
    return reg[off];
}
static void wr32(uintptr_t base, uint32_t off, uint32_t v) {
    if (base != kMdss) return;
    reg[off] = v;
    if (off == SHENG_DPU_CTL1 + 0x030u && (v & 1u)) {
        CHECK(!timing && !activeDelay); // Reset CTL_1 only after INTF_0 timing and status are inactive.
        reg[SHENG_DPU_CTL1 + 0x014u] = 0u;
        reg[SHENG_DPU_CTL1 + 0x100u] = 0u;
        reg[SHENG_DPU_CTL1 + 0x110u] = 0u;
        reg[SHENG_DPU_CTL1 + 0x128u] = 0u;
        reg[off] = (ctlResetStuck || ctlResetDelay) ? 1u : 0u;
        pending = pendingMerge = 0u;
        cleanupResetSeen = true;
        cleanupPeriphSeen = cleanupIntfSeen = cleanupMergeSeen = cleanupFlushSeen = cleanupStartAfterFlush = false;
        cleanupFlushMask = 0u;
        ++ctlSwResets;
        return;
    }
    if (cleanupResetSeen && !timing) {
        if (off == SHENG_DPU_CTL1 + 0x100u && (v & (1u << 2))) cleanupMergeSeen = true;
        if (off == SHENG_DPU_CTL1 + 0x110u && (v & 1u)) cleanupIntfSeen = true;
        if (off == SHENG_DPU_CTL1 + 0x128u && (v & 1u)) cleanupPeriphSeen = true;
    }
    if (off == SHENG_DPU_CTL1 + 0x01cu && (v & 1u)) {
        ++ctlStartWrites;
        if (cleanupResetSeen && !timing && cleanupFlushSeen) {
            cleanupStartAfterFlush = true;
            if (latchStopped) latch();
            else if (!(pending & SHENG_DPU_FLUSH_DMA4)) pending = 0u;
        }
    }
    if (off == SHENG_DPU_INTF0) timing = v & 1u;
    if (off == SHENG_DPU_CTL1 + 0x018) {
        if (timing && (v & (SHENG_DPU_FLUSH_DMA4 | SHENG_HIDPI_FLUSH))) {
            CHECK(reg[SHENG_DPU_CTL1 + 0x0f4] == 1u && reg[SHENG_DPU_CTL1 + 0x134] == 1u);
            if (reg[SHENG_DPU_CTL1 + 0x0fc] == 0u) {
                lastDetachFlushMask = v;
                // Check the active source pair and both mixers at detach.
                if (live.fetch == SHENG_HIDPI_FETCH) {
                    const uint32_t need = SHENG_HIDPI_FLUSH | SHENG_DPU_FLUSH_LM4 |
                                          SHENG_DPU_FLUSH_LM5 | SHENG_DPU_FLUSH_CTL;
                    CHECK((v & need) == need);
                }
                if (live.fetch == 0x30u) {
                    const uint32_t needDual = SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_DMA5 |
                                              SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_LM5 | SHENG_DPU_FLUSH_CTL;
                    CHECK((v & needDual) == needDual);
                } else if (live.fetch == 0x10u) {
                    const uint32_t needSingle = SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_CTL;
                    CHECK((v & needSingle) == needSingle);
                    CHECK((v & (SHENG_DPU_FLUSH_DMA5 | SHENG_DPU_FLUSH_LM5)) == 0u);
                }
            }
        }
        pending |= v;
        if (v & SHENG_DPU_FLUSH_MERGE3D) pendingMerge = reg[SHENG_DPU_CTL1 + 0x100];
        if (cleanupResetSeen && !timing) {
            cleanupFlushSeen = true;
            cleanupFlushMask = v;
        }
    }
}
static ShengDpState *gDp;
static volatile uint32_t gPanEnSent, gPanEnAcked, gPanEnRetries, gPanRxCount, gPanAckSent;
static volatile uint32_t gPanLastOp, gPanLastLen, gPanLastRes;
static uint32_t sheng_ext_vblank_count(void) { return 0u; }
static uint32_t sheng_ext_underrun_count(void) { return 0u; }
static void sheng_ext_display_stats(uint32_t[12]) {}
static int qcom_ps5169_set_mode(uint8_t, bool, uint16_t *id) {*id = 0x6987; return 0;}
static int qcom_qmp_set_dp_mode(bool, bool, bool) {return 0;}
static void sheng_ext_vblank_enable(bool) {}
static bool native_dpu_ubwc_ready() {return true;}
static uint32_t native_dpu_ubwc_hbb() {return SHENG_DPU_UBWC_DEFAULT_HBB;}
static void IODelay(unsigned) {}
static void IOLockLock(IOLock *l) {CHECK(!l->depth++);}
static void IOLockUnlock(IOLock *l) {CHECK(!--l->depth);}
static void dpTestLog(const char *fmt, ...) {
    if (std::strstr(fmt, "sleep quiesced")) ++sleepQuiescedLogs;
    if (std::strstr(fmt, "sleep quiesce incomplete")) ++sleepIncompleteLogs;
}
#define IOLog(...) dpTestLog(__VA_ARGS__)
static bool dispccEnablePixelClk(ShengDpState *st, uint32_t, uint32_t) {
    ++pixelClkRestoreCalls;
    st->pixelClkOn = pixelClkRestoreWorks;
    return st->pixelClkOn;
}
static bool mapWin(MmioWin &w, uint64_t, uint64_t) {return w.va != 0;}
static std::vector<uint32_t> trains;                // the rates of the link trainings
static bool trainingWorks = true;
static bool dpTrainAt(ShengDpState *st, uint32_t rate, uint8_t, bool) {
    CHECK(!timing);                                 // never under a running timing engine
    trains.push_back(rate); st->linkClkOn = true; st->snap.trained = trainingWorks; if (trainingWorks) st->snap.link_rate_khz = rate;
    return trainingWorks;
}
static bool dpProgramStream(ShengDpState *st, const ShengDpTiming &, bool, bool) {return st->pixelClkOn = true;}
static void dpCtrlMainlinkDisable(ShengDpState *) {}
static void dispccDisableLinkClks(ShengDpState *st) {st->linkClkOn = st->pixelClkOn = false;}
static void dispccDisableAuxClk(ShengDpState *st) {st->auxClkOn = false;}
static void phyPowerOff(ShengDpState *st, bool) {st->phyPowered = false;}
static bool dpcdWriteByte(ShengDpState *, uint32_t, uint8_t) {return true;}
static bool fsaConfigure(ShengDpState *, bool, bool) {return true;}
static void clearSinkInfo(ShengDpState *) {}
static uint64_t nowMs;
static uint64_t mach_absolute_time() {return nowMs * 1000000ull;}
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
static uint8_t dock[8];                             // DPCD 0x200..0x207 as the dock answers now
static bool auxAnswers = true;
static unsigned looks;
static std::function<void()> asleep;                // what happens while the worker sleeps
static bool dpcdRead(ShengDpState *st, uint32_t addr, uint8_t *buf, uint8_t size) {
    CHECK(st->lock->depth == 1 && addr == 0x200 && size == 8 && st->phyAuxReady && !st->systemSleeping);
    ++looks;
    if (auxAnswers) std::memcpy(buf, dock, size);
    return auxAnswers;
}
static void IOSleep(unsigned ms) {
    nowMs += ms;
    if (gDp->dpuStopping && ms == 1) {
        CHECK(gDp->pixelClkOn && gDp->dpuActiveFlag);
        if (timing && pending) {
            if (flushDelay) --flushDelay;
            else vsync();
        }
        if (!timing && activeDelay) --activeDelay;
        return;
    }
    CHECK(gDp->lock->depth == 0);
    if (asleep) asleep();
}
static bool scalerBusy, scalerOwned;
static bool sheng_dpu9_dp_scaler(bool acquire) {
    CHECK(acquire != scalerOwned);
    if (acquire && scalerBusy) return false;
    scalerOwned = acquire;
    return true;
}

#include "sheng-dp-pipe.inc"

static ShengDpTiming timingOf(uint16_t w, uint16_t h, uint32_t khz) {
    ShengDpTiming t = {};
    t.pixel_clock_khz = khz; t.h_active = w; t.h_blank = 160; t.h_front_porch = 48; t.h_sync_width = 32;
    t.v_active = h; t.v_blank = 41; t.v_front_porch = 3; t.v_sync_width = 5; t.refresh_hz = 60;
    return t;
}

static void dockSays(uint8_t sinks, uint8_t lanes, uint8_t align) {const uint8_t v[8] = {sinks, 0, lanes, 0, align, 0, 0, 0}; std::memcpy(dock, v, 8);}

// A 1080p monitor on the HDMI of a dock (2 lanes), set to 720p. The dock pulses HPD because its own output changes.
static void modeChanges() {
    ShengDpTiming fhd = timingOf(1920, 1080, 148500), hd = timingOf(1280, 720, 74250);
    IOLock lock = {};
    ShengDpAltmodeEvent pulse = {}, notice = {};
    pulse.hpd_state = notice.hpd_state = 1; pulse.hpd_irq = 1;
    ShengDpState st;
    const auto plug = [&] {
        st = {}; st.lock = &lock; gDp = &st; asleep = nullptr; auxAnswers = true; looks = 0; nowMs += 60000;
        st.mdss.va = kMdss; st.dpMmio.va = kDp; st.dpLevel = 3; st.phyAuxReady = st.linkClkOn = true;
        st.snap.trained = 1; st.snap.link_rate_khz = 270000; st.snap.link_lanes = 2; st.snap.edid_bytes = 256;
        std::memset(st.edidRaw, 0x5a, sizeof(st.edidRaw));
        st.appliedActive = st.hotplugReported = true;
        dockSays(1, 0x77, 1);
        ShengDpTiming t;
        CHECK(!sheng_dp_get_resume_mode(&t));       // a cable just plugged in has nothing to come back to
        CHECK(sheng_dp_dpu_start(&fhd, 0, 0, true));
    };
    const auto keeps = [&](const ShengDpAltmodeEvent &ev) {
        IOLockLock(&lock); const bool r = dpKeepRunningLocked(&st, ev, false, false); IOLockUnlock(&lock); return r;
    };
    const auto change = [&](const ShengDpTiming &t) {CHECK(sheng_dp_dpu_stop()); CHECK(sheng_dp_dpu_start(&t, 0, 0, true));};

    // The first picture goes out on the link just trained. Every later mode cuts the stream, and a dock then drops the link for good
    // (2279W: lanes=0/0 1.5 s after the change), so the link is trained again at the rate it had.
    trains.clear(); plug(); CHECK(trains.empty());
    change(hd); CHECK(trains == std::vector<uint32_t>({270000}) && !st.dpuRestarting && st.dpuActive);
    CHECK(sheng_dp_dpu_start(&fhd, 0, 0, true) && trains.size() == 2);        // merged plug events: no stop in between
    // A mode the link is too slow for: once, at the higher rate.
    trains.clear(); st.snap.dpcd.max_link_rate_khz = 540000; ShengDpTiming qhd = timingOf(2560, 1440, 241500);
    change(qhd); CHECK(trains == std::vector<uint32_t>({540000}));
    change(hd); CHECK(trains == std::vector<uint32_t>({540000, 540000}));     // and it stays there
    // The training fails: the worker is told to begin again instead of leaving a dark display.
    plug(); trainingWorks = false; sheng_dp_dpu_stop();
    CHECK(!sheng_dp_dpu_start(&hd, 0, 0, true) && st.dirty && !st.dpuRestarting && !st.dpuActive && !keeps(notice));
    trainingWorks = true;

    // The dock has no display for 400 ms, or no lock for 100 ms. The picture must stay, and so the mode.
    for (const bool sink : {false, true}) {
        plug(); change(hd);
        dockSays(sink ? 1 : 0, sink ? 0x11 : 0x77, sink ? 0 : 1);
        const uint64_t t0 = nowMs, bad = sink ? 100 : 400;
        asleep = [&] {if (nowMs - t0 >= bad) dockSays(1, 0x77, 1);};
        CHECK(keeps(pulse) && nowMs - t0 == bad && !st.irqWaitedMs);
    }
    // No lock for longer: only a training helps.
    plug(); dockSays(1, 0, 0);
    {const uint64_t t0 = nowMs; CHECK(!keeps(pulse) && nowMs - t0 == SHENG_DP_LINK_SETTLE_MS);}
    // Nothing wrong: one look, no wait. A notification without a pulse: not even a look.
    plug(); looks = 0;
    CHECK(keeps(pulse) && looks == 1); CHECK(keeps(notice) && looks == 1);
    // The pulse handled between the stop and the start of the change.
    plug(); sheng_dp_dpu_stop(); CHECK(!st.dpuActive && keeps(pulse) && keeps(notice));
    CHECK(sheng_dp_dpu_start(&hd, 0, 0, true) && !st.dpuRestarting);
    // The display is not up for another reason: that is not a change of mode.
    plug(); st.hotplugReported = false; sheng_dp_dpu_stop(); CHECK(!st.dpuRestarting && !keeps(pulse));
    // Other lanes or the plug turned over: always from the start.
    plug(); st.appliedReverse = true; CHECK(!keeps(notice)); st.appliedReverse = false; st.appliedFourLane = true; CHECK(!keeps(notice));

    // The monitor is really gone, or the dock stops answering: given up after the settle time, not later.
    for (const bool answers : {true, false}) {
        plug(); dockSays(0, 0x77, 1); auxAnswers = answers;
        const uint64_t t0 = nowMs;
        CHECK(!keeps(pulse) && nowMs - t0 == SHENG_DP_IRQ_SETTLE_MS && !st.irqWaitedMs);
    }
    // The cable is pulled during the wait: the worker goes to that event at once.
    plug(); dockSays(0, 0, 0);
    {
        const uint64_t t0 = nowMs;
        asleep = [&] {if (nowMs - t0 >= 100) st.dirty = true;};
        CHECK(keeps(pulse) && nowMs - t0 == 100 && st.irqWaitedMs == 100);
        // Had it been a harmless notification, the look goes on with the time that is left.
        st.dirty = false; asleep = nullptr;
        CHECK(!keeps(notice) && nowMs - t0 == SHENG_DP_IRQ_SETTLE_MS && !st.irqWaitedMs);
    }
    // The system goes to sleep during the wait: no AUX access after that.
    plug(); dockSays(0, 0, 0); asleep = [&] {st.systemSleeping = true;};
    looks = 0; CHECK(keeps(pulse) && looks == 1 && !st.irqWaitedMs);

    // The link is lost for good and the same monitor is found again: 720p, not its preferred 1080p.
    ShengDpTiming t = {};
    plug(); change(hd);
    CHECK(sheng_dp_get_resume_mode(&t) && t.h_active == 1280 && t.v_active == 720);
    CHECK(sheng_dp_dpu_start(&t, 0, 0, true) && st.keepResumed);
    nowMs += 500; CHECK(dpMsSince(st.keepSince) == 500 && !sheng_dp_resume_again(st.keepResumed, dpMsSince(st.keepSince)));
    nowMs += SHENG_DP_RESUME_GUARD_MS; CHECK(sheng_dp_resume_again(st.keepResumed, dpMsSince(st.keepSince)));
    change(fhd); CHECK(!st.keepResumed);            // chosen by the user, not brought back
    // Another monitor on the same dock, or a cable that was unplugged: nothing is carried over.
    plug(); change(hd); st.edidRaw[8] ^= 1; CHECK(!sheng_dp_get_resume_mode(&t));
    plug(); change(hd); IOLockLock(&lock); CHECK(teardownDpLocked(&st, false, false, false)); IOLockUnlock(&lock); CHECK(!sheng_dp_get_resume_mode(&t));

    // Hotplug ownership, generation/state tokens, retain/release hooks, owner-qualified clear, and dbg report row.
    {
        plug();
        int ownerA = 1, ownerB = 2;
        unsigned retains = 0, releases = 0, cbCalls = 0;
        bool lastCbPlug = false;
        static unsigned *sRet = nullptr, *sRel = nullptr, *sCb = nullptr;
        static bool *sLastPlug = nullptr;
        static uint64_t sObservedTok = 0;
        sRet = &retains; sRel = &releases; sCb = &cbCalls; sLastPlug = &lastCbPlug;
        auto refRet = [](void *) { ++(*sRet); };
        auto refRel = [](void *) { ++(*sRel); };
        auto hpCb = [](bool p, void *c) {
            ++(*sCb);
            *sLastPlug = p;
            sObservedTok = sheng_dp_hotplug_token(c, p);
        };
        st.hotplugReported = false;
        st.snap.dp_active = 1u;
        st.snap.dpcd_ok = 1u;
        st.snap.edid.valid = 1u;
        st.snap.edid.mode_count = 1u;
        sheng_dp_set_hotplug_cb_ex(hpCb, &ownerA, refRet, refRel);
        CHECK(sheng_dp_hotplug_owner(&ownerA) && !sheng_dp_hotplug_owner(&ownerB));
        CHECK(cbCalls == 1u && lastCbPlug && retains == 1u && releases == 1u);
        const uint64_t plugTok = sObservedTok;
        CHECK(plugTok != 0u && sheng_dp_hotplug_current(&ownerA, true, plugTok));
        CHECK(!sheng_dp_hotplug_current(&ownerA, false, plugTok));
        // Unplug invalidates the earlier plug token so a delayed workloop plug is rejected.
        notifyHotplugUnlocked(&st, false);
        CHECK(cbCalls == 2u && !lastCbPlug && retains == 2u && releases == 2u);
        CHECK(!sheng_dp_hotplug_current(&ownerA, true, plugTok));
        const uint64_t unplugTok = sObservedTok;
        CHECK(unplugTok != 0u && unplugTok != plugTok && sheng_dp_hotplug_current(&ownerA, false, unplugTok));
        // Re-plugging produces a strictly newer token; old unplug token is invalid.
        notifyHotplugUnlocked(&st, true);
        CHECK(cbCalls == 3u && lastCbPlug && !sheng_dp_hotplug_current(&ownerA, false, unplugTok));
        // Owner-qualified clear must NOT clear a successor owner.
        sheng_dp_set_hotplug_cb_ex(hpCb, &ownerB, refRet, refRel);
        CHECK(sheng_dp_hotplug_owner(&ownerB) && !sheng_dp_hotplug_owner(&ownerA));
        sheng_dp_clear_hotplug_cb(&ownerA);
        CHECK(sheng_dp_hotplug_owner(&ownerB));
        sheng_dp_clear_hotplug_cb(&ownerB);
        CHECK(!sheng_dp_hotplug_owner(&ownerB));

        char buf[1024] = {};
        st.pixelClkOn = true;
        st.systemSleeping = false;
        const unsigned readsBefore = mdssReads;
        const size_t nLive = sheng_dp_format_report(buf, sizeof(buf));
        CHECK(nLive > 0u && std::strstr(buf, "dbg ctl1=") != nullptr && mdssReads > readsBefore);

        // When systemSleeping == true or pixelClkOn == false, dbg row MUST NOT touch MDSS MMIO!
        st.systemSleeping = true;
        const unsigned readsSleep = mdssReads;
        std::memset(buf, 0, sizeof(buf));
        const size_t nSleep = sheng_dp_format_report(buf, sizeof(buf));
        CHECK(nSleep > 0u && std::strstr(buf, "dbg q=") != nullptr && std::strstr(buf, "dbg ctl1=") == nullptr);
        CHECK(mdssReads == readsSleep);
        st.systemSleeping = false;
        st.pixelClkOn = false;
        const unsigned readsNoClk = mdssReads;
        std::memset(buf, 0, sizeof(buf));
        const size_t nNoClk = sheng_dp_format_report(buf, sizeof(buf));
        CHECK(nNoClk > 0u && std::strstr(buf, "dbg q=") != nullptr && std::strstr(buf, "dbg ctl1=") == nullptr);
        CHECK(mdssReads == readsNoClk);
        st.pixelClkOn = true;
    }

    // Incomplete sleep quiesce retains pendingTeardown & dpuActiveFlag, logs incomplete (not quiesced),
    // and post-wake dpRunPendingTeardown() finishes cleanup while preserving concurrent dirty reconnect.
    {
        plug();
        st.snap.alt_valid = 1u;
        sleepQuiescedLogs = sleepIncompleteLogs = 0u;
        fetchStuck = true;
        sheng_dp_sleep_quiesce();
        CHECK(st.systemSleeping && st.pendingTeardown && st.dpuActiveFlag);
        CHECK(sleepQuiescedLogs == 0u && sleepIncompleteLogs == 1u);
        // Wake sets dirty=true; pending teardown must finish BEFORE wake rediscovery without consuming dirty.
        sheng_dp_sleep_wake();
        CHECK(!st.systemSleeping && st.wakePending && st.dirty && st.pendingTeardown);
        CHECK(!dpRunPendingTeardown(&st) && st.pendingTeardown && st.dirty && st.dpuActiveFlag);
        fetchStuck = false;
        CHECK(dpRunPendingTeardown(&st) && !st.pendingTeardown && !st.dpuActiveFlag && st.dirty);
        // Clean sleep quiesce logs sleep quiesced and clears pendingTeardown.
        plug();
        sleepQuiescedLogs = sleepIncompleteLogs = 0u;
        sheng_dp_sleep_quiesce();
        CHECK(!st.pendingTeardown && !st.dpuActiveFlag && sleepQuiescedLogs == 1u && sleepIncompleteLogs == 0u);
    }

    // Active DPU with !pixelClkOn blocks flips, invalidates training, avoids inaccessible MMIO if
    // clock restore fails, and completes Stage 1 + Stage 2 stop once pixel clock restoration succeeds.
    {
        plug();
        st.snap.active_mode = fhd;
        st.snap.active_mode_valid = 1u;
        st.pixelClkOn = false;
        CHECK(!dpDpuFlipLocked(&st, 0x1c000000u, fhd.h_active * 4u, 0u, 0u, false, nullptr));
        pixelClkRestoreWorks = false;
        const unsigned readsBefore = mdssReads;
        const unsigned restoreBefore = pixelClkRestoreCalls;
        CHECK(!sheng_dp_dpu_stop());
        CHECK(pixelClkRestoreCalls == restoreBefore + 1u && mdssReads == readsBefore);
        CHECK(st.dpuStopping && !st.dpuDetachSubmitted && !st.snap.trained && st.dpuActiveFlag);
        // sheng_dp_set_mode must refuse live clock reprogram while active DPU stop fails.
        CHECK(!sheng_dp_set_mode(&hd, false));
        // Once pixel clock restoration succeeds, Stage 1 detach + Stage 2 reset complete cleanly.
        pixelClkRestoreWorks = true;
        CHECK(sheng_dp_dpu_stop() && !st.dpuActiveFlag && !st.dpuStopping && !st.dpuDetachSubmitted);
    }
}

static void scaledFlips(ShengDpState &st) {
    constexpr uint32_t va = 0x20000000, ctl = SHENG_DPU_CTL1;
    constexpr uint32_t left = SHENG_HIDPI_VIG2, right = SHENG_HIDPI_VIG3;
    constexpr uint32_t panelFetch = ctl - 0x1000 + 0xfc;
    const ShengDpUbwc ubwc = {1, 233472, 20480, 320, 59215872};
    const auto scale = [&](bool compressed, uint32_t bytes) {
        return dpDpuFlipLocked(&st, va, 20480, 3840, 2160, false,
                               compressed ? &ubwc : nullptr, 5120, 2880, bytes);
    };
    // The internal panel owns VIG0/1. Reject a conflict before queuing a flush.
    reg[panelFetch] = 1u << 18;
    CHECK(!scale(false, 58982400) && !pending && !st.scaled);
    reg[panelFetch] = 3u << 16;
    CHECK(!scale(false, 58982399) && !pending && !st.scaled);
    CHECK(!scalerOwned);
    scalerBusy = true; // CTL0 has an incoming route even with a clear live fetch mask.
    CHECK(!scale(false, 58982400) && !pending && !st.scaled && !scalerOwned);
    scalerBusy = false;
    CHECK(scale(false, 58982400) && st.scaled && scalerOwned);
    CHECK(live.fetch == 0x30 && (pending & SHENG_HIDPI_FLUSH) == SHENG_HIDPI_FLUSH);
    vsync();
    CHECK(!starved() && live.fetch == SHENG_HIDPI_FETCH && !live.lm4 && !live.lm5);
    CHECK(reg[ctl + 0x10] == SHENG_HIDPI_LAYER && reg[ctl + 0x24] == SHENG_HIDPI_LAYER);
    CHECK(reg[left + SHENG_DPU_SSPP_SRC_XY] == 0 && reg[right + SHENG_DPU_SSPP_SRC_XY] == 2560);
    CHECK(reg[left + SHENG_DPU_SSPP_OUT_XY] == 0 && reg[right + SHENG_DPU_SSPP_OUT_XY] == 1920);
    for (const auto base : {left, right}) {
        CHECK(reg[base + 0xa10] == 2796202 && reg[base + 0xa14] == 2796202);
        CHECK(reg[base + 0xa40] == ((2880u << 16) | 2560u));
        CHECK(reg[base + 0xa48] == ((2160u << 16) | 1920u));
    }
    CHECK(scale(true, ubwc.total_bytes) && st.dpuUbwcActive);
    vsync();
    CHECK(reg[right + SHENG_DPU_SSPP_SRC0_ADDR] == va + ubwc.pixel_offset);
    CHECK(reg[left + SHENG_DPU_SSPP_SRC2_ADDR] == va);
    CHECK(dpDpuFlipLocked(&st, va, 15360, 3840, 2160, false, nullptr));
    vsync();
    CHECK(!starved() && !st.scaled && live.fetch == 0x30 && live.lm4 == 0x22 && live.lm5 == 0x22);
    CHECK(scale(false, 58982400));
    vsync();
    CHECK(reg[panelFetch] == (3u << 16));
}

int main() {
    const ShengDpTiming single = timingOf(2560, 1440, 241500), dual = timingOf(3840, 2160, 594000);
    IOLock lock = {};
    const uint32_t kCleanupFlush = SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_LM5 |
        SHENG_DPU_FLUSH_MERGE3D | SHENG_DPU_FLUSH_PERIPH | SHENG_DPU_FLUSH_INTF | SHENG_DPU_FLUSH_CTL;
    for (const bool stoppedFlushLands : {false, true}) {
        latchStopped = stoppedFlushLands;
        reg.clear(); timing = false; pending = 0; live = {};
        ctlResetStuck = fetchStuck = false;
        ctlResetDelay = flushDelay = activeDelay = 0;
        ShengDpState st = {};
        st.lock = &lock; gDp = &st; st.mdss.va = kMdss; st.dpMmio.va = kDp; st.snap.trained = 1;
        st.snap.link_rate_khz = 540000; st.snap.link_lanes = 4; st.linkClkOn = true;
        const auto start = [&](const ShengDpTiming &t) {
            CHECK(dpDpuStartLocked(&st, t, 0x18000000, t.h_active * 4u, false));
            vsync();
            CHECK(!starved());
            CHECK(live.merge == (t.h_active > 2560 ? 3u : 0u) && live.fetch == (t.h_active > 2560 ? 0x30u : 0x10u) && live.lm4);
            CHECK(dpDpuFlipLocked(&st, 0x1a000000, t.h_active * 4u, 0, 0, false, nullptr));
            vsync();
            CHECK(!starved());
        };
        // A dock's HDMI, a 4K monitor on one cable, the dock again.
        start(single);
        activeDelay = 34; // 30 Hz, longer than the old fixed delay
        const auto before = nowMs;
        resetCleanupTrace();
        CHECK(sheng_dp_dpu_stop() && nowMs - before >= 34 && !st.dpuActiveFlag);
        CHECK(lastDetachFlushMask == (SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_CTL));
        const auto prevResets = ctlSwResets, prevStarts = ctlStartWrites;
        start(dual);
        resetCleanupTrace();
        CHECK(sheng_dp_dpu_stop() && !st.dpuDetachLatched && !st.dpuCtlResetPending);
        CHECK(lastDetachFlushMask == (SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_DMA5 |
                                      SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_LM5 | SHENG_DPU_FLUSH_CTL));
        CHECK(ctlSwResets == prevResets + 1 && ctlStartWrites == prevStarts + 2);
        CHECK(cleanupResetSeen && cleanupMergeSeen && cleanupIntfSeen && cleanupPeriphSeen &&
              cleanupFlushSeen && cleanupStartAfterFlush && cleanupFlushMask == kCleanupFlush);
        CHECK(reg[SHENG_DPU_CTL1 + 0x014u] == 0xf0000000u && !reg[SHENG_DPU_CTL1 + 0x0f4u] &&
              !reg[SHENG_DPU_CTL1 + 0x134u] && reg[SHENG_DPU_INTF0 + 0x25cu] == 0x000f000fu);
        if (latchStopped) CHECK(!live.merge && !live.lm4 && !live.lm5 && !live.lm5Split && !live.lm5Out);

        // Stop with INTF_0 already disabled must finish immediately, clear mixer state, and sequence CTL_START after CTL_FLUSH.
        start(single);
        reg[SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN] = 0u;
        timing = false;
        resetCleanupTrace();
        const auto stoppedBefore = nowMs;
        CHECK(sheng_dp_dpu_stop() && nowMs == stoppedBefore && !st.dpuActiveFlag);
        CHECK(cleanupResetSeen && cleanupMergeSeen && cleanupIntfSeen && cleanupPeriphSeen &&
              cleanupFlushSeen && cleanupStartAfterFlush && cleanupFlushMask == kCleanupFlush);
        if (latchStopped) CHECK(!live.merge && !live.lm4 && !live.lm5 && !live.lm5Split && !live.lm5Out);

        // Delayed and stuck CTL_SW_RESET must retain ownership and avoid reissuing reset across retries.
        start(single);
        ctlResetStuck = true;
        const auto stuckResets = ctlSwResets;
        resetCleanupTrace();
        CHECK(!sheng_dp_dpu_stop() && st.dpuStopping && st.dpuDetachLatched && st.dpuCtlResetPending && st.dpuActiveFlag);
        CHECK(!dpDpuFlipLocked(&st, 0x1b000000, single.h_active * 4u, 0, 0, false, nullptr));
        CHECK(!dpQuiesceLinkLocked(&st, true) && st.pixelClkOn && st.dpuActiveFlag);
        CHECK(ctlSwResets == stuckResets + 1);
        ctlResetStuck = false;
        ctlResetDelay = 3;
        CHECK(sheng_dp_dpu_stop() && ctlSwResets == stuckResets + 1 && !st.dpuCtlResetPending &&
              cleanupResetSeen && cleanupMergeSeen && cleanupIntfSeen && cleanupPeriphSeen &&
              cleanupFlushSeen && cleanupStartAfterFlush && cleanupFlushMask == kCleanupFlush &&
              !st.dpuActiveFlag && !st.dpuStopping);

        // Pending detach recovers if INTF_0 becomes disabled externally between retries.
        st.snap.trained = 1;
        start(dual);
        flushDelay = 100;
        CHECK(!sheng_dp_dpu_stop() && st.dpuStopping && !st.dpuDetachLatched && st.dpuActiveFlag);
        reg[SHENG_DPU_INTF0 + SHENG_DPU_INTF_TIMING_EN] = 0u;
        timing = false;
        resetCleanupTrace();
        CHECK(sheng_dp_dpu_stop() && cleanupResetSeen && cleanupMergeSeen && cleanupIntfSeen && cleanupPeriphSeen &&
              cleanupFlushSeen && cleanupStartAfterFlush && cleanupFlushMask == kCleanupFlush &&
              !st.dpuActiveFlag);
        if (latchStopped) CHECK(!live.merge && !live.lm4 && !live.lm5 && !live.lm5Split && !live.lm5Out);
        flushDelay = 0;

        // Stuck fetch pipe retains ownership across stop/quiesce timeout, then succeeds cleanly when unstuck.
        st.snap.trained = 1;
        start(single);
        fetchStuck = true;
        CHECK(!sheng_dp_dpu_stop() && st.dpuStopping && !st.dpuDetachLatched && st.dpuActiveFlag);
        CHECK(!teardownDpLocked(&st, false, false, false) && st.pixelClkOn && st.dpuActiveFlag);
        fetchStuck = false;
        CHECK(sheng_dp_dpu_stop() && !st.dpuActiveFlag && !st.dpuStopping);

        st.snap.trained = 1;
        start(dual);
        scaledFlips(st);
        resetCleanupTrace();
        fetchStuck = true;
        CHECK(!sheng_dp_dpu_stop() && scalerOwned);
        fetchStuck = false;
        CHECK(sheng_dp_dpu_stop() && !scalerOwned);
        CHECK(!reg[SHENG_HIDPI_VIG2 + 0xa04] && !reg[SHENG_HIDPI_VIG3 + 0xa04]);
        CHECK((lastDetachFlushMask & SHENG_HIDPI_FLUSH) == SHENG_HIDPI_FLUSH);
        CHECK(!st.scaled && !st.snap.scaler_width && !st.snap.scaler_height);
        CHECK(cleanupFlushMask == kCleanupFlush);
        // The same without a stop in between, as with a resolution change or merged plug events.
        st.snap.trained = 1;
        start(dual); start(single); start(dual); start(dual); start(single);
    }
    modeChanges();
    std::printf("PASS sheng dp pipe: %u checks\n", checks);
}
