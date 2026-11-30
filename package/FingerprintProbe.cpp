// SPDX-License-Identifier: BSD-2-Clause-Patent
// Side-mounted FPC1020 fingerprint sensor hardware + QSEE TrustZone channel probe for Xiaomi Pad 6S Pro (sheng, SM8550).
// Enabled explicitly with boot argument fingerprint=1 (off by default).
// Stage 1-4: PM8550B L9B (3.3 V) via RPMh active TCS 2, TLMM GPIO 41 reset pulse, TLMM GPIO 40 IRQ observation.
// QSEE Stage 1-5: Qualcomm QTEE SMCInvoke + SHMBridge + MinkIPC CAppLoader (UID 122) to load stock signed fpcsheng.mbn.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "AppsSmmuLock.h"
extern "C" {
#include "TouchBoard.h"
#include "QcomRpmh.h"
#include "QcomTeeWire.h"
#include "ShengFingerprint.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size) __attribute__((weak_import));
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length) __attribute__((weak_import));
void sheng_fw_close(void *handle) __attribute__((weak_import));
}

// [0] stage, [1] powered, [2] resets, [3] irq_level, [4] irq_edges, [5] rail_found, [6] last_error, [7] boot_ms
extern "C" { volatile int32_t native_fp_stats[8]; }

namespace {

constexpr char kFpcTaFirmware[] = "/private/var/ngpu/firmware/qcom/sm8550/sheng/fpcsheng.mbn";
constexpr int64_t kScmInterrupted = 1;
constexpr int64_t kScmBusy = -12;
constexpr uint32_t kFpQseeInBytes = 2560u * 1024u;  // 2.5 MiB: holds fpcsheng.mbn (~2.2 MiB) + invoke headers
constexpr uint32_t kFpQseeOutBytes = 4096u;

struct Region { OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0; };
bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(base + reg); }
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint64_t nowMs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }

void flushRange(const void *ptr, size_t len) {
    if (!ptr || !len) return;
    uintptr_t addr = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t(63);
    const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + len;
    for (; addr < end; addr += 64) {
        __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

struct ScmRes {
    int64_t x0;
    uint64_t x1;
    uint64_t x2;
    uint64_t x3;
};

ScmRes scmCall(uint32_t fn, uint32_t arginfo, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0) {
    ScmRes res = {-1, 0, 0, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t curFn = fn;
        uint64_t session = 0;
        for (unsigned resumes = 0;;) {
            register uint64_t x0 __asm__("x0") = curFn;
            register uint64_t x1 __asm__("x1") = arginfo;
            register uint64_t x2 __asm__("x2") = a0;
            register uint64_t x3 __asm__("x3") = a1;
            register uint64_t x4 __asm__("x4") = a2;
            register uint64_t x5 __asm__("x5") = a3;
            register uint64_t x6 __asm__("x6") = session;
            register uint64_t x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0"
                             : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            res = {static_cast<int64_t>(x0), x1, x2, x3};
            if (res.x0 != kScmInterrupted || ++resumes > 200000) break;
            curFn = static_cast<uint64_t>(kScmInterrupted);
            session = x6;
        }
        if (res.x0 != kScmBusy) break;
        IOSleep(30);
    }
    return res;
}

struct DmaBuf {
    IOBufferMemoryDescriptor *desc = nullptr;
    void *va = nullptr;
    uint64_t pa = 0;
    uint32_t size = 0;
    uint64_t shmHandle = 0;
    bool hasShm = false;
};

bool allocDma(DmaBuf &buf, uint32_t size) {
    static const uint64_t kMasks[2] = {0xffffffffULL & ~UINT64_C(4095), ~UINT64_C(4095)};
    for (unsigned i = 0; i < 2; ++i) {
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, size, kMasks[i]);
        if (!d) continue;
        if (d->prepare() != kIOReturnSuccess) { d->release(); continue; }
        IOByteCount segLen = 0;
        const addr64_t pa = d->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        void *va = d->getBytesNoCopy();
        if (pa && !(pa & 4095) && segLen >= size && va) {
            memset(va, 0, size);
            flushRange(va, size);
            buf.desc = d; buf.va = va; buf.pa = pa; buf.size = size;
            return true;
        }
        d->complete(); d->release();
    }
    return false;
}

bool registerShm(DmaBuf &buf, int32_t &errOut) {
    const uint32_t arginfo = qcom_scm_args4(4, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_VAL);
    const ScmRes r = scmCall(QCOM_SCM_FN_SHM_CREATE, arginfo,
                             buf.pa | QCOM_SCM_PERM_RW,
                             buf.pa | QCOM_SCM_PERM_RW,
                             static_cast<uint64_t>(buf.size) | (1ULL << QCOM_SHM_BRIDGE_VM_SHIFT),
                             QCOM_SCM_VMID_HLOS);
    if (r.x0 != 0 || r.x1 != 0) {
        errOut = static_cast<int32_t>(r.x0 ? r.x0 : r.x1);
        return false;
    }
    buf.shmHandle = r.x2;
    buf.hasShm = true;
    return true;
}

struct FpHw {
    Region rst, irq, rsc;
    QcomRpmhResource rail;
    QcomRscLayout layout;
    bool railFound;
    ShengFpState state;
    DmaBuf qseeIn, qseeOut;
    bool shmEnabled;
    uint32_t clientEnv;
    uint32_t appLoader;
    uint32_t appController;
};
FpHw gFp;

int qseeInvoke(uint32_t cxt, uint32_t op,
               const qtee_buf_desc *ib, unsigned nib,
               const qtee_buf_desc *ob, unsigned nob, uint32_t *obSizes,
               const uint32_t *io, unsigned nio,
               uint32_t *oo, unsigned noo) {
    const uint32_t used = qtee_pack_invoke(gFp.qseeIn.va, gFp.qseeIn.size, cxt, op, ib, nib, ob, nob, io, nio, noo);
    if (!used) { gFp.state.qsee_err = -1; return -1; }
    const uint32_t inSize = (used + 4095u) & ~4095u;
    memset(gFp.qseeOut.va, 0, gFp.qseeOut.size);
    flushRange(gFp.qseeIn.va, inSize);
    flushRange(gFp.qseeOut.va, gFp.qseeOut.size);

    const uint32_t invArgs = qcom_scm_args4(4, QCOM_SCM_ARG_RW, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_RW, QCOM_SCM_ARG_VAL);
    const uint32_t cbArgs = qcom_scm_args4(2, QCOM_SCM_ARG_RW, QCOM_SCM_ARG_VAL, 0, 0);
    ScmRes r = scmCall(QCOM_SCM_FN_QTEE_INVOKE, invArgs, gFp.qseeIn.pa, inSize, gFp.qseeOut.pa, gFp.qseeOut.size);
    for (unsigned iter = 0; iter < 64; ++iter) {
        flushRange(gFp.qseeOut.va, gFp.qseeOut.size);
        if (r.x0 != 0) { gFp.state.qsee_err = static_cast<int32_t>(r.x0); return -2; }
        if (r.x1 != QTEE_RES_INBOUND_REQ) {
            flushRange(gFp.qseeIn.va, inSize);
            gFp.state.qsee_res = static_cast<uint32_t>(r.x2);
            if (r.x2 != QTEE_MSG_OK) { gFp.state.qsee_err = -3; return -3; }
            return qtee_unpack_invoke(gFp.qseeIn.va, inSize, ob, nob, obSizes, oo, noo) == 0 ? 0 : -4;
        }
        auto *cb = static_cast<qtee_msg_callback *>(gFp.qseeOut.va);
        const uint32_t cbOp = cb->op & QTEE_OP_MASK;
        uint32_t res = QTEE_MSG_ERROR_UNAVAIL;
        if (cbOp == QTEE_OP_RETAIN || cbOp == QTEE_OP_RELEASE) {
            res = QTEE_MSG_OK;
        } else if (cb->cxt == QTEE_OBJ_PRIMORDIAL && cbOp == QTEE_PRIM_OP_YIELD) {
            IOSleep(1); res = QTEE_MSG_OK;
        } else if (cb->cxt == QTEE_OBJ_PRIMORDIAL && cbOp == QTEE_PRIM_OP_SLEEP && qtee_num_ib(cb->counts) >= 1) {
            uint32_t ms = 1;
            const uint32_t off = cb->args[0].b.offset;
            if (off <= gFp.qseeOut.size - 4u && cb->args[0].b.size >= 4u)
                memcpy(&ms, static_cast<const uint8_t *>(gFp.qseeOut.va) + off, 4);
            if (ms > 1000u) ms = 1000u;
            IOSleep(ms); res = QTEE_MSG_OK;
        }
        cb->result = res;
        flushRange(gFp.qseeOut.va, gFp.qseeOut.size);
        r = scmCall(QCOM_SCM_FN_QTEE_CB_RSP, cbArgs, gFp.qseeOut.pa, gFp.qseeOut.size);
    }
    gFp.state.qsee_err = -60;
    return -5;
}

void probeQseeChannel() {
    if (!allocDma(gFp.qseeIn, kFpQseeInBytes) || !allocDma(gFp.qseeOut, kFpQseeOutBytes)) {
        gFp.state.qsee_stage = -1; gFp.state.qsee_err = -12; return;
    }
    const ScmRes en = scmCall(QCOM_SCM_FN_SHM_ENABLE, 0);
    if (en.x0 != 0) { gFp.state.qsee_stage = -1; gFp.state.qsee_err = static_cast<int32_t>(en.x0); return; }
    gFp.shmEnabled = (en.x1 != QCOM_SHM_BRIDGE_NOTSUPP);
    if (gFp.shmEnabled) {
        int32_t shmErr = 0;
        if (!registerShm(gFp.qseeIn, shmErr) || !registerShm(gFp.qseeOut, shmErr)) {
            gFp.state.qsee_stage = -1; gFp.state.qsee_err = shmErr; return;
        }
    }
    gFp.state.qsee_stage = ShengFpQseeShmReady;

    const uint32_t credObj = QTEE_OBJ_NULL;
    uint32_t clientEnv = 0;
    if (qseeInvoke(QTEE_OBJ_ROOT, QTEE_ROOT_OP_REG_WITH_CRED, nullptr, 0, nullptr, 0, nullptr,
                   &credObj, 1, &clientEnv, 1) != 0 || !clientEnv) {
        gFp.state.qsee_stage = -2; return;
    }
    gFp.clientEnv = clientEnv;
    gFp.state.qsee_stage = ShengFpQseeClientEnv;

    const uint32_t loaderUid = QTEE_UID_QSEECOM_LOADER;
    const qtee_buf_desc loaderIb = {&loaderUid, nullptr, sizeof loaderUid};
    uint32_t appLoader = 0;
    if (qseeInvoke(gFp.clientEnv, QTEE_CLIENT_ENV_OP_OPEN, &loaderIb, 1, nullptr, 0, nullptr,
                   nullptr, 0, &appLoader, 1) != 0 || !appLoader) {
        gFp.state.qsee_stage = -3; return;
    }
    gFp.appLoader = appLoader;
    gFp.state.qsee_stage = ShengFpQseeLoaderReady;

    if (!&sheng_fw_open || !&sheng_fw_read || !&sheng_fw_close) {
        gFp.state.qsee_stage = ShengFpQseeFwMissing; return;
    }
    static const char *const kFpcTaPaths[] = {
        "modem:fpcsheng",
        kFpcTaFirmware,
    };
    void *file = nullptr;
    uint64_t fwSize = 0;
    int openRc = -1;
    for (unsigned tries = 0; tries < 8 && !file; ++tries) {
        for (unsigned p = 0; p < 2 && !file; ++p) {
            openRc = sheng_fw_open(kFpcTaPaths[p], &file, &fwSize);
            if (openRc == 0 && file) break;
            file = nullptr;
        }
        if (!file) IOSleep(250);
    }
    if (openRc != 0 || !file || !fwSize || fwSize > kFpQseeInBytes - 4096u) {
        if (file) sheng_fw_close(file);
        gFp.state.qsee_stage = ShengFpQseeFwMissing;
        gFp.state.qsee_err = openRc ? -openRc : -22;
        return;
    }
    uint8_t *fwBuf = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(fwSize)));
    if (!fwBuf) { sheng_fw_close(file); gFp.state.qsee_stage = -4; gFp.state.qsee_err = -12; return; }
    const int readRc = sheng_fw_read(file, 0, fwBuf, static_cast<size_t>(fwSize));
    sheng_fw_close(file);
    if (readRc != 0) {
        IOFreeData(fwBuf, static_cast<size_t>(fwSize));
        gFp.state.qsee_stage = -4; gFp.state.qsee_err = -readRc; return;
    }
    gFp.state.qsee_fw_bytes = static_cast<uint32_t>(fwSize);

    static const char kAppName[9] = "fpcsheng";
    uint8_t distName[256];
    memset(distName, 0, sizeof distName);
    const qtee_buf_desc ib[2] = {
        {fwBuf, nullptr, static_cast<uint32_t>(fwSize)},
        {kAppName, nullptr, sizeof kAppName},
    };
    const qtee_buf_desc ob[1] = {{nullptr, distName, sizeof distName}};
    uint32_t obLen = 0, taObj = 0;
    const int loadRc = qseeInvoke(gFp.appLoader, QTEE_LOADER_OP_LOAD_BUF, ib, 2, ob, 1, &obLen,
                                  nullptr, 0, &taObj, 1);
    IOFreeData(fwBuf, static_cast<size_t>(fwSize));
    if (loadRc != 0 || !taObj) {
        gFp.state.qsee_stage = -5; return;
    }
    gFp.appController = taObj;
    gFp.state.qsee_ta_obj = taObj;
    gFp.state.qsee_err = 0;
    gFp.state.qsee_stage = ShengFpQseeTaLoaded;
}

int hwRailSet(void *ctx, uint32_t mv, uint32_t enable) {
    FpHw *hw = static_cast<FpHw *>(ctx);
    if (!hw->railFound || !hw->rsc.va) return -1;
    AppsSmmuLock tcsOwner; // TCS 2 is shared with audio/USB RPMh active requests
    auto send = [&](uint32_t address, uint32_t value) {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&hw->layout, 2, &address, &value, 1, writes, 16);
        for (unsigned i = 0; i < n; ++i) wr32(hw->rsc.va, 0xd00 + writes[i].offset, writes[i].value);
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&hw->layout, 2, writes, 16);
        for (unsigned i = 0; i < m; ++i) wr32(hw->rsc.va, 0xd00 + writes[i].offset, writes[i].value);
    };
    if (enable) {
        send(hw->rail.address + 8, SHENG_FP_SUPPLY_MODE);
        send(hw->rail.address, mv);
        send(hw->rail.address + 4, 1);
    } else {
        send(hw->rail.address + 4, 0);
    }
    return 0;
}

int hwResetSet(void *ctx, uint32_t high) {
    FpHw *hw = static_cast<FpHw *>(ctx);
    if (!hw->rst.va) return -1;
    wr32(hw->rst.va, 4, high ? (1u << 1) : 0u);
    return 0;
}

int hwIrqRead(void *ctx, uint32_t *level) {
    FpHw *hw = static_cast<FpHw *>(ctx);
    if (!hw->irq.va || !level) return -1;
    *level = rd32(hw->irq.va, 4) & 1u;
    return 0;
}

void hwDelayMs(void *, uint32_t ms) { IOSleep(ms); }

void syncStats() {
    native_fp_stats[0] = gFp.state.stage;
    native_fp_stats[1] = (int32_t)gFp.state.powered;
    native_fp_stats[2] = (int32_t)gFp.state.reset_count;
    native_fp_stats[3] = (int32_t)gFp.state.irq_level;
    native_fp_stats[4] = (int32_t)gFp.state.irq_edges;
    native_fp_stats[5] = gFp.railFound ? 1 : 0;
    native_fp_stats[6] = (int32_t)gFp.state.last_error;
}

bool findRail() {
    constexpr size_t kDbSize = 0x20000;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kDbSize));
    if (!db) return false;
    Region dbw;
    bool ok = false;
    if (mapRegion(0x81c60000ULL, kDbSize, dbw)) {
        for (size_t i = 0; i < kDbSize; i += 4) {
            const uint32_t w = rd32(dbw.va, (uint32_t)i);
            memcpy(db + i, &w, 4);
        }
        ok = qcom_cmd_db_find(db, kDbSize, SHENG_FP_SUPPLY_NAME, &gFp.rail) == 0;
    }
    IOFreeData(db, kDbSize);
    if (!ok || !mapRegion(0x17a20000ULL, 0x10000, gFp.rsc)) return false;
    gFp.layout = qcom_rsc_layout(rd32(gFp.rsc.va, 0));
    gFp.railFound = true;
    return true;
}

void fpThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fingerprint");
    const uint64_t t0 = nowMs();
    if (!findRail()) { gFp.state.stage = -10; syncStats(); return; }
    if (!mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(SHENG_FP_GPIO_RESET), 0x1000, gFp.rst) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(SHENG_FP_GPIO_IRQ), 0x1000, gFp.irq)) {
        gFp.state.stage = -11; syncStats(); return;
    }
    wr32(gFp.rst.va, 4, 0);
    wr32(gFp.rst.va, 0, 1u << 9);
    wr32(gFp.irq.va, 0, 0);
    gFp.state.stage = ShengFpStagePinsReady;

    const ShengFpIo io = {&gFp, hwRailSet, hwResetSet, hwIrqRead, hwDelayMs};
    ShengFpStep steps[8];
    const unsigned n = sheng_fp_power_on_program(steps);
    if (sheng_fp_run(&io, &gFp.state, steps, n) != 0) {
        syncStats();
        IOLog("[fingerprint] bring-up failed stage=%d err=%u\n", gFp.state.stage, gFp.state.last_error);
        return;
    }
    native_fp_stats[7] = (int32_t)(nowMs() - t0);
    syncStats();

    // Bring up the Qualcomm QSEE TrustZone channel (SHMBridge -> clientEnv -> CAppLoader -> fpcsheng.mbn).
    probeQseeChannel();
    char line[256];
    if (sheng_fp_format_status(&gFp.state, line, sizeof line) > 0)
        IOLog("[fingerprint] ready: %s\n", line);

    for (;;) {
        uint32_t lvl = 0;
        if (hwIrqRead(&gFp, &lvl) == 0 && sheng_fp_observe_irq(&gFp.state, lvl, nowMs())) {
            syncStats();
            IOLog("[fingerprint] irq edge=%u\n", gFp.state.irq_edges);
        }
        IOSleep(50);
    }
}

}  // namespace

extern "C" int sheng_fp_status_text(char *out, size_t cap) {
    return sheng_fp_format_status(&gFp.state, out, cap);
}

extern "C" void sheng_fingerprint_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("fingerprint", &enabled, sizeof enabled) || enabled != 1 || native_fp_stats[0]) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(fpThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
