#!/usr/bin/env python3
"""Host ASan/UBSan suite for ThermalProbe, multi-source ThermalLevel fusion, IOPM notifications, and sleep/panel gating."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"

MULTI_SOURCE_C = r"""// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "ThermalLevel.h"

static void set_groups(int32_t g[THERMAL_GROUPS], int32_t d0, int32_t d1, int32_t d2,
                       int32_t cpuss, int32_t gpu, int32_t other) {
    for (unsigned i = 0; i < THERMAL_GROUPS; ++i) g[i] = THERMAL_NONE;
    g[THERMAL_GROUP_CPU_D0] = d0;
    g[THERMAL_GROUP_CPU_D1] = d1;
    g[THERMAL_GROUP_CPU_D2] = d2;
    g[THERMAL_GROUP_CPUSS] = cpuss;
    g[THERMAL_GROUP_GPU] = gpu;
    g[THERMAL_GROUP_OTHER] = other;
}

static void test_sampler_period(void) {
    assert(thermal_sampler_period_ms(100, 1, 0) == 0);
    assert(thermal_sampler_period_ms(100, 1, 1) == 0);
    assert(thermal_sampler_period_ms(100, 0, 1) == 1000);
    assert(thermal_sampler_period_ms(2000, 0, 1) == 2000);
    assert(thermal_sampler_period_ms(100, 0, 0) == 100);
}

static void test_stats_helpers(void) {
    assert(thermal_level_batt_mc_from_stats(2, 1, 4200) == THERMAL_NONE);
    assert(thermal_level_batt_mc_from_stats(4, 0, 4200) == THERMAL_NONE);
    assert(thermal_level_batt_mc_from_stats(4, 1, 0) == THERMAL_NONE);
    assert(thermal_level_batt_mc_from_stats(4, 1, 9500) == THERMAL_NONE);
    assert(thermal_level_batt_mc_from_stats(4, 1, 4200) == 42000);
    assert(thermal_level_batt_mc_from_stats(3, 3, 5215) == 52150);

    assert(thermal_level_charger_from_stats(-1) == THERMAL_NONE);
    assert(thermal_level_charger_from_stats(0) == 0);
    assert(thermal_level_charger_from_stats(12) == 12);

    assert(thermal_level_iopm_warning(THERMAL_LEVEL_NOMINAL) == 0u);
    assert(thermal_level_iopm_warning(THERMAL_LEVEL_MODERATE) == 0u);
    assert(thermal_level_iopm_warning(THERMAL_LEVEL_HEAVY) == 0u);
    assert(thermal_level_iopm_warning(THERMAL_LEVEL_TRAPPING) == 100u);
    assert(thermal_level_iopm_warning(THERMAL_LEVEL_SLEEPING) == 110u);
    assert(thermal_level_iopm_warning(99u) == 0u);
}

static void test_multisource_fusion_and_hysteresis(void) {
    struct thermal_level_state s;
    struct thermal_level_ext_state ext;
    thermal_level_init(&s);
    thermal_level_ext_init(&ext);
    int32_t g[THERMAL_GROUPS];
    uint32_t samples = 0;

    // Nominal baseline.
    set_groups(g, 55000, 58000, 60000, 55000, 52000, 48000);
    struct thermal_level_ext_input in = {35000, 0, 1000000000ull};
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_NOMINAL);

    // Battery pack temperature: 42 C -> Moderate, 45 C -> Heavy, 48 C -> Trapping; 1.5 C hysteresis.
    in.batt_mc = 42000;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_MODERATE);
    in.batt_mc = 41000; // within 1.5 C hysteresis (40.5 C)
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_MODERATE);
    in.batt_mc = 45000;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    in.batt_mc = 48000;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_TRAPPING);
    in.batt_mc = 46600; // holds trapping above 46.5 C
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_TRAPPING);
    in.batt_mc = 40400; // drops cleanly to nominal
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_NOMINAL);

    // Charger BmThermalLevel fusion with hysteresis (8 / 12 / 15, hyst 2).
    in.batt_mc = 35000;
    in.charger_level = 8;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_MODERATE);
    in.charger_level = 7; // inside hysteresis (>= 6)
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_MODERATE);
    in.charger_level = 12;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    in.charger_level = 15;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_TRAPPING);
    in.charger_level = 5;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_NOMINAL);

    // TSENS CPUSS & OTHER fusion with hysteresis.
    in.charger_level = 0;
    set_groups(g, 55000, 55000, 55000, 90000, 55000, 48000);
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_MODERATE);
    set_groups(g, 55000, 55000, 55000, 88500, 55000, 48000);
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_MODERATE);
    set_groups(g, 55000, 55000, 55000, 55000, 55000, 92000); // OTHER 92 C -> Heavy
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    set_groups(g, 55000, 55000, 55000, 55000, 55000, 50000);
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_NOMINAL);
}

static void test_sustained_critical_sleeping(void) {
    struct thermal_level_state s;
    struct thermal_level_ext_state ext;
    thermal_level_init(&s);
    thermal_level_ext_init(&ext);
    int32_t g[THERMAL_GROUPS];
    uint32_t samples = 0;

    // 1. Brief SoC 108 C spike (< 3 s) must NOT enter SLEEPING and resets timer when cooled.
    set_groups(g, 60000, 60000, 108000, 60000, 60000, 50000);
    struct thermal_level_ext_input in = {35000, 0, 10000000000ull};
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    in.now_ns = 12500000000ull; // +2.5 s
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    // Drops to 104 C -> resets hold timer.
    set_groups(g, 60000, 60000, 104000, 60000, 60000, 50000);
    in.now_ns = 12600000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    assert(ext.crit_active == 0 && ext.sleeping == 0);

    // 2. Sustained SoC >= 108 C for >= 3.0 s -> THERMAL_LEVEL_SLEEPING (4).
    set_groups(g, 60000, 60000, 108000, 60000, 60000, 50000);
    in.now_ns = 20000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    in.now_ns = 22999999999ull;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    in.now_ns = 23000000000ull; // exactly +3.0 s
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_SLEEPING);
    assert(ext.sleeping == 1 && s.highest == THERMAL_LEVEL_SLEEPING);

    // Hysteresis: stays SLEEPING at 105.5 C, clears below 105 C.
    set_groups(g, 60000, 60000, 105500, 60000, 60000, 50000);
    in.now_ns = 24000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_SLEEPING);
    set_groups(g, 60000, 60000, 104900, 60000, 60000, 50000);
    in.now_ns = 25000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 1, ++samples, &in) == THERMAL_LEVEL_HEAVY);
    assert(ext.sleeping == 0);

    // 3. Sustained Battery >= 52 C for >= 3.0 s enters SLEEPING even when TSENS is stale!
    set_groups(g, 50000, 50000, 50000, 50000, 50000, 50000);
    in.batt_mc = 52000;
    in.now_ns = 30000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 0, samples, &in) == THERMAL_LEVEL_TRAPPING);
    in.now_ns = 33000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 0, samples, &in) == THERMAL_LEVEL_SLEEPING);
    // Holds at 50.5 C, clears at 49.9 C.
    in.batt_mc = 50500;
    in.now_ns = 34000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 0, samples, &in) == THERMAL_LEVEL_SLEEPING);
    in.batt_mc = 49900;
    in.now_ns = 35000000000ull;
    assert(thermal_level_step_multi(&s, &ext, g, 0, samples, &in) == THERMAL_LEVEL_TRAPPING);
    assert(ext.sleeping == 0);
}

int main(void) {
    test_sampler_period();
    test_stats_helpers();
    test_multisource_fusion_and_hysteresis();
    test_sustained_critical_sleeping();
    printf("PASS: thermal_level_multisource_c (all scenarios)\n");
    return 0;
}
"""

PRODUCTION_CPP = r"""// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercises production ThermalLevel.cpp (IOPMrootDomain notifications + kIOPMOverTemp + sheng_thermal_pressure_level).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#define XNU_TARGET_OS_OSX 1

using IOReturn = int;
using UInt32 = uint32_t;
using task_t = void *;
using kmod_info_t = struct { char name[64]; };
static constexpr IOReturn kIOReturnSuccess = 0;
static constexpr IOReturn kIOReturnBadArgument = -1;
static constexpr IOReturn kIOReturnUnsupported = -2;
#define kIOUserClientDefaultLockingKey "IOUserClientDefaultLocking"
#define kIOPMThermalLevelWarningKey "Thermal_Level_Warning"
#define kIOPMOverTemp (1u << 9)
#define NSEC_PER_SEC 1000000000ull

struct IOLock { std::mutex m; };
static IOLock *IOLockAlloc() { return new IOLock; }
static void IOLockLock(IOLock *l) { l->m.lock(); }
static void IOLockUnlock(IOLock *l) { l->m.unlock(); }

class OSObject {
public:
    virtual ~OSObject() = default;
    virtual void release() const {}
};
static OSObject gTrueObj;
static OSObject *const kOSBooleanTrue = &gTrueObj;
#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = nullptr; } } while (0)

class OSSymbol : public OSObject {
public:
    std::string s;
    explicit OSSymbol(const char *c) : s(c ? c : "") {}
    static const OSSymbol *withCString(const char *c) { return new OSSymbol(c); }
    void release() const override { delete this; }
};

class OSMetaClass {
public:
    static const OSMetaClass *getMetaClassWithName(const OSSymbol *) { return nullptr; }
    static void *preModLoad(const char *) { return reinterpret_cast<void *>(1); }
    static int postModLoad(void *) { return 0; }
};

struct IopmEvent { std::string key; uint32_t val; };
static std::vector<IopmEvent> gIopmEvents;
static std::vector<uint32_t> gIopmNotifs;

class IOPMrootDomain {
public:
    IOReturn systemPowerEventOccurred(const OSSymbol *event, uint32_t val) {
        gIopmEvents.push_back({event ? event->s : "", val});
        return kIOReturnSuccess;
    }
    IOReturn receivePowerNotification(UInt32 msg) {
        gIopmNotifs.push_back(msg);
        return kIOReturnSuccess;
    }
};
static IOPMrootDomain gRootDomain;
static bool gRootDomainReady = true;

class IOService : public OSObject {
public:
    virtual bool init() { return true; }
    virtual bool attach(IOService *) { return true; }
    virtual void detach(IOService *) {}
    virtual bool start(IOService *) { return true; }
    virtual void terminate() {}
    void setProperty(const char *, const char *) {}
    void setProperty(const char *, OSObject *) {}
    void registerService() {}
    static IOService *getPlatform() { static IOService plat; return &plat; }
    static IOPMrootDomain *getPMRootDomain() { return gRootDomainReady ? &gRootDomain : nullptr; }
};

struct IOExternalMethodArguments {
    uint64_t *scalarOutput;
    void *structureOutput;
    const void *structureInput;
};
struct IOExternalMethodDispatch {
    IOReturn (*function)(OSObject *, void *, IOExternalMethodArguments *);
    uint32_t a, b, c, d;
};

class IOUserClient : public IOService {
public:
    virtual bool initWithTask(task_t, void *, UInt32) { return true; }
    virtual IOReturn clientClose() { return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *args, IOExternalMethodDispatch *disp, OSObject *target, void *ref) {
        return disp->function(target, ref, args);
    }
    static OSObject *copyClientEntitlement(task_t, const char *) { return kOSBooleanTrue; }
};

#define OSDeclareDefaultStructors(cls) public: cls() = default;
#define OSDefineMetaClassAndStructors(cls, super)
#define OSTypeAlloc(cls) (new cls())
#define OSDynamicCast(cls, ptr) dynamic_cast<cls *>(ptr)

static uint64_t gNowNs = 1000000000ull;
static uint32_t gIOLogCalls = 0;
extern "C" {
kmod_info_t g_kernel_kmod_info = {"com.unixnu.test"};
int proc_selfpid(void) { return 42; }
void sheng_thermal_level_static_init(void) __asm__("__GLOBAL__sub_I_ThermalLevel.cpp");
void sheng_thermal_level_static_init(void) {}
int PE_parse_boot_argn(const char *arg, void *out, int size) {
    if (std::strcmp(arg, "thermal-level") == 0 && size >= 4) {
        uint32_t v = 1;
        std::memcpy(out, &v, 4);
        return 1;
    }
    return 0;
}
uint64_t mach_absolute_time(void) { return gNowNs; }
void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) { *n = a; }
void nanoseconds_to_absolutetime(uint64_t n, uint64_t *a) { *a = n; }
void IOLog(const char *, ...) { ++gIOLogCalls; }
}

#include "ThermalLevel.cpp"

extern "C" {
volatile uint32_t native_thermal_info[9] = {2, 1, 0, 0, 0, 0, 0, 0, 0};
volatile int32_t native_thermal_now[8] = {50000, 50000, 50000, 50000, 50000, 50000, 50000, 50000};
volatile int32_t native_battery_stats[16] = {4, 80, 4100, 0, 3200, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
volatile int32_t native_charger_stats[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
void sheng_thermal_sample(void) { native_thermal_info[1] = native_thermal_info[1] + 1; }
}

int main() {
    sheng_thermal_level_probe();
    assert(native_thermal_level_state == 1);
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gLevel.level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 1 && gIopmEvents[0].key == kIOPMThermalLevelWarningKey && gIopmEvents[0].val == 0u);
    assert(gIOLogCalls == 1);
    assert(gIopmNotifs.empty());

    // 1. Quiet pressure transitions (0 <-> 1 <-> 2): mTPL & sheng_thermal_pressure_level track full level,
    //    while IOPM thermal warning stays at 0 with ZERO duplicate notifications or log spam.
    gNowNs += 1000000000ull;
    native_battery_stats[4] = 4200; // 42 C -> Moderate (1)
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_MODERATE);
    assert(gLevel.level == THERMAL_LEVEL_MODERATE);
    assert(gIopmEvents.size() == 1);
    assert(gIOLogCalls == 1);

    gNowNs += 1000000000ull;
    native_battery_stats[4] = 4500; // 45 C -> Heavy (2)
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_HEAVY);
    assert(gLevel.level == THERMAL_LEVEL_HEAVY);
    assert(gIopmEvents.size() == 1);
    assert(gIOLogCalls == 1);
    assert(gIopmNotifs.empty());

    // Oscillate Heavy <-> Moderate <-> Nominal on CPU7 (95 C / 90 C / 60 C): still zero IOPM events/logs.
    native_battery_stats[4] = 3200;
    gNowNs += 1000000000ull;
    native_thermal_now[THERMAL_GROUP_CPU_D2] = 95000;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_HEAVY);
    gNowNs += 1000000000ull;
    native_thermal_now[THERMAL_GROUP_CPU_D2] = 90000;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_MODERATE);
    gNowNs += 1000000000ull;
    native_thermal_now[THERMAL_GROUP_CPU_D2] = 50000;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 1);
    assert(gIOLogCalls == 1);

    // 2. While sleeping, tick is a no-op.
    gNowNs += 1000000000ull;
    native_battery_stats[4] = 4500;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_HEAVY);
    sheng_system_sleeping = 1;
    gNowNs += 1000000000ull;
    native_battery_stats[4] = 5300;
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_HEAVY);
    assert(gIopmEvents.size() == 1);
    assert(gIopmNotifs.empty());
    sheng_system_sleeping = 0;

    // 3. Severe overheat: Battery 48 C -> TRAPPING (3) -> IOPM kIOPMThermalLevelWarning (100) immediately.
    native_battery_stats[4] = 4800;
    gNowNs += 1000000000ull;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_TRAPPING);
    assert(gIopmEvents.size() == 2 && gIopmEvents.back().val == 100u);
    assert(gIOLogCalls == 2);
    assert(gIopmNotifs.empty());

    // 4. 10-second clear hold: brief drop below TRAPPING does not clear IOPM warning early,
    //    and bouncing back to TRAPPING resets the hold without firing duplicate warnings.
    native_battery_stats[4] = 3500;
    gNowNs += 1000000000ull; // t0: start 10 s hold
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 2 && gIopmEvents.back().val == 100u);

    gNowNs += 5000000000ull; // t0 + 5 s: still held
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(gIopmEvents.size() == 2 && gIopmEvents.back().val == 100u);

    native_battery_stats[4] = 4800; // t0 + 6 s: bounce back to TRAPPING cancels hold, no duplicate event
    gNowNs += 1000000000ull;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_TRAPPING);
    assert(gIopmEvents.size() == 2 && gIopmEvents.back().val == 100u);
    assert(gIOLogCalls == 2);

    native_battery_stats[4] = 3500; // t1: fresh 10 s hold starts here
    gNowNs += 1000000000ull;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 2);

    gNowNs += 9900000000ull; // t1 + 9.9 s: still held (even though > 10 s since t0)
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(gIopmEvents.size() == 2 && gIopmEvents.back().val == 100u);

    gNowNs += 100000000ull; // t1 + 10.0 s exact boundary: 10 s hold satisfied -> clears back to 0!
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 3 && gIopmEvents.back().val == 0u);
    assert(gIOLogCalls == 3);

    // 5. Sustained Battery >= 52 C for 3 s -> TRAPPING (100) -> SLEEPING (110 + kIOPMOverTemp ONCE).
    native_battery_stats[4] = 5300;
    gNowNs += 1000000000ull;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_TRAPPING);
    assert(gIopmEvents.size() == 4 && gIopmEvents.back().val == 100u);
    assert(gIopmNotifs.empty());

    gNowNs += 3000000000ull;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_SLEEPING);
    assert(gIopmEvents.size() == 5 && gIopmEvents.back().val == 110u);
    assert(gIopmNotifs.size() == 1 && gIopmNotifs[0] == kIOPMOverTemp);

    // Another tick while still sleeping must NOT spam duplicate IOPM warning or kIOPMOverTemp.
    gNowNs += 1000000000ull;
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(gIopmEvents.size() == 5);
    assert(gIopmNotifs.size() == 1);

    // 6. Cool down from SLEEPING -> Nominal: holds 110 for 10 s, then clears to 0.
    native_battery_stats[4] = 3500;
    gNowNs += 1000000000ull; // start 10 s hold
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 5 && gIopmEvents.back().val == 110u);

    gNowNs += 9000000000ull; // +9 s: still held
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(gIopmEvents.size() == 5 && gIopmEvents.back().val == 110u);

    gNowNs += 1000000000ull; // +10 s: clears to IOPM Normal (0)
    sheng_thermal_sample();
    sheng_thermal_level_tick();
    assert(sheng_thermal_pressure_level == THERMAL_LEVEL_NOMINAL);
    assert(gIopmEvents.size() == 6 && gIopmEvents.back().val == 0u);

    delete gLock;
    gLock = nullptr;
    std::printf("PASS: thermal_level_production_cpp (IOPMrootDomain + 10s hold + kIOPMOverTemp + sleeping gate)\n");
    return 0;
}
"""


def run(cmd):
    res = subprocess.run(cmd, text=True, capture_output=True, timeout=30)
    if res.returncode != 0:
        if res.stdout:
            print(res.stdout, end="")
        if res.stderr:
            print(res.stderr, end="")
        raise SystemExit(f"FAIL: {' '.join(cmd)} exited {res.returncode}")
    if res.stdout:
        print(res.stdout, end="")


cc = os.environ.get("CC", "clang")
cxx = os.environ.get("CXX", "clang++")
san = ["-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

with tempfile.TemporaryDirectory(prefix="thermal-level-host-") as tmp:
    t = Path(tmp)
    # 1. Existing ThermalProbe.h host test (unchanged)
    exe_probe = t / "thermal_host"
    run([cc, "-std=c11"] + san + [str(PACKAGE / "tests/thermal_host.c"), "-o", str(exe_probe)])
    run([str(exe_probe)])

    # 2. Existing ThermalLevel.h backward-compat host test (unchanged)
    exe_compat = t / "thermallevel_host"
    run([cc, "-std=c11"] + san + [str(PACKAGE / "tests/thermallevel_host.c"), "-o", str(exe_compat)])
    run([str(exe_compat)])

    # 3. New multi-source C11 fusion + hysteresis + Sleeping critical test
    src_multi = t / "thermal_level_multisource.c"
    exe_multi = t / "thermal_level_multisource"
    src_multi.write_text(MULTI_SOURCE_C)
    run([cc, "-std=c11"] + san + ["-I", str(PACKAGE), str(src_multi), "-o", str(exe_multi)])
    run([str(exe_multi)])

    # 4. Production ThermalLevel.cpp behavioral test (IOPMrootDomain + kIOPMOverTemp + sleep gating)
    fake = t / "fake"
    for hdr in (
        "IOKit/IOService.h",
        "IOKit/IOUserClient.h",
        "IOKit/IOKitKeys.h",
        "IOKit/IOLib.h",
        "IOKit/IOLocks.h",
        "IOKit/IOPlatformExpert.h",
        "IOKit/pwr_mgt/IOPM.h",
        "IOKit/pwr_mgt/RootDomain.h",
        "libkern/c++/OSSymbol.h",
        "kern/clock.h",
        "mach/kmod.h",
        "mach/mach_time.h",
        "pexpert/pexpert.h",
    ):
        p = fake / hdr
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("#pragma once\n")
    src_prod = t / "thermal_level_prod.cpp"
    exe_prod = t / "thermal_level_prod"
    src_prod.write_text(PRODUCTION_CPP)
    run([cxx, "-std=gnu++2b"] + san + ["-Wno-unused-parameter", "-I", str(fake), "-I", str(PACKAGE),
                                        str(src_prod), "-o", str(exe_prod)])
    run([str(exe_prod)])

print("PASS: thermal level multi-source host suite")
