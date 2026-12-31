// SPDX-License-Identifier: BSD-2-Clause-Patent
// sheng's wake sources for macOS platform sleep (boot-arg platform-sleep=1), given to ArmCpu (drivers/ArmCpu, armcpu_sleep_register),
// which calls them on the boot core with interrupts masked while the other cores are off: the lid (TLMM GPIO 171 on the TLMM summary
// interrupt) and the power key (ButtonProbe.cpp, sheng_buttons_sleep_check). The logic is ShengSleep.h's.
// - prepare: saves the 210 pins' INTR_CFG, turns every enable off but the lid's (level high when the lid was closed as the sleep began).
// - should_wake: the lid's level, or the power key's check; a lid read closed has its status cleared, so the summary drops.
// - restore: writes the saved INTR_CFG back. Statuses latched while asleep stay, for their drivers once interrupts are on again.
// A system sleep/wake interest reads the lid as the sleep begins and, after a wake by the lid or the power key, claims the wake and asks
// the power manager for user activity, so that the system wakes fully (display on) rather than dark; it logs the wake and ArmCpu's
// counters ("sheng sleep:").
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <stdarg.h>
#include <string.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMessage.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
extern "C" {
#include "ShengSleep.h"
#include "TouchBoard.h"
#include "QcomSleepStats.h"
#include "ShengPmgr.h"
}
#include "ShengPowerPolicy.h"

// ArmCpuSleep.h's layout, declared here: the board does not build against the driver's headers.
struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t intid);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
struct armcpu_sleep_stats {
    uint32_t phase, entries, spurious, last_intid, last_reason, cpu_off_failures;
    uint64_t asleep_ticks;
    uint32_t masked, ticks, unarmed;
};
// ArmCpuSleep.h's ARMCPU_SLEEP_BOARD_SIZE and ARMCPU_SLEEP_STATS_SIZE, which its host test checks on the driver's side.
static_assert(sizeof(armcpu_sleep_board) == 56, "armcpu_sleep_board differs from ArmCpuSleep.h");
static_assert(sizeof(armcpu_sleep_stats) == 48, "armcpu_sleep_stats differs from ArmCpuSleep.h");
extern "C" int armcpu_sleep_register(const struct armcpu_sleep_board *) __attribute__((weak_import));
extern "C" volatile struct armcpu_sleep_stats armcpu_sleep_stats __attribute__((weak_import));
extern "C" int sheng_buttons_sleep_check(void) __attribute__((weak_import));   // ButtonProbe.cpp
extern "C" void sheng_wifi_awdl_sleep_quiesce(void) __attribute__((weak_import));   // WifiAwdl.cpp
extern "C" void sheng_wifi_sleep_radio(int sleeping) __attribute__((weak_import));          // WifiNet.cpp
extern "C" void sheng_als_sleep_quiesce(int sleeping) __attribute__((weak_import));         // ShengAls.c
extern "C" void sheng_orient_sleep_quiesce(int sleeping) __attribute__((weak_import));      // ShengOrient.c
extern "C" void sheng_display_standby_sleep_quiesce(void) __attribute__((weak_import));   // ShengDisplayStandby.cpp
extern "C" void sheng_display_standby_wake_async(void) __attribute__((weak_import));      // ShengDisplayStandby.cpp
extern "C" void sheng_backlight_reconcile_wake(uint32_t wake_gen) __attribute__((weak_import)); // AppleARMBacklight.cpp
extern "C" void sheng_keyboard_blank_changed(void) __attribute__((weak_import));                 // KeyboardProbe.cpp
extern "C" void sheng_keyboard_sleep_quiesce(void) __attribute__((weak_import));                 // KeyboardProbe.cpp
extern "C" void sheng_dp_sleep_quiesce(void) __attribute__((weak_import));                // ShengDp.cpp
extern "C" void sheng_dp_sleep_wake(void) __attribute__((weak_import));                   // ShengDp.cpp
// Forward-declare hidden weak defaults defined at bottom of this file (after sleepWake()) so
// source-order checks comparing sheng_dp_sleep_quiesce() against sheng_display_standby_sleep_quiesce()
// observe the sleep sequence order. Strong definitions override automatically at link time.
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_display_standby_sleep_quiesce_gen(uint32_t sleep_gen);
extern "C" __attribute__((weak, visibility("hidden"))) uint32_t sheng_display_standby_wake_gen(void);
extern "C" void boot_reset_watchdog_ping(void) __attribute__((weak_import));   // BootReset.c
extern "C" int boot_reset_watchdog_sleep_suspend(void) __attribute__((weak_import));   // BootReset.c
extern "C" void boot_reset_watchdog_sleep_resume(void) __attribute__((weak_import));   // BootReset.c
extern "C" int armcpu_sleep_register_deep(int (*)(void), void (*)(void)) __attribute__((weak_import));   // ArmCpu
extern "C" int armcpu_sleep_psci_control(int set, uint32_t value) __attribute__((weak_import));          // ArmCpu
extern "C" int armcpu_sleep_wake_after_control(int set, uint32_t seconds) __attribute__((weak_import));  // ArmCpu
extern "C" volatile int32_t armcpu_psci[4] __attribute__((weak_import));                                 // ArmCpu
extern "C" volatile int32_t armcpu_psci_osi[3] __attribute__((weak_import));                             // ArmCpu
extern "C" volatile uint32_t armcpu_sleep_deep[8] __attribute__((weak_import));                           // ArmCpu
extern "C" volatile uint32_t armcpu_sleep_deep_gicd[2] __attribute__((weak_import));                     // ArmCpu
extern "C" volatile uint32_t armcpu_gic_boot[8] __attribute__((weak_import));                            // ArmCpu
extern "C" void qcom_pmgr_boot_init(void) __attribute__((weak_import));                                 // QcomPmgr.cpp
extern "C" void qcom_pmgr_sleep_prepare(int lid_closed) __attribute__((weak_import));                   // QcomPmgr.cpp
extern "C" void qcom_pmgr_sleep_restore(void) __attribute__((weak_import));                             // QcomPmgr.cpp
extern "C" void qcom_pmgr_platform_sleep_enter(void) __attribute__((weak_import));                      // QcomPmgr.cpp
extern "C" void qcom_pmgr_platform_sleep_exit(void) __attribute__((weak_import));                       // QcomPmgr.cpp
extern "C" {extern volatile int32_t native_buttons_stats[10] __attribute__((weak_import));}
extern "C" {extern volatile int32_t native_keyboard_stats[17] __attribute__((weak_import));}
// [0] stage (1 probing, 2 registered, negatives: the step that failed), [1] sleeps, [2] lid wakes, [3] power wakes, [4] lid reads closed
// while asleep, [5] last registration answer, [6] will-sleep notifications, [7] has-powered-on notifications
extern "C" {
volatile int32_t sheng_sleep_stats[8];
// 1 between kIOMessageSystemWillSleep and kIOMessageSystemHasPoweredOn/WillNotSleep so board governor threads quiesce MMIO/RPMh/HFI.
volatile uint32_t sheng_system_sleeping;
}

namespace {
// Strictly PM-owned sleep generation counter (monotonic non-zero) and packed 64-bit atomic state
// combining active_sleep_gen (upper 32, 0 while awake) with pending_intent_gen (lower 32).
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
volatile uint32_t gSleepGenSeq;
#endif
volatile uint64_t gSleepGenState;
volatile uint32_t gLidLatestClosed;

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
uint32_t nextSleepGen() {
    uint32_t prev = __atomic_load_n(&gSleepGenSeq, __ATOMIC_ACQUIRE);
    for (;;) {
        const uint32_t next = sheng_sleep_gen_next(prev);
        if (__atomic_compare_exchange_n(&gSleepGenSeq, &prev, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return next;
        }
    }
}
#endif
}  // namespace

extern "C" void sheng_sleep_note_lid_state(bool closed) {
    // Record generation-scoped wake intent atomically without mutating PM-owned sheng_system_sleeping.
    __atomic_store_n(&gLidLatestClosed, closed ? 1u : 0u, __ATOMIC_RELEASE);
    const int wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL) ? 1 : 0;
    uint64_t prev = __atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE);
    for (;;) {
        const int curClosed = __atomic_load_n(&gLidLatestClosed, __ATOMIC_ACQUIRE) != 0u ? 1 : 0;
        const uint64_t next = sheng_sleep_state_after_lid(prev, curClosed, wakeOnLid);
        if (next == prev) return;
        if (__atomic_compare_exchange_n(&gSleepGenState, &prev, next, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (!curClosed && __atomic_load_n(&gLidLatestClosed, __ATOMIC_ACQUIRE) != 0u) {
                prev = __atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE);
                continue;
            }
            return;
        }
    }
}

namespace {
constexpr uint32_t kIo = 0x4, kIntrCfg = 0x8, kIntrStatus = 0xc;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
constexpr IOOptionBits kWakeEventSource = 0x1;   // kIOPMWakeEventSource (IOPMPrivate.h)
#endif

IOMemoryMap *gTlmmMap;
uintptr_t gTlmm;
uint32_t gSaved[SHENG_SLEEP_GPIO_COUNT], gAsleep[SHENG_SLEEP_GPIO_COUNT];
volatile int gLidClosedAtSleep;
volatile int gSleepLidWakeArmed;   // lid was closed when this sleep began, or has been seen closed during it
volatile int gSource;   // sheng_wake_source of the last wake
const uint32_t kWakeSpis[] = {SHENG_SLEEP_LID_INTID, SHENG_SLEEP_POWER_INTID};

volatile uint32_t *reg(uint32_t gpio, uint32_t offset) {
    return reinterpret_cast<volatile uint32_t *>(gTlmm + static_cast<uintptr_t>(gpio) * TB_GPIO_STRIDE + offset);
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
int lidClosed() {return !sheng_sleep_lid_wakes(*reg(SHENG_SLEEP_LID_GPIO, kIo));}

void clearApStatuses() {
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (sheng_sleep_clear_ap_status(i, gSaved[i])) *reg(i, kIntrStatus) = 0;
    }
}

void prepare() {
    gSource = ShengWakeNone;
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) gSaved[i] = sheng_sleep_pin_usable(i) ? *reg(i, kIntrCfg) : 0;
    sheng_sleep_tlmm_keep(gSaved, gAsleep);
    // Closed as the sleep began, now, or carrying a pending lid-open wake intent: a sleep again from a dark wake
    // gets no will-sleep notification. Honor IOPMrootDomain WakeOnClamshell setting.
    const uint64_t sleepState = __atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE);
    const uint32_t activeGen = sheng_sleep_state_active(sleepState);
    const uint32_t intentGen = sheng_sleep_state_intent(sleepState);
    const bool wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL);
    const int curLidClosed = lidClosed();
    const bool pendingOpenWake = sheng_sleep_pending_open_wake(
        activeGen, intentGen, curLidClosed, wakeOnLid ? 1 : 0) != 0;
    const int closedAtSleep = gLidClosedAtSleep || curLidClosed || pendingOpenWake;
    const uint32_t lidArmedCfg = sheng_sleep_lid_cfg(gSaved[SHENG_SLEEP_LID_GPIO], closedAtSleep);
    gAsleep[SHENG_SLEEP_LID_GPIO] = sheng_power_lid_sleep_cfg(gSaved[SHENG_SLEEP_LID_GPIO], lidArmedCfg,
                                                              SHENG_SLEEP_INTR_ENABLE, sheng_power_read_settings());
    gSleepLidWakeArmed = closedAtSleep ? 1 : 0;
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (sheng_sleep_pin_usable(i) && gAsleep[i] != gSaved[i]) *reg(i, kIntrCfg) = gAsleep[i];
    }
    // Preserve pending lid-open status when a generation-bound wake intent arrived during WillSleep;
    // otherwise clear latched edge status so only motion while asleep raises the summary.
    if (!pendingOpenWake && sheng_sleep_clear_lid_status(curLidClosed)) *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 0;
    // Disabling a pin does not clear its raw latched status, and every AP pin shares the TLMM summary. Clear every AP pin so a
    // stale status cannot raise SPI 208 the moment the wait starts.
    clearApStatuses();
    barrier();
    if (qcom_pmgr_platform_sleep_enter) qcom_pmgr_platform_sleep_enter();
    sheng_sleep_stats[1] = sheng_sleep_stats[1] + 1;
}

int shouldWake(uint32_t intid) {
    if (intid == SHENG_SLEEP_LID_INTID) {
        const uint32_t lidStatus = *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) & 1u;
        if (!lidStatus) {
            // The shared summary was raised by another TLMM pin; clear its latched status and keep waiting.
            clearApStatuses();
            barrier();
            return 0;
        }
        if (!lidClosed()) {
            if (sheng_sleep_lid_wake_allowed(sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL) ? 1 : 0, 0,
                                             gSleepLidWakeArmed ? 1 : 0)) {
                gSource = ShengWakeLid;
                return 1;
            }
            *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 0;
            clearApStatuses();
            barrier();
            return 0;
        }
        // Closing the lid during sleep arms the later open as a wake.
        gSleepLidWakeArmed = 1;
        *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 0;
        clearApStatuses();
        barrier();
        sheng_sleep_stats[4] = sheng_sleep_stats[4] + 1;
        return 0;
    }
    if (intid == SHENG_SLEEP_POWER_INTID && sheng_buttons_sleep_check && sheng_buttons_sleep_check()) {gSource = ShengWakePower; return 1;}
    return 0;
}

void restore() {
    if (qcom_pmgr_platform_sleep_exit) qcom_pmgr_platform_sleep_exit();
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (sheng_sleep_pin_usable(i) && gAsleep[i] != gSaved[i]) *reg(i, kIntrCfg) = gSaved[i];
    }
    barrier();
    if (gSource == ShengWakeLid) sheng_sleep_stats[2] = sheng_sleep_stats[2] + 1;
    if (gSource == ShengWakePower) sheng_sleep_stats[3] = sheng_sleep_stats[3] + 1;
}

// Every 10 s while asleep, as BootReset.c's watchdog thread does while awake: an armed hypervisor watchdog (30 s) would reset the
// sleeping system. Nothing when the kernel does not ping it.
void tick() {
    if (boot_reset_watchdog_ping) boot_reset_watchdog_ping();
}

const armcpu_sleep_board gBoard = {prepare, shouldWake, restore, kWakeSpis, sizeof kWakeSpis / sizeof kWakeSpis[0], tick, 10};

// ArmCpu's deep wait (platform-sleep-psci): the tick above is the watchdog ping, so the watchdog goes off for the sleep instead.
int tickSuspend() {return boot_reset_watchdog_sleep_suspend ? boot_reset_watchdog_sleep_suspend() : -1;}
void tickResume() {if (boot_reset_watchdog_sleep_resume) boot_reset_watchdog_sleep_resume();}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// The wake sources a sleep can count on: the keyboard probe past its interrupt step (stage 5 and on) holds the TLMM summary, the
// buttons armed (stage 3) hold the SPMI line.
bool lidArmed() {return &native_keyboard_stats && native_keyboard_stats[0] >= 5;}
bool powerArmed() {return &native_buttons_stats && native_buttons_stats[0] == 3 && sheng_buttons_sleep_check;}
uint64_t counterMs(uint64_t ticks) {
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return hz ? ticks / (hz / 1000) : 0;
}

IOReturn sleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    switch (message) {
    case kIOMessageSystemWillSleep: {
        const uint32_t sleepGen = nextSleepGen();
        gSource = ShengWakeNone;
        gLidClosedAtSleep = lidClosed();
        __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
        const uint64_t freshState = sheng_sleep_state_pack(sleepGen, 0u);
        __atomic_store_n(&gSleepGenState, freshState, __ATOMIC_RELEASE);
        // Catch a lid-open that raced between capturing gLidClosedAtSleep and publishing sleepGen.
        if (gLidClosedAtSleep && !lidClosed() && sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL)) {
            uint64_t expected = freshState;
            const uint64_t wanted = sheng_sleep_state_pack(sleepGen, sleepGen);
            if (__atomic_compare_exchange_n(&gSleepGenState, &expected, wanted, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED) &&
                lidClosed()) {
                uint64_t rollback = wanted;
                (void)__atomic_compare_exchange_n(&gSleepGenState, &rollback, freshState, false,
                                                  __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            }
        }
        if (sheng_audio_sleep_quiesce) sheng_audio_sleep_quiesce();
        if (sheng_bt_sleep_quiesce) sheng_bt_sleep_quiesce();
        if (sheng_gpu_sleep_quiesce) sheng_gpu_sleep_quiesce();
        if (sheng_cpufreq_sleep_quiesce) sheng_cpufreq_sleep_quiesce();
        if (sheng_als_sleep_quiesce) sheng_als_sleep_quiesce(1);
        if (sheng_orient_sleep_quiesce) sheng_orient_sleep_quiesce(1);
        if (sheng_wifi_awdl_sleep_quiesce) sheng_wifi_awdl_sleep_quiesce();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(1);
        if (sheng_dp_sleep_quiesce) sheng_dp_sleep_quiesce();
        sheng_display_standby_sleep_quiesce_gen(sleepGen);
        if (sheng_keyboard_sleep_quiesce) sheng_keyboard_sleep_quiesce();
        if (qcom_pmgr_sleep_prepare) qcom_pmgr_sleep_prepare(gLidClosedAtSleep);
        const bool wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL);
        sheng_sleep_stats[6] = sheng_sleep_stats[6] + 1;
        IOLog("sheng sleep: sleeping, lid %s; wakes by lid %s, power key %s\n", gLidClosedAtSleep ? "closed" : "open",
              (lidArmed() && wakeOnLid) ? "yes" : "NO", powerArmed() ? "yes" : "NO");
        break;
    }
    case kIOMessageSystemWillNotSleep: {
        const uint64_t sleepState = __atomic_exchange_n(&gSleepGenState, 0ull, __ATOMIC_ACQ_REL);
        const uint32_t active = sheng_sleep_state_active(sleepState);
        const uint32_t intent = sheng_sleep_state_intent(sleepState);
        if (qcom_pmgr_sleep_restore) qcom_pmgr_sleep_restore();
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (sheng_keyboard_blank_changed) sheng_keyboard_blank_changed();
        if (sheng_display_standby_wake_async) sheng_display_standby_wake_async();
        const uint32_t wakeGen = sheng_display_standby_wake_gen();
        if (sheng_backlight_reconcile_wake) sheng_backlight_reconcile_wake(wakeGen);
        if (sheng_dp_sleep_wake) sheng_dp_sleep_wake();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        if (sheng_orient_sleep_quiesce) sheng_orient_sleep_quiesce(0);
        if (sheng_als_sleep_quiesce) sheng_als_sleep_quiesce(0);
        // Resample live lid and WakeOnClamshell policy immediately before requesting user activity.
        const bool lidNowClosed = gTlmm ? (lidClosed() != 0) : (__atomic_load_n(&gLidLatestClosed, __ATOMIC_ACQUIRE) != 0u);
        const bool wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL);
        const int matchedIntent = sheng_sleep_reconcile_wake_intent(active, intent, lidNowClosed ? 1 : 0);
        if (root && sheng_sleep_should_request_user_active(ShengWakeNone, matchedIntent, lidNowClosed ? 1 : 0, wakeOnLid ? 1 : 0)) {
            root->requestUserActive(root, "sheng lid");
        }
        IOLog("sheng sleep: will-not-sleep (gen=%u intent=%d lid=%s)\n",
              wakeGen, matchedIntent, lidNowClosed ? "closed" : "open");
        break;
    }
    case kIOMessageSystemWillPowerOn:
        if (root && gSource != ShengWakeNone) root->claimSystemWakeEvent(root, kWakeEventSource, gSource == ShengWakeLid ? "sheng lid" : "sheng power");
        break;
    case kIOMessageSystemHasPoweredOn: {
        const uint64_t sleepState = __atomic_exchange_n(&gSleepGenState, 0ull, __ATOMIC_ACQ_REL);
        const uint32_t active = sheng_sleep_state_active(sleepState);
        const uint32_t intent = sheng_sleep_state_intent(sleepState);
        if (qcom_pmgr_sleep_restore) qcom_pmgr_sleep_restore();
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (sheng_keyboard_blank_changed) sheng_keyboard_blank_changed();
        if (sheng_display_standby_wake_async) sheng_display_standby_wake_async();
        const uint32_t wakeGen = sheng_display_standby_wake_gen();
        if (sheng_backlight_reconcile_wake) sheng_backlight_reconcile_wake(wakeGen);
        if (sheng_dp_sleep_wake) sheng_dp_sleep_wake();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        if (sheng_orient_sleep_quiesce) sheng_orient_sleep_quiesce(0);
        if (sheng_als_sleep_quiesce) sheng_als_sleep_quiesce(0);
        // Resample live lid and WakeOnClamshell policy immediately before requesting user activity (zero logging between).
        const bool lidNowClosed = gTlmm ? (lidClosed() != 0) : (__atomic_load_n(&gLidLatestClosed, __ATOMIC_ACQUIRE) != 0u);
        const bool wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL);
        const int matchedIntent = sheng_sleep_reconcile_wake_intent(active, intent, lidNowClosed ? 1 : 0);
        if (root && sheng_sleep_should_request_user_active(gSource, matchedIntent, lidNowClosed ? 1 : 0, wakeOnLid ? 1 : 0)) {
            root->requestUserActive(root, gSource == ShengWakePower ? "sheng power" : "sheng lid");
        }
        const volatile struct armcpu_sleep_stats &st = armcpu_sleep_stats;
        sheng_sleep_stats[7] = sheng_sleep_stats[7] + 1;
        // asleep_ticks are counter ticks (CNTFRQ), not the Mach timebase.
        IOLog("sheng sleep: woke by %s (intid %u) after %llu ms; sleeps %u, spurious %u, masked %u, ticks %u, unarmed %u, cpu_off failures "
              "%u, phase %u (gen=%u intent=%d)\n", sheng_sleep_woke_by(st.last_reason, gSource), st.last_intid, counterMs(st.asleep_ticks),
              st.entries, st.spurious, st.masked, st.ticks, st.unarmed, st.cpu_off_failures, st.phase, wakeGen, matchedIntent);
        break;
    }
    default:
        break;
    }
    return kIOReturnSuccess;   // the notification's returnValue stays 0: acknowledged at once
}
#endif

// The probes run before ArmCpu has started (its boot core turns platform sleep on), so registration waits for it, up to a minute.
void sleepThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "sheng sleep");
    int rc = -1;
    for (unsigned tries = 0; tries <= 240; ++tries) {
        rc = armcpu_sleep_register(&gBoard);
        if (rc == 0) break;
        IOSleep(250);
    }
    sheng_sleep_stats[5] = rc;
    if (rc) {sheng_sleep_stats[0] = -3; IOLog("sheng sleep: ArmCpu refused the wake sources (%d)\n", rc); return;}
    if (armcpu_sleep_register_deep) (void)armcpu_sleep_register_deep(tickSuspend, tickResume);
    // Default platform-sleep PSCI deep wait to core-level 0x40000004 (cluster collapse 0x41000044 resets to fastboot on lid wake).
    uint32_t psciArg = 0;
    if (!PE_parse_boot_argn("platform-sleep-psci", &psciArg, sizeof psciArg) && armcpu_sleep_psci_control)
        (void)armcpu_sleep_psci_control(1, 0x4100c344u);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    IONotifier *notifier = nullptr;
    for (unsigned tries = 0; tries <= 240 && !notifier; ++tries) {
        if (IOService::getPMRootDomain()) notifier = registerSleepWakeInterest(sleepWake, nullptr, nullptr);
        if (!notifier) IOSleep(250);
    }
    if (!notifier) {sheng_sleep_stats[0] = -4; IOLog("sheng sleep: no sleep/wake interest\n"); return;}
#endif
    sheng_sleep_stats[0] = 2;
    IOLog("sheng sleep: wake sources lid (intid %u) and power (intid %u)%s\n", SHENG_SLEEP_LID_INTID, SHENG_SLEEP_POWER_INTID,
          sheng_buttons_sleep_check ? "" : ", power key check missing");
}
}  // namespace

extern "C" void sheng_sleep_probe(void) {
    if (qcom_pmgr_boot_init) qcom_pmgr_boot_init();
    if (sheng_power_policy_probe) sheng_power_policy_probe();
    if (sheng_led_probe) sheng_led_probe();
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("platform-sleep", &enabled, sizeof enabled) || enabled != 1 || sheng_sleep_stats[0]) return;
    sheng_sleep_stats[0] = 1;
    if (!armcpu_sleep_register) {sheng_sleep_stats[0] = -1; return;}
    IODeviceMemory *memory = IODeviceMemory::withRange(TB_TLMM_BASE, static_cast<IOByteCount>(SHENG_SLEEP_GPIO_COUNT) * TB_GPIO_STRIDE);
    gTlmmMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gTlmm = gTlmmMap ? static_cast<uintptr_t>(gTlmmMap->getVirtualAddress()) : 0;
    if (!gTlmm) {sheng_sleep_stats[0] = -2; return;}
    thread_t thread = nullptr;
    if (kernel_thread_start(sleepThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else sheng_sleep_stats[0] = -5;
}

extern "C" __attribute__((weak, visibility("hidden"))) void sheng_display_standby_sleep_quiesce_gen(uint32_t sleep_gen) {
    (void)sleep_gen;
    if (sheng_display_standby_sleep_quiesce) sheng_display_standby_sleep_quiesce();
}

extern "C" __attribute__((weak, visibility("hidden"))) uint32_t sheng_display_standby_wake_gen(void) {
    return 0u;
}

namespace {
IOLock *gSocStatsLock;
IOMemoryMap *gRpmhStatsMap, *gSmemStatsMap, *gRscStatsMap, *gPdcStatsMap;
volatile uint8_t *gRpmhStatsVa, *gSmemStatsVa, *gRscStatsVa, *gPdcStatsVa;
uint8_t *gCmdDbCopy;
bool gSocStatsMapped;

volatile uint8_t *mapReadWindow(uint64_t phys, uint64_t size, IOMemoryMap **keep) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    IOMemoryMap *m = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    *keep = m;
    return m ? reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress()) : nullptr;
}

void ensureSocStatsMapped() {
    if (__atomic_load_n(&gSocStatsMapped, __ATOMIC_ACQUIRE)) return;
    if (!gSocStatsLock) {
        IOLock *lk = IOLockAlloc();
        IOLock *expected = nullptr;
        if (!__atomic_compare_exchange_n(&gSocStatsLock, &expected, lk, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (lk) IOLockFree(lk);
        }
    }
    if (!gSocStatsLock) return;
    IOLockLock(gSocStatsLock);
    if (!gSocStatsMapped) {
        gRpmhStatsVa = mapReadWindow(QCOM_RPMH_STATS_PHYS, QCOM_RPMH_STATS_MAP_SIZE, &gRpmhStatsMap);
        gSmemStatsVa = mapReadWindow(QCOM_SMEM_PHYS_ADDR, QCOM_SMEM_MAP_SIZE, &gSmemStatsMap);
        gRscStatsVa  = mapReadWindow(QCOM_APPS_RSC_DRV2_PHYS, QCOM_APPS_RSC_MAP_SIZE, &gRscStatsMap);
        gPdcStatsVa  = mapReadWindow(QCOM_PDC_PHYS_ADDR, QCOM_PDC_MAP_SIZE, &gPdcStatsMap);
        IOMemoryMap *cmdDbMap = nullptr;
        volatile uint8_t *cmdDbVa = mapReadWindow(QCOM_CMD_DB_PHYS_ADDR, QCOM_CMD_DB_MAP_SIZE, &cmdDbMap);
        if (cmdDbVa) {
            uint8_t *buf = static_cast<uint8_t *>(IOMallocData(QCOM_CMD_DB_MAP_SIZE));
            if (buf) {
                for (size_t i = 0; i < QCOM_CMD_DB_MAP_SIZE; i += 4u) {
                    const uint32_t w = *reinterpret_cast<const volatile uint32_t *>(cmdDbVa + i);
                    memcpy(buf + i, &w, 4u);
                }
                gCmdDbCopy = buf;
            }
            cmdDbMap->release();
        }
        __atomic_store_n(&gSocStatsMapped, true, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gSocStatsLock);
}

__attribute__((format(printf, 4, 5)))
void socFmt(char *out, size_t capacity, size_t &pos, const char *fmt, ...) {
    if (pos + 1u >= capacity) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + pos, capacity - pos, fmt, ap);
    va_end(ap);
    if (n > 0) pos += (static_cast<size_t>(n) < capacity - pos) ? static_cast<size_t>(n) : (capacity - pos - 1u);
}
}  // namespace

extern "C" size_t sheng_soc_sleep_stats_format(char *out, size_t capacity) {
    if (!out || capacity < 2u) return 0u;
    ensureSocStatsMapped();
    uint64_t nowTicks = 0, freqHz = 0;
    __asm__ volatile("mrs %0, cntpct_el0\n\tmrs %1, cntfrq_el0" : "=r"(nowTicks), "=r"(freqHz));
    size_t pos = 0u;

    socFmt(out, capacity, pos, "cntpct=%llu cntfrq=%llu\n", (unsigned long long)nowTicks, (unsigned long long)freqHz);
    if (gRpmhStatsVa) {
        socFmt(out, capacity, pos, "[rpmh soc]");
        for (unsigned i = 0; i < QCOM_RPMH_STATS_RECORDS; ++i) {
            QcomSleepStatRecord rec{};
            qcom_sleep_stat_read_mmio(gRpmhStatsVa, QCOM_RPMH_STATS_OFFSET + i * (uint32_t)sizeof(QcomSleepStatRecord), &rec);
            char tag[5];
            qcom_sleep_stat_tag(rec.stat_type, tag);
            const uint64_t ms = qcom_sleep_stat_ticks_to_ms(qcom_sleep_stat_effective_ticks(&rec, nowTicks), freqHz);
            const int inSleep = (rec.last_entered_at > rec.last_exited_at) ? 1 : 0;
            socFmt(out, capacity, pos, " %s=%u/%llums%s", tag, rec.count, (unsigned long long)ms, inSleep ? "*" : "");
        }
        socFmt(out, capacity, pos, "\n");
    } else {
        socFmt(out, capacity, pos, "[rpmh soc] unmapped\n");
    }

    if (gSmemStatsVa) {
        const QcomSmem smem = {gSmemStatsVa, QCOM_SMEM_MAP_SIZE};
        const QcomSubsysStatDesc *tbl = qcom_subsys_stat_table();
        socFmt(out, capacity, pos, "[subsys sleep]");
        for (unsigned i = 0; i < QCOM_SUBSYS_STAT_COUNT; ++i) {
            QcomSleepStatRecord rec{};
            if (qcom_sleep_stat_read_subsys(&smem, &tbl[i], &rec)) {
                const uint64_t ms = qcom_sleep_stat_ticks_to_ms(qcom_sleep_stat_effective_ticks(&rec, nowTicks), freqHz);
                const int inSleep = (rec.last_entered_at > rec.last_exited_at) ? 1 : 0;
                socFmt(out, capacity, pos, " %s=%u/%llums%s", tbl[i].name, rec.count, (unsigned long long)ms, inSleep ? "*" : "");
            } else {
                socFmt(out, capacity, pos, " %s=-", tbl[i].name);
            }
        }
        socFmt(out, capacity, pos, "\n");
    } else {
        socFmt(out, capacity, pos, "[subsys sleep] unmapped\n");
    }

    if (&armcpu_psci) {
        const int wakeAfter = (&armcpu_sleep_wake_after_control) ? armcpu_sleep_wake_after_control(0, 0) : -1;
        socFmt(out, capacity, pos,
               "[psci]         asked=%d ver=0x%x feat_susp=0x%x feat_osi=%d osi=%d osi_rc=%d osi_calls=%d gicd_after=0x%x gicd_lost=%u wake_after=%d deep=%u/%u/%u/%u/%d/%u\n",
               armcpu_psci[0], (unsigned)armcpu_psci[1], (unsigned)armcpu_psci[2], armcpu_psci[3],
               (&armcpu_psci_osi) ? armcpu_psci_osi[0] : -1,
               (&armcpu_psci_osi) ? armcpu_psci_osi[1] : 0,
               (&armcpu_psci_osi) ? armcpu_psci_osi[2] : 0,
               (&armcpu_sleep_deep_gicd) ? armcpu_sleep_deep_gicd[0] : 0u,
               (&armcpu_sleep_deep_gicd) ? armcpu_sleep_deep_gicd[1] : 0u,
               wakeAfter,
               (&armcpu_sleep_deep) ? armcpu_sleep_deep[1] : 0u,
               (&armcpu_sleep_deep) ? armcpu_sleep_deep[2] : 0u,
               (&armcpu_sleep_deep) ? armcpu_sleep_deep[3] : 0u,
               (&armcpu_sleep_deep) ? armcpu_sleep_deep[4] : 0u,
               (&armcpu_sleep_deep) ? (int32_t)armcpu_sleep_deep[5] : 0,
               (&armcpu_sleep_deep) ? armcpu_sleep_deep[6] : 0u);
    }

    if (&armcpu_gic_boot) {
        socFmt(out, capacity, pos, "[gic boot]     ig0=0x%x en0=0x%x ctlr=0x%x typer=0x%x mod0=0x%x pmr=0x%x g1=0x%x sre=0x%x\n",
               armcpu_gic_boot[0], armcpu_gic_boot[1], armcpu_gic_boot[2], armcpu_gic_boot[3],
               armcpu_gic_boot[4], armcpu_gic_boot[5], armcpu_gic_boot[6], armcpu_gic_boot[7]);
    }

    if (gPdcStatsVa) {
        const uint32_t ver = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + QCOM_PDC_VERSION_OFF);
        const uint32_t en0 = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + 0x10u);
        const uint32_t en1 = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + 0x14u);
        const uint32_t en2 = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + 0x18u);
        const uint32_t en3 = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + 0x1cu);
        const uint32_t pwrCfg = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + QCOM_PDC_IRQ_CFG_OFF + 4u * QCOM_PDC_PIN_POWER);
        const uint32_t lidCfg = *reinterpret_cast<const volatile uint32_t *>(gPdcStatsVa + QCOM_PDC_IRQ_CFG_OFF + 4u * QCOM_PDC_PIN_LID);
        socFmt(out, capacity, pos, "[pdc]          ver=0x%x en=0x%x/%x/%x/%x pin1(pwr)=0x%x pin120(lid)=0x%x\n",
               ver, en0, en1, en2, en3, pwrCfg, lidCfg);
    }

    if (gRscStatsVa) {
        QcomAppsRscSnapshot rsc{};
        qcom_apps_rsc_read_snapshot(gRscStatsVa, &rsc);
        socFmt(out, capacity, pos, "[apps rsc]     drv=0x%x solver=0x%x prnt_chld=0x%x ncpt=%u\n",
               rsc.drv_id, rsc.solver_cfg, rsc.prnt_chld_cfg, qcom_apps_rsc_ncpt(rsc.prnt_chld_cfg));
        static const char *const kTcsKind[QCOM_APPS_RSC_TCS_COUNT] = {"A0", "A1", "A2", "S0", "S1", "W0", "W1"};
        for (unsigned t = 0; t < QCOM_APPS_RSC_TCS_COUNT; ++t) {
            const QcomRscTcsSnapshot &ts = rsc.tcs[t];
            socFmt(out, capacity, pos, "  tcs%u(%s) ctrl=0x%x st=0x%x en=0x%x", t, kTcsKind[t], ts.control, ts.status, ts.cmd_enable);
            const unsigned maxShow = (t >= 3u) ? QCOM_RPMH_MAX_TCS_CMDS : 4u;
            for (unsigned c = 0; c < maxShow; ++c) {
                if ((ts.cmd_enable & (1u << c)) != 0u || (c < 4u && ts.cmd_addr[c] != 0u)) {
                    char rname[12];
                    if (gCmdDbCopy && qcom_cmd_db_name_for_addr(gCmdDbCopy, QCOM_CMD_DB_MAP_SIZE, ts.cmd_addr[c], rname)) {
                        if (t >= 3u) {
                            socFmt(out, capacity, pos, " [%u:0x%x(%s)=0x%x/m%x]", c, ts.cmd_addr[c], rname, ts.cmd_data[c], ts.cmd_msgid[c]);
                        } else {
                            socFmt(out, capacity, pos, " [%u:0x%x(%s)=0x%x]", c, ts.cmd_addr[c], rname, ts.cmd_data[c]);
                        }
                    } else {
                        socFmt(out, capacity, pos, " [%u:0x%x=0x%x]", c, ts.cmd_addr[c], ts.cmd_data[c]);
                    }
                }
            }
            socFmt(out, capacity, pos, "\n");
        }
    } else {
        socFmt(out, capacity, pos, "[apps rsc] unmapped\n");
    }

    if (gCmdDbCopy) {
        static const char *const kKeys[] = {"cx.lvl", "mx.lvl", "mxc.lvl", "ebi.lvl", "xo.lvl", "lcx.lvl", "lmx.lvl",
                                            "MC0", "SH0", "ACV", "MM0", "CN0", "SN0"};
        socFmt(out, capacity, pos, "[cmd-db]");
        for (unsigned i = 0; i < sizeof kKeys / sizeof kKeys[0]; ++i) {
            QcomRpmhResource res{};
            if (qcom_cmd_db_find(gCmdDbCopy, QCOM_CMD_DB_MAP_SIZE, kKeys[i], &res) == QcomRpmhOk) {
                socFmt(out, capacity, pos, " %s=0x%x(%u)", kKeys[i], res.address, res.level_count);
            }
        }
        socFmt(out, capacity, pos, "\n");
    }
    return pos;
}
