// SPDX-License-Identifier: BSD-2-Clause-Patent
// Layer 3: IOKit kernel runtime for QcomPMGR (single owner of APPS RSC DRV2,
// cmd-db, GCC/sub-CC/TCSR_CC gating, AOSS QMP mol release, and SMP2P sleepstate).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <sys/errno.h>
#include <stdarg.h>
#include <string.h>
extern "C" {
#include "Sm8550Pmgr.h"
#include "ShengPmgr.h"
#include "QcomSleepStats.h"
}
#include "AppsSmmuLock.h"

// Owned by AdspProbe.cpp (single mapper/owner of AOSS QMP 0x0c300000, SMEM, and IPCC SPI 229).
extern "C" int sheng_aoss_qmp_send(const char *json, uint32_t timeout_ms) __attribute__((weak_import));
extern "C" int sheng_adsp_set_sleep_state(int sleeping) __attribute__((weak_import));

namespace {

constexpr uint64_t kRscBase      = QCOM_APPS_RSC_DRV2_PHYS;
constexpr uint64_t kRscSize      = QCOM_APPS_RSC_MAP_SIZE;
constexpr uint64_t kCmdDbBase    = QCOM_CMD_DB_PHYS_ADDR;
constexpr uint64_t kCmdDbSize    = QCOM_CMD_DB_MAP_SIZE;

struct PmgrRuntime {
    const QcomPmgrSocDesc   *soc;
    const QcomPmgrBoardDesc *board;
    IOMemoryMap *domMap[QCOM_PMGR_MAX_DOMAINS];
    uintptr_t    domVa[QCOM_PMGR_MAX_DOMAINS];
    uint32_t     domSize[QCOM_PMGR_MAX_DOMAINS];

    IOMemoryMap *rscMap;
    uintptr_t    rscVa;
    QcomRscLayout rscLayout;
    unsigned     ncpt;

    uint8_t     *cmdDb;
    QcomPmgrState state;

    volatile uint32_t mode;   // QcomPmgrMode (default QCOM_PMGR_MODE_S3 = 1)
    bool     initialized;
    bool     sleepTcsProgrammed;
    bool     aossMolReleased;
    int32_t  aossMolRc;
    bool     bootArcsSynced;
    uint32_t bootArcSyncCount;
    int32_t  smp2pSleepState; // 1=sleeping, 0=awake, -1=not sent
    int32_t  smp2pSleepRc;

    uint32_t activeTxns;
    uint32_t activeTimeouts;
    uint32_t sleepProgs;
    uint32_t sleepClears;
    uint32_t sleepBusySkips;
    uint32_t lastSleepCmds;
    uint32_t lastWakeCmds;
    int32_t  lastSleepRc;
    char     lastSleepAudit[2048];
};

PmgrRuntime gPmgr;
IOLock *volatile gPmgrInitLock;

inline uint32_t rd32(uintptr_t base, uint32_t off) {
    return *reinterpret_cast<const volatile uint32_t *>(base + off);
}
inline void wr32(uintptr_t base, uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
}
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

IOLock *getLock() {
    IOLock *l = __atomic_load_n(&gPmgrInitLock, __ATOMIC_ACQUIRE);
    if (!l) {
        IOLock *cand = IOLockAlloc();
        if (!cand) return nullptr;
        if (__atomic_compare_exchange_n(&gPmgrInitLock, &l, cand, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            l = cand;
        } else {
            IOLockFree(cand);
        }
    }
    return l;
}

IOMemoryMap *mapMmio(uint64_t phys, uint64_t size, uintptr_t *va) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    IOMemoryMap *map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    *va = map ? static_cast<uintptr_t>(map->getVirtualAddress()) : 0;
    return map;
}

bool domainAccessible(uint32_t dom) {
    if (!gPmgr.soc || dom >= gPmgr.soc->domain_count || dom >= QCOM_PMGR_MAX_DOMAINS) return false;
    if (!gPmgr.domVa[dom]) return false;
    const QcomPmgrDomainDesc &d = gPmgr.soc->domains[dom];
    if (d.parent_dom < 0) return true;
    const uint32_t pdom = static_cast<uint32_t>(d.parent_dom);
    if (pdom >= QCOM_PMGR_MAX_DOMAINS || !gPmgr.domVa[pdom]) return false;
    const uint32_t cbcr = rd32(gPmgr.domVa[pdom], d.parent_ahb_cbcr);
    return (cbcr & (QCOM_PMGR_CBCR_CLK_ENABLE | QCOM_PMGR_CBCR_HW_CTL)) != 0u ||
           (cbcr & QCOM_PMGR_CBCR_CLK_OFF) == 0u;
}

int hwRead32(void *, uint32_t dom, uint32_t off, uint32_t *out) {
    if (!out || !domainAccessible(dom) || off + 4u > gPmgr.domSize[dom]) return -1;
    *out = rd32(gPmgr.domVa[dom], off);
    return 0;
}

int hwWrite32(void *, uint32_t dom, uint32_t off, uint32_t val) {
    if (!domainAccessible(dom) || off + 4u > gPmgr.domSize[dom]) return -1;
    wr32(gPmgr.domVa[dom], off, val);
    dsb();
    return 0;
}

void hwDelayUs(void *, uint32_t us) { IODelay(us); }

void atomicDelayUs(void *, uint32_t us) {
    uint64_t t0 = 0, now = 0, hz = 0;
    __asm__ volatile("mrs %0, cntfrq_el0\n\tmrs %1, cntpct_el0" : "=r"(hz), "=r"(t0));
    if (!hz) hz = 19200000ULL;
    const uint64_t wait = (hz * static_cast<uint64_t>(us) + 999999ULL) / 1000000ULL;
    do { __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now)); } while ((now - t0) < wait);
}

const QcomPmgrIo kHwIo       = {nullptr, hwRead32, hwWrite32, hwDelayUs};
const QcomPmgrIo kAtomicHwIo = {nullptr, hwRead32, hwWrite32, atomicDelayUs};

void ensureInitLocked() {
    if (gPmgr.initialized) return;
    gPmgr.soc = sm8550_pmgr_soc_desc();
    gPmgr.board = sheng_pmgr_board_desc();
    qcom_pmgr_init(&gPmgr.state, gPmgr.soc, gPmgr.board);
    gPmgr.smp2pSleepState = -1;
    __atomic_store_n(&gPmgr.mode, QCOM_PMGR_MODE_S3, __ATOMIC_RELEASE);

    for (uint32_t i = 0u; i < gPmgr.soc->domain_count && i < QCOM_PMGR_MAX_DOMAINS; ++i) {
        const QcomPmgrDomainDesc &d = gPmgr.soc->domains[i];
        gPmgr.domSize[d.id] = d.size;
        gPmgr.domMap[d.id] = mapMmio(d.phys_base, d.size, &gPmgr.domVa[d.id]);
    }

    gPmgr.rscMap = mapMmio(kRscBase, kRscSize, &gPmgr.rscVa);
    if (gPmgr.rscVa) {
        gPmgr.rscLayout = qcom_rsc_layout(rd32(gPmgr.rscVa, 0u));
        gPmgr.ncpt = qcom_apps_rsc_ncpt(rd32(gPmgr.rscVa, 0x0cu));
    } else {
        gPmgr.ncpt = 16u;
    }

    gPmgr.cmdDb = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    uintptr_t dbVa = 0;
    IOMemoryMap *dbMap = gPmgr.cmdDb ? mapMmio(kCmdDbBase, kCmdDbSize, &dbVa) : nullptr;
    if (gPmgr.cmdDb && dbVa) {
        for (uint32_t i = 0u; i < kCmdDbSize; i += 4u) {
            const uint32_t w = rd32(dbVa, i);
            memcpy(gPmgr.cmdDb + i, &w, 4u);
        }
        (void)qcom_pmgr_bind_cmd_db(&gPmgr.state, gPmgr.cmdDb, kCmdDbSize);
    }
    OSSafeReleaseNULL(dbMap);

    (void)qcom_pmgr_sanitize_boot_votes(&gPmgr.state, &kHwIo);
    (void)qcom_pmgr_gdsc_probe_all(&gPmgr.state, &kHwIo);
    gPmgr.initialized = true;
}

bool activeCmdsComplete(unsigned tcs, unsigned count) {
    const QcomRscLayout &l = gPmgr.rscLayout;
    const uint32_t tbase = QCOM_APPS_RSC_TCS_OFFSET + l.tcs_stride * tcs;
    const uint32_t irqBit = 1u << tcs;
    if (rd32(gPmgr.rscVa, QCOM_APPS_RSC_TCS_OFFSET + l.irq_status) & irqBit) return true;
    if (!(rd32(gPmgr.rscVa, tbase + l.status) & 1u)) return false;
    const uint32_t cmdStatusOff = l.cmd_data + 4u;
    for (unsigned c = 0u; c < count; ++c) {
        if (!(rd32(gPmgr.rscVa, tbase + l.cmd_stride * c + cmdStatusOff) & (1u << 16))) {
            return false;
        }
    }
    return count > 0u;
}

// Single serialized APPS RSC DRV2 ACTIVE TCS 0 executor (no blind IODelay).
int execActiveRscLocked(const QcomPmgrRpmhCmd *cmds, unsigned count) {
    if (!count) return QcomPmgrOk;
    if (!gPmgr.rscVa) return QcomPmgrErrIo;
    const unsigned tcs = gPmgr.soc->rsc_active_first;
    const QcomRscLayout &l = gPmgr.rscLayout;
    const uint32_t tbase = QCOM_APPS_RSC_TCS_OFFSET + l.tcs_stride * tcs;

    // Belt-and-suspenders guard while external QcomDwc3 submodule may still touch TCS 2 at boot.
    AppsSmmuLock rscGuard;
    if (!rscGuard.ready()) return -EBUSY;

    for (unsigned offset = 0u; offset < count; ) {
        const unsigned chunk = (count - offset > 4u) ? 4u : (count - offset);
        uint32_t addrs[4] = {}, vals[4] = {};
        for (unsigned i = 0u; i < chunk; ++i) {
            addrs[i] = cmds[offset + i].addr;
            vals[i]  = cmds[offset + i].val;
        }

        // Wait for TCS idle and cmd_enable == 0 (up to 25 ms).
        bool idle = false;
        for (unsigned wait = 0u; wait < 2500u; ++wait) {
            const uint32_t st = rd32(gPmgr.rscVa, tbase + l.status);
            const uint32_t en = rd32(gPmgr.rscVa, tbase + l.cmd_enable);
            if ((st & 1u) && en == 0u) { idle = true; break; }
            IODelay(10);
        }
        if (!idle) {
            gPmgr.activeTimeouts++;
            return QcomPmgrErrTimeout;
        }

        QcomRpmhWrite writes[24];
        const unsigned n = qcom_rpmh_active_request(&l, tcs, addrs, vals, chunk, writes, 24u);
        if (!n) return QcomPmgrErrArg;
        for (unsigned i = 0u; i < n; ++i) {
            wr32(gPmgr.rscVa, QCOM_APPS_RSC_TCS_OFFSET + writes[i].offset, writes[i].value);
        }
        dsb();

        bool done = false;
        for (unsigned spins = 0u; !done && spins < 50u; ++spins) {
            IODelay(10);
            done = activeCmdsComplete(tcs, chunk);
        }
        for (unsigned ms = 0u; !done && ms < 25u; ++ms) {
            IOSleep(1);
            done = activeCmdsComplete(tcs, chunk);
        }

        const unsigned m = qcom_rpmh_finish(&l, tcs, writes, 24u);
        for (unsigned i = 0u; i < m; ++i) {
            wr32(gPmgr.rscVa, QCOM_APPS_RSC_TCS_OFFSET + writes[i].offset, writes[i].value);
        }
        dsb();

        gPmgr.activeTxns++;
        if (!done) {
            gPmgr.activeTimeouts++;
            return QcomPmgrErrTimeout;
        }
        offset += chunk;
    }
    return QcomPmgrOk;
}

int programSleepTcsLocked(bool clearOnly, QcomPmgrMode mode) {
    if (!gPmgr.rscVa) return QcomPmgrErrIo;
    const volatile uint8_t *rsc = reinterpret_cast<const volatile uint8_t *>(gPmgr.rscVa);
    bool idle = qcom_apps_rsc_active_idle_n(rsc, &gPmgr.rscLayout,
                                            gPmgr.soc->rsc_active_first,
                                            gPmgr.soc->rsc_active_count) != 0;
    for (unsigned spins = 0u; !idle && spins < 50u; ++spins) {
        IODelay(20);
        idle = qcom_apps_rsc_active_idle_n(rsc, &gPmgr.rscLayout,
                                           gPmgr.soc->rsc_active_first,
                                           gPmgr.soc->rsc_active_count) != 0;
    }
    if (!idle) {
        gPmgr.sleepBusySkips++;
        gPmgr.lastSleepRc = -EBUSY;
        return -EBUSY;
    }

    QcomRpmhWrite writes[QCOM_PMGR_TCS_MAX_WRITES];
    if (clearOnly || mode == QCOM_PMGR_MODE_OFF) {
        const unsigned nw = qcom_pmgr_emit_clear_tcs(gPmgr.soc, &gPmgr.rscLayout, writes, QCOM_PMGR_TCS_MAX_WRITES);
        if (!nw) return QcomPmgrErrArg;
        for (unsigned i = 0u; i < nw; ++i) {
            wr32(gPmgr.rscVa, QCOM_APPS_RSC_TCS_OFFSET + writes[i].offset, writes[i].value);
        }
        dsb();
        gPmgr.sleepTcsProgrammed = false;
        gPmgr.sleepClears++;
        gPmgr.lastSleepRc = 0;
        return 0;
    }

    (void)qcom_pmgr_gdsc_probe_all(&gPmgr.state, &kHwIo);
    QcomPmgrTcsPlan plan{};
    const int rc = qcom_pmgr_build_sleep_tcs(&gPmgr.state, mode, gPmgr.ncpt, &plan);
    gPmgr.lastSleepRc = rc;
    if (rc != QcomPmgrOk) return rc;
    if (!plan.sleep_count && !plan.wake_count) return 0;

    const unsigned nw = qcom_pmgr_emit_sleep_tcs(gPmgr.soc, &gPmgr.rscLayout, gPmgr.ncpt, &plan,
                                                 writes, QCOM_PMGR_TCS_MAX_WRITES);
    if (!nw) {
        gPmgr.lastSleepRc = QcomPmgrErrTcsOverflow;
        return QcomPmgrErrTcsOverflow;
    }
    for (unsigned i = 0u; i < nw; ++i) {
        wr32(gPmgr.rscVa, QCOM_APPS_RSC_TCS_OFFSET + writes[i].offset, writes[i].value);
    }
    dsb();
    gPmgr.sleepTcsProgrammed = true;
    gPmgr.sleepProgs++;
    gPmgr.lastSleepCmds = plan.sleep_count;
    gPmgr.lastWakeCmds  = plan.wake_count;
    (void)qcom_pmgr_format_sleep_audit(&gPmgr.state, &plan, mode, gPmgr.ncpt, 0,
                                       gPmgr.lastSleepAudit, sizeof gPmgr.lastSleepAudit);
    return 0;
}

void releaseAossMolLocked() {
    if (gPmgr.aossMolReleased || !gPmgr.soc->aoss_qmp_init_count) return;
    if (!sheng_aoss_qmp_send) {
        gPmgr.aossMolRc = -ENOTSUP;
        return;
    }
    int rc = 0;
    for (uint32_t i = 0u; i < gPmgr.soc->aoss_qmp_init_count; ++i) {
        rc = sheng_aoss_qmp_send(gPmgr.soc->aoss_qmp_init_cmds[i], 1000u);
        if (rc != 0) break;
    }
    gPmgr.aossMolRc = rc;
    if (rc == 0) gPmgr.aossMolReleased = true;
}

void syncPeerlessArcsLocked() {
    if (gPmgr.bootArcsSynced) return;
    QcomPmgrRpmhCmd cmds[QCOM_PMGR_RPMH_MAX_RES];
    unsigned count = 0u;
    for (uint32_t i = 0u; i < gPmgr.state.rpmh_count; ++i) {
        const QcomPmgrRpmhRes &r = gPmgr.state.rpmh[i];
        if (!r.bound || r.kind != QCOM_PMGR_RPMH_ARC || !(r.flags & QCOM_PMGR_RPMH_F_SYNC_ZERO)) continue;
        if (qcom_pmgr_rpmh_aggregate(&gPmgr.state, static_cast<int>(i), nullptr, nullptr, nullptr, nullptr)) continue;
        cmds[count].addr = r.address;
        cmds[count].val  = 0u;
        count++;
    }
    if (!count) {
        gPmgr.bootArcsSynced = true;
        return;
    }
    if (execActiveRscLocked(cmds, count) == QcomPmgrOk) {
        gPmgr.bootArcsSynced = true;
        gPmgr.bootArcSyncCount = count;
    }
}

__attribute__((format(printf, 4, 5)))
void fmtAppend(char *out, size_t cap, size_t &pos, const char *fmt, ...) {
    if (pos + 1u >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + pos, cap - pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const size_t rem = cap - pos - 1u;
        pos += static_cast<size_t>(n) < rem ? static_cast<size_t>(n) : rem;
    }
}

}  // namespace

extern "C" void qcom_pmgr_boot_init(void) {
    IOLock *l = getLock();
    if (!l) return;
    IOLockLock(l);
    ensureInitLocked();
    IOLockUnlock(l);
}

extern "C" uint32_t qcom_pmgr_rpmh_addr(const char *name) {
    if (!name) return 0u;
    IOLock *l = getLock();
    if (!l) return 0u;
    IOLockLock(l);
    ensureInitLocked();
    const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, name);
    uint32_t addr = (idx >= 0 && gPmgr.state.rpmh[idx].bound) ? gPmgr.state.rpmh[idx].address : 0u;
    if (!addr && gPmgr.cmdDb) {
        QcomRpmhResource res{};
        if (qcom_cmd_db_find(gPmgr.cmdDb, kCmdDbSize, name, &res) == QcomRpmhOk) addr = res.address;
    }
    IOLockUnlock(l);
    return addr;
}

extern "C" int qcom_pmgr_arc_vote_idx(const char *name, uint32_t client_id, uint32_t level_idx, int allow_sleep_drop) {
    if (!name) return QcomPmgrErrArg;
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, name);
    if (idx < 0) { IOLockUnlock(l); return QcomPmgrErrNotFound; }
    QcomPmgrRpmhCmd cmd[1];
    unsigned n = 0u;
    int rc = qcom_pmgr_arc_update(&gPmgr.state, idx, client_id, level_idx, allow_sleep_drop, 0, cmd, 1u, &n);
    if (rc == QcomPmgrOk && n > 0u) rc = execActiveRscLocked(cmd, n);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_arc_vote(const char *name, uint32_t client_id, uint32_t vlvl, int allow_sleep_drop) {
    if (!name) return QcomPmgrErrArg;
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    if (!gPmgr.cmdDb) { IOLockUnlock(l); return QcomPmgrErrIo; }
    QcomRpmhResource res{};
    uint32_t levelIdx = 0u;
    if (qcom_cmd_db_find(gPmgr.cmdDb, kCmdDbSize, name, &res) != QcomRpmhOk ||
        qcom_rpmh_level_index(&res, vlvl, &levelIdx) != QcomRpmhOk) {
        IOLockUnlock(l);
        return QcomPmgrErrNotFound;
    }
    const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, name);
    if (idx < 0) { IOLockUnlock(l); return QcomPmgrErrNotFound; }
    QcomPmgrRpmhCmd cmd[1];
    unsigned n = 0u;
    int rc = qcom_pmgr_arc_update(&gPmgr.state, idx, client_id, levelIdx, allow_sleep_drop, 0, cmd, 1u, &n);
    if (rc == QcomPmgrOk && n > 0u) rc = execActiveRscLocked(cmd, n);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_vrm_vote(const char *name, uint32_t client_id, uint32_t mv, uint8_t mode,
                                  int enable, int allow_sleep_drop) {
    if (!name) return QcomPmgrErrArg;
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, name);
    if (idx < 0) { IOLockUnlock(l); return QcomPmgrErrNotFound; }
    QcomPmgrRpmhCmd cmds[3];
    unsigned n = 0u;
    int rc = qcom_pmgr_vrm_update(&gPmgr.state, idx, client_id, mv, mode, enable, allow_sleep_drop, 0, cmds, 3u, &n);
    if (rc == QcomPmgrOk && n > 0u) rc = execActiveRscLocked(cmds, n);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_bcm_vote(const char *name, uint32_t client_id, uint32_t vx, uint32_t vy, int allow_sleep_drop) {
    if (!name) return QcomPmgrErrArg;
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, name);
    if (idx < 0) { IOLockUnlock(l); return QcomPmgrErrNotFound; }
    QcomPmgrBcmVoteReq req = {idx, vx, vy, allow_sleep_drop};
    QcomPmgrRpmhCmd cmd[1];
    unsigned n = 0u;
    int rc = qcom_pmgr_bcm_batch_update(&gPmgr.state, client_id, &req, 1u, 0, cmd, 1u, &n);
    if (rc == QcomPmgrOk && n > 0u) rc = execActiveRscLocked(cmd, n);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_bcm_vote_kbps(const char *name, uint32_t client_id, uint64_t kbps_x, uint64_t kbps_y,
                                       uint32_t buswidth, uint32_t *out_vote, int allow_sleep_drop) {
    if (!name) return QcomPmgrErrArg;
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, name);
    if (idx < 0 || !gPmgr.state.rpmh[idx].bound) { IOLockUnlock(l); return QcomPmgrErrNotFound; }
    const uint32_t vx = qcom_pmgr_kbps_to_bcm_vote(&gPmgr.state.rpmh[idx], kbps_x, buswidth);
    const uint32_t vy = qcom_pmgr_kbps_to_bcm_vote(&gPmgr.state.rpmh[idx], kbps_y, buswidth);
    if (out_vote) *out_vote = vy ? vy : vx;
    QcomPmgrBcmVoteReq req = {idx, vx, vy, allow_sleep_drop};
    QcomPmgrRpmhCmd cmd[1];
    unsigned n = 0u;
    int rc = qcom_pmgr_bcm_batch_update(&gPmgr.state, client_id, &req, 1u, 0, cmd, 1u, &n);
    if (rc == QcomPmgrOk && n > 0u) rc = execActiveRscLocked(cmd, n);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_bcm_batch_kbps(uint32_t client_id, const char *const *names, const uint64_t *kbps,
                                        const uint32_t *enable_masks, unsigned count, uint32_t *out_votes,
                                        int allow_sleep_drop) {
    if (!names || !count || count > QCOM_PMGR_MAX_BATCH_CMDS) return QcomPmgrErrArg;
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    QcomPmgrBcmVoteReq reqs[QCOM_PMGR_MAX_BATCH_CMDS];
    unsigned rcnt = 0u;
    for (unsigned i = 0u; i < count; ++i) {
        if (out_votes) out_votes[i] = 0u;
        const int idx = qcom_pmgr_rpmh_find(&gPmgr.state, names[i]);
        if (idx < 0 || !gPmgr.state.rpmh[idx].bound) continue;
        const QcomPmgrRpmhRes &r = gPmgr.state.rpmh[idx];
        uint32_t vx = 0u, vy = 0u;
        if (r.flags & QCOM_PMGR_RPMH_F_ENABLE_MASK) {
            vy = enable_masks ? enable_masks[i] : 0u;
            if (out_votes) out_votes[i] = vy;
        } else {
            const uint32_t v = kbps ? qcom_pmgr_kbps_to_bcm_vote(&r, kbps[i], 16u) : 0u;
            vx = v;
            vy = v;
            if (out_votes) out_votes[i] = v;
        }
        reqs[rcnt++] = {idx, vx, vy, allow_sleep_drop};
    }
    int rc = QcomPmgrOk;
    if (rcnt > 0u) {
        QcomPmgrRpmhCmd cmds[QCOM_PMGR_MAX_BATCH_CMDS];
        unsigned n = 0u;
        rc = qcom_pmgr_bcm_batch_update(&gPmgr.state, client_id, reqs, rcnt, 0, cmds, QCOM_PMGR_MAX_BATCH_CMDS, &n);
        if (rc == QcomPmgrOk && n > 0u) rc = execActiveRscLocked(cmds, n);
    }
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_gdsc_get_by_id(uint32_t id) {
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    const int rc = qcom_pmgr_gdsc_get(&gPmgr.state, &kHwIo, id);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_gdsc_put_by_id(uint32_t id, int for_suspend) {
    IOLock *l = getLock();
    if (!l) return QcomPmgrErrIo;
    IOLockLock(l);
    ensureInitLocked();
    const int rc = qcom_pmgr_gdsc_put(&gPmgr.state, &kHwIo, id, for_suspend);
    IOLockUnlock(l);
    return rc;
}

extern "C" int qcom_pmgr_mode_control(int set, uint32_t value) {
    if (!set) return static_cast<int>(__atomic_load_n(&gPmgr.mode, __ATOMIC_ACQUIRE));
    if (value > QCOM_PMGR_MODE_MAX) return -1;
    IOLock *l = getLock();
    if (!l) return -2;
    IOLockLock(l);
    ensureInitLocked();
    __atomic_store_n(&gPmgr.mode, value, __ATOMIC_RELEASE);
    int rc = 0;
    if (value == QCOM_PMGR_MODE_OFF && gPmgr.sleepTcsProgrammed) {
        rc = programSleepTcsLocked(true, QCOM_PMGR_MODE_OFF);
    }
    IOLockUnlock(l);
    return rc;
}

// Thread context: called from ShengSleep kIOMessageSystemWillSleep.
extern "C" void qcom_pmgr_sleep_prepare(int) {
    const QcomPmgrMode mode = static_cast<QcomPmgrMode>(__atomic_load_n(&gPmgr.mode, __ATOMIC_ACQUIRE));
    IOLock *l = getLock();
    if (!l) return;
    IOLockLock(l);
    ensureInitLocked();
    if (mode == QCOM_PMGR_MODE_OFF) {
        if (gPmgr.sleepTcsProgrammed) (void)programSleepTcsLocked(true, QCOM_PMGR_MODE_OFF);
        IOLockUnlock(l);
        return;
    }
    releaseAossMolLocked();
    syncPeerlessArcsLocked();
    if (sheng_adsp_set_sleep_state) {
        gPmgr.smp2pSleepRc = sheng_adsp_set_sleep_state(1);
        gPmgr.smp2pSleepState = 1;
    }
    (void)programSleepTcsLocked(false, mode);
    IOLockUnlock(l);
}

// Lock-free atomic callback: CPU0 only, IRQs masked, secondary CPUs CPU_OFF.
extern "C" void qcom_pmgr_platform_sleep_enter(void) {
    if (!gPmgr.initialized) return;
    if (__atomic_load_n(&gPmgr.mode, __ATOMIC_ACQUIRE) < QCOM_PMGR_MODE_S3) return;
    (void)qcom_pmgr_atomic_sleep_enter(&gPmgr.state, &kAtomicHwIo);
}

// Lock-free atomic callback: CPU0 immediately after PSCI CPU_SUSPEND returns.
extern "C" void qcom_pmgr_platform_sleep_exit(void) {
    if (!gPmgr.initialized) return;
    if (!gPmgr.state.atomic_gated_mask) return;
    (void)qcom_pmgr_atomic_sleep_exit(&gPmgr.state, &kAtomicHwIo);
}

// Thread context: called from ShengSleep WillNotSleep / HasPoweredOn.
extern "C" void qcom_pmgr_sleep_restore(void) {
    IOLock *l = getLock();
    if (!l) return;
    IOLockLock(l);
    if (gPmgr.initialized) {
        if (gPmgr.state.atomic_gated_mask) {
            qcom_pmgr_platform_sleep_exit();
        }
        if (gPmgr.sleepTcsProgrammed) {
            (void)programSleepTcsLocked(true, QCOM_PMGR_MODE_OFF);
        }
        if (sheng_adsp_set_sleep_state && gPmgr.smp2pSleepState == 1) {
            gPmgr.smp2pSleepRc = sheng_adsp_set_sleep_state(0);
            gPmgr.smp2pSleepState = 0;
        }
    }
    IOLockUnlock(l);
}

extern "C" size_t qcom_pmgr_audit_format(char *out, size_t cap) {
    if (!out || cap == 0u) return 0u;
    IOLock *l = getLock();
    if (!l) return 0u;
    IOLockLock(l);
    ensureInitLocked();
    (void)qcom_pmgr_gdsc_probe_all(&gPmgr.state, &kHwIo);
    const QcomPmgrMode mode = static_cast<QcomPmgrMode>(__atomic_load_n(&gPmgr.mode, __ATOMIC_ACQUIRE));
    size_t pos = qcom_pmgr_format_audit(&gPmgr.state, mode, gPmgr.ncpt, out, cap);
    if (gPmgr.lastSleepAudit[0]) fmtAppend(out, cap, pos, "%s", gPmgr.lastSleepAudit);
    fmtAppend(out, cap, pos,
              "[pmgr rt] active=%u(to=%u) prog=%u clr=%u busy=%u last=%u/%u rc=%d aoss_mol=%u(rc=%d) sync_arcs=%u(%u) smp2p=%d(rc=%d)\n",
              gPmgr.activeTxns, gPmgr.activeTimeouts,
              gPmgr.sleepProgs, gPmgr.sleepClears, gPmgr.sleepBusySkips,
              gPmgr.lastSleepCmds, gPmgr.lastWakeCmds, gPmgr.lastSleepRc,
              gPmgr.aossMolReleased ? 1u : 0u, gPmgr.aossMolRc,
              gPmgr.bootArcsSynced ? 1u : 0u, gPmgr.bootArcSyncCount,
              gPmgr.smp2pSleepState, gPmgr.smp2pSleepRc);
    IOLockUnlock(l);
    return pos;
}
