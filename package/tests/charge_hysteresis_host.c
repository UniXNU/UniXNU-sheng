/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exhaustive host ASan/UBSan test suite for kernel-native wide-hysteresis hardware-bypass
 * charge limiter (package/ShengChargeHysteresis.h) and its integration with ShengBattmgr.c
 * (deep-offset 60% bypass on XM_PROP_SMART_CHG 0x70, sleep steady-state holding, PD VBUS/UCSI
 * guardrail, sensor/fault fail-safes, one-shot 100% override, and legacy compatibility). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengChargeHysteresis.h"
#include "../ShengBattmgr.h"
#include "../ShengPowerPolicy.h"

_Static_assert(SHENG_CH_TARGET_MIN == SHENG_CHARGE_HYST_TARGET_MIN, "target min mismatch");
_Static_assert(SHENG_CH_TARGET_MIN > SHENG_CH_BYPASS_CMD_PCT, "target min must exceed bypass cmd");
_Static_assert(SHENG_CH_TARGET_MAX == SHENG_BATTMGR_CHARGE_LIMIT_MAX, "target max mismatch");
_Static_assert(SHENG_CH_BYPASS_CMD_PCT == SHENG_BATTMGR_CHARGE_LIMIT_MIN, "bypass cmd must be valid ADSP limit");
_Static_assert(SHENG_CH_DEFAULT_TARGET_PCT == SHENG_CHARGE_HYST_DEFAULT_TARGET, "default target mismatch");
_Static_assert(SHENG_CH_DEFAULT_BAND_PCT == SHENG_CHARGE_HYST_DEFAULT_BAND, "default band mismatch");

static unsigned g_checks = 0;
#define CHECK(cond)                                                               \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(cond)) {                                                                \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
      exit(1);                                                                    \
    }                                                                             \
  } while (0)

static ShengChargeHystInput make_in(int32_t soc, uint8_t ext, uint32_t cyc, uint64_t now_ms) {
  ShengChargeHystInput in;
  memset(&in, 0, sizeof(in));
  in.target_pct = 80u;
  in.band_pct = 5u;
  in.present = 1u;
  in.external_known = 1u;
  in.external = ext;
  in.charge_known = (soc >= 0 && soc <= 100) ? 1u : 0u;
  in.soc_pct = soc;
  in.temp_valid = 1u;
  in.batt_temp_mc = 32000;
  in.is_pd_adapter = ext;
  in.usb_mv = ext ? 8720 : 0;
  in.ucsi_valid = 1u;
  in.ucsi_chg = 100u;
  in.cycle_seq = cyc;
  in.now_ms = now_ms;
  return in;
}

/* 1. Core wide-hysteresis SoC sweep: 0, 1, 20, 50, 74, 75, 76, 79, 80, 81, 100%. */
static void test_soc_boundaries_and_wide_hysteresis(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Below 80% stays clean CHARGING (cmd=0) for 0, 1, 20, 50, 74, 75, 76, 79. */
  const int32_t rising[] = {0, 1, 20, 50, 74, 75, 76, 79};
  for (size_t i = 0; i < sizeof(rising) / sizeof(rising[0]); ++i) {
    ShengChargeHystInput in = make_in(rising[i], 1u, (uint32_t)(i + 1u), (uint64_t)(i + 1u) * 10000u);
    sheng_charge_hyst_step(&st, &in, &out);
    CHECK(out.active == 1u && out.enter_pct == 80u && out.exit_pct == 75u);
    CHECK(out.cmd_limit_pct == 0u);
    if (rising[i] <= (int32_t)SHENG_CH_CRITICAL_SOC_PCT) {
      CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.allow_thermal_bypass == 0u);
    } else {
      CHECK(out.state == SHENG_CH_STATE_CHARGING && out.allow_thermal_bypass == 1u);
    }
  }

  /* Reaching 80% engages deep hardware bypass (cmd=60, 20% below pct / ~24% below ADSP cap). */
  ShengChargeHystInput in = make_in(80, 1u, 10u, 100000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u && st.enters == 1u);

  /* 81% and 100% remain in deep bypass. */
  in = make_in(81, 1u, 11u, 110000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);
  in = make_in(100, 1u, 12u, 120000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* Dropping into deadband 79 -> 78 -> 77 -> 76 stays in bypass (zero 79<->80 thrashing). */
  const int32_t deadband[] = {79, 80, 79, 78, 77, 76};
  for (size_t i = 0; i < sizeof(deadband) / sizeof(deadband[0]); ++i) {
    in = make_in(deadband[i], 1u, 20u + (uint32_t)i, 200000u + (uint64_t)i * 10000u);
    sheng_charge_hyst_step(&st, &in, &out);
    CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u && st.enters == 1u && st.exits == 0u);
  }

  /* Dropping to 75% (<= exit_pct) cleanly exits bypass to resume charging (cmd=0). */
  in = make_in(75, 1u, 30u, 300000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u && st.exits == 1u);

  /* Re-rising through 76, 79 stays CHARGING until >= 80%. */
  in = make_in(76, 1u, 31u, 310000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);
  in = make_in(79, 1u, 32u, 320000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);
  in = make_in(80, 1u, 33u, 330000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u && st.enters == 2u);
}

/* 2. Sleep entry / wake steady-state holding and critical low-SoC override. */
static void test_sleep_steady_state(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Case A: Low battery (50%) plugged in -> sleep holds CHARGING (cmd=0) and suppresses software thermal bypass. */
  ShengChargeHystInput in = make_in(50, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);

  in.sleeping = 1u;
  in.soc_pct = 81; /* Late sample while sleeping must not toggle 0x70 during sleep entry. */
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u && out.allow_thermal_bypass == 0u);

  /* On wake (HasPoweredOn), fresh 82% immediately engages deep bypass. */
  in.sleeping = 0u;
  in.soc_pct = 82;
  in.cycle_seq = 2u;
  in.now_ms = 20000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* Case B: High battery (82%) already in BYPASS -> sleep holds BYPASS (cmd=60, zero writes). */
  in.sleeping = 1u;
  in.cycle_seq = 3u;
  in.now_ms = 30000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* Safety override even while sleeping: critical low battery <= 20% ALWAYS forces cmd=0. */
  in.soc_pct = 18;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u && st.bypass_active == 0u);

  /* Case C: High battery wakes after draining to 74% -> immediately resumes charging (cmd=0). */
  sheng_charge_hyst_init(&st);
  in = make_in(82, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);
  in.sleeping = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);
  in.sleeping = 0u;
  in.soc_pct = 74;
  in.cycle_seq = 2u;
  in.now_ms = 50000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);
}

/* 3. Charger plug/unplug & transient PD renegotiation debounce. */
static void test_plug_unplug_and_ac_debounce(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Enter bypass at 82%. */
  ShengChargeHystInput in = make_in(82, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* Transient AC dropout debounce (PD renegotiation blip): must hold BYPASS without flapping. */
  in.ac_pending_drop = 1u;
  in.external = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u && st.exits == 0u);

  /* Confirmed unplug: releases bypass cleanly so ADSP isn't left latched on battery. */
  in = make_in(82, 0u, 2u, 20000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u && st.exits == 1u);

  /* Replug at 78% (< 80%): charges cleanly to 80% first, then enters bypass. */
  in = make_in(78, 1u, 3u, 30000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);
  in = make_in(80, 1u, 4u, 40000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u && st.enters == 2u);

  /* Replug at 85% (>= 80%) after unplug: immediately re-enters bypass on first cycle. */
  in = make_in(85, 0u, 5u, 50000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.cmd_limit_pct == 0u);
  in = make_in(85, 1u, 6u, 60000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u && st.enters == 3u);
}

/* 4. One-shot temporary charge to 100% override (and auto-clear at full or unplug). */
static void test_full_once_override(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Engage bypass at 81%, then trigger full_once=1 -> immediately resumes charging. */
  ShengChargeHystInput in = make_in(81, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  in.full_once_req = 1u;
  in.cycle_seq = 2u;
  in.now_ms = 20000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FULL_ONCE && out.cmd_limit_pct == 0u && out.clear_full_once == 0u);

  /* Charges past 95% and 98% smoothly. */
  in.soc_pct = 98;
  in.cycle_seq = 3u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FULL_ONCE && out.cmd_limit_pct == 0u && out.clear_full_once == 0u);

  /* Reaches 99% (or fully_charged=1): auto-clears full_once AND immediately protects at bypass. */
  in.soc_pct = 99;
  in.cycle_seq = 4u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.clear_full_once == 1u && out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* Unplugging mid-full-once auto-clears full_once; setting full_once BEFORE plugging in does NOT premature-clear. */
  sheng_charge_hyst_init(&st);
  in = make_in(50, 0u, 1u, 10000u);
  in.full_once_req = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.clear_full_once == 0u); /* was never external yet */
  in = make_in(85, 1u, 2u, 20000u);
  in.full_once_req = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FULL_ONCE && out.clear_full_once == 0u);
  in = make_in(88, 0u, 3u, 30000u);
  in.full_once_req = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.clear_full_once == 1u); /* confirmed AC -> battery disconnect clears full_once */
}

/* 5. PD VBUS sag & UCSI storm self-healing guardrail + 10-min cooldown. */
static void test_pd_vbus_and_ucsi_guardrail(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Enter bypass at 82%, t=10s. */
  ShengChargeHystInput in = make_in(82, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* Rapid back-to-back sag calls within <5s must NOT trip guardrail prematurely. */
  in.usb_mv = 4624;
  in.cycle_seq = 2u;
  in.now_ms = 11000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.low_vbus_streak == 0u);

  /* Spaced sample #1 (>=5s): low_vbus_streak=1, stays in bypass. */
  in.cycle_seq = 3u;
  in.now_ms = 16000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.low_vbus_streak == 1u);

  /* Spaced sample #2 (>=5s): low_vbus_streak=2 -> TRIPS cooldown (cmd=0, thermal_bypass suppressed). */
  in.cycle_seq = 4u;
  in.now_ms = 22000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_COOLDOWN && out.cmd_limit_pct == 0u &&
        out.allow_thermal_bypass == 0u && st.guardrail_trips == 1u && out.cooldown_rem_s == 600u);

  /* Mid-cooldown stays in cooldown; after 600s resumes bypass cleanly. */
  in.usb_mv = 8720;
  in.cycle_seq = 5u;
  in.now_ms = 322000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_COOLDOWN && out.cmd_limit_pct == 0u && out.cooldown_rem_s == 300u);

  in.cycle_seq = 6u;
  in.now_ms = 622000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  /* UCSI storm (delta >= 12 within spaced cycle) trips cooldown immediately. */
  in.cycle_seq = 7u;
  in.now_ms = 630000u;
  in.ucsi_chg = 112u; /* delta = 12 */
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_COOLDOWN && out.cmd_limit_pct == 0u && st.guardrail_trips == 2u);

  /* Setting full_once during cooldown must still suppress thermal_bypass_v2 (allow_thermal_bypass == 0). */
  in.full_once_req = 1u;
  in.cycle_seq = 8u;
  in.now_ms = 640000u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FULL_ONCE && out.cmd_limit_pct == 0u && out.allow_thermal_bypass == 0u);

  /* Legitimate steady 5V-only PD adapter (never negotiated >= 7500 mV) must NOT false-trip VBUS sag cooldown. */
  sheng_charge_hyst_init(&st);
  in = make_in(82, 1u, 1u, 10000u);
  in.usb_mv = 5000;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 0u);
  for (uint32_t c = 2u; c <= 6u; ++c) {
    in.cycle_seq = c;
    in.now_ms = (uint64_t)c * 10000u;
    in.usb_mv = 5000;
    sheng_charge_hyst_step(&st, &in, &out);
    CHECK(out.state == SHENG_CH_STATE_BYPASS && st.guardrail_trips == 0u);
  }

  /* Swapping from 9V PD to 5V-only PD across sleep (with reset_vbus_guard on wake/replug) must NOT false-trip. */
  sheng_charge_hyst_init(&st);
  in = make_in(82, 1u, 1u, 10000u);
  in.usb_mv = 8720;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 1u);
  in.sleeping = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);
  /* Wake on a 5V-only PD charger without an intermediate unplugged cycle: */
  sheng_charge_hyst_reset_vbus_guard(&st);
  in.sleeping = 0u;
  in.usb_mv = 5000;
  for (uint32_t c = 2u; c <= 5u; ++c) {
    in.cycle_seq = c;
    in.now_ms = (uint64_t)c * 10000u;
    sheng_charge_hyst_step(&st, &in, &out);
    CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 0u && st.guardrail_trips == 0u);
  }
  /* Still on a 9V PD charger after wake: first 8720 mV sample re-arms pd_high_vbus_seen and real sag still trips. */
  in.cycle_seq = 6u; in.now_ms = 60000u; in.usb_mv = 8720;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 1u);
  in.cycle_seq = 7u; in.now_ms = 70000u; in.usb_mv = 4620;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.low_vbus_streak == 1u);
  in.cycle_seq = 8u; in.now_ms = 80000u; in.usb_mv = 4620;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_COOLDOWN && st.guardrail_trips == 1u);
}

/* 6. Sensor anomalies, ADSP fault, missing battery, and freeze temp fail-safes. */
static void test_sensor_and_fault_failsafes(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Unknown external or invalid SoC at startup must never enter bypass. */
  ShengChargeHystInput in = make_in(-1, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u);

  in = make_in(85, 1u, 2u, 20000u);
  in.external_known = 0u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u);

  /* Enter bypass normally, then lose SoC for 2 cycles (ride out) and 3rd cycle (fail-safe release). */
  in = make_in(85, 1u, 3u, 30000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);

  in.charge_known = 0u; in.soc_pct = -1;
  in.cycle_seq = 4u; sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.invalid_soc_streak == 1u);
  in.cycle_seq = 5u; sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.invalid_soc_streak == 2u);
  in.cycle_seq = 6u; sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u && st.bypass_active == 0u);

  /* Sub-zero freeze temp reading (<0 C) releases bypass cleanly so ADSP JEITA owns safety. */
  in = make_in(85, 1u, 7u, 70000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);
  in.batt_temp_mc = -5000;
  in.cycle_seq = 8u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u && out.allow_thermal_bypass == 0u);

  /* ADSP faulted flag latches fail-safe cmd=0 even after caller clears bm.charge_limit_faulted,
   * preventing infinite NAK retry loops; explicit target=0 reset clears the latch cleanly. */
  in = make_in(85, 1u, 9u, 90000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);
  in.adsp_faulted = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u && out.allow_thermal_bypass == 0u);
  in.adsp_faulted = 0u; /* simulates sheng_battmgr_set_charge_limit(&bm, 0) clearing bm.charge_limit_faulted */
  in.cycle_seq = 10u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u && st.adsp_fault_latched == 1u);
  /* Explicitly disabling hysteresis clears the fault latch. */
  in.target_pct = 0u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_OFF && st.adsp_fault_latched == 0u);
}

/* 7. Disable (target=0) clean handoff + custom target/band sanitization & policy helper parity. */
static void test_disable_and_custom_targets(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Enter bypass at 80%, then disable hysteresis (target=0) -> cleanly hands back legacy control. */
  ShengChargeHystInput in = make_in(80, 1u, 1u, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.active == 1u && out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);

  in.target_pct = 0u;
  in.full_once_req = 1u; /* disabling hysteresis must also auto-clear any latched full-once request */
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.active == 0u && out.state == SHENG_CH_STATE_OFF && out.cmd_limit_pct == 0u &&
        out.allow_thermal_bypass == 1u && out.clear_full_once == 1u);

  /* Custom target=90, band=10 -> enter=90, exit=80. */
  in = make_in(89, 1u, 2u, 20000u);
  in.target_pct = 90u;
  in.band_pct = 10u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.enter_pct == 90u && out.exit_pct == 80u && out.state == SHENG_CH_STATE_CHARGING);
  in.soc_pct = 90;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);
  in.soc_pct = 81;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);
  in.soc_pct = 80;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);

  /* Bounds helpers + parity with ShengPowerPolicy.h + exhaustive invariant sweep across all (target, band). */
  CHECK(sheng_ch_target_valid(0u) && !sheng_ch_target_valid(64u) && sheng_ch_target_valid(65u) &&
        sheng_ch_target_valid(80u) && sheng_ch_target_valid(95u) && !sheng_ch_target_valid(96u));
  CHECK(sheng_power_charge_hyst_target_valid(0u) && !sheng_power_charge_hyst_target_valid(64u) &&
        sheng_power_charge_hyst_target_valid(65u) && sheng_power_charge_hyst_target_valid(95u) &&
        !sheng_power_charge_hyst_target_valid(96u));
  CHECK(!sheng_ch_band_valid(1u) && sheng_ch_band_valid(2u) && sheng_ch_band_valid(5u) &&
        sheng_ch_band_valid(20u) && !sheng_ch_band_valid(21u));
  CHECK(!sheng_power_charge_hyst_band_valid(1u) && sheng_power_charge_hyst_band_valid(2u) &&
        sheng_power_charge_hyst_band_valid(20u) && !sheng_power_charge_hyst_band_valid(21u));
  CHECK(sheng_ch_sanitize_target(10u) == 65u && sheng_ch_sanitize_target(100u) == 95u);
  CHECK(sheng_ch_sanitize_band(1u) == 2u && sheng_ch_sanitize_band(50u) == 20u);
  for (uint32_t t = SHENG_CH_TARGET_MIN; t <= SHENG_CH_TARGET_MAX; ++t) {
    for (uint32_t b = SHENG_CH_BAND_MIN; b <= SHENG_CH_BAND_MAX; ++b) {
      const uint32_t ex = sheng_ch_compute_exit_pct(t, b);
      CHECK(ex >= SHENG_CH_BYPASS_CMD_PCT && ex < t);
    }
  }
  CHECK(strcmp(sheng_ch_state_name(SHENG_CH_STATE_BYPASS), "bypass") == 0);
  CHECK(strcmp(sheng_ch_state_name(SHENG_CH_STATE_FULL_ONCE), "full-once") == 0);
}

/* 8. End-to-end coupling with ShengBattmgr.c: drive full request/response refresh cycles with all
 *    4 dual fuel-gauge fields, verify OP_BOARD_SET 0x70 writes deep 60% on enter, zero writes in
 *    deadband 76..80%, and two-stage clean disable on exit <= 75% (never touches 0x2a). */
static void test_battmgr_end_to_end_coupling(void) {
  ShengBattmgr bm;
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  ShengBatterySnapshot snap;
  uint8_t req[SHENG_BATTMGR_REQUEST_BYTES];
  uint8_t resp[24];
  int32_t hw_smart_chg = 0;
  int32_t hw_g1_rem = 4000, hw_g2_rem = 4000; /* 8000 / 10000 = 80% */
  int32_t hw_cap = 8400;                      /* ~4% ADSP raw offset */

  sheng_battmgr_init(&bm);
  sheng_charge_hyst_init(&st);

  /* Helper macro: run one complete ShengBattmgr refresh cycle against simulated ADSP properties. */
#define RUN_BM_CYCLE() do {                                                                           \
    if (bm.cursor == 0xff) sheng_battmgr_refresh(&bm, 1);                                             \
    for (;;) {                                                                                        \
      const uint32_t n = sheng_battmgr_next(&bm, req);                                                \
      CHECK(n == 24u);                                                                                \
      const uint32_t op_ = (uint32_t)req[8] | ((uint32_t)req[9] << 8) |                               \
                           ((uint32_t)req[10] << 16) | ((uint32_t)req[11] << 24);                     \
      const uint32_t pr_ = (uint32_t)req[16] | ((uint32_t)req[17] << 8) |                             \
                           ((uint32_t)req[18] << 16) | ((uint32_t)req[19] << 24);                     \
      CHECK(!(op_ == SHENG_BATTMGR_OP_BOARD_SET && pr_ == SHENG_BATTMGR_INPUT_SUSPEND));              \
      int32_t v_ = 0;                                                                                 \
      if (op_ == SHENG_BATTMGR_OP_BATTERY_GET) {                                                      \
        if (pr_ == 0u) v_ = 1;           /* charging */                                               \
        else if (pr_ == 2u) v_ = 1;      /* present */                                                \
        else if (pr_ == 4u) v_ = hw_cap; /* raw capacity */                                           \
        else if (pr_ == 9u) v_ = 0;      /* current 0 uA */                                           \
        else if (pr_ == 13u) v_ = 3200;  /* 32.0 C */                                                 \
      } else if (op_ == SHENG_BATTMGR_OP_USB_GET) {                                                   \
        if (pr_ == 0u) v_ = 1;           /* online */                                                 \
        else if (pr_ == 1u) v_ = 8720000;/* 8720 mV */                                                \
        else if (pr_ == 6u || pr_ == 7u) v_ = 6; /* PD */                                             \
      } else if (op_ == SHENG_BATTMGR_OP_BOARD_GET) {                                                 \
        if (pr_ == 0x8au) v_ = hw_g1_rem;                                                             \
        else if (pr_ == 0x8bu) v_ = 5000;                                                             \
        else if (pr_ == 0xa6u) v_ = hw_g2_rem;                                                        \
        else if (pr_ == 0xa7u) v_ = 5000;                                                             \
        else if (pr_ == SHENG_BATTMGR_SMART_CHG) v_ = hw_smart_chg;                                   \
      }                                                                                               \
      memset(resp, 0, sizeof(resp));                                                                  \
      resp[0] = (uint8_t)SHENG_BATTMGR_OWNER; resp[1] = (uint8_t)(SHENG_BATTMGR_OWNER >> 8);          \
      resp[4] = SHENG_BATTMGR_TYPE_REQUEST;                                                           \
      resp[8] = (uint8_t)op_; resp[12] = (uint8_t)pr_;                                                \
      resp[16] = (uint8_t)v_; resp[17] = (uint8_t)(v_ >> 8);                                          \
      resp[18] = (uint8_t)(v_ >> 16); resp[19] = (uint8_t)(v_ >> 24);                                 \
      const int rc_ = sheng_battmgr_receive(&bm, resp, 24u);                                          \
      if (rc_ == BmCycleDone) break;                                                                  \
      CHECK(rc_ == BmAnswer);                                                                         \
    }                                                                                                 \
  } while (0)

  /* Initial full cycle establishes dual-FG 80% (soc_policy_valid == 1). */
  RUN_BM_CYCLE();
  sheng_battmgr_snapshot(&bm, &snap);
  CHECK(snap.charge_known && snap.soc_policy_valid && snap.percent == 80);

  ShengChargeHystInput in = make_in(snap.percent, 1u, bm.cycles_done, 10000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);
  sheng_battmgr_set_charge_limit(&bm, out.cmd_limit_pct);

  /* Must emit OP_BOARD_SET on 0x70 with ((60 << 16) | 0x03), never 0x2a. */
  CHECK(sheng_battmgr_next(&bm, req) == 24u);
  const uint32_t op = (uint32_t)req[8] | ((uint32_t)req[9] << 8) | ((uint32_t)req[10] << 16) | ((uint32_t)req[11] << 24);
  const uint32_t prop = (uint32_t)req[16] | ((uint32_t)req[17] << 8) | ((uint32_t)req[18] << 16) | ((uint32_t)req[19] << 24);
  const uint32_t val = (uint32_t)req[20] | ((uint32_t)req[21] << 8) | ((uint32_t)req[22] << 16) | ((uint32_t)req[23] << 24);
  CHECK(op == SHENG_BATTMGR_OP_BOARD_SET && prop == SHENG_BATTMGR_SMART_CHG &&
        val == ((60u << 16) | SHENG_SMART_CHG_NAV_ENABLE));

  /* Real ADSP ack + verification refresh cycle confirms bypass via BmSmartChg == 2. */
  hw_smart_chg = 2;
  memset(resp, 0, sizeof(resp));
  resp[0] = (uint8_t)SHENG_BATTMGR_OWNER; resp[1] = (uint8_t)(SHENG_BATTMGR_OWNER >> 8);
  resp[4] = SHENG_BATTMGR_TYPE_REQUEST;
  resp[8] = SHENG_BATTMGR_OP_BOARD_SET;
  resp[12] = SHENG_BATTMGR_SMART_CHG;
  resp[16] = (uint8_t)val; resp[17] = (uint8_t)(val >> 8); resp[18] = (uint8_t)(val >> 16);
  CHECK(sheng_battmgr_receive(&bm, resp, 24u) == BmAnswer);
  RUN_BM_CYCLE();
  CHECK(bm.charge_suspended_by_us == 1u && bm.smart_chg_applied_pct == 60u && sheng_battmgr_next(&bm, req) == 0u);

  /* Drop to 76% (deadband): zero 0x70 writes, snapshot reports charge_inhibited=1, charging=0 (macOS "On Hold"). */
  hw_g1_rem = 3800; hw_g2_rem = 3800; hw_cap = 8000;
  RUN_BM_CYCLE();
  sheng_battmgr_snapshot(&bm, &snap);
  CHECK(snap.soc_policy_valid && snap.percent == 76 && snap.external && !snap.charging && snap.charge_inhibited);
  in = make_in(snap.percent, 1u, bm.cycles_done, 20000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60u);
  sheng_battmgr_set_charge_limit(&bm, out.cmd_limit_pct);
  CHECK(sheng_battmgr_next(&bm, req) == 0u);

  /* Drop to 75%: hysteresis sets limit=0 -> ShengBattmgr emits NAV_DISABLE (0x02) and verifies 0. */
  hw_g1_rem = 3750; hw_g2_rem = 3750; hw_cap = 7900;
  RUN_BM_CYCLE();
  sheng_battmgr_snapshot(&bm, &snap);
  CHECK(snap.soc_policy_valid && snap.percent == 75);
  in = make_in(snap.percent, 1u, bm.cycles_done, 30000u);
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_CHARGING && out.cmd_limit_pct == 0u);
  sheng_battmgr_set_charge_limit(&bm, out.cmd_limit_pct);
  CHECK(sheng_battmgr_next(&bm, req) == 24u && req[8] == SHENG_BATTMGR_OP_BOARD_SET &&
        req[16] == SHENG_BATTMGR_SMART_CHG && req[20] == SHENG_SMART_CHG_NAV_DISABLE);
  hw_smart_chg = 0;
  memset(resp, 0, sizeof(resp));
  resp[0] = (uint8_t)SHENG_BATTMGR_OWNER; resp[1] = (uint8_t)(SHENG_BATTMGR_OWNER >> 8);
  resp[4] = SHENG_BATTMGR_TYPE_REQUEST;
  resp[8] = SHENG_BATTMGR_OP_BOARD_SET;
  resp[12] = SHENG_BATTMGR_SMART_CHG;
  resp[16] = SHENG_SMART_CHG_NAV_DISABLE;
  CHECK(sheng_battmgr_receive(&bm, resp, 24u) == BmAnswer);
  RUN_BM_CYCLE();
  CHECK(bm.charge_suspended_by_us == 0u && bm.smart_chg_applied_pct == 0u && sheng_battmgr_next(&bm, req) == 0u);
#undef RUN_BM_CYCLE
}

/* 9. Regression for native_usb_stats[43] = changes | (errors << 16):
 *    - high-16-bit error count bumps must NOT trip UCSI storm cooldown;
 *    - 16-bit wraparound 0xfffe -> 0x0002 (delta=4 < 12) must NOT false-trip;
 *    - 16-bit wraparound 0xfff8 -> 0x0006 (delta=14 >= 12) MUST trip cooldown. */
static void test_ucsi_16bit_mask_and_wrap(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);

  /* Enter bypass at 80% with packed word (errors=1, changes=0xfffe). */
  ShengChargeHystInput in = make_in(80, 1u, 1u, 10000u);
  in.ucsi_valid = 1u;
  in.ucsi_chg = (1u << 16) | 0xfffeu;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.ucsi_prev == 0xfffeu);

  /* High-16-bit error counter jumps +10 (e.g. dock SET_UOR rejects) while low 16-bit changes stay flat. */
  in = make_in(80, 1u, 2u, 20000u);
  in.ucsi_valid = 1u;
  in.ucsi_chg = (11u << 16) | 0xfffeu;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.guardrail_trips == 0u && st.ucsi_prev == 0xfffeu);

  /* 16-bit wraparound 0xfffe -> 0x0002 (delta = 4 < 12) with another high-16-bit error bump: stays in bypass. */
  in = make_in(80, 1u, 3u, 30000u);
  in.ucsi_valid = 1u;
  in.ucsi_chg = (25u << 16) | 0x0002u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.guardrail_trips == 0u && st.ucsi_prev == 0x0002u);

  /* Real 16-bit wraparound storm: advance to 0xfff8 (no trip), then wrap to 0x0006 (delta = 14 >= 12) -> cooldown. */
  sheng_charge_hyst_init(&st);
  in = make_in(80, 1u, 10u, 100000u);
  in.ucsi_valid = 1u;
  in.ucsi_chg = 0xfff8u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS);

  in = make_in(80, 1u, 11u, 110000u);
  in.ucsi_valid = 1u;
  in.ucsi_chg = (3u << 16) | 0x0006u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_COOLDOWN && st.guardrail_trips == 1u);
}

/* 10. Wake/cable VBUS epoch guard: pre-sleep cached 9V reading (old epoch) must NOT re-arm
 *     pd_high_vbus_seen after reset_vbus_guard_epoch(); fresh post-wake 5V PD stays in bypass. */
static void test_vbus_epoch_wake_guard(void) {
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_charge_hyst_init(&st);
  CHECK(strcmp(sheng_ch_state_name(SHENG_CH_STATE_INIT), "init") == 0);

  /* Epoch 1: 9V PD charger enters bypass and arms pd_high_vbus_seen. */
  ShengChargeHystInput in = make_in(82, 1u, 1u, 10000u);
  in.usb_mv = 8720;
  in.vbus_sample_epoch = 1u;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 1u);

  /* Wake bumps epoch to 2; syncChargeLimit runs BEFORE post-wake BmUsbVoltage refresh (still epoch 1, 8720 mV). */
  sheng_charge_hyst_reset_vbus_guard_epoch(&st, 2u);
  in.cycle_seq = 1u;
  in.now_ms = 20000u;
  in.usb_mv = 8720;
  in.vbus_sample_epoch = 1u; /* stale pre-sleep sample */
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 0u && st.guardrail_trips == 0u);

  /* Post-wake refresh arrives with new 5V PD charger (epoch 2, 5000 mV) across multiple cycles -> zero false trips. */
  in.vbus_sample_epoch = 2u;
  in.usb_mv = 5000;
  for (uint32_t c = 2u; c <= 5u; ++c) {
    in.cycle_seq = c;
    in.now_ms = (uint64_t)c * 10000u + 20000u;
    sheng_charge_hyst_step(&st, &in, &out);
    CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 0u && st.guardrail_trips == 0u);
  }

  /* Fresh 9V sample in epoch 2 re-arms detector, and real 9V->4.6V sag in epoch 2 trips cooldown cleanly. */
  in.cycle_seq = 6u; in.now_ms = 80000u; in.usb_mv = 8720;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.pd_high_vbus_seen == 1u);
  in.cycle_seq = 7u; in.now_ms = 90000u; in.usb_mv = 4620;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_BYPASS && st.low_vbus_streak == 1u);
  in.cycle_seq = 8u; in.now_ms = 100000u; in.usb_mv = 4620;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_COOLDOWN && st.guardrail_trips == 1u);
}

/* 11. Corrupt/missing raw gauge reading produces soc_policy_valid==0 so hysteresis enters FAILSAFE, never BYPASS. */
static void test_corrupt_gauge_blocks_false_bypass(void) {
  ShengBattmgr bm;
  ShengBatterySnapshot snap;
  ShengChargeHyst st;
  ShengChargeHystOutput out;
  sheng_battmgr_init(&bm);
  sheng_charge_hyst_init(&st);
  bm.valid = (UINT64_C(1) << BmPresent) | (UINT64_C(1) << BmUsbOnline) | (UINT64_C(1) << BmStatus) |
             (UINT64_C(1) << BmCapacity) | (UINT64_C(1) << BmGauge1Remaining) | (UINT64_C(1) << BmGauge1Full) |
             (UINT64_C(1) << BmGauge2Remaining) | (UINT64_C(1) << BmGauge2Full);
  bm.value[BmPresent] = 1;
  bm.value[BmUsbOnline] = 1;
  bm.value[BmStatus] = 1;
  bm.value[BmCapacity] = 5000;
  bm.value[BmGauge1Remaining] = -1;
  bm.value[BmGauge1Full] = 4500;
  bm.value[BmGauge2Remaining] = 2250;
  bm.value[BmGauge2Full] = 4500;
  sheng_battmgr_snapshot(&bm, &snap);
  CHECK(snap.soc_policy_valid == 0);

  ShengChargeHystInput in = make_in(snap.percent, 1u, 1u, 10000u);
  in.charge_known = (snap.charge_known && snap.soc_policy_valid) ? 1u : 0u;
  in.soc_pct = in.charge_known ? (int32_t)snap.percent : -1;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u);

  /* Missing one of the 4 dual fuel-gauge fields: BmCapacity still displays 82% for UI,
   * but soc_policy_valid MUST be 0 so hysteresis enters FAILSAFE and never triggers off raw BmCapacity. */
  bm.valid &= ~(UINT64_C(1) << BmGauge2Remaining);
  bm.value[BmCapacity] = 8200;
  bm.value[BmGauge1Remaining] = 4000;
  sheng_battmgr_snapshot(&bm, &snap);
  CHECK(snap.charge_known == 1 && snap.percent == 82 && snap.soc_policy_valid == 0);

  in = make_in(snap.percent, 1u, 2u, 20000u);
  in.charge_known = (snap.charge_known && snap.soc_policy_valid) ? 1u : 0u;
  in.soc_pct = in.charge_known ? (int32_t)snap.percent : -1;
  sheng_charge_hyst_step(&st, &in, &out);
  CHECK(out.state == SHENG_CH_STATE_FAILSAFE && out.cmd_limit_pct == 0u);
}

int main(void) {
  test_soc_boundaries_and_wide_hysteresis();
  test_sleep_steady_state();
  test_plug_unplug_and_ac_debounce();
  test_full_once_override();
  test_pd_vbus_and_ucsi_guardrail();
  test_sensor_and_fault_failsafes();
  test_disable_and_custom_targets();
  test_battmgr_end_to_end_coupling();
  test_ucsi_16bit_mask_and_wrap();
  test_vbus_epoch_wake_guard();
  test_corrupt_gauge_blocks_false_bypass();
  printf("PASS charge_hysteresis_host: %u checks\n", g_checks);
  return 0;
}
