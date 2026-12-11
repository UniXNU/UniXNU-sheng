#!/usr/bin/env python3
"""Host ASan/UBSan test for the SM8550 GPU DCVS policy (package/GpuDcvsPolicy.h)."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
PACKAGE = ROOT / "package"
SRC = PACKAGE / "tests" / "gpu_dcvs_policy_host.cpp"

EXTENDED_TEST = r"""// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "GpuDcvsPolicy.h"

namespace {
int gFails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++gFails; \
    } \
} while (0)

ShengGpuDcvsInput makeIn(unsigned cur) {
    ShengGpuDcvsInput in = {};
    in.cur = cur;
    in.span_active = 1;
    in.active = true;
    in.busy_active = true;
    in.sum_busy = 1600000ull;
    in.sum_ns = 16000000ull;
    in.need_mhz = 100ull;
    in.peak_mhz = 100ull;
    in.disp_age_ns = UINT64_MAX;
    in.gpu_mc = 60000;
    return in;
}

void testBalancedLowPower() {
    const auto base = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5);
    const auto lpm = sheng_gpu_dcvs_effective_config(&base, SHENG_GPU_PM_LOW_POWER, false, 0);
    CHECK(lpm.floor == 1 && lpm.active_floor == 3 && lpm.max_level == 5);
    CHECK(!lpm.display_wake && !lpm.allow_boost && lpm.thermal_floor == 1);

    ShengGpuDcvsState st = {};
    // 90% load caps at L5 (475 MHz / 6.07 GB/s, no ACV L8).
    auto in = makeIn(3);
    in.sum_busy = 14400000ull;
    auto d = sheng_gpu_dcvs_decide(&lpm, &in, &st);
    CHECK(d.want == 5 && d.reason == 1);

    // Touch boost and display-wait boost are disabled in Balanced Low Power.
    in = makeIn(3);
    in.touch_active = true;
    in.disp_age_ns = 10000000ull;
    d = sheng_gpu_dcvs_decide(&lpm, &in, &st);
    CHECK(d.want == 3 && !d.display_boosted);
    CHECK(!sheng_gpu_dcvs_eligible(&lpm, false, 60000, 3));

    // Dropping from L8 immediately enforces max_level=5.
    in = makeIn(8);
    d = sheng_gpu_dcvs_decide(&lpm, &in, &st);
    CHECK(d.want == 5);

    // Idle drops cleanly to L1 (220 MHz / 2.14 GB/s).
    in = makeIn(3);
    in.span_active = 0;
    in.active = false;
    in.busy_active = false;
    in.sum_busy = 0;
    in.quiet_ns = 200000000ull;
    d = sheng_gpu_dcvs_decide(&lpm, &in, &st);
    CHECK(d.want == 1 && d.rested && d.reason == 4);
}

void testPanelOffPolicy() {
    const auto base = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5);
    const auto poff = sheng_gpu_dcvs_effective_config(&base, SHENG_GPU_PM_AUTO, true, 0);
    CHECK(poff.floor == 1 && poff.active_floor == 1 && poff.max_level == 3);
    CHECK(!poff.display_wake && !poff.allow_boost);
    CHECK(sheng_gpu_dcvs_poll_ms(true, false, false) == 100u);
    CHECK(sheng_gpu_dcvs_poll_ms(true, true, false) == 250u);
    CHECK(sheng_gpu_dcvs_poll_ms(false, false, false) == 16u);
    CHECK(sheng_gpu_dcvs_poll_ms(false, true, false) == 100u);

    ShengGpuDcvsState st = {};
    auto in = makeIn(6);
    in.sum_busy = 14400000ull;
    in.touch_active = true;
    in.disp_age_ns = 5000000ull;
    auto d = sheng_gpu_dcvs_decide(&poff, &in, &st);
    CHECK(d.want == 3 && !d.display_boosted);

    in = makeIn(3);
    in.span_active = 0;
    in.active = false;
    in.busy_active = false;
    in.sum_busy = 0;
    in.quiet_ns = 80000000ull;
    d = sheng_gpu_dcvs_decide(&poff, &in, &st);
    CHECK(d.want == 1 && d.rested);
}

void testThermalCooldownToL1AndPressureCeilings() {
    const auto base = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5);
    const auto effAuto = sheng_gpu_dcvs_effective_config(&base, SHENG_GPU_PM_AUTO, false, 0);
    CHECK(effAuto.floor == 3 && effAuto.active_floor == 6 && effAuto.max_level == 8 && effAuto.thermal_floor == 1);
    CHECK(effAuto.display_wake && effAuto.allow_boost);

    // GPU TSENS >= 95 C under runtime effective config cools all the way down to L1 (220 MHz), NOT stopping at L3!
    ShengGpuDcvsState st = {};
    auto in = makeIn(8);
    in.sum_busy = 14400000ull;
    in.gpu_mc = 95000;
    auto d = sheng_gpu_dcvs_decide(&effAuto, &in, &st);
    CHECK(d.want == 1 && d.cooling_sample && st.cooling);

    // Holds cooling latch at 91 C (> 90 C resume) at L1.
    in.gpu_mc = 91000;
    d = sheng_gpu_dcvs_decide(&effAuto, &in, &st);
    CHECK(d.want == 1 && d.cooling_sample && st.cooling);

    // Recovers cleanly at 90 C.
    in.gpu_mc = 90000;
    d = sheng_gpu_dcvs_decide(&effAuto, &in, &st);
    CHECK(d.want == 8 && !d.cooling_sample && !st.cooling);

    // Default decoupled mode (gpu-dcvs-cpuss-cap=0): thermal_level 1/2 (CPUSS Moderate/Heavy) do NOT
    // clamp GPU max_level, leaving Adreno 740 governed by its own GPU-die thermal curve (90.5..95 C).
    // Safety clamps at thermal_level >= 3 (Trapping->L2, Sleeping->L1) remain strictly enforced!
    const unsigned decoupledMax[5] = {8, 8, 8, 2, 1};
    for (uint32_t lvl = 0; lvl <= 4; ++lvl) {
        const auto cfg = sheng_gpu_dcvs_effective_config(&base, SHENG_GPU_PM_HIGH_POWER, false, lvl);
        CHECK(cfg.max_level == decoupledMax[lvl]);
        if (lvl <= 2) {
            CHECK(cfg.floor == base.floor && cfg.active_floor == base.active_floor && cfg.allow_boost);
        } else {
            CHECK(cfg.floor == 1 && cfg.active_floor == 1 && !cfg.allow_boost);
        }
        ShengGpuDcvsState lst = {};
        auto hi = makeIn(8);
        hi.sum_busy = 14400000ull;
        hi.gpu_mc = 88800; // realistic sustained AAA gaming GPU die temp (< 90.5 C)
        auto res = sheng_gpu_dcvs_decide(&cfg, &hi, &lst);
        CHECK(res.want == decoupledMax[lvl]);
    }

    // Even under thermal_level == 2 (decoupled), GPU's own die curve STILL ramps down (92 C) and cools to L1 (>= 95 C)!
    {
        const auto lvl2 = sheng_gpu_dcvs_effective_config(&base, SHENG_GPU_PM_AUTO, false, 2);
        CHECK(lvl2.max_level == 8 && lvl2.thermal_floor == 1);
        ShengGpuDcvsState lst = {};
        auto hi = makeIn(8);
        hi.sum_busy = 14400000ull;
        hi.gpu_mc = 88800;
        auto res = sheng_gpu_dcvs_decide(&lvl2, &hi, &lst);
        CHECK(res.want == 8 && !res.warm_capped && !res.cooling_sample);
        hi.gpu_mc = 92000;
        res = sheng_gpu_dcvs_decide(&lvl2, &hi, &lst);
        CHECK(res.want < 8 && res.warm_capped && !res.cooling_sample);
        hi.gpu_mc = 95000;
        res = sheng_gpu_dcvs_decide(&lvl2, &hi, &lst);
        CHECK(res.want == 1 && res.cooling_sample && lst.cooling);
        hi.gpu_mc = 90000;
        res = sheng_gpu_dcvs_decide(&lvl2, &hi, &lst);
        CHECK(res.want == 8 && !res.cooling_sample && !lst.cooling);
    }

    // Rollback mode (gpu-dcvs-cpuss-cap=1): restores legacy CPUSS pressure ceilings {8, 6, 4, 2, 1}.
    auto legacyBase = base;
    sheng_gpu_dcvs_set_cpuss_thermal_cap(&legacyBase, true);
    CHECK(legacyBase.cpuss_thermal_cap);
    const unsigned legacyMax[5] = {8, 6, 4, 2, 1};
    for (uint32_t lvl = 0; lvl <= 4; ++lvl) {
        const auto cfg = sheng_gpu_dcvs_effective_config(&legacyBase, SHENG_GPU_PM_HIGH_POWER, false, lvl);
        CHECK(cfg.max_level == legacyMax[lvl]);
        if (lvl == 2) {
            CHECK(cfg.floor == 1 && cfg.active_floor == 3 && !cfg.allow_boost);
        }
        ShengGpuDcvsState lst = {};
        auto hi = makeIn(8);
        hi.sum_busy = 14400000ull;
        hi.gpu_mc = 60000;
        auto res = sheng_gpu_dcvs_decide(&cfg, &hi, &lst);
        CHECK(res.want == legacyMax[lvl]);
    }
}

void testDesktopAwareTriStateDisplayWake() {
    // Mode 1 (default): desktop-only display-wake (active_min=3, idle_ms=400).
    auto base = sheng_gpu_dcvs_make_config(3, 3, 400, true, 95, 5);
    sheng_gpu_dcvs_set_display_wake_mode(&base, SHENG_GPU_DISPLAY_WAKE_DESKTOP);
    CHECK(base.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_DESKTOP && base.display_wake);

    // Desktop idle/click (!active_gpu_render, AUTO, !panel_off, thermal_level=0):
    // eligible to wake out of 100 ms sleep at L3, boosts to L8 (680 MHz) when disp_age <= 250 ms,
    // and drops cleanly back to L3 after 400 ms idle.
    const auto desk = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    CHECK(desk.display_wake && desk.allow_boost && desk.floor == 3 && desk.active_floor == 3);
    CHECK(sheng_gpu_dcvs_eligible(&desk, false, 60000, 3));
    ShengGpuDcvsState st = {};
    auto in = makeIn(3);
    in.disp_age_ns = 10000000ull; // 10 ms <= 250 ms
    auto d = sheng_gpu_dcvs_decide(&desk, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 1 && d.display_boosted);

    // After 400 ms quiet, drops cleanly back to L3 floor.
    in = makeIn(8);
    in.span_active = 0;
    in.active = false;
    in.busy_active = false;
    in.sum_busy = 0;
    in.quiet_ns = 400000000ull;
    in.disp_age_ns = 400000000ull;
    d = sheng_gpu_dcvs_decide(&desk, &in, &st);
    CHECK(d.want == 3 && d.rested && d.reason == 4 && !d.display_boosted);

    // Sustained 3D gaming (active_gpu_render=true): display_wake suppressed, preserving PR #177 smooth DCVS.
    const auto game = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, true);
    CHECK(!game.display_wake && game.allow_boost);
    CHECK(!sheng_gpu_dcvs_eligible(&game, false, 60000, 3));
    st = {};
    in = makeIn(3);
    in.disp_age_ns = 5000000ull;
    d = sheng_gpu_dcvs_decide(&game, &in, &st);
    CHECK(d.want == 3 && !d.display_boosted);

    // Mode 1 also suppressed under LPM, HIGH_POWER, panel_off, and thermal_level >= 1.
    CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_LOW_POWER, false, 0, false).display_wake);
    CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_HIGH_POWER, false, 0, false).display_wake);
    CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, true, 0, false).display_wake);
    for (uint32_t lvl = 1; lvl <= 4; ++lvl) {
        CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, lvl, false).display_wake);
    }

    // Rollback mode 0 (OFF): always disabled even on nominal AUTO desktop.
    sheng_gpu_dcvs_set_display_wake_mode(&base, SHENG_GPU_DISPLAY_WAKE_OFF);
    CHECK(base.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_OFF && !base.display_wake);
    const auto off = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    CHECK(!off.display_wake && !sheng_gpu_dcvs_eligible(&off, false, 60000, 3));

    // Mode 2 (ALWAYS): active on desktop AND gaming (AUTO/HIGH_POWER, nominal), still suppressed by LPM/panel_off/thermal.
    sheng_gpu_dcvs_set_display_wake_mode(&base, SHENG_GPU_DISPLAY_WAKE_ALWAYS);
    CHECK(base.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_ALWAYS && base.display_wake);
    const auto alwaysGame = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, true);
    CHECK(alwaysGame.display_wake && sheng_gpu_dcvs_eligible(&alwaysGame, false, 60000, 3));
    st = {};
    in = makeIn(3);
    in.disp_age_ns = 5000000ull;
    d = sheng_gpu_dcvs_decide(&alwaysGame, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.display_boosted);
    CHECK(sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_HIGH_POWER, false, 0, true).display_wake);
    CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_LOW_POWER, false, 0, false).display_wake);
    CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, true, 0, false).display_wake);
    CHECK(!sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 1, false).display_wake);

    // Out-of-range mode clamps safely to ALWAYS.
    sheng_gpu_dcvs_set_display_wake_mode(&base, 99u);
    CHECK(base.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_ALWAYS && base.display_wake);
}
} // namespace

int main() {
    testBalancedLowPower();
    testPanelOffPolicy();
    testThermalCooldownToL1AndPressureCeilings();
    testDesktopAwareTriStateDisplayWake();
    if (gFails) {
        std::fprintf(stderr, "gpu_dcvs_policy_extended_host: %d failures\n", gFails);
        return 1;
    }
    std::printf("PASS: gpu_dcvs_policy_extended_host (LPM, PanelOff, Thermal L1, Pressure ceilings, Tri-state DisplayWake)\n");
    return 0;
}
"""

COMMON = [
    "clang++",
    "-std=c++17",
    "-O2",
    "-g",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fsanitize=address,undefined",
    "-fno-omit-frame-pointer",
]

with tempfile.TemporaryDirectory() as tmp:
    tmp_path = pathlib.Path(tmp)
    exe = tmp_path / "gpu_dcvs_policy_host"
    subprocess.run(COMMON + [str(SRC), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    ext_src = tmp_path / "gpu_dcvs_policy_extended_host.cpp"
    ext_exe = tmp_path / "gpu_dcvs_policy_extended_host"
    ext_src.write_text(EXTENDED_TEST)
    subprocess.run(COMMON + ["-I", str(PACKAGE), str(ext_src), "-o", str(ext_exe)], check=True)
    subprocess.run([str(ext_exe)], check=True)

