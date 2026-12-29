/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Lenovo Legion Tab Y700 Gen 5 (TB323FU / baldur, SM8850P / Kaanapali)
 * Hexagon HTP v81 CDSP FastRPC Wire Engine & Carveout Validator.
 *
 * Pure freestanding C11 (-mgeneral-regs-only, zero FP/SIMD, zero bzero/memset
 * on WC memory), host ASan+UBSan testable.
 *
 * Verified SM8850P constants (kaanapali.dtsi, qcom,kaanapali-fastrpc):
 *   - qcom,dsp-iova-format = <1> -> sid_pos = 56
 *   - msg.addr & pages[i].addr   = ((uint64_t)cb_reg << 56) | iova32
 *   - rpra[i].pv                 = plain 32-bit IOVA (NO << 56!)
 *   - 484-byte metadata trailer (fdlist 128 + crc 256 + poll 4 + perf 96),
 *     always zeroed and passed as a 4 KiB-aligned metadata page.
 */
#ifndef BALDUR_CDSP_PROTO_H
#define BALDUR_CDSP_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BALDUR_FRPC_SID_POS          56U
#define BALDUR_FRPC_META_OFF         0x00000000U
#define BALDUR_FRPC_META_PAGE_SZ     0x00001000U
#define BALDUR_FRPC_META_TRAILER     0x000001E4U /* 484 B */
#define BALDUR_FRPC_ARGS_OFF         0x00004000U /* +16 KiB inside arena */
#define BALDUR_FRPC_MAX_BUFS         16U

/* Static FastRPC handles */
#define BALDUR_FRPC_HDL_REMOTECTL    0U
#define BALDUR_FRPC_HDL_INIT         1U
#define BALDUR_FRPC_HDL_DSP_UTILS    2U
#define BALDUR_FRPC_HDL_REMOTECTL1   8U

/* Init handle=1 remote method IDs (matching Linux drivers/misc/fastrpc.c) */
#define BALDUR_FRPC_RMID_INIT_ATTACH      0U
#define BALDUR_FRPC_RMID_INIT_RELEASE     1U
#define BALDUR_FRPC_RMID_INIT_MMAP        4U
#define BALDUR_FRPC_RMID_INIT_MUNMAP      5U
#define BALDUR_FRPC_RMID_INIT_CREATE      6U
#define BALDUR_FRPC_RMID_INIT_CREATE_ATTR 7U
#define BALDUR_FRPC_RMID_INIT_MEM_MAP     10U
#define BALDUR_FRPC_RMID_INIT_MEM_UNMAP   11U

#define BALDUR_FRPC_SCALARS_MAKE(method, nin, nout) \
	((((uint32_t)(method) & 0xFFU) << 24) | \
	 (((uint32_t)(nin)    & 0xFFU) << 16) | \
	 (((uint32_t)(nout)   & 0xFFU) << 8))
#define BALDUR_FRPC_SCALARS_METHOD(sc)  (((uint32_t)(sc) >> 24) & 0xFFU)
#define BALDUR_FRPC_SCALARS_INBUFS(sc)  (((uint32_t)(sc) >> 16) & 0xFFU)
#define BALDUR_FRPC_SCALARS_OUTBUFS(sc) (((uint32_t)(sc) >> 8)  & 0xFFU)

/* Common verified scalars */
#define BALDUR_FRPC_SC_INIT_ATTACH      BALDUR_FRPC_SCALARS_MAKE(0U, 1U, 0U)  /* 0x00010000 */
#define BALDUR_FRPC_SC_INIT_RELEASE     BALDUR_FRPC_SCALARS_MAKE(1U, 1U, 0U)
#define BALDUR_FRPC_SC_INIT_CREATE      BALDUR_FRPC_SCALARS_MAKE(6U, 4U, 0U)  /* 0x06040000 */
/* Linux drivers/misc/fastrpc.c fastrpc_init_create_process():
 * INIT_CREATE_ATTR uses RMID 7 with 4 inbufs (inbuf[6] 24B carries attrs+siglen). */
#define BALDUR_FRPC_SC_INIT_CREATE_ATTR BALDUR_FRPC_SCALARS_MAKE(7U, 4U, 0U)  /* 0x07040000 */
#define BALDUR_FRPC_SC_INIT_MEM_MAP     BALDUR_FRPC_SCALARS_MAKE(10U, 3U, 1U)
#define BALDUR_FRPC_SC_INIT_MEM_UNMAP   BALDUR_FRPC_SCALARS_MAKE(11U, 1U, 0U) /* 0x0B010000 */
#define BALDUR_FRPC_SC_DSP_GET_INFO     BALDUR_FRPC_SCALARS_MAKE(0U, 1U, 1U)  /* 0x00010100 */

/* SM8850P DSP IOVA encoding: (cb_reg << 56) | iova32 */
static inline uint64_t
baldur_cdsp_dsp_addr(uint32_t cb_reg, uint32_t iova32)
{
	return ((uint64_t)(cb_reg & 0xFFU) << BALDUR_FRPC_SID_POS) | (uint64_t)iova32;
}

/* FastRPC invoke context token: [63:16]=seq, [15:6]=idr_slot(1..1023), [5:0]=pd */
static inline uint64_t
baldur_cdsp_make_ctx(uint64_t seq, uint32_t idr_slot, uint32_t pd)
{
	const uint64_t slot = (idr_slot & 0x3FFU) ? (uint64_t)(idr_slot & 0x3FFU) : 1ULL;
	return (seq << 16) | (slot << 6) | (uint64_t)(pd & 0x3FU);
}

/* Match response ctx against sent ctx (masks low 4 PD bits matching Qualcomm driver) */
static inline bool
baldur_cdsp_ctx_matches(uint64_t rsp_ctx, uint64_t want_ctx)
{
	return (rsp_ctx & ~0xFULL) == (want_ctx & ~0xFULL);
}

struct baldur_fastrpc_msg {
	int32_t  pid;
	int32_t  tid;
	uint64_t ctx;
	uint32_t handle;
	uint32_t sc;
	uint64_t addr;
	uint64_t size;
};

struct baldur_fastrpc_rsp {
	uint64_t ctx;
	int32_t  retval;
	uint32_t reserved;
	uint32_t early_wake_time;
	uint32_t version;
	bool     is_early_wakeup;
};

struct baldur_fastrpc_remote_buf {
	uint64_t pv;
	uint64_t len;
};

struct baldur_fastrpc_invoke_buf {
	uint32_t num;
	uint32_t pgidx;
};

struct baldur_fastrpc_phy_page {
	uint64_t addr;
	uint64_t size;
};

/* One marshaled argument: either inline-copied into arena or zero-copy external DMA IOVA */
struct baldur_cdsp_karg {
	void    *ptr;       /* host buffer for inline copy-in / copy-out (NULL if is_dma) */
	uint32_t len;       /* byte length */
	bool     is_dma;    /* true = use dma_iova / dma_span directly (zero-copy!) */
	uint32_t dma_iova;  /* 4 KiB-aligned SMMU IOVA when is_dma == true */
	uint32_t dma_span;  /* 4 KiB-aligned mapped span when is_dma == true */
};

struct baldur_cdsp_invoke_plan {
	struct baldur_fastrpc_msg msg;
	uint32_t                  arg_arena_off[BALDUR_FRPC_MAX_BUFS];
	uint32_t                  meta_bytes;
	uint32_t                  arena_used;
};

/* Parse raw GLINK response (>= 12 B) into baldur_fastrpc_rsp (handles 24B rspv2 early wakeup). */
int baldur_cdsp_parse_rsp(const uint8_t *raw, size_t len, struct baldur_fastrpc_rsp *out);

/* Build metadata page + inline arg copies inside `arena_va` (4 KiB-aligned `arena_iova`)
 * and produce the 40-byte GLINK `baldur_fastrpc_msg` in `plan`. Zero bzero/memset calls. */
int baldur_cdsp_prepare_invoke(uint8_t *arena_va, uint32_t arena_iova, uint32_t arena_size,
                               uint32_t cb_reg, uint32_t pd, int32_t client_id,
                               uint64_t ctx_seq, uint32_t handle, uint32_t sc,
                               const struct baldur_cdsp_karg *args, uint32_t nbufs,
                               struct baldur_cdsp_invoke_plan *plan);

/* Copy inline output arguments back from `arena_va` to host buffers after DSP success. */
void baldur_cdsp_complete_invoke(const uint8_t *arena_va,
                                 const struct baldur_cdsp_invoke_plan *plan,
                                 uint32_t sc,
                                 struct baldur_cdsp_karg *args, uint32_t nbufs);

/* Validate that a contiguous carveout [addr, addr + size) lies cleanly inside CDSP or DTB region. */
bool baldur_cdsp_carveout_in_bounds(uint64_t addr, uint64_t size,
                                    uint64_t region_base, uint64_t region_size);

/* Volatile byte-safe zeroing helper (never emits ARM64 dc zva on Device-GRE / WC memory). */
void baldur_cdsp_wc_zero(volatile void *dst, size_t len);
void baldur_cdsp_wc_copy(volatile void *dst, const void *src, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BALDUR_CDSP_PROTO_H */
