#!/usr/bin/env python3
"""Host tests of BluetoothCoexSleep.h, extracted production BootDiagExport.c / BootLog.c hooks, and QcaBluetooth coex."""
import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
QCA_BT = ROOT / 'drivers/QcaBluetooth'
CC = os.environ.get('CC', 'cc')
CXX = os.environ.get('CXX', 'c++')

arch = platform.machine().lower()
no_fp_flags = (['-mgeneral-regs-only'] if arch in ('aarch64', 'arm64')
               else ['-mno-sse', '-mno-sse2', '-mno-mmx', '-mno-80387'] if arch in ('x86_64', 'amd64')
               else [])


def build_sysctl_tu_c() -> str:
    export_src = (PACKAGE / 'BootDiagExport.c').read_text()
    start = export_src.index('// Runtime Bluetooth 2.4 GHz Wi-Fi/AWDL coexistence policy')
    diag_decl = export_src.index('SYSCTL_PROC(_kern, OID_AUTO, unixnu_bt_coex_diag,', start)
    end = export_src.index(';\n', diag_decl) + 2
    edit_src = export_src[start:end].replace('__attribute__((weak_import))', '__attribute__((weak))')

    return r'''
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct sysctl_oid { int unused; };
struct sysctl_req { const void *oldptr; size_t oldlen; const void *newptr; size_t newlen; };
#define CTLTYPE_INT 2u
#define CTLTYPE_STRING 3u
#define CTLFLAG_RD 0x80000000u
#define CTLFLAG_RW 0x60000000u
#define CTLFLAG_ANYBODY 0x10000000u
#define CTLFLAG_LOCKED 0x00800000u
#define OID_AUTO (-1)
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)

char host_out[512];
size_t host_out_len;
static int host_sysctl_out(struct sysctl_req *req, const void *data, size_t len) {
    if (len > sizeof host_out) return EOVERFLOW;
    memcpy(host_out, data, len);
    host_out_len = len;
    req->oldptr = host_out;
    req->oldlen = len;
    return 0;
}
static int sysctl_handle_int(struct sysctl_oid *oidp, int *valp, int arg2, struct sysctl_req *req) {
    (void)oidp; (void)arg2;
    if (req->oldptr) *(int *)(uintptr_t)req->oldptr = *valp;
    if (req->newptr) {
        if (req->newlen != sizeof(int)) return EINVAL;
        *valp = *(const int *)req->newptr;
    }
    return 0;
}
#define SYSCTL_OUT(req, data, len) host_sysctl_out((req), (data), (len))
#define JOIN2(a, b) a##b
#define JOIN(a, b) JOIN2(a, b)
#define SYSCTL_PROC(_a, _b, _c, flags, _e, _f, handler, _g, desc) \
    int (*const JOIN(h_, _c))(struct sysctl_oid *, void *, int, struct sysctl_req *) = handler; \
    const unsigned JOIN(f_, _c) = (flags); \
    const char *const JOIN(d_, _c) = (desc)

''' + edit_src + '\n'


def build_integration_c() -> str:
    bootlog_src = (PACKAGE / 'BootLog.c').read_text()
    bl_start = bootlog_src.index('if(&sheng_bt_coex_diag) {')
    bl_end = bootlog_src.index('    }\n    if(&native_bluetooth_boot_state', bl_start) + len('    }\n')
    bootlog_block = bootlog_src[bl_start:bl_end].replace('&sheng_bt_coex_diag', '1')

    return r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "BluetoothCoexSleep.h"

struct sysctl_oid { int unused; };
struct sysctl_req { const void *oldptr; size_t oldlen; const void *newptr; size_t newlen; };
#define CTLTYPE_INT 2u
#define CTLTYPE_STRING 3u
#define CTLFLAG_RD 0x80000000u
#define CTLFLAG_RW 0x60000000u
#define CTLFLAG_ANYBODY 0x10000000u
#define CTLFLAG_LOCKED 0x00800000u

extern char host_out[512];
extern size_t host_out_len;
extern int (*const h_unixnu_bt_coex)(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern int (*const h_unixnu_bt_coex_diag)(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern const unsigned f_unixnu_bt_coex, f_unixnu_bt_coex_diag;
extern const char *const d_unixnu_bt_coex, *const d_unixnu_bt_coex_diag;

static int sim_ready;
static ShengBtCoexPolicy sim_coex;
static ShengBtSleepPolicy sim_sleep;

int sheng_bt_coex_ctl(int set, int value) {
    if (!sim_ready) return -99;
    if (!set) return sim_coex.mode;
    if (sheng_bt_coex_set_mode(&sim_coex, value) < 0) return -99;
    return value;
}
size_t sheng_bt_coex_diag(char *out, size_t capacity) {
    if (!sim_ready) return 0;
    ShengBtCoexSleepSnapshot snap = {
        .mode = sim_coex.mode, .active = sim_coex.active, .awdl_active = sim_coex.awdl_active,
        .wifi_2g_active = sim_coex.wifi_2g_active, .wifi_freq_mhz = sim_coex.wifi_freq_mhz,
        .activations = sim_coex.activations, .deactivations = sim_coex.deactivations,
        .coex_clamps = 5, .coex_restores = 4, .asleep = sim_sleep.asleep,
        .sleeps = sim_sleep.sleeps, .wakes = sim_sleep.wakes, .quiesced = sim_sleep.quiesced,
        .quiesce_busy = sim_sleep.quiesce_busy, .wake_resumes = sim_sleep.wake_resumes,
        .close_grace_extensions = sim_sleep.close_grace_extensions
    };
    return sheng_bt_coex_sleep_diag_text(&snap, out, capacity);
}

static size_t put(char *out, size_t at, size_t cap, const char *row, size_t row_cap) {
    (void)row_cap;
    const size_t n = strlen(row);
    assert(at + n + 2 < cap);
    memcpy(out + at, row, n);
    at += n;
    out[at++] = '\n';
    out[at] = '\0';
    return at;
}

int main(void) {
    unsigned checks = 0;
    #define CHK(x) do { if (!(x)) { fprintf(stderr, "bt_integ:%d: FAIL %s\n", __LINE__, #x); return 1; } ++checks; } while (0)

    CHK(f_unixnu_bt_coex == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED) && d_unixnu_bt_coex[0] != '\0');
    CHK(f_unixnu_bt_coex_diag == (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED) && d_unixnu_bt_coex_diag[0] != '\0');

    struct sysctl_req req = {0};
    CHK(h_unixnu_bt_coex(0, 0, 0, &req) == ENOENT);
    CHK(h_unixnu_bt_coex_diag(0, 0, 0, &req) == ENOENT);

    sim_ready = 1;
    sheng_bt_coex_init(&sim_coex, SHENG_BT_COEX_AUTO, SHENG_BT_COEX_HOLD_NS);
    sheng_bt_sleep_init(&sim_sleep);
    int changed = 0;
    CHK(sheng_bt_coex_evaluate(&sim_coex, 1, 6u, 2437u, 1000000000ULL, &changed) == 1 && changed == 1);

    int cur = 99;
    req = (struct sysctl_req){ .oldptr = &cur, .oldlen = sizeof cur };
    CHK(h_unixnu_bt_coex(0, 0, 0, &req) == 0 && cur == -1);

    int bad = -2;
    req = (struct sysctl_req){ .oldptr = &cur, .oldlen = sizeof cur, .newptr = &bad, .newlen = sizeof bad };
    CHK(h_unixnu_bt_coex(0, 0, 0, &req) == EINVAL && sim_coex.mode == -1);

    int force_on = 1;
    req = (struct sysctl_req){ .oldptr = &cur, .oldlen = sizeof cur, .newptr = &force_on, .newlen = sizeof force_on };
    CHK(h_unixnu_bt_coex(0, 0, 0, &req) == 0 && sim_coex.mode == 1);

    req = (struct sysctl_req){0};
    CHK(h_unixnu_bt_coex_diag(0, 0, 0, &req) == 0);
    CHK(host_out_len > 50u && host_out[host_out_len - 1] == '\0' && strlen(host_out) + 1u == host_out_len);
    CHK(strstr(host_out, "coex=1 mode=on awdl=1 wifi2g=1 freq=2437 ") == host_out);

    char out[512] = {0}, row[300] = {0};
    size_t at = 0, cap = sizeof out;
    ''' + bootlog_block + r'''
    CHK(strstr(out, "[bluetooth coex] coex=1 mode=on awdl=1 wifi2g=1 freq=2437 ") == out);

    printf("PASS bluetooth_integration: %u checks\n", checks);
    return 0;
}
'''


UNLINKED_C = r'''
#include <errno.h>
#include <stddef.h>
struct sysctl_oid { int unused; };
struct sysctl_req { const void *oldptr; size_t oldlen; const void *newptr; size_t newlen; };
extern int (*const h_unixnu_bt_coex)(struct sysctl_oid *, void *, int, struct sysctl_req *);
extern int (*const h_unixnu_bt_coex_diag)(struct sysctl_oid *, void *, int, struct sysctl_req *);
int main(void) {
    struct sysctl_req req = {0};
    if (h_unixnu_bt_coex(0, 0, 0, &req) != ENOTSUP) return 1;
    if (h_unixnu_bt_coex_diag(0, 0, 0, &req) != ENOTSUP) return 2;
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    # 1. Verify BluetoothCoexSleep.h compiles cleanly in both C11 and C++17 with hardware FP/SIMD disabled.
    if no_fp_flags:
        nofp_c = Path(tmp) / 'bt_nofp.c'
        nofp_c.write_text('#include "BluetoothCoexSleep.h"\nint bt_nofp_anchor(void){return sheng_bt_is_wifi_2g_mhz(2437u);}\n')
        subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', *no_fp_flags,
                        '-I', str(PACKAGE), '-c', str(nofp_c), '-o', str(Path(tmp) / 'bt_nofp_c.o')], check=True)
        nofp_cpp = Path(tmp) / 'bt_nofp.cpp'
        nofp_cpp.write_text('#include "BluetoothCoexSleep.h"\nint bt_nofp_cpp(void){return sheng_bt_is_wifi_2g_mhz(2412u);}\n')
        subprocess.run([CXX, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O2', *no_fp_flags,
                        '-I', str(PACKAGE), '-c', str(nofp_cpp), '-o', str(Path(tmp) / 'bt_nofp_cpp.o')], check=True)

    # 2. Run policy & sleep/wake state-machine unit tests under ASan + UBSan.
    exe = Path(tmp) / 'bt-coex-sleep-host'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/bluetooth_coex_sleep_host.c'), '-o', str(exe)], check=True)
    r1 = subprocess.run([str(exe)], capture_output=True, text=True)

    # 3. Compile extracted production BootDiagExport.c sysctl TU separately and verify weak-symbol ENOTSUP when absent.
    sysctl_c = Path(tmp) / 'bt_sysctl_tu.c'
    sysctl_c.write_text(build_sysctl_tu_c())
    sysctl_o = Path(tmp) / 'bt_sysctl_tu.o'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-c', str(sysctl_c), '-o', str(sysctl_o)], check=True)

    unlinked_c = Path(tmp) / 'bt_unlinked.c'
    unlinked_c.write_text(UNLINKED_C)
    unlinked_exe = Path(tmp) / 'bt-unlinked'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(unlinked_c), str(sysctl_o), '-o', str(unlinked_exe)], check=True)
    subprocess.run([str(unlinked_exe)], check=True)

    # 4. Link production sysctl TU + BootLog.c [bluetooth coex] formatter under ASan + UBSan.
    integ_c = Path(tmp) / 'bt_integ.c'
    integ_c.write_text(build_integration_c())
    integ_exe = Path(tmp) / 'bt-integ'
    subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), str(integ_c), str(sysctl_o), '-o', str(integ_exe)], check=True)
    r2 = subprocess.run([str(integ_exe)], capture_output=True, text=True)

# 5. If QcaBluetooth submodule has its prepared out/linux sources locally available, run its offline ASan/UBSan coex suite too.
r3_out = ''
if (QCA_BT / 'tools/test-coex.py').is_file() and (QCA_BT / 'out/linux').is_dir():
    r3 = subprocess.run([sys.executable, '-I', str(QCA_BT / 'tools/test-coex.py')], capture_output=True, text=True)
    if r3.returncode != 0:
        sys.stderr.write(r3.stderr)
        sys.exit(1)
    r3_out = '; ' + r3.stdout.strip()

sys.stderr.write(r1.stderr + r2.stderr)
out1 = r1.stdout.strip()
out2 = r2.stdout.strip()
print(f'{out1}; {out2}{r3_out}')
sys.exit(0 if r1.returncode == 0 and r2.returncode == 0 and out1.startswith('PASS') and out2.startswith('PASS') else 1)
