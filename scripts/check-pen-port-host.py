#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile/run the production pen codecs and policy; never start Bluetooth clients."""
import argparse
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out', required=True, type=Path)
    args = p.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    results = []
    common = ['xcrun', '--sdk', 'macosx', 'clang', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
              '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    for name in ('power', 'policy', 'pressure', 'pressure-cache', 'stroke', 'battery', 'motion', 'keymap', 'dock', 'native'):
        extension = '.m' if name == 'native' else ('.cpp' if name in ('pressure-cache', 'stroke', 'motion') else '.c')
        source = ROOT / 'scripts/pen/tests' / (name + extension)
        if name == 'pressure-cache':
            source = ROOT / 'package/tests/pen_pressure_cache.cpp'
        elif name == 'stroke':
            source = ROOT / 'package/tests/pen_stroke_host.cpp'
        exe = out / (name + '-host')
        extra = (['-fobjc-arc', '-framework', 'AppKit', '-framework', 'QuartzCore', '-framework', 'CoreBluetooth', '-framework', 'IOKit']
                 if name == 'native' else ['-std=c11','-framework','IOKit','-framework','CoreFoundation'] if name=='keymap' else ['-std=c++20' if name in ('pressure-cache', 'stroke', 'motion') else '-std=c11'])
        command = common + extra + [str(source), '-o', str(exe)]
        subprocess.run(command, check=True)
        run = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
        print(run.stdout, end='')
        results.append(dict(name=name, command=command, stdout=run.stdout, stderr=run.stderr, exit_code=run.returncode))
    # Exercise the actual production methods, not a hand-copied scheduling model.
    source = (ROOT / 'package/ShengBattery.cpp').read_text()
    methods = []
    for marker in ('    void pump() {', '    static void penTick(', '    static void requestAction('):
        start = source.index(marker)
        end = source.index('{', start) + 1
        depth = 1
        while depth:
            if source[end] == '{': depth += 1
            elif source[end] == '}': depth -= 1
            end += 1
        methods.append(source[start:end])
    wrapper = (ROOT / 'scripts/pen/tests/queue.cpp.in').read_text().replace('@METHODS@', '\n'.join(methods))
    cpp = out / 'queue.cpp'
    cpp.write_text(wrapper)
    objects = []
    for stem in ('ShengBattmgr', 'ShengChargeAuth'):
        obj = out / (stem + '.o')
        subprocess.run(common + ['-std=c11', '-c', str(ROOT / 'package' / (stem + '.c')), '-o', str(obj)], check=True)
        objects.append(str(obj))
    exe = out / 'queue-host'
    subprocess.run(common + ['-std=c++20', '-I', str(ROOT / 'package'), str(cpp), *objects, '-o', str(exe)], check=True)
    run = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
    print(run.stdout, end='')
    results.append(dict(name='production-queue', stdout=run.stdout, stderr=run.stderr, exit_code=run.returncode))
    run = subprocess.run(['python3', '-I', str(ROOT / 'scripts/check-focus-pen-host.py')],
                         check=True, capture_output=True, text=True)
    print(run.stdout, end='')
    results.append(dict(name='hid-contract', stdout=run.stdout, exit_code=run.returncode))
    run = subprocess.run(['python3', '-I', str(ROOT / 'drivers/ShengHidInput/test_pen_send.py')],
                         check=True, capture_output=True, text=True)
    print(run.stdout, end='')
    results.append(dict(name='pen-send', stdout=run.stdout, exit_code=run.returncode))
    (out / 'results.json').write_text(json.dumps(dict(results=results, bluetooth_started=False), indent=2) + '\n')


if __name__ == '__main__':
    main()
