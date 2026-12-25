# Building and Flashing UniXNU on sheng (Single Boot and Dual Boot)

This guide covers building and flashing macOS 27.3 and iPadOS images for Xiaomi Pad 6S Pro 12.4 (`sheng`, SM8550) in both **single-boot** and **dual-boot** layouts.

## Single Boot vs Dual Boot

| Aspect | Single Boot | Dual Boot |
| --- | --- | --- |
| Target root partition | `userdata` (`/dev/block/sda29`, ~232.36 GiB on 256 GB units) | `unixnu` (`/dev/block/sda30`, carved from the tail of `userdata`) |
| Android coexistence | Overwrites Android `userdata` | Keeps Android on the shrunken `userdata` partition |
| `ShengUfs` lookup | Uses stock upstream `"userdata"` lookup | Requires `boot_mode=dual` patch (prefers `"unixnu"`, falls back to `"userdata"`) |
| `data_size_gib` | Empty (`board.toml` default: `210` GiB macOS, `215` GiB iPadOS 27) | Required: `unixnu_gib - 18` (or leave 4–6 GiB margin) |
| Root image flash command | `fastboot flash userdata userdata-root.img` | `fastboot flash unixnu userdata-root.img` |
| Boot method | `fastboot boot boot-<ram>gb.img` or `fastboot flash boot_a` | `fastboot boot boot-<ram>gb.img` or A/B slot (`boot_a` Android, `boot_b` UniXNU) |

---

## GitHub Actions Workflows

Four manual workflows are available under `.github/workflows/`:

1. **`multiboot (HyperOS + macOS + ESP)`** ([multiboot.yml](../.github/workflows/multiboot.yml))
   - Persistent cold-boot multiboot workflow inspired by `mccding/UniXNU-xiaomipad6spro` (`BSD-2-Clause-Patent`).
   - Emits `esp-bundle` (`/EFI/UniXNU/` for a FAT32 `esp` partition with **macOS**, **HyperOS**, **Fastboot**, plus templates for **Linux** and **Windows 11 ARM64**) and `multiboot-uefi` (`uefi-payload.bin`, `selector.bin`, `pack-multiboot.py`, and test `boot-<ram>gb.img`).
   - Uses open-source `ShengUfsBlockIoDxe` (read-only UFS ESP reader), SPMI SDAM `0x7149`/`0x7148` boot-menu actions, and the bare-metal `sheng-selector` so a single `< 96 MiB` `boot_a.img` boots both HyperOS and the UEFI menu.
2. **`package (single / dual boot)`** ([package-boot-modes.yml](../.github/workflows/package-boot-modes.yml))
   - Unified workflow modeled on upstream `package.yml`.
   - Supports `boot_mode=single` and `boot_mode=dual`.
   - In `dual` mode, patches `drivers/ShengUfs/RootLayout.h` to select the `unixnu` partition first (falling back to `userdata` if absent).
   - Supports optional `build_root_storage=true` (macOS only) to emit `userdata-root.img.zst` alongside `boot-<ram>gb.img`.
   - Isolates `data.dbr` Actions caches by `boot_mode` and `data_size_gib` so single-boot and dual-boot seeds do not collide.
   - Works zero-config on forks: when `UNIXNU_LAB_PASSWORD` is unset, CI creates user `unixnu` with password `password` and auto-login. Change this password after first login.
3. **`package`** ([package.yml](../.github/workflows/package.yml))
   - Unmodified upstream workflow for single-boot boot images (`macos`, `27`, `26`, `17`). Does not build `userdata-root.img.zst`.
4. **`sheng macOS lab`** ([macos-lab.yml](../.github/workflows/macos-lab.yml))
   - Unmodified upstream macOS 27.3 workflow. Builds both `boot-*.img` and `userdata-root.img.zst` when `root_storage=true`. Requires the `UNIXNU_LAB_PASSWORD` repository secret on the first run.

### Workflow Inputs (`package-boot-modes.yml`)

| Input | Default | Description |
| --- | --- | --- |
| `boot_mode` | `single` | `single` (stock `userdata`) or `dual` (`unixnu` partition with `userdata` fallback) |
| `os` | `macos` | Target OS profile: `macos`, `27`, `26`, or `17` |
| `page_size` | `16k` | `16k` (16 KiB CPU / 4 KiB GPU hybrid, default for `macos`/`27`) or `4k` |
| `ram` | `all` | `8gb`, `12gb`, `16gb`, or `all` |
| `data_size_gib` | `""` | Leave empty for single boot (`board.toml` default). Required for dual boot on `macos`/`27`. |
| `menu_timeout` | `5` | UEFI menu timeout in seconds for macOS (gives time to select *Initialize macOS Data and boot*) |
| `build_root_storage` | `false` | Set `true` (macOS only) to also build `userdata-root.img.zst` |
| `init_data` | `true` | Create a new `data.dbr` seed if no cached seed exists |
| `unique_chip_id` | `""` | Optional 8-hex-digit platform seed (defaults to `UNIXNU_UNIQUE_CHIP_ID` secret or `00000001`) |
| `unixnu_ref` | `""` | Optional `UniXNU/UniXNU` branch or commit (defaults to matching branch or `main`) |

### Calculating `data_size_gib` (Dual Boot)

Both the root image and the diagnostic log reserve live inside the target partition (`board.toml`):

- macOS 27.3 root image (`OS` + `SystemOS` + `App` + `.vroot` tables): ~16.4 GiB
- End-of-partition log reserve (`log-reserve`): 1 GiB
- Minimum overhead: **17.4 GiB** (leave 4–6 GiB extra margin so future root image growth does not collide with Data)

| `unixnu` Partition Size | Recommended `data_size_gib` | Max Safe `data_size_gib` |
| --- | --- | --- |
| 64 GiB | `42` | `45` |
| 100 GiB | `78` | `81` |
| 128 GiB | `106` | `109` |
| 200 GiB | `178` | `181` |
| 215 GiB *(16 GB Android + 2 GB ESP)* | `192` | `196` |
| 224 GiB | `200` | `204` |

---

## Single-Boot Build and Flash

### 1. Build via GitHub Actions

Run **`package (single / dual boot)`** from the GitHub Actions UI or with `gh`:

```sh
# First installation (builds both boot-8gb.img and userdata-root.img.zst)
gh workflow run package-boot-modes.yml \
  -f boot_mode=single \
  -f os=macos \
  -f page_size=16k \
  -f ram=8gb \
  -f menu_timeout=5 \
  -f build_root_storage=true \
  -f init_data=true

# Subsequent boot-image-only updates (reuses cached data.dbr)
gh workflow run package-boot-modes.yml \
  -f boot_mode=single \
  -f os=macos \
  -f page_size=16k \
  -f ram=8gb \
  -f build_root_storage=false
```

Replace `ram=8gb` with `12gb`, `16gb`, or `all` to match your tablet SKU.

### 2. Local Build (macOS host)

```sh
scripts/package.sh --os macos --ram 8gb --init-data --uefi ../uefi-sheng
```

### 3. Flash and First Boot (Single Boot)

Download the workflow artifacts (`images-single-macos-16k-8gb` and `root-storage-macos-16k`):

```sh
# Decompress the root image
zstd -d userdata-root.img.zst

# Reboot the tablet into fastboot mode, then flash userdata (erases Android data)
fastboot flash userdata userdata-root.img

# Temporary test boot (does not overwrite the boot partition)
fastboot boot boot-8gb.img

# Or flash permanently to your active boot slot (replace boot_a with boot_b if needed)
fastboot flash boot_a boot-8gb.img
```

On the first boot:
1. When the UEFI menu appears, press **Volume Down** and select **Initialize macOS Data and boot** (or **Install and boot** on iPadOS).
2. Confirm initialization. macOS skips Setup Assistant and logs in automatically as `unixnu`.
3. Change the default password immediately after login.
4. On subsequent boots, let the menu select the default **Boot** entry so your Data volume is preserved.

---

## Dual-Boot Partitioning, Build, and Flash

Dual boot shrinks Android's F2FS `userdata` partition and creates a dedicated `unixnu` partition at the tail of `/dev/block/sda`, following the upstream [dual-system partition guide](https://unixnu.com/porting/dual-system-partition).

### 1. Partition the Device (One-Time Setup)

Requirements:
- A compatible TWRP recovery with root ADB and working `/data` decryption.
- `UniXNU/UniXNU` checked out on the host (`scripts/dual_sys/partition.py`).
- A C compiler (`gcc` on an `aarch64` Linux host, or `aarch64-linux-gnu-gcc` on `x86_64` Linux).
- Use a **USB-A to USB-C cable** (or USB-A hub) if USB-C to USB-C causes power-role negotiation loops.

#### Clone `UniXNU` and build `f2fs-shrink`

```sh
git clone https://github.com/UniXNU/UniXNU.git
cd UniXNU
mkdir -p out/dual_sys

# On an aarch64 Linux host:
gcc -static -O2 -Wall -Wextra -Werror \
  scripts/dual_sys/f2fs-shrink.c -o out/dual_sys/f2fs-shrink

# On an x86_64 Linux host:
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
  scripts/dual_sys/f2fs-shrink.c -o out/dual_sys/f2fs-shrink

file out/dual_sys/f2fs-shrink
```

Confirm `file` reports a statically linked AArch64 ELF binary.

> **HyperOS F2FS superblock note:** Some HyperOS kernels write 3 non-zero vendor bytes into the trailing padding of `version[256]` (bytes `1920..1923`) in superblock 0 only, causing `f2fs-shrink probe` to stop with `unsupported F2FS geometry or disagreeing superblocks` even though all geometry fields match. Inspect superblocks 0 and 1 first; if the only difference is inside `1920..1923`, patch `memcmp(s, t, 3072)` in `scripts/dual_sys/f2fs-shrink.c` to `memcmp(s, t, 1920) || memcmp(s + 1924, t + 1924, 3072 - 1924)` and recompile.

#### Plan, apply, and verify the split

Boot into TWRP, decrypt and mount **Data** (check `adb shell mount | grep /data`), and keep MTP disabled:

```sh
# 1. Inspect current GPT layout
python3 scripts/dual_sys/partition.py inspect

# 2. Preview the split (example: 224 GiB for unixnu, leaving ~8.36 GiB for Android)
python3 scripts/dual_sys/partition.py plan \
  --size-gib 224 --helper out/dual_sys/f2fs-shrink \
  --output out/dual_sys/preview

# 3. Apply the split (type the exact confirmation phrase shown at the prompt)
python3 scripts/dual_sys/partition.py apply \
  --size-gib 224 --helper out/dual_sys/f2fs-shrink \
  --output out/dual_sys/applied
```

Wait until `GPT readback passed` appears. Keep `out/dual_sys/applied/` — it stores the original GPT backups (`gpt-primary.before` and `gpt-backup.before`).

Reboot into TWRP to refresh the kernel partition table, mount **Data**, and verify:

```sh
adb reboot recovery
# Mount/decrypt Data in TWRP, then run:
python3 scripts/dual_sys/partition.py verify --plan out/dual_sys/applied/plan.json
adb reboot system
```

> **If `/data` fails to mount after shrinking** with `F2FS-fs (sda29): Wrong journal entry` (`Structure needs cleaning`): run `adb shell fsck.f2fs -f /dev/block/sda29` and retry mounting `/data`. If `fsck.f2fs` cannot repair it and you do not need existing Android data, use TWRP **Wipe → Format Data** and reboot to Android once. This formats only the shrunken `userdata` (`sda29`) and leaves `unixnu` (`sda30`) untouched.

### 2. Build Dual-Boot Images via GitHub Actions

Run **`package (single / dual boot)`** with `boot_mode=dual` and your calculated `data_size_gib`:

```sh
# First dual-boot installation (example: 224 GiB unixnu -> data_size_gib=200)
gh workflow run package-boot-modes.yml \
  -f boot_mode=dual \
  -f os=macos \
  -f page_size=16k \
  -f ram=8gb \
  -f data_size_gib=200 \
  -f menu_timeout=5 \
  -f build_root_storage=true \
  -f init_data=true

# Subsequent dual-boot boot-image-only updates
gh workflow run package-boot-modes.yml \
  -f boot_mode=dual \
  -f os=macos \
  -f page_size=16k \
  -f ram=8gb \
  -f data_size_gib=200 \
  -f build_root_storage=false
```

*(If you already built `userdata-root.img.zst` previously, you can set `build_root_storage=false` — the root image contents are identical between single boot and dual boot.)*

### 3. Flash and Boot (Dual Boot)

Download `images-dual-macos-16k-8gb` (and `root-storage-macos-16k` if needed):

```sh
zstd -d userdata-root.img.zst

# Flash the root image to unixnu (NEVER userdata in dual-boot mode)
fastboot flash unixnu userdata-root.img
```

Choose how you want to boot UniXNU:

- **Option A — Temporary boot (safest; keeps Android boot slots untouched):**
  ```sh
  fastboot boot boot-8gb.img
  ```
  Normal reboots return to Android.

- **Option B — A/B slot dual boot:**
  Keep stock Android on `boot_a`, and flash UniXNU to `boot_b`:
  ```sh
  fastboot flash boot_b boot-8gb.img

  # Switch to UniXNU:
  fastboot set_active b && fastboot reboot

  # Switch back to Android (from fastboot):
  fastboot set_active a && fastboot reboot
  ```

On the first UniXNU boot, press **Volume Down** at the UEFI menu and select **Initialize macOS Data and boot**.

---

## Persistent Multiboot (HyperOS + macOS via `esp`, Extensible to Linux & Windows 11)

Unlike the standard embedded-ramdisk `boot.img` (~190+ MiB), persistent multiboot keeps `boot_a` under the stock **96 MiB** limit by wrapping:
1. Your **stock HyperOS v4 `boot.img`** kernel (intact; second instruction redirected to the selector).
2. **`sheng-selector`** (`firmware/selector/`, bare-metal AArch64 EL1, SPMI SDAM `0x7149`/`0x7148`).
3. **`BootShim + SILICIUM_UEFI.fd`** with open-source **`ShengUfsBlockIoDxe`** (read-only UFS ESP reader) and `action = "android"` / `action = "fastboot"` menu actions.

All large OS payloads live on a shared **FAT32 `esp` partition** (1–2 GiB). Holding **Volume Up** at power-on bypasses UEFI straight into HyperOS; holding **Volume Down** enters Fastboot; selecting **HyperOS (Android)** in the UEFI menu writes a one-shot flag (`0xA1`) to SPMI SDAM `0x7149` and reboots directly into HyperOS.

### 1. Partition Layout for Multiboot

| Partition | Device Node (256 GB UFS) | Example LBA Range (4096 B/sector) | Size | Filesystem / Purpose |
| --- | --- | --- | --- | --- |
| `userdata` | `/dev/block/sda29` | `3094592..7006835` | ~14.9 GiB (~16 GB) | Stock **HyperOS (Android)** (F2FS) |
| `esp` | `/dev/block/sda30` | `7006976..7495167` | ~1.86 GiB | Shared **FAT32** (`boot, esp`): `/EFI/UniXNU/`, optional `/EFI/Debian/`, `/EFI/Microsoft/Boot/bootmgfw.efi` |
| `unixnu` | `/dev/block/sda31` | `7495168..64006911` | ~215.58 GiB | **macOS 27.3** root image + persistent Data volume (`data_size_gib=192`) |
| *(Optional)* `linux` | — | — | — | Linux rootfs (ext4 / btrfs) |
| *(Optional)* `win` | — | — | — | Windows 11 ARM64 (NTFS; requires WOA SM8550 ACPI + drivers) |

#### Manual partitioning in TWRP (`parted`)

If starting from a fresh wipe (no existing Android data to preserve), remove `sda29` (`userdata`) and recreate `userdata`, `esp`, and `unixnu` with 4K-aligned sectors:

```sh
adb shell /sdcard/parted /dev/block/sda
# Inside parted:
unit s
rm 29
mkpart userdata ext4  3094592s  7006835s
mkpart esp      fat32 7006976s  7495167s
set 30 esp on
mkpart unixnu   ext4  7495168s  64006911s
print
quit
```

> **TWRP `parted` notes:**
> - Older TWRP `parted` (3.2) rejects `f2fs` as a token; pass `ext4` to `mkpart` (this only sets the GPT type GUID), then format `userdata` via TWRP **Wipe → Format Data** or HyperOS fastboot.
> - Format `esp` with `mkfs.fat` (`mkfs.vfat` is usually absent in TWRP):
>   ```sh
>   adb shell mkfs.fat -F32 -s1 -n SHENGESP /dev/block/sda30
>   adb shell 'mkdir -p /mnt/esp && mount -t vfat /dev/block/sda30 /mnt/esp && df -h /mnt/esp && umount /mnt/esp'
>   ```
> - If you reflash stock HyperOS afterward and `fastboot flash userdata` fails with `Image is too large for the partition` (because `userdata` was shrunk), format `userdata` (`fastboot format:f2fs userdata` or TWRP Format Data) and boot HyperOS once. This leaves `esp` and `unixnu` intact.

### 2. Build Multiboot Artifacts via GitHub Actions

Use **`multiboot.yml`** on **`macos-26`** (Xcode 26 / Apple Clang is required for macOS 27.3 `arm64e` PAC ABI compatibility with Apple's prelinked kexts):

```sh
gh workflow run multiboot.yml \
  -f runner=macos-26 \
  -f os=macos \
  -f page_size=16k \
  -f ram=8gb \
  -f macos_part_label=unixnu \
  -f data_size_gib=192 \
  -f menu_timeout=8 \
  -f build_root_storage=false \
  -f init_data=true
```

Set `build_root_storage=true` if you also need `userdata-root.img.zst`.

Download both artifacts from the completed run:

```sh
mkdir -p ~/Downloads/multiboot-macos
gh run download <RUN_ID> -D ~/Downloads/multiboot-macos
```

This downloads:
- `esp-bundle-macos-16k-8gb` (contains `EFI/UniXNU/unixnu.toml` and `EFI/UniXNU/Payloads/...`)
- `multiboot-uefi-macos-16k-8gb` (contains `uefi-payload.bin`, `SILICIUM_UEFI.fd`, `selector.bin`, `pack-multiboot.py`, and `boot-8gb.img`)

### 3. Stage the `esp` Partition and Flash `unixnu`

In TWRP, push `EFI/` to `/tmp/EFI` first and copy it onto the FAT32 `esp` partition with `cp -r` (pushing directly to `/mnt/esp/` fails on FAT32 with `remote secure_mkdirs failed: Operation not permitted`):

```sh
adb shell 'rm -rf /tmp/EFI'
adb push ~/Downloads/multiboot-macos/esp-bundle-macos-16k-8gb/EFI /tmp/EFI
adb shell 'mkdir -p /mnt/esp && (mountpoint -q /mnt/esp || mount -t vfat /dev/block/sda30 /mnt/esp) && rm -rf /mnt/esp/EFI && cp -r /tmp/EFI /mnt/esp/ && rm -rf /tmp/EFI && sync && ls -lh /mnt/esp/EFI/UniXNU /mnt/esp/EFI/UniXNU/Payloads && umount /mnt/esp'
```

Reboot to Fastboot and flash `userdata-root.img` to **`unixnu`** (NEVER `userdata`) if it is not already flashed:

```sh
adb reboot bootloader
fastboot flash unixnu userdata-root.img
```

### 4. Pack `multiboot-boot_a.img` with Your Stock HyperOS `boot.img`

Use the stock `images/boot.img` from your HyperOS fastboot ROM package (or dump it beforehand with `adb exec-out 'dd if=/dev/block/by-name/boot_a bs=1048576 2>/dev/null' > stock-boot.img`), then pack and verify:

```sh
cd ~/Downloads/multiboot-macos/multiboot-uefi-macos-16k-8gb

python3 pack-multiboot.py pack \
  --stock-boot /path/to/stock-hyperos/images/boot.img \
  --uefi uefi-payload.bin \
  --selector selector.bin \
  -o multiboot-boot_a.img

# Verify the packed image (< 96 MiB, lossless round-trip check)
python3 pack-multiboot.py verify multiboot-boot_a.img
```

### 5. RAM-Test First, Then Flash Permanently

Always RAM-test before writing to `boot_a`:

```sh
fastboot boot multiboot-boot_a.img
```

1. In the UEFI menu (Vol Up / Vol Down to navigate, Power to select):
   - On the first macOS boot, select **Initialize macOS Data and boot** → confirm **Initialize Data and boot** to create the persistent Data volume inside `unixnu`.
   - After macOS reaches the desktop, reboot and also test **HyperOS (Android)** from the UEFI menu.
2. Once both macOS and HyperOS boot cleanly, check your active slot and flash permanently:

```sh
fastboot getvar current-slot
# If current-slot is a:
fastboot flash boot_a multiboot-boot_a.img
# (If current-slot is b, flash boot_b instead)
fastboot reboot
```

### 6. Updating macOS Later (ESP-Only Update)

After `multiboot-boot_a.img` is installed, future kernel/driver updates only require replacing `/EFI/` on `/dev/block/sda30` (step 3) unless `uefi-sheng` or `selector` changed.

To recover the exact original stock HyperOS `boot.img` from a packed image at any time:
```sh
python3 scripts/pack-multiboot.py unpack multiboot-boot_a.img -o recovered-stock-boot.img
```

---

## Managing GitHub Actions Caches

If you need to force a fresh `data.dbr` seed (for example after changing credentials or resetting a seed):

```sh
gh cache list
gh cache delete <CACHE_ID_OR_KEY>
```

---

## Reverting Dual Boot Back to Single Boot

To restore the original full-size `userdata` GPT layout (removes the `unixnu` partition):

1. Boot into TWRP and unmount `/data`:
   ```sh
   adb shell 'umount /data 2>/dev/null || true'
   ```
2. Push the saved pre-split GPT backups from `out/dual_sys/applied/` and read `BACKUP_LBA`, `PRIMARY_BLOCKS`, and `BACKUP_BLOCKS` from `out/dual_sys/applied/plan.env`:
   ```sh
   source ~/apps/UniXNU/out/dual_sys/applied/plan.env
   adb push ~/apps/UniXNU/out/dual_sys/applied/gpt-backup.before /tmp/
   adb push ~/apps/UniXNU/out/dual_sys/applied/gpt-primary.before /tmp/
   adb shell "dd if=/tmp/gpt-backup.before of=${DISK} bs=${SECTOR} seek=${BACKUP_LBA} count=${BACKUP_BLOCKS} conv=fsync && dd if=/tmp/gpt-primary.before of=${DISK} bs=${SECTOR} seek=0 count=${PRIMARY_BLOCKS} conv=fsync && sync"
   adb reboot bootloader
   ```
3. You can then flash `userdata-root.img` directly to `userdata` for single boot, or format Data in TWRP for stock Android.
