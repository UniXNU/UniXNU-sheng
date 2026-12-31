// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel brightness for the sheng board (boot argument backlight=1, started by BacklightProbe.cpp). The panel's backlight is two Kinetic KTZ8866 drivers at I2C
// address 0x11, one on the QUP wrap1 serial engine 1 (i2c@a84000, "ktz8866a") and one on the I2C hub engine 2 (i2c@988000, "ktz8866b");
// both get the same 11-bit level in BL_BRT_LSB (0x04, bits 2:0) and BL_BRT_MSB (0x05), as the mainline ktz8866 driver writes it.
// The engines run the GENI I2C firmware the boot loaders left loaded and clocked; this code votes their clocks on again, keeps the clock
// and SCL timing the boot loader set and only issues FIFO transfers through the event-driven core in GeniI2c.c.
// Transfers never wait: each engine's interrupt (SPI 354 for a, SPI 466 for b, level) only reads and clears the engine's status, records
// it and signals the service's work loop, which advances the transfer. Until the interrupts are attached (the GIC driver may start
// later; attaching is retried every 250 ms from a timer) the work loop polls the status every millisecond while a transfer runs. A step
// that gets no answer within 25 ms is cancelled, then aborted. A newer level replaces one not yet written, so a fade never queues up.
// The class cannot be called AppleARMBacklight: AppleARMPlatform already defines that class, and a duplicate name panics the kernel when
// this file's classes are registered (int-229); the service answers user space's conformance query for it instead (publishFirst). Whether
// CoreBrightness drives ShengBacklight is what native_backlight_stats[1] (brightness sets) shows. CoreBrightness (backboardd) looks for a backlight service with backlight-control = true, reads min and max from
// IODisplayParameters brightness and sets {brightness, FadePeriod (16.16 seconds)} through setProperties. A fade is stepped every 16 ms by a
// timer on the service's own work loop. iPadOS 27 reads a nits range and sets brightness-nits (signed 16.16) instead, and ramps by itself.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include "GeniI2c.h"
#include "LidClamshell.h"
#include "ShengPowerPolicy.h"
#include "ShengDisplayStandby.h"
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#endif

// [0] stage (1 mapped, 2 engines ready, 3 published, 4 published as AppleARMBacklight, negative: the step that failed), [1] brightness requests, [2] last level written,
// [3] level read back from engine a at start, [4] from engine b, [5] transfer errors, [6] last M_IRQ status of a failed transfer,
// [7] engine a protocol and clock configuration (proto << 24 | M_CLK_CFG), [8] the same for engine b, [9] last error (engine << 8 | the
// GeniI2c.h error, or a setup code), [10] interrupts from engine a, [11] from engine b, [12] interrupt mode (0 polling, 1 attached, else
// the attach result), [13] transfer timeouts, [14] attach tries, [15] transfers done
extern "C" {extern volatile int32_t native_backlight_stats[16];}
// The last brightness asked for: [0] level, [1] fade in milliseconds; [2] request timer runs, [3] fades begun from a request; [4] interrupts
// with no status bit set, [5] the last status an interrupt saw.
extern "C" {volatile int32_t native_backlight_request[6];}
// Brightness path diagnostics for mode-switch jumps: totals by request key, and the last large goal jumps with caller pid/name.
extern "C" {
volatile uint32_t native_backlight_req_total[4];
volatile uint32_t native_backlight_suppressed[2];
volatile uint32_t native_backlight_jump_log[8][6];
char native_backlight_jump_name[8][20];
volatile uint32_t native_backlight_jump_seq;
}
extern "C" int proc_selfname(char *, int) __attribute__((weak_import));
extern "C" int proc_selfpid(void) __attribute__((weak_import));
// Stage 1A KTZ8866A/B BL_EN (0x08 bit 6) gating telemetry: [0] gate enabled, [1] eng A readback,
// [2] eng B readback, [3] disable writes ok, [4] enable writes ok, [5] live enabled mask (bit 0/1).
extern "C" {volatile uint32_t native_backlight_bl_en[6];}
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" void sheng_als_notify_manual(int32_t nits_16_16) __attribute__((weak_import));
extern "C" void sheng_als_notify_display(int active) __attribute__((weak_import));
extern "C" void sheng_backlight_reconcile_wake(uint32_t wake_gen);
// Hidden weak defaults satisfy static arm64e kernel links (and iPadOS builds without ShengSleep/GopFramebuffer
// wake hooks) without emitting chained-fixup imports; strong external definitions override them automatically.
// MMIO readiness uses a backlight-private symbol so it can never masquerade as a shared
// standby MMIO readiness hook for other static-link consumers (e.g. GopFramebuffer).
static volatile uint32_t gCycleFrameApiStubHit;
static volatile uint32_t gWakeFrameApiStubHit;
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_system_sleeping = 0;
extern "C" __attribute__((weak, visibility("hidden"))) bool sheng_backlight_display_mmio_ready(void) { return true; }
extern "C" __attribute__((weak, visibility("hidden"))) uint32_t sheng_display_standby_wake_gen(void) { return 0u; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_legacy_display_has_confirmed_cycle_frame(uint32_t, bool) {
    __atomic_store_n(&gCycleFrameApiStubHit, 1u, __ATOMIC_RELAXED);
    return false;
}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_legacy_display_has_confirmed_wake_frame(uint32_t) {
    __atomic_store_n(&gWakeFrameApiStubHit, 1u, __ATOMIC_RELAXED);
    return false;
}
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_display_mode_switch_time(void) { return 0; }

namespace {
constexpr uint64_t kGcc = 0x100000, kSeA = 0xa84000, kSeB = 0x988000;
constexpr uint32_t kSpi[2] = {354, 466};
constexpr uint32_t kGccVote = 0x52008;
// gcc-sm8550.c: wrap1 core_2x 18, core 19, m_ahb 20, s_ahb 21, s1 23; i2c hub s_ahb 7, core 8, s2 12.
constexpr uint32_t kVoteBits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 23) | (1u << 7) | (1u << 8) | (1u << 12);
constexpr uint32_t kHalt[] = {0x23294, 0x23284, 0x2327c, 0x23280, 0x1813c, 0x23140, 0x23144, 0x1703c};
constexpr uint8_t kAddress = 0x11, kBrtLsb = SHENG_KTZ8866_REG_BRT_LSB, kBrtMsb = SHENG_KTZ8866_REG_BRT_MSB,
                  kBlEn = SHENG_KTZ8866_REG_BL_EN, kBlEnBit = SHENG_KTZ8866_BL_EN_BIT;
// The range CoreBrightness works in. The top level stands for kMaxNits: the panel's luminance has not been measured, so these set the slider's
// scale, not an absolute brightness. kMidNits is CoreBrightness's own default.
// Match SharkyWoA Adreno740-KMD g_PctToDbv[101] (linear DBV 100..2047 over KTZ8866 hardware exponential mode
// BLED_MAP=0, 1.003040572^code): 0% slider stays dim-readable at DBV 100 (~1.355 nits) instead of turning BL_EN off.
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
constexpr uint32_t kMinNits = 2, kMinMilliNits = 2439, kMinLevel = 100;
constexpr uint32_t kMidNits = 205, kMaxNits = 900, kMaxLevel = 2047;
#else
constexpr uint32_t kMinNits = 2;
constexpr uint32_t kMidNits = 140, kMaxNits = 500, kMaxLevel = 2047;
#endif
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#ifdef __APPLE__
#define SHENG_BL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_BL_RO_CONST
#endif
// 17-entry marketing table aligned 1:1 with SharkyWoA g_PctToDbv[101] (linear DBV 100..2047, signed 16.16 nits), scaled to the panel's
// 900-nit peak: 0 bars (0.0%) = DBV 100 (2.44 nits, dim-readable, never off), 8 bars (50.0%) = DBV 1074 (46.92 nits),
// 12 bars (75.0%) = DBV 1560 (205.18 nits), 16 bars (100.0%) = DBV 2047 (900.00 nits).
static const int32_t kMacMarketingTable[17] SHENG_BL_RO_CONST = {
    0x00027062, 0x00038818, 0x00051971, 0x000762a9,  // DBV 100, 222, 343, 465
    0x000ab213, 0x000f71aa, 0x00165e5d, 0x00206504,  // DBV 587, 708, 830, 952
    0x002eeb36, 0x0043beab, 0x00621dc0, 0x008e1965,  // DBV 1074, 1195, 1317, 1439
    0x00cd2dac, 0x01292903, 0x01ae5fe6, 0x026d6b5e,  // DBV 1560, 1682, 1804, 1925
    (int32_t)(kMaxNits << 16),                       // DBV 2047 (900 nits)
};
#endif
constexpr uint32_t kStepMs = 16, kPollMs = 1, kStepDeadlineMs = 25, kAttachMs = 250, kAttachTries = 240;

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gGcc, gSe[2];
volatile uint32_t gIrqStatus[2];
IOInterruptEventSource *volatile gInbox;
// The newest brightness asked for: goal << 16 | fade milliseconds, with bit 63 set while the work loop has not taken it.
volatile uint64_t gRequest;
// 1 while the keyboard cover's lid is closed (sheng_backlight_lid): the level written to the panel is none (LidClamshell.h).
volatile uint32_t gLidClosed;
// The lid timer of the running service, armed by sheng_backlight_lid to apply the lid on the work loop.
IOTimerEventSource *volatile gLidTimer;
// 1 from the system's will-sleep notification (macOS platform sleep) until the display shows frames again after the wake
// (lid_backlight_wake_ready): the panel is dark too.
volatile uint32_t gSystemAsleep;
// 1 from the compositor's blank frame (sheng_backlight_display: WindowServer turned the display off) until the display shows frames
// again after a frame with a surface came: the panel is dark too. gDisplayOn is 1 once such a frame came, so that a system wake that
// ends with the display still off leaves the panel dark.
volatile uint32_t gDisplayOff, gDisplayOn = 1;
// Last non-zero panel level so a display-off request (0) cannot leave the panel dark when the
// compositor turns the display back on without resending a brightness value.
volatile uint32_t gLastPositiveLevel;
// 1 from the has-powered-on notification or the display coming on until confirmed presentation or fallback timeout.
// gSystemAsleep tracks PM sleep separately from gWaitingForFrame so a wake while displayOn==0 still arms later display(true).
volatile uint32_t gWaitingForFrame, gWaking, gArmedWakeGen;
volatile uint64_t gArmSeq;
volatile uint64_t gWakeAt;
// The wake timer of the running service, armed by the has-powered-on notification.
IOTimerEventSource *volatile gWakeTimer;
bool isSystemSleeping() {
    return __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0u;
}
bool isDisplayMmioReady() {
    return sheng_backlight_display_mmio_ready();
}
uint32_t currentWakeGen() {
    return sheng_display_standby_wake_gen();
}
// gBacklightStateLock serializes all eligibility flags, timer arming/cancellation, ALS active-state
// publication, wake timestamps, and armSeq transitions across PM, lid, display-swap, and wakeFired() callbacks.
IOLock *volatile gBacklightStateLock;
struct BacklightStateGuard {
    IOLock *lock;
    BacklightStateGuard() : lock(__atomic_load_n(&gBacklightStateLock, __ATOMIC_ACQUIRE)) {
        if (lock) IOLockLock(lock);
    }
    ~BacklightStateGuard() {
        if (lock) IOLockUnlock(lock);
    }
};
// Serialize every gLidTimer submission under gBacklightStateLock so concurrent IOTimerEventSource
// calloutGeneration increments cannot overwrite a newer pending submission with a stale generation.
void scheduleLidTimerLocked() {
    if (IOTimerEventSource *timer = gLidTimer) timer->setTimeoutUS(1);
}
void scheduleLidTimer() {
    BacklightStateGuard guard;
    scheduleLidTimerLocked();
}
void notifyAlsDisplayLocked(int active) {
    if (&sheng_als_notify_display) sheng_als_notify_display(active);
}
void armWakeForGenLocked(uint32_t wakeGen) {
    gWakeAt = mach_absolute_time();
    __atomic_store_n(&gWaitingForFrame, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gArmedWakeGen, wakeGen, __ATOMIC_RELEASE);
    const uint64_t seq = __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
    __atomic_store_n(&gWaking, 1u, __ATOMIC_RELEASE);
    if (IOTimerEventSource *timer = gWakeTimer) {
        timer->setTimeoutMS(20);
    } else if (lid_backlight_can_commit_wake(
                   seq, __atomic_load_n(&gArmSeq, __ATOMIC_ACQUIRE),
                   wakeGen, currentWakeGen(),
                   __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) != 0u,
                   __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) != 0u,
                   __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u,
                   isSystemSleeping(), isDisplayMmioReady())) {
        __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gWaitingForFrame, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gDisplayOff, 0u, __ATOMIC_RELEASE);
        notifyAlsDisplayLocked(1);
        scheduleLidTimerLocked();
    }
}
inline bool backlightEligibleDarkLocked() {
    const bool displayOffOrWaiting = __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u ||
                                     __atomic_load_n(&gWaitingForFrame, __ATOMIC_ACQUIRE) != 0u;
    return lid_backlight_should_arm_on_display(
        displayOffOrWaiting,
        __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) != 0u,
        __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u,
        isSystemSleeping()) &&
        __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) != 0u;
}

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(volatile uint32_t *base, uint32_t reg) {return base[reg / 4];}
void wr(volatile uint32_t *base, uint32_t reg, uint32_t value) {base[reg / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}
uint32_t ioRead(void *ctx, uint32_t reg) {return rd(static_cast<volatile uint32_t *>(ctx), reg);}
void ioWrite(void *ctx, uint32_t reg, uint32_t value) {wr(static_cast<volatile uint32_t *>(ctx), reg, value);}
void fail(int step, int error) {native_backlight_stats[9] = error; native_backlight_stats[0] = -step;}
void bump(int index) {native_backlight_stats[index] = native_backlight_stats[index] + 1;}

// Interrupt context: read and clear the engine's status, keep it for the work loop and signal it. Nothing else.
void seIrq(void *context) {
    const unsigned index = (unsigned)(uintptr_t)context;
    volatile uint32_t *se = gSe[index].va;
    const uint32_t status = rd(se, GENI_M_IRQ_STATUS);
    // The TX watermark is a level: it is raised again as soon as it is cleared while the FIFO is below the watermark, which stays so
    // until the work loop puts the data in. Cleared here alone it kept the line up (int-279: 25 million interrupts per engine in 300 s,
    // the work loop starved and ran 2 of 188 brightness requests), so the watermark is turned off here; the status bit still tells the
    // work loop to fill the FIFO.
    if (status & GENI_M_TX_WATERMARK) wr(se, GENI_TX_WATERMARK, 0);
    if (status) wr(se, GENI_M_IRQ_CLEAR, status);
    else native_backlight_request[4] = native_backlight_request[4] + 1;
    native_backlight_request[5] = (int32_t)status;
    __atomic_fetch_or(&gIrqStatus[index], status, __ATOMIC_RELEASE);
    bump(10 + (int)index);
    IOInterruptEventSource *inbox = gInbox;
    if (inbox && status) inbox->interruptOccurred(nullptr, nullptr, 0);
}
}  // namespace

class ShengBacklight;
static ShengBacklight *volatile gBacklightInstance;

class ShengBacklight : public IOService {
    OSDeclareDefaultStructors(ShengBacklight)
    // What one engine is doing: reading the level + BL_EN at start, then writing LSB/MSB and gating BL_EN bit 6 on 0/non-zero transitions.
    enum Step : uint8_t {StepNone, StepReadLsb, StepReadMsb, StepReadBlEn, StepWriteBlEnPre, StepWriteLsb, StepWriteMsb, StepWriteBlEnPost};
    enum : uint8_t {kMaxWriteRetries = 3};
    struct Engine {
        GeniI2c bus;
        Step step;
        bool started, usable, blEnValid, blEnabled, writeFailed;
        uint8_t lsb, blEnBase, writeRetries;
        int32_t written;
        uint32_t sending;
        uint64_t deadline;
    };
    Engine engine[2] = {};
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fade = nullptr, *tick = nullptr, *attachTimer = nullptr, *request = nullptr, *lid = nullptr, *wake = nullptr;
    IOInterruptEventSource *inbox = nullptr;
    uint32_t level = 0, from = 0, to = 0, target = 0, attachTries = 0;
    uint64_t start = 0, period = 0;
    bool irqMode = false, published = false, blEnGate = true;
    static uint64_t now() {return mach_absolute_time();}
    static uint64_t after(uint32_t ms) {uint64_t delta = 0; nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &delta); return now() + delta;}

    // Starts the engine's next transfer when it is free.
    void kick(unsigned i) {
        Engine &e = engine[i];
        if (!e.usable || geni_i2c_busy(&e.bus)) return;
        int rc = 0;
        if (!e.started) {e.step = StepReadLsb; rc = geni_i2c_start_read(&e.bus, kBrtLsb);}
        else if (e.written != (int32_t)target) {
            e.sending = target;
            if (e.sending > 0 && blEnGate && e.blEnValid && !e.blEnabled) {
                e.step = StepWriteBlEnPre;
                rc = geni_i2c_start_write(&e.bus, kBlEn, sheng_ktz8866_bl_en_value(e.blEnBase, 1));
            } else {
                e.step = StepWriteLsb;
                rc = geni_i2c_start_write(&e.bus, kBrtLsb, (uint8_t)(target & 7));
            }
        }
        else {e.step = StepNone; return;}
        if (rc) {e.step = StepNone; return;}
        e.deadline = after(kStepDeadlineMs);
    }
    void noteFailure(unsigned i) {
        const Engine &e = engine[i];
        bump(5);
        native_backlight_stats[6] = (int32_t)e.bus.error_status;
        native_backlight_stats[9] = (int32_t)(i << 8 | e.bus.error);
        native_backlight_stats[13] = (int32_t)(engine[0].bus.timeouts + engine[1].bus.timeouts);
    }
    // A transfer ended: the next step of the engine's sequence.
    void finished(unsigned i, int result) {
        Engine &e = engine[i];
        const bool ok = result == GeniDone;
        if (!ok) noteFailure(i);
        else bump(15);
        int rc = 0;
        switch (e.step) {
        case StepReadLsb:
            if (ok) {e.lsb = e.bus.data; rc = geni_i2c_start_read(&e.bus, kBrtMsb); e.step = StepReadMsb; break;}
            e.started = true; e.written = -1; native_backlight_stats[3 + i] = -1;
            break;
        case StepReadMsb:
            e.written = ok ? (int32_t)(((uint32_t)e.bus.data << 3) | (e.lsb & 7)) : -1;
            native_backlight_stats[3 + i] = e.written;
            if (ok) {
                rc = geni_i2c_start_read(&e.bus, kBlEn);
                if (!rc) {e.step = StepReadBlEn; break;}
            }
            e.started = true;
            e.blEnValid = false;
            break;
        case StepReadBlEn:
            e.started = true;
            if (ok) {
                native_backlight_bl_en[1 + i] = e.bus.data;
                if ((e.bus.data & kBlEnBit) != 0) {
                    e.blEnBase = e.bus.data;
                    e.blEnValid = true;
                    e.blEnabled = true;
                    native_backlight_bl_en[5] = native_backlight_bl_en[5] | (1u << i);
                }
            }
            break;
        case StepWriteBlEnPre:
            if (ok) {
                e.blEnabled = true;
                native_backlight_bl_en[4] = native_backlight_bl_en[4] + 1;
                native_backlight_bl_en[5] = native_backlight_bl_en[5] | (1u << i);
                rc = geni_i2c_start_write(&e.bus, kBrtLsb, (uint8_t)(e.sending & 7));
                e.step = StepWriteLsb;
                break;
            }
            if (e.writeRetries < kMaxWriteRetries) {++e.writeRetries; e.written = -1;}
            else {e.writeFailed = true; e.written = (int32_t)e.sending;}
            break;
        case StepWriteLsb:
            if (ok) {rc = geni_i2c_start_write(&e.bus, kBrtMsb, (uint8_t)((e.sending >> 3) & 0xff)); e.step = StepWriteMsb; break;}
            if (e.writeRetries < kMaxWriteRetries) {++e.writeRetries; e.written = -1;}
            else {e.writeFailed = true; e.written = (int32_t)e.sending;}
            break;
        case StepWriteMsb:
            if (ok) {
                e.writeRetries = 0;
                e.writeFailed = false;
                e.written = (int32_t)e.sending;
                native_backlight_stats[2] = (int32_t)e.sending;
                if (e.sending == 0 && target == 0 && blEnGate && e.blEnValid && e.blEnabled) {
                    rc = geni_i2c_start_write(&e.bus, kBlEn, sheng_ktz8866_bl_en_value(e.blEnBase, 0));
                    if (!rc) {e.step = StepWriteBlEnPost; break;}
                }
            } else if (e.writeRetries < kMaxWriteRetries) {
                ++e.writeRetries;
                e.written = -1;
            } else {
                e.writeFailed = true;
                e.written = (int32_t)e.sending;
            }
            break;
        case StepWriteBlEnPost:
            if (ok) {
                e.blEnabled = false;
                native_backlight_bl_en[3] = native_backlight_bl_en[3] + 1;
                native_backlight_bl_en[5] = native_backlight_bl_en[5] & ~(1u << i);
            }
            break;
        default:
            break;
        }
        if (rc) noteFailure(i);
        if (geni_i2c_busy(&e.bus)) {e.deadline = after(kStepDeadlineMs); return;}
        e.step = StepNone;
        if (!published && engine[0].started && engine[1].started) publishFirst();
        kick(i);
    }
    void advance(unsigned i, uint32_t status) {
        Engine &e = engine[i];
        if (!geni_i2c_busy(&e.bus)) return;
        const int result = geni_i2c_event(&e.bus, status);
        if (result != GeniPending) finished(i, result);
    }
    void armTick() {
        bool busy = false;
        uint64_t soonest = UINT64_MAX;
        for (const Engine &e : engine) if (geni_i2c_busy(&e.bus)) {busy = true; if (e.deadline < soonest) soonest = e.deadline;}
        if (!busy) {tick->cancelTimeout(); return;}
        if (!irqMode) {tick->setTimeoutMS(kPollMs); return;}
        tick->wakeAtTime((AbsoluteTime)soonest);
    }
    // The work loop's view of the engines: what the interrupts gathered, in polling mode the status register itself, then deadlines.
    void service() {
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t status = __atomic_exchange_n(&gIrqStatus[i], 0u, __ATOMIC_ACQUIRE);
            if (!irqMode) {
                const uint32_t direct = rd(gSe[i].va, GENI_M_IRQ_STATUS);
                if (direct) wr(gSe[i].va, GENI_M_IRQ_CLEAR, direct);
                status |= direct;
            }
            if (status) advance(i, status);
            Engine &e = engine[i];
            if (geni_i2c_busy(&e.bus) && now() >= e.deadline) {
                const int result = geni_i2c_timeout(&e.bus);
                native_backlight_stats[13] = (int32_t)(engine[0].bus.timeouts + engine[1].bus.timeouts);
                if (result != GeniPending) finished(i, result);
                else e.deadline = after(kStepDeadlineMs);
            }
        }
        armTick();
    }
    static void inboxFired(OSObject *owner, IOInterruptEventSource *, int) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        self->service();
    }
    // A brightness request on the work loop (setProperties arms this timer at once): the newest one asked for, if not yet taken.
    static void requestFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        native_backlight_request[2] = native_backlight_request[2] + 1;
        const uint64_t request = __atomic_exchange_n(&gRequest, 0ull, __ATOMIC_ACQUIRE);
        if (request >> 63) {native_backlight_request[3] = native_backlight_request[3] + 1; self->beginFade((uint32_t)(request >> 16) & 0xffff, (uint32_t)request & 0xffff);}
    }
    static void tickFired(OSObject *owner, IOTimerEventSource *) {
        if (ShengBacklight *self = static_cast<ShengBacklight *>(owner)) self->service();
    }
    // The lid changed (sheng_backlight_lid): the level now shown is written again through the lid, dark or back to it.
    static void lidFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self || !self->published) return;
        self->setLevel(self->level);
    }
    // After a wake or the display coming on, every 20 ms until generation, armSeq, PM, MMIO, and confirmation/fallback pass
    // (LidClamshell.h lid_backlight_wake_step + lid_backlight_can_commit_wake). Queries wait-free frame confirmation outside
    // gBacklightStateLock, then revalidates and commits darkness clearing + ALS + brightness target under gBacklightStateLock.
    static void wakeFired(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return;
        uint64_t snapSeq = 0u, wakeAt = 0u;
        uint32_t armedGen = 0u, liveGen = 0u;
        {
            BacklightStateGuard guard;
            if (!__atomic_load_n(&gWaking, __ATOMIC_ACQUIRE)) return;
            snapSeq = __atomic_load_n(&gArmSeq, __ATOMIC_ACQUIRE);
            armedGen = __atomic_load_n(&gArmedWakeGen, __ATOMIC_ACQUIRE);
            wakeAt = gWakeAt;
            liveGen = currentWakeGen();
        }
        // Probe cycle-frame API (runs serialized on the backlight work loop). When GopFramebuffer's
        // strong definition is linked, use it for all wake generations including liveGen == 0u; when
        // only the hidden weak stub is present, select the conservative blind timed fallback instead of
        // trusting unscoped swapstat[10] deltas.
        __atomic_store_n(&gCycleFrameApiStubHit, 0u, __ATOMIC_RELAXED);
        const bool prewakeResult = native_legacy_display_has_confirmed_cycle_frame(liveGen, true);
        const bool hasPrewakeCycleApi = (__atomic_load_n(&gCycleFrameApiStubHit, __ATOMIC_RELAXED) == 0u);
        bool hasWakeOnlyApi = false;
        bool wakeOnlyResult = false;
        if (!hasPrewakeCycleApi && liveGen != 0u) {
            __atomic_store_n(&gWakeFrameApiStubHit, 0u, __ATOMIC_RELAXED);
            wakeOnlyResult = native_legacy_display_has_confirmed_wake_frame(liveGen);
            hasWakeOnlyApi = (__atomic_load_n(&gWakeFrameApiStubHit, __ATOMIC_RELAXED) == 0u);
        }
        const bool useCycleApi = lid_backlight_select_cycle_mode(hasPrewakeCycleApi, hasWakeOnlyApi, liveGen);
        const bool confirmedWake = hasPrewakeCycleApi ? prewakeResult : (hasWakeOnlyApi && liveGen != 0u && wakeOnlyResult);
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now() - wakeAt, &ns);
        const uint64_t ms = ns / NSEC_PER_MSEC;
        bool shouldLight = false;
        {
            BacklightStateGuard guard;
            const uint32_t liveGen2 = currentWakeGen();
            const bool lidClosed2 = __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) != 0u;
            const bool displayOn2 = __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) != 0u;
            const bool sysAsleep2 = __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u;
            const bool sysSleeping2 = isSystemSleeping();
            const bool mmioReady2 = isDisplayMmioReady();
            const uint64_t curSeq = __atomic_load_n(&gArmSeq, __ATOMIC_ACQUIRE);
            if (snapSeq != curSeq) return;
            if (armedGen != liveGen2) {
                if (sysSleeping2 || sysAsleep2 || lidClosed2 || !displayOn2) {
                    __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
                    __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
                } else {
                    armWakeForGenLocked(liveGen2);
                }
                return;
            }
            if (liveGen != liveGen2) {
                sender->setTimeoutMS(20);
                return;
            }
            const enum lid_backlight_wake_action action = lid_backlight_wake_step(
                true, lidClosed2, displayOn2, sysSleeping2 || sysAsleep2, mmioReady2,
                confirmedWake, useCycleApi, ms);
            if (action == LidBacklightWakeCancel) return;
            if (action == LidBacklightWakeWait) {
                if (sysSleeping2 || sysAsleep2 || lidClosed2 || !displayOn2) {
                    __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
                    __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
                    if (!displayOn2 && !sysSleeping2 && !sysAsleep2) {
                        IOLog("sheng backlight: display still off, panel stays dark\n");
                    }
                    return;
                }
                sender->setTimeoutMS(20);
                return;
            }
            if (!lid_backlight_can_commit_wake(snapSeq, curSeq, armedGen, liveGen2,
                                               lidClosed2, displayOn2, sysAsleep2, sysSleeping2, mmioReady2)) {
                if (snapSeq == curSeq && armedGen == liveGen2 && !lidClosed2 && displayOn2 &&
                    !sysAsleep2 && !sysSleeping2 && !mmioReady2) {
                    sender->setTimeoutMS(20);
                }
                return;
            }
            __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
            __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gWaitingForFrame, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gDisplayOff, 0u, __ATOMIC_RELEASE);
            notifyAlsDisplayLocked(1);
            shouldLight = true;
            uint32_t lightLevel = self->level;
            if (!lightLevel) lightLevel = __atomic_load_n(&gLastPositiveLevel, __ATOMIC_ACQUIRE);
            if (lightLevel) self->level = lightLevel;
            if (self->published) self->setLevel(lightLevel);
        }
        if (shouldLight) {
            IOLog("sheng backlight: panel back to its level %llu ms after the wake or the display coming on%s\n",
                  ms, confirmedWake ? " (confirmed)" : (useCycleApi ? " (idle timeout)" : " (timed fallback)"));
        }
    }
    // Attaching the two lines, retried while the GIC driver is not up yet; the engines keep working by polling meanwhile.
    static void attachFired(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self || self->irqMode) return;
        if (!armcpu_spi_attach) {native_backlight_stats[12] = -1; return;}
        native_backlight_stats[14] = (int32_t)++self->attachTries;
        int rc = armcpu_spi_attach(32 + kSpi[0], false, seIrq, (void *)(uintptr_t)0, nullptr, nullptr);
        if (rc == kIOReturnNotReady && self->attachTries < kAttachTries) {sender->setTimeoutMS(kAttachMs); return;}
        if (!rc) rc = armcpu_spi_attach(32 + kSpi[1], false, seIrq, (void *)(uintptr_t)1, nullptr, nullptr);
        // Engine a alone attached: its interrupts still arrive and are used; the deadline timer covers engine b only in polling mode.
        if (rc) {native_backlight_stats[12] = rc; return;}
        self->irqMode = true;
        native_backlight_stats[12] = 1;
        self->service();
    }

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    // The system sleeps (platform sleep): the work loop writes the level shown again, dark, as for the lid. It has woken: the panel stays
    // dark until the display shows frames again (wakeFired). Returning at once with the notification's returnValue left 0 acknowledges
    // it; the timers carry the change, so this never waits.
    static IOReturn sleepWake(void *, void *, UInt32 message, IOService *, void *, vm_size_t) {
        if (message == kIOMessageSystemWillSleep) {
            {
                BacklightStateGuard guard;
                __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
                __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&gArmedWakeGen, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&gSystemAsleep, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&gWaitingForFrame, 1u, __ATOMIC_RELEASE);
                notifyAlsDisplayLocked(0);
                scheduleLidTimerLocked();
            }
            IOLog("sheng backlight: system going to sleep, panel dark\n");
            return kIOReturnSuccess;
        }
        if (message == kIOMessageSystemWillNotSleep || message == kIOMessageSystemHasPoweredOn) {
            const uint32_t wakeGen = currentWakeGen();
            IOLog("sheng backlight: %s, reconciling wake gen=%u\n",
                  message == kIOMessageSystemWillNotSleep ? "sleep cancelled" : "system awake", wakeGen);
            sheng_backlight_reconcile_wake(wakeGen);
            return kIOReturnSuccess;
        }
        return kIOReturnSuccess;
    }
#endif
    void setLevel(uint32_t value) {
        if (value) __atomic_store_n(&gLastPositiveLevel, value, __ATOMIC_RELEASE);
        const uint32_t scaled = sheng_backlight_lpm_scale(value, sheng_power_read_mode());
        const bool dark = lid_backlight_dark(
                              __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) != 0,
                              __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0 ||
                              __atomic_load_n(&gWaitingForFrame, __ATOMIC_ACQUIRE) != 0 ||
                              isSystemSleeping(),
                              __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0 ||
                              __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) == 0);
        target = lid_backlight_level(scaled, dark);
        for (Engine &e : engine) {
            e.writeRetries = 0;
            if (e.writeFailed) {e.written = -1; e.writeFailed = false;}
        }
        kick(0); kick(1);
        armTick();
    }
    static void fadeStep(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return;
        const uint64_t elapsed = now() - self->start;
        uint32_t next = self->to;
        if (elapsed < self->period)
            next = (uint32_t)((int64_t)self->from + ((int64_t)self->to - (int64_t)self->from) * (int64_t)elapsed / (int64_t)self->period);
        if (next != self->level) {self->setLevel(next); self->level = next;}
        if (next != self->to) sender->setTimeoutMS(kStepMs);
    }
    // On the work loop: a fade from the level now shown to goal.
    void beginFade(uint32_t goal, uint32_t milliseconds) {
        fade->cancelTimeout();
        from = level;
        to = goal;
        start = now();
        nanoseconds_to_absolutetime((uint64_t)milliseconds * NSEC_PER_MSEC, &period);
        fadeStep(this, fade);
    }
    static IOReturn begin(OSObject *owner, void *, void *, void *, void *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);   // see impersonate()
        if (!self) return kIOReturnBadArgument;
        self->kick(0); self->kick(1);
        if (!self->published && self->engine[0].started && self->engine[1].started) self->publishFirst();
        self->armTick();
        self->attachTimer->setTimeoutMS(1);
        return kIOReturnSuccess;
    }
    void publish(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3), *milliNits = OSDictionary::withCapacity(3), *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32), *max = OSNumber::withNumber(kMaxLevel, 32), *current = OSNumber::withNumber(value, 32);
        OSNumber *minMilli = OSNumber::withNumber(
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
            kMinMilliNits
#else
            kMinNits * 1000ULL
#endif
            , 32), *maxMilli = OSNumber::withNumber(kMaxNits * 1000ULL, 32);
        OSNumber *currentMilli = OSNumber::withNumber(milliNitsForLevel(value), 32);
        if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min); brightness->setObject("max", max); brightness->setObject("value", current);
            milliNits->setObject("min", minMilli); milliNits->setObject("max", maxMilli); milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            // BrightnessControl takes the nits range and the current nits from here on iPadOS 27.
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(min); OSSafeReleaseNULL(max); OSSafeReleaseNULL(current); OSSafeReleaseNULL(minMilli); OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(currentMilli); OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }
    // CoreBrightness's Display.m fails without a marketing table (equally spaced slider samples, signed 16.16 nits), and without calibration
    // parameters it reads that table before loading it. Both describe the same range as BrightnessMilliNits. BrightnessControl takes the
    // product luminances from their own properties, not from the calibration dictionary: at zero the table rescales to infinity and every
    // slider position means the maximum.
    void publishCalibration() {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (OSData *marketing = OSData::withBytes(kMacMarketingTable, sizeof kMacMarketingTable)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16. LmidProduct and LminProduct take a number as it is; as data they would be read as a float.
        if (OSData *value = OSData::withBytes(&kMacMarketingTable[16], sizeof kMacMarketingTable[16])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
#else
        const int32_t table[] = {(int32_t)(kMinNits << 16), (int32_t)(kMidNits << 16), (int32_t)(kMaxNits << 16)};
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16. LmidProduct and LminProduct take a number as it is; as data they would be read as a float.
        if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
#endif
        const struct {const char *key; uint32_t nits;} products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
        for (const auto &product : products) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
            // WindowServer reads these as 16.16 fixed-point nits; passing bare nits made them 65536x too small.
            const uint64_t encoded = (uint64_t)product.nits << 16;
#else
            const uint64_t encoded = product.nits;
#endif
            if (OSNumber *value = OSNumber::withNumber(encoded, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {const char *key; uint32_t nits;} fields[] = {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
            {"lMinProduct", (uint32_t)kMacMarketingTable[0]}, {"lMidProduct", (uint32_t)kMacMarketingTable[12]},
            {"lMaxProduct", (uint32_t)kMacMarketingTable[16]}, {"lMinPanel", (uint32_t)kMacMarketingTable[0]},
            {"lMidPanel", (uint32_t)kMacMarketingTable[12]}, {"lMaxPanel", (uint32_t)kMacMarketingTable[16]}
#else
            {"lMinProduct", kMinNits << 16}, {"lMidProduct", kMidNits << 16}, {"lMaxProduct", kMaxNits << 16},
            {"lMinPanel", kMinNits << 16}, {"lMidPanel", kMidNits << 16}, {"lMaxPanel", kMaxNits << 16}
#endif
        };
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber(field.nits, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
    // The service presents itself as AppleARMBacklight (AppleARMPlatform's class, loaded but without a device on this board): its
    // vtable is copied and getMetaClass (slot 7) answers that metaclass. IOObjectConformsTo and the sandbox both go through it: the
    // sandbox decides iokit-set-properties by walking getMetaClass's superclass chain by name, and backboardd's profile lets it set
    // the brightness keys on AppleARMBacklight only (int-275: "deny iokit-set-properties iokit-class:ShengBacklight property:FadePeriod").
    // AppleARMBacklight and IOService stay in that chain, so OSDynamicCast to IOService works; to ShengBacklight it does not, which is
    // why the event source actions cast statically. No loaded kext looks this class up (AppleSPU, AppleEmbeddedLightSensor and
    // AppleM68Buttons do, and are not part of this kernel), and the service is never freed.
    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}
    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        // arm64e: the vtable pointer and its entries are signed, so a copied vtable would not authenticate. getMetaClass itself
        // answers the AppleARMBacklight metaclass once this flag is set (its definition below the class).
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#endif
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
    }
    // Both engines answered (or gave up) the level read: publish what the panel shows now and let CoreBrightness find the service.
    void publishFirst() {
        published = true;
        const int32_t read = native_backlight_stats[3] > 0 ? native_backlight_stats[3] : native_backlight_stats[4];
        level = to = target = read > 0 ? (uint32_t)read : kMaxLevel / 2;
        // CoreBrightness finds the backlight by backlight-control = true and takes it for the built-in display's only when
        // IOObjectConformsTo(service, "AppleARMBacklight") holds (CBDisplayContaineriOS findBacklight). Only for the built-in display
        // does CoreBrightness start the libEDR server (com.apple.libEDR.Notification) that QuartzCore's IOMFBServer sends to
        // synchronously once backlight-control makes CADeviceHasBacklight true. int-236 published backlight-control without the
        // conformance: the server never started, the send blocked with the display server lock held and the screen stopped updating.
        // backlight-control=0 leaves both out.
        uint32_t control = 1;
        PE_parse_boot_argn("backlight-control", &control, sizeof control);
        // backboardd's sandbox profile refuses FadePeriod on this service (int-276), and CoreBrightness sends it with every brightness;
        // on macOS WindowServer/corebrightnessd drive AppleARMBacklight instead of backboardd. The grant
        // (patches/xnu/zzwb-native-sandbox-grant-set-properties.patch) lets these processes set its properties, which setProperties checks itself.
        if (control == 1 && impersonate()) {
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
            setProperty("backlight-control", true);
            // macOS BrightnessControl (BCAppleBacklightBrtControl setNits:error:) refuses direct AppleARMBacklight
            // writes unless dfr-brightness-control or force-brightness-control is present as a 1-byte non-zero OSData.
            const uint8_t force = 1;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }
        const bool impersonated = control == 1 && gAppleClass;
        publishCalibration();
        publish(level);
        registerService();
        native_backlight_stats[0] = impersonated ? 4 : 3;
        // A lid closed (or Low Power Mode active) before the service was up: apply immediately while keeping level intact.
        if (__atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) || sheng_power_read_mode() == SHENG_PM_LOW_POWER) setLevel(level);
    }
public:
    bool startBacklight(const bool usable[2]) {
        if (!__atomic_load_n(&gBacklightStateLock, __ATOMIC_ACQUIRE)) {
            IOLock *lock = IOLockAlloc();
            if (!lock) return false;
            IOLock *expected = nullptr;
            if (!__atomic_compare_exchange_n(&gBacklightStateLock, &expected, lock, false,
                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                IOLockFree(lock);
            }
        }
        loop = IOWorkLoop::workLoop();
        fade = IOTimerEventSource::timerEventSource(this, &ShengBacklight::fadeStep);
        tick = IOTimerEventSource::timerEventSource(this, &ShengBacklight::tickFired);
        attachTimer = IOTimerEventSource::timerEventSource(this, &ShengBacklight::attachFired);
        inbox = IOInterruptEventSource::interruptEventSource(this, &ShengBacklight::inboxFired);
        request = IOTimerEventSource::timerEventSource(this, &ShengBacklight::requestFired);
        lid = IOTimerEventSource::timerEventSource(this, &ShengBacklight::lidFired);
        wake = IOTimerEventSource::timerEventSource(this, &ShengBacklight::wakeFired);
        if (!loop || !fade || !tick || !attachTimer || !inbox || !request || !lid || !wake) return false;
        if (loop->addEventSource(fade) || loop->addEventSource(tick) || loop->addEventSource(attachTimer) || loop->addEventSource(inbox) ||
            loop->addEventSource(request) || loop->addEventSource(lid) || loop->addEventSource(wake)) return false;
        gLidTimer = lid;
        gWakeTimer = wake;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (!registerSleepWakeInterest(&sleepWake, nullptr, nullptr)) IOLog("sheng backlight: no sleep/wake interest\n");
#endif
        uint32_t blEnArg = 1;
        PE_parse_boot_argn("backlight-bl-en", &blEnArg, sizeof blEnArg);
        blEnGate = (blEnArg != 0);
        native_backlight_bl_en[0] = blEnGate ? 1u : 0u;
        native_backlight_bl_en[1] = 0xffffffffu;
        native_backlight_bl_en[2] = 0xffffffffu;
        native_backlight_bl_en[3] = 0u;
        native_backlight_bl_en[4] = 0u;
        native_backlight_bl_en[5] = 0u;
        for (unsigned i = 0; i < 2; ++i) {
            const GeniIo io = {ioRead, ioWrite, (void *)gSe[i].va};
            uint32_t config = 0;
            engine[i].usable = usable[i] && geni_i2c_prepare(&engine[i].bus, &io, kAddress, &config) == 0;
            native_backlight_stats[7 + i] = (int32_t)config;
            engine[i].started = !engine[i].usable;
            engine[i].written = -1;
            if (!engine[i].usable) native_backlight_stats[3 + i] = -1;
        }
        if (!engine[0].usable && !engine[1].usable) return false;
        gInbox = inbox;
        __atomic_store_n(&gBacklightInstance, this, __ATOMIC_RELEASE);
        native_backlight_stats[0] = 2;
        loop->runAction(&ShengBacklight::begin, this);
        return true;
    }
    // KTZ8866 exponential mode (CFG1 bit3 = 0, confirmed on KTZ8866A/B): the base curve reaches 500 nits at DBV 2047 and is scaled here
    // to the panel's 900-nit peak so slider-to-DBV mapping is unchanged. Q24 fixed-point powers 1.003040572^(2^k) for k = 0..10 avoid
    // floating point in the kernel.
    static uint32_t milliNitsForLevel(uint32_t value) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (value == 0) return 0;
        if (value <= kMinLevel) return kMinMilliNits;
        if (value >= kMaxLevel) return kMaxNits * 1000;
        static const uint64_t kExpBitQ24[11] SHENG_BL_RO_CONST = {
            16828228, 16879396, 16982198, 17189684, 17612293, 18488935,
            20375295, 24745026, 36496897, 79394785, 375719779
        };
        uint64_t acc = 1ULL << 24;
        for (unsigned bit = 0; bit < 11; ++bit) {
            if ((value >> bit) & 1u) acc = (acc * kExpBitQ24[bit] + (1ULL << 23)) >> 24;
        }
        const uint64_t baseMilli = (acc * 1000 + (1ULL << 23)) >> 24;
        const uint64_t milli900 = (baseMilli * kMaxNits + 250) / 500;
        const uint32_t milli = (uint32_t)(milli900 > kMaxNits * 1000u ? kMaxNits * 1000u : milli900);
        return milli < kMinMilliNits ? kMinMilliNits : milli;
#else
        return (uint32_t)((uint64_t)value * kMaxNits * 1000 / kMaxLevel);
#endif
    }
    // Signed 16.16 nits. macOS inverts the KTZ8866 exponential curve so physical luminance tracks requested nits; iPadOS keeps its proportional mapping.
    static uint32_t levelForNits(int32_t fixed) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        // Display-off / sleep / lid-closed still send 0 (via lid_backlight_dark). Any positive request maps onto
        // [kMinLevel..kMaxLevel] (DBV 100..2047) so slider bar 0 (kMacMarketingTable[0] = 2.44 nits) stays dim-readable.
        if (fixed <= 0) return 0;
        if (fixed <= kMacMarketingTable[0]) return kMinLevel;
        if (fixed >= (int32_t)(kMaxNits << 16)) return kMaxLevel;
        const uint64_t targetMilli = ((uint64_t)(uint32_t)fixed * 1000 + (1ULL << 15)) >> 16;
        uint32_t low = kMinLevel, high = kMaxLevel;
        while (low < high) {
            const uint32_t middle = low + (high - low + 1) / 2;
            if (milliNitsForLevel(middle) <= targetMilli) low = middle;
            else high = middle - 1;
        }
        return low;
#else
        if (fixed <= 0) return 0;
        const uint64_t scale = (uint64_t)kMaxNits << 16;
        const uint64_t scaled = ((uint64_t)fixed * kMaxLevel + scale / 2) / scale;
        return scaled < 1 ? 1 : scaled > kMaxLevel ? kMaxLevel : (uint32_t)scaled;
#endif
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        // iPadOS 27 sends signed 16.16 nits and ramps them itself (zero or less is the display going dark); iPadOS 17 sends a level and a
        // fade period in 16.16 seconds.
        OSNumber *nitsValue = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"));
        OSNumber *brightnessValue = OSDynamicCast(OSNumber, dictionary->getObject("brightness"));
        const uint32_t rawReq = nitsValue ? nitsValue->unsigned32BitValue()
                                          : brightnessValue ? brightnessValue->unsigned32BitValue() : 0u;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        // WindowServer sends a spurious fixed 400-nit request right after setDigitalOutMode on a refresh-rate change while
        // its own CoreBrightness state stays at the user's brightness. Ignore only that exact value within 2 s of a mode switch.
        if (nitsValue && rawReq == (400u << 16)) {
            const uint64_t switchedAt = native_legacy_display_mode_switch_time();
            if (switchedAt != 0) {
                const uint64_t nowAbs = mach_absolute_time();
                uint64_t ns = 0;
                if (nowAbs >= switchedAt) absolutetime_to_nanoseconds(nowAbs - switchedAt, &ns);
                if (ns < 2000000000ull) {
                    __atomic_fetch_add(&native_backlight_suppressed[0], 1u, __ATOMIC_RELAXED);
                    __atomic_store_n(&native_backlight_suppressed[1], rawReq, __ATOMIC_RELAXED);
                    return kIOReturnSuccess;
                }
            }
        }
#endif
        const uint32_t reqMask = (nitsValue ? 1u : 0u) | (brightnessValue ? 2u : 0u) |
                                 (dictionary->getObject("FadePeriod") ? 4u : 0u);
        uint32_t goal;
        uint64_t milliseconds = 0;
        if (nitsValue) {
            const int32_t requestedNits = (int32_t)nitsValue->unsigned32BitValue();
            goal = levelForNits(requestedNits);
            if (&sheng_als_notify_manual && requestedNits > 0) sheng_als_notify_manual(requestedNits);
        } else if (brightnessValue) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
            const int32_t requested = (int32_t)brightnessValue->unsigned32BitValue();
            goal = requested < 0 ? 0 : (uint32_t)requested > kMaxLevel ? kMaxLevel : (uint32_t)requested;
            milliseconds = fadePeriod ? ((uint64_t)fadePeriod->unsigned32BitValue() * 1000) >> 16 : 0;
            if (milliseconds > 5000) milliseconds = 5000;
            if (&sheng_als_notify_manual && goal > 0) {
                sheng_als_notify_manual((int32_t)(((uint64_t)milliNitsForLevel(goal) << 16) / 1000u));
            }
        } else {
            return kIOReturnSuccess;
        }
        __atomic_fetch_add(&native_backlight_req_total[0], 1u, __ATOMIC_RELAXED);
        if ((reqMask & 3u) == 1u) __atomic_fetch_add(&native_backlight_req_total[1], 1u, __ATOMIC_RELAXED);
        else if ((reqMask & 3u) == 2u) __atomic_fetch_add(&native_backlight_req_total[2], 1u, __ATOMIC_RELAXED);
        else if ((reqMask & 3u) == 3u) __atomic_fetch_add(&native_backlight_req_total[3], 1u, __ATOMIC_RELAXED);
        if (goal > level + 128u || level > goal + 128u) {
            const uint32_t seq = __atomic_fetch_add(&native_backlight_jump_seq, 1u, __ATOMIC_RELAXED);
            const uint32_t slot = seq & 7u;
            char name[20] = {};
            int pid = 0;
            if (&proc_selfname) proc_selfname(name, sizeof(name) - 1);
            if (&proc_selfpid) pid = proc_selfpid();
            native_backlight_jump_log[slot][0] = reqMask;
            native_backlight_jump_log[slot][1] = rawReq;
            native_backlight_jump_log[slot][2] = goal;
            native_backlight_jump_log[slot][3] = level;
            native_backlight_jump_log[slot][4] = (uint32_t)pid;
            native_backlight_jump_log[slot][5] = seq;
            memcpy((char *)native_backlight_jump_name[slot], name, sizeof(name));
        }
        bump(1);
        native_backlight_request[0] = (int32_t)goal;
        native_backlight_request[1] = (int32_t)milliseconds;
        // Handed to the work loop without waiting for it (a runAction here blocks backboardd's brightness thread on the work loop's
        // gate; int-277 got 53 requests in the first 41 s and none after): a newer request replaces one not yet taken. The request timer, not
        // the interrupt source, carries it: int-278 signalled the interrupt source for 345 requests and wrote none.
        __atomic_store_n(&gRequest, 1ull << 63 | (uint64_t)goal << 16 | milliseconds, __ATOMIC_RELEASE);
        request->setTimeoutUS(1);
        publish(goal);
        return kIOReturnSuccess;
    }

    // Serialized one-byte register access for sibling devices on i2c_hub_2 (0x00988000, e.g. FSA4480 @ 0x42).
    // Runs on the backlight work loop so engine[1] (KTZ8866B @ 0x11) and sibling transfers never race on MMIO.
    struct Hub2XferReq {
        uint8_t addr;
        uint8_t reg;
        uint8_t *val;
        bool isWrite;
        int rc;
    };
    static IOReturn hub2XferAction(OSObject *owner, void *a0, void *, void *, void *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        Hub2XferReq *req = static_cast<Hub2XferReq *>(a0);
        if (!self || !req || !req->val || !self->engine[1].usable || !gSe[1].va) {
            if (req) req->rc = -19; // ENODEV
            return kIOReturnSuccess;
        }
        // Drain any already-delivered backlight IRQ status first so an idle engine is seen immediately.
        self->service();
        if (geni_i2c_busy(&self->engine[1].bus)) {
            req->rc = -11; // EAGAIN: backlight transfer in flight, caller retries
            return kIOReturnSuccess;
        }
        (void)__atomic_exchange_n(&gIrqStatus[1], 0u, __ATOMIC_ACQUIRE);
        if (!self->irqMode) {
            const uint32_t stale = rd(gSe[1].va, GENI_M_IRQ_STATUS);
            if (stale) wr(gSe[1].va, GENI_M_IRQ_CLEAR, stale);
        }
        GeniI2c aux = self->engine[1].bus;
        aux.address = req->addr;
        aux.phase = GeniIdle;
        aux.tx_buffer = nullptr;
        aux.rx_buffer = nullptr;
        aux.error = GeniOk;
        const int startRc = req->isWrite ? geni_i2c_start_write(&aux, req->reg, *req->val)
                                         : geni_i2c_start_read(&aux, req->reg);
        if (startRc) {
            req->rc = -5;
            return kIOReturnSuccess;
        }
        int res = GeniPending;
        for (unsigned step = 0; step < 3 && res == GeniPending; ++step) {
            for (unsigned i = 0; i < 1250 && res == GeniPending; ++i) {
                uint32_t st = __atomic_exchange_n(&gIrqStatus[1], 0u, __ATOMIC_ACQUIRE);
                if (!self->irqMode) {
                    const uint32_t direct = rd(gSe[1].va, GENI_M_IRQ_STATUS);
                    if (direct & GENI_M_TX_WATERMARK) wr(gSe[1].va, GENI_TX_WATERMARK, 0);
                    if (direct) wr(gSe[1].va, GENI_M_IRQ_CLEAR, direct);
                    st |= direct;
                }
                if (st) res = geni_i2c_event(&aux, st);
                if (res == GeniPending) IODelay(20);
            }
            if (res == GeniPending) res = geni_i2c_timeout(&aux);
        }
        (void)__atomic_exchange_n(&gIrqStatus[1], 0u, __ATOMIC_ACQUIRE);
        if (res == GeniDone) {
            if (!req->isWrite) *req->val = aux.data;
            req->rc = 0;
        } else {
            req->rc = -5;
        }
        return kIOReturnSuccess;
    }
    static void applyAls(int32_t nits_16_16) {
        ShengBacklight *self = __atomic_load_n(&gBacklightInstance, __ATOMIC_ACQUIRE);
        if (!self || !self->published || !self->request || nits_16_16 <= 0) return;
        const uint32_t goal = levelForNits(nits_16_16);
        const uint64_t fadeMs = 300;
        native_backlight_request[0] = (int32_t)goal;
        native_backlight_request[1] = (int32_t)fadeMs;
        __atomic_store_n(&gRequest, 1ull << 63 | (uint64_t)goal << 16 | fadeMs, __ATOMIC_RELEASE);
        self->request->setTimeoutUS(1);
        self->publish(goal);
    }
    int hub2Xfer(uint8_t addr, uint8_t reg, uint8_t *val, bool isWrite) {
        if (!loop || !val) return -19;
        for (unsigned tries = 0; tries < 25; ++tries) {
            Hub2XferReq req = {addr, reg, val, isWrite, -19};
            loop->runAction(&ShengBacklight::hub2XferAction, this, &req);
            if (req.rc != -11) return req.rc;
            IOSleep(2);
        }
        return -11;
    }
};
#if __has_feature(ptrauth_calls)
// OSDefineMetaClassAndStructors(ShengBacklight, IOService) with getMetaClass answering the AppleARMBacklight metaclass after impersonate().
ShengBacklight::MetaClass ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::metaClass = &ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::superClass = &IOService::gMetaClass;
ShengBacklight::ShengBacklight(const OSMetaClass *meta) : IOService(meta) {}
ShengBacklight::~ShengBacklight() {}
const OSMetaClass *ShengBacklight::getMetaClass() const
{
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(ShengBacklight, IOService, )
OSDefineDefaultStructors(ShengBacklight, IOService)
#else
OSDefineMetaClassAndStructors(ShengBacklight, IOService)
#endif

extern "C" void sheng_backlight_set_als(int32_t nits_16_16) {
    ShengBacklight::applyAls(nits_16_16);
}

extern "C" uint64_t sheng_als_now_ms(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / NSEC_PER_MSEC;
}

extern "C" int sheng_i2c_hub2_xfer(uint8_t addr, uint8_t reg, uint8_t *val, int is_write) {
    ShengBacklight *self = __atomic_load_n(&gBacklightInstance, __ATOMIC_ACQUIRE);
    if (!self || !val || addr == kAddress) return -19;
    return self->hub2Xfer(addr, reg, val, is_write != 0);
}

// Re-applies the stored level on the backlight work loop when ShengPowerPolicy changes power mode (e.g. Low Power Mode).
extern "C" void sheng_backlight_policy_refresh(void) {
    scheduleLidTimer();
}

extern "C" void sheng_backlight_reconcile_wake(uint32_t wake_gen) {
    BacklightStateGuard guard;
    if (isSystemSleeping()) {
        __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
        __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gArmedWakeGen, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gSystemAsleep, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&gWaitingForFrame, 1u, __ATOMIC_RELEASE);
        notifyAlsDisplayLocked(0);
        return;
    }
    // PM wake is complete: clear gSystemAsleep while keeping gWaitingForFrame dark until confirmed frame.
    const bool wasAsleep = __atomic_exchange_n(&gSystemAsleep, 0u, __ATOMIC_ACQ_REL) != 0u;
    if (wasAsleep) __atomic_store_n(&gWaitingForFrame, 1u, __ATOMIC_RELEASE);
    const bool lidClosed = __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) != 0u;
    const bool displayOn = __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) != 0u;
    const bool dark = __atomic_load_n(&gWaitingForFrame, __ATOMIC_ACQUIRE) != 0u ||
                      __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u;
    if (lidClosed || !displayOn) {
        __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
        __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gArmedWakeGen, wake_gen, __ATOMIC_RELEASE);
        notifyAlsDisplayLocked(0);
        scheduleLidTimerLocked();
        return;
    }
    if (!dark) return;
    if (__atomic_load_n(&gWaking, __ATOMIC_ACQUIRE) && __atomic_load_n(&gArmedWakeGen, __ATOMIC_ACQUIRE) == wake_gen) {
        return;
    }
    armWakeForGenLocked(wake_gen);
}

// The keyboard cover's lid (KeyboardProbe.cpp publishLid, macOS): closed, the panel goes dark; open, it shows the level asked for again.
// Called from the keyboard thread; the work loop applies it (a timer carries it, as setProperties does a brightness), so this never waits.
extern "C" void sheng_backlight_lid(bool closed) {
    bool waits = false;
    {
        BacklightStateGuard guard;
        __atomic_store_n(&gLidClosed, closed ? 1u : 0u, __ATOMIC_RELEASE);
        if (closed) {
            __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
            __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
        } else {
            const uint32_t liveGen = currentWakeGen();
            if (backlightEligibleDarkLocked() &&
                (!__atomic_load_n(&gWaking, __ATOMIC_ACQUIRE) ||
                 __atomic_load_n(&gArmedWakeGen, __ATOMIC_ACQUIRE) != liveGen)) {
                armWakeForGenLocked(liveGen);
            }
        }
        const bool sysSleeping = isSystemSleeping();
        const bool sysAsleep = __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u;
        const bool waiting = __atomic_load_n(&gWaitingForFrame, __ATOMIC_ACQUIRE) != 0u;
        const bool displayOff = __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u;
        const bool displayOn = __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) != 0u;
        waits = sysSleeping || sysAsleep || waiting || displayOff || !displayOn;
        const int alsActive = (!closed && !waits) ? 1 : 0;
        notifyAlsDisplayLocked(alsActive);
        scheduleLidTimerLocked();
    }
    if (closed) {
        IOLog("sheng backlight: lid closed, panel dark\n");
    } else {
        IOLog("sheng backlight: lid open, panel %s\n",
              waits ? "dark until the display shows frames" : "back to its level");
    }
}

// The display as its swaps tell (LegacyDisplayProbe.cpp, LidClamshell.h lid_display_from_swap): off at the compositor's blank frame,
// the panel goes dark; on at the next frame with a surface, it stays dark until the display shows frames again, as after a wake (until
// then it shows the boot framebuffer the display blanked). Called from the swap validation of the compositor's thread for every frame
// with a surface, so the case of a display already on returns at once; the timers carry a change to the work loop, so this never waits.
extern "C" void sheng_backlight_display(bool on) {
    if (!on) {
        bool firstOff = false;
        {
            BacklightStateGuard guard;
            __atomic_store_n(&gDisplayOn, 0u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&gArmSeq, 1ull, __ATOMIC_ACQ_REL);
            __atomic_store_n(&gArmedWakeGen, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gWaitingForFrame, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&gWaking, 0u, __ATOMIC_RELEASE);
            firstOff = (__atomic_exchange_n(&gDisplayOff, 1u, __ATOMIC_ACQ_REL) == 0u);
            if (firstOff) {
                notifyAlsDisplayLocked(0);
                scheduleLidTimerLocked();
            }
        }
        if (!firstOff) return;
        IOLog("sheng backlight: display off, panel dark\n");
        return;
    }
    // Fast-path when already on and not waiting/dark with no timer needed.
    if (__builtin_expect(
            __atomic_load_n(&gDisplayOn, __ATOMIC_ACQUIRE) != 0u &&
            __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&gWaitingForFrame, __ATOMIC_ACQUIRE) == 0u, 1)) {
        return;
    }
    bool armedNow = false;
    {
        BacklightStateGuard guard;
        __atomic_store_n(&gDisplayOn, 1u, __ATOMIC_RELEASE);
        if (backlightEligibleDarkLocked()) {
            const uint32_t liveGen = currentWakeGen();
            if (!__atomic_load_n(&gWaking, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&gArmedWakeGen, __ATOMIC_ACQUIRE) != liveGen) {
                armWakeForGenLocked(liveGen);
                armedNow = true;
            }
        }
    }
    if (armedNow) IOLog("sheng backlight: display on, panel waits for its frames\n");
}

// Called by BacklightProbe.cpp once this file's classes are registered (its static initializer runs between preModLoad and postModLoad).
// The service starts with the engines' level reads in flight and publishes itself when they are answered.
extern "C" void sheng_backlight_start(void) {
    if (!mapWindow(gGcc, kGcc, 0x60000) || !mapWindow(gSe[0], kSeA, 0x4000) || !mapWindow(gSe[1], kSeB, 0x4000)) {fail(1, -12); return;}
    native_backlight_stats[0] = 1;
    wr(gGcc.va, kGccVote, rd(gGcc.va, kGccVote) | kVoteBits);
    for (uint32_t halt : kHalt) {
        // The AHB branches run under hardware clock gating (HW_CTL, bit 1 of the branch register): their CLK_OFF bit says off while the
        // bus is idle, so, as clk-branch.c does in that mode, they are not waited for (int-231 failed here on wrap 1 s_ahb, 0x23280).
        if (rd(gGcc.va, halt) & (1u << 1)) continue;
        unsigned us = 0;
        while ((rd(gGcc.va, halt) & (1u << 31)) && us < 200) {IODelay(1); ++us;}
        if (us == 200) {fail(2, (int)halt); return;}
    }
    const bool usable[2] = {true, true};
    ShengBacklight *backlight = OSTypeAlloc(ShengBacklight);
    if (!backlight || !backlight->init() || !backlight->attach(IOService::getPlatform()) || !backlight->startBacklight(usable)) {
        if (backlight) backlight->release();
        fail(3, -19); return;
    }
    backlight->release();
}
