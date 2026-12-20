#!/usr/bin/env python3
"""Build sheng's macOS Camera Extension host app, CLI tool, and LaunchDaemon.

  build-sheng-camera.py OUTDIR [TARGET]

Produces:
  OUTDIR/QcomCameraHost.app         (embeds org.unixnu.QcomCamera.Ext.systemextension)
  OUTDIR/bin/qcom-camera-cli        (direct QcomCameraService diagnostic/capture CLI)
  OUTDIR/daemons/org.unixnu.camera.plist
"""
import plistlib
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEVICE = ROOT / 'device' if (ROOT / 'device/drivers/QcomCamera').is_dir() else ROOT
CAM = DEVICE / 'drivers/QcomCamera'
if not (CAM / 'tools/build-macos-camera.py').is_file():
    sys.exit(f'QcomCamera checkout missing at {CAM}')

if len(sys.argv) not in (2, 3):
    sys.exit(__doc__)

out = Path(sys.argv[1]).resolve()
target = sys.argv[2] if len(sys.argv) == 3 else 'arm64e-apple-macos27.0'
shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)

subprocess.run([sys.executable, CAM / 'tools/build-macos-camera.py', out, target], check=True)

# Stage CLI under bin/ for addon-add-dir.py.
bin_dir = out / 'bin'
bin_dir.mkdir()
shutil.move(str(out / 'qcom-camera-cli'), str(bin_dir / 'qcom-camera-cli'))

# Stage LaunchDaemon that installs a real copy (not a symlink, required by sysextd)
# into /Applications/QcomCameraHost.app when missing or updated, then activates it.
daemons = out / 'daemons'
daemons.mkdir()
cmd = (
    "src='/Library/QcomCamera/QcomCameraHost.app'; "
    "dst='/Applications/QcomCameraHost.app'; "
    "if [ ! -d \"$src\" ]; then exit 0; fi; "
    "if [ ! -d \"$dst\" ] || ! /usr/bin/cmp -s \"$src/Contents/MacOS/QcomCameraHost\" \"$dst/Contents/MacOS/QcomCameraHost\"; then "
    "/bin/mkdir -p /Applications; /bin/rm -rf \"$dst\"; /bin/cp -Rp \"$src\" \"$dst\"; fi; "
    "exec \"$dst/Contents/MacOS/QcomCameraHost\" --activate"
)
(daemons / 'org.unixnu.camera.plist').write_bytes(plistlib.dumps({
    'Label': 'org.unixnu.camera',
    'RunAtLoad': True,
    'ProgramArguments': ['/bin/sh', '-c', cmd],
    'StandardOutPath': '/private/var/log/qcom-camera-host.log',
    'StandardErrorPath': '/private/var/log/qcom-camera-host.log',
}, fmt=plistlib.FMT_XML))

# Enforce NGPUADD2 160-byte path limit across every staged file.
for prefix, base in (
    ('Library/QcomCamera/QcomCameraHost.app', out / 'QcomCameraHost.app'),
    ('bin', bin_dir),
    ('Library/LaunchDaemons', daemons),
):
    for f in base.rglob('*'):
        if f.is_file():
            rel = f.relative_to(base).as_posix()
            full = f'{prefix}/{rel}'
            if len(full.encode()) + 1 > 160:
                sys.exit(f'addon path exceeds 160 bytes ({len(full) + 1}): {full}')
print(f'STAGED camera runtime in {out} ({target})')
