/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Lenovo Legion Tab Y700 Gen 5 (TB323FU / baldur, SM8850P / Kaanapali)
 * Dynamic Apps-SMMU Stage-1 4 KiB IOVA allocator & page-table manager for
 * Hexagon CDSP compute-cb buffers in [0x10040000, 0x90000000) (2 GiB dynamic IOVA).
 *
 * Strictly disjoint from the 256 KiB kernel FastRPC arena [0x10000000, 0x10040000).
 * Separates allocations by 4 KiB guard holes and invalidates TLB exclusively
 * via CB_TLBIASID + TLBSYNC (never CB_TLBIALL).
 * Pure freestanding C11; host ASan/UBSan testable.
 */
#ifndef BALDUR_CDSP_MMU_H
#define BALDUR_CDSP_MMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BALDUR_CDSP_ARENA_IOVA_BASE  0x10000000U /* 512 KiB dual-slot kernel FastRPC arena (static L3) */
#define BALDUR_CDSP_SLOT_SIZE        0x00040000U /* 256 KiB per slot (forward + reverse listener) */
#define BALDUR_CDSP_ARENA_IOVA_SIZE  0x00080000U
#define BALDUR_CDSP_LISTENER_IOVA    (BALDUR_CDSP_ARENA_IOVA_BASE + BALDUR_CDSP_SLOT_SIZE)
#define BALDUR_CDSP_DYN_IOVA_BASE    0x10200000U /* 2 MiB-aligned dynamic user DMA start */
#define BALDUR_CDSP_DYN_IOVA_END     0x90000000U /* 2046 MiB dynamic IOVA */
#define BALDUR_CDSP_MMU_PAGE_SIZE    4096U
#define BALDUR_CDSP_MMU_L3_SPAN      (512U * 4096U) /* 2 MiB per L3 table */
#define BALDUR_CDSP_MMU_MAX_MAPS     128U
#define BALDUR_CDSP_MMU_MAX_L3       1023U /* covers [0x10200000, 0x90000000) */

struct baldur_cdsp_mmu_pt_page {
	uint64_t *va;
	uint64_t  pa;
	void     *handle;
	uint32_t  live_entries;
};

struct baldur_cdsp_mmu_map {
	bool     used;
	uint32_t iova;
	uint32_t size; /* 4 KiB aligned mapped size (excluding guard page) */
};

struct baldur_cdsp_mmu_ops {
	void *ctx;
	bool (*alloc_pt_page)(void *ctx, uint64_t **va_out, uint64_t *pa_out, void **handle_out);
	void (*free_pt_page)(void *ctx, void *handle);
	void (*clean_cache)(void *ctx, const void *va, size_t bytes);
	bool (*tlb_sync)(void *ctx);
};

struct baldur_cdsp_mmu {
	struct baldur_cdsp_mmu_ops     ops;
	uint64_t                      *l1_va;
	uint64_t                      *l2_0_va; /* [0x00000000, 0x40000000) */
	struct baldur_cdsp_mmu_pt_page l2_extra[2]; /* [0x40000000, 0x80000000), [0x80000000, 0xC0000000) */
	struct baldur_cdsp_mmu_pt_page l3[BALDUR_CDSP_MMU_MAX_L3];
	struct baldur_cdsp_mmu_map     maps[BALDUR_CDSP_MMU_MAX_MAPS];
	uint32_t                       active_maps;
	uint32_t                       active_pages;
	bool sync_failed;
};

bool baldur_cdsp_mmu_init(struct baldur_cdsp_mmu *mmu,
                          const struct baldur_cdsp_mmu_ops *ops,
                          uint64_t *l1_va,
                          uint64_t *l2_0_va);

uint32_t baldur_cdsp_mmu_map_pages(struct baldur_cdsp_mmu *mmu,
                                   const uint64_t *phys_pages,
                                   uint32_t page_count);

uint32_t baldur_cdsp_mmu_map_input(struct baldur_cdsp_mmu *mmu,
                                   const uint64_t *phys_pages, uint32_t page_count);

bool baldur_cdsp_mmu_unmap(struct baldur_cdsp_mmu *mmu, uint32_t iova);

void baldur_cdsp_mmu_teardown(struct baldur_cdsp_mmu *mmu);

#ifdef __cplusplus
}
#endif

#endif /* BALDUR_CDSP_MMU_H */
