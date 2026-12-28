#!/usr/bin/env python3
"""Host tests of the panel's 60 Hz mode: package/ShengPanelRate.h with package/tests/panel_rate_host.c, then the wiring that keeps the
switch apart from flips and standby and off without its boot argument."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'


def fail(message):
    raise SystemExit(f'FAIL: {message}')


def body(source, start):
    at = source.index(start)
    return source[at:source.index('\n}\n', at)]


with tempfile.TemporaryDirectory() as tmp:
    for compiler, extra in (('cc', ['-std=c11']), ('c++', ['-x', 'c++', '-std=c++17'])):
        exe = Path(tmp) / f'panel-rate-host-{compiler}'
        subprocess.run([compiler, *extra, '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                        str(PACKAGE / 'tests/panel_rate_host.c'), '-o', str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(result.stderr)
        if result.returncode != 0:
            fail(f'panel rate host tests ({compiler})')
        print(f'{compiler}: {result.stdout.strip()}')

rate = (PACKAGE / 'ShengPanelRate.cpp').read_text()
probe = body(rate, 'extern "C" void sheng_panel_rate_probe(')
if not probe.index('PE_parse_boot_argn("panel-hz"') < probe.index('return;') < probe.index('IOMallocZero'):
    fail('without panel-hz nothing may be allocated')
if 'vsync != 60' not in probe:
    fail('panel-hz needs clients paced at 60 Hz')
if 'return g ? g->flips : nullptr;' not in rate:
    fail('without panel-hz a flip must take no lock')

standby = (PACKAGE / 'ShengDisplayStandby.cpp').read_text()
live = body(standby, 'extern "C" int sheng_display_live_enter(')
for marker in ('SHENG_DISP_STATE_AWAKE', '!st->clocksGated', '!st->inSystemSleep', 'sheng_system_sleeping', 'sheng_disp_mmio_clocks_ready',
               'SHENG_DISP_CC_MDP_CBCR'):
    if marker not in live:
        fail(f'sheng_display_live_enter() does not check {marker}')
for name in ('extern "C" void sheng_display_standby_wake_async(', 'extern "C" void sheng_ext_vblank_enable(', 'void standbyWorkerThread('):
    if 'sheng_panel_rate_recheck();' not in body(standby, name):
        fail(f'{name} does not have the panel rate checked again')
if 'sheng_panel_rate_probe();' not in body(standby, 'extern "C" void sheng_display_standby_probe('):
    fail('the panel rate probe does not run')

backend = (PACKAGE / 'ShengDpu9Backend.cpp').read_text()
flushes = ('sm8550_dpu9::kCtlFlush, ', 'programCtl0Mixers(')   # a write of the register, and the function that ends in one
held = [body(backend, name) for name in ('static bool dpu9Present(', 'static bool dpu9Blank(')]
for text in held:
    if 'FlipHold hold;' not in text or text.index('FlipHold hold;') > min(text.index(f) for f in flushes if f in text):
        fail(f'{text.splitlines()[0]} programs CTL 0 without holding off a rate switch')
mixers = body(backend, 'static void programCtl0Mixers(')
for flush in flushes:
    if backend.count(flush) != sum(text.count(flush) for text in (*held, mixers)):
        fail('something else than a flip or a blank flushes CTL 0')

export = (PACKAGE / 'BootDiagExport.c').read_text()
if 'unixnu_panel_hz, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,' not in export:
    fail('kern.unixnu_panel_hz must be root-only')
builder = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
for marker in ("('ShengPanelRate', ())", "'ShengPanelRate.cpp', 'ShengPanelRate.h'"):
    if marker not in builder:
        fail(f'build-gop-legacy-display-27.py missing {marker}')
print('PASS: panel rate host tests and wiring')
