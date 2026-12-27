#!/usr/bin/env python3
"""Host ASan/UBSan tests for package/ShengFingerprint.h (package/tests/fingerprint_host.c)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'fingerprint-host'
    build = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                            '-I', str(PACKAGE), str(PACKAGE / 'tests/fingerprint_host.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if build.returncode != 0:
        sys.stderr.write(build.stderr)
        raise SystemExit('FAIL: fingerprint host tests (build)')
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: fingerprint host tests')
print(result.stdout.strip())
print('PASS: fingerprint host tests')

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'fingerprint-operations'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', str(PACKAGE / 'tests/fingerprint_operations_host.cpp'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: fingerprint operations')
