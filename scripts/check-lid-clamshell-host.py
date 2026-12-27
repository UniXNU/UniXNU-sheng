#!/usr/bin/env python3
"""Host tests of lid clamshell & backlight wake reconciliation:
- pure C11 helpers (package/tests/lid_clamshell_host.c, package/LidClamshell.h)
- real AppleARMBacklight.cpp state machine (weak-fallback & strong-provider builds: timer lock, ALS lock,
  blind 600 ms fallback vs strong cycle-API confirmation, MMIO isolation, BL_EN retry recovery)
- real KeyboardProbe.cpp publishLid() (WakeOnClamshell=0 deferred open during sleep & wake reconciliation)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'lid-clamshell-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/lid_clamshell_host.c'), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: lid clamshell host tests')
print(result.stdout.strip())

bl_src = (PACKAGE / 'AppleARMBacklight.cpp').read_text()
if 'sheng_display_standby_mmio_ready' in bl_src:
    raise SystemExit('FAIL: AppleARMBacklight.cpp must NOT define or spoof shared sheng_display_standby_mmio_ready')
if 'native_legacy_swapstat' in bl_src:
    raise SystemExit('FAIL: AppleARMBacklight.cpp must NOT treat unscoped native_legacy_swapstat[10] as confirmation')

kb_src = (PACKAGE / 'KeyboardProbe.cpp').read_text()

MOCK_BL_HEADERS = {
    'IOKit/IOLib.h': r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef int IOReturn;
typedef uint32_t UInt32;
typedef size_t vm_size_t;
typedef uint64_t AbsoluteTime;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnBadArgument = -1;
constexpr IOReturn kIOReturnNotReady = -2;
constexpr uint32_t kIOMapAnywhere = 0;
constexpr uint32_t kIOMapInhibitCache = 0;
constexpr uint64_t NSEC_PER_MSEC = 1000000ull;
static inline void IOLog(const char *, ...) {}
static inline void IOSleep(unsigned) {}
static inline void IODelay(unsigned) {}
static inline void *IOMalloc(size_t n) { return new uint8_t[n]; }
extern uint64_t gMockNowMs;
static inline uint64_t mach_absolute_time(void) { return gMockNowMs * NSEC_PER_MSEC; }
static inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *abs) { *abs = ns; }
static inline void absolutetime_to_nanoseconds(uint64_t abs, uint64_t *ns) { *ns = abs; }
''',
    'IOKit/IOLocks.h': r'''
#pragma once
struct IOLock { int held = 0; };
extern int gMockLockDepth;
static inline IOLock *IOLockAlloc(void) { return new IOLock(); }
static inline void IOLockFree(IOLock *l) { delete l; }
static inline void IOLockLock(IOLock *l) { if (l) { ++l->held; ++gMockLockDepth; } }
static inline void IOLockUnlock(IOLock *l) { if (l) { --l->held; --gMockLockDepth; } }
''',
    'libkern/c++/OSObject.h': r'''
#pragma once
#include <stdint.h>
class OSMetaClassBase {};
class OSMetaClass {
public:
    static const OSMetaClass *getMetaClassWithName(const void *) { return nullptr; }
};
class OSObject : public OSMetaClassBase {
public:
    virtual ~OSObject() = default;
    void retain() const {}
    void release() const {}
};
#define OSSafeReleaseNULL(x) do { (x) = nullptr; } while (0)
#define OSDynamicCast(Type, obj) ((void)(obj), static_cast<Type *>(nullptr))
#define OSDeclareDefaultStructors(cls) \
    public: \
        cls() = default; \
        ~cls() override = default; \
    private:
#define OSDefineMetaClassAndStructors(cls, sup)
#define OSTypeAlloc(cls) new cls()
''',
    'libkern/c++/OSNumber.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class OSNumber : public OSObject {
public:
    static OSNumber *withNumber(unsigned long long, unsigned) { return nullptr; }
    uint32_t unsigned32BitValue() const { return 0; }
};
''',
    'libkern/c++/OSDictionary.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class OSDictionary : public OSObject {
public:
    static OSDictionary *withCapacity(unsigned) { return nullptr; }
    void setObject(const char *, OSObject *) {}
    OSObject *getObject(const char *) { return nullptr; }
};
''',
    'libkern/c++/OSData.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class OSData : public OSObject {
public:
    static OSData *withBytes(const void *, unsigned) { return nullptr; }
};
''',
    'libkern/c++/OSSymbol.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class OSSymbol : public OSObject {
public:
    static const OSSymbol *withCString(const char *) { return nullptr; }
};
''',
    'IOKit/IOMemoryDescriptor.h': '#pragma once\nclass IOMemoryMap { public: uintptr_t getVirtualAddress() const { return 0; } };\n',
    'IOKit/IODeviceMemory.h': r'''
#pragma once
#include <IOKit/IOMemoryDescriptor.h>
class IODeviceMemory {
public:
    static IODeviceMemory *withRange(uint64_t, uint64_t) { return nullptr; }
    IOMemoryMap *map(uint32_t) { return nullptr; }
    void release() {}
};
''',
    'IOKit/IOTimerEventSource.h': r'''
#pragma once
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
extern int gMockLockDepth;
class IOTimerEventSource : public OSObject {
public:
    using Action = void (*)(OSObject *, IOTimerEventSource *);
    bool requireLockOnSetTimeoutUS = false;
    unsigned usCalls = 0, msCalls = 0, cancelCalls = 0, unlockedUsCalls = 0;
    uint32_t lastUs = 0, lastMs = 0;
    static IOTimerEventSource *timerEventSource(OSObject *, Action) { return new IOTimerEventSource(); }
    void setTimeoutUS(uint32_t us) {
        ++usCalls; lastUs = us;
        if (requireLockOnSetTimeoutUS && gMockLockDepth <= 0) ++unlockedUsCalls;
    }
    void setTimeoutMS(uint32_t ms) { ++msCalls; lastMs = ms; }
    void wakeAtTime(AbsoluteTime) {}
    void cancelTimeout() { ++cancelCalls; }
};
''',
    'IOKit/IOInterruptEventSource.h': r'''
#pragma once
#include <libkern/c++/OSObject.h>
class IOInterruptEventSource : public OSObject {
public:
    using Action = void (*)(OSObject *, IOInterruptEventSource *, int);
    static IOInterruptEventSource *interruptEventSource(OSObject *, Action) { return new IOInterruptEventSource(); }
    void interruptOccurred(void *, void *, int) {}
};
''',
    'IOKit/IOWorkLoop.h': r'''
#pragma once
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
class IOWorkLoop : public OSObject {
public:
    using Action = IOReturn (*)(OSObject *, void *, void *, void *, void *);
    static IOWorkLoop *workLoop() { return new IOWorkLoop(); }
    int addEventSource(OSObject *) { return 0; }
    IOReturn runAction(Action, OSObject *, void * = nullptr, void * = nullptr, void * = nullptr, void * = nullptr) { return 0; }
};
''',
    'IOKit/IOPlatformExpert.h': '#pragma once\n',
    'IOKit/IOMessage.h': r'''
#pragma once
constexpr uint32_t kIOMessageSystemWillSleep = 0xe0000280u;
constexpr uint32_t kIOMessageSystemWillNotSleep = 0xe0000290u;
constexpr uint32_t kIOMessageSystemHasPoweredOn = 0xe0000300u;
''',
    'IOKit/pwr_mgt/RootDomain.h': '#pragma once\n',
    'IOKit/IOService.h': r'''
#pragma once
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
class IOService : public OSObject {
public:
    bool init() { return true; }
    bool attach(IOService *) { return true; }
    void setProperty(const char *, OSObject *) {}
    void setProperty(const char *, const char *) {}
    void setProperty(const char *, bool) {}
    void registerService() {}
    virtual IOReturn setProperties(OSObject *) { return kIOReturnSuccess; }
    static IOService *getPlatform() { return nullptr; }
    typedef IOReturn (*SleepCb)(void *, void *, UInt32, IOService *, void *, vm_size_t);
    bool registerSleepWakeInterest(SleepCb, void *, void *) { return true; }
};
''',
    'pexpert/pexpert.h': r'''
#pragma once
static inline int PE_parse_boot_argn(const char *, void *, int) { return 0; }
''',
    'GeniI2c.h': r'''
#pragma once
#include <stdint.h>
enum { GeniIdle = 0, GeniBusy = 1 };
enum { GeniOk = 0, GeniPending = 1, GeniDone = 2, GeniError = -1 };
constexpr uint32_t GENI_M_IRQ_STATUS = 0, GENI_M_IRQ_CLEAR = 0, GENI_M_TX_WATERMARK = 1, GENI_TX_WATERMARK = 0;
struct GeniIo { uint32_t (*read)(void *, uint32_t); void (*write)(void *, uint32_t, uint32_t); void *ctx; };
struct GeniI2c {
    uint8_t address = 0;
    int phase = GeniIdle;
    uint8_t *tx_buffer = nullptr;
    uint8_t *rx_buffer = nullptr;
    int error = GeniOk;
    uint32_t error_status = 0;
    uint32_t timeouts = 0;
    uint8_t data = 0;
    uint8_t last_reg = 0;
    uint8_t last_val = 0;
    unsigned writes_started = 0;
};
static inline bool geni_i2c_busy(const GeniI2c *b) { return b->phase != GeniIdle; }
static inline int geni_i2c_prepare(GeniI2c *, const GeniIo *, uint8_t, uint32_t *cfg) { if (cfg) *cfg = 0; return 0; }
static inline int geni_i2c_start_read(GeniI2c *b, uint8_t reg) { b->last_reg = reg; b->phase = GeniBusy; return 0; }
static inline int geni_i2c_start_write(GeniI2c *b, uint8_t reg, uint8_t val) {
    b->last_reg = reg; b->last_val = val; b->phase = GeniBusy; ++b->writes_started; return 0;
}
static inline int geni_i2c_event(GeniI2c *b, uint32_t) { b->phase = GeniIdle; return GeniDone; }
static inline int geni_i2c_timeout(GeniI2c *b) { b->phase = GeniIdle; ++b->timeouts; return GeniError; }
''',
}

BACKLIGHT_INTEGRATION_DRIVER = r'''
#ifndef __APPLE__
#define weak_import weak
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

uint64_t gMockNowMs = 0;
int gMockLockDepth = 0;
static unsigned gChecks = 0;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "backlight_int:%d: FAILED: %s\n", __LINE__, #x); exit(1); } ++gChecks; } while (0)

static std::vector<int> gAlsEvents;
static unsigned gUnlockedAlsCalls = 0;

// Expose private ShengBacklight methods for white-box verification of real production logic.
#define private public
#include "AppleARMBacklight_host.cpp"
#undef private

extern "C" {
volatile int32_t native_backlight_stats[16] = {};
volatile uint32_t sheng_power_mode = 0;
volatile uint32_t sheng_pm_settings_mask = 0x0fu;
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) { return 0; }
void sheng_als_notify_manual(int32_t) {}
void sheng_als_notify_display(int active) {
    if (gMockLockDepth <= 0) ++gUnlockedAlsCalls;
    gAlsEvents.push_back(active);
}
#ifdef STRONG_PROVIDERS
extern bool gStrongMmioReady;
extern uint32_t gStrongWakeGen;
extern bool gStrongConfirmed;
extern unsigned gCycleApiCalls;
extern uint32_t gLastCycleGen;
extern bool gLastAllowCopy;
#endif
}

int main() {
    IOLock lock{};
    gBacklightStateLock = &lock;
    IOTimerEventSource lidTimer{}, wakeTimer{}, tickTimer{};
    lidTimer.requireLockOnSetTimeoutUS = true;
    gLidTimer = &lidTimer;
    gWakeTimer = &wakeTimer;

    ShengBacklight bl{};
    bl.tick = &tickTimer;
    bl.lid = &lidTimer;
    bl.wake = &wakeTimer;
    bl.published = true;
    bl.level = 1200;
    bl.blEnGate = true;
    for (unsigned i = 0; i < 2; ++i) {
        bl.engine[i].usable = true;
        bl.engine[i].started = true;
        bl.engine[i].blEnValid = true;
        bl.engine[i].blEnabled = true;
        bl.engine[i].written = 1200;
    }

    // Every gLidTimer->setTimeoutUS and sheng_als_notify_display must run under gBacklightStateLock.
    gAlsEvents.clear();
    sheng_backlight_policy_refresh();
    CHECK(lidTimer.usCalls == 1u && lidTimer.unlockedUsCalls == 0u);
    sheng_backlight_lid(true);
    CHECK(lidTimer.usCalls == 2u && lidTimer.unlockedUsCalls == 0u);
    CHECK(gUnlockedAlsCalls == 0u && !gAlsEvents.empty() && gAlsEvents.back() == 0);
    sheng_backlight_lid(false);
    CHECK(lidTimer.usCalls == 3u && lidTimer.unlockedUsCalls == 0u);
    CHECK(gUnlockedAlsCalls == 0u && gAlsEvents.back() == 1);
    sheng_backlight_display(false);
    CHECK(lidTimer.usCalls == 4u && lidTimer.unlockedUsCalls == 0u);
    CHECK(gUnlockedAlsCalls == 0u && gAlsEvents.back() == 0);
    ShengBacklight::sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(lidTimer.usCalls == 5u && lidTimer.unlockedUsCalls == 0u);
    CHECK(gUnlockedAlsCalls == 0u && gAlsEvents.back() == 0);

    // Restore awake + display on for wake path testing.
    sheng_system_sleeping = 0u;
    gDisplayOn = 1u;
    gLidClosed = 0u;

#ifndef STRONG_PROVIDERS
    // Weak fallback build without strong GopFramebuffer cycle API:
    // Must NEVER light early (e.g. 50 ms after timed-out flip) and must use 600 ms blind fallback (never 1500 ms stall).
    gMockNowMs = 1000u;
    sheng_backlight_reconcile_wake(0u);
    CHECK(gWaking == 1u && gWaitingForFrame == 1u && wakeTimer.msCalls >= 1u);
    gMockNowMs = 1050u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 1u && gWaking == 1u);   // 50 ms: still dark
    gMockNowMs = 1599u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 1u && gWaking == 1u);   // 599 ms: still dark
    gMockNowMs = 1600u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 0u && gWaking == 0u && gDisplayOff == 0u);
    CHECK(bl.target == 1200u);
    CHECK(gUnlockedAlsCalls == 0u && gAlsEvents.back() == 1);
    CHECK(lidTimer.unlockedUsCalls == 0u);

    // StepWriteBlEnPre I2C failure retries up to kMaxWriteRetries instead of leaving panel at 0.
    bl.engine[0].blEnabled = false;
    bl.engine[0].written = 0;
    bl.engine[0].bus.phase = GeniIdle;
    bl.engine[0].bus.writes_started = 0;
    bl.engine[1].usable = false;
    bl.setLevel(1200u);
    CHECK(bl.engine[0].step == ShengBacklight::StepWriteBlEnPre);
    // Simulate 2 failed BL_EN writes -> must retry instead of setting written=1200.
    bl.engine[0].bus.phase = GeniIdle;
    bl.finished(0, GeniError);
    CHECK(bl.engine[0].writeRetries == 1u && bl.engine[0].written == -1 && bl.engine[0].step == ShengBacklight::StepWriteBlEnPre);
    bl.engine[0].bus.phase = GeniIdle;
    bl.finished(0, GeniError);
    CHECK(bl.engine[0].writeRetries == 2u && bl.engine[0].written == -1 && bl.engine[0].step == ShengBacklight::StepWriteBlEnPre);
    // 3rd attempt succeeds -> proceeds to LSB -> MSB -> written==1200, blEnabled==true.
    bl.engine[0].bus.phase = GeniIdle;
    bl.finished(0, GeniDone);
    CHECK(bl.engine[0].blEnabled && bl.engine[0].step == ShengBacklight::StepWriteLsb);
    bl.engine[0].bus.phase = GeniIdle;
    bl.finished(0, GeniDone);
    CHECK(bl.engine[0].step == ShengBacklight::StepWriteMsb);
    bl.engine[0].bus.phase = GeniIdle;
    bl.finished(0, GeniDone);
    CHECK(bl.engine[0].written == 1200 && !bl.engine[0].writeFailed && bl.engine[0].writeRetries == 0u);

    // Retry exhaustion stops spinning, and re-applying the same level retries cleanly.
    bl.engine[0].blEnabled = false;
    bl.engine[0].written = 0;
    bl.setLevel(1200u);
    for (unsigned k = 0; k < 4u; ++k) {
        bl.engine[0].bus.phase = GeniIdle;
        bl.finished(0, GeniError);
    }
    CHECK(bl.engine[0].writeFailed && bl.engine[0].step == ShengBacklight::StepNone);
    bl.setLevel(1200u);
    CHECK(!bl.engine[0].writeFailed && bl.engine[0].step == ShengBacklight::StepWriteBlEnPre);
    printf("backlight weak-fallback integration host: %u checks PASS\n", gChecks);
#else
    // Strong-provider build: cycle API applies even at liveGen == 0 with allow_copy=true,
    // respects mmio_ready==false, waits up to 1500 ms idle timeout when unconfirmed, and re-arms on gen mismatch.
    gStrongWakeGen = 0u;
    gStrongMmioReady = false;
    gStrongConfirmed = true;
    gMockNowMs = 2000u;
    sheng_backlight_reconcile_wake(0u);
    gMockNowMs = 4000u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gCycleApiCalls >= 1u && gLastCycleGen == 0u && gLastAllowCopy);
    CHECK(gWaitingForFrame == 1u && gWaking == 1u);   // mmio_ready==false blocks even at 2000 ms!

    // Unconfirmed cycle waits past 600 ms up to 1500 ms idle fallback once MMIO is ready.
    gStrongMmioReady = true;
    gStrongConfirmed = false;
    gMockNowMs = 2600u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 1u && gWaking == 1u);   // 600 ms: strong cycle API waits past blind threshold
    gMockNowMs = 3499u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 1u && gWaking == 1u);   // 1499 ms: still waiting
    gStrongConfirmed = true;
    gMockNowMs = 2700u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 0u && gWaking == 0u && bl.target == 1200u);
    CHECK(gUnlockedAlsCalls == 0u && gAlsEvents.back() == 1);

    // Generation mismatch while waking re-arms to the newer generation instead of leaving gWaking stuck.
    gStrongWakeGen = 2u;
    gStrongConfirmed = false;
    ShengBacklight::sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    gMockNowMs = 5000u;
    sheng_backlight_reconcile_wake(2u);
    CHECK(gArmedWakeGen == 2u && gWaking == 1u);
    gStrongWakeGen = 3u;
    gMockNowMs = 5100u;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gArmedWakeGen == 3u && gWaking == 1u);
    gStrongConfirmed = true;
    ShengBacklight::wakeFired(&bl, &wakeTimer);
    CHECK(gWaitingForFrame == 0u && gWaking == 0u && gLastCycleGen == 3u);
    CHECK(lidTimer.unlockedUsCalls == 0u && gUnlockedAlsCalls == 0u);
    printf("backlight strong-provider integration host: %u checks PASS\n", gChecks);
#endif
    return 0;
}
'''

KEYBOARD_PUBLISH_LID_DRIVER = r'''
#ifndef __APPLE__
#define weak_import weak
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "LidClamshell.h"
#include "ShengPowerPolicy.h"

static unsigned gChecks = 0;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "kb_lid_int:%d: FAILED: %s\n", __LINE__, #x); exit(1); } ++gChecks; } while (0)

constexpr uint32_t kIOPMClamshellOpened = 0x10u;
constexpr uint32_t kIOPMClamshellClosed = 0x20u;
static inline void IOLog(const char *, ...) {}

class IOPMrootDomain {
public:
    std::vector<uint32_t> msgs;
    void receivePowerNotification(uint32_t msg) { msgs.push_back(msg); }
};
class IOService {
public:
    static inline IOPMrootDomain *mockRoot = nullptr;
    static IOPMrootDomain *getPMRootDomain() { return mockRoot; }
};

extern "C" {
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
extern void sheng_sleep_note_lid_state(bool closed) __attribute__((weak_import));
extern void sheng_touch_lid_changed(void) __attribute__((weak_import));
extern void sheng_backlight_lid(bool closed) __attribute__((weak_import));
volatile uint32_t native_keyboard_lid_closed = 0u;
}
static std::vector<bool> gSleepNotes;
static std::vector<bool> gBacklightLidCalls;
static unsigned gTouchChangedCalls = 0;
static lid_clamshell gClamshell = LID_CLAMSHELL_INIT;
#include "keyboard_publish_lid.inc"

extern "C" {
volatile uint32_t sheng_pm_settings_mask = SHENG_PM_SETTINGS_DEFAULT;
volatile uint32_t sheng_system_sleeping = 0u;
void sheng_sleep_note_lid_state(bool closed) { gSleepNotes.push_back(closed); }
void sheng_touch_lid_changed(void) { ++gTouchChangedCalls; }
void sheng_backlight_lid(bool closed) { gBacklightLidCalls.push_back(closed); }
}

int main() {
    IOPMrootDomain root;
    IOService::mockRoot = &root;
    constexpr uint32_t kSetValue = 1u << 16;

    // 1. WakeOnClamshell=1 while sleeping: open sends kIOPMClamshellOpened | kSetValue immediately.
    __atomic_store_n(&sheng_pm_settings_mask, SHENG_PM_SETTINGS_DEFAULT, __ATOMIC_RELEASE);
    sheng_system_sleeping = 0u;
    publishLid(true, true);
    CHECK(root.msgs.size() == 1 && root.msgs.back() == kIOPMClamshellClosed);
    CHECK(gBacklightLidCalls.size() == 1 && gBacklightLidCalls.back() == true);
    sheng_system_sleeping = 1u;
    publishLid(false, true);
    CHECK(root.msgs.size() == 2 && root.msgs.back() == (kIOPMClamshellOpened | kSetValue));
    CHECK(gBacklightLidCalls.size() == 2 && gBacklightLidCalls.back() == false);

    // 2. WakeOnClamshell=0 while sleeping: open is DEFERRED (zero PM msg, zero backlight open)
    //    so IOPMrootDomain cannot increment userActivityCount and promote DarkWake entry to full wake.
    __atomic_store_n(&sheng_pm_settings_mask, SHENG_PM_SETTINGS_DEFAULT & ~SHENG_PM_BIT_WAKE_ON_CLAMSHELL, __ATOMIC_RELEASE);
    sheng_system_sleeping = 0u;
    publishLid(true, true);
    CHECK(root.msgs.size() == 3 && root.msgs.back() == kIOPMClamshellClosed);
    CHECK(gBacklightLidCalls.size() == 3 && gBacklightLidCalls.back() == true);
    sheng_system_sleeping = 1u;
    publishLid(false, true);
    CHECK(native_keyboard_lid_closed == 0u);
    CHECK(root.msgs.size() == 3);             // deferred!
    CHECK(gBacklightLidCalls.size() == 3);    // deferred!
    CHECK(gClamshell.told == 1);              // still remembers PM was last told closed

    // Re-closing while still sleeping after a deferred open sends no duplicate close.
    publishLid(true, true);
    CHECK(root.msgs.size() == 3 && gBacklightLidCalls.size() == 3);

    // Open again while sleeping (still deferred), then wake clears sheng_system_sleeping -> poll reconciles bare open.
    publishLid(false, true);
    CHECK(root.msgs.size() == 3);
    sheng_system_sleeping = 0u;
    publishLid(false, false);                 // as triggered by readHall() / sheng_keyboard_blank_changed()
    CHECK(root.msgs.size() == 4 && root.msgs.back() == kIOPMClamshellOpened);  // bare open, NO kSetValue!
    CHECK(gBacklightLidCalls.size() == 4 && gBacklightLidCalls.back() == false);
    CHECK(gClamshell.told == 0);

    // 3. WakeOnClamshell=0 while awake (clamshell mode): open reports bare kIOPMClamshellOpened immediately.
    publishLid(true, true);
    CHECK(root.msgs.size() == 5 && root.msgs.back() == kIOPMClamshellClosed);
    publishLid(false, true);
    CHECK(root.msgs.size() == 6 && root.msgs.back() == kIOPMClamshellOpened);

    printf("keyboard publishLid integration host: %u checks PASS\n", gChecks);
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)
    mock_inc = tmp_path / 'mock_inc'
    for rel, content in MOCK_BL_HEADERS.items():
        dst = mock_inc / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content)
    sanitized_bl = (bl_src
                    .replace('__asm__ volatile("dsb sy" ::: "memory");', '__atomic_thread_fence(__ATOMIC_SEQ_CST);')
                    .replace('__asm__ volatile("dmb ish" ::: "memory");', '__atomic_thread_fence(__ATOMIC_SEQ_CST);'))
    (tmp_path / 'AppleARMBacklight_host.cpp').write_text(sanitized_bl)
    bl_driver = tmp_path / 'backlight_integration_host.cpp'
    bl_driver.write_text(BACKLIGHT_INTEGRATION_DRIVER)
    strong_tu = tmp_path / 'strong_providers.cpp'
    strong_tu.write_text(r'''
#include <cstdint>
extern "C" {
bool gStrongMmioReady = true;
uint32_t gStrongWakeGen = 0u;
bool gStrongConfirmed = false;
unsigned gCycleApiCalls = 0u;
uint32_t gLastCycleGen = 0u;
bool gLastAllowCopy = false;
bool sheng_backlight_display_mmio_ready(void) { return gStrongMmioReady; }
uint32_t sheng_display_standby_wake_gen(void) { return gStrongWakeGen; }
bool native_legacy_display_has_confirmed_cycle_frame(uint32_t wake_gen, bool allow_copy) {
    ++gCycleApiCalls;
    gLastCycleGen = wake_gen;
    gLastAllowCopy = allow_copy;
    return gStrongConfirmed;
}
}
''')

    for variant, extra_defs, extra_srcs in (('weak', [], []), ('strong', ['-DSTRONG_PROVIDERS=1'], [str(strong_tu)])):
        exe = tmp_path / f'backlight-int-{variant}'
        subprocess.run(['c++', '-std=c++17', '-DXNU_TARGET_OS_OSX=1', *extra_defs,
                        '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable',
                        '-O1', '-g', '-fsanitize=address,undefined',
                        '-I', str(tmp_path), '-I', str(mock_inc), '-I', str(PACKAGE),
                        str(bl_driver), *extra_srcs, '-o', str(exe)], check=True)
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(res.stderr)
        if res.returncode != 0:
            raise SystemExit(f'FAIL: backlight integration host tests ({variant})')
        print(res.stdout.strip())

    # Real KeyboardProbe.cpp publishLid() extraction & integration test.
    pub_start = kb_src.index('void publishLid(bool closed, bool changed) {')
    pub_end = kb_src.index('\nvoid readHall() {', pub_start)
    (tmp_path / 'keyboard_publish_lid.inc').write_text(kb_src[pub_start:pub_end] + '\n')
    kb_driver = tmp_path / 'keyboard_publish_lid_host.cpp'
    kb_driver.write_text(KEYBOARD_PUBLISH_LID_DRIVER)
    kb_exe = tmp_path / 'keyboard-publish-lid-host'
    subprocess.run(['c++', '-std=c++17', '-DXNU_TARGET_OS_OSX=1', '-Wall', '-Wextra', '-Werror',
                    '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(tmp_path), '-I', str(PACKAGE), str(kb_driver), '-o', str(kb_exe)], check=True)
    kb_res = subprocess.run([str(kb_exe)], capture_output=True, text=True)
    sys.stderr.write(kb_res.stderr)
    if kb_res.returncode != 0:
        raise SystemExit('FAIL: keyboard publishLid integration host tests')
    print(kb_res.stdout.strip())

print('PASS: lid clamshell host tests')
