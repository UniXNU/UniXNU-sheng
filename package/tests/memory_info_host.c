/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the sheng SMEM DDR-info parser (SM8550 item 603). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengMemoryInfo.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)

static unsigned char smem[SHENG_SMEM_SIZE];

static void put16(unsigned char *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

#define ITEM_OFFSET 0x10000u
#define ITEM_BYTES  0x200u

static void build_uncached(uint8_t manufacturer, uint8_t type, uint32_t max_freq_khz)
{
    memset(smem, 0, sizeof smem);
    put32(smem + 192, 1);                        /* smem_header initialized */
    put32(smem + 64 + 7 * 4, 12u << 16);        /* SBL version 12 */
    const uint32_t toc = sizeof smem - 0x1000u;
    const uint32_t part = 0x4000u, part_size = 0x8000u;
    put32(smem + toc, 0x434f5424u);             /* "$TOC" */
    put32(smem + toc + 4, 1);
    put32(smem + toc + 8, 1);
    put32(smem + toc + 32, part);
    put32(smem + toc + 36, part_size);
    put32(smem + toc + 44, 0xfffefffeu);
    put32(smem + toc + 48, 8);                  /* cacheline */
    put32(smem + part, 0x54525024u);            /* "$PRT" */
    put16(smem + part + 4, 0xfffe);
    put16(smem + part + 6, 0xfffe);
    put32(smem + part + 8, part_size);
    put32(smem + part + 12, 32 + 16 + ITEM_BYTES);
    put32(smem + part + 16, part_size);
    const uint32_t at = part + 32;
    put32(smem + at, 0xa5a5u | (SHENG_SMEM_DDR_ITEM << 16));
    put32(smem + at + 4, ITEM_BYTES);
    put32(smem + at + 8, 0);
    smem[at + 16] = manufacturer;
    smem[at + 17] = type;
    put32(smem + at + 16 + SHENG_DDR_FREQ_OFFSET, max_freq_khz);
    smem[at + 16 + SHENG_DDR_FREQ_OFFSET + 4] = 1;
    (void)ITEM_OFFSET;
}

static void build_cached(uint8_t manufacturer, uint8_t type, uint32_t max_freq_khz)
{
    memset(smem, 0, sizeof smem);
    put32(smem + 192, 1);
    put32(smem + 64 + 7 * 4, 12u << 16);
    const uint32_t toc = sizeof smem - 0x1000u;
    const uint32_t part = 0x4000u, part_size = 0x8000u;
    put32(smem + toc, 0x434f5424u);
    put32(smem + toc + 4, 1);
    put32(smem + toc + 8, 1);
    put32(smem + toc + 32, part);
    put32(smem + toc + 36, part_size);
    put32(smem + toc + 44, 0xfffefffeu);
    put32(smem + toc + 48, 8);
    put32(smem + part, 0x54525024u);
    put16(smem + part + 4, 0xfffe);
    put16(smem + part + 6, 0xfffe);
    put32(smem + part + 8, part_size);
    put32(smem + part + 12, 32);
    put32(smem + part + 16, part_size - 256);
    const uint32_t e = part + part_size - 16;
    put32(smem + e, 0xa5a5u | (SHENG_SMEM_DDR_ITEM << 16));
    put32(smem + e + 4, 128);
    put32(smem + e + 8, 0);
    const uint32_t data = e - 128;
    smem[data] = manufacturer;
    smem[data + 1] = type;
    put32(smem + data + SHENG_DDR_FREQ_OFFSET, max_freq_khz);
    smem[data + SHENG_DDR_FREQ_OFFSET + 4] = 1;
}

int main(void)
{
    uint8_t manufacturer = 0, type = 0;
    uint32_t offset = 0, length = 0;

    build_uncached(6, 8, 4200000);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == 0);
    CHECK(manufacturer == 6 && type == 8 && length == ITEM_BYTES);
    CHECK(offset == 0x4000u + 32u + 16u);
    uint32_t freq = sheng_smem_ddr_max_freq_khz(smem + offset, length);
    CHECK(freq == 4200000);
    CHECK(!strcmp(sheng_dram_type_name(type, freq), "LPDDR5X"));
    CHECK(!strcmp(sheng_dram_vendor_name(manufacturer), "SK Hynix"));

    build_uncached(1, 8, 3200000);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == 0);
    freq = sheng_smem_ddr_max_freq_khz(smem + offset, length);
    CHECK(!strcmp(sheng_dram_type_name(type, freq), "LPDDR5"));
    CHECK(!strcmp(sheng_dram_vendor_name(manufacturer), "Samsung"));

    build_uncached(255, 9, 4800000);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == 0);
    CHECK(!strcmp(sheng_dram_type_name(type, 0), "LPDDR5X"));
    CHECK(!strcmp(sheng_dram_vendor_name(manufacturer), "Micron"));

    build_cached(6, 7, 4266000);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == 0);
    CHECK(manufacturer == 6 && type == 7 && length == 128);
    CHECK(offset == 0x4000u + 0x8000u - 16u - 128u);
    freq = sheng_smem_ddr_max_freq_khz(smem + offset, length);
    CHECK(!strcmp(sheng_dram_type_name(type, freq), "LPDDR4X"));

    CHECK(sheng_dram_type_name(0, 0) == 0 && sheng_dram_vendor_name(0) == 0);
    CHECK(sheng_smem_ddr_max_freq_khz(smem + offset, 72) == 0);

    /* Header/version, TOC, partition bounds and item format checks. */
    build_uncached(6, 8, 4200000);
    put32(smem + 192, 0);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    build_uncached(6, 8, 4200000);
    put32(smem + 64 + 7 * 4, 11u << 16);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    build_uncached(6, 8, 4200000);
    const uint32_t toc = sizeof smem - 0x1000u;
    put32(smem + toc, 0);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    build_uncached(6, 8, 4200000);
    put32(smem + toc + 8, 0xffffffffu);
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    build_uncached(6, 8, 4200000);
    smem[0x4000] = 0;
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    build_uncached(6, 8, 4200000);
    put32(smem + 0x4000 + 32, 0xa5a50000u);  /* no canary */
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    build_uncached(6, 8, 4200000);
    put32(smem + 0x4000 + 32 + 4, 1);       /* item shorter than two bytes */
    CHECK(sheng_smem_ddr_info(smem, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    CHECK(sheng_smem_ddr_info(0, sizeof smem, &manufacturer, &type, &offset, &length) == -1);
    CHECK(sheng_smem_ddr_info(smem, 0x1001, &manufacturer, &type, &offset, &length) == -1);

    printf("memory info host: %u checks PASS\n", checks);
    return 0;
}
