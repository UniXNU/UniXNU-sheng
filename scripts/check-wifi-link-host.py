#!/usr/bin/env python3
"""Host tests of the Apple80211 link metadata helpers (package/tests/wifi_link_host.c, package/WifiLink.h)."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
ATH_INC = Path(os.environ.get('ATH12K_INCLUDE', str(ROOT / 'drivers/Ath12kWifi/include')))

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'wifi-link-host'
    build = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                            '-I', str(ATH_INC), str(PACKAGE / 'tests/wifi_link_host.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if build.returncode != 0:
        sys.stderr.write(build.stderr)
        raise SystemExit('FAIL: wifi link host tests (build)')
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
if result.returncode != 0:
    raise SystemExit('FAIL: wifi link host tests')
print(result.stdout.strip())
print('PASS: wifi link host tests')
