"""Decompress and verify a downloaded root image on the computer; no device access."""
import argparse,hashlib,json,struct
from compression import zstd
from pathlib import Path
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--input',type=Path,required=True); parser.add_argument('--report',type=Path,required=True)
parser.add_argument('--output',type=Path,default=Path('userdata-root.img')); args=parser.parse_args()
report=json.loads(args.report.read_text(encoding='utf-8'))
temporary=args.output.with_name(args.output.name+'.partial')
if args.output.exists() or temporary.exists(): raise SystemExit('STOP: choose a fresh output path')
with args.input.open('rb') as source: compressed=hashlib.file_digest(source,'sha256').hexdigest()
if compressed!=report['compressed_sha256']: raise SystemExit('STOP: compressed image SHA-256 mismatch')
digest=hashlib.sha256(); total=0
with zstd.open(args.input,'rb') as source,temporary.open('wb') as output:
    for data in iter(lambda:source.read(8*1048576),b''):
        total+=len(data)
        if total>report['image_bytes']: raise ValueError('Decompressed image exceeds declared size')
        output.write(data); digest.update(data)
if total!=report['image_bytes'] or digest.hexdigest()!=report['image_sha256']:
    raise SystemExit('STOP: raw root image size/SHA-256 mismatch; partial output retained')
with temporary.open('rb') as source: header=source.read(4096)
rows=report['windows']+report['objects']; magic,version,count,size=struct.unpack_from('<8sIIQ',header)
if (magic!=b'SHNGROOT' or version!=2 or count!=len(rows) or size!=total
        or hashlib.sha256(header[:4064]).digest()!=header[4064:]
        or hashlib.sha256(header).hexdigest()!=report['manifest_sha256']): raise SystemExit('STOP: root manifest mismatch')
for index,row in enumerate(rows):
    name,offset,length,block,flags,checksum,_=struct.unpack_from('<32sQQII32s40s',header,24+128*index)
    window=index<len(report['windows'])
    if (name.rstrip(bytes(1)).decode('ascii')!=row['name'] or offset!=row['offset'] or length!=row['size']
            or checksum.hex()!=row['sha256'] or (block,flags)!=((512,1) if window else (4096,3))):
        raise SystemExit('STOP: manifest row mismatch')
temporary.replace(args.output)
print('PASS: compressed checksum, raw checksum, size and SHNGROOT v2 manifest; '+str(args.output.resolve()))
