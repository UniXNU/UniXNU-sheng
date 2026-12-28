// SPDX-License-Identifier: BSD-2-Clause-Patent
// Side-mounted FPC1020 fingerprint sensor hardware + QSEE TrustZone channel probe for Xiaomi Pad 6S Pro (sheng, SM8550).
// Enabled explicitly with boot argument fingerprint=1 (off by default).
// Stage 1-4: PM8550B L9B (3.3 V) via RPMh active TCS 2, TLMM GPIO 41 reset pulse, TLMM GPIO 40 IRQ observation.
// QSEE Stage 1-5: Qualcomm QTEE SMCInvoke + SHMBridge + MinkIPC CAppLoader (UID 122) to load stock signed fpcsheng.mbn.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/kern_control.h>
#include <sys/kern_control_private.h>
#include <sys/kpi_mbuf.h>
#include <sys/errno.h>
#include <libkern/OSKextLibPrivate.h>
#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif
#include <string.h>
#include "AppsSmmuLock.h"
extern "C" {
int native_aks_bio_unlocked(void) __attribute__((weak_import));
#include "TouchBoard.h"
#include "QcomRpmh.h"
#include "QcomTeeWire.h"
#include "ShengFingerprint.h"
#include "ShengScm.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size) __attribute__((weak_import));
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length) __attribute__((weak_import));
void sheng_fw_close(void *handle) __attribute__((weak_import));
int native_ufs_query_desc(uint8_t idn, uint8_t index, void *dst, uint32_t max_bytes, uint32_t *actual_bytes) __attribute__((weak_import));
int native_ufs_rpmb_scsi(const uint8_t *cdb, uint32_t cdb_len, int direction, void *buf, uint32_t bytes, uint32_t *scsi_status) __attribute__((weak_import));
int sheng_devauth_rpmb_registered(void) __attribute__((weak_import));
int sheng_devauth_handle_rpmb_request(void) __attribute__((weak_import));
int sheng_devauth_map_rpmb_region(uint32_t memObj, uint64_t *paOut, uint64_t *lenOut, uint32_t *mapObjOut) __attribute__((weak_import));
extern volatile uint32_t native_devauth_stats[20] __attribute__((weak_import));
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
    const bool yielding = sheng_scm_yielding(fn) != 0;
    for (unsigned busy = 0; busy < 20; ++busy) {
        if (yielding) sheng_scm_lock();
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
        if (yielding) sheng_scm_unlock();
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

constexpr uint32_t kFpRpmbMemId = QTEE_OBJ_NS_BIT | 0x201u;
constexpr uint32_t kFpRpmbCboId = QTEE_OBJ_NS_BIT | 0x202u;
constexpr uint32_t kFpRpmbMapId = QTEE_OBJ_NS_BIT | 0x203u;
constexpr uint32_t kDevauthRpmbCboId = QTEE_OBJ_NS_BIT | 0x01u;

struct FpHw {
    Region rst, irq, rsc;
    QcomRpmhResource rail;
    QcomRscLayout layout;
    bool railFound;
    ShengFpState state;
    DmaBuf qseeIn, qseeOut, qseeCmd, rpmbBuf;
    uint8_t *rpmbScratch;
    bool shmEnabled;
    bool rpmbRegistered;
    bool rpmbInited;
    uint32_t rpmbSectors;
    uint32_t rpmbRelWr;
    uint32_t clientEnv;
    uint32_t regCbo;
    uint32_t appLoader;
    uint32_t appController;
    uint32_t kmController;
    IOLock *cmdLock;
    kern_ctl_ref ctlRef;
};
FpHw gFp;

int hwResetSet(void *ctx, uint32_t high);
int hwIrqRead(void *ctx, uint32_t *level);
void syncStats();

int fpRpmbInitDevice() {
    if (gFp.rpmbInited) return 0;
    if (!&native_ufs_query_desc || !&native_ufs_rpmb_scsi) return -1;
    uint8_t dev[0x40], geo[0x48], unit[0x23];
    uint32_t devLen = 0, geoLen = 0, unitLen = 0;
    memset(dev, 0, sizeof dev); memset(geo, 0, sizeof geo); memset(unit, 0, sizeof unit);
    if (native_ufs_query_desc(0x00, 0x00, dev, sizeof dev, &devLen) != 0) return -2;
    if (native_ufs_query_desc(0x07, 0x00, geo, sizeof geo, &geoLen) != 0) return -3;
    if (native_ufs_query_desc(0x02, 0xc4, unit, sizeof unit, &unitLen) != 0) return -4;
    uint32_t sectors = 0, relWr = 0;
    if (qtee_ufs_rpmb_params(dev, devLen, geo, geoLen, unit, unitLen, &sectors, &relWr) != 0) return -5;
    uint8_t tur[6] = {};
    for (unsigned tries = 0; tries < 2; ++tries) {
        uint32_t scsi = 0;
        if (native_ufs_rpmb_scsi(tur, sizeof tur, 0, nullptr, 0, &scsi) == 0 && scsi == 0) break;
    }
    gFp.rpmbSectors = sectors;
    gFp.rpmbRelWr = relWr;
    gFp.rpmbInited = true;
    return 0;
}

int fpHandleRpmbDispatch() {
    if (!gFp.rpmbBuf.va || !gFp.rpmbScratch) return -1;
    flushRange(gFp.rpmbBuf.va, QTEE_RPMB_BUF_ALLOC);
    uint32_t cmd = 0;
    memcpy(&cmd, gFp.rpmbBuf.va, sizeof cmd);
    if (cmd == QTEE_RPMB_CMD_INIT) {
        qtee_rpmb_init_req req;
        memcpy(&req, gFp.rpmbBuf.va, sizeof req);
        int rc = fpRpmbInitDevice();
        if (req.version <= 1u) {
            qtee_rpmb_init_res_v1 res{};
            res.cmd_id = req.cmd_id; res.version = 1u; res.status = rc;
            res.num_sectors = rc == 0 ? gFp.rpmbSectors : 0;
            res.rel_wr_count = rc == 0 ? gFp.rpmbRelWr : 0;
            memcpy(gFp.rpmbBuf.va, &res, sizeof res);
        } else {
            qtee_rpmb_init_res_v2 res{};
            res.cmd_id = req.cmd_id; res.version = 2u; res.status = rc;
            res.num_sectors = rc == 0 ? gFp.rpmbSectors : 0;
            res.rel_wr_count = rc == 0 ? gFp.rpmbRelWr : 0;
            res.dev_type = QTEE_RPMB_DEV_UFS;
            memcpy(gFp.rpmbBuf.va, &res, sizeof res);
        }
    } else if (cmd == QTEE_RPMB_CMD_READ) {
        qtee_rpmb_rw_req req;
        memcpy(&req, gFp.rpmbBuf.va, sizeof req);
        qtee_rpmb_rw_res res{};
        res.cmd_id = req.cmd_id; res.res_buff_offset = sizeof(res); res.version = req.version;
        int rc = fpRpmbInitDevice();
        const uint32_t rel = gFp.rpmbRelWr ? gFp.rpmbRelWr : 1u;
        const uint32_t blkCnt = req.num_sectors;
        const uint32_t numTrans = blkCnt ? ((blkCnt + rel - 1u) / rel) : 0;
        const uint32_t reqNeed = numTrans * QTEE_RPMB_BLK_SIZE;
        const uint32_t rspBytes = blkCnt * QTEE_RPMB_BLK_SIZE;
        if (rc == 0 && (!blkCnt || rspBytes > QTEE_RPMB_MAX_DATA_LEN || reqNeed > QTEE_RPMB_MAX_DATA_LEN ||
                        req.req_buff_offset > QTEE_RPMB_BUF_ALLOC || reqNeed > QTEE_RPMB_BUF_ALLOC - req.req_buff_offset ||
                        sizeof(res) + rspBytes > QTEE_RPMB_BUF_ALLOC)) rc = -10;
        if (rc == 0) {
            memcpy(gFp.rpmbScratch, static_cast<const uint8_t *>(gFp.rpmbBuf.va) + req.req_buff_offset, reqNeed);
            uint8_t *dst = static_cast<uint8_t *>(gFp.rpmbBuf.va) + sizeof(res);
            uint32_t rem = blkCnt;
            for (uint32_t i = 0; i < numTrans; ++i) {
                const uint32_t chunk = rem > rel ? rel : rem;
                const uint32_t inBytes = chunk * QTEE_RPMB_BLK_SIZE;
                uint8_t cdbOut[12], cdbIn[12];
                uint32_t scsi = 0;
                qtee_build_rpmb_cdb(cdbOut, 0xb5u, QTEE_RPMB_BLK_SIZE);
                if (native_ufs_rpmb_scsi(cdbOut, 12, 1, gFp.rpmbScratch + i * QTEE_RPMB_BLK_SIZE, QTEE_RPMB_BLK_SIZE, &scsi) != 0 || scsi != 0) { rc = -11; break; }
                qtee_build_rpmb_cdb(cdbIn, 0xa2u, inBytes);
                if (native_ufs_rpmb_scsi(cdbIn, 12, 2, dst, inBytes, &scsi) != 0 || scsi != 0) { rc = -12; break; }
                dst += inBytes; rem -= chunk;
            }
        }
        res.status = rc; res.res_buff_len = rc == 0 ? rspBytes : 0;
        memcpy(gFp.rpmbBuf.va, &res, sizeof res);
    } else if (cmd == QTEE_RPMB_CMD_WRITE) {
        qtee_rpmb_rw_req req;
        memcpy(&req, gFp.rpmbBuf.va, sizeof req);
        qtee_rpmb_rw_res res{};
        res.cmd_id = req.cmd_id; res.res_buff_offset = sizeof(res); res.version = req.version;
        int rc = fpRpmbInitDevice();
        const uint32_t maxRel = gFp.rpmbRelWr ? gFp.rpmbRelWr : 1u;
        const uint32_t blkCnt = req.num_sectors;
        const uint32_t reqBytes = blkCnt * QTEE_RPMB_BLK_SIZE;
        const uint32_t perTrans = (req.rel_wr_count && req.rel_wr_count <= maxRel) ? req.rel_wr_count : maxRel;
        if (rc == 0 && (!blkCnt || reqBytes > QTEE_RPMB_MAX_DATA_LEN ||
                        req.req_buff_offset > QTEE_RPMB_BUF_ALLOC || reqBytes > QTEE_RPMB_BUF_ALLOC - req.req_buff_offset ||
                        sizeof(res) + QTEE_RPMB_BLK_SIZE > QTEE_RPMB_BUF_ALLOC)) rc = -20;
        if (rc == 0) {
            memcpy(gFp.rpmbScratch, static_cast<const uint8_t *>(gFp.rpmbBuf.va) + req.req_buff_offset, reqBytes);
            uint8_t *dst = static_cast<uint8_t *>(gFp.rpmbBuf.va) + sizeof(res);
            uint8_t resReqFrame[QTEE_RPMB_BLK_SIZE] = {};
            resReqFrame[510] = 0x00u; resReqFrame[511] = 0x05u;
            uint32_t done = 0;
            while (done < blkCnt) {
                const uint32_t chunk = (blkCnt - done) > perTrans ? perTrans : (blkCnt - done);
                const uint32_t outBytes = chunk * QTEE_RPMB_BLK_SIZE;
                uint8_t cdbOut[12], cdbResOut[12], cdbIn[12];
                uint32_t scsi = 0;
                qtee_build_rpmb_cdb(cdbOut, 0xb5u, outBytes);
                if (native_ufs_rpmb_scsi(cdbOut, 12, 1, gFp.rpmbScratch + done * QTEE_RPMB_BLK_SIZE, outBytes, &scsi) != 0 || scsi != 0) { rc = -21; break; }
                qtee_build_rpmb_cdb(cdbResOut, 0xb5u, QTEE_RPMB_BLK_SIZE);
                if (native_ufs_rpmb_scsi(cdbResOut, 12, 1, resReqFrame, QTEE_RPMB_BLK_SIZE, &scsi) != 0 || scsi != 0) { rc = -22; break; }
                qtee_build_rpmb_cdb(cdbIn, 0xa2u, QTEE_RPMB_BLK_SIZE);
                if (native_ufs_rpmb_scsi(cdbIn, 12, 2, dst, QTEE_RPMB_BLK_SIZE, &scsi) != 0 || scsi != 0) { rc = -23; break; }
                done += chunk;
            }
        }
        res.status = rc; res.res_buff_len = rc == 0 ? QTEE_RPMB_BLK_SIZE : 0;
        memcpy(gFp.rpmbBuf.va, &res, sizeof res);
    } else if (cmd == QTEE_RPMB_CMD_PARTITION) {
        qtee_rpmb_part_req req;
        memcpy(&req, gFp.rpmbBuf.va, sizeof req);
        qtee_rpmb_part_res res{};
        res.cmd_id = req.cmd_id; res.status = -1; res.rsp_buff_offset = sizeof(res);
        memcpy(gFp.rpmbBuf.va, &res, sizeof res);
    } else {
        flushRange(gFp.rpmbBuf.va, QTEE_RPMB_BUF_ALLOC);
        return -1;
    }
    flushRange(gFp.rpmbBuf.va, QTEE_RPMB_BUF_ALLOC);
    return 0;
}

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
    for (unsigned iter = 0; iter < 512; ++iter) {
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
        const uint32_t counts = cb->counts;
        const unsigned cNib = qtee_num_ib(counts), cNob = qtee_num_ob(counts);
        const unsigned cNio = qtee_num_io(counts), cNoo = qtee_num_oo(counts);
        uint32_t cbEnd = qtee_align8(static_cast<uint32_t>(sizeof(qtee_msg_callback) + (cNib + cNob + cNio + cNoo) * sizeof(qtee_msg_arg)));
        for (unsigned i = 0; i < cNib + cNob; ++i) {
            const uint32_t off = cb->args[i].b.offset, sz = cb->args[i].b.size;
            if (off <= gFp.qseeOut.size && sz <= gFp.qseeOut.size - off) {
                const uint32_t end = qtee_align8(off + sz);
                if (end > cbEnd) cbEnd = end;
            }
        }
        uint32_t res = QTEE_MSG_ERROR_UNAVAIL;
        if (cbOp == QTEE_OP_RETAIN || cbOp == QTEE_OP_RELEASE) {
            res = QTEE_MSG_OK;
        } else if (cb->cxt == QTEE_OBJ_PRIMORDIAL && cbOp == QTEE_PRIM_OP_MAP_REGION) {
            if (cNob >= 1 && cNio >= 1 && cNoo >= 1) {
                const uint32_t off = cb->args[cNib].b.offset, sz = cb->args[cNib].b.size;
                const uint32_t memObj = cb->args[cNib + cNob].o;
                if (memObj == kFpRpmbMemId && gFp.rpmbBuf.pa && off <= gFp.qseeOut.size &&
                    sizeof(qtee_mapping_info) <= sz && sz <= gFp.qseeOut.size - off) {
                    qtee_mapping_info info{gFp.rpmbBuf.pa, QTEE_RPMB_BUF_ALLOC, QCOM_SCM_PERM_RW};
                    memcpy(static_cast<uint8_t *>(gFp.qseeOut.va) + off, &info, sizeof info);
                    cb->args[cNib].b.size = sizeof(info);
                    cb->args[cNib + cNob + cNio].o = kFpRpmbMapId;
                    res = QTEE_MSG_OK;
                } else if (&sheng_devauth_map_rpmb_region && off <= gFp.qseeOut.size &&
                           sizeof(qtee_mapping_info) <= sz && sz <= gFp.qseeOut.size - off) {
                    uint64_t pa = 0, len = 0;
                    uint32_t mapId = 0;
                    if (sheng_devauth_map_rpmb_region(memObj, &pa, &len, &mapId) == 0) {
                        qtee_mapping_info info{pa, len, QCOM_SCM_PERM_RW};
                        memcpy(static_cast<uint8_t *>(gFp.qseeOut.va) + off, &info, sizeof info);
                        cb->args[cNib].b.size = sizeof(info);
                        cb->args[cNib + cNob + cNio].o = mapId;
                        res = QTEE_MSG_OK;
                    }
                }
            }
        } else if (cb->cxt == QTEE_OBJ_PRIMORDIAL && cbOp == QTEE_PRIM_OP_YIELD) {
            IOSleep(1); res = QTEE_MSG_OK;
        } else if (cb->cxt == QTEE_OBJ_PRIMORDIAL && cbOp == QTEE_PRIM_OP_SLEEP && cNib >= 1) {
            uint32_t ms = 1;
            const uint32_t off = cb->args[0].b.offset;
            if (off <= gFp.qseeOut.size - 4u && cb->args[0].b.size >= 4u)
                memcpy(&ms, static_cast<const uint8_t *>(gFp.qseeOut.va) + off, 4);
            if (ms > 1000u) ms = 1000u;
            IOSleep(ms); res = QTEE_MSG_OK;
        } else if (cb->cxt == kFpRpmbCboId || cb->cxt == kDevauthRpmbCboId) {
            if (cbOp == QTEE_CBO_OP_REQUEST) {
                const int drc = (cb->cxt == kDevauthRpmbCboId)
                    ? ((&sheng_devauth_handle_rpmb_request) ? sheng_devauth_handle_rpmb_request() : -1)
                    : fpHandleRpmbDispatch();
                for (unsigned i = 0; i < cNob; ++i) {
                    const uint32_t off = cb->args[cNib + i].b.offset, sz = cb->args[cNib + i].b.size;
                    if (off <= gFp.qseeOut.size && sz <= gFp.qseeOut.size - off && sz)
                        memset(static_cast<uint8_t *>(gFp.qseeOut.va) + off, 0, sz);
                    cb->args[cNib + i].b.size = (sz == 4u) ? 4u : 0u;
                }
                for (unsigned i = 0; i < cNoo; ++i) cb->args[cNib + cNob + cNio + i].o = QTEE_OBJ_NULL;
                res = (drc == 0) ? QTEE_MSG_OK : QTEE_MSG_ERROR;
            } else if (cbOp == QTEE_CBO_OP_WAIT) {
                res = QTEE_MSG_OK;
            }
        }
        cb->result = res;
        if (cbEnd < gFp.qseeOut.size)
            memset(static_cast<uint8_t *>(gFp.qseeOut.va) + cbEnd, 0, gFp.qseeOut.size - cbEnd);
        flushRange(gFp.qseeOut.va, gFp.qseeOut.size);
        r = scmCall(QCOM_SCM_FN_QTEE_CB_RSP, cbArgs, gFp.qseeOut.pa, gFp.qseeOut.size);
    }
    gFp.state.qsee_err = -60;
    return -5;
}

int sendTaCmdLocked(uint32_t cmdBytes, int32_t &taStatusOut) {
    if (!gFp.appController || !gFp.qseeCmd.va || cmdBytes < SHENG_FP_CTL_MIN_CMD_BYTES || cmdBytes > gFp.qseeCmd.size)
        return -22;
    flushRange(gFp.qseeCmd.va, cmdBytes);
    uint8_t req[SHENG_FP_QSEE_REQ_BYTES], rspIn[SHENG_FP_QSEE_RSP_BYTES];
    uint8_t reqOut[SHENG_FP_QSEE_REQ_BYTES], rspOut[SHENG_FP_QSEE_RSP_BYTES];
    sheng_fp_pack_qsee_req(req, cmdBytes, gFp.qseeCmd.pa);
    memset(rspIn, 0, sizeof rspIn);
    memset(reqOut, 0, sizeof reqOut);
    memset(rspOut, 0, sizeof rspOut);
    const uint32_t is64 = 1u;
    const uint8_t empty = 0;
    const qtee_buf_desc cib[4] = {
        {req, nullptr, sizeof req},
        {rspIn, nullptr, sizeof rspIn},
        {&empty, nullptr, 0},
        {&is64, nullptr, sizeof is64},
    };
    const qtee_buf_desc cob[2] = {
        {nullptr, reqOut, sizeof reqOut},
        {nullptr, rspOut, sizeof rspOut},
    };
    const uint32_t cio[4] = {QTEE_OBJ_NULL, QTEE_OBJ_NULL, QTEE_OBJ_NULL, QTEE_OBJ_NULL};
    uint32_t cobSizes[2] = {0, 0};
    const int rc = qseeInvoke(gFp.appController, QTEE_COMPAT_OP_SEND_REQ, cib, 4, cob, 2, cobSizes,
                              cio, 4, nullptr, 0);
    flushRange(gFp.qseeCmd.va, cmdBytes);
    if (rc != 0 || cobSizes[1] < SHENG_FP_QSEE_RSP_BYTES) return rc ? rc : -6;
    taStatusOut = static_cast<int32_t>(sheng_fp_get_le32(rspOut));
    return 0;
}

void probeQseeChannel() {
    if (!allocDma(gFp.qseeIn, kFpQseeInBytes) || !allocDma(gFp.qseeOut, kFpQseeOutBytes)) {
        gFp.state.qsee_stage = -1; gFp.state.qsee_err = -12; return;
    }
    const ScmRes en = scmCall(QCOM_SCM_FN_SHM_ENABLE, 0);
    if (en.x0 != 0) {
        if (&native_devauth_stats && native_devauth_stats[11] == 1u) {
            gFp.shmEnabled = true;
        } else {
            gFp.state.qsee_stage = -1; gFp.state.qsee_err = static_cast<int32_t>(en.x0); return;
        }
    } else {
        gFp.shmEnabled = (en.x1 != QCOM_SHM_BRIDGE_NOTSUPP);
    }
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
    for (unsigned tries = 0; tries < 40 && !file; ++tries) {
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
    gFp.state.ta_ver_rc = -1;
    gFp.state.ta_sensor_rc = -1;
    gFp.state.qsee_stage = ShengFpQseeTaLoaded;

    // Allocate SHM-registered command buffer (prefer 256 KiB for encrypted db_blob, with graceful fallback).
    static const uint32_t kCmdSizes[3] = {SHENG_FP_CTL_MAX_CMD_BYTES, 65536u, SHENG_FP_QSEE_CMD_BUF_BYTES};
    bool cmdAllocOk = false;
    for (unsigned i = 0; i < 3 && !cmdAllocOk; ++i) cmdAllocOk = allocDma(gFp.qseeCmd, kCmdSizes[i]);
    if (!cmdAllocOk) return;
    if (gFp.shmEnabled) {
        int32_t shmErr = 0;
        if (!registerShm(gFp.qseeCmd, shmErr)) { gFp.state.qsee_err = shmErr; return; }
    }

    if (gFp.cmdLock) IOLockLock(gFp.cmdLock);
    const uint32_t verLen = sheng_fp_pack_ta_common_ver(static_cast<uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size);
    int32_t verStatus = -1;
    if (verLen && sendTaCmdLocked(verLen, verStatus) == 0) {
        gFp.state.ta_ver_rc = verStatus;
        if (verStatus == 0) {
            sheng_fp_parse_ta_common_ver(static_cast<const uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size,
                                         gFp.state.ta_ver, sizeof gFp.state.ta_ver);
            gFp.state.qsee_stage = ShengFpQseeCmdReady;
        }
    }

    const uint32_t senLen = sheng_fp_pack_ta_sensor_init(static_cast<uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size);
    int32_t senStatus = -1;
    if (senLen && sendTaCmdLocked(senLen, senStatus) == 0) {
        gFp.state.ta_sensor_rc = senStatus;
        if (senStatus == 0) gFp.state.qsee_stage = ShengFpQseeSensorInit;
    }
    if (gFp.cmdLock) IOLockUnlock(gFp.cmdLock);
}

struct FpCtlClient {
    uint32_t taSel;
};

void fpEnsureRpmbListenerLocked() {
    if (gFp.rpmbRegistered || !gFp.clientEnv) return;
    if (&sheng_devauth_rpmb_registered && sheng_devauth_rpmb_registered()) {
        gFp.rpmbRegistered = true;
        IOLog("[fingerprint] reusing ShengDevauthProbe UFS RPMB listener (0x2000)\n");
        return;
    }
    if (fpRpmbInitDevice() != 0) {
        IOLog("[fingerprint] UFS RPMB init failed\n");
        return;
    }
    if (!gFp.rpmbScratch) {
        gFp.rpmbScratch = static_cast<uint8_t *>(IOMallocData(QTEE_RPMB_MAX_DATA_LEN));
        if (!gFp.rpmbScratch) return;
    }
    if (!gFp.rpmbBuf.va && !allocDma(gFp.rpmbBuf, QTEE_RPMB_BUF_ALLOC)) return;
    if (gFp.shmEnabled && !gFp.rpmbBuf.hasShm) {
        int32_t shmErr = 0;
        if (!registerShm(gFp.rpmbBuf, shmErr)) return;
    }
    if (!gFp.regCbo) {
        const uint32_t uid = QTEE_UID_REG_LISTENER_CBO;
        const qtee_buf_desc ib = {&uid, nullptr, sizeof uid};
        uint32_t outObj = 0;
        if (qseeInvoke(gFp.clientEnv, QTEE_CLIENT_ENV_OP_OPEN, &ib, 1, nullptr, 0, nullptr,
                       nullptr, 0, &outObj, 1) != 0 || !outObj) {
            IOLog("[fingerprint] open CRegisterListenerCBO failed\n");
            return;
        }
        gFp.regCbo = outObj;
    }
    const uint32_t svc = QTEE_RPMB_SERVICE_ID;
    const qtee_buf_desc ib = {&svc, nullptr, sizeof svc};
    const uint32_t io[2] = {kFpRpmbCboId, kFpRpmbMemId};
    if (qseeInvoke(gFp.regCbo, QTEE_REG_CBO_OP_REGISTER, &ib, 1, nullptr, 0, nullptr,
                   io, 2, nullptr, 0) == 0) {
        gFp.rpmbRegistered = true;
        IOLog("[fingerprint] UFS RPMB listener (0x2000) registered sectors=%u relWr=%u\n",
              gFp.rpmbSectors, gFp.rpmbRelWr);
    } else {
        IOLog("[fingerprint] UFS RPMB listener (0x2000) register rc qres=0x%x\n", gFp.state.qsee_res);
    }
}

errno_t loadKmTa() {
    if (!gFp.cmdLock || !gFp.appLoader || !&sheng_fw_open || !&sheng_fw_read || !&sheng_fw_close)
        return ENXIO;
    IOLockLock(gFp.cmdLock);
    const bool already = (gFp.kmController != 0);
    IOLockUnlock(gFp.cmdLock);
    if (already) return 0;

    void *file = nullptr;
    uint64_t fwSize = 0;
    const int openRc = sheng_fw_open("/private/var/ngpu/firmware/qcom/sm8550/sheng/keymint.mbn", &file, &fwSize);
    if (openRc != 0 || !file || !fwSize || fwSize > kFpQseeInBytes - 4096u) {
        if (file) sheng_fw_close(file);
        return openRc ? openRc : EINVAL;
    }
    uint8_t *fwBuf = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(fwSize)));
    if (!fwBuf) {
        sheng_fw_close(file);
        return ENOMEM;
    }
    const int readRc = sheng_fw_read(file, 0, fwBuf, static_cast<size_t>(fwSize));
    sheng_fw_close(file);
    if (readRc != 0) {
        IOFreeData(fwBuf, static_cast<size_t>(fwSize));
        return readRc;
    }

    static const char kKmName[12] = "keymaster64";
    uint8_t distName[256];
    memset(distName, 0, sizeof distName);
    const qtee_buf_desc ib[2] = {
        {fwBuf, nullptr, static_cast<uint32_t>(fwSize)},
        {kKmName, nullptr, sizeof kKmName},
    };
    const qtee_buf_desc ob[1] = {{nullptr, distName, sizeof distName}};
    uint32_t obLen = 0, kmObj = 0;

    IOLockLock(gFp.cmdLock);
    fpEnsureRpmbListenerLocked();
    int loadRc = 0;
    if (!gFp.kmController) {
        loadRc = qseeInvoke(gFp.appLoader, QTEE_LOADER_OP_LOAD_BUF, ib, 2, ob, 1, &obLen,
                            nullptr, 0, &kmObj, 1);
        if (loadRc == 0 && kmObj) {
            gFp.kmController = kmObj;
            IOLog("[fingerprint] keymaster64 TA loaded obj=0x%x fw=%u rpmb=%u\n",
                  kmObj, static_cast<uint32_t>(fwSize), gFp.rpmbRegistered ? 1u : 0u);
        } else {
            IOLog("[fingerprint] keymaster64 TA load failed rc=%d qerr=%d qres=0x%x\n",
                  loadRc, gFp.state.qsee_err, gFp.state.qsee_res);
        }
    }
    IOLockUnlock(gFp.cmdLock);
    IOFreeData(fwBuf, static_cast<size_t>(fwSize));
    return (loadRc == 0 && (kmObj || gFp.kmController)) ? 0 : EIO;
}

int sendKmCmdLocked(const uint8_t *req, uint32_t reqBytes, uint8_t *rsp, uint32_t rspCap, uint32_t &rspOutBytes) {
    if (!gFp.kmController || !req || !rsp || reqBytes < SHENG_FP_CTL_MIN_CMD_BYTES ||
        reqBytes > SHENG_FP_KM_MAX_CMD_BYTES || rspCap > SHENG_FP_KM_MAX_CMD_BYTES)
        return -22;
    uint8_t *reqOut = static_cast<uint8_t *>(IOMallocData(reqBytes));
    uint8_t *rspIn = static_cast<uint8_t *>(IOMallocData(rspCap));
    if (!reqOut || !rspIn) {
        if (reqOut) IOFreeData(reqOut, reqBytes);
        if (rspIn) IOFreeData(rspIn, rspCap);
        return -12;
    }
    memset(reqOut, 0, reqBytes);
    memset(rspIn, 0, rspCap);
    memset(rsp, 0, rspCap);
    const uint32_t is64 = 1u;
    const uint8_t empty = 0;
    const qtee_buf_desc cib[4] = {
        {req, nullptr, reqBytes},
        {rspIn, nullptr, rspCap},
        {&empty, nullptr, 0},
        {&is64, nullptr, sizeof is64},
    };
    const qtee_buf_desc cob[2] = {
        {nullptr, reqOut, reqBytes},
        {nullptr, rsp, rspCap},
    };
    const uint32_t cio[4] = {QTEE_OBJ_NULL, QTEE_OBJ_NULL, QTEE_OBJ_NULL, QTEE_OBJ_NULL};
    uint32_t cobSizes[2] = {0, 0};
    const int rc = qseeInvoke(gFp.kmController, QTEE_COMPAT_OP_SEND_REQ, cib, 4, cob, 2, cobSizes,
                              cio, 4, nullptr, 0);
    IOFreeData(reqOut, reqBytes);
    IOFreeData(rspIn, rspCap);
    if (rc != 0) return rc;
    rspOutBytes = cobSizes[1] <= rspCap ? cobSizes[1] : rspCap;
    return 0;
}

errno_t fpCtlConnect(kern_ctl_ref, sockaddr_ctl *, void **unitinfo) {
    auto *c = static_cast<FpCtlClient *>(IOMallocData(sizeof(FpCtlClient)));
    if (!c) return ENOMEM;
    c->taSel = SHENG_FP_TA_SEL_FPC;
    *unitinfo = c;
    return 0;
}

errno_t fpCtlDisconnect(kern_ctl_ref, uint32_t, void *unitinfo) {
    if (unitinfo) IOFreeData(unitinfo, sizeof(FpCtlClient));
    return 0;
}

errno_t fpCtlGetOpt(kern_ctl_ref, uint32_t, void *, int opt, void *data, size_t *len) {
    if (opt != SHENG_FP_CTL_GET_STATUS) return ENOPROTOOPT;
    if (!len) return EINVAL;
    if (!data || *len < sizeof(ShengFpCtlStatus)) {
        *len = sizeof(ShengFpCtlStatus);
        return EMSGSIZE;
    }
    ShengFpCtlStatus status{};
    if (gFp.cmdLock) IOLockLock(gFp.cmdLock);
    uint32_t lvl = 0;
    if (hwIrqRead(&gFp, &lvl) == 0) sheng_fp_observe_irq(&gFp.state, lvl, nowMs());
    sheng_fp_fill_ctl_status(&gFp.state, gFp.qseeCmd.size, &status);
    status.reserved = gFp.kmController;
    if (gFp.cmdLock) IOLockUnlock(gFp.cmdLock);
    memcpy(data, &status, sizeof status);
    *len = sizeof status;
    return 0;
}

struct ShengFpAcmApi {
    uintptr_t contextCreateWithExternalForm;
    uintptr_t contextDelete;
    uintptr_t contextAddCredentialWithScope;
    uintptr_t credentialCreate;
    uintptr_t credentialDelete;
    uintptr_t credentialSetProperty;
    uintptr_t processRawCommand;
    uintptr_t envSetVariable;
};

static ShengFpAcmApi gAcmApi;

// 26C5035r com.apple.driver.AppleCredentialManager __TEXT_EXEC offsets.
static constexpr uint64_t kAcmContextCreateWithExternalFormOff = 0x7b340;
static constexpr uint64_t kAcmContextDeleteOff = 0x7b420;
static constexpr uint64_t kAcmCredentialCreateOff = 0x7bc68;
static constexpr uint64_t kAcmCredentialDeleteOff = 0x7bd20;
static constexpr uint64_t kAcmCredentialSetPropertyOff = 0x74680;
static constexpr uint64_t kAcmLibCallAddCredentialWithScopeOff = 0x73110;
static constexpr uint64_t kAcmProcessRawCommandOff = 0xd280;
static constexpr uint64_t kAcmEnvSetVariableOff = 0x374f0;

static uint64_t sheng_fp_call4(uintptr_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uintptr_t x16 __asm__("x16") = fn;
    __asm__ volatile("blr x16"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     : "r"(x16)
                     : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                       "x13", "x14", "x15", "x17", "x30", "memory", "cc");
    return x0;
}

static uint64_t sheng_fp_call5(uintptr_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uintptr_t x16 __asm__("x16") = fn;
    __asm__ volatile("blr x16"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4)
                     : "r"(x16)
                     : "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                       "x13", "x14", "x15", "x17", "x30", "memory", "cc");
    return x0;
}

typedef int (*ShengFpAcmTransport)(void *transportCtx, uint8_t opcode, void *reserved,
                                   const void *inData, size_t inLen, void *outData, size_t *ioOutLen);

static int sheng_fp_acm_transport(void *transportCtx, uint8_t opcode, void *reserved,
                                  const void *inData, size_t inLen, void *outData, size_t *ioOutLen) {
    (void)transportCtx;
    (void)reserved;
    if (inLen > 4096u) return -3;
    const size_t total = 8u + inLen;
    uint8_t *cmd = static_cast<uint8_t *>(IOMalloc(total));
    if (!cmd) return -5;
    const uint32_t magic = 0x53435244u;
    memcpy(cmd, &magic, 4u);
    cmd[4] = opcode;
    cmd[5] = 0u;
    cmd[6] = 0u;
    cmd[7] = 0x02u;
    if (inData && inLen > 0u) memcpy(cmd + 8u, inData, inLen);
    uint32_t outLen32 = ioOutLen ? static_cast<uint32_t>(*ioOutLen) : 0u;
    int rc = static_cast<int>(sheng_fp_call5(gAcmApi.processRawCommand,
                                             reinterpret_cast<uintptr_t>(cmd), total,
                                             reinterpret_cast<uintptr_t>(outData),
                                             reinterpret_cast<uintptr_t>(&outLen32),
                                             0xFFFFFFFFFFFFFFFFull));
    if (ioOutLen) *ioOutLen = outLen32;
    IOFree(cmd, total);
    return rc;
}

static uint64_t sheng_fp_acm_transport_bits(void) {
#if __has_feature(ptrauth_calls)
    // LibCall_ACMContexAddCredentialWithScope authenticates the callback with
    // blraa x21, x17 where x17 = 0xc82. C function pointers are signed with a
    // type-derived discriminator, so strip and re-sign with ACM's modifier.
    void *transport = ptrauth_strip(reinterpret_cast<void *>(&sheng_fp_acm_transport),
                                    ptrauth_key_function_pointer);
    transport = ptrauth_sign_unauthenticated(transport, ptrauth_key_function_pointer, 0xc82);
    uint64_t bits;
    memcpy(&bits, &transport, sizeof(bits));
    return bits;
#else
    ShengFpAcmTransport transport = &sheng_fp_acm_transport;
    uint64_t bits;
    memcpy(&bits, &transport, sizeof(bits));
    return bits;
#endif
}

static bool sheng_fp_resolve_acm_api(void) {
    if (gAcmApi.contextCreateWithExternalForm) return true;
    OSKextLoadedKextSummaryHeader *summaries = gLoadedKextSummaries;
    if (!summaries) {
        IOLog("[fingerprint] ACM kext summaries unavailable\n");
        return false;
    }
    uintptr_t textExec = 0;
    size_t textExecSize = 0;
    for (uint32_t i = 0; i < summaries->numSummaries; i++) {
        OSKextLoadedKextSummary *summary = &summaries->summaries[i];
        if (strncmp(summary->name, "com.apple.driver.AppleCredentialManager", sizeof(summary->name)) == 0) {
            textExec = (uintptr_t)summary->text_exec_address;
            textExecSize = (size_t)summary->text_exec_size;
            break;
        }
    }
    if (!textExec) {
        IOLog("[fingerprint] AppleCredentialManager kext not found\n");
        return false;
    }
    struct Entry { uintptr_t *slot; uint64_t offset; };
    ShengFpAcmApi api{};
    const Entry entries[] = {
        {&api.contextCreateWithExternalForm, kAcmContextCreateWithExternalFormOff},
        {&api.contextDelete, kAcmContextDeleteOff},
        {&api.contextAddCredentialWithScope, kAcmLibCallAddCredentialWithScopeOff},
        {&api.credentialCreate, kAcmCredentialCreateOff},
        {&api.credentialDelete, kAcmCredentialDeleteOff},
        {&api.credentialSetProperty, kAcmCredentialSetPropertyOff},
        {&api.processRawCommand, kAcmProcessRawCommandOff},
        {&api.envSetVariable, kAcmEnvSetVariableOff},
    };
    for (const Entry &entry : entries) {
        if (entry.offset >= textExecSize) {
            IOLog("[fingerprint] ACM symbol offset 0x%llx outside kext\n", entry.offset);
            return false;
        }
        uintptr_t addr = textExec + (uintptr_t)entry.offset;
        if (*(volatile uint32_t *)addr != 0xd503245fu) {
            IOLog("[fingerprint] ACM symbol offset 0x%llx failed prologue check at %p\n", entry.offset, (void *)addr);
            return false;
        }
        *entry.slot = addr;
    }
    gAcmApi = api;
    return true;
}

static int sheng_fp_acm_add_match(const ShengFpAcmMatch *in) {
    if (!in || in->acm_context_len == 0u || in->acm_context_len > sizeof(in->acm_context)) return EINVAL;
    if (!sheng_fp_resolve_acm_api()) return ENOTSUP;
    void *ctx = (void *)(uintptr_t)sheng_fp_call4(gAcmApi.contextCreateWithExternalForm,
                                                  (uintptr_t)in->acm_context, in->acm_context_len, 0, 0);
    if (!ctx) {
        IOLog("[fingerprint] ACM context external form rejected len=%u\n", in->acm_context_len);
        return EINVAL;
    }
    void *cred = nullptr;
    int rc = (int)sheng_fp_call4(gAcmApi.credentialCreate, SHENG_FP_ACM_CRED_TYPE_BIOMETRY_MATCHED,
                                 (uintptr_t)&cred, 0, 0);
    if (rc != 0 || !cred) {
        if (cred) (void)sheng_fp_call4(gAcmApi.credentialDelete, (uintptr_t)cred, 0, 0, 0);
        (void)sheng_fp_call4(gAcmApi.contextDelete, (uintptr_t)ctx, false, 0, 0);
        return rc ? rc : ENOMEM;
    }
    uint32_t bioFlags = SHENG_FP_ACM_BIO_FLAG_TOUCHID;
    uint32_t uid = in->user_id;
    if (rc == 0) rc = (int)sheng_fp_call4(gAcmApi.credentialSetProperty, (uintptr_t)cred,
                                         SHENG_FP_ACM_PROP_BIO_FLAGS, (uintptr_t)&bioFlags, sizeof(bioFlags));
    if (rc == 0) rc = (int)sheng_fp_call4(gAcmApi.credentialSetProperty, (uintptr_t)cred,
                                         SHENG_FP_ACM_PROP_BIO_IDENTITY_UUID, (uintptr_t)in->identity_uuid, 16u);
    if (rc == 0) rc = (int)sheng_fp_call4(gAcmApi.credentialSetProperty, (uintptr_t)cred,
                                         SHENG_FP_ACM_PROP_BIO_CATACOMB_UUID, (uintptr_t)in->catacomb_uuid, 16u);
    if (rc == 0) rc = (int)sheng_fp_call4(gAcmApi.credentialSetProperty, (uintptr_t)cred,
                                         SHENG_FP_ACM_PROP_BIO_DB_HASH, (uintptr_t)in->db_hash, 32u);
    if (rc == 0) rc = (int)sheng_fp_call4(gAcmApi.credentialSetProperty, (uintptr_t)cred,
                                         SHENG_FP_ACM_PROP_BIO_USER_ID, (uintptr_t)&uid, sizeof(uid));
    if (rc == 0) rc = (int)sheng_fp_call4(gAcmApi.credentialSetProperty, (uintptr_t)cred,
                                         SHENG_FP_ACM_PROP_KEYBAG_UUID, (uintptr_t)in->keybag_uuid, 16u);
    if (rc == 0) {
        // ACM environment variable 6 is the available biometry type bitmask
        // (bit 0 = Touch ID). Without it verifyPolicyBiometrics skips all
        // credential checks. The Touch ID permission domain allows bit 0.
        uint8_t biometryMask = 1u;
        int envRc = (int)sheng_fp_call4(gAcmApi.envSetVariable, 0x10000000000ull, 6u,
                                        (uintptr_t)&biometryMask, sizeof(biometryMask));
        if (envRc != 0) IOLog("[fingerprint] ACM biometry availability set failed rc=%d\n", envRc);
    }
    if (rc == 0) {
        uint32_t scope = in->acm_scope ? in->acm_scope : SHENG_FP_ACM_SCOPE_CONTEXT;
        uint32_t dummyTransportCtx = 0;
        rc = (int)sheng_fp_call5(gAcmApi.contextAddCredentialWithScope, sheng_fp_acm_transport_bits(),
                                 (uintptr_t)&dummyTransportCtx, (uintptr_t)ctx, (uintptr_t)cred, scope);
    }
    (void)sheng_fp_call4(gAcmApi.credentialDelete, (uintptr_t)cred, 0, 0, 0);
    (void)sheng_fp_call4(gAcmApi.contextDelete, (uintptr_t)ctx, false, 0, 0);
    if (rc != 0) IOLog("[fingerprint] ACM biometry credential add failed rc=%d uid=%u len=%u\n",
                       rc, uid, in->acm_context_len);
    return rc;
}

errno_t fpCtlSetOpt(kern_ctl_ref, uint32_t, void *unitinfo, int opt, void *data, size_t len) {
    if (opt == SHENG_FP_CTL_RESET) {
        if (!gFp.cmdLock) return ENXIO;
        IOLockLock(gFp.cmdLock);
        if (!gFp.state.powered || !gFp.rst.va) {
            IOLockUnlock(gFp.cmdLock);
            return ENXIO;
        }
        hwResetSet(&gFp, 0);
        IOSleep(SHENG_FP_RESET_LOW_MS);
        hwResetSet(&gFp, 1);
        IOSleep(SHENG_FP_RESET_HIGH_MS);
        gFp.state.reset_count++;
        syncStats();
        IOLockUnlock(gFp.cmdLock);
        return 0;
    }
    if (opt == SHENG_FP_CTL_LOAD_KM) {
        return loadKmTa();
    }
    if (opt == SHENG_FP_CTL_BIO_UNLOCKED) {
        if (!&native_aks_bio_unlocked) return ENOTSUP;
        return native_aks_bio_unlocked() == 0 ? 0 : EPERM;
    }
    if (opt == SHENG_FP_CTL_SELECT_TA) {
        if (!unitinfo || !data || len < sizeof(uint32_t)) return EINVAL;
        uint32_t sel = 0;
        memcpy(&sel, data, sizeof sel);
        if (sel != SHENG_FP_TA_SEL_FPC && sel != SHENG_FP_TA_SEL_KM) return EINVAL;
        static_cast<FpCtlClient *>(unitinfo)->taSel = sel;
        return 0;
    }
    if (opt == SHENG_FP_CTL_ACM_MATCH) {
        if (!data || len < sizeof(ShengFpAcmMatch)) return EINVAL;
        ShengFpAcmMatch match{};
        memcpy(&match, data, sizeof match);
        return sheng_fp_acm_add_match(&match) == 0 ? 0 : EIO;
    }
    return ENOPROTOOPT;
}

errno_t fpCtlSend(kern_ctl_ref ctlref, uint32_t unit, void *unitinfo, mbuf_t m, int) {
    const uint32_t taSel = unitinfo ? static_cast<FpCtlClient *>(unitinfo)->taSel : SHENG_FP_TA_SEL_FPC;
    const size_t totalLen = mbuf_pkthdr_len(m);
    uint8_t hdr[SHENG_FP_CTL_REQ_HDR_BYTES] = {};
    uint32_t payloadLen = 0;
    const uint32_t maxLen = (taSel == SHENG_FP_TA_SEL_KM) ? SHENG_FP_KM_MAX_CMD_BYTES : SHENG_FP_CTL_MAX_CMD_BYTES;
    if (totalLen < SHENG_FP_CTL_REQ_HDR_BYTES ||
        mbuf_copydata(m, 0, SHENG_FP_CTL_REQ_HDR_BYTES, hdr) != 0 ||
        sheng_fp_ctl_parse_req(hdr, totalLen, maxLen, &payloadLen) != 0) {
        mbuf_freem(m);
        return EINVAL;
    }

    if (taSel == SHENG_FP_TA_SEL_KM) {
        const uint32_t rspCap = (payloadLen < 4096u) ? 4096u : payloadLen;
        const size_t rspBytes = SHENG_FP_CTL_RSP_HDR_BYTES + static_cast<size_t>(rspCap);
        uint8_t *reqBuf = static_cast<uint8_t *>(IOMallocData(payloadLen));
        uint8_t *rspBuf = static_cast<uint8_t *>(IOMallocData(rspBytes));
        if (!reqBuf || !rspBuf) {
            if (reqBuf) IOFreeData(reqBuf, payloadLen);
            if (rspBuf) IOFreeData(rspBuf, rspBytes);
            mbuf_freem(m);
            return ENOMEM;
        }
        const errno_t copyRc = mbuf_copydata(m, SHENG_FP_CTL_REQ_HDR_BYTES, payloadLen, reqBuf);
        mbuf_freem(m);
        if (copyRc != 0 || !gFp.cmdLock) {
            IOFreeData(reqBuf, payloadLen);
            IOFreeData(rspBuf, rspBytes);
            return copyRc ? copyRc : ENXIO;
        }
        uint32_t rspOutLen = 0;
        errno_t err = 0;
        IOLockLock(gFp.cmdLock);
        if (!gFp.kmController) {
            err = ENXIO;
        } else if (sendKmCmdLocked(reqBuf, payloadLen, rspBuf + SHENG_FP_CTL_RSP_HDR_BYTES, rspCap, rspOutLen) != 0) {
            err = EIO;
        }
        IOLockUnlock(gFp.cmdLock);
        IOFreeData(reqBuf, payloadLen);
        if (err != 0) {
            IOFreeData(rspBuf, rspBytes);
            return err;
        }
        sheng_fp_ctl_pack_rsp_hdr(rspBuf, 0, rspOutLen);
        const errno_t enqRc = ctl_enqueuedata(ctlref, unit, rspBuf, SHENG_FP_CTL_RSP_HDR_BYTES + rspOutLen, CTL_DATA_EOR);
        IOFreeData(rspBuf, rspBytes);
        return enqRc;
    }

    if (payloadLen < 16u) {
        mbuf_freem(m);
        return EINVAL;
    }
    const size_t rspBytes = SHENG_FP_CTL_RSP_HDR_BYTES + static_cast<size_t>(payloadLen);
    uint8_t *rspBuf = static_cast<uint8_t *>(IOMallocData(rspBytes));
    if (!rspBuf) {
        mbuf_freem(m);
        return ENOMEM;
    }
    const errno_t copyRc = mbuf_copydata(m, SHENG_FP_CTL_REQ_HDR_BYTES, payloadLen, rspBuf + SHENG_FP_CTL_RSP_HDR_BYTES);
    mbuf_freem(m);
    if (copyRc != 0) {
        IOFreeData(rspBuf, rspBytes);
        return copyRc;
    }
    if (!gFp.cmdLock) {
        IOFreeData(rspBuf, rspBytes);
        return ENXIO;
    }
    int32_t taStatus = -1;
    errno_t err = 0;
    IOLockLock(gFp.cmdLock);
    if (!gFp.appController || !gFp.qseeCmd.va) {
        err = ENXIO;
    } else if (payloadLen > gFp.qseeCmd.size) {
        err = EMSGSIZE;
    } else {
        memcpy(gFp.qseeCmd.va, rspBuf + SHENG_FP_CTL_RSP_HDR_BYTES, payloadLen);
        if (sendTaCmdLocked(payloadLen, taStatus) == 0) {
            memcpy(rspBuf + SHENG_FP_CTL_RSP_HDR_BYTES, gFp.qseeCmd.va, payloadLen);
        } else {
            err = EIO;
        }
    }
    IOLockUnlock(gFp.cmdLock);
    if (err != 0) {
        IOFreeData(rspBuf, rspBytes);
        return err;
    }
    sheng_fp_ctl_pack_rsp_hdr(rspBuf, taStatus, payloadLen);
    const errno_t enqRc = ctl_enqueuedata(ctlref, unit, rspBuf, rspBytes, CTL_DATA_EOR);
    IOFreeData(rspBuf, rspBytes);
    return enqRc;
}

void fpCtlRegister() {
    if (gFp.ctlRef) return;
    kern_ctl_reg reg{};
    snprintf(reg.ctl_name, sizeof reg.ctl_name, "%s", SHENG_FP_CTL_NAME);
    reg.ctl_flags = CTL_FLAG_PRIVILEGED | CTL_FLAG_REG_EXTENDED;
    reg.ctl_sendsize = SHENG_FP_CTL_MAX_CMD_BYTES + 4096u;
    reg.ctl_recvsize = SHENG_FP_CTL_MAX_CMD_BYTES + 4096u;
    reg.ctl_connect = fpCtlConnect;
    reg.ctl_disconnect = fpCtlDisconnect;
    reg.ctl_send = fpCtlSend;
    reg.ctl_getopt = fpCtlGetOpt;
    reg.ctl_setopt = fpCtlSetOpt;
    const errno_t rc = ctl_register(&reg, &gFp.ctlRef);
    if (rc != 0) IOLog("[fingerprint] kern_ctl register failed: %d\n", rc);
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
    gFp.cmdLock = IOLockAlloc();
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
    fpCtlRegister();
    char line[256];
    if (sheng_fp_format_status(&gFp.state, line, sizeof line) > 0)
        IOLog("[fingerprint] ready: %s\n", line);

    for (;;) {
        uint32_t lvl = 0;
        bool edge = false;
        uint32_t edges = 0;
        if (gFp.cmdLock) IOLockLock(gFp.cmdLock);
        if (hwIrqRead(&gFp, &lvl) == 0 && sheng_fp_observe_irq(&gFp.state, lvl, nowMs())) {
            syncStats();
            edge = true;
            edges = gFp.state.irq_edges;
        }
        if (gFp.cmdLock) IOLockUnlock(gFp.cmdLock);
        if (edge) IOLog("[fingerprint] irq edge=%u\n", edges);
        IOSleep(50);
    }
}

}  // namespace

extern "C" int sheng_fp_status_text(char *out, size_t cap) {
    return sheng_fp_format_status(&gFp.state, out, cap);
}

static IORegistryEntry *gShengMesaNode;
static void sheng_fingerprint_publish_mesa_node(void)
{
    if (gShengMesaNode) return;
    IORegistryEntry *armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!armio) {
        IOLog("[fingerprint] /arm-io missing; cannot publish mesa node\n");
        return;
    }
    IOService *node = new IOService;
    if (node && node->init()) {
        // IOKit's device-tree queries (MobileGestalt HasMesa/MGIOKitHelper) match
        // IORegistryEntryGetName(), which reads the entry's global name, while
        // the node must also stay reachable as IODeviceTree:/arm-io/mesa.
        node->setName("mesa");
        node->setName("mesa", gIODTPlane);
        OSData *name = OSData::withBytes("mesa", 5);
        if (name) { node->setProperty("name", name); name->release(); }
        if (node->attachToParent(armio, gIODTPlane)) {
            gShengMesaNode = node;
            IOLog("[fingerprint] published /arm-io/mesa\n");
        } else {
            node->release();
        }
    } else if (node) {
        node->release();
    }
    armio->release();
}

extern "C" void sheng_fingerprint_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("fingerprint", &enabled, sizeof enabled) || enabled != 1 || native_fp_stats[0]) return;
    sheng_fingerprint_publish_mesa_node();
    thread_t thread = nullptr;
    if (kernel_thread_start(fpThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
