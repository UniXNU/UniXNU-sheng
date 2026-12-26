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
#include "sheng-dp-types.inc"

static unsigned checks;
#define CHECK(x) do {++checks; if (!(x)) {std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1);}} while (0)

static constexpr uintptr_t kMdss = 0x10000000, kDp = 0x20000000;
static std::map<uint32_t, uint32_t> reg;            // what software wrote
static bool latchStopped;                           // whether a flush lands while the timing engine is off
static bool timing;
static uint32_t pending, pendingMerge;
static struct {uint32_t merge, fetch, lm4, lm5;} live;   // what the hardware uses
static void latch() {
    if ((pending & SHENG_DPU_FLUSH_MERGE3D) && (pendingMerge & (1u << 2))) live.merge = reg[SHENG_DPU_MERGE3D2 + 4];
    if (pending & SHENG_DPU_FLUSH_LM4) live.lm4 = reg[SHENG_DPU_CTL1 + 0x0c8];
    if (pending & SHENG_DPU_FLUSH_LM5) live.lm5 = reg[SHENG_DPU_CTL1 + 0x0cc];
    if (pending & SHENG_DPU_FLUSH_CTL) live.fetch = reg[SHENG_DPU_CTL1 + 0x0fc];
    pending = 0;
}
static void vsync() {if (timing) latch();}
// Merging two halves with only one of them fetched never completes a line: the interface underruns on every frame.
static bool starved() {return live.merge == 3 && live.fetch != 0x30 && live.fetch != SHENG_HIDPI_FETCH;}

static uint32_t rd32(uintptr_t base, uint32_t off) {return base == kMdss ? reg[off] : 1u;}
static void wr32(uintptr_t base, uint32_t off, uint32_t v) {
    if (base != kMdss) return;
    reg[off] = v;
    if (off == SHENG_DPU_INTF0) timing = v & 1u;
    if (off == SHENG_DPU_CTL1 + 0x018) {
        pending |= v;
        if (v & SHENG_DPU_FLUSH_MERGE3D) pendingMerge = reg[SHENG_DPU_CTL1 + 0x100];
        if (!timing && latchStopped) latch();
        else if (!timing && !(v & SHENG_DPU_FLUSH_DMA4)) pending = 0;   // the stop's flush is lost, only the next start counts
    }
}
static ShengDpState *gDp;
static int qcom_ps5169_set_mode(uint8_t, bool, uint16_t *id) {*id = 0x6987; return 0;}
static int qcom_qmp_set_dp_mode(bool, bool, bool) {return 0;}
static void sheng_ext_vblank_enable(bool) {}
static bool native_dpu_ubwc_ready() {return true;}
static uint32_t native_dpu_ubwc_hbb() {return SHENG_DPU_UBWC_DEFAULT_HBB;}
static void IODelay(unsigned) {}
static void IOLockLock(IOLock *l) {CHECK(!l->depth++);}
static void IOLockUnlock(IOLock *l) {CHECK(!--l->depth);}
#define IOLog(...) ((void)0)
static bool mapWin(MmioWin &w, uint64_t, uint64_t) {return w.va != 0;}
static bool waitMask(uintptr_t, uint32_t, uint32_t, uint32_t, unsigned, unsigned) {return true;}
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
static void IOSleep(unsigned ms) {CHECK(gDp->lock->depth == 0); nowMs += ms; if (asleep) asleep();}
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
    const auto change = [&](const ShengDpTiming &t) {sheng_dp_dpu_stop(); CHECK(sheng_dp_dpu_start(&t, 0, 0, true));};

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
    plug(); change(hd); IOLockLock(&lock); teardownDpLocked(&st, false, false, false); IOLockUnlock(&lock); CHECK(!sheng_dp_get_resume_mode(&t));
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
    CHECK(scale(false, 58982400) && st.scaled);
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
    for (const bool stoppedFlushLands : {false, true}) {
        latchStopped = stoppedFlushLands;
        reg.clear(); timing = false; pending = 0; live = {};
        ShengDpState st = {};
        st.lock = &lock; st.mdss.va = kMdss; st.dpMmio.va = kDp; st.snap.trained = 1;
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
        start(single); dpDpuStopLocked(&st);
        start(dual); scaledFlips(st); dpDpuStopLocked(&st);
        CHECK(!st.scaled && !st.snap.scaler_width && !st.snap.scaler_height);
        if (latchStopped) CHECK(!live.merge && !live.lm4 && !live.lm5);
        start(single); dpDpuStopLocked(&st);
        // The same without a stop in between, as with a resolution change or merged plug events.
        start(dual); start(single); start(dual); start(dual); start(single);
    }
    modeChanges();
    std::printf("PASS sheng dp pipe: %u checks\n", checks);
}
