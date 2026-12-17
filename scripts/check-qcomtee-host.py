#!/usr/bin/env python3
"""Host tests of the QTEE object invocation codec and callback loop (package/tests/qcomtee_host.c, package/QcomTeeMsg.c) and the
SCM function ids (package/QcomScm.h). Model tests only; a fake QTEE stands in for the secure world."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
SOURCES = ['tests/qcomtee_host.c', 'QcomTeeMsg.c']

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'qcomtee-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: QTEE message host tests')
print(result.stdout.strip())
print('PASS: QTEE message host tests (model only)')
