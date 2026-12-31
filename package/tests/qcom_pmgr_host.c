/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test suite for 3-layer QcomPMGR (QcomPmgrCore + Sm8550Pmgr + ShengPmgr). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "Sm8550Pmgr.h"
#include "ShengPmgr.h"
#include "QcomSleepStats.h"

static int g_checks = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        return 1; \
    } \
    g_checks++; \
} while (0)

typedef struct {
    uint32_t dom;
    uint32_t off;
    uint32_t val;
    int      used;
} MockReg;

typedef struct {
    uint32_t dom;
    uint32_t off;
    uint32_t val;
} WriteLog;

typedef struct {
    MockReg  regs[256];
    WriteLog log[128];
    unsigned log_count;
    uint32_t delay_total_us;
    uint32_t delay_at_log_idx;
} MockHw;

static MockReg *mock_slot(MockHw *hw, uint32_t dom, uint32_t off, int create)
{
    for (unsigned i = 0u; i < 256u; ++i) {
        if (hw->regs[i].used && hw->regs[i].dom == dom && hw->regs[i].off == off) {
            return &hw->regs[i];
        }
    }
    if (!create) return NULL;
    for (unsigned i = 0u; i < 256u; ++i) {
        if (!hw->regs[i].used) {
            hw->regs[i].dom = dom;
            hw->regs[i].off = off;
            hw->regs[i].val = 0u;
            hw->regs[i].used = 1;
            return &hw->regs[i];
        }
    }
    return NULL;
}

static void mock_set(MockHw *hw, uint32_t dom, uint32_t off, uint32_t val)
{
    MockReg *r = mock_slot(hw, dom, off, 1);
    assert(r != NULL);
    r->val = val;
}

static uint32_t mock_get(MockHw *hw, uint32_t dom, uint32_t off)
{
    MockReg *r = mock_slot(hw, dom, off, 0);
    return r ? r->val : 0u;
}

static int mock_read32(void *ctx, uint32_t dom, uint32_t off, uint32_t *out)
{
    *out = mock_get((MockHw *)ctx, dom, off);
    return 0;
}

static void sync_gdsc_hw(MockHw *hw, const QcomPmgrSocDesc *soc, uint32_t dom, uint32_t off, uint32_t val)
{
    for (uint32_t i = 0u; i < soc->gdsc_count; ++i) {
        const QcomPmgrGdscDesc *d = &soc->gdscs[i];
        if (d->domain != dom) continue;
        if ((d->flags & QCOM_PMGR_GDSC_F_VOTABLE) && off == d->collapse_ctrl) {
            const int on = (val & d->collapse_mask) == 0u;
            MockReg *gr = mock_slot(hw, dom, d->gdscr, 1);
            MockReg *sr = mock_slot(hw, dom, d->gdscr + 4u, 1);
            if (on) { gr->val |= QCOM_PMGR_GDSC_PWR_ON; sr->val = (sr->val | QCOM_PMGR_GDSC_CFG_PWR_UP_DONE) & ~QCOM_PMGR_GDSC_CFG_PWR_DN_DONE; }
            else    { gr->val &= ~QCOM_PMGR_GDSC_PWR_ON; sr->val = (sr->val | QCOM_PMGR_GDSC_CFG_PWR_DN_DONE) & ~QCOM_PMGR_GDSC_CFG_PWR_UP_DONE; }
        } else if (!(d->flags & QCOM_PMGR_GDSC_F_VOTABLE) && off == d->gdscr) {
            const int on = (val & QCOM_PMGR_GDSC_SW_COLLAPSE) == 0u;
            if (d->flags & QCOM_PMGR_GDSC_F_POLL_HW_CTRL) {
                MockReg *sr = mock_slot(hw, dom, d->status_reg, 1);
                if (on) sr->val |= QCOM_PMGR_GDSC_PWR_ON;
                else    sr->val &= ~QCOM_PMGR_GDSC_PWR_ON;
            } else if (d->flags & QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR) {
                MockReg *sr = mock_slot(hw, dom, d->gdscr + 4u, 1);
                if (on) sr->val = (sr->val | QCOM_PMGR_GDSC_CFG_PWR_UP_DONE) & ~QCOM_PMGR_GDSC_CFG_PWR_DN_DONE;
                else    sr->val = (sr->val | QCOM_PMGR_GDSC_CFG_PWR_DN_DONE) & ~QCOM_PMGR_GDSC_CFG_PWR_UP_DONE;
            } else {
                MockReg *gr = mock_slot(hw, dom, d->gdscr, 1);
                if (on) gr->val |= QCOM_PMGR_GDSC_PWR_ON;
                else    gr->val &= ~QCOM_PMGR_GDSC_PWR_ON;
            }
        }
    }
}

static int mock_write32(void *ctx, uint32_t dom, uint32_t off, uint32_t val)
{
    MockHw *hw = (MockHw *)ctx;
    mock_set(hw, dom, off, val);
    if (hw->log_count < 128u) {
        hw->log[hw->log_count].dom = dom;
        hw->log[hw->log_count].off = off;
        hw->log[hw->log_count].val = val;
        hw->log_count++;
    }
    sync_gdsc_hw(hw, sm8550_pmgr_soc_desc(), dom, off, val);
    return 0;
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    MockHw *hw = (MockHw *)ctx;
    hw->delay_total_us += us;
    hw->delay_at_log_idx = hw->log_count;
}

/* Synthetic SM8550 cmd-db with real multi-BCM VCDs, ARC levels, and VRM rails. */
static void build_cmd_db(uint8_t *db, size_t cap)
{
    memset(db, 0, cap);
    const uint32_t ver = 1u, magic = QCOM_CMD_DB_MAGIC;
    memcpy(db + 0, &ver, 4);
    memcpy(db + 4, &magic, 4);

    /* Slave 0 (ARC, id=3): 11 ARCs */
    static const char *const kArcs[] = {
        "xo.lvl", "mxc.lvl", "cx.lvl", "mx.lvl", "ebi.lvl", "mmcx.lvl",
        "gfx.lvl", "mss.lvl", "nsp.lvl", "lcx.lvl", "lmx.lvl"
    };
    const uint16_t arc_cnt = 11u;
    const uint16_t arc_heads = 0u;
    const uint16_t arc_data = arc_cnt * 24u;
    const uint16_t id_arc = 3u;
    memcpy(db + 8 + 0, &id_arc, 2);
    memcpy(db + 8 + 2, &arc_heads, 2);
    memcpy(db + 8 + 4, &arc_data, 2);
    memcpy(db + 8 + 6, &arc_cnt, 2);

    const uint16_t std_lvls[8] = {0, 16, 48, 64, 128, 192, 256, 384};
    const uint16_t xo_lvls[4]  = {0, 1, 2, 3};
    uint16_t dcur = 0u;
    for (unsigned i = 0u; i < arc_cnt; ++i) {
        uint8_t *e = db + 144u + arc_heads + 24u * i;
        memcpy(e, kArcs[i], strlen(kArcs[i]));
        const uint32_t addr = 0x30000u + 0x10u * i;
        memcpy(e + 16, &addr, 4);
        const uint16_t len = (i == 0u) ? sizeof xo_lvls : sizeof std_lvls;
        memcpy(e + 20, &len, 2);
        memcpy(e + 22, &dcur, 2);
        memcpy(db + 144u + arc_data + dcur, (i == 0u) ? xo_lvls : std_lvls, len);
        dcur += len;
    }

    /* Slave 1 (BCM, id=5): 19 BCMs with real shared VCD groups */
    static const struct { const char *name; uint32_t addr; uint8_t vcd; uint32_t unit; uint16_t width; } kBcms[] = {
        {"MC0",  0x50000u,  0u, 4200000u, 1u},
        {"ACV",  0x50068u,  0u, 1u,       1u},
        {"SH0",  0x50004u,  1u, 4200000u, 1u},
        {"SH1",  0x50008u,  1u, 1u,       1u},
        {"CN0",  0x50038u,  3u, 1000000u, 4u},
        {"CN1",  0x5003cu,  3u, 1u,       1u},
        {"SN0",  0x50010u,  4u, 1000000u, 1u},
        {"SN1",  0x50014u,  4u, 1u,       1u},
        {"SN2",  0x50018u,  4u, 1000000u, 4u},
        {"SN3",  0x5001cu,  5u, 1u,       1u},
        {"SN7",  0x5002cu,  5u, 1000000u, 4u},
        {"MM0",  0x50030u,  7u, 1000000u, 1u},
        {"MM1",  0x50034u,  7u, 1u,       1u},
        {"CE0",  0x50040u,  8u, 1u,       1u},
        {"CO0",  0x50044u,  9u, 1u,       1u},
        {"LP0",  0x50048u, 10u, 1u,       1u},
        {"QUP0", 0x50050u, 11u, 1u,       1u},
        {"QUP1", 0x50054u, 11u, 1u,       1u},
        {"QUP2", 0x50058u, 11u, 1u,       1u},
    };
    const uint16_t bcm_cnt = sizeof kBcms / sizeof kBcms[0];
    const uint16_t bcm_heads = (uint16_t)(arc_data + dcur);
    const uint16_t bcm_data  = (uint16_t)(bcm_heads + bcm_cnt * 24u);
    const uint16_t id_bcm = 5u;
    memcpy(db + 24 + 0, &id_bcm, 2);
    memcpy(db + 24 + 2, &bcm_heads, 2);
    memcpy(db + 24 + 4, &bcm_data, 2);
    memcpy(db + 24 + 6, &bcm_cnt, 2);
    for (unsigned i = 0u; i < bcm_cnt; ++i) {
        uint8_t *e = db + 144u + bcm_heads + 24u * i;
        memcpy(e, kBcms[i].name, strlen(kBcms[i].name));
        memcpy(e + 16, &kBcms[i].addr, 4);
        const uint16_t aux_len = 8u;
        const uint16_t aux_off = (uint16_t)(i * 8u);
        memcpy(e + 20, &aux_len, 2);
        memcpy(e + 22, &aux_off, 2);
        uint8_t *aux = db + 144u + bcm_data + aux_off;
        memcpy(aux + 0, &kBcms[i].unit, 4);
        memcpy(aux + 4, &kBcms[i].width, 2);
        aux[6] = kBcms[i].vcd;
        aux[7] = 0u;
    }

    /* Slave 2 (VRM, id=4): 9 VRMs */
    static const char *const kVrms[] = {
        "ldob9", "ldob15", "smpg5", "smpg2", "smpe4", "smpg4", "smpg6", "ldob12", "ldob13"
    };
    const uint16_t vrm_cnt = 9u;
    const uint16_t vrm_heads = (uint16_t)(bcm_data + bcm_cnt * 8u);
    const uint16_t vrm_data = (uint16_t)(vrm_heads + vrm_cnt * 24u);
    const uint16_t id_vrm = 4u;
    memcpy(db + 40 + 0, &id_vrm, 2);
    memcpy(db + 40 + 2, &vrm_heads, 2);
    memcpy(db + 40 + 4, &vrm_data, 2);
    memcpy(db + 40 + 6, &vrm_cnt, 2);
    for (unsigned i = 0u; i < vrm_cnt; ++i) {
        uint8_t *e = db + 144u + vrm_heads + 24u * i;
        memcpy(e, kVrms[i], strlen(kVrms[i]));
        const uint32_t addr = 0x40b00u + 0x10u * i;
        memcpy(e + 16, &addr, 4);
    }
    assert(144u + vrm_data <= cap);
}

static int test_boot_and_gdsc(void)
{
    MockHw hw;
    memset(&hw, 0, sizeof hw);
    QcomPmgrIo io = {&hw, mock_read32, mock_write32, mock_delay_us};
    QcomPmgrState st;
    const QcomPmgrSocDesc *soc = sm8550_pmgr_soc_desc();
    qcom_pmgr_init(&st, soc, NULL);

    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x52024u, 0x1fu);
    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x52020u, 0x16u);
    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x6b004u, 0xf822f800u);
    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x6b008u, QCOM_PMGR_GDSC_CFG_PWR_UP_DONE);
    CHECK(qcom_pmgr_sanitize_boot_votes(&st, &io) == QcomPmgrOk);
    CHECK(st.boot_sleep_vote_before == 0x1fu && st.boot_sleep_vote_after == 0u);
    CHECK(mock_get(&hw, SM8550_PMGR_DOM_GCC, 0x6b004u) & QCOM_PMGR_GDSC_RETAIN_FF_ENABLE);

    /* PWRSTS_RET_ON protection for pcie_0 and usb30_prim on suspend */
    CHECK(qcom_pmgr_gdsc_get(&st, &io, SM8550_PMGR_GDSC_PCIE_0) == QcomPmgrOk);
    CHECK(qcom_pmgr_gdsc_put(&st, &io, SM8550_PMGR_GDSC_PCIE_0, 1) == QcomPmgrErrRetOnProtected);
    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x39004u, QCOM_PMGR_GDSC_SW_COLLAPSE);
    CHECK(qcom_pmgr_gdsc_get(&st, &io, SM8550_PMGR_GDSC_USB30_PRIM) == QcomPmgrOk);
    CHECK(qcom_pmgr_gdsc_put(&st, &io, SM8550_PMGR_GDSC_USB30_PRIM, 1) == QcomPmgrErrRetOnProtected);
    CHECK(qcom_pmgr_gdsc_put(&st, &io, SM8550_PMGR_GDSC_PCIE_0, 0) == QcomPmgrOk);
    return 0;
}

static int test_atomic_sleep_clock_order(void)
{
    MockHw hw;
    memset(&hw, 0, sizeof hw);
    QcomPmgrIo io = {&hw, mock_read32, mock_write32, mock_delay_us};
    QcomPmgrState st;
    qcom_pmgr_init(&st, sm8550_pmgr_soc_desc(), NULL);

    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x39018u, 1u);     /* USB master CBCR */
    mock_set(&hw, SM8550_PMGR_DOM_GCC, 0x77018u, 1u);     /* UFS axi CBCR */
    mock_set(&hw, SM8550_PMGR_DOM_TCSR_CC, 0x108u, 1u);   /* TCSR USB3 clkref */
    mock_set(&hw, SM8550_PMGR_DOM_TCSR_CC, 0x110u, 1u);   /* TCSR UFS clkref */

    const uint32_t gated = qcom_pmgr_atomic_sleep_enter(&st, &io);
    CHECK(gated != 0u);
    CHECK(hw.log_count == 2u);
    /* Enter: CBCRs gated BEFORE TCSR_CC CLKREFs; UFS clocks stay running. */
    CHECK(hw.log[0].dom == SM8550_PMGR_DOM_GCC && hw.log[0].val == 0u);
    CHECK(hw.log[1].dom == SM8550_PMGR_DOM_TCSR_CC && hw.log[1].val == 0u);
    CHECK(mock_get(&hw, SM8550_PMGR_DOM_GCC, 0x77018u) == 1u);
    CHECK(mock_get(&hw, SM8550_PMGR_DOM_TCSR_CC, 0x110u) == 1u);

    hw.log_count = 0u;
    hw.delay_total_us = 0u;
    const uint32_t restored = qcom_pmgr_atomic_sleep_exit(&st, &io);
    CHECK(restored == gated);
    CHECK(hw.log_count == 2u);
    /* Exit: TCSR_CC CLKREFs restored BEFORE settle delay (100 us), then CBCRs */
    CHECK(hw.log[0].dom == SM8550_PMGR_DOM_TCSR_CC && hw.log[0].val == 1u);
    CHECK(hw.delay_total_us == 100u && hw.delay_at_log_idx == 1u);
    CHECK(hw.log[1].dom == SM8550_PMGR_DOM_GCC && hw.log[1].val == 1u);
    return 0;
}

static int test_rpmh_vcd_vrm_and_guards(void)
{
    uint8_t db[4096];
    build_cmd_db(db, sizeof db);

    QcomPmgrState st;
    const QcomPmgrSocDesc *soc = sm8550_pmgr_soc_desc();
    const QcomPmgrBoardDesc *board = sheng_pmgr_board_desc();

    /* SoC-only binding: exactly 30 SM8550 RPMh specs (19 BCM + 11 ARC), zero board VRMs. */
    qcom_pmgr_init(&st, soc, NULL);
    CHECK(qcom_pmgr_bind_cmd_db(&st, db, sizeof db) == QcomPmgrOk);
    CHECK(st.cmd_db_bound_count == 30u);
    CHECK(qcom_pmgr_rpmh_find(&st, "ldob9") < 0);
    {
        char soc_buf[2048];
        const size_t slen = qcom_pmgr_format_audit(&st, QCOM_PMGR_MODE_S3, 16u, soc_buf, sizeof soc_buf);
        CHECK(slen > 0u && strstr(soc_buf, "[pmgr sm8550] ") != NULL);
    }

    /* SoC + sheng board binding: 30 SoC + 9 board VRMs = 39 bound resources. */
    qcom_pmgr_init(&st, soc, board);
    CHECK(qcom_pmgr_bind_cmd_db(&st, db, sizeof db) == QcomPmgrOk);
    CHECK(st.cmd_db_bound_count == 39u);

    const int r_mc0  = qcom_pmgr_rpmh_find(&st, "MC0");
    const int r_acv  = qcom_pmgr_rpmh_find(&st, "ACV");
    const int r_sh0  = qcom_pmgr_rpmh_find(&st, "SH0");
    const int r_sn0  = qcom_pmgr_rpmh_find(&st, "SN0");
    const int r_mm0  = qcom_pmgr_rpmh_find(&st, "MM0");
    const int r_mmcx = qcom_pmgr_rpmh_find(&st, "mmcx.lvl");
    const int r_mxc  = qcom_pmgr_rpmh_find(&st, "mxc.lvl");
    const int r_xo   = qcom_pmgr_rpmh_find(&st, "xo.lvl");
    const int r_ldo15 = qcom_pmgr_rpmh_find(&st, "ldob15");
    const int r_ldo9  = qcom_pmgr_rpmh_find(&st, "ldob9");
    CHECK(r_mc0 >= 0 && r_acv >= 0 && r_sh0 >= 0 && r_sn0 >= 0 && r_mm0 >= 0);
    CHECK(st.rpmh[r_mc0].vcd == 0u && st.rpmh[r_acv].vcd == 0u);
    CHECK(st.rpmh[r_mm0].vcd == 7u && st.rpmh[r_xo].wake_floor_x == 3u && st.rpmh[r_mxc].wake_floor_x == 6u);
    CHECK(st.rpmh[r_mc0].bcm_unit == 4200000u && st.rpmh[r_mc0].bcm_width == 1u);

    /* Shared VRM refcount (ldob15 across WIFI + AUDIO) */
    QcomPmgrRpmhCmd cmds[8];
    unsigned n = 0u;
    CHECK(qcom_pmgr_vrm_update(&st, r_ldo15, SHENG_PMGR_CLIENT_WIFI, 1800u, 7u, 1, 0, 0, cmds, 3u, &n) == QcomPmgrOk);
    CHECK(n == 3u && cmds[0].addr == st.rpmh[r_ldo15].address + 8u && cmds[0].val == 7u);
    CHECK(cmds[1].addr == st.rpmh[r_ldo15].address + 0u && cmds[1].val == 1800u);
    CHECK(cmds[2].addr == st.rpmh[r_ldo15].address + 4u && cmds[2].val == 1u);
    CHECK(qcom_pmgr_vrm_update(&st, r_ldo15, SHENG_PMGR_CLIENT_AUDIO, 1800u, 7u, 1, 0, 0, cmds, 3u, &n) == QcomPmgrOk);
    CHECK(n == 0u); /* already on at same mV/mode */
    CHECK(qcom_pmgr_vrm_update(&st, r_ldo15, SHENG_PMGR_CLIENT_WIFI, 1800u, 7u, 0, 0, 0, cmds, 3u, &n) == QcomPmgrOk);
    CHECK(n == 0u); /* AUDIO still holds ldob15 */

    /* Sleep-droppable VRM (ldob9) held by Fingerprint */
    CHECK(qcom_pmgr_vrm_update(&st, r_ldo9, SHENG_PMGR_CLIENT_FINGERPRINT, 3000u, 7u, 1, 1, 0, cmds, 3u, &n) == QcomPmgrOk);
    CHECK(n == 3u);

    /* Multi-BCM VCD batch commit grouping (MC0 + ACV share VCD 0) */
    QcomPmgrBcmVoteReq reqs[3] = {
        {r_mc0, 8191u, 8191u, 1},
        {r_acv, 0u, 8u, 1},
        {r_sh0, 8191u, 8191u, 1},
    };
    CHECK(qcom_pmgr_bcm_batch_update(&st, SHENG_PMGR_CLIENT_CPUFREQ, reqs, 3u, 0, cmds, 8u, &n) == QcomPmgrOk);
    CHECK(n == 3u);
    CHECK((cmds[0].val & (1u << 30)) == 0u);  /* MC0 (VCD 0, not last) */
    CHECK((cmds[1].val & (1u << 30)) != 0u);  /* ACV (VCD 0, last) */
    CHECK((cmds[2].val & (1u << 30)) != 0u);  /* SH0 (VCD 1, last) */

    /* MDSS_CORE_GDSC hw_on=1 must SKIP mmcx.lvl and MM0 cleanly (no failure) */
    st.gdsc[SM8550_PMGR_GDSC_MDSS_CORE].hw_probed = 1u;
    st.gdsc[SM8550_PMGR_GDSC_MDSS_CORE].hw_on = 1u;
    QcomPmgrTcsPlan plan;
    CHECK(qcom_pmgr_build_sleep_tcs(&st, QCOM_PMGR_MODE_S3, 16u, &plan) == QcomPmgrOk);
    CHECK(st.gdsc_guard_skips == 2u);
    for (unsigned i = 0u; i < plan.sleep_count; ++i) {
        CHECK(plan.sleep_addr[i] != st.rpmh[r_mmcx].address);
        CHECK(plan.sleep_addr[i] != st.rpmh[r_mm0].address);
    }

    /* SN0 keeps minimal sleep floor (1, 1) */
    int saw_sn0 = 0;
    for (unsigned i = 0u; i < plan.sleep_count; ++i) {
        if (plan.sleep_addr[i] == st.rpmh[r_sn0].address) {
            saw_sn0 = 1;
            CHECK((plan.sleep_data[i] & 0x3fffffffu) == ((1u << 29) | (1u << 14) | 1u));
        }
    }
    CHECK(saw_sn0 == 1);

    /* VRM ldob9 writes addr + 0x4 = 0 in SLEEP, addr + 0x4 = 1 in WAKE (never addr + 0x0) */
    int saw_ldo9_sleep = 0, saw_ldo9_wake = 0;
    for (unsigned i = 0u; i < plan.sleep_count; ++i) {
        CHECK(plan.sleep_addr[i] != st.rpmh[r_ldo9].address);
        if (plan.sleep_addr[i] == st.rpmh[r_ldo9].address + 4u) {
            saw_ldo9_sleep = 1;
            CHECK(plan.sleep_data[i] == 0u);
        }
    }
    for (unsigned i = 0u; i < plan.wake_count; ++i) {
        if (plan.wake_addr[i] == st.rpmh[r_ldo9].address + 4u) {
            saw_ldo9_wake = 1;
            CHECK(plan.wake_data[i] == 1u);
        }
    }
    CHECK(saw_ldo9_sleep == 1 && saw_ldo9_wake == 1);

    /* Coupled-rail guard: blocking mxc.lvl while DDR BCM drops must return QcomPmgrErrCoupledRail */
    QcomPmgrRpmhCmd tmpCmd[1];
    unsigned tmpN = 0u;
    CHECK(qcom_pmgr_arc_update(&st, r_mxc, SHENG_PMGR_CLIENT_VIDEO, 5u, 0, 0, tmpCmd, 1u, &tmpN) == QcomPmgrOk);
    CHECK(qcom_pmgr_build_sleep_tcs(&st, QCOM_PMGR_MODE_S3, 16u, &plan) == QcomPmgrErrCoupledRail);
    CHECK(qcom_pmgr_arc_update(&st, r_mxc, SHENG_PMGR_CLIENT_VIDEO, 0u, 1, 0, tmpCmd, 1u, &tmpN) == QcomPmgrOk);

    /* Emit with ncpt=16 and verify no VCD group splits across TCS 3 -> TCS 4 */
    st.gdsc[SM8550_PMGR_GDSC_MDSS_CORE].hw_on = 0u;
    CHECK(qcom_pmgr_build_sleep_tcs(&st, QCOM_PMGR_MODE_S3, 16u, &plan) == QcomPmgrOk);
    const QcomRscLayout l3 = qcom_rsc_layout(3u << 16);
    QcomRpmhWrite wr[QCOM_PMGR_TCS_MAX_WRITES];
    const unsigned nw = qcom_pmgr_emit_sleep_tcs(soc, &l3, 16u, &plan, wr, QCOM_PMGR_TCS_MAX_WRITES);
    CHECK(nw > 0u);

    uint8_t rsc[0x3000];
    memset(rsc, 0, sizeof rsc);
    *(uint32_t *)(rsc + 0x00) = (3u << 16);
    for (unsigned i = 0u; i < nw; ++i) {
        const size_t off = QCOM_APPS_RSC_TCS_OFFSET + wr[i].offset;
        assert(off + 4u <= sizeof rsc);
        *(uint32_t *)(rsc + off) = wr[i].value;
    }
    QcomAppsRscSnapshot snap;
    memset(&snap, 0, sizeof snap);
    qcom_apps_rsc_read_snapshot(rsc, &snap);

    /* Verify VCD 11 (QUP0, QUP1, QUP2) is strictly inside a single TCS (not split). */
    int qup_tcs = -1;
    for (unsigned t = 3u; t <= 4u; ++t) {
        for (unsigned c = 0u; c < 16u; ++c) {
            if (!(snap.tcs[t].cmd_enable & (1u << c))) continue;
            const uint32_t a = snap.tcs[t].cmd_addr[c];
            if (a == 0x50050u || a == 0x50054u || a == 0x50058u) {
                if (qup_tcs < 0) qup_tcs = (int)t;
                CHECK(qup_tcs == (int)t);
            }
        }
    }
    CHECK(qup_tcs >= 3 && qup_tcs <= 4);

    /* Audit formatter smoke test */
    char buf[4096];
    const size_t len = qcom_pmgr_format_audit(&st, QCOM_PMGR_MODE_S3, 16u, buf, sizeof buf);
    CHECK(len > 0u && strstr(buf, "[pmgr sm8550/sheng]") != NULL && strstr(buf, "SN0") != NULL);

    /* Sleep-vote audit formatter: reports VRM sleep-TCS outcome and skipped BCM/ARC entries. */
    QcomPmgrTcsPlan sleep_plan;
    CHECK(qcom_pmgr_build_sleep_tcs(&st, QCOM_PMGR_MODE_S3, 16u, &sleep_plan) == QcomPmgrOk);
    char sleep_buf[4096];
    const size_t sleep_len = qcom_pmgr_format_sleep_audit(
        &st, &sleep_plan, QCOM_PMGR_MODE_S3, 16u, 0, sleep_buf, sizeof sleep_buf);
    CHECK(sleep_len > 0u && strstr(sleep_buf, "[pmgr last-sleep]") != NULL &&
          strstr(sleep_buf, "[pmgr sleep rail]") != NULL &&
          strstr(sleep_buf, "[pmgr sleep skip]") != NULL);
    return 0;
}

int main(void)
{
    if (test_boot_and_gdsc()) return 1;
    if (test_atomic_sleep_clock_order()) return 1;
    if (test_rpmh_vcd_vrm_and_guards()) return 1;
    printf("PASS: qcom_pmgr_host (%d checks)\n", g_checks);
    return 0;
}
