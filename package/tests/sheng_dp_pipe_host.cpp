// SPDX-License-Identifier: BSD-2-Clause-Patent
// The production pipe code of ShengDp.cpp against the part of the DPU that matters when the mode changes: registers are double buffered,
// and a block takes its new values only when a CTL flush names that block. Built by scripts/check-sheng-dp-pipe-host.py.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
static bool starved() {return live.merge == 3 && live.fetch != 0x30;}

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
static std::vector<unsigned> retimer;
static ShengDpState *gDp;
static int qcom_ps5169_set_mode(uint8_t mode, bool, uint16_t *id) {retimer.push_back(mode); *id = 0x6987; return 0;}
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
static bool dpTrainAt(ShengDpState *, uint32_t, uint8_t, bool) {return true;}
static bool dpProgramStream(ShengDpState *st, const ShengDpTiming &, bool, bool) {return st->pixelClkOn = true;}
static void dpCtrlMainlinkDisable(ShengDpState *) {}
static void dispccDisableLinkClks(ShengDpState *st) {st->linkClkOn = st->pixelClkOn = false;}
static void dispccDisableAuxClk(ShengDpState *st) {st->auxClkOn = false;}
static void phyPowerOff(ShengDpState *st, bool) {st->phyPowered = false;}
static bool dpcdWriteByte(ShengDpState *, uint32_t, uint8_t) {return true;}
static bool fsaConfigure(ShengDpState *, bool, bool) {return true;}
static void clearSinkInfo(ShengDpState *) {}
static void notifyHotplugUnlocked(ShengDpState *, bool) {}
#include "sheng-dp-pipe.inc"

static ShengDpTiming timingOf(uint16_t w, uint16_t h, uint32_t khz) {
    ShengDpTiming t = {};
    t.pixel_clock_khz = khz; t.h_active = w; t.h_blank = 160; t.h_front_porch = 48; t.h_sync_width = 32;
    t.v_active = h; t.v_blank = 41; t.v_front_porch = 3; t.v_sync_width = 5; t.refresh_hz = 60;
    return t;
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
        start(dual); dpDpuStopLocked(&st);
        if (latchStopped) CHECK(!live.merge && !live.lm4 && !live.lm5);
        start(single); dpDpuStopLocked(&st);
        // The same without a stop in between, as with a resolution change or merged plug events.
        start(dual); start(single); start(dual); start(dual); start(single);
    }
    std::printf("PASS sheng dp pipe: %u checks\n", checks);
}
