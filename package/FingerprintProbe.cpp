// SPDX-License-Identifier: BSD-2-Clause-Patent
// Side-mounted FPC1020 fingerprint sensor hardware probe for Xiaomi Pad 6S Pro (sheng, SM8550).
// Enabled explicitly with boot argument fingerprint=1 (off by default). Brings up PM8550B L9B (3.3 V)
// via RPMh active TCS 2, pulses TLMM GPIO 41 reset, configures TLMM GPIO 40 IRQ input, and tracks
// rising-edge touch/IRQ events in a read-only diagnostic snapshot.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "AppsSmmuLock.h"
extern "C" {
#include "TouchBoard.h"
#include "QcomRpmh.h"
#include "ShengFingerprint.h"
}

// [0] stage, [1] powered, [2] resets, [3] irq_level, [4] irq_edges, [5] rail_found, [6] last_error, [7] boot_ms
extern "C" { volatile int32_t native_fp_stats[8]; }

namespace {

struct Region { OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0; };
bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(base + reg); }
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint64_t nowMs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }

struct FpHw {
    Region rst, irq, rsc;
    QcomRpmhResource rail;
    QcomRscLayout layout;
    bool railFound;
    ShengFpState state;
};
FpHw gFp;

int hwRailSet(void *ctx, uint32_t mv, uint32_t enable) {
    FpHw *hw = static_cast<FpHw *>(ctx);
    if (!hw->railFound || !hw->rsc.va) return -1;
    AppsSmmuLock tcsOwner; // TCS 2 is shared with audio/USB RPMh active requests
    auto send = [&](uint32_t address, uint32_t value) {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&hw->layout, 2, &address, &value, 1, writes, 16);
        for (unsigned i = 0; i < n; ++i) wr32(hw->rsc.va, 0xd00 + writes[i].offset, writes[i].value);
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&hw->layout, 2, writes, 16);
        for (unsigned i = 0; i < m; ++i) wr32(hw->rsc.va, 0xd00 + writes[i].offset, writes[i].value);
    };
    if (enable) {
        send(hw->rail.address + 8, SHENG_FP_SUPPLY_MODE);
        send(hw->rail.address, mv);
        send(hw->rail.address + 4, 1);
    } else {
        send(hw->rail.address + 4, 0);
    }
    return 0;
}

int hwResetSet(void *ctx, uint32_t high) {
    FpHw *hw = static_cast<FpHw *>(ctx);
    if (!hw->rst.va) return -1;
    wr32(hw->rst.va, 4, high ? (1u << 1) : 0u);
    return 0;
}

int hwIrqRead(void *ctx, uint32_t *level) {
    FpHw *hw = static_cast<FpHw *>(ctx);
    if (!hw->irq.va || !level) return -1;
    *level = rd32(hw->irq.va, 4) & 1u;
    return 0;
}

void hwDelayMs(void *, uint32_t ms) { IOSleep(ms); }

void syncStats() {
    native_fp_stats[0] = gFp.state.stage;
    native_fp_stats[1] = (int32_t)gFp.state.powered;
    native_fp_stats[2] = (int32_t)gFp.state.reset_count;
    native_fp_stats[3] = (int32_t)gFp.state.irq_level;
    native_fp_stats[4] = (int32_t)gFp.state.irq_edges;
    native_fp_stats[5] = gFp.railFound ? 1 : 0;
    native_fp_stats[6] = (int32_t)gFp.state.last_error;
}

bool findRail() {
    constexpr size_t kDbSize = 0x20000;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kDbSize));
    if (!db) return false;
    Region dbw;
    bool ok = false;
    if (mapRegion(0x81c60000ULL, kDbSize, dbw)) {
        for (size_t i = 0; i < kDbSize; i += 4) {
            const uint32_t w = rd32(dbw.va, (uint32_t)i);
            memcpy(db + i, &w, 4);
        }
        ok = qcom_cmd_db_find(db, kDbSize, SHENG_FP_SUPPLY_NAME, &gFp.rail) == 0;
    }
    IOFreeData(db, kDbSize);
    if (!ok || !mapRegion(0x17a20000ULL, 0x10000, gFp.rsc)) return false;
    gFp.layout = qcom_rsc_layout(rd32(gFp.rsc.va, 0));
    gFp.railFound = true;
    return true;
}

void fpThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fingerprint");
    const uint64_t t0 = nowMs();
    if (!findRail()) { gFp.state.stage = -10; syncStats(); return; }
    if (!mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(SHENG_FP_GPIO_RESET), 0x1000, gFp.rst) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(SHENG_FP_GPIO_IRQ), 0x1000, gFp.irq)) {
        gFp.state.stage = -11; syncStats(); return;
    }
    // GPIO 41: output, 2 mA, no pull; GPIO 40: input, no pull.
    wr32(gFp.rst.va, 4, 0);
    wr32(gFp.rst.va, 0, 1u << 9);
    wr32(gFp.irq.va, 0, 0);
    gFp.state.stage = ShengFpStagePinsReady;

    const ShengFpIo io = {&gFp, hwRailSet, hwResetSet, hwIrqRead, hwDelayMs};
    ShengFpStep steps[8];
    const unsigned n = sheng_fp_power_on_program(steps);
    if (sheng_fp_run(&io, &gFp.state, steps, n) != 0) {
        syncStats();
        IOLog("[fingerprint] bring-up failed stage=%d err=%u\n", gFp.state.stage, gFp.state.last_error);
        return;
    }
    native_fp_stats[7] = (int32_t)(nowMs() - t0);
    syncStats();
    char line[160];
    if (sheng_fp_format_status(&gFp.state, line, sizeof line) > 0)
        IOLog("[fingerprint] ready: %s\n", line);

    for (;;) {
        uint32_t lvl = 0;
        if (hwIrqRead(&gFp, &lvl) == 0 && sheng_fp_observe_irq(&gFp.state, lvl, nowMs())) {
            syncStats();
            IOLog("[fingerprint] irq edge=%u\n", gFp.state.irq_edges);
        }
        IOSleep(50);
    }
}

}  // namespace

extern "C" int sheng_fp_status_text(char *out, size_t cap) {
    return sheng_fp_format_status(&gFp.state, out, cap);
}

extern "C" void sheng_fingerprint_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("fingerprint", &enabled, sizeof enabled) || enabled != 1 || native_fp_stats[0]) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(fpThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
