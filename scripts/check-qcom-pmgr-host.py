#!/usr/bin/env python3
"""Host ASan/UBSan test runner for 3-layer QcomPMGR (core + SM8550 SoC + sheng board)."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PKG = ROOT / 'package'


def main() -> None:
    common = ['-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{PKG}']
    with tempfile.TemporaryDirectory(prefix='qcom_pmgr_host_') as td:
        # 1. Compile QcomPmgrCore.c strictly standalone to enforce zero SoC/board coupling.
        core_alone = os.path.join(td, 'QcomPmgrCore_alone.o')
        subprocess.run(['cc', '-std=c11', '-c', *common, str(PKG / 'QcomPmgrCore.c'), '-o', core_alone], check=True)
        print('standalone core: OK')

        # 2. Pure C11 build + run
        exe_c = os.path.join(td, 'qcom_pmgr_host_c')
        subprocess.run([
            'cc', '-std=c11', *common,
            str(PKG / 'QcomRpmh.c'),
            str(PKG / 'QcomPmgrCore.c'),
            str(PKG / 'Sm8550Pmgr.c'),
            str(PKG / 'ShengPmgr.c'),
            str(PKG / 'tests' / 'qcom_pmgr_host.c'),
            '-o', exe_c,
        ], check=True)
        print('cc:', subprocess.run([exe_c], check=True, capture_output=True, text=True).stdout.strip())

        # 3. C++17 caller linking against C11 objects
        obj_rpmh = os.path.join(td, 'QcomRpmh.o')
        obj_core = os.path.join(td, 'QcomPmgrCore.o')
        obj_soc = os.path.join(td, 'Sm8550Pmgr.o')
        obj_board = os.path.join(td, 'ShengPmgr.o')
        exe_cxx = os.path.join(td, 'qcom_pmgr_host_cxx')
        subprocess.run(['cc', '-std=c11', '-c', *common, str(PKG / 'QcomRpmh.c'), '-o', obj_rpmh], check=True)
        subprocess.run(['cc', '-std=c11', '-c', *common, str(PKG / 'QcomPmgrCore.c'), '-o', obj_core], check=True)
        subprocess.run(['cc', '-std=c11', '-c', *common, str(PKG / 'Sm8550Pmgr.c'), '-o', obj_soc], check=True)
        subprocess.run(['cc', '-std=c11', '-c', *common, str(PKG / 'ShengPmgr.c'), '-o', obj_board], check=True)
        subprocess.run([
            'c++', '-std=c++17', *common,
            '-x', 'c++', str(PKG / 'tests' / 'qcom_pmgr_host.c'),
            '-x', 'none', obj_rpmh, obj_core, obj_soc, obj_board,
            '-o', exe_cxx,
        ], check=True)
        print('c++:', subprocess.run([exe_cxx], check=True, capture_output=True, text=True).stdout.strip())

    print('PASS: QcomPMGR host tests')


if __name__ == '__main__':
    main()
