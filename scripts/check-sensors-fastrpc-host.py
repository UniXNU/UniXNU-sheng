#!/usr/bin/env python3
"""Host ASan/UBSan tests for QcomTftpQrtr, QcomFastrpcProto, QcomFastrpcListener, and ShengSensorsVfs."""
from pathlib import Path
import subprocess
import tempfile

PKG = Path(__file__).resolve().parents[1] / 'package'
SOURCES = ['tests/sensors_fastrpc_host.c', 'QcomQrtr.c']

with tempfile.TemporaryDirectory(prefix='sensors-fastrpc-host-') as tmp:
    binary = Path(tmp) / 'sensors_fastrpc_host'
    cmd = ['cc', '-std=c11', '-O2', '-g', '-Wall', '-Wextra', '-Werror',
           '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
           f'-I{PKG}', *[str(PKG / s) for s in SOURCES], '-o', str(binary)]
    subprocess.run(cmd, check=True)
    subprocess.run([str(binary)], check=True)
