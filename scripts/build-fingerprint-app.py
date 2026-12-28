#!/usr/bin/env python3
"""Build and sign the arm64 macOS Mesa Touch ID daemon (sheng-biometricd); never deploy."""
from pathlib import Path
import hashlib, os, shutil, subprocess, sys

root = Path(__file__).resolve().parents[1]
if len(sys.argv) != 2:
    raise SystemExit('usage: build-fingerprint-app.py OUTPUT')
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
source = Path(os.environ.get('SHENG_FINGERPRINT_SOURCE') or (root / 'drivers/NativeTouchID')).resolve()


def run(*args):
    subprocess.run(list(map(str, args)), check=True)


run(
    'xcrun', 'clang', '-O2', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
    '-arch', 'arm64', '-mmacosx-version-min=13.0',
    '-I' + str(root / 'package'),
    '-I' + str(root / 'scripts'),
    '-I' + str(source),
    '-F' + str(source / 'stubs'),
    '-framework', 'Foundation',
    '-framework', 'IOKit',
    '-framework', 'BiometricSupport',
    '-framework', 'BiometricKit',
    '-framework', 'CoreGraphics',
    '-framework', 'AppKit',
    source / 'sheng_biometricd.m',
    source / 'sheng_fpc_bridge.c',
    '-o', out / 'sheng-biometricd',
)
shutil.copy2(source / 'README.md', out / 'README.md')
pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '16384')
if pagesize not in ('4096', '16384'):
    raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')
run(
    'codesign', '--force', '--sign', '-', '--pagesize', pagesize,
    '--identifier', 'org.unixnu.sheng.fp.sheng-biometricd',
    out / 'sheng-biometricd',
)
run('codesign', '--verify', '--strict', out / 'sheng-biometricd')
files = sorted(p for p in out.rglob('*') if p.is_file() and p.name != 'SHA256SUMS')
(out / 'SHA256SUMS').write_text(
    ''.join(hashlib.sha256(p.read_bytes()).hexdigest() + '  ' + str(p.relative_to(out)) + '\n' for p in files)
)
print(out)
