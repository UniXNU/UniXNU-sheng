#!/usr/bin/env python3
"""Host ASan/UBSan check of the macOS built-in vmm-hide list in package/BootWatchdogPolicy.c.

The kernel (UniXNU macos-vmm-present-proc-filter.patch) reads vmm-hide with PE_parse_boot_arg_str into a 256-byte
buffer and compares each comma-separated name with proc_best_name(). The list must fit whole, hold no space (the boot
arguments are split at spaces), and name ControlCenter, the AirPlay receiver host. When the UniXNU checkout sits next
to this repository, the kernel's own matcher is compiled from the patch and run against the list.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
PATCH = (ROOT.parent / 'UniXNU' / 'profiles' / 'os' / 'macos-27.3-26C5035r' / 'patches' / 'xnu-12377'
         / 'macos-vmm-present-proc-filter.patch')

# Processes the list must keep: the Apple ID, FairPlay, push/IDS/iMessage, AirPlay and Continuity daemons,
# ControlCenter (whose AirPlayReceiverKit refuses to start the receiver while kern.hv_vmm_present reads 1),
# wifip2pd (which rejects all XPC clients for AWDL/AirDrop while kern.hv_vmm_present reads 1), and
# Weather/WeatherWidget (whose VFX.framework disables Tier-2 argument-buffer encoding while kern.hv_vmm_present reads 1), and
# AppleIDSettings/followupd/FollowUpUI/cdpd/cloudd/accountsd (which gate Apple Account settings & follow-ups on kern.hv_vmm_present).
REQUIRED = ('adid', 'fairplayd', 'fairplaydeviceidentityd', 'akd', 'corebrightnessd', 'apsd', 'identityservicesd',
            'imagent', 'AirPlayXPCHelper', 'AirPlayUIAgent', 'sharingd', 'rapportd', 'ControlCenter', 'wifip2pd',
            'Weather', 'WeatherWidget', 'AppleIDSettings', 'followupd', 'FollowUpUI', 'cdpd', 'cloudd', 'accountsd')
# Readers that must keep seeing the virtual machine (AMFI reads the device tree; these read the sysctl).
NOT_HIDDEN = ('WindowServer', 'watchdogd', 'launchd', 'ControlCenterHelper', 'Control', 'AirPlay Receiver', 'wifip2p',
              'WeatherApp', 'WeatherIntents')


def kernel_matcher() -> str | None:
    if not PATCH.is_file():
        return None
    lines = PATCH.read_text().splitlines()
    start = next(i for i, line in enumerate(lines) if line == '+native_vmm_present_hidden_in_list(const char *list, const char *pname)')
    assert lines[start - 1] == '+static bool', 'matcher signature moved in the patch'
    end = next(i for i in range(start, len(lines)) if lines[i] == '+}')
    return '\n'.join(line[1:] for line in lines[start - 1:end + 1]) + '\n'


def c_string_list(names) -> str:
    return ', '.join('"' + n + '"' for n in names)


def main() -> None:
    src = (PACKAGE / 'BootWatchdogPolicy.c').read_text()
    decl = src[src.index('char PE_builtin_boot_args[]'):src.index('static char policy')]

    # Python-side reading of the same source, so a failure names the offending entry.
    joined = ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', decl[:decl.index(';')]))
    value = re.search(r' vmm-hide=(\S*)', joined).group(1)
    names = value.split(',')
    assert len(value) < 256, f'vmm-hide is {len(value)} bytes; the kernel keeps 255'
    assert len(names) == len(set(names)), f'duplicate names in vmm-hide: {names}'
    assert all(0 < len(n) <= 32 for n in names), f'a name is empty or longer than proc_best_name: {names}'
    assert not set(REQUIRED) - set(names), f'vmm-hide misses {sorted(set(REQUIRED) - set(names))}'

    matcher = kernel_matcher()
    with tempfile.TemporaryDirectory(prefix='sheng-vmm-hide-') as tmp_s:
        tmp = Path(tmp_s)
        for osx in (1, 0):
            test_c = tmp / f'vmm_hide_{osx}.c'
            test_bin = tmp / f'vmm_hide_{osx}'
            body = ['#include <assert.h>', '#include <stdbool.h>', '#include <stdio.h>', '#include <string.h>', decl]
            if matcher:
                body.append(matcher)
            body.append(r'''
static const char *const required[] = {REQUIRED};
static const char *const not_hidden[] = {NOT_HIDDEN};
int main(void) {
    assert(sizeof(PE_builtin_boot_args) < 1024);
#if XNU_TARGET_OS_OSX
    const char *arg = strstr(PE_builtin_boot_args, " vmm-hide=");
    assert(arg != NULL && strstr(arg + 1, " vmm-hide=") == NULL);
    arg += strlen(" vmm-hide=");
    size_t len = strcspn(arg, " ");
    /* PE_parse_boot_arg_str(..., 256) keeps 255 bytes and a terminator: the whole list must survive the copy. */
    char kept[256];
    assert(len > 0 && len < sizeof(kept));
    memcpy(kept, arg, len);
    kept[len] = '\0';
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
        const char *hit = strstr(kept, required[i]);
        size_t n = strlen(required[i]);
        while (hit && !((hit == kept || hit[-1] == ',') && (hit[n] == ',' || hit[n] == '\0'))) hit = strstr(hit + 1, required[i]);
        assert(hit != NULL);
#ifdef MATCHER
        assert(native_vmm_present_hidden_in_list(kept, required[i]));
#endif
    }
#ifdef MATCHER
    for (size_t i = 0; i < sizeof(not_hidden) / sizeof(not_hidden[0]); ++i)
        assert(!native_vmm_present_hidden_in_list(kept, not_hidden[i]));
    assert(!native_vmm_present_hidden_in_list(kept, ""));
    assert(!native_vmm_present_hidden_in_list("0", "ControlCenter"));
    assert(!native_vmm_present_hidden_in_list("none", "ControlCenter"));
    assert(!native_vmm_present_hidden_in_list("0", "wifip2pd"));
    assert(!native_vmm_present_hidden_in_list("none", "wifip2pd"));
#endif
    printf("vmm-hide: %zu of 255 bytes\n", len);
#else
    assert(strstr(PE_builtin_boot_args, "vmm-hide") == NULL);
#endif
    return 0;
}
'''.replace('{REQUIRED}', '{' + c_string_list(REQUIRED) + '}').replace('{NOT_HIDDEN}', '{' + c_string_list(NOT_HIDDEN) + '}'))
            test_c.write_text('\n'.join(body))
            cmd = ['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-const-variable', '-O1', '-g',
                   '-fsanitize=address,undefined', '-fno-sanitize-recover=all', f'-DXNU_TARGET_OS_OSX={osx}']
            if matcher:
                cmd.append('-DMATCHER=1')
            subprocess.run(cmd + [str(test_c), '-o', str(test_bin)], check=True, timeout=60)
            subprocess.run([str(test_bin)], check=True, timeout=15)

    where = 'kernel matcher from the UniXNU patch' if matcher else 'no UniXNU checkout beside this one: kernel matcher not run'
    print(f'PASS: macOS vmm-hide has {len(names)} names in {len(value)} of 255 bytes, includes ControlCenter and wifip2pd, '
          f'none longer than 32 bytes, no spaces; iPadOS has none ({where})')


if __name__ == '__main__':
    sys.exit(main())
