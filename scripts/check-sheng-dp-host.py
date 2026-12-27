#!/usr/bin/env python3
"""Host ASan/UBSan and wiring checks for ShengDp (USB-C DisplayPort Alt-Mode)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory(prefix='sheng-dp-host-') as tmp:
    tmp_path = Path(tmp)
    for compiler, extra_flags, name in (
        ('cc', ['-std=c11'], 'sheng-dp-core-c'),
        ('c++', ['-x', 'c++', '-std=c++17'], 'sheng-dp-core-cxx'),
    ):
        exe = tmp_path / name
        build = subprocess.run(
            [compiler, *extra_flags, '-Wall', '-Wextra', '-Werror', '-O1', '-g',
             '-fsanitize=address,undefined', str(PACKAGE / 'tests/sheng_dp_core_host.c'),
             '-o', str(exe)],
            capture_output=True, text=True)
        if build.returncode != 0:
            sys.stderr.write(build.stderr)
            raise SystemExit(f'FAIL: sheng dp host tests ({compiler} build)')
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(res.stderr)
        if res.returncode != 0:
            raise SystemExit(f'FAIL: sheng dp host tests ({compiler} run)')
        print(f'{compiler}: {res.stdout.strip()}')
    reg_exe = tmp_path / 'sheng-ext-display-reg-host'
    reg_build = subprocess.run(
        ['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
         '-fsanitize=address,undefined', '-pthread',
         str(PACKAGE / 'tests/sheng_ext_display_reg_host.cpp'), '-o', str(reg_exe)],
        capture_output=True, text=True)
    if reg_build.returncode != 0:
        sys.stderr.write(reg_build.stderr)
        raise SystemExit('FAIL: sheng ext display reg host test (c++ build)')
    reg_res = subprocess.run([str(reg_exe)], capture_output=True, text=True)
    sys.stderr.write(reg_res.stderr)
    if reg_res.returncode != 0:
        raise SystemExit('FAIL: sheng ext display reg host test (c++ run)')
    print(f'c++: {reg_res.stdout.strip()}')

# Verify Phase 1 & Phase 2 wiring and safety invariants across board files.
dp_src = (PACKAGE / 'ShengDp.cpp').read_text()
for marker in (
    'PE_parse_boot_argn("dp"',
    'SHENG_DP_RO_CONST',
    'SHENG_GCC_USB3_COM_AUX_OFF',
    'SHENG_DP_MMIO_BASE',
    'SHENG_DISPCC_DPTX0_AUX_CBCR',
    'SHENG_DISPCC_DPTX0_LINK_CBCR',
    'SHENG_DISPCC_DPTX0_PIXEL0_CBCR',
    'SHENG_DP_HBR2_SCRAM_RESET',
    '0x00002000u',
    'SHENG_QMP_DP_PHY_PD_CTL',
    'SHENG_DP_P0_TPG_MAIN_CTRL',
    'kShengQmpV6DpSerdes',
    'kShengDpSwingHbrRbr',
    'dpTrainAt',
    'dpProgramStream',
    'wr32(ahb, SHENG_DP_INTR_STATUS, 0u)',
    'wr32(aux, SHENG_DP_HPD_INT_MASK, 0u)',
    'sheng_i2c_hub2_xfer',
    'qcom_ps5169_set_mode',
    'qcom_qmp_set_dp_mode',
    'sheng_dp_altmode_start',
    'sheng_dp_altmode_receive',
):
    if marker not in dp_src:
        raise SystemExit(f'FAIL: ShengDp.cpp missing {marker!r}')

qmp_tbl = (PACKAGE / 'ShengQmpDpTables.h').read_text()
for marker in ('kShengQmpV6DpSerdes', 'kShengDpSwingHbrRbr', 'kShengDpSwingHbr23', '__DATA_CONST,__const'):
    if marker not in qmp_tbl:
        raise SystemExit(f'FAIL: ShengQmpDpTables.h missing {marker!r}')

bat_src = (PACKAGE / 'ShengBattery.cpp').read_text()
for marker in ('sheng_dp_altmode_start', 'sheng_dp_altmode_receive', '32780u', 'sheng_dp_is_active'):
    if marker not in bat_src:
        raise SystemExit(f'FAIL: ShengBattery.cpp missing {marker!r}')

sleep_src = (PACKAGE / 'ShengSleep.cpp').read_text()
for marker in ('sheng_dp_sleep_quiesce', 'sheng_dp_sleep_wake'):
    if marker not in sleep_src:
        raise SystemExit(f'FAIL: ShengSleep.cpp missing {marker!r}')
if sleep_src.index('sheng_dp_sleep_quiesce()') > sleep_src.index('sheng_display_standby_sleep_quiesce()'):
    raise SystemExit('FAIL: ShengSleep.cpp must call sheng_dp_sleep_quiesce() BEFORE sheng_display_standby_sleep_quiesce()')

bl_src = (PACKAGE / 'AppleARMBacklight.cpp').read_text()
for marker in ('sheng_i2c_hub2_xfer', 'addr == kAddress', 'hub2XferAction', 'loop->runAction'):
    if marker not in bl_src:
        raise SystemExit(f'FAIL: AppleARMBacklight.cpp missing {marker!r}')

ldp_src = (PACKAGE / 'LegacyDisplayProbe.cpp').read_text()
for marker in ('sheng_dp_probe', 'sheng_external_display_static_init', 'sheng_ext_display_attach',
               'sheng_ext_display_publish_dt', 'sheng_ext_display_is_registered',
               'detachFromParent(dtParent, gIODTPlane)', 'dispext0'):
    if marker not in ldp_src:
        raise SystemExit(f'FAIL: LegacyDisplayProbe.cpp missing {marker!r}')

# Verify Phase 3 DPU 9.0, INTF_0 IRQ, ShengExternalDisplay, and SMMU 8-slot invariants.
for marker in (
    'SHENG_DPU_CTL1',
    'SHENG_DPU_DMA4',
    'SHENG_DPU_INTF0',
    'SHENG_DPU_MERGE3D2',
    'sheng_dp_dpu_plan_mode',
    'sheng_dp_dpu_start',
    'sheng_dp_dpu_flip',
    'sheng_dp_dpu_flip_ubwc',
    'sheng_dp_dpu_stop',
    'sheng_dp_compute_sspp_frame',
    'dpDpuResetUbwcPipe',
    'dpDpuObserveUbwcErrors',
    'native_dpu_ubwc_ready',
    'native_dpu_ubwc_hbb',
    'sheng_dp_dpu_is_active',
    'sheng_dp_is_active',
    'sheng_dp_sleep_quiesce',
    'sheng_dp_sleep_wake',
    'sheng_dp_sink_ready_for_display',
    'sheng_ext_underrun_count',
    '0x00000011u',
    'dpQuiesceLinkLocked',
    'wr32(p0, SHENG_DP_P0_TIMING_ENG_EN, 0u)',
    'wr32(m, SHENG_DPU_MERGE3D2 + 0x004u, 0u)',
):
    if marker not in dp_src:
        raise SystemExit(f'FAIL: ShengDp.cpp missing Phase 3 {marker!r}')
phy_aux_fn = dp_src[dp_src.index('bool phyAuxInit('):dp_src.index('void phyCalibrateAux(')]
if 'dpQuiesceLinkLocked(st, true)' not in phy_aux_fn:
    raise SystemExit('FAIL: phyAuxInit() must quiesce active link/pixel clocks before DP_PHY_CTRL SW_RESET_PLL')
if phy_aux_fn.index('dpQuiesceLinkLocked(st, true)') > phy_aux_fn.index('SHENG_DP_PHY_CTRL, 0x5u'):
    raise SystemExit('FAIL: phyAuxInit() must call dpQuiesceLinkLocked() BEFORE SHENG_DP_PHY_CTRL SW_RESET_PLL')
if '+ 0x700u' in dp_src:
    raise SystemExit('FAIL: ShengDp.cpp must NOT write SM8650 UCSC +0x700u on SM8550 DPU 9.0 (SSPP len=0x344)')
if '0x01000011u' in dp_src or '(1u << 23)' in dp_src:
    raise SystemExit('FAIL: ShengDp.cpp must NOT write non-Linux INTF_CONFIG bit 23 or INTF_CONFIG2 bit 24')

standby_src = (PACKAGE / 'ShengDisplayStandby.cpp').read_text()
for marker in (
    'SHENG_DISP_MDP_IRQ_INTF0_VSYNC',
    'SHENG_DISP_MDP_IRQ_INTF0_UNDERRUN',
    'sheng_ext_vblank_register',
    'sheng_ext_vblank_enable',
    'sheng_ext_vblank_count',
    'sheng_ext_underrun_count',
    'sheng_dp_dpu_is_active',
):
    if marker not in standby_src:
        raise SystemExit(f'FAIL: ShengDisplayStandby.cpp missing {marker!r}')

ext_src = (PACKAGE / 'ShengExternalDisplay.cpp').read_text()
for marker in (
    'kExtSmmuSlotBase = 4',
    'kExtScratchSlot  = 7',
    'kExtMaxPages     = 8192',
    'colorRemapMode = 0',
    'isMainDisplay() override { return false; }',
    'native_legacy_relbufinfo_notify_dispatch',
    'native_legacy_hotplug_notify',
    'extCleanDcachePoC',
    'sheng_external_display_allocate',
    'native_legacy_ioav_color(2, 8, 0, 0, 0, 1,',
    'extBackgroundOnlyState',
    'native_legacy_surface_bounds_bpp',
    'sheng_display_standby_wait_awake',
    'sheng_system_sleeping',
    'dispClockReady',
    'native_dpu_ubwc_ready',
    'native_dpu_set_scanout_slot',
    'native_dpu_retain_ubwc_companion',
    'native_dpu_ubwc_companion_matches',
    'sheng_dp_ubwc_covers',
    'sheng_dp_dpu_flip_ubwc',
    'dp-always-reg',
    'ensureServiceRegistered',
    'sheng_ext_display_publish_dt',
    'sheng_ext_display_is_registered',
):
    if marker not in ext_src:
        raise SystemExit(f'FAIL: ShengExternalDisplay.cpp missing {marker!r}')
ensure_fn = ext_src[ext_src.index('void ensureServiceRegistered('):ext_src.index('bool start(IOService *provider)')]
if ensure_fn.index('sheng_ext_display_publish_dt()') > ensure_fn.index('IOService::registerService(options)'):
    raise SystemExit('FAIL: ensureServiceRegistered() must publish dispext0 in gIODTPlane BEFORE IOService::registerService()')
board_toml = (ROOT / 'board.toml').read_text()
if '"dp=3"' not in board_toml:
    raise SystemExit('FAIL: board.toml macOS kernel_args missing "dp=3"')
cancel_fn = ext_src[ext_src.index('bool cancelSwapsAfterTimeout()'):ext_src.index('IOReturn collectCompletionReports(')]
if 'return false;' not in cancel_fn or 'return true;' in cancel_fn:
    raise SystemExit('FAIL: ShengExternalDisplay::cancelSwapsAfterTimeout() (macOS are_timings_enabled) must return false')
if 'native_legacy_ioav_color(2, 8, 0, 0, 0, 16,' in ext_src:
    raise SystemExit('FAIL: ShengExternalDisplay.cpp must NOT use Colorimetry=16 (triggers b3a8/mtlFmt=550 crash on external display)')

bld_src = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
for marker in ('ShengExternalDisplay.cpp', '__ZTV20ShengExternalDisplay', '__GLOBAL__sub_I_ShengExternalDisplay.cpp'):
    if marker not in bld_src:
        raise SystemExit(f'FAIL: build-gop-legacy-display-27.py missing {marker!r}')

ufs_path = ROOT / 'drivers/ShengUfs/NativeUfs.cpp'
if ufs_path.is_file():
    ufs_src = ufs_path.read_text()
    if 'kDpuSlots = 8' not in ufs_src:
        raise SystemExit('FAIL: ShengUfs NativeUfs.cpp missing kDpuSlots = 8')

bde_src = (PACKAGE / 'BootDiagExport.c').read_text()
for marker in ('unixnu_dp_status', 'unixnu_dp_ctrl', 'd_dp_status[] BDE_DC', 'd_dp_ctrl[] BDE_DC'):
    if marker not in bde_src:
        raise SystemExit(f'FAIL: BootDiagExport.c missing {marker!r}')

dwc3_path = ROOT / 'drivers/QcomDwc3/QcomDwc3.cpp'
if dwc3_path.is_file():
    dwc3_src = dwc3_path.read_text()
    for marker in ('qcom_ps5169_set_mode', 'qcom_qmp_set_dp_mode', 'gPhyMuxLock', 'gDpModeActive', 'gDpFourLane', 'gDpReverse'):
        if marker not in dwc3_src:
            raise SystemExit(f'FAIL: QcomDwc3.cpp missing {marker!r}')

print('PASS: sheng USB-C DP host tests and wiring invariants')
