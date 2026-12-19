#!/usr/bin/env python3
"""Host test for the gated GPU power observation sequence (GpuPowerBoard.h) and GPU sleep/DCVS invariants.

Run without the cross-compiler on PATH. A model test; nothing here touches hardware.
"""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'gpb'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(PACKAGE / 'GpuPowerBoardTests.c'), '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

    llcc_exe = Path(tmp) / 'gpu_llcc_host'
    subprocess.run(['clang++', '-std=gnu++2b', '-Wall', '-Wextra', '-Werror', '-O2', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(PACKAGE / 'tests' / 'gpu_llcc_host.cpp'), '-o', str(llcc_exe)], check=True)
    print(subprocess.run([str(llcc_exe)], check=True, capture_output=True, text=True).stdout.strip())

    ifpc_exe = Path(tmp) / 'gpu_ifpc_host'
    subprocess.run(['clang++', '-std=gnu++2b', '-Wall', '-Wextra', '-Werror', '-O2', '-g', '-fsanitize=address,undefined',
                    '-pthread', '-I', str(PACKAGE), str(PACKAGE / 'tests' / 'gpu_ifpc_host.cpp'), '-o', str(ifpc_exe)], check=True)
    print(subprocess.run([str(ifpc_exe)], check=True, capture_output=True, text=True).stdout.strip())

# Verify GpuPowerProbe.cpp exports sleep quiesce, gates heartbeat MMIO during sleep, computes runtime DCVS config,
# and wires SM8550 GPU LLCC + DCVS CPUSS cap rollback + IFPC/GMU safety guards in __DATA_CONST,__const.
probe = (PACKAGE / 'GpuPowerProbe.cpp').read_text()
required = [
    'extern "C" void sheng_gpu_sleep_quiesce(void)',
    'gpuVote(1u)',
    'sheng_gpu_dcvs_effective_config_ex(&baseCfg, powerMode, panelOff, thermLevel, activeGpuRender)',
    'sheng_gpu_dcvs_set_display_wake_mode(&baseCfg, displayWakeMode)',
    'sheng_gpu_dcvs_set_cpuss_thermal_cap(&baseCfg, bootArg(kArgCpussCap, 0) != 0)',
    'static const char kArgCpussCap[] GP_RO_CONST = "gpu-dcvs-cpuss-cap";',
    'static const char kArgGpuLlcc[] GP_RO_CONST = "gpu-llcc";',
    '#include "GpuLlcc.h"',
    'volatile uint32_t native_gpu_llcc[SHENG_LLCC_TEL_COUNT];',
    'gpuConfigureLlcc(restarting);',
    'gpuHwInit(true);',
    'SHENG_GPU_DISPLAY_WAKE_DESKTOP',
    'gDcvsDisplayWake = cfg.display_wake;',
    'sheng_gpu_dcvs_poll_ms(',
    'sheng_power_read_mode()',
    'native_legacy_panel_off',
    'sheng_thermal_pressure_level',
    'extern volatile int32_t native_keyboard_hid_stats[6] __attribute__((weak_import));',
    'bool sheng_sched_has_active_gpu_render(void) __attribute__((weak_import));',
    'static const char kArgHidBoost[] GP_RO_CONST = "gpu-dcvs-hid-boost";',
    'native_hid_input_events[4] + native_hid_input_events[5]',
    'static_cast<uint32_t>(native_keyboard_hid_stats[1])',
    'volatile uint32_t sheng_gpu_busy_pm;',
    '__atomic_store_n(&sheng_gpu_busy_pm, 0u, __ATOMIC_RELAXED);',
    'unsigned preempt = 1; PE_parse_boot_argn("gpu-preempt", &preempt, sizeof preempt);',
    'sheng_gpu_ifpc_keepalive_acquire(',
    'sheng_gpu_ifpc_keepalive_release(',
    'sheng_gpu_ifpc_fenced_mmio(',
    'sheng_gpu_ifpc_evaluate_restart(',
    'SHENG_GPU_RESTART_ALLOW_SW_RESET',
]
for needle in required:
    if needle not in probe:
        raise SystemExit(f'FAIL: GpuPowerProbe.cpp missing {needle!r}')
for forbidden in ('gmuWr(SHENG_GMU_REG_KEEPALIVE', '(void)gmuSetOobGpuSet()', 'restoreIfpc'):
    if forbidden in probe:
        raise SystemExit(f'FAIL: GpuPowerProbe.cpp must not contain unsafe IFPC pattern {forbidden!r}')

export = (PACKAGE / 'BootDiagExport.c').read_text()
for needle in ('extern volatile uint32_t native_gpu_llcc[16] __attribute__((weak_import));',
               'static const char f_llcc[] BL_DC_STR =',
               '[gpu llcc] en=%u gpu=%u htw=%u'):
    if needle not in export:
        raise SystemExit(f'FAIL: BootDiagExport.c missing {needle!r}')

watchdog = (PACKAGE / 'BootWatchdogPolicy.c').read_text()
if 'gop-timed-present=1' not in watchdog:
    raise SystemExit('FAIL: BootWatchdogPolicy.c missing gop-timed-present=1 in macOS PE_builtin_boot_args')

# Compile and execute PE_builtin_boot_args (macOS vs iPadOS) and the production gpu-preempt parse line.
builtin_decl = watchdog[watchdog.index('char PE_builtin_boot_args[]'):watchdog.index(';\n', watchdog.index('char PE_builtin_boot_args[]')) + 2]
preempt_line = next(line.strip() for line in probe.splitlines() if 'PE_parse_boot_argn("gpu-preempt"' in line)
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    c_src = t / 'boot_args_check.c'
    c_src.write_text(f'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
{builtin_decl}
static int mock_has_preempt = 0;
static unsigned mock_preempt_val = 0;
static int PE_parse_boot_argn(const char *k, void *out, int sz) {{
    assert(strcmp(k, "gpu-preempt") == 0 && sz == 4);
    if (!mock_has_preempt) return 0;
    memcpy(out, &mock_preempt_val, 4);
    return 1;
}}
int main(void) {{
    assert(sizeof(PE_builtin_boot_args) < 1024);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    assert(strstr(PE_builtin_boot_args, " gop-timed-present=1") != NULL);
#else
    assert(strstr(PE_builtin_boot_args, "gop-timed-present") == NULL);
#endif
    bool gPreemptWanted = false;
    unsigned gPreemptMode = 0;
    /* Default (no boot-arg): mode 1 (foreground Ring 0 FIFO, background Ring 1). */
    mock_has_preempt = 0;
    {preempt_line}
    assert(gPreemptWanted && gPreemptMode == 1);
    /* Override gpu-preempt=2: legacy mode 2. */
    mock_has_preempt = 1; mock_preempt_val = 2;
    {preempt_line}
    assert(gPreemptWanted && gPreemptMode == 2);
    /* Override gpu-preempt=0: single-ring off. */
    mock_has_preempt = 1; mock_preempt_val = 0;
    {preempt_line}
    assert(!gPreemptWanted && gPreemptMode == 1);
    return 0;
}}
''')
    for os_flag in ('-DXNU_TARGET_OS_OSX=1', '-DXNU_TARGET_OS_OSX=0'):
        bin_path = t / ('boot_args_' + os_flag[-1])
        subprocess.run(['clang', '-std=c11', os_flag, '-Wall', '-Wextra', '-Werror', '-O1',
                        '-fsanitize=address,undefined', str(c_src), '-o', str(bin_path)], check=True)
        subprocess.run([str(bin_path)], check=True)

hb_start = probe.index('void heartbeat() {')
hb_mmio = probe.index('gColdDevice.io.read32', hb_start)
hb_sleep = probe.index('sheng_system_sleeping', hb_start)
if not (hb_start < hb_sleep < hb_mmio):
    raise SystemExit('FAIL: heartbeat() must gate on sheng_system_sleeping before any GMU/GPU MMIO')

rst_start = probe.index('IOReturn gpuRestart(')
rst_eval = probe.index('sheng_gpu_ifpc_evaluate_restart(', rst_start)
rst_gate_expr = probe[rst_start:rst_eval]
for needle in ('ifpcFlag(kIfpcFlagWanted)', 'ifpcFlag(kIfpcFlagEnabled)',
               'gVoteInputs.enable_ifpc != 0u', 'gVoteInputs.enable_acd != 0u',
               'native_gpu_acd[0] != 0'):
    if needle not in rst_gate_expr:
        raise SystemExit(f'FAIL: gpuRestart() liveGmuBlocksSwReset missing {needle!r}')
if 'gGpuHfiReady' in rst_gate_expr:
    raise SystemExit('FAIL: gpuRestart() must not unconditionally block RBBM_SW_RESET_CMD on gGpuHfiReady when gpu-ifpc=0 gpu-acd=0')

print('PASS: GpuPowerProbe sleep quiesce, heartbeat MMIO gating, GPU LLCC, gpu-preempt=1, gop-timed-present=1, and runtime DCVS wiring')

