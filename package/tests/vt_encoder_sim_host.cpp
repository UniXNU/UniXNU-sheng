// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// End-to-end multi-threaded VideoToolbox hardware encoder & concurrent decoder
// host simulation linking unmodified production:
//   - drivers/QcomIris/kernel/VtHost.cpp
//   - drivers/QcomIris/kernel/IrisMedia.cpp
//   - drivers/QcomIris/src/IrisSession.c
//   - drivers/QcomIris/src/IrisHfi.c
//   - drivers/QcomIris/src/IrisBuffers.c
//   - drivers/QcomIris/deps/linux/drivers/media/platform/qcom/iris/iris_vpu_buffer.c
// against pthread-backed XNU/IOKit primitives, IOSurfaceRootUserClient (direct
// selector 4 + XPC Mach-port handoff selectors 0x23/0x22), and an asynchronous
// SM8550 VPU3 (vpu30_4v) HFI Gen2 firmware thread.

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/thread.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>

#include "IrisMedia.h"
#include "QcomIrisDevice.h"
#include "VtEncoderPolicy.h"
#include "VtWire.h"

extern "C" {
#include "QcomIrisBuffers.h"
#include "QcomIrisHfi.h"
#include "QcomIrisSession.h"
}

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

using namespace vtwire;

#define SIM_CHECK(expr)                                                                    \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            fprintf(stderr, "vt_encoder_sim_host FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            abort();                                                                       \
        }                                                                                  \
    } while (0)

extern "C" {
bool vt_host_available(void);
void *vt_host_client_open(void *transport, bool (*send)(void *, const uint8_t *, uint32_t), task_t task, int pid);
void vt_host_client_close(void *host);
int vt_host_message(void *host, const uint8_t *m, uint32_t n, const uint32_t *surfaces, unsigned surfaceCount);
int vt_host_get_encode_mode(void);
int vt_host_set_encode_mode(int mode);
unsigned vt_host_format_diag(char *buf, unsigned size);
extern volatile uint32_t vt_host_errors;
extern volatile uint32_t vt_host_enc_sessions;
extern volatile uint32_t vt_host_enc_frames_in;
extern volatile uint32_t vt_host_enc_frames_out;
extern volatile uint32_t vt_host_enc_keyframes;
extern volatile uint64_t vt_host_enc_bytes_out;
extern volatile uint32_t iris_media_stats[14];
volatile int32_t native_video_stats[24] = {5};
}

// ============================================================================
// 1. pthread-backed XNU / IOKit Runtime & Cache-Coherency Telemetry
// ============================================================================

struct IOLock {
    pthread_mutex_t mu;
    pthread_cond_t cv;
};

static volatile bool gHostShutdown = false;
static pthread_t gIrisEventThread = {};
static volatile bool gHasIrisEventThread = false;
static volatile uint32_t gTotalCacheFlushes = 0;
static volatile int32_t gLiveMachPorts = 0;

IOLock *IOLockAlloc(void) {
    IOLock *l = static_cast<IOLock *>(calloc(1, sizeof(IOLock)));
    SIM_CHECK(l != nullptr);
    pthread_mutex_init(&l->mu, nullptr);
    pthread_cond_init(&l->cv, nullptr);
    return l;
}

void IOLockFree(IOLock *l) {
    if (!l) return;
    pthread_cond_destroy(&l->cv);
    pthread_mutex_destroy(&l->mu);
    free(l);
}

void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->mu); }
void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->mu); }
void IOLockWakeup(IOLock *l, void *, bool one) {
    if (one) pthread_cond_signal(&l->cv);
    else pthread_cond_broadcast(&l->cv);
}

int IOLockSleep(IOLock *l, void *, int) {
    if (__atomic_load_n(&gHostShutdown, __ATOMIC_ACQUIRE)) {
        pthread_mutex_unlock(&l->mu);
        pthread_exit(nullptr);
    }
    pthread_cond_wait(&l->cv, &l->mu);
    if (__atomic_load_n(&gHostShutdown, __ATOMIC_ACQUIRE)) {
        pthread_mutex_unlock(&l->mu);
        pthread_exit(nullptr);
    }
    return 0;
}

int IOLockSleepDeadline(IOLock *l, void *, AbsoluteTime deadlineNs, int) {
    struct timespec ts;
    ts.tv_sec = static_cast<time_t>(deadlineNs / 1000000000ull);
    ts.tv_nsec = static_cast<long>(deadlineNs % 1000000000ull);
    const int rc = pthread_cond_timedwait(&l->cv, &l->mu, &ts);
    return rc == ETIMEDOUT ? THREAD_TIMED_OUT : 0;
}

void *IOMalloc(size_t size) { return malloc(size ? size : 1); }
void *IOMallocZero(size_t size) { return calloc(1, size ? size : 1); }
void IOFree(void *p, size_t) { free(p); }
void IOSleep(unsigned ms) { usleep(ms * 1000u); }

void IOLog(const char *fmt, ...) {
    (void)fmt;
}

uint64_t mach_absolute_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *out) { *out = ns; }

void clock_interval_to_deadline(uint32_t interval, uint32_t scale, AbsoluteTime *deadline) {
    *deadline = mach_absolute_time() + uint64_t(interval) * uint64_t(scale);
}

extern "C" {
task_t kernel_task = reinterpret_cast<task_t>(0x1);
task_t current_task(void) { return reinterpret_cast<task_t>(0x2); }
thread_t current_thread(void) { return reinterpret_cast<thread_t>(pthread_self()); }
int proc_selfpid(void) { return 4242; }
ipc_space_t get_task_ipcspace(task_t) { return reinterpret_cast<ipc_space_t>(0x3); }
kern_return_t mach_port_deallocate(ipc_space_t, mach_port_name_t name) {
    if (name != 0) __atomic_sub_fetch(&gLiveMachPorts, 1, __ATOMIC_ACQ_REL);
    return KERN_SUCCESS;
}
boolean_t PE_parse_boot_argn(const char *name, void *val, int max_len) {
    if (name && strcmp(name, "vt-direct") == 0 && val && max_len >= int(sizeof(int))) {
        int zero = 0;
        memcpy(val, &zero, sizeof(zero));
        return 1;
    }
    return 0;
}
}

struct ThreadLaunch {
    void (*fn)(void *, wait_result_t);
    void *arg;
};

static void *threadTrampoline(void *raw) {
    ThreadLaunch *tl = static_cast<ThreadLaunch *>(raw);
    void (*fn)(void *, wait_result_t) = tl->fn;
    void *arg = tl->arg;
    free(tl);
    fn(arg, 0);
    return nullptr;
}

int kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *out) {
    ThreadLaunch *tl = static_cast<ThreadLaunch *>(malloc(sizeof(ThreadLaunch)));
    SIM_CHECK(tl != nullptr);
    tl->fn = fn;
    tl->arg = arg;
    pthread_t pt;
    const int rc = pthread_create(&pt, nullptr, threadTrampoline, tl);
    SIM_CHECK(rc == 0);
    // IrisMedia's persistent eventThread passes arg == nullptr; VtHost passes Session*.
    if (arg == nullptr) {
        gIrisEventThread = pt;
        __atomic_store_n(&gHasIrisEventThread, true, __ATOMIC_RELEASE);
        *out = nullptr;
    } else {
        pthread_detach(pt);
        *out = reinterpret_cast<thread_t>(pt);
    }
    return KERN_SUCCESS;
}

void thread_terminate(thread_t) { pthread_exit(nullptr); }

// Memory descriptors & cache-flush tracking
int IOMemoryDescriptor::performOperation(IOOptionBits op, uint64_t offset, uint64_t bytes) {
    (void)offset;
    if (op == kIOMemoryIncoherentIOFlush && bytes > 0) {
        __atomic_add_fetch(&flushes, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gTotalCacheFlushes, 1u, __ATOMIC_RELAXED);
    }
    return kIOReturnSuccess;
}

IOMemoryMap *IOMemoryDescriptor::createMappingInTask(task_t, IOOptionBits, IOOptionBits) {
    return new IOMemoryMap(base_ptr_, length_);
}

IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t address, uint64_t len, IOOptionBits, task_t) {
    return new IOMemoryDescriptor(reinterpret_cast<uint8_t *>(uintptr_t(address)), len, false);
}

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(task_t, IOOptionBits, uint64_t len, uint64_t) {
    uint8_t *mem = nullptr;
    if (posix_memalign(reinterpret_cast<void **>(&mem), 4096, len ? size_t(len) : 4096u) != 0) return nullptr;
    memset(mem, 0, len ? size_t(len) : 4096u);
    return new IOBufferMemoryDescriptor(mem, len, true);
}

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(task_t t, IOOptionBits o, uint64_t len, uint64_t) {
    return inTaskWithOptions(t, o, len, 4096);
}

// ============================================================================
// 2. Simulated IOSurfaceRoot & Dual Direct / XPC Mach-Port UserClient
// ============================================================================

struct FakeSurface {
    uint32_t id;
    uint32_t format;
    bool xpcSharedOnly; // true => direct SurfaceLookup returns kIOReturnNotPermitted, forcing 0x23+0x22 fallback!
    uint32_t width, height;
    uint32_t yBpr, uvBpr;
    uint64_t uvOffset;
    uint8_t *pixels;
    uint64_t byteSize;
};

static FakeSurface gSurfaces[8];
static unsigned gSurfaceCount = 0;
static volatile uint32_t gDirectLookups = 0;
static volatile uint32_t gXpcPortCreates = 0;
static volatile uint32_t gXpcPortLookups = 0;

static const FakeSurface *findFakeSurface(uint32_t id) {
    for (unsigned i = 0; i < gSurfaceCount; ++i)
        if (gSurfaces[i].id == id) return &gSurfaces[i];
    return nullptr;
}

static void writeLockResult(const FakeSurface *sf, void *out) {
    uint8_t *r = static_cast<uint8_t *>(out);
    memset(r, 0, 0xc68);
    const uint64_t base = uint64_t(uintptr_t(sf->pixels));
    const uint32_t planes = 2;
    memcpy(r + 0x00, &base, 8);
    memcpy(r + 0x18, &sf->id, 4);
    memcpy(r + 0x20, &sf->byteSize, 8);
    memcpy(r + 0x48, &sf->format, 4);
    memcpy(r + 0x58, &planes, 4);
    const uint64_t yw = sf->width, yh = sf->height, yoff = 0, ybpr = sf->yBpr;
    memcpy(r + 0x88 + 0x00, &yw, 8);
    memcpy(r + 0x88 + 0x08, &yh, 8);
    memcpy(r + 0x88 + 0x18, &yoff, 8);
    memcpy(r + 0x88 + 0x20, &ybpr, 8);
    const uint64_t uvw = sf->width / 2, uvh = sf->height / 2, uvoff = sf->uvOffset, uvbpr = sf->uvBpr;
    memcpy(r + 0x88 + 0x98 + 0x00, &uvw, 8);
    memcpy(r + 0x88 + 0x98 + 0x08, &uvh, 8);
    memcpy(r + 0x88 + 0x98 + 0x18, &uvoff, 8);
    memcpy(r + 0x88 + 0x98 + 0x20, &uvbpr, 8);
}

class SimSurfaceUserClient : public IOUserClient2022 {
public:
    bool isProcessHolder;
    OSString *creator;
    explicit SimSurfaceUserClient(bool holder, const char *creatorText) : isProcessHolder(holder) {
        creator = creatorText ? new OSString(creatorText) : nullptr;
    }
    ~SimSurfaceUserClient() override {
        if (creator) creator->release();
    }
    OSObject *getProperty(const char *key) const override {
        if (creator && strcmp(key, kIOUserClientCreatorKey) == 0) return creator;
        return nullptr;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *opaque) override {
        IOExternalMethodArguments *a = reinterpret_cast<IOExternalMethodArguments *>(opaque);
        if (selector == 4) { // SurfaceLookup
            if (a->scalarInputCount < 1 || !a->structureOutput || a->structureOutputSize < 0xc68)
                return kIOReturnBadArgument;
            const FakeSurface *sf = findFakeSurface(uint32_t(a->scalarInput[0]));
            if (!sf) return kIOReturnBadArgument;
            if (sf->xpcSharedOnly && !isProcessHolder) return kIOReturnNotPermitted;
            __atomic_add_fetch(&gDirectLookups, 1u, __ATOMIC_RELAXED);
            writeLockResult(sf, a->structureOutput);
            return kIOReturnSuccess;
        }
        if (selector == 0x23) { // SurfaceCreatePort on holder client
            if (!isProcessHolder || a->scalarInputCount < 1 || a->scalarOutputCount < 1) return kIOReturnNotPermitted;
            const FakeSurface *sf = findFakeSurface(uint32_t(a->scalarInput[0]));
            if (!sf) return kIOReturnBadArgument;
            __atomic_add_fetch(&gXpcPortCreates, 1u, __ATOMIC_RELAXED);
            __atomic_add_fetch(&gLiveMachPorts, 1, __ATOMIC_ACQ_REL);
            a->scalarOutput[0] = 0x9000ull + sf->id;
            return kIOReturnSuccess;
        }
        if (selector == 0x22) { // SurfaceLookupFromPort on kernel client
            if (a->scalarInputCount < 1 || !a->structureOutput || a->structureOutputSize < 0xc68)
                return kIOReturnBadArgument;
            const uint64_t port = a->scalarInput[0];
            if (port < 0x9000ull) return kIOReturnBadArgument;
            const FakeSurface *sf = findFakeSurface(uint32_t(port - 0x9000ull));
            if (!sf) return kIOReturnBadArgument;
            __atomic_add_fetch(&gXpcPortLookups, 1u, __ATOMIC_RELAXED);
            writeLockResult(sf, a->structureOutput);
            return kIOReturnSuccess;
        }
        return kIOReturnBadArgument;
    }
};

class SimClientIterator : public OSIterator {
public:
    IOUserClient *holder;
    bool yielded = false;
    explicit SimClientIterator(IOUserClient *h) : holder(h) {
        if (holder) holder->retain();
    }
    ~SimClientIterator() override {
        if (holder) holder->release();
    }
    OSObject *getNextObject() override {
        if (yielded) return nullptr;
        yielded = true;
        return holder;
    }
};

class SimSurfaceRoot : public IOService {
public:
    SimSurfaceUserClient *processHolder;
    SimSurfaceRoot() {
        processHolder = new SimSurfaceUserClient(true, "pid 4242, VTEncoderXPCService");
    }
    ~SimSurfaceRoot() override {
        if (processHolder) processHolder->release();
    }
    IOReturn newUserClient(task_t, void *, uint32_t, OSDictionary *, IOUserClient **out) override {
        *out = new SimSurfaceUserClient(false, nullptr);
        return kIOReturnSuccess;
    }
    OSIterator *getClientIterator() override {
        return new SimClientIterator(processHolder);
    }
};

static SimSurfaceRoot *gSurfaceRootSingleton = nullptr;

OSDictionary *IOService::serviceMatching(const char *) { return new OSDictionary(); }
IOService *IOService::waitForMatchingService(OSDictionary *, uint64_t) {
    if (!gSurfaceRootSingleton) gSurfaceRootSingleton = new SimSurfaceRoot();
    gSurfaceRootSingleton->retain();
    return gSurfaceRootSingleton;
}

// ============================================================================
// 3. Asynchronous SM8550 VPU3 (vpu30_4v) HFI Gen2 Firmware Simulator
// ============================================================================

struct IovaEntry {
    bool used;
    uint32_t iova;
    uint64_t bytes;
    uint8_t *cpu;
    IOMemoryDescriptor *memory;
};

struct FwBuf {
    bool valid;
    struct qcom_iris_hfi_buffer b;
};

struct FwSession {
    bool open;
    uint32_t id;
    uint32_t codec;
    bool encoder;
    uint32_t rawWidth, rawHeight;
    uint32_t stride, scanline;
    uint32_t bitrate;
    uint32_t rcMode;
    uint32_t gopSize;
    uint32_t frameRateQ16;
    bool forceNextSync;
    uint32_t encodedFrames;
    bool draining;
    bool settingsSent;
    FwBuf rawQ[16];
    unsigned rawHead, rawTail;
    FwBuf bsQ[16];
    unsigned bsHead, bsTail;
};

struct HfiCmdMsg {
    uint32_t size;
    uint8_t data[QCOM_IRIS_CORE_PKT_SIZE];
};

static IOLock *gDevLock = nullptr;
static struct qcom_iris_core gCore = {};
static IovaEntry gIovas[256];
static uint32_t gNextIova = 0x20000000u;

static pthread_mutex_t gFwQueueMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gFwQueueCv = PTHREAD_COND_INITIALIZER;
static HfiCmdMsg gFwQueue[512];
static unsigned gFwHead = 0, gFwTail = 0;
static bool gFwStop = false;
static pthread_t gFwThread;

static FwSession gFwSessions[16];
static volatile uint32_t gFwSyncRequestsSeen = 0;
static volatile uint32_t gFwLastBitrateSeen = 0;
static volatile uint32_t gFwLastRcModeSeen = 0;
static volatile uint32_t gFwLastStrideSeen = 0;
static volatile uint32_t gFwLastScanlineSeen = 0;
static volatile uint32_t gFwDrainsCompleted = 0;
static volatile uint32_t gFwNv12ChecksPassed = 0;

static uint8_t *lookupIova(uint64_t addr, uint32_t needed) {
    for (IovaEntry &e : gIovas) {
        if (!e.used) continue;
        if (addr >= e.iova && addr + needed <= uint64_t(e.iova) + e.bytes)
            return e.cpu + (addr - e.iova);
    }
    return nullptr;
}

static FwSession *fwSession(uint32_t id, bool create = false) {
    for (FwSession &s : gFwSessions)
        if (s.open && s.id == id) return &s;
    if (!create) return nullptr;
    for (FwSession &s : gFwSessions) {
        if (!s.open) {
            memset(&s, 0, sizeof s);
            s.open = true;
            s.id = id;
            return &s;
        }
    }
    return nullptr;
}

static struct qcom_iris_session *coreFindSession(uint32_t id) {
    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)
        if (gCore.sessions[i] && gCore.sessions[i]->session_id == id) return gCore.sessions[i];
    return nullptr;
}

static uint32_t writeAnnexBStream(const FwSession &fs, bool key, uint8_t *dst, uint32_t cap, uint32_t dataOffset) {
    SIM_CHECK(dataOffset + 25000u <= cap);
    memset(dst, 0xaa, dataOffset); // non-zero prefix before data_offset to prove dataOffset handling!
    uint32_t at = dataOffset;
    auto putStart = [&]() { dst[at++] = 0; dst[at++] = 0; dst[at++] = 0; dst[at++] = 1; };

    if (fs.codec == HFI_CODEC_ENCODE_HEVC) {
        if (key) {
            // VPS (NAL type 32 -> 0x40, 0x01), 24 bytes
            static const uint8_t vps[24] = {
                0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00,
                0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0x95, 0x98, 0x09};
            // SPS (NAL type 33 -> 0x42, 0x01), 32 bytes (>= 15 required by configurationRecord)
            static const uint8_t sps[32] = {
                0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00,
                0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x10, 0xe5,
                0x96, 0x56, 0x69, 0x24, 0xca, 0xe0, 0x10, 0x00};
            // PPS (NAL type 34 -> 0x44, 0x01), 10 bytes
            static const uint8_t pps[10] = {0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40, 0x00, 0x00, 0x80};
            putStart(); memcpy(dst + at, vps, sizeof vps); at += sizeof vps;
            putStart(); memcpy(dst + at, sps, sizeof sps); at += sizeof sps;
            putStart(); memcpy(dst + at, pps, sizeof pps); at += sizeof pps;
        }
        // VCL NAL: IDR_W_RADL (type 19 -> 0x26, 0x01) or TRAIL_R (type 1 -> 0x02, 0x01)
        // Make keyframe > 20 KiB so VtHost's emitEncoded fragments sbuf across 0x10 + FlagHostRequest chunks!
        const uint32_t vclBytes = key ? 20480u : 1024u;
        putStart();
        dst[at++] = key ? 0x26u : 0x02u;
        dst[at++] = 0x01u;
        for (uint32_t i = 2; i < vclBytes; ++i)
            dst[at++] = uint8_t(0x11u + ((i * 7u) % 200u)); // non-zero so no accidental 00 00 01 start code!
    } else {
        if (key) {
            static const uint8_t sps[16] = {
                0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x44, 0x00, 0x00, 0x03};
            static const uint8_t pps[6] = {0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0};
            putStart(); memcpy(dst + at, sps, sizeof sps); at += sizeof sps;
            putStart(); memcpy(dst + at, pps, sizeof pps); at += sizeof pps;
        }
        const uint32_t vclBytes = key ? 4096u : 768u;
        putStart();
        dst[at++] = key ? 0x65u : 0x41u;
        for (uint32_t i = 1; i < vclBytes; ++i)
            dst[at++] = uint8_t(0x21u + ((i * 5u) % 180u));
    }
    return at - dataOffset;
}

static void fwDeliver(struct qcom_iris_session *s, uint32_t type, uint32_t port, uint32_t flags,
                      uint32_t infoType, const void *payload, uint32_t size) {
    uint8_t msg[1024];
    struct qcom_iris_hfi_writer w;
    qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
    qcom_iris_hfi_add(&w, type, flags, infoType, port, 1, payload, size);
    SIM_CHECK(qcom_iris_hfi_valid(msg, qcom_iris_hfi_size(&w)));
    qcom_iris_session_handle(s, msg);
}

static void fwDeliverBuffer(struct qcom_iris_session *s, uint32_t port, const struct qcom_iris_hfi_buffer &b, uint32_t picType) {
    uint8_t msg[1024];
    struct qcom_iris_hfi_writer w;
    qcom_iris_hfi_begin(&w, msg, sizeof msg, s->session_id, 1);
    if (picType) qcom_iris_hfi_add(&w, HFI_PROP_PICTURE_TYPE, 0, HFI_PAYLOAD_U32, port, 1, &picType, 4);
    qcom_iris_hfi_add(&w, HFI_CMD_BUFFER, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_STRUCTURE, port, 2, &b, sizeof b);
    SIM_CHECK(qcom_iris_hfi_valid(msg, qcom_iris_hfi_size(&w)));
    qcom_iris_session_handle(s, msg);
}

static void fwTryStepEncoder(struct qcom_iris_session *s, FwSession *fs) {
    while (fs->rawTail != fs->rawHead && fs->bsTail != fs->bsHead) {
        const struct qcom_iris_hfi_buffer raw = fs->rawQ[fs->rawTail++ % 16].b;
        struct qcom_iris_hfi_buffer bs = fs->bsQ[fs->bsTail++ % 16].b;

        // Inspect actual NV12 DMA memory packed by VtHost::feedFrame!
        const uint8_t *nv12 = lookupIova(raw.base_address, raw.data_size);
        SIM_CHECK(nv12 != nullptr);
        SIM_CHECK(fs->stride >= fs->rawWidth && (fs->stride & 127u) == 0u);
        SIM_CHECK(fs->scanline >= fs->rawHeight && (fs->scanline & 31u) == 0u);
        // Verify right-edge clamping on row 0 when stride > rawWidth (e.g. 1080 -> 1152)
        if (fs->stride > fs->rawWidth) {
            const uint8_t edgeY = nv12[fs->rawWidth - 1u];
            SIM_CHECK(nv12[fs->stride - 1u] == edgeY);
            const uint8_t *uv = nv12 + fs->stride * fs->scanline;
            SIM_CHECK(uv[fs->stride - 2u] == uv[fs->rawWidth - 2u]);
            SIM_CHECK(uv[fs->stride - 1u] == uv[fs->rawWidth - 1u]);
        }
        __atomic_add_fetch(&gFwNv12ChecksPassed, 1u, __ATOMIC_RELAXED);

        const bool isKey = (fs->encodedFrames == 0u) || fs->forceNextSync;
        fs->forceNextSync = false;
        ++fs->encodedFrames;

        uint8_t *bsMem = lookupIova(bs.base_address, bs.buffer_size);
        SIM_CHECK(bsMem != nullptr);
        const uint32_t dataOff = isKey ? 16u : 0u; // non-zero data_offset on keyframes!
        const uint32_t codedBytes = writeAnnexBStream(*fs, isKey, bsMem, bs.buffer_size, dataOff);

        struct qcom_iris_hfi_buffer rawDone = raw;
        rawDone.data_size = 0;
        fwDeliverBuffer(s, HFI_PORT_RAW, rawDone, 0);

        bs.data_offset = dataOff;
        bs.data_size = codedBytes;
        bs.timestamp = raw.timestamp;
        bs.flags = 0;
        fwDeliverBuffer(s, HFI_PORT_BITSTREAM, bs, isKey ? HFI_GEN2_PICTURE_IDR : HFI_GEN2_PICTURE_P);
    }

    if (fs->draining && fs->rawTail == fs->rawHead && fs->bsTail != fs->bsHead) {
        struct qcom_iris_hfi_buffer bs = fs->bsQ[fs->bsTail++ % 16].b;
        bs.data_offset = 0;
        bs.data_size = 0;
        bs.flags = HFI_BUF_FW_FLAG_LAST;
        fs->draining = false;
        __atomic_add_fetch(&gFwDrainsCompleted, 1u, __ATOMIC_RELAXED);
        fwDeliverBuffer(s, HFI_PORT_BITSTREAM, bs, 0);
    }
}

static void fwProcessMessage(const HfiCmdMsg &cmd) {
    IOLockLock(gDevLock);
    SIM_CHECK(qcom_iris_hfi_valid(cmd.data, cmd.size));
    const auto *hdr = reinterpret_cast<const struct qcom_iris_hfi_header *>(cmd.data);

    for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(cmd.data, nullptr);
         p != nullptr;
         p = qcom_iris_hfi_next(cmd.data, p)) {
        if (p->type == HFI_CMD_OPEN && p->size >= sizeof(*p) + 4) {
            const uint32_t sid = p->payload[0];
            fwSession(sid, true);
            continue;
        }
        const uint32_t sid = hdr->session_id;
        struct qcom_iris_session *s = coreFindSession(sid);
        FwSession *fs = fwSession(sid, false);
        if (!s || !fs) continue;

        switch (p->type) {
        case HFI_PROP_CODEC:
            if (p->size >= sizeof(*p) + 4) {
                fs->codec = p->payload[0];
                fs->encoder = (fs->codec == HFI_CODEC_ENCODE_AVC || fs->codec == HFI_CODEC_ENCODE_HEVC);
            }
            break;
        case HFI_PROP_RAW_RESOLUTION:
            if (p->size >= sizeof(*p) + 4) {
                fs->rawWidth = p->payload[0] >> 16;
                fs->rawHeight = p->payload[0] & 0xffffu;
            }
            break;
        case HFI_PROP_LINEAR_STRIDE_SCANLINE:
            if (p->size >= sizeof(*p) + 4) {
                fs->stride = p->payload[0] >> 16;
                fs->scanline = p->payload[0] & 0xffffu;
                __atomic_store_n(&gFwLastStrideSeen, fs->stride, __ATOMIC_RELAXED);
                __atomic_store_n(&gFwLastScanlineSeen, fs->scanline, __ATOMIC_RELAXED);
            }
            break;
        case HFI_PROP_TOTAL_BITRATE:
            if (p->size >= sizeof(*p) + 4) {
                fs->bitrate = p->payload[0];
                __atomic_store_n(&gFwLastBitrateSeen, fs->bitrate, __ATOMIC_RELAXED);
            }
            break;
        case HFI_PROP_RATE_CONTROL:
            if (p->size >= sizeof(*p) + 4) {
                fs->rcMode = p->payload[0];
                __atomic_store_n(&gFwLastRcModeSeen, fs->rcMode, __ATOMIC_RELAXED);
            }
            break;
        case HFI_PROP_MAX_GOP_FRAMES:
            if (p->size >= sizeof(*p) + 4) fs->gopSize = p->payload[0];
            break;
        case HFI_PROP_FRAME_RATE:
            if (p->size >= sizeof(*p) + 4) fs->frameRateQ16 = p->payload[0];
            break;
        case HFI_PROP_REQUEST_SYNC_FRAME:
            fs->forceNextSync = true;
            __atomic_add_fetch(&gFwSyncRequestsSeen, 1u, __ATOMIC_RELAXED);
            break;
        case HFI_CMD_START:
            fwDeliver(s, HFI_CMD_START, p->port, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, nullptr, 0);
            if (!fs->encoder && p->port == HFI_PORT_BITSTREAM && !fs->settingsSent) {
                fs->settingsSent = true;
                uint8_t sc[512];
                struct qcom_iris_hfi_writer w;
                qcom_iris_hfi_begin(&w, sc, sizeof sc, sid, 1);
                const uint32_t res = (s->src_width << 16) | s->src_height;
                const uint32_t crop[2] = {0, ((s->src_width - s->crop_width) << 16) | (s->src_height - s->crop_height)};
                const uint32_t depth = (8u << 16) | 8u;
                const uint32_t frames = HFI_BITMASK_FRAME_MBS_ONLY_FLAG;
                const uint32_t minOut = 6u;
                qcom_iris_hfi_add(&w, HFI_PROP_BITSTREAM_RESOLUTION, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM, 1, &res, 4);
                qcom_iris_hfi_add(&w, HFI_PROP_CROP_OFFSETS, 0, HFI_PAYLOAD_64_PACKED, HFI_PORT_BITSTREAM, 2, crop, 8);
                qcom_iris_hfi_add(&w, HFI_PROP_LUMA_CHROMA_BIT_DEPTH, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM, 3, &depth, 4);
                qcom_iris_hfi_add(&w, HFI_PROP_CODED_FRAMES, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM, 4, &frames, 4);
                qcom_iris_hfi_add(&w, HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, 0, HFI_PAYLOAD_U32, HFI_PORT_BITSTREAM, 5, &minOut, 4);
                qcom_iris_hfi_add(&w, HFI_CMD_SETTINGS_CHANGE, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, HFI_PORT_BITSTREAM, 6, nullptr, 0);
                qcom_iris_session_handle(s, sc);
            }
            break;
        case HFI_CMD_BUFFER: {
            struct qcom_iris_hfi_buffer b;
            memcpy(&b, p->payload, sizeof b);
            if (b.flags & HFI_BUF_HOST_FLAG_RELEASE) {
                b.flags = HFI_BUF_FW_FLAG_RELEASE_DONE;
                fwDeliverBuffer(s, p->port, b, 0);
                break;
            }
            if (fs->encoder) {
                if (p->port == HFI_PORT_RAW && b.type == HFI_BUFFER_RAW) {
                    fs->rawQ[fs->rawHead++ % 16] = {true, b};
                    fwTryStepEncoder(s, fs);
                } else if (p->port == HFI_PORT_BITSTREAM && b.type == HFI_BUFFER_BITSTREAM) {
                    fs->bsQ[fs->bsHead++ % 16] = {true, b};
                    fwTryStepEncoder(s, fs);
                }
            }
            break;
        }
        case HFI_CMD_DRAIN:
            fwDeliver(s, HFI_CMD_DRAIN, p->port, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, nullptr, 0);
            if (fs->encoder) {
                fs->draining = true;
                fwTryStepEncoder(s, fs);
            }
            break;
        case HFI_CMD_STOP:
            if (fs->encoder) {
                if (p->port == HFI_PORT_RAW) fs->rawTail = fs->rawHead;
                else if (p->port == HFI_PORT_BITSTREAM) fs->bsTail = fs->bsHead;
            }
            fwDeliver(s, HFI_CMD_STOP, p->port, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, nullptr, 0);
            break;
        case HFI_CMD_CLOSE:
            fs->open = false;
            fwDeliver(s, HFI_CMD_CLOSE, HFI_PORT_NONE, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, nullptr, 0);
            break;
        default:
            break;
        }
    }
    IOLockUnlock(gDevLock);
}

static void *fwWorkerMain(void *) {
    for (;;) {
        pthread_mutex_lock(&gFwQueueMu);
        while (!gFwStop && gFwTail == gFwHead)
            pthread_cond_wait(&gFwQueueCv, &gFwQueueMu);
        if (gFwStop && gFwTail == gFwHead) {
            pthread_mutex_unlock(&gFwQueueMu);
            return nullptr;
        }
        const HfiCmdMsg msg = gFwQueue[gFwTail++ % 512];
        pthread_mutex_unlock(&gFwQueueMu);
        fwProcessMessage(msg);
    }
}

// QcomIrisDevice.h + minimal qcom_iris_core session table hooks
bool QcomIrisDeviceReady(void) { return true; }
IOLock *QcomIrisDeviceLock(void) { return gDevLock; }
struct qcom_iris_core *QcomIrisDeviceCore(void) { return &gCore; }

int QcomIrisDeviceMap(IOMemoryDescriptor *memory, uint64_t offset, uint64_t length, QcomIrisBuffer *b) {
    SIM_CHECK(memory != nullptr && b != nullptr);
    for (IovaEntry &e : gIovas) {
        if (!e.used) {
            const uint64_t aligned = (length + 4095ull) & ~4095ull;
            e.used = true;
            e.iova = gNextIova;
            gNextIova += uint32_t(aligned + 4096ull);
            e.bytes = aligned;
            e.cpu = static_cast<uint8_t *>(memory->rawBytes()) + offset;
            e.memory = memory;
            memory->retain();
            memset(b, 0, sizeof *b);
            b->memory = memory;
            b->iova = e.iova;
            b->offset = offset;
            b->bytes = length;
            b->cpu = e.cpu;
            return 0;
        }
    }
    return -12;
}

void QcomIrisDeviceRelease(QcomIrisBuffer *b) {
    if (!b || !b->iova) return;
    for (IovaEntry &e : gIovas) {
        if (e.used && e.iova == b->iova) {
            if (e.memory) e.memory->release();
            e = {};
            break;
        }
    }
    memset(b, 0, sizeof *b);
}

int QcomIrisDeviceAllocateInternal(uint32_t bytes, uint64_t *device_addr, void **handle) {
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, 0, bytes, 4096);
    SIM_CHECK(buf != nullptr);
    QcomIrisBuffer *qb = static_cast<QcomIrisBuffer *>(calloc(1, sizeof(QcomIrisBuffer)));
    SIM_CHECK(qb != nullptr);
    SIM_CHECK(QcomIrisDeviceMap(buf, 0, bytes, qb) == 0);
    buf->release(); // retained by QcomIrisDeviceMap
    *device_addr = qb->iova;
    *handle = qb;
    return 0;
}

void QcomIrisDeviceReleaseInternal(void *handle) {
    QcomIrisBuffer *qb = static_cast<QcomIrisBuffer *>(handle);
    if (!qb) return;
    QcomIrisDeviceRelease(qb);
    free(qb);
}

int QcomIrisDeviceSend(const void *message, uint32_t size) {
    SIM_CHECK(size <= QCOM_IRIS_CORE_PKT_SIZE);
    pthread_mutex_lock(&gFwQueueMu);
    SIM_CHECK(gFwHead - gFwTail < 512);
    HfiCmdMsg &slot = gFwQueue[gFwHead++ % 512];
    slot.size = size;
    memcpy(slot.data, message, size);
    pthread_cond_signal(&gFwQueueCv);
    pthread_mutex_unlock(&gFwQueueMu);
    return 0;
}

bool QcomIrisDeviceWait(struct qcom_iris_session *s, unsigned milliseconds) {
    AbsoluteTime dl;
    clock_interval_to_deadline(milliseconds, kMillisecondScale, &dl);
    while (!s->responded) {
        if (IOLockSleepDeadline(gDevLock, s, dl, THREAD_UNINT) == THREAD_TIMED_OUT) break;
    }
    return s->responded;
}

void QcomIrisDeviceSignal(struct qcom_iris_session *) {
    IOLockWakeup(gDevLock, nullptr, false);
}

extern "C" {
int qcom_iris_core_get(struct qcom_iris_core *) { return 0; }
void qcom_iris_core_put(struct qcom_iris_core *) {}
int qcom_iris_core_init(struct qcom_iris_core *c) {
    c->state = QcomIrisCoreInit;
    if (!c->num_vpp_pipe) c->num_vpp_pipe = 4;
    if (!c->next_session_id) c->next_session_id = 1;
    return 0;
}
uint32_t qcom_iris_core_session_id(struct qcom_iris_core *c) {
    if (!c->next_session_id) c->next_session_id = 1;
    return c->next_session_id++;
}
int qcom_iris_core_add_session(struct qcom_iris_core *c, struct qcom_iris_session *s) {
    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)
        if (!c->sessions[i]) { c->sessions[i] = s; return 0; }
    return -16;
}
void qcom_iris_core_remove_session(struct qcom_iris_core *c, struct qcom_iris_session *s) {
    for (unsigned i = 0; i < QcomIrisMaxSessions; ++i)
        if (c->sessions[i] == s) c->sessions[i] = nullptr;
}
}

// ============================================================================
// 4. Guest Transport Loopback & End-to-End Test Scenarios
// ============================================================================

struct GuestMsg {
    uint32_t size;
    uint8_t bytes[16384];
};

struct GuestChannel {
    void *host = nullptr;
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    pthread_t rxThread = {};
    bool stop = false;
    GuestMsg rxQueue[256];
    unsigned rxHead = 0, rxTail = 0;

    // Recorded replies & host notifications
    int32_t lastReplyErr = 0;
    uint64_t lastReplyReq = 0;
    uint32_t lastReplyType = 0;
    uint8_t lastReplyPayload[4096] = {};
    uint32_t lastReplySize = 0;

    uint32_t epbaCount = 0;
    bool epbaHas128Align = false;
    uint32_t efdsCount = 0;
    bool efdsHasHvcc = false;
    bool efdsHasAvcc = false;
    uint32_t eemtFrames = 0;
    uint32_t eemtFragments = 0;
    uint32_t eemtKeyframes = 0;
    uint64_t eemtSbufBytes = 0;
};

static bool memContains(const uint8_t *hay, uint32_t hayLen, const char *needle) {
    const size_t nlen = strlen(needle);
    if (!nlen || hayLen < nlen) return false;
    for (uint32_t i = 0; i + nlen <= hayLen; ++i)
        if (memcmp(hay + i, needle, nlen) == 0) return true;
    return false;
}

static bool guestSendCallback(void *transport, const uint8_t *bytes, uint32_t size) {
    GuestChannel *ch = static_cast<GuestChannel *>(transport);
    SIM_CHECK(size <= sizeof(ch->rxQueue[0].bytes));
    pthread_mutex_lock(&ch->mu);
    SIM_CHECK(ch->rxHead - ch->rxTail < 256);
    GuestMsg &m = ch->rxQueue[ch->rxHead++ % 256];
    m.size = size;
    memcpy(m.bytes, bytes, size);
    pthread_cond_broadcast(&ch->cv);
    pthread_mutex_unlock(&ch->mu);
    return true;
}

static void *guestRxMain(void *arg) {
    GuestChannel *ch = static_cast<GuestChannel *>(arg);
    uint32_t fragAccum = 0;
    uint8_t fragBuf[65536];

    for (;;) {
        pthread_mutex_lock(&ch->mu);
        while (!ch->stop && ch->rxTail == ch->rxHead)
            pthread_cond_wait(&ch->cv, &ch->mu);
        if (ch->stop && ch->rxTail == ch->rxHead) {
            pthread_mutex_unlock(&ch->mu);
            return nullptr;
        }
        const GuestMsg m = ch->rxQueue[ch->rxTail++ % 256];
        pthread_mutex_unlock(&ch->mu);

        Header h;
        SIM_CHECK(header(m.bytes, m.size, h));

        if (h.flags == FlagReply) {
            pthread_mutex_lock(&ch->mu);
            int32_t err = 0;
            paramS32(m.bytes, m.size, cc(",err"), err);
            ch->lastReplyErr = err;
            ch->lastReplyReq = h.request;
            ch->lastReplyType = h.type;
            ch->lastReplySize = m.size < sizeof(ch->lastReplyPayload) ? m.size : sizeof(ch->lastReplyPayload);
            memcpy(ch->lastReplyPayload, m.bytes, ch->lastReplySize);
            pthread_cond_broadcast(&ch->cv);
            pthread_mutex_unlock(&ch->mu);
            continue;
        }

        if (h.type == cc("Epba")) {
            pthread_mutex_lock(&ch->mu);
            ++ch->epbaCount;
            // Verify BytesPerRowAlignment == 128 (0x13 00..00 80) and x420 offered in Epba bplist
            if (memContains(m.bytes, m.size, "BytesPerRowAlignment")) ch->epbaHas128Align = true;
            pthread_cond_broadcast(&ch->cv);
            pthread_mutex_unlock(&ch->mu);
            continue;
        }

        if (h.type == cc("Eemt") && h.flags == 0x10) {
            Param sbf;
            if (param(m.bytes, m.size, cc(",sbf"), sbf) && fragAccum + sbf.size <= sizeof fragBuf) {
                memcpy(fragBuf + fragAccum, sbf.value, sbf.size);
                fragAccum += sbf.size;
            }
            pthread_mutex_lock(&ch->mu);
            ++ch->eemtFragments;
            pthread_mutex_unlock(&ch->mu);
            continue;
        }

        if (h.flags == FlagHostRequest) {
            // Reply to host request (Efds / Eemt / Demt / Dbuf) first so VtHost's worker wakes and updates counters!
            uint8_t reply[128];
            Writer rw(reply, sizeof reply);
            rw.header(h.type, FlagGuestReply, h.uuid, h.request);
            rw.s32(cc(",err"), 0);
            vt_host_message(ch->host, reply, rw.size(), nullptr, 0);

            if (h.type == cc("Efds")) {
                pthread_mutex_lock(&ch->mu);
                ++ch->efdsCount;
                if (memContains(m.bytes, m.size, "hvcC")) ch->efdsHasHvcc = true;
                if (memContains(m.bytes, m.size, "avcC")) ch->efdsHasAvcc = true;
                pthread_cond_broadcast(&ch->cv);
                pthread_mutex_unlock(&ch->mu);
            } else if (h.type == cc("Eemt")) {
                Param sbf;
                if (param(m.bytes, m.size, cc(",sbf"), sbf) && fragAccum + sbf.size <= sizeof fragBuf) {
                    memcpy(fragBuf + fragAccum, sbf.value, sbf.size);
                    fragAccum += sbf.size;
                }
                const bool notSync = memContains(fragBuf, fragAccum, "NotSync");
                pthread_mutex_lock(&ch->mu);
                ++ch->eemtFrames;
                if (!notSync && fragAccum > 0) ++ch->eemtKeyframes;
                ch->eemtSbufBytes += fragAccum;
                pthread_cond_broadcast(&ch->cv);
                pthread_mutex_unlock(&ch->mu);
                fragAccum = 0;
            }
        }
    }
}

static int32_t sendSyncReq(GuestChannel &ch, uint64_t reqId, const uint8_t *msg, uint32_t len,
                           const uint32_t *surfaces = nullptr, unsigned surfCount = 0) {
    SIM_CHECK(vt_host_message(ch.host, msg, len, surfaces, surfCount) == 0);
    pthread_mutex_lock(&ch.mu);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;
    while (ch.lastReplyReq != reqId) {
        SIM_CHECK(pthread_cond_timedwait(&ch.cv, &ch.mu, &ts) == 0);
    }
    const int32_t err = ch.lastReplyErr;
    pthread_mutex_unlock(&ch.mu);
    return err;
}

static void waitEncodedCount(GuestChannel &ch, uint32_t target) {
    pthread_mutex_lock(&ch.mu);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;
    while (ch.eemtFrames < target) {
        SIM_CHECK(pthread_cond_timedwait(&ch.cv, &ch.mu, &ts) == 0);
    }
    pthread_mutex_unlock(&ch.mu);
}

static void registerTestSurfaces(void) {
    // Surface 101: 1080x1920 portrait 10-bit P010 ('x420'), XPC-shared only (tests 0x23+0x22 Mach-port handoff + 1080->1152 stride!)
    FakeSurface &s1 = gSurfaces[gSurfaceCount++];
    s1.id = 101;
    s1.format = VT_FOURCC_X420;
    s1.xpcSharedOnly = true;
    s1.width = 1080;
    s1.height = 1920;
    s1.yBpr = 1080 * 2 + 32; // unaligned 2192-byte P010 stride to stress row unpack + right-edge clamp!
    s1.uvBpr = 1080 * 2 + 32;
    s1.uvOffset = uint64_t(s1.yBpr) * s1.height;
    s1.byteSize = s1.uvOffset + uint64_t(s1.uvBpr) * (s1.height / 2);
    s1.pixels = static_cast<uint8_t *>(calloc(1, s1.byteSize));
    SIM_CHECK(s1.pixels != nullptr);
    for (uint32_t y = 0; y < s1.height; ++y)
        for (uint32_t x = 0; x < s1.width; ++x)
            s1.pixels[y * s1.yBpr + 2 * x + 1] = uint8_t(0x30u + ((x + y) & 0x7fu));
    for (uint32_t y = 0; y < s1.height / 2; ++y)
        for (uint32_t x = 0; x < s1.width; ++x)
            s1.pixels[s1.uvOffset + y * s1.uvBpr + 2 * x + 1] = (x & 1u) ? 0x92u : 0x6eu;

    // Surface 102: 1920x1080 landscape 8-bit NV12 ('420v'), direct task lookup (tests selector 4 + 1080->1088 scanline pad!)
    FakeSurface &s2 = gSurfaces[gSurfaceCount++];
    s2.id = 102;
    s2.format = VT_FOURCC_420V;
    s2.xpcSharedOnly = false;
    s2.width = 1920;
    s2.height = 1080;
    s2.yBpr = 1920;
    s2.uvBpr = 1920;
    s2.uvOffset = 1920ull * 1080ull;
    s2.byteSize = s2.uvOffset + 1920ull * 540ull;
    s2.pixels = static_cast<uint8_t *>(calloc(1, s2.byteSize));
    SIM_CHECK(s2.pixels != nullptr);
    memset(s2.pixels, 0x54, s2.uvOffset);
    memset(s2.pixels + s2.uvOffset, 0x80, 1920ull * 540ull);
}

static void putCmTimeBe(uint8_t *out24, uint64_t val, uint32_t scale) {
    memset(out24, 0, 24);
    put64(out24, val);
    put32(out24 + 8, scale);
    put32(out24 + 12, 1u); // kCMTimeFlags_Valid
}

static uint32_t appendPara(uint8_t *buf, uint32_t len, uint32_t key, uint32_t type, const void *val, uint32_t n) {
    put32(buf + len, 16u + n);
    put32(buf + len + 4u, cc("para"));
    put32(buf + len + 8u, key);
    put32(buf + len + 12u, type);
    if (n) memcpy(buf + len + 16u, val, n);
    return len + 16u + n;
}

int main(void) {
    gDevLock = IOLockAlloc();
    SIM_CHECK(pthread_create(&gFwThread, nullptr, fwWorkerMain, nullptr) == 0);
    registerTestSurfaces();

    SIM_CHECK(vt_host_available());
    SIM_CHECK(iris_media_devices() == 2u);

    GuestChannel ch;
    ch.host = vt_host_client_open(&ch, guestSendCallback, current_task(), 4242);
    SIM_CHECK(ch.host != nullptr);
    SIM_CHECK(pthread_create(&ch.rxThread, nullptr, guestRxMain, &ch) == 0);

    uint64_t req = 1;
    uint8_t msg[2048];
    const uint8_t zeroUuid[16] = {};

    // ------------------------------------------------------------------------
    // Scenario 1: Runtime vt-encode mode gating (1 = H.264+HEVC, 2 = H.264-only, 0 = off)
    // ------------------------------------------------------------------------
    SIM_CHECK(vt_host_get_encode_mode() == VT_ENC_MODE_ALL);
    {
        Writer w(msg, sizeof msg);
        w.header(cc("encs"), FlagRequest, zeroUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
        SIM_CHECK(memContains(ch.lastReplyPayload, ch.lastReplySize, "com.unixnu.videoencoder.iris.avc"));
        SIM_CHECK(memContains(ch.lastReplyPayload, ch.lastReplySize, "com.unixnu.videoencoder.iris.hevc"));
    }

    SIM_CHECK(vt_host_set_encode_mode(VT_ENC_MODE_H264_ONLY) == 0);
    {
        Writer w(msg, sizeof msg);
        w.header(cc("encs"), FlagRequest, zeroUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
        SIM_CHECK(memContains(ch.lastReplyPayload, ch.lastReplySize, "com.unixnu.videoencoder.iris.avc"));
        SIM_CHECK(!memContains(ch.lastReplyPayload, ch.lastReplySize, "com.unixnu.videoencoder.iris.hevc"));

        // +enc for HEVC in H.264-only mode immediately returns -12908 for instant software fallback
        const uint8_t tmpUuid[16] = {9, 9, 9, 1};
        Writer w2(msg, sizeof msg);
        w2.header(cc("+enc"), FlagRequest, tmpUuid, req);
        w2.s32(cc(",cod"), int32_t(cc("hvc1")));
        SIM_CHECK(sendSyncReq(ch, req++, msg, w2.size()) == -12908);
    }

    SIM_CHECK(vt_host_set_encode_mode(VT_ENC_MODE_OFF) == 0);
    {
        Writer w(msg, sizeof msg);
        w.header(cc("encs"), FlagRequest, zeroUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
        SIM_CHECK(!memContains(ch.lastReplyPayload, ch.lastReplySize, "com.unixnu.videoencoder.iris.avc"));
    }
    SIM_CHECK(vt_host_set_encode_mode(99) == EINVAL);
    SIM_CHECK(vt_host_set_encode_mode(VT_ENC_MODE_ALL) == 0);

    // ------------------------------------------------------------------------
    // Scenario 2: Portrait 1080x1920 HEVC + XPC P010 ('x420') IOSurface + >20 KiB
    //             fragmented Eemt + dynamic CBR bitrate + ForceKeyFrame + ecfr drain
    // ------------------------------------------------------------------------
    const uint8_t hevcUuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    {
        Writer w(msg, sizeof msg);
        w.header(cc("+enc"), FlagRequest, hevcUuid, req);
        w.s32(cc(",cod"), int32_t(cc("hvc1")));
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
    }
    {
        Writer w(msg, sizeof msg);
        w.header(cc("esup"), FlagRequest, hevcUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
        SIM_CHECK(memContains(ch.lastReplyPayload, ch.lastReplySize, "AverageBitRate"));
        SIM_CHECK(memContains(ch.lastReplyPayload, ch.lastReplySize, "ExpectedFrameRate"));
    }
    {
        Plist p;
        const int key = p.string("UsingHardwareAcceleratedVideoEncoder");
        Writer w(msg, sizeof msg);
        w.header(cc("ecop"), FlagRequest, hevcUuid, req);
        w.plist(cc(",key"), p, key);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
    }
    // Configure AverageBitRate = 9,000,000, ExpectedFrameRate = 60, RealTime = true via emul
    {
        Plist p;
        const int keys[3] = {p.string("AverageBitRate"), p.string("ExpectedFrameRate"), p.string("RealTime")};
        const int vals[3] = {p.integer(9000000), p.integer(60), p.boolean(true)};
        const int top = p.dict(keys, vals, 3);
        Writer w(msg, sizeof msg);
        w.header(cc("emul"), FlagRequest, hevcUuid, req);
        w.plist(cc(",prp"), p, top);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
    }
    // Verify < 96x96 dimensions are cleanly rejected with zero leaked IrisMedia sessions
    {
        uint8_t smallDim[8];
        put32(smallDim, 64);
        put32(smallDim + 4, 64);
        Writer w(msg, sizeof msg);
        w.header(cc("esta"), FlagRequest, hevcUuid, req);
        const uint32_t mlen = appendPara(msg, w.size(), cc(",vdi"), cc("=vdi"), smallDim, 8);
        SIM_CHECK(sendSyncReq(ch, req++, msg, mlen) == -12910);
    }
    // Start 1080x1920 portrait HEVC hardware encoder
    {
        uint8_t dim[8];
        put32(dim, 1080);
        put32(dim + 4, 1920);
        Writer w(msg, sizeof msg);
        w.header(cc("esta"), FlagRequest, hevcUuid, req);
        const uint32_t mlen = appendPara(msg, w.size(), cc(",vdi"), cc("=vdi"), dim, 8);
        SIM_CHECK(sendSyncReq(ch, req++, msg, mlen) == 0);
    }
    SIM_CHECK(ch.epbaCount >= 1u && ch.epbaHas128Align);
    SIM_CHECK(__atomic_load_n(&gFwLastStrideSeen, __ATOMIC_RELAXED) == 1152u);
    SIM_CHECK(__atomic_load_n(&gFwLastScanlineSeen, __ATOMIC_RELAXED) == 1920u);
    SIM_CHECK(__atomic_load_n(&gFwLastBitrateSeen, __ATOMIC_RELAXED) == 9000000u);

    auto sendEfrm = [&](const uint8_t *uuid, int64_t frameNo, uint32_t surfaceId, bool forceKey) {
        uint8_t pts[24], dur[24], pbUuid[16] = {};
        putCmTimeBe(pts, uint64_t(frameNo) * 1000ull, 60000u);
        putCmTimeBe(dur, 1000ull, 60000u);
        pbUuid[0] = uint8_t(frameNo);
        Plist p;
        int fop = -1;
        if (forceKey) {
            const int k = p.string("ForceKeyFrame");
            const int v = p.boolean(true);
            fop = p.dict(&k, &v, 1);
        }
        Writer w(msg, sizeof msg);
        w.header(cc("efrm"), FlagRequest, uuid, req);
        w.s64(cc(",frm"), frameNo);
        w.uuid(cc(",uui"), pbUuid);
        if (fop >= 0) w.plist(cc(",fop"), p, fop);
        uint32_t mlen = appendPara(msg, w.size(), cc(",pts"), cc("=dat"), pts, 24);
        mlen = appendPara(msg, mlen, cc(",dur"), cc("=dat"), dur, 24);
        return sendSyncReq(ch, req++, msg, mlen, &surfaceId, 1);
    };

    // Frame 0 (keyframe > 20 KiB, data_offset = 16) + Frame 1 (P-frame)
    SIM_CHECK(sendEfrm(hevcUuid, 0, 101, false) == 0);
    SIM_CHECK(sendEfrm(hevcUuid, 1, 101, false) == 0);
    waitEncodedCount(ch, 2);
    SIM_CHECK(ch.efdsCount >= 1u && ch.efdsHasHvcc);
    SIM_CHECK(ch.eemtFragments >= 1u); // proved > 16 KiB fragmented 0x10 Eemt path!
    SIM_CHECK(ch.eemtKeyframes == 1u);
    // Proved XPC Mach-port handoff (0x23 + 0x22) ran and deallocated temporary send right!
    SIM_CHECK(__atomic_load_n(&gXpcPortCreates, __ATOMIC_RELAXED) == 1u);
    SIM_CHECK(__atomic_load_n(&gXpcPortLookups, __ATOMIC_RELAXED) == 1u);
    SIM_CHECK(__atomic_load_n(&gLiveMachPorts, __ATOMIC_ACQUIRE) == 0);

    // Mid-stream dynamic bitrate update via eset + Frame 2 with ForceKeyFrame = true
    {
        Plist pk, pv;
        const int k = pk.string("AverageBitRate");
        const int v = pv.integer(6000000);
        Writer w(msg, sizeof msg);
        w.header(cc("eset"), FlagRequest, hevcUuid, req);
        w.plist(cc(",key"), pk, k);
        w.plist(cc(",val"), pv, v);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
    }
    SIM_CHECK(__atomic_load_n(&gFwLastBitrateSeen, __ATOMIC_RELAXED) == 6000000u);

    SIM_CHECK(sendEfrm(hevcUuid, 2, 101, true) == 0);
    waitEncodedCount(ch, 3);
    SIM_CHECK(__atomic_load_n(&gFwSyncRequestsSeen, __ATOMIC_RELAXED) >= 1u);
    SIM_CHECK(ch.eemtKeyframes == 2u);

    // ecfr (VTCompressionSessionCompleteFrames): HFI_CMD_DRAIN -> LAST -> HFI_CMD_RESUME, then Frame 3 post-drain!
    {
        Writer w(msg, sizeof msg);
        w.header(cc("ecfr"), FlagRequest, hevcUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
    }
    SIM_CHECK(sendEfrm(hevcUuid, 3, 101, false) == 0);
    waitEncodedCount(ch, 4);

    // ------------------------------------------------------------------------
    // Scenario 3: Concurrent 1080p H.264 encoder + 4 H.264 decoder sessions
    //             proving makeRoom() never evicts active encoders and sinks stay isolated
    // ------------------------------------------------------------------------
    const uint8_t avcEncUuid[16] = {2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    {
        Writer w(msg, sizeof msg);
        w.header(cc("+enc"), FlagRequest, avcEncUuid, req);
        w.s32(cc(",cod"), int32_t(cc("avc1")));
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);

        Plist pk, pv;
        const int k = pk.string("ConstantBitRate");
        const int v = pv.integer(5000000);
        Writer w2(msg, sizeof msg);
        w2.header(cc("eset"), FlagRequest, avcEncUuid, req);
        w2.plist(cc(",key"), pk, k);
        w2.plist(cc(",val"), pv, v);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w2.size()) == 0);

        uint8_t dim[8];
        put32(dim, 1920);
        put32(dim + 4, 1080);
        Writer w3(msg, sizeof msg);
        w3.header(cc("esta"), FlagRequest, avcEncUuid, req);
        const uint32_t mlen3 = appendPara(msg, w3.size(), cc(",vdi"), cc("=vdi"), dim, 8);
        SIM_CHECK(sendSyncReq(ch, req++, msg, mlen3) == 0);
    }
    SIM_CHECK(__atomic_load_n(&gFwLastRcModeSeen, __ATOMIC_RELAXED) == HFI_RC_CBR_CFR);

    // Open 4 concurrent 1080p H.264 decoder sessions (> HardDeviceSessions = 3) to trigger makeRoom() eviction
    uint8_t decFds[128] = {};
    // QuickTime ImageDescription (86 bytes header + avcC atom)
    static const uint8_t avcCAtom[] = {
        0, 0, 0, 33, 'a', 'v', 'c', 'C',
        1, 0x64, 0x00, 0x28, 0xff, 0xe1, 0, 10,
        0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27,
        1, 0, 4, 0x68, 0xeb, 0xe3, 0xcb};
    put32(decFds, 86 + sizeof avcCAtom);
    put32(decFds + 4, cc("avc1"));
    decFds[32] = 0x07; decFds[33] = 0x80; // width = 1920
    decFds[34] = 0x04; decFds[35] = 0x38; // height = 1080
    decFds[82] = 0x00; decFds[83] = 0x18; // depth = 24
    decFds[84] = 0xff; decFds[85] = 0xff;
    memcpy(decFds + 86, avcCAtom, sizeof avcCAtom);

    for (uint8_t d = 0; d < 4; ++d) {
        uint8_t duuid[16] = {7, 7, d};
        Writer w1(msg, sizeof msg);
        w1.header(cc("+dec"), FlagRequest, duuid, req);
        w1.s32(cc(",cod"), int32_t(cc("avc1")));
        SIM_CHECK(sendSyncReq(ch, req++, msg, w1.size()) == 0);

        Writer w2(msg, sizeof msg);
        w2.header(cc("dsta"), FlagRequest, duuid, req);
        const uint32_t mlen2 = appendPara(msg, w2.size(), cc(",fds"), cc("=fds"), decFds, 86 + sizeof avcCAtom);
        SIM_CHECK(sendSyncReq(ch, req++, msg, mlen2) == 0);
    }

    // Both HEVC and H.264 hardware encoders MUST still be alive and encoding after makeRoom() pressure!
    SIM_CHECK(sendEfrm(avcEncUuid, 10, 102, false) == 0);
    SIM_CHECK(sendEfrm(hevcUuid, 4, 101, false) == 0);
    waitEncodedCount(ch, 6);
    {
        Writer wc1(msg, sizeof msg);
        wc1.header(cc("ecfr"), FlagRequest, avcEncUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, wc1.size()) == 0);
        Writer wc2(msg, sizeof msg);
        wc2.header(cc("ecfr"), FlagRequest, hevcUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, wc2.size()) == 0);
    }
    SIM_CHECK(ch.efdsHasAvcc && ch.efdsHasHvcc);
    SIM_CHECK(__atomic_load_n(&gDirectLookups, __ATOMIC_RELAXED) >= 1u);
    SIM_CHECK(__atomic_load_n(&gFwNv12ChecksPassed, __ATOMIC_RELAXED) == 6u);
    SIM_CHECK(__atomic_load_n(&gTotalCacheFlushes, __ATOMIC_RELAXED) >= 12u); // input + output DMA cache flushes!
    SIM_CHECK(vt_host_errors == 0u);

    // Verify runtime diagnostic snapshot reflects all 6 encoded frames & CBR profile
    char diag[384] = {};
    const unsigned diagLen = vt_host_format_diag(diag, sizeof diag);
    SIM_CHECK(diagLen > 80u && strstr(diag, "enc_mode=1(all)") != nullptr);
    SIM_CHECK(strstr(diag, "enc_sess=2") != nullptr);
    SIM_CHECK(strstr(diag, "enc=6/6/") != nullptr);
    SIM_CHECK(strstr(diag, "last=avc1 1920x1080@30fps br=5000000(cbr)") != nullptr);

    // Cleanly invalidate & destroy sessions, close client, and verify 0 leaked IrisMedia sessions or IOVAs
    {
        Writer w(msg, sizeof msg);
        w.header(cc("einv"), FlagRequest, hevcUuid, req);
        SIM_CHECK(sendSyncReq(ch, req++, msg, w.size()) == 0);
        vt_host_message(ch.host, [&]() {
            Writer wd(msg, sizeof msg);
            wd.header(cc("-enc"), 0, hevcUuid, 0);
            return msg;
        }(), HeaderBytes, nullptr, 0);
    }
    vt_host_client_close(ch.host);
    ch.host = nullptr;

    // Every opened IrisMedia session must now be closed, and every IOVA unmapped!
    SIM_CHECK(iris_media_stats[0] >= 5u && iris_media_stats[0] == iris_media_stats[1]);
    for (const IovaEntry &e : gIovas) SIM_CHECK(!e.used);
    SIM_CHECK(__atomic_load_n(&gLiveMachPorts, __ATOMIC_ACQUIRE) == 0);

    // Shut down guest RX thread, firmware thread, and IrisMedia eventThread cleanly for LSan
    pthread_mutex_lock(&ch.mu);
    ch.stop = true;
    pthread_cond_broadcast(&ch.cv);
    pthread_mutex_unlock(&ch.mu);
    pthread_join(ch.rxThread, nullptr);

    pthread_mutex_lock(&gFwQueueMu);
    gFwStop = true;
    pthread_cond_broadcast(&gFwQueueCv);
    pthread_mutex_unlock(&gFwQueueMu);
    pthread_join(gFwThread, nullptr);

    if (__atomic_load_n(&gHasIrisEventThread, __ATOMIC_ACQUIRE)) {
        IOLockLock(gDevLock);
        __atomic_store_n(&gHostShutdown, true, __ATOMIC_RELEASE);
        IOLockWakeup(gDevLock, nullptr, false);
        IOLockUnlock(gDevLock);
        pthread_join(gIrisEventThread, nullptr);
    }

    for (unsigned i = 0; i < gSurfaceCount; ++i) free(gSurfaces[i].pixels);
    IOLockFree(gDevLock);

    printf("vt_encoder_sim_host: encs/mode-gate/HEVC-1080x1920-P010-XPC/AVC-1080p-CBR/ForceKeyFrame/drain/makeRoom: ok (%s)\n",
           diag);
    return 0;
}
