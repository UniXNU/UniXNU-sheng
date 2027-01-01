#!/usr/bin/env python3
"""Host ASan/UBSan test for kernel-native wide-hysteresis hardware-bypass charge limiter."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

REQUIRED_BATTERY_TOKENS = (
    'ShengChargeHysteresis.h',
    'native_charge_hyst_stats',
    'native_charge_hyst_seq',
    'publishChargeHystStats',
    'commitFullCycleSnapshot',
    'committedSnapValid',
    'soc_policy_valid',
    'SHENG_CH_STATE_INIT',
    'sheng_charge_hyst_init',
    'sheng_charge_hyst_reset_vbus_guard_epoch',
    'vbusInFlightEpoch',
    'sheng_charge_hyst_step',
    'sheng_battmgr_channel_reset',
    'sheng_battmgr_retry_clear',
    'native_usb_stats[43], __ATOMIC_RELAXED) & 0xffffu',
    'sheng_power_read_charge_hyst_target',
    'sheng_power_read_charge_hyst_band',
    'sheng_power_read_charge_full_once',
    'charge-hyst',
    'charge-hyst-band',
    'UnixnuChargeLimitMode',
    'UnixnuChargeHystEnabled',
    'UnixnuChargeHystState',
    'UnixnuChargeHystTarget',
    'UnixnuChargeHystExit',
    'UnixnuChargeHystBypassCmd',
    'UnixnuChargeFullOnce',
)

battery_src = (PACKAGE / 'ShengBattery.cpp').read_text(encoding='utf-8')
missing = [tok for tok in REQUIRED_BATTERY_TOKENS if tok not in battery_src]
if missing:
    raise SystemExit(f'FAIL charge-hysteresis contract: missing {missing} in ShengBattery.cpp')

diag_src = (PACKAGE / 'BootDiagExport.c').read_text(encoding='utf-8')
for tok in ('unixnu_charge_hyst_target', 'unixnu_charge_hyst_band', 'unixnu_charge_full_once',
            'unixnu_charge_hyst_status', 'sheng_charge_hyst_legacy_reqs', 'EBUSY',
            'native_charge_hyst_seq', 'read_charge_hyst_snapshot'):
    if tok not in diag_src:
        raise SystemExit(f'FAIL charge-hysteresis contract: missing {tok} in BootDiagExport.c')

policy_src = (PACKAGE / 'ShengPowerPolicy.cpp').read_text(encoding='utf-8')
if 'volatile uint32_t sheng_charge_hyst_target = SHENG_CHARGE_LIMIT_OFF;' not in policy_src:
    raise SystemExit('FAIL charge-hysteresis compatibility: sheng_charge_hyst_target must default to SHENG_CHARGE_LIMIT_OFF')

battmgr_src = (PACKAGE / 'ShengBattmgr.c').read_text(encoding='utf-8')
if 'put32(out + 16, SHENG_BATTMGR_INPUT_SUSPEND)' in battmgr_src or 'prop == SHENG_BATTMGR_INPUT_SUSPEND' in battmgr_src:
    raise SystemExit('FAIL charge-hysteresis safety: 0x2a (INPUT_SUSPEND) must NEVER be written')

with tempfile.TemporaryDirectory() as tmp:
    exe_c = Path(tmp) / 'charge-hyst-c'
    exe_cpp = Path(tmp) / 'charge-hyst-cpp'
    subprocess.run([
        'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
        str(PACKAGE / 'tests/charge_hysteresis_host.c'), str(PACKAGE / 'ShengBattmgr.c'), '-o', str(exe_c),
    ], check=True)
    out = subprocess.run([str(exe_c)], check=True, capture_output=True, text=True).stdout.strip()

    cpp_check = Path(tmp) / 'charge_hyst_cpp.cpp'
    cpp_check.write_text(
        '#include "ShengChargeHysteresis.h"\n'
        '#include "ShengPowerPolicy.h"\n'
        'int main() {\n'
        '    ShengChargeHyst st{}; sheng_charge_hyst_init(&st);\n'
        '    ShengChargeHystInput in{}; in.target_pct = 80; in.band_pct = 5;\n'
        '    in.present = 1; in.external_known = 1; in.external = 1; in.charge_known = 1; in.soc_pct = 80;\n'
        '    ShengChargeHystOutput out{}; sheng_charge_hyst_step(&st, &in, &out);\n'
        '    return out.active == 1 && out.state == SHENG_CH_STATE_BYPASS && out.cmd_limit_pct == 60 ? 0 : 1;\n'
        '}\n',
        encoding='utf-8',
    )
    subprocess.run([
        'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(PACKAGE),
        str(cpp_check), '-o', str(exe_cpp),
    ], check=True)
    subprocess.run([str(exe_cpp)], check=True)

print(f'{out} (+ C++17 header check + {len(REQUIRED_BATTERY_TOKENS)} ShengBattery.cpp contract checks)')
sys.exit(0 if out.startswith('PASS') else 1)
