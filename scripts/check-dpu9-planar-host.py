#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise both sheng display fixtures without building a kernel."""
import json
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
PROPERTIES = '__ZN25IOMobileFramebufferLegacy13setPropertiesEP8OSObject'
CLEANUP = '__ZN25IOMobileFramebufferLegacy25clear_up_swap_queue_gatedEv'
BUILDER = (HERE / 'build-gop-legacy-display-27.py').read_text()


def section(start, end):
    begin = BUILDER.index(start)
    return BUILDER[begin:BUILDER.index(end, begin)]


def generate(build, out, overrides=None):
    path = HERE / f'legacy-display-{build}.json'
    abi = json.loads(path.read_text())
    abi['bindings'].update(overrides or {})
    # Run the production emitters without starting driver builds.
    support = out / 'support.cpp'
    env = dict(abi=abi, ABI_PATH=path, MACOS=build == '26C5035r', BUILD=build,
               struct=struct, support=support, ROOT=out)
    exec(section('BASE = abi.get', "(OUT / 'OriginalLegacyFramebufferABI.h')"), env)
    exec(section('support.write_text(', 'compile_cpp(support,'), env)
    env['OUT'] = out
    exec(section("frontend = OUT / 'sheng-gop'", 'if paired:'), env)
    exec(section('dpu9_extra = ', 'for stem, extra in '), env)
    stubs = support.read_text().partition('// Fixture omits planar IOSurface getters')[2]
    enabled = build == '26C5035r'
    assert env['HAS_PLANAR_IOSURFACE'] == enabled
    assert f'#define NATIVE_LEGACY_HAS_PLANAR_IOSURFACE {int(enabled)}\n' in env['header']
    assert ('-DSHENG_DPU_PHYSICAL_DISPLAY=1' in env['dpu9_extra']) == enabled
    assert (str(out / 'sheng-gop') in env['dpu9_extra']) == enabled
    assert ('#define NATIVE_LEGACY_CLEAR_SWAP_QUEUE 1' in env['header']) == enabled
    assert ('#define NATIVE_LEGACY_DIGITAL_MODE_BLOCK 1' in env['header']) == enabled
    assert ('#define NATIVE_LEGACY_CANCEL_SWAPS 1' in env['header']) != enabled
    assert bool(stubs) == (not enabled)
    return env, stubs


def regenerate(mac, ipad):
    gen = runpy.run_path(str(HERE / 'gen-board-abi.py'))
    abi, slots = mac['abi'], mac['slots']
    # Replay the reviewed oracle and family roles. The three v2 slots must be
    # rediscovered from the actual declarations, independent of those roles.
    oracle = {abi['methods'][label]: f'{len(method)}{method}E'
              for label, (method, _) in gen['LEGACY_MACOS'].items()}
    family = {label: abi['methods'][label] for label in gen['LEGACY_MACOS_FAMILY']}
    result = gen['legacy_declarations'](ipad['abi'], slots, [d for _, d in slots],
                                        mac['PURE_TARGET'], mac['BASE'], oracle, family)
    for field, actual in zip(('methods', 'prototypes', 'names'), result):
        assert actual == abi[field], (field, [k for k in actual.keys() | abi[field].keys()
                                              if actual.get(k) != abi[field].get(k)])
    assert slots[100] == (0xfffffe000ac2baec, 0x7c85)
    assert slots[471] == (0xfffffe000ac26dbc, 0xa117)
    originals = {PROPERTIES: slots[100][0], CLEANUP: slots[471][0]}
    kc = SimpleNamespace(symbol=lambda entry, name: originals[name])
    assert gen['legacy_original_bindings'](kc, 'family', slots) == {k: abi['bindings'][k] for k in originals}
    print(f"PASS: regenerated {len(result[0])} methods, {len(result[2])} names and both original bindings")


with tempfile.TemporaryDirectory(prefix='sheng-planar-') as tmp:
    out = Path(tmp)
    mac, _ = generate('26C5035r', out)
    ipad, stubs = generate('24A446', out)
    if shutil.which('xcrun'):
        regenerate(mac, ipad)
    for symbol in (PROPERTIES, CLEANUP):
        try:
            generate('26C5035r', out, {symbol: '0x0'})
        except SystemExit as error:
            assert 'Invalid original binding' in str(error)
        else:
            raise AssertionError(f'Accepted a missing original for {symbol}')
    names = mac['PLANAR_BINDINGS']
    assert len(names) == len({int(mac['abi']['bindings'][n], 16) for n in names}) == 7
    assert names.isdisjoint(ipad['abi']['bindings'])
    for symbol in sorted(names):
        assert symbol[1:] + '(' in stubs
        try:
            generate('26C5035r', out, {symbol: '0x0'})
        except SystemExit as error:
            assert 'Incomplete planar IOSurface bindings' in str(error)
        else:
            raise AssertionError(f'Builder accepted a null binding for {symbol}')

    fallback = '#include <cstdint>\nstruct OSObject {};\n' + stubs[stubs.index('extern "C"'):] + '''
int main() {
    return native_legacy_surface_plane_offset(nullptr, 0) != 0 ||
           native_legacy_surface_copy_value(nullptr, nullptr, nullptr) != nullptr;
}
'''
    exe = out / 'fallback'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-x', 'c++', '-', '-o', exe],
                   input=fallback, text=True, check=True)
    subprocess.run([exe], check=True)
    print('PASS macOS planar bindings, incomplete fixture rejection and iPadOS fallbacks')
