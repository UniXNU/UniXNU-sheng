/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Adapted from Baldur for Xiaomi Pad 6S Pro (sheng, SM8550)
 * Dynamic Apps-SMMU Stage-1 4 KiB IOVA allocator & page-table manager for
 * Hexagon CDSP compute-cb buffers in [0x60080000, 0xE0000000).
 */
#include "BaldurCdspMmu.h"

#include <string.h>

static uint64_t
cdsp_mmu_leaf(uint64_t pa)
{
	/* Normal WBWA (AttrIndx=1, MAIR=0xFF), AP=RW, Inner-SH (3), AF=1, nG=1, XN=0
	 * (Hexagon UserPD executes fastrpc_shell_unsigned_3 directly from initmem). */
	return (pa & 0xFFFFFFFFF000ULL) | 3ULL | (1ULL << 2) | (1ULL << 6) |
	       (3ULL << 8) | (1ULL << 10) | (1ULL << 11);
}

static uint32_t
l3_slot_for_iova(uint32_t iova)
{
	return (iova - BALDUR_CDSP_DYN_IOVA_BASE) / BALDUR_CDSP_MMU_L3_SPAN;
}

static uint64_t *
ensure_l2_for_iova(struct baldur_cdsp_mmu *mmu, uint32_t iova)
{
	const uint32_t l1_idx = iova >> 30;
	if (l1_idx == 1U) {
		return mmu->l2_static_va;
	}
	if (l1_idx < 2U || l1_idx > 3U) {
		return NULL;
	}
	struct baldur_cdsp_mmu_pt_page *l2e = &mmu->l2_extra[l1_idx - 2U];
	if (!l2e->va) {
		uint64_t *va = NULL;
		uint64_t pa = 0ULL;
		void *hdl = NULL;
		if (!mmu->ops.alloc_pt_page ||
		    !mmu->ops.alloc_pt_page(mmu->ops.ctx, &va, &pa, &hdl) ||
		    !va || !pa || (pa & 0xFFFULL) != 0ULL) {
			return NULL;
		}
		memset(va, 0, BALDUR_CDSP_MMU_PAGE_SIZE);
		if (mmu->ops.clean_cache) {
			mmu->ops.clean_cache(mmu->ops.ctx, va, BALDUR_CDSP_MMU_PAGE_SIZE);
		}
		l2e->va = va;
		l2e->pa = pa;
		l2e->handle = hdl;
		l2e->live_entries = 0U;
		mmu->l1_va[l1_idx] = (pa & 0xFFFFFFFFF000ULL) | 3ULL;
		if (mmu->ops.clean_cache) {
			mmu->ops.clean_cache(mmu->ops.ctx, &mmu->l1_va[l1_idx], sizeof(uint64_t));
		}
	}
	return l2e->va;
}

static struct baldur_cdsp_mmu_pt_page *
ensure_l3_for_iova(struct baldur_cdsp_mmu *mmu, uint32_t iova)
{
	const uint32_t slot = l3_slot_for_iova(iova);
	if (slot >= BALDUR_CDSP_MMU_MAX_L3) return NULL;
	struct baldur_cdsp_mmu_pt_page *l3 = &mmu->l3[slot];
	if (l3->va) return l3;

	uint64_t *l2 = ensure_l2_for_iova(mmu, iova);
	if (!l2) return NULL;

	uint64_t *va = NULL;
	uint64_t pa = 0ULL;
	void *hdl = NULL;
	if (!mmu->ops.alloc_pt_page ||
	    !mmu->ops.alloc_pt_page(mmu->ops.ctx, &va, &pa, &hdl) ||
	    !va || !pa || (pa & 0xFFFULL) != 0ULL) {
		return NULL;
	}
	memset(va, 0, BALDUR_CDSP_MMU_PAGE_SIZE);
	if (mmu->ops.clean_cache) {
		mmu->ops.clean_cache(mmu->ops.ctx, va, BALDUR_CDSP_MMU_PAGE_SIZE);
	}
	l3->va = va;
	l3->pa = pa;
	l3->handle = hdl;
	l3->live_entries = 0U;

	const uint32_t l2_idx = (iova >> 21) & 0x1FFU;
	l2[l2_idx] = (pa & 0xFFFFFFFFF000ULL) | 3ULL;
	if (mmu->ops.clean_cache) {
		mmu->ops.clean_cache(mmu->ops.ctx, &l2[l2_idx], sizeof(uint64_t));
	}
	const uint32_t l1_idx = iova >> 30;
	if (l1_idx == 2U || l1_idx == 3U) {
		mmu->l2_extra[l1_idx - 2U].live_entries++;
	}
	return l3;
}

static bool
range_overlaps_any(const struct baldur_cdsp_mmu *mmu, uint32_t start, uint32_t total_with_guard)
{
	const uint32_t end = start + total_with_guard;
	if (end < start || start < BALDUR_CDSP_DYN_IOVA_BASE || end > BALDUR_CDSP_DYN_IOVA_END) {
		return true;
	}
	for (uint32_t i = 0U; i < BALDUR_CDSP_MMU_MAX_MAPS; ++i) {
		if (!mmu->maps[i].used) continue;
		const uint32_t a = mmu->maps[i].iova;
		const uint32_t b = a + mmu->maps[i].size + BALDUR_CDSP_MMU_PAGE_SIZE;
		if (start < b && a < end) return true;
	}
	return false;
}

static uint32_t
find_free_iova(const struct baldur_cdsp_mmu *mmu, uint32_t size)
{
	const uint32_t need = size + BALDUR_CDSP_MMU_PAGE_SIZE;
	if (need < size || need > BALDUR_CDSP_DYN_IOVA_END - BALDUR_CDSP_DYN_IOVA_BASE) {
		return 0U;
	}
	/* Align >=1 MiB allocations (such as UserPD initmem) to 1 MiB for QuRT 1 MiB TLBs. */
	const uint32_t align_mask = (size >= 0x100000U) ? 0xFFFFFU : 0xFFFU;
	uint32_t best = 0U;
	const uint32_t start0 = (BALDUR_CDSP_DYN_IOVA_BASE + align_mask) & ~align_mask;
	if (start0 >= BALDUR_CDSP_DYN_IOVA_BASE &&
	    start0 <= BALDUR_CDSP_DYN_IOVA_END - need &&
	    !range_overlaps_any(mmu, start0, need)) {
		best = start0;
	}
	for (uint32_t i = 0U; i < BALDUR_CDSP_MMU_MAX_MAPS; ++i) {
		if (!mmu->maps[i].used) continue;
		const uint32_t raw = mmu->maps[i].iova + mmu->maps[i].size + BALDUR_CDSP_MMU_PAGE_SIZE;
		const uint32_t cand = (raw + align_mask) & ~align_mask;
		if (cand < raw || cand < BALDUR_CDSP_DYN_IOVA_BASE ||
		    cand > BALDUR_CDSP_DYN_IOVA_END - need) continue;
		if ((best == 0U || cand < best) && !range_overlaps_any(mmu, cand, need)) {
			best = cand;
		}
	}
	return best;
}

bool
baldur_cdsp_mmu_init(struct baldur_cdsp_mmu *mmu,
                     const struct baldur_cdsp_mmu_ops *ops,
                     uint64_t *l1_va,
                     uint64_t *l2_static_va)
{
	if (!mmu || !ops || !ops->alloc_pt_page || !ops->free_pt_page || !l1_va || !l2_static_va) {
		return false;
	}
	memset(mmu, 0, sizeof(*mmu));
	mmu->ops = *ops;
	mmu->l1_va = l1_va;
	mmu->l2_static_va = l2_static_va;
	return true;
}

static uint32_t
map_pages(struct baldur_cdsp_mmu *mmu, const uint64_t *phys_pages,
          uint32_t page_count, bool input_only)
{
	if (!mmu || mmu->sync_failed || !phys_pages || !page_count) return 0U;
	if (page_count > (BALDUR_CDSP_DYN_IOVA_END - BALDUR_CDSP_DYN_IOVA_BASE) / BALDUR_CDSP_MMU_PAGE_SIZE - 1U) {
		return 0U;
	}
	for (uint32_t p = 0U; p < page_count; ++p) {
		if (phys_pages[p] == 0ULL || (phys_pages[p] & 0xFFFULL) != 0ULL) return 0U;
	}

	uint32_t map_slot = BALDUR_CDSP_MMU_MAX_MAPS;
	for (uint32_t i = 0U; i < BALDUR_CDSP_MMU_MAX_MAPS; ++i) {
		if (!mmu->maps[i].used) {
			map_slot = i;
			break;
		}
	}
	if (map_slot >= BALDUR_CDSP_MMU_MAX_MAPS) return 0U;

	const uint32_t size = page_count * BALDUR_CDSP_MMU_PAGE_SIZE;
	const uint32_t base = find_free_iova(mmu, size);
	if (base == 0U) return 0U;

	uint32_t mapped = 0U;
	for (; mapped < page_count; ++mapped) {
		const uint32_t va = base + mapped * BALDUR_CDSP_MMU_PAGE_SIZE;
		struct baldur_cdsp_mmu_pt_page *l3 = ensure_l3_for_iova(mmu, va);
		if (!l3) break;
		const uint32_t idx = (va >> 12) & 0x1FFU;
		/* AP=11, PXN and UXN for imported input pages. The shell mapping
		 * still needs its original access attributes. */
		l3->va[idx] = cdsp_mmu_leaf(phys_pages[mapped]) |
		    (input_only ? ((1ULL << 7) | (3ULL << 53)) : 0ULL);
		l3->live_entries++;
	}

	if (mapped != page_count) {
rollback:
		for (uint32_t k = 0U; k < mapped; ++k) {
			const uint32_t va = base + k * BALDUR_CDSP_MMU_PAGE_SIZE;
			const uint32_t slot = l3_slot_for_iova(va);
			struct baldur_cdsp_mmu_pt_page *l3 = &mmu->l3[slot];
			if (l3->va) {
				l3->va[(va >> 12) & 0x1FFU] = 0ULL;
				if (l3->live_entries > 0U) l3->live_entries--;
			}
		}
		if (mapped > 0U && mmu->ops.clean_cache) {
			const uint32_t first_slot = l3_slot_for_iova(base);
			const uint32_t last_slot = l3_slot_for_iova(base + (mapped - 1U) * BALDUR_CDSP_MMU_PAGE_SIZE);
			for (uint32_t s = first_slot; s <= last_slot && s < BALDUR_CDSP_MMU_MAX_L3; ++s) {
				if (mmu->l3[s].va) {
					mmu->ops.clean_cache(mmu->ops.ctx, mmu->l3[s].va, BALDUR_CDSP_MMU_PAGE_SIZE);
				}
			}
		}
		if (mmu->ops.tlb_sync && !mmu->ops.tlb_sync(mmu->ops.ctx)) mmu->sync_failed = true;
		return 0U;
	}

	if (mmu->ops.clean_cache) {
		const uint32_t first_slot = l3_slot_for_iova(base);
		const uint32_t last_slot = l3_slot_for_iova(base + size - BALDUR_CDSP_MMU_PAGE_SIZE);
		for (uint32_t s = first_slot; s <= last_slot && s < BALDUR_CDSP_MMU_MAX_L3; ++s) {
			if (mmu->l3[s].va) {
				mmu->ops.clean_cache(mmu->ops.ctx, mmu->l3[s].va, BALDUR_CDSP_MMU_PAGE_SIZE);
			}
		}
	}
	if (mmu->ops.tlb_sync && !mmu->ops.tlb_sync(mmu->ops.ctx)) goto rollback;

	mmu->maps[map_slot].used = true;
	mmu->maps[map_slot].iova = base;
	mmu->maps[map_slot].size = size;
	mmu->active_maps++;
	mmu->active_pages += page_count;
	return base;
}

uint32_t
baldur_cdsp_mmu_map_pages(struct baldur_cdsp_mmu *mmu, const uint64_t *pages, uint32_t n)
{
	return map_pages(mmu, pages, n, false);
}

uint32_t
baldur_cdsp_mmu_map_input(struct baldur_cdsp_mmu *mmu, const uint64_t *pages, uint32_t n)
{
	return map_pages(mmu, pages, n, true);
}

bool
baldur_cdsp_mmu_unmap(struct baldur_cdsp_mmu *mmu, uint32_t iova)
{
	if (!mmu || mmu->sync_failed || iova < BALDUR_CDSP_DYN_IOVA_BASE || (iova & 0xFFFU) != 0U) {
		return false;
	}
	uint32_t slot_idx = BALDUR_CDSP_MMU_MAX_MAPS;
	for (uint32_t i = 0U; i < BALDUR_CDSP_MMU_MAX_MAPS; ++i) {
		if (mmu->maps[i].used && mmu->maps[i].iova == iova) {
			slot_idx = i;
			break;
		}
	}
	if (slot_idx >= BALDUR_CDSP_MMU_MAX_MAPS) return false;

	const uint32_t size = mmu->maps[slot_idx].size;
	const uint32_t pages = size / BALDUR_CDSP_MMU_PAGE_SIZE;
	const uint32_t first_l3 = l3_slot_for_iova(iova);
	const uint32_t last_l3 = l3_slot_for_iova(iova + size - BALDUR_CDSP_MMU_PAGE_SIZE);

	for (uint32_t p = 0U; p < pages; ++p) {
		const uint32_t va = iova + p * BALDUR_CDSP_MMU_PAGE_SIZE;
		const uint32_t s = l3_slot_for_iova(va);
		if (s < BALDUR_CDSP_MMU_MAX_L3 && mmu->l3[s].va) {
			mmu->l3[s].va[(va >> 12) & 0x1FFU] = 0ULL;
			if (mmu->l3[s].live_entries > 0U) mmu->l3[s].live_entries--;
		}
	}

	if (mmu->ops.clean_cache) {
		for (uint32_t s = first_l3; s <= last_l3 && s < BALDUR_CDSP_MMU_MAX_L3; ++s) {
			if (mmu->l3[s].va) {
				mmu->ops.clean_cache(mmu->ops.ctx, mmu->l3[s].va, BALDUR_CDSP_MMU_PAGE_SIZE);
			}
		}
	}

	/* Unlink empty dynamic L3 tables (disjoint from static arena [0x60000000, 0x60200000)). */
	bool unlinked = false;
	for (uint32_t s = first_l3; s <= last_l3 && s < BALDUR_CDSP_MMU_MAX_L3; ++s) {
		if (!mmu->l3[s].va || mmu->l3[s].live_entries != 0U) continue;
		const uint32_t s_iova = BALDUR_CDSP_DYN_IOVA_BASE + s * BALDUR_CDSP_MMU_L3_SPAN;
		const uint32_t l1_idx = s_iova >> 30;
		const uint32_t l2_idx = (s_iova >> 21) & 0x1FFU;
		uint64_t *l2 = (l1_idx == 1U) ? mmu->l2_static_va :
		               (l1_idx >= 2U && l1_idx <= 3U ? mmu->l2_extra[l1_idx - 2U].va : NULL);
		if (l2) {
			l2[l2_idx] = 0ULL;
			if (mmu->ops.clean_cache) {
				mmu->ops.clean_cache(mmu->ops.ctx, &l2[l2_idx], sizeof(uint64_t));
			}
			if (l1_idx == 2U || l1_idx == 3U) {
				if (mmu->l2_extra[l1_idx - 2U].live_entries > 0U) {
					mmu->l2_extra[l1_idx - 2U].live_entries--;
				}
			}
			unlinked = true;
		}
	}

	bool synced = true;
	if (mmu->ops.tlb_sync) {
		synced = mmu->ops.tlb_sync(mmu->ops.ctx);
	}

	if (!synced) { mmu->sync_failed = true; return false; }
	if (unlinked) {
		for (uint32_t s = first_l3; s <= last_l3 && s < BALDUR_CDSP_MMU_MAX_L3; ++s) {
			if (!mmu->l3[s].va || mmu->l3[s].live_entries != 0U) continue;
			if (mmu->ops.free_pt_page && mmu->l3[s].handle) {
				mmu->ops.free_pt_page(mmu->ops.ctx, mmu->l3[s].handle);
			}
			memset(&mmu->l3[s], 0, sizeof(mmu->l3[s]));
		}
	}

	mmu->maps[slot_idx].used = false;
	mmu->maps[slot_idx].iova = 0U;
	mmu->maps[slot_idx].size = 0U;
	if (mmu->active_maps > 0U) mmu->active_maps--;
	if (mmu->active_pages >= pages) mmu->active_pages -= pages;
	return synced;
}

void
baldur_cdsp_mmu_teardown(struct baldur_cdsp_mmu *mmu)
{
	if (!mmu || mmu->sync_failed) return;
	for (uint32_t i = 0U; i < BALDUR_CDSP_MMU_MAX_MAPS; ++i) {
		if (mmu->maps[i].used) {
			if (!baldur_cdsp_mmu_unmap(mmu, mmu->maps[i].iova)) return;
		}
	}
	for (uint32_t s = 0U; s < BALDUR_CDSP_MMU_MAX_L3; ++s) {
		if (mmu->l3[s].va && mmu->ops.free_pt_page && mmu->l3[s].handle) {
			mmu->ops.free_pt_page(mmu->ops.ctx, mmu->l3[s].handle);
		}
		memset(&mmu->l3[s], 0, sizeof(mmu->l3[s]));
	}
	for (uint32_t e = 0U; e < 2U; ++e) {
		if (mmu->l2_extra[e].va) {
			mmu->l1_va[e + 2U] = 0ULL;
			if (mmu->ops.clean_cache) {
				mmu->ops.clean_cache(mmu->ops.ctx, &mmu->l1_va[e + 2U], sizeof(uint64_t));
			}
		}
	}
	if (mmu->ops.tlb_sync && !mmu->ops.tlb_sync(mmu->ops.ctx)) {
		mmu->sync_failed = true;
		return;
	}
	for (uint32_t e = 0U; e < 2U; ++e) {
		if (mmu->l2_extra[e].va && mmu->ops.free_pt_page && mmu->l2_extra[e].handle) {
			mmu->ops.free_pt_page(mmu->ops.ctx, mmu->l2_extra[e].handle);
		}
		memset(&mmu->l2_extra[e], 0, sizeof(mmu->l2_extra[e]));
	}
	mmu->active_maps = 0U;
	mmu->active_pages = 0U;
}
