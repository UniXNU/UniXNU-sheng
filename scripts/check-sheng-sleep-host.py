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
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: sheng sleep host tests')
print(result.stdout.strip())
sleep_src = (PACKAGE / 'ShengSleep.cpp').read_text()
if 'armcpu_sleep_psci_control(1, 0x40000004u)' not in sleep_src:
    raise SystemExit('FAIL: ShengSleep.cpp must default platform-sleep-psci to core-level 0x40000004u')
if 'armcpu_sleep_psci_control(1, 0x41000044u)' in sleep_src:
    raise SystemExit('FAIL: ShengSleep.cpp must not default to cluster 0x41000044u (resets to fastboot on wake)')
psci_patch = (ROOT / 'patches/xnu-12377/sheng-psci-idle.patch').read_text()
for marker in ('+\t\t\tsheng_clean_poc(cpu_data_ptr, sizeof(cpu_data_t));',
               '+\t\t\tsheng_clean_poc(CpuDataEntries, sizeof(CpuDataEntries));',
               '+\t\t\tsheng_clean_poc(&cpu_ttep, sizeof(cpu_ttep));',
               '+\t\t\tsheng_clean_poc(&wake_abstime, sizeof(wake_abstime));'):
    if marker not in psci_patch:
        raise SystemExit(f'FAIL: sheng-psci-idle.patch missing sleep-hook PoC clean: {marker!r}')
print('PASS: sheng sleep host tests')
