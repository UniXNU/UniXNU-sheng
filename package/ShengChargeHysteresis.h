/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Kernel-native wide-hysteresis hardware-bypass charge limiter for SM8550 sheng.
 *
 * Why deep-offset bypass via OP_BOARD_SET 0x70 (XM_PROP_SMART_CHG) instead of a static target:
 *   - On sheng, dual fuel-gauge SoC (pct) and ADSP internal battery-raw capacity (cap) differ by ~4%
 *     (e.g. pct=75 <-> cap=7900, pct=80 <-> cap=8400). Writing a static target such as 80 directly
 *     to ADSP while cap hovers around 7900..8000 triggers ADSP boundary hunting and UCSI/PD storms
 *     that can collapse 9V PD VBUS down to ~4.5V and reset USB-C hubs/displays.
 *   - NEVER write 0x2a (SHENG_BATTMGR_INPUT_SUSPEND): it cuts VBUS completely and drains the battery.
 *   - Instead, charge cleanly with XM_PROP_SMART_CHG = 0 until pct >= target (e.g. 80%), then
 *     engage deep hardware bypass with XM_PROP_SMART_CHG = 60 (well below both pct and ADSP cap,
 *     putting ADSP into zero-oscillation pure-bypass fcc=0 / 0 mA / stable 9V PD), and stay in
 *     bypass across a wide hysteresis band until pct <= target - band (default band 5 -> 75%).
 *   - Sleep steady-state: holds existing bypass state across system sleep without toggling 0x70,
 *     so low-SoC sleep charges normally and high-SoC sleep stays quietly in bypass.
 *   - Self-healing PD guardrail: if a 9V+ PD contract sags < 6500 mV across 2 spaced samples or
 *     UCSI change notifications storm (delta >= 12), backs off to 0 for 10 min (suppressing
 *     software thermal bypass during cooldown).
 *
 * Pure freestanding C11/C++17 header: zero floating-point, zero dynamic allocation. */
#ifndef SHENG_CHARGE_HYSTERESIS_H
#define SHENG_CHARGE_HYSTERESIS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_CH_DEFAULT_TARGET_PCT    80u
#define SHENG_CH_DEFAULT_BAND_PCT      5u
#define SHENG_CH_TARGET_MIN            65u   /* Guarantees exit_pct >= 60 (BYPASS_CMD_PCT) and soc > 60 in bypass */
#define SHENG_CH_TARGET_MAX            95u
#define SHENG_CH_BAND_MIN              2u
#define SHENG_CH_BAND_MAX              20u
#define SHENG_CH_BYPASS_CMD_PCT        60u   /* Deep hardware-bypass threshold sent to XM_PROP_SMART_CHG (0x70) */
#define SHENG_CH_CRITICAL_SOC_PCT      20u   /* Hard low-battery safety floor: never inhibit <= 20% */
#define SHENG_CH_FREEZE_TEMP_MC        0     /* < 0 C battery reading: yield to firmware JEITA */
#define SHENG_CH_INVALID_CYCLES_TRIP   3u    /* Consecutive invalid SoC cycles before fail-safe release */
#define SHENG_CH_HIGH_VBUS_MV          7500  /* 9V+ PD contract threshold that arms the 9V->5V sag detector */
#define SHENG_CH_LOW_VBUS_MV           6500  /* PD 9V->5V sag detection threshold (mV) */
#define SHENG_CH_LOW_VBUS_STREAK_TRIP  2u    /* Consecutive spaced sag samples to trip cooldown */
#define SHENG_CH_UCSI_DELTA_TRIP       12u   /* UCSI chg counter jump per sample window to trip cooldown */
#define SHENG_CH_GUARD_MIN_STEP_MS     5000u /* Minimum ms between guardrail samples */
#define SHENG_CH_COOLDOWN_MS           600000u /* 10 min cooldown after VBUS/UCSI guardrail trip */
#define SHENG_CH_FULL_ONCE_DONE_PCT    99u   /* Auto-clear one-shot 100% override at >= 99% or fully_charged */
#define SHENG_CH_DIAG_TEXT             256u

enum {
    SHENG_CH_STATE_OFF       = 0u,
    SHENG_CH_STATE_CHARGING  = 1u,
    SHENG_CH_STATE_BYPASS    = 2u,
    SHENG_CH_STATE_FULL_ONCE = 3u,
    SHENG_CH_STATE_COOLDOWN  = 4u,
    SHENG_CH_STATE_FAILSAFE  = 5u,
    SHENG_CH_STATE_INIT      = 6u,
};

typedef struct {
    uint8_t bypass_active;
    uint8_t cooldown_active;
    uint8_t was_external;
    uint8_t ucsi_prev_valid;
    uint8_t pd_high_vbus_seen;
    uint8_t adsp_fault_latched;
    uint8_t low_vbus_streak;
    uint8_t invalid_soc_streak;
    uint8_t last_state;
    uint8_t last_cmd_pct;
    uint32_t last_invalid_cycle;
    uint32_t last_guard_cycle;
    uint32_t vbus_guard_epoch;
    uint32_t ucsi_prev;
    uint64_t last_guard_ms;
    uint64_t cooldown_until_ms;
    uint32_t enters;
    uint32_t exits;
    uint32_t guardrail_trips;
    uint32_t failsafe_trips;
} ShengChargeHyst;

typedef struct {
    uint32_t target_pct;       /* 0 = hysteresis limiter off, 65..95 = enter-bypass target */
    uint32_t band_pct;         /* 2..20 = wide hysteresis band (default 5 -> 80/75) */
    uint8_t full_once_req;     /* 1 = temporary one-shot charge to 100% */
    uint8_t present;           /* battery present */
    uint8_t external_known;    /* AC state known */
    uint8_t external;          /* debounced external AC connected */
    uint8_t ac_pending_drop;   /* 1 while AC debounce is holding transient 1->0 drop */
    uint8_t charge_known;      /* dual fuel-gauge SoC reading valid for policy */
    int32_t soc_pct;           /* 0..100, or <0 if unknown */
    uint8_t fully_charged;     /* firmware status==4 or soc==100 */
    uint8_t temp_valid;        /* battery temperature reading valid */
    int32_t batt_temp_mc;      /* millidegrees C (e.g. 35000 = 35.0 C) */
    uint8_t is_pd_adapter;     /* 1 for PD / PD_DRP / PD_PPS (6..8) */
    int32_t usb_mv;            /* USB VBUS in mV (<=0 if unavailable) */
    uint32_t vbus_sample_epoch;/* wake/cable generation of usb_mv (must be >= st->vbus_guard_epoch to arm/trip) */
    uint8_t ucsi_valid;        /* 1 if ucsi_chg counter is available */
    uint32_t ucsi_chg;         /* monotonic UCSI chg counter (low 16 bits of native_usb_stats[43]) */
    uint8_t adsp_faulted;      /* bm.charge_limit_faulted */
    uint8_t sleeping;          /* systemSleeping: hold steady across system sleep */
    uint32_t cycle_seq;        /* bm.cycles_done */
    uint64_t now_ms;           /* monotonic ms */
} ShengChargeHystInput;

typedef struct {
    uint32_t cmd_limit_pct;        /* 0 or SHENG_CH_BYPASS_CMD_PCT (60) for sheng_battmgr_set_charge_limit */
    uint32_t enter_pct;            /* sanitized enter threshold (0 when off) */
    uint32_t exit_pct;             /* computed wide-hysteresis recharge threshold (0 when off) */
    uint8_t state;                 /* SHENG_CH_STATE_* */
    uint8_t active;                /* 1 when kernel wide-hysteresis limiter owns charge limiting */
    uint8_t allow_thermal_bypass;  /* 1 if thermal_bypass_v2 may superimpose when cmd_limit_pct == 0 */
    uint8_t clear_full_once;       /* 1 when caller should clear one-shot full-charge flag back to 0 */
    uint32_t cooldown_rem_s;       /* remaining guardrail cooldown seconds (0 when inactive) */
} ShengChargeHystOutput;

static inline int sheng_ch_target_valid(uint32_t target_pct)
{
    return target_pct == 0u || (target_pct >= SHENG_CH_TARGET_MIN && target_pct <= SHENG_CH_TARGET_MAX);
}

static inline int sheng_ch_band_valid(uint32_t band_pct)
{
    return band_pct >= SHENG_CH_BAND_MIN && band_pct <= SHENG_CH_BAND_MAX;
}

static inline uint32_t sheng_ch_sanitize_target(uint32_t target_pct)
{
    if (target_pct == 0u) return 0u;
    if (target_pct < SHENG_CH_TARGET_MIN) return SHENG_CH_TARGET_MIN;
    if (target_pct > SHENG_CH_TARGET_MAX) return SHENG_CH_TARGET_MAX;
    return target_pct;
}

static inline uint32_t sheng_ch_sanitize_band(uint32_t band_pct)
{
    if (band_pct < SHENG_CH_BAND_MIN) return SHENG_CH_BAND_MIN;
    if (band_pct > SHENG_CH_BAND_MAX) return SHENG_CH_BAND_MAX;
    return band_pct;
}

static inline uint32_t sheng_ch_compute_exit_pct(uint32_t enter_pct, uint32_t band_pct)
{
    if (enter_pct == 0u) return 0u;
    /* Keep exit_pct >= SHENG_CH_BYPASS_CMD_PCT (60) so soc_pct in BYPASS is always > 60 (ADSP cap >= 65)
     * and matches ShengBattmgr.c bypass_holding (s->percent >= charge_limit_pct). */
    const uint32_t floor_pct = SHENG_CH_BYPASS_CMD_PCT;
    uint32_t exit_pct = (enter_pct > band_pct + floor_pct) ? (enter_pct - band_pct) : floor_pct;
    if (exit_pct >= enter_pct && enter_pct > 1u) exit_pct = enter_pct - 1u;
    return exit_pct;
}

static inline const char *sheng_ch_state_name(uint8_t state)
{
    switch (state) {
    case SHENG_CH_STATE_OFF:       return "off";
    case SHENG_CH_STATE_CHARGING:  return "charging";
    case SHENG_CH_STATE_BYPASS:    return "bypass";
    case SHENG_CH_STATE_FULL_ONCE: return "full-once";
    case SHENG_CH_STATE_COOLDOWN:  return "cooldown";
    case SHENG_CH_STATE_FAILSAFE:  return "failsafe";
    case SHENG_CH_STATE_INIT:      return "init";
    default:                       return "unknown";
    }
}

static inline void sheng_charge_hyst_init(ShengChargeHyst *st)
{
    if (!st) return;
    st->bypass_active = 0u;
    st->cooldown_active = 0u;
    st->was_external = 0u;
    st->ucsi_prev_valid = 0u;
    st->pd_high_vbus_seen = 0u;
    st->adsp_fault_latched = 0u;
    st->low_vbus_streak = 0u;
    st->invalid_soc_streak = 0u;
    st->last_state = SHENG_CH_STATE_OFF;
    st->last_cmd_pct = 0u;
    st->last_invalid_cycle = 0u;
    st->last_guard_cycle = 0u;
    st->vbus_guard_epoch = 0u;
    st->ucsi_prev = 0u;
    st->last_guard_ms = 0u;
    st->cooldown_until_ms = 0u;
    st->enters = 0u;
    st->exits = 0u;
    st->guardrail_trips = 0u;
    st->failsafe_trips = 0u;
}

static inline void sheng_charge_hyst_reset_vbus_guard_epoch(ShengChargeHyst *st, uint32_t min_epoch)
{
    if (!st) return;
    st->pd_high_vbus_seen = 0u;
    st->low_vbus_streak = 0u;
    st->ucsi_prev_valid = 0u;
    if (min_epoch > st->vbus_guard_epoch) st->vbus_guard_epoch = min_epoch;
}

static inline void sheng_charge_hyst_reset_vbus_guard(ShengChargeHyst *st)
{
    sheng_charge_hyst_reset_vbus_guard_epoch(st, 0u);
}

static inline void sheng_charge_hyst_step(ShengChargeHyst *st,
                                          const ShengChargeHystInput *in,
                                          ShengChargeHystOutput *out)
{
    if (!out) return;
    out->cmd_limit_pct = 0u;
    out->enter_pct = 0u;
    out->exit_pct = 0u;
    out->state = SHENG_CH_STATE_OFF;
    out->active = 0u;
    out->allow_thermal_bypass = 1u;
    out->clear_full_once = 0u;
    out->cooldown_rem_s = 0u;
    if (!st || !in) return;

    const uint32_t enter_pct = sheng_ch_sanitize_target(in->target_pct);
    const uint32_t band_pct = sheng_ch_sanitize_band(in->band_pct ? in->band_pct : SHENG_CH_DEFAULT_BAND_PCT);

    /* 1. Limiter disabled: reset policy state (including fault latch & any stale full-once) and hand back to legacy control. */
    if (enter_pct == 0u) {
        if (in->full_once_req) out->clear_full_once = 1u;
        st->bypass_active = 0u;
        st->cooldown_active = 0u;
        st->adsp_fault_latched = 0u;
        st->pd_high_vbus_seen = 0u;
        st->low_vbus_streak = 0u;
        st->invalid_soc_streak = 0u;
        st->ucsi_prev_valid = 0u;
        st->last_state = SHENG_CH_STATE_OFF;
        st->last_cmd_pct = 0u;
        if (in->external_known) st->was_external = in->external ? 1u : 0u;
        return;
    }

    const uint32_t exit_pct = sheng_ch_compute_exit_pct(enter_pct, band_pct);
    out->active = 1u;
    out->enter_pct = enter_pct;
    out->exit_pct = exit_pct;

    const int soc_valid = in->charge_known && in->soc_pct >= 0 && in->soc_pct <= 100;

    /* 2. Hard ADSP fault check: latch fail-safe until the limiter is explicitly reset (target=0) or
     *    the GLINK channel resets, preventing an infinite NAK retry loop after setting limit 0. */
    if (in->adsp_faulted || st->adsp_fault_latched) {
        if (!st->adsp_fault_latched) st->failsafe_trips++;
        st->adsp_fault_latched = 1u;
        st->bypass_active = 0u;
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        out->state = SHENG_CH_STATE_FAILSAFE;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        if (in->external_known) st->was_external = in->external ? 1u : 0u;
        return;
    }

    /* 3. Hard critical low-battery floor: NEVER inhibit charging at <= 20% even during sleep or debounce. */
    if (soc_valid && in->soc_pct <= (int32_t)SHENG_CH_CRITICAL_SOC_PCT) {
        if (in->external_known && !in->external && st->was_external && in->full_once_req)
            out->clear_full_once = 1u;
        if (st->bypass_active) {
            st->bypass_active = 0u;
            st->failsafe_trips++;
        }
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        out->state = SHENG_CH_STATE_FAILSAFE;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        if (in->external_known) st->was_external = in->external ? 1u : 0u;
        return;
    }

    /* 4. Sleep steady-state protection: hold existing bypass_active across system sleep so
     *    low-SoC sleep charges normally and high-SoC sleep stays quietly in deep bypass. */
    if (in->sleeping) {
        if (st->bypass_active) {
            out->state = SHENG_CH_STATE_BYPASS;
            out->cmd_limit_pct = SHENG_CH_BYPASS_CMD_PCT;
        } else if (st->cooldown_active && in->now_ms < st->cooldown_until_ms) {
            out->state = SHENG_CH_STATE_COOLDOWN;
            out->cmd_limit_pct = 0u;
            out->allow_thermal_bypass = 0u;
            out->cooldown_rem_s = (uint32_t)((st->cooldown_until_ms - in->now_ms + 999u) / 1000u);
        } else if (in->full_once_req) {
            out->state = SHENG_CH_STATE_FULL_ONCE;
            out->cmd_limit_pct = 0u;
            out->allow_thermal_bypass = 0u;
        } else {
            out->state = SHENG_CH_STATE_CHARGING;
            out->cmd_limit_pct = 0u;
            /* Suppress software thermal_bypass_v2 during sleep so sleep charging cannot remain
             * latched at 60% after skin cools; ADSP JEITA continues protecting cell temperature. */
            out->allow_thermal_bypass = 0u;
        }
        st->last_state = out->state;
        st->last_cmd_pct = (uint8_t)out->cmd_limit_pct;
        return;
    }

    /* 5. Transient AC dropout debounce: hold steady across PD renegotiation blips. */
    if (in->ac_pending_drop) {
        if (st->bypass_active) {
            out->state = SHENG_CH_STATE_BYPASS;
            out->cmd_limit_pct = SHENG_CH_BYPASS_CMD_PCT;
        } else if (st->cooldown_active && in->now_ms < st->cooldown_until_ms) {
            out->state = SHENG_CH_STATE_COOLDOWN;
            out->cmd_limit_pct = 0u;
            out->allow_thermal_bypass = 0u;
            out->cooldown_rem_s = (uint32_t)((st->cooldown_until_ms - in->now_ms + 999u) / 1000u);
        } else if (in->full_once_req) {
            out->state = SHENG_CH_STATE_FULL_ONCE;
            out->cmd_limit_pct = 0u;
            out->allow_thermal_bypass = 0u;
        } else {
            out->state = SHENG_CH_STATE_CHARGING;
            out->cmd_limit_pct = 0u;
        }
        st->last_state = out->state;
        st->last_cmd_pct = (uint8_t)out->cmd_limit_pct;
        return;
    }

    /* 6. Confirmed unplugged (on battery): cleanly release bypass so ADSP never stays latched on battery.
     *    Auto-clear one-shot 100% override only on a confirmed AC -> battery disconnect edge. */
    if (in->external_known && !in->external) {
        if (st->was_external && in->full_once_req) out->clear_full_once = 1u;
        st->was_external = 0u;
        if (st->bypass_active) {
            st->bypass_active = 0u;
            st->exits++;
        }
        st->pd_high_vbus_seen = 0u;
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        st->invalid_soc_streak = 0u;
        out->state = SHENG_CH_STATE_CHARGING;
        out->cmd_limit_pct = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        return;
    }

    /* Unknown external power at early boot: do not engage bypass until AC state is confirmed. */
    if (!in->external_known) {
        st->bypass_active = 0u;
        out->state = SHENG_CH_STATE_FAILSAFE;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        return;
    }

    /* Confirmed externally powered from here onward. */
    st->was_external = 1u;
    const int vbus_fresh = in->vbus_sample_epoch >= st->vbus_guard_epoch;
    if (vbus_fresh && in->is_pd_adapter && in->usb_mv >= SHENG_CH_HIGH_VBUS_MV) st->pd_high_vbus_seen = 1u;

    /* 7. Missing battery or invalid/anomalous SoC & freeze temperature fail-safes. */
    if (!in->present) {
        if (st->last_state != SHENG_CH_STATE_FAILSAFE) st->failsafe_trips++;
        st->bypass_active = 0u;
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        out->state = SHENG_CH_STATE_FAILSAFE;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        return;
    }

    if (!soc_valid) {
        if (in->cycle_seq != st->last_invalid_cycle || st->invalid_soc_streak == 0u) {
            st->last_invalid_cycle = in->cycle_seq;
            if (st->invalid_soc_streak < 255u) st->invalid_soc_streak++;
        }
        if (st->bypass_active && st->invalid_soc_streak < SHENG_CH_INVALID_CYCLES_TRIP) {
            /* Ride out up to 2 transient GLINK timeouts without jittering bypass. */
            out->state = SHENG_CH_STATE_BYPASS;
            out->cmd_limit_pct = SHENG_CH_BYPASS_CMD_PCT;
            st->last_state = out->state;
            st->last_cmd_pct = (uint8_t)out->cmd_limit_pct;
            return;
        }
        if (st->bypass_active || st->last_state != SHENG_CH_STATE_FAILSAFE) st->failsafe_trips++;
        st->bypass_active = 0u;
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        out->state = SHENG_CH_STATE_FAILSAFE;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        return;
    }
    st->invalid_soc_streak = 0u;

    if (in->temp_valid && in->batt_temp_mc < SHENG_CH_FREEZE_TEMP_MC) {
        if (st->bypass_active || st->last_state != SHENG_CH_STATE_FAILSAFE) st->failsafe_trips++;
        st->bypass_active = 0u;
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        out->state = SHENG_CH_STATE_FAILSAFE;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        return;
    }

    /* 8. Guardrail cooldown check (runs BEFORE full_once so VBUS sag backoff is never defeated). */
    const int cooldown_running = st->cooldown_active && in->now_ms < st->cooldown_until_ms;
    if (st->cooldown_active && !cooldown_running) {
        st->cooldown_active = 0u;
        st->cooldown_until_ms = 0u;
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
    }

    /* 9. One-shot temporary charge to 100% override (suppresses thermal_bypass_v2 so 100% top-up completes;
     *    ShengChargeThermal FCC/level still protects cell temperature safely). */
    if (in->full_once_req) {
        if (in->fully_charged || in->soc_pct >= (int32_t)SHENG_CH_FULL_ONCE_DONE_PCT) {
            out->clear_full_once = 1u;
            /* Fall through so cooldown or bypass immediately applies cleanly. */
        } else {
            if (st->bypass_active) {
                st->bypass_active = 0u;
                st->exits++;
            }
            st->low_vbus_streak = 0u;
            st->ucsi_prev_valid = 0u;
            out->state = SHENG_CH_STATE_FULL_ONCE;
            out->cmd_limit_pct = 0u;
            out->allow_thermal_bypass = 0u;
            if (cooldown_running)
                out->cooldown_rem_s = (uint32_t)((st->cooldown_until_ms - in->now_ms + 999u) / 1000u);
            st->last_state = out->state;
            st->last_cmd_pct = 0u;
            return;
        }
    }

    if (cooldown_running) {
        st->bypass_active = 0u;
        out->state = SHENG_CH_STATE_COOLDOWN;
        out->cmd_limit_pct = 0u;
        out->allow_thermal_bypass = 0u;
        out->cooldown_rem_s = (uint32_t)((st->cooldown_until_ms - in->now_ms + 999u) / 1000u);
        st->last_state = out->state;
        st->last_cmd_pct = 0u;
        return;
    }

    /* 10. Wide-hysteresis deep hardware-bypass state machine. */
    if (st->bypass_active) {
        /* Self-healing PD VBUS sag / UCSI storm guardrail (spaced by >= 5 s & fresh refresh cycle). */
        const int fresh_cycle = in->cycle_seq != st->last_guard_cycle;
        const int spaced = (in->now_ms >= st->last_guard_ms) &&
                           (in->now_ms - st->last_guard_ms >= SHENG_CH_GUARD_MIN_STEP_MS);
        if (fresh_cycle && spaced) {
            st->last_guard_cycle = in->cycle_seq;
            st->last_guard_ms = in->now_ms;
            if (in->is_pd_adapter) {
                /* Only arm 9V->5V sag detection if this plug/wake epoch previously negotiated >= 7.5V PD,
                 * so a legitimate steady 5V-only USB-C PD charger never false-trips cooldown. */
                if (vbus_fresh && st->pd_high_vbus_seen && in->usb_mv > 0 && in->usb_mv < SHENG_CH_LOW_VBUS_MV) {
                    if (st->low_vbus_streak < 255u) st->low_vbus_streak++;
                } else {
                    st->low_vbus_streak = 0u;
                }
                uint32_t ucsi_delta = 0u;
                if (in->ucsi_valid) {
                    const uint32_t ucsi_cur = in->ucsi_chg & 0xffffu;
                    if (st->ucsi_prev_valid) {
                        ucsi_delta = (uint32_t)((ucsi_cur - st->ucsi_prev) & 0xffffu);
                    }
                    st->ucsi_prev = ucsi_cur;
                    st->ucsi_prev_valid = 1u;
                } else {
                    st->ucsi_prev_valid = 0u;
                }
                if (st->low_vbus_streak >= SHENG_CH_LOW_VBUS_STREAK_TRIP ||
                    ucsi_delta >= SHENG_CH_UCSI_DELTA_TRIP) {
                    st->bypass_active = 0u;
                    st->cooldown_active = 1u;
                    st->cooldown_until_ms = (UINT64_MAX - in->now_ms > SHENG_CH_COOLDOWN_MS)
                                            ? (in->now_ms + SHENG_CH_COOLDOWN_MS) : UINT64_MAX;
                    st->guardrail_trips++;
                    st->exits++;
                    st->low_vbus_streak = 0u;
                    st->ucsi_prev_valid = 0u;
                    out->state = SHENG_CH_STATE_COOLDOWN;
                    out->cmd_limit_pct = 0u;
                    out->allow_thermal_bypass = 0u;
                    out->cooldown_rem_s = SHENG_CH_COOLDOWN_MS / 1000u;
                    st->last_state = out->state;
                    st->last_cmd_pct = 0u;
                    return;
                }
            } else {
                st->low_vbus_streak = 0u;
                st->ucsi_prev_valid = 0u;
            }
        }

        if (in->soc_pct <= (int32_t)exit_pct) {
            st->bypass_active = 0u;
            st->exits++;
            st->low_vbus_streak = 0u;
            st->ucsi_prev_valid = 0u;
            out->state = SHENG_CH_STATE_CHARGING;
            out->cmd_limit_pct = 0u;
        } else {
            out->state = SHENG_CH_STATE_BYPASS;
            out->cmd_limit_pct = SHENG_CH_BYPASS_CMD_PCT;
        }
    } else {
        st->low_vbus_streak = 0u;
        st->ucsi_prev_valid = 0u;
        if (in->soc_pct >= (int32_t)enter_pct) {
            st->bypass_active = 1u;
            st->enters++;
            st->last_guard_cycle = in->cycle_seq;
            st->last_guard_ms = in->now_ms;
            st->ucsi_prev = in->ucsi_chg & 0xffffu;
            st->ucsi_prev_valid = in->ucsi_valid ? 1u : 0u;
            out->state = SHENG_CH_STATE_BYPASS;
            out->cmd_limit_pct = SHENG_CH_BYPASS_CMD_PCT;
        } else {
            out->state = SHENG_CH_STATE_CHARGING;
            out->cmd_limit_pct = 0u;
        }
    }

    st->last_state = out->state;
    st->last_cmd_pct = (uint8_t)out->cmd_limit_pct;
}

#ifdef __cplusplus
}
#endif
#endif
