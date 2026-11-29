#!/usr/bin/env python3
"""Validate real C OOB ownership and HALO relocation/preload code under sanitizers."""
from pathlib import Path
import subprocess
import tempfile
import os

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
  for fixture in ('audio_stock_host', 'cs35_halo_runtime_host'):
    exe = Path(tmp) / fixture
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-o', str(exe)] +
                   [str(ROOT / 'package' / s) for s in ('tests/'+fixture+'.c', 'ShengGpr.c', 'ShengAudioReach.c', 'ShengCs35Halo.c', 'ShengCs35l43.c')], check=True)
    subprocess.run([str(exe)], check=True, env={**os.environ, 'UBSAN_OPTIONS': 'halt_on_error=1', 'ASAN_OPTIONS': 'detect_leaks=0'})
