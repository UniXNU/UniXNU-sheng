#!/usr/bin/env python3
"""Host-only policy checks and installer syntax validation. Does not install PAM."""
from pathlib import Path
import os,re,subprocess,tempfile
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
 exe=Path(tmp)/'authorization'
 subprocess.run(['clang','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-framework','Security','-framework','IOKit','-framework','CoreFoundation',str(root/'package/tests/fingerprint_authorization_host.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 main=Path(tmp)/'main.swift';main.write_bytes((root/'package/tests/fingerprint_ipc_host.swift').read_bytes());exe=Path(tmp)/'ipc'
 subprocess.run(['xcrun','swiftc',str(root/'drivers/NativeTouchID/FingerprintIPC.swift'),str(main),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
with tempfile.TemporaryDirectory() as tmp:
 # Verify standalone production compilation of FingerprintLoginPolicy.swift and non-root rejection.
 prod = Path(tmp) / 'sheng-fp-login-policy'
 subprocess.run(['xcrun', 'swiftc', '-O', '-target', 'arm64-apple-macos13.0', str(root / 'drivers/NativeTouchID/FingerprintLoginPolicy.swift'), '-o', str(prod)], check=True)
 assert os.geteuid() != 0, 'Host tests must not run as root'
 for bad_args in ([], ['--disable'], ['--enable'], ['--unknown']):
  r = subprocess.run([str(prod), *bad_args], capture_output=True, text=True)
  assert r.returncode != 0, f'expected non-root failure for {bad_args}'
 # Run unit tests directly against FingerprintLoginPolicy.swift.
 main = Path(tmp) / 'main.swift'; main.write_bytes((root / 'drivers/NativeTouchID/FingerprintLoginPolicy.swift').read_bytes())
 exe = Path(tmp) / 'login-policy-test'
 subprocess.run(['xcrun', 'swiftc', '-DSHENG_FP_LOGIN_POLICY_TEST', str(main), str(root / 'package/tests/fingerprint_login_policy_host.swift'), '-o', str(exe)], check=True)
 subprocess.run([str(exe)], check=True)

for name in ['install.sh', 'uninstall.sh', 'bootstrap.sh']:
 subprocess.run(['sh', '-n', str(root / 'drivers/NativeTouchID' / name)], check=True)

# Verify bootstrap.sh screensaver policy defaults to --disable and only enables on safe opt-in.
bootstrap_path = root / 'drivers/NativeTouchID/bootstrap.sh'
bootstrap_text = bootstrap_path.read_text()
assert 'fp_policy_action=$(sheng_fp_screensaver_action /var/db/sheng-fp 0)' in bootstrap_text, 'bootstrap.sh must evaluate screensaver opt-in against root-owned /var/db/sheng-fp'
assert '"$helper/sheng-fp-login-policy" --enable' in bootstrap_text and '"$helper/sheng-fp-login-policy" --disable' in bootstrap_text
func_match = re.search(r'(?ms)^sheng_fp_screensaver_action\(\) \{.*?^\}$', bootstrap_text)
assert func_match, 'sheng_fp_screensaver_action helper not found in bootstrap.sh'
func_src = func_match.group(0)

# Real bootstrap.sh must reject non-root execution immediately.
nonroot = subprocess.run(['/bin/sh', str(bootstrap_path)], capture_output=True, text=True)
assert nonroot.returncode != 0, 'bootstrap.sh must reject non-root execution'

def eval_bootstrap_action(fp_dir: Path, expected_uid: int) -> str:
 script = f'set -eu\n{func_src}\nsheng_fp_screensaver_action "$1" "$2"\n'
 res = subprocess.run(['/bin/sh', '-c', script, 'bootstrap-test', str(fp_dir), str(expected_uid)], check=True, capture_output=True, text=True)
 return res.stdout.strip()

uid = os.geteuid()
with tempfile.TemporaryDirectory() as tmp:
 base = Path(tmp)
 # 1. Default (no markers): must --disable to keep/restore stock Lock Screen.
 d = base / 'default'; d.mkdir()
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 2. Only lockscreen_disabled: must --disable.
 d = base / 'disabled-only'; d.mkdir(); (d / 'lockscreen_disabled').write_text('1\n')
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 3. Safe opt-in (0600, matching owner, no lockscreen_disabled): --enable.
 d = base / 'optin-600'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o600)
 assert eval_bootstrap_action(d, uid) == '--enable'
 # 4. Safe opt-in (0644, standard sudo touch umask): --enable.
 d = base / 'optin-644'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o644)
 assert eval_bootstrap_action(d, uid) == '--enable'
 # 5. Both screensaver_enabled and lockscreen_disabled: lockscreen_disabled wins (--disable).
 d = base / 'both'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o600)
 (d / 'lockscreen_disabled').write_text('1\n')
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 6. Dangling symlink lockscreen_disabled still forces --disable.
 d = base / 'dangling-disabled'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o600)
 os.symlink('/nonexistent/disabled', d / 'lockscreen_disabled')
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 7. Symlink screensaver_enabled rejected (--disable).
 d = base / 'symlink-optin'; d.mkdir(); target = base / 'target-file'; target.write_text(''); target.chmod(0o600)
 os.symlink(target, d / 'screensaver_enabled')
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 8. Directory screensaver_enabled rejected (--disable).
 d = base / 'dir-optin'; d.mkdir(); (d / 'screensaver_enabled').mkdir()
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 9. Group-writable (0660) and world-writable (0646) opt-in rejected (--disable).
 d = base / 'gw-optin'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o660)
 assert eval_bootstrap_action(d, uid) == '--disable'
 d = base / 'ww-optin'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o646)
 assert eval_bootstrap_action(d, uid) == '--disable'
 # 10. Wrong owner rejected (--disable).
 d = base / 'wrong-owner'; d.mkdir(); m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o600)
 assert eval_bootstrap_action(d, uid + 1) == '--disable'

 # 11. End-to-end dispatch of the actual bootstrap.sh policy block with mock helper & logger.
 block_match = re.search(r'(?ms)^sheng_fp_screensaver_action\(\) \{.*?^fi$', bootstrap_text)
 assert block_match, 'screensaver dispatch block not found in bootstrap.sh'
 dispatch_block = block_match.group(0).replace(
  'sheng_fp_screensaver_action /var/db/sheng-fp 0',
  'sheng_fp_screensaver_action "$fp_test_dir" "$fp_test_uid"',
 )
 helper_dir = base / 'helper'; helper_dir.mkdir()
 log_file = base / 'calls.log'
 mock_helper = helper_dir / 'sheng-fp-login-policy'
 mock_helper.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$fp_calls_log"\nexit "${fp_helper_rc:-0}"\n')
 mock_helper.chmod(0o755)
 for name, optin, rc, expected_arg, expect_logged in [
  ('dispatch-default', False, 0, '--disable', False),
  ('dispatch-optin', True, 0, '--enable', False),
  ('dispatch-failure-nonfatal', False, 1, '--disable', True),
 ]:
  d = base / name; d.mkdir()
  if optin:
   m = d / 'screensaver_enabled'; m.write_text(''); m.chmod(0o600)
  log_file.write_text('')
  logger_file = base / f'{name}.logger'
  logger_file.write_text('')
  script = (
   'set -eu\n'
   f'helper={str(helper_dir)!r}\n'
   f'fp_test_dir={str(d)!r}\n'
   f'fp_test_uid={uid}\n'
   f'fp_calls_log={str(log_file)!r}\n'
   f'fp_helper_rc={rc}\n'
   'export fp_calls_log fp_helper_rc\n'
   f'logger() {{ printf "%s\\n" "$*" >> {str(logger_file)!r}; }}\n'
   f'{dispatch_block}\n'
  )
  subprocess.run(['/bin/sh', '-c', script], check=True)
  assert log_file.read_text().strip() == expected_arg, f'{name}: expected {expected_arg}, got {log_file.read_text()!r}'
  assert bool(logger_file.read_text().strip()) == expect_logged, f'{name}: logger expectation mismatch'

print('PASS bootstrap.sh screensaver opt-in/default policy checks')
print('PASS installer shell syntax; no device or PAM policy changed')
