# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the sheng 26C5035r optional GOP interfaces in the device build directory."""
import hashlib
from pathlib import Path
import subprocess
import tempfile

# Public GopFramebuffer 9c23b508. Re-review both sides when changing the pin.
INPUTS = {
    'NativeDpuBackend.h': 'c21c6e8642d2a8e20922363d818cc26f1e69acc84a5462383347d44b1d0abee8',
    'NativeLegacyDisplay.cpp': 'cc5c7439f72b527bc2c69c2be11471dfb9f0b8881352b3b4885e135a39c6d008',
}
OUTPUTS = {
    'NativeDpuBackend.h': 'b3aca771a29d7b314e35252cd18886cea7599eb58f38a3ed22f2ffc8520da221',
    'NativeLegacyDisplay.cpp': 'c760e78499a24665b629ce00a98796e4addcd68e3a2253e832eb165bfdc4d6dd',
}
INCLUDES = ('ShengDpu9Motion.h', 'ShengDpu9Layers.inc', 'ShengDpu9Video.inc', 'ShengDpu9Planes.inc',
            'ShengDpu9VideoWhy.h', 'ShengDpu9VideoCrop.h')


def stage_frontend(gop: Path, display: Path, dest: Path) -> None:
    """Use private copies so parallel builds and the shared driver remain independent."""
    source, board = gop.resolve(strict=True), display.resolve(strict=True)
    target = dest.resolve()
    if dest.is_symlink() or target.is_relative_to(source) or target.is_relative_to(board):
        raise ValueError('Expected a build directory separate from the display sources')
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target, prefix='prepare-') as scratch:
        work = Path(scratch)
        for name, expected in INPUTS.items():
            data = (source / name).read_bytes()
            if hashlib.sha256(data).hexdigest() != expected:
                raise ValueError(f'{name} differs from GopFramebuffer 9c23b508. Check the sheng feed pin.')
            (work / name).write_bytes(data)
        subprocess.run(['patch', '-f', '-s', '-F', '0', '-p1', '-i', board / 'GopFramebuffer.patch'],
                       cwd=work, check=True, timeout=30)
        for name, expected in OUTPUTS.items():
            if hashlib.sha256((work / name).read_bytes()).hexdigest() != expected:
                raise ValueError(f'Unexpected sheng display patch result for {name}')
        for name in INCLUDES:
            (work / name).write_bytes((board / name).read_bytes())
        for name in (*OUTPUTS, *INCLUDES):
            (work / name).replace(target / name)
