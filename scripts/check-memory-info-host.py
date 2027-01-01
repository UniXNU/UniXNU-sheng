#!/usr/bin/env python3
"""Host ASan/UBSan checks and board wiring checks for sheng SMEM memory info."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory(prefix='sheng-memory-info-host-') as tmp:
    exe = Path(tmp) / 'memory_info_host'
    build = subprocess.run(
        ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
         '-fsanitize=address,undefined', str(PACKAGE / 'tests/memory_info_host.c'),
         '-o', str(exe)],
        capture_output=True, text=True)
    if build.returncode != 0:
        sys.stderr.write(build.stderr)
        raise SystemExit('FAIL: memory info host tests (build)')
    res = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stderr.write(res.stderr)
    if res.returncode != 0:
        raise SystemExit('FAIL: memory info host tests (run)')
    print(res.stdout.strip())

src = (PACKAGE / 'ShengMemoryInfo.cpp').read_text()
for marker in ('sheng_memory_info_probe', 'sheng_smem_ddr_info', 'dram-type', 'dram-vendor',
               'SHENG_SMEM_BASE', 'SHENG_SMEM_SIZE', 'IODeviceTree'):
    if marker not in src:
        raise SystemExit(f'FAIL: ShengMemoryInfo.cpp missing {marker!r}')

probe = (PACKAGE / 'LegacyDisplayProbe.cpp').read_text()
if 'sheng_memory_info_probe' not in probe:
    raise SystemExit('FAIL: LegacyDisplayProbe.cpp does not call sheng_memory_info_probe')
for script in ('build-gop-legacy-display.py', 'build-gop-legacy-display-27.py'):
    text = (ROOT / 'scripts' / script).read_text()
    if 'ShengMemoryInfo.cpp' not in text:
        raise SystemExit(f'FAIL: scripts/{script} does not build ShengMemoryInfo.cpp')
    if 'ShengMemoryInfo.h' not in text:
        raise SystemExit(f'FAIL: scripts/{script} does not fingerprint ShengMemoryInfo.h')
print('memory info wiring: 2 builders + LegacyDisplayProbe PASS')
