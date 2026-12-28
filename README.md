# UniXNU sheng

[中文](README.zh-CN.md)

Part of [UniXNU](https://github.com/UniXNU/UniXNU). Xiaomi Pad 6S Pro 12.4 (`sheng`, SM8550), based on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common).

Target: **macOS 27.3 (`26C5035r`)** (16K CPU / 4K GPU hybrid, `NativeMetal`).
iPadOS (`27` / `26` / `17`) is unmaintained and untested recently.

## Status (macOS 27.3)

| Feature | Status | Details |
| --- | --- | --- |
| CPU | ✅ Working | SM8550 8-core, 16K/4K hybrid, Edge, DVFS, DDR BCM, thermal |
| GPU | ✅ Working | Adreno 740 (`NativeMetal`), DCVS, LLCC |
| Internal Display | ✅ Working | 120 Hz dual-DSI, DPU 9.0 UBWC 4.0 scanout, HW VSync, backlight |
| External Display | ✅ Working | USB-C DP Alt-Mode, DPU 9.0 UBWC 4.0, HW VSync, hotplug |
| Video Decode | ✅ Working | `QcomIris` + VideoToolbox HW decode (H.264 / HEVC / VP9 / AV1) |
| Storage | ✅ Working | Native UFS root, persistent APFS Data |
| Touch | ✅ Working | Novatek SPI touch, palm rejection, wake recovery |
| Focus Pen | ✅ Working | Xiaomi Focus Pen (Novatek stylus, BLE pressure, buttons, magnetic dock/battery, English `Xiaomi Pen.app`) |
| Keyboard & Input | ✅ Working | Pogo cover, trackpad, backlight, lid Hall, USB/BT keyboards & mice |
| USB-C & OTG | ✅ Working | DWC3 Device + xHCI Host/OTG (drives, docks, hubs), UCSI, PS5169 |
| Wi-Fi & Net | ✅ Working | WCN7850 2.4/5 GHz, AWDL, USB Ethernet |
| AirDrop | ✅ Working | Everyone only |
| Bluetooth | ✅ Working | WCN7850 HCI, audio & HID |
| Audio & Mic | ✅ Working | 8-speaker Dolby/CS35L43 HAL, 4-mic SoundWire |
| Battery & Charge | ✅ Working | Dual-gauge, PD/MiPPS, official thermal & bypass, pogo coordination |
| Sleep & Wake | ✅ Working | Display standby, lid/power-button sleep & wake, core PSCI wait |
| Ambient Light | ✅ Working | QMI/SNS ALS auto-brightness |
| Fingerprint | ✅ Working | FPC1020 TA, `Xiaomi Fingerprint.app`, `sudo` PAM (owner TAs) |
| Buttons & LED | ✅ Working | Power/volume keys, status LED |
| Camera | ✅ Working | Virtual UVC 1.1 (`QcomCamera` via `cam=1`) |
| Apple Services | ✅ Working | Apple ID / iCloud, Mac App Store, AirPlay, Apple Music |

### Checking internal display layers

On macOS 27.3 (`26C5035r`), take two snapshots with
`sysctl -n kern.unixnu_disp_diag` during native video playback on the internal
panel. Compare the `[dpu9 layers]` **latched** counters for 0 through 4 layers.
Four is the limit. The compositor can combine several windows into one surface.

The `[dpu9 video]` row counts video submissions and transitions off video.
After a flush, `done` requires the CTL bits to clear and both DSI links to
advance. `wait_left` and `wait_right` count submissions that waited on one
link. `catchup` counts cases where the slower link caught up while its peer
stayed still. Check `superseded` when a stop replaces a pending flush.
Dedicated cursor and CPU video writeback support depend on the GOP frontend.

## Setup, CI Build, and Flashing

### 1. Fork and Pin Release

Fork [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng). You **must** run CI from the **`v1.0.1`** Release tag (`main` is still a work in progress and is not ready to flash).

> **Note for `v1.0.1+`**: [configs/companion-pins.toml](configs/companion-pins.toml) pins `UniXNU`, `NativeMetal`, and `uefi-sheng` automatically, so leave `unixnu_ref` and `nativemetal_ref` empty. (For historical `v1.0.0`, manually set `unixnu_ref=24d4779e28a6536f18d42bdcb1ea5ce8f5a09009`.)

### 2. Account, Seed, and Data Size

- **Username / Password**: Default admin is `unixnu` (auto-login, OOBE skipped). Set GitHub Secret `UNIXNU_LAB_PASSWORD` (defaults to `password`; change after login). Local builds accept `--user NAME:PASSWORD` in `make-macos-data-seed.py`.
- **Seed (optional)**: Input `unique_chip_id` or Secret `UNIXNU_UNIQUE_CHIP_ID` (8 hex digits, default `00000001`). Fresh Data initialization (`aks-data-identity=2`) generates a unique AKS ID per device, while normal boots/upgrades default to `aks-data-identity=1` to preserve existing keychains and Apple ID logins; a custom seed also sets unique Wi-Fi/BT MACs.
- **Data Size (`data_size_gib`)**: Default `210` GiB (`215` GiB on iPadOS 27). Set `data_size_gib` for dual-boot or partitions under 210 GiB (used when `init_data=true`).

### 3. Optional Proprietary Files

- **Apple Music FairPlay (optional)**: Works via `MusicBridge` (EME) out of the box. For native FairPlay, extract `libCoreFP.so`, `libFPDIFor3P.so`, `libCoreADI.so`, `libCoreLSKD.so`, and `libstoreapi.so` from an `arm64-v8a` Android Apple Music APK to `/private/var/db/unixnu-corefp/lib/` on the tablet and reload `org.unixnu.corefp-helper`.

### 4. Official Apple IPSW and Root Image (First Install)

1. Download Apple's `UniversalMac_27.3_26C5035r_Restore.ipsw` (URL in `UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml`).
2. Partition per the [dual-system guide](https://unixnu.com/porting/dual-system-partition) (or dedicate `userdata`).
3. Check out `UniXNU` at the commit pinned in `configs/companion-pins.toml` (for `v1.0.0`, `24d4779e28a6536f18d42bdcb1ea5ce8f5a09009`) and build `userdata-root.img`:

```sh
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw --dry-run
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw
```

### 5. Run CI

In your fork: **Actions -> `package` -> Run workflow**, pick tag **`v1.0.1`** (do not use `main`, which is still a work in progress and not ready to flash), leave `unixnu_ref` and `nativemetal_ref` empty (pinned automatically by `configs/companion-pins.toml`; historical `v1.0.0` requires `unixnu_ref=24d4779e28a6536f18d42bdcb1ea5ce8f5a09009`), and set `os=macos`, `page_size=16k`, `ram` (`8gb`/`12gb`/`16gb`/`all`), `init_data=true`, and `data_size_gib` if needed. Download `images-macos-16k-*` (and optionally back up `installation-seed-macos-16k`).

### 6. Flash (Match RAM SKU)

```sh
# First install: flash root image
fastboot flash userdata out/sheng/macos-27.3-26C5035r/sheng_macos/userdata/userdata-root.img
fastboot reboot bootloader

# Pick boot-8gb.img / boot-12gb.img / boot-16gb.img matching your RAM SKU
fastboot boot boot-8gb.img
# Or flash active slot (boot_a / boot_b)
fastboot flash boot_a boot-8gb.img
```

## Additional Features & Fixes (Fork Contributions)

This branch builds on upstream `UniXNU-sheng` (`macOS 27.3 / 26C5035r`) with the following tablet-focused features, UI improvements, and upstream integration fixes:

### Input, Keyboard & Stylus
- **Xiaomi Focus Pen (English UI & full stack)**: Restored native Focus Pen BLE pressure/button/docking support (`unixnu-focus-pen`, `Xiaomi Pen.app`, Live Activity, menu bar, and settings) with all UI strings localized to English and `AppleSmartBattery` / `ShengBattery` registry matching.
- **Gboard-grade `Touch Keyboard.app` (Bangla Phonetic, Suggestions, Writing Tools & Zero-TCC HID)**:
  - Kernel virtual HID keyboard (`ShengVkbdDevice`) plus zero-TCC Unicode paste bridge delivers English, Bangla, and Emoji with no Accessibility/TCC prompt on restart or login.
  - **Bangla Phonetic (`বাংলা ফনেটিক`, Avro/Gboard rules) & Direct Bangla (`বাংলা`) layouts** with a dedicated **`🌐` Language Switch key** and live composing preview.
  - **Live Text Suggestion Bar** (native offline `NSSpellChecker` English completions & autocorrect + curated Bangladeshi/Bangla phonetic candidates).
  - **Full Gboard feature suite**: Emoji picker (7 categories + recents), Clipboard history manager with pin/unpin, Text Editing pad (Select All/Copy/Cut/Paste/Undo/Redo/Arrow D-Pad/Line & Word jumps), Spacebar glide cursor control, Backspace swipe-left delete word, double-space period (`.` / `।`), toggleable Number Row, One-Handed mode (Left/Right/Full), floating one-tap `⌨` pill, and automatic hide when the physical pogo keyboard cover is attached (`ShengCoverAttached`).
  - **Fixed Offline Writing Tools Drawer (`✨`)**: Reliable polled selection/field capture, native `NSSpellChecker` proofreading, and live preview before apply across Proofread, Rewrite, Friendly, Professional, Concise, Bullet Points, and Case Cycle modes.
- **English `Xiaomi Fingerprint.app` & Flicker-Free Lock Screen Unlock**: Localized `Xiaomi Fingerprint.app` to English, added automatic capture retry in `sheng-fp-cli identify`, built `arm64e` PAM (`pam_sheng_fp.so`) for Terminal `sudo`, fixed macOS 27.3 Lock Screen flickering via `SecurityAgent`'s `authenticate-session-owner-or-admin` password fallback (8 s sensor window), and added a **Lock Screen fingerprint toggle** in `Xiaomi Fingerprint.app`.
- **Standalone Apps Repository (`MA-FINEX/UniXNU-sheng-apps`)**: Standalone and cross-platform apps including **Focus Notes Pro 2.1** (macOS Universal & iPadOS) have been moved to the dedicated apps repository **[`MA-FINEX/UniXNU-sheng-apps`](https://github.com/MA-FINEX/UniXNU-sheng-apps)** so this repository stays strictly focused on Xiaomi Pad 6S Pro macOS 27.3.
- **Custom macOS App Icons**: Added native CoreGraphics vector squircle `AppIcon.icns` bundles for `Camera.app`, `Touch Keyboard.app`, `Xiaomi Battery.app`, and `Xiaomi Fingerprint.app`.

### Display, External Monitors & Auto-Rotation
- **Full HiDPI scaled resolutions & smooth GPU rotation**: Preserves `RGBLayer_MinScaleFraction=4 / RGBLayer_MaxScale=4` while adopting upstream `GopFramebuffer#31` (`FullFrameRequired=1`, `IOMFBSupportsRotation=false`, `IOMFBDisableFlip=true` retained across `startDirect()`), QuartzCore `IOMFBDisplay::use_assembly_surface` (`5de5d24`), CoreUI Dynamic Island suppression (`6fcd28c`, `6fcd7b4`), and `Eraserhead_1986` rounded-display ADT properties so all scaled HiDPI resolutions (`1524×1016` through `3048×2032`) work alongside full-frame GPU rotation without portrait letterboxing.
- **True Hardware 60 Hz / 120 Hz Panel Switching (PR #301)**: Added `ShengPanelRate` (`panel-hz=60`, runtime `kern.unixnu_panel_hz`) to switch the NT36532E hardware vertical front porch (26 ↔ 2224 lines), halving panel + Dual-DSI + LPDDR5X scanout power at 60 Hz with automatic hardware fallback to 120 Hz on any underrun or drift.
- **TV / Monitor Screen Sharing (AirPlay + USB-C HDMI/DisplayPort)**: Keeps `awdl=1` without `wifi-aspm=1` stalls (upstream Issue #256) for reliable wireless AirPlay Screen Mirroring, and integrates upstream **PR #316** (extended DPCD `0x2200` / 2-lane HBR3 4K60 USB-C docks) and **PR #332** (deferred `/arm-io/dispext0` hotplug registration without 30 s unplugged hangs).
- **Hardware QSH Auto-Rotate & Rotation Lock**: 10 Hz QSH SSC accelerometer orientation (`ShengAls.c` → `ShengVkbdDevice` → `kern.unixnu_orient`) drives automatic portrait/landscape rotation via SkyLight (`SLSSetDisplayRotation`) with a top-bar **Rotation Lock** button.

### Camera & Privacy LED
- **Native `Camera.app`**: Added an Apple-style AVFoundation `Camera.app` with custom camera lens app icon (photo & video capture to `~/Pictures/Camera`, front/rear switch, highest-resolution format selection, `camera.entitlements`, excluded from `StaticTrustCache` so macOS `tccd` allows interactive Camera prompts across restarts, auto-recheck on app activation, and an **Open Photo Booth** fallback).
- **10-bit BT.709 Camera ISP & Privacy LED**: Updated `drivers/QcomCamera` to `e84684d` (`dc ivac` per-frame optimization), applied `QcomCamera` PR `#1` ([patches/qcom-camera-bt709-isp.patch](patches/qcom-camera-bt709-isp.patch): 10-bit RAW10 AE/AWB, contrast curve, 1.5× chroma boost, gain-adaptive denoising, BT.709 output), matched `ShengUvcProto.h` to BT.709 (`bMatrixCoefficients=1`), and wired `ShengVirtualUvc` to light the front green privacy LED (`ShengLed`) during active camera streaming.

### HyperOS-Style Battery, Charging, Sleep & Cooling
- **HyperOS Battery & Charging Suite (`Xiaomi Battery.app` + `sheng-power-daemon`)**: Adds a menu bar watt readout + HyperOS-style Battery & Performance dashboard with zero-password root daemon control over:
  - **Power Modes:** Battery Saver (`power-mode=1` + 60 Hz + `pmset lowpowermode 1`), Balanced (`power-mode=0`), and Performance (`power-mode=2` + 120 Hz)
  - **Charging Speed (`kern.unixnu_charge_speed`):** `120W HyperCharge Boost` (22 A), `Cool Standard` (~45 W / 9 A), and `Gentle Overnight` (~20 W / 4.2 A), always bounded by `ShengChargeThermal` PID and JEITA safety backstops
  - **Battery Protection:** Persistent `80% / 85% / 90% / 70%` charge limit (`kern.unixnu_charge_limit`), **Manual Charge Bypass** (hold current % on AC), **Nighttime Smart Charging** (80% gentle `22:30–06:30`), **Auto Battery Saver ≤ 20%**, and automatic HyperOS-grade `pmset` battery tuning (`powernap 0`, `tcpkeepalive 0`, `proximitywake 0`, `womp 0`).
- **Reliable Long-Sleep Wake & Efficiency Defaults**: Uses core-level PSCI sleep (`0x40000004`), `disp-standby=2`, `wifi-sleep-off=1`, early `requestUserActive` wake ordering in `ShengSleep.cpp`, immediate `sheng_display_standby_wake_async()` + PDC pin 1 self-healing in `ButtonProbe.cpp`, `cpufreq-cap=1800`, `cpufreq-panel-off-park=2`, `armcpu-psci-idle=2`, `native-ufs-ah8=20`, `gpu-ifpc=1`, `vsync=60` (`vsync-fixed=0`), and disabled background ML/telemetry CPU hogs (`photoanalysisd`, `mediaanalysisd`, Siri inference, `analyticsd`, `spindump`, `tailspind`).
- **macOS 27.3 Battery Health & Usage History**: Publishes `AppleSmartBattery` and child `AppleSmartBatteryPack` (`BatteryData`, `built-in=true`) for `powerd` Battery Health and includes `UniXNU` PR `#452`'s `org.unixnu.powerlog-after-unlock` LaunchDaemon for Battery Usage graphs.

### Apple Account, Cloud Storage, Wi-Fi & CI
- **Apple Account & Data Protection Keychain unlock**: Applied `AppleKeyStoreState` PR `#10` ([patches/aks-keybag-unlock-pr10.patch](patches/aks-keybag-unlock-pr10.patch)) plus `native_aks_caller_uid()` in `KeyStoreProbe.cpp` and `vmm-hide` for `AppleIDSettings`, `followupd`, `FollowUpUI`, `cdpd`, `cloudd`, and `accountsd`, fixing `secd` `-25291` / `-25308` lockouts and "Update Apple Account Settings" sign-in loops.
- **File Provider (Google Drive / OneDrive) & APFS Volume Group**: Bumped companion pins to `UniXNU 988d8af` (`csops-entitlements-teamid`, `AppleKeyStoreState 2051df3`) and `NativeMetal 100be55` (pure-GPU Turnip YCbCr CSC + persistent shader cache), applied `UniXNU` PR `#452` ([patches/unixnu-macos-volgroup-pr452.patch](patches/unixnu-macos-volgroup-pr452.patch)) to expose `MNT_EXT_ROOT_DATA_VOL` and `VOL_CAP_FMT_VOL_GROUPS`, and added one-shot boot/login `lsregister` jobs (`org.unixnu.lsregister-extensions`) so `.appex` File Provider extensions stay registered in root and user Launch Services without `-10814` errors.
- **Wi-Fi Location Services & non-destructive launchd policy**: Applied PR `#328` (`APPLE80211_M_SCAN_CACHE_UPDATED` in `WifiNet.cpp`) for Wi-Fi Location Services and PR `#329`'s atomic `disabled.plist` merge in `BootWatchdogPolicy.c`.
- **CI & Dual-Boot Packaging**: Added `macos-26-intel` runner support with prebuilt tools, fast Swift/fingerprint prechecks, and a dual-boot `ShengUfs` `"linux"` partition override in [.github/workflows/package.yml](.github/workflows/package.yml) *(fork-specific; remove that step when targeting standard `userdata`)*.

### Credits & Upstream References
- **Xiaomi Focus Pen developer**: **[ianchb](https://github.com/ianchb)** — original Focus Pen dock/BLE/pressure reverse-engineering and implementations adapted into the native macOS stack ([`ianchb/xiaomi-pen-status`](https://github.com/ianchb/xiaomi-pen-status), `GPL-2.0-only`; [`ianchb/xiaomi-sheng-thp`](https://github.com/ianchb/xiaomi-sheng-thp), `Apache-2.0`; [`ianchb/sm8550-mainline`](https://github.com/ianchb/sm8550-mainline) `qcom_battmgr.c` wire IDs `0x53–0x5b`; full attribution and license texts in [scripts/pen/UPSTREAM.json](scripts/pen/UPSTREAM.json) and [scripts/pen/licenses](scripts/pen/licenses)).
- **Original UniXNU platform & `sheng` macOS 27.3 port**: **[UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)** and **[UniXNU/UniXNU](https://github.com/UniXNU/UniXNU)** maintainers and contributors (including `rpone` for the `sheng` macOS 27.3 port and native macOS Focus Pen adaptation, and `lihaoyun6` for `UniXNU/QcomCamera#1` 10-bit BT.709 ISP improvements).

## Record and License

See [porting.toml](porting.toml) for subsystem records. Licensed under [BSD-2-Clause-Patent](LICENSE).
