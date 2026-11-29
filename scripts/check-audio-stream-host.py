#!/usr/bin/env python3
"""Stream DMA ownership tests, with ASan/UBSan. No device I/O."""
import subprocess
import tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[1]
package = root / 'kits/sheng' if (root / 'kits/sheng').is_dir() else root / 'package'
with tempfile.TemporaryDirectory() as temp:
    exe = Path(temp) / 'stream'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', str(package / 'tests/audio_stream_host.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
