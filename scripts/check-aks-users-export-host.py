#!/usr/bin/env python3
"""Host ASan/UBSan verification for AksUsersExport.h: the root-only sysctl behind the users' keybag passcodes."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'

TEST = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct sysctl_req { const void *newptr; size_t newlen; };
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct sysctl_req *req)
static unsigned test_uid;
static int copyin_error, no_memory, live;
static char output[1024];
static size_t output_length;
static unsigned char freed[536];
static int kauth_cred_get(void) { return 0; }
static unsigned kauth_cred_getuid(int cred) { (void)cred; return test_uid; }
static void *IOMallocData(size_t n) { if (no_memory) return NULL; ++live; void *p = malloc(n); memset(p, 0xa5, n); return p; }
static void IOFreeData(void *p, size_t n) { assert(n == sizeof freed); memcpy(freed, p, n); --live; free(p); }
static int SYSCTL_OUT(struct sysctl_req *req, const void *p, size_t n) { (void)req; memcpy(output, p, n); output_length = n; return 0; }
static int SYSCTL_IN(struct sysctl_req *req, void *p, size_t n) {
    memcpy(p, req->newptr, copyin_error ? n / 2 : n);
    return copyin_error;
}
#ifndef __APPLE__
static void memset_s(void *p, size_t cap, int c, size_t n) { (void)cap; memset(p, c, n); }
#endif
#include "AksUsersExport.h"

static struct { unsigned calls; uint32_t op, auth_uid, uid; char auth[257], next[257]; size_t auth_length, next_length; int32_t result; } driver;
static uint32_t list_uids[12]; static size_t list_count; static uint32_t list_pending; static _Bool list_v1;
#ifdef WITH_DRIVER
int32_t native_aks_user_passcode_kernel(uint32_t op, uint32_t auth_uid, const uint8_t *auth, size_t auth_length, uint32_t uid,
                                        const uint8_t *next, size_t next_length) {
    ++driver.calls;
    driver.op = op; driver.auth_uid = auth_uid; driver.uid = uid; driver.auth_length = auth_length; driver.next_length = next_length;
    memcpy(driver.auth, auth, auth_length); memcpy(driver.next, next, next_length);
    return driver.result;
}
size_t native_aks_list_passcode_users_kernel(uint32_t *uids, size_t capacity, uint32_t *pending, _Bool *keeps) {
    assert(capacity == 12);
    memcpy(uids, list_uids, sizeof list_uids); *pending = list_pending; *keeps = list_v1;
    return list_count;
}
#endif

static int call(const void *p, size_t n) {
    struct sysctl_req req = {p, n};
    memset(freed, 0xff, sizeof freed);
    output_length = 0;
    const int error = unixnu_aks_users(NULL, NULL, 0, &req);
    assert(live == 0);
    return error;
}
static struct sheng_aks_users_request request(uint32_t op, const char *auth, const char *next) {
    struct sheng_aks_users_request r = {.magic = SHENG_AKS_USERS_MAGIC, .op = op, .auth_uid = 501, .uid = 502,
                                        .auth_length = (uint32_t)strlen(auth), .next_length = (uint32_t)strlen(next)};
    memcpy(r.auth, auth, strlen(auth)); memcpy(r.next, next, strlen(next));
    return r;
}
static void wiped(void) { for (size_t i = 0; i < sizeof freed; ++i) assert(freed[i] == 0); }

int main(void) {
    struct sheng_aks_users_request r = request(1, "current", "chosen");
#ifndef WITH_DRIVER
    assert(call(NULL, 0) == ENOTSUP && call(&r, sizeof r) == ENOTSUP);
    test_uid = 501;
    assert(call(NULL, 0) == EPERM);
    return 0;
#endif
    // Neither the list nor a change for anyone but root.
    test_uid = 501;
    assert(call(NULL, 0) == EPERM && call(&r, sizeof r) == EPERM && output_length == 0 && driver.calls == 0);
    test_uid = 0;

    // The list.
    list_v1 = 1;
    assert(call(NULL, 0) == 0 && !strcmp(output, "v1=1 users=") && output_length == strlen(output) + 1);
    list_uids[0] = UINT32_MAX; list_uids[1] = 501; list_uids[2] = 502; list_count = 3; list_pending = 4; list_v1 = 0;
    assert(call(NULL, 0) == 0 && !strcmp(output, "v1=0 users=shared,501,502+"));
    for (unsigned i = 0; i < 12; ++i) list_uids[i] = UINT32_MAX - 1;
    list_count = 12; list_pending = UINT32_MAX;
    assert(call(NULL, 0) == 0 && strlen(output) == strlen("v1=0 users=") + 12 * 11 + 11);
    char small[8];
    assert(sheng_aks_users_text(list_uids, 12, 0, 0, small, sizeof small) == 7 && small[7] == 0);

    // A request reaches the keystore unchanged, and its passcodes are wiped before the buffer is freed.
    assert(call(&r, sizeof r) == 0 && driver.calls == 1 && driver.op == 1 && driver.auth_uid == 501 && driver.uid == 502);
    assert(driver.auth_length == 7 && !strcmp(driver.auth, "current") && driver.next_length == 6 && !strcmp(driver.next, "chosen"));
    wiped();
    static const struct { uint32_t result; int error; } results[] = {
        {0, 0}, {0xe00002ce, EAUTH}, {0xe007c008, EAGAIN}, {0xe00002d8, EBUSY}, {0xe00002f0, ENOENT},
        {0xe00002c2, EINVAL}, {0xe00002c7, ENOTSUP}, {0xe00002bc, EIO}, {0xe00002e2, EIO}};
    for (unsigned i = 0; i < sizeof results / sizeof *results; ++i) {
        driver.result = (int32_t)results[i].result;
        assert(call(&r, sizeof r) == results[i].error);
        wiped();
    }
    driver.result = 0;
    for (uint32_t op = 2; op <= 3; ++op) { r = request(op, "p", ""); assert(call(&r, sizeof r) == 0 && driver.op == op); }
    r = request(1, "p", "q"); r.auth_length = r.next_length = 256;
    assert(call(&r, sizeof r) == 0 && driver.auth_length == 256 && driver.next_length == 256);

    // Everything malformed stops before the keystore.
    const unsigned calls = driver.calls;
    const struct sheng_aks_users_request good = request(1, "current", "chosen");
#define REFUSED(change) do { r = good; change; assert(call(&r, sizeof r) == EINVAL); wiped(); } while (0)
    REFUSED(r.magic ^= 1);
    REFUSED(r.op = 0);
    REFUSED(r.op = 4);
    REFUSED(r.auth_length = 0);
    REFUSED(r.auth_length = 257);
    REFUSED(r.next_length = 0);
    REFUSED(r.next_length = 257);
    REFUSED(r.op = 2);
    REFUSED(r.op = 3);
    r = good;
    assert(call(&r, sizeof r - 1) == EINVAL && call(&r, sizeof r + 1) == EINVAL && call(&r, 0) == EINVAL);
    copyin_error = EFAULT;
    assert(call(&r, sizeof r) == EFAULT);
    wiped();
    copyin_error = 0;
    no_memory = 1;
    assert(call(&r, sizeof r) == ENOMEM);
    assert(driver.calls == calls);
    return 0;
}
'''


def main() -> None:
    with tempfile.TemporaryDirectory(prefix='sheng-aks-users-') as directory:
        source = Path(directory) / 'test.c'
        source.write_text(TEST)
        for name, extra in (('driver', ['-DWITH_DRIVER']), ('without', ['-Wl,-undefined,dynamic_lookup'])):
            binary = Path(directory) / name
            subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-variable',
                            '-Wno-unused-function', '-O1', '-g', '-fsanitize=address,undefined', *extra, '-I', str(PACKAGE),
                            str(source), '-o', str(binary)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=30)

    export = (PACKAGE / 'BootDiagExport.c').read_text()
    assert '#include "AksUsersExport.h"' in export
    entry = export[export.index('SYSCTL_PROC(_kern, OID_AUTO, unixnu_aks_users,'):]
    entry = entry[:entry.index(';')]
    assert 'CTLFLAG_RW' in entry and 'CTLFLAG_ANYBODY' not in entry, entry
    probe = (PACKAGE / 'KeyStoreProbe.cpp').read_text()
    assert 'uint32_t native_aks_caller_uid(void) { return kauth_getuid(); }' in probe
    print('PASS: AksUsersExport.h root check, request validation, result codes, wiping and list; caller uid callback')


if __name__ == '__main__':
    main()
