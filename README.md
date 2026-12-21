# UniXNU sheng

Device support for Xiaomi Pad 6S Pro 12.4 (`sheng`, Qualcomm SM8550).
This board inherits from [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common)
and builds macOS 27.3 (`--os macos`), iPadOS 27 (`--os 27`), iPadOS 26 (`--os 26`),
and iPadOS 17 (`--os 17`) from one branch.

## Page Size and GPU Defaults

- **16 KiB CPU + 4 KiB GPU hybrid (default)**: `configs/sheng_macos_defconfig` and
  `configs/sheng_ipados27_defconfig` enable `CONFIG_XNU_ARM64_16K_PAGES=y` (and
  `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`) while Adreno 740 keeps 4 KiB GPU SMMU
  page tables. Default macOS `vm_compression_limit` is `163840` (2.5 GiB at 16 KiB/page).
- **Optional 4 KiB CPU**: `configs/sheng_macos_4k_defconfig` and
  `configs/sheng_ipados27_4k_defconfig` keep `CONFIG_XNU_ARM64_16K_PAGES=n` and
  `CONFIG_XNU_NATIVE_CS_HASH_CACHE=y` (`scripts/package.sh --page-size 4k`).
  iPadOS 26 and iPadOS 17 remain 4 KiB CPU (`configs/sheng_ipados26_defconfig`,
  `configs/sheng_defconfig`).
- **NativeMetal mainline GPU backend**: `board.toml` selects `gpu_backend = "native"`
  (`NativeMetal`) by default. Pass `--gpu-backend m2v` only for legacy `metal2vulkan`/Turnip
  comparison builds.

## Repository Layout

| Path | Contents |
| --- | --- |
| `porting.toml` | Subsystem inputs, findings, evidence, and completion criteria |
| `board.toml` | Board configuration, OS overrides, component list, and payload sizing |
| `feeds.toml` | Pinned SoC source (`UniXNU-sm8550-common`) |
| `configs/` | `sheng_macos[_4k]_defconfig`, `sheng_ipados27[_4k]_defconfig`, `sheng_ipados26_defconfig`, `sheng_defconfig` |
| `dts/sheng.dts` | Memory map, CPU selection, display, and peripheral DTS |
| `patches/` | Board kernel patches (`xnu-12377/series` for OS 27, `xnu/series` for OS 17) |
| `proprietary-files.txt` | Pinned vendor firmware hashes (extracted locally, never committed) |
| `package/` | Board probes, SM8550 DPU 9.0 backend, keyboard cover, fingerprint, audio, battery, and diagnostics |
| `hal/` | macOS CoreAudio AudioServerPlugIn (`ShengAudioPlugIn`) |
| `scripts/` | Build, packaging, firmware staging, and host regression scripts |

## Submodules and Components

This repository carries the board driver submodules:

- `drivers/ShengUfs` (UFS storage, RPMB transfer, WriteBooster, 16K-safe DPU SMMU)
- `drivers/ShengHidInput` (HID touch, buttons, and Consumer Control power/volume keys)
- `drivers/ShengNovatekTouch` (NT36532E TDDI finger touch)
- `drivers/ShengPreflight` (UEFI preflight checks)
- `drivers/Ath12kWifi` (WCN7850 Wi-Fi PCIe/MHI/net stack, [iPadOS 27 scan and association checks](reports/ipados27-wifi-association.md))
- `drivers/QcaBluetooth` (WCN7850 Bluetooth UART14/HCI stack)
- `drivers/QcomDwc3` (USB XDCI/XHCI controller)
- `drivers/QcomIris` (SM8550 Iris VPU decoder and VideoToolbox paravirt host)

Shared components come from `UniXNU` and `UniXNU-sm8550-common`, including
`NativeMetal`, `Adreno740`, `GopFramebuffer`, `NativeIOA2Audio` (pure-kernel
IOAudio2 audio on iPadOS 27; macOS 27 uses stock Dolby DAP + CS35L43 HALO DSP +
CoreAudio HAL), `AppleKeyStoreState`, `SoftwareAES`, `VerifiedRoot`, and `Sm8550Platform`.

## Payload Sizes

- **macOS 27.3 (`macos-27.3-26C5035r`)**: 256 MiB FAT payload volume (`size_mib = 256`), 6 GiB managed high-memory window (`owned_memory_size = 0x180000000`) compatible across 8/12/16 GiB units.
- **iPadOS 27 (`ipados-27.0.1-24A446`)**: 256 MiB FAT payload volume (`size_mib = 256`).
- **iPadOS 26 (`ipados-26.2-23F84`)**: 192 MiB FAT payload volume (`size_mib = 192`).
- **iPadOS 17 (`ipados-17.0-21A5248v`)**: 208 MiB FAT payload volume (`size_mib = 208`).

## Building and Packaging

> [!WARNING]
> **Default Account & Password**: When `UNIXNU_LAB_PASSWORD` is not set in GitHub Secrets, CI creates the local administrator account `unixnu` with the public default password **`password`**, skips Setup Assistant (OOBE), and enables auto-login. **Change this password immediately after your first login.**

Forking and running `.github/workflows/package.yml` works **with zero required secrets**:

- `unique_chip_id` (optional input / `UNIXNU_UNIQUE_CHIP_ID` secret): defaults to public `00000001` in both CI and `scripts/package.sh`. On macOS 27.3, `aks-data-identity=2` generates and persists a unique per-device AKS identity in `/private/var/.unixnu-aks-identity-v1` on first boot. Set the input or secret to give a device its own Wi-Fi/Bluetooth MAC and platform seed.
- `data_size_gib` (optional input): overrides `[payload.runtime] data_gib` (default `210` GiB on macOS 27.3, `215` GiB on iPadOS 27) when creating a new installation Data seed. If a cached seed already exists for the same seed/OS/page-size key, CI preserves it instead of overwriting existing data.
- `init_data` (default `true`): creates a new installation Data seed automatically when no cached seed exists, and preserves the cached seed on subsequent runs.
- `header_version = 4` with `embed_ramdisk_in_kernel = true`: produces HyperOS 3 ABL-compatible Android boot header v4 images (`boot-8gb.img`, `boot-12gb.img`, `boot-16gb.img`).

Run `scripts/package.sh` locally from this repository:

```sh
# macOS 27.3 (default 16K/4K hybrid + NativeMetal + v4 header)
scripts/package.sh --os macos --uefi ../uefi-sheng

# iPadOS 27 (default 16K/4K hybrid + NativeMetal + pure-kernel NativeIOA2Audio)
scripts/package.sh --os 27 --uefi ../uefi-sheng

# Optional 4 KiB CPU build for macOS 27.3 or iPadOS 27
scripts/package.sh --os macos --page-size 4k --uefi ../uefi-sheng

# Custom Data volume size and optional platform seed
UNIXNU_DATA_GIB=128 UNIXNU_UNIQUE_CHIP_ID=<8 hex digits> scripts/package.sh --os macos --init-data --uefi ../uefi-sheng

# Dry run or preflight check without building
scripts/package.sh --os macos --dry-run
scripts/package.sh --os 27 --check --no-deps
```

Key options:

- `--os macos|27|26|17`: selects the OS profile (`macos` aliases `macos-27`).
- `--page-size 16k|4k`: selects 16 KiB CPU + 4 KiB GPU hybrid (default for `macos`/`27`) or 4 KiB CPU.
- `--gpu-backend native|m2v`: selects `NativeMetal` (default) or legacy `metal2vulkan`.
- `--ram 8gb|12gb|16gb|all`: selects the UEFI RAM memory-map target (default `8gb`).
- `--unixnu <path>`: overrides the `UniXNU` checkout path (or set `UNIXNU_ROOT`).
- `--uefi <path>`: path to `uefi-sheng`.
- `--init-data`: creates a new installation Data seed if none exists.
- `--skip-extract`: skips `extract-files.py` (do not use for full hardware packages; Touch/Keyboard/Video/Auth firmware are fetched automatically via `proprietary-files.txt`).

Outputs are written under `<UniXNU>/out/sheng/<os_profile>/<config>/`:
`boot/boot.img`, `boot/boot-<ram>gb.img`, `payload/payload.img`, `kernel/kernel.macho`, and `package.manifest.json`.

## Flashing

1. Prepare the tablet partitions following the [dual-system partition guide](https://unixnu.com/porting/dual-system-partition).
2. From the completed GitHub Actions run, download the `images-<os>-<page_size>` artifact (or use the local outputs above) and choose the image matching your RAM SKU:
   - `boot-8gb.img` (8 GiB RAM)
   - `boot-12gb.img` (12 GiB RAM)
   - `boot-16gb.img` (16 GiB RAM)
   All three use Android boot header v4 with the `UNXNFAT1` payload embedded directly inside the kernel image.
3. Reboot the tablet into fastboot mode and boot or flash the matching image:

```sh
# Temporary test boot without modifying the boot partition
fastboot boot boot-8gb.img

# Or flash to your active boot slot (replace boot_a with boot_b if needed)
fastboot flash boot_a boot-8gb.img
```

4. On first boot, macOS skips Setup Assistant (OOBE), logs in automatically as `unixnu` (default password `password`), and persists a unique AKS identity in `/private/var/.unixnu-aks-identity-v1`. Change the account password right after login.

## Development Record

Maintain [porting.toml](porting.toml) with every subsystem change. Run
`porting-record.py check` from `UniXNU` and the host test scripts under
`scripts/check-*-host.py` before opening a pull request.
