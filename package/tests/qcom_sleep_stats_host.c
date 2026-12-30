/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../QcomSleepStats.h"

/* Helper to build a synthetic SM8550-like cmd-db image with ARC + BCM resources. */
static void build_test_cmd_db(uint8_t *db, size_t cap) {
    memset(db, 0, cap);
    *(uint32_t *)(db + 0) = 1u;
    *(uint32_t *)(db + 4) = QCOM_CMD_DB_MAGIC;

    /* Slave 0 (ARC rails, id=3): 5 entries (cx.lvl, mx.lvl, mxc.lvl, ebi.lvl, xo.lvl). */
    const uint16_t arc_heads = 0u;
    const uint16_t arc_data = 5u * 24u;
    *(uint16_t *)(db + 8 + 0) = 3u;
    *(uint16_t *)(db + 8 + 2) = arc_heads;
    *(uint16_t *)(db + 8 + 4) = arc_data;
    *(uint16_t *)(db + 8 + 6) = 5u;

    /* ARC aux level tables:
     *   std rails (cx/mx/mxc): {0, 16, 48, 64, 128, 192, 256, 384} -> NOM(256) = idx 6
     *   ebi.lvl: {0, 48, 128, 192, 224} -> NOM(256) clamps to idx 4
     *   xo.lvl:  {0, 1, 2, 3} -> level_count=4 -> xo_on = 3 */
    const uint16_t std_lvls[8] = {0, 16, 48, 64, 128, 192, 256, 384};
    const uint16_t ebi_lvls[5] = {0, 48, 128, 192, 224};
    const uint16_t xo_lvls[4]  = {0, 1, 2, 3};

    size_t data_off = 0u;
    struct { const char *name; uint32_t addr; const uint16_t *lvls; unsigned n; } arcs[5] = {
        {"cx.lvl",  0x30000u, std_lvls, 8u},
        {"mx.lvl",  0x30010u, std_lvls, 8u},
        {"mxc.lvl", 0x300a0u, std_lvls, 8u},
        {"ebi.lvl", 0x30020u, ebi_lvls, 5u},
        {"xo.lvl",  0x300c0u, xo_lvls,  4u},
    };
    for (unsigned i = 0; i < 5u; ++i) {
        uint8_t *e = db + 144u + arc_heads + 24u * i;
        memcpy(e, arcs[i].name, strlen(arcs[i].name));
        *(uint32_t *)(e + 16) = arcs[i].addr;
        *(uint16_t *)(e + 20) = (uint16_t)(arcs[i].n * 2u);
        *(uint16_t *)(e + 22) = (uint16_t)data_off;
        memcpy(db + 144u + arc_data + data_off, arcs[i].lvls, arcs[i].n * 2u);
        data_off += arcs[i].n * 2u;
    }

    /* Slave 1 (BCMs + VRM, id=5): 8 entries. */
    const uint16_t bcm_heads = (uint16_t)(arc_data + data_off);
    const uint16_t bcm_data  = (uint16_t)(bcm_heads + 8u * 24u);
    *(uint16_t *)(db + 24 + 0) = 5u;
    *(uint16_t *)(db + 24 + 2) = bcm_heads;
    *(uint16_t *)(db + 24 + 4) = bcm_data;
    *(uint16_t *)(db + 24 + 6) = 8u;

    struct { const char *name; uint32_t addr; } bcms[8] = {
        {"MC0",   0x50000u},
        {"SH0",   0x50004u},
        {"SN0",   0x50010u},
        {"SN7",   0x5002cu},
        {"MM0",   0x50030u},
        {"CN0",   0x50038u},
        {"ACV",   0x50068u},
        {"ldoa1", 0x40b00u},
    };
    for (unsigned i = 0; i < 8u; ++i) {
        uint8_t *e = db + 144u + bcm_heads + 24u * i;
        memcpy(e, bcms[i].name, strlen(bcms[i].name));
        const uint32_t addr = bcms[i].addr;
        const uint16_t zero = 0u;
        memcpy(e + 16, &addr, 4u);
        memcpy(e + 20, &zero, 2u);
        memcpy(e + 22, &zero, 2u);
    }
    assert(144u + bcm_data <= cap);
}

int main(void) {
    /* 1. Tag decoding */
    char tag[5];
    qcom_sleep_stat_tag(0x64736f61u, tag); /* "aosd" */
    assert(strcmp(tag, "aosd") == 0);
    qcom_sleep_stat_tag(0x20726464u, tag); /* "ddr " */
    assert(strcmp(tag, "ddr") == 0);
    qcom_sleep_stat_tag(0u, tag);
    assert(strcmp(tag, "?") == 0);

    /* 2. Effective ticks & ms conversion (19.2 MHz) */
    QcomSleepStatRecord rec = {
        .stat_type = 0x64737863u, /* "cxsd" */
        .count = 4u,
        .last_entered_at = 19200000ULL * 10ULL,
        .last_exited_at  = 19200000ULL * 8ULL, /* currently asleep */
        .accumulated     = 19200000ULL * 5ULL,
    };
    const uint64_t eff = qcom_sleep_stat_effective_ticks(&rec, 19200000ULL * 12ULL);
    assert(eff == 19200000ULL * 7ULL);
    assert(qcom_sleep_stat_ticks_to_ms(eff, 19200000ULL) == 7000ULL);

    /* 3. MMIO layout decoding (3 x 32-byte records at offset 0x48) */
    uint8_t sram[0x100];
    memset(sram, 0, sizeof sram);
    uint32_t *w = (uint32_t *)(sram + QCOM_RPMH_STATS_OFFSET);
    w[0] = 0x44534f41u; /* "AOSD" */
    w[1] = 3u;
    w[6] = 38400000u; /* 2000 ms @ 19.2 MHz */
    QcomSleepStatRecord out;
    memset(&out, 0, sizeof out);
    qcom_sleep_stat_read_mmio(sram, QCOM_RPMH_STATS_OFFSET, &out);
    assert(out.stat_type == 0x44534f41u && out.count == 3u && out.accumulated == 38400000ULL);
    qcom_sleep_stat_tag(out.stat_type, tag);
    assert(strcmp(tag, "AOSD") == 0);

    /* 4. APPS RSC v3 snapshot & ncpt/active_idle helpers */
    uint8_t rsc[0x3000];
    memset(rsc, 0, sizeof rsc);
    *(uint32_t *)(rsc + 0x00) = (3u << 16); /* v3 layout */
    *(uint32_t *)(rsc + 0x04) = 0x04010100u;
    *(uint32_t *)(rsc + 0x0c) = 0x800c8104u; /* SM8550 live prnt_chld -> ncpt = 16 */
    assert(qcom_apps_rsc_ncpt(0x800c8104u) == 16u);
    assert(qcom_apps_rsc_ncpt(0u) == 4u);

    const QcomRscLayout l3 = qcom_rsc_layout(3u << 16);
    const QcomRscLayout l2 = qcom_rsc_layout(2u << 16);
    /* Active TCSes busy when status bit 0 == 0, idle when all 3 have bit 0 == 1. */
    assert(qcom_apps_rsc_active_idle(rsc, &l3) == 0);
    for (unsigned t = 0; t < 3u; ++t) {
        *(uint32_t *)(rsc + QCOM_APPS_RSC_TCS_OFFSET + l3.tcs_stride * t + l3.status) = 1u;
    }
    assert(qcom_apps_rsc_active_idle(rsc, &l3) == 1);
    /* Sentinel active vote in TCS 0 must remain untouched by sleep/wake TCS programming. */
    *(uint32_t *)(rsc + QCOM_APPS_RSC_TCS_OFFSET + l3.cmd_addr) = 0x50038u;
    *(uint32_t *)(rsc + QCOM_APPS_RSC_TCS_OFFSET + l3.cmd_data) = 0x60000001u;

    /* 5. qcom_rpmh_tcs_invalidate & qcom_rpmh_sleep_wake_write (v3 & v2.7) */
    QcomRpmhWrite wr[256];
    assert(qcom_rpmh_tcs_invalidate(&l3, 3u, wr, 1u) == 0u);
    assert(qcom_rpmh_tcs_invalidate(&l3, 3u, wr, 2u) == 2u);
    assert(wr[0].offset == l3.tcs_stride * 3u + l3.cmd_enable && wr[0].value == 0u);
    assert(wr[1].offset == l3.tcs_stride * 3u + l3.control    && wr[1].value == 0u);

    const uint32_t test_addrs[2] = {0x30000u, 0x300c0u};
    const uint32_t test_vals[2]  = {0u, 0u};
    /* Bad arguments rejected */
    assert(qcom_rpmh_sleep_wake_write(&l3, 3u, 0u, test_addrs, test_vals, 0u, wr, 32u) == 0u);
    assert(qcom_rpmh_sleep_wake_write(&l3, 3u, 0u, test_addrs, test_vals, 17u, wr, 128u) == 0u);
    assert(qcom_rpmh_sleep_wake_write(&l3, 3u, 0u, test_addrs, test_vals, 2u, wr, 8u) == 0u);

    /* SLEEP_TCS (wait_for_compl=0): MSGID=0x10008, CONTROL=0 (never ACTIVE_MODE or TRIGGER) */
    unsigned nw = qcom_rpmh_sleep_wake_write(&l3, 3u, 0u, test_addrs, test_vals, 2u, wr, 32u);
    assert(nw == 9u);
    assert(wr[0].offset == l3.tcs_stride * 3u + l3.cmd_enable && wr[0].value == 0u);
    assert(wr[1].offset == l3.tcs_stride * 3u + l3.control    && wr[1].value == 0u);
    assert(wr[2].offset == l3.tcs_stride * 3u + l3.cmd_msgid  && wr[2].value == 0x10008u);
    assert(wr[3].offset == l3.tcs_stride * 3u + l3.cmd_addr   && wr[3].value == 0x30000u);
    assert(wr[4].offset == l3.tcs_stride * 3u + l3.cmd_data   && wr[4].value == 0u);
    assert(wr[5].offset == l3.tcs_stride * 3u + l3.cmd_stride + l3.cmd_msgid && wr[5].value == 0x10008u);
    assert(wr[8].offset == l3.tcs_stride * 3u + l3.cmd_enable && wr[8].value == 0x3u);

    /* WAKE_TCS (wait_for_compl=1) on v2.7: MSGID=0x10108, CONTROL=0 */
    nw = qcom_rpmh_sleep_wake_write(&l2, 5u, 1u, test_addrs, test_vals, 2u, wr, 32u);
    assert(nw == 9u);
    assert(wr[1].offset == l2.tcs_stride * 5u + l2.control && wr[1].value == 0u);
    assert(wr[2].offset == l2.tcs_stride * 5u + l2.cmd_msgid && wr[2].value == 0x10108u);
    assert(wr[5].offset == l2.tcs_stride * 5u + l2.cmd_stride + l2.cmd_msgid && wr[5].value == 0x10108u);
    assert(wr[8].offset == l2.tcs_stride * 5u + l2.cmd_enable && wr[8].value == 0x3u);

    /* 6. Synthetic SM8550 cmd-db reverse lookup */
    uint8_t db[2048];
    build_test_cmd_db(db, sizeof db);

    char rname[12];
    assert(qcom_cmd_db_name_for_addr(db, sizeof db, 0x50000u, rname) == 1 && strcmp(rname, "MC0") == 0);
    assert(qcom_cmd_db_name_for_addr(db, sizeof db, 0x40b04u, rname) == 1 && strcmp(rname, "ldoa1+4") == 0);
    assert(qcom_cmd_db_name_for_addr(db, sizeof db, 0x99999u, rname) == 0);

    puts("PASS: QcomSleepStats + QcomRpmh sleep/wake host tests");
    return 0;
}
