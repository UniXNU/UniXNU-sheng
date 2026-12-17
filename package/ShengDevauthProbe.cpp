// SPDX-License-Identifier: BSD-2-Clause-Patent
// The keyboard cover's offline token from the tablet's own devauth trusted application (boot arguments keyboard=1 and keyboard-auth,
// default 1): the kernel side of ShengDevauth.h. One kernel thread, "devauth", owns every secure world call, the shared memory, the
// firmware file and the session, in order:
//   1  SMCINVOKE: an invocation without buffers tells whether QTEE knows the call (x0 -1, QCOM_SCM_ERROR: it does not; any other
//      answer, a parameter error included, says it does)
//   2  shared memory: the inbound (256 KiB) and outbound (16 KiB) message buffers and the RPMB listener's memory (24 KiB), physically
//      contiguous and page aligned, below 4 GiB when the allocator can; where the SHM bridge is available and enables, each buffer
//      gets a bridge (otherwise QTEE takes plain physical addresses)
//   3  devauth.mbn from the Data addon (kDevauthFirmware): once the addon's files are written (gpu-addon=1), opened every 250 ms for
//      up to 120 s
//   4  the session: the kernel's client env and the RPMB listener (0x2000) registered with its memory. Only once the file opens: the
//      root volume and Data are mounted by then, so ShengUfs, which serves them, also answers the listener's first RPMB request
//   5  the application loaded from a heap copy of the file (the loader's message copies it into the inbound buffer)
//   6  serving: one request slot (a newer request replaces one not yet started); each request is one 0x2020 command, answered through
//      the caller's callback on this thread
// Secure world calls as Linux qcom_scm-smc.c makes them: x0 1 (INTERRUPTED) resumes in its session (x6), -12 (busy) retries after
// 30 ms, at most 20 times. x0 2 (WAITQ_SLEEP) would wait for the SCM wait-queue interrupt, which the SM8550 devicetree does not wire:
// the call is resumed with WAITQ_RESUME after 10 ms instead, and a call still asleep after 5 s fails. A yielding call holds the
// board's SCM lock (ShengScm.h) through its resumes and wait-queue sleeps, as Linux holds qcom_scm_lock, and drops it for the busy
// pause; QTEE's callbacks run between two SMCs, without it. All three buffers are cleaned
// and invalidated to the point of coherency before and after every SMC of the session. Once a secure world call has seen the buffers
// they are never freed. No other thread makes a secure world call, reads the file or touches RPMB for this session; the slot's lock
// is never held across one. The log has stages, result codes and counters only: never the cover's UID, its challenge or a token.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <string.h>
extern "C" {
#include "QcomScm.h"
#include "QcomTeeMsg.h"
#include "ShengRpmb.h"
#include "ShengDevauth.h"
#include "ShengScm.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
// drivers/ShengUfs (NativeUfs.cpp): the RPMB well-known LUN. Its errors never quarantine the host, except a fatal controller status
// an RPMB command raises, which the next disk command sees (ShengUfs README). 0 or an IOReturn. to_device 1 only reads buf.
int native_ufs_rpmb_info(uint32_t *sectors512, uint32_t *rel_wr_count) __attribute__((weak_import));
int native_ufs_rpmb_transfer(int to_device, void *buf, uint32_t frames) __attribute__((weak_import));
// The xnu addon mount (gpu-addon=1) writes the Data addon's files below /private/var/ngpu before it sets this to 1.
extern volatile int native_gpu_addon_stage __attribute__((weak_import));
// [0] stage reached (1 thread, 2 SMCINVOKE answered, 3 shared memory, 4 client env and listener, 5 firmware read, 6 application
// loaded, serving), plus 0x80 once the thread has stopped; [1] the step that failed last (1 QTEE does not know SMCINVOKE, 2 SHM
// bridge, 3 memory, 4 firmware, 5 thread, 10 + ShengDevauth's failed_step: 11 client env, 12 listener service, 13 register,
// 14 loader, 15 load, 16 token; a refused token leaves the thread serving), [2] its result, [3] its SCM error, [4] tokens, [5] token
// failures, [6] callbacks, [7] RPMB inits, [8] reads, [9] writes, [10] RPMB errors, [11] SHM bridge (0 none, 1 bridges made),
// [12] firmware waits (250 ms each, the file missing or unreadable once the Data addon is in place), [13] wait-queue sleeps,
// [14] requests, [15] ms of the last token, [16] the last error of a ShengUfs RPMB call (its IOReturn, or -ENXIO without ShengUfs),
// [17] the call that returned it (1 info, 2 SECURITY PROTOCOL OUT, 3 SECURITY PROTOCOL IN), [18] ShengUfs RPMB calls that failed,
// [19] the RPMB size in 512-byte sectors, kept from the first info call that succeeded (0 before it). BootLog.c writes them all.
volatile uint32_t native_devauth_stats[20];
// 250 ms waits for the Data addon before the file is looked for (gpu-addon=1): a boot stuck before the addon counts here, not in [12].
volatile uint32_t native_devauth_addon_waits;
}

namespace {
const char kDevauthFirmware[] = "/private/var/ngpu/firmware/qcom/sm8550/sheng/devauth.mbn";

constexpr uint32_t kInSize = 256 * 1024, kOutSize = 16 * 1024, kRpmbSize = 24 * 1024;
constexpr uint64_t kMasks[2] = {0xfffff000ull, 0xfffffffff000ull};   // below 4 GiB first
constexpr uint32_t kSvcInfo = 0x06, kInfoIsCallAvail = 0x01, kSvcMp = 0x0c, kMpBridgeEnable = 0x1c, kMpBridgeCreate = 0x1e;
constexpr uint32_t kSvcSmcInvoke = 0x06, kSmcInvokeCbRsp = 0x01, kSmcInvokeInvoke = 0x02, kSvcWaitq = 0x24, kWaitqResume = 0x02;
constexpr int64_t kScmError = -1, kScmWaitqSleep = 2;
constexpr uint64_t kBridgeRw = 6, kBridgeOneVm = 1u << 9, kVmidHlos = 3, kBridgeNotSupported = 4;
constexpr unsigned kBusyTries = 20, kMaxResumes = 100000, kWaitqLimitMs = 5000, kWaitqPauseMs = 10;
constexpr unsigned kFirmwarePauseMs = 250, kFirmwareTries = 120 * 1000 / kFirmwarePauseMs;
constexpr unsigned kAddonLongWaits = 120 * 1000 / kFirmwarePauseMs;   // one log line once the addon has taken this long
constexpr uint32_t kMaxSleepMs = 1000;   // a primordial SLEEP longer than this sleeps this long

enum Stage : uint32_t {StThread = 1, StSmcInvoke, StMemory, StOpen, StFirmware, StServing, StStopped = 0x80};
enum Step : uint32_t {StepSmcInvoke = 1, StepBridge, StepMemory, StepFirmware, StepThread, StepSession = 10};

uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void stage(uint32_t s) {native_devauth_stats[0] = s;}
void stopped() {native_devauth_stats[0] = native_devauth_stats[0] | StStopped;}
void failed(uint32_t step, int32_t result, int32_t scm) {
    native_devauth_stats[1] = step;
    native_devauth_stats[2] = static_cast<uint32_t>(result);
    native_devauth_stats[3] = static_cast<uint32_t>(scm);
}
// Zeroes through a volatile pointer: the compiler cannot drop it as a dead store (the copies of the UID, the challenge and the token).
void wipe(void *p, size_t n) {
    volatile uint8_t *v = static_cast<volatile uint8_t *>(p);
    while (n--) *v++ = 0;
}

void cleanToPoc(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// ---- secure world calls ----
struct Smc {int64_t x0; uint64_t x1, x2;};
// One call; an interrupted one resumes in its session (x0 1, x6), with the same arguments.
Smc smcOnce(uint64_t function, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    uint64_t session = 0;
    for (unsigned resumes = 0;;) {
        register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = a1, x2 __asm__("x2") = a2, x3 __asm__("x3") = a3,
                          x4 __asm__("x4") = a4, x5 __asm__("x5") = a5, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
        __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (static_cast<int64_t>(x0) != QCOM_SCM_INTERRUPTED || ++resumes > kMaxResumes) return {static_cast<int64_t>(x0), x1, x2};
        function = QCOM_SCM_INTERRUPTED;
        session = x6;
    }
}
// With the busy retries and the wait-queue sleeps: WAITQ_SLEEP gives the call's context in x2, resumed after a pause; after 5 s the
// call comes back still asleep (x0 2). A yielding call holds the SCM lock for one attempt: the first SMC, its resumes and its
// wait-queue sleeps and resumes (Linux __scm_smc_do), never the busy pause. Fast calls take no lock.
Smc scm(uint32_t function, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    Smc r = {kScmError, 0, 0};
    const bool yielding = sheng_scm_yielding(function);
    for (unsigned busy = 0; busy < kBusyTries; ++busy) {
        if (yielding) sheng_scm_lock();
        r = smcOnce(function, a1, a2, a3, a4, a5);
        const uint64_t began = nowMs();
        while (r.x0 == kScmWaitqSleep && nowMs() - began < kWaitqLimitMs) {
            native_devauth_stats[13] = native_devauth_stats[13] + 1;
            IOSleep(kWaitqPauseMs);
            r = smcOnce(qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, kSvcWaitq, kWaitqResume), qcom_scm_args(1, 0, 0, 0), r.x2 & 0xffffffffu,
                        0, 0, 0);
        }
        if (yielding) sheng_scm_unlock();
        if (r.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    return r;
}
Smc invoke(uint64_t inPa, uint64_t inSize, uint64_t outPa, uint64_t outSize) {
    return scm(qcom_scm_fn_call(0, QCOM_SCM_OWNER_TRUSTED_OS, kSvcSmcInvoke, kSmcInvokeInvoke),
               qcom_scm_args4(4, QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_RW, QCOM_SCM_VAL), inPa, inSize, outPa, outSize);
}

// ---- shared memory ----
struct Shm {IOBufferMemoryDescriptor *memory; uint8_t *va; uint64_t pa; uint32_t size;};
Shm gIn, gOut, gRpmb;
bool allocate(Shm &s, uint32_t size) {
    for (uint64_t mask : kMasks) {
        IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, size, mask);
        if (!m) continue;
        if (m->prepare() != kIOReturnSuccess) {m->release(); continue;}
        IOByteCount length = 0;
        const addr64_t pa = m->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
        uint8_t *va = static_cast<uint8_t *>(m->getBytesNoCopy());
        if (!pa || (pa & 0xfff) || length < size || !va) {m->complete(); m->release(); continue;}
        bzero(va, size);
        cleanToPoc(va, size);
        s = {m, va, pa, size};
        return true;
    }
    return false;
}
void release(Shm &s) {
    if (s.memory) {s.memory->complete(); s.memory->release();}
    s = {};
}
void cleanAll() {
    cleanToPoc(gIn.va, gIn.size);
    cleanToPoc(gOut.va, gOut.size);
    cleanToPoc(gRpmb.va, gRpmb.size);
}

// ---- the session's transport and storage ----
sheng_devauth gDevauth;
IOLock *gRpmbLock;
bool gRpmbRegistered;
// qtee_session.smc: INVOKE (in and out) or CB_RSP (out), between the cache maintenance of all three buffers.
int teeSmc(void *, int callbackResponse, uint64_t *type, int64_t *result) {
    cleanAll();
    const Smc r = callbackResponse
        ? scm(qcom_scm_fn_call(0, QCOM_SCM_OWNER_TRUSTED_OS, kSvcSmcInvoke, kSmcInvokeCbRsp), qcom_scm_args4(2, QCOM_SCM_RW, QCOM_SCM_VAL, 0, 0),
              gOut.pa, gOut.size, 0, 0)
        : invoke(gIn.pa, gIn.size, gOut.pa, gOut.size);
    cleanAll();
    if (r.x0 == kScmWaitqSleep) return -ETIMEDOUT;
    if (r.x0) return r.x0 < 0 && r.x0 >= INT32_MIN ? static_cast<int>(r.x0) : -EIO;
    *type = r.x1;
    *result = static_cast<int64_t>(r.x2);
    return 0;
}
// The listener's storage (ShengRpmb.h), on this thread only. A failed ShengUfs call leaves its error and the call in [16] and [17].
// The RPMB size and frames per command are asked of ShengUfs until it answers once and then kept: they come from the device's
// descriptors, and the listener asks for them on every READ and WRITE.
enum RpmbCall : uint32_t {RpmbCallInfo = 1, RpmbCallOut, RpmbCallIn};
bool gRpmbKnown;
uint32_t gRpmbSectors, gRpmbRelWr;
int rpmbResult(RpmbCall call, int rc) {
    if (rc) {
        native_devauth_stats[16] = static_cast<uint32_t>(rc);
        native_devauth_stats[17] = call;
        native_devauth_stats[18] = native_devauth_stats[18] + 1;
    }
    return rc;
}
const char *rpmbCallName(uint32_t call) {
    return call == RpmbCallInfo ? "info" : call == RpmbCallOut ? "out" : call == RpmbCallIn ? "in" : "none";
}
int rpmbInfo(void *, uint32_t *sectors512, uint32_t *relWrCount) {
    if (!gRpmbKnown) {
        if (!native_ufs_rpmb_info || !native_ufs_rpmb_transfer) return rpmbResult(RpmbCallInfo, -ENXIO);
        uint32_t sectors = 0, rel = 0;
        const int rc = native_ufs_rpmb_info(&sectors, &rel);
        if (rc) return rpmbResult(RpmbCallInfo, rc);
        gRpmbSectors = sectors, gRpmbRelWr = rel, gRpmbKnown = true;
        native_devauth_stats[19] = sectors;
        IOLog("sheng devauth: RPMB of %u sectors, %u frames per command\n", sectors, rel);
    }
    *sectors512 = gRpmbSectors;
    *relWrCount = gRpmbRelWr;
    return 0;
}
int rpmbTransfer(void *, int toDevice, void *buf, uint32_t frames) {
    const RpmbCall call = toDevice ? RpmbCallOut : RpmbCallIn;
    if (!native_ufs_rpmb_transfer) return rpmbResult(call, -ENXIO);
    return rpmbResult(call, native_ufs_rpmb_transfer(toDevice, buf, frames));
}
void sleepMs(void *, uint32_t ms) {IOSleep(ms < kMaxSleepMs ? ms : kMaxSleepMs);}

// The session's first callbacks (QcomTeeMsg.h qtee_callback_record) that are not printed yet, one line each, in order: what QTEE
// called back and what went back, to tell a refused callback from a refusal of QTEE's own. On this thread only.
unsigned gCallbacksLogged;
void logCallbacks() {
    const qtee_session &q = gDevauth.qtee;
    const unsigned have = q.callbacks < QTEE_CALLBACK_LOG ? q.callbacks : QTEE_CALLBACK_LOG;
    for (; gCallbacksLogged < have; ++gCallbacksLogged) {
        const qtee_callback_record &r = q.log[gCallbacksLogged];
        IOLog("sheng devauth: callback %u: cxt %x op %x counts %x ob %u io %x oo %x answer %d\n", gCallbacksLogged + 1, r.cxt, r.op,
              r.counts, r.ob, r.io, r.oo, r.answer);
    }
}
// After each session step: the counters into native_devauth_stats, the new callback records into the log, and one line the first
// time MAP_REGION was refused for want of mapping ids (they are never reclaimed; ShengDevauth.h).
bool gMapRefusalLogged;
void publish() {
    logCallbacks();
    if (gDevauth.map_refusals && !gMapRefusalLogged) {
        gMapRefusalLogged = true;
        IOLog("sheng devauth: mapping ids used up, MAP_REGION refused (refusals %u)\n", gDevauth.map_refusals);
    }
    const sheng_devauth &d = gDevauth;
    native_devauth_stats[4] = d.tokens;
    native_devauth_stats[5] = d.token_failures;
    native_devauth_stats[6] = d.qtee.callbacks;
    native_devauth_stats[7] = d.rpmb_stats.inits;
    native_devauth_stats[8] = d.rpmb_stats.reads;
    native_devauth_stats[9] = d.rpmb_stats.writes;
    native_devauth_stats[10] = d.rpmb_stats.errors;
}
// A step of ShengDevauth returned rc: its own failure record, or (-22, nothing sent) the code alone.
void sessionFailed(int rc) {
    const sheng_devauth &d = gDevauth;
    if (rc == -5 && d.failed_step) failed(StepSession + d.failed_step, d.last_result, d.last_scm);
    else failed(StepSession, rc, 0);
}

// ---- the request slot ----
using Done = void (*)(void *ctx, uint32_t gen, int status, const uint8_t token[16]);
struct Request {uint32_t gen; uint8_t uid[16], challenge[16]; Done done; void *ctx;};
IOSimpleLock *gLock;       // set once by sheng_devauth_probe before the thread starts
Request gSlot;             // under gLock
bool gFull;                // under gLock; also the event the thread sleeps on
bool gReady;               // written under gLock, read atomically

// Takes the request in the slot, or sleeps until one is submitted (false: look again).
bool take(Request &r) {
    IOSimpleLockLock(gLock);
    const bool full = gFull;
    if (full) {r = gSlot; wipe(&gSlot, sizeof gSlot); gFull = false;}
    else assert_wait((event_t)&gFull, THREAD_UNINT);
    IOSimpleLockUnlock(gLock);
    if (!full) thread_block(THREAD_CONTINUE_NULL);
    return full;
}
// No more requests: a request still queued is answered with status.
void stopTaking(int status) {
    Request r = {};
    IOSimpleLockLock(gLock);
    __atomic_store_n(&gReady, false, __ATOMIC_RELEASE);
    const bool full = gFull;
    if (full) {r = gSlot; wipe(&gSlot, sizeof gSlot); gFull = false;}
    IOSimpleLockUnlock(gLock);
    if (!full) return;
    const uint8_t none[16] = {};
    r.done(r.ctx, r.gen, status, none);
    wipe(&r, sizeof r);
}

// ---- the thread's steps ----
bool probeSmcInvoke() {
    const Smc r = invoke(0, 0, 0, 0);
    if (static_cast<int32_t>(r.x0) == kScmError) {
        failed(StepSmcInvoke, 0, static_cast<int32_t>(r.x0));
        IOLog("sheng devauth: QTEE does not know SMCINVOKE (scm %d)\n", static_cast<int>(r.x0));
        return false;
    }
    stage(StSmcInvoke);
    IOLog("sheng devauth: SMCINVOKE answered (scm %d, type %llu, result %lld)\n", static_cast<int>(r.x0),
          static_cast<unsigned long long>(r.x1), static_cast<long long>(r.x2));
    return true;
}

bool setUpMemory() {
    if (!allocate(gIn, kInSize) || !allocate(gOut, kOutSize) || !allocate(gRpmb, kRpmbSize)) {
        release(gIn); release(gOut); release(gRpmb);   // no secure world call has seen them
        failed(StepMemory, -ENOMEM, 0);
        IOLog("sheng devauth: shared memory not allocated (in %u, out %u, rpmb %u bytes)\n", kInSize, kOutSize, kRpmbSize);
        return false;
    }
    // SHM bridge, as Linux qcom_tzmem: bridges only when the enable call is available and returns 0 (4: not supported).
    const Smc avail = scm(qcom_scm_fn_call(1, QCOM_SCM_OWNER_SIP, kSvcInfo, kInfoIsCallAvail), qcom_scm_args(1, 0, 0, 0),
                          static_cast<uint64_t>(QCOM_SCM_OWNER_SIP) << 24 | kSvcMp << 8 | kMpBridgeEnable, 0, 0, 0);
    Smc enable = {0, 0, 0};
    const bool available = !avail.x0 && avail.x1;
    bool bridge = false;
    if (available) {
        // SHM_BRIDGE_ENABLE is global in the secure world, not this session's: from here on QTEE expects bridged memory. PAS calls
        // (AdspProbe, VideoProbe, GpuPowerProbe INIT_IMAGE) keep their unbridged metadata buffers, which the hypervisor bridges for
        // them (Linux qcom_scm_pas_init_image); any future non-PIL SCM call that passes a buffer needs bridged memory once this ran.
        enable = scm(qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, kSvcMp, kMpBridgeEnable), 0, 0, 0, 0, 0);
        bridge = !enable.x0 && !enable.x1;
    }
    Shm *const all[3] = {&gIn, &gOut, &gRpmb};
    for (unsigned i = 0; bridge && i < 3; ++i) {
        const Shm &s = *all[i];
        const Smc r = scm(qcom_scm_fn_call(0, QCOM_SCM_OWNER_SIP, kSvcMp, kMpBridgeCreate), qcom_scm_args4(4, 0, 0, 0, 0),
                          s.pa | kBridgeRw, s.pa | kBridgeRw, s.size | kBridgeOneVm, kVmidHlos);
        if (r.x0 || r.x1) {
            // The buffers stay: the bridges made before this one name them.
            failed(StepBridge, static_cast<int32_t>(r.x1), static_cast<int32_t>(r.x0));
            IOLog("sheng devauth: SHM bridge %u not created (scm %d, result %lld)\n", i, static_cast<int>(r.x0),
                  static_cast<long long>(r.x1));
            return false;
        }
    }
    native_devauth_stats[11] = bridge ? 1u : 0u;
    stage(StMemory);
    if (available)
        IOLog("sheng devauth: shared memory ready (bridge %u; enable scm %d result %llu%s)\n", bridge ? 1u : 0u,
              static_cast<int>(enable.x0), static_cast<unsigned long long>(enable.x1),
              enable.x1 == kBridgeNotSupported ? ", not supported" : "");
    else
        IOLog("sheng devauth: shared memory ready (bridge 0; SHM bridge enable unavailable: scm %d value %llu)\n",
              static_cast<int>(avail.x0), static_cast<unsigned long long>(avail.x1));
    return true;
}

bool openSession() {
    sheng_devauth &d = gDevauth;
    d.qtee.in = gIn.va, d.qtee.in_size = gIn.size, d.qtee.out = gOut.va, d.qtee.out_size = gOut.size, d.qtee.smc = teeSmc;
    d.storage.ctx = nullptr, d.storage.info = rpmbInfo, d.storage.transfer = rpmbTransfer;
    d.rpmb = gRpmb.va, d.rpmb_size = gRpmb.size, d.rpmb_pa = gRpmb.pa;   // the whole page-aligned 24 KiB
    d.sleep_ms = sleepMs;
    sheng_devauth_init(&d);
    IOLog("sheng devauth: listener memory at %llx, %u bytes\n", static_cast<unsigned long long>(d.rpmb_pa), d.rpmb_size);
    if (gRpmbLock) IOLockLock(gRpmbLock);
    const int rc = sheng_devauth_open(&d);
    if (!rc) __atomic_store_n(&gRpmbRegistered, true, __ATOMIC_RELEASE);
    if (gRpmbLock) IOLockUnlock(gRpmbLock);
    publish();
    if (rc) {
        sessionFailed(rc);
        IOLog("sheng devauth: open failed (rc %d, step %u, result %d, scm %d, callbacks %u, waitq %u, rpmb inits %u reads %u writes %u "
              "errors %u, ufs failures %u last %x in %s)\n", rc, unsigned(d.failed_step), d.last_result, d.last_scm, d.qtee.callbacks,
              native_devauth_stats[13], d.rpmb_stats.inits, d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors,
              native_devauth_stats[18], native_devauth_stats[16], rpmbCallName(native_devauth_stats[17]));
        // QTEE taking the unused id says 0x2000 itself is refused; the same refusal says the registration path is (ShengDevauth.h).
        if (d.probe_tried)
            IOLog("sheng devauth: probe registration of listener %x: result %d, scm %d (releases so far %u)\n",
                  SHENG_DEVAUTH_PROBE_LISTENER, d.probe_result, d.probe_scm, d.qtee.releases);
        return false;
    }
    stage(StOpen);
    IOLog("sheng devauth: client env and RPMB listener open (callbacks %u, waitq %u)\n", d.qtee.callbacks, native_devauth_stats[13]);
    return true;
}

// The addon's files are complete once its stage is set; without the addon (or the xnu patch) the file can only be one already there.
bool addonGated() {
    unsigned addon = 0;
    return &native_gpu_addon_stage && PE_parse_boot_argn("gpu-addon", &addon, sizeof addon) && addon == 1;
}
// Waits for the Data addon without a limit (native_devauth_addon_waits; one line once it is in place, one if it takes long), then
// for the file up to 120 s ([12]).
int openFirmware(void **file, uint64_t *size) {
    if (addonGated()) {
        while (native_gpu_addon_stage < 1) {
            if (native_devauth_addon_waits == kAddonLongWaits)
                IOLog("sheng devauth: still waiting for the Data addon (waits %u)\n", native_devauth_addon_waits);
            native_devauth_addon_waits = native_devauth_addon_waits + 1;
            IOSleep(kFirmwarePauseMs);
        }
        IOLog("sheng devauth: Data addon in place (waits %u)\n", native_devauth_addon_waits);
    }
    int rc = EAGAIN;
    for (unsigned tries = 0; tries < kFirmwareTries; ++tries) {
        if (tries) {
            native_devauth_stats[12] = native_devauth_stats[12] + 1;
            IOSleep(kFirmwarePauseMs);
        }
        if (!(rc = sheng_fw_open(kDevauthFirmware, file, size))) return 0;
    }
    return rc;
}

// Steps 3 to 5: the file, then the session (header), then the application.
bool loadApplication() {
    void *file = nullptr;
    uint64_t size = 0;
    int rc = openFirmware(&file, &size);
    if (rc) {
        failed(StepFirmware, rc, 0);
        IOLog("sheng devauth: firmware not readable (error %d, waits %u, addon waits %u)\n", rc, native_devauth_stats[12],
              native_devauth_addon_waits);
        return false;
    }
    if (!openSession()) {
        sheng_fw_close(file);
        return false;
    }
    // The loader's message (ShengDevauth.c loadFromBuffer) holds its header and four arguments, the whole ELF, the 8-byte name and
    // the 256-byte dist_name, all inside the inbound buffer.
    const uint64_t message = ((12 + 8 * 4 + 7) & ~7u) + ((size + 7) & ~7ull) + 8 + 256;
    uint8_t *elf = nullptr;
    if (message > kInSize) rc = E2BIG;
    else if (!(elf = static_cast<uint8_t *>(IOMallocData(static_cast<vm_size_t>(size))))) rc = ENOMEM;
    else rc = sheng_fw_read(file, 0, elf, static_cast<size_t>(size));
    sheng_fw_close(file);
    if (rc) {
        if (elf) IOFreeData(elf, static_cast<vm_size_t>(size));
        failed(StepFirmware, rc, 0);
        IOLog("sheng devauth: firmware not read (error %d, bytes %llu)\n", rc, static_cast<unsigned long long>(size));
        return false;
    }
    stage(StFirmware);
    IOLog("sheng devauth: firmware read (bytes %u, waits %u)\n", static_cast<uint32_t>(size), native_devauth_stats[12]);
    const uint64_t began = nowMs();
    if (gRpmbLock) IOLockLock(gRpmbLock);
    rc = sheng_devauth_load(&gDevauth, elf, static_cast<uint32_t>(size));
    if (gRpmbLock) IOLockUnlock(gRpmbLock);
    const uint32_t ms = static_cast<uint32_t>(nowMs() - began);
    IOFreeData(elf, static_cast<vm_size_t>(size));
    publish();
    const sheng_devauth &d = gDevauth;
    if (rc) {
        sessionFailed(rc);
        IOLog("sheng devauth: load failed (rc %d, step %u, result %d, scm %d, ms %u, callbacks %u, rpmb inits %u reads %u writes %u "
              "errors %u, ufs failures %u last %x in %s, waitq %u)\n", rc, unsigned(d.failed_step), d.last_result, d.last_scm, ms,
              d.qtee.callbacks, d.rpmb_stats.inits, d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors,
              native_devauth_stats[18], native_devauth_stats[16], rpmbCallName(native_devauth_stats[17]), native_devauth_stats[13]);
        return false;
    }
    IOLog("sheng devauth: application loaded (ms %u, callbacks %u, rpmb inits %u reads %u writes %u errors %u, ufs failures %u last %x "
          "in %s, waitq %u)\n", ms, d.qtee.callbacks, d.rpmb_stats.inits, d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors,
          native_devauth_stats[18], native_devauth_stats[16], rpmbCallName(native_devauth_stats[17]), native_devauth_stats[13]);
    return true;
}

void serve() {
    IOSimpleLockLock(gLock);
    __atomic_store_n(&gReady, true, __ATOMIC_RELEASE);
    IOSimpleLockUnlock(gLock);
    stage(StServing);
    for (;;) {
        Request r;
        if (!take(r)) continue;
        uint8_t token[16] = {};
        const uint64_t began = nowMs();
        if (gRpmbLock) IOLockLock(gRpmbLock);
        const int rc = sheng_devauth_token(&gDevauth, r.uid, r.challenge, token);
        if (gRpmbLock) IOLockUnlock(gRpmbLock);
        const uint32_t ms = static_cast<uint32_t>(nowMs() - began);
        wipe(r.uid, sizeof r.uid);
        wipe(r.challenge, sizeof r.challenge);
        native_devauth_stats[15] = ms;
        publish();
        const sheng_devauth &d = gDevauth;
        // Only a failed SMC ends the session (ShengDevauth.h): QTEE's state is then unknown.
        const bool fatal = d.stage != DevauthLoaded;
        if (rc) sessionFailed(rc);
        if (!rc)
            IOLog("sheng devauth: token (gen %u, ms %u, callbacks %u, rpmb reads %u writes %u errors %u)\n", r.gen, ms, d.qtee.callbacks,
                  d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors);
        else if (!fatal)
            IOLog("sheng devauth: token refused (gen %u, rc %d, result %d, ms %u, failures %u, rpmb inits %u reads %u writes %u errors %u, "
                  "ufs failures %u last %x in %s)\n", r.gen, rc, d.last_result, ms, d.token_failures, d.rpmb_stats.inits,
                  d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors, native_devauth_stats[18], native_devauth_stats[16],
                  rpmbCallName(native_devauth_stats[17]));
        else
            IOLog("sheng devauth: token failed, session stopped (gen %u, rc %d, result %d, scm %d, ms %u, waitq %u, rpmb inits %u reads %u "
                  "writes %u errors %u, ufs failures %u last %x in %s)\n", r.gen, rc, d.last_result, d.last_scm, ms,
                  native_devauth_stats[13], d.rpmb_stats.inits, d.rpmb_stats.reads, d.rpmb_stats.writes, d.rpmb_stats.errors,
                  native_devauth_stats[18], native_devauth_stats[16], rpmbCallName(native_devauth_stats[17]));
        if (fatal) __atomic_store_n(&gReady, false, __ATOMIC_RELEASE);   // before the callback: no new request to a dead session
        r.done(r.ctx, r.gen, rc, token);
        wipe(token, sizeof token);
        wipe(&r, sizeof r);
        if (fatal) {stopTaking(rc); return;}
    }
}

void devauthThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "devauth");
    stage(StThread);
    if (probeSmcInvoke() && setUpMemory() && loadApplication()) serve();
    stopped();
}
}  // namespace

extern "C" bool sheng_devauth_ready(void) {return __atomic_load_n(&gReady, __ATOMIC_ACQUIRE);}

extern "C" int sheng_devauth_rpmb_registered(void) {
    return __atomic_load_n(&gRpmbRegistered, __ATOMIC_ACQUIRE) ? 1 : 0;
}

extern "C" int sheng_devauth_handle_rpmb_request(void) {
    if (!__atomic_load_n(&gRpmbRegistered, __ATOMIC_ACQUIRE) || !gRpmb.va || !gRpmb.size) return -ENXIO;
    if (gRpmbLock) IOLockLock(gRpmbLock);
    cleanToPoc(gRpmb.va, gRpmb.size);
    const int rc = sheng_rpmb_dispatch(&gDevauth.storage, gDevauth.rpmb, gDevauth.rpmb_size, &gDevauth.rpmb_stats);
    cleanToPoc(gRpmb.va, gRpmb.size);
    native_devauth_stats[7] = gDevauth.rpmb_stats.inits;
    native_devauth_stats[8] = gDevauth.rpmb_stats.reads;
    native_devauth_stats[9] = gDevauth.rpmb_stats.writes;
    native_devauth_stats[10] = gDevauth.rpmb_stats.errors;
    if (gRpmbLock) IOLockUnlock(gRpmbLock);
    return rc;
}

extern "C" int sheng_devauth_map_rpmb_region(uint32_t memObj, uint64_t *paOut, uint64_t *lenOut, uint32_t *mapObjOut) {
    if (!paOut || !lenOut || !mapObjOut) return -EINVAL;
    if (!__atomic_load_n(&gRpmbRegistered, __ATOMIC_ACQUIRE) || !gRpmb.pa || !gRpmb.size) return -ENXIO;
    int rc = -ENOENT;
    if (gRpmbLock) IOLockLock(gRpmbLock);
    const bool matches = (memObj == SHENG_DEVAUTH_RPMB_MEM || memObj == SHENG_DEVAUTH_PROBE_MEM ||
                          (memObj >= SHENG_DEVAUTH_RPMB_MAP && memObj < gDevauth.next_map));
    if (matches) {
        if (gDevauth.next_map >= SHENG_DEVAUTH_MAP_END) {
            ++gDevauth.map_refusals;
            rc = -ENOSPC;
        } else {
            *paOut = gRpmb.pa;
            *lenOut = gRpmb.size;
            *mapObjOut = gDevauth.next_map++;
            rc = 0;
        }
    }
    if (gRpmbLock) IOLockUnlock(gRpmbLock);
    return rc;
}

extern "C" bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],
                                     void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]), void *ctx) {
    IOSimpleLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
    if (!lock || !uid || !challenge || !done) return false;
    IOSimpleLockLock(lock);
    const bool taken = __atomic_load_n(&gReady, __ATOMIC_ACQUIRE);
    if (taken) {
        gSlot.gen = gen, gSlot.done = done, gSlot.ctx = ctx;
        memcpy(gSlot.uid, uid, sizeof gSlot.uid);
        memcpy(gSlot.challenge, challenge, sizeof gSlot.challenge);
        gFull = true;   // replaces a request the thread has not taken yet
        native_devauth_stats[14] = native_devauth_stats[14] + 1;
    }
    IOSimpleLockUnlock(lock);
    if (taken) thread_wakeup((event_t)&gFull);
    return taken;
}

extern "C" void sheng_devauth_probe(void) {
    unsigned keyboard = 0, auth = 1;
    if (!PE_parse_boot_argn("keyboard", &keyboard, sizeof keyboard) || keyboard != 1) return;
    PE_parse_boot_argn("keyboard-auth", &auth, sizeof auth);
    if (!auth || __atomic_load_n(&gLock, __ATOMIC_ACQUIRE)) return;
    IOSimpleLock *lock = IOSimpleLockAlloc();
    if (!lock) {
        failed(StepThread, -ENOMEM, 0);
        IOLog("sheng devauth: no lock for the request slot\n");
        return;
    }
    if (!gRpmbLock) gRpmbLock = IOLockAlloc();
    __atomic_store_n(&gLock, lock, __ATOMIC_RELEASE);
    thread_t thread = nullptr;
    const kern_return_t kr = kernel_thread_start(devauthThread, nullptr, &thread);
    if (kr != KERN_SUCCESS) {
        failed(StepThread, kr, 0);
        stopped();
        IOLog("sheng devauth: thread not started (kr %d)\n", kr);
        return;
    }
    thread_deallocate(thread);
}
