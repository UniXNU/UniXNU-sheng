#!/usr/bin/env python3
"""Host ASan/UBSan tests for hal/ShengAudioMic.h (package/tests/audio_mic_host.c)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'audio-mic-host'
    build = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                            '-I', str(PACKAGE), str(PACKAGE / 'tests/audio_mic_host.c'), '-lm', '-o', str(exe)],
                           capture_output=True, text=True)
    if build.returncode != 0:
        sys.stderr.write(build.stderr)
        raise SystemExit('FAIL: audio mic host tests (build)')
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: audio mic host tests')
print(result.stdout.strip())
print('PASS: audio mic host tests')
