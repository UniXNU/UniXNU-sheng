#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the actual runtime Focus Pen block, addon merge and trust enumeration in isolation."""
import argparse
import ast
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--core', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    args = parser.parse_args()
    core, out = args.core.resolve(), args.out.resolve()
    if out.exists() and any(out.iterdir()):
        parser.error('use an empty output directory')
    out.mkdir(parents=True, exist_ok=True)
    work = out / 'work'
    work.mkdir()
    sys.path.insert(0, str(core / 'scripts'))
    runtime = module('pen_test_runtime', core / 'scripts/build-boot-runtime.py')
    addon_tool = module('pen_test_addon', core / 'scripts/addon-add-dir.py')
    base = out / 'base.bin'
    sentinel = b'preserve unrelated addon entry\n'
    addon_tool.write(base, [('test/unrelated.txt', 0o644, sentinel),
                           ('bin/unixnu-focus-pen', 0o755, b'old bridge'),
                           ('Library/LaunchDaemons/org.unixnu.focus-pen.plist', 0o644,
                            plistlib.dumps(dict(Label='org.unixnu.focus-pen', RunAtLoad=True)))])
    source = (core / 'scripts/build-boot-runtime.py').read_text()
    nodes = [n for n in ast.walk(ast.parse(source)) if isinstance(n, ast.If) and isinstance(n.test, ast.Call)
             and isinstance(n.test.func, ast.Attribute) and isinstance(n.test.func.value, ast.Name)
             and n.test.func.value.id == 'request' and n.test.func.attr == 'get'
             and len(n.test.args) == 1 and isinstance(n.test.args[0], ast.Constant)
             and n.test.args[0].value == 'focus_pen']
    assert len(nodes) == 1
    env = dict(request=dict(focus_pen=True, target='macos27', device=str(ROOT)), addon=base, work=work,
               out=out, Path=Path, sys=sys, run=runtime.run, script=runtime.script)
    exec(compile(ast.Module(body=[nodes[0]], type_ignores=[]), str(core / 'scripts/build-boot-runtime.py'), 'exec'), env)
    addon = env['addon']
    entries = addon_tool.read(addon)
    files = {name: (mode, body) for name, mode, body in entries}
    assert len(files) == len(entries) and files['test/unrelated.txt'][1] == sentinel
    assert files['bin/unixnu-focus-pen'][1][:4] == b'\xcf\xfa\xed\xfe'
    prefix = 'Applications/Xiaomi Pen.app/Contents/'
    assert files[prefix + 'MacOS/xiaomi-pen-status'][0] == 0o755
    info = plistlib.loads(files[prefix + 'Info.plist'][1])
    assert info['LSUIElement'] is True and info['NSBluetoothAlwaysUsageDescription']
    daemon = plistlib.loads(files['Library/LaunchDaemons/org.unixnu.focus-pen.plist'][1])
    agent = plistlib.loads(files['Library/LaunchAgents/org.unixnu.xiaomi-pen-status.plist'][1])
    assert daemon['Label'] == 'org.unixnu.focus-pen' and daemon['ProgramArguments'] == ['/private/var/ngpu/bin/unixnu-focus-pen']
    assert agent['LimitLoadToSessionType'] == 'Aqua'
    # The selected macOS profile installs Applications/ at /Applications.
    # Resolve the job's executable through that mapping, not the iPadOS ngpu default.
    assert agent['ProgramArguments'] == ['/Applications/Xiaomi Pen.app/Contents/MacOS/xiaomi-pen-status', '--menu']
    assert agent['ProgramArguments'][0].lstrip('/') in files
    assert 'UserName' not in agent
    for name in ('GPL-2.0.txt', 'Apache-2.0.txt'):
        assert len(files[prefix + 'Resources/licenses/' + name][1]) > 1000
    for name in ('scripts/build-focus-pen.py', 'scripts/pen/xiaomi-pen-status.m', 'scripts/pen/PenConnectionPolicy.h'):
        assert prefix + 'Resources/Source/' + name in files
    extracted = out / 'extracted'
    hashes = runtime.addon_hashes(addon, extracted)
    extension = prefix + 'PlugIns/XiaomiPenLiveActivity.appex/Contents/MacOS/XiaomiPenLiveActivity'
    assert len(hashes) == 3 + int(extension in files)
    if extension in files:
        assert files[extension][0] == 0o755
        subprocess.run(['codesign', '--verify', '--strict',
                        str(extracted / 'Applications/Xiaomi Pen.app/Contents/PlugIns/XiaomiPenLiveActivity.appex')], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(extracted / 'Applications/Xiaomi Pen.app')], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(extracted / 'Applications/Touch Keyboard.app')], check=True)
    again = out / 'again.bin'
    args_merge = [sys.executable, str(core / 'scripts/addon-add-dir.py'), str(addon), str(again)]
    for name in ('bin', 'Applications', 'Library/LaunchDaemons', 'Library/LaunchAgents'):
        args_merge += [name, str(work / 'focus-pen' / name)]
    subprocess.run(args_merge, check=True)
    assert addon_tool.read(again) == entries
    manifest = json.loads((out / 'focus-pen-service.json').read_text())
    assert manifest['target'] == 'arm64e-apple-macos27.0'
    for name, digest in manifest['source_sha256'].items():
        assert hashlib.sha256((ROOT / name).read_bytes()).hexdigest() == digest
    report = dict(result='PASS', target=manifest['target'], addon_entries=len(files),
                  addon_sha256=hashlib.sha256(addon.read_bytes()).hexdigest(), executable_cdhashes=hashes,
                  checks=['actual runtime block', 'compiled signed app/daemon', 'job identity/session',
                          'source/licenses', 'unrelated entry preserved', 'idempotent merge', 'trust hash inclusion'],
                  core_builder_sha256=hashlib.sha256((core / 'scripts/build-boot-runtime.py').read_bytes()).hexdigest(),
                  installed=False, bluetooth_started=False)
    (out / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
