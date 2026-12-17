#!/usr/bin/env python3
"""Check that every IOLog call in the board package passes its format as a string literal.

XNU keeps a kernel message in the unified log only when its format string lies in the __TEXT segment of the image that logs it
(libkern/os/log.c resolve_dso, _os_trace_addr_in_text_segment). A format anywhere else still reaches the kernel message buffer, but
`log show` on the device never has the line. A literal is placed in __TEXT,__cstring; a named array may be placed in another segment.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
CALL = re.compile(r'\bIOLog\s*\(\s*([^\s,)]+)')

failures = []
calls = 0
for path in sorted(PACKAGE.glob('*')):
    if path.suffix not in ('.c', '.cpp', '.h', '.m', '.mm'):
        continue
    for number, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
        code = line.split('//', 1)[0]
        for match in CALL.finditer(code):
            calls += 1
            if not match.group(1).startswith('"'):
                failures.append(f'{path.relative_to(ROOT)}:{number}: IOLog format {match.group(1)} is not a string literal')
for failure in failures:
    print(failure, file=sys.stderr)
if failures:
    raise SystemExit(f'FAIL log formats: {len(failures)} of {calls} IOLog calls would not reach the unified log')
if not calls:
    raise SystemExit('FAIL log formats: no IOLog call found')
print(f'PASS log formats: {calls} IOLog calls pass a literal format')
