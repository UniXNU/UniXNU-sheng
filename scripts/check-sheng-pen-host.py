#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for opt-in Xiaomi Focus Pen (M80p) kernel modules:
  - package/tests/sheng_pen_host.cpp (C++20 -Wall -Wextra -Werror)
  - Pure C11 -Wpedantic check on ShengPenHidCore.h & ShengPenPower.h
  - Pure integer (-mgeneral-regs-only) compile check on all 4 kernel stylus headers
  - Python syntax check on scripts/build-gop-legacy-display-27.py
  - Opt-in invariant check (board.toml untouched, TouchWake.h branch intact)
Model tests only; none touches hardware."""
import py_compile
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

cc = shutil.which('clang') or shutil.which('cc') or shutil.which('gcc')
cxx = shutil.which('clang++') or shutil.which('c++') or shutil.which('g++')
if not cc or not cxx:
    raise SystemExit('FAIL: C/C++ compiler not found on PATH')

with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)

    # 1. C++20 unit test suite (ASan+UBSan when supported by host toolchain)
    exe = tmp_path / 'sheng-pen-host'
    base_cmd = [cxx, '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror',
                str(PACKAGE / 'tests/sheng_pen_host.cpp'), '-o', str(exe)]
    san_cmd = [cxx, '-std=c++20', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', str(PACKAGE / 'tests/sheng_pen_host.cpp'), '-o', str(exe)]
    build = subprocess.run(san_cmd, capture_output=True, text=True)
    if build.returncode != 0:
        build = subprocess.run(base_cmd, capture_output=True, text=True)
    if build.returncode != 0:
        sys.stderr.write(build.stderr)
        raise SystemExit('FAIL: sheng pen host tests (build)')
    res = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stderr.write(res.stderr)
    if res.returncode != 0:
        raise SystemExit('FAIL: sheng pen host tests (run)')
    print(res.stdout.strip())

    # 2. Pure C11 -Wpedantic check on C headers
    c11_src = tmp_path / 'pen_c11_check.c'
    c11_obj = tmp_path / 'pen_c11_check.o'
    c11_src.write_text('#include "ShengPenHidCore.h"\n#include "ShengPenPower.h"\nint pen_c11_ok(void) { return 0; }\n',
                       encoding='utf-8')
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wpedantic',
                    '-I', str(PACKAGE), '-c', str(c11_src), '-o', str(c11_obj)], check=True)
    print('[PASS] C11 -Wpedantic check (ShengPenHidCore.h, ShengPenPower.h)')

    # 3. Kernel integer-only (-mgeneral-regs-only) compile check
    int_src = tmp_path / 'pen_intonly_check.cpp'
    int_obj = tmp_path / 'pen_intonly_check.o'
    int_src.write_text(
        '#include "ShengPenHidCore.h"\n'
        '#include "ShengPenPower.h"\n'
        '#include "TouchPen.h"\n'
        '#include "TouchPenStroke.h"\n'
        'int pen_intonly_probe(const uint8_t *buf, size_t len, uint64_t now) {\n'
        '    shengPen::Point pt = {};\n'
        '    int rs = 0, rl = 0;\n'
        '    if (!shengPen::decode(buf, len, true, pt, 130, &rs, &rl)) return rs + rl;\n'
        '    penStroke::StrokeState st = {};\n'
        '    penStroke::Config cfg = {};\n'
        '    auto out = st.onFrame(now, pt.x, pt.y, pt.tiltX, pt.tiltY, 1000u, now, true, pt.tipStrength, cfg);\n'
        '    auto plan = sheng_pen_hid_plan_dispatch(0, out.inRange, out.tipDown, 0, 0);\n'
        '    return out.x + out.y + (int)plan.count;\n'
        '}\n',
        encoding='utf-8',
    )
    subprocess.run([cxx, '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only',
                    '-I', str(PACKAGE), '-c', str(int_src), '-o', str(int_obj)], check=True)
    print('[PASS] -mgeneral-regs-only check (TouchPen.h, TouchPenStroke.h, ShengPenHidCore.h, ShengPenPower.h)')

    # 4. Syntax-check build-gop-legacy-display-27.py without polluting __pycache__
    py_compile.compile(str(ROOT / 'scripts/build-gop-legacy-display-27.py'),
                       cfile=str(tmp_path / 'build_gop.pyc'), doraise=True)
    print('[PASS] py_compile scripts/build-gop-legacy-display-27.py')

# 5. Verify opt-in default-off invariant and TouchWake.h integration
board_toml = (ROOT / 'board.toml').read_text(encoding='utf-8')
if 'touch-pen' in board_toml:
    raise SystemExit('FAIL: board.toml must remain default-off (no touch-pen boot-arg)')
touch_probe = (PACKAGE / 'TouchProbe.cpp').read_text(encoding='utf-8')
start = touch_probe.index('if (work & TouchDisplayWake) {')
branch = touch_probe[start:touch_probe.index('const auto lidAction', start)]
if 'touch_wake_scan_live(' not in branch or 'lastCounter' in branch:
    raise SystemExit('FAIL: TouchDisplayWake branch must keep using touch_wake_scan_live alone')
print('PASS: sheng pen host tests (model only)')
