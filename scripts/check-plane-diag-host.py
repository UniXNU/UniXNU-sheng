#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the production plane report with an optional counter array."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

source = (Path(__file__).resolve().parents[1] / 'package/BootDiagExport.c').read_text()
assert 'native_legacy_plane_stats[28] __attribute__((weak_import))' in source
macro = source[source.index('#define DD_PUT'):source.index('static int unixnu_disp_diag SYSCTL_HANDLER_ARGS')]
report = source[source.index('  if (&native_legacy_plane_stats) {'):source.index('  if (&sheng_plane_why_v1) {')]

program = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define BL_DC_STR
#define native_legacy_plane_stats (*counters)
""" + macro + r"""
static char text[8192];
static const char *render(volatile uint32_t (*counters)[28], size_t start) {
    enum { DispDiagCap = sizeof(text) };
    memset(text, 0, sizeof(text));
    size_t len = start;
""" + report + r"""
    assert(len < sizeof(text) && len == start + strlen(text + start));
    return text + start;
}
int main(void) {
    volatile uint32_t stats[28];
    for (unsigned i = 0; i < 28; ++i) stats[i] = i+1;
    stats[25] = 0x6f3u;
    assert(!*render(NULL, 0) && !*render(&stats, sizeof(text) - 420));
    assert(!strcmp(render(&stats,0),
        "[planes in] update=1/2/3/4 yuv=5/6/7/8 accepted_yuv=9 rejected_yuv=10 reject=11/12/13/14 detail=15/16/17/18/19 valid3=20 valid4=21\n"
        "[planes out] dual=22 three_yuv=23 four_yuv=24 four_dual=25 desktop_pair_cursor=27 cursor=3 active=f yuv=6\n"));
    fputs(render(&stats,0), stdout);
    for(unsigned i=0; i<28; ++i) stats[i]=UINT32_MAX;
    const char *max=render(&stats,0);
    assert(strstr(max,"valid4=4294967295\n[planes out] dual=4294967295"));
    assert(strstr(max,"desktop_pair_cursor=4294967295 cursor=15 active=f yuv=f\n"));
    assert(strlen(render(&stats, sizeof(text)-421)) < 420);
    return 0;
}
"""
store = source[source.index('  if (&native_legacy_video_store) {'):source.index('  if (&native_legacy_plane_stats) {')]
assert 'native_legacy_video_store[8] __attribute__((weak_import))' in source
store_program = program.split('int main(void)')[0].replace(report, store).replace(
    'native_legacy_plane_stats', 'native_legacy_video_store').replace('uint32_t (*counters)[28]', 'uint64_t (*counters)[8]')
store_program += r"""
int main(void) {
    volatile uint64_t stats[8] = {1, 2, 3, 4, 4294967296ULL, 6, 7, UINT64_MAX};
    assert(!*render(NULL, 0) && !*render(&stats, sizeof(text) - 420));
    assert(!strcmp(render(&stats,0),
        "[video store] nv12=1 p010=2 inherit=3 fail=4 bytes=4294967296 total_us=6 max_us=7 stale=18446744073709551615\n"));
    fputs(render(&stats,0), stdout);
    for (unsigned i=0; i<8; ++i) stats[i]=UINT64_MAX;
    assert(strlen(render(&stats,0)) < 420);
    return 0;
}
"""
why = source[source.index('  if (&sheng_plane_why_v1) {'):source.index('  if (&native_legacy_swapstat) {')]
assert 'sheng_plane_why_v1[19] __attribute__((weak_import))' in source
why_program = program.split('int main(void)')[0].replace(report, why).replace(
    'native_legacy_plane_stats', 'sheng_plane_why_v1').replace('uint32_t (*counters)[28]', 'uint32_t (*counters)[19]')
why_program += r"""
int main(void) {
    volatile uint32_t stats[19];
    for (unsigned i = 0; i < 19; ++i) stats[i] = i+1;
    stats[14] = 0x34323076u;
    assert(!*render(NULL, 0) && !*render(&stats, sizeof(text) - 420));
    assert(!strcmp(render(&stats,0),
        "[planes why] v=1 other=1 planes=2 memory=3 transfer=4 seed=5 crop=6 matrix=7 layout=8 src=9/10/11/12 dst=13/14 fmt=34323076 bits=10 attr=00000011 ok_at=18 trim=19\n"));
    fputs(render(&stats,0), stdout);
    for (unsigned i=0; i<19; ++i) stats[i]=UINT32_MAX;
    assert(strlen(render(&stats,0)) < 420);
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='sheng-planes-') as work:
    exe = Path(work) / 'plane-diag'
    records = []
    for case in (program, store_program, why_program):
        subprocess.run([os.getenv('CC', 'cc'), '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-o', str(exe), '-'], input=case, text=True, check=True)
        records.append(subprocess.check_output([str(exe)], text=True))

    session = 'kern.bootsessionuuid: 00000000-0000-4000-8000-000000000001\n'
    clock = '[disp clock] uptime_us=10 mach_abs=20\n'
    layers = '[dpu9 layers] n=0/1/2/3/4 present=0/2/3/4/5 latched=0/2/3/4/5\n'
    before = session + clock + ''.join(records) + layers
    later = before.replace('uptime_us=10 mach_abs=20', 'uptime_us=11 mach_abs=22')
    proposed = later.replace('present=0/2/3/4/5', 'present=0/2/3/4/6')
    latched = proposed.replace('latched=0/2/3/4/5', 'latched=0/2/3/4/6')
    dual = latched.replace('four_dual=25', 'four_dual=26')
    pair = dual.replace('desktop_pair_cursor=27', 'desktop_pair_cursor=28')
    reader = Path(__file__).with_name('read-dpu9-frames.py')

    def check(first, last, code, wanted=''):
        args = [sys.executable, reader]
        for name, data in [('before', first), ('after', last)]:
            path = Path(work) / name
            path.write_text(data)
            args.append(path)
        result = subprocess.run(args, capture_output=True, text=True)
        assert result.returncode == code and wanted in result.stdout, (code, result)
        assert '00000000-' not in result.stdout + result.stderr
        if code == 2:
            assert not result.stdout

    check(before, later, 1, 'confirmed=0')
    check(before, proposed, 1, 'present4=1 latched4=0')
    check(before, latched, 1, 'confirmed=0')
    check(before, dual, 1, 'confirmed=0')
    check(before, pair.replace('four_dual=26', 'four_dual=25'), 1, 'confirmed=0')
    check(before, pair.replace('latched=0/2/3/4/6', 'latched=0/2/3/4/5'), 1, 'confirmed=0')
    check(before, pair, 0, 'desktop_pair_cursor=1 store_fail=0 stale=0 confirmed=1')
    check(before, pair.replace('fail=4', 'fail=6'), 0, 'store_fail=2')
    check(before.replace('four_dual=25', 'four_dual=4294967295'), pair.replace('four_dual=26', 'four_dual=0'),
          0, 'four_dual=1')
    check(before, pair.replace('00000000-', '10000000-'), 2)
    check(before, before, 2)
    check(pair, before, 2)
    check(before, pair + layers, 2)
    check(before, pair.replace('[video store]', '[other]'), 2)
    check(before, pair.replace('four_dual=26', 'four_dual=24'), 2)
    check(before, pair.replace('four_dual=26', 'four_dual=4294967296'), 2)
    check(before, pair.replace('fail=4', 'fail=3'), 2)
    check(before, pair.replace('fail=4', 'fail=18446744073709551616'), 2)
print('PASS sheng frame reader with rendered plane and store rows, boot pairing, wraps and incomplete samples')
print('PASS sheng plane counters, 64-bit video store, optional provider, reject order, atomic layout and boundary values')
