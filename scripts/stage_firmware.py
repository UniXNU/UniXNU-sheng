# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage one device firmware file for the Data addon, under the path a kernel probe reads it from. The file is an entry of
proprietary-files.txt, extracted beforehand by scripts/extract-files.py into .cache/firmware/ (it never enters a repository); stage
only checks it against its SHA-256 and copies it. The probe names its path in one line of the form
const char NAME[] = "/private/var/ngpu/<prefix>/<file>"; and the Data addon is mounted at /private/var/ngpu. OUTPUT gets <prefix>/
and report.json. The callers are the stage-*-firmware.py scripts of board.toml's firmware_tools."""
import hashlib
import json
import os
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def stage(section, probe, constant, output, source=None, label='firmware'):
    """Stages the single entry of proprietary-files.txt's section whose file name is the one constant names in probe (a path
    relative to the repository) into output, from source (default .cache/firmware), and prints 'Staged <label>: <file>'."""
    source = Path(source) if source else ROOT / '.cache/firmware'
    found = re.search(r'^const char ' + re.escape(constant) + r'\[\] = "/private/var/ngpu/([^"]+)";$', (ROOT / probe).read_text(), re.M)
    if not found:
        raise SystemExit(f'{probe} has no line const char {constant}[] = "/private/var/ngpu/...";')
    prefix, name = found.group(1).rsplit('/', 1)
    heading, entries = '', {}
    for line in (ROOT / 'proprietary-files.txt').read_text().splitlines():
        text = line.strip()
        if text.startswith('#'):
            heading = text.lstrip('# ').strip() or heading
        elif text and not text.startswith('@') and heading == section:
            key, _, digest = text.partition('|')
            entries[key.lstrip('-')] = digest
    matches = [key for key in entries if key.rsplit('/', 1)[-1] == name]
    if len(matches) != 1:
        raise SystemExit(f'proprietary-files.txt has no single {section} entry for {name}')
    key = matches[0]
    extracted = source / key
    out = Path(output).resolve()
    (out / 'report.json').unlink(missing_ok=True)
    destination = out / prefix
    destination.mkdir(parents=True, exist_ok=True)
    if not extracted.is_file():
        if os.environ.get('UNIXNU_ALLOW_MISSING_FIRMWARE') == '1':
            (out / 'report.json').write_text(json.dumps(dict(
                staged=False, skipped_reason='proprietary firmware not provided',
                firmware_prefix=prefix, directory=prefix, file=key, bytes=0,
                sha256=entries[key], hardware_verified=False), indent=2) + '\n')
            print(f'Skipped optional {label} (missing {extracted}; UNIXNU_ALLOW_MISSING_FIRMWARE=1)')
            return
        raise SystemExit(f'{extracted} is missing: extract it first with scripts/extract-files.py [SOURCE] --section {section}')
    data = extracted.read_bytes()
    if hashlib.sha256(data).hexdigest() != entries[key]:
        raise SystemExit(f'{extracted}: SHA-256 differs from proprietary-files.txt')
    (destination / name).write_bytes(data)
    (out / 'report.json').write_text(json.dumps(dict(staged=True, firmware_prefix=prefix, directory=prefix,
        file=key, bytes=len(data), sha256=entries[key], hardware_verified=False), indent=2) + '\n')
    print(f'Staged {label}: ' + str(destination / name))
