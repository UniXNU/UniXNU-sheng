/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Lenovo Legion Tab Y700 Gen 5 (TB323FU / baldur, SM8850P / Kaanapali)
 * Hexagon HTP v81 CDSP FastRPC Wire Engine & Carveout Validator.
 */
#include "BaldurCdspProto.h"

static uint32_t
align4k(uint32_t v)
{
	return (v + 4095U) & ~4095U;
}

static uint32_t
rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t
rd_le64(const uint8_t *p)
{
	return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4U) << 32);
}

void
baldur_cdsp_wc_zero(volatile void *dst, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	while (len > 0U && (((uintptr_t)p) & 7U) != 0U) {
		*p++ = 0U;
		--len;
	}
	volatile uint64_t *q = (volatile uint64_t *)p;
	while (len >= 8U) {
		*q++ = 0ULL;
		len -= 8U;
	}
	p = (volatile uint8_t *)q;
	while (len > 0U) {
		*p++ = 0U;
		--len;
	}
#if defined(__aarch64__) && defined(KERNEL)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

void
baldur_cdsp_wc_copy(volatile void *dst, const void *src, size_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	while (len > 0U && ((((uintptr_t)d) & 7U) != 0U || (((uintptr_t)s) & 7U) != 0U)) {
		*d++ = *s++;
		--len;
	}
	if ((((uintptr_t)d) & 7U) == 0U && (((uintptr_t)s) & 7U) == 0U) {
		volatile uint64_t *dq = (volatile uint64_t *)d;
		const uint64_t *sq = (const uint64_t *)s;
		while (len >= 8U) {
			*dq++ = *sq++;
			len -= 8U;
		}
		d = (volatile uint8_t *)dq;
		s = (const uint8_t *)sq;
	}
	while (len > 0U) {
		*d++ = *s++;
		--len;
	}
#if defined(__aarch64__) && defined(KERNEL)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static void
mcpy_plain(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0U; i < n; ++i) d[i] = s[i];
}

static void
mzero_plain(void *dst, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	for (size_t i = 0U; i < n; ++i) d[i] = 0U;
}

int
baldur_cdsp_parse_rsp(const uint8_t *raw, size_t len, struct baldur_fastrpc_rsp *out)
{
	if (!raw || !out || len < 12U) return -1;
	mzero_plain(out, sizeof(*out));
	out->ctx      = rd_le64(raw + 0U);
	out->retval   = (int32_t)rd_le32(raw + 8U);
	out->reserved = (len >= 16U) ? rd_le32(raw + 12U) : 0U;
	if (len >= 24U) {
		out->early_wake_time = rd_le32(raw + 16U);
		out->version         = rd_le32(raw + 20U);
		if (out->version != 2U || out->reserved > 3U) return -1;
		if (out->reserved == 1U || out->reserved == 2U) {
			out->is_early_wakeup = true;
		}
	}
	return 0;
}

int
baldur_cdsp_prepare_invoke(uint8_t *arena_va, uint32_t arena_iova, uint32_t arena_size,
                           uint32_t cb_reg, uint32_t pd, int32_t client_id,
                           uint64_t ctx_seq, uint32_t handle, uint32_t sc,
                           const struct baldur_cdsp_karg *args, uint32_t nbufs,
                           struct baldur_cdsp_invoke_plan *plan)
{
	if (!arena_va || !plan || arena_size < 0x10000U || (arena_iova & 0xFFFU) != 0U) {
		return -1;
	}
	const uint32_t nin  = BALDUR_FRPC_SCALARS_INBUFS(sc);
	const uint32_t nout = BALDUR_FRPC_SCALARS_OUTBUFS(sc);
	if ((sc & 0xFFU) || nin + nout != nbufs || nbufs > BALDUR_FRPC_MAX_BUFS) {
		return -2;
	}
	if (nbufs > 0U && !args) {
		return -2;
	}

	const uint32_t rpra_bytes  = nbufs * (uint32_t)sizeof(struct baldur_fastrpc_remote_buf);
	const uint32_t ibuf_bytes  = nbufs * (uint32_t)sizeof(struct baldur_fastrpc_invoke_buf);
	const uint32_t pages_bytes = nbufs * (uint32_t)sizeof(struct baldur_fastrpc_phy_page);
	const uint32_t meta_bytes  = rpra_bytes + ibuf_bytes + pages_bytes;
	const uint32_t meta_total  = meta_bytes + BALDUR_FRPC_META_TRAILER;
	if (meta_total < BALDUR_FRPC_META_TRAILER || meta_total > BALDUR_FRPC_META_PAGE_SZ ||
	    BALDUR_FRPC_META_PAGE_SZ > BALDUR_FRPC_ARGS_OFF) {
		return -3;
	}

	mzero_plain(plan, sizeof(*plan));
	uint8_t *meta = arena_va + BALDUR_FRPC_META_OFF;
	mzero_plain(meta, BALDUR_FRPC_META_PAGE_SZ);

	struct baldur_fastrpc_remote_buf *rpra  = (struct baldur_fastrpc_remote_buf *)meta;
	struct baldur_fastrpc_invoke_buf *ibuf  = (struct baldur_fastrpc_invoke_buf *)(meta + rpra_bytes);
	struct baldur_fastrpc_phy_page   *pages = (struct baldur_fastrpc_phy_page *)(meta + rpra_bytes + ibuf_bytes);

	uint32_t cursor = BALDUR_FRPC_ARGS_OFF;
	for (uint32_t i = 0U; i < nbufs; ++i) {
		const uint32_t blen = args[i].len;
		if (args[i].is_dma) {
			if (blen == 0U || args[i].dma_iova == 0U ||
			    (args[i].dma_iova & 0xFFFU) != 0U ||
			    args[i].dma_span < align4k(blen) ||
			    (args[i].dma_span & 0xFFFU) != 0U) {
				return -4;
			}
			plan->arg_arena_off[i] = 0U;
			rpra[i].pv    = (uint64_t)args[i].dma_iova;
			rpra[i].len   = (uint64_t)blen;
			ibuf[i].num   = 1U;
			ibuf[i].pgidx = i;
			pages[i].addr = baldur_cdsp_dsp_addr(cb_reg, args[i].dma_iova);
			pages[i].size = (uint64_t)args[i].dma_span;
			continue;
		}

		const uint32_t span = (blen > 0U) ? align4k(blen) : 4096U;
		if (cursor > arena_size || span > arena_size - cursor) {
			return -5;
		}
		plan->arg_arena_off[i] = cursor;
		const uint32_t iova = arena_iova + cursor;

		rpra[i].pv    = (blen > 0U) ? (uint64_t)iova : 0ULL;
		rpra[i].len   = (uint64_t)blen;
		ibuf[i].num   = (blen > 0U) ? 1U : 0U;
		ibuf[i].pgidx = i;
		pages[i].addr = (blen > 0U) ? baldur_cdsp_dsp_addr(cb_reg, iova) : 0ULL;
		pages[i].size = (blen > 0U) ? (uint64_t)span : 0ULL;

		if (blen > 0U) {
			if (i < nin && args[i].ptr) {
				mcpy_plain(arena_va + cursor, args[i].ptr, blen);
				if (span > blen) {
					mzero_plain(arena_va + cursor + blen, span - blen);
				}
			} else {
				mzero_plain(arena_va + cursor, span);
			}
		}
		cursor += span;
	}

	const bool info = handle == BALDUR_FRPC_HDL_DSP_UTILS && sc == BALDUR_FRPC_SC_DSP_GET_INFO;
	plan->msg.pid    = (handle == BALDUR_FRPC_HDL_INIT || info) ? 0 : client_id;
	plan->msg.tid    = client_id;
	plan->msg.ctx    = baldur_cdsp_make_ctx(ctx_seq ? ctx_seq : 1ULL, 1U, pd);
	plan->msg.handle = handle;
	plan->msg.sc     = sc;
	plan->msg.addr   = baldur_cdsp_dsp_addr(cb_reg, arena_iova + BALDUR_FRPC_META_OFF);
	plan->msg.size   = (uint64_t)align4k(meta_total);
	plan->meta_bytes = align4k(meta_total);
	plan->arena_used = cursor;
	return 0;
}

void
baldur_cdsp_complete_invoke(const uint8_t *arena_va,
                            const struct baldur_cdsp_invoke_plan *plan,
                            uint32_t sc,
                            struct baldur_cdsp_karg *args, uint32_t nbufs)
{
	if (!arena_va || !plan || !args) return;
	const uint32_t nin = BALDUR_FRPC_SCALARS_INBUFS(sc);
	for (uint32_t i = nin; i < nbufs && i < BALDUR_FRPC_MAX_BUFS; ++i) {
		if (!args[i].is_dma && args[i].len > 0U && args[i].ptr &&
		    plan->arg_arena_off[i] >= BALDUR_FRPC_ARGS_OFF) {
			mcpy_plain(args[i].ptr, arena_va + plan->arg_arena_off[i], args[i].len);
		}
	}
}

bool
baldur_cdsp_carveout_in_bounds(uint64_t addr, uint64_t size,
                               uint64_t region_base, uint64_t region_size)
{
	if (size == 0U || region_size == 0U) return false;
	if (addr < region_base) return false;
	const uint64_t end = addr + size;
	const uint64_t reg_end = region_base + region_size;
	if (end < addr || reg_end < region_base) return false;
	return end <= reg_end;
}
