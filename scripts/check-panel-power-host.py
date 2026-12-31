#!/usr/bin/env python3
"""Host tests of the panel's power across sleep (HANDOFF TODO-3.3): package/ShengPanelPower.h and package/ShengDscPps.h with
package/tests/panel_power_host.c, then the wiring: ShengPanelPower.cpp is the only file that drives the rails and the reset, and
ShengDisplayStandby.cpp powers the panel up before its sleep-out (scripts/check-display-standby-host.py keeps Stages 1A-1D's files off
the bias)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory() as tmp:
    for compiler, std in (('cc', '-std=c11'), ('c++', '-std=c++17')):
        exe = Path(tmp) / f'panel-power-host-{compiler}'
        source = PACKAGE / 'tests/panel_power_host.c'
        args = [compiler, std, '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined']
        if compiler == 'c++':
            args += ['-x', 'c++']
        subprocess.run(args + [str(source), '-o', str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(result.stderr)
        if result.returncode != 0:
            raise SystemExit(f'FAIL: panel power host tests ({compiler})')
        print(f'{compiler}: {result.stdout.strip()}')


def fail(message):
    raise SystemExit(f'FAIL: {message}')


power = (PACKAGE / 'ShengPanelPower.cpp').read_text()
for marker in ('ShengPanelPower.h', 'sheng_panel_power_plan', 'sheng_panel_pin_is_output', 'sheng_nt36532e_pps',
               'sheng_nt36532e_dsc_regs', 'sheng_dsi_pack_packet',
               'sheng_nt36532e_pre_pps', 'sheng_nt36532e_post_pps', 'SHENG_PANEL_AVDD_GPIO', 'SHENG_PANEL_AVEE_GPIO',
               'SHENG_PANEL_RESET_GPIO', 'volatile uint32_t sheng_panel_bias_sleep = SHENG_PANEL_BIAS_SLEEP;',
               'if (!sheng_panel_bias_cut(control, system_sleep)) return 0;', 'if (setUp() != 0) return 0;',
               'ShengPanelStateUninited', 'sheng_panel_state_after_on', 'sheng_panel_power_needs_init',
               'sheng_panel_power_off_abortable', 'sheng_panel_power_on_abortable', 'SHENG_PANEL_ERR_ABORTED'):
    if marker not in power:
        fail(f'ShengPanelPower.cpp missing {marker!r}')

standby = (PACKAGE / 'ShengDisplayStandby.cpp').read_text()
for marker in ('sendDualDsiPacket', 'sheng_panel_power_off', 'sheng_panel_power_on(panelSend',
               'sheng_panel_power_wanted', 'sheng_panel_power_needs_init'):
    if marker not in standby:
        fail(f'ShengDisplayStandby.cpp missing {marker!r}')
for forbidden in ('TLMM_BASE', '0x09', 'LCD_BIAS', 'SHENG_PANEL_AVDD_GPIO', 'SHENG_PANEL_RESET_GPIO'):
    if forbidden in standby:
        fail(f'ShengDisplayStandby.cpp must leave the rails and the reset to ShengPanelPower.cpp ({forbidden!r})')
exit_fn = standby[standby.index('bool executeExitStandby('):]
exit_fn = exit_fn[:exit_fn.index('\n}\n')]
if not exit_fn.index('sheng_panel_power_on') < exit_fn.index('SHENG_MIPI_DCS_EXIT_SLEEP_MODE'):
    fail('the cold power-up must come before the sleep-out')
enter_fn = standby[standby.index('bool executeEnterStandby('):]
enter_fn = enter_fn[:enter_fn.index('\n}\n')]
if not enter_fn.index('SHENG_MIPI_DCS_ENTER_SLEEP_MODE') < enter_fn.index('sheng_panel_power_off'):
    fail('the bias may only go off after SLEEP_IN')

export = (PACKAGE / 'BootDiagExport.c').read_text()
for marker in ('unixnu_panel_bias_sleep', 'sheng_panel_power_control', '[panel power]'):
    if marker not in export:
        fail(f'BootDiagExport.c missing {marker!r}')
if 'unixnu_panel_bias_sleep, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,' not in export:
    fail('kern.unixnu_panel_bias_sleep must be root-only RW (no CTLFLAG_ANYBODY)')
builder = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
if "('ShengPanelPower', ())" not in builder:
    fail('build-gop-legacy-display-27.py does not build ShengPanelPower.cpp')
print('panel power wiring: PASS')

# Host test for real ShengPanelPower.cpp abort boundaries, half-rail electrical safety, and packet failure isolation.
with tempfile.TemporaryDirectory() as tmp:
    inc = Path(tmp) / 'panel-power-abort.inc'
    s_start = power.index('struct PanelPower {')
    s_end = power.index('int setUp() {')
    e_start = power.index('extern "C" int sheng_panel_power_is_off(void)')
    inc.write_text((power[s_start:s_end] + '\n' + power[e_start:]).replace(
        '__asm__ volatile("dsb sy" ::: "memory");', '__atomic_thread_fence(__ATOMIC_SEQ_CST);'))
    driver = Path(tmp) / 'panel_power_abort_host.cpp'
    driver.write_text(r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "ShengPanelPower.h"
static unsigned gChecks = 0;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "panel_abort:%d: FAILED: %s\n", __LINE__, #x); exit(1); } ++gChecks; } while (0)
using IOMemoryMap = void;
static uint64_t gNowMs = 0;
static unsigned gSleeps = 0, gSends = 0, gAbortAfterSleeps = 9999, gAbortAfterSends = 9999;
static unsigned gFailOnSend = 0;
static bool gAbortNow = false;
static uint32_t gPinRegs[3][2] = {};
static uint64_t mach_absolute_time(void) { return gNowMs * 1000000ull; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *ns) { *ns = a; }
static void IOSleep(unsigned ms) { gNowMs += ms; ++gSleeps; }
static void IODelay(unsigned) {}
#include "panel-power-abort.inc"
static int abortCb(void *) {
    return (gAbortNow || gSleeps >= gAbortAfterSleeps || gSends >= gAbortAfterSends) ? 1 : 0;
}
static int sendCb(void *, const uint8_t *, uint32_t) {
    ++gSends;
    if (gFailOnSend && gSends == gFailOnSend) return -1;
    if (gSends >= gAbortAfterSends) gAbortNow = true;
    return 0;
}
static void resetHarness(PanelPower &p, int state, uint32_t avdd, uint32_t avee, uint32_t rst) {
    p = PanelPower{};
    for (unsigned i = 0; i < 3; ++i) p.va[i] = reinterpret_cast<uintptr_t>(gPinRegs[i]);
    p.ready = true;
    p.state = state;
    gPinRegs[0][1] = avdd;
    gPinRegs[1][1] = avee;
    gPinRegs[2][1] = rst;
    gNowMs = 0u;
    gSleeps = 0u;
    gSends = 0u;
    gAbortAfterSleeps = 9999u;
    gAbortAfterSends = 9999u;
    gFailOnSend = 0u;
    gAbortNow = false;
    gPanel = &p;
}
int main() {
    PanelPower p{};
    const unsigned kTotalPackets = SHENG_NT36532E_PRE_PPS + 3u + SHENG_NT36532E_POST_PPS;

    // 1. Pre-entry abort on power_off leaves Ready untouched and performs zero GPIO writes.
    resetHarness(p, ShengPanelStateReady, 2u, 2u, 2u);
    gAbortNow = true;
    CHECK(sheng_panel_power_off_abortable(abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(p.state == ShengPanelStateReady && gPinRegs[0][1] == 2u && gPinRegs[1][1] == 2u && gPinRegs[2][1] == 2u);
    CHECK(gSleeps == 0u && p.stats[0] == 0u);

    // 2. Pre-entry abort on power_on leaves Off untouched and performs zero GPIO writes.
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0u);
    gAbortNow = true;
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(p.state == ShengPanelStateOff && gPinRegs[0][1] == 0u && gPinRegs[1][1] == 0u && gPinRegs[2][1] == 0u);
    CHECK(gSleeps == 0u && gSends == 0u);

    // 3. Abort in power_off after Reset=0 (before AVEE=0): both rails stay on, state becomes Uninited.
    resetHarness(p, ShengPanelStateReady, 2u, 2u, 2u);
    gAbortAfterSleeps = 1u;
    CHECK(sheng_panel_power_off_abortable(abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gSleeps == 1u && gPinRegs[2][1] == 0u && gPinRegs[1][1] == 2u && gPinRegs[0][1] == 2u);
    CHECK(p.state == ShengPanelStateUninited && !sheng_panel_power_is_off() && sheng_panel_power_needs_init());
    CHECK(p.stats[0] == 0u);

    // 4. Abort in power_off after AVEE=0 (before AVDD=0): completes bounded 1 ms + AVDD=0 -> Off (no half-energized rail).
    resetHarness(p, ShengPanelStateReady, 2u, 2u, 2u);
    gAbortAfterSleeps = 2u;
    CHECK(sheng_panel_power_off_abortable(abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gSleeps == 2u && gNowMs == 2u && gPinRegs[2][1] == 0u && gPinRegs[1][1] == 0u && gPinRegs[0][1] == 0u);
    CHECK(p.state == ShengPanelStateOff && sheng_panel_power_is_off() && p.stats[0] == 1u);

    // 5. Abort in power_on from Off after AVDD=1 (before AVEE=1): rolls AVDD=0 back off -> Off (no half-energized rail).
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0u);
    gAbortAfterSleeps = 1u;
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gSleeps == 1u && gPinRegs[0][1] == 0u && gPinRegs[1][1] == 0u && gPinRegs[2][1] == 0u);
    CHECK(p.state == ShengPanelStateOff && sheng_panel_power_is_off() && gSends == 0u);

    // 6. Abort in power_on from Uninited after AVDD=1 (rails already on): must NOT cut AVDD alone while AVEE=1.
    resetHarness(p, ShengPanelStateUninited, 2u, 2u, 0u);
    gAbortAfterSleeps = 1u;
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gPinRegs[0][1] == 2u && gPinRegs[1][1] == 2u && p.state == ShengPanelStateUninited && gSends == 0u);

    // 7. Abort mid-first-10ms-reset-delay (after AVDD=1, AVEE=1, Reset=0, first 5ms chunk): 0 packets, Uninited.
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0xdeadbeefu);
    gAbortAfterSleeps = 3u;
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gSleeps == 3u && gNowMs == 7u && gSends == 0u && p.state == ShengPanelStateUninited);
    CHECK(gPinRegs[0][1] == 2u && gPinRegs[1][1] == 2u && gPinRegs[2][1] == 0u);

    // 8. Abort mid-packet transmission (after 5 packets): stops immediately, Uninited, returns SHENG_PANEL_ERR_ABORTED.
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0u);
    gAbortAfterSends = 5u;
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gSends == 5u && p.state == ShengPanelStateUninited && p.stats[2] == 0u && p.stats[3] == 0u);

    // 9. Packet 2 send failure (without abort): returns -2 (distinct from SHENG_PANEL_ERR_ABORTED) and logs stats[3]/[4].
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0u);
    gFailOnSend = 2u;
    const int failRc = sheng_panel_power_on_abortable(sendCb, abortCb, nullptr);
    CHECK(failRc == -2 && failRc != SHENG_PANEL_ERR_ABORTED);
    CHECK(gSends == 2u && p.state == ShengPanelStateUninited && p.stats[3] == 1u && p.stats[4] == 2u && p.stats[2] == 0u);

    // 10. Cancellation arriving during the final post-PPS packet must NOT commit Ready.
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0u);
    gAbortAfterSends = kTotalPackets;
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == SHENG_PANEL_ERR_ABORTED);
    CHECK(gSends == kTotalPackets && p.state == ShengPanelStateUninited && p.stats[2] == 0u && p.stats[3] == 0u);

    // 11. Un-aborted full power-on commits Ready and increments stats[2].
    resetHarness(p, ShengPanelStateOff, 0u, 0u, 0u);
    CHECK(sheng_panel_power_on_abortable(sendCb, abortCb, nullptr) == 0);
    CHECK(gSends == kTotalPackets && p.state == ShengPanelStateReady && !sheng_panel_power_needs_init());
    CHECK(p.stats[1] == 1u && p.stats[2] == 1u && p.stats[3] == 0u);

    printf("panel power abort host: %u checks PASS\n", gChecks);
    return 0;
}
''')
    exe = Path(tmp) / 'panel-power-abort-host'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(tmp), '-I', str(PACKAGE),
                    str(driver), '-o', str(exe)], check=True)
    res = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stderr.write(res.stderr)
    if res.returncode != 0:
        fail('panel power abort host test')
    print(res.stdout.strip())
