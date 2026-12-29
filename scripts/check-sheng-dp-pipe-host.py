#!/usr/bin/env python3
"""Run the external display's pipe start, stop and mode changes against a model of the DPU's registers and of a dock."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
source = (PACKAGE / 'ShengDp.cpp').read_text()


def function(signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


types = [function(s) + ';' for s in ('struct MmioWin {', 'struct ShengDpState {')]
code = [function(s) for s in ('bool waitMask(', 'void dpDpuWriteSsppFrame(', 'void dpDpuResetUbwcPipe(', 'void dpDpuObserveUbwcErrors(',
                              'void dpDpuProgramSspp(', 'void dpScalePipe(', 'void dpScaleRoute(', 'bool dpDpuStopLocked(', 'bool dpQuiesceLinkLocked(ShengDpState *st, bool keepAux) {', 'bool dpDpuStartLocked(',
                              'bool dpDpuFlipLocked(', 'void notifyHotplugUnlocked(', 'bool teardownDpLocked(', 'int dpSettleIrqLocked(',
                              'bool dpKeepRunningLocked(', 'uint32_t dpMsSince(', 'bool dpRunPendingTeardown(', 'size_t sheng_dp_format_report(',
                              'bool sheng_dp_set_mode(', 'bool sheng_dp_hotplug_owner(',
                              'uint64_t sheng_dp_hotplug_token(', 'bool sheng_dp_hotplug_current(',
                              'void sheng_dp_set_hotplug_cb_ex(', 'void sheng_dp_set_hotplug_cb(',
                              'void sheng_dp_clear_hotplug_cb(',
                              'bool sheng_dp_get_resume_mode(', 'bool sheng_dp_dpu_start(',
                              'bool sheng_dp_dpu_stop(', 'void sheng_dp_sleep_quiesce(',
                              'void sheng_dp_sleep_wake(')]
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    (out / 'sheng-dp-types.inc').write_text('\n\n'.join(types) + '\n')
    (out / 'sheng-dp-pipe.inc').write_text('\n\n'.join(code) + '\n')
    exe = out / 'sheng-dp-pipe-host'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-tautological-pointer-compare',
                    '-Wno-pointer-bool-conversion', '-Wno-address', '-Wno-unknown-warning-option', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(PACKAGE), '-I', str(out),
                    str(PACKAGE / 'tests/sheng_dp_pipe_host.cpp'), '-o', str(exe)], check=True)
    raise SystemExit(subprocess.run([str(exe)], env={**os.environ, 'UBSAN_OPTIONS': 'halt_on_error=1'}).returncode)
