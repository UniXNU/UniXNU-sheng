# ShengTabletUI (sheng virtual keyboard + manual rotation)

A slim Swift/Objective-C++ companion for Xiaomi Pad 6S Pro (`sheng`) macOS 27.3 (`26C5035r`), adapted from OPPO Pad Mini's keyboard UI. Never modifies `authdb`, never installs an `AuthorizationPlugin`, and never touches system volumes or lock-screen security configuration.

## Backends

- `vkbd` (default; macOS companion): talks to the kernel `ShengVkbdDevice` `IOHIDDevice` (`package/ShengVkbdDevice.cpp`) over public `IOHIDDeviceSetReport(kIOHIDReportTypeFeature, 7, ...)` and emits genuine `IOHIDDevice` keyboard/consumer input reports through `IOHIDFamily`. Needs no Accessibility permission, works with Secure Event Input and native `loginwindow` password fields. Kernel side is spawned from `native_hid_input_probe()` whenever `offline-hid-input=1` (disable with `vkbd=0`). Kernel stuck-key watchdog: 3000 ms.
- `cgevent`: `CGEventPost` fallback for non-B1 boot images (requires Accessibility permission; blocked by Secure Event Input and native lock screens).

## Manual rotation

Uses `MonitorPanel` `MPDisplay` or SkyLight `SLSSetDisplayRotation` (selectable in the menu). On `macos-27.3-26C5035r`, macOS companion's `build-gop-legacy-display-27.py` compiles a build-local `NativeLegacyDisplay.r0.cpp` (no shared UniXNU source edits) advertising `FullFrameRequired=1`, scale `1`, and `IOMFBSupportsRotation=false` so WindowServer performs GPU-only full-frame rotation and the DPU scans out native-resolution BGRA frames.

## Lock-screen password entry (no authdb changes)

Menu item `锁定并切到登录窗口（可用软键盘解锁）` calls `SACSwitchToLoginWindow()` (same mechanism OPPO calls Path 2B). The LaunchAgent (`LimitLoadToSessionType = [Aqua, LoginWindow]`) starts in the `LoginWindow` session and exposes the edge capsule; its `vkbd` HID reports type directly into Apple's native `loginwindow` password field.

## Build

On the Mac build host (from `UniXNU-sheng`):

```sh
python3 scripts/build-tablet-ui.py build/sheng-tablet-ui
```

The output directory contains `ShengTabletUI.app`, `bin/`, `install.sh`, `uninstall.sh`, the LaunchAgent plist, and `SHA256SUMS`.

For macOS companion boot image (`boot-8gb.img` / `boot-12gb.img` / `boot-16gb.img`), rebuild with the board pipeline:

```sh
./scripts/package.sh --os macos --gpu-backend native
# output: UniXNU/out/sheng/macos-27.3-26C5035r/sheng_macos/boot/boot.img
```

Test with `fastboot boot <image>` (RAM-only, no flash) or flash the active slot with `fastboot flash boot_<slot> <image>`. The `macos`/`userdata` data partitions are untouched.

## Gravity auto-rotation (macOS companion2)

The kernel `ShengAls.c` orientation client subscribes only to the ADSP 10 Hz `accel` stream (never `device_orient`), normalises g or m/s^2 input to milli-m/s^2, low-passes with an integer 4/8 filter, rejects flat (|z| > 8042) and off-magnitude samples, and commits a quadrant after a 350 ms dwell (196% hysteresis). It publishes `ShengOrient` (0/90/180/270), `ShengOrientSeq` and `ShengOrientStage` on the `ShengVkbdDevice` keyboard instance only when the committed quadrant changes. `ShengAutoRotateMonitor` polls them every 250 ms and rotates the built-in display when the menu item `使用自动旋转（跟随重力感应）` is on.

Diagnostics on the keyboard service: `ShengOrientX`, `ShengOrientY`, `ShengOrientZ` (filtered milli-m/s^2), `ShengOrientSamples` (matched accel events) and `ShengOrientAccEn` (1 once the stream is enabled). They update at about 4 Hz without `messageClients` and never change `ShengOrient`/`ShengOrientSeq`:

```sh
ioreg -l -w0 | grep -E '"ShengOrient'
```

Axis mapping defaults are `ORIENT_SWAP_LR 1`, `ORIENT_INVERT_UD 0` in `package/ShengAls.c`.

## External keyboard detection

`OPDTouchBridge` tracks live `IOHIDDevice` references from `IOHIDManager` matching/removal callbacks (keyboard usage 1:6 or cover VID/PID `15d9:00a3`), excluding `ShengVkbdDevice` (`0627:0001`, `27c6:9969`), `NativeHidInput` and `ShengAlsHidService`. The cover HID device stays registered across detach; `KeyboardCover.cpp` publishes `ShengCoverAttached` from the driver link state, and only an attached cover counts. The menu item `外接物理键盘：已连接/未连接` is refreshed when the menu opens and on app activation.

## Install / uninstall on tablet

```sh
sudo ./install.sh
sudo /Library/ShengTabletUI/uninstall.sh
```

## Attribution

The on-screen keyboard UI in `Keyboard/` is adapted from the UniXNU OPPO Pad Mini macOS port
(https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release), licensed under BSD-2-Clause-Patent.
