#!/usr/bin/env python3
"""Stream the verified fastboot archive, retaining porting inputs and fingerprint TAs."""
import argparse
import gzip
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import shutil
import tarfile
import time

ROOT = Path(__file__).resolve().parents[1]
import os
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or ROOT)
directory = DEVICE / '.cache/firmware/sheng'
fingerprint_manifest = json.loads((DEVICE / 'firmware/fingerprint/manifest.json').read_text())
fingerprint_dir = DEVICE / '.cache/firmware/qcom/sm8550/sheng'


def fingerprint_tas_ready():
    for name, expected in fingerprint_manifest['files'].items():
        path = fingerprint_dir / name
        if not path.is_file():
            return False
        data = path.read_bytes()
        allowed = [expected['sha256']] + list(expected.get('alt_sha256', []))
        if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() not in allowed:
            return False
    return True


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--delete-archive', action='store_true')
args = parser.parse_args()
import tomllib
board = DEVICE / 'board.toml'
image = tomllib.load(open(board, 'rb'))['firmware']['image']
record_path = directory / 'porting-inputs.json'
if record_path.is_file():
    import json as _json
    record = _json.loads(record_path.read_text())
    if (record.get('archive_deleted') and record.get('source_url') == image['url']
            and record.get('archive_sha256') == image['sha256'] and fingerprint_tas_ready()):
        print('firmware inputs already extracted; nothing to do')
        raise SystemExit(0)
states = list(directory.glob('*.tgz.ranges.json'))
if len(states) != 1:
    raise SystemExit('Expected one firmware download manifest')
download = json.loads(states[0].read_text())
if (not download.get('verified') or download.get('url') != image['url'] or
        download.get('md5') != image['md5'] or download.get('sha256') != image['sha256']):
    raise SystemExit('Download must finish its verification against board.toml [firmware.image] first')
archive = directory / download['url'].rsplit('/', 1)[1]
if not archive.is_file():
    raise SystemExit(f'Firmware archive is missing: {archive}; run scripts/download-sheng-firmware.py first')
if archive.stat().st_size != image['bytes']:
    raise SystemExit('Archive size changed after verification')
output = directory / 'porting-inputs'
output.mkdir(exist_ok=True)
fingerprint_dir.mkdir(parents=True, exist_ok=True)
selected = []
inventory = []
fingerprint_inputs = {}
started = time.monotonic()
last = started
total_kept = 0
firmware = re.compile(r'^(xbl[^/]*|uefi[^/]*|abl|aop[^/]*|devcfg|hyp|tz|dtbo|boot|vendor_boot|init_boot)\.(elf|img|bin|mbn)$')
with gzip.open(archive, 'rb') as inflated:
    with tarfile.open(fileobj=inflated, mode='r|', bufsize=1024 * 1024) as stream:
        for member in stream:
            if not member.isfile():
                continue
            name = Path(member.name).name
            lower = name.lower()
            inventory.append({'path': member.name, 'bytes': member.size})
            fingerprint_name = 'keymint.mbn' if lower == 'keymint.mbn' else 'NON-HLOS.bin' if lower == 'non-hlos.bin' else None
            retain = firmware.fullmatch(lower) or (
                member.size < 1024 * 1024 and
                (name.startswith('flash_all') or lower in ('md5sum.xml', 'partition.xml', 'android-info.txt')))
            if not retain and fingerprint_name is None:
                if time.monotonic() - last >= 15:
                    print(f'Scanning {member.name}: {member.size / 1024**2:.0f} MiB (not extracted)', flush=True)
                    last = time.monotonic()
                continue
            if fingerprint_name is not None:
                if fingerprint_name in fingerprint_inputs:
                    raise SystemExit(f'Duplicate fingerprint input {fingerprint_name} in firmware archive')
                if fingerprint_name == 'keymint.mbn':
                    destination = fingerprint_dir / 'keymint.mbn'
                    partial = fingerprint_dir / '.keymint.mbn.part'
                    limit = 4 * 1024 * 1024
                else:
                    destination = directory / '.fingerprint-NON-HLOS.bin.part'
                    partial = destination
                    limit = 512 * 1024 * 1024
                if member.size > limit:
                    raise SystemExit(f'Unexpectedly large fingerprint input: {member.name}')
                digest = hashlib.sha256()
                length = 0
                with stream.extractfile(member) as source, partial.open('wb') as target:
                    while blob := source.read(1024 * 1024):
                        target.write(blob)
                        digest.update(blob)
                        length += len(blob)
                if length != member.size:
                    raise SystemExit(f'Truncated tar member: {member.name}')
                if fingerprint_name == 'keymint.mbn':
                    expected = fingerprint_manifest['files']['keymint.mbn']
                    allowed = [expected['sha256']] + list(expected.get('alt_sha256', []))
                    if length != expected['bytes'] or digest.hexdigest() not in allowed:
                        raise SystemExit('keymint.mbn from firmware archive does not match firmware/fingerprint/manifest.json')
                    partial.replace(destination)
                fingerprint_inputs[fingerprint_name] = {'tar_path': member.name, 'bytes': length, 'sha256': digest.hexdigest()}
                print(f'Kept {fingerprint_name}: {length / 1024**2:.1f} MiB', flush=True)
                continue
            if member.size > 512 * 1024**2 or total_kept + member.size > 2 * 1024**3:
                raise SystemExit(f'Unexpectedly large selected input: {member.name}')
            destination = output / name
            if any(entry['file'] == name for entry in selected):
                raise SystemExit(f'Duplicate selected basename: {name}')
            digest = hashlib.sha256()
            length = 0
            partial = destination.with_suffix(destination.suffix + '.part')
            with stream.extractfile(member) as source, partial.open('wb') as target:
                while blob := source.read(1024 * 1024):
                    target.write(blob)
                    digest.update(blob)
                    length += len(blob)
            if length != member.size:
                raise SystemExit(f'Truncated tar member: {member.name}')
            partial.replace(destination)
            selected.append({'file': name, 'tar_path': member.name,
                             'bytes': length, 'sha256': digest.hexdigest()})
            total_kept += length
            print(f'Kept {name}: {length / 1024**2:.1f} MiB', flush=True)
    # Tar EOF can precede gzip EOF; consume the trailer to verify gzip CRC/size.
    while inflated.read(1024 * 1024):
        pass
if not any(entry['file'].lower().startswith('xbl') for entry in selected):
    raise SystemExit('No XBL input was found; preserve the archive for inspection')
if 'keymint.mbn' not in fingerprint_inputs or 'NON-HLOS.bin' not in fingerprint_inputs:
    raise SystemExit('Firmware archive is missing keymint.mbn or NON-HLOS.bin; cannot extract fingerprint TAs')
non_hlos_temp = directory / '.fingerprint-NON-HLOS.bin.part'
extractor_path = ROOT / 'scripts/extract-fpcsheng.py'
if not extractor_path.is_file():
    raise SystemExit(f'Fingerprint extractor missing: {extractor_path}')
spec = importlib.util.spec_from_file_location('extract_fpcsheng', extractor_path)
extractor = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extractor)
try:
    fpcsheng = extractor.extract(non_hlos_temp)
    verified, note = extractor.verify_manifest(fpcsheng)
except Exception as error:
    raise SystemExit(f'Failed to extract fpcsheng.mbn from NON-HLOS.bin: {error}')
if not verified:
    raise SystemExit(f'fpcsheng.mbn verification failed: {note}')
fingerprint_partial = fingerprint_dir / '.fpcsheng.mbn.part'
fingerprint_partial.write_bytes(fpcsheng)
fingerprint_partial.replace(fingerprint_dir / 'fpcsheng.mbn')
non_hlos_temp.unlink(missing_ok=True)
fingerprint_inputs['fpcsheng.mbn'] = {'tar_path': fingerprint_inputs['NON-HLOS.bin']['tar_path'],
                                      'bytes': len(fpcsheng), 'sha256': hashlib.sha256(fpcsheng).hexdigest()}
manifest = {'source_url': download['url'], 'archive_bytes': download['bytes'],
            'archive_md5': download['md5'], 'archive_sha256': download['sha256'],
            'gzip_integrity_verified': True, 'selected': selected, 'inventory': inventory,
            'fingerprint_tas': fingerprint_inputs,
            'retained_bytes': total_kept, 'seconds': round(time.monotonic() - started, 2),
            'archive_deleted': False}
manifest_path = directory / 'porting-inputs.json'
manifest_path.write_text(json.dumps(manifest, indent=2) + '\n')
if args.delete_archive:
    archive.unlink()
    manifest['archive_deleted'] = True
    manifest_path.write_text(json.dumps(manifest, indent=2) + '\n')
print(f'Kept {len(selected)} inputs, {total_kept / 1024**2:.1f} MiB; archive deleted={manifest["archive_deleted"]}', flush=True)
