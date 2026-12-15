#!/usr/bin/env python3
"""Host tests of sheng's platform sleep wake sources (package/tests/sheng_sleep_host.c, package/ShengSleep.h)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'sheng-sleep-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/sheng_sleep_host.c'), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
<<<<<<< HEAD
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: sheng sleep host tests')
print(result.stdout.strip())
=======
    sys.stderr.write(result.stderr)
    if result.returncode != 0:
        raise SystemExit('FAIL: sheng sleep host tests')
    print(result.stdout.strip())

    # Policy integration checks: WakeOnClamshell gating, sleep quiesce hook ordering, and unconditional 420 ms power-button hold.
    policy_test = Path(tmp) / 'sleep_policy_host.c'
    policy_test.write_text(r'''
#include <stdio.h>
#include <stdlib.h>
#include "ShengSleep.h"
#include "ShengPowerPolicy.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

int main(void)
{
    const uint32_t saved = 0x7fu;
    const uint32_t armedClosed = sheng_sleep_lid_cfg(saved, 1);
    const uint32_t armedOpen = sheng_sleep_lid_cfg(saved, 0);
    // WakeOnClamshell enabled (default): lid keeps its armed sleep INTR_CFG.
    CHECK(sheng_power_lid_sleep_cfg(saved, armedClosed, SHENG_SLEEP_INTR_ENABLE, SHENG_PM_SETTINGS_DEFAULT) == armedClosed);
    CHECK(sheng_power_lid_sleep_cfg(saved, armedOpen, SHENG_SLEEP_INTR_ENABLE, SHENG_PM_SETTINGS_DEFAULT) == armedOpen);
    // WakeOnClamshell disabled: INTR_ENABLE cleared while preserving polarity/detection/target for restore().
    const uint32_t noLidWake = SHENG_PM_SETTINGS_DEFAULT & ~SHENG_PM_BIT_WAKE_ON_CLAMSHELL;
    const uint32_t maskedClosed = sheng_power_lid_sleep_cfg(saved, armedClosed, SHENG_SLEEP_INTR_ENABLE, noLidWake);
    const uint32_t maskedOpen = sheng_power_lid_sleep_cfg(saved, armedOpen, SHENG_SLEEP_INTR_ENABLE, noLidWake);
    CHECK((maskedClosed & SHENG_SLEEP_INTR_ENABLE) == 0u && (maskedClosed | SHENG_SLEEP_INTR_ENABLE) == saved);
    CHECK((maskedOpen & SHENG_SLEEP_INTR_ENABLE) == 0u && (maskedOpen | SHENG_SLEEP_INTR_ENABLE) == saved);
    // Pure helper checks for SHENG_PM_BIT_SLEEP_ON_PWR_BTN (kept set in default mask; ButtonProbe stretches unconditionally).
    CHECK(sheng_power_should_hold_power_btn(SHENG_PM_SETTINGS_DEFAULT));
    CHECK(!sheng_power_should_hold_power_btn(SHENG_PM_SETTINGS_DEFAULT & ~SHENG_PM_BIT_SLEEP_ON_PWR_BTN));
    printf("%u policy checks\n", checks);
    return 0;
}
''')
    policy_exe = Path(tmp) / 'sleep-policy-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(policy_test), '-o', str(policy_exe)], check=True)
    presult = subprocess.run([str(policy_exe)], capture_output=True, text=True)
    sys.stderr.write(presult.stderr)
    if presult.returncode != 0:
        raise SystemExit('FAIL: sheng sleep policy host tests')
    print(presult.stdout.strip())

sleep_src = (PACKAGE / 'ShengSleep.cpp').read_text()
hooks = ['sheng_audio_sleep_quiesce', 'sheng_bt_sleep_quiesce', 'sheng_gpu_sleep_quiesce',
         'sheng_cpufreq_sleep_quiesce', 'sheng_wifi_awdl_sleep_quiesce']
positions = [sleep_src.find(h + '()') for h in hooks]
if any(p < 0 for p in positions) or positions != sorted(positions):
    raise SystemExit(f'FAIL: ShengSleep.cpp quiesce hook order invalid: {dict(zip(hooks, positions))}')
for marker in ('sheng_power_policy_probe', 'sheng_power_lid_sleep_cfg', 'SHENG_PM_BIT_WAKE_ON_CLAMSHELL',
               'armcpu_sleep_psci_control(1, 0x40000004u)'):
    if marker not in sleep_src:
        raise SystemExit(f'FAIL: ShengSleep.cpp lacks {marker!r}')
if 'armcpu_sleep_psci_control(1, 0x41000044u)' in sleep_src:
    raise SystemExit('FAIL: ShengSleep.cpp must not default to cluster 0x41000044u (resets to fastboot on wake)')
button_src = (PACKAGE / 'ButtonProbe.cpp').read_text()
for marker in ('420ull * NSEC_PER_MSEC', 'powerHoldUntil = nowAbs + powerHoldDelta;'):
    if marker not in button_src:
        raise SystemExit(f'FAIL: ButtonProbe.cpp lacks {marker!r}')
for forbidden in ('sheng_power_should_hold_power_btn', 'SHENG_PM_BIT_SLEEP_ON_PWR_BTN', 'ShengPowerPolicy.h'):
    if forbidden in button_src:
        raise SystemExit(f'FAIL: ButtonProbe.cpp must not gate 420 ms hold on {forbidden!r}')
>>>>>>> bc14843 (fix(sleep): default platform sleep PSCI deep wait to core-level 0x40000004)
psci_patch = (ROOT / 'patches/xnu-12377/sheng-psci-idle.patch').read_text()
for marker in ('+\t\t\tsheng_clean_poc(cpu_data_ptr, sizeof(cpu_data_t));',
               '+\t\t\tsheng_clean_poc(CpuDataEntries, sizeof(CpuDataEntries));',
               '+\t\t\tsheng_clean_poc(&cpu_ttep, sizeof(cpu_ttep));',
               '+\t\t\tsheng_clean_poc(&wake_abstime, sizeof(wake_abstime));'):
    if marker not in psci_patch:
        raise SystemExit(f'FAIL: sheng-psci-idle.patch missing sleep-hook PoC clean: {marker!r}')
print('PASS: sheng sleep host tests')
