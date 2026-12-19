// SPDX-License-Identifier: BSD-2-Clause-Patent
// The NT36532E panel's bias across sleep (ShengPanelPower.h; HANDOFF TODO-3.3). kern.unixnu_panel_bias_sleep (default 0): 1 cuts the
// panel's AVDD/AVEE once it is in SLEEP_IN for a platform sleep, 2 at every screen-off standby. ShengDisplayStandby.cpp calls
// sheng_panel_power_off after its SLEEP_IN and the timing engines' stop, and sheng_panel_power_on on the wake before its sleep-out,
// handing over its command DMA to send the init sequence. This file is the only one that drives the rails (TLMM GPIO 30 and 31) and
// the panel reset (GPIO 133); it does only when the boot loader left each of them a GPIO output. The touch controller in the TDDI
// loses its firmware with the bias: TouchProbe's post-wake check reloads it. State is on the heap (the kernel's __DATA is short of
// room); the pins are mapped when the control is first set.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <mach/mach_time.h>
extern "C" {
#include "ShengPanelPower.h"
#include "TouchBoard.h"
}

extern "C" {
volatile uint32_t sheng_panel_bias_sleep;
}

namespace {
// stats: [0] bias cuts, [1] cold power-ups, [2] init sequences sent whole, [3] init sequences that failed, [4] the failing packet
// (index from 1: commands before the PPS, the PPS, then after), [5] pins refused (not a GPIO output), [6] last power-up ms,
// [7] PPS answer.
struct PanelPower {
    IOMemoryMap *map[3];
    uintptr_t va[3];
    bool ready;
    int state;   // ShengPanelPowerState (0 = Ready at boot)
    uint32_t stats[8];
};
PanelPower *gPanel;
const uint32_t kPins[3] = {SHENG_PANEL_AVDD_GPIO, SHENG_PANEL_AVEE_GPIO, SHENG_PANEL_RESET_GPIO};

volatile uint32_t *pinReg(unsigned which, uint32_t offset) {return reinterpret_cast<volatile uint32_t *>(gPanel->va[which] + offset);}

void drive(unsigned which, unsigned level) {
    *pinReg(which, 4) = level ? 2u : 0u;   // IO bit 1: the output level
    __asm__ volatile("dsb sy" ::: "memory");
}

void delayUs(uint32_t us) {
    if (us >= 1000) IOSleep(us / 1000);
    if (us % 1000) IODelay(us % 1000);
}

void runPlan(int on) {
    ShengPanelStep steps[16];
    const unsigned n = sheng_panel_power_plan(on, steps, 16);
    for (unsigned i = 0; i < n; ++i) {
        switch (steps[i].what) {
        case ShengPanelAvdd: drive(0, steps[i].level); break;
        case ShengPanelAvee: drive(1, steps[i].level); break;
        case ShengPanelReset: drive(2, steps[i].level); break;
        default: delayUs(steps[i].us); break;
        }
    }
}

int setUp() {
    if (gPanel && gPanel->ready) return 0;
    if (!gPanel) {
        gPanel = static_cast<PanelPower *>(IOMallocZero(sizeof(PanelPower)));
        if (!gPanel) return -1;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (gPanel->map[i]) continue;
        IODeviceMemory *memory = IODeviceMemory::withRange(TB_TLMM_BASE + uint64_t(kPins[i]) * TB_GPIO_STRIDE, TB_GPIO_STRIDE);
        gPanel->map[i] = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        gPanel->va[i] = gPanel->map[i] ? static_cast<uintptr_t>(gPanel->map[i]->getVirtualAddress()) : 0;
        if (!gPanel->va[i]) return -3;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (!sheng_panel_pin_is_output(*pinReg(i, 0))) {gPanel->stats[5] = gPanel->stats[5] + 1; return -2;}
    }
    gPanel->ready = true;
    return 0;
}
}  // namespace

// kern.unixnu_panel_bias_sleep: a read returns the value; a set returns 0, -1 without memory, -2 a bad value or a pin that is not a GPIO
// output, -3 a map that failed. Turning it off with the bias off leaves the panel to the next wake, which powers it up.
extern "C" int sheng_panel_power_control(int set, int value) {
    if (!set) return static_cast<int>(__atomic_load_n(&sheng_panel_bias_sleep, __ATOMIC_ACQUIRE));
    if (!sheng_panel_bias_valid(value)) return -2;
    if (value) {
        const int rc = setUp();
        if (rc) return rc;
    }
    __atomic_store_n(&sheng_panel_bias_sleep, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

// Whether a standby entered now (system_sleep: for a platform sleep) should take the bias off.
extern "C" int sheng_panel_power_wanted(int system_sleep) {
    const int control = static_cast<int>(__atomic_load_n(&sheng_panel_bias_sleep, __ATOMIC_ACQUIRE));
    return gPanel && gPanel->ready && sheng_panel_state_rails_on(gPanel->state) && sheng_panel_bias_cut(control, system_sleep);
}

extern "C" int sheng_panel_power_is_off(void) {return gPanel && !sheng_panel_state_rails_on(gPanel->state);}
extern "C" int sheng_panel_power_needs_init(void) {return gPanel && sheng_panel_state_needs_init(gPanel->state);}

// After SLEEP_IN, 120 ms and the timing engines stopped: reset asserted, AVEE off, AVDD off.
extern "C" int sheng_panel_power_off(void) {
    if (!gPanel || !gPanel->ready || !sheng_panel_state_rails_on(gPanel->state)) return -1;
    runPlan(0);
    gPanel->state = sheng_panel_state_after_off(gPanel->state);
    gPanel->stats[0] = gPanel->stats[0] + 1;
    return 0;
}

// The wake, before the sleep-out: the rails and the reset pulses, then every init packet through send (ShengDisplayStandby's command
// DMA in LP mode; it returns 0 when both links sent it). Returns 0 only when the full init sequence succeeded; on failure the rails
// stay on in ShengPanelStateUninited so callers never treat an uninitialized panel as ready.
extern "C" int sheng_panel_power_on(int (*send)(void *ctx, const uint8_t *packet, uint32_t bytes), void *ctx) {
    if (!gPanel || !send) return -1;
    if (!sheng_panel_state_needs_init(gPanel->state)) return 0;
    const uint64_t t0 = mach_absolute_time();
    runPlan(1);
    gPanel->state = ShengPanelStateUninited;
    gPanel->stats[1] = gPanel->stats[1] + 1;
    uint8_t packet[4 + 128];
    int failed = 0;
    unsigned index = 0;
    for (unsigned i = 0; i < SHENG_NT36532E_PRE_PPS && !failed; ++i) {
        const ShengPanelCmd &c = sheng_nt36532e_pre_pps[i];
        const size_t bytes = sheng_dsi_pack_packet(0, sheng_dsi_data_type(c.len), c.bytes, c.len, 1, packet, sizeof packet);
        ++index;
        if (!bytes || send(ctx, packet, static_cast<uint32_t>(bytes))) failed = static_cast<int>(index);
    }
    if (!failed) {
        uint8_t reg91[17], reg92[3];
        const int rc = sheng_nt36532e_dsc_regs(reg91, reg92);
        const size_t b91 = rc ? 0 : sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_LONG_WRITE, reg91, sizeof reg91, 1, packet, sizeof packet);
        ++index;
        if (!b91 || send(ctx, packet, static_cast<uint32_t>(b91))) failed = static_cast<int>(index);
        if (!failed) {
            const size_t b92 = sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_DCS_LONG_WRITE, reg92, sizeof reg92, 1, packet, sizeof packet);
            ++index;
            if (!b92 || send(ctx, packet, static_cast<uint32_t>(b92))) failed = static_cast<int>(index);
        }
    }
    if (!failed) {
        uint8_t pps[128];
        const int rc = sheng_nt36532e_pps(pps);
        gPanel->stats[7] = static_cast<uint32_t>(rc);
        const size_t bytes = rc ? 0 : sheng_dsi_pack_packet(0, SHENG_MIPI_DSI_PPS, pps, 128, 1, packet, sizeof packet);
        ++index;
        if (!bytes || send(ctx, packet, static_cast<uint32_t>(bytes))) failed = static_cast<int>(index);
    }
    for (unsigned i = 0; i < SHENG_NT36532E_POST_PPS && !failed; ++i) {
        const ShengPanelCmd &c = sheng_nt36532e_post_pps[i];
        const size_t bytes = sheng_dsi_pack_packet(0, sheng_dsi_data_type(c.len), c.bytes, c.len, 1, packet, sizeof packet);
        ++index;
        if (!bytes || send(ctx, packet, static_cast<uint32_t>(bytes))) failed = static_cast<int>(index);
    }
    gPanel->state = sheng_panel_state_after_on(failed ? -failed : 0);
    if (failed) {
        gPanel->stats[3] = gPanel->stats[3] + 1;
        gPanel->stats[4] = static_cast<uint32_t>(failed);
    } else {
        gPanel->stats[2] = gPanel->stats[2] + 1;
    }
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    gPanel->stats[6] = static_cast<uint32_t>(ns / 1000000ull);
    return -failed;
}

extern "C" int sheng_panel_power_stats(uint32_t out[8]) {
    if (!gPanel) return 0;
    for (unsigned i = 0; i < 8; ++i) out[i] = gPanel->stats[i];
    return 1;
}
