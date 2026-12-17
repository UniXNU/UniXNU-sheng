#!/usr/bin/env python3
"""Host ASan/UBSan verification for DtMissExport.h (kern.unixnu_dt_miss) and its BootDiagExport.c reader."""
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
#include "DtMissExport.h"

/* The layout the XNU patch (iokit-dt-property-miss-report.patch) writes. */
_Static_assert(sizeof(struct sheng_dt_miss) == 64, "entry size");
_Static_assert(offsetof(struct sheng_dt_miss, seq) == 0, "seq");
_Static_assert(offsetof(struct sheng_dt_miss, entry_id) == 8, "entry_id");
_Static_assert(offsetof(struct sheng_dt_miss, caller) == 16, "caller");
_Static_assert(offsetof(struct sheng_dt_miss, time) == 24, "time");
_Static_assert(offsetof(struct sheng_dt_miss, key) == 32, "key");
_Static_assert(SHENG_DT_MISS_RING == 64, "ring");

static void put(struct sheng_dt_miss_diag *d, uint32_t seq, const char *key) {
    struct sheng_dt_miss *e = &d->ring[(seq - 1u) & (SHENG_DT_MISS_RING - 1u)];
    memset(e, 0, sizeof *e);
    e->seq = seq;
    e->entry_id = 0x100000135ull;
    e->caller = 0xfffffe000a2e07bcull;
    e->time = 1000ull + seq;
    strncpy(e->key, key, sizeof e->key - 1);
}

static void check_bounded(const struct sheng_dt_miss_diag *d, size_t cap) {
    char *buf = (char *)malloc(cap ? cap : 1);
    assert(buf != NULL);
    memset(buf, 0x5a, cap ? cap : 1);
    size_t n = sheng_dt_miss_text(d, buf, cap);
    if (cap < 2) {
        assert(n == 0);
        if (cap == 1) assert(buf[0] == '\0');
    } else {
        assert(n > 0 && n < cap);
        assert(strlen(buf) == n);
        assert(buf[n - 1] == '\n');
    }
    free(buf);
}

int main(void) {
    static struct sheng_dt_miss_diag d;
    char out[SHENG_DT_MISS_TEXT];

    /* Nothing recorded, and a NULL diag, print the header and "none". */
    memset(&d, 0, sizeof d);
    d.now = 77;
    size_t n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(n == strlen(out));
    assert(strcmp(out, "seq=0 now=77 recorded=0\nnone\n") == 0);
    n = sheng_dt_miss_text(NULL, out, sizeof out);
    assert(strcmp(out, "seq=0 now=0 recorded=0\nnone\n") == 0);

    /* Two entries print oldest first with every field. */
    memset(&d, 0, sizeof d);
    put(&d, 1, "serial-number");
    put(&d, 2, "mlb-serial-number");
    d.seq = 2;
    d.now = 5000;
    n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(strcmp(out,
                  "seq=2 now=5000 recorded=2\n"
                  "1 t=1001 id=0x100000135 caller=0xfffffe000a2e07bc key=serial-number\n"
                  "2 t=1002 id=0x100000135 caller=0xfffffe000a2e07bc key=mlb-serial-number\n") == 0);

    /* A torn or empty slot (seq does not match) is skipped. */
    d.ring[0].seq = 0;
    n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(strstr(out, "recorded=1\n") != NULL);
    assert(strstr(out, "key=serial-number\n") == NULL);

    /* Non-printable bytes in a key print as '?', and a key without a NUL stops at 31 bytes. */
    memset(&d, 0, sizeof d);
    put(&d, 1, "a\x01" "b");
    memset(d.ring[0].key, 'k', sizeof d.ring[0].key);
    d.ring[0].key[3] = '\x7f';
    d.seq = 1;
    n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(strstr(out, "key=kkk?kkkkkkkkkkkkkkkkkkkkkkkkkkk\n") != NULL);

    /* After the ring wraps, only the last 64 print, and the sequence near UINT32_MAX ends. */
    memset(&d, 0, sizeof d);
    for (uint32_t s = 100; s <= 300; ++s) put(&d, s, "product-id");
    d.seq = 300;
    n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(strstr(out, "recorded=64\n") != NULL);
    assert(strstr(out, "\n237 t=") != NULL && strstr(out, "\n236 t=") == NULL);
    memset(&d, 0, sizeof d);
    for (uint32_t s = 0xffffffc0u; s != 0; ++s) put(&d, s, "x");
    put(&d, 0xffffffffu, "last");
    d.seq = 0xffffffffu;
    n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(strstr(out, "recorded=64\n") != NULL);
    assert(strstr(out, "key=last\n") != NULL);

    /* Every capacity stays inside the buffer, full of the widest entries. */
    memset(&d, 0, sizeof d);
    for (uint32_t s = 1; s <= 64; ++s) {
        put(&d, s, "0123456789abcdef0123456789abcde");
        d.ring[(s - 1u) & 63u].entry_id = ~0ull;
        d.ring[(s - 1u) & 63u].caller = ~0ull;
        d.ring[(s - 1u) & 63u].time = ~0ull;
    }
    d.seq = 64;
    d.now = ~0ull;
    n = sheng_dt_miss_text(&d, out, sizeof out);
    assert(n < sizeof out - 1 && out[n - 1] == '\n');
    for (size_t cap = 0; cap < 96; ++cap) check_bounded(&d, cap);
    check_bounded(&d, sizeof out);
    return 0;
}
'''


def main() -> None:
    export = (PACKAGE / 'BootDiagExport.c').read_text()
    for marker in ('#include "DtMissExport.h"', 'unixnu_dt_misses', 'unixnu_dt_miss_seq',
                   'SYSCTL_PROC(_kern, OID_AUTO, unixnu_dt_miss,', '__atomic_thread_fence(__ATOMIC_ACQUIRE)',
                   'IOMallocData(sizeof *diag)'):
        if marker not in export:
            raise SystemExit(f'FAIL: BootDiagExport.c lacks {marker!r}')
    with tempfile.TemporaryDirectory(prefix='sheng-dt-miss-') as tmp_s:
        tmp = Path(tmp_s)
        src, binary = tmp / 'dt_miss_test.c', tmp / 'dt_miss_test'
        src.write_text(TEST)
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', f'-I{PACKAGE}', str(src), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print('PASS: DtMissExport.h layout, ordering, torn-slot skip, key sanitising, ring wrap and capacity bounds '
          'under ASan and UBSan; BootDiagExport.c exports kern.unixnu_dt_miss')


if __name__ == '__main__':
    main()
