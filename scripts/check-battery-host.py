#!/usr/bin/env python3
"""Host tests of the battery manager codec, refresh cycle, AC sync/debounce, health metadata and smart_chg bypass."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

REQUIRED_BATTERY_TOKENS = (
    'kIOPMSetACAdaptorConnected',
    'kIOPMSetValue',
    'sheng_battmgr_root_ac_sync',
    'sheng_battmgr_ac_debounce',
    'sheng_battmgr_should_request_user_active',
    'kPmBitWakeOnAc',
    'kPmBitAcConnected',
    'sheng_power_policy_set_ac',
    'sheng_battery_ac_connected',
    'sheng_charge_limit_pct',
    'sheng_battery_charge_limit_refresh',
    'bm.suspend_in_flight >= 0',
    'setAtWarnLevel(',
    'setAdapterInfo(',
    'setSerial(',
    'kIOPMPSBatteryHealthKey',
    '"PermanentFailureStatus"',
    '"MaximumCapacityPercent"',
    '"BatteryData"',
    '"ChargerData"',
    '"NotChargingReason"',
    '"SlowChargingReason"',
    '0x400000u',
    'setExternalChargeCapable(s.external && !s.charge_inhibited)',
    'BmSmartChg',
    'bm.smart_chg_mode',
)

battery_src = (PACKAGE / 'ShengBattery.cpp').read_text()
missing = [tok for tok in REQUIRED_BATTERY_TOKENS if tok not in battery_src]
if missing:
    raise SystemExit(f'FAIL battery contract: missing {missing} in ShengBattery.cpp')

battmgr_src = (PACKAGE / 'ShengBattmgr.c').read_text()
if 'put32(out + 16, SHENG_BATTMGR_INPUT_SUSPEND)' in battmgr_src or 'prop == SHENG_BATTMGR_INPUT_SUSPEND' in battmgr_src:
    raise SystemExit('FAIL battmgr contract: 0x2a (SHENG_BATTMGR_INPUT_SUSPEND) must be read-only, never written')
if 'put32(out + 16, SHENG_BATTMGR_SMART_CHG)' not in battmgr_src:
    raise SystemExit('FAIL battmgr contract: missing OP_BOARD_SET write to SHENG_BATTMGR_SMART_CHG (0x70)')

bootdiag_src = (PACKAGE / 'BootDiagExport.c').read_text()
for tok in ('unixnu_charge_limit', 'kauth_cred_getuid', 'sheng_charge_limit_pct', 'sheng_battery_charge_limit_refresh'):
    if tok not in bootdiag_src:
        raise SystemExit(f'FAIL bootdiag contract: missing {tok} in BootDiagExport.c')

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'battmgr-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    str(PACKAGE / 'tests/battmgr_host.c'), str(PACKAGE / 'ShengBattmgr.c'), '-o', str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
print(f'{out} (+ {len(REQUIRED_BATTERY_TOKENS)} ShengBattery.cpp & 4 BootDiagExport.c contract checks)')
sys.exit(0 if out.startswith('PASS') else 1)
