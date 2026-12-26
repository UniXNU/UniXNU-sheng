#!/usr/bin/env python3
"""Host tests of the dyld pager's data request with 4 KiB pages (package/tests/dyld_pager_host.c).

--source is vm_dyld_pager.c of a prepared kernel tree: TREE/.cache/xnu-work/osfmk/vm/vm_dyld_pager.c. The page size of that
build does not matter, the test sets its own.
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('--source', type=Path, required=True)
source = parser.parse_args().source.read_text()

functions = []
for name in ('dyld_pager_peek', 'dyld_pager_data_request'):
    found = re.findall(rf'^(?:static )?kern_return_t\n{name}\(\n.*?^}}\n', source, re.M | re.S)
    if len(found) != 1:
        raise SystemExit(f'FAIL: {len(found)} definitions of {name} in the source')
    functions += found

failed = []
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'dyld-pager-host'
    (Path(tmp) / 'dyld_pager.inc').write_text('\n'.join(functions))
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-I', tmp, str(PACKAGE / 'tests/dyld_pager_host.c'), '-o', str(exe)], check=True)
    cases = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.splitlines()
    for i, case in enumerate(cases):  # one process per case: a crash fails its own case only
        result = subprocess.run([str(exe), str(i)], capture_output=True, text=True)
        if result.returncode != 0:
            failed.append(case)
            print(f'FAIL: {case}: ' + next((l for l in result.stderr.splitlines() if l.strip('= ')), 'no output'))
if failed:
    raise SystemExit(f'FAIL: dyld pager host tests, {len(failed)} of {len(cases)} cases')
print(f'PASS: dyld pager host tests, {len(cases)} cases')
