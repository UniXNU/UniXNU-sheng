// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's own 60 Hz mode (ShengPanelRate.h has the stock timing and the sequence). Boot argument panel-hz, absent by default:
// nothing is allocated, no thread runs and no register is touched. panel-hz=60 boots at the boot loader's 120 Hz and switches once the
// compositor's frames reach the panel; panel-hz=120 only enables the run-time switch kern.unixnu_panel_hz. The clients must already be
// paced at 60 Hz (vsync=60): a 120 Hz client would wait for frames the panel no longer shows. ShengDisplayStandby.cpp owns the mapped
// registers and says when they may be touched, and tells this file about a wake or an external display change.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "ShengPanelRate.h"
#include "ShengDisplayStandby.h"

extern "C" {
extern volatile int32_t native_dpu9_stats[8];   // ShengDpu9Backend.cpp: [0] registered, [4] frames latched
boolean_t ml_set_interrupts_enabled(boolean_t enable);
}

namespace {
struct PanelRate {
    IOLock *flips;   // held by a flip while it programs CTL 0, and by a switch until the hardware took it
    IOLock *lock;    // the fields below
    uint32_t want;
    bool recheck, retry, asleep;
    ShengPanelRateState shown;
};
PanelRate *volatile gRate;   // on the heap: the kernel's __DATA is short of room

int enter(void *ctx, int exclusive) {
    if (!sheng_display_live_enter()) return -1;
    if (exclusive) IOLockLock(static_cast<PanelRate *>(ctx)->flips);
    return 0;
}
void leave(void *ctx, int exclusive) {
    if (exclusive) IOLockUnlock(static_cast<PanelRate *>(ctx)->flips);
    sheng_display_live_leave();
}
uint32_t readReg(void *, unsigned block, uint32_t offset) {return sheng_display_live_read(block, offset);}
void writeReg(void *, unsigned block, uint32_t offset, uint32_t value) {sheng_display_live_write(block, offset, value);}
uint64_t nowNs(void *) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}
void delayUs(void *, uint32_t us) {
    if (us >= 1000) IOSleep(us / 1000);
    else IODelay(us);
}
uint32_t irqOff(void *) {return ml_set_interrupts_enabled(FALSE) ? 1u : 0u;}
void irqOn(void *, uint32_t state) {(void)ml_set_interrupts_enabled(state ? TRUE : FALSE);}

void rateThread(void *arg, wait_result_t) {
    PanelRate *g = static_cast<PanelRate *>(arg);
    thread_set_thread_name(current_thread(), "sheng panel rate");
    const ShengPanelRateIo io = {g, enter, leave, readReg, writeReg, nowNs, delayUs, irqOff, irqOn};
    ShengPanelRateState s = {};
    while (native_dpu9_stats[0] != 1 || native_dpu9_stats[4] < 120) IOSleep(500);
    for (;;) {
        IOLockLock(g->lock);
        s.want_hz = g->want;
        if (g->recheck) s.recheck = 1;
        if (g->retry) s.fallback = 0;
        g->recheck = g->retry = false;
        IOLockUnlock(g->lock);

        const uint32_t was = s.hz, checks = s.rechecks;
        const int phase = s.phase, reason = s.reason;
        const uint32_t again = sheng_panel_rate_service(&io, &s);
        if (s.hz != was || s.phase != phase || s.reason != reason || s.rechecks != checks) {
            char row[256];
            sheng_panel_rate_row(&s, row, sizeof row);
            IOLog("%s\n", row);
        }

        IOLockLock(g->lock);
        g->shown = s;
        if (!again && !g->recheck && !g->retry && g->want == s.want_hz) {
            g->asleep = true;
            (void)IOLockSleep(g->lock, g, THREAD_UNINT);
            g->asleep = false;
        }
        IOLockUnlock(g->lock);
        IOSleep(again ? again : 500);   // after an event: let the display settle before measuring it
    }
}

void wake(PanelRate *g) {if (g->asleep) IOLockWakeup(g->lock, g, true);}
}  // namespace

extern "C" void sheng_panel_rate_probe(void) {
    unsigned hz = 0, vsync = 0;
    if (gRate || !PE_parse_boot_argn("panel-hz", &hz, sizeof hz) || (hz != 60 && hz != 120)) return;
    if (!PE_parse_boot_argn("vsync", &vsync, sizeof vsync) || vsync != 60) {
        IOLog("[panel rate] off: panel-hz needs vsync=60 (vsync=%u)\n", vsync);
        return;
    }
    PanelRate *g = static_cast<PanelRate *>(IOMallocZero(sizeof(PanelRate)));
    if (!g) return;
    g->flips = IOLockAlloc();
    g->lock = IOLockAlloc();
    g->want = g->shown.want_hz = hz;
    thread_t thread = nullptr;
    if (!g->flips || !g->lock) {
        if (g->flips) IOLockFree(g->flips);
        if (g->lock) IOLockFree(g->lock);
        IOFree(g, sizeof(PanelRate));
        return;
    }
    __atomic_store_n(&gRate, g, __ATOMIC_RELEASE);
    if (kernel_thread_start(rateThread, g, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

// A flip on CTL 0 (ShengDpu9Backend.cpp) brackets its register writes with these. Null, and free, without panel-hz.
extern "C" IOLock *sheng_panel_rate_flip_lock(void) {
    PanelRate *g = __atomic_load_n(&gRate, __ATOMIC_ACQUIRE);
    return g ? g->flips : nullptr;
}

// After a wake, a standby exit, or an external display coming or going: confirm the rate, and put it back if the registers were lost.
extern "C" void sheng_panel_rate_recheck(void) {
    PanelRate *g = __atomic_load_n(&gRate, __ATOMIC_ACQUIRE);
    if (!g) return;
    IOLockLock(g->lock);
    g->recheck = true;
    wake(g);
    IOLockUnlock(g->lock);
}

// kern.unixnu_panel_hz: a read returns the confirmed rate (0 none yet), a write asks for 60 or 120. -1 without panel-hz, -2 a bad value.
extern "C" int sheng_panel_rate_control(int set, int value) {
    PanelRate *g = __atomic_load_n(&gRate, __ATOMIC_ACQUIRE);
    if (!g) return -1;
    if (set && value != 60 && value != 120) return -2;
    IOLockLock(g->lock);
    const int now = static_cast<int>(g->shown.hz);
    if (set) {
        g->want = static_cast<uint32_t>(value);
        g->retry = true;
        wake(g);
    }
    IOLockUnlock(g->lock);
    return set ? 0 : now;
}

extern "C" unsigned sheng_panel_rate_diag_row(char *row, unsigned size) {
    PanelRate *g = __atomic_load_n(&gRate, __ATOMIC_ACQUIRE);
    if (!g || !row || !size) return 0;
    IOLockLock(g->lock);
    const ShengPanelRateState copy = g->shown;
    IOLockUnlock(g->lock);
    return sheng_panel_rate_row(&copy, row, size);
}
