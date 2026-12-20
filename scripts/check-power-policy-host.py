#!/usr/bin/env python3
"""Host ASan/UBSan checks for ShengPowerPolicy.{h,cpp} and BootDiagExport.c power-policy sysctls."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

PURE_C_TEST = r'''
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include "ShengPowerPolicy.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)

int main(void)
{
    CHECK(SHENG_PM_AUTO == 0u && SHENG_PM_LOW_POWER == 1u && SHENG_PM_HIGH_POWER == 2u);
    CHECK(SHENG_PM_SETTINGS_DEFAULT == 0x0fu);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_SLEEP_ON_PWR_BTN) != 0u);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_WAKE_ON_CLAMSHELL) != 0u);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_WAKE_ON_AC) != 0u);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_DISPLAY_DIM) != 0u);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_SILENT_RUNNING) == 0u);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_PRO_MODE) == 0u);
    CHECK((SHENG_PM_SETTINGS_DEFAULT & SHENG_PM_BIT_AC_CONNECTED) == 0u);

    // Mode validation
    CHECK(sheng_power_mode_valid(SHENG_PM_AUTO));
    CHECK(sheng_power_mode_valid(SHENG_PM_LOW_POWER));
    CHECK(sheng_power_mode_valid(SHENG_PM_HIGH_POWER));
    CHECK(!sheng_power_mode_valid(3u));
    CHECK(!sheng_power_mode_valid(UINT32_MAX));

    // Bitmask application
    uint32_t m = SHENG_PM_SETTINGS_DEFAULT;
    m = sheng_power_setting_apply(m, SHENG_PM_BIT_AC_CONNECTED, true);
    CHECK(sheng_power_setting_enabled(m, SHENG_PM_BIT_AC_CONNECTED));
    CHECK((m & 0xffffu) == SHENG_PM_SETTINGS_DEFAULT);
    m = sheng_power_setting_apply(m, SHENG_PM_BIT_SLEEP_ON_PWR_BTN, false);
    CHECK(!sheng_power_setting_enabled(m, SHENG_PM_BIT_SLEEP_ON_PWR_BTN));
    CHECK(sheng_power_setting_enabled(m, SHENG_PM_BIT_AC_CONNECTED));
    m = sheng_power_setting_apply(m, SHENG_PM_BIT_AC_CONNECTED, false);
    CHECK(!sheng_power_setting_enabled(m, SHENG_PM_BIT_AC_CONNECTED));

    // Effective mode evaluation (PMSetting fallback vs userspace override)
    CHECK(sheng_power_effective_mode(SHENG_PM_AUTO, false, SHENG_PM_SETTINGS_DEFAULT) == SHENG_PM_AUTO);
    CHECK(sheng_power_effective_mode(SHENG_PM_AUTO, false, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_SILENT_RUNNING) == SHENG_PM_LOW_POWER);
    CHECK(sheng_power_effective_mode(SHENG_PM_AUTO, false, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_PRO_MODE) == SHENG_PM_HIGH_POWER);
    CHECK(sheng_power_effective_mode(SHENG_PM_AUTO, false, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_SILENT_RUNNING | SHENG_PM_BIT_PRO_MODE) == SHENG_PM_LOW_POWER);
    CHECK(sheng_power_effective_mode(SHENG_PM_AUTO, true, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_SILENT_RUNNING) == SHENG_PM_AUTO);
    CHECK(sheng_power_effective_mode(SHENG_PM_HIGH_POWER, true, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_SILENT_RUNNING) == SHENG_PM_HIGH_POWER);
    CHECK(sheng_power_effective_mode(SHENG_PM_LOW_POWER, true, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_PRO_MODE) == SHENG_PM_LOW_POWER);
    CHECK(sheng_power_effective_mode(99u, true, SHENG_PM_SETTINGS_DEFAULT | SHENG_PM_BIT_SILENT_RUNNING) == SHENG_PM_AUTO);

    // Charge limit bounds: 0 or 60..95
    CHECK(sheng_power_charge_limit_valid(0u));
    for (uint32_t p = 1u; p < 60u; ++p) CHECK(!sheng_power_charge_limit_valid(p));
    for (uint32_t p = 60u; p <= 95u; ++p) CHECK(sheng_power_charge_limit_valid(p));
    for (uint32_t p = 96u; p <= 105u; ++p) CHECK(!sheng_power_charge_limit_valid(p));
    CHECK(!sheng_power_charge_limit_valid(UINT32_MAX));

    // Keyboard backlight bounds: 0..100
    for (uint32_t lv = 0u; lv <= 100u; ++lv) CHECK(sheng_power_kb_backlight_valid(lv));
    CHECK(!sheng_power_kb_backlight_valid(101u));
    CHECK(!sheng_power_kb_backlight_valid(UINT32_MAX));

    // LED mode bounds: 0..2
    CHECK(sheng_power_led_mode_valid(SHENG_LED_MODE_AUTO));
    CHECK(sheng_power_led_mode_valid(SHENG_LED_MODE_OFF));
    CHECK(sheng_power_led_mode_valid(SHENG_LED_MODE_ON));
    CHECK(!sheng_power_led_mode_valid(3u));
    CHECK(!sheng_power_led_mode_valid(UINT32_MAX));

    // Backlight LPM scale invariants (floor = SharkyWoA g_PctToDbv[0] = 100)
    CHECK(SHENG_BL_MACOS_MIN_LEVEL == 100u);
    CHECK(sheng_backlight_lpm_scale(0u, SHENG_PM_LOW_POWER) == 0u);
    CHECK(sheng_backlight_lpm_scale(1u, SHENG_PM_LOW_POWER) == 1u);
    CHECK(sheng_backlight_lpm_scale(100u, SHENG_PM_LOW_POWER) == 100u);
    CHECK(sheng_backlight_lpm_scale(150u, SHENG_PM_LOW_POWER) == 100u);
    CHECK(sheng_backlight_lpm_scale(228u, SHENG_PM_LOW_POWER) == 174u);
    CHECK(sheng_backlight_lpm_scale(892u, SHENG_PM_LOW_POWER) == 838u);
    CHECK(sheng_backlight_lpm_scale(2047u, SHENG_PM_LOW_POWER) == 1993u);
    uint32_t prev = 0u;
    for (uint32_t lv = 0u; lv <= 2047u; ++lv) {
        CHECK(sheng_backlight_lpm_scale(lv, SHENG_PM_AUTO) == lv);
        CHECK(sheng_backlight_lpm_scale(lv, SHENG_PM_HIGH_POWER) == lv);
        const uint32_t scaled = sheng_backlight_lpm_scale(lv, SHENG_PM_LOW_POWER);
        CHECK(scaled <= lv && scaled >= prev);
        if (lv > 0u) CHECK(scaled > 0u);
        prev = scaled;
    }

    printf("pure-c: %u checks\n", checks);
    return 0;
}
'''

MOCK_IOKIT_HEADERS = {
    'IOKit/IOLib.h': r'''
#pragma once
#include <stdint.h>
#include <stdio.h>
typedef int IOReturn;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnNoMemory = -1;
constexpr IOReturn kIOReturnError = -2;
static inline void IOLog(const char *, ...) {}
static inline void IOSleep(unsigned) {}
''',
    'kern/thread.h': r'''
#pragma once
typedef void *thread_t;
typedef int wait_result_t;
typedef int kern_return_t;
constexpr kern_return_t KERN_SUCCESS = 0;
typedef void (*thread_continue_t)(void *, wait_result_t);
static inline thread_t current_thread(void) { return nullptr; }
static inline void thread_set_thread_name(thread_t, const char *) {}
static inline void thread_deallocate(thread_t) {}
extern kern_return_t kernel_thread_start(thread_continue_t fn, void *arg, thread_t *out);
''',
    'libkern/c++/OSObject.h': r'''
#pragma once
#include <stdint.h>
#include <string.h>
class OSObject {
public:
    enum Kind { KindObject, KindSymbol, KindNumber, KindBoolean };
    Kind kind;
    mutable int refcount = 1;
    explicit OSObject(Kind k = KindObject) : kind(k) {}
    virtual ~OSObject() = default;
    void retain() const { ++refcount; }
    void release() const { if (--refcount == 0) delete this; }
};
#define OSDynamicCast(Type, obj) Type::dynCast(obj)
''',
    'libkern/c++/OSBoolean.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class OSBoolean : public OSObject {
    bool val;
public:
    explicit OSBoolean(bool v) : OSObject(KindBoolean), val(v) {}
    bool isTrue() const { return val; }
    static OSBoolean *dynCast(OSObject *o) { return (o && o->kind == KindBoolean) ? static_cast<OSBoolean *>(o) : nullptr; }
};
''',
    'libkern/c++/OSNumber.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class OSNumber : public OSObject {
    uint32_t val;
public:
    explicit OSNumber(uint32_t v) : OSObject(KindNumber), val(v) {}
    uint32_t unsigned32BitValue() const { return val; }
    static OSNumber *dynCast(OSObject *o) { return (o && o->kind == KindNumber) ? static_cast<OSNumber *>(o) : nullptr; }
};
''',
    'libkern/c++/OSSymbol.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
#include <string>
class OSSymbol : public OSObject {
    std::string text;
public:
    explicit OSSymbol(const char *s) : OSObject(KindSymbol), text(s ? s : "") {}
    const char *getCStringNoCopy() const { return text.c_str(); }
    static const OSSymbol *withCString(const char *s) { return new OSSymbol(s); }
    static OSSymbol *dynCast(OSObject *o) { return (o && o->kind == KindSymbol) ? static_cast<OSSymbol *>(o) : nullptr; }
};
''',
    'IOKit/pwr_mgt/IOPM.h': r'''
#pragma once
#define kIOPMSettingWakeOnACChangeKey      "Wake On AC Change"
#define kIOPMSettingSleepOnPowerButtonKey  "Sleep On Power Button"
#define kIOPMSettingWakeOnClamshellKey     "Wake On Clamshell Open"
#define kIOPMSettingDisplaySleepUsesDimKey "Display Sleep Uses Dim"
#define kIOPMSettingProModeControl         "ProModeControl"
''',
    'IOKit/pwr_mgt/IOPMPrivate.h': r'''
#pragma once
#define kIOPMSettingSilentRunningKey "SilentRunning"
''',
    'IOKit/pwr_mgt/RootDomain.h': r'''
#pragma once
#include <IOKit/IOLib.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <map>
#include <string>
#include <vector>
enum {
    kIOPMSupportedOnAC = (1u << 0),
    kIOPMSupportedOnBatt = (1u << 1),
};
typedef IOReturn (*IOPMSettingControllerCallback)(OSObject *target, const OSSymbol *type, OSObject *val, uintptr_t refcon);
class IOPMrootDomain : public OSObject {
public:
    std::vector<std::string> registeredKeys;
    uint32_t registeredSources = 0;
    IOPMSettingControllerCallback registeredCb = nullptr;
    OSObject *registeredTarget = nullptr;
    uintptr_t registeredRefcon = 0;
    std::map<std::string, uint32_t> initialSettings;
    IOReturn registerPMSettingController(const OSSymbol *settings[], uint32_t sources,
                                         IOPMSettingControllerCallback cb, OSObject *target,
                                         uintptr_t refcon, OSObject **handle) {
        registeredSources = sources;
        registeredCb = cb;
        registeredTarget = target;
        registeredRefcon = refcon;
        registeredKeys.clear();
        for (unsigned i = 0; settings && settings[i]; ++i) {
            registeredKeys.push_back(settings[i]->getCStringNoCopy());
        }
        *handle = new OSObject();
        return kIOReturnSuccess;
    }
    OSObject *copyPMSetting(OSSymbol *which) {
        if (!which) return nullptr;
        auto it = initialSettings.find(which->getCStringNoCopy());
        if (it == initialSettings.end()) return nullptr;
        return new OSNumber(it->second);
    }
    void dispatch(const char *key, OSObject *val) {
        if (!registeredCb) return;
        const OSSymbol *sym = OSSymbol::withCString(key);
        registeredCb(registeredTarget, sym, val, registeredRefcon);
        sym->release();
    }
};
''',
    'IOKit/IOService.h': r'''
#pragma once
#include <IOKit/pwr_mgt/RootDomain.h>
class IOService {
public:
    static inline IOPMrootDomain *mockRoot = nullptr;
    static IOPMrootDomain *getPMRootDomain() { return mockRoot; }
};
''',
}

BEHAVIOR_CPP_TEST = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include "ShengPowerPolicy.cpp"

static unsigned gRefreshCalls = 0;
extern "C" void sheng_backlight_policy_refresh(void) { ++gRefreshCalls; }

kern_return_t kernel_thread_start(thread_continue_t fn, void *arg, thread_t *out) {
    if (out) *out = nullptr;
    fn(arg, 0);
    return KERN_SUCCESS;
}

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)

int main() {
    IOPMrootDomain root;
    // Pre-seed initial settings before probe to verify copyPMSetting syncs registered keys only.
    root.initialSettings[kIOPMSettingWakeOnACChangeKey] = 0u;
    root.initialSettings[kIOPMSettingSleepOnPowerButtonKey] = 0u;
    IOService::mockRoot = &root;

    CHECK(sheng_power_mode == SHENG_PM_AUTO);
    CHECK(sheng_pm_settings_mask == SHENG_PM_SETTINGS_DEFAULT);
    CHECK(sheng_charge_limit_pct == SHENG_CHARGE_LIMIT_OFF);
    CHECK(sheng_kb_backlight_level == 0u);
    CHECK(sheng_led_mode == SHENG_LED_MODE_AUTO);

    sheng_power_policy_probe();
    CHECK(sheng_power_policy_stats[0] == 2);
    // Second probe call must be idempotent.
    const size_t keyCount = root.registeredKeys.size();
    sheng_power_policy_probe();
    CHECK(root.registeredKeys.size() == keyCount && keyCount == 5);
    CHECK(root.registeredSources == (kIOPMSupportedOnAC | kIOPMSupportedOnBatt));
    std::set<std::string> keys(root.registeredKeys.begin(), root.registeredKeys.end());
    CHECK(keys.count(kIOPMSettingSleepOnPowerButtonKey) == 0);
    CHECK(keys.count(kIOPMSettingWakeOnClamshellKey) == 1);
    CHECK(keys.count(kIOPMSettingWakeOnACChangeKey) == 1);
    CHECK(keys.count(kIOPMSettingDisplaySleepUsesDimKey) == 1);
    CHECK(keys.count(kIOPMSettingSilentRunningKey) == 1);
    CHECK(keys.count(kIOPMSettingProModeControl) == 1);
    // Pre-seeded Wake On AC Change = 0 took effect during probe; unregistered Sleep On Power Button = 0 did not.
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_WAKE_ON_AC) == 0u);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_SLEEP_ON_PWR_BTN) != 0u);

    // AC state updates bit 16 without disturbing bits 0..5.
    sheng_power_policy_set_ac(1);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_AC_CONNECTED) != 0u);
    CHECK(sheng_power_policy_stats[3] == 1);
    sheng_power_policy_set_ac(1);
    CHECK(sheng_power_policy_stats[3] == 1);
    sheng_power_policy_set_ac(0);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_AC_CONNECTED) == 0u);
    CHECK(sheng_power_policy_stats[3] == 2);

    // PMSetting callbacks with OSNumber and OSBoolean.
    OSNumber n0(0), n1(1);
    OSBoolean bFalse(false), bTrue(true);
    OSObject unknown;
    // Sleep On Power Button is unregistered, so dispatching 0 must leave bit 0 set and ignore the callback.
    const int32_t cbBefore = sheng_power_policy_stats[1];
    root.dispatch(kIOPMSettingSleepOnPowerButtonKey, &n0);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_SLEEP_ON_PWR_BTN) != 0u);
    CHECK(sheng_power_policy_stats[1] == cbBefore);
    root.dispatch(kIOPMSettingWakeOnClamshellKey, &bFalse);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_WAKE_ON_CLAMSHELL) == 0u);
    root.dispatch(kIOPMSettingWakeOnACChangeKey, &bTrue);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_WAKE_ON_AC) != 0u);
    root.dispatch(kIOPMSettingDisplaySleepUsesDimKey, &unknown);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_DISPLAY_DIM) != 0u);
    root.dispatch(kIOPMSettingDisplaySleepUsesDimKey, nullptr);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_DISPLAY_DIM) != 0u);

    // SilentRunning / ProModeControl sync sheng_power_mode before userspace override, and refresh backlight.
    const unsigned refreshBefore = gRefreshCalls;
    root.dispatch(kIOPMSettingSilentRunningKey, &n1);
    CHECK((sheng_pm_settings_mask & SHENG_PM_BIT_SILENT_RUNNING) != 0u);
    CHECK(sheng_power_mode == SHENG_PM_LOW_POWER);
    CHECK(gRefreshCalls == refreshBefore + 1);

    root.dispatch(kIOPMSettingSilentRunningKey, &n0);
    CHECK(sheng_power_mode == SHENG_PM_AUTO);
    CHECK(gRefreshCalls == refreshBefore + 2);

    root.dispatch(kIOPMSettingProModeControl, &n1);
    CHECK(sheng_power_mode == SHENG_PM_HIGH_POWER);
    CHECK(gRefreshCalls == refreshBefore + 3);

    root.dispatch(kIOPMSettingProModeControl, &n0);
    CHECK(sheng_power_mode == SHENG_PM_AUTO);
    CHECK(gRefreshCalls == refreshBefore + 4);

    // Userspace override via sysctl takes precedence over subsequent SilentRunning / ProMode callbacks.
    sheng_power_policy_set_mode(SHENG_PM_LOW_POWER, 1);
    CHECK(sheng_power_mode == SHENG_PM_LOW_POWER);
    CHECK(sheng_power_policy_stats[2] == 1);
    CHECK(gRefreshCalls == refreshBefore + 5);

    root.dispatch(kIOPMSettingSilentRunningKey, &n0);
    root.dispatch(kIOPMSettingProModeControl, &n1);
    CHECK(sheng_power_mode == SHENG_PM_LOW_POWER);

    sheng_power_policy_set_mode(SHENG_PM_AUTO, 1);
    CHECK(sheng_power_mode == SHENG_PM_AUTO);
    root.dispatch(kIOPMSettingSilentRunningKey, &n1);
    CHECK(sheng_power_mode == SHENG_PM_AUTO);

    // Invalid mode values are ignored safely.
    sheng_power_policy_set_mode(3u, 1);
    CHECK(sheng_power_mode == SHENG_PM_AUTO);
    sheng_power_policy_set_mode(99u, 0);
    CHECK(sheng_power_mode == SHENG_PM_AUTO);

    if (gSettingHandle) { gSettingHandle->release(); gSettingHandle = nullptr; }
    printf("policy-cpp: %u checks\n", checks);
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)
    c_src = tmp_path / 'pure_policy_host.c'
    c_src.write_text(PURE_C_TEST)
    c_exe = tmp_path / 'pure-policy-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(PACKAGE), str(c_src), '-o', str(c_exe)], check=True)
    res_c = subprocess.run([str(c_exe)], capture_output=True, text=True)
    sys.stderr.write(res_c.stderr)
    if res_c.returncode != 0:
        raise SystemExit('FAIL: pure C power-policy host tests')
    print(res_c.stdout.strip())

    # Compile pure header under C++17 too.
    cpp_hdr = tmp_path / 'pure_policy_host.cpp'
    cpp_hdr.write_text(PURE_C_TEST)
    cpp_hdr_exe = tmp_path / 'pure-policy-host-cpp'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(PACKAGE), str(cpp_hdr), '-o', str(cpp_hdr_exe)], check=True)
    res_cpp_hdr = subprocess.run([str(cpp_hdr_exe)], capture_output=True, text=True)
    sys.stderr.write(res_cpp_hdr.stderr)
    if res_cpp_hdr.returncode != 0:
        raise SystemExit('FAIL: pure C++17 power-policy header tests')

    mock_inc = tmp_path / 'mock_inc'
    for rel, content in MOCK_IOKIT_HEADERS.items():
        dst = mock_inc / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content)
    beh_src = tmp_path / 'policy_behavior_host.cpp'
    beh_src.write_text(BEHAVIOR_CPP_TEST)
    beh_exe = tmp_path / 'policy-behavior-host'
    subprocess.run(['c++', '-std=c++17', '-DXNU_TARGET_OS_OSX=1', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-parameter', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(mock_inc), '-I', str(PACKAGE), str(beh_src), '-o', str(beh_exe)], check=True)
    res_beh = subprocess.run([str(beh_exe)], capture_output=True, text=True)
    sys.stderr.write(res_beh.stderr)
    if res_beh.returncode != 0:
        raise SystemExit('FAIL: ShengPowerPolicy.cpp behavior host tests')
    print(res_beh.stdout.strip())

# Verify BootDiagExport.c sysctl wiring and root-only flags.
export_src = (PACKAGE / 'BootDiagExport.c').read_text()
for name in ('unixnu_power_mode', 'unixnu_charge_limit', 'unixnu_kb_backlight', 'unixnu_led_mode'):
    marker = f'SYSCTL_PROC(_kern, OID_AUTO, {name}, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED'
    if marker not in export_src:
        raise SystemExit(f'FAIL: BootDiagExport.c missing root-only RW sysctl {name}')
    if f'{name}, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY' in export_src:
        raise SystemExit(f'FAIL: {name} must NOT set CTLFLAG_ANYBODY')
for marker in ('unixnu_require_root', 'unixnu_pm_settings', 'sheng_battery_charge_limit_refresh',
               'sheng_kb_backlight_apply', 'sheng_led_refresh'):
    if marker not in export_src:
        raise SystemExit(f'FAIL: BootDiagExport.c missing {marker!r}')

builder_src = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
for marker in ("'ShengPowerPolicy'", "'ShengPowerPolicy.cpp'", "'ShengPowerPolicy.h'",
               "'ShengLed'", "'ShengLed.cpp'", "'ShengLed.h'"):
    if marker not in builder_src:
        raise SystemExit(f'FAIL: build-gop-legacy-display-27.py missing {marker}')

# Verify ButtonProbe.cpp unconditionally stretches short power-button taps to 420 ms on macOS.
button_src = (PACKAGE / 'ButtonProbe.cpp').read_text()
for marker in ('420ull * NSEC_PER_MSEC', 'powerHoldUntil = nowAbs + powerHoldDelta;'):
    if marker not in button_src:
        raise SystemExit(f'FAIL: ButtonProbe.cpp missing {marker!r}')
for forbidden in ('sheng_power_should_hold_power_btn', 'SHENG_PM_BIT_SLEEP_ON_PWR_BTN', 'ShengPowerPolicy.h'):
    if forbidden in button_src:
        raise SystemExit(f'FAIL: ButtonProbe.cpp must NOT gate power-button hold on {forbidden!r}')

print('PASS: power policy host tests')
