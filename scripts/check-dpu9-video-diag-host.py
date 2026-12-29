#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the production split-panel video report with an optional counter array."""
from pathlib import Path
import os
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'package/BootDiagExport.c').read_text()
macro = source[source.index('#define DD_PUT'):source.index('static int unixnu_disp_diag SYSCTL_HANDLER_ARGS')]
assert 'native_dpu9_motion_stats[7] __attribute__((weak_import))' in source
video = source[source.index('    if (&native_dpu9_motion_stats) {'):source.index('    if (&native_dpu9_layer_stats) {')]
assert 'native_dpu9_video_stats[15] __attribute__((weak_import))' in source
program = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define BL_DC_STR
#define native_dpu9_motion_stats (*motion)
#define native_dpu9_video_stats (*counters)
""" + macro + r"""
static char text[8192];
static const char *render(volatile uint32_t (*counters)[15], volatile uint32_t (*motion)[7], size_t start) {
    enum { DispDiagCap = sizeof(text) };
    memset(text, 0, sizeof(text));
    size_t len = start;
""" + video + r"""
    assert(len < sizeof(text) && len == start + strlen(text + start));
    return text + start;
}
int main(void) {
    volatile uint32_t stats[15], moves[7];
    for (unsigned i = 0; i < 7; ++i) moves[i] = i+1;
    for (unsigned i = 0; i < 15; ++i) stats[i] = i+1;
    assert(!*render(NULL,NULL,0) && !*render(&stats,&moves, sizeof(text)-420));
    assert(!strcmp(render(&stats,&moves,0),
        "[dpu9 motion] flip=1 cursor=2 combined=3 full=4 split_crop=5 fallback=6 video=7\n"
        "[dpu9 video] armed=1 done=2 exit=3 skew=4 wait_left=5 wait_right=6 catchup=7 unavailable=8 reset=9 wait_both=10 periods=11/12/13/14 superseded=15\n"));
    for (unsigned i = 0; i < 15; ++i) stats[i] = UINT32_MAX;
    for (unsigned i = 0; i < 7; ++i) moves[i] = UINT32_MAX;
    const char *onlyVideo = render(&stats, NULL, sizeof(text)-421);
    assert(strlen(onlyVideo) < 420 && strstr(onlyVideo, "superseded=4294967295\n"));
    const char *edge = render(&stats,&moves, sizeof(text)-421);
    assert(strstr(edge, "video=4294967295\n") && !strstr(edge, "[dpu9 video]"));
    const char *full = render(&stats,&moves, 0);
    assert(strlen(full) < 840 && strstr(full, "superseded=4294967295\n"));
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='sheng-video-') as work:
    exe = Path(work) / 'video-diag'
    subprocess.run([os.getenv('CC', 'cc'), '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-o', str(exe), '-'], input=program, text=True, check=True)
    subprocess.run([str(exe)], check=True)
print('PASS sheng DPU9 video and motion reports, optional counters, field order and boundary values')
