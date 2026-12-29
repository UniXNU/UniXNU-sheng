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
| Internal Display | ✅ Working | 120 Hz dual-DSI, DPU 9.0 multi-layer scanout (3 default, up to 4), UBWC 4.0, HW VSync, backlight |
| External Display | ✅ Working | USB-C DP Alt-Mode, DPU 9.0 UBWC 4.0, HW VSync, hotplug |
| Video Decode | ✅ Working | `QcomIris` + VideoToolbox HW decode (H.264 / HEVC / VP9 / AV1) |
| Storage | ✅ Working | Native UFS root, persistent APFS Data |
| Touch | ✅ Working | Novatek SPI touch, palm rejection, wake recovery |
| Keyboard & Input | ✅ Working | Pogo cover, trackpad, backlight, lid Hall, USB/BT keyboards & mice |
| USB-C & OTG | ✅ Working | DWC3 Device + xHCI Host/OTG (drives, docks, hubs), UCSI, PS5169 |
| Wi-Fi & Net | ✅ Working | WCN7850 2.4/5 GHz, AWDL, USB Ethernet |
| AirDrop | ✅ Working | Everyone only |
| Bluetooth | ✅ Working | WCN7850 HCI, audio & HID |
| Audio & Mic | ✅ Working | 8-speaker Dolby/CS35L43 HAL, 4-mic SoundWire |
| Battery & Charge | ✅ Working | Dual-gauge, PD/MiPPS, official thermal & bypass, pogo coordination |
| Sleep & Wake | ✅ Working | Display standby, lid/power-button sleep & wake, core PSCI wait |
| Ambient Light | ✅ Working | QMI/SNS ALS auto-brightness |
| Touch ID | ✅ Working | Native Touch ID (FPC1020 + `NativeTouchID` / `sheng-biometricd`, auto TA extraction) |
| Buttons & LED | ✅ Working | Power/volume keys, status LED |
| Camera | ✅ Working | Virtual UVC 1.1 (`QcomCamera` via `cam=1`) |
| Apple Services | ✅ Working | Apple ID / iCloud, Mac App Store, AirPlay, Apple Music |

### Checking internal display layers

On macOS 27.3 (`26C5035r`), take two snapshots with
`sysctl -n kern.unixnu_disp_diag` during native video playback on the internal
panel. Compare the `[dpu9 layers]` **latched** counters for 0 through 4 layers.
Three layers are enabled by default (four is the limit via `dpu-layers=4`). The compositor can combine several windows into one surface.

The `[dpu9 motion]` row counts successful submissions. `flip` updates addresses,
`cursor` moves a pointer, `combined` moves the dedicated cursor and switches
desktop buffers in one flush, `video` moves a video plane, and `full` programs
the entire route. `split_crop` and `fallback` are subsets. A submission can
still be waiting for the panel. Check the latched counters separately.
Use `dpu-layers=4` to exercise the dedicated cursor in slot 3.

The `[dpu9 video]` row counts video submissions and transitions off video.
After a flush, `done` requires the CTL bits to clear and both DSI links to
advance. `wait_left` and `wait_right` count submissions that waited on one
link. `catchup` counts cases where the slower link caught up while its peer
stayed still. Check `superseded` when a stop replaces a pending flush.

The sheng builder stages its own frontend for the pinned GopFramebuffer
`9c23b508` on `26C5035r`. It verifies the two source files before patching
build copies. When updating the pin, review the patch and both sets of
hashes in `scripts/sheng_dpu9_frontend.py`. The iPadOS build keeps the
shared frontend. Use `dpu-layers=1` for a single-layer comparison.

**Device retest pending.** With screen capture and mirroring off, play two
distinct native videos side by side, then in picture-in-picture, and move the
pointer. Compare the counters over each interval.

- `[planes in]` shows which slots received new surfaces and how many YUV
  requests were accepted. An unchanged YUV count can mean the application
  or compositor already combined the videos.
- `[planes out] desktop_pair_cursor` increases only on a confirmed frame
  with a panel-sized RGB layer, two distinct video backings and a small top
  RGB plane on slot 3. `active=f yuv=6` is one possible layout. These masks
  describe the last confirmed frame.
- `[video store]` counts fenced CPU writeback for updated NV12 and P010
  planes. Check for increases in `fail` or `stale` and watch `max_us` on
  high-resolution video.

On sheng, save a sample before and after each scene. Keep these files
private. The first line contains a boot identifier.

```sh
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > before.txt
# Exercise the scene, then run the second capture.
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > after.txt
```

On the host, run `python3 scripts/read-dpu9-frames.py before.txt after.txt`.
Exit 0 requires increases in `latched4`, `four_dual` and `desktop_pair_cursor`.
Exit 1 means the interval did not establish that combination. Exit 2 means
the samples cannot be compared. Check `store_fail`, `stale` and the visible
picture even when the counters confirm the layer combination.

Run the host checks from this repository with the pinned companion
checkouts in sibling directories. Pass `--gop` and `--kit` to the frontend
check for other checkout locations.

```sh
python3 scripts/check-sheng-dpu9-frontend-host.py
python3 scripts/check-dpu9-planar-host.py
python3 scripts/check-plane-diag-host.py
python3 scripts/check-dpu9-video-diag-host.py
python3 scripts/check-vmm-hide-policy-host.py
python3 scripts/check-sheng-dp-host.py
```

## Setup, CI Build, and Flashing

### 1. Fork and Select Release

Fork [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng). Run CI from the latest Release tag or `main`.

> **Note**: [configs/companion-pins.toml](configs/companion-pins.toml) pins `UniXNU`, `NativeMetal`, and `uefi-sheng` automatically, so leave `unixnu_ref` and `nativemetal_ref` empty.

### 2. Account, Seed, and Data Size

- **Username / Password**: Default admin is `unixnu` (auto-login, OOBE skipped). Set GitHub Secret `UNIXNU_LAB_PASSWORD` (defaults to `password`; change after login). Local builds accept `--user NAME:PASSWORD` in `make-macos-data-seed.py`.
- **Seed (optional)**: Input `unique_chip_id` or Secret `UNIXNU_UNIQUE_CHIP_ID` (8 hex digits, default `00000001`). Fresh Data initialization (`aks-data-identity=2`) generates a unique AKS ID per device, while normal boots/upgrades default to `aks-data-identity=1` to preserve existing keychains and Apple ID logins; a custom seed also sets unique Wi-Fi/BT MACs.
- **Data Size (`data_size_gib`)**: Default `210` GiB (`215` GiB on iPadOS 27). Set `data_size_gib` for dual-boot or partitions under 210 GiB (used when `init_data=true`).

### 3. Optional Proprietary Files

- **Apple Music FairPlay (optional)**: Works via `MusicBridge` (EME) out of the box. For native FairPlay, extract `libCoreFP.so`, `libFPDIFor3P.so`, `libCoreADI.so`, `libCoreLSKD.so`, and `libstoreapi.so` from an `arm64-v8a` Android Apple Music APK to `/private/var/db/unixnu-corefp/lib/` on the tablet and reload `org.unixnu.corefp-helper`.

### 4. Official Apple IPSW and Root Image (First Install)

1. Download Apple's `UniversalMac_27.3_26C5035r_Restore.ipsw` (URL in `UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml`).
2. Partition per the [dual-system guide](https://unixnu.com/porting/dual-system-partition) (or dedicate `userdata`).
3. Check out `UniXNU` at the commit pinned in `configs/companion-pins.toml` and build `userdata-root.img`:

```sh
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw --dry-run
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw
```

### 5. Run CI

In your fork: **Actions -> `package` -> Run workflow**, pick the latest Release tag or `main`, leave `unixnu_ref` and `nativemetal_ref` empty (pinned automatically by `configs/companion-pins.toml`), and set `os=macos`, `page_size=16k`, `ram` (`8gb`/`12gb`/`16gb`/`all`), `init_data=true`, and `data_size_gib` if needed. Download `images-macos-16k-*` (and optionally back up `installation-seed-macos-16k`).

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

## Record and License

See [porting.toml](porting.toml) for subsystem records. Licensed under [BSD-2-Clause-Patent](LICENSE).
