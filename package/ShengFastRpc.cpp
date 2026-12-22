/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8550 ADSP FastRPC reverse-RPC daemon (sensorspd) for Xiaomi Pad 6S Pro (sheng).
 * Maps Apps SMMU compute-cb@3 (SID 0x1003/0x0080 and 0x1063) as identity bypass before
 * sending any DMA address to ADSP; fails closed if SMMU or <4 GiB DMA setup fails.
 * Also hosts the shared ShengSensorsVfs used by both TFTP-over-QRTR and apps_std. */
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <libkern/c++/OSSharedPtr.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "AppsSmmuLock.h"
#include "ShengAdsp.h"
#include "ShengSensorsVfs.h"
#include "ShengSensorsRegistryData.h"
extern "C" {
#include "SmmuBypass.h"
#include "QcomFastrpcProto.h"
#include "QcomFastrpcListener.h"
uint32_t sheng_qrtr_servloc_answered(void) __attribute__((weak_import));
}

extern "C" {
/* [0] stage (0=idle,1=root,2=wait_sl,4=sns,6=init2,7=open_def,8=reg_def,9=next2,negative=err),
 * [1] last rv, [2] smmu_cb, [3] rx_count, [4] flis_calls, [5] vfs_hits, [6] vfs_misses,
 * [7] vfs_writes, [8] dma_pa_lo, [9] heap_pa_lo, [10] ch_up, [11] def_handle, [12] tx_count,
 * [13] last_sc, [14] last_handle, [15] ro_file_count */
volatile int32_t native_fastrpc_stats[16];
char native_fastrpc_misses[192];
}

namespace {

constexpr uint64_t kSmmuBase = 0x15000000ull;
constexpr size_t   kSmmuSize = 0x00100000u;
constexpr uint16_t kFrpcStreams[] = { 0x1003u, 0x1083u, 0x1063u };
constexpr uint32_t kFrpcRxMax = 256u;
constexpr uint32_t kFrpcRxQueue = 8u;
constexpr size_t   kHeapBytes = FLIS_HEAP_MIN_BYTES; /* 256 KiB */
/* Dedicated <4 GiB low-DRAM window inside the UEFI conventional gap 0xCCF80000..0xD4D00000,
 * right above AudioProbe (0xd0000000, 64 KiB) and ShengDisplayStandby (0xd0010000, 16 KiB),
 * reserved in board.toml owned_memory_outside_reserved = ["0xd0000000:0x70000"]. */
constexpr uint64_t kLowDmaPa  = 0xd0020000ull;
constexpr uint64_t kLowHeapPa = 0xd0030000ull;
constexpr uint32_t kAllocMagic = 0x534e5356u; /* 'SNSV' */

struct AllocHdr {
    uint32_t magic;
    uint32_t total;
    uint64_t pad;
};

struct Region {
    IOMemoryMap *map = nullptr;
    uintptr_t va = 0;
};

struct DmaBuf {
    IOBufferMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    uint8_t *va = nullptr;
    uint64_t pa = 0;
    size_t bytes = 0;
};

struct RxSlot {
    uint32_t len;
    uint8_t data[kFrpcRxMax];
};

struct FastRpcState {
    IOLock *vfsLock = nullptr;
    IOLock *rxLock = nullptr;
    ShengSensorsVfs vfs{};
    ShengAdspChannel *ch = nullptr;

    Region smmu{};
    bool smmuActive = false;
    uint32_t smmuCb = 0;
    DmaBuf dma{};
    DmaBuf heap{};

    volatile uint32_t eventBits = 0;
    volatile uint32_t chUp = 0;
    RxSlot rxQ[kFrpcRxQueue]{};
    uint32_t rxHead = 0;
    uint32_t rxCount = 0;

    uint8_t stage = 0;
    uint8_t txPending = 0;
    uint32_t out0Off = 0;
    uint32_t defHandle = 0;
    QcomFastrpcMsg msg{};
    QcomFastrpcListener flis{};
    bool started = false;
};

FastRpcState gFrpc;
constexpr uint32_t kEvState = 1u;
constexpr uint32_t kEvRx = 2u;

inline uint32_t rd32(uintptr_t base, uint32_t off)
{
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

inline void wr32(uintptr_t base, uint32_t off, uint32_t v)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(base + off) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

void cleanInvPoC(const void *addr, size_t len)
{
    if (!addr || len == 0) return;
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~63ull;
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; p < end; p += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void *vfsAlloc(void *ctx, size_t n)
{
    (void)ctx;
    if (n > 512u * 1024u) return nullptr;
    const size_t total = sizeof(AllocHdr) + n;
    auto *h = static_cast<AllocHdr *>(IOMallocData(total));
    if (!h) return nullptr;
    h->magic = kAllocMagic;
    h->total = static_cast<uint32_t>(total);
    h->pad = 0;
    return h + 1;
}

void vfsFree(void *ctx, void *p)
{
    (void)ctx;
    if (!p) return;
    auto *h = static_cast<AllocHdr *>(p) - 1;
    if (h->magic != kAllocMagic || h->total < sizeof(AllocHdr)) return;
    const size_t total = h->total;
    h->magic = 0;
    IOFreeData(h, total);
}

void ensureVfsInit()
{
    if (gFrpc.vfsLock) return;
    gFrpc.vfsLock = IOLockAlloc();
    sheng_sns_vfs_init(&gFrpc.vfs, kShengSensorRegFiles, kShengSensorRegFileCount,
                       vfsAlloc, vfsFree, nullptr);
    native_fastrpc_stats[15] = static_cast<int32_t>(kShengSensorRegFileCount);
}

void wakeWorker(uint32_t bits)
{
    __atomic_fetch_or(&gFrpc.eventBits, bits, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gFrpc.eventBits)));
}

uint32_t waitWorker(uint32_t timeoutMs)
{
    uint32_t bits = __atomic_exchange_n(&gFrpc.eventBits, 0u, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    uint64_t deadline = 0;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
    assert_wait_deadline(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gFrpc.eventBits)), THREAD_UNINT, deadline);
    bits = __atomic_exchange_n(&gFrpc.eventBits, 0u, __ATOMIC_ACQ_REL);
    if (bits) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return bits;
    }
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gFrpc.eventBits, 0u, __ATOMIC_ACQ_REL);
}

void onState(void *ctx, int up)
{
    (void)ctx;
    __atomic_store_n(&gFrpc.chUp, up ? 1u : 0u, __ATOMIC_RELEASE);
    native_fastrpc_stats[10] = up ? 1 : 0;
    wakeWorker(kEvState);
}

void onRx(void *ctx, const uint8_t *data, uint32_t length)
{
    (void)ctx;
    if (!gFrpc.rxLock || !data || !length || length > kFrpcRxMax) return;
    IOLockLock(gFrpc.rxLock);
    if (gFrpc.rxCount < kFrpcRxQueue) {
        RxSlot &slot = gFrpc.rxQ[(gFrpc.rxHead + gFrpc.rxCount) % kFrpcRxQueue];
        memcpy(slot.data, data, length);
        slot.len = length;
        gFrpc.rxCount++;
    }
    IOLockUnlock(gFrpc.rxLock);
    native_fastrpc_stats[3] = native_fastrpc_stats[3] + 1;
    wakeWorker(kEvRx);
}

int popRx(uint8_t *out, uint32_t cap)
{
    if (!gFrpc.rxLock) return 0;
    int len = 0;
    IOLockLock(gFrpc.rxLock);
    if (gFrpc.rxCount > 0 && gFrpc.rxQ[gFrpc.rxHead].len <= cap) {
        RxSlot &slot = gFrpc.rxQ[gFrpc.rxHead];
        memcpy(out, slot.data, slot.len);
        len = static_cast<int>(slot.len);
        gFrpc.rxHead = (gFrpc.rxHead + 1u) % kFrpcRxQueue;
        gFrpc.rxCount--;
    }
    IOLockUnlock(gFrpc.rxLock);
    return len;
}

uint32_t smmuRd(void *ctx, unsigned off)
{
    return rd32(reinterpret_cast<uintptr_t>(ctx), off);
}

void smmuWr(void *ctx, unsigned off, uint32_t v)
{
    wr32(reinterpret_cast<uintptr_t>(ctx), off, v);
}

bool mapSmmuComputeCb3()
{
    IODeviceMemory *mem = IODeviceMemory::withRange(kSmmuBase, kSmmuSize);
    if (!mem) return false;
    gFrpc.smmu.map = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!gFrpc.smmu.map) return false;
    gFrpc.smmu.va = static_cast<uintptr_t>(gFrpc.smmu.map->getVirtualAddress());
    if (!gFrpc.smmu.va) return false;

    const uint64_t lo = gFrpc.dma.pa < gFrpc.heap.pa ? gFrpc.dma.pa : gFrpc.heap.pa;
    const uint64_t hiDma = gFrpc.dma.pa + gFrpc.dma.bytes;
    const uint64_t hiHeap = gFrpc.heap.pa + gFrpc.heap.bytes;
    const uint64_t hi = hiDma > hiHeap ? hiDma : hiHeap;
    if (hi <= lo || hi > 0x100000000ull) return false;

    AppsSmmuLock guard;
    if (!guard.ready()) return false;

    struct smmu_io io = { reinterpret_cast<void *>(gFrpc.smmu.va), smmuRd, smmuWr };
    uint32_t bank = 0u;
    for (unsigned i = 0; i < sizeof(kFrpcStreams) / sizeof(kFrpcStreams[0]); ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, kFrpcStreams[i], lo, hi - lo);
        const char *err = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kFrpcStreams[i]);
        if (err) {
            native_fastrpc_stats[2] = -static_cast<int32_t>(i + 1u);
            return false;
        }
        bank = plan.bank;
    }
    wr32(gFrpc.smmu.va, 0x070u, 0u); /* TLBIALLNSNH */
    for (unsigned i = 0; i < 100u; ++i) {
        if ((rd32(gFrpc.smmu.va, 0x074u) & 1u) == 0u) break;
        IODelay(100);
    }
    gFrpc.smmuCb = bank;
    gFrpc.smmuActive = true;
    native_fastrpc_stats[2] = static_cast<int32_t>(bank);
    return true;
}

bool mapReservedDma32(DmaBuf &d, uint64_t pa, size_t bytes)
{
    if (!pa || !bytes || (pa & 0xfffu) != 0u || pa > 0x100000000ull || bytes > 0x100000000ull - pa) return false;
    const uint64_t granule = PAGE_SIZE;
    const uint64_t off = pa & (granule - 1u);
    const uint64_t span = (bytes + off + granule - 1u) & ~(granule - 1u);
    IODeviceMemory *mem = IODeviceMemory::withRange(pa - off, span);
    if (!mem) return false;
    /* Write-combined (Normal Non-Cacheable): memset/memcpy require normal memory on ARM64. */
    d.map = mem->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    mem->release();
    if (!d.map) return false;
    d.va = reinterpret_cast<uint8_t *>(d.map->getVirtualAddress() + off);
    d.pa = pa;
    d.bytes = bytes;
    memset(d.va, 0, bytes);
    cleanInvPoC(d.va, bytes);
    return true;
}

bool allocDma32(DmaBuf &d, size_t bytes)
{
    d.desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
        bytes, 0xfffff000ull);
    if (!d.desc) return false;
    if (d.desc->prepare() != kIOReturnSuccess) {
        d.desc->release();
        d.desc = nullptr;
        return false;
    }
    IOByteCount segLen = 0;
    const addr64_t pa = d.desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
    if (!pa || pa + bytes > 0x100000000ull || segLen < bytes || (pa & 0xfffu) != 0u) {
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
        return false;
    }
    d.map = d.desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!d.map) {
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
        return false;
    }
    d.va = reinterpret_cast<uint8_t *>(d.map->getVirtualAddress());
    d.pa = static_cast<uint64_t>(pa);
    d.bytes = bytes;
    memset(d.va, 0, bytes);
    cleanInvPoC(d.va, bytes);
    return true;
}

bool setupDmaBuffers()
{
    uint64_t dmaPa = kLowDmaPa;
    uint64_t heapPa = kLowHeapPa;
    uint64_t overrideBase = 0;
    if (PE_parse_boot_argn("fastrpc-pa", &overrideBase, sizeof(overrideBase))) {
        dmaPa = overrideBase;
        heapPa = overrideBase ? overrideBase + 0x10000ull : 0ull;
    }
    if (dmaPa && heapPa &&
        mapReservedDma32(gFrpc.dma, dmaPa, QCOM_FASTRPC_PAGE_SIZE) &&
        mapReservedDma32(gFrpc.heap, heapPa, kHeapBytes)) {
        return true;
    }
    if (gFrpc.dma.map) { gFrpc.dma.map->release(); gFrpc.dma = {}; }
    if (gFrpc.heap.map) { gFrpc.heap.map->release(); gFrpc.heap = {}; }
    return allocDma32(gFrpc.dma, QCOM_FASTRPC_PAGE_SIZE) && allocDma32(gFrpc.heap, kHeapBytes);
}

int flisReadCb(void *ctx, const char *path, uint8_t **outBuf, uint32_t *outLen)
{
    (void)ctx;
    ensureVfsInit();
    if (!gFrpc.vfsLock) return -1;
    IOLockLock(gFrpc.vfsLock);
    const int rc = sheng_sns_vfs_read(&gFrpc.vfs, path, outBuf, outLen);
    IOLockUnlock(gFrpc.vfsLock);
    if (rc == 0) native_fastrpc_stats[5] = native_fastrpc_stats[5] + 1;
    else native_fastrpc_stats[6] = native_fastrpc_stats[6] + 1;
    return rc;
}

int flisWriteCb(void *ctx, const char *path, uint32_t offset, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    ensureVfsInit();
    if (!gFrpc.vfsLock) return -1;
    IOLockLock(gFrpc.vfsLock);
    const int rc = sheng_sns_vfs_write_at(&gFrpc.vfs, path, offset, buf, len);
    IOLockUnlock(gFrpc.vfsLock);
    if (rc == 0) native_fastrpc_stats[7] = native_fastrpc_stats[7] + 1;
    return rc;
}

void flisFreeCb(void *ctx, uint8_t *buf)
{
    (void)ctx;
    vfsFree(nullptr, buf);
}

int flisStatCb(void *ctx, const char *path, int *outIsDir, uint64_t *outSize)
{
    (void)ctx;
    ensureVfsInit();
    if (!gFrpc.vfsLock) return -1;
    IOLockLock(gFrpc.vfsLock);
    const int rc = sheng_sns_vfs_stat(&gFrpc.vfs, path, outIsDir, outSize);
    IOLockUnlock(gFrpc.vfsLock);
    return rc;
}

uint32_t gMissPos = 0;

void appendMissStr(const char *s, size_t maxLen)
{
    if (!s) return;
    size_t n = 0;
    while (s[n] && n < maxLen) {
        if (gMissPos + 1u >= sizeof(native_fastrpc_misses)) return;
        native_fastrpc_misses[gMissPos++] = s[n++];
    }
    native_fastrpc_misses[gMissPos] = '\0';
}

void flisLogCb(void *ctx, const char *op, const char *s, uint32_t a, uint32_t b)
{
    (void)ctx;
    if (!op) return;
    const bool isMiss =
        (strcmp(op, "STD_OPEN_MISS") == 0) ||
        (strcmp(op, "STD_STAT_MISS") == 0) ||
        (strcmp(op, "STD_OPENDIR_MISS") == 0);
    const bool isUnsup =
        (strcmp(op, "STD_UNSUP") == 0) ||
        (strcmp(op, "STD_EXT_UNSUP") == 0) ||
        (strcmp(op, "RPC_UNSUP") == 0);
    if (!isMiss && !isUnsup) return;
    if (gMissPos > 0u && gMissPos + 2u < sizeof(native_fastrpc_misses)) {
        native_fastrpc_misses[gMissPos++] = ' ';
        native_fastrpc_misses[gMissPos] = '\0';
    }
    const char *tag = isMiss ? (op[4] == 'O' && op[8] == 'D' ? "D:" : (op[4] == 'S' ? "S:" : "F:")) : "U:";
    appendMissStr(tag, 2u);
    if (isMiss && s) {
        const char *base = s;
        for (const char *p = s; *p; ++p) {
            if (*p == '/' || *p == '\\') base = p + 1;
        }
        appendMissStr(base, 44u);
    } else {
        char num[20];
        static const char hex[] = "0123456789abcdef";
        int k = 0;
        for (int i = 28; i >= 0; i -= 4) num[k++] = hex[(a >> i) & 0xfu];
        num[k++] = '/';
        for (int i = 28; i >= 0; i -= 4) num[k++] = hex[(b >> i) & 0xfu];
        num[k] = '\0';
        appendMissStr(num, 17u);
    }
}

int flisListDirCb(void *ctx, const char *path, uint8_t **outNames, uint32_t *outLen)
{
    (void)ctx;
    ensureVfsInit();
    if (!gFrpc.vfsLock) return -1;
    IOLockLock(gFrpc.vfsLock);
    const int rc = sheng_sns_vfs_list_dir(&gFrpc.vfs, path, outNames, outLen);
    IOLockUnlock(gFrpc.vfsLock);
    return rc;
}

void queueStage(uint8_t stage)
{
    int rc = -1;
    if (stage == 1u) {
        rc = qcom_fastrpc_build_attach_pd(gFrpc.dma.va, gFrpc.dma.pa, 1u, 100, QCOM_FASTRPC_PD_ROOT, &gFrpc.msg);
    } else if (stage == 4u) {
        rc = qcom_fastrpc_build_attach_sns(gFrpc.dma.va, gFrpc.dma.pa, 4u, 103, &gFrpc.msg);
    } else if (stage == 6u) {
        rc = qcom_fastrpc_build_invoke0(gFrpc.dma.va, gFrpc.dma.pa, 6u, 103, QCOM_FASTRPC_PD_SENSORS,
                                        3u, 3u /* adsp_listener_init2 */, &gFrpc.msg);
    } else if (stage == 7u) {
        rc = qcom_fastrpc_build_remotectl_open(gFrpc.dma.va, gFrpc.dma.pa, 7u, 103, QCOM_FASTRPC_PD_SENSORS,
                                               "adsp_default_listener", &gFrpc.out0Off, &gFrpc.msg);
    } else if (stage == 8u) {
        rc = qcom_fastrpc_build_invoke0(gFrpc.dma.va, gFrpc.dma.pa, 8u, 103, QCOM_FASTRPC_PD_SENSORS,
                                        gFrpc.defHandle, 0u /* adsp_default_listener_register */, &gFrpc.msg);
    } else if (stage == 9u) {
        rc = qcom_flis_build_next2(&gFrpc.flis, gFrpc.heap.va, gFrpc.heap.pa,
                                   103, QCOM_FASTRPC_PD_SENSORS, 0u, 0, 0u, &gFrpc.msg);
        if (rc == 0) {
            cleanInvPoC(gFrpc.heap.va + FLIS_META_OFF, QCOM_FASTRPC_PAGE_SIZE);
            gFrpc.stage = stage;
            gFrpc.txPending = 1u;
            native_fastrpc_stats[0] = stage;
        }
        return;
    }
    if (rc == 0) {
        cleanInvPoC(gFrpc.dma.va, QCOM_FASTRPC_PAGE_SIZE);
        gFrpc.stage = stage;
        gFrpc.txPending = 1u;
        native_fastrpc_stats[0] = stage;
    }
}

void pumpTx()
{
    if (!gFrpc.txPending || !gFrpc.ch || !__atomic_load_n(&gFrpc.chUp, __ATOMIC_ACQUIRE)) return;
    if (sheng_adsp_send(gFrpc.ch, &gFrpc.msg, static_cast<uint32_t>(sizeof(gFrpc.msg))) == 0) {
        gFrpc.txPending = 0u;
        native_fastrpc_stats[12] = native_fastrpc_stats[12] + 1;
    }
}

void handleRx(const uint8_t *rx, uint32_t len)
{
    uint64_t rctx = 0;
    int32_t rv = -1;
    if (qcom_fastrpc_parse_rsp(rx, len, &rctx, &rv) != 0) return;
    native_fastrpc_stats[1] = rv;

    const uint8_t st = gFrpc.stage;
    if (st == 9u) {
        if (rv != 0) {
            gFrpc.stage = 10u;
            native_fastrpc_stats[0] = -9;
            return;
        }
        cleanInvPoC(gFrpc.heap.va + FLIS_META_OFF, QCOM_FASTRPC_PAGE_SIZE);
        const auto *out0 = reinterpret_cast<const uint32_t *>(gFrpc.heap.va + FLIS_META_OFF + gFrpc.flis.out0_off);
        const uint32_t lctx = out0[0], lhandle = out0[1], lsc = out0[2], lreq = out0[3];
        if (lreq > 0u && lreq <= FLIS_IN_CAP) {
            cleanInvPoC(gFrpc.heap.va + FLIS_IN_OFF, lreq);
        }
        uint32_t prevLen = 0u;
        const int32_t prevRes = qcom_flis_dispatch(&gFrpc.flis, gFrpc.heap.va, lhandle, lsc, lreq, &prevLen);
        native_fastrpc_stats[4] = static_cast<int32_t>(gFrpc.flis.calls);
        native_fastrpc_stats[13] = static_cast<int32_t>(lsc);
        native_fastrpc_stats[14] = static_cast<int32_t>(lhandle);
        if (prevLen > 0u) cleanInvPoC(gFrpc.heap.va + FLIS_PREV_OFF, prevLen);
        if (qcom_flis_build_next2(&gFrpc.flis, gFrpc.heap.va, gFrpc.heap.pa,
                                  103, QCOM_FASTRPC_PD_SENSORS, lctx, prevRes, prevLen, &gFrpc.msg) == 0) {
            cleanInvPoC(gFrpc.heap.va + FLIS_META_OFF, QCOM_FASTRPC_PAGE_SIZE);
            gFrpc.txPending = 1u;
            pumpTx();
        }
        return;
    }

    uint32_t w0 = 0, w1 = 0;
    if (gFrpc.out0Off + 8u <= QCOM_FASTRPC_PAGE_SIZE) {
        cleanInvPoC(gFrpc.dma.va, QCOM_FASTRPC_PAGE_SIZE);
        const auto *out0 = reinterpret_cast<const uint32_t *>(gFrpc.dma.va + gFrpc.out0Off);
        w0 = out0[0];
        w1 = out0[1];
    }

    if (st == 1u) {
        gFrpc.stage = 2u;
        native_fastrpc_stats[0] = 2;
    } else if (st == 4u && rv == 0) {
        queueStage(6u);
    } else if (st == 6u && rv == 0) {
        queueStage(7u);
    } else if (st == 7u && rv == 0 && w1 == 0u) {
        gFrpc.defHandle = w0;
        native_fastrpc_stats[11] = static_cast<int32_t>(w0);
        queueStage(8u);
    } else if (st == 8u && rv == 0) {
        gMissPos = 0;
        native_fastrpc_misses[0] = '\0';
        qcom_flis_init(&gFrpc.flis, flisReadCb, flisFreeCb, flisStatCb, flisListDirCb, flisLogCb, nullptr);
        qcom_flis_set_write_cb(&gFrpc.flis, flisWriteCb);
        queueStage(9u);
    } else {
        gFrpc.stage = 10u;
        native_fastrpc_stats[0] = -static_cast<int32_t>(st);
    }
    pumpTx();
}

void fastrpcThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "sheng-fastrpc");
    /* Allow early boot SMMU users (Wi-Fi, UFS, Touch, BT, Audio, Video) to finish first. */
    IOSleep(4000);

    if (!setupDmaBuffers()) {
        native_fastrpc_stats[0] = -1;
        return;
    }
    native_fastrpc_stats[8] = static_cast<int32_t>(gFrpc.dma.pa & 0xffffffffull);
    native_fastrpc_stats[9] = static_cast<int32_t>(gFrpc.heap.pa & 0xffffffffull);

    if (!mapSmmuComputeCb3()) {
        native_fastrpc_stats[0] = -2;
        return;
    }

    if (!gFrpc.ch) {
        native_fastrpc_stats[0] = -3;
        return;
    }

    for (;;) {
        const uint32_t waitMs = (gFrpc.stage == 2u || gFrpc.txPending) ? 200u : 5000u;
        (void)waitWorker(waitMs);
        const bool up = __atomic_load_n(&gFrpc.chUp, __ATOMIC_ACQUIRE) != 0u;
        if (!up) {
            if (gFrpc.stage != 0u) {
                qcom_flis_shutdown(&gFrpc.flis);
                gFrpc.stage = 0u;
                gFrpc.txPending = 0u;
                native_fastrpc_stats[0] = 0;
            }
            continue;
        }
        if (gFrpc.stage == 0u) {
            queueStage(1u);
        } else if (gFrpc.stage == 2u && !gFrpc.txPending &&
                   &sheng_qrtr_servloc_answered && sheng_qrtr_servloc_answered() >= 7u) {
            queueStage(4u);
        }
        pumpTx();
        uint8_t rx[kFrpcRxMax];
        for (unsigned n = 0; n < 128u; ++n) {
            const int len = popRx(rx, sizeof(rx));
            if (len <= 0) break;
            handleRx(rx, static_cast<uint32_t>(len));
        }
    }
}

} // namespace

extern "C" int sheng_sns_host_read(const char *path, uint8_t **out_buf, uint32_t *out_len)
{
    return flisReadCb(nullptr, path, out_buf, out_len);
}

extern "C" int sheng_sns_host_write(const char *path, const uint8_t *buf, uint32_t len)
{
    return flisWriteCb(nullptr, path, 0u, buf, len);
}

extern "C" void sheng_sns_host_free(uint8_t *buf)
{
    flisFreeCb(nullptr, buf);
}

extern "C" void sheng_fastrpc_start(void)
{
    if (gFrpc.started) return;
    ensureVfsInit();
    gFrpc.rxLock = IOLockAlloc();
    if (!gFrpc.vfsLock || !gFrpc.rxLock) return;
    gFrpc.started = true;
    /* Register before ADSP boots so we never miss its initial GLINK OPEN; fastrpcThread still
     * refuses to transmit any message until <4 GiB DMA and SMMU compute-cb@3 setup succeed. */
    static const ShengAdspClient client = { onState, onRx };
    gFrpc.ch = sheng_adsp_channel("fastrpcglink-apps-dsp", kFrpcRxMax, 4u, 0, &client, nullptr);
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(fastrpcThread, nullptr, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
    }
}
