#!/usr/bin/env python3
"""Build a complete arm64 macOS fingerprint runtime bundle (CLI, daemon, PrefPane, AuthPlugin, fallback App); never deploy."""
from pathlib import Path
import hashlib, math, os, plistlib, shutil, struct, subprocess, sys, zlib

root = Path(__file__).resolve().parents[1]
if len(sys.argv) != 2:
    raise SystemExit('usage: build-fingerprint-app.py OUTPUT')
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
source = root / 'scripts/fp'

def run(*args):
    subprocess.run(list(map(str, args)), check=True)

def write_fingerprint_icon_png(path: Path, size: int = 128) -> None:
    """Generate a crisp macOS-style rounded-square fingerprint PNG icon using stdlib only."""
    cx = (size - 1) / 2.0
    cy = (size - 1) / 2.0
    radius = size * 0.22
    raw = bytearray()
    for y in range(size):
        raw.append(0)
        for x in range(size):
            # Rounded square mask
            dx = max(abs(x - cx) - (cx - radius), 0.0)
            dy = max(abs(y - cy) - (cy - radius), 0.0)
            dist_corner = math.hypot(dx, dy)
            if dist_corner > radius + 1.0:
                raw.extend((0, 0, 0, 0))
                continue
            alpha = int(max(0.0, min(1.0, radius + 1.0 - dist_corner)) * 255)
            # Soft blue-teal gradient background
            t = y / float(size - 1)
            r = int(28 + 18 * t)
            g = int(126 + 34 * (1.0 - t))
            b = int(238 - 20 * t)
            # Concentric fingerprint arcs
            rx = (x - cx) / (size * 0.34)
            ry = (y - (cy + size * 0.03)) / (size * 0.40)
            rad = math.hypot(rx, ry)
            if 0.14 <= rad <= 0.96 and y <= size * 0.84:
                ring = (rad * 5.2) % 1.0
                if abs(ring - 0.5) < 0.16 and not (y > cy + size * 0.22 and abs(x - cx) < size * 0.07):
                    r, g, b = 255, 255, 255
            raw.extend((r, g, b, alpha))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)

    ihdr = struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b'')
    path.write_bytes(png)

# Clean previous bundles
for bname in ('Xiaomi Fingerprint.app', 'ShengFingerprint.prefPane', 'ShengFingerprint.bundle'):
    target = out / bname
    if target.exists():
        shutil.rmtree(target)
stale_pam = out / 'pam_sheng_fp.so'
if stale_pam.exists():
    stale_pam.unlink()

# 1. Transitional fallback App (/Applications/Xiaomi Fingerprint.app)
app = out / 'Xiaomi Fingerprint.app'
mac = app / 'Contents/MacOS'
mac.mkdir(parents=True)
app_source = out / 'app-source'
app_source.mkdir(exist_ok=True)
shutil.copy2(source / 'XiaomiFingerprint.swift', app_source / 'main.swift')
run('xcrun', 'swiftc', '-O', '-target', 'arm64-apple-macos13.0', '-framework', 'AppKit',
    source / 'FingerprintIPC.swift', app_source / 'main.swift', '-o', mac / 'XiaomiFingerprint')
shutil.rmtree(app_source)
(app / 'Contents/Info.plist').write_bytes(plistlib.dumps({
    'CFBundleIdentifier': 'org.unixnu.sheng.fingerprint',
    'CFBundleName': 'Xiaomi Fingerprint',
    'CFBundleDisplayName': '侧边指纹',
    'CFBundleExecutable': 'XiaomiFingerprint',
    'CFBundlePackageType': 'APPL',
    'CFBundleVersion': '2',
    'CFBundleShortVersionString': '0.2',
    'LSMinimumSystemVersion': '13.0',
    'NSHighResolutionCapable': True,
}))

# 2. System Settings PreferencePane (/Library/PreferencePanes/ShengFingerprint.prefPane)
pane = out / 'ShengFingerprint.prefPane'
pane_mac = pane / 'Contents/MacOS'
pane_res = pane / 'Contents/Resources'
pane_mac.mkdir(parents=True)
pane_res.mkdir(parents=True)
write_fingerprint_icon_png(pane_res / 'ShengFingerprint.png')
run('xcrun', 'swiftc', '-O', '-target', 'arm64-apple-macos13.0',
    '-emit-library', '-Xlinker', '-bundle',
    '-module-name', 'ShengFingerprintPrefPane',
    '-framework', 'PreferencePanes', '-framework', 'AppKit',
    source / 'FingerprintIPC.swift', source / 'ShengFingerprintPrefPane.swift',
    '-o', pane_mac / 'ShengFingerprintPrefPane')
(pane / 'Contents/Info.plist').write_bytes(plistlib.dumps({
    'CFBundleIdentifier': 'org.unixnu.sheng.fingerprint.prefpane',
    'CFBundleName': '侧边指纹',
    'CFBundleDisplayName': '侧边指纹',
    'NSPrefPaneIconLabel': '侧边指纹',
    'NSPrefPaneIconFile': 'ShengFingerprint.png',
    'NSPrincipalClass': 'ShengFingerprintPrefPane',
    'CFBundleExecutable': 'ShengFingerprintPrefPane',
    'CFBundlePackageType': 'BNDL',
    'CFBundleSignature': '????',
    'CFBundleVersion': '1',
    'CFBundleShortVersionString': '0.2',
    'LSMinimumSystemVersion': '13.0',
    'NSHighResolutionCapable': True,
}))

# 3. Root manager daemon
manager_source = out / 'manager-source'
manager_source.mkdir(exist_ok=True)
shutil.copy2(source / 'FingerprintManager.swift', manager_source / 'main.swift')
run('xcrun', 'swiftc', '-O', '-target', 'arm64-apple-macos13.0',
    source / 'FingerprintIPC.swift', manager_source / 'main.swift', '-o', out / 'sheng-fp-manager')
shutil.rmtree(manager_source)

# 4. Protected root CLI + authorizationdb policy tool
flags = ['-Wall', '-Wextra', '-Werror', '-O2', '-arch', 'arm64', '-mmacosx-version-min=13.0', '-I' + str(root / 'package')]
run('xcrun', 'clang', *flags, root / 'scripts/sheng-fp-cli.c', '-o', out / 'sheng-fp-cli')
run('xcrun', 'swiftc', '-O', '-target', 'arm64-apple-macos13.0', source / 'FingerprintLoginPolicy.swift', '-o', out / 'sheng-fp-login-policy')

# 5. AuthorizationPlugin bundle (SFAuthorizationPluginView UI + privileged ticket verification)
plugin = out / 'ShengFingerprint.bundle'
plugin_mac = plugin / 'Contents/MacOS'
plugin_mac.mkdir(parents=True)
run('xcrun', 'clang', *flags, '-fobjc-arc', '-bundle',
    '-framework', 'Security', '-framework', 'SecurityInterface',
    '-framework', 'Cocoa', '-framework', 'IOKit', '-framework', 'CoreFoundation',
    source / 'FingerprintAuthorization.c', source / 'FingerprintAuthView.m',
    '-o', plugin_mac / 'ShengFingerprint')
(plugin / 'Contents/Info.plist').write_bytes(plistlib.dumps({
    'CFBundleIdentifier': 'org.unixnu.sheng.fingerprint.authorization',
    'CFBundleName': 'ShengFingerprint',
    'CFBundleExecutable': 'ShengFingerprint',
    'CFBundlePackageType': 'BNDL',
    'CFBundleVersion': '2',
}))

shutil.copy2(source / 'README.md', out / 'README.md')
shutil.copy2(source / 'org.unixnu.sheng-fingerprint.plist', out / 'org.unixnu.sheng-fingerprint.plist')
for name in ['install.sh', 'uninstall.sh', 'bootstrap.sh']:
    shutil.copy2(source / name, out / name)
    (out / name).chmod(0o755)

pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '16384')
if pagesize not in ('4096', '16384'):
    raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')

signed_targets = [
    ('sheng-fp-cli', 'org.unixnu.sheng.fp.sheng-fp-cli'),
    ('sheng-fp-manager', 'org.unixnu.sheng.fp.sheng-fp-manager'),
    ('sheng-fp-login-policy', 'org.unixnu.sheng.fp.sheng-fp-login-policy'),
    ('ShengFingerprint.bundle', 'org.unixnu.sheng.fp.ShengFingerprint-bundle'),
    ('ShengFingerprint.prefPane', 'org.unixnu.sheng.fp.ShengFingerprint-prefPane'),
    ('Xiaomi Fingerprint.app', 'org.unixnu.sheng.fp.app'),
]
for name, ident in signed_targets:
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize, '--identifier', ident, out / name)
    run('codesign', '--verify', '--strict', out / name)

files = sorted(p for p in out.rglob('*') if p.is_file() and p.name != 'SHA256SUMS')
(out / 'SHA256SUMS').write_text(''.join(
    hashlib.sha256(p.read_bytes()).hexdigest() + '  ' + str(p.relative_to(out)) + '\n' for p in files
))
print(out)
