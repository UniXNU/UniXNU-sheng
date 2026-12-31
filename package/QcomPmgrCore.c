/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SoC-agnostic pure-C11 implementation of QcomPMGR core engine.
 * Contains zero chip-specific enums, register offsets, or resource names. */
#include "QcomPmgr.h"
#include <stdarg.h>
#include <string.h>
#ifdef KERNEL
extern int snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4)));
extern int vsnprintf(char *, size_t, const char *, va_list) __attribute__((format(printf, 3, 0)));
#else
#include <stdio.h>
#endif

static int gdsc_index(const QcomPmgrState *st, uint32_t id)
{
    if (!st || !st->soc) return -1;
    for (uint32_t i = 0u; i < st->soc->gdsc_count && i < QCOM_PMGR_MAX_GDSCS; ++i) {
        if (st->soc->gdscs[i].id == id) return (int)i;
    }
    return -1;
}

const char *qcom_pmgr_client_name(const QcomPmgrState *st, uint32_t client_id)
{
    if (!st || !st->board || !st->board->client_names || client_id >= st->board->client_count) {
        return "?";
    }
    return st->board->client_names[client_id] ? st->board->client_names[client_id] : "?";
}

void qcom_pmgr_init(QcomPmgrState *st, const QcomPmgrSocDesc *soc, const QcomPmgrBoardDesc *board)
{
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->soc = soc;
    st->board = board;
}

static void bind_rpmh_specs(QcomPmgrState *st, const uint8_t *cmd_db, size_t cmd_db_bytes,
                            const QcomPmgrRpmhSpec *specs, uint32_t spec_count)
{
    if (!specs || !spec_count) return;
    for (uint32_t i = 0u; i < spec_count && st->rpmh_count < QCOM_PMGR_RPMH_MAX_RES; ++i) {
        const QcomPmgrRpmhSpec *sp = &specs[i];
        if (!sp->name || !sp->name[0]) continue;
        QcomPmgrRpmhRes *r = &st->rpmh[st->rpmh_count++];
        memset(r, 0, sizeof *r);
        snprintf(r->name, sizeof r->name, "%s", sp->name);
        r->kind = (uint8_t)sp->kind;
        r->flags = sp->flags;
        r->guard_gdsc = sp->guard_gdsc;
        r->sleep_floor_x = sp->sleep_floor_x;
        r->sleep_floor_y = sp->sleep_floor_y;
        r->wake_floor_x = sp->wake_floor_x;
        r->wake_floor_y = sp->wake_floor_y;

        QcomRpmhResource res;
        if (qcom_cmd_db_find(cmd_db, cmd_db_bytes, sp->name, &res) == QcomRpmhOk && res.address) {
            r->address = res.address;
            r->vcd = res.bcm_vcd;
            r->bcm_unit = res.bcm_unit;
            r->bcm_width = res.bcm_width;
            r->level_count = (uint16_t)res.level_count;
            r->bound = 1u;
            if (sp->kind == QCOM_PMGR_RPMH_ARC && sp->wake_floor_x != 0u) {
                uint32_t idx = 0u;
                if (sp->wake_floor_x == 0xffffu) {
                    idx = res.level_count > 1u ? (res.level_count - 1u) : 0u;
                } else if (qcom_rpmh_level_index(&res, sp->wake_floor_x, &idx) != QcomRpmhOk) {
                    idx = 0u;
                }
                r->wake_floor_x = (uint16_t)idx;
            }
            st->cmd_db_bound_count++;
        }
    }
}

int qcom_pmgr_bind_cmd_db(QcomPmgrState *st, const uint8_t *cmd_db, size_t cmd_db_bytes)
{
    if (!st || !st->soc || !cmd_db || cmd_db_bytes < 144u) return QcomPmgrErrArg;
    st->rpmh_count = 0u;
    st->cmd_db_bound_count = 0u;
    bind_rpmh_specs(st, cmd_db, cmd_db_bytes, st->soc->rpmh_specs, st->soc->rpmh_spec_count);
    if (st->board) {
        bind_rpmh_specs(st, cmd_db, cmd_db_bytes, st->board->rpmh_specs, st->board->rpmh_spec_count);
    }
    return st->cmd_db_bound_count > 0u ? QcomPmgrOk : QcomPmgrErrNotFound;
}

/* ---- GDSC helpers ---- */
static uint32_t gdsc_status_offset(const QcomPmgrGdscDesc *d)
{
    if (d->flags & QCOM_PMGR_GDSC_F_POLL_HW_CTRL) return d->status_reg;
    if (d->flags & QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR) return d->gdscr + 4u;
    return d->gdscr;
}

static int gdsc_status_matches(const QcomPmgrGdscDesc *d, uint32_t st, int want_on)
{
    if (d->flags & QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR) {
        return want_on ? ((st & QCOM_PMGR_GDSC_CFG_PWR_UP_DONE) != 0u)
                       : ((st & QCOM_PMGR_GDSC_CFG_PWR_DN_DONE) != 0u);
    }
    return want_on ? ((st & QCOM_PMGR_GDSC_PWR_ON) != 0u)
                   : ((st & QCOM_PMGR_GDSC_PWR_ON) == 0u);
}

static int gdsc_poll_pwr(const QcomPmgrIo *io, const QcomPmgrGdscDesc *d, int want_on, uint32_t *out_status)
{
    const uint32_t reg = gdsc_status_offset(d);
    uint32_t val = 0u;
    for (uint32_t waited = 0u; ; waited += 10u) {
        if (io->read32(io->ctx, d->domain, reg, &val) != 0) return QcomPmgrErrIo;
        if (gdsc_status_matches(d, val, want_on)) {
            if (out_status) *out_status = val;
            return QcomPmgrOk;
        }
        if (waited >= QCOM_PMGR_GDSC_POLL_US) break;
        if (io->delay_us) io->delay_us(io->ctx, 10u);
    }
    if (out_status) *out_status = val;
    return QcomPmgrErrTimeout;
}

int qcom_pmgr_gdsc_probe(QcomPmgrState *st, const QcomPmgrIo *io, uint32_t id)
{
    const int idx = gdsc_index(st, id);
    if (idx < 0 || !io || !io->read32) return QcomPmgrErrArg;
    const QcomPmgrGdscDesc *d = &st->soc->gdscs[idx];
    uint32_t g = 0u, s = 0u;
    if (io->read32(io->ctx, d->domain, d->gdscr, &g) != 0) return QcomPmgrErrIo;
    const uint32_t soff = gdsc_status_offset(d);
    if (soff == d->gdscr) s = g;
    else if (io->read32(io->ctx, d->domain, soff, &s) != 0) return QcomPmgrErrIo;
    QcomPmgrGdscState *gs = &st->gdsc[idx];
    gs->last_gdscr = g;
    gs->last_status = s;
    gs->hw_on = gdsc_status_matches(d, s, 1) ? 1u : 0u;
    gs->hw_probed = 1u;
    return QcomPmgrOk;
}

int qcom_pmgr_gdsc_probe_all(QcomPmgrState *st, const QcomPmgrIo *io)
{
    if (!st || !st->soc || !io || !io->read32) return QcomPmgrErrArg;
    int ok_any = 0;
    for (uint32_t i = 0u; i < st->soc->gdsc_count && i < QCOM_PMGR_MAX_GDSCS; ++i) {
        if (qcom_pmgr_gdsc_probe(st, io, st->soc->gdscs[i].id) == QcomPmgrOk) ok_any = 1;
    }
    return ok_any ? QcomPmgrOk : QcomPmgrErrIo;
}

int qcom_pmgr_sanitize_boot_votes(QcomPmgrState *st, const QcomPmgrIo *io)
{
    if (!st || !st->soc || !io || !io->read32 || !io->write32) return QcomPmgrErrArg;
    const QcomPmgrSocDesc *soc = st->soc;
    if (soc->has_sleep_vote_reg) {
        uint32_t before = 0u, after = 0u;
        if (io->read32(io->ctx, soc->sleep_vote_dom, soc->sleep_vote_reg, &before) != 0) {
            return QcomPmgrErrIo;
        }
        st->boot_sleep_vote_before = before;
        if (before != 0u) {
            if (io->write32(io->ctx, soc->sleep_vote_dom, soc->sleep_vote_reg, 0u) != 0) {
                return QcomPmgrErrIo;
            }
        }
        if (io->read32(io->ctx, soc->sleep_vote_dom, soc->sleep_vote_reg, &after) != 0) {
            return QcomPmgrErrIo;
        }
        st->boot_sleep_vote_after = after;
        st->boot_sleep_vote_sanitized = (after == 0u) ? 1u : 0u;
    } else {
        st->boot_sleep_vote_sanitized = 1u;
    }

    for (uint32_t i = 0u; i < soc->gdsc_count && i < QCOM_PMGR_MAX_GDSCS; ++i) {
        const QcomPmgrGdscDesc *d = &soc->gdscs[i];
        if (!(d->flags & QCOM_PMGR_GDSC_F_RETAIN_FF)) continue;
        if (qcom_pmgr_gdsc_probe(st, io, d->id) != QcomPmgrOk) continue;
        if (st->gdsc[i].hw_on && !(st->gdsc[i].last_gdscr & QCOM_PMGR_GDSC_RETAIN_FF_ENABLE)) {
            const uint32_t nv = st->gdsc[i].last_gdscr | QCOM_PMGR_GDSC_RETAIN_FF_ENABLE;
            if (io->write32(io->ctx, d->domain, d->gdscr, nv) == 0) {
                (void)qcom_pmgr_gdsc_probe(st, io, d->id);
            }
        }
    }
    return st->boot_sleep_vote_sanitized ? QcomPmgrOk : QcomPmgrErrIo;
}

int qcom_pmgr_gdsc_get(QcomPmgrState *st, const QcomPmgrIo *io, uint32_t id)
{
    const int idx = gdsc_index(st, id);
    if (idx < 0 || !io || !io->read32 || !io->write32) return QcomPmgrErrArg;
    const QcomPmgrGdscDesc *d = &st->soc->gdscs[idx];
    QcomPmgrGdscState *gs = &st->gdsc[idx];
    if (gs->refcount > 0u) {
        gs->refcount++;
        return QcomPmgrOk;
    }
    if (d->flags & QCOM_PMGR_GDSC_F_VOTABLE) {
        uint32_t v = 0u;
        if (io->read32(io->ctx, d->domain, d->collapse_ctrl, &v) != 0) return QcomPmgrErrIo;
        if (v & d->collapse_mask) {
            if (io->write32(io->ctx, d->domain, d->collapse_ctrl, v & ~d->collapse_mask) != 0) {
                return QcomPmgrErrIo;
            }
        }
    } else {
        uint32_t g = 0u;
        if (io->read32(io->ctx, d->domain, d->gdscr, &g) != 0) return QcomPmgrErrIo;
        if (g & QCOM_PMGR_GDSC_SW_COLLAPSE) {
            if (io->write32(io->ctx, d->domain, d->gdscr, g & ~QCOM_PMGR_GDSC_SW_COLLAPSE) != 0) {
                return QcomPmgrErrIo;
            }
        }
    }
    uint32_t status = 0u;
    const int prc = gdsc_poll_pwr(io, d, 1, &status);
    if (prc != QcomPmgrOk) {
        if (prc == QcomPmgrErrTimeout) gs->timeouts++;
        return prc;
    }
    uint32_t g = 0u;
    if (io->read32(io->ctx, d->domain, d->gdscr, &g) != 0) return QcomPmgrErrIo;
    uint32_t want = g;
    if (d->flags & QCOM_PMGR_GDSC_F_RETAIN_MEM) {
        want |= QCOM_PMGR_GDSC_RETAIN_MEM | QCOM_PMGR_GDSC_RETAIN_PERIPH;
    }
    if (d->flags & QCOM_PMGR_GDSC_F_RETAIN_FF) {
        want |= QCOM_PMGR_GDSC_RETAIN_FF_ENABLE;
    }
    if (want != g) {
        if (io->write32(io->ctx, d->domain, d->gdscr, want) != 0) return QcomPmgrErrIo;
        g = want;
    }
    gs->last_gdscr = g;
    gs->last_status = status;
    gs->hw_on = 1u;
    gs->hw_probed = 1u;
    gs->refcount = 1u;
    gs->enables++;
    return QcomPmgrOk;
}

int qcom_pmgr_gdsc_put(QcomPmgrState *st, const QcomPmgrIo *io, uint32_t id, int for_suspend)
{
    const int idx = gdsc_index(st, id);
    if (idx < 0 || !io || !io->read32 || !io->write32) return QcomPmgrErrArg;
    const QcomPmgrGdscDesc *d = &st->soc->gdscs[idx];
    QcomPmgrGdscState *gs = &st->gdsc[idx];
    if (gs->refcount > 1u) {
        gs->refcount--;
        return QcomPmgrOk;
    }
    if (for_suspend && (d->flags & QCOM_PMGR_GDSC_F_RET_ON)) {
        gs->ret_on_skips++;
        return QcomPmgrErrRetOnProtected;
    }
    if (d->flags & QCOM_PMGR_GDSC_F_VOTABLE) {
        uint32_t v = 0u;
        if (io->read32(io->ctx, d->domain, d->collapse_ctrl, &v) != 0) { gs->refcount = 0u; return QcomPmgrErrIo; }
        if (io->write32(io->ctx, d->domain, d->collapse_ctrl, v | d->collapse_mask) != 0) {
            gs->refcount = 0u; return QcomPmgrErrIo;
        }
    } else {
        uint32_t g = 0u;
        if (io->read32(io->ctx, d->domain, d->gdscr, &g) != 0) { gs->refcount = 0u; return QcomPmgrErrIo; }
        if (io->write32(io->ctx, d->domain, d->gdscr, g | QCOM_PMGR_GDSC_SW_COLLAPSE) != 0) {
            gs->refcount = 0u; return QcomPmgrErrIo;
        }
    }
    uint32_t status = 0u;
    const int prc = gdsc_poll_pwr(io, d, 0, &status);
    if (prc != QcomPmgrOk) {
        if (prc == QcomPmgrErrTimeout) gs->timeouts++;
        gs->refcount = 0u;
        return prc;
    }
    gs->refcount = 0u;
    gs->hw_on = 0u;
    gs->hw_probed = 1u;
    gs->last_status = status;
    gs->disables++;
    return QcomPmgrOk;
}

/* ---- Two-pass table-driven atomic sleep clock gating ---- */
uint32_t qcom_pmgr_atomic_sleep_enter(QcomPmgrState *st, const QcomPmgrIo *io)
{
    if (!st || !st->soc || !io || !io->read32 || !io->write32) return 0u;
    if (st->atomic_gated_mask != 0u) return st->atomic_gated_mask;
    const QcomPmgrSocDesc *soc = st->soc;
    const uint32_t n = soc->sleep_clk_count < QCOM_PMGR_MAX_SLEEP_CLKS
                           ? soc->sleep_clk_count
                           : QCOM_PMGR_MAX_SLEEP_CLKS;
    uint32_t gated = 0u;

    /* Pass 1: gate CBCR branch clocks first. */
    for (uint32_t i = 0u; i < n; ++i) {
        const QcomPmgrSleepClkDesc *d = &soc->sleep_clks[i];
        if (d->is_clkref) continue;
        uint32_t v = 0u;
        if (io->read32(io->ctx, d->domain, d->reg, &v) == 0 && (v & QCOM_PMGR_CBCR_CLK_ENABLE)) {
            if (io->write32(io->ctx, d->domain, d->reg, v & ~QCOM_PMGR_CBCR_CLK_ENABLE) == 0) {
                gated |= (1u << i);
            }
        }
    }
    /* Pass 2: gate CLKREF reference clocks last. */
    for (uint32_t i = 0u; i < n; ++i) {
        const QcomPmgrSleepClkDesc *d = &soc->sleep_clks[i];
        if (!d->is_clkref) continue;
        uint32_t v = 0u;
        if (io->read32(io->ctx, d->domain, d->reg, &v) == 0 && (v & QCOM_PMGR_CBCR_CLK_ENABLE)) {
            if (io->write32(io->ctx, d->domain, d->reg, v & ~QCOM_PMGR_CBCR_CLK_ENABLE) == 0) {
                gated |= (1u << i);
            }
        }
    }
    st->atomic_gated_mask = gated;
    st->atomic_enters++;
    return gated;
}

uint32_t qcom_pmgr_atomic_sleep_exit(QcomPmgrState *st, const QcomPmgrIo *io)
{
    if (!st || !st->soc || !io || !io->read32 || !io->write32) return 0u;
    const uint32_t gated = st->atomic_gated_mask;
    if (!gated) return 0u;
    const QcomPmgrSocDesc *soc = st->soc;
    const uint32_t n = soc->sleep_clk_count < QCOM_PMGR_MAX_SLEEP_CLKS
                           ? soc->sleep_clk_count
                           : QCOM_PMGR_MAX_SLEEP_CLKS;
    uint32_t restored = 0u;
    uint32_t max_settle = 0u;

    /* Pass 1: restore CLKREF reference clocks first and settle. */
    for (uint32_t i = 0u; i < n; ++i) {
        if (!(gated & (1u << i))) continue;
        const QcomPmgrSleepClkDesc *d = &soc->sleep_clks[i];
        if (!d->is_clkref) continue;
        uint32_t v = 0u;
        if (io->read32(io->ctx, d->domain, d->reg, &v) == 0 &&
            io->write32(io->ctx, d->domain, d->reg, v | QCOM_PMGR_CBCR_CLK_ENABLE) == 0) {
            restored |= (1u << i);
            if (d->settle_us > max_settle) max_settle = d->settle_us;
        }
    }
    if (max_settle > 0u && io->delay_us) io->delay_us(io->ctx, max_settle);

    /* Pass 2: restore CBCR branch clocks. */
    for (uint32_t i = 0u; i < n; ++i) {
        if (!(gated & (1u << i))) continue;
        const QcomPmgrSleepClkDesc *d = &soc->sleep_clks[i];
        if (d->is_clkref) continue;
        uint32_t v = 0u;
        if (io->read32(io->ctx, d->domain, d->reg, &v) == 0 &&
            io->write32(io->ctx, d->domain, d->reg, v | QCOM_PMGR_CBCR_CLK_ENABLE) == 0) {
            restored |= (1u << i);
        }
    }
    st->atomic_gated_mask = 0u;
    st->atomic_exits++;
    return restored;
}

/* ---- RPMh active vote ledger ---- */
int qcom_pmgr_rpmh_find(const QcomPmgrState *st, const char *name)
{
    if (!st || !name || !name[0]) return -1;
    for (uint32_t i = 0u; i < st->rpmh_count; ++i) {
        if (strcmp(st->rpmh[i].name, name) == 0) return (int)i;
    }
    return -1;
}

uint32_t qcom_pmgr_kbps_to_bcm_vote(const QcomPmgrRpmhRes *r, uint64_t kbps, uint32_t buswidth)
{
    if (kbps == 0u) return 0u;
    if (!r || !r->bcm_unit || !r->bcm_width || !buswidth) return 0x400u;
    const uint64_t scaled = (kbps * (uint64_t)r->bcm_width + (uint64_t)(buswidth - 1u)) / (uint64_t)buswidth;
    const uint64_t x = (scaled * 1000ull + (uint64_t)r->bcm_unit - 1ull) / (uint64_t)r->bcm_unit;
    if (x < 1ull) return 1u;
    return x > 0x3fffull ? 0x3fffu : (uint32_t)x;
}

static int set_client_vote(QcomPmgrRpmhRes *r, uint32_t client_id, uint32_t val_x, uint32_t val_y,
                           uint8_t mode, int enable, int allow_sleep_drop)
{
    int slot = -1;
    for (unsigned i = 0u; i < QCOM_PMGR_RPMH_MAX_CLIENTS; ++i) {
        if (r->votes[i].active && r->votes[i].client_id == (uint8_t)client_id) {
            slot = (int)i;
            break;
        }
    }
    if (!enable) {
        if (slot >= 0) memset(&r->votes[slot], 0, sizeof r->votes[slot]);
        return QcomPmgrOk;
    }
    if (slot < 0) {
        for (unsigned i = 0u; i < QCOM_PMGR_RPMH_MAX_CLIENTS; ++i) {
            if (!r->votes[i].active) {
                slot = (int)i;
                break;
            }
        }
    }
    if (slot < 0) return QcomPmgrErrNoSlot;
    QcomPmgrClientVote *cv = &r->votes[slot];
    cv->active = 1u;
    cv->client_id = (uint8_t)client_id;
    cv->allow_sleep_drop = allow_sleep_drop ? 1u : 0u;
    cv->mode = mode;
    cv->val_x = val_x;
    cv->val_y = val_y;
    return QcomPmgrOk;
}

int qcom_pmgr_rpmh_aggregate(const QcomPmgrState *st, int res_idx,
                             uint32_t *out_x, uint32_t *out_y, uint8_t *out_mode,
                             int *out_all_allow_sleep)
{
    if (!st || res_idx < 0 || (uint32_t)res_idx >= st->rpmh_count) return 0;
    const QcomPmgrRpmhRes *r = &st->rpmh[res_idx];
    uint32_t ax = 0u, ay = 0u;
    uint8_t amode = 0u;
    int active = 0;
    int all_allow = 1;

    for (unsigned i = 0u; i < QCOM_PMGR_RPMH_MAX_CLIENTS; ++i) {
        const QcomPmgrClientVote *cv = &r->votes[i];
        if (!cv->active) continue;
        if (r->kind == QCOM_PMGR_RPMH_BCM && (r->flags & QCOM_PMGR_RPMH_F_ENABLE_MASK)) {
            ay |= cv->val_y;
            if (cv->val_y != 0u) {
                active = 1;
                if (!cv->allow_sleep_drop) all_allow = 0;
            }
        } else if (r->kind == QCOM_PMGR_RPMH_VRM) {
            if (cv->val_y != 0u) {
                active = 1;
                ay = 1u;
                if (cv->val_x > ax) ax = cv->val_x;
                if (cv->mode > amode) amode = cv->mode;
                if (!cv->allow_sleep_drop) all_allow = 0;
            }
        } else {
            if (cv->val_x > ax) ax = cv->val_x;
            if (cv->val_y > ay) ay = cv->val_y;
            if (cv->val_x != 0u || cv->val_y != 0u) {
                active = 1;
                if (!cv->allow_sleep_drop) all_allow = 0;
            }
        }
    }
    if (out_x) *out_x = ax;
    if (out_y) *out_y = ay;
    if (out_mode) *out_mode = amode;
    if (out_all_allow_sleep) *out_all_allow_sleep = all_allow;
    return active;
}

int qcom_pmgr_arc_update(QcomPmgrState *st, int res_idx, uint32_t client_id,
                         uint32_t level_idx, int allow_sleep_drop, int force,
                         QcomPmgrRpmhCmd *out_cmds, unsigned max_cmds, unsigned *out_count)
{
    if (out_count) *out_count = 0u;
    if (!st || res_idx < 0 || (uint32_t)res_idx >= st->rpmh_count || !out_cmds || max_cmds < 1u) {
        return QcomPmgrErrArg;
    }
    QcomPmgrRpmhRes *r = &st->rpmh[res_idx];
    if (r->kind != QCOM_PMGR_RPMH_ARC || !r->bound) return QcomPmgrErrNotFound;
    const int rc = set_client_vote(r, client_id, level_idx, 0u, 0u, level_idx != 0u, allow_sleep_drop);
    if (rc != QcomPmgrOk) return rc;
    uint32_t ax = 0u;
    (void)qcom_pmgr_rpmh_aggregate(st, res_idx, &ax, NULL, NULL, NULL);
    if (!force && r->hw_valid && r->hw_x == ax) return QcomPmgrOk;
    out_cmds[0].addr = r->address;
    out_cmds[0].val = ax;
    if (out_count) *out_count = 1u;
    r->hw_valid = 1u;
    r->hw_x = ax;
    return QcomPmgrOk;
}

int qcom_pmgr_vrm_update(QcomPmgrState *st, int res_idx, uint32_t client_id,
                         uint32_t mv, uint8_t mode, int enable, int allow_sleep_drop, int force,
                         QcomPmgrRpmhCmd *out_cmds, unsigned max_cmds, unsigned *out_count)
{
    if (out_count) *out_count = 0u;
    if (!st || res_idx < 0 || (uint32_t)res_idx >= st->rpmh_count || !out_cmds || max_cmds < 3u) {
        return QcomPmgrErrArg;
    }
    QcomPmgrRpmhRes *r = &st->rpmh[res_idx];
    if (r->kind != QCOM_PMGR_RPMH_VRM || !r->bound) return QcomPmgrErrNotFound;
    const int rc = set_client_vote(r, client_id, mv, enable ? 1u : 0u, mode, enable, allow_sleep_drop);
    if (rc != QcomPmgrOk) return rc;
    uint32_t ax = 0u, ay = 0u;
    uint8_t amode = 0u;
    const int active = qcom_pmgr_rpmh_aggregate(st, res_idx, &ax, &ay, &amode, NULL);
    if (!force && r->hw_valid && r->hw_y == ay && (!active || (r->hw_x == ax && r->hw_mode == amode))) {
        return QcomPmgrOk;
    }
    unsigned n = 0u;
    if (active) {
        out_cmds[n].addr = r->address + 8u;
        out_cmds[n].val = amode;
        n++;
        out_cmds[n].addr = r->address + 0u;
        out_cmds[n].val = ax;
        n++;
        out_cmds[n].addr = r->address + 4u;
        out_cmds[n].val = 1u;
        n++;
    } else {
        out_cmds[n].addr = r->address + 4u;
        out_cmds[n].val = 0u;
        n++;
    }
    if (out_count) *out_count = n;
    r->hw_valid = 1u;
    r->hw_x = active ? ax : r->hw_x;
    r->hw_y = ay;
    r->hw_mode = active ? amode : r->hw_mode;
    return QcomPmgrOk;
}

typedef struct {
    int      res_idx;
    uint32_t addr;
    uint32_t ax;
    uint32_t ay;
    uint8_t  vcd;
} BcmBatchItem;

int qcom_pmgr_bcm_batch_update(QcomPmgrState *st, uint32_t client_id,
                               const QcomPmgrBcmVoteReq *reqs, unsigned req_count, int force,
                               QcomPmgrRpmhCmd *out_cmds, unsigned max_cmds, unsigned *out_count)
{
    if (out_count) *out_count = 0u;
    if (!st || !reqs || !req_count || req_count > QCOM_PMGR_MAX_BATCH_CMDS || !out_cmds || max_cmds < req_count) {
        return QcomPmgrErrArg;
    }
    BcmBatchItem items[QCOM_PMGR_MAX_BATCH_CMDS];
    unsigned count = 0u;

    for (unsigned i = 0u; i < req_count; ++i) {
        const int idx = reqs[i].res_idx;
        if (idx < 0 || (uint32_t)idx >= st->rpmh_count) return QcomPmgrErrArg;
        QcomPmgrRpmhRes *r = &st->rpmh[idx];
        if (r->kind != QCOM_PMGR_RPMH_BCM || !r->bound) continue;
        const int enable = (reqs[i].val_x != 0u || reqs[i].val_y != 0u) ? 1 : 0;
        const int rc = set_client_vote(r, client_id, reqs[i].val_x, reqs[i].val_y, 0u, enable, reqs[i].allow_sleep_drop);
        if (rc != QcomPmgrOk) return rc;
        uint32_t ax = 0u, ay = 0u;
        (void)qcom_pmgr_rpmh_aggregate(st, idx, &ax, &ay, NULL, NULL);
        if (!force && r->hw_valid && r->hw_x == ax && r->hw_y == ay) continue;
        items[count].res_idx = idx;
        items[count].addr = r->address;
        items[count].ax = ax;
        items[count].ay = ay;
        items[count].vcd = r->vcd;
        count++;
        r->hw_valid = 1u;
        r->hw_x = ax;
        r->hw_y = ay;
    }

    for (unsigned i = 1u; i < count; ++i) {
        BcmBatchItem key = items[i];
        unsigned j = i;
        while (j > 0u && (items[j - 1u].vcd > key.vcd ||
                          (items[j - 1u].vcd == key.vcd && items[j - 1u].addr > key.addr))) {
            items[j] = items[j - 1u];
            j--;
        }
        items[j] = key;
    }

    for (unsigned i = 0u; i < count; ++i) {
        const unsigned commit = (i + 1u == count) || (items[i].vcd != items[i + 1u].vcd);
        const unsigned valid = (items[i].ax != 0u || items[i].ay != 0u) ? 1u : 0u;
        out_cmds[i].addr = items[i].addr;
        out_cmds[i].val = QCOM_BCM_TCS_CMD(commit, valid, items[i].ax, items[i].ay);
    }
    if (out_count) *out_count = count;
    return QcomPmgrOk;
}

/* ---- Unified SLEEP/WAKE TCS synthesizer & VCD-preserving emitter ---- */
typedef struct {
    uint32_t addr;
    uint32_t sleep_x;
    uint32_t sleep_y;
    uint32_t wake_x;
    uint32_t wake_y;
    uint8_t  vcd;
    uint8_t  has_wake;
} SleepBcmPlanItem;

typedef struct {
    uint32_t addr;
    uint32_t sleep_val;
    uint32_t wake_val;
    uint8_t  has_wake;
} SleepSingleItem;

int qcom_pmgr_build_sleep_tcs(QcomPmgrState *st, QcomPmgrMode mode, unsigned ncpt,
                              QcomPmgrTcsPlan *plan)
{
    if (!st || !st->soc || !plan || ncpt == 0u || ncpt > QCOM_RPMH_MAX_TCS_CMDS) return QcomPmgrErrArg;
    memset(plan, 0, sizeof *plan);
    if (mode == QCOM_PMGR_MODE_OFF) {
        st->last_synth_rc = QcomPmgrOk;
        return QcomPmgrOk;
    }

    SleepBcmPlanItem bcms[QCOM_PMGR_RPMH_MAX_RES];
    SleepSingleItem singles[QCOM_PMGR_RPMH_MAX_RES];
    unsigned bcm_cnt = 0u, single_cnt = 0u;
    int dropped_coupled_src = 0;
    int has_coupled_dst_drop = 0;
    int need_coupled_dst = 0;

    for (uint32_t i = 0u; i < st->rpmh_count; ++i) {
        const QcomPmgrRpmhRes *r = &st->rpmh[i];
        if (!r->bound || !r->address) continue;
        if (r->flags & QCOM_PMGR_RPMH_F_COUPLED_DST) need_coupled_dst = 1;

        uint32_t ax = 0u, ay = 0u;
        int all_allow = 1;
        const int is_active = qcom_pmgr_rpmh_aggregate(st, (int)i, &ax, &ay, NULL, &all_allow);

        int eligible = 0;
        if (r->kind == QCOM_PMGR_RPMH_VRM) {
            if (!(r->flags & QCOM_PMGR_RPMH_F_VRM_SLEEP_OFF)) continue;
            if (is_active && all_allow) eligible = 1;
        } else {
            if (!(r->flags & QCOM_PMGR_RPMH_F_SLEEP_DROP)) continue;
            if (!is_active || all_allow) eligible = 1;
        }
        if (!eligible) continue;

        if (r->guard_gdsc >= 0) {
            const int gidx = gdsc_index(st, (uint32_t)r->guard_gdsc);
            if (gidx >= 0 && st->gdsc[gidx].hw_probed && st->gdsc[gidx].hw_on) {
                st->gdsc_guard_skips++;
                continue;
            }
        }

        if (r->flags & QCOM_PMGR_RPMH_F_COUPLED_SRC) dropped_coupled_src = 1;
        if (r->flags & QCOM_PMGR_RPMH_F_COUPLED_DST) has_coupled_dst_drop = 1;

        if (r->kind == QCOM_PMGR_RPMH_BCM) {
            SleepBcmPlanItem *it = &bcms[bcm_cnt++];
            it->addr = r->address;
            it->vcd = r->vcd;
            it->sleep_x = (r->flags & QCOM_PMGR_RPMH_F_ENABLE_MASK) ? 0u : r->sleep_floor_x;
            it->sleep_y = r->sleep_floor_y;
            if (is_active) {
                it->wake_x = (r->flags & QCOM_PMGR_RPMH_F_ENABLE_MASK) ? 0u : ax;
                it->wake_y = ay;
                it->has_wake = (it->wake_x || it->wake_y) ? 1u : 0u;
            } else {
                it->wake_x = (r->flags & QCOM_PMGR_RPMH_F_ENABLE_MASK) ? 0u : r->wake_floor_x;
                it->wake_y = r->wake_floor_y;
                it->has_wake = (it->wake_x || it->wake_y) ? 1u : 0u;
            }
        } else if (r->kind == QCOM_PMGR_RPMH_ARC) {
            SleepSingleItem *it = &singles[single_cnt++];
            it->addr = r->address;
            it->sleep_val = 0u;
            const uint32_t wval = (is_active && ax > 0u) ? ax : r->wake_floor_x;
            it->wake_val = wval;
            it->has_wake = wval > 0u ? 1u : 0u;
        } else if (r->kind == QCOM_PMGR_RPMH_VRM) {
            /* High-level Qualcomm VRM invariant: enable/disable is at base + 0x4, never +0x0. */
            SleepSingleItem *it = &singles[single_cnt++];
            it->addr = r->address + 4u;
            it->sleep_val = 0u;
            it->wake_val = is_active ? 1u : 0u;
            it->has_wake = is_active ? 1u : 0u;
        }
    }

    if (dropped_coupled_src && need_coupled_dst && !has_coupled_dst_drop) {
        st->sleep_synth_refused++;
        st->last_synth_rc = QcomPmgrErrCoupledRail;
        return QcomPmgrErrCoupledRail;
    }

    /* Sort BCMs stably by real cmd-db VCD, then address. */
    for (unsigned i = 1u; i < bcm_cnt; ++i) {
        SleepBcmPlanItem key = bcms[i];
        unsigned j = i;
        while (j > 0u && (bcms[j - 1u].vcd > key.vcd ||
                          (bcms[j - 1u].vcd == key.vcd && bcms[j - 1u].addr > key.addr))) {
            bcms[j] = bcms[j - 1u];
            j--;
        }
        bcms[j] = key;
    }

    /* Emit SLEEP BCMs with COMMIT set strictly on the last BCM of each VCD. */
    for (unsigned i = 0u; i < bcm_cnt; ++i) {
        if (plan->sleep_count >= QCOM_PMGR_TCS_MAX_CMDS) {
            st->sleep_synth_refused++;
            st->last_synth_rc = QcomPmgrErrTcsOverflow;
            return QcomPmgrErrTcsOverflow;
        }
        const unsigned commit = (i + 1u == bcm_cnt) || (bcms[i].vcd != bcms[i + 1u].vcd);
        const unsigned valid = (bcms[i].sleep_x || bcms[i].sleep_y) ? 1u : 0u;
        const unsigned idx = plan->sleep_count++;
        plan->sleep_addr[idx] = bcms[i].addr;
        plan->sleep_data[idx] = QCOM_BCM_TCS_CMD(commit, valid, bcms[i].sleep_x, bcms[i].sleep_y);
        plan->sleep_vcd[idx] = bcms[i].vcd;
    }

    /* Emit WAKE BCMs with COMMIT set strictly on the last wake-enabled BCM of each VCD. */
    for (unsigned i = 0u; i < bcm_cnt; ++i) {
        if (!bcms[i].has_wake) continue;
        if (plan->wake_count >= QCOM_PMGR_TCS_MAX_CMDS) {
            st->sleep_synth_refused++;
            st->last_synth_rc = QcomPmgrErrTcsOverflow;
            return QcomPmgrErrTcsOverflow;
        }
        unsigned next_same_vcd = 0u;
        for (unsigned k = i + 1u; k < bcm_cnt && bcms[k].vcd == bcms[i].vcd; ++k) {
            if (bcms[k].has_wake) { next_same_vcd = 1u; break; }
        }
        const unsigned commit = !next_same_vcd;
        const unsigned idx = plan->wake_count++;
        plan->wake_addr[idx] = bcms[i].addr;
        plan->wake_data[idx] = QCOM_BCM_TCS_CMD(commit, 1u, bcms[i].wake_x, bcms[i].wake_y);
        plan->wake_vcd[idx] = bcms[i].vcd;
    }

    /* Emit standalone ARC / VRM commands (vcd_group = QCOM_PMGR_VCD_NONE). */
    for (unsigned i = 0u; i < single_cnt; ++i) {
        if (plan->sleep_count >= QCOM_PMGR_TCS_MAX_CMDS) {
            st->sleep_synth_refused++;
            st->last_synth_rc = QcomPmgrErrTcsOverflow;
            return QcomPmgrErrTcsOverflow;
        }
        const unsigned sidx = plan->sleep_count++;
        plan->sleep_addr[sidx] = singles[i].addr;
        plan->sleep_data[sidx] = singles[i].sleep_val;
        plan->sleep_vcd[sidx] = QCOM_PMGR_VCD_NONE;
        if (singles[i].has_wake) {
            if (plan->wake_count >= QCOM_PMGR_TCS_MAX_CMDS) {
                st->sleep_synth_refused++;
                st->last_synth_rc = QcomPmgrErrTcsOverflow;
                return QcomPmgrErrTcsOverflow;
            }
            const unsigned widx = plan->wake_count++;
            plan->wake_addr[widx] = singles[i].addr;
            plan->wake_data[widx] = singles[i].wake_val;
            plan->wake_vcd[widx] = QCOM_PMGR_VCD_NONE;
        }
    }

    if (plan->sleep_count > st->soc->rsc_sleep_count * ncpt ||
        plan->wake_count > st->soc->rsc_wake_count * ncpt) {
        st->sleep_synth_refused++;
        st->last_synth_rc = QcomPmgrErrTcsOverflow;
        return QcomPmgrErrTcsOverflow;
    }

    st->sleep_synth_ok++;
    st->last_synth_rc = QcomPmgrOk;
    return QcomPmgrOk;
}

unsigned qcom_pmgr_emit_clear_tcs(const QcomPmgrSocDesc *soc, const QcomRscLayout *l,
                                  QcomRpmhWrite *writes, unsigned capacity)
{
    if (!soc || !l || !writes) return 0u;
    unsigned n = 0u;
    for (unsigned i = 0u; i < soc->rsc_sleep_count; ++i) {
        const unsigned k = qcom_rpmh_tcs_invalidate(l, soc->rsc_sleep_first + i, writes + n, capacity - n);
        if (!k) return 0u;
        n += k;
    }
    for (unsigned i = 0u; i < soc->rsc_wake_count; ++i) {
        const unsigned k = qcom_rpmh_tcs_invalidate(l, soc->rsc_wake_first + i, writes + n, capacity - n);
        if (!k) return 0u;
        n += k;
    }
    return n;
}

/* Bin-pack contiguous VCD groups without splitting any group across TCSes; standalone
 * commands (QCOM_PMGR_VCD_NONE) fill any remaining tail slot < ncpt. */
static int pack_tcs_group(const uint32_t *addrs, const uint32_t *datas, const uint8_t *vcds,
                          unsigned count, unsigned tcs_count, unsigned ncpt,
                          uint32_t out_addr[4][QCOM_RPMH_MAX_TCS_CMDS],
                          uint32_t out_data[4][QCOM_RPMH_MAX_TCS_CMDS],
                          unsigned out_used[4])
{
    if (tcs_count > 4u || ncpt == 0u || ncpt > QCOM_RPMH_MAX_TCS_CMDS) return 0;
    for (unsigned t = 0u; t < tcs_count; ++t) out_used[t] = 0u;

    unsigned i = 0u;
    while (i < count) {
        if (vcds[i] == QCOM_PMGR_VCD_NONE) {
            int placed = 0;
            for (unsigned t = 0u; t < tcs_count; ++t) {
                if (out_used[t] < ncpt) {
                    out_addr[t][out_used[t]] = addrs[i];
                    out_data[t][out_used[t]] = datas[i];
                    out_used[t]++;
                    placed = 1;
                    break;
                }
            }
            if (!placed) return 0;
            i++;
        } else {
            const uint8_t v = vcds[i];
            unsigned end = i + 1u;
            while (end < count && vcds[end] == v) end++;
            const unsigned grp = end - i;
            if (grp > ncpt) return 0;
            int placed = 0;
            for (unsigned t = 0u; t < tcs_count; ++t) {
                if (out_used[t] + grp <= ncpt) {
                    for (unsigned k = 0u; k < grp; ++k) {
                        out_addr[t][out_used[t] + k] = addrs[i + k];
                        out_data[t][out_used[t] + k] = datas[i + k];
                    }
                    out_used[t] += grp;
                    placed = 1;
                    break;
                }
            }
            if (!placed) return 0;
            i = end;
        }
    }
    return 1;
}

unsigned qcom_pmgr_emit_sleep_tcs(const QcomPmgrSocDesc *soc, const QcomRscLayout *l,
                                  unsigned ncpt, const QcomPmgrTcsPlan *plan,
                                  QcomRpmhWrite *writes, unsigned capacity)
{
    if (!soc || !l || !plan || !writes || ncpt == 0u || ncpt > QCOM_RPMH_MAX_TCS_CMDS) return 0u;
    uint32_t s_addr[4][QCOM_RPMH_MAX_TCS_CMDS], s_data[4][QCOM_RPMH_MAX_TCS_CMDS];
    uint32_t w_addr[4][QCOM_RPMH_MAX_TCS_CMDS], w_data[4][QCOM_RPMH_MAX_TCS_CMDS];
    unsigned s_used[4], w_used[4];

    if (!pack_tcs_group(plan->sleep_addr, plan->sleep_data, plan->sleep_vcd,
                        plan->sleep_count, soc->rsc_sleep_count, ncpt, s_addr, s_data, s_used) ||
        !pack_tcs_group(plan->wake_addr, plan->wake_data, plan->wake_vcd,
                        plan->wake_count, soc->rsc_wake_count, ncpt, w_addr, w_data, w_used)) {
        return 0u;
    }

    unsigned n = qcom_pmgr_emit_clear_tcs(soc, l, writes, capacity);
    if (!n) return 0u;

    for (unsigned t = 0u; t < soc->rsc_sleep_count; ++t) {
        if (!s_used[t]) continue;
        const unsigned k = qcom_rpmh_sleep_wake_write(l, soc->rsc_sleep_first + t, 0u,
                                                      s_addr[t], s_data[t], s_used[t],
                                                      writes + n, capacity - n);
        if (!k) return 0u;
        n += k;
    }
    for (unsigned t = 0u; t < soc->rsc_wake_count; ++t) {
        if (!w_used[t]) continue;
        const unsigned k = qcom_rpmh_sleep_wake_write(l, soc->rsc_wake_first + t, 1u,
                                                      w_addr[t], w_data[t], w_used[t],
                                                      writes + n, capacity - n);
        if (!k) return 0u;
        n += k;
    }
    return n;
}

/* ---- Audit formatter ---- */
static void pmgr_append(char *out, size_t cap, size_t *pos, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

static void pmgr_append(char *out, size_t cap, size_t *pos, const char *fmt, ...)
{
    if (!out || !pos || *pos + 1u >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const size_t rem = cap - *pos - 1u;
        *pos += (size_t)n < rem ? (size_t)n : rem;
    }
}

size_t qcom_pmgr_format_audit(const QcomPmgrState *st, QcomPmgrMode mode, unsigned ncpt,
                              char *out, size_t cap)
{
    if (!st || !st->soc || !out || cap == 0u) return 0u;
    size_t pos = 0u;
    out[0] = '\0';

    const char *soc_name = st->soc->soc_name ? st->soc->soc_name : "soc";
    if (st->board && st->board->board_name && st->board->board_name[0]) {
        pmgr_append(out, cap, &pos,
                    "[pmgr %s/%s] mode=%u bound=%u/%u sleep_vote=0x%x->0x%x(ok=%u) atomic=%u/%u\n",
                    soc_name, st->board->board_name,
                    (unsigned)mode, st->cmd_db_bound_count, st->rpmh_count,
                    st->boot_sleep_vote_before, st->boot_sleep_vote_after,
                    st->boot_sleep_vote_sanitized, st->atomic_enters, st->atomic_exits);
    } else {
        pmgr_append(out, cap, &pos,
                    "[pmgr %s] mode=%u bound=%u/%u sleep_vote=0x%x->0x%x(ok=%u) atomic=%u/%u\n",
                    soc_name,
                    (unsigned)mode, st->cmd_db_bound_count, st->rpmh_count,
                    st->boot_sleep_vote_before, st->boot_sleep_vote_after,
                    st->boot_sleep_vote_sanitized, st->atomic_enters, st->atomic_exits);
    }

    pmgr_append(out, cap, &pos, "[pmgr gdsc]");
    for (uint32_t i = 0u; i < st->soc->gdsc_count && i < QCOM_PMGR_MAX_GDSCS; ++i) {
        const QcomPmgrGdscDesc *d = &st->soc->gdscs[i];
        const QcomPmgrGdscState *gs = &st->gdsc[i];
        if (!gs->hw_probed && gs->refcount == 0u) continue;
        const int ff = (gs->last_gdscr & QCOM_PMGR_GDSC_RETAIN_FF_ENABLE) != 0u;
        pmgr_append(out, cap, &pos, " %s=%s(r=%u%s%s)",
                    d->name, gs->hw_on ? "ON" : "off", gs->refcount,
                    (d->flags & QCOM_PMGR_GDSC_F_RET_ON) ? ",ret" : "",
                    (gs->hw_on && (d->flags & QCOM_PMGR_GDSC_F_RETAIN_FF) && !ff) ? ",NO_FF!" : "");
    }
    pmgr_append(out, cap, &pos, "\n[pmgr rpmh]\n");

    for (uint32_t i = 0u; i < st->rpmh_count; ++i) {
        const QcomPmgrRpmhRes *r = &st->rpmh[i];
        if (!r->bound) continue;
        uint32_t ax = 0u, ay = 0u;
        int all_allow = 1;
        const int active = qcom_pmgr_rpmh_aggregate(st, (int)i, &ax, &ay, NULL, &all_allow);
        if (!active && !r->hw_valid && r->kind == QCOM_PMGR_RPMH_VRM) continue;
        pmgr_append(out, cap, &pos, "  %-8s @0x%05x vcd=%u act=%u/%u slp=%u/%u wf=%u/%u [",
                    r->name, r->address, r->vcd, ax, ay,
                    r->sleep_floor_x, r->sleep_floor_y, r->wake_floor_x, r->wake_floor_y);
        int first = 1;
        for (unsigned c = 0u; c < QCOM_PMGR_RPMH_MAX_CLIENTS; ++c) {
            if (!r->votes[c].active) continue;
            pmgr_append(out, cap, &pos, "%s%s:%u/%u%s",
                        first ? "" : ",",
                        qcom_pmgr_client_name(st, r->votes[c].client_id),
                        r->votes[c].val_x, r->votes[c].val_y,
                        r->votes[c].allow_sleep_drop ? "" : "*");
            first = 0;
        }
        pmgr_append(out, cap, &pos, "]\n");
    }

    QcomPmgrState tmp = *st;
    QcomPmgrTcsPlan preview;
    const int prc = qcom_pmgr_build_sleep_tcs(&tmp, mode, ncpt ? ncpt : 16u, &preview);
    pmgr_append(out, cap, &pos,
                "[pmgr plan] ncpt=%u sleep=%u wake=%u gdsc_skips=%u rc=%d (ok=%u ref=%u)\n",
                ncpt ? ncpt : 16u, preview.sleep_count, preview.wake_count,
                tmp.gdsc_guard_skips, prc, st->sleep_synth_ok, st->sleep_synth_refused);
    return pos;
}

static int sleep_plan_lookup(const QcomPmgrTcsPlan *plan, uint32_t addr, uint32_t *data)
{
    for (unsigned i = 0u; i < plan->sleep_count; ++i) {
        if (plan->sleep_addr[i] == addr) {
            if (data) *data = plan->sleep_data[i];
            return 1;
        }
    }
    return 0;
}

static int resource_guarded(const QcomPmgrState *st, const QcomPmgrRpmhRes *r)
{
    if (r->guard_gdsc < 0) return 0;
    const int gi = gdsc_index(st, (uint32_t)r->guard_gdsc);
    return gi >= 0 && st->gdsc[gi].hw_probed && st->gdsc[gi].hw_on;
}

size_t qcom_pmgr_format_sleep_audit(const QcomPmgrState *st, const QcomPmgrTcsPlan *plan,
                                    QcomPmgrMode mode, unsigned ncpt, int rc,
                                    char *out, size_t cap)
{
    if (!st || !st->soc || !plan || !out || cap == 0u) return 0u;
    size_t pos = 0u;
    out[0] = '\0';

    pmgr_append(out, cap, &pos,
                "[pmgr last-sleep] mode=%u ncpt=%u rc=%d sleep=%u wake=%u\n",
                (unsigned)mode, ncpt ? ncpt : 16u, rc,
                plan->sleep_count, plan->wake_count);

    /* Every board VRM rail: did the programmed SLEEP TCS actually turn it off? */
    for (uint32_t i = 0u; i < st->rpmh_count; ++i) {
        const QcomPmgrRpmhRes *r = &st->rpmh[i];
        if (!r->bound || r->kind != QCOM_PMGR_RPMH_VRM) continue;
        uint32_t ax = 0u, ay = 0u, data = 0u;
        int all_allow = 1;
        const int active = qcom_pmgr_rpmh_aggregate(st, (int)i, &ax, &ay, NULL, &all_allow);
        const int guarded = resource_guarded(st, r);
        const int in_plan = sleep_plan_lookup(plan, r->address + 4u, &data);
        const char *state;
        if (!active) state = "off(no-vote)";
        else if (guarded) state = "KEEP(guard)";
        else if (!all_allow) state = "KEEP(blocked)";
        else if (in_plan && data == 0u) state = "OFF(sleep-tcs=0)";
        else if (in_plan) state = "SLEEP(data!=0)";
        else state = "KEEP(no-tcs)";
        pmgr_append(out, cap, &pos, "[pmgr sleep rail] %-8s %-17s act=%u/%u", r->name, state, ax, ay);
        if (active && !all_allow) {
            int first = 1;
            for (unsigned c = 0u; c < QCOM_PMGR_RPMH_MAX_CLIENTS; ++c) {
                if (!r->votes[c].active || r->votes[c].allow_sleep_drop) continue;
                pmgr_append(out, cap, &pos, "%s%s*", first ? " blocked=" : ",", qcom_pmgr_client_name(st, r->votes[c].client_id));
                first = 0;
            }
        }
        if (guarded) {
            const int gi = gdsc_index(st, (uint32_t)r->guard_gdsc);
            if (gi >= 0) pmgr_append(out, cap, &pos, " guard=%s", st->soc->gdscs[gi].name);
        }
        pmgr_append(out, cap, &pos, "\n");
    }

    /* Non-VRM resources that are not fully dropped by the sleep plan. */
    pmgr_append(out, cap, &pos, "[pmgr sleep skip]");
    int any = 0;
    for (uint32_t i = 0u; i < st->rpmh_count; ++i) {
        const QcomPmgrRpmhRes *r = &st->rpmh[i];
        if (!r->bound || r->kind == QCOM_PMGR_RPMH_VRM || !(r->flags & QCOM_PMGR_RPMH_F_SLEEP_DROP)) continue;
        uint32_t ax = 0u, ay = 0u, data = 0u;
        int all_allow = 1;
        const int active = qcom_pmgr_rpmh_aggregate(st, (int)i, &ax, &ay, NULL, &all_allow);
        const int guarded = resource_guarded(st, r);
        const int in_plan = sleep_plan_lookup(plan, r->address, &data);
        const int floor = r->kind == QCOM_PMGR_RPMH_BCM && (r->sleep_floor_x || r->sleep_floor_y);
        if (guarded) {
            const int gi = gdsc_index(st, (uint32_t)r->guard_gdsc);
            pmgr_append(out, cap, &pos, " %s=guard(%s)", r->name, gi >= 0 ? st->soc->gdscs[gi].name : "?");
            any = 1;
        } else if (active && !all_allow) {
            pmgr_append(out, cap, &pos, " %s=blocked(", r->name);
            int first = 1;
            for (unsigned c = 0u; c < QCOM_PMGR_RPMH_MAX_CLIENTS; ++c) {
                if (!r->votes[c].active || r->votes[c].allow_sleep_drop) continue;
                pmgr_append(out, cap, &pos, "%s%s*", first ? "" : ",", qcom_pmgr_client_name(st, r->votes[c].client_id));
                first = 0;
            }
            pmgr_append(out, cap, &pos, ")");
            any = 1;
        } else if (!in_plan) {
            pmgr_append(out, cap, &pos, " %s=no-tcs", r->name);
            any = 1;
        } else if (floor) {
            pmgr_append(out, cap, &pos, " %s=floor(%u/%u)", r->name, r->sleep_floor_x, r->sleep_floor_y);
            any = 1;
        }
    }
    if (!any) pmgr_append(out, cap, &pos, " none");
    pmgr_append(out, cap, &pos, "\n");
    return pos;
}
