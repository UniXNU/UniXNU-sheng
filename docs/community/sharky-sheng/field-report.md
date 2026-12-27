# Field report: sheng 16GB/1TB — persistent cold boot fixed by aligning stale slot-B firmware; Sharky single-slot HyperOS + macOS menu working

## Summary

On a Xiaomi Pad 6S Pro 12.4 (`sheng`, 16GB/1TB, CN, HyperOS OS3.0.306), a flashed UniXNU `boot-16gb.img` originally worked only through `fastboot boot`; cold boot from `boot_b` produced a pure black screen with no USB.

The cause on this unit was **five stale slot-B firmware partitions left by engineering unlocking**. After aligning them with the official A-slot / OS3.0.306 images (TWRP root, inactive slot only), re-flashing the same image to `boot_b`, activating b with official Fastboot and rebooting, the device cold-booted into macOS. No USB unplug was needed and no RAM temporary boot was involved.

We then replaced the standalone UniXNU boot with a **Sharky single-slot dual-boot image** and exposed the existing FAT32 UniXNU payload through the backed-up `rawdump` diagnostic partition. The tablet now shows an on-device **Sharky Boot Menu** with **HyperOS** and **macOS 27.3**. Both directions were verified on hardware:

- macOS → normal Restart → Sharky menu → Volume key selects HyperOS → short Power press → Android boots in the same slot (`ro.boot.slot_suffix=_b`) with original data.
- Android → normal Restart → same Sharky menu → countdown defaults to macOS → macOS boots with Wi-Fi/touch and existing Data files intact.

No PC, cable, Fastboot command or EDL is needed for daily switching. The PC was used only for installation and backups.

## Evidence: stale slot-B firmware

Read-only SHA-256 audit through temporarily booted official TWRP. Slot A matched the stock OS3.0.306 files. Slot B differed on exactly these five partitions:

| Partition | Stale B-slot version (before) | Aligned from A-slot / stock (after) |
|---|---|---|
| `uefi` | `c2a3ce03…` | `a944b6226b352ec354d0f9e0306ad40d275d5122cc01e36f3ab1047c013e0c88` |
| `aop_config` | `caa7578d…` | `d55818eb3588cd979da8354dcbef5d9ce370306a5b58cd350dbe24c3b3ecb38c` |
| `keymaster` | `4e5f0e53…` | `1cd11b82c2e9e93c4ed2c4d2207dd637ef92f29e58a53b37f63ed81911b32446` |
| `qupfw` | `b40fc18d…` | `452ed0d37b8eddbad518fe2164c57f771db5798cbc4d424dc626a308b17a3ae2` |
| `cpucp` | `e9d5ba54…` | `923471551759cc0df1afb08d93ca6cf8299d988658e359653a662bfcb700df38` |

The other audited partitions (`xbl`, `xbl_config`, `aop`, `tz`, `hyp`, `modem`, `bluetooth`, `abl`, `dsp`, `devcfg`, `uefisecapp`, `imagefv`, `shrm`, `featenabler`, `xbl_ramdump`, `mdtp`, `mdtpsecapp`, `boot`, `init_boot`, `vendor_boot`, `dtbo`, `vbmeta`, `vbmeta_system`, `recovery`) were identical in both slots and matched stock. The five old B-slot images were backed up before alignment.

Earlier we also found a valid but stale engineering `dtbo_b` (non-empty 57-entry FDT table with a different total size) and replaced it with the official OS3.0.306 overlay. That alone did not cure cold boot. The five-partition firmware alignment is what made b-slot cold boot work. We verified this on our single 16GB/1TB unit; users with engineering-unlock history should inspect their own A/B firmware rather than assuming an inherent 16GB limitation.

## Sharky menu deployment that worked

- Board: Xiaomi Pad 6S Pro 12.4, `sheng`, 16GB/1TB.
- Active slot: b. `boot_a` was kept as stock Android recovery; the final menu does not switch slots.
- Official Sharky artifact: `zus12873/SharkyWoA-UEFI-sheng`, workflow run `51300427174`, branch `feat/macos-hyperos-dualboot`, commit `3658b49cc5`.
  - `BootShim.Dualboot.bin`: 512 bytes, SHA-256 `bdce7741283ea1cd50be2fd7390ef49fcac28014d26d3af1e34fae50146e04bd`
  - `SILICIUM_UEFI.fd` / dynamic-RAM aliases: 3,145,728 bytes, SHA-256 `7dc0cdcab0d062d7130c63de1a1dbd68371a3249ec3a4ad0765b42e49c9cdf35`
- Patcher: `SharkyWoA/SharkyWoA-sheng`, branch `feat/single-slot-multiboot`, `installer/patch_dualboot.py`.
- Patched the matching stock Android boot offline:
  - stock `boot.img`: 100,663,296 bytes, SHA-256 `d76b763a949a1a6664418d027c5a89305bb27e9262775624a4d6fc8a92220fb6`
  - output: 50,728,960 bytes, SHA-256 `71d022aadd807bcebcfbfcd0d1003c99cf45838ffd0c1836509c2efb576d2347`
  - `inspect`: `kind=single-slot-dualboot`, FD_BASE `0xa7100000`, FD_SIZE `0x300000`, original kernel/entry metadata preserved.
- Flashed the patched image to `boot_b` with Platform-Tools r34.0.5 and kept active slot b.
- Deployed the existing FAT32 `payload.img` (268,435,456 bytes, SHA-256 `80e3a1acfd474c3b7487a6a2b143aacf8b55c1cb89b25a81e9367daef845a35c`) to the start of `rawdump` (300 MiB diagnostic partition, LUN0 sectors 80384–157184) using TWRP root. The full original `rawdump` and `boot_b` were backed up first; SHA-256 readback matched. No GPT changes, no partition resize, no Android data touched.
- The FAT volume contains `EFI/UniXNU/unixnu.toml`, `Payloads/kernel.macho`, GPU addon, trustcache, ADT, vroot and `scratch-data.img`. Sharky UEFI discovered it through SimpleFileSystem as the macOS 27.3 entry.
- First cold boot displayed HyperOS and macOS 27.3; the countdown auto-entered macOS. Selecting HyperOS from a macOS restart uses Sharky's same-slot SDAM2 one-shot BootShim path, not an A/B slot switch.
- Android ADB verified `sys.boot_completed=1`, `ro.boot.slot_suffix=_b`, `ro.build.display.id=BP2A.250605.031.A3`. A normal Android reboot returned to the same menu and a second transition to macOS succeeded without host commands.

## 12GB/512GB adaptation

The sibling file `sheng_12gb_512gb_guide_zh-CN.md` is a detailed Chinese guide for a 12GB/512GB unit. It covers fetching the official artifact, generating a machine-specific patched boot with the 12GB alias, required backups, deploying that machine's own FAT payload, first-boot acceptance and rollback.

**Never flash another unit's boot/rawdump backup or the 16GB boot image.** The 12GB procedure uses the same official universal dynamic-RAM build and is derived from the verified 16GB run; it should be validated on the 12GB device using the same backup/rollback procedure.

## References

- UniXNU-sheng: https://github.com/UniXNU/UniXNU-sheng
- Sharky UEFI branch: https://github.com/zus12873/SharkyWoA-UEFI-sheng/tree/feat/macos-hyperos-dualboot
- Official artifact run: https://github.com/zus12873/SharkyWoA-UEFI-sheng/actions/runs/51300427174
- Single-slot installer/patcher: https://github.com/SharkyWoA/SharkyWoA-sheng/tree/feat/single-slot-multiboot
- YF-97 field guide: https://github.com/YF-97/sheng-macos-cn306-guide/tree/main/dual
