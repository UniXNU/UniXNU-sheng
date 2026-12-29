#!/usr/bin/env python3
"""Host ASan/UBSan test for package/ShengDpu9Backend.cpp."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ORG = ROOT.parent


def find_include(candidates, marker):
    for cand in candidates:
        if (cand / marker).is_file():
            return cand
    raise SystemExit(f'Missing required header {marker} in {candidates}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gop', type=Path)
    parser.add_argument('--kit', type=Path)
    args = parser.parse_args()
    gop = args.gop or find_include([
        ROOT / 'drivers/GopFramebuffer',
        ORG / 'GopFramebuffer',
        ORG / 'UniXNU/drivers/GopFramebuffer',
    ], 'NativeDpuBackend.h')
    sm8550 = args.kit or find_include([
        ROOT / 'kits/Sm8550Platform',
        ORG / 'UniXNU-sm8550-common/kits/Sm8550Platform',
        ORG / 'UniXNU/kits/Sm8550Platform',
    ], 'dpu/Sm8550Dpu9Catalog.h')

    with tempfile.TemporaryDirectory(prefix='sheng-dpu9-') as td:
        exe = Path(td) / 'sheng_dpu9_backend_host'
        cases = [
            ("sheng_dpu9_backend_host", []),
            ("sheng_dpu9_video_host", ["-DSHENG_DPU_PHYSICAL_DISPLAY=1"]),
        ]
        if 'NATIVE_DPU_HAS_DEDICATED_CURSOR' in (gop / 'NativeDpuBackend.h').read_text():
            cases.append(("sheng_dpu9_drag_host", ["-DSHENG_DPU_PHYSICAL_DISPLAY=1"]))
        for name, options in cases:
            subprocess.run([
                "clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-O1", "-g", "-fsanitize=address,undefined", *options,
                "-I", str(gop), "-I", str(sm8550),
                str(ROOT / f"package/tests/{name}.cpp"), "-o", str(exe),
            ], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    sys.exit(main())
