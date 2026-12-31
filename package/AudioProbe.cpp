// SPDX-License-Identifier: BSD-2-Clause-Patent
// Speaker playback on the sheng board (boot argument audio, bits: 1 serve, 2 play a test tone first, 4 bring up the microphone
// path, 8 press the power button once at 150 s for the lock sound; needs adsp=2). One kernel thread brings the path up in order:
//   1  pass-through stream mapping in the apps SMMU for the DSP's audio streams, and the DSP's period buffers
//   2  pins: secondary MI2S to the LPASS function, the two amplifier I2C buses, the shared amplifier reset (low 2 ms, then high)
//   3  QUP clocks and the two GENI I2C engines (QUP1 SE5, QUP2 SE0) at 400 kHz from the 19.2 MHz DFS level
//   4  the six CS35L43 amplifiers: identity and configuration (ShengCs35l43.c)
//   5  the audio DSP: "adsp_apps" packet router channel, framework readiness, speaker device and playback stream graphs
//      (ShengAudioReach.c), buffer mapping
//   6  the audio service (ShengAudioService.cpp) that iOS's audio server plug-in opens; with audio=2 a 750 Hz test tone plays first
//      for audio-tone-ms (default 1500), attenuated by audio-atten dB (default 30)
// Then the thread serves the plug-in: on start it powers the amplifiers up, prepares and starts both graphs and queues periods
// at the DSP, each copied from the shared playback ring (ShengAudioAbi.h) as the previous one returns; on stop it stops
// the graphs and powers the amplifiers down. Once the microphone test passed, input requests start and stop the capture graphs the same
// way, and each returned capture period is copied into the shared capture ring. Waiting happens only on this thread: the DSP thread's
// callbacks copy each answer into a ring and wake it.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/sched.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "AppsSmmuLock.h"
#include <string.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "ShengAudioStream.h"
#include "ShengAudioOob.h"
#include "ShengCs35l43.h"
#include "ShengCs35Halo.h"
#include "ShengStockFallbackEq.h"
#include "GeniI2c.h"
#include "TouchBoard.h"
#include "SmmuBypass.h"
#include "QcomRpmh.h"
#include "ShengAudioAbi.h"
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
#include "NativeIOA2Audio.h"
#endif
}
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// osfmk/kern/sched.h and bsd/sys/param.h (via RootDomain.h) both define MAXPRI.
#undef MAXPRI
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_audio_service_static_init(void) __asm__("__GLOBAL__sub_I_ShengAudioService.cpp");
extern "C" void sheng_audio_service_start(void);
extern "C" kern_return_t kernel_thread_start_priority(thread_continue_t, void *, integer_t, thread_t *);
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) __attribute__((weak_import));

extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));
// [0] stage (see the list above, x10 for sub-steps, 60 serving; negative: the step that failed), [1] last DSP status, [2] DSP
// answers, [3] buffer map handle, [4] periods sent, [5] periods returned, [6] amplifiers identified (bit per amplifier),
// [7] amplifiers with the PLL locked, [8] amplifiers reporting errors, [9] SMMU result (bit per stream, or an error code << 8),
// [10] bus 0 engine (proto << 24 | clock config), [11] bus 1 engine, [12] last opcode received, [13] I2C failures,
// [14] output starts | stops << 16, [15] ms from start to serving
extern "C" {volatile int32_t native_audio_stats[16];}
extern "C" {volatile int32_t native_audio_passed;}   // buffer answers command() passed on to handle()
// Per amplifier: device id, revision, EINT1, EINT2 while playing.
extern "C" {volatile uint32_t native_audio_amps[CS35_AMPS][4];}
// The microphone path (audio bit 2, after the speaker graphs): [0] stage (positive progress, negative the step that failed), [1] last PRM
// status, [2] codec rail (bit 0 found, bit 1 voted), [3] TX SoundWire master version, [4] its link status, [5] device status register
// (2 bits per device number), [6] device 1 id bytes 5..4 | 3..0 low word, [7] high word, [8] the codec's efuse register, [9] its chip
// id registers, [10] TX macro MCLK control, [11] VA macro MCLK control, [12] master interrupt status, [13] component parameters,
// [14] reads that timed out, [15] ms the stage took
extern "C" {volatile int32_t native_mic_stats[16];}
// After the TX master start: TX macro 0x0/0x4/0x8/0x90, VA macro 0x0/0x4/0x80, master 0x4/0x18/0x1044/0x104c/0x5060/0x5064/0x5000, the TX
// SoundWire clock pin configuration, the slew register
extern "C" {volatile uint32_t native_mic_regs[16];}
extern "C" {volatile uint64_t native_audio_pa;}   // the DSP period buffer
extern "C" {
volatile uint32_t sheng_audio_mic_active;   // 1 while microphone capture stream is active
volatile uint32_t sheng_audio_muted;        // 1 while HAL output mute control is active
void sheng_led_refresh(void) __attribute__((weak_import));
void sheng_kb_mic_led_sync(void) __attribute__((weak_import));
}

namespace {
constexpr uint32_t kAudioOutputMuted = 1u << 4;   // matches ShengAudioPlugIn.c kShengAudioOutputMuted in ShengAudioControl::state
constexpr uint32_t kIntentSize = GPR_MAX_PACKET, kIntentCount = 20, kRing = 16, kMessage = GPR_MAX_PACKET;
constexpr uint32_t kPort = 0x2001;                   // our GPR port; every answer comes back to it
constexpr uint32_t kRate = SHENG_AUDIO_RATE, kChannels = SHENG_AUDIO_OUT_CHANNELS, kMaxPeriodFrames = SHENG_AUDIO_PERIOD_FRAMES;
constexpr uint32_t kMaxPeriodBytes = kMaxPeriodFrames * kChannels * 2, kSlots = 8, kBufferBytes = 64 * 1024, kRingFrames = SHENG_AUDIO_RING_FRAMES;
// With the macOS host clock locked to 24 MHz, CoreAudio uses 6 ms output and 5 ms input safety offsets.
// Playback and capture share one period. At 48 kHz a 1 ms mono S16 slot is 96 bytes,
// so every other read starts off the Hexagon shared-memory endpoint's 64-byte boundary.
// A 2 ms slot is 192 bytes. Stereo playback alone already has this stride at 1 ms.
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
constexpr uint32_t kDefaultPeriodMs = 1, kDefaultMicPeriodMs = 2;
constexpr uint32_t kDefaultInFlight = 2, kDefaultLeadMs = 6, kDefaultInLeadMs = 5;
#else
constexpr uint32_t kDefaultPeriodMs = 10, kDefaultMicPeriodMs = kDefaultPeriodMs;
constexpr uint32_t kDefaultInFlight = 4, kDefaultLeadMs = 300, kDefaultInLeadMs = 20;
#endif
constexpr uint32_t kKeepMs = 5000;
// Capture periods (mono) live in the second half of the DSP buffer; the microphone graphs start in this order and stop in reverse.
constexpr uint32_t kMaxCapBytes = kMaxPeriodFrames * 2, kCapOffset = 32 * 1024, kCapSlots = 8;
constexpr uint32_t kCfgOffset = 16 * 1024, kCfgBytes = 16 * 1024;
static_assert(kCapOffset % 64 == 0 && (kDefaultMicPeriodMs * (kRate / 1000u) * sizeof(int16_t)) % 64 == 0,
              "Default microphone slots must start on Hexagon cache lines");
static_assert(kMaxPeriodBytes * kSlots <= kCfgOffset && kCfgOffset + kCfgBytes <= kCapOffset &&
              kCapOffset + kMaxCapBytes * kCapSlots <= kBufferBytes, "DSP ranges overlap");
const uint32_t kMicUp[2] = {AR_SG_MIC, AR_SG_CAPTURE}, kMicDown[2] = {AR_SG_CAPTURE, AR_SG_MIC};
constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSmmu = 0x15000000ULL;
constexpr uint64_t kSe[2] = {0x00a94000ULL, 0x00880000ULL};
// GCC (gcc-sm8550.c): vote registers and bits, branch halt registers, the engines' DFS clock sources.
constexpr uint32_t kVote1 = 0x52008, kVote1Bits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 27);
constexpr uint32_t kVote2 = 0x52010, kVote2Bits = 0x1fu;
constexpr uint32_t kHalts[] = {0x2327c, 0x23280, 0x23284, 0x23294, 0x1861c, 0x233cc, 0x233d0, 0x233d4, 0x23004, 0x1e004};
constexpr uint32_t kRcg[2] = {0x18628, 0x1e010};
// TLMM pins: secondary MI2S (function 1, 8 mA), I2C (function 2, pull-up), amplifier reset.
constexpr unsigned kI2sPins[] = {121, 122, 123, 124}, kI2cPins[] = {52, 53, 0, 1}, kResetPin = 90;
constexpr uint16_t kStreams[] = {0x1001, 0x1081, 0x1061};
// GENI I2C at 400 kHz from 19.2 MHz (i2c-qcom-geni.c): divider 2, high 5, low 11, cycle 22.
constexpr uint32_t kSclCounters = 5u << 20 | 11u << 10 | 22u, kClkCfg = 2u << 4 | 1u;
const int16_t kSine[64] = {0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212, 0, -3212, -6393, -9512,
    -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609, -32767, -32609, -32137, -31356, -30273,
    -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212};

struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};
bool mapRegion(uint64_t phys, uint64_t length, Region &region, IOOptionBits cache = kIOMapInhibitCache) {
    const uint64_t granule = PAGE_SIZE;
    const uint64_t offset = phys & (granule - 1u);
    const uint64_t span = (length + offset + granule - 1u) & ~(granule - 1u);
    IODeviceMemory *memory = IODeviceMemory::withRange(phys - offset, span);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | cache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress() + offset) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void cacheClean(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len; a < end; a += line)
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
uint32_t smmuRd(void *ctx, unsigned o) {return rd32(reinterpret_cast<uintptr_t>(ctx), o);}
void smmuWr(void *ctx, unsigned o, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(ctx), o, v);}
int32_t smmuErrorCode(const char *e) {
    static const char *const names[] = {"SMMU AArch64 stage 1 unsupported", "DMA exceeds SMMU address width", "unsupported SMMU geometry",
        "conflicting stream mapping", "reserved context bank is not a bypass bank", "no free stream-match group",
        "SMMU bypass bank readback", "SMMU stream context readback", "SMMU stream mapping readback", "no free context bank", "bad window",
        "SMMU window bank readback", "SMMU window stream readback"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (strcmp(e, names[i]) == 0) return static_cast<int32_t>(i) + 1;
    return 99;
}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void fail(int step) {native_audio_stats[0] = -step;}
void stage(int step) {native_audio_stats[0] = step;}

struct Audio {
    Region gccLow, gcc18, gcc1e, gcc23, gccVote, smmu, se[2];
    Region pins[16];
    unsigned pinCount;
    uintptr_t ampReset;
    GeniI2c bus[2];
    OSSharedPtr<IOBufferMemoryDescriptor> buffer;
    uint8_t *bufferVa;
    uint64_t bufferPa;
    Region low;
    uint64_t dspAddr;   // the buffer as the DSP takes it
    ShengAdspChannel *channel;
    IOLock *lock;
    IOSimpleLock *ringLock;
    // Allocated at runtime in sheng_audio_probe() (~24.6 KiB) to stay within macOS prelinked __DATA budget.
    struct RingSlot {uint32_t length; uint8_t data[kMessage];};
    RingSlot *ring;
    uint32_t ringHead, ringCount, token, handle, captureHandle, rxRejected, rxOverflow;
    volatile uint32_t up;
    uint32_t toneMs, atten, mode;
    uint32_t periodFrames, periodBytes, capBytes, inFlightMax, leadFrames, inLeadFrames;
    // The shared memory of the service (ShengAudioAbi.h).
    OSSharedPtr<IOBufferMemoryDescriptor> control, outRing, inRing;
    ShengAudioControl *ctl;
    int16_t *out;
    volatile uint32_t want;            // ShengAudioOutputRunning / ShengAudioInputRunning as the plug-in asks
    volatile uint32_t serving;         // the service accepts requests
    bool running, statusRead, tone;
    uint64_t next, done, first;        // playback periods: next to send, returned so far, the first of this run (all absolute)
    uint64_t stopAsked;                // ms when the plug-in stopped output; the path stays up kKeepMs longer
    uint32_t inFlight;
    // Capture for the plug-in's input stream, once the microphone test passed: periods read from the DSP land in the capture ring at
    // capPos, which advances by the frames each one carries (both directions share one clock); syncCapture moves it when the DSP's clock
    // drifts from the host's.
    int16_t *in;
    bool micReady, capturing;
    uint64_t capNext, capDone, capPos;   // capture periods asked and returned; the timeline frame the next captured sample goes to
    uint32_t capInFlight;
    ArStream playback, capture;
    ArOobLease configuration;
    bool outputFault, inputFault, outputBlocked, inputBlocked;
    bool legacyGraphs, stockGraphs;
    bool priming, stockDapEnabled, outputMapUncertain, inputMapUncertain;
    bool micHardwareReady, micSuspended;
    uint32_t micGraphMask, inputRecoveryAttempts;
    Cs35HaloRuntime *ampRuntime;
    ShengFbEqState legacyEq;
    uint32_t recoveryAttempts;
    uint64_t ampProgress;
    uint64_t outputProgress, inputProgress, outputRetry, inputRetry;
    volatile uint32_t wakeSeq, sleepRequested, sleepSeq, sleepAcked;
    bool hwMuted, wasSleeping;
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    NativeIOA2SharedState *ioa2;
    uint64_t ioa2OutPos;
#endif
};
// Allocated at runtime in sheng_audio_probe() (~20.7 KiB) to stay within macOS prelinked __DATA budget.
Audio *gAudioStorage;
#define gAudio (*gAudioStorage)

// DSP thread: copy and wake, nothing else.
void dspState(void *, int up) {
    __atomic_store_n(&gAudio.up, up ? 1u : 0u, __ATOMIC_RELEASE);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
void dspReceive(void *, const uint8_t *data, uint32_t length) {
    IOSimpleLockLock(gAudio.ringLock);
    if (!data || length < GPR_HEADER_BYTES || length > kMessage) {
        __atomic_fetch_add(&gAudio.rxRejected, 1u, __ATOMIC_RELAXED);
    } else if (gAudio.ring && gAudio.ringCount < kRing) {
        auto &slot = gAudio.ring[(gAudio.ringHead + gAudio.ringCount) % kRing];
        slot.length = length;
        memcpy(slot.data, data, length);
        gAudio.ringCount++;
    } else {
        __atomic_fetch_add(&gAudio.rxOverflow, 1u, __ATOMIC_RELAXED);
    }
    IOSimpleLockUnlock(gAudio.ringLock);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
// The next answer, waiting up to ms; false on timeout.
bool nextAnswer(ArAnswer &a, uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (nowMs() < end) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ring && gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = (int32_t)a.opcode;
            return true;
        }
        const uint64_t now = nowMs();
        if (now >= end) return false;
        uint64_t deadline;
        clock_interval_to_deadline((uint32_t)(end - now), kMillisecondScale, &deadline);
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount) IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        IOLockUnlock(gAudio.lock);
    }
    return false;
}
void wakeAudioLoop() {
    if (!gAudioStorage || !gAudio.lock) return;
    IOLockLock(gAudio.lock);
    __atomic_add_fetch(&gAudio.wakeSeq, 1u, __ATOMIC_ACQ_REL);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
    IOLockUnlock(gAudio.lock);
}
// Like nextAnswer, but returns immediately when wakeAudioLoop() signals a state/sleep change.
bool nextServeAnswer(ArAnswer &a, uint32_t ms) {
    const uint32_t seenWake = __atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE);
    const uint64_t end = nowMs() + ms;
    while (nowMs() < end) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ring && gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = (int32_t)a.opcode;
            return true;
        }
        if (__atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE) != seenWake) return false;
        const uint64_t now = nowMs();
        if (now >= end) return false;
        uint64_t deadline;
        clock_interval_to_deadline((uint32_t)(end - now), kMillisecondScale, &deadline);
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount && __atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE) == seenWake)
            IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        IOLockUnlock(gAudio.lock);
    }
    return false;
}
void setMicActive(bool active) {
    const uint32_t next = active ? 1u : 0u;
    if (__atomic_exchange_n(&sheng_audio_mic_active, next, __ATOMIC_ACQ_REL) != next) {
        if (sheng_led_refresh) sheng_led_refresh();
        if (sheng_kb_mic_led_sync) sheng_kb_mic_led_sync();
    }
}
// Exhaustion is terminal for this boot: no token can alias a late reply.
uint32_t nextToken() {return gAudio.token == UINT32_MAX ? 0 : ++gAudio.token;}
bool send(const uint8_t *packet, uint32_t length) {
    GprPacket request;
    return gpr_decode(packet, length, &request) == GprOk && request.token &&
        sheng_adsp_send(gAudio.channel, packet, length) == 0;
}
// Sends an APM command and waits for its basic result (or, for the map, the handle).
// Buffer answers that arrive while a command waits for its result belong to the running streams: once the service runs they go to handle()
// ([audio-sync] passed=). Dropping them (until i537) left inFlight / capInFlight counting buffers the DSP had returned, so every graph
// command during playback or capture shrank the DSP's queue until the stream starved: the stutter of playback and recordings.
void handle(const ArAnswer &a);
bool exchange(uint32_t length, const uint8_t *packet, uint32_t opcode, ArAnswer &a, bool *answered = nullptr) {
    if (answered) *answered = false;
    const uint32_t response = opcode == AR_OP_MEM_MAP ? AR_OP_MEM_MAP_DONE :
        opcode == AR_OP_PRM_REQUEST ? AR_OP_PRM_REQUEST_DONE : opcode == AR_OP_PRM_RELEASE ? AR_OP_PRM_RELEASE_DONE :
        opcode == AR_OP_GET_CFG ? AR_OP_GET_CFG_DONE : GPR_OP_BASIC_RESULT;
    GprCommand expected;
    GprPacket request;
    if (gpr_command_init(&expected, packet, length, response) != GprOk ||
        gpr_decode(packet, length, &request) != GprOk || request.opcode != opcode) {
        native_audio_stats[1] = -61;
        return false;
    }
    if (!send(packet, length)) return false;
    const uint64_t end = nowMs() + 2000;
    for (;;) {
        const uint64_t now = nowMs();
        if (now >= end || !nextAnswer(a, (uint32_t)(end - now))) break;
        const int matched = ar_answer_matches(&expected, &a);
        if (matched) {
            if (opcode == AR_OP_PRM_REQUEST || opcode == AR_OP_PRM_RELEASE) native_mic_stats[1] = (int32_t)a.status;
            native_audio_stats[1] = (int32_t)a.status;
            if (a.status) {if (answered) *answered = true; return false;}
            // A successful basic acknowledgement does not contain a map handle or GET/PRM result.
            if (matched == 2 && response != GPR_OP_BASIC_RESULT) continue;
            if (answered) *answered = true;
            if (opcode == AR_OP_MEM_MAP) native_audio_stats[3] = (int32_t)a.handle;
            return true;
        }
        if (gAudio.serving && a.opcode == GPR_OP_BASIC_RESULT && a.status) handle(a);
        if (gAudio.serving && (a.opcode == AR_OP_WRITE_DONE || a.opcode == AR_OP_READ_DONE) &&
            a.src_domain == GPR_DOMAIN_ADSP && a.dst_domain == GPR_DOMAIN_APPS && a.dst_port == kPort &&
            a.src_port == (a.opcode == AR_OP_WRITE_DONE ? gAudio.playback.endpoint : gAudio.capture.endpoint)) {
            handle(a);
            native_audio_passed = native_audio_passed + 1;
        }
    }
    native_audio_stats[1] = -60;
    return false;
}
bool command(uint32_t length, const uint8_t *packet, uint32_t opcode) {
    ArAnswer a;
    const bool ok = exchange(length, packet, opcode, a);
    if (ok && opcode == AR_OP_MEM_MAP) gAudio.handle = a.handle;
    return ok;
}

uint32_t captureMapHandle() {return native_stock_audio.available ? gAudio.captureHandle : gAudio.handle;}
bool mapCaptureBuffer() {
    if (!native_stock_audio.available) return gAudio.handle != 0;
    if (gAudio.captureHandle) return true;
    if (gAudio.inputMapUncertain) return false;
    uint8_t packet[GPR_MAX_PACKET];
    ArAnswer answer;
    bool answered = false;
    gAudio.inputMapUncertain = true;
    if (!exchange(ar_map(packet, sizeof packet, kPort, nextToken(), gAudio.dspAddr + kCapOffset,
                         kBufferBytes - kCapOffset), packet, AR_OP_MEM_MAP, answer, &answered)) {
        if (answered && answer.status) gAudio.inputMapUncertain = false;
        gAudio.inputBlocked = true; return false;
    }
    gAudio.captureHandle = answer.handle;
    gAudio.inputMapUncertain = !answer.handle;
    return gAudio.captureHandle != 0;
}

// One complete stock GRAPH_OPEN or SET_CFG payload. This stays separate from
// PCM slots. Never recycle the range after an unacknowledged command.
bool stockCommand(uint32_t opcode, const uint8_t *payload, uint32_t bytes) {
    if (!gAudio.up || !gAudio.handle || !gAudio.bufferVa || bytes > kCfgBytes ||
        !ar_oob_parameters(payload, bytes)) return false;
    uint8_t packet[GPR_MAX_PACKET];
    const uint32_t length = ar_oob_command(packet, sizeof packet, kPort, nextToken(), opcode,
        gAudio.dspAddr + kCfgOffset, gAudio.handle, bytes);
    if (!length || !ar_oob_begin(&gAudio.configuration, packet, length)) return false;
    gAudio.configuration.bytes = bytes;
    uint8_t *scratch = gAudio.bufferVa + kCfgOffset;
    memcpy(scratch, payload, bytes);
    cacheClean(scratch, bytes);
    ArAnswer answer;
    bool answered = false;
    const bool ok = exchange(length, packet, opcode, answer, &answered);
    if (!answered || !ar_oob_terminal(&gAudio.configuration, &answer)) {
        gAudio.configuration.poisoned = 1;
        gAudio.outputBlocked = true;
        return false;
    }
    // The low buffer is mapped normal non-cacheable (kIOMapWriteCombine).
    __asm__ volatile("dsb sy" ::: "memory");
    return ok && ar_oob_response(payload, scratch, bytes);
}

int queryModuleVersion(uint32_t module, ArModuleVersion &version) {
    memset(&version, 0, sizeof version);
    uint8_t packet[GPR_MAX_PACKET];
    ArAnswer answer;
    bool answered = false;
    const uint32_t length = ar_amdb_module_version(packet, sizeof packet, kPort, nextToken(), module);
    if (!exchange(length, packet, AR_OP_GET_CFG, answer, &answered) && !answered) return ArModuleQueryFailed;
    if (answer.opcode == GPR_OP_BASIC_RESULT) {
        version.response_status = answer.status;
        version.response_valid = 1;
        return ArModuleQueryFailed;
    }
    return ar_amdb_version_result(&answer, module, &version);
}

void probeAudioModules() {
    IOLog("[audio-stock] inputs=%u subgraphs=%u firmware-regions=%u activated=0\n",
        native_stock_audio.available, native_stock_audio.subgraph_count, native_stock_audio.firmware_count);
    // An existing PCM module tests the query interface; its presence is not DAP qualification.
    ArModuleVersion version;
    const int result = queryModuleVersion(AR_MOD_PCM_CNV, version);
    IOLog("[audio-amdb] mid=0x%x result=%d response=0x%x param=0x%x error=0x%x response-valid=%u param-valid=%u module-valid=%u present=%u version=%u.%u rx-rejected=%u rx-full=%u\n",
        AR_MOD_PCM_CNV, result, version.response_status, version.parameter_error, version.error_code,
        version.response_valid, version.parameter_valid, version.module_valid, version.is_present, version.major, version.minor,
        __atomic_load_n(&gAudio.rxRejected, __ATOMIC_RELAXED), __atomic_load_n(&gAudio.rxOverflow, __ATOMIC_RELAXED));
    // Forte.acdb TMLU tag 0xc00000db resolves through TMDE to this algorithm MID in five subgraphs.
    constexpr uint32_t dapModule = 0x100108dbu;
    const int dapResult = queryModuleVersion(dapModule, version);
    IOLog("[audio-dap] mid=0x%x query=%d response=0x%x param=0x%x error=0x%x response-valid=%u param-valid=%u module-valid=%u present=%u version=%u.%u configured=0 enabled=0 phase=before-route-selection generic-effects=retired\n",
        dapModule, dapResult, version.response_status, version.parameter_error, version.error_code,
        version.response_valid, version.parameter_valid, version.module_valid, version.is_present, version.major, version.minor);
}

// One I2C transfer on bus b, waiting by polling (20 us steps, 20 ms per stage of the timeout ladder).
bool transfer(unsigned b, uint8_t address, const Cs35Action &act, uint32_t *value) {
    GeniI2c &g = gAudio.bus[b];
    g.address = address;
    const int started = act.read_length ? geni_i2c_start_read_bytes(&g, act.bytes, act.length, act.read_length)
                                        : geni_i2c_start_write_bytes(&g, act.bytes, act.length);
    if (started) return false;
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) {if (value) *value = cs35_wire_value(g.rx); return true;}
            if (r == GeniFailed) {native_audio_stats[13] = native_audio_stats[13] + 1; return false;}
            IODelay(20);
        }
        const int r = geni_i2c_timeout(&g);
        if (r != GeniPending) break;
        --stageLeft;
    }
    native_audio_stats[13] = native_audio_stats[13] + 1;
    return false;
}
// Runs a program on one amplifier; false on the first failed transfer.
void pumpStockPlayback();
bool runProgram(unsigned amp, const Cs35Step *steps, unsigned count, Cs35Run &run) {
    const unsigned b = amp / 3;
    const uint8_t address = (uint8_t)(0x40 + amp % 3);
    cs35_run_start(&run, steps, count);
    for (;;) {
        Cs35Action act;
        const int k = cs35_run_next(&run, &act);
        if (k == Cs35Finished) return true;
        if (k == Cs35Wait) {IOSleep(act.delay_ms); if (native_stock_audio.available) pumpStockPlayback(); continue;}
        uint32_t value = 0;
        if (!transfer(b, address, act, &value)) return false;
        cs35_run_result(&run, value);
        if (native_stock_audio.available) pumpStockPlayback();
    }
}

// Firmware transactions use GENI's buffered path; memory is owned by this
// synchronous audio thread until completion or the complete abort ladder.
void pumpStockPlayback();
bool haloTransfer(unsigned amp, uint32_t reg, uint8_t *data, uint32_t bytes, bool read) {
    if (amp >= CS35_AMPS || !data || !bytes || bytes > CS35_HALO_TRANSFER_BYTES || (reg & 3) || (bytes & 3)) return false;
    uint8_t wire[4 + CS35_HALO_TRANSFER_BYTES];
    wire[0] = (uint8_t)(reg >> 24); wire[1] = (uint8_t)(reg >> 16);
    wire[2] = (uint8_t)(reg >> 8); wire[3] = (uint8_t)reg;
    GeniI2c &bus = gAudio.bus[amp / 3];
    bus.address = (uint8_t)(0x40 + amp % 3);
    if (!read) memcpy(wire + 4, data, bytes);
    const int started = read ? geni_i2c_start_read_buffer(&bus, wire, 4, data, bytes) :
                               geni_i2c_start_write_buffer(&bus, wire, 4 + bytes);
    if (started) return false;
    for (unsigned stage = 0; stage < 3; ++stage) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int result = geni_i2c_poll(&bus);
            if (result == GeniDone) {pumpStockPlayback(); return true;}
            if (result == GeniFailed) {native_audio_stats[13] = native_audio_stats[13] + 1; return false;}
            IODelay(20);
        }
        if (geni_i2c_timeout(&bus) != GeniPending) break;
    }
    native_audio_stats[13] = native_audio_stats[13] + 1;
    return false;
}
int haloRead(void *context, uint32_t reg, uint8_t *data, uint32_t bytes) {
    return haloTransfer((unsigned)(uintptr_t)context, reg, data, bytes, true);
}
int haloWrite(void *context, uint32_t reg, const uint8_t *data, uint32_t bytes) {
    // haloTransfer copies write data into its owned wire buffer.
    return haloTransfer((unsigned)(uintptr_t)context, reg, const_cast<uint8_t *>(data), bytes, false);
}
// Core startup and state waits run with silent buffers queued. Keep consuming
// their completions while all six amps qualify; no user PCM is submitted yet.
void pumpStockPlayback() {
    if (!gAudio.running && !(gAudio.serving && gAudio.capturing)) return;
    ArAnswer answer;
    for (unsigned n = 0; n < kRing; ++n) {
        if (!nextAnswer(answer, 1)) break;
        handle(answer);
    }
}
void haloDelay(void *, uint32_t ms) {
    for (uint32_t i = 0; i < ms; ++i) {IOSleep(1); pumpStockPlayback();}
}
bool shutdownStockAmps() {
    bool stopped = true;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (!cs35_halo_shutdown(&io, &gAudio.ampRuntime[amp])) stopped = false;
    }
    if (!stopped) gAudio.outputBlocked = true;
    return stopped;
}
bool prepareStockAmps() {
    if (gAudio.running || native_audio_stats[6] != 63 || !native_stock_audio.available) return false;
    bool loaded = true;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const uint32_t phase = gAudio.ampRuntime[amp].phase;
        if (phase != Cs35HaloIdle && phase != Cs35HaloLoaded && phase != Cs35HaloRunning) {
            gAudio.outputBlocked = true; return false;
        }
        if (phase == Cs35HaloIdle) loaded = false;
    }
    if (loaded) return true;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp)
        if (gAudio.ampRuntime[amp].phase != Cs35HaloIdle) {gAudio.outputBlocked = true; return false;}
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35StockAmp &config = native_stock_audio.amps[amp];
        const unsigned count = cs35_stock_amp_program(steps, &config);
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (!count || !runProgram(amp, steps, count, run) ||
            !cs35_halo_load(&io, &native_stock_audio, amp, &gAudio.ampRuntime[amp])) {
            // All amps share reset. A partial programming failure cannot be
            // repaired by reusing one healthy neighbour or legacy playback.
            gAudio.outputBlocked = true;
            shutdownStockAmps();
            return false;
        }
    }
    return true; // firmware loaded on all six; cores/output remain disabled
}

void stockFault(uint32_t stage, uint32_t amp = UINT32_MAX) {
    if (!gAudio.ctl || !native_stock_audio.available) return;
    auto *f = reinterpret_cast<ShengAudioFault *>(reinterpret_cast<uint8_t *>(gAudio.ctl) + SHENG_AUDIO_FAULT_OFFSET);
    if (__atomic_load_n(&f->magic, __ATOMIC_ACQUIRE)) return;
    f->stage=stage; f->amp=amp;
    if (amp<CS35_AMPS) {
        const auto &r=gAudio.ampRuntime[amp];
        f->phase=r.phase==Cs35HaloPoisoned?r.fault_phase:r.phase; f->reg=r.fault_reg; f->value=r.fault_value; f->io=r.fault_io;
        for (unsigned i=0;i<24;++i) f->hardware[i]=r.fault_hw[i];
    }
    f->dsp_status=(uint32_t)native_audio_stats[1]; f->done_periods=(uint32_t)(gAudio.done-gAudio.first);
    f->in_flight=gAudio.inFlight; f->dsp_up=gAudio.up; f->recovery=gAudio.recoveryAttempts;
    __atomic_store_n(&f->magic, SHENG_AUDIO_FAULT_MAGIC, __ATOMIC_RELEASE);
    IOLog("[audio-fault] stage=%u amp=%u phase=%u reg=0x%x value=0x%x io=%u dsp=0x%x done=%u flight=%u up=%u recovery=%u\n",
        f->stage,f->amp,f->phase,f->reg,f->value,f->io,f->dsp_status,f->done_periods,f->in_flight,f->dsp_up,f->recovery);
}

bool playStockAmps() {
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        Cs35HaloRuntime &runtime = gAudio.ampRuntime[amp];
        if ((runtime.phase == Cs35HaloLoaded && !cs35_halo_start(&io, &runtime)) ||
            !cs35_halo_play(&io, &runtime) || gAudio.outputFault || !gAudio.up) {
            stockFault(6, amp); gAudio.outputFault = true; gAudio.outputBlocked = true; shutdownStockAmps(); return false;
        }
        pumpStockPlayback();
    }
    return true;
}
bool outputStockAmps() {
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (!cs35_halo_output(&io, &gAudio.ampRuntime[amp]) || gAudio.outputFault || !gAudio.up) {
            stockFault(8, amp); gAudio.outputFault = true; gAudio.outputBlocked = true; shutdownStockAmps(); return false;
        }
        pumpStockPlayback();
    }
    gAudio.ampProgress = nowMs();
    return true;
}
bool muteStockAmps() {
    bool ok = true;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (gAudio.ampRuntime[amp].phase == Cs35HaloAudible &&
            !cs35_halo_mute(&io, &gAudio.ampRuntime[amp])) ok = false;
        if (gAudio.ampRuntime[amp].phase == Cs35HaloPoisoned) ok = false;
    }
    if (!ok) {gAudio.outputFault = true; gAudio.outputBlocked = true; shutdownStockAmps();}
    return ok;
}
bool unmuteStockAmps() {
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (gAudio.ampRuntime[amp].phase == Cs35HaloPlaying &&
            (!cs35_halo_output(&io, &gAudio.ampRuntime[amp]) || gAudio.outputFault || !gAudio.up)) {
            stockFault(8, amp); gAudio.outputFault = true; gAudio.outputBlocked = true; shutdownStockAmps(); return false;
        }
        pumpStockPlayback();
    }
    gAudio.ampProgress = nowMs();
    return true;
}
bool pauseStockAmps() {
    bool ok = true;
    // Mute every output before waiting on a mailbox for any one amplifier.
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        const uint32_t phase = gAudio.ampRuntime[amp].phase;
        if ((phase == Cs35HaloPlaying || phase == Cs35HaloAudible) &&
            !cs35_halo_mute(&io, &gAudio.ampRuntime[amp])) ok = false;
    }
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (gAudio.ampRuntime[amp].phase == Cs35HaloPlaying &&
            !cs35_halo_pause(&io, &gAudio.ampRuntime[amp])) ok = false;
        if (gAudio.ampRuntime[amp].phase == Cs35HaloPoisoned) ok = false;
    }
    if (!ok) {gAudio.outputBlocked = true; shutdownStockAmps();}
    return ok;
}
bool checkStockAmps() {
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35HaloIo io = {reinterpret_cast<void *>((uintptr_t)amp), haloRead, haloWrite, haloDelay};
        if (!cs35_halo_check(&io, &gAudio.ampRuntime[amp])) {
            stockFault(9, amp); gAudio.outputFault = true; gAudio.outputBlocked = true; shutdownStockAmps(); return false;
        }
        pumpStockPlayback();
    }
    gAudio.ampProgress = nowMs();
    return true;
}

// The DSP's audio streams in pass-through (the bypass bank the storage and touch drivers share). Programming a translating context for
// them reset the board every time (i496 to i502, whatever bank or table): the hypervisor does not let the kernel translate them.
bool setupSmmu() {
    if (!mapRegion(kSmmu, TB_APPS_SMMU_SIZE, gAudio.smmu)) return false;
    struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) return false;
    int32_t result = 0;
    for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], gAudio.bufferPa, kBufferBytes);
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
        if (!e) result |= 1 << i;
        else if (!(result >> 8)) result |= smmuErrorCode(e) << 8;
    }
    native_audio_stats[9] = result;
    return (result & 1) != 0;
}

// The DSP takes 32-bit buffer addresses (its client hands it 32-bit IOVAs; i491 to i495: a buffer above 4 GiB was refused with status 1),
// and every page the kernel owns lies above 4 GiB. The buffer is 64 KiB of low DRAM the UEFI memory map leaves conventional and nothing
// uses after boot (the gap 0xCCF80000 to 0xD8000000; audio-pa moves it), mapped write-combined (normal non-cacheable: memset and
// memcpy need normal memory). The DSP takes it as address | stream index << 32: index 1 of the audio streams (0x1001 & 0xf), as its
// client sends it; i491 to i495 sent a 36-bit address, whose upper word the DSP read as stream 8 and refused with status 1.
constexpr uint64_t kLowBuffer = 0xd0000000ULL;
bool setupBuffer() {
    uint64_t pa = kLowBuffer;
    PE_parse_boot_argn("audio-pa", &pa, sizeof pa);
    if ((pa & 0xfff) || pa + kBufferBytes > 0x100000000ULL || !mapRegion(pa, kBufferBytes, gAudio.low, kIOMapWriteCombineCache)) return false;
    gAudio.bufferPa = pa;
    gAudio.dspAddr = pa | 1ull << 32;
    gAudio.bufferVa = reinterpret_cast<uint8_t *>(gAudio.low.va);
    native_audio_pa = gAudio.bufferPa;
    memset(gAudio.bufferVa, 0, kBufferBytes);
    return true;
}

bool setupPins() {
    auto pin = [](unsigned gpio) -> uintptr_t {
        if (gAudio.pinCount >= 16 || !mapRegion(kTlmm + tb_tlmm_ctl(gpio), 0x1000, gAudio.pins[gAudio.pinCount])) return 0;
        return gAudio.pins[gAudio.pinCount++].va;
    };
    for (unsigned g : kI2sPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 1u << 2 | 3u << 6);}
    for (unsigned g : kI2cPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 2u << 2 | 0u << 6 | 3u);}
    uintptr_t reset = pin(kResetPin);
    if (!reset) return false;
    gAudio.ampReset = reset;
    wr32(reset, 4, 0);                       // output low
    wr32(reset, 0, 1u << 9);                 // GPIO, output enabled, 2 mA, no pull
    IOSleep(2);
    wr32(reset, 4, 1u << 1);                 // release
    IOSleep(3);
    return true;
}

bool setupClocks() {
    if (!mapRegion(kGcc, 0x1000, gAudio.gccLow) || !mapRegion(kGcc + 0x18000, 0x1000, gAudio.gcc18) ||
        !mapRegion(kGcc + 0x1e000, 0x1000, gAudio.gcc1e) || !mapRegion(kGcc + 0x23000, 0x1000, gAudio.gcc23) ||
        !mapRegion(kGcc + 0x52000, 0x1000, gAudio.gccVote)) return false;
    wr32(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(gAudio.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    wr32(gAudio.gccVote.va, kVote1 & 0xfff, rd32(gAudio.gccVote.va, kVote1 & 0xfff) | kVote1Bits);
    if (sm8550_gcc_update32) {
        if (!sm8550_gcc_update32(reinterpret_cast<volatile uint32_t *>(gAudio.gccVote.va + (kVote2 & 0xfff)),0,kVote2Bits)) return false;
    } else wr32(gAudio.gccVote.va, kVote2 & 0xfff, rd32(gAudio.gccVote.va, kVote2 & 0xfff) | kVote2Bits);
    auto halt = [](uint32_t reg) -> uint32_t {
        const uintptr_t page = (reg >> 12) == 0x18 ? gAudio.gcc18.va : (reg >> 12) == 0x1e ? gAudio.gcc1e.va : gAudio.gcc23.va;
        return rd32(page, reg & 0xfff);
    };
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        for (uint32_t reg : kHalts) {const uint32_t v = halt(reg); if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) ok = false;}
        if (!ok) IODelay(10);
    }
    return ok;   // never touch an engine without running clocks
}

// Brings one engine to I2C at 400 kHz if the boot loader left it unconfigured, then hands it to the transfer core.
bool setupBus(unsigned b) {
    if (!mapRegion(kSe[b], TB_SE_SIZE, gAudio.se[b])) return false;
    const uintptr_t se = gAudio.se[b].va;
    const uintptr_t rcg = (b == 0 ? gAudio.gcc18.va : gAudio.gcc1e.va) + (kRcg[b] & 0xfff);
    unsigned level = 0xff;
    for (unsigned l = 0; l < TB_DFS_LEVELS && level == 0xff; ++l) {
        const uint64_t hz = tb_dfs_level_hz(rd32(rcg, TB_RCG_PERF_CFG(l)), rd32(rcg, TB_RCG_PERF_M(l)), rd32(rcg, TB_RCG_PERF_N(l)));
        if (hz == 19200000ULL) level = l;
    }
    const uint32_t proto = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_audio_stats[10 + b] = (int32_t)(proto << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (proto != GENI_PROTO_I2C) return false;
    if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) {
        if (level == 0xff) return false;
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);             // clock gating controls on
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);            // DMA clock gating controls on
        wr32(se, 0x24, 0x7fu);                              // default output control
        wr32(se, 0x20, 1u);                                 // force default
        wr32(se, 0xe18, 0);                                 // no GSI events
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, kClkCfg);
        wr32(se, GENI_SCL_COUNTERS, kSclCounters);
    }
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&gAudio.bus[b], &io, 0x40, &config)) return false;
    native_audio_stats[10 + b] = (int32_t)config;
    return true;
}

bool setupAmps() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    int32_t found = 0;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const unsigned n = native_stock_audio.available ?
            cs35_stock_amp_program(steps, &native_stock_audio.amps[amp]) : cs35_init_program_amp(steps, cs35_slot(amp), amp);
        if (!n || !runProgram(amp, steps, n, run) || !run.reads[0] || run.reads[0] == UINT32_MAX) continue;
        native_audio_amps[amp][0] = run.reads[0];
        native_audio_amps[amp][1] = run.reads[1];
        found |= 1 << amp;
    }
    native_audio_stats[6] = found;
    return native_stock_audio.available ? found == 63 : found != 0;
}

void readAmpStatus() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    int32_t locked = 0, errors = 0;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        if (!(native_audio_stats[6] & (1 << amp))) continue;
        const unsigned n = cs35_status_program(steps);
        if (!runProgram(amp, steps, n, run)) continue;
        native_audio_amps[amp][2] = run.reads[0];
        native_audio_amps[amp][3] = run.reads[1];
        if (run.reads[1] & CS35_EINT2_PLL_LOCK) locked |= 1 << amp;
        if (run.reads[0] & CS35_EINT1_ERRORS) errors |= 1 << amp;
    }
    native_audio_stats[7] = locked;
    native_audio_stats[8] = errors;
}

void powerDownAmps() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        if (!(native_audio_stats[6] & (1 << amp))) continue;
        runProgram(amp, steps, cs35_power_down_program(steps), run);
    }
}

bool waitUp(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (!__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) {
        if (nowMs() >= end) return false;
        IOSleep(10);
    }
    return true;
}

// Asks until the framework manager says ready (status 1), 100 ms apart, at most 100 times.
bool dspReady() {
    uint8_t b[GPR_MAX_PACKET];
    for (unsigned query = 0; query < 100; ++query) {
        const GprPacket q = {.dst_domain = GPR_DOMAIN_ADSP, .src_domain = GPR_DOMAIN_APPS, .src_port = kPort, .dst_port = GPR_PORT_APM,
                             .token = nextToken(), .opcode = GPR_OP_APM_GET_SPF_STATE};
        const uint32_t length = gpr_encode(b, sizeof b, &q, nullptr, 0);
        GprCommand expected;
        if (gpr_command_init(&expected, b, length, GPR_OP_APM_SPF_STATE) == GprOk && send(b, length)) {
            const uint64_t end = nowMs() + 1000;
            ArAnswer a;
            for (;;) {
                const uint64_t now = nowMs();
                if (now >= end || !nextAnswer(a, (uint32_t)(end - now))) break;
                const int matched = ar_answer_matches(&expected, &a);
                if (!matched) continue;
                native_audio_stats[1] = (int32_t)a.status;
                if (matched == 1) {if (a.status == 1) return true; break;}
                if (a.status) break;
            }
        }
        IOSleep(100);
    }
    fail(51);
    return false;
}

bool setupShared() {
    const IOOptionBits shared = static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    const size_t page = PAGE_SIZE;
    auto roundPage = [=](size_t bytes) { return (bytes + page - 1u) & ~(page - 1u); };
    const size_t ctlBytes = roundPage(4096u);
    const size_t outBytes = roundPage(kRingFrames * SHENG_AUDIO_OUT_CHANNELS * 2u);
    const size_t inBytes = roundPage(kRingFrames * SHENG_AUDIO_IN_CHANNELS * 2u);
    gAudio.control = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, ctlBytes, page), OSNoRetain);
    gAudio.outRing = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, outBytes, page), OSNoRetain);
    gAudio.inRing = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, inBytes, page), OSNoRetain);
    if (!gAudio.control || !gAudio.outRing || !gAudio.inRing) return false;
    gAudio.ctl = static_cast<ShengAudioControl *>(gAudio.control->getBytesNoCopy());
    gAudio.out = static_cast<int16_t *>(gAudio.outRing->getBytesNoCopy());
    gAudio.in = static_cast<int16_t *>(gAudio.inRing->getBytesNoCopy());
    memset(gAudio.ctl, 0, ctlBytes);
    memset(gAudio.out, 0, outBytes);
    memset(gAudio.in, 0, inBytes);
    mach_timebase_info_data_t tb;
    clock_timebase_info(&tb);
    ShengAudioControl *c = gAudio.ctl;
    c->rate = kRate; c->out_channels = SHENG_AUDIO_OUT_CHANNELS; c->in_channels = SHENG_AUDIO_IN_CHANNELS;
    c->period_frames = gAudio.periodFrames; c->ring_frames = kRingFrames;
    c->lead_frames = gAudio.leadFrames; c->in_lead_frames = gAudio.inLeadFrames;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    const uint32_t maxSafety = gAudio.leadFrames > gAudio.inLeadFrames ? gAudio.leadFrames : gAudio.inLeadFrames;
    c->zero_period_frames = maxSafety > 4096u ? kRingFrames : 8192u;
#else
    // iOS syncPlayback() can raise lead_frames dynamically up to 24000 frames; keep kRingFrames fixed to prevent period jumps.
    c->zero_period_frames = kRingFrames;
#endif
    // 128-bit: with the 19.2 MHz timer (timebase 625/12) 1e9 * 12 << 32 overflows 64 bits, which made the shared timeline run 3.5 times
    // too fast for the plug-in and the audio server (113.7 ticks per frame instead of 400): choppy playback and capture until i535.
    c->ticks_per_frame_q32 = (uint64_t)(((__uint128_t)1000000000ULL * tb.denom << 32) / ((uint64_t)kRate * tb.numer));
    c->out_anchor_host = mach_absolute_time();
    c->in_anchor_host = c->out_anchor_host;
    c->effects_mode = 0;
    c->volume_gain_q24 = 1u<<24;
    c->drift_min = 0x7fffffff;
    c->drift_max = -0x7fffffff;
    c->version = SHENG_AUDIO_VERSION;
    __atomic_store_n(&c->magic, SHENG_AUDIO_MAGIC, __ATOMIC_RELEASE);
    return true;
}

// [audio-service] peak=: the largest sample magnitude the plug-in's playback (low half) and capture (high half) carried; the boot's test
// tone is not counted.
extern "C" volatile int32_t native_audio_service[8];
void notePeak(const int16_t *p, uint32_t count, unsigned shift) {
    int32_t peak = 0;
    for (uint32_t i = 0; i < count; ++i) {const int32_t v = p[i] < 0 ? -p[i] : p[i]; if (v > peak) peak = v;}
    if (peak > 0x7fff) peak = 0x7fff;
    const uint32_t now = (uint32_t)native_audio_service[7], mine = (now >> shift) & 0xffffu;
    if ((uint32_t)peak > mine) native_audio_service[7] = (int32_t)((now & ~(0xffffu << shift)) | (uint32_t)peak << shift);
}

// The frame of the shared timeline that plays now.
uint64_t framesNow() {
    const uint64_t now = mach_absolute_time(), anchor = gAudio.ctl->out_anchor_host;
    return now > anchor ? (uint64_t)(((__uint128_t)(now - anchor) << 32) / gAudio.ctl->ticks_per_frame_q32) : 0;
}

// [audio-sync]: playback resyncs, the least and most drift of playback from its steady lead (frames), capture resyncs.
extern "C" {volatile int32_t native_audio_sync[5] = {0, 0x7fffffff, -0x7fffffff, 0, 0};}
// The DSP answers a buffer once it has copied it into its own queue, so the steady distance between the next period and the play position
// is whatever the run settles at (i534: 200 to 870 frames, not kInFlight periods). Each run takes it once the queue has filled; when the
// DSP's clock and the host's have drifted three periods from it, the next period is set back to it (one click).
int64_t gBaseLead, gBaseCapture;
int64_t driftLimit() {
    const int64_t three = 3 * (int64_t)gAudio.periodFrames;
    return three > 384 ? three : 384;
}
uint64_t settlePeriods() {
    const uint64_t minPeriods = 2ULL * gAudio.inFlightMax;
    const uint64_t fiftyMs = (50ULL * (kRate / 1000u) + gAudio.periodFrames - 1) / gAudio.periodFrames;
    return fiftyMs > minPeriods ? fiftyMs : minPeriods;
}
void syncPlayback() {
    const uint32_t pFrames = gAudio.periodFrames;
    const uint64_t now = framesNow(), played = gAudio.done - gAudio.first, settle = settlePeriods();
    const int64_t lead = (int64_t)(gAudio.next * pFrames) - (int64_t)now;
    if (played < settle) return;
    if (played == settle) {
        // Sample gBaseLead once the DSP pipeline has settled (~50 ms in), avoiding startup transient bias.
        gBaseLead = lead;
        native_audio_sync[4] = (int32_t)lead;
        gAudio.ctl->base_lead = (int32_t)lead;
#if !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
        const int64_t want = lead + 2 * (int64_t)pFrames;
        gAudio.ctl->lead_frames = (uint32_t)(want < (int64_t)gAudio.leadFrames ? gAudio.leadFrames : want > 24000 ? 24000 : want);
#endif
        return;
    }
    const int64_t drift = lead - gBaseLead;
    if (drift < native_audio_sync[1]) {native_audio_sync[1] = (int32_t)drift; gAudio.ctl->drift_min = (int32_t)drift;}
    if (drift > native_audio_sync[2]) {native_audio_sync[2] = (int32_t)drift; gAudio.ctl->drift_max = (int32_t)drift;}
    const int64_t limit = driftLimit();
    if (drift > limit || drift < -limit) {
        gAudio.next = (uint64_t)((int64_t)now + gBaseLead + pFrames / 2) / pFrames;
        native_audio_sync[0] = native_audio_sync[0] + 1;
        gAudio.ctl->play_resyncs = gAudio.ctl->play_resyncs + 1;
    }
}
// The same for capture: the distance between the capture position and the play position settles once per run; capPos follows when it
// drifts three periods from that.
void syncCapture() {
    const int64_t gap = (int64_t)framesNow() - (int64_t)gAudio.capPos;
    const uint64_t settle = settlePeriods();
    if (gAudio.capDone < settle) return;
    if (gAudio.capDone == settle) {
        gBaseCapture = gap;
        gAudio.ctl->base_capture = (int32_t)gap;
        return;
    }
    const int64_t limit = driftLimit();
    if (gap - gBaseCapture > limit || gBaseCapture - gap > limit) {
        gAudio.capPos = (uint64_t)((int64_t)gAudio.capPos + gap - gBaseCapture);
        native_audio_sync[3] = native_audio_sync[3] + 1;
        gAudio.ctl->cap_resyncs = gAudio.ctl->cap_resyncs + 1;
    }
}

// Sends period n (timeline frames n * periodFrames on) through a reserved free DSP slot. The ring is not a multiple
// of the period, so a period can wrap; outside the test tone the frames taken are cleared, so a frame the plug-in did not write in time
// plays as silence instead of what the ring held one turn earlier (i531: periods past the ring's end read beyond it).
bool submit(uint64_t n) {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t slot;
    if (gAudio.token == UINT32_MAX || !ar_stream_reserve(&gAudio.playback, nextToken(), &slot)) return false;
    const uint32_t pFrames = gAudio.periodFrames, pBytes = gAudio.periodBytes;
    int16_t *dst = reinterpret_cast<int16_t *>(gAudio.bufferVa + slot * pBytes);
    const uint32_t at = (uint32_t)((n * pFrames) % kRingFrames), head = kRingFrames - at < pFrames ? kRingFrames - at : pFrames;
    if (gAudio.priming) memset(dst, 0, pBytes);
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    else if (!gAudio.tone && gAudio.ioa2 && __atomic_load_n(&gAudio.ioa2->speaker_running, __ATOMIC_ACQUIRE) && gAudio.ioa2->speaker_ring) {
        const uint32_t q15 = native_ioa2_volume_q15(__atomic_load_n(&gAudio.ioa2->speaker_volume, __ATOMIC_RELAXED));
        const int16_t *ring = gAudio.ioa2->speaker_ring;
        const uint64_t pos = gAudio.ioa2OutPos;
        for (uint32_t i = 0; i < pFrames; ++i) {
            const uint32_t idx = (uint32_t)((pos + i) % NATIVE_IOA2_RING_FRAMES) * kChannels;
            dst[2 * i]     = (int16_t)(((int32_t)ring[idx]     * (int32_t)q15) >> 15);
            dst[2 * i + 1] = (int16_t)(((int32_t)ring[idx + 1] * (int32_t)q15) >> 15);
        }
        gAudio.ioa2OutPos = pos + pFrames;
    }
#endif
    else {
        memcpy(dst, gAudio.out + at * kChannels, head * kChannels * 2);
        if (head < pFrames) memcpy(dst + head * kChannels, gAudio.out, (pFrames - head) * kChannels * 2);
    }
    if (!gAudio.stockGraphs && !gAudio.tone && !gAudio.priming) {
        sheng_fb_eq_process(&gAudio.legacyEq, dst, pFrames);
    }
    if (!gAudio.tone && !gAudio.priming) {
        memset(gAudio.out + at * kChannels, 0, head * kChannels * 2);
        if (head < pFrames) memset(gAudio.out, 0, (pFrames - head) * kChannels * 2);
        __atomic_store_n(&gAudio.ctl->out_consumed, (n + 1) * pFrames, __ATOMIC_RELEASE);
        // Late: the audio server is running and had not written the period yet (the five seconds kept after a stop do not count).
        uint64_t recent = 0;
        nanoseconds_to_absolutetime(100000000ULL, &recent);
        if ((gAudio.want & ShengAudioOutputRunning) && mach_absolute_time() - gAudio.ctl->out_written_host < recent &&
            gAudio.ctl->out_written < (n + 1) * pFrames) {
            gAudio.ctl->out_late = gAudio.ctl->out_late + 1;
        }
        // A hole: a period the plug-in had written past that still holds 64 silent frames in a row while sound was playing.
        else if ((gAudio.want & ShengAudioOutputRunning) && gAudio.ctl->out_written >= (n + 1) * pFrames) {
            uint32_t run = 0, longest = 0, loud = 0;
            for (uint32_t i = 0; i < pFrames; ++i) {
                const bool quiet = dst[2 * i] == 0 && dst[2 * i + 1] == 0;
                run = quiet ? run + 1 : 0;
                if (run > longest) longest = run;
                if (!quiet) loud++;
            }
            const uint32_t holeRun = pFrames >= 96 ? 64u : pFrames / 2;
            if (longest >= holeRun && loud) gAudio.ctl->out_holes = gAudio.ctl->out_holes + 1;
        }
        notePeak(dst, pFrames * kChannels, 0);
    }
    cacheClean(dst, pBytes);
    if (!send(b, ar_write_endpoint(b, sizeof b, kPort, gAudio.token, gAudio.playback.endpoint,
                                  gAudio.dspAddr + slot * pBytes, gAudio.handle, pBytes))) {
        ar_stream_cancel(&gAudio.playback, slot); gAudio.outputFault = true; return false;
    }
    native_audio_stats[4] = native_audio_stats[4] + 1;
    gAudio.ctl->periods_sent = gAudio.ctl->periods_sent + 1;
    gAudio.inFlight++;
    return true;
}

bool graphs(uint32_t opcode) {
    uint8_t b[GPR_MAX_PACKET];
    const bool reverse = opcode == AR_OP_GRAPH_STOP || opcode == AR_OP_GRAPH_CLOSE;
    if (gAudio.stockGraphs) {
        const ShengStockAudio &s = native_stock_audio;
        if (!s.subgraphs || !s.subgraph_count || s.subgraph_count > 32) return false;
        uint32_t order[32];
        for (uint32_t i = 0; i < s.subgraph_count; ++i)
            order[i] = s.subgraphs[reverse ? s.subgraph_count - i - 1 : i];
        return command(ar_graph_command_list(b, sizeof b, kPort, nextToken(), opcode, order, s.subgraph_count), b, opcode);
    }
    const uint32_t first = reverse ? AR_SG_PLAY : AR_SG_SPEAKER, second = first == AR_SG_PLAY ? AR_SG_SPEAKER : AR_SG_PLAY;
    const bool a = command(ar_graph_command(b, sizeof b, kPort, nextToken(), opcode, first), b, opcode);
    const bool c = command(ar_graph_command(b, sizeof b, kPort, nextToken(), opcode, second), b, opcode);
    return a && c;
}

bool powerUpAmps() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp)
        if ((native_audio_stats[6] & (1 << amp)) && !runProgram(amp, steps, cs35_power_up_program(steps), run)) return false;
    return true;
}

void stopOutput();
void startOutput() {
    if (gAudio.running || gAudio.outputBlocked || !gAudio.up || nowMs() < gAudio.outputRetry) return;
    if (native_stock_audio.available && !gAudio.stockGraphs) return;
    const bool wantMuted = (gAudio.ctl && (__atomic_load_n(&gAudio.ctl->state, __ATOMIC_ACQUIRE) & kAudioOutputMuted) != 0u);
    uint32_t failedStage = 0;
    if (gAudio.stockGraphs ? (!gAudio.stockDapEnabled || !prepareStockAmps()) : (!wantMuted && !powerUpAmps())) failedStage=1;
    else if (!graphs(AR_OP_GRAPH_PREPARE)) failedStage=2;
    else if (!graphs(AR_OP_GRAPH_START)) failedStage=3;
    if (failedStage) {
        stockFault(failedStage);
        // PREPARE/START may have succeeded for only one graph, including a lost reply.
        gAudio.outputFault = true; gAudio.running = true; stopOutput(); return;
    }
    // The DSP plays the first period at once, so it is the period of the timeline that plays now; the ones queued behind it follow in
    // order. (i533 labelled it kLeadFrames later, so every period was taken before the audio server wrote it: gaps, stutter and pops.)
    ShengAudioControl *c = gAudio.ctl;
    // The plug-in adds each IO context's mix to the ring, so frames left from the last run must not be in it.
    if (!gAudio.tone) memset(gAudio.out, 0, kRingFrames * kChannels * 2);
    gAudio.next = gAudio.done = gAudio.first = (framesNow() + gAudio.periodFrames - 1) / gAudio.periodFrames;
    c->out_frames = 0;
    __atomic_store_n(&c->out_consumed, gAudio.first * gAudio.periodFrames, __ATOMIC_RELEASE);
    gAudio.inFlight = 0;
    gAudio.statusRead = false;
    gAudio.running = true;
    gAudio.priming = gAudio.stockGraphs;
    gAudio.hwMuted = wantMuted;
    gAudio.outputFault = false;
    gAudio.outputProgress = nowMs();
    if (!ar_stream_begin(&gAudio.playback, gAudio.dspAddr, gAudio.periodBytes, kSlots, gAudio.handle,
                         kPort, gAudio.stockGraphs ? native_stock_audio.write_iid : AR_IID_PLAY_SHMEM, 0)) {
        stockFault(4); gAudio.outputFault = true; stopOutput(); return;
    }
    while (gAudio.inFlight < gAudio.inFlightMax && submit(gAudio.next)) gAudio.next++;
    if (gAudio.inFlight != gAudio.inFlightMax) {stockFault(5); gAudio.outputFault = true; stopOutput(); return;}
    if (gAudio.stockGraphs) {
        if (!playStockAmps()) {gAudio.outputFault = true; stopOutput(); return;}
        // Successful PREPARE/START accepts inherited media end to end. Require
        // actual owned WRITE_DONE progress on that route before amp output.
        const uint64_t deadline = nowMs() + 1000;
        while (gAudio.done - gAudio.first < gAudio.inFlightMax && !gAudio.outputFault && gAudio.up && nowMs() < deadline) {
            ArAnswer answer;
            if (nextAnswer(answer, 10)) handle(answer);
        }
        if (gAudio.done - gAudio.first < gAudio.inFlightMax || gAudio.outputFault || !gAudio.up || (!wantMuted && !outputStockAmps())) {
            stockFault(7); gAudio.outputFault = true; stopOutput(); return;
        }
        // Silent qualification can already have returned more than the eight
        // periods used by syncPlayback to learn a run's lead. Start that
        // observation afresh instead of inheriting the previous run's value.
        gAudio.first = gAudio.done;
        c->out_frames = 0;
        gAudio.priming = false;
    }
    __atomic_or_fetch(&c->state, ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + 1;
}

void stopOutput() {
    if (!gAudio.running) return;
    const bool failed = gAudio.outputFault;
    gAudio.running = false;
    gAudio.priming = false;
    gAudio.hwMuted = false;
    ar_stream_retire(&gAudio.playback);
    gAudio.inFlight = 0;
    const bool ampsStopped = !gAudio.stockGraphs || pauseStockAmps();
    const bool stopped = graphs(AR_OP_GRAPH_STOP);
    // A timeout leaves DMA ownership unknown. Do not reuse these slots on this boot.
    if (!stopped) {gAudio.playback.poisoned = 1; gAudio.outputBlocked = true;}
    if (failed && gAudio.stockGraphs) gAudio.outputBlocked = true;
    if (!gAudio.stockGraphs) { powerDownAmps(); sheng_fb_eq_reset(&gAudio.legacyEq); }
    gAudio.outputRetry = nowMs() + 1000;
    gAudio.outputFault = false;
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    if (!stopped || !ampsStopped || gAudio.outputBlocked)
        __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioOutputReady, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 16);
}
void syncOutputMute() {
    const uint32_t muted = (gAudio.ctl && (__atomic_load_n(&gAudio.ctl->state, __ATOMIC_ACQUIRE) & kAudioOutputMuted)) ? 1u : 0u;
    __atomic_store_n(&sheng_audio_muted, muted, __ATOMIC_RELEASE);
    if (!gAudio.running || gAudio.tone) return;
    const bool wantMuted = (muted != 0u);
    if (wantMuted == gAudio.hwMuted) return;
    if (gAudio.stockGraphs) {
        if (wantMuted) {
            if (muteStockAmps()) gAudio.hwMuted = true;
        } else {
            if (unmuteStockAmps()) gAudio.hwMuted = false;
        }
    } else {
        if (wantMuted) {
            powerDownAmps();
            gAudio.hwMuted = true;
        } else if (powerUpAmps()) {
            gAudio.hwMuted = false;
        }
    }
}

extern "C" {extern volatile int32_t native_mic_capture[8];}
// Asks the DSP to fill capture period n.
bool askCapture(uint64_t n) {
    (void)n;
    uint8_t b[GPR_MAX_PACKET];
    uint32_t slot;
    if (gAudio.token == UINT32_MAX || !ar_stream_reserve(&gAudio.capture, nextToken(), &slot)) return false;
    if (!send(b, ar_read(b, sizeof b, kPort, gAudio.token, gAudio.dspAddr + kCapOffset + slot * gAudio.capBytes, captureMapHandle(), gAudio.capBytes))) {
        ar_stream_cancel(&gAudio.capture, slot); gAudio.inputFault = true; return false;
    }
    gAudio.capInFlight++;
    return true;
}

void stopInput();
void micSuspend();
bool micResume();
void startInput() {
    if (gAudio.capturing || !gAudio.micReady || gAudio.inputBlocked || !gAudio.up || nowMs() < gAudio.inputRetry) return;
    uint8_t b[GPR_MAX_PACKET];
    gAudio.capturing = true; // cleanup also covers a partially accepted start
    for (uint32_t sg : kMicUp)
        if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE)) {stopInput(); return;}
    for (uint32_t sg : kMicUp)
        if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) {stopInput(); return;}
    ShengAudioControl *c = gAudio.ctl;
    gAudio.capPos = framesNow();
    c->in_written = gAudio.capPos;
    c->in_frames = 0;
    memset(gAudio.in, 0, kRingFrames * 2);
    gAudio.capNext = gAudio.capDone = 0;
    gAudio.capInFlight = 0;
    gAudio.inputFault = false;
    gAudio.inputProgress = nowMs();
    if (!ar_stream_begin(&gAudio.capture, gAudio.dspAddr + kCapOffset, gAudio.capBytes, kCapSlots, captureMapHandle(),
                         kPort, AR_IID_CAP_SHMEM, 1)) {stopInput(); return;}
    while (gAudio.capInFlight < gAudio.inFlightMax && askCapture(gAudio.capNext)) gAudio.capNext++;
    if (gAudio.capInFlight != gAudio.inFlightMax) {stopInput(); return;}
    __atomic_or_fetch(&c->state, ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    setMicActive(true);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 8);
}

void stopInput() {
    if (!gAudio.capturing) return;
    const bool failed = gAudio.inputFault;
    gAudio.capturing = false;
    ar_stream_retire(&gAudio.capture);
    gAudio.capInFlight = 0;
    uint8_t b[GPR_MAX_PACKET];
    bool stopped = true;
    for (uint32_t sg : kMicDown)
        if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP)) stopped = false;
    if (!stopped || (failed && native_stock_audio.available)) {
        if (!stopped) gAudio.capture.poisoned = 1;
        gAudio.inputBlocked = true; gAudio.micReady = false;
        __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioInputReady, __ATOMIC_ACQ_REL);
    }
    gAudio.inputFault = false;
    gAudio.inputRetry = nowMs() + 1000;
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    setMicActive(false);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 24);
}

// A returned capture buffer goes to the capture ring at the capture position. The DSP fills a buffer with whole frames of its own and may
// return fewer bytes than asked, from an offset into the buffer (i514: 956.6 bytes on average for 960); only those samples are taken, and
// the position advances by them. Copying whole periods put a few stale samples into every short one: the clicks of the recordings.
void captured(const ArAnswer &a, uint32_t slot) {
    if (gAudio.capInFlight) gAudio.capInFlight--;
    const uint32_t offset = a.offset, bytes = a.data_bytes;
    const int16_t *src = reinterpret_cast<const int16_t *>(gAudio.bufferVa + kCapOffset + slot * gAudio.capBytes + offset);
    const uint32_t count = bytes / 2;
    syncCapture();
    const uint64_t t = gAudio.capPos;
    for (uint32_t i = 0; i < count; ++i) gAudio.in[(t + i) % kRingFrames] = src[i];
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    if (gAudio.ioa2 && __atomic_load_n(&gAudio.ioa2->mic_running, __ATOMIC_ACQUIRE) && gAudio.ioa2->mic_ring) {
        for (uint32_t i = 0; i < count; ++i) gAudio.ioa2->mic_ring[(t + i) % NATIVE_IOA2_RING_FRAMES] = src[i];
        native_ioa2_on_input_dma(gAudio.ctl->in_frames + count, mach_absolute_time());
    }
#endif
    if (count) notePeak(src, count, 16);
    gAudio.capPos = t + count;
    gAudio.ctl->in_written = gAudio.capPos;
    if (count < gAudio.periodFrames) native_audio_sync[3] = native_audio_sync[3] + (1 << 16);
    gAudio.capDone++;
    gAudio.ctl->in_frames = gAudio.ctl->in_frames + count;
    native_mic_capture[3] = native_mic_capture[3] + 1;
    if (gAudio.capturing && !gAudio.inputFault) while (gAudio.capInFlight < gAudio.inFlightMax && askCapture(gAudio.capNext)) gAudio.capNext++;
}

void handle(const ArAnswer &a) {
    if (a.opcode == AR_OP_WRITE_DONE) {
        uint32_t slot;
        const int result = ar_stream_complete(&gAudio.playback, &a, &slot);
        if (!result) return;
        gAudio.outputProgress = nowMs();
        if (result < 0) {native_audio_stats[1] = (int32_t)a.status; stockFault(10); gAudio.outputFault = true; return;}
        native_audio_stats[5] = native_audio_stats[5] + 1;
        gAudio.ctl->periods_done = gAudio.ctl->periods_done + 1;
        if (a.status) {native_audio_stats[1] = (int32_t)a.status; gAudio.ctl->dsp_status = (int32_t)a.status;}
        if (gAudio.inFlight) gAudio.inFlight--;
        gAudio.done++;
        gAudio.ctl->out_frames = (gAudio.done - gAudio.first) * gAudio.periodFrames;
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
        if (gAudio.ioa2 && __atomic_load_n(&gAudio.ioa2->speaker_running, __ATOMIC_ACQUIRE)) {
            native_ioa2_on_output_dma(NATIVE_IOA2_ROUTE_SPEAKER, gAudio.ctl->out_frames, mach_absolute_time());
        }
#endif
        if (gAudio.running && !gAudio.outputFault) {
            if (!gAudio.tone && !gAudio.priming) syncPlayback();
            while (gAudio.inFlight < gAudio.inFlightMax && submit(gAudio.next)) gAudio.next++;
        }
        if (gAudio.running && !gAudio.stockGraphs && !gAudio.statusRead && gAudio.done - gAudio.first == 10) {
            readAmpStatus(); gAudio.statusRead = true;
        }
    } else if (a.opcode == AR_OP_READ_DONE) {
        uint32_t slot;
        const int result = ar_stream_complete(&gAudio.capture, &a, &slot);
        if (!result) return;
        gAudio.inputProgress = nowMs();
        if (result < 0) {native_audio_stats[1] = (int32_t)a.status; gAudio.inputFault = true; return;}
        captured(a, slot);
    } else if (a.opcode == GPR_OP_BASIC_RESULT && a.status) {
        if (ar_stream_error(&gAudio.playback, &a)) {native_audio_stats[1]=(int32_t)a.status; stockFault(11); gAudio.outputFault = true;}
        else if (ar_stream_error(&gAudio.capture, &a)) gAudio.inputFault = true;
        else return;
        native_audio_stats[1] = (int32_t)a.status;
    }
}

bool recoverStockOutput();
bool recoverStockInput();
void observeStockDspState() {
    if (!native_stock_audio.available || __atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) return;
    gAudio.outputBlocked = true;
    gAudio.stockDapEnabled = false;
    uint32_t clear = ShengAudioOutputReady;
    if (gAudio.micHardwareReady) {gAudio.inputBlocked = true; gAudio.micReady = false; clear |= ShengAudioInputReady;}
    __atomic_and_fetch(&gAudio.ctl->state, ~clear, __ATOMIC_ACQ_REL);
}
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IONotifier *gAudioSleepNotifier;
IOReturn audioSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t);
#endif
// Serves requests and answers until the end of time; with ms > 0 it returns after ms (the test tone).
void serve(uint32_t ms) {
    const uint64_t end = ms ? nowMs() + ms : 0;
    for (;;) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (!ms && !gAudioSleepNotifier && IOService::getPMRootDomain()) {
            gAudioSleepNotifier = registerSleepWakeInterest(audioSleepWake, nullptr, nullptr);
        }
#endif
        observeStockDspState();
        if (gAudio.running && gAudio.stockGraphs && nowMs() - gAudio.ampProgress >= 1000 && !checkStockAmps())
            gAudio.outputFault = true;
        if (gAudio.running && (gAudio.outputFault || nowMs() - gAudio.outputProgress > 2000 ||
            !__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE))) {stockFault(12); stopOutput();}
        if (gAudio.capturing && (gAudio.inputFault || nowMs() - gAudio.inputProgress > 2000 ||
            !__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE))) stopInput();
        uint32_t want = __atomic_load_n(&gAudio.want, __ATOMIC_ACQUIRE);
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
        if (gAudio.ioa2) {
            native_ioa2_audio_tick();
            if (__atomic_load_n(&gAudio.ioa2->speaker_running, __ATOMIC_ACQUIRE)) want |= ShengAudioOutputRunning;
            if (__atomic_load_n(&gAudio.ioa2->mic_running, __ATOMIC_ACQUIRE)) want |= ShengAudioInputRunning;
        }
#endif
        if (!ms) {
            if (__atomic_load_n(&gAudio.sleepRequested, __ATOMIC_ACQUIRE)) {
                // Immediately mute & pause/power-down amps and stop capture without waiting for the 5 s kKeepMs tail.
                gAudio.wasSleeping = true;
                gAudio.stopAsked = 0;
                if (gAudio.running) stopOutput();
                if (gAudio.capturing) stopInput();
                micSuspend();
                __atomic_store_n(&gAudio.sleepAcked, __atomic_load_n(&gAudio.sleepSeq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
            } else {
                if (gAudio.wasSleeping) {
                    gAudio.wasSleeping = false;
                    micResume();
                    gAudio.outputRetry = 0;
                    gAudio.inputRetry = 0;
                }
                if (native_stock_audio.available && (gAudio.outputBlocked || !gAudio.stockGraphs)) recoverStockOutput();
                if (gAudio.inputBlocked) recoverStockInput();
                // The path stays up kKeepMs after the plug-in stops: the amplifiers' power-up would cut the start of the next sound.
                if (want & ShengAudioOutputRunning) {gAudio.stopAsked = 0; if (!gAudio.running) startOutput();}
                else if (gAudio.running && !gAudio.stopAsked) gAudio.stopAsked = nowMs();
                else if (gAudio.running && nowMs() - gAudio.stopAsked >= kKeepMs) {gAudio.stopAsked = 0; stopOutput();}
                if ((want & ShengAudioInputRunning) && !gAudio.capturing) startInput();
                if (!(want & ShengAudioInputRunning) && gAudio.capturing) stopInput();
                syncOutputMute();
            }
        }
        ArAnswer a;
        const uint32_t waitMs = gAudio.running || gAudio.capturing ? 100 : 1000;
        if (ms ? nextAnswer(a, waitMs) : nextServeAnswer(a, waitMs)) handle(a);
        if (end && nowMs() >= end) return;
    }
}

void playTone() {
    const unsigned shift = gAudio.atten / 6 > 15 ? 15 : gAudio.atten / 6;
    for (uint32_t i = 0; i < kRingFrames; ++i) gAudio.out[2 * i] = gAudio.out[2 * i + 1] = (int16_t)(kSine[i % 64] >> shift);
    gAudio.tone = true;
    startOutput();
    serve(gAudio.toneMs);
    // Silence through the DSP's queue before the amplifiers power down, so the tone does not end in a click.
    memset(gAudio.out, 0, kRingFrames * kChannels * 2);
    serve(80);
    stopOutput();
    gAudio.tone = false;
    memset(gAudio.out, 0, kRingFrames * kChannels * 2);
    native_audio_service[7] = 0;
    stage(57);
}

// audio bit 8: an unattended check of the iOS output path. At 150 s of uptime one synthetic power button press locks the screen,
// and SpringBoard plays its lock sound through the audio server, the plug-in and this service; [audio-service] then counts the requests.
extern "C" bool sheng_buttons_press(uint32_t mask, uint32_t ms) __attribute__((weak_import));
void lockSoundThread(void *, wait_result_t) {
    uint64_t up = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &up);
    const uint64_t at = 150ull * 1000000000ull;
    if (up < at) IOSleep((uint32_t)((at - up) / 1000000ull));
    native_audio_service[6] = sheng_buttons_press && sheng_buttons_press(1u << 1, 150) ? 1 : -1;
}

bool openGraphs() {
    if (gAudio.stockGraphs) return false;
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, kChannels};
    bool speaker = false, playback = false;
    const auto open = [&]() {
        speaker = true; // a lost reply can still mean the graph was opened
        if (!command(ar_open_speaker_device(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) {fail(54); return false;}
        if (!command(ar_config_speaker_device(b, sizeof b, kPort, nextToken(), &f), b, AR_OP_SET_CFG)) {fail(55); return false;}
        playback = true;
        if (!command(ar_open_playback_stream(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) {fail(56); return false;}
        if (!command(ar_config_playback_stream(b, sizeof b, kPort, nextToken(), &f), b, AR_OP_SET_CFG)) {fail(57); return false;}
        if (!command(ar_config_playback_shmem(b, sizeof b, kPort, nextToken(), &f), b, AR_OP_SET_CFG)) {fail(58); return false;}
        if (!command(ar_map(b, sizeof b, kPort, nextToken(), gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP)) {fail(53); return false;}
        return true;
    };
    if (open()) {gAudio.legacyGraphs = true; return true;}
    ar_stream_retire(&gAudio.playback);
    bool closed = true;
    const uint32_t closeOrder[] = {AR_SG_PLAY, AR_SG_SPEAKER};
    for (uint32_t sg : closeOrder) {
        if ((sg == AR_SG_PLAY && !playback) || (sg == AR_SG_SPEAKER && !speaker)) continue;
        if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_CLOSE, sg), b, AR_OP_GRAPH_CLOSE)) closed = false;
    }
    if (!closed) {gAudio.playback.poisoned = 1; gAudio.outputBlocked = true;}
    powerDownAmps();
    return false;
}

// No app or stored generic-effects mode controls this policy. Send the exact
// selected stock default and verify the matching module/PID result explicitly.
bool stockDapPolicy() {
    const ShengStockAudio &s = native_stock_audio;
    if (!stockCommand(AR_OP_SET_CFG, s.enable.data, s.enable.bytes)) return false;
    uint8_t packet[GPR_MAX_PACKET];
    const ArParam query = {s.dap_iid, 0x10904, 4, nullptr};
    ArAnswer answer;
    if (!exchange(ar_get_cfg(packet, sizeof packet, kPort, nextToken(), AR_APM_IID, &query, 1),
                  packet, AR_OP_GET_CFG, answer) || answer.kind != ArGetCfg || answer.param_count != 1) return false;
    const ArParamResult &p = answer.params[0];
    const bool verified = !answer.status && p.module_instance_id == s.dap_iid && p.param_id == query.param_id &&
        !p.error_code && p.payload_bytes == 4 && p.payload_offset <= answer.payload_bytes &&
        4 <= answer.payload_bytes - p.payload_offset && ar_oob_word(answer.payload + p.payload_offset) == 1;
    IOLog("[audio-dap] iid=0x%x default=1 verified=%u reply-iid=0x%x pid=0x%x error=0x%x bytes=%u\n",
          s.dap_iid, verified ? 1u : 0u, p.module_instance_id, p.param_id, p.error_code, p.payload_bytes);
    return verified;
}

// Select the stock route at boot whenever the official builder supplied its
// checked local inputs. Failure never silently falls back to DSP bypass.
bool stageStockGraph() {
    const ShengStockAudio &s = native_stock_audio;
    if (!s.available || !s.subgraphs || !s.subgraph_count || s.subgraph_count > 32 ||
        gAudio.legacyGraphs || gAudio.stockGraphs || gAudio.running ||
        gAudio.outputBlocked || gAudio.configuration.poisoned || !gAudio.up) return false;
    uint8_t packet[GPR_MAX_PACKET];
    const ArFormat input = {kRate, 16, kChannels};
    if (gAudio.outputMapUncertain) return false;
    if (!gAudio.handle) {
        gAudio.outputMapUncertain = true;
        ArAnswer answer;
        bool answered = false;
        if (!exchange(ar_map(packet, sizeof packet, kPort, nextToken(),
            gAudio.dspAddr, kCapOffset), packet, AR_OP_MEM_MAP, answer, &answered)) {
            if (answered && answer.status) gAudio.outputMapUncertain = false;
            gAudio.outputBlocked = true; return false;
        }
        gAudio.handle = answer.handle;
        if (!gAudio.handle) {gAudio.outputBlocked = true; return false;}
        gAudio.outputMapUncertain = false;
    }
    // Set before OPEN: a lost response can still have created every subgraph.
    gAudio.stockGraphs = true;
    const bool configured = stockCommand(AR_OP_GRAPH_OPEN, s.graph.data, s.graph.bytes) &&
        stockCommand(AR_OP_SET_CFG, s.calibration.data, s.calibration.bytes) &&
        command(ar_config_playback_stream_ids(packet, sizeof packet, kPort, nextToken(),
            s.decoder_iid, s.converter_iid, &input), packet, AR_OP_SET_CFG) &&
        command(ar_config_playback_shmem_id(packet, sizeof packet, kPort, nextToken(), s.write_iid, &input), packet, AR_OP_SET_CFG) &&
        stockDapPolicy();
    if (configured && prepareStockAmps()) {
        gAudio.stockDapEnabled = true;
        IOLog("[audio-stock] staged=1 dap=0x%x default=1 source=%u/16/%u backend=48000/24/4 output=muted\n",
              s.dap_iid, kRate, kChannels);
        return true;
    }
    // A timeout can still mean GRAPH_OPEN succeeded. Close the whole isolated
    // selection in reverse dependency order; don't reuse uncertain ownership.
    shutdownStockAmps();
    const bool closed = graphs(AR_OP_GRAPH_CLOSE);
    if (closed) gAudio.stockGraphs = false;
    if (!closed) gAudio.outputBlocked = true;
    gAudio.stockDapEnabled = false;
    gAudio.outputBlocked = true;
    return false;
}

// A shared physical reset is the only way to retire poisoned HALO ownership.
// Verify the GPIO transition and all six saved identities before clearing any
// software poison. Never reset the shared ADSP (charging/PMIC also use it).
bool resetStockAmps() {
    if (gAudio.running || !gAudio.ampReset || native_audio_stats[6] != 63 ||
        !setupBus(0) || !setupBus(1)) return false;
    wr32(gAudio.ampReset, 4, 0);
    IOSleep(2);
    if (rd32(gAudio.ampReset, 4) & 2) return false;
    wr32(gAudio.ampReset, 4, 2);
    IOSleep(3);
    if (!(rd32(gAudio.ampReset, 4) & 2)) return false;
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    for (unsigned amp = 0; amp < CS35_AMPS; ++amp) {
        const Cs35StockAmp &s = native_stock_audio.amps[amp];
        const unsigned n = cs35_stock_amp_program(steps, &s);
        if (!n || !runProgram(amp, steps, n, run) || !run.reads[0] || run.reads[0] == UINT32_MAX ||
            run.reads[0] != native_audio_amps[amp][0] || run.reads[1] != native_audio_amps[amp][1]) return false;
    }
    memset(gAudio.ampRuntime, 0, sizeof(Cs35HaloRuntime) * CS35_AMPS);
    return true;
}

bool recoverStockOutput() {
    if (!native_stock_audio.available || gAudio.legacyGraphs || gAudio.running || !gAudio.up ||
        nowMs() < gAudio.outputRetry || gAudio.recoveryAttempts >= 3 || gAudio.outputMapUncertain) return false;
    ++gAudio.recoveryAttempts;
    gAudio.outputRetry = nowMs() + 5000;
    gAudio.outputBlocked = true;
    gAudio.stockDapEnabled = false;
    __atomic_and_fetch(&gAudio.ctl->state, ~(ShengAudioOutputReady | ShengAudioOutputRunning), __ATOMIC_ACQ_REL);
    ar_stream_retire(&gAudio.playback);
    shutdownStockAmps();
    // CLOSE acknowledges destruction of the endpoint; UNMAP additionally
    // releases this output/configuration mapping. Capture owns a disjoint map.
    if (gAudio.stockGraphs) {
        (void)graphs(AR_OP_GRAPH_STOP);
        if (!graphs(AR_OP_GRAPH_CLOSE)) return false;
        gAudio.stockGraphs = false;
    }
    uint8_t packet[GPR_MAX_PACKET];
    if (gAudio.handle && !command(ar_unmap(packet, sizeof packet, kPort, nextToken(), gAudio.handle), packet, AR_OP_MEM_UNMAP)) return false;
    gAudio.handle = 0;
    memset(&gAudio.configuration, 0, sizeof gAudio.configuration);
    memset(&gAudio.playback, 0, sizeof gAudio.playback);
    if (!resetStockAmps()) return false;
    gAudio.outputBlocked = false;
    if (!stageStockGraph()) {gAudio.outputBlocked = true; return false;}
    __atomic_or_fetch(&gAudio.ctl->state, ShengAudioOutputReady, __ATOMIC_ACQ_REL);
    IOLog("[audio-stock] recovered=%u graph=staged output=muted\n", gAudio.recoveryAttempts);
    return true;
}

// ---- the microphones (audio bit 2) ----
// The codec (WCD938x) sits on the TX SoundWire master of the low power audio subsystem. Every LPASS register below (pins, VA and TX
// macros, SoundWire) is unclocked until the DSP's PRM grants the macro and digital codec votes: they are touched only after those succeed.
constexpr uint64_t kLpassTlmm = 0x06e80000ULL, kLpassSlew = 0x07250000ULL + 0xa000, kTxMacro = 0x06ae0000ULL, kVaMacro = 0x06d44000ULL,
    kSwrTx = 0x06d30000ULL;
constexpr unsigned kWcdResetPin = 108;
void micStage(int s) {native_mic_stats[0] = s;}
void micFail(int s) {native_mic_stats[0] = -s;}

// The codec's 1.8 V rail (vreg_l15b_1p8) through active TCS 2 of the apps RSC (0: the WiFi bring-up, 1: the DSP's proxy votes).
extern "C" int qcom_pmgr_vrm_vote(const char *name, uint32_t client_id, uint32_t mv, uint8_t mode, int enable, int allow_sleep_drop) __attribute__((weak_import));

bool micRail() {
    if (!qcom_pmgr_vrm_vote) return false;
    native_mic_stats[2] = 1;
    if (qcom_pmgr_vrm_vote("ldob15", 4u /* SHENG_PMGR_CLIENT_AUDIO */, 1800u, 7u, 1, 0) != 0) return false;
    native_mic_stats[2] = 3;
    return true;
}

// The PRM commands go out from the PRM's own port, as its client sends them (i504: from our port the first vote was refused with status 1).
// [1] the three results: status of the macro vote | digital codec vote << 8 | clock request << 16 (0xff: no answer).
bool micPrm() {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t statuses = 0;
    auto run = [&](uint32_t n) {
        native_mic_stats[1] = -1;
        const bool done = command(n, b, AR_OP_PRM_REQUEST);
        return done ? 0u : native_mic_stats[1] == -1 ? 0xffu : ((uint32_t)native_mic_stats[1] & 0xffu ? (uint32_t)native_mic_stats[1] & 0xffu : 0xfeu);
    };
    statuses |= run(ar_prm_vote(b, sizeof b, AR_PRM_IID, nextToken(), AR_HW_MACRO, 1));
    statuses |= run(ar_prm_vote(b, sizeof b, AR_PRM_IID, nextToken(), AR_HW_DCODEC, 1)) << 8;
    // The TX core clock: 19.2 MHz "couple no" as the macro drivers ask, else 9.6 MHz, else attribute 0 (i505 refused the first with 1).
    // [1] bits 31:24 say which one the DSP took (1 to 3, 0 none).
    static const struct {uint32_t hz, attribute;} clocks[] = {{19200000, 1}, {9600000, 1}, {19200000, 0}};
    uint32_t taken = 0, clock = 0;
    for (unsigned i = 0; i < 3 && !taken; ++i) {
        clock = run(ar_prm_clock_attr(b, sizeof b, AR_PRM_IID, nextToken(), AR_CLK_TX_CORE_MCLK, clocks[i].hz, clocks[i].attribute));
        if (!clock) taken = i + 1;
    }
    statuses |= clock << 16 | taken << 24;
    native_mic_stats[1] = (int32_t)statuses;
    return (statuses & 0xffffu) == 0;   // register access needs the two votes; the clock only drives the bus
}

// SoundWire command FIFO of the TX master (v2.0 layout).
struct Swr {Region r; uint8_t id;};
Swr gSwr;
Region gMicTx;
uint32_t swrPack(uint8_t data, uint8_t dev, uint8_t id, uint16_t reg) {return reg | (uint32_t)id << 16 | (uint32_t)dev << 20 | (uint32_t)data << 24;}
uint8_t nextId() {gSwr.id = gSwr.id < 14 ? gSwr.id + 1 : 0; return gSwr.id;}
bool swrWrite(uint8_t dev, uint16_t reg, uint8_t value) {
    for (unsigned i = 0; i < 100 && ((rd32(gSwr.r.va, 0x5050) >> 8) & 0x1f) >= 8; ++i) IODelay(50);
    wr32(gSwr.r.va, 0x5020, swrPack(value, dev, nextId(), reg));
    return true;
}
bool swrRead(uint8_t dev, uint16_t reg, uint8_t *value) {
    const uint8_t id = nextId();
    wr32(gSwr.r.va, 0x5024, swrPack(1, dev, id, reg));
    for (unsigned i = 0; i < 200; ++i) {
        if ((rd32(gSwr.r.va, 0x5050) >> 16) & 0x1f) {
            const uint32_t v = rd32(gSwr.r.va, 0x5040);
            if (((v >> 8) & 0xf) == id) {*value = (uint8_t)v; return true;}
            wr32(gSwr.r.va, 0x308, 1);   // flush and give up on a stale answer
            break;
        }
        IODelay(50);
    }
    native_mic_stats[14] = native_mic_stats[14] + 1;
    return false;
}

// The capture stream of one microphone (the board's "Mic1" route: AMIC3 on micbias 3 into ADC2, slave data port 1 channel 2, master
// port 2, TX decimator 0 from SWR_MIC1, codec DMA TX3) for audio bit 2, run for about two seconds: [0] stage (positive progress,
// negative the failing step), [1] last DSP status, [2] periods asked, [3] periods returned, [4] bytes, [5] peak, [6] mean absolute value,
// [7] non-zero samples
extern "C" {volatile int32_t native_mic_capture[8];}
bool swrUpdate(uint8_t dev, uint16_t reg, uint8_t mask, uint8_t value) {
    uint8_t v = 0;
    if (!swrRead(dev, reg, &v)) return false;
    return swrWrite(dev, reg, (uint8_t)((v & ~mask) | (value & mask)));
}
void capStage(int s) {native_mic_capture[0] = s;}
bool closeMicGraphs(bool mic, bool capture, bool stop) {
    uint8_t b[GPR_MAX_PACKET];
    ar_stream_retire(&gAudio.capture);
    bool ok = true;
    const uint32_t operations[] = {AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE};
    for (uint32_t opcode : operations) {
        if (opcode == AR_OP_GRAPH_STOP && !stop) continue;
        for (uint32_t sg : kMicDown) {
            if ((sg == AR_SG_MIC && !mic) || (sg == AR_SG_CAPTURE && !capture)) continue;
            if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), opcode, sg), b, opcode)) ok = false;
            else if (opcode == AR_OP_GRAPH_CLOSE) gAudio.micGraphMask &= ~(sg == AR_SG_MIC ? 1u : 2u);
        }
    }
    if (!ok) {gAudio.capture.poisoned = 1; gAudio.inputBlocked = true;}
    gAudio.micReady = false;
    return ok;
}
bool openMicGraphs() {
    if (!gAudio.up || gAudio.inputBlocked || !mapCaptureBuffer()) return false;
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, 1};
    bool mic = false, capture = false, prepared = false;
    const auto open = [&]() {
        mic = true;
        gAudio.micGraphMask |= 1;
        if (!command(ar_open_mic_device(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) {capStage(-6); return false;}
        if (!command(ar_config_mic_device(b, sizeof b, kPort, nextToken(), &f, 1), b, AR_OP_SET_CFG)) {capStage(-7); return false;}
        capture = true;
        gAudio.micGraphMask |= 2;
        if (!command(ar_open_capture_stream(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) {capStage(-8); return false;}
        if (!command(ar_config_capture_stream(b, sizeof b, kPort, nextToken(), &f), b, AR_OP_SET_CFG)) {capStage(-9); return false;}
        prepared = true;
        for (uint32_t sg : kMicUp)
            if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE)) {capStage(-10); return false;}
        for (uint32_t sg : kMicUp)
            if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) {capStage(-11); return false;}
        return true;
    };
    if (open()) return true;
    closeMicGraphs(mic, capture, prepared);
    return false;
}

// Capture owns a separate map in the stock route. Fence endpoint destruction
// and UNMAP before clearing poisoned DMA state; never reset the shared ADSP.
bool recoverStockInput() {
    if (!native_stock_audio.available || !gAudio.micHardwareReady || gAudio.capturing ||
        !gAudio.up || gAudio.inputMapUncertain || nowMs() < gAudio.inputRetry ||
        gAudio.inputRecoveryAttempts >= 3) return false;
    ++gAudio.inputRecoveryAttempts;
    gAudio.inputRetry = nowMs() + 5000;
    __atomic_and_fetch(&gAudio.ctl->state, ~(ShengAudioInputReady | ShengAudioInputRunning), __ATOMIC_ACQ_REL);
    ar_stream_retire(&gAudio.capture);
    if (!closeMicGraphs(gAudio.micGraphMask & 1, gAudio.micGraphMask & 2, true)) return false;
    uint8_t packet[GPR_MAX_PACKET];
    if (gAudio.captureHandle && !command(ar_unmap(packet, sizeof packet, kPort, nextToken(),
        gAudio.captureHandle), packet, AR_OP_MEM_UNMAP)) return false;
    gAudio.captureHandle = 0;
    memset(&gAudio.capture, 0, sizeof gAudio.capture);
    gAudio.inputBlocked = false;
    if (!openMicGraphs()) {gAudio.inputBlocked = true; return false;}
    // openMicGraphs leaves the route started; stop before exposing it to HAL.
    gAudio.capturing = true;
    stopInput();
    if (gAudio.inputBlocked) return false;
    gAudio.micReady = true;
    __atomic_or_fetch(&gAudio.ctl->state, ShengAudioInputReady, __ATOMIC_ACQ_REL);
    IOLog("[audio-stock] capture-recovered=%u map=separate\n", gAudio.inputRecoveryAttempts);
    return true;
}
bool micCodecConfig(uint8_t dev, uintptr_t tx, uintptr_t m) {
    capStage(1);
    // Codec start (the codec driver's io_init), with the hardware's 1 ms and 10 ms waits.
    bool ok = swrUpdate(dev, 0x3103, 0x0e, 0x0e) && swrUpdate(dev, 0x3103, 0x80, 0x80);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x3103, 0x40, 0x40);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x312a, 0x10, 0) && swrUpdate(dev, 0x3029, 0xf0, 0x80) && swrUpdate(dev, 0x3001, 0x80, 0x80) &&
         swrUpdate(dev, 0x3001, 0x40, 0x40);
    IOSleep(10);
    ok = ok && swrUpdate(dev, 0x3001, 0x40, 0) && swrUpdate(dev, 0x345b, 0x02, 0x02) && swrUpdate(dev, 0x31e1, 0xff, 0x14) &&
         swrUpdate(dev, 0x31df, 0x1f, 0x08);
    static const uint8_t fb[5] = {0x55, 0x44, 0x11, 0, 0};
    for (unsigned i = 0; i < 5 && ok; ++i) ok = swrWrite(dev, (uint16_t)(0x34d0 + i), fb[i]);
    for (uint16_t r : (const uint16_t[]){0x306b, 0x306e, 0x3071, 0x3074}) ok = ok && swrUpdate(dev, r, 0xe0, 0xe0);
    ok = ok && swrUpdate(dev, 0x308f, 0x01, 0);
    if (!ok) {capStage(-1); return false;}
    capStage(2);
    // Micbias 3 at 2.75 V, then on; ADC2 from INP3 (AMIC3); the ADC clocks; ADC2 request in normal mode; ADC2 gain 18 (of 20; recordings
    // at 10 were quiet, i533).
    ok = swrUpdate(dev, 0x3025, 0x3f, 0x23) && swrUpdate(dev, 0x3409, 0xf0, 0xf0) && swrUpdate(dev, 0x3408, 0x10, 0x10) &&
         swrUpdate(dev, 0x3417, 0x01, 0x01) && swrUpdate(dev, 0x3025, 0xc0, 0x40) && swrUpdate(dev, 0x3127, 0x80, 0x80) &&
         swrUpdate(dev, 0x3408, 0x18, 0x18) && swrUpdate(dev, 0x3457, 0x03, 0x02) && swrUpdate(dev, 0x300f, 0x20, 0x20) &&
         swrUpdate(dev, 0x3410, 0xf0, 0x30) && swrUpdate(dev, 0x3409, 0x20, 0x20) && swrUpdate(dev, 0x300f, 0x20, 0) &&
         swrUpdate(dev, 0x300f, 0x1f, 18);
    if (!ok) {capStage(-2); return false;}
    capStage(3);
    // Slave data port 1 (ADC1/ADC2), channel 2, both banks: isochronous normal mode, 1 bit per sample, sample interval 2, offsets 0,
    // horizontal start and stop 15, lane 2; then prepare and enable the channel.
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swrWrite(dev, (uint16_t)(0x122 + bank), 1) && swrWrite(dev, (uint16_t)(0x123 + bank), 0) && swrWrite(dev, (uint16_t)(0x124 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x125 + bank), 0) && swrWrite(dev, (uint16_t)(0x126 + bank), 0xff) && swrWrite(dev, (uint16_t)(0x128 + bank), 2);
    ok = ok && swrWrite(dev, 0x102, 0) && swrWrite(dev, 0x103, 0) && swrWrite(dev, 0x105, 0x02);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10) ok = swrWrite(dev, (uint16_t)(0x120 + bank), 0x02);
    if (!ok) {capStage(-3); return false;}
    // Master data port 2 in both banks: sample interval 1 (the device tree's value), offsets 0, lane 2, horizontal 0 to 15, word length 1,
    // channel 2 enabled.
    for (uint32_t bank = 0; bank < 2; ++bank) {
        wr32(m, 0x1224 + 0x40 * bank, 0x01u | 0x02u << 24);
        wr32(m, 0x1228 + 0x40 * bank, 0x02);
        wr32(m, 0x1234 + 0x40 * bank, 0xf0);
    }
    wr32(m, 0x122c, 0);
    capStage(4);
    // TX macro decimator 0: SWR_MIC1 through SWR_MIC, 48 kHz, 150 Hz high-pass, clock on, muted until the analog path settles.
    wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | 2);
    wr32(tx, 0x104, (rd32(tx, 0x104) & ~3u) | 1);
    wr32(tx, 0x404, (rd32(tx, 0x404) & ~(3u << 5 | 3u << 1)) | 2u << 5);
    wr32(tx, 0x400, (rd32(tx, 0x400) & ~0x3fu) | 4 | 0x10);
    wr32(tx, 0x400, rd32(tx, 0x400) | 0x20);
    capStage(5);
    return true;
}

bool micStream(uint8_t dev, uintptr_t tx, uintptr_t m) {
    if (!micCodecConfig(dev, tx, m)) return false;
    // The DSP's capture graphs.
    uint8_t b[GPR_MAX_PACKET];
    if (!openMicGraphs()) return false;
    capStage(6);
    IOSleep(300);
    wr32(tx, 0x400, rd32(tx, 0x400) & ~0x10u);   // unmute after the analog path's settling time
    gAudio.micHardwareReady = true;
    // Read 200 periods from the capture slots in the second half of the DSP buffer.
    uint64_t sum = 0, samples = 0;
    int32_t peak = 0, nonzero = 0;
    uint32_t asked = 0, back = 0;
    const uint32_t capBytes = gAudio.capBytes;
    if (!ar_stream_begin(&gAudio.capture, gAudio.dspAddr + kCapOffset, capBytes, kCapSlots,
                         captureMapHandle(), kPort, AR_IID_CAP_SHMEM, 1)) {
        capStage(-12); closeMicGraphs(true, true, true); return false;
    }
    auto ask = [&]() {
        uint32_t slot;
        const uint32_t token = nextToken();
        if (!ar_stream_reserve(&gAudio.capture, token, &slot)) return false;
        if (!send(b, ar_read(b, sizeof b, kPort, token, gAudio.capture.base + slot * capBytes, captureMapHandle(), capBytes))) {
            ar_stream_cancel(&gAudio.capture, slot); return false;
        }
        ++asked; native_mic_capture[2] = (int32_t)asked; return true;
    };
    for (uint32_t n = 0; n < gAudio.inFlightMax; ++n) if (!ask()) {capStage(-12); break;}
    const uint64_t deadline = nowMs() + 5000;
    while (native_mic_capture[0] > 0 && back < 200 && nowMs() < deadline) {
        ArAnswer a;
        if (!nextAnswer(a, 1000)) {capStage(-12); break;}
        uint32_t slot;
        const int result = ar_stream_complete(&gAudio.capture, &a, &slot);
        if (!result) {
            if (ar_stream_error(&gAudio.capture, &a)) {native_mic_capture[1] = (int32_t)a.status; capStage(-12); break;}
            continue;
        }
        native_mic_capture[1] = (int32_t)a.status;
        if (result < 0) {capStage(-12); break;}
        const int16_t *p = reinterpret_cast<const int16_t *>(gAudio.bufferVa + kCapOffset + slot * capBytes + a.offset);
        const uint32_t count = a.data_bytes / 2;
        for (uint32_t i = 0; i < count; ++i) {
            const int32_t v = p[i] < 0 ? -p[i] : p[i];
            sum += (uint32_t)v; ++samples;
            if (v > peak) peak = v;
            if (v) ++nonzero;
        }
        native_mic_capture[3] = (int32_t)++back;
        native_mic_capture[4] = native_mic_capture[4] + (int32_t)a.data_bytes;
        native_mic_capture[5] = peak;
        native_mic_capture[6] = samples ? (int32_t)(sum / samples) : 0;
        native_mic_capture[7] = nonzero;
        if (asked < 200 && !ask()) {capStage(-12); break;}
    }
    if (back != 200) capStage(-12);
    ar_stream_retire(&gAudio.capture);
    for (uint32_t sg : kMicDown)
        if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP)) {
            gAudio.capture.poisoned = 1; gAudio.inputBlocked = true; capStage(-13);
        }
    if (native_mic_capture[0] > 0) capStage(7);
    else closeMicGraphs(true, true, false);
    gAudio.micReady = native_mic_capture[0] == 7;
    return gAudio.micReady;
}

bool micInitHardware(uint8_t &outDev, uintptr_t &outTx, uintptr_t &outM) {
    const uint64_t t0 = nowMs();
    micStage(1);
    if (!micRail()) {micFail(1); return false;}
    // The codec out of reset (active low).
    Region reset;
    if (!mapRegion(kTlmm + tb_tlmm_ctl(kWcdResetPin), 0x1000, reset)) {micFail(2); return false;}
    wr32(reset.va, 4, 0);
    wr32(reset.va, 0, 1u << 9 | 7u << 6);   // GPIO, output, 16 mA
    IOSleep(20);
    wr32(reset.va, 4, 1u << 1);
    IOSleep(20);
    micStage(3);
    if (!micPrm()) {micFail(3); return false;}
    micStage(4);
    // TX SoundWire pins: clock gpio0, data gpio1/2/14 (function 1, 2 mA, data with bus hold), slew rate 1.
    Region lpi, slew;
    if (!mapRegion(kLpassTlmm, 0xf000, lpi) || !mapRegion(kLpassSlew & ~0xfffULL, 0x1000, slew)) {micFail(4); return false;}
    static const struct {unsigned pin, slew; uint32_t pull;} pins[] = {{0, 0, 0}, {1, 2, 2}, {2, 4, 2}, {14, 6, 2}};
    uint32_t sv = rd32(slew.va, (uint32_t)(kLpassSlew & 0xfff));
    for (auto &p : pins) {
        wr32(lpi.va, p.pin * 0x1000, 1u << 2 | p.pull);
        sv = (sv & ~(3u << p.slew)) | 1u << p.slew;
    }
    wr32(slew.va, (uint32_t)(kLpassSlew & 0xfff), sv);
    micStage(5);
    // VA macro frame sync generator (the TX macro's fsgen), then the TX macro MCLK and its SoundWire clock with a reset pulse.
    Region va;
    if (!mapRegion(kVaMacro, 0x1000, va) || !mapRegion(kTxMacro, 0x1000, gMicTx)) {micFail(5); return false;}
    wr32(va.va, 0x0, rd32(va.va, 0x0) | 1);
    wr32(va.va, 0x4, rd32(va.va, 0x4) | 3);
    wr32(va.va, 0x4, (rd32(va.va, 0x4) & ~2u) | 1);
    wr32(va.va, 0x80, rd32(va.va, 0x80) | 2);
    // On SM8550 the VA macro also gates the SoundWire master clock (its SWR control, reset pulse around the enable) and sets the mic
    // clock dividers to 1; i508 started the master with only the TX macro's gate and the master took no writes.
    for (uint32_t r = 0xd0; r <= 0xd8; r += 4) wr32(va.va, r, (rd32(va.va, r) & ~0xeeu) | 0xccu);
    wr32(va.va, 0x8, rd32(va.va, 0x8) | 2);
    wr32(va.va, 0x8, rd32(va.va, 0x8) | 1);
    wr32(va.va, 0x8, rd32(va.va, 0x8) & ~2u);
    wr32(gMicTx.va, 0x90, rd32(gMicTx.va, 0x90) | 1);
    wr32(gMicTx.va, 0x0, rd32(gMicTx.va, 0x0) | 1);
    wr32(gMicTx.va, 0x4, rd32(gMicTx.va, 0x4) | 1);
    wr32(gMicTx.va, 0x8, rd32(gMicTx.va, 0x8) | 2);
    wr32(gMicTx.va, 0x8, rd32(gMicTx.va, 0x8) | 1);
    wr32(gMicTx.va, 0x8, rd32(gMicTx.va, 0x8) & ~2u);
    native_mic_stats[10] = (int32_t)rd32(gMicTx.va, 0x0);
    native_mic_stats[11] = (int32_t)rd32(va.va, 0x0);
    micStage(6);
    // The TX SoundWire master as the bus driver starts it: 50 rows x 16 columns, auto enumeration, no-ping limit, CPU execution
    // environment, clock start, 7 command retries, enable, pulse interrupts.
    if (!mapRegion(kSwrTx, 0x10000, gSwr.r)) {micFail(6); return false;}
    const uintptr_t m = gSwr.r.va;
    native_mic_stats[3] = (int32_t)rd32(m, 0x00);
    if ((rd32(m, 0x00) >> 24) != 2) {micFail(7); return false;}
    wr32(m, 0x008, 1);          // soft reset, as the bus driver does before it starts the master again
    IOSleep(1);
    wr32(m, 0x101c, 1u << 3 | 7u);
    wr32(m, 0x500, 1);
    wr32(m, 0x1048, (rd32(m, 0x1048) & ~(0x1fu << 17)) | 0x1fu << 17);
    wr32(m, 0x018, 1);
    wr32(m, 0x5060, 1);
    wr32(m, 0x314, 7u | 1u << 31);
    wr32(m, 0x004, 1);
    wr32(m, 0x004, 2);
    wr32(m, 0x5008, 0xffffffffu);
    wr32(m, 0x5004, 0x1ffff);
    wr32(m, 0x004, 3);
    for (unsigned i = 0; i < 500 && !(rd32(m, 0x5064) & 1); ++i) IOSleep(1);
    {
        const uint32_t txr[4] = {0x0, 0x4, 0x8, 0x90}, var[3] = {0x0, 0x8, 0x80}, mr[7] = {0x4, 0x18, 0x1044, 0x104c, 0x5060, 0x5064, 0x5000};
        unsigned k = 0;
        for (uint32_t r : txr) native_mic_regs[k++] = rd32(gMicTx.va, r);
        for (uint32_t r : var) native_mic_regs[k++] = rd32(va.va, r);
        for (uint32_t r : mr) native_mic_regs[k++] = rd32(m, r);
        native_mic_regs[k++] = rd32(lpi.va, 0);
        native_mic_regs[k++] = rd32(slew.va, (uint32_t)(kLpassSlew & 0xfff));
    }
    native_mic_stats[4] = (int32_t)rd32(m, 0x5064);
    native_mic_stats[13] = (int32_t)rd32(m, 0x100);
    micStage(7);
    // The codec attaches and is enumerated (device number 1).
    uint32_t slaves = 0;
    for (unsigned i = 0; i < 200 && !((slaves = rd32(m, 0x1090)) & 0x3fffcu); ++i) IOSleep(5);
    native_mic_stats[5] = (int32_t)slaves;
    native_mic_stats[12] = (int32_t)rd32(m, 0x5000);
    native_mic_stats[6] = (int32_t)rd32(m, 0x530 + 8);
    native_mic_stats[7] = (int32_t)rd32(m, 0x534 + 8);
    if (!(slaves & 0x3fffcu)) {micFail(8); return false;}
    unsigned dev = 1;
    while (dev < 11 && ((slaves >> (2 * dev)) & 3) == 0) ++dev;
    micStage(8);
    uint8_t efuse = 0, id0 = 0, id1 = 0;
    if (swrRead((uint8_t)dev, 0x34b0, &efuse)) native_mic_stats[8] = efuse;
    if (swrRead((uint8_t)dev, 0x50, &id0) && swrRead((uint8_t)dev, 0x51, &id1)) native_mic_stats[9] = id0 | id1 << 8;   // SCP_DevId_0/1
    native_mic_stats[15] = (int32_t)(nowMs() - t0);
    micStage(9);
    outDev = (uint8_t)dev; outTx = gMicTx.va; outM = m;
    return true;
}

bool micBringUp() {
    uint8_t dev = 0; uintptr_t tx = 0, m = 0;
    if (!micInitHardware(dev, tx, m)) return false;
    micStream(dev, tx, m);
    return true;
}

void micSuspend() {
    if (!gAudio.micHardwareReady) return;
    if (gMicTx.va) wr32(gMicTx.va, 0x400, (rd32(gMicTx.va, 0x400) & ~0x20u) | 0x10u);
    if (gSwr.r.va) wr32(gSwr.r.va, 0x008, 1);
    if (qcom_pmgr_vrm_vote) (void)qcom_pmgr_vrm_vote("ldob15", 4u /* SHENG_PMGR_CLIENT_AUDIO */, 1800u, 7u, 0, 0);
    Region reset;
    if (mapRegion(kTlmm + tb_tlmm_ctl(kWcdResetPin), 0x1000, reset)) wr32(reset.va, 4, 0);
    gAudio.micHardwareReady = false;
    gAudio.micReady = false;
    gAudio.micSuspended = true;
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioInputReady, __ATOMIC_ACQ_REL);
    IOLog("[audio] mic suspended\n");
}

bool micResume() {
    if (!gAudio.micSuspended) return true;
    uint8_t dev = 0;
    uintptr_t tx = 0, m = 0;
    if (!micInitHardware(dev, tx, m)) {
        IOLog("[audio] mic resume init failed at stage %d\n", native_mic_stats[0]);
        gAudio.inputBlocked = true;
        return false;
    }
    if (!micCodecConfig(dev, tx, m)) {
        IOLog("[audio] mic resume codec failed at stage %d\n", native_mic_stats[0]);
        gAudio.inputBlocked = true;
        return false;
    }
    IOSleep(300);
    wr32(tx, 0x400, rd32(tx, 0x400) & ~0x10u);
    gAudio.micSuspended = false;
    gAudio.micHardwareReady = true;
    gAudio.micReady = true;
    gAudio.inputBlocked = false;
    __atomic_or_fetch(&gAudio.ctl->state, ShengAudioInputReady, __ATOMIC_ACQ_REL);
    IOLog("[audio] mic resumed\n");
    return true;
}

bool publishService() {
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    // Pure-kernel IOAudio2Device path for iPadOS 27 (zero userspace HAL plugins).
    NativeIOA2Config cfg;
    native_ioa2_config_init_defaults(&cfg);
    native_ioa2_config_set_slew_19_2mhz(&cfg);
    cfg.initial_route = NATIVE_IOA2_ROUTE_SPEAKER;
    cfg.endpoint_mask = NATIVE_IOA2_EP_SPEAKER | (gAudio.micReady ? NATIVE_IOA2_EP_MIC : 0u);
    cfg.speaker_channels = SHENG_AUDIO_OUT_CHANNELS;
    cfg.mic_channels = SHENG_AUDIO_IN_CHANNELS;
    cfg.manufacturer = "Apple";
    if (native_ioa2_audio_publish(&cfg) == 0) {
        gAudio.ioa2 = native_ioa2_audio_state();
        gAudio.ioa2OutPos = 0;
        return true;
    }
#endif
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    native_audio_service_static_init();
    if (OSMetaClass::postModLoad(handle)) return false;
    sheng_audio_service_start();
    return true;
}

void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "audio");
    const uint64_t start = nowMs();
    stage(10);
    if (!setupBuffer() || !setupShared()) {fail(10); return;}
    if (!setupSmmu()) {fail(11); return;}
    stage(20);
    if (!setupPins()) {fail(20); return;}
    stage(30);
    if (!setupClocks()) {fail(30); return;}
    if (!setupBus(0) || !setupBus(1)) {fail(31); return;}
    stage(40);
    if (!setupAmps()) {fail(40); return;}
    stage(50);
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 0, &client, nullptr);
    if (!gAudio.channel) {fail(50); return;}
    if (!waitUp(60000)) {fail(51); return;}
    stage(51);
    if (!dspReady()) return;
    probeAudioModules();
    stage(52);
    if (native_stock_audio.available) {
        if (!stageStockGraph()) fail(59); // publish a non-ready service for bounded recovery
    } else if (!openGraphs()) return;
    stage(56);
    if (gAudio.toneMs && !gAudio.outputBlocked) playTone();
    if (gAudio.mode & 4) micBringUp();
    if (!publishService()) {fail(58); return;}
    const uint32_t ready = (gAudio.outputBlocked ? 0u : ShengAudioOutputReady) |
        (gAudio.micReady ? ShengAudioInputReady : 0u);
    __atomic_or_fetch(&gAudio.ctl->state, ready, __ATOMIC_RELEASE);
    __atomic_store_n(&gAudio.serving, 1u, __ATOMIC_RELEASE);
    native_audio_stats[15] = (int32_t)(nowMs() - start);
    stage(60);
    if (gAudio.mode & 8) {
        thread_t thread;
        if (kernel_thread_start(lockSoundThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
    serve(0);
}
extern "C" void sheng_audio_sleep_quiesce(void);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IOReturn audioSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    switch (message) {
    case kIOMessageSystemWillSleep:
        sheng_audio_sleep_quiesce();
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn:
        if (gAudioStorage) {
            __atomic_store_n(&gAudio.sleepRequested, 0u, __ATOMIC_RELEASE);
            wakeAudioLoop();
        }
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}
#endif
}  // namespace

extern "C" void sheng_audio_sleep_quiesce(void) {
    if (!gAudioStorage || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return;
    const uint32_t already = __atomic_exchange_n(&gAudio.sleepRequested, 1u, __ATOMIC_ACQ_REL);
    const uint32_t seq = already ? __atomic_load_n(&gAudio.sleepSeq, __ATOMIC_ACQUIRE)
                                 : __atomic_add_fetch(&gAudio.sleepSeq, 1u, __ATOMIC_ACQ_REL);
    wakeAudioLoop();
    for (unsigned i = 0; i < 100u; ++i) {
        if ((int32_t)(__atomic_load_n(&gAudio.sleepAcked, __ATOMIC_ACQUIRE) - seq) >= 0) break;
        IOSleep(5);
    }
}

// The plug-in's record of unanswered properties (ShengAudioDiag in the control page), for the log.
extern "C" const ShengAudioDiag *sheng_audio_diag(void) {
    return (gAudioStorage && gAudio.ctl) ? reinterpret_cast<const ShengAudioDiag *>(reinterpret_cast<const uint8_t *>(gAudio.ctl) + SHENG_AUDIO_DIAG_OFFSET) : nullptr;
}

extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type) {
    if (!gAudioStorage || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return nullptr;
    IOBufferMemoryDescriptor *m = type == ShengAudioMemoryControl ? gAudio.control.get() : type == ShengAudioMemoryOutput ? gAudio.outRing.get() :
                                  type == ShengAudioMemoryInput ? gAudio.inRing.get() : nullptr;
    if (m) m->retain();
    return m;
}

// [audio-requests]: the plug-in's last 16 requests, each ms since boot << 4 | selector, oldest first from [16] (the next slot).
extern "C" {volatile uint64_t native_audio_requests[17];}
extern "C" int sheng_audio_request(uint32_t selector) {
    if (!gAudioStorage || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return -1;
    const uint64_t slot = __atomic_fetch_add(&native_audio_requests[16], 1, __ATOMIC_RELAXED) % 16;
    native_audio_requests[slot] = nowMs() << 4 | (selector & 15);
    switch (selector) {
    case ShengAudioStartOutput: __atomic_or_fetch(&gAudio.want, ShengAudioOutputRunning, __ATOMIC_ACQ_REL); break;
    case ShengAudioStopOutput: __atomic_and_fetch(&gAudio.want, ~ShengAudioOutputRunning, __ATOMIC_ACQ_REL); break;
    case ShengAudioStartInput: __atomic_or_fetch(&gAudio.want, ShengAudioInputRunning, __ATOMIC_ACQ_REL); break;
    case ShengAudioStopInput: __atomic_and_fetch(&gAudio.want, ~ShengAudioInputRunning, __ATOMIC_ACQ_REL); break;
    default: return -1;
    }
    wakeAudioLoop();
    return 0;
}

extern "C" void sheng_audio_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("audio", &mode, sizeof mode) || !mode || mode > 15 || native_audio_stats[0]) return;
    if (!gAudioStorage) gAudioStorage = static_cast<Audio *>(IOMallocType(Audio));
    if (!gAudioStorage) {fail(2); return;}
    gAudio.mode = mode;
    gAudio.toneMs = (mode & 2) ? 1500 : 0;
    gAudio.atten = 30;
    PE_parse_boot_argn("audio-tone-ms", &gAudio.toneMs, sizeof gAudio.toneMs);
    PE_parse_boot_argn("audio-atten", &gAudio.atten, sizeof gAudio.atten);
    uint32_t periodMs = (mode & 4) ? kDefaultMicPeriodMs : kDefaultPeriodMs;
    uint32_t inFlight = kDefaultInFlight, leadMs = kDefaultLeadMs, inLeadMs = kDefaultInLeadMs;
    PE_parse_boot_argn("audio-period-ms", &periodMs, sizeof periodMs);
    PE_parse_boot_argn("audio-inflight", &inFlight, sizeof inFlight);
    PE_parse_boot_argn("audio-lead-ms", &leadMs, sizeof leadMs);
    PE_parse_boot_argn("audio-in-lead-ms", &inLeadMs, sizeof inLeadMs);
    if (periodMs < 1) periodMs = 1;
    if (periodMs > 10) periodMs = 10;
    if (inFlight < 2) inFlight = 2;
    if (inFlight > 6) inFlight = 6;
    if (leadMs < 2) leadMs = 2;
    if (leadMs > 300) leadMs = 300;
    if (inLeadMs < 1) inLeadMs = 1;
    if (inLeadMs > 100) inLeadMs = 100;
    gAudio.periodFrames = periodMs * (kRate / 1000u);
    gAudio.periodBytes = gAudio.periodFrames * kChannels * 2;
    gAudio.capBytes = gAudio.periodFrames * 2;
    gAudio.inFlightMax = inFlight;
    gAudio.leadFrames = leadMs * (kRate / 1000u);
    gAudio.inLeadFrames = inLeadMs * (kRate / 1000u);
    native_audio_stats[0] = 1;
    if (!sheng_adsp_channel || !sheng_adsp_send) {fail(1); return;}
    gAudio.lock = IOLockAlloc();
    gAudio.ringLock = IOSimpleLockAlloc();
    gAudio.ring = static_cast<Audio::RingSlot *>(IOMallocZeroData(sizeof(Audio::RingSlot) * kRing));
    gAudio.ampRuntime = static_cast<Cs35HaloRuntime *>(IOMallocZeroData(sizeof(Cs35HaloRuntime) * CS35_AMPS));
    if (!gAudio.lock || !gAudio.ringLock || !gAudio.ring || !gAudio.ampRuntime) {fail(2); return;}
    thread_t thread;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    // Run above BASEPRI_VM (91) so 1 ms ADSP period servicing is not starved by VM compression,
    // while staying below MAXPRI_KERNEL (95) watchdogs and coreaudiod's RT priority (97).
    if (kernel_thread_start_priority(audioThread, nullptr, BASEPRI_PREEMPT_HIGH, &thread) != KERN_SUCCESS) {fail(3); return;}
#else
    if (kernel_thread_start(audioThread, nullptr, &thread) != KERN_SUCCESS) {fail(3); return;}
#endif
    thread_deallocate(thread);
}
