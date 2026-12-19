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
               'SHENG_PANEL_RESET_GPIO', 'volatile uint32_t sheng_panel_bias_sleep;',
               'ShengPanelStateUninited', 'sheng_panel_state_after_on', 'sheng_panel_power_needs_init'):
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
