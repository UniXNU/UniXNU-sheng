// SPDX-License-Identifier: BSD-2-Clause-Patent
// Centralized macOS power-policy controller for sheng. Registers with IOPMrootDomain for standard
// PM settings (clamshell wake, AC wake, display dim, SilentRunning, ProMode),
// maintains shared atomic policy state consumed by board drivers, and bridges root-only sysctls.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <string.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPrivate.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#endif

#define SHENG_POWER_POLICY_IMPL 1
#include "ShengPowerPolicy.h"

extern "C" {
volatile uint32_t sheng_power_mode = SHENG_PM_AUTO;
volatile uint32_t sheng_pm_settings_mask = SHENG_PM_SETTINGS_DEFAULT;
volatile uint32_t sheng_charge_limit_pct = SHENG_CHARGE_LIMIT_OFF;
volatile uint32_t sheng_charge_speed = SHENG_CHARGE_SPEED_BOOST;
volatile uint32_t sheng_kb_backlight_level = 0u;
volatile uint32_t sheng_led_mode = SHENG_LED_MODE_AUTO;
volatile int32_t sheng_power_policy_stats[4];
}

namespace {
volatile uint32_t gUserModeOverride = 0u;
volatile uint32_t gUserModeValue = SHENG_PM_AUTO;

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
struct SettingEntry {
    char key[24];
    uint32_t bit;
};

// Portable macOS loginwindow manages PBSleepsMachine directly; powerd clears
// Sleep On Power Button on IOPMrootDomain on Apple Silicon portables, so leave it unregistered.
static const SettingEntry kEntries[] __attribute__((section("__DATA_CONST,__const"))) = {
    {kIOPMSettingWakeOnClamshellKey, SHENG_PM_BIT_WAKE_ON_CLAMSHELL},
    {kIOPMSettingWakeOnACChangeKey, SHENG_PM_BIT_WAKE_ON_AC},
    {kIOPMSettingDisplaySleepUsesDimKey, SHENG_PM_BIT_DISPLAY_DIM},
    {kIOPMSettingSilentRunningKey, SHENG_PM_BIT_SILENT_RUNNING},
    {kIOPMSettingProModeControl, SHENG_PM_BIT_PRO_MODE},
};
constexpr unsigned kEntryCount = static_cast<unsigned>(sizeof kEntries / sizeof kEntries[0]);

OSObject *gSettingHandle = nullptr;

bool parseSettingBool(OSObject *val, bool &out) {
    if (!val) return false;
    if (OSNumber *num = OSDynamicCast(OSNumber, val)) {
        out = num->unsigned32BitValue() != 0u;
        return true;
    }
    if (OSBoolean *flag = OSDynamicCast(OSBoolean, val)) {
        out = flag->isTrue();
        return true;
    }
    return false;
}

void applySetting(uint32_t bit, OSObject *val) {
    bool enabled = false;
    if (!parseSettingBool(val, enabled)) return;
    const uint32_t mask = enabled
        ? (__atomic_fetch_or(&sheng_pm_settings_mask, bit, __ATOMIC_ACQ_REL) | bit)
        : (__atomic_fetch_and(&sheng_pm_settings_mask, ~bit, __ATOMIC_ACQ_REL) & ~bit);
    if (bit == SHENG_PM_BIT_SILENT_RUNNING || bit == SHENG_PM_BIT_PRO_MODE) {
        const bool userOverride = __atomic_load_n(&gUserModeOverride, __ATOMIC_ACQUIRE) != 0u;
        if (!userOverride) {
            const uint32_t userMode = __atomic_load_n(&gUserModeValue, __ATOMIC_ACQUIRE);
            const uint32_t next = sheng_power_effective_mode(userMode, false, mask);
            sheng_power_policy_set_mode(next, 0);
        }
    }
}

IOReturn settingCallback(OSObject *, const OSSymbol *type, OSObject *val, uintptr_t) {
    if (!type) return kIOReturnSuccess;
    const char *name = type->getCStringNoCopy();
    if (!name) return kIOReturnSuccess;
    for (unsigned i = 0; i < kEntryCount; ++i) {
        if (strcmp(name, kEntries[i].key) == 0) {
            applySetting(kEntries[i].bit, val);
            __atomic_fetch_add(&sheng_power_policy_stats[1], 1, __ATOMIC_RELAXED);
            break;
        }
    }
    return kIOReturnSuccess;
}

void policyThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "sheng pm policy");
    IOPMrootDomain *root = nullptr;
    for (unsigned tries = 0; tries <= 240 && !root; ++tries) {
        root = IOService::getPMRootDomain();
        if (!root) IOSleep(250);
    }
    if (!root) {
        sheng_power_policy_stats[0] = -1;
        IOLog("sheng pm policy: no IOPMrootDomain\n");
        return;
    }
    const OSSymbol *syms[kEntryCount + 1] = {};
    bool allocOk = true;
    for (unsigned i = 0; i < kEntryCount; ++i) {
        syms[i] = OSSymbol::withCString(kEntries[i].key);
        if (!syms[i]) allocOk = false;
    }
    IOReturn rc = kIOReturnNoMemory;
    if (allocOk) {
        rc = root->registerPMSettingController(
            syms, kIOPMSupportedOnAC | kIOPMSupportedOnBatt, settingCallback, nullptr, 0, &gSettingHandle);
    }
    if (rc == kIOReturnSuccess) {
        for (unsigned i = 0; i < kEntryCount; ++i) {
            OSSymbol *key = const_cast<OSSymbol *>(syms[i]);
#if defined(IOKIT_ENABLE_SHARED_PTR)
            if (OSSharedPtr<OSObject> current = root->copyPMSetting(key)) {
                applySetting(kEntries[i].bit, current.get());
            }
#else
            if (OSObject *current = root->copyPMSetting(key)) {
                applySetting(kEntries[i].bit, current);
                current->release();
            }
#endif
        }
        sheng_power_policy_stats[0] = 2;
        IOLog("sheng pm policy: registered %u settings (mask=0x%x mode=%u)\n", kEntryCount,
              __atomic_load_n(&sheng_pm_settings_mask, __ATOMIC_ACQUIRE),
              __atomic_load_n(&sheng_power_mode, __ATOMIC_ACQUIRE));
    } else {
        sheng_power_policy_stats[0] = -3;
        IOLog("sheng pm policy: registerPMSettingController failed (0x%x)\n", (unsigned)rc);
    }
    for (unsigned i = 0; i < kEntryCount; ++i) {
        if (syms[i]) syms[i]->release();
    }
}
#endif
}  // namespace

extern "C" void sheng_power_policy_set_mode(uint32_t mode, int from_userspace) {
    if (!sheng_power_mode_valid(mode)) return;
    if (from_userspace) {
        __atomic_store_n(&gUserModeValue, mode, __ATOMIC_RELEASE);
        __atomic_store_n(&gUserModeOverride, 1u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&sheng_power_policy_stats[2], 1, __ATOMIC_RELAXED);
    }
    const uint32_t prev = __atomic_exchange_n(&sheng_power_mode, mode, __ATOMIC_ACQ_REL);
    if (prev != mode) {
        IOLog("sheng pm policy: mode %u -> %u (%s)\n", prev, mode, from_userspace ? "userspace" : "pmsetting");
        if (sheng_backlight_policy_refresh) sheng_backlight_policy_refresh();
    }
}

extern "C" void sheng_power_policy_set_ac(int connected) {
    const uint32_t prev = connected
        ? __atomic_fetch_or(&sheng_pm_settings_mask, SHENG_PM_BIT_AC_CONNECTED, __ATOMIC_ACQ_REL)
        : __atomic_fetch_and(&sheng_pm_settings_mask, ~SHENG_PM_BIT_AC_CONNECTED, __ATOMIC_ACQ_REL);
    const bool was = (prev & SHENG_PM_BIT_AC_CONNECTED) != 0u;
    const bool now = connected != 0;
    if (was != now) __atomic_fetch_add(&sheng_power_policy_stats[3], 1, __ATOMIC_RELAXED);
}

extern "C" void sheng_power_policy_probe(void) {
    int32_t expected = 0;
    if (!__atomic_compare_exchange_n(&sheng_power_policy_stats[0], &expected, 1, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    uint32_t bootMode = 0;
    if (PE_parse_boot_argn("power-mode", &bootMode, sizeof bootMode) && sheng_power_mode_valid(bootMode)) {
        __atomic_store_n(&gUserModeValue, bootMode, __ATOMIC_RELEASE);
        __atomic_store_n(&gUserModeOverride, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&sheng_power_mode, bootMode, __ATOMIC_RELEASE);
        IOLog("sheng pm policy: boot default power-mode=%u\n", bootMode);
    }
    uint32_t bootChargeSpeed = 0;
    if (PE_parse_boot_argn("charge-speed", &bootChargeSpeed, sizeof bootChargeSpeed) &&
        sheng_power_charge_speed_valid(bootChargeSpeed)) {
        __atomic_store_n(&sheng_charge_speed, bootChargeSpeed, __ATOMIC_RELEASE);
    }
    uint32_t bootChargeLimit = 0;
    if (PE_parse_boot_argn("charge-limit", &bootChargeLimit, sizeof bootChargeLimit) &&
        sheng_power_charge_limit_valid(bootChargeLimit)) {
        __atomic_store_n(&sheng_charge_limit_pct, bootChargeLimit, __ATOMIC_RELEASE);
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(policyThread, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        sheng_power_policy_stats[0] = -2;
    }
#else
    sheng_power_policy_stats[0] = 2;
#endif
}
