#!/usr/bin/env bash
# Run one timed image, retrieve its Linux log and confirm the final fastboot state.
# Usage: SERIAL=<serial> READER=<reader.img> [AUTORESET_SECONDS=180] [ADDON=<runtime.bin>] [CORE=<checkout>] [EXTRA_KERNEL_ARGS="icon-cb=1:4"] [USERDATA=<full.sparse>] [OUT=<directory>] run-sheng-unattended.sh IMAGE [wait_seconds=600]
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
exec python3 - "$ROOT" "$@" <<'PY'
import os
import json
from pathlib import Path
import re
import secrets
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import tomllib

root = Path(sys.argv[1])
if len(sys.argv) not in (3, 4):
    sys.exit('usage: run-sheng-unattended.sh IMAGE [wait_seconds=600]')
image = Path(sys.argv[2]).resolve()
limit = int(sys.argv[3]) if len(sys.argv) == 4 else 600
serial = os.environ.get('SERIAL')
reader = Path(os.environ.get('READER', root / 'out/sheng/boot/sheng-linux-log.img')).resolve()
output = Path(os.environ.get('OUT', root / 'build/sheng-logs')).resolve()
userdata = Path(os.environ['USERDATA']).resolve() if os.environ.get('USERDATA') else None
if not image.is_file() or not reader.is_file() or limit <= 0:
    sys.exit('require existing test and reader images and a positive timeout')
if userdata is not None and not userdata.is_file():
    sys.exit('USERDATA must name the full-partition sparse image')
maximum = tomllib.loads((root / 'board.toml').read_text())['bootimg']['image']['ramdisk_max_bytes']
for candidate in (image, reader):
    with candidate.open('rb') as source:
        header = source.read(48)
    if len(header) < 48 or header[:8] != b'ANDROID!':
        sys.exit(f'{candidate}: require an Android boot image')
    if struct.unpack_from('<I', header, 40)[0] != 4:
        sys.exit(f'{candidate}: sheng unattended tests require boot header v4')
    if struct.unpack_from('<I', header, 16)[0] > maximum:
        sys.exit(f'{candidate}: encoded ramdisk exceeds the {maximum}-byte sheng limit')
if sys.platform == 'darwin':
    subprocess.Popen(['/usr/bin/caffeinate', '-is', '-w', str(os.getpid())])

def devices():
    result = subprocess.run(['fastboot', 'devices'], capture_output=True, text=True, check=True, timeout=10)
    return [line.split()[0] for line in result.stdout.splitlines() if line.split()]

if not serial:
    found = devices()
    if len(found) != 1:
        sys.exit('set SERIAL when exactly one fastboot device is not present')
    serial = found[0]

def wait_fastboot(seconds, observe=None):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if observe is not None:
            observe()
        if serial in devices():
            try:
                result = subprocess.run(['fastboot', '-s', serial, 'getvar', 'product'],
                                        capture_output=True, text=True, timeout=5)
                if result.returncode == 0 and re.search(r'^product:\s*sheng\s*$', result.stdout + result.stderr, re.M):
                    return
            except subprocess.TimeoutExpired:
                pass
        time.sleep(2)
    raise SystemExit(f'{serial}: fastboot did not appear within {seconds}s; evidence retained in {output}')

slot_fix_used = False

def fastboot_getvar(name):
    result = subprocess.run(['fastboot', '-s', serial, 'getvar', name],
                            capture_output=True, text=True, timeout=10)
    match = re.search(r'^' + re.escape(name) + r':\s*(\S+)', result.stdout + result.stderr, re.M)
    if not match:
        raise SystemExit(f'{serial}: fastboot did not report {name}')
    return match.group(1)

def boot(path):
    global slot_fix_used
    selected = fastboot_getvar('current-slot')
    if selected != 'a':
        # This device must stay on slot a; never touch or activate slot b.
        raise SystemExit(f'{serial}: current-slot is {selected!r}; refusing to boot or change the slot (only slot a is allowed)')
    if fastboot_getvar('slot-unbootable:a') != 'no':
        raise SystemExit(f'{serial}: slot a is marked unbootable')
    retry = fastboot_getvar('slot-retry-count:a')
    if not retry.isdigit():
        raise SystemExit(f'{serial}: invalid slot-retry-count:a {retry!r}')
    # Give a low retry budget one chance to recover, but never more than once per run.
    if int(retry) <= 4 and not slot_fix_used:
        subprocess.run(['fastboot', '-s', serial, 'set_active', 'a'], check=True, timeout=15)
        slot_fix_used = True
    try:
        subprocess.run(['fastboot', '-s', serial, 'boot', str(path)], check=True, timeout=120)
    except subprocess.TimeoutExpired:
        print(f'{serial}: boot acknowledgement timed out; waiting for the image return timer', flush=True)
        return False
    return True

output.mkdir(parents=True, exist_ok=True)
previous_tags = {line[4:] for path in output.glob('*/header.txt')
                 for line in path.read_text(errors='replace').splitlines() if line.startswith('tag=')}
tag = 's' + secrets.token_hex(3)[:5]
while tag in previous_tags:
    tag = 's' + secrets.token_hex(3)[:5]
tagged_directory = tempfile.TemporaryDirectory(prefix='sheng-timed-boot-')
tagged = Path(tagged_directory.name) / image.name
(output / 'boot-attempt.json').write_text(json.dumps(dict(image=image.name, reader=reader.name, expected_tag=tag), indent=2) + '\n')
repack = [sys.executable, str(root / 'scripts/repack-sheng-boot.py'), str(image), str(tagged),
          '--kernel-arg', 'build-tag=' + tag]
if os.environ.get('CORE'):
    repack += ['--core', str(Path(os.environ['CORE']).resolve())]
if os.environ.get('AUTORESET_SECONDS'):
    seconds = int(os.environ['AUTORESET_SECONDS'])
    if seconds < 60 or seconds + 120 > limit:
        sys.exit('AUTORESET_SECONDS must be at least 60 and leave 120 seconds within the host wait')
    repack += ['--kernel-arg', f'autoreset={seconds}', '--kernel-arg', 'diag=1', '--kernel-arg', f'diag-export={seconds - 30}']
if os.environ.get('ADDON'):
    addon = Path(os.environ['ADDON']).resolve()
    with addon.open('rb') as source:
        if source.read(8) != b'NGPUADD2':
            sys.exit('ADDON must name a runtime addon')
    repack += ['--payload-file', str(addon) + '=EFI/UniXNU/Payloads/kernel.macho.gpuaddon']
blocked_kernel_args = {'autoreset', 'diag-export', 'build-tag',
                       'data-reset', 'data-persist', 'log-reserve', 'ufs-part'}
for value in shlex.split(os.environ.get('EXTRA_KERNEL_ARGS', '')):
    key = value.split('=', 1)[0]
    if key in blocked_kernel_args:
        sys.exit(f'EXTRA_KERNEL_ARGS may not set {key}; the runner forbids data-reset/persistence-layout and diagnostic overrides')
    repack += ['--kernel-arg', value]
subprocess.run(repack, check=True)
wait_fastboot(30)
if userdata is not None:
    def variable(name):
        result = subprocess.run(['fastboot', '-s', serial, 'getvar', name],
                                capture_output=True, text=True, check=True, timeout=15)
        match = re.search(r'^' + re.escape(name) + r':\s*(\S+)', result.stdout + result.stderr, re.M)
        if not match:
            raise SystemExit('fastboot did not report ' + name)
        return match[1]
    if variable('product') != 'sheng':
        sys.exit('USERDATA requires the sheng product')
    partition = int(variable('partition-size:userdata'), 0)
    with userdata.open('rb') as source:
        header = source.read(28)
    if len(header) != 28:
        sys.exit('USERDATA has no Android sparse header')
    magic, major, _, _, _, block, blocks, _, _ = struct.unpack('<I4H4I', header)
    if magic != 0xed26ff3a or major != 1 or block * blocks != partition:
        sys.exit('USERDATA must cover the complete reported userdata partition')
    print(f'{serial}: writing the complete {partition}-byte userdata partition', flush=True)
    subprocess.run(['fastboot', '-s', serial, 'flash', 'userdata', str(userdata)], check=True, timeout=3600)
camera = Path(os.environ['CAMERA_FRAME']).resolve() if os.environ.get('CAMERA_FRAME') else None
camera_times = sorted(set(int(value) for value in os.environ.get('CAMERA_KEEP_SECONDS', '120 150 175').split())) if camera else []
if any(value <= 0 or value >= limit for value in camera_times):
    sys.exit('CAMERA_KEEP_SECONDS must fall within the test wait')
started = time.monotonic()
started_wall = time.time()
def capture_camera():
    while camera_times and time.monotonic() - started >= camera_times[0]:
        second = camera_times.pop(0)
        destination = output / f'{tag}-camera-{second}s.jpg'
        try:
            if camera.stat().st_mtime >= started_wall:
                shutil.copyfile(camera, destination)
                print(f'{serial}: retained camera frame {destination.name}', flush=True)
            else:
                print(f'{serial}: camera frame at {second}s is stale', flush=True)
        except OSError as error:
            print(f'{serial}: camera frame at {second}s unavailable: {error}', flush=True)
acknowledged = boot(tagged)
time.sleep(2)
wait_fastboot(limit, capture_camera if camera else None)
test_seconds = time.monotonic() - started
print(f'{serial}: test image returned after {test_seconds:.3f}s; collecting its log', flush=True)
reader_started = time.monotonic()
reader_acknowledged = boot(reader)
command = [sys.executable, str(root / 'scripts/read-sheng-log.py'), '--wait', '120', '--out', str(output), '--expected-tag', tag]
if os.environ.get('PORT'):
    command += ['--port', os.environ['PORT']]
try:
    result = subprocess.run(command, timeout=270).returncode
except subprocess.TimeoutExpired:
    result = 124
    print('log retrieval exceeded 270s; waiting for the reader return timer', flush=True)
wait_fastboot(330)
header_fresh = any(('tag=' + tag) in path.read_text(errors='replace').splitlines() for path in output.glob('*/header.txt'))
checkpoint_fresh = any(('tag=' + tag) in path.read_text(errors='replace').splitlines() for path in output.glob('*/startup-checkpoint.txt'))
fresh = header_fresh or checkpoint_fresh
if result == 0 and not fresh:
    result = 3
    print(f'{serial}: the capture does not carry test tag {tag}; this boot is unqualified', flush=True)
(output / 'cycle.json').write_text(json.dumps(dict(
    image=image.name, reader=reader.name, boot_acknowledged=acknowledged,
    expected_tag=tag, fresh_log=fresh, header_fresh=header_fresh, checkpoint_fresh=checkpoint_fresh,
    test_seconds=round(test_seconds, 3), reader_acknowledged=reader_acknowledged,
    reader_seconds=round(time.monotonic() - reader_started, 3),
    reader_exit=result, final_fastboot=True), indent=2) + '\n')
print(f'{serial}: returned to fastboot; log reader exit={result}', flush=True)
tagged_directory.cleanup()
sys.exit(result)
PY
