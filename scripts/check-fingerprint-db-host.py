#!/usr/bin/env python3
"""Compile the production shared DB transport under ASan/UBSan."""
from pathlib import Path
import subprocess
import tempfile
root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='fp-db-host-') as temp:
    exe = Path(temp) / 'test'
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(root/'package'),
                    str(root/'package/tests/fingerprint_db_host.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
