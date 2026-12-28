#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the production plane report with an optional counter array."""
from pathlib import Path
import os
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'package/BootDiagExport.c').read_text()
assert 'native_legacy_plane_stats[28] __attribute__((weak_import))' in source
macro = source[source.index('#define DD_PUT'):source.index('static int unixnu_disp_diag SYSCTL_HANDLER_ARGS')]
report = source[source.index('  if (&native_legacy_plane_stats) {'):source.index('  if (&native_legacy_swapstat) {')]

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
    for (unsigned i=0; i<8; ++i) stats[i]=UINT64_MAX;
    assert(strlen(render(&stats,0)) < 420);
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='sheng-planes-') as work:
    exe = Path(work) / 'plane-diag'
    for case in (program, store_program):
        subprocess.run([os.getenv('CC', 'cc'), '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-o', str(exe), '-'], input=case, text=True, check=True)
        subprocess.run([str(exe)], check=True)
print('PASS sheng plane counters, 64-bit video store, optional provider, reject order, atomic layout and boundary values')
