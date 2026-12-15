#!/usr/bin/env python3
"""Exercise TouchStylus.c (M80p Focus Pen & P81c Focus Pen Pro THP/BLE codec) and TouchStylusHid.cpp under ASan/UBSan."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
with tempfile.TemporaryDirectory() as tmp:
    codec = Path(tmp) / 'TouchStylus.o'
    sanitize = ['-g', '-O1', '-fsanitize=address,undefined']
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', *sanitize,
                    '-c', str(PACKAGE / 'TouchStylus.c'), '-o', str(codec)], check=True)
    for macos in (0, 1):
        exe = Path(tmp) / f'touch-stylus-{macos}'
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', *sanitize,
                        f'-DXNU_TARGET_OS_OSX={macos}', f'-Ddefined_macos={macos}',
                        '-I', str(PACKAGE / 'tests/keyboard-hid'),
                        str(PACKAGE / 'tests/touch_stylus_host.cpp'), str(codec), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
