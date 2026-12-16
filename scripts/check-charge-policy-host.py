#!/usr/bin/env python3
"""Host verification suite for PD/PPS/MiPPS charge policy, BootDiagExport/BootLog integration,
freestanding arm64 Mach-O compilation, and battery-manager regression."""
import argparse
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

parser = argparse.ArgumentParser()
parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
args = parser.parse_args()

SAN_FLAGS = ['-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined']
ARCH = platform.machine().lower()
NO_FP_FLAGS = ['-mgeneral-regs-only'] if ARCH in ('aarch64', 'arm64') else ['-mno-sse', '-mno-sse2', '-mno-mmx']


def extract_between(text: str, start_marker: str, end_marker: str) -> str:
    s = text.index(start_marker)
    e = text.index(end_marker, s)
    return text[s:e]


with tempfile.TemporaryDirectory() as tmpdir:
    tmp = Path(tmpdir)

    # Phase 1: ShengChargeAuth HMAC-SHA256 & protocol hardening suite
    subprocess.run([sys.executable, str(ROOT / 'scripts/check-charger-auth-host.py'), '--cc', args.cc], check=True)

    # Phase 2: ShengChargePolicy C11 (no-FP) & C++17 ASan+UBSan + multi-threaded seqlock stress
    c11_bin = tmp / 'charge_policy_c11'
    subprocess.run([args.cc, '-std=c11', *NO_FP_FLAGS, *SAN_FLAGS, '-pthread',
                    str(PACKAGE / 'tests/charge_policy_host.c'), '-o', str(c11_bin)], check=True)
    subprocess.run([str(c11_bin)], check=True)

    cxx_bin = tmp / 'charge_policy_cxx17'
    subprocess.run([args.cxx, '-std=c++17', '-x', 'c++', *SAN_FLAGS, '-pthread',
                    str(PACKAGE / 'tests/charge_policy_host.c'), '-o', str(cxx_bin)], check=True)
    subprocess.run([str(cxx_bin)], check=True)

    # Phase 3: Separate-TU extraction test of production BootDiagExport.c & BootLog.c
    bde_text = (PACKAGE / 'BootDiagExport.c').read_text(encoding='utf-8')
    bde_block = extract_between(
        bde_text,
        '// PD/PPS/MiPPS fast-charging authentication mode and boot-contract UCSI settle telemetry.',
        '// Read-only telemetry for SoftwareAES hardware-key selectors'
    ).replace('__attribute__((weak_import))', '__attribute__((weak))')

    bl_text = (PACKAGE / 'BootLog.c').read_text(encoding='utf-8')
    assert 'if (sheng_charge_diag_export)' in bl_text and '[charge policy] %s' in bl_text, \
        'Missing [charge policy] row in BootLog.c'

    tu_c = tmp / 'charge_bde_tu.c'
    tu_c.write_text('''#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
struct sysctl_oid { int dummy; };
struct sysctl_req {
    const void *newptr;
    size_t newlen;
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
};
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_PROC(parent, nbr, name, access, ptr, arg, handler, fmt, descr) \\
    int test_call_##name(struct sysctl_req *req) { struct sysctl_oid o = {0}; return handler(&o, ptr, arg, req); }
extern uint32_t g_test_uid;
static inline uint32_t kauth_cred_get(void) { return g_test_uid; }
static inline uint32_t kauth_cred_getuid(uint32_t c) { return c; }
static inline int sysctl_io_out(struct sysctl_req *req, const void *p, size_t l) {
    if (req->oldptr) {
        if (l > req->oldlen) return ENOMEM;
        memcpy(req->oldptr, p, l);
    }
    req->oldidx += l;
    return 0;
}
#define SYSCTL_OUT(r, p, l) sysctl_io_out((r), (p), (l))
static inline int sysctl_handle_int(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
    (void)oidp; (void)arg2;
    if (req->oldptr) {
        if (req->oldlen < sizeof(int)) return ENOMEM;
        memcpy(req->oldptr, arg1, sizeof(int));
    }
    req->oldidx += sizeof(int);
    if (req->newptr) {
        if (req->newlen != sizeof(int)) return EINVAL;
        memcpy(arg1, req->newptr, sizeof(int));
    }
    return 0;
}
''' + bde_block, encoding='utf-8')

    tu_o = tmp / 'charge_bde_tu.o'
    subprocess.run([args.cc, '-std=c11', *SAN_FLAGS, '-I', str(PACKAGE), '-c', str(tu_c), '-o', str(tu_o)], check=True)

    # 3A: Weak-unlinked (ENOTSUP) verification
    unlinked_main = tmp / 'unlinked_main.c'
    unlinked_main.write_text('''#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
struct sysctl_req { const void *newptr; size_t newlen; void *oldptr; size_t oldlen; size_t oldidx; };
uint32_t g_test_uid = 0;
int test_call_unixnu_charge_auth(struct sysctl_req *req);
int test_call_unixnu_charge_diag(struct sysctl_req *req);
int main(void) {
    int out = -1;
    struct sysctl_req r = {NULL, 0, &out, sizeof(out), 0};
    assert(test_call_unixnu_charge_auth(&r) == ENOTSUP);
    char buf[64] = {0};
    struct sysctl_req rd = {NULL, 0, buf, sizeof(buf), 0};
    assert(test_call_unixnu_charge_diag(&rd) == ENOTSUP);
    return 0;
}
''', encoding='utf-8')
    unlinked_bin = tmp / 'unlinked_bin'
    subprocess.run([args.cc, '-std=c11', *SAN_FLAGS, str(unlinked_main), str(tu_o), '-o', str(unlinked_bin)], check=True)
    subprocess.run([str(unlinked_bin)], check=True)

    # 3B: Linked GET/SET/EPERM/EINVAL/ENOENT + BootLog [charge policy] row check
    linked_main = tmp / 'linked_main.c'
    linked_main.write_text('''#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "ShengChargePolicy.h"
struct sysctl_req { const void *newptr; size_t newlen; void *oldptr; size_t oldlen; size_t oldidx; };
uint32_t g_test_uid = 0;
static int g_ready = 0;
static int g_mode = SHENG_CHARGE_AUTH_AUTO;
int test_call_unixnu_charge_auth(struct sysctl_req *req);
int test_call_unixnu_charge_diag(struct sysctl_req *req);

int sheng_charge_auth_control(int set, int value) {
    if (!g_ready) return -1;
    if (!set) return g_mode;
    if (!sheng_charge_mode_valid(value)) return -22;
    g_mode = value;
    return value;
}
size_t sheng_charge_diag_export(char *buf, size_t cap) {
    if (!g_ready) return 0;
    ShengChargeDiagSnapshot s;
    memset(&s, 0, sizeof s);
    s.mode = (uint32_t)g_mode;
    s.auth_state = 16;
    s.generation = 2;
    s.effective_online = 1;
    s.effective_type = 8;
    s.gauge_verified = 3;
    s.adapter_verified = 1;
    s.host_ready = -95;
    s.host_fallbacks = 1;
    s.svid = 0x2717;
    s.adapter_id = 0x12345678;
    s.apdo_max_w = 120;
    s.power_max_w = 120;
    s.pump1_ok = 1;
    s.pump2_ok = 1;
    s.bus_mv = 17500;
    s.bus_ma_total = 6000;
    return sheng_charge_format_diag(&s, buf, cap);
}
int main(void) {
    int out = -1;
    struct sysctl_req r0 = {NULL, 0, &out, sizeof(out), 0};
    assert(test_call_unixnu_charge_auth(&r0) == ENOENT);
    char text[SHENG_CHARGE_DIAG_CAP];
    struct sysctl_req d0 = {NULL, 0, text, sizeof(text), 0};
    assert(test_call_unixnu_charge_diag(&d0) == ENOENT);

    g_ready = 1;
    struct sysctl_req rget = {NULL, 0, &out, sizeof(out), 0};
    assert(test_call_unixnu_charge_auth(&rget) == 0 && out == 1);

    /* Non-root write must fail with EPERM. */
    g_test_uid = 501;
    int want = 2;
    struct sysctl_req rperm = {&want, sizeof(want), &out, sizeof(out), 0};
    assert(test_call_unixnu_charge_auth(&rperm) == EPERM && g_mode == 1);

    /* Root valid write 0..2 and invalid write EINVAL. */
    g_test_uid = 0;
    struct sysctl_req rset2 = {&want, sizeof(want), &out, sizeof(out), 0};
    assert(test_call_unixnu_charge_auth(&rset2) == 0 && g_mode == 2);
    int bad = 3;
    struct sysctl_req rbad = {&bad, sizeof(bad), &out, sizeof(out), 0};
    assert(test_call_unixnu_charge_auth(&rbad) == EINVAL && g_mode == 2);

    memset(text, 0, sizeof(text));
    struct sysctl_req dget = {NULL, 0, text, sizeof(text), 0};
    assert(test_call_unixnu_charge_diag(&dget) == 0);
    assert(dget.oldidx == strlen(text) + 1);
    assert(strstr(text, "mode=strict(2)") != NULL &&
           strstr(text, "pd=0x2717/0x12345678(pdo2=0x0)") != NULL &&
           strstr(text, "guard=ok(") != NULL);

    char crow[352];
    snprintf(crow, sizeof(crow), "[charge policy] %s", text);
    assert(strncmp(crow, "[charge policy] mode=strict(2)", 30) == 0);
    puts("PASS BootDiagExport & BootLog charge-policy TU checks: 14 checks");
    return 0;
}
''', encoding='utf-8')
    linked_bin = tmp / 'linked_bin'
    subprocess.run([args.cc, '-std=c11', *SAN_FLAGS, '-I', str(PACKAGE), str(linked_main), str(tu_o), '-o', str(linked_bin)], check=True)
    subprocess.run([str(linked_bin)], check=True)

    # Phase 4: Cross-architecture freestanding arm64 Mach-O compile check when clang is available
    clang = shutil.which('clang')
    if clang and 'clang' in Path(args.cc).name:
        probe_c = tmp / 'freestanding_probe.c'
        probe_c.write_text('''#include "ShengChargeAuth.h"
#include "ShengChargePolicy.h"
size_t probe_charge_policy(const ShengChargeDiagSnapshot *s, char *b, size_t c) {
    return sheng_charge_format_diag(s, b, c);
}
''', encoding='utf-8')
        for target in ('arm64-apple-macos27.0', 'arm64-apple-ios27.0'):
            for src, obj_name in ((PACKAGE / 'ShengChargeAuth.c', f'auth_{target}.o'),
                                  (PACKAGE / 'ShengBattmgr.c', f'battmgr_{target}.o'),
                                  (probe_c, f'policy_{target}.o')):
                obj = tmp / obj_name
                subprocess.run([
                    clang, '--target=' + target, '-std=c11',
                    '-ffreestanding', '-nostdinc', '-mgeneral-regs-only',
                    '-isystem', str(Path(subprocess.check_output([clang, '-print-resource-dir'], text=True).strip()) / 'include'),
                    '-I', str(PACKAGE), '-Wall', '-Wextra', '-Werror', '-Os',
                    '-c', str(src), '-o', str(obj)
                ], check=True)
                magic = int.from_bytes(obj.read_bytes()[:4], 'little')
                assert magic == 0xfeedfacf, f'Expected 64-bit Mach-O magic 0xfeedfacf, got {magic:#x}'
        print('PASS freestanding arm64-apple-macos27.0 & arm64-apple-ios27.0 Mach-O (-mgeneral-regs-only): 6 objects')

        clangxx = shutil.which('clang++')
        linux_charge = PACKAGE / 'linux-log/charge.cpp'
        if clangxx and linux_charge.is_file():
            sha_dir = ROOT.parent / 'UniXNU/drivers/Adreno740'
            inc_dir = sha_dir if (sha_dir / 'NativeAdrenoSha256.h').is_file() else tmp
            if inc_dir == tmp:
                (tmp / 'NativeAdrenoSha256.h').write_text(
                    '#include <stddef.h>\n#include <stdint.h>\n'
                    'struct NativeAdrenoSha256 { static void hash(const void *, size_t, uint8_t[32]); };\n',
                    encoding='utf-8')
            elf_obj = tmp / 'linux_charge_aarch64.o'
            subprocess.run([
                clangxx, '--target=aarch64-linux-gnu', '-std=c++17',
                '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-fno-pie',
                '-nostdinc', '-fno-exceptions', '-fno-rtti',
                '-isystem', str(Path(subprocess.check_output([clang, '-print-resource-dir'], text=True).strip()) / 'include'),
                '-I', str(inc_dir), '-I', str(PACKAGE), '-I', str(PACKAGE / 'linux-log'),
                '-Wall', '-Wextra', '-Werror', '-Os',
                '-c', str(linux_charge), '-o', str(elf_obj)
            ], check=True)
            assert elf_obj.read_bytes()[:4] == b'\x7fELF', 'Expected ELF64 object for aarch64-linux-gnu charge.cpp'
            print('PASS freestanding aarch64-linux-gnu ELF64 compile of linux-log/charge.cpp')

    # Phase 5: Battery manager regression suite
    env = dict(os.environ)
    subprocess.run([sys.executable, str(ROOT / 'scripts/check-battery-host.py')], env=env, check=True)
