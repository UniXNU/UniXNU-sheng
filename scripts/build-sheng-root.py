"""Stream an authenticated SHNGROOT v2 image to Zstandard; Python 3.14.
No tablet access or intermediate raw root image. Reuses the original signed policies.
"""
import argparse,base64,contextlib,hashlib,json,mmap,struct,subprocess,sys,tempfile,uuid
from compression import zstd
from dataclasses import dataclass
from pathlib import Path
MIB=1<<20
GIB=1<<30
CAPACITY=124554051584

@dataclass
class Window:
    name:str
    size:int
    policies:Path
    blocks:object

def der(tag,value):
    n=len(value); width=(n.bit_length()+7)//8
    length=bytes([n]) if n<128 else bytes([128+width])+n.to_bytes(width,'big')
    return bytes([tag])+length+value

def integer(value):
    value=value.lstrip(bytes(1)) or bytes(1)
    return der(2,(bytes(1)+value) if value[0]&128 else value)

def policy(w,scratch,openssl):
    directory=w.policies/w.name
    h=(directory/'manifest.header.bin').read_bytes()
    key=(directory/'trusted-key.bin').read_bytes()
    r=json.loads((directory/'verification.json').read_text())
    if (len(h)!=544 or len(key)!=395 or key[:8]!=b'VROOTKEY' or key[392:]!=bytes.fromhex('010001')
            or not key[8]&128 or not key[391]&1): raise ValueError('Incomplete policy: '+w.name)
    magic,version,length,block,flags,size,count=struct.unpack_from('<8s4I2Q',h)
    identity=str(uuid.UUID(bytes=h[40:56])).upper(); anchor=hashlib.sha256(key).digest()
    if (magic!=b'VROOT01'+bytes(1) or version!=1 or length!=160 or block!=4096 or flags
            or size!=w.size or count!=(size+4095)//4096 or r['image_bytes']!=size
            or r['blocks_verified']!=count or r['image_sha256']!=h[56:88].hex()
            or r['volume_uuid'].upper()!=identity or r['trusted_key_sha256']!=anchor.hex()
            or h[120:152]!=anchor or struct.unpack_from('<Q',h,152)[0]!=r['generation']
            or r['generation']<=0): raise ValueError('Policy mismatch: '+w.name)
    encoded=der(48,integer(key[8:392])+integer(key[392:]))
    pem=bytes([10]).join([b'-----BEGIN RSA PUBLIC KEY-----',base64.encodebytes(encoded).rstrip(),b'-----END RSA PUBLIC KEY-----',b''])
    pub=scratch/(w.name+'-public.pem'); message=scratch/(w.name+'-header.bin'); sig=scratch/(w.name+'-signature.bin')
    pub.write_bytes(pem); message.write_bytes(h[:160]); sig.write_bytes(h[160:])
    subprocess.run([openssl,'dgst','-sha256','-verify',str(pub),'-signature',str(sig),str(message)],check=True,capture_output=True)
    return dict(image_hash=h[56:88],table_hash=h[88:120],anchor=anchor,table_size=count*32)

def assemble(windows,output,capacity=CAPACITY,openssl='openssl'):
    if not windows or len(windows)>4 or len({w.name for w in windows})!=len(windows): raise ValueError('Invalid windows')
    output=Path(output); output.parent.mkdir(parents=True,exist_ok=True)
    temporary=output.with_name(output.name+'.partial')
    if output.exists() or temporary.exists(): raise ValueError('Use a fresh output path')
    tables=output.parent/'tables'; tables.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='policy-check-',dir=output.parent) as folder:
        policies=[policy(w,Path(folder),openssl) for w in windows]
    if len({p['anchor'] for p in policies})!=1: raise ValueError('Different owner anchors')
    cursor=MIB; rows=[]
    for w,p in zip(windows,policies):
        if len(w.name.encode('ascii'))>31 or w.size<=0 or w.size%4096: raise ValueError('Invalid window')
        rows.append(dict(name=w.name,offset=cursor,size=w.size,sha256=p['image_hash'].hex(),block_bytes=512,flags=1))
        cursor+=(w.size+MIB-1)//MIB*MIB
    for w,p in zip(windows,policies):
        name=w.name+'.vroot'
        if len(name)>31: raise ValueError('Invalid object name')
        rows.append(dict(name=name,offset=cursor,size=p['table_size'],sha256=p['table_hash'].hex(),block_bytes=4096,flags=3))
        cursor+=(p['table_size']+MIB-1)//MIB*MIB
    if len(rows)>8 or cursor+96*GIB+GIB+4*MIB>capacity: raise ValueError('Root, Data and reserve do not fit')
    header=bytearray(4096); struct.pack_into('<8sIIQ',header,0,b'SHNGROOT',2,len(rows),cursor)
    for i,r in enumerate(rows):
        struct.pack_into('<32sQQII32s40s',header,24+128*i,r['name'].encode('ascii'),r['offset'],r['size'],r['block_bytes'],r['flags'],bytes.fromhex(r['sha256']),bytes(40))
    header[4064:]=hashlib.sha256(header[:4064]).digest()
    raw_hash=hashlib.sha256(); position=0; verified=[]
    with zstd.open(temporary,'wb',options={zstd.CompressionParameter.compression_level:3,zstd.CompressionParameter.checksum_flag:1}) as compressed:
        def write(data):
            nonlocal position
            if compressed.write(data)!=len(data): raise ValueError('Short write')
            raw_hash.update(data); position+=len(data)
        def pad(target):
            if target<position: raise ValueError('Overlapping rows')
            while position<target: write(bytes(min(MIB,target-position)))
        write(header); pad(MIB)
        for w,p,row in zip(windows,policies,rows):
            pad(row['offset']); image_hash=hashlib.sha256(); table_hash=hashlib.sha256()
            actual=0; count=0; carry=b''; table_file=tables/(w.name+'.vroot')
            with table_file.open('wb') as table,contextlib.closing(w.blocks()) as stream:
                for data in stream:
                    if not data: continue
                    actual+=len(data)
                    if actual>w.size: raise ValueError('Oversize window: '+w.name)
                    image_hash.update(data); write(data); block_data=carry+data
                    full=len(block_data)//4096*4096
                    for offset in range(0,full,4096):
                        digest=hashlib.sha256(block_data[offset:offset+4096]).digest()
                        table.write(digest); table_hash.update(digest); count+=1
                    carry=block_data[full:]
                if carry:
                    digest=hashlib.sha256(carry).digest(); table.write(digest); table_hash.update(digest); count+=1
            if (actual!=w.size or image_hash.digest()!=p['image_hash'] or table_hash.digest()!=p['table_hash']
                    or count*32!=p['table_size'] or table_file.stat().st_size!=p['table_size']):
                raise ValueError('Image or authenticated block table mismatch: '+w.name)
            verified.append(dict(window=w.name,image_sha256=image_hash.hexdigest(),table_sha256=table_hash.hexdigest(),signature='PASS: OpenSSL RSA3072',blocks=count))
            print('Verified '+w.name+': signature, image and ordered block hashes match.',flush=True)
        for w,row in zip(windows,rows[len(windows):]):
            pad(row['offset'])
            with (tables/(w.name+'.vroot')).open('rb') as table:
                for data in iter(lambda:table.read(8*MIB),b''): write(data)
        pad(cursor)
    temporary.replace(output)
    with output.open('rb') as handle: compressed_hash=hashlib.file_digest(handle,'sha256').hexdigest()
    clean=lambda r:{k:v for k,v in r.items() if k not in ('block_bytes','flags')}
    report=dict(image_file='userdata-root.img',compressed_image_file=output.name,image_bytes=cursor,image_sha256=raw_hash.hexdigest(),
                compressed_sha256=compressed_hash,manifest_sha256=hashlib.sha256(header).hexdigest(),userdata_bytes=capacity,
                windows=[clean(r) for r in rows[:len(windows)]],objects=[clean(r) for r in rows[len(windows):]],
                flash_command='fastboot flash unixnu userdata-root.img',hardware_tested=False)
    (output.parent/'userdata-root.json').write_text(json.dumps(report,indent=2),encoding='utf-8')
    (output.parent/'root-verification.json').write_text(json.dumps(verified,indent=2),encoding='utf-8')
    print('Root ready: '+str(cursor)+' raw bytes, SHA-256 '+report['image_sha256'],flush=True)
    return report

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--core',type=Path,default=Path('.')); parser.add_argument('--device',type=Path,default=Path('../device'))
    parser.add_argument('--openssl',default='openssl'); args=parser.parse_args()
    sys.path.insert(0,str(args.core.resolve()/'scripts'))
    from unixnu import cli,userdata
    from unixnu.config import Context
    from unixnu.ipsw import Ipsw
    opts=cli.parser().parse_args(['build','userdata','-D',str(args.device.resolve()),'--os','macos-27']); ctx=Context(opts)
    spec=ctx.board['userdata']; capacity=(spec['last_lba']-spec['first_lba']+1)*spec.get('lba_bytes',4096)
    if capacity!=CAPACITY or ctx.config_name!='sheng_macos': raise ValueError('Unexpected capacity or OS')
    source=Ipsw(ctx); policies=args.device.resolve()/'scripts/policies/macos-27.3-26C5035r'; windows=[]
    anchor=(policies/'OS/trusted-key.bin').read_bytes()
    with (ctx.work/'kernel/kernel.macho').open('rb') as kernel,mmap.mmap(kernel.fileno(),0,access=mmap.ACCESS_READ) as view:
        if view.find(anchor)<0: raise ValueError('Kernel does not contain the expected root owner anchor')
    for r in spec['windows']:
        dmg=source.disk_image(r['component']); size=userdata.image_size(dmg)
        windows.append(Window(r['name'],size,policies,lambda d=dmg,s=size:userdata.disk_blocks(d,s)))
    if {w.name for w in windows}!={'OS','SystemOS','App'}: raise ValueError('Missing macOS root windows')
    assemble(windows,ctx.work/'userdata/userdata-root.img.zst',capacity,args.openssl)

if __name__=='__main__': main()
