#!/usr/bin/env python3
"""Host-only Touch ID policy/bio checks and sheng-biometricd build verification."""
from pathlib import Path
import subprocess, sys, tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'policy'
    subprocess.run([
        'clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-fsanitize=address,undefined',
        str(root / 'package/tests/fingerprint_policy_host.c'), '-o', str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'bio'
    subprocess.run([
        'clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-fsanitize=address,undefined', '-I' + str(root / 'package'),
        str(root / 'package/tests/fingerprint_bio_host.c'), '-o', str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp) / 'out'
    subprocess.run([sys.executable, str(root / 'scripts/build-fingerprint-app.py'), str(out)], check=True)
    assert (out / 'sheng-biometricd').is_file()
    assert (out / 'SHA256SUMS').is_file()
print('PASS NativeTouchID policy/bio host checks and sheng-biometricd build')
