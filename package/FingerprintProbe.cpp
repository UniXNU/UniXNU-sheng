// SPDX-License-Identifier: BSD-2-Clause-Patent
// Side-mounted FPC1020 fingerprint sensor hardware + QSEE TrustZone channel probe for Xiaomi Pad 6S Pro (sheng, SM8550).
// Enabled explicitly with boot argument fingerprint=1 (off by default).
// Stage 1-4: PM8550B L9B (3.3 V) via RPMh active TCS 2, TLMM GPIO 41 reset pulse, TLMM GPIO 40 IRQ observation.
// QSEE Stage 1-5: Qualcomm QTEE SMCInvoke + SHMBridge + MinkIPC CAppLoader (UID 122) to load stock signed fpcsheng.mbn.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/kern_control.h>
#include <sys/kern_control_private.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/errno.h>
#include <string.h>
#include "AppsSmmuLock.h"
extern "C" {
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

/* Time listener (service 0x0b / 11) wire protocol. */
#define QTEE_TIME_SERVICE_ID      0x0bu
#define QTEE_TIME_BUF_ALLOC       0x5000u /* 5 pages, matching stock DrmLibTime sb_length */
#define QTEE_TIME_CMD_GET_UTC_SEC 0x302u  /* 770: time_getutcsec */

struct qtee_time_getutcsec_req {
    uint32_t cmd_id;
} __attribute__((packed));

struct qtee_time_getutcsec_rsp {
    uint32_t cmd_id;
    uint32_t sec;
    uint32_t nsec;
    int32_t status;
} __attribute__((packed));


constexpr uint32_t kFpTimeMemId = QTEE_OBJ_NS_BIT | 0x204u;
constexpr uint32_t kFpTimeCboId = QTEE_OBJ_NS_BIT | 0x205u;
constexpr uint32_t kFpTimeMapId = QTEE_OBJ_NS_BIT | 0x206u;

#include "FingerprintRecovery.h"
static FpRecovery recovery;

struct FpHw {
    Region rst, irq, rsc;
    QcomRpmhResource rail;
    QcomRscLayout layout;
    bool railFound;
    ShengFpState state;
    DmaBuf qseeIn, qseeOut, qseeCmd, rpmbBuf, timeBuf;
    bool timeRegistered;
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
    volatile uint32_t sleeping;
    IOLock *cmdLock;
    kern_ctl_ref ctlRef;
};
FpHw gFp;

static void zeroSensitive(void *ptr, size_t len) {
    volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
    for (size_t i = 0; i < len; ++i) p[i] = 0;
    __asm__ volatile("" ::: "memory");
}

int hwResetSet(void *ctx, uint32_t high);
int hwIrqRead(void *ctx, uint32_t *level);
void syncStats();
errno_t loadKmTa();
int sendKmCmdLocked(const uint8_t *req, uint32_t reqBytes, uint8_t *rsp, uint32_t rspCap, uint32_t &rspOutBytes);
int ensureBioInitLocked(int32_t &taStatusOut);
errno_t syncAuthKeyLocked();
errno_t syncAuthKey();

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

int fpHandleTimeDispatch() {
    if (!gFp.timeBuf.va) return -1;
    flushRange(gFp.timeBuf.va, QTEE_TIME_BUF_ALLOC);
    uint32_t cmd = 0;
    memcpy(&cmd, gFp.timeBuf.va, sizeof cmd);
    qtee_time_getutcsec_rsp rsp{};
    rsp.cmd_id = cmd;
    if (cmd == QTEE_TIME_CMD_GET_UTC_SEC) {
        clock_sec_t secs = 0;
        clock_nsec_t nanosecs = 0;
        clock_get_calendar_nanotime(&secs, &nanosecs);
        if (secs < 0) secs = 0;
        if (nanosecs < 0) nanosecs = 0;
        rsp.sec = static_cast<uint32_t>(secs);
        rsp.nsec = static_cast<uint32_t>(nanosecs);
        rsp.status = 0;
    } else {
        IOLog("[fingerprint] Time callback unsupported cmd=0x%x\n", cmd);
        rsp.status = -1;
    }
    memcpy(gFp.timeBuf.va, &rsp, sizeof rsp);
    flushRange(gFp.timeBuf.va, QTEE_TIME_BUF_ALLOC);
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
            gFp.state.qsee_err = qtee_unpack_invoke(gFp.qseeIn.va, inSize, ob, nob, obSizes, oo, noo) == 0 ? 0 : -4;
            return gFp.state.qsee_err;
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
                } else if (memObj == kFpTimeMemId && gFp.timeBuf.pa && off <= gFp.qseeOut.size &&
                           sizeof(qtee_mapping_info) <= sz && sz <= gFp.qseeOut.size - off) {
                    qtee_mapping_info info{gFp.timeBuf.pa, QTEE_TIME_BUF_ALLOC, QCOM_SCM_PERM_RW};
                    memcpy(static_cast<uint8_t *>(gFp.qseeOut.va) + off, &info, sizeof info);
                    cb->args[cNib].b.size = sizeof(info);
                    cb->args[cNib + cNob + cNio].o = kFpTimeMapId;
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
        } else if (cb->cxt == kFpTimeCboId || cb->cxt == kFpRpmbCboId || cb->cxt == kDevauthRpmbCboId) {
            if (cbOp == QTEE_CBO_OP_REQUEST) {
                const int drc = (cb->cxt == kDevauthRpmbCboId)
                    ? ((&sheng_devauth_handle_rpmb_request) ? sheng_devauth_handle_rpmb_request() : -1)
                    : (cb->cxt == kFpTimeCboId ? fpHandleTimeDispatch() : fpHandleRpmbDispatch());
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
    const uint32_t command = (sheng_fp_get_le32(static_cast<uint8_t *>(gFp.qseeCmd.va)) << 8)
        | sheng_fp_get_le32(static_cast<uint8_t *>(gFp.qseeCmd.va) + 4);
    const int rc = qseeInvoke(gFp.appController, QTEE_COMPAT_OP_SEND_REQ, cib, 4, cob, 2, cobSizes,
                              cio, 4, nullptr, 0);
    flushRange(gFp.qseeCmd.va, cmdBytes);
    // A remote exception invalidates only this FPC controller. Never use a
    // stale qsee_res from a previous call or a KeyMint/listener invocation.
    if (rc == -3 && gFp.state.qsee_res == FpRecovery::defunct) {
        recovery.invalidate(gFp.state, gFp.appController, command, gFp.state.qsee_res, nowMs());
        IOLog("[fingerprint] FPC object lost cmd=%x faults=%u\n", command, recovery.failures);
    }
    if (rc != 0 || cobSizes[1] < SHENG_FP_QSEE_RSP_BYTES) return rc ? rc : -6;
    taStatusOut = static_cast<int32_t>(sheng_fp_get_le32(rspOut));
    return 0;
}

// File operations run outside cmdLock, including during recovery.
static int readFpcFirmware(uint8_t *&fwBuf, uint64_t &fwSize, unsigned triesLimit)
{
    if (!&sheng_fw_open || !&sheng_fw_read || !&sheng_fw_close) {
        return ENOENT;
    }
    static const char *const kFpcTaPaths[] = {
        "modem:fpcsheng",
        kFpcTaFirmware,
    };
    void *file = nullptr;
    int openRc = -1;
    for (unsigned tries = 0; tries < triesLimit && !file; ++tries) {
        for (unsigned p = 0; p < 2 && !file; ++p) {
            openRc = sheng_fw_open(kFpcTaPaths[p], &file, &fwSize);
            if (openRc == 0 && file) break;
            file = nullptr;
        }
        if (!file && triesLimit > 1) IOSleep(250);
    }
    if (openRc != 0 || !file || !fwSize || fwSize > kFpQseeInBytes - 4096u) {
        if (file) sheng_fw_close(file);
        return openRc ? openRc : EINVAL;
    }
    fwBuf = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(fwSize)));
    if (!fwBuf) { sheng_fw_close(file); return ENOMEM; }
    const int readRc = sheng_fw_read(file, 0, fwBuf, static_cast<size_t>(fwSize));
    sheng_fw_close(file);
    if (readRc != 0) {
        IOFreeData(fwBuf, static_cast<size_t>(fwSize));
        return readRc;
    }
    return 0;
}

static bool loadFpcLocked(uint8_t *fwBuf, uint64_t fwSize)
{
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
    if (loadRc != 0 || !taObj) {
        gFp.state.qsee_stage = -5; return false;
    }
    gFp.appController = taObj;
    gFp.state.qsee_ta_obj = taObj;
    gFp.state.qsee_err = 0;
    gFp.state.ta_ver_rc = -1;
    gFp.state.ta_sensor_rc = -1;
    gFp.state.qsee_stage = ShengFpQseeTaLoaded;

    // Only a newly loaded controller can reset the one-shot BIO_INIT guard.
    gFp.state.bio_state = ShengFpBioIdle;
    gFp.state.ta_bio_rc = -1;
    gFp.state.ta_ver[0] = 0;
    return true;
}

static void initializeFpcLocked()
{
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

    if (gFp.state.qsee_stage != ShengFpQseeCmdReady) return;
    const uint32_t senLen = sheng_fp_pack_ta_sensor_init(static_cast<uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size);
    int32_t senStatus = -1;
    if (senLen && sendTaCmdLocked(senLen, senStatus) == 0) {
        gFp.state.ta_sensor_rc = senStatus;
        if (senStatus == 0) gFp.state.qsee_stage = ShengFpQseeSensorInit;
    }
    // Run single-shot BIO_INIT in kernel space so userspace can never exhaust the
    // stock TA's 8-instance algorithm pool across invocations or processes.
    if (gFp.state.qsee_stage >= ShengFpQseeSensorInit) {
        int32_t bioStatus = -1;
        (void)ensureBioInitLocked(bioStatus);
    }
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

    uint8_t *fwBuf = nullptr;
    uint64_t fwSize = 0;
    int rc = readFpcFirmware(fwBuf, fwSize, 40);
    if (rc) {
        gFp.state.qsee_stage = rc == ENOENT ? ShengFpQseeFwMissing : -4;
        gFp.state.qsee_err = -rc;
        return;
    }
    const bool loaded = loadFpcLocked(fwBuf, fwSize);
    IOFreeData(fwBuf, static_cast<size_t>(fwSize));
    if (!loaded) return;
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
    initializeFpcLocked();
    if (gFp.cmdLock) IOLockUnlock(gFp.cmdLock);

    // Opportunistically load keymint.mbn and sync the TrustZone HMAC auth key
    // directly inside kernel space (no key material ever exposed to userspace).
    if (gFp.state.qsee_stage >= ShengFpQseeBioReady) (void)syncAuthKey();
}

// Firmware I/O may sleep. Serialize only the trusted operation and status publication.
errno_t syncAuthKey() {
    if (!gFp.cmdLock) return ENXIO;
    const errno_t loadError = loadKmTa();
    IOLockLock(gFp.cmdLock);
    if (recovery.blocked() || __atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gFp.cmdLock);
        return ECANCELED;
    }
    const errno_t rc = gFp.state.auth_key_synced ? 0 :
        (loadError ? loadError : syncAuthKeyLocked());
    gFp.state.key_error = rc;
    IOLockUnlock(gFp.cmdLock);
    return rc;
}

int ensureBioInitLocked(int32_t &taStatusOut) {
    int32_t cached = -1;
    const int action = sheng_fp_bio_guard_begin(&gFp.state, &cached);
    if (action == 0) {
        taStatusOut = 0;
        return 0;
    }
    if (action < 0) {
        taStatusOut = cached;
        return 0;
    }
    if (!gFp.appController || !gFp.qseeCmd.va) {
        sheng_fp_bio_guard_finish(&gFp.state, -1, -1);
        taStatusOut = -1;
        return -1;
    }
    const uint32_t bioLen = sheng_fp_pack_ta_bio_init(static_cast<uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size);
    int32_t bioStatus = -1;
    const int rc = bioLen ? sendTaCmdLocked(bioLen, bioStatus) : -1;
    sheng_fp_bio_guard_finish(&gFp.state, rc, bioStatus);
    taStatusOut = gFp.state.ta_bio_rc;
    IOLog("[fingerprint] kernel BIO_INIT rc=%d ta_status=%d (0x%x) bio_state=%u\n",
          rc, taStatusOut, static_cast<uint32_t>(taStatusOut), gFp.state.bio_state);
    return rc;
}

errno_t syncAuthKeyLocked() {
    if (gFp.state.auth_key_synced) return 0;
    if (!gFp.appController || !gFp.kmController || !gFp.qseeCmd.va) return ENXIO;
    uint8_t kmReq[SHENG_FP_KM_AUTH_KEY_REQ_SIZE];
    const uint32_t reqLen = sheng_fp_pack_km_get_auth_key(kmReq, sizeof kmReq);
    if (!reqLen) return EINVAL;
    uint8_t *kmRsp = static_cast<uint8_t *>(IOMallocData(4096u));
    if (!kmRsp) return ENOMEM;
    uint32_t rspLen = 0;
    const int kmRc = sendKmCmdLocked(kmReq, reqLen, kmRsp, 4096u, rspLen);
    uint32_t keyOff = 0, keyLen = 0;
    errno_t err = EIO;
    if (kmRc == 0 && sheng_fp_parse_km_auth_key(kmRsp, rspLen, &keyOff, &keyLen) == 0) {
        const uint32_t cmdLen = sheng_fp_pack_ta_set_auth_key(
            static_cast<uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size, kmRsp + keyOff, keyLen);
        int32_t taSt = -1;
        if (cmdLen && sendTaCmdLocked(cmdLen, taSt) == 0 && taSt == 0) {
            gFp.state.auth_key_synced = 1u;
            err = 0;
            IOLog("[fingerprint] kernel synced KeyMint HMAC auth key to fpcsheng (%u bytes)\n", keyLen);
        } else {
            IOLog("[fingerprint] fpcsheng hw_auth set_key failed ta_status=%d (0x%x)\n",
                  taSt, static_cast<uint32_t>(taSt));
        }
        zeroSensitive(gFp.qseeCmd.va, SHENG_FP_TA_HW_AUTH_KEY_CMD_SIZE);
    } else {
        IOLog("[fingerprint] keymaster64 GET_AUTH_TOKEN_KEY failed kmRc=%d rspLen=%u\n", kmRc, rspLen);
    }
    zeroSensitive(kmRsp, 4096u);
    IOFreeData(kmRsp, 4096u);
    return err;
}

errno_t sendSensorDeepSleepLocked() {
    if (!gFp.appController || !gFp.qseeCmd.va) return ENXIO;
    const uint32_t len = sheng_fp_pack_ta_sensor_deep_sleep(static_cast<uint8_t *>(gFp.qseeCmd.va), gFp.qseeCmd.size);
    if (!len) return EINVAL;
    int32_t taSt = -1;
    const int rc = sendTaCmdLocked(len, taSt);
    return (rc == 0 && taSt == 0) ? 0 : EIO;
}

struct FpCtlClient {
    bool legacy;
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

void fpEnsureTimeListenerLocked() {
    if (gFp.timeRegistered || !gFp.clientEnv) return;
    if (!gFp.timeBuf.va && !allocDma(gFp.timeBuf, QTEE_TIME_BUF_ALLOC)) return;
    if (gFp.shmEnabled && !gFp.timeBuf.hasShm) {
        int32_t shmErr = 0;
        if (!registerShm(gFp.timeBuf, shmErr)) return;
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
    const uint32_t svc = QTEE_TIME_SERVICE_ID;
    const qtee_buf_desc ib = {&svc, nullptr, sizeof svc};
    const uint32_t io[2] = {kFpTimeCboId, kFpTimeMemId};
    if (qseeInvoke(gFp.regCbo, QTEE_REG_CBO_OP_REGISTER, &ib, 1, nullptr, 0, nullptr,
                   io, 2, nullptr, 0) == 0) {
        gFp.timeRegistered = true;
        IOLog("[fingerprint] QTEE Time listener (0x%x) registered\n", svc);
    } else {
        IOLog("[fingerprint] QTEE Time listener (0x%x) register rc qres=0x%x\n", svc, gFp.state.qsee_res);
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
    fpEnsureTimeListenerLocked();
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
    zeroSensitive(reqOut, reqBytes);
    zeroSensitive(rspIn, rspCap);
    IOFreeData(reqOut, reqBytes);
    IOFreeData(rspIn, rspCap);
    if (rc != 0) return rc;
    rspOutBytes = cobSizes[1] <= rspCap ? cobSizes[1] : rspCap;
    return 0;
}

#include "FingerprintOperations.h"

// Called by the existing worker with cmdLock held, returned with it held.
// Never reissue an operation. The next socket must import its own owner DB.
static void recoverFpcLocked()
{
    if (!recovery.start(nowMs(), (session.owner && session.phase != Renew) || legacyClients ||
            __atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE))) return;
    IOLockUnlock(gFp.cmdLock);
    uint8_t *fw = nullptr;
    uint64_t size = 0;
    int rc = readFpcFirmware(fw, size, 1);
    IOLockLock(gFp.cmdLock);
    if (!rc) {
        if (__atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE)) {
            recovery.phase = FpRecovery::Queued;
            if (!recovery.switching) --recovery.budgetUsed;
            IOFreeData(fw, static_cast<size_t>(size));
            return;
        }
        if (recovery.retired) {
            // Drop the controller reference, not the shared loader/KeyMint.
            int released = qseeInvoke(recovery.retired, QTEE_OP_RELEASE, nullptr, 0,
                                       nullptr, 0, nullptr, nullptr, 0, nullptr, 0);
            if (!released || (released == -3 && gFp.state.qsee_res == FpRecovery::defunct))
                recovery.retired = 0;
            else rc = EIO;
        }
        if (!rc) {
            zeroSensitive(gFp.qseeCmd.va, gFp.qseeCmd.size);
            flushRange(gFp.qseeCmd.va, gFp.qseeCmd.size);
            if (!loadFpcLocked(fw, size)) rc = EIO;
        }
        IOFreeData(fw, static_cast<size_t>(size));
        if (!rc) {
            initializeFpcLocked();
            if (gFp.state.bio_state != ShengFpBioReady || !gFp.appController) rc = EIO;
            else if (gFp.kmController) rc = syncAuthKeyLocked();
            else if (recovery.hadKey) rc = ENXIO;
            gFp.state.key_error = gFp.state.auth_key_synced ? 0 : (rc ? rc : ENOENT);
        }
    }
    if (rc && gFp.appController)
        recovery.invalidate(gFp.state, gFp.appController, 0, (uint32_t)-EIO, nowMs());
    if (!rc) edited = false;
    recovery.finish(!rc, nowMs());
    IOLog("[fingerprint] restore attempt=%u completed=%u rc=%d phase=%u qres=%x\n",
          recovery.attempts, recovery.completed, rc, recovery.phase, gFp.state.qsee_res);
}

errno_t fpCtlConnect(kern_ctl_ref, sockaddr_ctl *, void **unitinfo) {
    auto *c = static_cast<FpCtlClient *>(IOMallocData(sizeof(FpCtlClient)));
    if (!c) return ENOMEM;
    c->legacy = false;
    c->taSel = SHENG_FP_TA_SEL_FPC;
    *unitinfo = c;
    return 0;
}

errno_t fpCtlDisconnect(kern_ctl_ref, uint32_t, void *unitinfo) {
    if (unitinfo) {
        if (gFp.cmdLock) {
            IOLockLock(gFp.cmdLock);
            if (session.owner == unitinfo) closeSession();
            if (static_cast<FpCtlClient *>(unitinfo)->legacy) --legacyClients;
            IOLockUnlock(gFp.cmdLock);
        }
        IOFreeData(unitinfo, sizeof(FpCtlClient));
    }
    return 0;
}

errno_t fpCtlGetOpt(kern_ctl_ref, uint32_t, void *unitinfo, int opt, void *data, size_t *len) {
    if (opt == UNIXNU_FP_TAKE_MATCH) {
        if (!len) return EINVAL;
        if (!data || *len < sizeof(uint32_t)) { *len = sizeof(uint32_t); return EMSGSIZE; }
        *len = sizeof(uint32_t);
        return dispatchSession(unitinfo, opt, data);
    }
    if (opt == UNIXNU_FP_NEXT || opt == UNIXNU_FP_EXPORT || opt == UNIXNU_FP_OWNER_RECORD) {
        const size_t size = opt == UNIXNU_FP_OWNER_RECORD ? sizeof(UnixnuFpOwnerRecord) :
            opt == UNIXNU_FP_NEXT ? sizeof(UnixnuFpEvent) : sizeof(UnixnuFpChunk);
        if (!len) return EINVAL;
        if (!data || *len < size) { *len = size; return EMSGSIZE; }
        *len = size;
        for (unsigned i = 0; ; ++i) {
            int rc = dispatchSession(unitinfo, opt, data);
            if (rc || opt != UNIXNU_FP_NEXT || static_cast<UnixnuFpEvent *>(data)->kind ||
                i == 20) return rc;
            IOSleep(10);
        }
    }
    if (opt == UNIXNU_FP_GET_INFO) {
        if (!len) return EINVAL;
        if (!data || *len < sizeof(UnixnuFpInfo)) {
            *len = sizeof(UnixnuFpInfo);
            return EMSGSIZE;
        }
        if (!gFp.cmdLock) return ENXIO;
        UnixnuFpInfo info{};
        IOLockLock(gFp.cmdLock);
        sheng_fp_fill_info(&gFp.state, __atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE), &info);
        IOLockUnlock(gFp.cmdLock);
        memcpy(data, &info, sizeof info);
        *len = sizeof info;
        return 0;
    }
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

errno_t fpCtlSetOpt(kern_ctl_ref, uint32_t, void *unitinfo, int opt, void *data, size_t len) {
    if (opt == UNIXNU_FP_RENEW) {
        if (len || !unitinfo) return EINVAL;
        if (!gFp.cmdLock) return ENXIO;
        IOLockLock(gFp.cmdLock);
        int result = 0;
        const uint64_t now = nowMs();
        if (session.owner || legacyClients || recovery.phase == FpRecovery::Loading ||
            recovery.phase == FpRecovery::Queued || __atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE))
            result = EBUSY;
        else if (recovery.budgetUsed >= 2 && now - recovery.window < 60000) result = EAGAIN;
        else if (recovery.phase == FpRecovery::Offline) {
            recovery.phase = FpRecovery::Queued;
            recovery.due = now;
        } else if (!gFp.appController || gFp.state.bio_state != ShengFpBioReady) result = ENXIO;
        else recovery.invalidate(gFp.state, gFp.appController, 0, (uint32_t)-ECANCELED, now);
        IOLockUnlock(gFp.cmdLock);
        return result;
    }
    if (opt == UNIXNU_FP_OPEN_ENROLL || opt == UNIXNU_FP_OPEN || opt == UNIXNU_FP_IMPORT || opt == UNIXNU_FP_CANCEL) {
        const size_t size = opt == UNIXNU_FP_OPEN_ENROLL ? sizeof(UnixnuFpEnrollment) :
            opt == UNIXNU_FP_OPEN ? sizeof(UnixnuFpRequest) :
            (opt == UNIXNU_FP_IMPORT ? sizeof(UnixnuFpChunk) : 0);
        if (len != size || (size && !data)) return EINVAL;
        return dispatchSession(unitinfo, opt, data);
    }
    if (opt >= SHENG_FP_CTL_RESET && opt <= SHENG_FP_CTL_DEEP_SLEEP && !claimLegacy(unitinfo))
        return EBUSY;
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
    if (opt == SHENG_FP_CTL_SELECT_TA) {
        if (!unitinfo || !data || len < sizeof(uint32_t)) return EINVAL;
        uint32_t sel = 0;
        memcpy(&sel, data, sizeof sel);
        if (sel != SHENG_FP_TA_SEL_FPC && sel != SHENG_FP_TA_SEL_KM) return EINVAL;
        static_cast<FpCtlClient *>(unitinfo)->taSel = sel;
        return 0;
    }
    if (opt == SHENG_FP_CTL_SYNC_AUTH_KEY) return syncAuthKey();
    if (opt == SHENG_FP_CTL_WAIT_IRQ) {
        if (!gFp.cmdLock || !gFp.irq.va || !gFp.state.powered) return ENXIO;
        if (!data || len < sizeof(uint32_t)) return EINVAL;
        uint32_t timeoutMs = 0;
        memcpy(&timeoutMs, data, sizeof timeoutMs);
        if (timeoutMs == 0 || timeoutMs > SHENG_FP_WAIT_IRQ_MAX_MS) return EINVAL;
        IOLockLock(gFp.cmdLock);
        const uint32_t startEdges = gFp.state.irq_edges;
        uint32_t lvl = 0;
        if (hwIrqRead(&gFp, &lvl) == 0) {
            if (sheng_fp_observe_irq(&gFp.state, lvl, nowMs())) syncStats();
            if (lvl != 0 || gFp.state.irq_edges != startEdges) {
                IOLockUnlock(gFp.cmdLock);
                return 0;
            }
        }
        IOLockUnlock(gFp.cmdLock);
        const uint64_t deadline = nowMs() + timeoutMs;
        int waitChan = 0;
        for (;;) {
            if (__atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE) != 0) return ECANCELED;
            const uint64_t cur = nowMs();
            if (cur >= deadline) return ETIMEDOUT;
            const uint64_t rem = deadline - cur;
            const uint64_t stepMs = rem < 10u ? rem : 10u;
            struct timespec ts = {0, static_cast<long>(stepMs * 1000000ull)};
            const int mrc = msleep(&waitChan, nullptr, PCATCH, "sheng_fp_irq", &ts);
            if (mrc == EINTR || mrc == ERESTART) return EINTR;
            IOLockLock(gFp.cmdLock);
            uint32_t curLvl = 0;
            const bool got = (hwIrqRead(&gFp, &curLvl) == 0) &&
                (sheng_fp_observe_irq(&gFp.state, curLvl, nowMs()) || curLvl != 0 || gFp.state.irq_edges != startEdges);
            if (got) syncStats();
            IOLockUnlock(gFp.cmdLock);
            if (got) return 0;
        }
    }
    if (opt == SHENG_FP_CTL_DEEP_SLEEP) {
        if (!gFp.cmdLock) return ENXIO;
        IOLockLock(gFp.cmdLock);
        const errno_t rc = sendSensorDeepSleepLocked();
        IOLockUnlock(gFp.cmdLock);
        return rc;
    }
    return ENOPROTOOPT;
}

errno_t fpCtlSend(kern_ctl_ref ctlref, uint32_t unit, void *unitinfo, mbuf_t m, int) {
    if (!claimLegacy(unitinfo)) { mbuf_freem(m); return EBUSY; }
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
    } else if (sheng_fp_is_bio_init_cmd(rspBuf + SHENG_FP_CTL_RSP_HDR_BYTES, payloadLen)) {
        // Guard BIO_INIT strictly inside the kernel to prevent exhausting the TA's 8-instance pool.
        if (ensureBioInitLocked(taStatus) != 0) err = EIO;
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

// Discovery only. Read mutable state from the privileged control, never IORegistry.
// The provider has the same boot lifetime as the registered control.
void publishFingerprintProvider() {
    IOService *parent = IOService::getResourceService();
    if (!parent) return;
    IOService *nub = new IOService;
    if (!nub) return;
    if (nub->init() && nub->setProperty(UNIXNU_FP_ENDPOINT, UNIXNU_FP_CONTROL) &&
        nub->setProperty("FingerprintABIVersion", UNIXNU_FP_INFO_VERSION, 32)) {
        nub->setName(UNIXNU_FP_PROVIDER);
        if (nub->attach(parent)) {
            if (nub->start(parent)) {
                nub->registerService();
                return;
            }
            nub->detach(parent);
        }
    }
    nub->release();
    IOLog("[fingerprint] provider discovery unavailable\n");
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
    else publishFingerprintProvider();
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
    // The modem is available before the data volume containing optional firmware.
    // Retry only a missing file on this worker. Never repeat BIO_INIT or delay registration.
    unsigned keyRetries = gFp.state.key_error == ENOENT ? 12u : 0u;
    uint64_t nextKeyAttempt = nowMs() + 1000u;
    fpCtlRegister();
    char line[256];
    if (sheng_fp_format_status(&gFp.state, line, sizeof line) > 0)
        IOLog("[fingerprint] ready: %s\n", line);

    for (;;) {
        if (__atomic_load_n(&gFp.sleeping, __ATOMIC_ACQUIRE) != 0) {
            IOSleep(100);
            continue;
        }
        uint32_t lvl = 0;
        bool edge = false;
        uint32_t edges = 0;
        if (gFp.cmdLock) IOLockLock(gFp.cmdLock);
        if (gFp.cmdLock) {
            expireSession();
            recoverFpcLocked();
        }
        if (gFp.state.key_error != ENOENT || gFp.state.auth_key_synced) keyRetries = 0;
        if (hwIrqRead(&gFp, &lvl) == 0 && sheng_fp_observe_irq(&gFp.state, lvl, nowMs())) {
            syncStats();
            edge = true;
            edges = gFp.state.irq_edges;
        }
        if (gFp.cmdLock) IOLockUnlock(gFp.cmdLock);
        if (edge) IOLog("[fingerprint] irq edge=%u\n", edges);
        if (keyRetries && nowMs() >= nextKeyAttempt) {
            --keyRetries;
            if (syncAuthKey() != ENOENT) keyRetries = 0;
            nextKeyAttempt = nowMs() + 5000u;
        }
        IOSleep(50);
    }
}

}  // namespace

extern "C" void sheng_fp_sleep_quiesce(void) {
    __atomic_store_n(&gFp.sleeping, 1u, __ATOMIC_RELEASE);
    if (!gFp.cmdLock) return;
    IOLockLock(gFp.cmdLock);
    closeSession();
    if (gFp.appController && gFp.qseeCmd.va) (void)sendSensorDeepSleepLocked();
    IOLockUnlock(gFp.cmdLock);
}

extern "C" void sheng_fp_sleep_resume(void) {
    __atomic_store_n(&gFp.sleeping, 0u, __ATOMIC_RELEASE);
}

extern "C" int sheng_fp_status_text(char *out, size_t cap) {
    int n = sheng_fp_format_status(&gFp.state, out, cap);
    if (n <= 0 || !cap) return 0;
    if ((size_t)n >= cap) return (int)cap - 1;
    if (recovery.attempts || recovery.failures || recovery.blocked()) {
        snprintf(out, cap, "sensor=fpc1020 powered=%u edges=%u qsee=%d qerr=%d qres=0x%x bio=%u key=%u tm=%u op=%x rc=%x phase=%u attempts=%u restored=%u faults=%u first=%x/%x",
                 gFp.state.powered, gFp.state.irq_edges, gFp.state.qsee_stage, gFp.state.qsee_err,
                 gFp.state.qsee_res, gFp.state.bio_state, gFp.state.auth_key_synced, gFp.timeRegistered ? 1u : 0u,
                 fpLastCommand, fpLastStatus, recovery.phase, recovery.attempts, recovery.completed,
                 recovery.failures, recovery.firstCommand, recovery.firstResult);
    } else snprintf(out + n, cap - n, " tm=%u op=%x rc=%x", gFp.timeRegistered ? 1u : 0u,
                    fpLastCommand, fpLastStatus);
    return (int)strnlen(out, cap);
}

extern "C" void sheng_fingerprint_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("fingerprint", &enabled, sizeof enabled) || enabled != 1 || native_fp_stats[0]) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(fpThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
