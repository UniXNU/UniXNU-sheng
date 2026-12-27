"""Patch the reviewed first-release root selector on the build host only."""
import hashlib,json,subprocess
from pathlib import Path
root=Path(__file__).resolve().parents[1]
driver=root/'drivers/ShengUfs'
expected='d9cdb02ce0f9a601224612cbbc791dc71c101801'
actual=subprocess.check_output(['git','-C',str(driver),'rev-parse','HEAD'],text=True).strip()
if actual!=expected: raise SystemExit('STOP: ShengUfs is not the reviewed v1.0.0 source pin')
path=driver/'RootLayout.h'; before=path.read_bytes()
old=b'static const char wanted[] = "userdata";'; new=b'static const char wanted[] = "unixnu";'
if before.count(old)==1: after=before.replace(old,new,1)
elif before.count(new)==1 and old not in before: after=before
else: raise SystemExit('STOP: unexpected root partition selector')
path.write_bytes(after)
record=dict(status='build candidate; no device writes',original_driver_commit=expected,root_partition='unixnu',
            RootLayout_sha256=hashlib.sha256(after).hexdigest(),partition_name='unixnu',partition_number=30,
            device='/dev/block/sda30',first_lba=33598208,last_lba=64006911,sectors=30408704,
            sector_bytes=4096,capacity_bytes=124554051584,capacity_gib=116,data_gib=96,
            boot_partition_bytes=201326592)
(root/'sheng-dualboot-build.json').write_text(json.dumps(record,indent=2),encoding='utf-8')
print(json.dumps(record,indent=2))
