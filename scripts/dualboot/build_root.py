#!/usr/bin/env python3
"""Add the original signed policy tables to an unmodified upstream root image."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

MIB = 1 << 20
GIB = 1 << 30
CAPACITY = 96 * GIB
DATA = 64 * GIB
device = Path(__file__).resolve().parents[2]
core = device.parent / 'UniXNU'
work = core / 'out/sheng/ipados-27.0.1-24A446/sheng_ipados27'
subprocess.run([sys.executable, str(core / 'unixnu'), 'build', 'userdata', '-D', str(device), '--os', '27'],
               cwd=core, check=True)
directory = work / 'userdata'
image = directory / 'userdata-root.img'
report_path = directory / 'userdata-root.json'
report = json.loads(report_path.read_text())
header = bytearray(image.open('rb').read(4096))
if header[:8] != b'SHNGROOT' or hashlib.sha256(header[:4064]).digest() != header[4064:]:
    raise SystemExit('Invalid root-image manifest')
if struct.unpack_from('<II', header, 8) != (1, len(report['windows'])) or report.get('objects'):
    raise SystemExit('Expected a fresh upstream image with no policy objects')
cursor = report['image_bytes']
objects = []
for window in report['windows']:
    name, offset, size = window['name'], window['offset'], window['size']
    policy = device / 'scripts/policies/ipados-27.0.1-24A446' / name
    signed = (policy / 'manifest.header.bin').read_bytes()
    evidence = json.loads((policy / 'verification.json').read_text())
    anchor = (policy / 'trusted-key.bin').read_bytes()
    blocks = (size + 4095) // 4096
    if (len(signed) != 544 or signed[:8] != b'VROOT01\0' or
            struct.unpack_from('<QQ', signed, 24) != (size, blocks) or
            hashlib.sha256(anchor).digest() != signed[120:152] or
            evidence['image_bytes'] != size or evidence['image_sha256'] != window['sha256'] or
            signed[56:88].hex() != window['sha256']):
        raise SystemExit(f'{name}: signed policy does not describe this original image')
    table = directory / (name + '.vroot')
    whole, table_hash = hashlib.sha256(), hashlib.sha256()
    with image.open('rb') as source, table.open('wb') as target:
        source.seek(offset)
        remaining = size
        while remaining:
            chunk = source.read(min(4 * MIB, remaining))
            if len(chunk) != min(4 * MIB, remaining):
                raise SystemExit(f'{name}: short image read')
            whole.update(chunk)
            hashes = b''.join(hashlib.sha256(chunk[at:at + 4096]).digest()
                              for at in range(0, len(chunk), 4096))
            target.write(hashes)
            table_hash.update(hashes)
            remaining -= len(chunk)
    if whole.hexdigest() != window['sha256'] or table_hash.digest() != signed[88:120]:
        raise SystemExit(f'{name}: image or table differs from the original signed policy')
    cursor = (cursor + MIB - 1) // MIB * MIB
    objects.append({'name': name + '.vroot', 'offset': cursor, 'size': table.stat().st_size,
                    'sha256': table_hash.hexdigest()})
    cursor += (table.stat().st_size + MIB - 1) // MIB * MIB
    print(f'{name}: original image and signed hash-table digest match', flush=True)
if len(report['windows']) + len(objects) > 8 or cursor + DATA + GIB + 512 * MIB > CAPACITY:
    raise SystemExit('Root, Data, store overhead and log reserve do not fit the planned 96 GiB partition')
with image.open('r+b') as target:
    target.truncate(cursor)
    for item in objects:
        target.seek(item['offset'])
        with (directory / item['name']).open('rb') as source:
            shutil.copyfileobj(source, target, 4 * MIB)
    struct.pack_into('<IIQ', header, 8, 2, len(report['windows']) + len(objects), cursor)
    for index, item in enumerate(objects, len(report['windows'])):
        struct.pack_into('<32sQQII32s40s', header, 24 + 128 * index, item['name'].encode(),
                         item['offset'], item['size'], 4096, 3, bytes.fromhex(item['sha256']), bytes(40))
    header[4064:] = hashlib.sha256(header[:4064]).digest()
    target.seek(0)
    target.write(header)
with image.open('rb') as source:
    digest = hashlib.file_digest(source, 'sha256').hexdigest()
report.update(image_bytes=cursor, image_sha256=digest, objects=objects,
              manifest_sha256=hashlib.sha256(header).hexdigest(), target_partition='unixnu',
              planned_partition_bytes=CAPACITY, userdata_bytes=CAPACITY, data_bytes=DATA,
              flash_command='fastboot flash unixnu userdata-root.img', hardware_tested=False)
report_path.write_text(json.dumps(report, indent=2) + '\n')
subprocess.run(['zstd', '-T0', '-3', '--force', str(image), '-o', str(image) + '.zst'], check=True)
compressed = Path(str(image) + '.zst')
with compressed.open('rb') as source:
    compressed_digest = hashlib.file_digest(source, 'sha256').hexdigest()
(directory / 'SHA256SUMS').write_text(f'{digest}  {image.name}\n{compressed_digest}  {compressed.name}\n')
print(f'Root ready for a 96 GiB unixnu partition, Data 64 GiB. Image SHA-256: {digest}')
