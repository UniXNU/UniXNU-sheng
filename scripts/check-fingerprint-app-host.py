#!/usr/bin/env python3
"""Host-only policy checks, ticket/IPC isolation tests, and bootstrap/installer validation."""
from pathlib import Path
import os, re, subprocess, tempfile

root = Path(__file__).resolve().parents[1]

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'policy'
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(root / 'package/tests/fingerprint_policy_host.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'bio'
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I' + str(root / 'package'), str(root / 'package/tests/fingerprint_bio_host.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'enroll'
    subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(root / 'package/tests/fingerprint_enroll_host.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'authorization'
    subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-framework', 'Security', '-framework', 'IOKit', '-framework', 'CoreFoundation',
                    str(root / 'package/tests/fingerprint_authorization_host.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

with tempfile.TemporaryDirectory() as tmp:
    main = Path(tmp) / 'main.swift'
    main.write_bytes((root / 'package/tests/fingerprint_ipc_host.swift').read_bytes())
    exe = Path(tmp) / 'ipc'
    subprocess.run(['xcrun', 'swiftc', str(root / 'scripts/fp/FingerprintIPC.swift'), str(main), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

with tempfile.TemporaryDirectory() as tmp:
    prod = Path(tmp) / 'sheng-fp-login-policy'
    subprocess.run(['xcrun', 'swiftc', '-O', '-target', 'arm64-apple-macos13.0',
                    str(root / 'scripts/fp/FingerprintLoginPolicy.swift'), '-o', str(prod)], check=True)
    assert os.geteuid() != 0, 'Host tests must not run as root'
    for bad_args in ([], ['--disable'], ['--enable'], ['--enable-admin'], ['--disable-admin'], ['--unknown']):
        r = subprocess.run([str(prod), *bad_args], capture_output=True, text=True)
        assert r.returncode != 0, f'expected non-root failure for {bad_args}'
    main = Path(tmp) / 'main.swift'
    main.write_bytes((root / 'scripts/fp/FingerprintLoginPolicy.swift').read_bytes())
    exe = Path(tmp) / 'login-policy-test'
    subprocess.run(['xcrun', 'swiftc', '-DSHENG_FP_LOGIN_POLICY_TEST', str(main),
                    str(root / 'package/tests/fingerprint_login_policy_host.swift'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# Verify terminal sudo PAM source is removed.
assert not (root / 'scripts/fp/pam_sheng_fp.c').exists(), 'pam_sheng_fp.c must remain removed'

for name in ['install.sh', 'uninstall.sh', 'bootstrap.sh']:
    subprocess.run(['sh', '-n', str(root / 'scripts/fp' / name)], check=True)

bootstrap_path = root / 'scripts/fp/bootstrap.sh'
bootstrap_text = bootstrap_path.read_text()
assert 'pam_sheng_fp.so' in bootstrap_text and 'rm -f "$helper/pam_sheng_fp.so"' in bootstrap_text
assert 'auth sufficient' not in bootstrap_text, 'bootstrap.sh must not inject sudo PAM lines'
assert 'ShengFingerprint.prefPane' in bootstrap_text
assert 'fp_screensaver_action=$(sheng_fp_screensaver_action /var/db/sheng-fp 0)' in bootstrap_text
assert 'fp_admin_action=$(sheng_fp_admin_action /var/db/sheng-fp 0)' in bootstrap_text
assert '"$helper/sheng-fp-login-policy" --enable-screensaver' in bootstrap_text
assert '"$helper/sheng-fp-login-policy" --disable-screensaver' in bootstrap_text
assert '"$helper/sheng-fp-login-policy" --enable-admin' in bootstrap_text
assert '"$helper/sheng-fp-login-policy" --disable-admin' in bootstrap_text

# Real bootstrap.sh must reject non-root execution immediately.
nonroot = subprocess.run(['/bin/sh', str(bootstrap_path)], capture_output=True, text=True)
assert nonroot.returncode != 0, 'bootstrap.sh must reject non-root execution'

# Extract policy & sudo_local cleanup helpers from bootstrap.sh and test exhaustively.
policy_funcs_match = re.search(
    r'(?ms)^sheng_fp_policy_action\(\) \{.*?^sheng_fp_admin_action\(\) \{.*?^\}$',
    bootstrap_text,
)
assert policy_funcs_match, 'policy action helpers not found in bootstrap.sh'
policy_funcs_src = policy_funcs_match.group(0)

cleanup_func_match = re.search(r'(?ms)^sheng_fp_cleanup_sudo_local\(\) \{.*?^\}$', bootstrap_text)
assert cleanup_func_match, 'sheng_fp_cleanup_sudo_local helper not found in bootstrap.sh'
cleanup_func_src = cleanup_func_match.group(0)

def eval_policy_action(fn_name: str, fp_dir: Path, expected_uid: int) -> str:
    script = f'set -eu\n{policy_funcs_src}\n{fn_name} "$1" "$2"\n'
    res = subprocess.run(['/bin/sh', '-c', script, 'bootstrap-test', str(fp_dir), str(expected_uid)],
                         check=True, capture_output=True, text=True)
    return res.stdout.strip()

uid = os.geteuid()
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    for fn_name, en_file, dis_file in [
        ('sheng_fp_screensaver_action', 'screensaver_enabled', 'lockscreen_disabled'),
        ('sheng_fp_admin_action', 'admin_enabled', 'admin_disabled'),
    ]:
        # Default (no markers) -> --disable
        d = base / f'{fn_name}-default'; d.mkdir()
        assert eval_policy_action(fn_name, d, uid) == '--disable'
        # Disabled only -> --disable
        d = base / f'{fn_name}-dis'; d.mkdir(); (d / dis_file).write_text('1\n')
        assert eval_policy_action(fn_name, d, uid) == '--disable'
        # Safe 0600 -> --enable
        d = base / f'{fn_name}-600'; d.mkdir(); m = d / en_file; m.write_text(''); m.chmod(0o600)
        assert eval_policy_action(fn_name, d, uid) == '--enable'
        # Both enabled + disabled -> --disable (escape wins)
        d = base / f'{fn_name}-both'; d.mkdir(); m = d / en_file; m.write_text(''); m.chmod(0o600)
        (d / dis_file).write_text('1\n')
        assert eval_policy_action(fn_name, d, uid) == '--disable'
        # Dangling symlink escape -> --disable
        d = base / f'{fn_name}-dangling'; d.mkdir(); m = d / en_file; m.write_text(''); m.chmod(0o600)
        os.symlink('/nonexistent/escape', d / dis_file)
        assert eval_policy_action(fn_name, d, uid) == '--disable'
        # Symlink opt-in -> --disable
        d = base / f'{fn_name}-sym'; d.mkdir(); t = base / f'{fn_name}-target'; t.write_text(''); t.chmod(0o600)
        os.symlink(t, d / en_file)
        assert eval_policy_action(fn_name, d, uid) == '--disable'
        # Group-writable 0660 -> --disable
        d = base / f'{fn_name}-gw'; d.mkdir(); m = d / en_file; m.write_text(''); m.chmod(0o660)
        assert eval_policy_action(fn_name, d, uid) == '--disable'
        # Wrong owner -> --disable
        d = base / f'{fn_name}-owner'; d.mkdir(); m = d / en_file; m.write_text(''); m.chmod(0o600)
        assert eval_policy_action(fn_name, d, uid + 1) == '--disable'

    # Test legacy sudo_local block cleanup: strips our block, preserves other lines, ignores unsafe symlinks/loose modes.
    pam_good = base / 'sudo_local'
    pam_good.write_text(
        '# user top\n'
        '# BEGIN sheng fingerprint\n'
        'auth sufficient /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/pam_sheng_fp.so\n'
        '# END sheng fingerprint\n'
        'auth sufficient pam_tid.so\n'
    )
    pam_good.chmod(0o644)
    subprocess.run(['/bin/sh', '-c', f'set -eu\n{cleanup_func_src}\nsheng_fp_cleanup_sudo_local "$1" "$2"\n',
                    'cleanup-test', str(pam_good), str(uid)], check=True)
    assert pam_good.read_text() == '# user top\nauth sufficient pam_tid.so\n', f'unexpected cleaned sudo_local: {pam_good.read_text()!r}'

    pam_sym_target = base / 'sudo_local_sym_target'
    pam_sym_target.write_text('# BEGIN sheng fingerprint\nfoo\n# END sheng fingerprint\n')
    pam_sym_target.chmod(0o644)
    pam_sym = base / 'sudo_local_sym'
    os.symlink(pam_sym_target, pam_sym)
    subprocess.run(['/bin/sh', '-c', f'set -eu\n{cleanup_func_src}\nsheng_fp_cleanup_sudo_local "$1" "$2"\n',
                    'cleanup-test', str(pam_sym), str(uid)], check=True)
    assert '# BEGIN sheng fingerprint' in pam_sym_target.read_text(), 'symlink target must not be modified'

    pam_loose = base / 'sudo_local_loose'
    pam_loose.write_text('# BEGIN sheng fingerprint\nfoo\n# END sheng fingerprint\n')
    pam_loose.chmod(0o666)
    subprocess.run(['/bin/sh', '-c', f'set -eu\n{cleanup_func_src}\nsheng_fp_cleanup_sudo_local "$1" "$2"\n',
                    'cleanup-test', str(pam_loose), str(uid)], check=True)
    assert '# BEGIN sheng fingerprint' in pam_loose.read_text(), 'group/world-writable file must not be modified'

print('PASS bootstrap.sh screensaver+admin policy & sudo_local cleanup checks')
print('PASS installer shell syntax; no device or PAM policy changed')
