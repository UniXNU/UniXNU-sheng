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

Three manual workflows are available under `.github/workflows/`:

1. **`package (single / dual boot)`** ([package-boot-modes.yml](../.github/workflows/package-boot-modes.yml))
   - Unified workflow modeled on upstream `package.yml`.
   - Supports `boot_mode=single` and `boot_mode=dual`.
   - In `dual` mode, patches `drivers/ShengUfs/RootLayout.h` to select the `unixnu` partition first (falling back to `userdata` if absent).
   - Supports optional `build_root_storage=true` (macOS only) to emit `userdata-root.img.zst` alongside `boot-<ram>gb.img`.
   - Isolates `data.dbr` Actions caches by `boot_mode` and `data_size_gib` so single-boot and dual-boot seeds do not collide.
   - Works zero-config on forks: when `UNIXNU_LAB_PASSWORD` is unset, CI creates user `unixnu` with password `password` and auto-login. Change this password after first login.
2. **`package`** ([package.yml](../.github/workflows/package.yml))
   - Unmodified upstream workflow for single-boot boot images (`macos`, `27`, `26`, `17`). Does not build `userdata-root.img.zst`.
3. **`sheng macOS lab`** ([macos-lab.yml](../.github/workflows/macos-lab.yml))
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

| `unixnu` Partition Size (`--size-gib`) | Recommended `data_size_gib` | Max Safe `data_size_gib` |
| --- | --- | --- |
| 64 GiB | `42` | `45` |
| 100 GiB | `78` | `81` |
| 128 GiB | `106` | `109` |
| 200 GiB | `178` | `181` |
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
