#!/usr/bin/env python3
"""Run the iPadOS sheng charging policy against scripted GLINK messages."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
package = root / 'kits/sheng' if (root / 'kits/sheng').is_dir() else root / 'package'
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / 'charge-policy'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-DXNU_TARGET_OS_IOS=1',
                    '-D__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__=270000',
                    '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', str(package / 'tests/charge_policy_host.c'),
                    str(package / 'ShengBattmgr.c'), str(package / 'ShengChargeAuth.c'),
                    '-o', str(exe)], check=True)
    subprocess.run([exe], check=True)
