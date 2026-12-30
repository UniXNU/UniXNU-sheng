/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Adapted from Baldur for Xiaomi Pad 6S Pro (sheng, SM8550)
 * Hexagon HTP v73 Compute DSP (CDSP / NPU) PAS Cold-Boot, Shared IPCC/SMP2P/GLINK
 * Multiplexer, Apps-SMMU compute-cb@1 Manager, and FastRPC Transport Engine.
 *
 * SM8550 PAS, IPCC and CB1 constants are defined in ShengCdspPlatform.h and QcomScm.h.
 * Opt-in via boot-arg `cdsp=1` or runtime root `sysctl -w hw.baldur_cdsp_probe=1`.
 * Zero static C++ constructors; 100% inert until enabled; never invokes PAS_SHUTDOWN.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <kern/task.h>
#include <mach/vm_types.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <vm/memory_types.h>

#include "ShengCdspPlatform.h"
#include "QcomDirectPlan.h"
extern "C" {
#include "BaldurCdsp.h"
#include "BaldurCdspMmu.h"
#include "BaldurCdspProto.h"
#include "QcomFastrpcListener.h"
}

extern "C" {
bool sheng_gpu_hfi_ready(void);
void pmap_set_cache_attributes(ppnum_t pn, unsigned int cacheattr);
boolean_t pmap_valid_page(ppnum_t pn);
}

namespace {

constexpr uint32_t kStageOff       = 0U;
constexpr uint32_t kStageLoadingFw = 1U;
constexpr uint32_t kStageSmemIpc   = 2U;
constexpr uint32_t kStageAuthDtb   = 3U;
constexpr uint32_t kStageAuthCdsp  = 4U;
constexpr uint32_t kStageWaitReady = 5U;
constexpr uint32_t kStageSmmu      = 6U;
constexpr uint32_t kStageGlink     = 7U;
constexpr uint32_t kStageSelfTest  = 8U;
constexpr uint32_t kStageReady     = 9U;
constexpr uint32_t kStageFailed    = 10U;

constexpr uint32_t kSmp2pFatal     = (1U << 0);
constexpr uint32_t kSmp2pReady     = (1U << 1);
constexpr uint32_t kSmp2pHandover  = (1U << 2);

constexpr uint32_t kEvSmp2p        = (1U << 0);
constexpr uint32_t kEvGlink        = (1U << 1);
constexpr uint32_t kEvSend         = (1U << 2);

constexpr uint32_t kGlinkTxSize    = 16384U;
constexpr uint32_t kGlinkIntentSz  = 256U;
constexpr uint32_t kGlinkIntentCnt = 16U;
constexpr uint32_t kMaxSessDma     = 32U;
constexpr uint32_t kMaxRespSlots   = 8U;

struct MmWin {
	IOMemoryMap      *map;
	volatile uint8_t *va;
	uint64_t          pa;
	uint64_t          size;
};

struct SplitBlob {
	void        *file;
	uint64_t     size;
	QcomMdtImage image;
};

struct CdspRespSlot {
	bool                     used;
	bool                     done;
	bool                     earlyHint; // Polled outside the lock, independently of rsp.
	uint64_t                 wantCtx;
	struct baldur_fastrpc_rsp rsp;
};

struct CdspDmaEntry {
	bool                      used;
	uint32_t                  handle;
	uint32_t                  iova;
	uint32_t                  size;
	IOMemoryDescriptor       *desc;
	bool                      inputOnly;
};

struct CdspSession {
	int32_t      clientId;
	uint32_t     pd;
	bool         attached;
	uint32_t initHandle;
	uint32_t shellHandle;
	uint32_t poolHandle;
	CdspDmaEntry dmas[kMaxSessDma];
};

struct CdspCachedImage {
	uint8_t *data;
	uint32_t len;
	uint32_t dmaHandle;
	uint64_t dspVaddr;
};

struct CdspReverse {
	CdspSession              *owner;
	QcomFastrpcListener       fs;
	CdspCachedImage           images[2];
	uint8_t                  *heap;
	uint32_t                  handle;
	uint32_t                  method;
	uint32_t                  in[4];
	uint32_t                  out[4];
	bool                      pending;
	bool                      inflight;
	bool                      earlyWake;
	bool                      completed;
	bool                      draining;
	bool                      stopping;
	int32_t                   retval;
	struct baldur_cdsp_invoke_plan plan;
};

struct CdspRuntime {
	IOLock *lock;
	IOLock *rpcLock;
	IOLock *scmLock;
	BaldurPasScm scm;

	/* Shared HW windows */
	MmWin smemW;
	MmWin mutexW;
	MmWin smmuW;

	/* SMEM / SMP2P / GLINK */
	QcomSmem          smem;
	QcomSmemPartition part;
	QcomSmp2p         p2p;
	QcomGlink         glink;
	QcomGlinkChannel *fastrpcCh;
	uint8_t           glinkIntents[kGlinkIntentCnt * kGlinkIntentSz];
	bool              glinkStarted;
	bool              handedOver;
	bool              ipccReg;
	volatile uint32_t fastrpcUp;
	volatile uint32_t pendingEv;
	volatile uint32_t txPending;
	struct baldur_fastrpc_msg txMsg;

	/* FastRPC pending response table (protected by lock) */
	CdspRespSlot resp[kMaxRespSlots];
	CdspReverse *reverse;
	volatile uint32_t revCalls;
	volatile uint64_t nextCtxSeq;
	volatile int32_t  nextClientId;
	volatile uint32_t nextDmaHandle;

	/* Apps-SMMU compute-cb@1 (reg=1) */
	IOBufferMemoryDescriptor *arenaBuf;
	uint8_t                  *arenaVa;
	IOBufferMemoryDescriptor *ptBuf;
	uintptr_t                 ptVa;
	uint64_t                  ptPa;
	uint32_t                  cbBank;
	uint32_t                  cbReg;
	uintptr_t                 cbVa;
	uint32_t                  smrIdx[4];
	uint32_t                  oldSmr[4];
	uint32_t                  oldS2cr[4];
	bool                      smrSaved[4];
	bool                      smmuArmed;
	bool                      mmuInited;
	struct baldur_cdsp_mmu    mmu;
	IOMemoryDescriptor *held[BALDUR_CDSP_MMU_MAX_MAPS];
	uint32_t heldCount;
	uint32_t dmaDrains;
	uint32_t pdCloses;
	uint32_t pdCloseErrors;

	/* Diagnostics */
	volatile uint32_t stage;
	volatile int32_t  lastErr;
	volatile uint32_t slaveBits;
	volatile uint32_t ipccIrqs;
	volatile uint32_t invokeOk;
	volatile uint32_t invokeErr;
	uint32_t          smmuGfsr;
	uint32_t          smmuCbfsr;
	uint32_t          attrsValid;
	uint32_t          dspAttrs[BALDUR_CDSP_MAX_DSP_ATTRS];
	char              note[96];
};

static CdspRuntime *gCdsp = nullptr;
static uint32_t     gCdspStartFlag = 0U;

inline uint32_t rd32(const MmWin &w, uint64_t off)
{
	uint32_t v;
	__asm__ volatile("ldr %w0, [%1]" : "=&r"(v) : "r"(w.va + off) : "memory");
	__asm__ volatile("dsb ld" ::: "memory");
	return v;
}

inline void wr32(const MmWin &w, uint64_t off, uint32_t val)
{
	__asm__ volatile("dsb st" ::: "memory");
	__asm__ volatile("str %w0, [%1]" :: "r"(val), "r"(w.va + off) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

inline uint32_t rd32Abs(uintptr_t va, uint32_t off)
{
	uint32_t v;
	__asm__ volatile("ldr %w0, [%1]" : "=&r"(v) : "r"(va + off) : "memory");
	__asm__ volatile("dsb ld" ::: "memory");
	return v;
}

inline void wr32Abs(uintptr_t va, uint32_t off, uint32_t val)
{
	__asm__ volatile("dsb st" ::: "memory");
	__asm__ volatile("str %w0, [%1]" :: "r"(val), "r"(va + off) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

void cleanToPoc(const void *va, size_t bytes, bool invalidate)
{
	if (!va || bytes == 0U) return;
	uintptr_t start = reinterpret_cast<uintptr_t>(va) & ~63ULL;
	uintptr_t end   = (reinterpret_cast<uintptr_t>(va) + bytes + 63ULL) & ~63ULL;
	__asm__ volatile("dsb ishst" ::: "memory");
	for (uintptr_t p = start; p < end; p += 64ULL) {
		if (invalidate) {
			__asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
		} else {
			__asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
		}
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

/* VM16K-aligned physical MMIO/WC mapper (safe for sub-16 KiB device windows). */
bool mapPhysWin(MmWin &w, uint64_t pa, uint64_t size, IOOptionBits cacheOpts)
{
	const uint64_t alignedPa  = pa & ~0x3FFFULL;
	const uint64_t subOff     = pa - alignedPa;
	const uint64_t alignedSz  = (size + subOff + 0x3FFFULL) & ~0x3FFFULL;
	IOMemoryDescriptor *md = nullptr;
	if (cacheOpts == kIOMapInhibitCache) {
		md = IODeviceMemory::withRange(alignedPa, alignedSz);
	} else {
		md = IOMemoryDescriptor::withPhysicalAddress(alignedPa, alignedSz, kIODirectionInOut);
	}
	if (!md) return false;
	IOMemoryMap *m = md->map(kIOMapAnywhere | cacheOpts);
	md->release();
	if (!m) return false;
	w.map  = m;
	w.va   = reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress()) + subOff;
	w.pa   = pa;
	w.size = size;
	return true;
}

void unmapPhysWin(MmWin &w)
{
	if (w.map) {
		w.map->release();
		w.map = nullptr;
	}
	w.va = nullptr;
}

void setNote(CdspRuntime *rt, const char *s)
{
	if (!rt || !s || s == rt->note) return;
	strlcpy(rt->note, s, sizeof(rt->note));
}

void setFail(CdspRuntime *rt, uint32_t stage, int32_t err, const char *msg)
{
	if (!rt) return;
	__atomic_store_n(&rt->lastErr, err, __ATOMIC_RELEASE);
	__atomic_store_n(&rt->stage, kStageFailed, __ATOMIC_RELEASE);
	if (msg) setNote(rt, msg);
	baldur_boot_log("BALDUR-CDSP: FAIL stage=%u err=%d note=%s\n", stage, err, rt->note);
}

/* --- SMEM + TCSR HW Mutex #3 --- */

bool lockSmem(CdspRuntime *rt)
{
	for (unsigned i = 0U; i < 1000U; ++i) {
		wr32(rt->mutexW, 0U, 1U);
		if (rd32(rt->mutexW, 0U) == 1U) return true;
		IODelay(10);
	}
	return false;
}

void unlockSmem(CdspRuntime *rt)
{
	wr32(rt->mutexW, 0U, 0U);
}

int allocSmemItem(CdspRuntime *rt, uint16_t itemId, uint32_t size)
{
	if (!lockSmem(rt)) return -EBUSY;
	const int rc = qcom_smem_alloc(&rt->smem, &rt->part, itemId, size);
	unlockSmem(rt);
	return (rc == QcomSmemExists) ? 0 : rc;
}

volatile uint8_t *findSmemItem(CdspRuntime *rt, uint16_t itemId, uint32_t *sizeOut)
{
	uint32_t at = 0U, bytes = 0U;
	if (qcom_smem_find(&rt->smem, &rt->part, itemId, &at, &bytes) != QcomSmemOk) {
		return nullptr;
	}
	if (sizeOut) *sizeOut = bytes;
	return rt->smemW.va + at;
}

bool readCrashReason(CdspRuntime *rt)
{
	QcomSmemPartition global = {};
	uint32_t at = 0U, sz = 0U;
	bool found = false;
	if (qcom_smem_partition(&rt->smem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) == QcomSmemOk &&
	    qcom_smem_find(&rt->smem, &global, BALDUR_CDSP_CRASH_SMEM_ITEM, &at, &sz) == QcomSmemOk &&
	    sz > 0U) {
		found = true;
	} else if (qcom_smem_find(&rt->smem, &rt->part, BALDUR_CDSP_CRASH_SMEM_ITEM, &at, &sz) == QcomSmemOk &&
	           sz > 0U) {
		found = true;
	}
	if (!found) return false;
	char txt[240] = {};
	size_t n = 0U;
	for (; n + 1U < sizeof(txt) && n < sz; ++n) {
		const char c = static_cast<char>(rt->smemW.va[at + n]);
		if (c == '\0') break;
		txt[n] = (c >= 32 && c < 127) ? c : '.';
	}
	txt[n] = '\0';
	if (n == 0U) return false;
	snprintf(rt->note, sizeof(rt->note), "crash: %s", txt);
	baldur_boot_log("BALDUR-CDSP: SMEM-601 %s\n", txt);
	return true;
}

/* --- Shared IPCC callbacks & event pump --- */

void wakeWorker(CdspRuntime *rt, uint32_t bits)
{
	__atomic_fetch_or(&rt->pendingEv, bits, __ATOMIC_ACQ_REL);
	thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&rt->pendingEv)));
}

void cdspIpccDispatch(void *ctx, uint16_t client, uint16_t signal)
{
	auto *rt = static_cast<CdspRuntime *>(ctx);
	if (!rt || client != QCOM_IPCC_CLIENT_CDSP) return;
	uint32_t bits = 0U;
	if (signal == QCOM_IPCC_SIGNAL_SMP2P) bits |= kEvSmp2p;
	else if (signal == QCOM_IPCC_SIGNAL_GLINK_QMP) bits |= kEvGlink;
	__atomic_fetch_add(&rt->ipccIrqs, 1U, __ATOMIC_RELAXED);
	if (bits) wakeWorker(rt, bits);
}

void kickCdspSmp2p(CdspRuntime *)
{
	(void)baldur_ipcc_send(QCOM_IPCC_CLIENT_CDSP, QCOM_IPCC_SIGNAL_SMP2P);
}

void kickCdspGlink(void *)
{
	(void)baldur_ipcc_send(QCOM_IPCC_CLIENT_CDSP, QCOM_IPCC_SIGNAL_GLINK_QMP);
}

uint32_t waitEvents(CdspRuntime *rt, uint32_t ms)
{
	uint32_t bits = __atomic_exchange_n(&rt->pendingEv, 0U, __ATOMIC_ACQ_REL);
	if (bits) return bits;
	uint64_t dl = 0ULL;
	clock_interval_to_deadline(ms, NSEC_PER_MSEC, &dl);
	if (assert_wait_deadline(reinterpret_cast<event_t>(const_cast<uint32_t *>(&rt->pendingEv)),
	                         THREAD_UNINT, dl) == THREAD_WAITING) {
		bits = __atomic_exchange_n(&rt->pendingEv, 0U, __ATOMIC_ACQ_REL);
		if (bits) {
			clear_wait(current_thread(), THREAD_AWAKENED);
			return bits;
		}
		thread_block(THREAD_CONTINUE_NULL);
	}
	return __atomic_exchange_n(&rt->pendingEv, 0U, __ATOMIC_ACQ_REL);
}

/* --- GLINK client callbacks for "fastrpcglink-apps-dsp" --- */

void onFastrpcState(void *ctx, QcomGlinkChannel *, int up)
{
	auto *rt = static_cast<CdspRuntime *>(ctx);
	if (!rt) return;
	__atomic_store_n(&rt->fastrpcUp, up ? 1U : 0U, __ATOMIC_RELEASE);
	baldur_boot_log("BALDUR-CDSP: glink channel fastrpcglink-apps-dsp %s\n", up ? "UP" : "DOWN");
}

void onFastrpcReceive(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t len)
{
	auto *rt = static_cast<CdspRuntime *>(ctx);
	if (!rt || !data || len < 12U) return;
	struct baldur_fastrpc_rsp rsp = {};
	if (baldur_cdsp_parse_rsp(data, len, &rsp) != 0) return;
	if (rsp.is_early_wakeup && rsp.reserved == 2U) return;

	IOLockLock(rt->lock);
	CdspReverse *r = rt->reverse;
	if (r && r->inflight && baldur_cdsp_ctx_matches(rsp.ctx, r->plan.msg.ctx)) {
		if (!rsp.is_early_wakeup) {
			r->retval = rsp.retval;
			r->inflight = false;
			r->earlyWake = false;
			r->completed = true;
			if (r->draining) IOLockWakeup(rt->lock, r, false);
			IOLockUnlock(rt->lock);
			wakeWorker(rt, kEvSend);
			return;
		}
		r->retval = rsp.retval;
		r->earlyWake = true;
		IOLockUnlock(rt->lock);
		wakeWorker(rt, kEvSend);
		return;
	}
	for (uint32_t i = 0U; i < kMaxRespSlots; ++i) {
		if (rt->resp[i].used && !rt->resp[i].done &&
		    baldur_cdsp_ctx_matches(rsp.ctx, rt->resp[i].wantCtx)) {
			rt->resp[i].rsp  = rsp;
			__atomic_store_n(&rt->resp[i].earlyHint, rsp.is_early_wakeup, __ATOMIC_RELEASE);
			__atomic_store_n(&rt->resp[i].done, !rsp.is_early_wakeup, __ATOMIC_RELEASE);
			IOLockWakeup(rt->lock, &rt->resp[i], false);
			break;
		}
	}
	IOLockUnlock(rt->lock);
}

void serviceSmp2p(CdspRuntime *rt)
{
	if (!rt->p2p.in) {
		volatile uint8_t *in = findSmemItem(rt, BALDUR_CDSP_SMP2P_IN_ITEM, nullptr);
		if (!in) return;
		rt->p2p.in = reinterpret_cast<volatile uint32_t *>(in);
	}
	uint32_t value = 0U, changed = 0U;
	if (qcom_smp2p_service(&rt->p2p, "slave-kernel", &value, &changed)) {
		kickCdspSmp2p(rt);
	}
	__atomic_store_n(&rt->slaveBits, value, __ATOMIC_RELEASE);
	if (changed & value & kSmp2pFatal) {
		readCrashReason(rt);
	}
	if ((value & kSmp2pHandover) && !rt->handedOver) {
		rt->handedOver = true;
		(void)baldur_rpmh_vote_cdsp_proxy(false);
		baldur_boot_log("BALDUR-CDSP: SMP2P HANDOVER -> dropped proxy nsp.lvl\n");
	}
}

// Both filenames select the same registered image for reads and DMA opens.
static int reverseImageIndex(const char *path)
{
	const char *base = path;
	for (const char *p = path; *p; ++p) {
		if (*p == '/') base = p + 1;
	}
	if (strcmp(base, "libbaldur_htp_skel.so") == 0 ||
	    strcmp(base, "libqcom_htp_skel.so") == 0) return 0;
	if (strcmp(base, "libggml-htp-v73.so") == 0) return 1;
	return -1;
}

int reverseLookup(void *opaque, const char *path, uint8_t **data, uint32_t *len)
{
	auto *r = static_cast<CdspReverse *>(opaque);
	if (!r || !path || !data || !len) return -1;
	const int idx = reverseImageIndex(path);
	if (idx < 0) return -1;
	if (!r->images[idx].data) return -1;
	*data = r->images[idx].data;
	*len  = r->images[idx].len;
	return 0;
}

int reverseOpenFd(void *opaque, const char *path, int32_t *outFd, int32_t *outLen)
{
	auto *r = static_cast<CdspReverse *>(opaque);
	if (!r || !path || !outFd || !outLen) return -1;
	const int idx = reverseImageIndex(path);
	if (idx < 0) return -1;
	if (!r->images[idx].data || r->images[idx].dmaHandle == 0U) return -1;
	*outFd  = static_cast<int32_t>(r->images[idx].dmaHandle);
	*outLen = static_cast<int32_t>(r->images[idx].len);
	return 0;
}

int reverseStat(void *opaque, const char *path, int *isDir, uint64_t *size)
{
	uint8_t *data = nullptr;
	uint32_t len = 0U;
	if (reverseLookup(opaque, path, &data, &len) != 0) return -1;
	*isDir = 0;
	*size = len;
	return 0;
}

void reverseLog(void *, const char *op, const char *s, uint32_t a, uint32_t b)
{
	baldur_boot_log("BALDUR-CDSP: rev %s %s a=%u b=0x%x\n", op ? op : "?", s ? s : "", a, b);
}

void reverseDestroy(CdspReverse *r)
{
	if (!r) return;
	qcom_flis_shutdown(&r->fs);
	for (unsigned i = 0U; i < 2U; ++i) {
		if (r->images[i].data) {
			IOFreeData(r->images[i].data, r->images[i].len);
		}
	}
	if (r->heap) IOFreeData(r->heap, FLIS_HEAP_MIN_BYTES);
	IOFreeData(r, sizeof(*r));
}

int reverseLoad(CdspCachedImage &dst, const struct baldur_cdsp_image &src)
{
	if (src.len == 0U) return 0;
	if (!src.ptr || src.len > (64U << 20)) return -EINVAL;
	dst.data = static_cast<uint8_t *>(IOMallocData(src.len));
	if (!dst.data) return -ENOMEM;
	dst.len = src.len;
	if (copyin(static_cast<user_addr_t>(src.ptr), dst.data, dst.len) != 0) {
		IOFreeData(dst.data, dst.len);
		dst.data = nullptr;
		dst.len = 0U;
		return -EFAULT;
	}
	return 0;
}

int reversePrepare(CdspRuntime *rt, CdspReverse *r, uint32_t ctx, int32_t result, uint32_t len)
{
	if (len > FLIS_PREV_CAP) return -EINVAL;
	r->in[0] = ctx;
	r->in[1] = static_cast<uint32_t>(result);
	r->in[2] = len;
	r->in[3] = FLIS_IN_CAP;
	memset(r->out, 0, sizeof(r->out));

	struct baldur_cdsp_karg a[4] = {
		{ r->in, 16U, false, 0U, 0U },
		{ r->heap + FLIS_PREV_OFF, len, false, 0U, 0U },
		{ r->out, 16U, false, 0U, 0U },
		{ r->heap + FLIS_IN_OFF, FLIS_IN_CAP, false, 0U, 0U },
	};

	uint8_t *va = rt->arenaVa + BALDUR_CDSP_SLOT_SIZE;
	const uint64_t seq = __atomic_fetch_add(&rt->nextCtxSeq, 1ULL, __ATOMIC_RELAXED);
	const uint32_t sc = BALDUR_FRPC_SCALARS_MAKE(r->method, 2U, 2U);
	const int rc = baldur_cdsp_prepare_invoke(va, BALDUR_CDSP_LISTENER_IOVA, BALDUR_CDSP_SLOT_SIZE,
	                                          rt->cbReg, BALDUR_CDSP_PD_USER, r->owner->clientId,
	                                          seq, r->handle, sc, a, 4U, &r->plan);
	if (rc != 0) return rc;

	r->plan.msg.tid = r->owner->clientId + 0x10000; /* Dedicated listener thread ID in UserPD! */
	r->plan.msg.ctx = baldur_cdsp_make_ctx(seq, 2U, BALDUR_CDSP_PD_USER);
	cleanToPoc(va, r->plan.arena_used, false);
	__asm__ volatile("dsb sy" ::: "memory");

	r->pending   = true;
	r->inflight  = false;
	r->earlyWake = false;
	r->completed = false;
	return 0;
}

void reversePumpLocked(CdspRuntime *rt)
{
	CdspReverse *r = rt->reverse;
	if (!r || r->stopping) return;

	uint8_t *va = rt->arenaVa + BALDUR_CDSP_SLOT_SIZE;
	if (r->inflight && r->earlyWake) {
		auto *poll = reinterpret_cast<uint32_t *>(va + 40U * 4U + 384U);
		if (__atomic_load_n(poll, __ATOMIC_ACQUIRE) == 0xABBCCDDEU) {
			r->inflight = false;
			r->earlyWake = false;
			r->completed = true;
		}
	}

	/* INIT_RELEASE has returned. A final next2 (including an early-wake
	 * poll) may still complete, but it must never arm another request. */
	if (r->draining) {
		if (!r->inflight) IOLockWakeup(rt->lock, r, false);
		return;
	}
	if (r->completed) {
		r->completed = false;
		if (r->retval != 0) {
			baldur_boot_log("BALDUR-CDSP: next2 rv=0x%x\n", static_cast<unsigned>(r->retval));
			r->stopping = true;
			return;
		}
		cleanToPoc(va, r->plan.arena_used, true);
		struct baldur_cdsp_karg a[4] = {
			{ r->in, 16U, false, 0U, 0U },
			{ nullptr, 0U, false, 0U, 0U },
			{ r->out, 16U, false, 0U, 0U },
			{ r->heap + FLIS_IN_OFF, FLIS_IN_CAP, false, 0U, 0U },
		};
		baldur_cdsp_complete_invoke(va, &r->plan, r->plan.msg.sc, a, 4U);

		uint32_t replyLen = 0U;
		const uint32_t ctx = r->out[0];
		const uint32_t h   = r->out[1];
		const uint32_t sc  = r->out[2];
		const uint32_t len = r->out[3];
		int32_t result = FLIS_AEE_EBADPARM;
		if (len <= FLIS_IN_CAP && (sc & 0xFFU) == 0U) {
			result = qcom_flis_dispatch(&r->fs, r->heap, h, sc, len, &replyLen);
		}
		const uint32_t revN = __atomic_fetch_add(&rt->revCalls, 1U, __ATOMIC_RELAXED) + 1U;
		if (r->fs.calls <= 48U) {
			baldur_boot_log("BALDUR-CDSP: rev#%u ctx=0x%x h=0x%x sc=0x%08x in=%u -> res=0x%x out=%u\n",
			                revN, ctx, h, sc, len, static_cast<unsigned>(result), replyLen);
		}
		if (result != 0) replyLen = 0U;
		if (reversePrepare(rt, r, ctx, result, replyLen) != 0) {
			r->stopping = true;
			return;
		}
	}

	if (!r->pending || !rt->fastrpcCh || !rt->fastrpcCh->up) return;
	const int rc = qcom_glink_send(&rt->glink, rt->fastrpcCh, &r->plan.msg, sizeof(r->plan.msg));
	if (rc == QcomGlinkOk) {
		r->pending = false;
		r->inflight = true;
	} else if (rc != QcomGlinkAgain) {
		r->pending = false;
		r->stopping = true;
	}
}

void serviceGlink(CdspRuntime *rt)
{
	if (!rt->glinkStarted) return;
	if (!rt->glink.rx.data) {
		uint32_t rxSize = 0U;
		volatile uint8_t *rx = findSmemItem(rt, BALDUR_CDSP_GLINK_RX_ITEM, &rxSize);
		if (rx && rxSize > 0U) {
			qcom_glink_set_rx(&rt->glink, rx, rxSize);
		}
	}
	(void)qcom_glink_poll(&rt->glink);
	IOLockLock(rt->lock);
	reversePumpLocked(rt);
	if (__atomic_load_n(&rt->txPending, __ATOMIC_ACQUIRE) != 0U &&
	    rt->fastrpcCh && rt->fastrpcCh->up) {
		const int rc = qcom_glink_send(&rt->glink, rt->fastrpcCh, &rt->txMsg, sizeof(rt->txMsg));
		if (rc != QcomGlinkAgain) {
			__atomic_store_n(&rt->txPending, 0U, __ATOMIC_RELEASE);
		}
	}
	IOLockUnlock(rt->lock);
	(void)qcom_glink_poll(&rt->glink);
}

/* --- Split MDT firmware loader from read-only modem_a/b FAT16 --- */

void freeSplitBlob(SplitBlob &b)
{
	if (b.file) {
		sheng_fw_close(b.file);
		b.file = nullptr;
	}
	b.size = 0ULL;
}

int splitImageReadCb(void *ctx, uint64_t off, void *to, size_t len)
{
	auto *b = static_cast<SplitBlob *>(ctx);
	if (!b || !b->file) return -1;
	return sheng_fw_read(b->file, off, to, len);
}

int loadSplitFromModem(const char *baseName, SplitBlob &out)
{
	memset(&out, 0, sizeof(out));
	char path[96];
	snprintf(path, sizeof(path), "modem:%s", baseName);
	int rc = sheng_fw_open(path, &out.file, &out.size);
	if (rc != 0) {
		snprintf(path, sizeof(path), "/private/var/firmware/qcom/sm8550/sheng/%s.mbn", baseName);
		rc = sheng_fw_open(path, &out.file, &out.size);
	}
	if (rc != 0 || !out.file || out.size < 64ULL) {
		freeSplitBlob(out);
		return rc != 0 ? -rc : -ENOENT;
	}
	if (qcom_mdt_parse(&out.image, out.size, &splitImageReadCb, &out) != QcomMdtOk) {
		freeSplitBlob(out);
		return -EINVAL;
	}
	return 0;
}

int loadAndAuthPas(CdspRuntime *rt, uint32_t pasId, uint64_t regionBase, uint64_t regionSize,
                   SplitBlob &blob, const char *label)
{
	if (qcom_mdt_validate_region(&blob.image, regionBase, regionSize) != QcomMdtOk) {
		return -ERANGE;
	}
	/* Ensure carveout is outside XNU managed RAM (VM16K: step by PAGE_SIZE, shift by PAGE_SHIFT). */
	for (uint64_t pa = regionBase; pa < regionBase + regionSize; pa += PAGE_SIZE) {
		if (pmap_valid_page(static_cast<ppnum_t>(pa >> PAGE_SHIFT))) {
			return -EACCES;
		}
	}

	const uint64_t metaSize = qcom_mdt_metadata_size(&blob.image);
	const uint64_t span     = qcom_mdt_span(&blob.image);
	if (metaSize == 0U || metaSize > 0x40000U || span == 0U || span > regionSize) {
		return -EINVAL;
	}

	/* Allocate physically contiguous, 16 KiB-aligned metadata buffer for TZ PAS_INIT_IMAGE. */
	const size_t metaAlloc = static_cast<size_t>((metaSize + PAGE_SIZE - 1ULL) & ~(uint64_t)(PAGE_SIZE - 1ULL));
	const uint64_t mask32  = 0xFFFFFFFFULL & ~static_cast<uint64_t>(PAGE_MASK);
	IOBufferMemoryDescriptor *metaDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task,
	    static_cast<IOOptionBits>(kIODirectionInOut) |
	    static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
	    static_cast<IOOptionBits>(kIOMemoryMapperNone),
	    metaAlloc, mask32);
	if (!metaDesc || metaDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
		if (metaDesc) metaDesc->release();
		return -ENOMEM;
	}
	IOByteCount segLen = 0;
	const uint64_t metaPa = metaDesc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
	uint8_t *metaVa = static_cast<uint8_t *>(metaDesc->getBytesNoCopy());
	if (!metaPa || !metaVa || segLen < metaAlloc) {
		metaDesc->complete(kIODirectionInOut);
		metaDesc->release();
		return -ENOMEM;
	}
	if (qcom_mdt_metadata(&blob.image, &splitImageReadCb, &blob, metaVa, metaSize) != QcomMdtOk) {
		metaDesc->complete(kIODirectionInOut);
		metaDesc->release();
		return -EIO;
	}
	cleanToPoc(metaVa, metaAlloc, true);
	for (size_t off = 0U; off < metaAlloc; off += PAGE_SIZE) {
		pmap_set_cache_attributes(static_cast<ppnum_t>((metaPa + off) >> PAGE_SHIFT), VM_WIMG_WCOMB);
	}

	/* Call PAS_INIT_IMAGE: once invoked, TZ owns XPU lock on metaPa until AUTH_AND_RESET succeeds! */
	BaldurPasSmcResult res = {};
	BaldurPasScmStatus st = baldur_pas_init_image(&rt->scm, pasId, metaPa, &res);
	if (st != BaldurPasScmOk || res.x0 != 0) {
		baldur_boot_log("BALDUR-CDSP: %s PAS_INIT_IMAGE(%u) failed st=%d x0=%lld\n",
		                label, pasId, (int)st, (long long)res.x0);
		/* Intentionally retain metaDesc so XNU never faults on an XPU-locked page. */
		return -EIO;
	}

	st = baldur_pas_mem_setup(&rt->scm, pasId, regionBase, span, &res);
	if (st != BaldurPasScmOk || res.x0 != 0) {
		baldur_boot_log("BALDUR-CDSP: %s PAS_MEM_SETUP(%u) failed st=%d x0=%lld\n",
		                label, pasId, (int)st, (long long)res.x0);
		return -EIO;
	}

	/* Map carveout WC and load ELF segments with volatile copy/zero (NEVER bzero/memset!). */
	MmWin carv = {};
	if (!mapPhysWin(carv, regionBase, regionSize, kIOMapWriteCombineCache)) {
		return -ENOMEM;
	}
	uint8_t *stage = static_cast<uint8_t *>(IOMallocData(65536U));
	if (!stage) {
		unmapPhysWin(carv);
		return -ENOMEM;
	}
	bool loadOk = true;
	for (uint32_t i = 0U; i < blob.image.count; ++i) {
		const QcomMdtSegment &seg = blob.image.segment[i];
		if (!seg.load) continue;
		uint64_t off = 0ULL;
		if (qcom_mdt_place(&blob.image, i, regionBase, regionSize, &off) != QcomMdtOk ||
		    !baldur_cdsp_carveout_in_bounds(regionBase + off, seg.memory_size, regionBase, regionSize)) {
			loadOk = false;
			break;
		}
		uint64_t done = 0ULL;
		while (done < seg.file_size) {
			const size_t chunk = (seg.file_size - done > 65536ULL)
			    ? 65536U : static_cast<size_t>(seg.file_size - done);
			if (splitImageReadCb(&blob, seg.file_offset + done, stage, chunk) != 0) {
				loadOk = false;
				break;
			}
			baldur_cdsp_wc_copy(carv.va + off + done, stage, chunk);
			done += chunk;
		}
		if (!loadOk) break;
		if (seg.memory_size > seg.file_size) {
			baldur_cdsp_wc_zero(carv.va + off + seg.file_size,
			                    static_cast<size_t>(seg.memory_size - seg.file_size));
		}
	}
	IOFreeData(stage, 65536U);
	__asm__ volatile("dsb sy" ::: "memory");
	unmapPhysWin(carv);
	if (!loadOk) return -EIO;

	st = baldur_pas_auth_and_reset(&rt->scm, pasId, &res);
	if (st != BaldurPasScmOk || res.x0 != 0) {
		baldur_boot_log("BALDUR-CDSP: %s PAS_AUTH_AND_RESET(%u) failed st=%d x0=%lld\n",
		                label, pasId, (int)st, (long long)res.x0);
		return -EIO;
	}

	/* Auth succeeded: safe to restore cache attributes and release metadata buffer. */
	for (size_t off = 0U; off < metaAlloc; off += PAGE_SIZE) {
		pmap_set_cache_attributes(static_cast<ppnum_t>((metaPa + off) >> PAGE_SHIFT), VM_WIMG_USE_DEFAULT);
	}
	metaDesc->complete(kIODirectionInOut);
	metaDesc->release();
	baldur_boot_log("BALDUR-CDSP: %s PAS %u auth+reset OK (span=0x%llx calls=%u wq=%u)\n",
	                label, pasId, (unsigned long long)span, res.calls, res.waitq);
	return 0;
}

/* --- Apps-SMMU Stage-1 compute-cb@1 (reg=1, dma-coherent) --- */

inline uint64_t cdspSmmuLeafCoherent(uint64_t pa)
{
	return (pa & 0xFFFFFFFFF000ULL) | 3ULL | (1ULL << 2) | (1ULL << 6) |
	       (3ULL << 8) | (1ULL << 10) | (1ULL << 11) | (3ULL << 53);
}

bool smmuTlbSync(uintptr_t cbVa, uint32_t asid)
{
	__asm__ volatile("dsb sy" ::: "memory");
	wr32Abs(cbVa, 0x610U, asid & 0xFFFFU); /* CB_TLBIASID */
	wr32Abs(cbVa, 0x7F0U, 0U);             /* CB_TLBSYNC */
	for (unsigned i = 0U; i < 2000U; ++i) {
		if ((rd32Abs(cbVa, 0x7F4U) & 1U) == 0U) {
			__asm__ volatile("dsb sy" ::: "memory");
			return true;
		}
		IODelay(1);
	}
	return false;
}

bool mmuAllocPtPage(void *, uint64_t **va_out, uint64_t *pa_out, void **handle_out)
{
	const uint64_t mask36 = ((UINT64_C(1) << 36) - 1ULL) & ~static_cast<uint64_t>(PAGE_MASK);
	IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task,
	    static_cast<IOOptionBits>(kIODirectionInOut) |
	    static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
	    static_cast<IOOptionBits>(kIOMemoryMapperNone),
	    4096U, mask36);
	if (!d || d->prepare(kIODirectionInOut) != kIOReturnSuccess) {
		if (d) d->release();
		return false;
	}
	IOByteCount seg = 0;
	const uint64_t pa = d->getPhysicalSegment(0, &seg, kIOMemoryMapperNone);
	void *va = d->getBytesNoCopy();
	if (!pa || !va || (pa & 0xFFFULL) != 0ULL || seg < 4096U) {
		d->complete(kIODirectionInOut);
		d->release();
		return false;
	}
	*va_out = static_cast<uint64_t *>(va);
	*pa_out = pa;
	*handle_out = d;
	return true;
}

void mmuFreePtPage(void *, void *handle)
{
	if (!handle) return;
	auto *d = static_cast<IOBufferMemoryDescriptor *>(handle);
	d->complete(kIODirectionInOut);
	d->release();
}

void mmuCleanCache(void *, const void *va, size_t bytes)
{
	cleanToPoc(va, bytes, false);
}

bool mmuTlbSyncCb(void *ctx)
{
	auto *rt = static_cast<CdspRuntime *>(ctx);
	if (!rt || !rt->smmuArmed || !rt->cbVa || baldur_apps_smmu_lock()) return false;
	bool ok = smmuTlbSync(rt->cbVa, rt->cbBank & 0xFFFFU);
	baldur_apps_smmu_unlock();
	return ok;
}

int setupCdspSmmu(CdspRuntime *rt)
{
	if (!mapPhysWin(rt->smmuW, BALDUR_APPS_SMMU_PA, BALDUR_APPS_SMMU_SIZE, kIOMapInhibitCache)) {
		return -ENOMEM;
	}

	const uint64_t dataMask = ((1ULL << 36) - 1ULL) & ~static_cast<uint64_t>(PAGE_MASK);
	rt->arenaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task,
	    static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryMapperNone),
	    BALDUR_CDSP_ARENA_IOVA_SIZE, dataMask);
	if (!rt->arenaBuf || rt->arenaBuf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
		if (rt->arenaBuf) { rt->arenaBuf->release(); rt->arenaBuf = nullptr; }
		return -ENOMEM;
	}
	rt->arenaVa = static_cast<uint8_t *>(rt->arenaBuf->getBytesNoCopy());
	if (!rt->arenaVa) return -ENOMEM;
	bzero(rt->arenaVa, BALDUR_CDSP_ARENA_IOVA_SIZE);

	/* 3 x 4 KiB contiguous static page-table pages: L1, L2_static, L3_arena ([0x60000000, 0x60080000)). */
	constexpr size_t kPtBytes = 3U * 4096U;
	const uint64_t mask36 = ((UINT64_C(1) << 36) - 1ULL) & ~static_cast<uint64_t>(PAGE_MASK);
	rt->ptBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task,
	    static_cast<IOOptionBits>(kIODirectionInOut) |
	    static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
	    static_cast<IOOptionBits>(kIOMemoryMapperNone),
	    kPtBytes, mask36);
	if (!rt->ptBuf || rt->ptBuf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
		if (rt->ptBuf) { rt->ptBuf->release(); rt->ptBuf = nullptr; }
		return -ENOMEM;
	}
	IOByteCount ptSeg = 0;
	rt->ptPa = rt->ptBuf->getPhysicalSegment(0, &ptSeg, kIOMemoryMapperNone);
	rt->ptVa = reinterpret_cast<uintptr_t>(rt->ptBuf->getBytesNoCopy());
	if (!rt->ptPa || !rt->ptVa || (rt->ptPa & 0xFFFULL) != 0ULL || ptSeg < kPtBytes) {
		return -ENOMEM;
	}
	bzero(reinterpret_cast<void *>(rt->ptVa), kPtBytes);
	auto *l1      = reinterpret_cast<uint64_t *>(rt->ptVa + 0U * 4096U);
	auto *l2_static    = reinterpret_cast<uint64_t *>(rt->ptVa + 1U * 4096U);
	auto *l3Arena = reinterpret_cast<uint64_t *>(rt->ptVa + 2U * 4096U);

	l1[BALDUR_CDSP_ARENA_IOVA_BASE >> 30] = (rt->ptPa + 1ULL * 4096ULL) | 3ULL;
	const uint32_t l2ArenaIdx = (BALDUR_CDSP_ARENA_IOVA_BASE >> 21) & 0x1FFU;
	l2_static[l2ArenaIdx] = (rt->ptPa + 2ULL * 4096ULL) | 3ULL;

	constexpr uint32_t kArenaPages = BALDUR_CDSP_ARENA_IOVA_SIZE / 4096U;
	uint32_t pageIdx = 0U;
	uint64_t off = 0ULL;
	while (off < BALDUR_CDSP_ARENA_IOVA_SIZE && pageIdx < kArenaPages) {
		IOByteCount segLen = 0;
		const uint64_t pa = rt->arenaBuf->getPhysicalSegment(static_cast<IOByteCount>(off), &segLen, kIOMemoryMapperNone);
		if (!pa || (pa & 0xFFFULL) != 0ULL || segLen < 4096U) return -EFAULT;
		const uint64_t rem = BALDUR_CDSP_ARENA_IOVA_SIZE - off;
		const uint64_t take = ((uint64_t)segLen < rem ? (uint64_t)segLen : rem) & ~0xFFFULL;
		for (uint64_t p = 0ULL; p < take && pageIdx < kArenaPages; p += 4096ULL, ++pageIdx) {
			l3Arena[pageIdx] = cdspSmmuLeafCoherent(pa + p);
		}
		off += take;
	}
	if (pageIdx != kArenaPages) return -EFAULT;
	cleanToPoc(rt->arenaVa, BALDUR_CDSP_ARENA_IOVA_SIZE, false);
	cleanToPoc(reinterpret_cast<const void *>(rt->ptVa), kPtBytes, false);

	if (baldur_apps_smmu_lock() != 0) return -EBUSY;

	const uintptr_t smmuVa = reinterpret_cast<uintptr_t>(rt->smmuW.va);
	const uint32_t id0 = rd32Abs(smmuVa, 0x20U);
	const uint32_t id1 = rd32Abs(smmuVa, 0x24U);
	const uint32_t id2 = rd32Abs(smmuVa, 0x28U);
	const uint32_t nsmr = id0 & 0xFFU;
	const uint32_t ncb  = id1 & 0xFFU;
	const uint32_t page = (id1 & (1U << 31)) ? 0x10000U : 0x1000U;
	const uint32_t numpage = 1U << (((id1 >> 28) & 7U) + 1U);
	if ((id1 >> 31) != 0U || nsmr == 0U || nsmr > 128U || ncb < 8U || ncb > 128U ||
	    numpage > 128U || (uint64_t)(numpage + ncb) * page > BALDUR_APPS_SMMU_SIZE) {
		baldur_apps_smmu_unlock();
		return -ENODEV;
	}

	uint32_t smrs[128] = {}, s2crs[128] = {}, sctlrs[128] = {};
	const uint32_t scan = nsmr;
	for (uint32_t i = 0U; i < scan; ++i) {
		smrs[i]  = rd32Abs(smmuVa, 0x800U + 4U * i);
		s2crs[i] = rd32Abs(smmuVa, 0xC00U + 4U * i);
	}
	for (uint32_t b = 0U; b < ncb; ++b) {
		sctlrs[b] = rd32Abs(smmuVa, (numpage + b) * page);
	}

	const uint32_t bank = baldur_dpu_pick_free_bank(smrs, s2crs, scan, sctlrs, ncb);
	if (bank >= ncb) {
		baldur_apps_smmu_unlock();
		return -ENOSPC;
	}

	struct SidSpec { uint16_t sid; uint16_t mask; };
	static const SidSpec kCb1Sids[BALDUR_CDSP_CB1_SID_COUNT] = {
		{ BALDUR_CDSP_CB1_SID0, BALDUR_CDSP_CB1_MASK0 },
		{ BALDUR_CDSP_CB1_SID1, BALDUR_CDSP_CB1_MASK1 },
		{ BALDUR_CDSP_CB1_SID2, BALDUR_CDSP_CB1_MASK2 },
	};
	bool claimed[128] = {};
	uint32_t chosenSmr[BALDUR_CDSP_CB1_SID_COUNT];
	for (unsigned k = 0U; k < BALDUR_CDSP_CB1_SID_COUNT; ++k) chosenSmr[k] = ~0U;
	for (unsigned k = 0U; k < BALDUR_CDSP_CB1_SID_COUNT; ++k) {
		uint32_t exact = ~0U;
		for (uint32_t i = 0U; i < scan; ++i) {
			if ((smrs[i] >> 31) == 0U) continue;
			const uint32_t eMask = (smrs[i] >> 16) & 0x7FFFU;
			const uint32_t eSid  = smrs[i] & 0x7FFFU;
			if ((((uint32_t)kCb1Sids[k].sid ^ eSid) & ~(eMask | (uint32_t)kCb1Sids[k].mask) & 0x7FFFU) == 0U) {
				if (eSid == kCb1Sids[k].sid && eMask == kCb1Sids[k].mask && exact == ~0U) {
					exact = i;
				} else {
					baldur_apps_smmu_unlock();
					return -EBUSY;
				}
			}
		}
		if (exact != ~0U) {
			if (claimed[exact] || ((s2crs[exact] >> 16) & 3U) == 0U) {
				baldur_apps_smmu_unlock();
				return -EBUSY;
			}
			chosenSmr[k] = exact;
			claimed[exact] = true;
		} else {
			uint32_t freeIdx = ~0U;
			for (uint32_t i = scan; i > 0U; --i) {
				const uint32_t idx = i - 1U;
				if (!claimed[idx] && (smrs[idx] >> 31) == 0U) {
					freeIdx = idx;
					break;
				}
			}
			if (freeIdx == ~0U) {
				baldur_apps_smmu_unlock();
				return -ENOSPC;
			}
			chosenSmr[k] = freeIdx;
			claimed[freeIdx] = true;
		}
	}

	const uintptr_t cbVa = smmuVa + static_cast<uintptr_t>(numpage + bank) * page;
	const uint32_t oasCode = (id2 >> 4) & 7U;
	const uint32_t tcr2Val = BALDUR_DPU_SMMU_TCR2_PA(oasCode <= 5U ? oasCode : 2U);
	const uint32_t asid = bank & 0xFFFFU;

	wr32Abs(smmuVa, 0x1800U + 4U * bank, BALDUR_DPU_SMMU_CBA2R_VA64);
	wr32Abs(smmuVa, 0x1000U + 4U * bank, BALDUR_DPU_SMMU_CBAR_S1_BYP);
	wr32Abs(cbVa, 0x10U, tcr2Val);
	wr32Abs(cbVa, 0x30U, BALDUR_DPU_SMMU_TCR_64GB);
	wr32Abs(cbVa, 0x20U, static_cast<uint32_t>(rt->ptPa & 0xFFFFFFFFULL));
	wr32Abs(cbVa, 0x24U, static_cast<uint32_t>(rt->ptPa >> 32) | (asid << 16));
	wr32Abs(cbVa, 0x28U, 0U);
	wr32Abs(cbVa, 0x2CU, 0U);
	wr32Abs(cbVa, 0x38U, BALDUR_DPU_SMMU_MAIR0);
	wr32Abs(cbVa, 0x3CU, 0U);
	if (!smmuTlbSync(cbVa, asid)) {
		wr32Abs(cbVa, 0x20U, 0U);
		wr32Abs(cbVa, 0x24U, 0U);
		baldur_apps_smmu_unlock();
		return -ETIMEDOUT;
	}
	wr32Abs(cbVa, 0x58U, rd32Abs(cbVa, 0x58U));
	wr32Abs(cbVa, 0x00U, BALDUR_DPU_SMMU_SCTLR_ON);
	if ((rd32Abs(cbVa, 0x00U) & 1U) == 0U) {
		wr32Abs(cbVa, 0x00U, 0U);
		baldur_apps_smmu_unlock();
		return -EIO;
	}

	bool smrOk = true;
	for (unsigned k = 0U; k < BALDUR_CDSP_CB1_SID_COUNT; ++k) {
		const uint32_t idx = chosenSmr[k];
		rt->smrIdx[k]   = idx;
		rt->oldSmr[k]   = smrs[idx];
		rt->oldS2cr[k]  = s2crs[idx];
		rt->smrSaved[k] = true;
		const uint32_t wantS2cr = bank & 0xFFU;
		const uint32_t wantSmr  = (1U << 31) | ((uint32_t)kCb1Sids[k].mask << 16) | (uint32_t)kCb1Sids[k].sid;
		wr32Abs(smmuVa, 0xC00U + 4U * idx, wantS2cr);
		wr32Abs(smmuVa, 0x800U + 4U * idx, wantSmr);
		if ((rd32Abs(smmuVa, 0xC00U + 4U * idx) & 0x300FFU) != wantS2cr ||
		    rd32Abs(smmuVa, 0x800U + 4U * idx) != wantSmr) {
			smrOk = false;
			break;
		}
	}
	if (!smrOk) {
		for (unsigned k = 0U; k < BALDUR_CDSP_CB1_SID_COUNT; ++k) {
			if (!rt->smrSaved[k]) continue;
			wr32Abs(smmuVa, 0x800U + 4U * rt->smrIdx[k], rt->oldSmr[k]);
			wr32Abs(smmuVa, 0xC00U + 4U * rt->smrIdx[k], rt->oldS2cr[k]);
			rt->smrSaved[k] = false;
		}
		wr32Abs(cbVa, 0x00U, 0U);
		(void)smmuTlbSync(cbVa, asid);
		baldur_apps_smmu_unlock();
		return -EIO;
	}

	rt->cbBank    = bank;
	rt->cbReg     = BALDUR_CDSP_CB1_REG;
	rt->cbVa      = cbVa;
	rt->smmuArmed = true;
	baldur_apps_smmu_unlock();

	struct baldur_cdsp_mmu_ops mops = {
		rt, mmuAllocPtPage, mmuFreePtPage, mmuCleanCache, mmuTlbSyncCb
	};
	rt->mmuInited = baldur_cdsp_mmu_init(&rt->mmu, &mops, l1, l2_static);
	baldur_boot_log("BALDUR-CDSP: Apps-SMMU compute-cb@%u ready bank=%u smr=%u,%u,%u\n",
	                rt->cbReg, rt->cbBank, rt->smrIdx[0], rt->smrIdx[1], rt->smrIdx[2]);
	return rt->mmuInited ? 0 : -ENOMEM;
}

/* --- Synchronous FastRPC exchange over GLINK --- */

// Read only after startup publishes a live context bank. Both status
// interfaces share the same locked snapshot, including timeout diagnostics.
static void refreshCdspFaultsLocked(CdspRuntime *rt)
{
	if (baldur_cdsp_ready() && rt->smmuArmed && rt->smmuW.va && rt->cbVa) {
		rt->smmuGfsr = rd32Abs(reinterpret_cast<uintptr_t>(rt->smmuW.va), 0x48U);
		rt->smmuCbfsr = rd32Abs(rt->cbVa, 0x58U);
	}
}

static uint32_t gCdspSpinUs = 0U;
static constexpr uint32_t kCdspSpinUsMax = 2000U;

int cdspInvokeRaw(CdspRuntime *rt, uint32_t pd, int32_t clientId,
                  uint32_t handle, uint32_t sc,
                  struct baldur_cdsp_karg *args, uint32_t nbufs,
                  uint32_t timeoutMs, int32_t *dspRvOut)
{
	if (!rt || !rt->smmuArmed || __atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE) == 0U) {
		return -ENXIO;
	}
	if (timeoutMs == 0U) timeoutMs = 5000U;

	IOLockLock(rt->rpcLock);
	IOLockLock(rt->lock);
	const bool poisoned = rt->mmu.sync_failed;
	IOLockUnlock(rt->lock);
	if (poisoned || __atomic_load_n(&rt->stage, __ATOMIC_ACQUIRE) == kStageFailed ||
	    !__atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE) ||
	    (__atomic_load_n(&rt->slaveBits, __ATOMIC_ACQUIRE) & kSmp2pFatal)) {
		IOLockUnlock(rt->rpcLock);
		return -EIO;
	}

	const uint64_t seq = __atomic_fetch_add(&rt->nextCtxSeq, 1ULL, __ATOMIC_RELAXED);
	struct baldur_cdsp_invoke_plan plan = {};
	int rc = baldur_cdsp_prepare_invoke(rt->arenaVa, BALDUR_CDSP_ARENA_IOVA_BASE,
	                                    BALDUR_CDSP_SLOT_SIZE,
	                                    rt->cbReg, pd, clientId, seq, handle, sc,
	                                    args, nbufs, &plan);
	if (rc != 0) {
		IOLockUnlock(rt->rpcLock);
		return -EINVAL;
	}

	/* Clean metadata + inline args to PoC (coherent WBWA, defensive clean for safety). */
	cleanToPoc(rt->arenaVa, plan.arena_used, false);
	__asm__ volatile("dsb sy" ::: "memory");

	/* Reserve a response slot before queuing GLINK TX. */
	int slot = -1;
	IOLockLock(rt->lock);
	for (uint32_t i = 0U; i < kMaxRespSlots; ++i) {
		if (!rt->resp[i].used) {
			rt->resp[i].used    = true;
			rt->resp[i].done    = false;
			rt->resp[i].earlyHint = false;
			rt->resp[i].wantCtx = plan.msg.ctx;
			memset(&rt->resp[i].rsp, 0, sizeof(rt->resp[i].rsp));
			slot = static_cast<int>(i);
			break;
		}
	}
	if (slot >= 0) {
		rt->txMsg = plan.msg;
		__atomic_store_n(&rt->txPending, 1U, __ATOMIC_RELEASE);
	}
	IOLockUnlock(rt->lock);

	if (slot < 0) {
		IOLockUnlock(rt->rpcLock);
		return -EBUSY;
	}

	wakeWorker(rt, kEvSend);

	/* Short bounded spin-poll avoids XNU thread sleep/wakeup for fast HVX ops.
	 * Runtime-tunable via sysctl hw.qcom_cdsp_spin_us (0..2000 us, 0 = sleep). */
	uint64_t dl = 0ULL;
	clock_interval_to_deadline(timeoutMs, NSEC_PER_MSEC, &dl);
	auto &resp = rt->resp[slot];
	auto *poll = reinterpret_cast<uint32_t *>(rt->arenaVa + 40U * nbufs + 384U);
	const uint32_t spinUs = __atomic_load_n(&gCdspSpinUs, __ATOMIC_RELAXED);
	if (spinUs > 0U) {
		uint64_t spinDl = 0ULL;
		clock_interval_to_deadline(spinUs, NSEC_PER_USEC, &spinDl);
		if (spinDl > dl) spinDl = dl;
		while (mach_absolute_time() < spinDl) {
			if (__atomic_load_n(&resp.done, __ATOMIC_ACQUIRE)) break;
			if (__atomic_load_n(&resp.earlyHint, __ATOMIC_ACQUIRE) &&
			    __atomic_load_n(poll, __ATOMIC_ACQUIRE) == 0xABBCCDDEU) break;
			__asm__ volatile("yield" ::: "memory");
		}
	}

	bool got = false;
	struct baldur_fastrpc_rsp rsp = {};
	IOLockLock(rt->lock);
	while (!__atomic_load_n(&resp.done, __ATOMIC_ACQUIRE)) {
		uint64_t until = dl;
		if (__atomic_load_n(&resp.earlyHint, __ATOMIC_ACQUIRE)) {
			if (__atomic_load_n(poll, __ATOMIC_ACQUIRE) == 0xABBCCDDEU) {
				__atomic_store_n(&resp.done, true, __ATOMIC_RELEASE);
				break;
			}
			clock_interval_to_deadline(spinUs ? 200U : 1000U, NSEC_PER_USEC, &until);
			if (until > dl) until = dl;
		}
		if (mach_absolute_time() >= dl) break;
		(void)IOLockSleepDeadline(rt->lock, &resp, until, THREAD_UNINT);
	}
	got = __atomic_load_n(&resp.done, __ATOMIC_ACQUIRE);
	if (got) rsp = resp.rsp;
	resp.used = false;
	__atomic_store_n(&resp.done, false, __ATOMIC_RELEASE);
	if (!got) {
		__atomic_store_n(&rt->txPending, 0U, __ATOMIC_RELEASE);
		refreshCdspFaultsLocked(rt);
		rt->mmu.sync_failed = true; /* DSP may still own the arena and DMA pages. */
	}
	IOLockUnlock(rt->lock);

	if (!got) {
		baldur_boot_log("BALDUR-CDSP: invoke timeout handle=%u sc=0x%08x pid=%d tid=%d rev=%u\n",
		                handle, sc, plan.msg.pid, plan.msg.tid,
		                __atomic_load_n(&rt->revCalls, __ATOMIC_RELAXED));
		__atomic_fetch_add(&rt->invokeErr, 1U, __ATOMIC_RELAXED);
		IOLockUnlock(rt->rpcLock);
		return -ETIMEDOUT;
	}

	if (dspRvOut) *dspRvOut = rsp.retval;
	if (rsp.retval == 0) {
		cleanToPoc(rt->arenaVa, plan.arena_used, true);
		baldur_cdsp_complete_invoke(rt->arenaVa, &plan, sc, args, nbufs);
		__atomic_fetch_add(&rt->invokeOk, 1U, __ATOMIC_RELAXED);
	} else {
		__atomic_fetch_add(&rt->invokeErr, 1U, __ATOMIC_RELAXED);
	}
	IOLockUnlock(rt->rpcLock);
	return 0;
}

int queryInfo(CdspRuntime *rt, uint32_t pd, int32_t id, uint32_t *attrs, int32_t *rv)
{
	uint32_t wire[256] = {}, count = 255U;
	baldur_cdsp_karg a[] = {
		{ &count, 4U, false, 0U, 0U },
		{ wire + 1, 255U * 4U, false, 0U, 0U }
	};
	int rc = cdspInvokeRaw(rt, pd, id, BALDUR_FRPC_HDL_DSP_UTILS,
	                       BALDUR_FRPC_SC_DSP_GET_INFO, a, 2U, 3000U, rv);
	if (rc || *rv) return rc;
	if (!wire[6]) return -EPROTO;
	memcpy(attrs, wire, sizeof(rt->dspAttrs));
	return 0;
}

/* --- Main CDSP worker thread: cold-boot PAS 37+18 -> GLINK -> self-test -> event loop --- */

void cdspWorkerThread(void *arg, wait_result_t)
{
	auto *rt = static_cast<CdspRuntime *>(arg);
	if (!rt) return;

	/* Wait for the sheng A740 HFI and the shared ADSP transport before PAS. */
	for (unsigned w = 0U; !sheng_gpu_hfi_ready() || baldur_adsp_boot_state() != 2U; ++w) {
		if (w >= 200U) {
			setFail(rt, kStageOff, -ETIMEDOUT,
			    !sheng_gpu_hfi_ready() ? "A740 HFI not ready" : "ADSP not ready");
			return;
		}
		IOSleep(100);
	}

	__atomic_store_n(&rt->stage, kStageLoadingFw, __ATOMIC_RELEASE);
	baldur_boot_log("BALDUR-CDSP: loading cdsp_dtb & cdsp split MDT from modem FAT16...\n");
	SplitBlob dtbBlob = {}, cdspBlob = {};
	int rc = loadSplitFromModem("cdsp_dtb", dtbBlob);
	if (rc != 0) {
		setFail(rt, kStageLoadingFw, rc, "load cdsp_dtb.mdt failed");
		return;
	}
	rc = loadSplitFromModem("cdsp", cdspBlob);
	if (rc != 0) {
		freeSplitBlob(dtbBlob);
		setFail(rt, kStageLoadingFw, rc, "load cdsp.mdt failed");
		return;
	}

	__atomic_store_n(&rt->stage, kStageSmemIpc, __ATOMIC_RELEASE);
	if (!mapPhysWin(rt->smemW, BALDUR_SMEM_PA, BALDUR_SMEM_SIZE, kIOMapWriteCombineCache) ||
	    !mapPhysWin(rt->mutexW, BALDUR_TCSR_MUTEX3_PA, 0x1000ULL, kIOMapInhibitCache)) {
		freeSplitBlob(cdspBlob);
		freeSplitBlob(dtbBlob);
		setFail(rt, kStageSmemIpc, -ENOMEM, "map SMEM/TCSR failed");
		return;
	}
	rt->smem.base = rt->smemW.va;
	rt->smem.size = static_cast<uint32_t>(BALDUR_SMEM_SIZE);
	if (qcom_smem_partition(&rt->smem, QCOM_SMEM_HOST_APPS, BALDUR_CDSP_SMEM_PID, &rt->part) != QcomSmemOk) {
		freeSplitBlob(cdspBlob);
		freeSplitBlob(dtbBlob);
		setFail(rt, kStageSmemIpc, -ENOENT, "SMEM partition (0,5) missing");
		return;
	}

	rc = allocSmemItem(rt, BALDUR_CDSP_SMP2P_OUT_ITEM, QCOM_SMP2P_ITEM_BYTES);
	volatile uint8_t *smpOut = (rc == 0) ? findSmemItem(rt, BALDUR_CDSP_SMP2P_OUT_ITEM, nullptr) : nullptr;
	if (rc != 0 || !smpOut) {
		freeSplitBlob(cdspBlob);
		freeSplitBlob(dtbBlob);
		setFail(rt, kStageSmemIpc, rc ? rc : -ENOMEM, "SMEM SMP2P 432 alloc failed");
		return;
	}
	qcom_smp2p_init_out(&rt->p2p, reinterpret_cast<volatile uint32_t *>(smpOut),
	                    QCOM_SMEM_HOST_APPS, BALDUR_CDSP_SMEM_PID);
	(void)qcom_smp2p_add_entry(&rt->p2p, "master-kernel");
	(void)qcom_smp2p_add_entry(&rt->p2p, "rdbg");

	/* Register CDSP doorbells on shared IPCC SPI 246 (coexists with ADSP!). */
	rc = baldur_ipcc_register(QCOM_IPCC_CLIENT_CDSP, QCOM_IPCC_SIGNAL_SMP2P, &cdspIpccDispatch, rt);
	if (rc == 0) {
		rc = baldur_ipcc_register(QCOM_IPCC_CLIENT_CDSP, QCOM_IPCC_SIGNAL_GLINK_QMP, &cdspIpccDispatch, rt);
	}
	if (rc != 0) {
		freeSplitBlob(cdspBlob);
		freeSplitBlob(dtbBlob);
		setFail(rt, kStageSmemIpc, rc, "shared IPCC register failed");
		return;
	}
	rt->ipccReg = true;
	kickCdspSmp2p(rt);

	/* Best-effort AOSS QMP load_state + required proxy RPMh vote (cx/mxc/nsp/xo). */
	const int qmpRc = baldur_aoss_qmp_send_msg("{class: image, res: load_state, name: cdsp, val: on}", 1000U);
	baldur_boot_log("BALDUR-CDSP: AOSS QMP load_state rc=%d\n", qmpRc);

	rc = baldur_rpmh_vote_cdsp_proxy(true);
	if (rc != 0) {
		freeSplitBlob(cdspBlob);
		freeSplitBlob(dtbBlob);
		setFail(rt, kStageSmemIpc, rc, "RPMh proxy vote failed");
		return;
	}

	/* Authenticate & boot CDSP DTB (PAS 37) then CDSP ELF (PAS 18). */
	__atomic_store_n(&rt->stage, kStageAuthDtb, __ATOMIC_RELEASE);
	rc = loadAndAuthPas(rt, BALDUR_CDSP_DTB_PAS_ID, BALDUR_CDSP_DTB_PA, BALDUR_CDSP_DTB_SIZE, dtbBlob, "cdsp_dtb");
	freeSplitBlob(dtbBlob);
	if (rc != 0) {
		freeSplitBlob(cdspBlob);
		(void)baldur_rpmh_vote_cdsp_proxy(false);
		setFail(rt, kStageAuthDtb, rc, "PAS 37 cdsp_dtb auth failed");
		return;
	}

	__atomic_store_n(&rt->stage, kStageAuthCdsp, __ATOMIC_RELEASE);
	rc = loadAndAuthPas(rt, BALDUR_CDSP_PAS_ID, BALDUR_CDSP_PA, BALDUR_CDSP_SIZE, cdspBlob, "cdsp");
	freeSplitBlob(cdspBlob);
	if (rc != 0) {
		(void)baldur_rpmh_vote_cdsp_proxy(false);
		setFail(rt, kStageAuthCdsp, rc, "PAS 18 cdsp auth failed");
		return;
	}

	/* Wait up to 10 s for SMP2P READY (bit 1) & HANDOVER (bit 2). */
	__atomic_store_n(&rt->stage, kStageWaitReady, __ATOMIC_RELEASE);
	uint64_t readyDl = 0ULL;
	clock_interval_to_deadline(10000U, NSEC_PER_MSEC, &readyDl);
	bool ready = false;
	while (mach_absolute_time() < readyDl) {
		serviceSmp2p(rt);
		const uint32_t sb = __atomic_load_n(&rt->slaveBits, __ATOMIC_ACQUIRE);
		if (sb & kSmp2pFatal) break;
		if (sb & kSmp2pReady) {
			ready = true;
			break;
		}
		(void)waitEvents(rt, 50U);
	}
	if (!ready) {
		uint32_t inAt = 0U, inSz = 0U, outAt = 0U, outSz = 0U;
		const int rcIn = qcom_smem_find(&rt->smem, &rt->part, BALDUR_CDSP_SMP2P_IN_ITEM, &inAt, &inSz);
		const int rcOut = qcom_smem_find(&rt->smem, &rt->part, BALDUR_CDSP_SMP2P_OUT_ITEM, &outAt, &outSz);
		uint32_t h0 = 0U, h1 = 0U, h2 = 0U, h3 = 0U, h4 = 0U;
		if (rcIn == QcomSmemOk && inSz >= 20U) {
			volatile const uint32_t *inW = reinterpret_cast<volatile const uint32_t *>(rt->smemW.va + inAt);
			h0 = inW[0]; h1 = inW[1]; h2 = inW[2]; h3 = inW[3]; h4 = inW[4];
		}
		uint32_t hubIrqs = 0U, hubUnh = 0U, hubStorm = 0U;
		baldur_ipcc_get_stats(&hubIrqs, &hubUnh, &hubStorm);
		baldur_boot_log("BALDUR-CDSP: Stage 5 timeout slave=0x%x ipcc=%u hub=%u/%u/%u "
		                "part=0x%x/0x%x smem432=(%d,%u) smem94=(%d,%u:%08x,%08x,%08x,%08x,%08x)\n",
		                __atomic_load_n(&rt->slaveBits, __ATOMIC_ACQUIRE),
		                __atomic_load_n(&rt->ipccIrqs, __ATOMIC_RELAXED),
		                hubIrqs, hubUnh, hubStorm,
		                rt->part.offset, rt->part.size, rcOut, outSz,
		                rcIn, inSz, h0, h1, h2, h3, h4);
		const bool hasCrash = readCrashReason(rt);
		(void)baldur_rpmh_vote_cdsp_proxy(false);
		setFail(rt, kStageWaitReady, -ETIMEDOUT,
		        hasCrash ? nullptr : "SMP2P READY timeout");
		return;
	}
	baldur_boot_log("BALDUR-CDSP: Hexagon HTP v73 SMP2P READY! slave=0x%x\n",
	                __atomic_load_n(&rt->slaveBits, __ATOMIC_ACQUIRE));

	/* Configure Apps-SMMU compute-cb@1 (reg=1, coherent WBWA). */
	__atomic_store_n(&rt->stage, kStageSmmu, __ATOMIC_RELEASE);
	rc = setupCdspSmmu(rt);
	if (rc != 0) {
		setFail(rt, kStageSmmu, rc, "Apps-SMMU compute-cb@1 failed");
		return;
	}

	/* Start SMEM GLINK on partition (0, 5) and register "fastrpcglink-apps-dsp". */
	__atomic_store_n(&rt->stage, kStageGlink, __ATOMIC_RELEASE);
	rc = allocSmemItem(rt, BALDUR_CDSP_GLINK_DESC_ITEM, 32U);
	if (rc == 0) rc = allocSmemItem(rt, BALDUR_CDSP_GLINK_TX_ITEM, kGlinkTxSize);
	uint32_t dl = 0, tl = 0;
	auto *descVa = rc ? nullptr : findSmemItem(rt, BALDUR_CDSP_GLINK_DESC_ITEM, &dl);
	auto *txVa = rc ? nullptr : findSmemItem(rt, BALDUR_CDSP_GLINK_TX_ITEM, &tl);
	if (rc || !descVa || !txVa || dl != 32U || tl != kGlinkTxSize) {
		setFail(rt, kStageGlink, rc ? rc : -EINVAL, "GLINK SMEM descriptor/TX");
		return;
	}
	volatile uint32_t *desc32 = reinterpret_cast<volatile uint32_t *>(descVa);
	QcomGlinkFifo txFifo = { &desc32[1], &desc32[0], txVa, kGlinkTxSize };
	QcomGlinkFifo rxFifo = { &desc32[3], &desc32[2], nullptr, 0U };
	qcom_glink_init(&rt->glink, txFifo, rxFifo, &kickCdspGlink, rt);
	static const QcomGlinkClient kFastrpcCli = { &onFastrpcState, &onFastrpcReceive };
	rt->fastrpcCh = qcom_glink_channel(&rt->glink, "fastrpcglink-apps-dsp",
	                                   kGlinkIntentSz, kGlinkIntentCnt, rt->glinkIntents,
	                                   &kFastrpcCli, rt, 0 /* answer CDSP OPEN */);
	if (!rt->fastrpcCh) { setFail(rt, kStageGlink, -EINVAL, "GLINK channel"); return; }
	rt->glinkStarted = true;
	kickCdspGlink(rt);

	uint64_t glinkDl = 0ULL;
	clock_interval_to_deadline(5000U, NSEC_PER_MSEC, &glinkDl);
	while (mach_absolute_time() < glinkDl && __atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE) == 0U) {
		serviceSmp2p(rt);
		serviceGlink(rt);
		if (__atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE) != 0U) break;
		(void)waitEvents(rt, 20U);
	}
	if (__atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE) == 0U) {
		baldur_boot_log("BALDUR-CDSP: rxLen=%u broken=%u ver=%u open=%u ack=%u unknown=%s\n",
		    rt->glink.rx.length, rt->glink.broken, rt->glink.version_agreed,
		    rt->fastrpcCh->remote_open, rt->fastrpcCh->open_acked, rt->glink.unknown_names);
		setFail(rt, kStageGlink, -ETIMEDOUT, "fastrpcglink-apps-dsp OPEN timeout");
		return;
	}

	/* Spawn lightweight dedicated self-test & service publisher while this worker pumps GLINK! */
	__atomic_store_n(&rt->stage, kStageSelfTest, __ATOMIC_RELEASE);
	thread_t testThr = nullptr;
	auto selfTestFn = [](void *p, wait_result_t) {
		auto *r = static_cast<CdspRuntime *>(p);
		uint32_t tgid = 1000U;
		struct baldur_cdsp_karg a0[1] = {
			{ &tgid, sizeof(tgid), false, 0U, 0U }
		};
		int32_t rv = -1;
		int trc = cdspInvokeRaw(r, BALDUR_CDSP_PD_ROOT, 1000,
		                        BALDUR_FRPC_HDL_INIT, BALDUR_FRPC_SC_INIT_ATTACH,
		                        a0, 1U, 3000U, &rv);
		baldur_boot_log("BALDUR-CDSP: Root PD INIT_ATTACH rc=%d rv=%d\n", trc, rv);
		if (trc == 0 && rv == 0) {
			uint32_t attrs[BALDUR_CDSP_MAX_DSP_ATTRS] = {};
			int32_t drv = -1;
			int drc = queryInfo(r, BALDUR_CDSP_PD_ROOT, 1000, attrs, &drv);
			baldur_boot_log("BALDUR-CDSP: GET_DSP_INFO rc=%d rv=%d arch=%x hvx128=%u vtcmPage=%u hmxDepth=%u\n",
			                drc, drv, attrs[6], attrs[3], attrs[4], attrs[7]);
			if (drc == 0 && drv == 0) {
				IOLockLock(r->lock);
				memcpy(r->dspAttrs, attrs, sizeof(attrs));
				r->attrsValid = 1U;
				IOLockUnlock(r->lock);
			}
			if (drc || drv) { setFail(r, kStageSelfTest, drc ? drc : drv, "GET_DSP_INFO"); return; }
			setNote(r, "HTP_INFO+publishing");
		} else {
			setFail(r, kStageSelfTest, trc ? trc : rv, "INIT_ATTACH");
			return;
		}
		if (!baldur_cdsp_service_publish()) {
			setFail(r, kStageSelfTest, -EIO, "IOService publication");
			return;
		}
		IOLockLock(r->lock);
		setNote(r, "READY+HTP_INFO+IOKit");
		__atomic_store_n(&r->stage, kStageReady, __ATOMIC_RELEASE);
		IOLockUnlock(r->lock);
		baldur_boot_log("BALDUR-CDSP: BaldurCdsp and UserClient registered\n");
	};
	if (kernel_thread_start(selfTestFn, rt, &testThr) == KERN_SUCCESS) {
		thread_deallocate(testThr);
	} else {
		setFail(rt, kStageSelfTest, -ENOMEM, "self-test thread");
	}

	/* Steady-state event-driven IPCC/SMP2P/GLINK pump (zero busy-wait!). */
	for (;;) {
		uint32_t waitMs = 1000U;
		IOLockLock(rt->lock);
		if (rt->reverse && rt->reverse->earlyWake) waitMs = 1U;
		IOLockUnlock(rt->lock);
		const uint32_t ev = waitEvents(rt, waitMs);
		if ((ev & (kEvSmp2p | kEvGlink)) || !rt->handedOver) {
			serviceSmp2p(rt);
		}
		if (!ev || (ev & (kEvGlink | kEvSend))) {
			serviceGlink(rt);
		}
	}
}

int triggerCdspBootOnce(void)
{
	uint32_t state = 0U;
	if (!__atomic_compare_exchange_n(&gCdspStartFlag, &state, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return state == 2U ? -ENOMEM : (state == 1U ? -EBUSY : 0);
	}
	auto *rt = static_cast<CdspRuntime *>(IOMallocData(sizeof(CdspRuntime)));
	if (!rt) {
		__atomic_store_n(&gCdspStartFlag, 0U, __ATOMIC_RELEASE);
		return -ENOMEM;
	}
	memset(rt, 0, sizeof(*rt));
	rt->lock         = IOLockAlloc();
	rt->rpcLock      = IOLockAlloc();
	rt->scmLock      = IOLockAlloc();
	rt->nextCtxSeq   = 1ULL;
	rt->nextClientId = 1001;
	rt->nextDmaHandle = 1U;
	if (!rt->lock || !rt->rpcLock || !rt->scmLock) {
		if (rt->lock) IOLockFree(rt->lock);
		if (rt->rpcLock) IOLockFree(rt->rpcLock);
		if (rt->scmLock) IOLockFree(rt->scmLock);
		IOFreeData(rt, sizeof(*rt));
		__atomic_store_n(&gCdspStartFlag, 0U, __ATOMIC_RELEASE);
		return -ENOMEM;
	}
	baldur_pas_scm_init(&rt->scm, rt->scmLock);
	setNote(rt, "starting");
	__atomic_store_n(&gCdsp, rt, __ATOMIC_RELEASE);

	thread_t thr = nullptr;
	if (kernel_thread_start(&cdspWorkerThread, rt, &thr) != KERN_SUCCESS) {
		setFail(rt, kStageOff, -ENOMEM, "worker thread failed");
		__atomic_store_n(&gCdspStartFlag, 2U, __ATOMIC_RELEASE);
		return -ENOMEM;
	}
	thread_deallocate(thr);
	__atomic_store_n(&gCdspStartFlag, 3U, __ATOMIC_RELEASE);
	return 0;
}

/* --- Sysctls: hw.baldur_cdsp_status (RO) and hw.baldur_cdsp_probe (RW) --- */

static int
cdsp_status_read SYSCTL_HANDLER_ARGS
{
	(void)oidp; (void)arg1; (void)arg2;
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	char buf[640];
	int n = 0;
	if (!rt) {
		n = snprintf(buf, sizeof(buf),
		    "state=0 ready=0 note=inert(enable via cdsp=1 or hw.baldur_cdsp_probe=1)");
	} else {
		uint32_t ipccIrqs = 0U, ipccUnh = 0U, ipccStorm = 0U;
		baldur_ipcc_get_stats(&ipccIrqs, &ipccUnh, &ipccStorm);
		IOLockLock(rt->lock);
		refreshCdspFaultsLocked(rt);
		n = snprintf(buf, sizeof(buf),
		    "state=%u ready=%u err=%d slave=0x%x glink=%u cb_reg=%u bank=%u "
		    "gfsr=0x%x cbfsr=0x%x ok=%u fail=%u rev=%u ipcc=%u(hub=%u/%u/%u) "
		    "attrs=%u(arch=0x%x,hvx128=%u,vtcmPage=%u,hmxDepth=%u) maps=%u close=%u/%u drain=%u held=%u poison=%u note=%s",
		    __atomic_load_n(&rt->stage, __ATOMIC_ACQUIRE),
		    baldur_cdsp_ready(),
		    __atomic_load_n(&rt->lastErr, __ATOMIC_ACQUIRE),
		    __atomic_load_n(&rt->slaveBits, __ATOMIC_ACQUIRE),
		    __atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE),
		    rt->cbReg, rt->cbBank, rt->smmuGfsr, rt->smmuCbfsr,
		    __atomic_load_n(&rt->invokeOk, __ATOMIC_RELAXED),
		    __atomic_load_n(&rt->invokeErr, __ATOMIC_RELAXED),
		    __atomic_load_n(&rt->revCalls, __ATOMIC_RELAXED),
		    __atomic_load_n(&rt->ipccIrqs, __ATOMIC_RELAXED),
		    ipccIrqs, ipccUnh, ipccStorm,
		    rt->attrsValid, rt->dspAttrs[6], rt->dspAttrs[3], rt->dspAttrs[4], rt->dspAttrs[7],
		    rt->mmu.active_maps, rt->pdCloses, rt->pdCloseErrors, rt->dmaDrains,
		    rt->heldCount, (unsigned)rt->mmu.sync_failed, rt->note);
		IOLockUnlock(rt->lock);
	}
	if (n < 0 || static_cast<size_t>(n) >= sizeof(buf)) return EOVERFLOW;
	return SYSCTL_OUT(req, buf, static_cast<size_t>(n) + 1U);
}

static int
cdsp_probe_ctl SYSCTL_HANDLER_ARGS
{
	(void)arg1; (void)arg2;
	int val = baldur_cdsp_ready();
	if (req->newptr && req->newlen != sizeof(val)) return EINVAL;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err || !req->newptr) return err;
	if (val == 1) {
		const int rc = triggerCdspBootOnce();
		return rc < 0 ? -rc : 0;
	}
	return EINVAL;
}

static int
cdsp_spin_us_ctl SYSCTL_HANDLER_ARGS
{
	(void)arg1; (void)arg2;
	int val = static_cast<int>(__atomic_load_n(&gCdspSpinUs, __ATOMIC_RELAXED));
	if (req->newptr && req->newlen != sizeof(val)) return EINVAL;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err || !req->newptr) return err;
	if (val < 0 || static_cast<uint32_t>(val) > kCdspSpinUsMax) return EINVAL;
	__atomic_store_n(&gCdspSpinUs, static_cast<uint32_t>(val), __ATOMIC_RELAXED);
	return 0;
}

SYSCTL_PROC(_hw, OID_AUTO, qcom_cdsp_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cdsp_status_read, "A", "Qualcomm Hexagon HTP CDSP/NPU PAS, SMMU & FastRPC status");

SYSCTL_PROC(_hw, OID_AUTO, qcom_cdsp_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cdsp_probe_ctl, "I", "Write 1 to cold-boot Qualcomm Hexagon HTP CDSP/NPU");

SYSCTL_PROC(_hw, OID_AUTO, qcom_cdsp_spin_us, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cdsp_spin_us_ctl, "I", "Bounded FastRPC invoke spin-poll window in us (0..2000, default 0)");

SYSCTL_PROC(_hw, OID_AUTO, baldur_cdsp_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cdsp_status_read, "A", "SM8550 Hexagon HTP v73 CDSP/NPU PAS, SMMU & FastRPC status");

SYSCTL_PROC(_hw, OID_AUTO, baldur_cdsp_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cdsp_probe_ctl, "I", "Write 1 to cold-boot SM8550 Hexagon HTP v73 CDSP/NPU");

} /* namespace */

/* --- Public kernel & IOUserClient bridge API --- */

extern "C" void
baldur_cdsp_start(void)
{
	uint32_t enable = 0U;
	(void)PE_parse_boot_argn("cdsp", &enable, sizeof(enable));
	if (enable == 1U) {
		(void)triggerCdspBootOnce();
	}
}

extern "C" int
baldur_cdsp_ready(void)
{
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	return rt && __atomic_load_n(&rt->stage, __ATOMIC_ACQUIRE) == kStageReady &&
	       __atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE) &&
	       !(__atomic_load_n(&rt->slaveBits, __ATOMIC_ACQUIRE) & kSmp2pFatal);
}

extern "C" int
baldur_cdsp_get_status(struct baldur_cdsp_status_out *out)
{
	if (!out) return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->abi_version = BALDUR_CDSP_ABI_VERSION;
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!rt) return 0;
	out->ready       = static_cast<uint32_t>(baldur_cdsp_ready());
	out->stage       = __atomic_load_n(&rt->stage, __ATOMIC_ACQUIRE);
	out->last_err    = __atomic_load_n(&rt->lastErr, __ATOMIC_ACQUIRE);
	out->cb_reg      = rt->cbReg;
	out->cb_bank     = rt->cbBank;
	IOLockLock(rt->lock);
	refreshCdspFaultsLocked(rt);
	out->smmu_gfsr   = rt->smmuGfsr;
	out->smmu_cbfsr  = rt->smmuCbfsr;
	out->glink_up    = __atomic_load_n(&rt->fastrpcUp, __ATOMIC_ACQUIRE);
	out->invoke_ok   = __atomic_load_n(&rt->invokeOk, __ATOMIC_RELAXED);
	out->invoke_err  = __atomic_load_n(&rt->invokeErr, __ATOMIC_RELAXED);
	out->attrs_valid = rt->attrsValid;
	memcpy(out->dsp_attrs, rt->dspAttrs, sizeof(out->dsp_attrs));
	IOLockUnlock(rt->lock);
	return 0;
}

extern "C" void *
baldur_cdsp_session_open(void)
{
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!rt || !baldur_cdsp_ready()) return nullptr;
	auto *s = static_cast<CdspSession *>(IOMallocData(sizeof(CdspSession)));
	if (!s) return nullptr;
	memset(s, 0, sizeof(*s));
	s->clientId = __atomic_fetch_add(&rt->nextClientId, 1, __ATOMIC_RELAXED);
	s->pd = BALDUR_CDSP_PD_ROOT;
	return s;
}

extern "C" void
baldur_cdsp_session_close(void *sess)
{
	auto *s = static_cast<CdspSession *>(sess);
	if (!s) return;
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	const bool userPd = s->initHandle || s->shellHandle;
	bool released = true;
	if (rt && s->attached) {
		// RELEASE wakes a blocked v73 next2 with 0x8000040d. Disarm first.
		IOLockLock(rt->lock);
		if (rt->reverse && rt->reverse->owner == s) {
			rt->reverse->draining = true;
			rt->reverse->pending = false;
		}
		IOLockUnlock(rt->lock);
		baldur_cdsp_karg id = { &s->clientId, sizeof(s->clientId), false, 0U, 0U };
		int32_t rv = 0;
		int rc = cdspInvokeRaw(rt, s->pd, s->clientId, BALDUR_FRPC_HDL_INIT,
		                    BALDUR_FRPC_SC_INIT_RELEASE, &id, 1U, 2000U, &rv);
		released = !rc && !rv;
	}
	CdspReverse *oldRev = nullptr;
	if (rt) {
		IOLockLock(rt->lock);
		if (rt->reverse && rt->reverse->owner == s) {
			oldRev = rt->reverse;
			oldRev->draining = true;
			oldRev->pending = false;
			uint64_t deadline = 0ULL;
			clock_interval_to_deadline(2000U, NSEC_PER_MSEC, &deadline);
			while (oldRev->inflight && mach_absolute_time() < deadline) {
				wakeWorker(rt, kEvSend);
				(void)IOLockSleepDeadline(rt->lock, oldRev, deadline, THREAD_UNINT);
			}
			if (oldRev->inflight) released = false;
			oldRev->stopping = true;
			rt->reverse = nullptr;
		}
		/* The same lock serializes the GLINK worker, RX callback and map
		 * allocator. Unmap every segment before returning ANY pages to XNU.
		 * Preserve descriptor ownership on a failed release or TLBI. */
		if (!released && (userPd || oldRev)) rt->mmu.sync_failed = true;
		if (userPd) ++rt->dmaDrains;
		for (auto &entry : s->dmas) {
			if (!entry.used) continue;
			if (!rt->mmuInited || !baldur_cdsp_mmu_unmap(&rt->mmu, entry.iova))
				rt->mmu.sync_failed = true;
		}
		const bool synced = !rt->mmu.sync_failed;
		IOLockUnlock(rt->lock);
		if (userPd && synced) {
			__asm__ volatile("dsb sy" ::: "memory");
			IOSleep(20);
			__asm__ volatile("dsb sy" ::: "memory");
		}
		IOLockLock(rt->lock);
		if (userPd && synced) {
			rt->smmuGfsr = rd32Abs(reinterpret_cast<uintptr_t>(rt->smmuW.va), 0x48U);
			rt->smmuCbfsr = rd32Abs(rt->cbVa, 0x58U);
			if (rt->smmuGfsr || (rt->smmuCbfsr & 0xC00001FEU)) rt->mmu.sync_failed = true;
		}
		if (rt->mmu.sync_failed) {
			for (auto &entry : s->dmas) {
				if (!entry.used) continue;
				if (rt->heldCount < BALDUR_CDSP_MMU_MAX_MAPS)
					rt->held[rt->heldCount++] = entry.desc;
				entry.used = false; /* leave prepared and pinned until reboot */
			}
			++rt->pdCloseErrors;
		} else if (userPd) {
			++rt->pdCloses;
		}
		if (userPd && --rt->dmaDrains == 0U) IOLockWakeup(rt->lock, &rt->dmaDrains, false);
		IOLockUnlock(rt->lock);
	}
	reverseDestroy(oldRev);
	for (auto &entry : s->dmas) {
		if (!rt || !entry.used) continue;
		entry.desc->complete(entry.inputOnly ? kIODirectionOut : kIODirectionInOut);
		entry.desc->release();
	}
	IOFreeData(s, sizeof(*s));
}

extern "C" int
baldur_cdsp_session_attach(void *sess, const struct baldur_cdsp_attach_req *req,
                           struct baldur_cdsp_attach_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !req || !out) return -EINVAL;
	memset(out, 0, sizeof(*out));
	const uint32_t pd = (req->pd <= BALDUR_CDSP_PD_SENSORS) ? req->pd : BALDUR_CDSP_PD_ROOT;
	uint32_t tgid = static_cast<uint32_t>(s->clientId);
	struct baldur_cdsp_karg a[1] = { { &tgid, sizeof(tgid), false, 0U, 0U } };
	int32_t rv = -1;
	int rc = cdspInvokeRaw(rt, pd, s->clientId, BALDUR_FRPC_HDL_INIT,
	                       BALDUR_FRPC_SC_INIT_ATTACH, a, 1U, 3000U, &rv);
	if (rc == 0 && rv == 0) {
		s->pd = pd;
		s->attached = true;
	}
	out->dsp_retval = rv;
	out->client_id  = s->clientId;
	out->pd         = pd;
	return rc;
}

extern "C" int
baldur_cdsp_session_create_pd(void *sess, const struct baldur_cdsp_attach_req *req,
                              struct baldur_cdsp_attach_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !req || !out) return -EINVAL;
	memset(out, 0, sizeof(*out));

	if (s->attached || req->file_offset || req->file_size > (2U << 20) ||
	    (req->file_size && !req->file_handle)) return -EINVAL;
	uint32_t fileIova = 0U, fileSpan = 0U, fileSize = req->file_size;
	if (req->file_handle != 0U) {
		IOLockLock(rt->lock);
		for (uint32_t i = 0U; i < kMaxSessDma; ++i) {
			if (s->dmas[i].used && s->dmas[i].handle == req->file_handle) {
				fileIova = s->dmas[i].iova;
				fileSpan = s->dmas[i].size;
				break;
			}
		}
		IOLockUnlock(rt->lock);
		if (fileIova == 0U || fileSize == 0U || fileSize > fileSpan) {
			return -EINVAL;
		}
	} else if ((req->attrs & BALDUR_FASTRPC_MODE_UNSIGNED_MODULE) != 0U) {
		/* First probe UFS LUN 4 standalone ext4 dsp_b/dsp_a (Android /vendor/dsp mount). */
		static const char *const kDspShellPaths[] = {
			"cdsp/fastrpc_shell_unsigned_3",
			"cdsp/fastrpc_shell_unsigned",
			"fastrpc_shell_unsigned_3",
			"cdsp/fastrpc_shell_3",
		};
		static const char *const kVendorShellPaths[] = {
			"dsp/cdsp/fastrpc_shell_unsigned_3",
			"dsp/cdsp/fastrpc_shell_unsigned",
			"dsp/fastrpc_shell_unsigned_3",
			"lib/rfsa/adsp/fastrpc_shell_unsigned_3",
		};
		uint8_t *shData = nullptr;
		size_t shLen = 0U;
		const char *loadedFrom = nullptr;
		const char *loadedPath = nullptr;
		for (unsigned k = 0U; k < 4U && !shData; ++k) {
			if (baldur_ufs_read_dsp_fw(kDspShellPaths[k], &shData, &shLen) == 0 &&
			    shData && shLen > 0U && shLen <= (2U << 20)) {
				loadedFrom = "dsp_a/b";
				loadedPath = kDspShellPaths[k];
				break;
			}
			if (shData) { IOFreeData(shData, shLen); shData = nullptr; shLen = 0U; }
		}
		for (unsigned k = 0U; k < 4U && !shData; ++k) {
			if (baldur_ufs_read_vendor_fw(kVendorShellPaths[k], &shData, &shLen) == 0 &&
			    shData && shLen > 0U && shLen <= (2U << 20)) {
				loadedFrom = "super/vendor";
				loadedPath = kVendorShellPaths[k];
				break;
			}
			if (shData) { IOFreeData(shData, shLen); shData = nullptr; shLen = 0U; }
		}
		if (shData && shLen > 0U) {
			baldur_cdsp_alloc_dma_out shMem = {};
			if (baldur_cdsp_session_alloc_dma(s, shLen, &shMem) == 0) {
				auto *desc = static_cast<IOBufferMemoryDescriptor *>(
				    baldur_cdsp_session_lookup_dma_desc(s, shMem.handle));
				if (desc && desc->getBytesNoCopy()) {
					memcpy(desc->getBytesNoCopy(), shData, shLen);
					cleanToPoc(desc->getBytesNoCopy(), shLen, false);
					__asm__ volatile("dsb sy" ::: "memory");
					desc->release();
					s->shellHandle = shMem.handle;
					fileIova = shMem.iova;
					fileSpan = static_cast<uint32_t>(shMem.size);
					fileSize = static_cast<uint32_t>(shLen);
					baldur_boot_log("BALDUR-CDSP: auto-loaded %s (%zu B) from UFS %s -> iova=0x%x\n",
					                loadedPath, shLen, loadedFrom, fileIova);
				} else {
					if (desc) desc->release();
					(void)baldur_cdsp_session_free_dma(s, shMem.handle);
				}
			}
			IOFreeData(shData, shLen);
		}
	}

	char name[] = "BaldurCdsp";
	uint32_t attrsVal = req->attrs;
	uint32_t siglenVal = 0U;
	uint32_t initArgs[] = { static_cast<uint32_t>(s->clientId), sizeof(name),
	                        fileSize, 1U, attrsVal, siglenVal };
	/* Match Linux drivers/misc/fastrpc.c: >=8 MiB for unsigned PD (1 MiB aligned IOVA). */
	uint32_t bytes = (4U * fileSize + 0xFFFFFU) & ~0xFFFFFU;
	if (bytes < 0x800000U) bytes = 0x800000U;
	baldur_cdsp_alloc_dma_out mem = {};
	int alloc = baldur_cdsp_session_alloc_dma(s, bytes, &mem);
	if (alloc) {
		if (s->shellHandle) {
			const uint32_t sh = s->shellHandle;
			s->shellHandle = 0U;
			(void)baldur_cdsp_session_free_dma(s, sh);
		}
		return alloc;
	}
	s->initHandle = mem.handle;
	baldur_fastrpc_phy_page page = { mem.dsp_addr, mem.size };
	baldur_cdsp_karg a[4] = {
		{ initArgs, sizeof(initArgs), false, 0U, 0U },
		{ name, sizeof(name), false, 0U, 0U },
		{ nullptr, fileSize, fileIova != 0U, fileIova, fileSpan },
		{ &page, sizeof(page), false, 0U, 0U },
	};
	const uint32_t sc = attrsVal ? BALDUR_FRPC_SC_INIT_CREATE_ATTR : BALDUR_FRPC_SC_INIT_CREATE;
	baldur_boot_log("BALDUR-CDSP: create_pd id=%d attrs=0x%x sc=0x%08x file=0x%x(%u) init=0x%llx(%llu)\n",
	                s->clientId, attrsVal, sc, fileIova, fileSize,
	                (unsigned long long)page.addr, (unsigned long long)page.size);
	int32_t rv = -1;
	int rc = cdspInvokeRaw(rt, BALDUR_CDSP_PD_USER, s->clientId,
	                       BALDUR_FRPC_HDL_INIT, sc, a, 4U, 5000U, &rv);
	if (rc == 0 && rv == 0) {
		s->pd = BALDUR_CDSP_PD_USER;
		s->attached = true;
	} else {
		s->initHandle = 0U;
		(void)baldur_cdsp_session_free_dma(s, mem.handle);
		if (s->shellHandle) {
			const uint32_t sh = s->shellHandle;
			s->shellHandle = 0U;
			(void)baldur_cdsp_session_free_dma(s, sh);
		}
	}
	out->dsp_retval = rv;
	out->client_id  = s->clientId;
	out->pd         = BALDUR_CDSP_PD_USER;
	return rc;
}

static int
mapSessionDma(void *sess, uint64_t address, uint64_t size, struct baldur_cdsp_alloc_dma_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !out || !rt->mmuInited || size == 0ULL || size > BALDUR_CDSP_MAX_DMA_BYTES) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	const uint32_t aligned = static_cast<uint32_t>((size + 4095ULL) & ~4095ULL);
	const uint32_t pageCnt = aligned / 4096U;
	const uint64_t dataMask = ((1ULL << 36) - 1ULL) & ~static_cast<uint64_t>(PAGE_MASK);

	const bool input = address != 0ULL;
	const IODirection dir = input ? kIODirectionOut : kIODirectionInOut;
	IOMemoryDescriptor *d = nullptr;
	if (input) {
		/* Wire only complete pages of the calling task. No CPU remap,
		 * reverse listener registration or DSP write access for imports. */
		if (!s->attached || ((address | size) & PAGE_MASK) || address + size < address ||
		    current_task() == kernel_task) return -EINVAL;
		d = IOMemoryDescriptor::withAddressRange(address, size, dir, current_task());
	} else {
		d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
		    kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
		    static_cast<IOOptionBits>(kIOMemoryMapperNone), aligned, dataMask);
	}
	if (!d || d->prepare(dir) != kIOReturnSuccess) {
		if (d) d->release();
		return -ENOMEM;
	}
	if (!input) {
		if (void *va = static_cast<IOBufferMemoryDescriptor *>(d)->getBytesNoCopy()) bzero(va, aligned);
	}

	auto *frames = static_cast<uint64_t *>(IOMallocData(static_cast<size_t>(pageCnt) * sizeof(uint64_t)));
	if (!frames) {
		d->complete(dir);
		d->release();
		return -ENOMEM;
	}
	uint32_t idx = 0U;
	uint64_t off = 0ULL;
	while (off < aligned && idx < pageCnt) {
		IOByteCount segLen = 0;
		const uint64_t pa = d->getPhysicalSegment(static_cast<IOByteCount>(off), &segLen, kIOMemoryMapperNone);
		if (!pa || (pa & 0xFFFULL) != 0ULL || segLen < 4096U) break;
		const uint64_t rem = aligned - off;
		const uint64_t take = ((uint64_t)segLen < rem ? (uint64_t)segLen : rem) & ~0xFFFULL;
		if (pa >= (1ULL << 36) || take > (1ULL << 36) - pa) break;
		for (uint64_t p = 0ULL; p < take && idx < pageCnt; p += 4096ULL, ++idx) {
			frames[idx] = pa + p;
		}
		off += take;
	}

	IOLockLock(rt->lock);
	int slot = -1;
	for (uint32_t i = 0U; i < kMaxSessDma; ++i) {
		if (!s->dmas[i].used) { slot = static_cast<int>(i); break; }
	}
	uint32_t iova = 0U;
	/* No IOVA reuse during the post-TLBI quiet window. Never hold the
	 * GLINK lock across IOSleep, so unrelated responses can still drain. */
	while (rt->dmaDrains) (void)IOLockSleep(rt->lock, &rt->dmaDrains, THREAD_UNINT);
	if (slot >= 0 && idx == pageCnt && !rt->mmu.sync_failed) {
		iova = input ? baldur_cdsp_mmu_map_input(&rt->mmu, frames, pageCnt) :
		               baldur_cdsp_mmu_map_pages(&rt->mmu, frames, pageCnt);
		if (rt->mmu.sync_failed) { rt->held[rt->heldCount++] = d; d = nullptr; }
	}
	uint32_t hdl = 0U;
	if (slot >= 0 && iova != 0U) {
		hdl = __atomic_fetch_add(&rt->nextDmaHandle, 1U, __ATOMIC_RELAXED);
		if (hdl == 0U) hdl = __atomic_fetch_add(&rt->nextDmaHandle, 1U, __ATOMIC_RELAXED);
		s->dmas[slot].used   = true;
		s->dmas[slot].inputOnly = input;
		s->dmas[slot].handle = hdl;
		s->dmas[slot].iova   = iova;
		s->dmas[slot].size   = aligned;
		s->dmas[slot].desc   = d;
	}
	IOLockUnlock(rt->lock);
	IOFreeData(frames, static_cast<size_t>(pageCnt) * sizeof(uint64_t));

	if (!d) return -EIO;
	if (hdl == 0U) {
		d->complete(dir);
		d->release();
		return slot < 0 ? -ENOSPC : -ENOMEM;
	}
	out->handle   = hdl;
	out->iova     = iova;
	out->dsp_addr = baldur_cdsp_dsp_addr(rt->cbReg, iova);
	out->size     = aligned;
	return 0;
}

extern "C" int
baldur_cdsp_session_alloc_dma(void *sess, uint64_t size, struct baldur_cdsp_alloc_dma_out *out)
{
	return mapSessionDma(sess, 0ULL, size, out);
}

extern "C" int
baldur_cdsp_session_import_input(void *sess, uint64_t address, uint64_t size,
                                  struct baldur_cdsp_alloc_dma_out *out)
{
	if (!address) return -EINVAL;
	return mapSessionDma(sess, address, size, out);
}

extern "C" int
baldur_cdsp_session_free_dma(void *sess, uint32_t handle)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || handle == 0U) return -EINVAL;
	if (handle == s->initHandle || handle == s->shellHandle || handle == s->poolHandle) return -EBUSY;

	IOMemoryDescriptor *d = nullptr;
	IODirection dir = kIODirectionInOut;
	IOLockLock(rt->lock);
	for (uint32_t i = 0U; i < kMaxSessDma; ++i) {
		if (s->dmas[i].used && s->dmas[i].handle == handle) {
			// A timed-out DSP may still own the pages. Leave them to close's quarantine.
			if (rt->mmu.sync_failed) {
				IOLockUnlock(rt->lock);
				return -EIO;
			}
			if (rt->mmuInited && s->dmas[i].iova != 0U) {
				if (!baldur_cdsp_mmu_unmap(&rt->mmu, s->dmas[i].iova)) {
					rt->mmu.sync_failed = true;
					rt->held[rt->heldCount++] = s->dmas[i].desc;
					s->dmas[i] = {};
					IOLockUnlock(rt->lock);
					return -EIO;
				}
			}
			d = s->dmas[i].desc;
			if (s->dmas[i].inputOnly) dir = kIODirectionOut;
			memset(&s->dmas[i], 0, sizeof(s->dmas[i]));
			break;
		}
	}
	IOLockUnlock(rt->lock);
	if (!d) return -ENOENT;
	d->complete(dir);
	d->release();
	return 0;
}

extern "C" void *
baldur_cdsp_session_lookup_dma_desc(void *sess, uint32_t handle)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || handle == 0U || handle == s->poolHandle) return nullptr;
	IOBufferMemoryDescriptor *d = nullptr;
	IOLockLock(rt->lock);
	for (uint32_t i = 0U; i < kMaxSessDma; ++i) {
		if (s->dmas[i].used && s->dmas[i].handle == handle && !s->dmas[i].inputOnly && s->dmas[i].desc) {
			d = static_cast<IOBufferMemoryDescriptor *>(s->dmas[i].desc);
			d->retain();
			break;
		}
	}
	IOLockUnlock(rt->lock);
	return d;
}

// Called only from dispatchLocked. Its per-client gate pins the session and
// serializes free, close and submit until cdspInvokeRaw returns. No user IOVA.
extern "C" int
baldur_cdsp_session_direct(void *sess, const struct baldur_cdsp_invoke_req *req,
                           struct baldur_cdsp_invoke_out *out)
{
    auto *s = static_cast<CdspSession *>(sess);
    CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
    if (!out) return -EINVAL;
    out->dsp_retval = -1;
    out->transport_rc = -EINVAL;
    if (!s || !rt || !req || !s->attached || s->pd != BALDUR_CDSP_PD_USER ||
        req->handle <= 2U || req->handle == BALDUR_FRPC_HDL_REMOTECTL1 ||
        req->nbufs != 4 || req->sc != NH_DIRECT_SC ||
        req->timeout_ms > 60000U) return -EINVAL;
    const auto &src = req->args[0];
    if (src.flags != BALDUR_CDSP_ARG_INLINE || src.reserved || src.dma_handle ||
        !src.ptr || src.len < 84U || src.len > NH_DIRECT_BYTES) return -EINVAL;
    struct Workspace {
        nh_direct_plan plan;
        uint8_t wire[NH_DIRECT_BYTES];
    };
    static_assert(sizeof(nh_direct_op) == 56, "HTP op ABI");
    auto *work = static_cast<Workspace *>(IOMallocData(sizeof(Workspace)));
    if (!work) {
        out->transport_rc = -ENOMEM;
        return -ENOMEM;
    }
    int rc = -EINVAL;
    if (copyin(static_cast<user_addr_t>(src.ptr), work->wire, src.len)) {
        rc = -EFAULT;
    } else if (nh_direct_lower(work->wire, src.len, &work->plan)) {
        baldur_cdsp_karg args[4] = {};
        args[0].ptr = work->plan.ops;
        args[0].len = work->plan.count * sizeof(nh_direct_op);
        IOLockLock(rt->lock);
        const auto *rev = rt->reverse;
        bool valid = !rt->mmu.sync_failed && rt->mmuInited && rt->attrsValid &&
            (rt->dspAttrs[6] & 0xffU) == 0x73U && rev && rev->owner == s &&
            !rev->draining && !rev->stopping && rev->images[0].data;
        for (unsigned i = 1; valid && i <= 3; ++i) {
            const auto &a = req->args[i];
            valid = false;
            if (a.flags != BALDUR_CDSP_ARG_DMA_HANDLE || a.reserved || !a.dma_handle ||
                a.dma_handle == s->poolHandle || a.dma_handle == s->shellHandle ||
                a.dma_handle == s->initHandle || a.dma_handle == rev->images[0].dmaHandle ||
                a.dma_handle == rev->images[1].dmaHandle ||
                (i == 3 && (a.dma_handle == req->args[1].dma_handle ||
                            a.dma_handle == req->args[2].dma_handle))) break;
            for (const auto &m : s->dmas) {
                if (!m.used || m.handle != a.dma_handle || !m.desc) continue;
                if (!nh_direct_range(m.iova, m.size, a.ptr, a.len, work->plan.bytes[i-1],
                                     m.inputOnly, i == 3)) break;
                args[i].is_dma = true;
                args[i].len = work->plan.bytes[i-1];
                args[i].dma_iova = m.iova + static_cast<uint32_t>(a.ptr);
                args[i].dma_span = (args[i].len + 4095U) & ~4095U;
                valid = true;
                break;
            }
        }
        IOLockUnlock(rt->lock);
        if (valid) rc = cdspInvokeRaw(rt, s->pd, s->clientId, req->handle, NH_DIRECT_SC,
                                      args, 4U, req->timeout_ms, &out->dsp_retval);
    }
    IOFreeData(work, sizeof(Workspace));
    out->transport_rc = rc;
    return rc;
}

extern "C" int
baldur_cdsp_session_invoke(void *sess, const struct baldur_cdsp_invoke_req *req,
                           struct baldur_cdsp_invoke_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !req || !out) return -EINVAL;
	memset(out, 0, sizeof(*out));
	const uint32_t nin  = BALDUR_FRPC_SCALARS_INBUFS(req->sc);
	const uint32_t nout = BALDUR_FRPC_SCALARS_OUTBUFS(req->sc);
	if (req->nbufs > BALDUR_CDSP_MAX_ARGS || req->nbufs != nin + nout) return -EINVAL;

	struct baldur_cdsp_karg kargs[BALDUR_CDSP_MAX_ARGS] = {};
	uint8_t *kbufs[BALDUR_CDSP_MAX_ARGS] = {};
	size_t   klens[BALDUR_CDSP_MAX_ARGS] = {};
	int rc = 0;

	for (uint32_t i = 0U; i < req->nbufs; ++i) {
		const struct baldur_cdsp_arg_desc &ad = req->args[i];
		if (ad.flags == BALDUR_CDSP_ARG_DMA_HANDLE) {
			if (ad.dma_handle == s->poolHandle) { rc = -EINVAL; break; }
			uint32_t iova = 0U, span = 0U;
			IOLockLock(rt->lock);
			for (uint32_t j = 0U; j < kMaxSessDma; ++j) {
				if (s->dmas[j].used && s->dmas[j].handle == ad.dma_handle &&
				    (!s->dmas[j].inputOnly || i < nin)) {
					iova = s->dmas[j].iova;
					span = s->dmas[j].size;
					break;
				}
			}
			IOLockUnlock(rt->lock);
			if (iova == 0U || ad.ptr > span || ad.len > span - ad.ptr || (ad.ptr & 0xFFFULL) != 0ULL) {
				rc = -EINVAL;
				break;
			}
			kargs[i].len      = ad.len;
			kargs[i].is_dma   = true;
			kargs[i].dma_iova = iova + static_cast<uint32_t>(ad.ptr);
			kargs[i].dma_span = span - static_cast<uint32_t>(ad.ptr);
		} else {
			if (ad.len > BALDUR_CDSP_MAX_INLINE_BYTES) {
				rc = -E2BIG;
				break;
			}
			kargs[i].len = ad.len;
			if (ad.len > 0U) {
				kbufs[i] = static_cast<uint8_t *>(IOMallocData(ad.len));
				if (!kbufs[i]) { rc = -ENOMEM; break; }
				klens[i] = ad.len;
				if (i < nin) {
					if (!ad.ptr || copyin(static_cast<user_addr_t>(ad.ptr), kbufs[i], ad.len) != 0) {
						rc = -EFAULT;
						break;
					}
				} else {
					bzero(kbufs[i], ad.len);
				}
				kargs[i].ptr = kbufs[i];
			}
		}
	}

	int32_t rv = -1;
	if (rc == 0) {
		rc = cdspInvokeRaw(rt, s->pd, s->clientId, req->handle, req->sc,
		                   kargs, req->nbufs, req->timeout_ms, &rv);
		if (rc == 0 && rv == 0) {
			for (uint32_t i = nin; i < req->nbufs; ++i) {
				if (!kargs[i].is_dma && kbufs[i] && req->args[i].ptr) {
					if (copyout(kbufs[i], static_cast<user_addr_t>(req->args[i].ptr), klens[i]) != 0) {
						rc = -EFAULT;
						break;
					}
				}
			}
		}
	}

	for (uint32_t i = 0U; i < req->nbufs; ++i) {
		if (kbufs[i]) IOFreeData(kbufs[i], klens[i]);
	}
	out->dsp_retval   = rv;
	out->transport_rc = rc;
	return rc;
}

extern "C" int
baldur_cdsp_session_get_dsp_info(void *sess, struct baldur_cdsp_dsp_info_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !out) return -EINVAL;
	memset(out, 0, sizeof(*out));
	int32_t rv = -1;
	int rc = queryInfo(rt, s->pd, s->clientId, out->attrs, &rv);
	out->dsp_retval = rv;
	out->count      = (rc == 0 && rv == 0) ? BALDUR_CDSP_MAX_DSP_ATTRS : 0U;
	return rc;
}

extern "C" int
baldur_cdsp_session_mem_map(void *sess, const struct baldur_cdsp_mem_map_req *req,
                            bool is_unmap, struct baldur_cdsp_mem_map_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !req || !out) return -EINVAL;
	memset(out, 0, sizeof(*out));

	if (req->dma_handle == s->poolHandle) return -EINVAL;
	uint32_t iova = 0U, span = 0U;
	IOLockLock(rt->lock);
	for (uint32_t i = 0U; i < kMaxSessDma; ++i) {
		if (s->dmas[i].used && s->dmas[i].handle == req->dma_handle && !s->dmas[i].inputOnly) {
			iova = s->dmas[i].iova;
			span = s->dmas[i].size;
			break;
		}
	}
	IOLockUnlock(rt->lock);
	if (iova == 0U) return -ENOENT;

	int32_t rv = -1;
	int rc = 0;
	if (!is_unmap) {
		struct {
			int32_t  pgid;
			int32_t  fd;
			uint32_t offset;
			uint32_t flags;
			uint64_t vaddrin;
			int32_t  num;
			int32_t  data_len;
		} mreq = { s->clientId, static_cast<int32_t>(req->dma_handle),
		           static_cast<uint32_t>(req->offset), req->flags, req->vaddr_in, 16, 0 };
		struct { uint64_t addr; uint64_t size; } page = {
			baldur_cdsp_dsp_addr(rt->cbReg, iova), static_cast<uint64_t>(span)
		};
		uint64_t vaddrOut = 0ULL;
		struct baldur_cdsp_karg a[4] = {
			{ &mreq, sizeof(mreq), false, 0U, 0U },
			{ &page, sizeof(page), false, 0U, 0U },
			{ nullptr, 0U, false, 0U, 0U },
			{ &vaddrOut, sizeof(vaddrOut), false, 0U, 0U },
		};
		rc = cdspInvokeRaw(rt, s->pd, s->clientId, BALDUR_FRPC_HDL_INIT,
		                   BALDUR_FRPC_SC_INIT_MEM_MAP, a, 4U, 3000U, &rv);
		out->vaddr_out = vaddrOut;
	} else {
		struct {
			int32_t  pgid;
			int32_t  fd;
			uint64_t vaddrin;
			uint64_t len;
		} ureq = { s->clientId, static_cast<int32_t>(req->dma_handle),
		           req->vaddr_in, req->length ? req->length : static_cast<uint64_t>(span) };
		struct baldur_cdsp_karg a[1] = {
			{ &ureq, sizeof(ureq), false, 0U, 0U },
		};
		rc = cdspInvokeRaw(rt, s->pd, s->clientId, BALDUR_FRPC_HDL_INIT,
		                   BALDUR_FRPC_SC_INIT_MEM_UNMAP, a, 1U, 3000U, &rv);
	}
	out->dsp_retval = rv;
	return rc;
}

extern "C" int
baldur_cdsp_session_listener_start(void *sess,
                                   const struct baldur_cdsp_listener_req *req,
                                   struct baldur_cdsp_listener_out *out)
{
	auto *s = static_cast<CdspSession *>(sess);
	CdspRuntime *rt = __atomic_load_n(&gCdsp, __ATOMIC_ACQUIRE);
	if (!s || !rt || !req || !out || !s->attached || s->poolHandle || s->pd != BALDUR_CDSP_PD_USER) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));

	auto *r = static_cast<CdspReverse *>(IOMallocData(sizeof(CdspReverse)));
	if (!r) return -ENOMEM;
	memset(r, 0, sizeof(*r));
	r->owner = s;

	r->heap = static_cast<uint8_t *>(IOMallocData(FLIS_HEAP_MIN_BYTES));
	if (!r->heap) {
		reverseDestroy(r);
		return -ENOMEM;
	}
	memset(r->heap, 0, FLIS_HEAP_MIN_BYTES);

	int rc = reverseLoad(r->images[0], req->skel);
	if (rc == 0) rc = reverseLoad(r->images[1], req->ggml);
	if (rc != 0 || (!r->images[0].data && !r->images[1].data)) {
		reverseDestroy(r);
		return rc ? rc : -ENOENT;
	}

	qcom_flis_init(&r->fs, reverseLookup, nullptr, reverseStat, nullptr, reverseLog, r);
	r->fs.open_fd_cb = reverseOpenFd;
	r->stopping = true;

	IOLockLock(rt->lock);
	if (rt->reverse || rt->mmu.sync_failed) {
		const bool poisoned = rt->mmu.sync_failed;
		IOLockUnlock(rt->lock);
		reverseDestroy(r);
		return poisoned ? -EIO : -EBUSY;
	}
	rt->reverse = r;
	IOLockUnlock(rt->lock);

	int32_t rv = -1;
	// The stock kailua shell exports listener 3 and remotectl 0.
	r->handle = 3U;
	r->method = 4U;
	rc = cdspInvokeRaw(rt, s->pd, s->clientId, 3U, 0x03000000U, nullptr, 0U, 3000U, &rv);
	if (!rc && !rv) {
		char name[] = "adsp_default_listener";
		uint32_t in[] = {sizeof(name), 64U}, result[2] = {};
		char error[64] = {};
		baldur_cdsp_karg args[] = {
			{in, sizeof(in), false, 0, 0}, {name, sizeof(name), false, 0, 0},
			{result, sizeof(result), false, 0, 0}, {error, sizeof(error), false, 0, 0}
		};
		rc = cdspInvokeRaw(rt, s->pd, s->clientId, 0, 0x00020200U, args, 4, 3000, &rv);
		if (!rc && !rv && (result[1] || !result[0])) rc = -EIO;
		if (!rc && !rv)
			rc = cdspInvokeRaw(rt, s->pd, s->clientId, result[0], 0, nullptr, 0, 3000, &rv);
	}
	if (!rc && !rv) {
		// Pre-register a bounded private pool before the first blocking next2.
		baldur_cdsp_alloc_dma_out pool = {};
		rc = baldur_cdsp_session_alloc_dma(s, 8U << 20, &pool);
		if (!rc) {
			s->poolHandle = pool.handle;
			uint32_t reqWords[] = {static_cast<uint32_t>(s->clientId), 0x1000U, 0, 0, 16, 0};
			uint64_t page[] = {pool.dsp_addr, pool.size}, addr = 0;
			baldur_cdsp_karg args[] = {
				{reqWords, sizeof(reqWords), false, 0, 0}, {page, sizeof(page), false, 0, 0},
				{&addr, sizeof(addr), false, 0, 0}
			};
			rc = cdspInvokeRaw(rt, s->pd, s->clientId, BALDUR_FRPC_HDL_INIT,
			                   0x04020100U, args, 3, 3000, &rv);
			if (!rc && !rv && addr != pool.dsp_addr) rc = -EIO;
			if (!rc && !rv) {
				r->fs.page_base = addr;
				r->fs.page_bytes = static_cast<uint32_t>(pool.size);
			}
		}
	}
	baldur_boot_log("BALDUR-CDSP: v73 listener pool=%u rc=%d rv=0x%x\n", r->fs.page_bytes, rc, (unsigned)rv);
	out->dsp_retval = rv;
	out->handle     = r->handle;

	/* Pre-map cached Hexagon skel ELF(s) into UserPD via FASTRPC_MAP_FD (flags=2)
	 * so apps_std_fopen_with_env_fd (sub=36) serves them zero-copy! */
	if (rc == 0 && rv == 0) {
		for (unsigned i = 0U; i < 2U; ++i) {
			CdspCachedImage &img = r->images[i];
			if (!img.data || img.len == 0U) continue;
			baldur_cdsp_alloc_dma_out dm = {};
			if (baldur_cdsp_session_alloc_dma(s, img.len, &dm) != 0) continue;
			auto *desc = static_cast<IOBufferMemoryDescriptor *>(
			    baldur_cdsp_session_lookup_dma_desc(s, dm.handle));
			if (desc && desc->getBytesNoCopy()) {
				memcpy(desc->getBytesNoCopy(), img.data, img.len);
				cleanToPoc(desc->getBytesNoCopy(), img.len, false);
				__asm__ volatile("dsb sy" ::: "memory");
				desc->release();
				baldur_cdsp_mem_map_req mreq = {};
				baldur_cdsp_mem_map_out mout = {};
				mreq.dma_handle = dm.handle;
				mreq.flags      = 2U; /* FASTRPC_MAP_FD */
				mreq.length     = img.len;
				const int mrc = baldur_cdsp_session_mem_map(s, &mreq, false, &mout);
				baldur_boot_log("BALDUR-CDSP: pre-map skel[%u] len=%u fd=%u mrc=%d rv=0x%x va=0x%llx\n",
				                i, img.len, dm.handle, mrc, static_cast<unsigned>(mout.dsp_retval),
				                static_cast<unsigned long long>(mout.vaddr_out));
				if (mrc == 0 && mout.dsp_retval == 0) {
					img.dmaHandle = dm.handle;
					img.dspVaddr  = mout.vaddr_out;
				} else {
					(void)baldur_cdsp_session_free_dma(s, dm.handle);
				}
			} else {
				if (desc) desc->release();
				(void)baldur_cdsp_session_free_dma(s, dm.handle);
			}
		}
	}

	IOLockLock(rt->lock);
	if (rc == 0 && rv == 0) {
		rc = reversePrepare(rt, r, 0U, -1, 0U);
	}
	if (rc != 0 || rv != 0) {
		rt->reverse = nullptr;
		IOLockUnlock(rt->lock);
		reverseDestroy(r);
		return rc;
	}
	r->stopping = false;
	IOLockUnlock(rt->lock);

	wakeWorker(rt, kEvSend);
	baldur_boot_log("BALDUR-CDSP: reverse apps_std listener armed handle=%u\n", r->handle);
	return 0;
}
