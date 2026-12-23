#!/usr/bin/env python3
"""Host tests of the touch controller check after a display wake (package/tests/touch_wake_host.c, package/TouchWake.h). Model tests only."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'touch-wake-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/touch_wake_host.c'), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: touch wake host tests')

# The wake branch must take its verdict from TouchWake.h, not from the last processed counter.
source = (PACKAGE / 'TouchProbe.cpp').read_text()
start = source.index('if (work & TouchDisplayWake) {')
branch = source[start:source.index('const auto lidAction', start)]
if 'touch_wake_scan_live(' not in branch or 'lastCounter' in branch:
    raise SystemExit('FAIL: the wake branch does not use touch_wake_scan_live alone')
print(result.stdout.strip())
print('PASS: touch wake host tests (model only)')
