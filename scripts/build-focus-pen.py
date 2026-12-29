#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the sheng native Focus Pen addon layer; does not install or operate Bluetooth."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(*args, env=None):
    subprocess.run([str(arg) for arg in args], check=True, env=env)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def parse_version(text):
    parts = [int(p) for p in re.findall(r'\d+', text or '')]
    return tuple(parts[:2]) if len(parts) >= 2 else (parts[0], 0) if parts else (0, 0)


def probe_sdk(developer_dir=None):
    env = os.environ.copy()
    if developer_dir:
        env['DEVELOPER_DIR'] = str(developer_dir)
    try:
        sdk_path = subprocess.check_output(
            ['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True, env=env, stderr=subprocess.DEVNULL
        ).strip()
        sdk_ver = subprocess.check_output(
            ['xcrun', '--sdk', 'macosx', '--show-sdk-version'], text=True, env=env, stderr=subprocess.DEVNULL
        ).strip()
        return dict(developer_dir=str(developer_dir) if developer_dir else env.get('DEVELOPER_DIR'),
                    sdk_path=sdk_path, sdk_version=sdk_ver, version_tuple=parse_version(sdk_ver), env=env)
    except (subprocess.CalledProcessError, FileNotFoundError):
        return None


def detect_live_activity_sdk(explicit_dir=None, mode='auto'):
    if mode == 'off':
        return None
    candidates = []
    if explicit_dir:
        candidates.append(explicit_dir)
    if os.environ.get('SHENG_PEN_SDK_DEVELOPER_DIR'):
        candidates.append(os.environ['SHENG_PEN_SDK_DEVELOPER_DIR'])
    candidates.append(None)  # Active DEVELOPER_DIR / xcode-select
    for fixed in (
        '/Applications/Xcode-beta.app/Contents/Developer',
        '/Applications/Xcode 27.3 beta 2.app/Contents/Developer',
        '/Applications/Xcode 27.3 beta.app/Contents/Developer',
        '/Applications/Xcode-27.3.app/Contents/Developer',
        '/Applications/Xcode_27.3.app/Contents/Developer',
    ):
        candidates.append(fixed)
    apps = Path('/Applications')
    if apps.is_dir():
        for app_bundle in sorted(apps.glob('Xcode*.app'), reverse=True):
            candidates.append(str(app_bundle / 'Contents/Developer'))
    seen = set()
    for candidate in candidates:
        key = candidate or '<default>'
        if key in seen:
            continue
        seen.add(key)
        if candidate and not Path(candidate).is_dir():
            continue
        info = probe_sdk(candidate)
        if info and info['version_tuple'] >= (27, 3):
            return info
    if mode == 'on':
        raise SystemExit('error: --live-activity=on requested, but no macOS 27.3+ SDK was found '
                         '(set SHENG_PEN_SDK_DEVELOPER_DIR or --sdk-developer-dir)')
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path, help='Empty destination for the addon layer')
    parser.add_argument('--target', choices=('arm64e-apple-macos27.0', 'arm64-apple-macos27.0'),
                        default='arm64e-apple-macos27.0', help='arm64 is for host checks only')
    parser.add_argument('--live-activity', choices=('auto', 'on', 'off'), default='auto',
                        help='Build macOS 27.3+ Live Activity (.appex) when a 27.3+ SDK is available; '
                             'otherwise fall back cleanly to the AppKit floating capsule')
    parser.add_argument('--sdk-developer-dir', default=None,
                        help='Optional Xcode 27.3+ Contents/Developer path used only for the Live Activity app/extension')
    args = parser.parse_args()
    out = args.out.resolve()
    if out.exists() and any(out.iterdir()):
        parser.error('output directory must be empty; never reuse a partially built addon')
    out.mkdir(parents=True, exist_ok=True)
    bin_dir = out / 'bin'
    app = out / 'Applications/Xiaomi Pen.app'
    resources = app / 'Contents/Resources'
    app_bin = app / 'Contents/MacOS'
    daemons, agents = out / 'Library/LaunchDaemons', out / 'Library/LaunchAgents'
    for directory in (bin_dir, resources, app_bin, daemons, agents):
        directory.mkdir(parents=True, exist_ok=True)

    common = ('xcrun', '--sdk', 'macosx', 'clang', '-target', args.target, '-O2', '-Wall', '-Wextra', '-Werror')
    pressure = bin_dir / 'unixnu-focus-pen'
    run(*common, '-std=c11', '-framework', 'IOKit', '-framework', 'CoreFoundation',
        ROOT / 'scripts/focus-pen.c', '-o', pressure)

    executable = app_bin / 'xiaomi-pen-status'
    la_sdk = detect_live_activity_sdk(args.sdk_developer_dir, args.live_activity)
    live_activity_enabled = la_sdk is not None
    appex = None
    if live_activity_enabled:
        la_env = la_sdk['env']
        la_dir = ROOT / 'scripts/pen/liveactivity'
        with tempfile.TemporaryDirectory(prefix='sheng-pen-la-') as tmp:
            tmp_path = Path(tmp)
            app_obj = tmp_path / 'xiaomi-pen-status.o'
            bridge_obj = tmp_path / 'PenLiveActivityBridge.o'
            run('xcrun', '--sdk', 'macosx', 'clang', '-target', args.target, '-O2',
                '-Wall', '-Wextra', '-Werror', '-fobjc-arc', '-DSHENG_PEN_LIVE_ACTIVITY=1',
                '-c', ROOT / 'scripts/pen/xiaomi-pen-status.m', '-o', app_obj, env=la_env)
            run('xcrun', '--sdk', 'macosx', 'swiftc', '-target', args.target, '-O', '-wmo',
                '-parse-as-library', '-emit-object',
                la_dir / 'PenDockAttributes.swift', la_dir / 'PenLiveActivityBridge.swift',
                '-o', bridge_obj, env=la_env)
            run('xcrun', '--sdk', 'macosx', 'swiftc', '-target', args.target, '-O',
                app_obj, bridge_obj,
                '-framework', 'AppKit', '-framework', 'QuartzCore', '-framework', 'CoreBluetooth', '-framework', 'IOKit',
                '-Xlinker', '-weak_framework', '-Xlinker', 'ActivityKit',
                '-Xlinker', '-weak_framework', '-Xlinker', 'SwiftUI',
                '-Xlinker', '-rpath', '-Xlinker', '/usr/lib/swift',
                '-o', executable, env=la_env)
        appex = app / 'Contents/PlugIns/XiaomiPenLiveActivity.appex'
        appex_bin = appex / 'Contents/MacOS'
        appex_bin.mkdir(parents=True, exist_ok=True)
        appex_target = args.target.replace('macos27.0', 'macos27.3')
        run('xcrun', '--sdk', 'macosx', 'swiftc', '-target', appex_target, '-O',
            '-parse-as-library', '-application-extension',
            '-framework', 'WidgetKit', '-framework', 'SwiftUI', '-framework', 'ActivityKit',
            la_dir / 'PenDockAttributes.swift', la_dir / 'XiaomiPenLiveActivityWidget.swift',
            '-o', appex_bin / 'XiaomiPenLiveActivity', env=la_env)
        appex_info = dict(
            CFBundleIdentifier='org.unixnu.xiaomi-pen-status.live-activity',
            CFBundleName='XiaomiPenLiveActivity',
            CFBundleDisplayName='Xiaomi Pen Live Activity',
            CFBundleExecutable='XiaomiPenLiveActivity',
            CFBundleInfoDictionaryVersion='6.0',
            CFBundlePackageType='XPC!',
            CFBundleSupportedPlatforms=['MacOSX'],
            CFBundleVersion='6',
            CFBundleShortVersionString='0.6',
            LSMinimumSystemVersion='27.3',
            NSExtension=dict(NSExtensionPointIdentifier='com.apple.widgetkit-extension'),
        )
        (appex / 'Contents/Info.plist').write_bytes(plistlib.dumps(appex_info))
    else:
        run(*common, '-fobjc-arc', '-framework', 'AppKit', '-framework', 'QuartzCore', '-framework', 'CoreBluetooth', '-framework', 'IOKit',
            ROOT / 'scripts/pen/xiaomi-pen-status.m', '-o', executable)

    info = dict(CFBundleIdentifier='org.unixnu.xiaomi-pen-status', CFBundleName='Xiaomi Pen',
                CFBundleDisplayName='Xiaomi Pen', CFBundleExecutable='xiaomi-pen-status',
                CFBundlePackageType='APPL', CFBundleVersion='6', CFBundleShortVersionString='0.6',
                CFBundleIconFile='AppIcon', NSHighResolutionCapable=True,
                LSMinimumSystemVersion='27.0', LSUIElement=True,
                NSBluetoothAlwaysUsageDescription='Connects to the magnetically docked Xiaomi Focus Pen to receive pressure and button input.')
    if live_activity_enabled:
        info['NSSupportsLiveActivities'] = True
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))
    shutil.copy2(ROOT / 'scripts/pen/assets/AppIcon.icns', resources / 'AppIcon.icns')
    source_dir = resources / 'Source'
    source_dir.mkdir()
    (source_dir / 'scripts').mkdir()
    shutil.copytree(ROOT / 'scripts/pen', source_dir / 'scripts/pen',
                    ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
    for name in ('README.md', 'UPSTREAM.json'):
        shutil.copy2(ROOT / 'scripts/pen' / name, resources / name)
    shutil.copytree(ROOT / 'scripts/pen/licenses', resources / 'licenses')
    shutil.copy2(Path(__file__), source_dir / 'scripts' / Path(__file__).name)
    shutil.copy2(ROOT / 'scripts/focus-pen.c', source_dir / 'scripts/focus-pen.c')
    motion_header = ROOT / 'drivers/ShengHidInput/PenMotion.h'
    motion_source = source_dir / 'drivers/ShengHidInput'
    motion_source.mkdir(parents=True)
    shutil.copy2(motion_header, motion_source / motion_header.name)
    settings_header = motion_header.with_name('PenMotionSettings.h')
    shutil.copy2(settings_header, motion_source / settings_header.name)
    ble_header = motion_header.with_name('PenBlePressure.h')
    if ble_header.is_file():
        shutil.copy2(ble_header, motion_source / ble_header.name)

    def build_icns(draw_script, dest_icns):
        dest_icns.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='sheng-icon-') as icon_tmp:
            tmp_dir = Path(icon_tmp)
            png = tmp_dir / 'icon-1024.png'
            iconset = tmp_dir / 'AppIcon.iconset'
            iconset.mkdir()
            run('xcrun', 'swift', draw_script, png)
            for name, px in (
                ('icon_16x16.png', 16),
                ('icon_16x16@2x.png', 32),
                ('icon_32x32.png', 32),
                ('icon_32x32@2x.png', 64),
                ('icon_128x128.png', 128),
                ('icon_128x128@2x.png', 256),
                ('icon_256x256.png', 256),
                ('icon_256x256@2x.png', 512),
                ('icon_512x512.png', 512),
                ('icon_512x512@2x.png', 1024),
            ):
                if px == 1024:
                    shutil.copy2(png, iconset / name)
                else:
                    run('sips', '-z', str(px), str(px), png, '--out', iconset / name)
            run('iconutil', '-c', 'icns', iconset, '-o', dest_icns)

    # Build Gboard-style floating popup Touch Keyboard (Bangla Phonetic, suggestions, emoji, clipboard, Writing Tools).
    kb_source = ROOT / 'scripts/keyboard/TouchKeyboard.swift'
    kb_icon_script = ROOT / 'scripts/keyboard/draw-icon.swift'
    kb_app = out / 'Applications/Touch Keyboard.app'
    kb_bin = kb_app / 'Contents/MacOS'
    kb_bin.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='sheng-touch-kb-') as kb_tmp:
        kb_main = Path(kb_tmp) / 'main.swift'
        shutil.copy2(kb_source, kb_main)
        run('xcrun', '--sdk', 'macosx', 'swiftc', '-swift-version', '5', '-O', '-target', 'arm64-apple-macos13.0',
            '-framework', 'AppKit', '-framework', 'ApplicationServices', '-framework', 'IOKit',
            '-framework', 'QuartzCore', kb_main, '-o', kb_bin / 'TouchKeyboard')
    build_icns(kb_icon_script, kb_app / 'Contents/Resources/AppIcon.icns')
    kb_info = dict(
        CFBundleIdentifier='org.unixnu.touch-keyboard',
        CFBundleName='Touch Keyboard',
        CFBundleDisplayName='Touch Keyboard',
        CFBundleExecutable='TouchKeyboard',
        CFBundleIconFile='AppIcon',
        CFBundlePackageType='APPL',
        CFBundleVersion='2',
        CFBundleShortVersionString='1.1',
        LSMinimumSystemVersion='13.0',
        LSUIElement=True,
        NSHighResolutionCapable=True,
    )
    (kb_app / 'Contents/Info.plist').write_bytes(plistlib.dumps(kb_info))

    # Build native Apple-style AVFoundation Camera.app for Sheng Rear/Front UVC cameras.
    cam_source = ROOT / 'scripts/camera/CameraApp.swift'
    cam_icon_script = ROOT / 'scripts/camera/draw-icon.swift'
    cam_app = out / 'Applications/Camera.app'
    cam_bin = cam_app / 'Contents/MacOS'
    cam_bin.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='sheng-camera-app-') as cam_tmp:
        cam_main = Path(cam_tmp) / 'main.swift'
        shutil.copy2(cam_source, cam_main)
        run('xcrun', '--sdk', 'macosx', 'swiftc', '-swift-version', '5', '-O', '-target', 'arm64-apple-macos13.0',
            '-framework', 'AppKit', '-framework', 'AVFoundation', '-framework', 'CoreMedia',
            '-framework', 'QuartzCore', cam_main, '-o', cam_bin / 'Camera')
    build_icns(cam_icon_script, cam_app / 'Contents/Resources/AppIcon.icns')
    cam_info = dict(
        CFBundleIdentifier='org.unixnu.camera',
        CFBundleName='Camera',
        CFBundleDisplayName='Camera',
        CFBundleExecutable='Camera',
        CFBundleIconFile='AppIcon',
        CFBundlePackageType='APPL',
        CFBundleVersion='2',
        CFBundleShortVersionString='1.1',
        LSMinimumSystemVersion='13.0',
        NSHighResolutionCapable=True,
        NSCameraUsageDescription='Camera captures photos and videos using the built-in front and rear cameras.',
        NSMicrophoneUsageDescription='Camera records audio when capturing video.',
    )
    (cam_app / 'Contents/Info.plist').write_bytes(plistlib.dumps(cam_info))

    # Build Xiaomi HyperOS-style root power/charging daemon + Xiaomi Battery.app menu bar & dashboard.
    pwr_daemon_src = ROOT / 'scripts/battery/ShengPowerDaemon.swift'
    pwr_daemon_bin = bin_dir / 'sheng-power-daemon'
    with tempfile.TemporaryDirectory(prefix='sheng-pwr-daemon-') as pwr_tmp:
        pwr_main = Path(pwr_tmp) / 'main.swift'
        shutil.copy2(pwr_daemon_src, pwr_main)
        run('xcrun', '--sdk', 'macosx', 'swiftc', '-swift-version', '5', '-O', '-target', 'arm64-apple-macos13.0',
            '-framework', 'Foundation', pwr_main, '-o', pwr_daemon_bin)

    bat_source = ROOT / 'scripts/battery/XiaomiBatteryApp.swift'
    bat_icon_script = ROOT / 'scripts/battery/draw-icon.swift'
    bat_app = out / 'Applications/Xiaomi Battery.app'
    bat_bin = bat_app / 'Contents/MacOS'
    bat_bin.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='sheng-battery-app-') as bat_tmp:
        bat_main = Path(bat_tmp) / 'main.swift'
        shutil.copy2(bat_source, bat_main)
        run('xcrun', '--sdk', 'macosx', 'swiftc', '-swift-version', '5', '-O', '-target', 'arm64-apple-macos13.0',
            '-framework', 'AppKit', '-framework', 'Foundation', bat_main, '-o', bat_bin / 'XiaomiBattery')
    build_icns(bat_icon_script, bat_app / 'Contents/Resources/AppIcon.icns')
    bat_info = dict(
        CFBundleIdentifier='org.unixnu.xiaomi-battery',
        CFBundleName='Xiaomi Battery',
        CFBundleDisplayName='Xiaomi Battery',
        CFBundleExecutable='XiaomiBattery',
        CFBundleIconFile='AppIcon',
        CFBundlePackageType='APPL',
        CFBundleVersion='1',
        CFBundleShortVersionString='1.0',
        LSMinimumSystemVersion='13.0',
        LSUIElement=True,
        NSHighResolutionCapable=True,
    )
    (bat_app / 'Contents/Info.plist').write_bytes(plistlib.dumps(bat_info))

    # Native clients require system Bluetooth permissions, qualified on the target separately.
    # No platform-application, task-port, keychain, HCI or sandbox-bypass entitlement.
    pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '16384')
    if pagesize not in ('4096', '16384'):
        raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--identifier', 'org.unixnu.focus-pen', pressure)
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--identifier', 'org.unixnu.sheng-power', pwr_daemon_bin)
    if appex is not None:
        run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
            '--identifier', 'org.unixnu.xiaomi-pen-status.live-activity', appex)
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--entitlements', ROOT / 'scripts/pen/status.entitlements', app)
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--identifier', 'org.unixnu.touch-keyboard', kb_app)
    cam_entitlements = ROOT / 'scripts/camera/camera.entitlements'
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--identifier', 'org.unixnu.camera', '--entitlements', cam_entitlements, cam_app)
    run('codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--identifier', 'org.unixnu.xiaomi-battery', bat_app)
    verify_targets = [pressure, pwr_daemon_bin, app, kb_app, cam_app, bat_app] + ([appex] if appex is not None else [])
    for target in verify_targets:
        run('codesign', '--verify', '--strict', target)

    daemon = dict(Label='org.unixnu.focus-pen', RunAtLoad=True, KeepAlive=True, ThrottleInterval=30,
                  ProgramArguments=['/private/var/ngpu/bin/unixnu-focus-pen'])
    pwr_daemon = dict(Label='org.unixnu.sheng-power', RunAtLoad=True, KeepAlive=True, ThrottleInterval=15,
                      ProgramArguments=['/private/var/ngpu/bin/sheng-power-daemon'])
    agent = dict(Label='org.unixnu.xiaomi-pen-status', RunAtLoad=True, ThrottleInterval=30,
                 LimitLoadToSessionType='Aqua',
                 ProgramArguments=['/Applications/Xiaomi Pen.app/Contents/MacOS/xiaomi-pen-status', '--menu'])
    kb_agent = dict(Label='org.unixnu.touch-keyboard', RunAtLoad=True, ThrottleInterval=30,
                    LimitLoadToSessionType='Aqua',
                    ProgramArguments=['/Applications/Touch Keyboard.app/Contents/MacOS/TouchKeyboard'])
    bat_agent = dict(Label='org.unixnu.xiaomi-battery', RunAtLoad=True, ThrottleInterval=30,
                     LimitLoadToSessionType='Aqua',
                     ProgramArguments=['/Applications/Xiaomi Battery.app/Contents/MacOS/XiaomiBattery', '--menu'])
    lsreg_cmd = (
        'LSREG=/System/Library/Frameworks/CoreServices.framework/Frameworks/'
        'LaunchServices.framework/Support/lsregister\n'
        '[ -x "$LSREG" ] || exit 0\n'
        'for app in /Applications/*.app; do\n'
        '  [ -d "$app/Contents/PlugIns" ] || continue\n'
        '  for ext in "$app/Contents/PlugIns/"*.appex; do\n'
        '    [ -d "$ext" ] || continue\n'
        '    "$LSREG" -f -R "$app" >/dev/null 2>&1 || true\n'
        '    break\n'
        '  done\n'
        'done\n'
        'exit 0\n'
    )
    restore_lock_cmd = (
        'if security authorizationdb read system.login.screensaver 2>/dev/null | '
        'grep -q "org.unixnu.sheng-fingerprint.unlock"; then\n'
        '  security authorizationdb write system.login.screensaver <<\'PLIST\' >/dev/null 2>&1 || true\n'
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
        '<plist version="1.0"><dict>\n'
        '<key>class</key><string>rule</string>\n'
        '<key>comment</key><string>The owner or any administrator can unlock the screensaver.</string>\n'
        '<key>rule</key><array><string>use-login-window-ui</string></array>\n'
        '<key>version</key><integer>1</integer>\n'
        '</dict></plist>\n'
        'PLIST\n'
        '  rm -f /var/db/sheng-fp/screensaver_enabled /var/db/sheng-fp/screensaver-original.plist\n'
        'fi\n'
        'if [ -f /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist ]; then\n'
        '  launchctl bootout system/org.unixnu.sheng-fingerprint >/dev/null 2>&1 || true\n'
        'fi\n'
    )
    lsreg_daemon = dict(Label='org.unixnu.lsregister-extensions', RunAtLoad=True,
                        ProgramArguments=['/bin/sh', '-c', 'sleep 4\n' + restore_lock_cmd + lsreg_cmd])
    lsreg_agent = dict(Label='org.unixnu.lsregister-extensions.agent', RunAtLoad=True,
                       LimitLoadToSessionType='Aqua',
                       ProgramArguments=['/bin/sh', '-c', 'sleep 2\n' + lsreg_cmd])
    (daemons / 'org.unixnu.focus-pen.plist').write_bytes(plistlib.dumps(daemon))
    (daemons / 'org.unixnu.sheng-power.plist').write_bytes(plistlib.dumps(pwr_daemon))
    (daemons / 'org.unixnu.lsregister-extensions.plist').write_bytes(plistlib.dumps(lsreg_daemon))
    (agents / 'org.unixnu.xiaomi-pen-status.plist').write_bytes(plistlib.dumps(agent))
    (agents / 'org.unixnu.touch-keyboard.plist').write_bytes(plistlib.dumps(kb_agent))
    (agents / 'org.unixnu.xiaomi-battery.plist').write_bytes(plistlib.dumps(bat_agent))
    (agents / 'org.unixnu.lsregister-extensions.agent.plist').write_bytes(plistlib.dumps(lsreg_agent))

    extra_headers = [motion_header, settings_header] + ([ble_header] if ble_header.is_file() else [])
    sources = [ROOT / 'scripts/focus-pen.c', kb_source, kb_icon_script, cam_source, cam_icon_script,
               cam_entitlements, pwr_daemon_src, bat_source, bat_icon_script,
               Path(__file__)] + extra_headers + sorted((ROOT / 'scripts/pen').rglob('*'))
    sources = {str(path.relative_to(ROOT)): sha(path) for path in sources if path.is_file() and '__pycache__' not in path.parts}
    files = {str(path.relative_to(out)): sha(path) for path in sorted(out.rglob('*')) if path.is_file()}
    runtime_ids = ['org.unixnu.focus-pen', 'org.unixnu.sheng-power', 'org.unixnu.xiaomi-pen-status',
                   'org.unixnu.touch-keyboard', 'org.unixnu.camera', 'org.unixnu.xiaomi-battery',
                   'org.unixnu.lsregister-extensions', 'org.unixnu.lsregister-extensions.agent']
    if live_activity_enabled:
        runtime_ids.append('org.unixnu.xiaomi-pen-status.live-activity')
    manifest = dict(
        version=2,
        target=args.target,
        source_sha256=sources,
        file_sha256=files,
        runtime_identifiers=runtime_ids,
        live_activity_enabled=live_activity_enabled,
        live_activity_sdk=la_sdk['sdk_path'] if live_activity_enabled else None,
        live_activity_sdk_version=la_sdk['sdk_version'] if live_activity_enabled else None,
        live_activity_developer_dir=la_sdk['developer_dir'] if live_activity_enabled else None,
        validation='compiled-and-signed-only; no device connection or pressure claim',
        developer_dir=os.environ.get('DEVELOPER_DIR'),
        sdk=subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip(),
    )
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(dict(out=str(out), target=args.target, compiled=7 if live_activity_enabled else 6,
                          live_activity_enabled=live_activity_enabled,
                          live_activity_sdk_version=la_sdk['sdk_version'] if live_activity_enabled else None,
                          installed=False)))


if __name__ == '__main__':
    main()
