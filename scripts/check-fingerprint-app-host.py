#!/usr/bin/env python3
"""Host-only policy checks and installer syntax validation. Does not install PAM."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'policy'
 subprocess.run(['clang','-std=gnu11','-Wall','-Wextra','-Werror','-O1','-g','-fsanitize=address,undefined',str(root/'package/tests/fingerprint_policy_host.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'bio'
 subprocess.run(['clang','-std=gnu11','-Wall','-Wextra','-Werror','-O1','-g','-fsanitize=address,undefined','-I'+str(root/'package'),str(root/'package/tests/fingerprint_bio_host.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'enroll'
 subprocess.run(['clang','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(root/'package/tests/fingerprint_enroll_host.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 main=Path(tmp)/'main.swift';main.write_bytes((root/'package/tests/fingerprint_ipc_host.swift').read_bytes());exe=Path(tmp)/'ipc'
 subprocess.run(['xcrun','swiftc',str(root/'scripts/fp/FingerprintIPC.swift'),str(main),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'ctk'
 subprocess.run(['xcrun','clang','-Wall','-Wextra','-Werror','-fobjc-arc','-framework','Foundation','-framework','CryptoTokenKit','-framework','Security',str(root/'package/tests/fingerprint_ctk_host.m'),str(root/'scripts/fp/OpenHankoAuthOperation.m'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'token-session'
 subprocess.run(['xcrun','clang','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(root/'package/tests/fingerprint_token_session_host.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
for name in ['install.sh','uninstall.sh','bootstrap.sh']:
 subprocess.run(['sh','-n',str(root/'scripts/fp'/name)],check=True)
print('PASS installer shell syntax; no device or PAM policy changed')
