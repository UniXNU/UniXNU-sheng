#!/usr/bin/env python3
"""Host ASan/UBSan verification for AksDiagExport.h, KeyStoreProbe telemetry/policy, and board.toml aks-sls."""
import subprocess
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'


def main() -> None:
    # Verify A1 invariant in board.toml: device-level aks-sls=3 stays intact on both base and macOS 27.3 override,
    # and kernel_args remains within the 1000-byte bootloader limit.
    board = tomllib.loads((ROOT / 'board.toml').read_text())
    base_tokens = board['payload']['kernel_args']
    macos_tokens = board['os_overrides']['macos-27.3-26C5035r']['payload']['kernel_args']
    macos_joined = ' '.join(macos_tokens)
    assert 'aks=1' in base_tokens and 'aks-sls=3' in base_tokens, base_tokens
    assert 'aks=1' in macos_tokens and 'aks-sls=3' in macos_tokens, macos_tokens
    assert 'acm_fastsim' not in macos_joined, macos_joined
    assert len(macos_joined.encode('utf-8')) <= 1000, len(macos_joined.encode('utf-8'))

    with tempfile.TemporaryDirectory(prefix='sheng-aks-diag-') as tmp_s:
        tmp = Path(tmp_s)

        # 1. Formatter & bounds test on AksDiagExport.h
        diag_c = tmp / 'aks_diag_test.c'
        diag_bin = tmp / 'aks_diag_test'
        diag_c.write_text(r'''
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "AksDiagExport.h"

static void check_bounded(const struct sheng_aks_diag *d, size_t cap) {
    char *buf = (char *)malloc(cap ? cap : 1);
    assert(buf != NULL);
    if (cap) memset(buf, 0x5a, cap);
    size_t n = sheng_aks_diag_text(d, buf, cap);
    if (cap < 2) {
        assert(n == 0);
        if (cap == 1) assert(buf[0] == '\0');
    } else {
        assert(n > 0 && n < cap);
        assert(strlen(buf) == n);
        assert(buf[n] == '\0');
        assert(buf[n - 1] == '\n');
    }
    free(buf);
}

int main(void) {
    char out[SHENG_AKS_DIAG_TEXT];
    memset(out, 0x7f, sizeof(out));

    /* Empty / missing state formats cleanly with "none". */
    size_t n = sheng_aks_diag_text(NULL, out, sizeof(out));
    const char *empty_expected =
        "enabled=0 stage=0 lock_state=0 per_user_not_found=0 opens=0 refused_opens=0 "
        "calls=0 user_calls=0 overflow_calls=0 last_overflow_sel=0x0\n"
        "selectors: none\n"
        "recent: none\n";
    assert(n == strlen(empty_expected));
    assert(strcmp(out, empty_expected) == 0);

    /* Realistic A1+ telemetry: device -3 returns 0x0, user -501 returns 0xe00002f0 on 17/35, 42 unsupported. */
    struct sheng_aks_diag sample;
    memset(&sample, 0, sizeof(sample));
    sample.enabled = 1;
    sample.stage = 3;
    sample.lock_state = 3;
    sample.per_user_not_found = 1;
    sample.opens = 5;
    sample.refused_opens = 0;
    sample.calls = 15;
    sample.user_calls = 3;
    sample.overflow_calls = 1;
    sample.last_overflow_sel = 0x3e8;
    sample.count[0] = 5; sample.last_rc[0] = 0;
    sample.count[10] = 6; sample.last_rc[10] = 0;
    sample.count[17] = 3; sample.last_rc[17] = (int32_t)0xe00002f0u;
    sample.user_count[17] = 2; sample.last_user_rc[17] = (int32_t)0xe00002f0u;
    sample.count[42] = 1; sample.last_rc[42] = (int32_t)0xe00002c7u;
    sample.user_count[42] = 1; sample.last_user_rc[42] = (int32_t)0xe00002c7u;
    sample.ring_seq = 3;
    sample.ring[0] = (struct sheng_aks_ring_entry){1, 312, 0, 0, 0, 0};
    sample.ring[1] = (struct sheng_aks_ring_entry){2, 418, 17, 1, -3, 0};
    sample.ring[2] = (struct sheng_aks_ring_entry){3, 418, 17, 1, -501, (int32_t)0xe00002f0u};

    n = sheng_aks_diag_text(&sample, out, sizeof(out));
    const char *sample_expected =
        "enabled=1 stage=3 lock_state=3 per_user_not_found=1 opens=5 refused_opens=0 "
        "calls=15 user_calls=3 overflow_calls=1 last_overflow_sel=0x3e8\n"
        "selectors: 0:5:0x0 10:6:0x0 17:3:0xe00002f0/u2:0xe00002f0 42:1:0xe00002c7/u1:0xe00002c7\n"
        "recent: 1:pid=312:sel=0:in=none:rc=0x0 2:pid=418:sel=17:in=-3:rc=0x0 3:pid=418:sel=17:in=-501:rc=0xe00002f0\n";
    assert(n == strlen(sample_expected));
    assert(strcmp(out, sample_expected) == 0);

    /* Worst-case full table (all 256 selectors + wrapped 32-entry ring with INT32_MIN) fits in SHENG_AKS_DIAG_TEXT. */
    struct sheng_aks_diag busy;
    memset(&busy, 0, sizeof(busy));
    busy.enabled = 1; busy.stage = 3; busy.lock_state = 7; busy.per_user_not_found = 1;
    busy.opens = 0xffffffffu; busy.refused_opens = 0xffffffffu;
    busy.calls = 0xffffffffu; busy.user_calls = 0xffffffffu;
    busy.overflow_calls = 0xffffffffu; busy.last_overflow_sel = 0xffffffffu;
    for (unsigned s = 0; s < SHENG_AKS_DIAG_SELECTORS; ++s) {
        busy.count[s] = 0xffffffffu;
        busy.last_rc[s] = (int32_t)0xe00002f0u;
        busy.user_count[s] = 0xffffffffu;
        busy.last_user_rc[s] = (int32_t)0xe00002c7u;
    }
    busy.ring_seq = 50;
    for (unsigned i = 0; i < SHENG_AKS_DIAG_RING; ++i) {
        uint32_t seq = 50u - SHENG_AKS_DIAG_RING + 1u + i;
        busy.ring[(seq - 1u) & (SHENG_AKS_DIAG_RING - 1u)] =
            (struct sheng_aks_ring_entry){seq, 99999, 255, 1, INT32_MIN, (int32_t)0xe00002f0u};
    }
    /* Corrupt one slot's seq to simulate an in-flight concurrent overwrite; formatter must skip it cleanly. */
    busy.ring[(19u - 1u) & (SHENG_AKS_DIAG_RING - 1u)].seq = 999u;

    n = sheng_aks_diag_text(&busy, out, sizeof(out));
    assert(n > 0 && n + 1 < sizeof(out));
    assert(strstr(out, " 255:4294967295:0xe00002f0/u4294967295:0xe00002c7\n") != NULL);
    assert(strstr(out, " 19:pid=") == NULL);
    assert(strstr(out, " 20:pid=99999:sel=255:in=-2147483648:rc=0xe00002f0") != NULL);
    assert(strstr(out, " 50:pid=99999:sel=255:in=-2147483648:rc=0xe00002f0\n") != NULL);

    /* Sequence near UINT32_MAX terminates cleanly without wraparound loop. */
    struct sheng_aks_diag maxseq;
    memset(&maxseq, 0, sizeof(maxseq));
    maxseq.ring_seq = 0xffffffffu;
    maxseq.ring[(0xffffffffu - 1u) & (SHENG_AKS_DIAG_RING - 1u)] =
        (struct sheng_aks_ring_entry){0xffffffffu, 42, 17, 1, -501, 0};
    n = sheng_aks_diag_text(&maxseq, out, sizeof(out));
    assert(n > 0 && strstr(out, " 4294967295:pid=42:sel=17:in=-501:rc=0x0\n") != NULL);

    const size_t caps[] = {0, 1, 2, 3, 16, 64, 256, 1024, SHENG_AKS_DIAG_TEXT};
    for (unsigned i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) {
        check_bounded(&busy, caps[i]);
    }
    assert(sheng_aks_diag_text(&busy, NULL, 128) == 0);
    return 0;
}
''')
        subprocess.run(
            ['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
             '-fsanitize=address,undefined', '-I', str(PACKAGE),
             str(diag_c), '-o', str(diag_bin)],
            check=True, timeout=45,
        )
        subprocess.run([str(diag_bin)], check=True, timeout=15)

        # 2. Compile & exercise KeyStoreProbe.cpp callbacks and boot-arg policy on both macOS and iPadOS targets.
        for osx_flag in (1, 0):
            probe_cpp = tmp / f'keystore_probe_test_{osx_flag}.cpp'
            probe_bin = tmp / f'keystore_probe_test_{osx_flag}'
            (tmp / 'IOKit').mkdir(exist_ok=True)
            (tmp / 'libkern/c++').mkdir(parents=True, exist_ok=True)
            (tmp / 'pexpert').mkdir(exist_ok=True)
            (tmp / 'mach').mkdir(exist_ok=True)

            (tmp / 'IOKit/IOService.h').write_text(r'''
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnError = -1;
constexpr IOReturn kIOReturnNoDevice = -2;
constexpr IOReturn kIOReturnNotPermitted = -3;
class OSMetaClass {
public:
    uint32_t getClassSize() const { return 64; }
    static const OSMetaClass *getMetaClassWithName(const class OSSymbol *) { return nullptr; }
    static void *preModLoad(const char *) { return nullptr; }
    static int postModLoad(void *) { return 0; }
};
class OSObject {
public:
    virtual ~OSObject() = default;
    void release() {}
    const OSMetaClass *getMetaClass() const { static OSMetaClass m; return &m; }
};
#define OSSafeReleaseNULL(p) do { (p) = nullptr; } while (0)
#define OSDynamicCast(T, p) static_cast<T *>(p)
class OSDictionary : public OSObject {};
class IORegistryEntry : public OSObject {
public:
    static IORegistryEntry *fromPath(const char *, void *) { return nullptr; }
    OSObject *getProperty(const char *) { return nullptr; }
};
class IOService : public IORegistryEntry {
public:
    bool init() { return true; }
    bool attach(IOService *) { return true; }
    bool start(IOService *) { return true; }
    void detach(IOService *) {}
    static IOService *getResourceService() { return nullptr; }
    static OSDictionary *serviceMatching(const char *) { return nullptr; }
    static IOService *waitForMatchingService(OSDictionary *, uint64_t) { return nullptr; }
};
''')
            (tmp / 'IOKit/IODeviceTreeSupport.h').write_text('#pragma once\nstatic void *gIODTPlane = nullptr;\n')
            (tmp / 'libkern/c++/OSKext.h').write_text(r'''
#pragma once
enum { kOSKextExcludeNone = 0 };
class OSKext {
public:
    static int loadKextWithIdentifier(const char *, bool, bool, int, int, void *) { return -1; }
};
''')
            (tmp / 'libkern/c++/OSData.h').write_text(r'''
#pragma once
#include <IOKit/IOService.h>
class OSData : public OSObject {
public:
    unsigned getLength() const { return 0; }
    const void *getBytesNoCopy() const { return nullptr; }
};
''')
            (tmp / 'libkern/c++/OSSymbol.h').write_text(r'''
#pragma once
#include <IOKit/IOService.h>
class OSSymbol : public OSObject {
public:
    static const OSSymbol *withCString(const char *) { return nullptr; }
};
''')
            (tmp / 'pexpert/pexpert.h').write_text(r'''
#pragma once
#include <cstddef>
extern "C" bool PE_parse_boot_argn(const char *name, void *arg, int max_len);
''')
            (tmp / 'mach/kmod.h').write_text('#pragma once\ntypedef struct { const char *name; } kmod_info_t;\n')

            probe_cpp.write_text(r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <mach/kmod.h>
#include "AksDiagExport.h"

extern "C" {
kmod_info_t g_kernel_kmod_info = {"kern"};
char boot_progress_ext[8][48];
extern volatile uint32_t native_aks_opens, native_aks_calls;
extern volatile uint32_t native_aks_user_calls, native_aks_overflow_calls, native_aks_last_overflow_sel;
extern volatile uint32_t native_aks_sel_count[SHENG_AKS_DIAG_SELECTORS];
extern volatile int32_t native_aks_sel_rc[SHENG_AKS_DIAG_SELECTORS];
extern volatile uint32_t native_aks_user_sel_count[SHENG_AKS_DIAG_SELECTORS];
extern volatile int32_t native_aks_user_sel_rc[SHENG_AKS_DIAG_SELECTORS];
extern volatile uint32_t native_aks_ring_seq;
extern struct sheng_aks_ring_entry native_aks_ring[SHENG_AKS_DIAG_RING];
bool native_aks_state_enabled(void);
uint32_t native_aks_lock_state(void);
int native_aks_per_user_not_found(void);
int native_aks_soft_screen_lock(void);
void native_aks_opened(void);
void native_aks_call(uint32_t selector, int32_t result);
void native_aks_call_detail(uint32_t selector, uint32_t scalar_in_count, uint64_t scalar_in0, int32_t result);
}

static int g_mock_pid = 515;
static bool g_has_aks = true;
static unsigned g_aks_val = 1;
static bool g_has_sls = true;
static unsigned g_sls_val = 3;
static bool g_has_user_nf = false;
static unsigned g_user_nf_val = 0;

extern "C" int proc_selfpid(void) { return g_mock_pid; }
extern "C" unsigned kauth_getuid(void) { return 502; }
extern "C" uint32_t native_aks_caller_uid(void);
extern "C" void stub_keyevents_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" void stub_keyevents_init(void) {}
extern "C" class IOService *native_keyevents_allocate(void) { return nullptr; }
extern "C" bool PE_parse_boot_argn(const char *name, void *arg, int max_len) {
    if (strcmp(name, "aks") == 0 && g_has_aks && max_len >= 4) {
        memcpy(arg, &g_aks_val, 4); return true;
    }
    if (strcmp(name, "aks-sls") == 0 && g_has_sls && max_len >= 4) {
        memcpy(arg, &g_sls_val, 4); return true;
    }
    if (strcmp(name, "aks-user-notfound") == 0 && g_has_user_nf && max_len >= 4) {
        memcpy(arg, &g_user_nf_val, 4); return true;
    }
    return false;
}

int main() {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    assert(native_aks_per_user_not_found() == 1);
    assert(native_aks_soft_screen_lock() == 1);
#else
    assert(native_aks_per_user_not_found() == 0);
    assert(native_aks_soft_screen_lock() == 0);
#endif
    assert(native_aks_state_enabled());
    assert(native_aks_lock_state() == 3);

    native_aks_opened();
    /* Selector 10 (wrap) increments counts but stays out of the 32-entry recent ring so auth events are preserved. */
    for (unsigned i = 0; i < 40; ++i) {
        native_aks_call(10, 0);
        native_aks_call_detail(10, 2, 0, 0);
    }
    assert(native_aks_ring_seq == 0);

    /* Device handle -3 and systemKeychain handle -6 on 17 -> Success (0, non-user); user handle -501 on 17 and 160 -> tracked in 0..255 + ring; 1000 -> overflow. */
    native_aks_call(17, 0);
    native_aks_call_detail(17, 1, static_cast<uint64_t>(static_cast<int64_t>(-3)), 0);

    native_aks_call(17, 0);
    native_aks_call_detail(17, 1, static_cast<uint64_t>(static_cast<int64_t>(-6)), 0);

    g_mock_pid = 602;
    native_aks_call(17, static_cast<int32_t>(0xe00002f0u));
    native_aks_call_detail(17, 1, static_cast<uint64_t>(static_cast<uint32_t>(-501)), static_cast<int32_t>(0xe00002f0u));

    native_aks_call(160, 0);
    native_aks_call_detail(160, 0, 0, 0);

    native_aks_call(1000, static_cast<int32_t>(0xe00002c7u));
    native_aks_call_detail(1000, 1, static_cast<uint64_t>(static_cast<int64_t>(-501)), static_cast<int32_t>(0xe00002c7u));

    assert(native_aks_caller_uid() == 502);
    assert(native_aks_opens == 1);
    assert(native_aks_calls == 45);
    assert(native_aks_user_calls == 2);
    assert(native_aks_overflow_calls == 1);
    assert(native_aks_last_overflow_sel == 1000);
    assert(native_aks_sel_count[10] == 40);
    assert(native_aks_sel_count[17] == 3 && native_aks_user_sel_count[17] == 1);
    assert(native_aks_user_sel_rc[17] == static_cast<int32_t>(0xe00002f0u));
    assert(native_aks_sel_count[160] == 1);
    assert(native_aks_ring_seq == 5);
    assert(native_aks_ring[0].pid == 515 && native_aks_ring[0].selector == 17 && native_aks_ring[0].in0_i32 == -3);
    assert(native_aks_ring[1].pid == 515 && native_aks_ring[1].selector == 17 && native_aks_ring[1].in0_i32 == -6);
    assert(native_aks_ring[2].pid == 602 && native_aks_ring[2].selector == 17 && native_aks_ring[2].in0_i32 == -501);
    assert(native_aks_ring[3].selector == 160 && native_aks_ring[3].in_count == 0);
    assert(native_aks_ring[4].selector == 1000 && native_aks_ring[4].in0_i32 == -501);
    assert(strstr(boot_progress_ext[0], "AKS opens=1 calls=45") == boot_progress_ext[0]);
    assert(strstr(boot_progress_ext[1], "17:3e") != nullptr);
    return 0;
}
''')
            subprocess.run(
                ['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                 '-fsanitize=address,undefined', f'-DXNU_TARGET_OS_OSX={osx_flag}',
                 '-I', str(tmp), '-I', str(PACKAGE),
                 str(probe_cpp), str(PACKAGE / 'KeyStoreProbe.cpp'), '-o', str(probe_bin)],
                check=True, timeout=45,
            )
            subprocess.run([str(probe_bin)], check=True, timeout=15)

        # 3. Verify boot-arg override aks-user-notfound=0 disables macOS default and =1 enables iPadOS override.
        for osx_flag, arg_val, expected in ((1, 0, 0), (0, 1, 1)):
            ov_cpp = tmp / f'keystore_override_{osx_flag}_{arg_val}.cpp'
            ov_bin = tmp / f'keystore_override_{osx_flag}_{arg_val}'
            ov_cpp.write_text(f'''
#include <cassert>
#include <cstring>
#include <mach/kmod.h>
extern "C" {{
kmod_info_t g_kernel_kmod_info = {{"kern"}};
char boot_progress_ext[8][48];
int native_aks_per_user_not_found(void);
int native_aks_soft_screen_lock(void);
int native_aks_keybag_enabled(void);
int native_aks_passcode_reset(void);
int proc_selfpid(void) {{ return 1; }}
unsigned kauth_getuid(void) {{ return 0; }}
void stub_keyevents_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
void stub_keyevents_init(void) {{}}
class IOService *native_keyevents_allocate(void) {{ return nullptr; }}
bool PE_parse_boot_argn(const char *name, void *arg, int max_len) {{
    if ((strcmp(name, "aks-user-notfound") == 0 || strcmp(name, "aks-screen-lock") == 0 ||
         strcmp(name, "aks-keybag") == 0 || strcmp(name, "passcode-reset") == 0) && max_len >= 4) {{
        unsigned v = {arg_val}u;
        memcpy(arg, &v, 4);
        return true;
    }}
    return false;
}}
}}
int main() {{
    assert(native_aks_per_user_not_found() == {expected});
    assert(native_aks_soft_screen_lock() == {expected});
    assert(native_aks_keybag_enabled() == {arg_val});
    assert(native_aks_passcode_reset() == {arg_val});
    return 0;
}}
''')
            subprocess.run(
                ['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                 '-fsanitize=address,undefined', f'-DXNU_TARGET_OS_OSX={osx_flag}',
                 '-I', str(tmp), '-I', str(PACKAGE),
                 str(ov_cpp), str(PACKAGE / 'KeyStoreProbe.cpp'), '-o', str(ov_bin)],
                check=True, timeout=45,
            )
            subprocess.run([str(ov_bin)], check=True, timeout=15)

    print('PASS: AksDiagExport.h formatting/truncation bounds, KeyStoreProbe telemetry/ring/boot-arg policy, and board.toml aks-sls invariants')


if __name__ == '__main__':
    main()
