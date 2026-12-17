#!/usr/bin/env python3
"""Host ASan/UBSan verification for FpCallExport.h (kern.unixnu_fp_calls) and its BootDiagExport.c reader."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'

TEST = r'''
#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "FpCallExport.h"

/* The layout the XNU patch (iokit-fairplay-uc-call-report.patch) writes. */
_Static_assert(sizeof(struct sheng_fp_call) == 40, "entry size");
_Static_assert(offsetof(struct sheng_fp_call, seq) == 0, "seq");
_Static_assert(offsetof(struct sheng_fp_call, pid) == 4, "pid");
_Static_assert(offsetof(struct sheng_fp_call, selector) == 8, "selector");
_Static_assert(offsetof(struct sheng_fp_call, result) == 12, "result");
_Static_assert(offsetof(struct sheng_fp_call, scalar_in) == 16, "scalar_in");
_Static_assert(offsetof(struct sheng_fp_call, struct_in) == 20, "struct_in");
_Static_assert(offsetof(struct sheng_fp_call, scalar_out) == 24, "scalar_out");
_Static_assert(offsetof(struct sheng_fp_call, struct_out) == 28, "struct_out");
_Static_assert(offsetof(struct sheng_fp_call, time) == 32, "time");
_Static_assert(SHENG_FP_CALL_RING == 64 && SHENG_FP_CALL_SELECTORS == 64, "sizes");

static void put(struct sheng_fp_call_diag *d, uint32_t seq, uint32_t sel, int32_t rc) {
    struct sheng_fp_call *e = &d->ring[(seq - 1u) & (SHENG_FP_CALL_RING - 1u)];
    memset(e, 0, sizeof *e);
    e->seq = seq;
    e->pid = 1009;
    e->selector = sel;
    e->result = rc;
    e->scalar_in = 2;
    e->struct_in = 1230;
    e->scalar_out = 1;
    e->struct_out = 0x80000000u | 4096u;
    e->time = 5000ull + seq;
}

static void check_bounded(const struct sheng_fp_call_diag *d, size_t cap) {
    char *buf = (char *)malloc(cap ? cap : 1);
    assert(buf != NULL);
    size_t n = sheng_fp_call_text(d, buf, cap);
    if (cap < 2) {
        assert(n == 0);
        if (cap == 1) assert(buf[0] == '\0');
    } else {
        assert(n > 0 && n < cap && strlen(buf) == n && buf[n - 1] == '\n');
    }
    free(buf);
}

int main(void) {
    static struct sheng_fp_call_diag d;
    char out[SHENG_FP_CALL_TEXT];

    memset(&d, 0, sizeof d);
    d.now = 9;
    sheng_fp_call_text(&d, out, sizeof out);
    assert(strcmp(out, "seq=0 now=9 other_selectors=0 recorded=0\nselectors: none\nnone\n") == 0);
    sheng_fp_call_text(NULL, out, sizeof out);
    assert(strcmp(out, "seq=0 now=0 other_selectors=0 recorded=0\nselectors: none\nnone\n") == 0);

    /* Per-selector counts show failures and the last failing result only when there were failures. */
    memset(&d, 0, sizeof d);
    d.calls[3] = 5;
    d.calls[7] = 2;
    d.failures[7] = 1;
    d.last_failure[7] = (int32_t)0xe00002c2;
    put(&d, 1, 3, 0);
    put(&d, 2, 7, (int32_t)0xffff5e2a);
    d.seq = 2;
    d.other = 4;
    d.now = 7777;
    sheng_fp_call_text(&d, out, sizeof out);
    assert(strcmp(out,
                  "seq=2 now=7777 other_selectors=4 recorded=2\n"
                  "selectors: 3:5 7:2/1:0xe00002c2\n"
                  "1 t=5001 pid=1009 sel=3 rc=0x0 in=2/1230 out=1/4096d\n"
                  "2 t=5002 pid=1009 sel=7 rc=0xffff5e2a in=2/1230 out=1/4096d\n") == 0);

    /* A torn slot is skipped. */
    d.ring[0].seq = 0;
    sheng_fp_call_text(&d, out, sizeof out);
    assert(strstr(out, "recorded=1\n") && !strstr(out, "\n1 t="));

    /* Ring wrap: only the last 64, and a sequence ending at UINT32_MAX terminates. */
    memset(&d, 0, sizeof d);
    for (uint32_t s = 1; s <= 200; ++s) put(&d, s, 1, 0);
    d.seq = 200;
    sheng_fp_call_text(&d, out, sizeof out);
    assert(strstr(out, "recorded=64\n") && strstr(out, "\n137 t=") && !strstr(out, "\n136 t="));
    memset(&d, 0, sizeof d);
    for (uint32_t s = 0xffffffc0u; s != 0; ++s) put(&d, s, 2, 0);
    d.seq = 0xffffffffu;
    sheng_fp_call_text(&d, out, sizeof out);
    assert(strstr(out, "recorded=64\n"));

    /* Widest content stays inside every capacity. */
    memset(&d, 0, sizeof d);
    for (unsigned s = 0; s < SHENG_FP_CALL_SELECTORS; ++s) {
        d.calls[s] = ~0u;
        d.failures[s] = ~0u;
        d.last_failure[s] = (int32_t)0x80000000u;
    }
    for (uint32_t s = 1; s <= 64; ++s) {
        put(&d, s, ~0u, (int32_t)0x80000000u);
        struct sheng_fp_call *e = &d.ring[s - 1];
        e->pid = -2147483647 - 1;
        e->scalar_in = e->scalar_out = ~0u;
        e->struct_in = e->struct_out = ~0u;
        e->time = ~0ull;
    }
    d.seq = 64;
    d.other = ~0u;
    d.now = ~0ull;
    size_t n = sheng_fp_call_text(&d, out, sizeof out);
    assert(n < sizeof out - 1 && out[n - 1] == '\n');
    assert(strstr(out, "pid=-2147483648") != NULL);
    for (size_t cap = 0; cap < 128; ++cap) check_bounded(&d, cap);
    check_bounded(&d, sizeof out);
    return 0;
}
'''


def main() -> None:
    export = (PACKAGE / 'BootDiagExport.c').read_text()
    for marker in ('#include "FpCallExport.h"', 'unixnu_uc_calls', 'unixnu_uc_seq', 'unixnu_uc_sel_calls',
                   'unixnu_uc_sel_failures', 'unixnu_uc_sel_last_failure', 'unixnu_uc_other_selectors',
                   'SYSCTL_PROC(_kern, OID_AUTO, unixnu_fp_calls,'):
        if marker not in export:
            raise SystemExit(f'FAIL: BootDiagExport.c lacks {marker!r}')
    reader = export[export.index('static int unixnu_fp_calls SYSCTL_HANDLER_ARGS'):]
    for marker in ('__atomic_thread_fence(__ATOMIC_ACQUIRE)', 'IOMallocData(sizeof *diag)', 'IOFreeData(diag, sizeof *diag)'):
        if marker not in reader:
            raise SystemExit(f'FAIL: the kern.unixnu_fp_calls reader lacks {marker!r}')
    with tempfile.TemporaryDirectory(prefix='sheng-fp-calls-') as tmp_s:
        tmp = Path(tmp_s)
        src, binary = tmp / 'fp_calls_test.c', tmp / 'fp_calls_test'
        src.write_text(TEST)
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', f'-I{PACKAGE}', str(src), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print('PASS: FpCallExport.h 40-byte entry layout, per-selector counts, oldest-first ring, torn-slot skip, descriptor '
          'marks, wrap near UINT32_MAX and capacity bounds under ASan and UBSan; BootDiagExport.c exports kern.unixnu_fp_calls')


if __name__ == '__main__':
    main()
