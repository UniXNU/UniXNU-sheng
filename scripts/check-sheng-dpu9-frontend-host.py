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
    try:
        stage_frontend(source, DISPLAY, source)
    except ValueError:
        pass
    else:
        raise AssertionError('Allowed writing into the shared driver')
    assert all((target / key).read_bytes() == staged[key] for key in OUTPUTS)
    assert all((gop / key).read_bytes() == data for key, data in original.items())
    print('PASS isolated sheng staging and changed input refusal', flush=True)


def run_layers(gop, target):
    tests = target / 'Test'
    tests.mkdir()
    shutil.copyfile(gop / 'Test/test_dpu_backend.cpp', tests / 'test_dpu_backend.cpp')
    for source in [TESTS / 'sheng_dpu9_layers_host.cpp', TESTS / 'sheng_dpu9_video_why_host.cpp',
                   TESTS / 'sheng_dpu9_video_crop_host.cpp', tests / 'test_dpu_backend.cpp']:
        exe = target / source.stem
        subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-Wno-pointer-bool-conversion', '-Wno-tautological-pointer-compare',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-O1', '-g',
                        '-I', target, source, '-o', exe], check=True)
        subprocess.run([exe], check=True)


def run_swaps(gop, target):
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
#include "ShengDpu9VideoWhy.h"
#include "ShengDpu9VideoCrop.h"
enum { kIOMemoryRemote = 1, kIOMemoryIncoherentIOStore = 2 };
static uint64_t splitSample;
extern "C" uint64_t native_dpu_wake_counters(const NativeDpuBackendOps *) { return splitSample; }
static volatile uint64_t native_legacy_video_store[8];
static volatile uint32_t native_legacy_plane_stats[28];
// Attributes a test can give every video surface. The driver reads them with a change counter.
struct OSString : OSObject {
    const char *text;
    explicit OSString(const char *t) : OSObject("OSString"), text(t) {}
    bool isEqualTo(const char *other) const { return !strcmp(text, other); }
    const char *getCStringNoCopy() const { return text; }
};
#ifndef OSDynamicCast
#define OSDynamicCast(type, object) ((object)->metaCast(#type) ? static_cast<type *>(object) : nullptr)
#endif
static OSString *videoMatrix, *videoTransfer;
static uint32_t videoSeeds[2];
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
    return s->planes == 2 && s->alloc <= s->mem->getLength() && !videoTransfer && videoSeeds[0] == videoSeeds[1] &&
        native_dpu::validateVideo(format, geom, p, s->alloc, videoMatrix ? 0 : 709, out);
}
static inline bool nativeYuvPlaneBindingsPresent() { return true; }
static uint64_t videoPlane(OSObject *obj, uint32_t i, unsigned field) {
    auto *s = static_cast<FakeSurface *>(obj);
    const uint64_t plane = s->stride * s->h, elem = s->stride / s->w;
    const uint64_t v[2][6] = {{0, s->stride, s->w, s->h, elem, plane}, {plane, s->stride, s->w/2, s->h/2, elem*2, plane/2}};
    return v[i][field];
}
static uint64_t native_legacy_surface_plane_offset(OSObject *o, uint32_t i) { return videoPlane(o, i, 0); }
static uint64_t native_legacy_surface_plane_stride(OSObject *o, uint32_t i) { return videoPlane(o, i, 1); }
static uint64_t native_legacy_surface_plane_width(OSObject *o, uint32_t i) { return videoPlane(o, i, 2); }
static uint64_t native_legacy_surface_plane_height(OSObject *o, uint32_t i) { return videoPlane(o, i, 3); }
static uint64_t native_legacy_surface_plane_element(OSObject *o, uint32_t i) { return videoPlane(o, i, 4); }
static uint64_t native_legacy_surface_plane_size(OSObject *o, uint32_t i) { return videoPlane(o, i, 5); }
static OSObject *native_legacy_surface_copy_value(OSObject *, const char *key, uint32_t *seed) {
    const bool transfer = !strcmp(key, "TransferFunction");
    *seed = videoSeeds[transfer];
    OSString *value = transfer ? videoTransfer : videoMatrix;
    if (value) value->retain();
    return value;
}''')
    source = once(source, '    /* Cleanup allocated mock slots cleanly for LeakSanitizer. */',
                  '    #include "sheng_dpu9_frontend_host.inc"\n    /* Cleanup allocated mock slots cleanly for LeakSanitizer. */')
    shutil.copyfile(TESTS / 'sheng_dpu9_frontend_host.inc', target / 'sheng_dpu9_frontend_host.inc')
    script = target / 'swaps.py'
    script.write_text(source)
    subprocess.run([sys.executable, script, target / 'NativeLegacyDisplay.cpp'], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gop', type=Path, default=ROOT.parent / 'UniXNU/drivers/GopFramebuffer')
    parser.add_argument('--kit', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='sheng-dpu9-host-') as tmp:
        target = Path(tmp) / 'frontend'
        check_staging(args.gop, target)
        run_layers(args.gop, target)
        run_swaps(args.gop, target)
        backend = [sys.executable, HERE / 'check-dpu9-backend-host.py', '--gop', target]
        if args.kit:
            backend.extend(['--kit', args.kit])
        subprocess.run(backend, check=True)


if __name__ == '__main__':
    main()
