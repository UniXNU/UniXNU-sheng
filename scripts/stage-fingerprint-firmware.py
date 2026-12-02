#!/usr/bin/env python3
"""Check and stage owner-supplied stock signed fingerprint/Keymaster TAs; no download."""
import argparse,hashlib,json
from pathlib import Path
root=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('output',type=Path)
p.add_argument('--source',type=Path,default=root/'.cache/firmware/qcom/sm8550/sheng')
a=p.parse_args();manifest=json.loads((root/'firmware/fingerprint/manifest.json').read_text())
verified={}
for name,expected in manifest['files'].items():
 source=a.source/name
 if not source.is_file():raise SystemExit(f'Missing {source}: provide the stock signed {name} from your sheng firmware dump; see scripts/fp/README.md')
 data=source.read_bytes()
 if len(data)!=expected['bytes'] or hashlib.sha256(data).hexdigest()!=expected['sha256']:raise SystemExit(f'Fingerprint TA identity mismatch: {name}')
 verified[name]=data
out=a.output/manifest['prefix'];out.mkdir(parents=True,exist_ok=True)
for name,data in verified.items():(out/name).write_bytes(data)
(a.output/'report.json').write_text(json.dumps(dict(directory=manifest['prefix'],firmware_prefix=manifest['prefix'],files=manifest['files']),indent=2)+'\n')
print('Staged verified stock fingerprint TAs (no templates or credentials)')
