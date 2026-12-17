#!/usr/bin/env python3
"""Host checks of the production AudioProbe receive and command functions. No device I/O."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
source = (PACKAGE / 'AudioProbe.cpp').read_text()


def function(signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        if source[end] == '{':
            depth += 1
        elif source[end] == '}':
            depth -= 1
        end += 1
    return source[start:end]


signatures = ('void dspReceive(', 'bool nextAnswer(', 'uint32_t nextToken(', 'bool send(', 'bool exchange(', 'bool command(', 'int queryModuleVersion(', 'bool dspReady(')
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    (out / 'audio-command-production.inc').write_text('\n\n'.join(function(s) for s in signatures) + '\n')
    objects = []
    common = ['-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-I', str(PACKAGE)]
    for name in ('ShengGpr', 'ShengAudioReach'):
        obj = out / (name + '.o')
        subprocess.run(['cc', '-std=c11', *common, '-c', str(PACKAGE / (name + '.c')), '-o', str(obj)], check=True)
        objects.append(str(obj))
    exe = out / 'audio-command-host'
    subprocess.run(['c++', '-std=c++17', *common, '-I', str(out), str(PACKAGE / 'tests/audio_command_host.cpp'), *objects,
                    '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True,
                            env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0', 'UBSAN_OPTIONS': 'halt_on_error=1'})
print(result.stdout.strip())
if result.stderr:
    print(result.stderr, end='')
raise SystemExit(0 if result.returncode == 0 and result.stdout.startswith('PASS') else 1)
