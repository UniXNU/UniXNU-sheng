# UniXNU sheng

Device support for Xiaomi Pad 6S Pro 12.4, codename `sheng`, with Qualcomm
SM8550. The device profile selects
[UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common). One
branch builds every OS profile; `--os 17|26|27` picks the target (the 27
profile is the one under active maintenance).

## Structure

| Path | Contents |
| --- | --- |
| `porting.toml` | Subsystem inputs, findings, evidence and completion criteria |
| `board.toml` | Device configuration and component selection |
| `feeds.toml` | Pinned SoC source |
| `configs/sheng_defconfig` | Device kernel settings |
| `dts/sheng.dts` | Memory, CPU selection, and peripheral configuration |
| `patches/xnu/series` | Board patches |
| `proprietary-files.txt` | Firmware input paths |
| `package/` | Device policy, display, input, and diagnostics |
| `scripts/` | Device build and inspection tools |

`Adreno740` and `AdrenoMetal` provide the GPU implementation. Shared GMU,
command database, and GPU SMMU operations are in the SoC repository's
`Sm8550Platform` kit. sheng supplies GPU votes, signed ZAP firmware,
reserved memory, and display integration. GPU initialization uses the
staged platform build. The hardware DTS contains GPU resources; the ADT
exports nodes with `unixnu,adt-name`.

`ShengUfs` includes the device's storage and persistence policy.
`ShengHidInput` and `ShengNovatekTouch` provide the input integration.
`QcomGeniSpi` provides the shared SPI controller interface.
`Ath12kWifi` supplies the Wi-Fi stack through board PCIe, MSI, DMA,
and network interfaces. The payload volume is 208 MiB. The device selects
sRGB display properties and a 120 Hz display timing request.

## Development record

Maintain [porting.toml](porting.toml) with every subsystem change. It records
hardware, configuration, procedures, findings, evidence and completion criteria.
The [device page](https://unixnu.com/devices/sheng) renders this record.
Maintainers and agents follow the [same guide](https://unixnu.com/porting/records).
The required `Porting record` CI check validates structure, component coverage
and updates to findings or evidence for changed code.

This repository owns the ShengUfs, ShengHidInput, ShengNovatekTouch and
ShengPreflight submodules. Shared components come from the selected profiles
and UniXNU catalog. Read the [UFS guide](https://unixnu.com/porting/ufs) before
changing storage resources or policy.

## Build

One command from this repository builds everything: dependencies, preflight,
patches, kernel, package, firmware, payload, boot image and the manifest.

```sh
UNIXNU_UNIQUE_CHIP_ID=<8 hex digits> scripts/package.sh --os 27 --uefi ../uefi-sheng
```

- The firmware inputs come from the official fastboot archive pinned in
  `board.toml` `[firmware.image]`: the preflight downloads it with concurrent
  HTTP ranges, keeps only the porting inputs, deletes the archive and
  generates the `Binaries/sheng` modules the firmware volume builds from.
  Extracted firmware lives in no repository.
- `UNIXNU_UNIQUE_CHIP_ID` is the platform seed of the device, 8 hex digits.
  It is baked into the images and stays out of every repository.
- The kernelcache, trust caches and OS volumes come from the IPSW the OS
  profile pins; the generated GPU headers come from the pinned sources the
  kernel archives fetch.
- Outputs land under `out/sheng/<profile>/<config>/` of the UniXNU checkout:
  `boot/boot.img`, `payload/payload.img`, `kernel/kernel.macho` and
  `package.manifest.json`.
- `--check` stops after deps, preflight and patches; `--no-deps` skips
  fetching on a machine whose sources are already pinned.

See the [packaging script](https://unixnu.com/porting/packaging) page for the
fixed steps, the board.toml keys and the verification the run performs.


## Fingerprint development draft

Fingerprint is opt-in (`fingerprint=1`). The macOS runtime now selects the native
App/root service/PAM bundle automatically. Merge UniXNU #347 before this device
PR #168. Host build and user-reported CLI DB/enrollment results do not qualify
initial system login. The CryptoTokenKit adapter publishes separate authentication and key-management
identities backed by per-operation fingerprint authorization. The retired screensaver
Authorization Plug-in is removed. OpenHanko's MIT device-authentication lifecycle
is adapted to the existing FPC/KeyMint backend; native lock-screen and initial
login behavior still require device validation. The optional desktop monitor
reports actual sensor preparation and terminal results. Native keybag registration
and password-free keychain unlock remain unresolved. See scripts/fp/README.md.
Stock signed fpcsheng.mbn and keymint.mbn must be supplied in
`.cache/firmware/qcom/sm8550/sheng/`; the runtime checks their pinned sizes/hashes
and packages them automatically. Missing or mismatched firmware stops packaging.
No TA binaries, tokens or templates are tracked.

```sh
python3 scripts/check-fingerprint-host.py
clang -Wall -Wextra -Werror -O2 -Ipackage scripts/sheng-fp-cli.c -o /tmp/sheng-fp-cli
clang -Wall -Wextra -Werror -O2 -arch arm64 -bundle -Ipackage scripts/fp/pam_sheng_fp.c -lpam -o /tmp/pam_sheng_fp.so
```

These commands build host artifacts only. Raw TA, enrollment, RPMB and PAM actions
require separate device qualification; host compilation does not validate them.

### Large encrypted database transfer

The CLI/PAM shared transport streams encrypted blobs up to an 8 MiB host file
bound through packets no larger than 4 KiB. The bound is not a TA storage quota
or a fingerprint-count increase. The inspected stock TA has five template slots
per group; this tool selects group 1. Commands 16/17 return remaining byte counts.
`sheng-fp-cli db-save` exports existing TA state without bio_init or reenrollment.
A complete export is written through a temporary file and renamed into place.
Run `python3 scripts/check-fingerprint-db-host.py` for chunk/atomic-file regressions.

### Native manager and optional sudo PAM

Normal sheng macOS packaging builds and embeds Xiaomi Fingerprint.app, a root
launchd service, protected CLI and account-bound optional sudo PAM. No target
installer or repeated administrator authorization is needed. See the
[system-service guide](scripts/fp/README.md) for stock TA inputs, first-account
binding, default-disabled sudo, recovery and standalone development builds.
