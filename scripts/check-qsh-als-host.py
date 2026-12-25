#!/usr/bin/env python3
"""Host ASan/UBSan tests for QcomQshPb.h, QcomQshAls.h, QcomQrtr service hook, and ShengAls.c."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
SOURCES = ['tests/qsh_als_host.c', 'ShengAls.c', 'QcomQrtr.c']

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'qsh-als-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-DXNU_TARGET_OS_OSX=1', *([] if sys.platform == 'darwin' else ['-Dweak_import=weak']),
                    '-I', str(PACKAGE), *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
print(out)
sys.exit(0 if out.startswith('PASS') else 1)
