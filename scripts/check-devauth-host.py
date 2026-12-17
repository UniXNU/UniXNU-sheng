#!/usr/bin/env python3
"""Host tests of the keyboard-cover devauth pieces (package/tests/devauth_host.c): the RPMB listener dispatcher (package/ShengRpmb.c)
and the devauth session (package/ShengDevauth.c over package/QcomTeeMsg.c). Model tests only; a fake RPMB storage stands in for the UFS
RPMB partition and a fake QTEE for the secure world."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
SOURCES = ['tests/devauth_host.c', 'ShengRpmb.c', 'ShengDevauth.c', 'QcomTeeMsg.c']

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'devauth-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-Wframe-larger-than=1024', '-fsanitize=address,undefined',
                    *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: devauth host tests')
print(result.stdout.strip())
print('PASS: devauth host tests (model only)')
