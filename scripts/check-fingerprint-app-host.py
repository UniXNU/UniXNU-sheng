#!/usr/bin/env python3
"""Host-only policy checks and installer syntax validation. Does not install PAM."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'policy'
 subprocess.run(['clang','-std=gnu11','-Wall','-Wextra','-Werror','-O1','-g','-fsanitize=address,undefined',str(root/'package/tests/fingerprint_policy_host.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
for name in ['install.sh','uninstall.sh']:
 subprocess.run(['sh','-n',str(root/'scripts/fp'/name)],check=True)
print('PASS installer shell syntax; no device or PAM policy changed')
