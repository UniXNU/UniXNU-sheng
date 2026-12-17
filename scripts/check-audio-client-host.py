#!/usr/bin/env python3
"""Exercise production audio client ownership and close/request adapters without IOKit."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'package/ShengAudioService.cpp').read_text()


def method(signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end].replace(' override', '')


with tempfile.TemporaryDirectory(prefix='sheng-audio-clients-') as tmp:
    out = Path(tmp)
    (out / 'audio-owner-production.inc').write_text('\n'.join(method(s) for s in (
        'IOReturn request(ShengAudioClient &client, uint32_t selector)',
        'void close(ShengAudioClient &client)')))
    (out / 'audio-client-production.inc').write_text('\n'.join(method(s) for s in (
        'IOReturn clientClose() override',
        'IOReturn externalMethod(uint32_t selector,')))
    exe = out / 'audio-client-host'
    subprocess.run(['xcrun', 'clang++', '-std=c++17', '-O1', '-g', '-Wall', '-Wextra',
                    '-Werror', '-Wno-unused-parameter', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'package'), '-I', str(out),
                    str(ROOT / 'package/tests/audio_client_host.cpp'), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True,
                            env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0',
                                 'UBSAN_OPTIONS': 'halt_on_error=1'})
print(result.stdout, end='')
print(result.stderr, end='')
raise SystemExit(result.returncode)
