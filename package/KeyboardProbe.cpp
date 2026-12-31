// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sheng keyboard cover (boot argument keyboard=1): keyboard and touchpad behind the Nanosic WN8030 controller (Wn8030.h) on
// I2C9 (QUP2 SE1, 0x884000, client 0x4c). The devicetree facts: interrupt GPIO 62 (rising edge), reset GPIO 58 and sleep GPIO 57 (both
// active low), status GPIO 56, I2C on GPIO 60/61 (qup2_se1, no pull), supplies vreg_l12b_1p8 (vddio) and vreg_l13b_3p3 (dvdd), the lid
// and tablet-mode hall sensors on GPIO 171 and 172 (active low, pull-up). One kernel thread brings it up in order:
//   1  pins: reset and sleep held low, I2C function, inputs
//   2  supplies through active TCS 2 of the apps RSC (shared with the microphone and USB rails, under AppsSmmuLock)
//   3  QUP2 clocks (core, AHB, SE1) and the GENI I2C engine from the 19.2 MHz DFS level (keyboard-khz, default 1000: a frame read
//      must not hold the bus long, or the controller merges touch frames)
//   4  the engine interrupt (SPI 583) and the TLMM summary interrupt (SPI 208, shared) for GPIO 62, 171 and 172
//   5  controller power-on: reset released, 20 ms, sleep released; boot ROM id 0xc8 in state 0
//   6  the RAM image (the pinned MCU_Upgrade.bin): header, 99 data blocks, verify, boot
//   7  serving: one 68-byte frame read per controller interrupt
// While serving, an attach message creates the HID device (KeyboardCover.cpp) and a detach message terminates it. A cover whose link
// to the controller drops and returns without a detach message keeps its HID device and is sent its state again (KeyboardLink.h): its
// own controller is powered through the pogo pins and may have restarted. Input passes while the
// cover is neither closed over the screen (lid) nor folded behind the tablet (tablet mode); otherwise keys and fingers are released, the
// touchpad and LEDs are turned off and the device reports Keyboard Power 0, so the system shows the on-screen keyboard. The cover's
// controller is told to stay awake every 12 s while attached. Every transfer is driven by the engine interrupt; the thread sleeps
// between events. The cover's authentication requests are answered (Wn8030.h): this thread writes the 0x31 and 0x32 commands, asks
// the devauth service (ShengDevauthProbe.cpp, macOS builds) for the token without waiting and writes 0x33 once the devauth thread
// has handed it over. With keyboard-auth=0 or no service ready, the requests are counted and left unanswered. The log never shows
// the cover's uid, its challenge or a token.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/c++/OSMetaClass.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <string.h>
#include "AppsSmmuLock.h"
#include "KeyboardService.h"
#include "ShengPowerPolicy.h"
extern "C" {
#include "GeniI2c.h"
#include "Wn8030.h"
#include "QcomRpmh.h"
#include "TouchBoard.h"
#include "KeyboardTrace.h"
#include "KeyboardLink.h"
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#include "LidClamshell.h"
#endif
}

extern kmod_info_t g_kernel_kmod_info;
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" void sheng_keyboard_cover_static_init(void) __asm__("__GLOBAL__sub_I_KeyboardCover.cpp");
extern "C" IOService *sheng_keyboard_cover_allocate(void);
extern "C" void sheng_keyboard_cover_input(IOService *, const uint8_t *, uint32_t);
extern "C" void sheng_keyboard_cover_enable(IOService *, bool);
extern "C" void sheng_keyboard_cover_tick(IOService *);
extern "C" void sheng_keyboard_cover_output_sink(void (*)(void *, uint8_t), void *);
extern "C" void sheng_battery_keyboard_attached(int) __attribute__((weak_import));
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" int armcpu_spi_share(uint32_t, void (*)(void *), void *) __attribute__((weak_import));
extern "C" bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t) __attribute__((weak_import));
// ShengDevauthProbe.cpp, in macOS builds only: the token service. submit takes one request without waiting; done runs on its thread.
extern "C" bool sheng_devauth_ready(void) __attribute__((weak_import));
extern "C" bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],
                                     void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx)
    __attribute__((weak_import));
extern "C" volatile uint32_t native_devauth_stats[20] __attribute__((weak_import));   // [1]: the service's last failed step
// The controller's RAM image, generated at build time from .cache/firmware/nanosic/MCU_Upgrade.bin.
extern "C" const uint8_t native_keyboard_firmware[];
extern "C" const uint32_t native_keyboard_firmware_size;

// [0] stage (see the list above; negative: the step that failed), [1] the failure's detail, [2] engine: protocol << 24 | clock config,
// [3] boot ROM id | state << 8 | state after the header << 16 | state after verify << 24, [4] ms to load the image, [5] controller
// interrupts, [6] frames read, [7] keyboard | consumer << 8 | touchpad << 16 reports passed (low 8 bits each), [8] attached (bit 0) |
// its link interrupted (bit 1) | attaches << 8 | HID devices that failed to start << 24, [9] lid closed | tablet mode << 1 | hall interrupts << 8, [10] input enabled,
// [11] I2C failures, [12] engine interrupts, [13] last I2C error | its M_IRQ status << 8, [14] commands sent, [15] authentication
// frames (0x24 requests, 0x31 and 0x32 answers) | other frames << 16, [16] touching palms sent as lifted
extern "C" {volatile int32_t native_keyboard_stats[17];}
// 1 while the lid hall sensor sees the cover closed over the screen; the macOS touchscreen drops its reports then (TouchLid.h). Written
// only once the thread serves the cover (stage 7), so a cover that never comes up leaves it 0 and the touchscreen as it was.
extern "C" {volatile uint32_t native_keyboard_lid_closed;}
// The cover's last accelerometer sample (x, y, z in 1/256 g, tablet axes) and the number of samples.
extern "C" {volatile int32_t native_keyboard_accel[4];}
// The range of the controller's own touchpad coordinates over every touching contact: X min, X max, Y min, Y max (-1 before the first).
extern "C" {volatile int32_t native_keyboard_touch_range[4] = {-1, -1, -1, -1};}
// The cover's authentication (struct wn8030_auth): [0] requests (0x24), [1] requests left unanswered (keyboard-auth=0 or no token
// service ready), [2] rounds started, [3] tokens sent, [4] rounds timed out, [5] stale tokens (for a round that had ended), then the
// gen of the last authentication and its ms from the request to the token sent.
extern "C" {volatile uint32_t native_keyboard_auth[8];}
extern "C" {volatile uint64_t native_keyboard_last_input_abs;}
extern "C" {volatile uint32_t sheng_screen_blanked;}
extern "C" {
extern volatile uint32_t sheng_audio_mic_active __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
}

namespace {
// The log lines below pass their formats as literals: XNU keeps a kernel message in the unified log only when its format lies in
// __TEXT (libkern/os/log.c resolve_dso), and a format placed in __DATA_CONST reached the message buffer alone, so `log show` had no
// line of this driver (scripts/check-log-formats.py).

constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSe = 0x00884000ULL;
extern "C" int qcom_pmgr_vrm_vote(const char *name, uint32_t client_id, uint32_t mv, uint8_t mode, int enable, int allow_sleep_drop) __attribute__((weak_import));
// gcc-sm8550.c: QUP2 branch votes in 0x52010 (bit 0 wrap2 core, 1 S AHB, 2 M AHB, 3 core 2x, 5 SE1), their halt registers, the SE1 RCG.
constexpr uint32_t kVote = 0x52010, kVoteBits = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5);
constexpr uint32_t kHalts[] = {0x233d4, 0x233d0, 0x233cc, 0x23004, 0x1e13c};
constexpr uint32_t kRcg = 0x1e148;
constexpr uint32_t kSeIntid = 32 + 583, kTlmmIntid = 32 + 208;
constexpr unsigned kStatusPin = 56, kSleepPin = 57, kResetPin = 58, kSdaPin = 60, kSclPin = 61, kIrqPin = 62, kLidPin = 171, kTabletPin = 172;
constexpr uint32_t kDebounceMs = 15, kHallPollMs = 1000;
// TLMM per pin (pinctrl-sm8550.c): CTL bits 1:0 pull (1 down, 3 up), 5:2 function, 8:6 drive, 9 output enable; IO bit 0 in, bit 1 out;
// INTR_CFG bit 0 enable, 1 polarity, 3:2 detection (1 rising, 3 both), 4 raw status, 7:5 target (3 the application processor);
// INTR_STATUS bit 0, acknowledged with 0.
constexpr uint32_t kCtl = 0x0, kIo = 0x4, kIntrCfg = 0x8, kIntrStatus = 0xc;

struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};
bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
uint64_t deadlineMs(uint32_t ms) {uint64_t d; clock_interval_to_deadline(ms, kMillisecondScale, &d); return d;}
void stage(int step) {native_keyboard_stats[0] = step;}
bool fail(int step, int32_t detail) {native_keyboard_stats[1] = detail; native_keyboard_stats[0] = -step; return false;}
void bump(unsigned index, int32_t by = 1) {native_keyboard_stats[index] = native_keyboard_stats[index] + by;}
// Zeroes through a volatile pointer, so the compiler keeps it (copies of the cover's uid, its challenge and a token).
void wipe(void *p, size_t n) {
    volatile uint8_t *v = static_cast<volatile uint8_t *>(p);
    while (n--) *v++ = 0;
}

struct Keyboard {
    Region gccLow, gcc1e, gcc23, gccVote, se;
    Region pin[8];
    GeniI2c bus;
    IOSimpleLock *busLock;
    uint32_t khz;
    uint8_t backlight;
    // Interrupt state: written by the handlers, read by the thread.
    volatile int busResult;
    volatile uint32_t mcuIrqs, hallIrqs;
    volatile uint32_t capsWanted, capsRequests;
    volatile uint32_t backlightWanted, backlightRequests;
    volatile uint32_t micLedRequests, blankRequests;
    volatile uint32_t sleepSeq, sleepAcked;
    // Thread state.
    bool quiesced;
    uint32_t hallSeen, capsSeen, backlightSeen, micLedSeen, blankSeen;
    kb_link link;                 // whether the cover is on and whether its link is up (KeyboardLink.h)
    bool inputEnabled, lid, tablet, caps, hallPending;
    bool backlightIdleOff, lastBlanked, detachPending;
    uint8_t cyclePhase;           // 0 normal, 1 fallback VBUS off (350 ms), 2 fallback VBUS on (450 ms)
    uint32_t authSinceEpoch, coverCycles;
    uint64_t hallDue, hallPoll;   // milliseconds
    uint64_t lastInputMs, lastTypingKeyMs, lastUserActivityMs, detachDueMs, cycleDueMs;
    KeyboardService service;
    IOService *hid;
    bool classRegistered;
    uint8_t frame[WN8030_FRAME_BYTES];
    uint8_t command[1 + WN8030_DATA_COMMAND_BYTES];
    kb_trace trace;               // the last frames, for the attach and detach log lines (KeyboardTrace.h)
    uint32_t reloads;             // controller reloads started by the service
    // Authentication: the round (this thread's only), keyboard-auth, when the round's request came, the last authentication.
    wn8030_auth auth;
    bool authEnabled;
    uint32_t authStart, authGen, authMs;
    // The token mailbox, written by the devauth thread (tokenDone) and read by this one (takeToken).
    volatile uint32_t tokenGen;
    volatile int tokenStatus;
    uint8_t tokenBytes[WN8030_AUTH_BYTES];
    volatile uint32_t tokenSeq;
    uint32_t tokenSeen;
};
Keyboard *gKb;
volatile uint32_t gWake;      // the thread's event
volatile uint32_t gBusWake;   // a transfer ended

enum PinIndex {PinStatus, PinSleep, PinReset, PinSda, PinScl, PinIrq, PinLid, PinTablet};
constexpr unsigned kPins[] = {kStatusPin, kSleepPin, kResetPin, kSdaPin, kSclPin, kIrqPin, kLidPin, kTabletPin};
constexpr PinIndex kInterruptPins[] = {PinIrq, PinLid, PinTablet}, kHallPins[] = {PinLid, PinTablet}, kBusPins[] = {PinSda, PinScl};
uintptr_t pin(PinIndex i) {return gKb->pin[i].va;}
void setOutput(PinIndex i, bool high) {wr32(pin(i), kIo, high ? 2u : 0u);}
bool level(PinIndex i) {return rd32(pin(i), kIo) & 1u;}

// The engine interrupt: the transfer core moves FIFO words and reports the end; the thread is woken only then.
void busIrq(void *) {
    Keyboard *kb = gKb;
    IOSimpleLockLock(kb->busLock);
    const int result = geni_i2c_poll(&kb->bus);
    if (result != GeniPending) __atomic_store_n(&kb->busResult, result, __ATOMIC_RELEASE);
    IOSimpleLockUnlock(kb->busLock);
    bump(12);
    if (result != GeniPending) thread_wakeup((event_t)&gBusWake);
}

// The shared TLMM summary interrupt: this driver's pins only.
void tlmmIrq(void *) {
    Keyboard *kb = gKb;
    bool wake = false;
    if (rd32(pin(PinIrq), kIntrStatus) & 1u) {
        wr32(pin(PinIrq), kIntrStatus, 0);
        __atomic_fetch_add(&kb->mcuIrqs, 1, __ATOMIC_RELEASE);
        wake = true;
    }
    for (PinIndex i : kHallPins) {
        if (!(rd32(pin(i), kIntrStatus) & 1u)) continue;
        wr32(pin(i), kIntrStatus, 0);
        __atomic_fetch_add(&kb->hallIrqs, 1, __ATOMIC_RELEASE);
        wake = true;
    }
    if (wake) thread_wakeup((event_t)&gWake);
}

// One transfer: started under the lock the interrupt handler takes, then the thread sleeps until the handler reports its end or the
// deadline of the current step passes (then the core cancels, then aborts).
template <typename Start> int transfer(Start start, uint32_t bytes) {
    Keyboard *kb = gKb;
    const uint32_t ms = 10 + bytes * 9 * 2 / kb->khz;
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(kb->busLock);
    kb->busResult = GeniPending;
    const int started = start(&kb->bus);
    IOSimpleLockUnlockEnableInterrupt(kb->busLock, state);
    if (started) {bump(11); return GeniFailed;}
    int result = GeniPending;
    for (unsigned step = 0; step < 4 && result == GeniPending; ++step) {
        const uint64_t deadline = deadlineMs(ms);
        wait_result_t waited = THREAD_AWAKENED;
        while ((result = __atomic_load_n(&kb->busResult, __ATOMIC_ACQUIRE)) == GeniPending && waited != THREAD_TIMED_OUT) {
            assert_wait_deadline((event_t)&gBusWake, THREAD_UNINT, deadline);
            if ((result = __atomic_load_n(&kb->busResult, __ATOMIC_ACQUIRE)) != GeniPending) {clear_wait(current_thread(), THREAD_AWAKENED); break;}
            waited = thread_block(THREAD_CONTINUE_NULL);
        }
        if (result != GeniPending) break;
        // This step's deadline passed: cancel, then abort, then give up (geni_i2c_timeout).
        state = IOSimpleLockLockDisableInterrupt(kb->busLock);
        result = __atomic_load_n(&kb->busResult, __ATOMIC_ACQUIRE);
        if (result == GeniPending) result = geni_i2c_timeout(&kb->bus);
        IOSimpleLockUnlockEnableInterrupt(kb->busLock, state);
    }
    if (result != GeniDone) {
        bump(11);
        native_keyboard_stats[13] = (int32_t)(kb->bus.error | (kb->bus.error_status << 8));
        IOInterruptState rstate = IOSimpleLockLockDisableInterrupt(kb->busLock);
        geni_i2c_recover(&kb->bus, [](unsigned us) {IODelay(us);});
        IOSimpleLockUnlockEnableInterrupt(kb->busLock, rstate);
    }
    return result == GeniPending ? GeniFailed : result;
}

bool romWrite(uint8_t value) {
    return transfer([value](GeniI2c *g) {return geni_i2c_start_write(g, WN8030_REG_WRITE, value);}, 2) == GeniDone;
}
int romRead() {
    if (transfer([](GeniI2c *g) {return geni_i2c_start_read(g, WN8030_REG_WRITE);}, 2) != GeniDone) return -1;
    return gKb->bus.data;
}
int romState() {return romWrite(WN8030_ROM_STATE) ? romRead() : -1;}
bool writeBuffer(const uint8_t *bytes, uint32_t length) {
    return transfer([bytes, length](GeniI2c *g) {return geni_i2c_start_write_buffer(g, bytes, length);}, length) == GeniDone;
}
bool readFrame() {
    static const uint8_t reg = WN8030_REG_READ;
    uint8_t *frame = gKb->frame;
    return transfer([frame](GeniI2c *g) {return geni_i2c_start_read_buffer(g, &reg, 1, frame, WN8030_FRAME_BYTES);},
                    1 + WN8030_FRAME_BYTES) == GeniDone;
}
bool control(uint8_t command, uint8_t value) {
    uint8_t out[1 + WN8030_COMMAND_BYTES];
    const uint32_t n = wn8030_control(out, command, &value, 1);
    const bool ok = n && writeBuffer(out, n);
    if (ok) bump(14);
    return ok;
}

bool setupPins() {
    for (unsigned i = 0; i < sizeof kPins / sizeof *kPins; ++i)
        if (!mapRegion(kTlmm + tb_tlmm_ctl(kPins[i]), 0x1000, gKb->pin[i])) return fail(1, (int32_t)kPins[i]);
    // Every pin interrupt off until it is armed.
    for (PinIndex i : kInterruptPins) wr32(pin(i), kIntrCfg, rd32(pin(i), kIntrCfg) & ~1u);
    setOutput(PinReset, false); wr32(pin(PinReset), kCtl, 1u << 9);           // output low, no pull, 2 mA
    setOutput(PinSleep, false); wr32(pin(PinSleep), kCtl, 1u << 9 | 1u);      // output low, pull-down
    wr32(pin(PinStatus), kCtl, 0);                                            // input, no pull
    wr32(pin(PinIrq), kCtl, 0);                                               // input, no pull (mainline DTS)
    for (PinIndex i : kBusPins) wr32(pin(i), kCtl, 1u << 2);          // qup2_se1, no pull, 2 mA
    for (PinIndex i : kHallPins) wr32(pin(i), kCtl, 3u);            // input, pull-up
    return true;
}

// The two supplies: one request per register of a rail (mode 7 HPM, voltage in mV, enable), as the RPMh regulator driver sends them.
bool setupRails() {
    if (!qcom_pmgr_vrm_vote) return fail(2, -12);
    const struct {const char *name; uint32_t millivolts;} rails[] = {{"ldob12", 1800}, {"ldob13", 3296}};
    for (unsigned i = 0; i < 2; ++i) {
        if (qcom_pmgr_vrm_vote(rails[i].name, 5u /* SHENG_PMGR_CLIENT_KEYBOARD */, rails[i].millivolts, 7u, 1, 1) != 0) {
            return fail(2, 0x100 + (int32_t)i);
        }
    }
    return true;
}

bool setupClocks() {
    Keyboard *kb = gKb;
    if (!mapRegion(kGcc, 0x1000, kb->gccLow) || !mapRegion(kGcc + 0x1e000, 0x1000, kb->gcc1e) ||
        !mapRegion(kGcc + 0x23000, 0x1000, kb->gcc23) || !mapRegion(kGcc + 0x52000, 0x1000, kb->gccVote)) return fail(3, -12);
    wr32(kb->gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(kb->gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(kb->gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    volatile uint32_t *vote = reinterpret_cast<volatile uint32_t *>(kb->gccVote.va + (kVote & 0xfff));
    if (sm8550_gcc_update32) {
        if (!sm8550_gcc_update32(vote, 0, kVoteBits)) return fail(3, -5);
    } else wr32(kb->gccVote.va, kVote & 0xfff, rd32(kb->gccVote.va, kVote & 0xfff) | kVoteBits);
    for (unsigned i = 0; i < 2000; ++i) {
        bool running = true;
        for (uint32_t reg : kHalts) {
            const uint32_t v = rd32((reg >> 12) == 0x1e ? kb->gcc1e.va : kb->gcc23.va, reg & 0xfff);
            if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) running = false;
        }
        if (running) return true;
        IODelay(10);
    }
    return fail(3, -60);   // never touch an engine without running clocks
}

// The engine at the chosen speed from 19.2 MHz (i2c-qcom-geni.c: 100 kHz divider 7, high 10, low 12, cycle 26; 400 kHz 2, 5, 11, 22;
// 1 MHz 1, 2, 8, 18). Without a 19.2 MHz DFS level the boot loader's configuration is kept when it has one.
bool setupBus() {
    Keyboard *kb = gKb;
    if (!mapRegion(kSe, TB_SE_SIZE, kb->se)) return fail(3, -12);
    const uintptr_t se = kb->se.va, rcg = kb->gcc1e.va + (kRcg & 0xfff);
    unsigned level = 0xff;
    for (unsigned l = 0; l < TB_DFS_LEVELS && level == 0xff; ++l)
        if (tb_dfs_level_hz(rd32(rcg, TB_RCG_PERF_CFG(l)), rd32(rcg, TB_RCG_PERF_M(l)), rd32(rcg, TB_RCG_PERF_N(l))) == 19200000ULL) level = l;
    const uint32_t proto = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_keyboard_stats[2] = (int32_t)(proto << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (proto != GENI_PROTO_I2C) return fail(3, (int32_t)(0x200 | proto));
    if (level != 0xff) {
        const uint32_t divider = kb->khz == 1000 ? 1 : kb->khz == 400 ? 2 : 7;
        const uint32_t counters = kb->khz == 1000 ? (2u << 20 | 8u << 10 | 18u) : kb->khz == 400 ? (5u << 20 | 12u << 10 | 24u)
                                                                                                 : (10u << 20 | 12u << 10 | 26u);
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);             // clock gating controls on
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);            // DMA clock gating controls on
        wr32(se, 0x24, 0x7fu);                              // default output control
        wr32(se, 0x20, 1u);                                 // force default
        wr32(se, 0xe18, 0);                                 // no GSI events
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, divider << 4 | 1u);
        wr32(se, GENI_SCL_COUNTERS, counters);
    } else if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) return fail(3, 0x300);
    // Abort any stale transfer left active on the GENI I2C engine across a warm reboot.
    wr32(se, GENI_M_IRQ_EN, 0);
    wr32(se, GENI_TX_WATERMARK, 0);
    if (rd32(se, 0x40) & 1u) {
        wr32(se, GENI_M_CMD_CTRL, GENI_CMD_CTRL_ABORT);
        for (unsigned i = 0; i < 20 && (rd32(se, 0x40) & 1u); ++i) IOSleep(1);
    }
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&kb->bus, &io, WN8030_ADDRESS, &config)) return fail(3, (int32_t)config);
    native_keyboard_stats[2] = (int32_t)config;
    return true;
}

// The engine interrupt is exclusive; the pin interrupts share the TLMM summary line with touch and Bluetooth. The probe can run
// before the interrupt controller driver started, so its readiness is waited for (as the buttons driver does), up to a minute.
bool setupInterrupts() {
    if (!armcpu_spi_attach || !armcpu_spi_share) return fail(4, -78);
    int rc = 0;
    for (unsigned tries = 0;; ++tries) {
        rc = armcpu_spi_attach(kSeIntid, false, busIrq, nullptr, nullptr, nullptr);
        if (rc != kIOReturnNotReady || tries == 240) break;
        IOSleep(250);
    }
    if (rc) return fail(4, rc);
    for (PinIndex i : kInterruptPins) {
        uint32_t cfg = rd32(pin(i), kIntrCfg) & ~((7u << 5) | (3u << 2) | (1u << 1) | 1u);
        cfg |= (3u << 5) | ((i == PinIrq ? 1u : 3u) << 2) | (1u << 1) | (1u << 4);   // AP, rising (controller) or both edges (hall)
        wr32(pin(i), kIntrCfg, cfg);
        wr32(pin(i), kIntrStatus, 0);
    }
    rc = armcpu_spi_share(kTlmmIntid, tlmmIrq, nullptr);
    if (rc) return fail(4, 0x1000 | rc);
    for (PinIndex i : kInterruptPins) wr32(pin(i), kIntrCfg, rd32(pin(i), kIntrCfg) | 1u);
    return true;
}

bool powerOn(uint32_t resetMs = 10) {
    setOutput(PinSleep, false);
    setOutput(PinReset, false);
    IOSleep(resetMs);                  // supplies settle with the controller in reset
    setOutput(PinReset, true);
    IOSleep(20);                       // the boot ROM starts
    setOutput(PinSleep, true);
    IOSleep(5);
    if (!romWrite(WN8030_ROM_ID)) return fail(5, 1);
    const int id = romRead();
    const int state = romState();
    native_keyboard_stats[3] = (id & 0xff) | (state & 0xff) << 8;
    if (id != (int)WN8030_BOOT_ID) return fail(5, id);
    if (state != Wn8030RomIdle) return fail(5, 0x100 | state);
    return true;
}

bool loadImage() {
    Keyboard *kb = gKb;
    const uint64_t start = nowMs();
    uint32_t code = 0;
    const int checked = wn8030_image_check(native_keyboard_firmware, native_keyboard_firmware_size, &code);
    if (checked) return fail(6, checked);
    uint32_t n = wn8030_header_command(kb->command, native_keyboard_firmware, code);
    if (!writeBuffer(kb->command, n)) return fail(6, -10);
    const int header = romState();
    native_keyboard_stats[3] |= (header & 0xff) << 16;
    if (header != Wn8030RomHeader) return fail(6, 0x100 | (header & 0xff));
    for (uint32_t offset = 0, next = 0; offset < code; offset = next) {
        n = wn8030_data_command(kb->command, native_keyboard_firmware, code, offset, &next);
        if (!n || !writeBuffer(kb->command, n)) return fail(6, (int32_t)(0x10000 | offset));
    }
    if (!romWrite(WN8030_ROM_VERIFY)) return fail(6, -11);
    IOSleep(10);
    const int verified = romState();
    native_keyboard_stats[3] |= (verified & 0xff) << 24;
    if (verified != Wn8030RomVerified) return fail(6, 0x200 | (verified & 0xff));
    // Edges of the interrupt line before the firmware runs are not frames.
    kb->service.seen = __atomic_load_n(&kb->mcuIrqs, __ATOMIC_ACQUIRE);
    if (!romWrite(WN8030_ROM_BOOT)) return fail(6, -12);
    IOSleep(50);
    native_keyboard_stats[4] = (int32_t)(nowMs() - start);
    return true;
}

// The HID class registers once, after its family: its superclass is IOHIDFamily's IOHIDDevice.
bool registerClass() {
    Keyboard *kb = gKb;
    if (kb->classRegistered) return true;
    if (OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily")) return false;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    sheng_keyboard_cover_static_init();
    if (OSMetaClass::postModLoad(handle)) return false;
    kb->classRegistered = true;
    return true;
}

void ledRequest(void *, uint8_t caps) {
    Keyboard *kb = gKb;
    __atomic_store_n(&kb->capsWanted, caps ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&kb->capsRequests, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWake);
}

IOService *createHid() {
    if (!registerClass()) return nullptr;
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    IOService *device = resource ? sheng_keyboard_cover_allocate() : nullptr;
    bool started = false, attached = false;
    if (device && device->init()) {
        attached = device->attach(resource);
        started = attached && device->start(resource);
    }
    if (!started && device) {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
    }
    OSSafeReleaseNULL(resource);
    OSSafeReleaseNULL(match);
    return device;
}

void releaseInputs() {
    uint8_t keyboard[WN8030_KEYBOARD_REPORT], consumer[WN8030_CONSUMER_REPORT], touchpad[WN8030_TOUCHPAD_REPORT];
    wn8030_release_reports(keyboard, consumer, touchpad);
    IOService *hid = gKb->hid;
    if (!hid) return;
    sheng_keyboard_cover_input(hid, keyboard, sizeof keyboard);
    sheng_keyboard_cover_input(hid, consumer, sizeof consumer);
    sheng_keyboard_cover_input(hid, touchpad, sizeof touchpad);
}

bool screenExplicitlyBlanked() {
    return __atomic_load_n(&sheng_screen_blanked, __ATOMIC_ACQUIRE) != 0;
}

bool displayBlanked() {
    const bool panelOff = &native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0;
    const bool sleeping = &sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0;
    return panelOff || screenExplicitlyBlanked() || sleeping;
}

void tickleUserActivity(uint64_t now) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    Keyboard *kb = gKb;
    if (kb->lid || kb->tablet) return;
    if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0) return;
    if (!wn8030_rate_limit_elapsed(kb->lastUserActivityMs, now, WN8030_USER_ACTIVITY_MIN_MS)) return;
    if (IOPMrootDomain *root = IOService::getPMRootDomain()) {
        kb->lastUserActivityMs = now ? now : 1;
        root->requestUserActive(kb->hid ? kb->hid : static_cast<IOService *>(root), "sheng keyboard");
    }
#else
    (void)now;
#endif
}

// The controller's side of the input state: touchpad reports, indicator LEDs and the backlight.
bool applyInputState() {
    Keyboard *kb = gKb;
    if (!kb->link.attached || kb->cyclePhase != 0) return true;
    const bool on = kb->inputEnabled;
    const bool blank = displayBlanked();
    const bool sleeping = &sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0;
    const uint32_t mic = &sheng_audio_mic_active ? __atomic_load_n(&sheng_audio_mic_active, __ATOMIC_ACQUIRE) : 0u;
    if (!control(WN8030_CMD_TOUCHPAD, on ? 1 : 0)) return false;
    if (!control(WN8030_CMD_INDICATOR, (on && !blank && !sleeping && kb->caps) ? WN8030_LED_CAPS_ON : WN8030_LED_CAPS_OFF)) return false;
    if (!control(WN8030_CMD_INDICATOR, wn8030_effective_mic_led(on, blank, sleeping, mic))) return false;
    return control(WN8030_CMD_BACKLIGHT, wn8030_effective_backlight(kb->backlight, on, blank, sleeping, kb->backlightIdleOff));
}

// Every authentication round ends with one log line: authenticated, failed (authFailed), or one of these when it ends without a
// token sent: it timed out (5 s, Wn8030.h), a new request superseded it, or the cover went away. Only a round in progress counts; a
// token that still comes for it is dropped as stale, with a line of its own.
bool roundOpen(uint8_t roundStage) {
    return roundStage == Wn8030AuthSentInit || roundStage == Wn8030AuthSentChallenge || roundStage == Wn8030AuthWaitingToken;
}
void endRound(const char *why) {
    Keyboard *kb = gKb;
    const uint32_t gen = kb->auth.gen;
    const uint8_t roundStage = kb->auth.stage;
    wn8030_auth_reset(&kb->auth);
    if (roundOpen(roundStage))
        IOLog("sheng keyboard: cover authentication round ended by the %s (gen %u, stage %u)\n", why, gen, roundStage);
}

void attachCover() {
    Keyboard *kb = gKb;
    const uint64_t now = nowMs();
    kb->detachPending = false;
    kb->cyclePhase = 0;
    kb->authSinceEpoch = 0;
    kb->backlightIdleOff = false;
    kb->lastInputMs = now;
    kb->caps = false;                 // the controller keeps the Caps Lock LED between attaches; the system starts with it off
    kb->service.statePending = true;
    if (!kb->hid) kb->hid = createHid();
    if (kb->hid) sheng_keyboard_cover_enable(kb->hid, kb->inputEnabled);
    else bump(8, 1 << 24);
    kb->service.keepalive = now;
    if (sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(1);
    native_keyboard_stats[8] = (native_keyboard_stats[8] & ~0xff) + 0x100 + 1;
}

void detachCover() {
    Keyboard *kb = gKb;
    kb->detachPending = false;
    kb->cyclePhase = 0;
    kb->authSinceEpoch = 0;
    kb->service.statePending = false;
    endRound("detach");               // a token still owed to the round is dropped when it comes
    releaseInputs();
    if (kb->hid) sheng_keyboard_cover_enable(kb->hid, false);
    if (sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(0);
    // Keep kb->hid persistent across cover detach/re-attach so WindowServer/systemsettingsagent never churns.
    native_keyboard_stats[8] = native_keyboard_stats[8] & ~0xff;
}

// Fallback power cycle when the cover keeps requesting authentication without reaching Done (before its 7-request lockout).
void startCoverCycle(uint64_t now) {
    Keyboard *kb = gKb;
    if (!kb->link.attached || kb->cyclePhase != 0) return;
    kb->cyclePhase = 1;
    kb->cycleDueMs = now + 350;
    kb->detachPending = false;
    endRound("power refresh cycle");
    kb->service.statePending = false;
    releaseInputs();
    control(WN8030_CMD_KEYBOARD_POWER, 0);
    if (sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(0);
    IOLog("sheng keyboard: fallback cover auth refresh cycle #%u started (auth=%u)\n", kb->coverCycles + 1, kb->authSinceEpoch);
}

// The cover's link dropped while the cover stayed on (KeyboardLink.h): nothing stays pressed while its controller is away, and the
// authentication round ends (a token still owed to it is dropped).
void interruptCover() {
    releaseInputs();
    endRound("link interruption");
    native_keyboard_stats[8] = native_keyboard_stats[8] | 2;
}

// The cover is announced again while it is on: it gets its state again, and the keep-awake command at once.
void resumeCover() {
    Keyboard *kb = gKb;
    const uint64_t now = nowMs();
    kb->detachPending = false;
    kb->backlightIdleOff = false;
    kb->lastInputMs = now;
    kb->service.statePending = true;
    kb->service.keepalive = now;
    if (kb->hid) sheng_keyboard_cover_enable(kb->hid, kb->inputEnabled);
    if (sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(1);
    native_keyboard_stats[8] = native_keyboard_stats[8] & ~2;
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
lid_clamshell gClamshell = LID_CLAMSHELL_INIT;   // the keyboard thread's only
#endif
}  // namespace
extern "C" void sheng_touch_lid_changed(void) __attribute__((weak_import));
extern "C" void sheng_sleep_note_lid_state(bool closed) __attribute__((weak_import)); // ShengSleep.cpp
extern "C" void sheng_backlight_lid(bool closed) __attribute__((weak_import));   // AppleARMBacklight.cpp
namespace {

void publishLid(bool closed, bool changed) {
    __atomic_store_n(&native_keyboard_lid_closed, closed ? 1u : 0u, __ATOMIC_RELEASE);
    if (changed && sheng_sleep_note_lid_state) sheng_sleep_note_lid_state(closed);
    if (changed && sheng_touch_lid_changed) sheng_touch_lid_changed();
    if (changed) IOLog("sheng keyboard: lid %s\n", closed ? "closed" : "open");
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    // macOS's power manager follows the lid (LidClamshell.h): closed, WindowServer turns the built-in display off. The root domain
    // queues the message, so this thread does not wait on it.
    IOPMrootDomain *root = IOService::getPMRootDomain();
    if (!root) return;
    // Defer even bare kIOPMClamshellOpened while sleeping with WakeOnClamshell=0 so IOPMrootDomain's
    // userActivityCount increment cannot promote a DarkWake transition to full wake (LidClamshell.h).
    // Once sheng_system_sleeping clears, readHall() delivers the deferred open automatically.
    const bool wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL);
    const bool sysSleeping = &sheng_system_sleeping &&
                             __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0u;
    if (lid_clamshell_should_defer_open(closed, wakeOnLid, sysSleeping)) return;
    const lid_clamshell_message message = lid_clamshell_step(&gClamshell, closed);
    if (message == LidClamshellNone) return;
    // Gate kIOPMSetValue (1 << 16, IOPMPrivate.h) on WakeOnClamshell policy so state-only open
    // notices never trigger a HID tickle while still updating clamshell state once awake.
    constexpr uint32_t kSetValue = 1u << 16;
    const uint32_t openMsg = lid_clamshell_open_notification(kIOPMClamshellOpened, kSetValue, wakeOnLid);
    root->receivePowerNotification(message == LidClamshellClosed ? kIOPMClamshellClosed : openMsg);
    IOLog("sheng keyboard: clamshell %s sent to the power manager\n", message == LidClamshellClosed ? "closed" : "open");
    // macOS leaves the built-in panel to the clamshell sleep, and the panel has no power switch: the backlight driver darkens it (LidClamshell.h).
    if (sheng_backlight_lid) sheng_backlight_lid(message == LidClamshellClosed);
#endif
}

void readHall() {
    Keyboard *kb = gKb;
    const bool wasLid = kb->lid;
    kb->lid = !level(PinLid);
    kb->tablet = !level(PinTablet);
    native_keyboard_stats[9] = (native_keyboard_stats[9] & ~3) | (kb->lid ? 1 : 0) | (kb->tablet ? 2 : 0);
    publishLid(kb->lid, kb->lid != wasLid);
    const bool enabled = !kb->lid && !kb->tablet && !screenExplicitlyBlanked();
    if (enabled == kb->inputEnabled) return;
    kb->inputEnabled = enabled;
    native_keyboard_stats[10] = enabled;
    if (!enabled) releaseInputs();
    else {kb->backlightIdleOff = false; kb->lastInputMs = nowMs();}
    if (kb->hid && kb->link.attached) sheng_keyboard_cover_enable(kb->hid, enabled);
    kb->service.statePending = true;
}

kb_trace_kind traceKind(int kind) {
    switch (kind) {
    case Wn8030Keyboard: return KbTraceKeyboard;
    case Wn8030Consumer: return KbTraceConsumer;
    case Wn8030Touchpad: return KbTraceTouchpad;
    case Wn8030Attach: return KbTraceAttach;
    case Wn8030Accel: return KbTraceAccel;
    case Wn8030AuthRequest: case Wn8030AuthInit: case Wn8030AuthChallenge: return KbTraceAuth;
    case Wn8030Invalid: return KbTraceInvalid;
    default: return KbTraceOther;
    }
}

// One line per attach frame that changes the state, reports a state in between or announces a cover that is on already, and per
// authentication frame: what the
// controller sent, the frames before it and how long ago they came, and the controller's I2C health. Input and accelerometer frames up to the detach with no I2C failures:
// the controller kept working and lost the cover. A quiet controller or I2C failures: the controller side. Frame bytes from
// `hidden` on print as 00: an authentication frame's uid or challenge.
void logAttach(const char *what, uint32_t now, uint32_t hidden = WN8030_FRAME_BYTES) {
    Keyboard *kb = gKb;
    kb_trace_summary s;
    kb_trace_summarize(&kb->trace, now, &s);
    uint8_t b[17];
    for (uint32_t i = 0; i < sizeof b; ++i) b[i] = i < hidden ? kb->frame[i] : 0;
    const int32_t *k = const_cast<const int32_t *>(native_keyboard_stats);
    IOLog("sheng keyboard: cover %s; frame %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x; before it %s, ms since a frame %d, "
          "input %d, accelerometer %d; frames %d, controller interrupts %d, i2c failures %d, last i2c error 0x%x, auth %d, attaches %d, "
          "reloads %u, link interruptions %u\n", what, b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15], b[16],
          s.kinds, (int32_t)s.since_any, (int32_t)s.since_input, (int32_t)s.since_accel, k[6], k[5], k[11], k[13], k[15] & 0xffff,
          (k[8] >> 8) & 0xffff, kb->reloads, kb->link.interruptions);
}

// Authentication (Wn8030.h). A failed round logs its gen, a status and the devauth service's last failed step: the status is the
// service's result (negative), kNoService when it took no request, or the command (0x31, 0x32, 0x33) whose write failed.
constexpr int kNoService = -19;
void authFailed(uint32_t gen, int status) {
    IOLog("sheng keyboard: cover authentication failed (gen %u, status %d, step %u)\n", gen, status,
          &native_devauth_stats ? native_devauth_stats[1] : 0u);
}

// The token service's answer, on the devauth thread: the token and status first, then the gen with release, then the sequence. A
// reader that sees a gen sees the token written before it, or a newer answer's, which is for a newer gen.
void tokenDone(void *, uint32_t gen, int status, const uint8_t token[WN8030_AUTH_BYTES]) {
    Keyboard *kb = gKb;
    if (token) memcpy(kb->tokenBytes, token, sizeof kb->tokenBytes);
    else {bzero(kb->tokenBytes, sizeof kb->tokenBytes); if (!status) status = -22;}
    kb->tokenStatus = status;
    __atomic_store_n(&kb->tokenGen, gen, __ATOMIC_RELEASE);
    __atomic_add_fetch(&kb->tokenSeq, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWake);
}

// One authentication frame: the round's next command, or the token asked of the service (submit only queues it). A command that
// cannot be written ends the round.
void answerAuth(const Wn8030Frame &f, uint32_t now) {
    Keyboard *kb = gKb;
    const bool ready = kb->authEnabled && sheng_devauth_ready && sheng_devauth_ready();
    const uint32_t priorGen = kb->auth.gen;
    const uint8_t priorStage = kb->auth.stage;
    const wn8030_auth_action action = wn8030_auth_frame(&kb->auth, &f, now, ready);
    if (action == Wn8030AuthSendInit && roundOpen(priorStage))
        IOLog("sheng keyboard: cover authentication round superseded by a new request (gen %u, stage %u)\n", priorGen, priorStage);
    uint8_t out[1 + WN8030_COMMAND_BYTES];
    uint32_t n = 0;
    int command = 0;
    switch (action) {
    case Wn8030AuthSendInit: kb->authStart = now; n = wn8030_auth_init(out); command = WN8030_AUTH_INIT; break;
    case Wn8030AuthSendS3t1: n = wn8030_auth_s3t1(out); command = WN8030_AUTH_S3T1; break;
    case Wn8030AuthAskToken: {
        const uint32_t gen = kb->auth.gen;
        const bool asked = sheng_devauth_submit && sheng_devauth_submit(gen, kb->auth.uid, kb->auth.challenge, tokenDone, nullptr);
        wipe(kb->auth.uid, sizeof kb->auth.uid);
        wipe(kb->auth.challenge, sizeof kb->auth.challenge);
        if (!asked) {
            wn8030_auth_token(&kb->auth, gen, kNoService, nullptr, now);   // counted as failed; the round ends
            authFailed(gen, kNoService);
        }
        return;
    }
    default: return;
    }
    if (n && writeBuffer(out, n)) return;
    const uint32_t gen = kb->auth.gen;
    wn8030_auth_reset(&kb->auth);
    authFailed(gen, command);
}

// The newest answer of the token service, once per sequence. An answer overwritten before this thread read it was for an older gen
// (each answer follows a later request) and counts as stale.
void takeToken() {
    Keyboard *kb = gKb;
    const uint32_t seq = __atomic_load_n(&kb->tokenSeq, __ATOMIC_ACQUIRE);
    if (seq == kb->tokenSeen) return;
    const uint32_t stale = kb->auth.stale;
    kb->auth.stale += seq - kb->tokenSeen - 1;
    kb->tokenSeen = seq;
    const uint32_t gen = __atomic_load_n(&kb->tokenGen, __ATOMIC_ACQUIRE);
    const int status = kb->tokenStatus;
    uint8_t token[WN8030_AUTH_BYTES];
    memcpy(token, kb->tokenBytes, sizeof token);
    const uint32_t now = static_cast<uint32_t>(nowMs());
    const uint32_t failed = kb->auth.failed;
    const wn8030_auth_action action = wn8030_auth_token(&kb->auth, gen, status, token, now);
    wipe(token, sizeof token);
    // The answers this take dropped: older ones overwritten before this thread read them, and the newest when its round is over.
    if (kb->auth.stale != stale)
        IOLog("sheng keyboard: cover authentication token dropped as stale (newest gen %u, round gen %u, dropped %u)\n", gen,
              kb->auth.gen, kb->auth.stale - stale);
    if (action != Wn8030AuthSendToken) {
        if (kb->auth.failed != failed) authFailed(gen, status);
        return;
    }
    uint8_t out[1 + WN8030_COMMAND_BYTES];
    const uint32_t n = wn8030_auth_s5t1(out, kb->auth.token);
    const bool sent = n && writeBuffer(out, n);
    wipe(out, sizeof out);
    wipe(kb->auth.token, sizeof kb->auth.token);
    if (!sent) {
        wn8030_auth_reset(&kb->auth);
        authFailed(gen, WN8030_AUTH_S5T1);
        return;
    }
    wn8030_auth_sent_token(&kb->auth, now);
    kb->authSinceEpoch = 0;
    kb->service.statePending = kb->link.attached;   // the cover gets its backlight, LEDs and touchpad state again
    kb->authGen = gen;
    kb->authMs = now - kb->authStart;
    // `auth` counts the authentication frames, as on the attach lines.
    IOLog("sheng keyboard: cover authenticated (gen %u, ms %u, auth %d)\n", gen, kb->authMs, native_keyboard_stats[15] & 0xffff);
}

void publishAuth() {
    const Keyboard *kb = gKb;
    const wn8030_auth &a = kb->auth;
    const uint32_t words[8] = {a.requests, a.unanswered, a.rounds, a.done, a.timeouts, a.stale, kb->authGen, kb->authMs};
    for (unsigned i = 0; i < 8; ++i) native_keyboard_auth[i] = words[i];
}

bool handleFrame() {
    Keyboard *kb = gKb;
    if (!readFrame()) return false;
    bump(6);
    Wn8030Frame f;
    const int kind = wn8030_parse(kb->frame, &f);
    const uint64_t now64 = nowMs();
    const uint32_t now = static_cast<uint32_t>(now64);
    kb_link_event link = KbLinkNone;
    bool deferDetach = false;
    bool cancelDetach = false;
    if (kind == Wn8030Attach) {
        if (f.attached == 0 && kb->link.attached) {
            if (kb->cyclePhase == 0) {
                deferDetach = true;
                releaseInputs();
                if (!kb->detachPending) {
                    kb->detachPending = true;
                    kb->detachDueMs = now64 + 500;
                }
            }
        } else if (f.attached == 1 && kb->cyclePhase != 0) {
            kb->detachPending = false;
            kb->cyclePhase = 0;
            kb->authSinceEpoch = 0;
            kb->backlightIdleOff = false;
            kb->lastInputMs = now64;
            kb->service.keepalive = now64;
            kb->service.statePending = true;
            if (kb->hid) sheng_keyboard_cover_enable(kb->hid, kb->inputEnabled);
            if (sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(1);
        } else {
            if (f.attached == 1 && kb->detachPending) {
                kb->detachPending = false;
                cancelDetach = true;
            }
            static const char *const kWhat[] = {nullptr, "attached", "detached", "link interrupted", "link resumed", "attached again"};
            link = kb_link_report(&kb->link, f.attached, now);
            if (link != KbLinkNone) logAttach(kWhat[link], now);
            else if (f.attached < 0) logAttach("changing", now);
        }
    } else if (kind == Wn8030AuthRequest || kind == Wn8030AuthInit || kind == Wn8030AuthChallenge) {
        // The line shows what the cover sent (its request, its uid, its challenge) and how long ago its input came, so that the log
        // tells when a cover that stops sending input does so relative to its requests; `auth` counts the frames before this. The uid
        // and the challenge print as 00.
        static const char *const kAuthWhat[] = {"asks for authentication", "sends its uid for authentication",
                                                "sends its authentication challenge"};
        const uint8_t *secret = f.uid ? f.uid : f.challenge;
        logAttach(kAuthWhat[kind - Wn8030AuthRequest], now, secret ? static_cast<uint32_t>(secret - kb->frame) : WN8030_FRAME_BYTES);
    }
    kb_trace_push(&kb->trace, now, traceKind(kind));
    switch (kind) {
    case Wn8030Keyboard: case Wn8030Consumer: case Wn8030Touchpad:
        if (kb->hid && kb->inputEnabled && !screenExplicitlyBlanked()) {
            uint8_t touchpad[WN8030_TOUCHPAD_REPORT];
            if (f.kind == Wn8030Keyboard && wn8030_is_typing_key(f.report)) {
                kb->lastTypingKeyMs = now64;
            }
            if (f.kind == Wn8030Touchpad) {
                for (uint32_t i = 0; i < WN8030_TOUCHPAD_FINGERS; ++i) {
                    const uint8_t *finger = f.report + 2 + 6 * i;
                    if (!(finger[0] & 1u)) continue;
                    const int32_t x = finger[2] | finger[3] << 8, y = finger[4] | finger[5] << 8;
                    volatile int32_t *r = native_keyboard_touch_range;
                    if (r[0] < 0 || x < r[0]) r[0] = x;
                    if (x > r[1]) r[1] = x;
                    if (r[2] < 0 || y < r[2]) r[2] = y;
                    if (y > r[3]) r[3] = y;
                }
                // While actively typing, strictly reject unconfident palm contacts even if keyboard-lone=1 is active.
                const int savedLone = wn8030_keep_lone_contact;
                if (savedLone && kb->lastTypingKeyMs && now64 >= kb->lastTypingKeyMs &&
                    now64 - kb->lastTypingKeyMs < WN8030_TYPING_PALM_MS) {
                    wn8030_keep_lone_contact = 0;
                }
                bump(16, (int32_t)wn8030_touchpad_report(f.report, touchpad));
                wn8030_keep_lone_contact = savedLone;
            }
            bool activeCover = false;
            if (f.kind == Wn8030Touchpad) {
                activeCover = touchpad[1] != 0;
                if (!activeCover) {
                    for (uint32_t i = 0; i < WN8030_TOUCHPAD_FINGERS; ++i) {
                        if (touchpad[2 + 6 * i] & 1u) {activeCover = true; break;}
                    }
                }
            } else {
                // The cover also sends empty keyboard/consumer reports; only a real key or modifier is user activity.
                for (uint32_t i = 1; i < f.length; ++i) {
                    if (f.report[i] != 0) {activeCover = true; break;}
                }
            }
            if (activeCover) {
                __atomic_store_n(&native_keyboard_last_input_abs, mach_absolute_time(), __ATOMIC_RELEASE);
                kb->lastInputMs = now64;
                if (kb->backlightIdleOff) {
                    kb->backlightIdleOff = false;
                    kb->service.statePending = kb->link.attached;
                }
                tickleUserActivity(now64);
            }
            sheng_keyboard_cover_input(kb->hid, f.kind == Wn8030Touchpad ? touchpad : f.report, f.length);
            bump(7, f.kind == Wn8030Keyboard ? 1 : f.kind == Wn8030Consumer ? 0x100 : 0x10000);
        }
        break;
    case Wn8030Attach:
        if (deferDetach) break;
        switch (link) {
        case KbLinkAttached: attachCover(); break;
        case KbLinkDetached: detachCover(); break;
        case KbLinkInterrupted: interruptCover(); break;
        case KbLinkResumed: case KbLinkAnnouncedAgain: resumeCover(); break;
        default:
            if (cancelDetach) resumeCover();
            else if (f.attached >= 0 && sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(f.attached);
            break;
        }
        break;
    case Wn8030Accel:
        native_keyboard_accel[0] = f.x; native_keyboard_accel[1] = f.y; native_keyboard_accel[2] = f.z;
        native_keyboard_accel[3] = native_keyboard_accel[3] + 1;
        break;
    case Wn8030AuthRequest: case Wn8030AuthInit: case Wn8030AuthChallenge:
        bump(15);
        answerAuth(f, now);
        if (kind == Wn8030AuthRequest) {
            if (f.auth_param != 0x00u && f.auth_param != 0x01u && f.auth_param != 0x64u) {
                kb->authSinceEpoch = 0;
            } else if (kb->link.attached && kb->cyclePhase == 0 && kb->auth.stage != Wn8030AuthDone) {
                ++kb->authSinceEpoch;
                if (kb->authSinceEpoch >= 4u) startCoverCycle(nowMs());
            }
        }
        break;
    case Wn8030Invalid: break;
    default: bump(15, 0x10000); break;
    }
    return true;
}

// Abort any stuck GENI engine transfer and prepare the I2C FIFO state again.
bool resetBusEngine() {
    Keyboard *kb = gKb;
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(kb->busLock);
    geni_i2c_recover(&kb->bus, [](unsigned us) {IODelay(us);});
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(kb->se.va)};
    uint32_t config = 0;
    const int prepared = geni_i2c_prepare(&kb->bus, &io, WN8030_ADDRESS, &config);
    IOSimpleLockUnlockEnableInterrupt(kb->busLock, state);
    return prepared == 0;
}

// Recover only from communication errors, never from a quiet keyboard. Interrupt registrations and the existing HID device survive.
bool recoverController() {
    Keyboard *kb = gKb;
    releaseInputs();
    endRound("controller reload");
    wn8030_auth_reset(&kb->auth);
    kb->detachPending = false;
    kb->cyclePhase = 0;
    kb->authSinceEpoch = 0;
    wr32(pin(PinIrq), kIntrCfg, rd32(pin(PinIrq), kIntrCfg) & ~1u);
    setOutput(PinSleep, false);
    setOutput(PinReset, false);
    for (PinIndex i : kBusPins) wr32(pin(i), kCtl, 1u << 2);
    wr32(pin(PinIrq), kCtl, 0);
    const bool ok = setupClocks() && setupRails() && resetBusEngine() && powerOn(50) && loadImage();
    wr32(pin(PinIrq), kIntrStatus, 0);
    wr32(pin(PinIrq), kIntrCfg, rd32(pin(PinIrq), kIntrCfg) | 1u);
    if (!ok) return false;
    kb->service.statePending = kb->link.attached;
    stage(7);
    return true;
}

struct KeyboardIO {
    uint64_t now() const {return nowMs();}
    uint32_t irqs() const {return __atomic_load_n(&gKb->mcuIrqs, __ATOMIC_ACQUIRE);}
    bool attached() const {return gKb->link.attached && gKb->cyclePhase == 0;}
    bool read() const {
        if (!handleFrame()) return false;
        // Drain back-to-back queued frames when WN8030 holds active-low GPIO 62 down.
        for (unsigned extra = 0; extra < 2u && !(rd32(pin(PinIrq), kIo) & 1u); ++extra) {
            IODelay(20);
            if (!handleFrame()) break;
        }
        return true;
    }
    void consumed(uint32_t seen) const {native_keyboard_stats[5] = (int32_t)seen;}
    bool power() const {
        setOutput(PinSleep, true);
        bool ok = control(WN8030_CMD_KEYBOARD_POWER, 1);
        if (ok && gKb->link.attached) ok = control(WN8030_CMD_TOUCHPAD, gKb->inputEnabled ? 1 : 0);
        if (gKb->hid) sheng_keyboard_cover_tick(gKb->hid);   // the counters reach `ioreg` while the touchpad is quiet too
        return ok;
    }
    bool apply() const {return applyInputState();}
    void release() const {releaseInputs();}
    void wake() const {
        IOLog("sheng keyboard: keep-awake command failed, waking the controller (i2c failures %d, last i2c error 0x%x)\n",
              native_keyboard_stats[11], native_keyboard_stats[13]);
        setOutput(PinSleep, false); IOSleep(10);
        setOutput(PinSleep, true); IOSleep(25);
    }
    // A reload is the service's answer to three failed reads or commands in a row: the controller side stopped answering.
    bool recover() const {
        Keyboard *kb = gKb;
        ++kb->reloads;
        IOLog("sheng keyboard: controller reload %u (read failures %u, command failures %u, i2c failures %d, last i2c error 0x%x, "
              "frames %d)\n", kb->reloads, kb->service.readFailures, kb->service.controlFailures, native_keyboard_stats[11],
              native_keyboard_stats[13], native_keyboard_stats[6]);
        const bool ok = recoverController();
        IOLog("sheng keyboard: controller reload %u %s (stage %d, detail %d)\n", kb->reloads, ok ? "done" : "failed",
              native_keyboard_stats[0], native_keyboard_stats[1]);
        return ok;
    }
};

void serve() {
    Keyboard *kb = gKb;
    KeyboardIO io;
    kb->hallPoll = nowMs() + kHallPollMs;
    kb->service.keepalive = nowMs() + KeyboardService::keepaliveMs;
    for (;;) {
        const uint32_t sleepSeq = __atomic_load_n(&kb->sleepSeq, __ATOMIC_ACQUIRE);
        if (!kb->quiesced && __atomic_load_n(&kb->sleepAcked, __ATOMIC_ACQUIRE) != sleepSeq) {
            kb->quiesced = true;
            releaseInputs();
            endRound("sleep");
            setOutput(PinSleep, false);
            __atomic_store_n(&kb->sleepAcked, sleepSeq, __ATOMIC_RELEASE);
            continue;
        }
        if (kb->quiesced) {
            const bool sleeping = &sheng_system_sleeping &&
                                  __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0u;
            if (sleeping) {
                // Opening the lid wakes the platform into DarkWake before IOKit clears sheng_system_sleeping.
                // Report the hall change now so the power manager can promote it to a full wake; the
                // controller itself is recovered once the system is awake.
                const uint32_t hall = __atomic_load_n(&kb->hallIrqs, __ATOMIC_ACQUIRE);
                if (hall != kb->hallSeen) {
                    const bool wasLid = kb->lid;
                    kb->hallSeen = hall;
                    kb->lid = !level(PinLid);
                    kb->tablet = !level(PinTablet);
                    native_keyboard_stats[9] = (native_keyboard_stats[9] & ~0xff) | (int32_t)(hall << 8);
                    native_keyboard_stats[9] = (native_keyboard_stats[9] & ~3) | (kb->lid ? 1 : 0) | (kb->tablet ? 2 : 0);
                    publishLid(kb->lid, kb->lid != wasLid);
                }
                assert_wait_deadline((event_t)&gWake, THREAD_UNINT, deadlineMs(1000));
                const bool stillSleeping = &sheng_system_sleeping &&
                                           __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0u;
                if (stillSleeping) thread_block(THREAD_CONTINUE_NULL);
                else clear_wait(current_thread(), THREAD_AWAKENED);
                continue;
            }
            kb->quiesced = false;
            kb->service.recovering = true;
            kb->service.recoveryTries = 0;
            kb->service.recoveryDue = nowMs();
            kb->service.retryDue = 0;
            kb->hallPending = true;
            kb->hallDue = nowMs();
        }
        const uint32_t hall = __atomic_load_n(&kb->hallIrqs, __ATOMIC_ACQUIRE);
        if (hall != kb->hallSeen) {
            kb->hallSeen = hall;
            kb->hallPending = true;
            kb->hallDue = nowMs() + kDebounceMs;
            native_keyboard_stats[9] = (native_keyboard_stats[9] & 3) | (int32_t)(hall << 8);
        }
        const uint64_t now = nowMs();
        if ((kb->hallPending && now >= kb->hallDue) || (!kb->hallPending && now >= kb->hallPoll)) {
            kb->hallPending = false;
            readHall();
            // Heal a missed rising edge or cleared INTR_CFG when active-low GPIO 62 stays asserted.
            if (kb->cyclePhase == 0 && !(rd32(pin(PinIrq), kIo) & 1u)) {
                wr32(pin(PinIrq), kIntrCfg, rd32(pin(PinIrq), kIntrCfg) | 1u);
                handleFrame();
            }
            kb->hallPoll = nowMs() + kHallPollMs;
        }
        const uint32_t requests = __atomic_load_n(&kb->capsRequests, __ATOMIC_ACQUIRE);
        if (requests != kb->capsSeen) {
            kb->capsSeen = requests;
            kb->caps = __atomic_load_n(&kb->capsWanted, __ATOMIC_ACQUIRE) != 0;
            kb->service.statePending = kb->link.attached;
        }
        const uint32_t blReq = __atomic_load_n(&kb->backlightRequests, __ATOMIC_ACQUIRE);
        if (blReq != kb->backlightSeen) {
            kb->backlightSeen = blReq;
            const uint32_t wanted = __atomic_load_n(&kb->backlightWanted, __ATOMIC_ACQUIRE);
            kb->backlight = static_cast<uint8_t>(wanted > WN8030_BACKLIGHT_MAX ? WN8030_BACKLIGHT_MAX : wanted);
            kb->backlightIdleOff = false;
            kb->lastInputMs = nowMs();
            kb->service.statePending = kb->link.attached;
        }
        const uint32_t micReq = __atomic_load_n(&kb->micLedRequests, __ATOMIC_ACQUIRE);
        if (micReq != kb->micLedSeen) {
            kb->micLedSeen = micReq;
            kb->service.statePending = kb->link.attached;
        }
        const uint32_t blankReq = __atomic_load_n(&kb->blankRequests, __ATOMIC_ACQUIRE);
        if (blankReq != kb->blankSeen) {
            kb->blankSeen = blankReq;
            readHall();
            kb->service.statePending = kb->link.attached;
        }
        const bool blankNow = displayBlanked();
        if (blankNow != kb->lastBlanked) {
            kb->lastBlanked = blankNow;
            if (!blankNow) {kb->backlightIdleOff = false; kb->lastInputMs = nowMs();}
            kb->service.statePending = kb->link.attached;
        }
        takeToken();
        const uint64_t tNow = nowMs();
        if (kb->link.attached && kb->inputEnabled && kb->backlight > 0 && !kb->backlightIdleOff &&
            wn8030_backlight_idle_expired(kb->backlight, kb->lastInputMs, tNow)) {
            kb->backlightIdleOff = true;
            kb->service.statePending = true;
        }
        if (kb->detachPending && kb->cyclePhase == 0 && tNow >= kb->detachDueMs) {
            kb->detachPending = false;
            if (kb_link_report(&kb->link, 0, static_cast<uint32_t>(tNow)) == KbLinkDetached) {
                logAttach("detached", static_cast<uint32_t>(tNow));
                detachCover();
            }
        }
        if (kb->cyclePhase == 1 && tNow >= kb->cycleDueMs) {
            kb->cyclePhase = 2;
            kb->cycleDueMs = tNow + 450;
            kb->authSinceEpoch = 0;
            ++kb->coverCycles;
            if (sheng_battery_keyboard_attached) sheng_battery_keyboard_attached(1);
            setOutput(PinSleep, true);
            control(WN8030_CMD_KEYBOARD_POWER, 1);
        } else if (kb->cyclePhase == 2 && tNow >= kb->cycleDueMs) {
            kb->cyclePhase = 0;
            kb->authSinceEpoch = 0;
            kb->service.keepalive = tNow;
            kb->service.statePending = kb->link.attached;
            if (kb->hid && kb->link.attached) sheng_keyboard_cover_enable(kb->hid, kb->inputEnabled);
        }
        kb->service.step(io);
        const uint32_t timeouts = kb->auth.timeouts, roundGen = kb->auth.gen;
        const uint8_t roundStage = kb->auth.stage;
        wn8030_auth_tick(&kb->auth, static_cast<uint32_t>(nowMs()));   // the hall poll wakes this loop at least once a second
        if (kb->auth.timeouts != timeouts)
            IOLog("sheng keyboard: cover authentication round timed out (gen %u, stage %u)\n", roundGen, roundStage);
        publishAuth();
        const uint64_t next = kb->service.deadline(nowMs(), io.irqs());
        const uint64_t hallDeadline = kb->hallPending ? kb->hallDue : kb->hallPoll;
        uint64_t due = next < hallDeadline ? next : hallDeadline;
        if (kb->detachPending && kb->detachDueMs < due) due = kb->detachDueMs;
        if (kb->cyclePhase != 0 && kb->cycleDueMs < due) due = kb->cycleDueMs;
        if (roundOpen(kb->auth.stage)) {
            const uint64_t authDue = static_cast<uint64_t>(kb->auth.since_ms) + WN8030_AUTH_TIMEOUT_MS;
            if (authDue < due) due = authDue;
        }
        if (kb->link.attached && kb->inputEnabled && kb->backlight > 0 && !kb->backlightIdleOff) {
            const uint64_t idleDue = kb->lastInputMs + WN8030_BACKLIGHT_IDLE_MS;
            if (idleDue < due) due = idleDue;
        }
        const uint64_t current = nowMs();
        assert_wait_deadline((event_t)&gWake, THREAD_UNINT, deadlineMs(due > current ? (uint32_t)(due - current) : 1));
        if (kb->service.deadline(nowMs(), io.irqs()) <= nowMs() ||
            (kb->detachPending && kb->detachDueMs <= nowMs()) ||
            (kb->cyclePhase != 0 && kb->cycleDueMs <= nowMs()) ||
            kb->hallSeen != __atomic_load_n(&kb->hallIrqs, __ATOMIC_ACQUIRE) ||
            kb->capsSeen != __atomic_load_n(&kb->capsRequests, __ATOMIC_ACQUIRE) ||
            kb->backlightSeen != __atomic_load_n(&kb->backlightRequests, __ATOMIC_ACQUIRE) ||
            kb->micLedSeen != __atomic_load_n(&kb->micLedRequests, __ATOMIC_ACQUIRE) ||
            kb->blankSeen != __atomic_load_n(&kb->blankRequests, __ATOMIC_ACQUIRE) ||
            kb->tokenSeen != __atomic_load_n(&kb->tokenSeq, __ATOMIC_ACQUIRE))
            clear_wait(current_thread(), THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
    }
}

void keyboardThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "keyboard");
    Keyboard *kb = gKb;
    stage(1);
    if (!setupPins()) { IOLog("sheng keyboard: init failed at stage %d (detail %d)\n", native_keyboard_stats[0], native_keyboard_stats[1]); return; }
    stage(2);
    if (!setupRails()) { IOLog("sheng keyboard: init failed at stage %d (detail %d)\n", native_keyboard_stats[0], native_keyboard_stats[1]); return; }
    stage(3);
    if (!setupClocks() || !setupBus()) { IOLog("sheng keyboard: init failed at stage %d (detail %d)\n", native_keyboard_stats[0], native_keyboard_stats[1]); return; }
    stage(4);
    if (!setupInterrupts()) { IOLog("sheng keyboard: init failed at stage %d (detail %d)\n", native_keyboard_stats[0], native_keyboard_stats[1]); return; }
    // The hall state before the cover can attach.
    kb->lid = !level(PinLid);
    kb->tablet = !level(PinTablet);
    kb->inputEnabled = !kb->lid && !kb->tablet;
    native_keyboard_stats[9] = (kb->lid ? 1 : 0) | (kb->tablet ? 2 : 0);
    native_keyboard_stats[10] = kb->inputEnabled;
    bool ready = false;
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) {
            setOutput(PinSleep, false);
            setOutput(PinReset, false);
            IOSleep(100u * attempt);
            if (!resetBusEngine()) {
                IOLog("sheng keyboard: boot retry %u bus reset failed (i2c failures %d, last i2c error 0x%x)\n",
                      attempt, native_keyboard_stats[11], native_keyboard_stats[13]);
                continue;
            }
        }
        stage(5);
        if (!powerOn(attempt == 0 ? 10u : 50u)) {
            IOLog("sheng keyboard: boot attempt %u failed at stage %d (detail %d, rom 0x%x, i2c failures %d, last i2c error 0x%x)\n",
                  attempt + 1u, native_keyboard_stats[0], native_keyboard_stats[1], native_keyboard_stats[3],
                  native_keyboard_stats[11], native_keyboard_stats[13]);
            continue;
        }
        stage(6);
        if (!loadImage()) {
            IOLog("sheng keyboard: boot attempt %u failed at stage %d (detail %d, rom 0x%x, i2c failures %d, last i2c error 0x%x)\n",
                  attempt + 1u, native_keyboard_stats[0], native_keyboard_stats[1], native_keyboard_stats[3],
                  native_keyboard_stats[11], native_keyboard_stats[13]);
            continue;
        }
        if (attempt > 0)
            IOLog("sheng keyboard: boot succeeded on attempt %u (rom 0x%x, load %d ms)\n",
                  attempt + 1u, native_keyboard_stats[3], native_keyboard_stats[4]);
        ready = true;
        break;
    }
    if (!ready) {
        IOLog("sheng keyboard: init gave up after 4 attempts (stage %d, detail %d, i2c failures %d, last i2c error 0x%x)\n",
              native_keyboard_stats[0], native_keyboard_stats[1], native_keyboard_stats[11], native_keyboard_stats[13]);
        return;
    }
    sheng_keyboard_cover_output_sink(ledRequest, nullptr);
    stage(7);
    publishLid(kb->lid, kb->lid);   // the state read at stage 4; serve() reads the sensor again within kHallPollMs
    serve();
}
}  // namespace

extern "C" void sheng_keyboard_sleep_quiesce(void) {
    Keyboard *kb = gKb;
    if (!kb) return;
    const uint32_t seq = __atomic_add_fetch(&kb->sleepSeq, 1u, __ATOMIC_ACQ_REL);
    thread_wakeup((event_t)&gWake);
    for (unsigned i = 0; i < 100u; ++i) {
        if (__atomic_load_n(&kb->sleepAcked, __ATOMIC_ACQUIRE) == seq) return;
        IOSleep(5);
    }
    IOLog("sheng keyboard: sleep quiesce timed out (seq %u acked %u)\n", seq,
          __atomic_load_n(&kb->sleepAcked, __ATOMIC_ACQUIRE));
}

extern "C" void sheng_keyboard_blank_changed(void) {
    if (!gKb) return;
    __atomic_fetch_add(&gKb->blankRequests, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWake);
}

extern "C" void sheng_kb_backlight_apply(uint32_t level) {
    if (!gKb) return;
    if (level > WN8030_BACKLIGHT_MAX) level = WN8030_BACKLIGHT_MAX;
    __atomic_store_n(&gKb->backlightWanted, level, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gKb->backlightRequests, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWake);
}

extern "C" void sheng_kb_mic_led_sync(void) {
    if (!gKb) return;
    __atomic_fetch_add(&gKb->micLedRequests, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWake);
}

extern "C" void sheng_keyboard_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("keyboard", &enabled, sizeof enabled) || enabled != 1 || gKb) return;
    Keyboard *kb = static_cast<Keyboard *>(IOMallocType(Keyboard));
    if (!kb) {fail(8, -12); return;}
    bzero(kb, sizeof *kb);
    kb->busLock = IOSimpleLockAlloc();
    if (!kb->busLock) {IOFreeType(kb, Keyboard); fail(8, -12); return;}
    unsigned khz = 400, backlight = 0;
    PE_parse_boot_argn("keyboard-khz", &khz, sizeof khz);
    uint32_t lone = 1;
    if (PE_parse_boot_argn("keyboard-lone", &lone, sizeof lone)) wn8030_keep_lone_contact = lone == 1;
    const bool hasBlArg = PE_parse_boot_argn("keyboard-backlight", &backlight, sizeof backlight);
    unsigned auth = 1;   // keyboard-auth=0: authentication requests stay unanswered (the devauth service does not start either)
    PE_parse_boot_argn("keyboard-auth", &auth, sizeof auth);
    kb->authEnabled = auth != 0;
    kb->khz = khz == 100 || khz == 1000 ? khz : 400;
    if (hasBlArg) {
        if (backlight > WN8030_BACKLIGHT_MAX) backlight = WN8030_BACKLIGHT_MAX;
        if (&sheng_kb_backlight_level) __atomic_store_n(&sheng_kb_backlight_level, backlight, __ATOMIC_RELEASE);
    } else {
        backlight = sheng_power_read_kb_backlight();
        if (backlight > WN8030_BACKLIGHT_MAX) backlight = WN8030_BACKLIGHT_MAX;
    }
    kb->backlight = static_cast<uint8_t>(backlight);
    kb->backlightWanted = backlight;
    kb->lastInputMs = nowMs();
    gKb = kb;
    thread_t thread = nullptr;
    if (kernel_thread_start(keyboardThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fail(8, -12);
}
