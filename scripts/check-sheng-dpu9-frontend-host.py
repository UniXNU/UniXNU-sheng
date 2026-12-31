#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the pinned GOP swap tests and the sheng video, cursor and wake cases."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from sheng_dpu9_frontend import INPUTS, OUTPUTS, stage_frontend

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DISPLAY = ROOT / 'package/display'
TESTS = ROOT / 'package/tests'


def once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f'Unexpected public test fixture near {old!r}')
    return text.replace(old, new)


def check_staging(gop, target):
    original = {name: (gop / name).read_bytes() for name in INPUTS}
    stage_frontend(gop, DISPLAY, target)
    staged = {name: (target / name).read_bytes() for name in OUTPUTS}
    source = target.parent / 'changed'
    source.mkdir()
    for name, data in original.items():
        (source / name).write_bytes(data)
    for name, data in original.items():
        (source / name).write_bytes(data + b'\n')
        try:
            stage_frontend(source, DISPLAY, target)
        except ValueError as exc:
            assert name in str(exc)
        else:
            raise AssertionError(f'Accepted a changed {name}')
        (source / name).write_bytes(data)
    # Keep patch syntax valid while changing the result. A bad output must
    # leave an earlier successful stage intact on either supported input.
    altered = target.parent / 'altered'
    altered.mkdir()
    text = (DISPLAY / 'GopFramebuffer.patch').read_text()
    (altered / 'GopFramebuffer.patch').write_text(once(text, '+#include "ShengDpu9Swap.h"',
                                                       '+#include "ShengDpu9Swap.h" // changed'))
    try:
        stage_frontend(gop, altered, target)
    except ValueError as exc:
        assert 'Unexpected sheng display patch result for NativeLegacyDisplay.cpp' in str(exc)
    else:
        raise AssertionError('Accepted a changed display patch result')
    try:
        stage_frontend(source, DISPLAY, source)
    except ValueError:
        pass
    else:
        raise AssertionError('Allowed writing into the shared driver')
    assert all((target / key).read_bytes() == staged[key] for key in OUTPUTS)
    assert all((gop / key).read_bytes() == data for key, data in original.items())
    print('PASS isolated sheng staging, changed input and output refusal', flush=True)


def run_layers(gop, target):
    tests = target / 'Test'
    tests.mkdir()
    shutil.copyfile(gop / 'Test/test_dpu_backend.cpp', tests / 'test_dpu_backend.cpp')
    for source in [TESTS / 'sheng_dpu9_layers_host.cpp', tests / 'test_dpu_backend.cpp']:
        exe = target / source.stem
        subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-Wno-pointer-bool-conversion', '-Wno-tautological-pointer-compare',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-O1', '-g',
                        '-I', target, source, '-o', exe], check=True)
        subprocess.run([exe], check=True)


def run_swaps(gop, target, queue_only=False):
    # Use the existing display, queue, latch and producer mocks. Extend only
    # the test doubles and add board cases after the public assertions.
    for header in gop.glob('*.h'):
        if header.name not in OUTPUTS:
            shutil.copyfile(header, target / header.name)
    source = (gop / 'Test/check-multilayer.py').read_text()
    # The stock source checks also cover methods kept in the board includes.
    source = once(source, 'text = source.read_text()', '''text = source.read_text()
for inc in repo.glob('ShengDpu9*.inc'):
    text = text.replace(f'#include "{inc.name}"', inc.read_text())''')
    source = once(source, 'struct IOMemoryDescriptor : OSObject {', '''
#include "ShengDpu9Motion.h"
#include "ShengDpu9Swap.h"
#include "ShengDpu9Sched.h"
#ifndef SHENG_DPU9_QUEUE_HOST_TEST
extern "C" ShengPresentResult sheng_dpu9_present_checked(
    const NativeDpuBackendOps *, const native_dpu::LayerDesc *,
    uint32_t, uint32_t, bool, uint64_t *, ShengClaimOwnerFn, void *) {
    return ShengPresentResult::Unsupported;
}
#endif
enum { kIOMemoryRemote = 1, kIOMemoryIncoherentIOStore = 2 };
static uint64_t splitSample;
extern "C" uint64_t native_dpu_wake_counters(const NativeDpuBackendOps *) { return splitSample; }
static volatile uint64_t native_legacy_video_store[8];
static volatile uint32_t native_legacy_plane_stats[28];
struct IOMemoryDescriptor : OSObject {
    unsigned flags = 0, calls = 0, failAt = 0;
    uint64_t stored = 0, first = 0, last = 0;
    void (*onStore)() = nullptr;
    unsigned getFlags() const { return flags; }
    IOReturn performOperation(unsigned op, uint64_t off, uint64_t n) {
        assert(prepared && op == kIOMemoryIncoherentIOStore && n && n <= 4096 - (off & 4095));
        assert(off + n <= len);
        if (!calls) first = off;
        if (++calls == failAt) return -1;
        stored += n;
        last = off + n;
        if (onStore) onStore();
        return kIOReturnSuccess;
    }''')
    source = once(source, 'static bool nativeReadSurfaceVideo(OSObject *, uint32_t, const native_dpu::Geometry &, native_dpu::VideoInfo &) { return false; }', '''
static bool nativeReadSurfaceVideo(OSObject *obj, uint32_t format, const native_dpu::Geometry &geom,
                                   native_dpu::VideoInfo &out) {
    auto *s = static_cast<FakeSurface *>(obj);
    const uint64_t row = s->stride, plane = row * s->h, elem = row / s->w;
    const native_dpu::VideoPlane p[2] = {{0,row,s->w,s->h,elem,plane},
                                       {plane,row,s->w/2,s->h/2,elem*2,plane/2}};
    return native_dpu::validateVideo(format, geom, p, s->alloc, 709, out);
}''')
    source = once(source, '    /* Cleanup allocated mock slots cleanly for LeakSanitizer. */',
                  '    #include "sheng_dpu9_frontend_host.inc"\n    /* Cleanup allocated mock slots cleanly for LeakSanitizer. */')
    shutil.copyfile(TESTS / 'sheng_dpu9_frontend_host.inc', target / 'sheng_dpu9_frontend_host.inc')
    if queue_only:
        source = source[:source.index('with tempfile.TemporaryDirectory(')]
    source += f"""
sys.path.insert(0, {str(TESTS)!r})
from sheng_dpu9_queue import run_queue
run_queue(repo, harness, methods_code, extract)
"""
    script = target / 'swaps.py'
    script.write_text(source)
    subprocess.run([sys.executable, script, target / 'NativeLegacyDisplay.cpp'], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gop', type=Path, default=ROOT.parent / 'UniXNU/drivers/GopFramebuffer')
    parser.add_argument('--kit', type=Path)
    parser.add_argument('--queue-only', action='store_true', help='Run only staging and macOS family queue tests')
    parser.add_argument('--frontend-only', action='store_true', help='Skip the separate hardware backend suite')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='sheng-dpu9-host-') as tmp:
        target = Path(tmp) / 'frontend'
        check_staging(args.gop, target)
        if args.queue_only:
            run_swaps(args.gop, target, True)
            return
        run_layers(args.gop, target)
        run_swaps(args.gop, target)
        for test in ('check-fence-wait.py', 'check-scaled-swap.py'):
            subprocess.run([sys.executable, args.gop / 'Test' / test, target / 'NativeLegacyDisplay.cpp'], check=True)
        shutil.copyfile(args.gop / 'NativeGOPPresenter.cpp', target / 'NativeGOPPresenter.cpp')
        pm = (args.gop / 'Test/check-pm-standby.py').read_text()
        pm = once(pm, '    struct MultiLayerState {', '    struct MultiLayerState {\n        bool needsWakeFrame = false;')
        (target / 'standby.py').write_text(pm)
        subprocess.run([sys.executable, target / 'standby.py', target / 'NativeLegacyDisplay.cpp'], check=True)
        if args.frontend_only:
            return
        backend = [sys.executable, HERE / 'check-dpu9-backend-host.py', '--gop', target]
        if args.kit:
            backend.extend(['--kit', args.kit])
        subprocess.run(backend, check=True)


if __name__ == '__main__':
    main()
