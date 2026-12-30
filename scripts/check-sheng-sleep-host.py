#!/usr/bin/env python3
"""Host tests of sheng's platform sleep wake sources (package/tests/sheng_sleep_host.c, package/ShengSleep.h)
and real ShengSleep.cpp integration behavior (packed 64-bit generation/intent, WakeOnClamshell, reversed sleep)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'sheng-sleep-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/sheng_sleep_host.c'), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: sheng sleep host tests')
print(result.stdout.strip())
sleep_src = (PACKAGE / 'ShengSleep.cpp').read_text()
if 'armcpu_sleep_psci_control(1, 0x40000004u)' not in sleep_src:
    raise SystemExit('FAIL: ShengSleep.cpp must default platform-sleep-psci to core-level 0x40000004u')
if 'armcpu_sleep_psci_control(1, 0x41000044u)' in sleep_src:
    raise SystemExit('FAIL: ShengSleep.cpp must not default to cluster 0x41000044u (resets to fastboot on wake)')
if sleep_src.index('sheng_dp_sleep_quiesce()') > sleep_src.index('sheng_display_standby_sleep_quiesce_gen('):
    raise SystemExit('FAIL: ShengSleep.cpp must call sheng_dp_sleep_quiesce() BEFORE sheng_display_standby_sleep_quiesce_gen()')
if sleep_src.index('sheng_dp_sleep_quiesce()') > sleep_src.index('sheng_display_standby_sleep_quiesce()'):
    raise SystemExit('FAIL: ShengSleep.cpp legacy weak fallback must appear after sleepWake()')
psci_patch = (ROOT / 'patches/xnu-12377/sheng-psci-idle.patch').read_text()
for marker in ('+\t\t\tsheng_clean_poc(cpu_data_ptr, sizeof(cpu_data_t));',
               '+\t\t\tsheng_clean_poc(CpuDataEntries, sizeof(CpuDataEntries));',
               '+\t\t\tsheng_clean_poc(&cpu_ttep, sizeof(cpu_ttep));',
               '+\t\t\tsheng_clean_poc(&wake_abstime, sizeof(wake_abstime));'):
    if marker not in psci_patch:
        raise SystemExit(f'FAIL: sheng-psci-idle.patch missing sleep-hook PoC clean: {marker!r}')

MOCK_HEADERS = {
    'IOKit/IOLib.h': r'''
#pragma once
#include <stdint.h>
typedef int IOReturn;
typedef uint32_t natural_t;
typedef uint32_t IOOptionBits;
typedef uint64_t IOByteCount;
typedef size_t vm_size_t;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr uint32_t kIOMapAnywhere = 0;
constexpr uint32_t kIOMapInhibitCache = 0;
static inline void IOLog(const char *, ...) {}
static inline void IOSleep(unsigned) {}
''',
    'IOKit/IOMemoryDescriptor.h': '#pragma once\nclass IOMemoryMap { public: uintptr_t getVirtualAddress() const { return 0; } };\n',
    'IOKit/IODeviceMemory.h': r'''
#pragma once
#include <IOKit/IOMemoryDescriptor.h>
class IODeviceMemory {
public:
    static IODeviceMemory *withRange(uint64_t, IOByteCount) { return nullptr; }
    IOMemoryMap *map(uint32_t) { return nullptr; }
    void release() {}
};
''',
    'IOKit/IOMessage.h': r'''
#pragma once
constexpr uint32_t kIOMessageSystemWillSleep = 0xe0000280u;
constexpr uint32_t kIOMessageSystemWillNotSleep = 0xe0000290u;
constexpr uint32_t kIOMessageSystemWillPowerOn = 0xe0000320u;
constexpr uint32_t kIOMessageSystemHasPoweredOn = 0xe0000300u;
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
static inline kern_return_t kernel_thread_start(thread_continue_t, void *, thread_t *) { return KERN_SUCCESS; }
''',
    'kern/clock.h': '#pragma once\n',
    'pexpert/pexpert.h': r'''
#pragma once
#include <stdint.h>
static inline int PE_parse_boot_argn(const char *, void *, int) { return 0; }
''',
    'IOKit/pwr_mgt/RootDomain.h': r'''
#pragma once
#include <IOKit/IOLib.h>
#include <string>
#include <vector>
class IOService;
class IONotifier {};
class IOPMrootDomain {
public:
    std::vector<std::string> userActiveReasons;
    std::vector<std::string> wakeEventReasons;
    void requestUserActive(void *, const char *reason) {
        userActiveReasons.push_back(reason ? reason : "");
    }
    void claimSystemWakeEvent(void *, IOOptionBits, const char *reason) {
        wakeEventReasons.push_back(reason ? reason : "");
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
typedef IOReturn (*IOServiceInterestHandler)(void *, void *, natural_t, IOService *, void *, vm_size_t);
static inline IONotifier *registerSleepWakeInterest(IOServiceInterestHandler, void *, void *) { return nullptr; }
''',
}

INTEGRATION_DRIVER = r'''
#ifndef __APPLE__
#define weak_import weak
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "ShengSleep_host.cpp"

static unsigned gChecks = 0;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "sheng_sleep_int:%d: FAILED: %s\n", __LINE__, #x); exit(1); } ++gChecks; } while (0)

// Injectable board/platform hooks observed by the real ShengSleep.cpp callbacks.
static std::vector<std::string> gOrder;
static unsigned gPowerKeyPressed = 0;
static unsigned gKbReconcileCalls = 0;
static unsigned gBacklightReconcileCalls = 0;
static uint32_t gBacklightLastGen = 0;
static int gAlsQuiesceRc = 1;
static int gVideoQuiesceRc = 1;
static int gUsbQuiesceRc = 1;
static int gUsbWakeRc = 1;
static uint32_t gSleepingAtUsbWake = 0;
static uint32_t gMaskAtVideoQuiesce = 0xffffffffu;
static uint32_t gUsbQuiescingAtVideoQuiesce = 0xffffffffu;
static uint32_t gUsbQuiescingDuringUsbQuiesce = 0u;
static uint32_t gGenAtAlsQuiesce = 0u;

extern "C" {
volatile uint32_t sheng_pm_settings_mask = SHENG_PM_SETTINGS_DEFAULT;
volatile struct armcpu_sleep_stats armcpu_sleep_stats = {};
volatile int32_t native_buttons_stats[10] = {3};
volatile int32_t native_keyboard_stats[17] = {7};
int armcpu_sleep_register(const struct armcpu_sleep_board *) { return 0; }
int armcpu_sleep_register_deep(int (*)(void), void (*)(void)) { return 0; }
int armcpu_sleep_psci_control(int, uint32_t) { return 0; }
int sheng_buttons_sleep_check(void) { return gPowerKeyPressed ? 1 : 0; }
int sheng_als_hid_sleep_quiesce(void) {
    gGenAtAlsQuiesce = __atomic_load_n(&sheng_system_sleep_gen, __ATOMIC_ACQUIRE);
    gOrder.push_back("als_quiesce");
    return gAlsQuiesceRc;
}
void sheng_audio_sleep_quiesce(void) { gOrder.push_back("audio_quiesce"); }
void sheng_bt_sleep_quiesce(void) { gOrder.push_back("bt_quiesce"); }
void sheng_gpu_sleep_quiesce(void) { gOrder.push_back("gpu_quiesce"); }
void sheng_cpufreq_sleep_quiesce(void) { gOrder.push_back("cpufreq_quiesce"); }
int sheng_video_sleep_quiesce(void) {
    gMaskAtVideoQuiesce = __atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE);
    gUsbQuiescingAtVideoQuiesce = __atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE);
    gOrder.push_back("video_quiesce");
    return gVideoQuiesceRc;
}
void sheng_wifi_awdl_sleep_quiesce(void) { gOrder.push_back("awdl_quiesce"); }
void sheng_wifi_sleep_radio(int sleeping) { gOrder.push_back(sleeping ? "wifi_quiesce" : "wifi_wake"); }
void sheng_dp_sleep_quiesce(void) { gOrder.push_back("dp_quiesce"); }
void sheng_dp_sleep_wake(void) { gOrder.push_back("dp_wake"); }
void sheng_display_standby_sleep_quiesce(void) { gOrder.push_back("standby_quiesce"); }
int qcom_dwc3_sleep_quiesce(void) {
    gUsbQuiescingDuringUsbQuiesce = __atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE);
    gOrder.push_back("usb_quiesce");
    return gUsbQuiesceRc;
}
int qcom_dwc3_sleep_wake(void) {
    gSleepingAtUsbWake = __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE);
    gOrder.push_back("usb_wake");
    return gUsbWakeRc;
}
extern uint32_t gStrongFakeWakeGen;
void sheng_display_standby_wake_async(void) { ++gStrongFakeWakeGen; gOrder.push_back("standby_wake"); }
void sheng_backlight_reconcile_wake(uint32_t wake_gen) { ++gBacklightReconcileCalls; gBacklightLastGen = wake_gen; }
void sheng_keyboard_blank_changed(void) { ++gKbReconcileCalls; }
void boot_reset_watchdog_ping(void) {}
int boot_reset_watchdog_sleep_suspend(void) { return 0; }
void boot_reset_watchdog_sleep_resume(void) {}
void sheng_power_policy_probe(void) {}
void sheng_led_probe(void) {}
}

static uint8_t gTlmmMem[SHENG_SLEEP_GPIO_COUNT * TB_GPIO_STRIDE];
static void setLidOpen(bool open) {
    *reg(SHENG_SLEEP_LID_GPIO, kIo) = open ? 1u : 0u;
}
static void resetTlmm(bool lidOpen) {
    memset(gTlmmMem, 0, sizeof gTlmmMem);
    gTlmm = reinterpret_cast<uintptr_t>(gTlmmMem);
    *reg(SHENG_SLEEP_LID_GPIO, kIntrCfg) = 0x7fu;
    *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 1u;
    setLidOpen(lidOpen);
}

int main() {
    IOPMrootDomain root;
    IOService::mockRoot = &root;
    resetTlmm(false);

    // 1. 30 s WillSleep window + lid open + prepare() + WillNotSleep reconciliation.
    //    Verify ALL 11 hooks obey APSS DRV ordering (USB quiesced LAST after display standby;
    //    USB woken FIRST while sheng_system_sleeping is still 1, before standby/DP/Wi-Fi).
    gOrder.clear();
    gAlsQuiesceRc = 1; gVideoQuiesceRc = 1; gUsbQuiesceRc = 1; gUsbWakeRc = 1;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(sheng_system_sleeping == 1u);
    CHECK(gOrder.size() == 11 &&
          gOrder[0] == "als_quiesce" && gOrder[1] == "audio_quiesce" &&
          gOrder[2] == "bt_quiesce" && gOrder[3] == "gpu_quiesce" &&
          gOrder[4] == "cpufreq_quiesce" && gOrder[5] == "video_quiesce" &&
          gOrder[6] == "awdl_quiesce" && gOrder[7] == "wifi_quiesce" &&
          gOrder[8] == "dp_quiesce" && gOrder[9] == "standby_quiesce" &&
          gOrder[10] == "usb_quiesce");
    const uint32_t expectedAll = SHENG_SLEEP_Q_ALS | SHENG_SLEEP_Q_AUDIO | SHENG_SLEEP_Q_BT |
                                 SHENG_SLEEP_Q_GPU | SHENG_SLEEP_Q_CPUFREQ | SHENG_SLEEP_Q_VIDEO |
                                 SHENG_SLEEP_Q_AWDL | SHENG_SLEEP_Q_WIFI | SHENG_SLEEP_Q_DP |
                                 SHENG_SLEEP_Q_DISPLAY | SHENG_SLEEP_Q_USB;
    CHECK(__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) == expectedAll);
    CHECK(gGenAtAlsQuiesce == 1u && __atomic_load_n(&sheng_system_sleep_gen, __ATOMIC_ACQUIRE) == 1u);
    CHECK(gMaskAtVideoQuiesce == 0u && gUsbQuiescingAtVideoQuiesce == 0u);
    CHECK(gUsbQuiescingDuringUsbQuiesce == 1u && __atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 1u);
    const uint64_t gen1State = __atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE);
    CHECK(sheng_sleep_state_active(gen1State) == 1u && sheng_sleep_state_intent(gen1State) == 0u);

    // Lid opens during WillSleep with WakeOnClamshell=1: records intent without clearing sheng_system_sleeping.
    setLidOpen(true);
    sheng_sleep_note_lid_state(false);
    CHECK(sheng_system_sleeping == 1u);
    CHECK(sheng_sleep_state_intent(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE)) == 1u);

    // prepare() keeps lid armed level-high enabled and preserves latched INTR_STATUS for immediate exit.
    *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 1u;
    prepare();
    CHECK(*reg(SHENG_SLEEP_LID_GPIO, kIntrCfg) == 0x73u);
    CHECK(*reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) == 1u);
    restore();

    // WillNotSleep restores USB APSS votes FIRST (while sheng_system_sleeping == 1), then clears sleeping,
    // notifies keyboard & backlight, resumes standby/DP/Wi-Fi, and requests user activity.
    gOrder.clear();
    gSleepingAtUsbWake = 0;
    gKbReconcileCalls = 0; gBacklightReconcileCalls = 0;
    root.userActiveReasons.clear();
    sleepWake(nullptr, nullptr, kIOMessageSystemWillNotSleep, nullptr, nullptr, 0);
    CHECK(sheng_system_sleeping == 0u);
    CHECK(__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) == 0u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 0u);
    CHECK(gSleepingAtUsbWake == 1u);
    CHECK(gOrder.size() == 4 && gOrder[0] == "usb_wake" && gOrder[1] == "standby_wake" &&
          gOrder[2] == "dp_wake" && gOrder[3] == "wifi_wake");
    CHECK(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE) == 0ull);
    CHECK(gKbReconcileCalls == 1u && gBacklightReconcileCalls == 1u && gBacklightLastGen == gStrongFakeWakeGen && gStrongFakeWakeGen == 1u);
    CHECK(root.userActiveReasons.size() == 1 && root.userActiveReasons[0] == "sheng lid");

    // 2. Lid open then re-close during WillSleep must clear intent and suppress requestUserActive.
    setLidOpen(false);
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    const uint32_t gen2 = sheng_sleep_state_active(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE));
    CHECK(gen2 == 2u);
    setLidOpen(true);
    sheng_sleep_note_lid_state(false);
    CHECK(sheng_sleep_state_intent(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE)) == 2u);
    setLidOpen(false);
    sheng_sleep_note_lid_state(true);
    CHECK(sheng_sleep_state_intent(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE)) == 0u);
    *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 1u;
    prepare();
    CHECK(*reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) == 0u);
    restore();
    root.userActiveReasons.clear();
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(root.userActiveReasons.empty());

    // 3. Packed 64-bit gSleepGenState: delayed gen-N CAS cannot overwrite gen-(N+1)'s intent.
    setLidOpen(false);
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    uint64_t staleGen3 = __atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE);
    CHECK(sheng_sleep_state_active(staleGen3) == 3u);
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    setLidOpen(true);
    sheng_sleep_note_lid_state(false);
    const uint64_t liveGen4 = __atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE);
    CHECK(sheng_sleep_state_active(liveGen4) == 4u && sheng_sleep_state_intent(liveGen4) == 4u);
    // Simulate delayed writer from gen 3 trying to CAS staleGen3 -> pack(3, 3): MUST fail and preserve pack(4, 4).
    const bool staleCasOk = __atomic_compare_exchange_n(
        &gSleepGenState, &staleGen3, sheng_sleep_state_pack(3u, 3u), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    CHECK(!staleCasOk);
    CHECK(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE) == liveGen4);
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);

    // 4. Stale ShengWakePower cleared at WillSleep so reversed sleep without prepare() does NOT wake full.
    setLidOpen(false);
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    prepare();
    gPowerKeyPressed = 1;
    CHECK(shouldWake(SHENG_SLEEP_POWER_INTID) == 1);
    CHECK(gSource == ShengWakePower);
    gPowerKeyPressed = 0;
    restore();
    root.userActiveReasons.clear();
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(root.userActiveReasons.size() == 1 && root.userActiveReasons[0] == "sheng power");
    // Now start next sleep (WillSleep) and reverse straight to HasPoweredOn WITHOUT calling prepare().
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(gSource == ShengWakeNone);
    root.userActiveReasons.clear();
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(root.userActiveReasons.empty());

    // 5. WakeOnClamshell=0 suppresses lid intent, masks lid IRQ, rejects lid shouldWake, and skips lid userActive,
    //    while still waking keyboard thread on HasPoweredOn and honoring power-key wake.
    __atomic_store_n(&sheng_pm_settings_mask, SHENG_PM_SETTINGS_DEFAULT & ~SHENG_PM_BIT_WAKE_ON_CLAMSHELL, __ATOMIC_RELEASE);
    setLidOpen(false);
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    setLidOpen(true);
    sheng_sleep_note_lid_state(false);
    CHECK(sheng_sleep_state_intent(__atomic_load_n(&gSleepGenState, __ATOMIC_ACQUIRE)) == 0u);
    *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 1u;
    prepare();
    CHECK((*reg(SHENG_SLEEP_LID_GPIO, kIntrCfg) & SHENG_SLEEP_INTR_ENABLE) == 0u);
    CHECK(*reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) == 0u);
    CHECK(shouldWake(SHENG_SLEEP_LID_INTID) == 0);
    gPowerKeyPressed = 1;
    CHECK(shouldWake(SHENG_SLEEP_POWER_INTID) == 1);
    gPowerKeyPressed = 0;
    restore();
    gKbReconcileCalls = 0;
    root.userActiveReasons.clear();
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(gKbReconcileCalls == 1u);
    CHECK(root.userActiveReasons.size() == 1 && root.userActiveReasons[0] == "sheng power");

    // 6. Return-coded quiesce masks (ALS, video, USB): 0 or <0 leaves corresponding bit clear;
    //    WillPowerOn wakes USB FIRST (before IOKit setPowerState(ON)) while sheng_system_sleeping == 1,
    //    and HasPoweredOn still runs idempotent usb_wake before standby/DP/Wi-Fi.
    setLidOpen(false);
    gAlsQuiesceRc = 0; gVideoQuiesceRc = 0; gUsbQuiesceRc = 0;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    const uint32_t partialMask = __atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE);
    CHECK((partialMask & (SHENG_SLEEP_Q_ALS | SHENG_SLEEP_Q_VIDEO | SHENG_SLEEP_Q_USB)) == 0u);
    gOrder.clear();
    gSleepingAtUsbWake = 0;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillPowerOn, nullptr, nullptr, 0);
    CHECK(sheng_system_sleeping == 1u && gSleepingAtUsbWake == 1u);
    CHECK(gOrder.size() == 1 && gOrder[0] == "usb_wake");
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(sheng_system_sleeping == 0u);
    CHECK(gOrder.size() == 5 && gOrder[0] == "usb_wake" && gOrder[1] == "usb_wake" &&
          gOrder[2] == "standby_wake" && gOrder[3] == "dp_wake" && gOrder[4] == "wifi_wake");

    gAlsQuiesceRc = 1; gVideoQuiesceRc = 1; gUsbQuiesceRc = -1; gUsbWakeRc = -1;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(gMaskAtVideoQuiesce == 0u && gUsbQuiescingAtVideoQuiesce == 0u && gUsbQuiescingDuringUsbQuiesce == 1u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 0u);
    CHECK((__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) & SHENG_SLEEP_Q_USB) == 0u);
    CHECK((__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) & (SHENG_SLEEP_Q_ALS | SHENG_SLEEP_Q_VIDEO)) ==
          (SHENG_SLEEP_Q_ALS | SHENG_SLEEP_Q_VIDEO));
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) == 0u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 0u);

    // 7. USB wake failure (usbWakeRc < 0) keeps sheng_usb_sleep_quiescing==1 protecting TCS 2,
    //    and a subsequent back-to-back WillSleep (dark-wake re-sleep with usbQuiesceRc==0)
    //    clears sheng_sleep_quiesce_mask at entry while preserving sheng_usb_sleep_quiescing==1
    //    until a real qcom_dwc3_sleep_wake() >= 0 succeeds!
    gUsbQuiesceRc = 1; gUsbWakeRc = -1;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK((__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) & SHENG_SLEEP_Q_USB) != 0u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 1u);
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) == 0u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 1u); // still guarded because wake failed!
    // Re-sleep while USB still quiesced (usbRc==0 "already quiesced"): mask clears at entry, TCS 2 guard stays 1!
    gMaskAtVideoQuiesce = 0xffffffffu; gUsbQuiescingAtVideoQuiesce = 0u;
    gUsbQuiesceRc = 0;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(gMaskAtVideoQuiesce == 0u && gUsbQuiescingAtVideoQuiesce == 1u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 1u);
    CHECK((__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) & SHENG_SLEEP_Q_USB) != 0u);
    // Clean wake (usbWakeRc == 1) clears both sheng_usb_sleep_quiescing and sheng_sleep_quiesce_mask;
    // then next normal Sleep #2 sees both 0 at video_quiesce!
    gUsbWakeRc = 1;
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 0u);
    CHECK(__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) == 0u);
    gMaskAtVideoQuiesce = 0xffffffffu; gUsbQuiescingAtVideoQuiesce = 0xffffffffu;
    gUsbQuiesceRc = 0;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(gMaskAtVideoQuiesce == 0u && gUsbQuiescingAtVideoQuiesce == 0u);
    CHECK(__atomic_load_n(&sheng_usb_sleep_quiescing, __ATOMIC_ACQUIRE) == 0u);
    CHECK((__atomic_load_n(&sheng_sleep_quiesce_mask, __ATOMIC_ACQUIRE) & SHENG_SLEEP_Q_USB) == 0u);
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    gUsbQuiesceRc = 1; gUsbWakeRc = 1;

    printf("sheng sleep integration host: %u checks PASS\n", gChecks);
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)
    mock_inc = tmp_path / 'mock_inc'
    for rel, content in MOCK_HEADERS.items():
        dst = mock_inc / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content)
    sanitized = (sleep_src
                 .replace('__asm__ volatile("dsb sy" ::: "memory");', '__atomic_thread_fence(__ATOMIC_SEQ_CST);')
                 .replace('__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));', 'hz = 19200000ull;'))
    (tmp_path / 'ShengSleep_host.cpp').write_text(sanitized)
    driver = tmp_path / 'sheng_sleep_integration_host.cpp'
    driver.write_text(INTEGRATION_DRIVER)
    strong_wake = tmp_path / 'sleep_strong_wake_gen.cpp'
    strong_wake.write_text(r'''
#include <cstdint>
extern "C" {
uint32_t gStrongFakeWakeGen = 0u;
uint32_t sheng_display_standby_wake_gen(void) { return gStrongFakeWakeGen; }
}
''')
    exe = tmp_path / 'sheng-sleep-integration-host'
    subprocess.run(['c++', '-std=c++17', '-DXNU_TARGET_OS_OSX=1', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-function', '-Wno-unused-variable', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(tmp_path), '-I', str(mock_inc),
                    '-I', str(PACKAGE), str(driver), str(strong_wake), '-o', str(exe)], check=True)
    res = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stderr.write(res.stderr)
    if res.returncode != 0:
        raise SystemExit('FAIL: sheng sleep integration host tests')
    print(res.stdout.strip())

print('PASS: sheng sleep host tests')
