#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the live display queue text format, including the storage defaults."""
import argparse
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--unixnu', type=Path, default=ROOT.parent / 'UniXNU')
args = parser.parse_args()
sys.path.insert(0, str(args.unixnu / 'scripts'))
weak_defaults = runpy.run_path(str(args.unixnu / 'scripts/build-sheng-source-storage.py'))['weak_defaults']
source = (ROOT / 'package/BootDiagExport.c').read_text()
report = source[source.index('extern unsigned sheng_swap_snapshot_v1('):source.index('static int unixnu_swap_diag ')]
# A weak reference without a definition is supported on both host object formats.
if sys.platform != 'darwin':
    report = report.replace('weak_import', 'weak')

host = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define BDE_DC
''' + report + r'''
#if PRESENT
extern _Thread_local uint64_t start;
static void *exercise(void *arg) {
    const unsigned shift = (unsigned)(uintptr_t)arg;
    char text[TimingCapacity], copy[TimingCapacity];
    size_t used, got;
    for (unsigned i = 0; i < 100; ++i) {
        start = i == 0 ? UINT64_MAX : i == 1 ? 0 : i * 128 + shift;
        assert(!timing_report(text, sizeof(text), &used));
        assert(used == strlen(text) && text[used-1] == '\n');
        assert(!timing_report(copy, used+1, &got) && used == got && !strcmp(text, copy));
        assert(timing_report(copy, used, &got) == EOVERFLOW);
        assert(timing_report(copy, 1, &got) == EOVERFLOW);
        if (i == 0) {
            assert(strstr(text, "fold_miss_order=18446744073709551615\n"));
            assert(!strstr(text, "available=0"));
        } else if (i == 1) {
            assert(strstr(text, "[swap front] v=1 available=1 waits=0 "));
            assert(strstr(text, "[swap sched] v=1 available=1 desktop_promoted=0 "));
            assert(strstr(text, "[swap class] v=1 available=1 content=0 "));
        } else {
            char prefix[64];
            snprintf(prefix, sizeof prefix, "waits=%llu ", (unsigned long long)start);
            assert(strstr(text, prefix));
        }
    }
    return NULL;
}
#endif
int main(void) {
    char text[TimingCapacity];
    size_t used;
#if PRESENT
    start = 1;
    assert(!timing_report(text, sizeof(text), &used));
    assert(strstr(text, "desktop_validate_submit_us=20 desktop_submit_latch_us=21 "));
    assert(strstr(text, "cursor_hist=29/30/31/32/33/34/35/36/37\n[swap dpu] v=1 available=1 attempts=1 "));
    assert(strstr(text, "reject_flush=8 reject_dma45=9 "));
    assert(strstr(text, "lock_wait_hist=17/18/19/20/21/22/23/24/25 lock_hold_hist=26/27/28/29/30/31/32/33/34 full_hist=35/36/37/38/39/40/41/42/43\n"));
    assert(strstr(text, "[swap sched] v=1 available=1 desktop_promoted=1 cursor_yielded=2 "));
    assert(strstr(text, "drain_pin_deferred=19 barrier_breaks=20 dpu_owner_rejects=21\n"));
    assert(strstr(text, "\n[swap class] v=1 available=1 content=1 bg_same=2 bg_change=3 off_noop=4 off_real=5 timed=6 "
                        "bypass=7 bypass_max_us=8 rej_order=9 rej_blank=10 rej_future=11 rej_other=12 rej_hide=13 "
                        "fold_miss_image=14 fold_miss_fence=15 fold_miss_order=16\n"));
    fputs(text, stdout);
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, exercise, NULL));
    assert(!pthread_create(&b, NULL, exercise, (void *)(uintptr_t)1));
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
#elif MIXED
    extern _Thread_local uint64_t start;
    start = 1;
    assert(!timing_report(text, sizeof(text), &used));
    assert(!strcmp(text, "[swap front] v=1 available=0\n[swap dpu] v=1 available=0\n[swap sched] v=1 available=0\n[swap class] v=1 available=0\n"));
#else
    assert(!timing_report(text, sizeof(text), &used));
    assert(!strcmp(text, "[swap front] v=1 available=0\n[swap dpu] v=1 available=0\n[swap sched] v=1 available=0\n[swap class] v=1 available=0\n"));
#endif
}
'''
providers = r'''
#include <stdint.h>
_Thread_local uint64_t start;
static unsigned fill(uint64_t *v, unsigned count, unsigned expected) {
    if (count != expected) return 0;
    for (unsigned i = 0; i < count; ++i) v[i] = start == 0 || start == UINT64_MAX ? start : start + i;
    return 1;
}
unsigned sheng_swap_snapshot_v1(uint64_t *v, unsigned n) { return fill(v, n, 37); }
unsigned sheng_dpu_snapshot_v1(uint64_t *v, unsigned n) { return fill(v, n, 43); }
unsigned sheng_swap_sched_snapshot_v1(uint64_t *v, unsigned n) { return fill(v, n, 20); }
unsigned sheng_swap_class_snapshot_v1(uint64_t *v, unsigned n) { return fill(v, n, 16); }
unsigned sheng_dpu_owner_rejects_v1(uint64_t *v) {
    if (!v) return 0;
    *v = start == 0 || start == UINT64_MAX ? start : start + 20;
    return 1;
}
'''
mixed_providers = r'''
#include <stdint.h>
_Thread_local uint64_t start;
unsigned sheng_swap_sched_snapshot_v1(uint64_t *v, unsigned n) {
    if (!v || n != 20) return 0;
    for (unsigned i = 0; i < n; ++i) v[i] = start + i;
    return 1;
}
'''
with tempfile.TemporaryDirectory(prefix='sheng-timing-') as td:
    work = Path(td)
    (work / 'report.c').write_text(host)
    (work / 'providers.c').write_text(providers)
    (work / 'mixed.c').write_text(mixed_providers)
    generated = weak_defaults(ROOT / 'package/BootLog.c').splitlines()
    defaults = [line for line in generated if line.startswith('#pragma ') or '_snapshot_v1(' in line or 'sheng_dpu_owner_rejects_v1(' in line]
    (work / 'defaults.c').write_text('#include <stdint.h>\n' + '\n'.join(defaults) + '\n')
    for name, files in [('absent', []), ('defaults', ['defaults.c']), ('mixed', ['defaults.c', 'mixed.c']), ('real', ['defaults.c', 'providers.c'])]:
        cmd = [os.getenv('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-pthread',
               '-fsanitize=address,undefined', f'-DPRESENT={int(name == "real")}', f'-DMIXED={int(name == "mixed")}',
               'report.c', *files, '-o', name]
        if name == 'absent' and sys.platform == 'darwin':
            cmd.extend(['-Wl,-undefined,dynamic_lookup'])
        subprocess.run(cmd, cwd=work, check=True)
        subprocess.run([work / name], cwd=work, check=True)
        print(f'PASS timing reports ({name})', flush=True)
