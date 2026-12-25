#!/usr/bin/env python3
"""Prepare this installation branch for unixnu-only storage and a 64 GiB seed."""
from pathlib import Path
import re
import subprocess
import tomllib

device = Path(__file__).resolve().parents[2]
storage = device / 'drivers/ShengUfs'
pin = 'd9cdb02ce0f9a601224612cbbc791dc71c101801'
actual = subprocess.check_output(['git', '-C', str(storage), 'rev-parse', 'HEAD'], text=True).strip()
if actual != pin:
    raise SystemExit(f'Unexpected ShengUfs revision: {actual}; expected {pin}')
patch = Path(__file__).with_name('sheng-ufs-unixnu.patch')
subprocess.run(['git', '-C', str(storage), 'apply', '--check', str(patch)], check=True)
subprocess.run(['git', '-C', str(storage), 'apply', str(patch)], check=True)
board = device / 'board.toml'
text = board.read_text()
start = text.index('[payload.runtime]\n')
end = text.index('\n[', start + 1)
runtime, count = re.subn(r'^data_gib = 215$', 'data_gib = 64', text[start:end], flags=re.M)
if count != 1:
    raise SystemExit('Expected exactly one iPadOS Data size of 215 GiB')
text = text[:start] + runtime + text[end:]
assert tomllib.loads(text)['payload']['runtime']['data_gib'] == 64
board.write_text(text)
assert 'static const char wanted[] = "unixnu";' in (storage / 'RootLayout.h').read_text()
print('Prepared unixnu-only root selection and 64 GiB iPadOS Data. No device writes.')
