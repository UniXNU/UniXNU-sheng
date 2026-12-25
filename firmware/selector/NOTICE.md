# NOTICE: firmware/selector

This pre-UEFI bare-metal selector (`BSD-2-Clause-Patent`) is adapted for Xiaomi Pad 6S Pro (`sheng`, SM8550) persistent 3-OS cold boot (`macOS 27.3` + `Debian Linux` + stock `HyperOS`).

## Upstream Attribution

- **@lenzhang** ([`lenzhang/UniXNU-xiaomipad8pro`](https://github.com/lenzhang/UniXNU-xiaomipad8pro)):
  Originated the pure BSD-2-Clause-Patent `bootflag.h` SPMI SDAM state machine (`0x7149` / `0x7148`), strict FDT `/chosen/bootargs` verifier (`selector_fdt.h`), `selector.c` MMIO/SPMI observer/owner implementation, and exhaustive host C99 test suite (`tests/test_bootflag.c`).
- **@ALXP-DANIEL** ([`xiaomi-pad-8-pro-development/android_device_xiaomi_piano-uefi`](https://github.com/xiaomi-pad-8-pro-development/android_device_xiaomi_piano-uefi)):
  Originated the `PIANO-UEFI-SEL1` 80-byte metadata trailer layout, second-instruction kernel branch redirect, register save/restore sequence, and splash framebuffer cache maintenance contract (`BSD-2-Clause-Patent`). No GPL-licensed code from `piano-uefi/selector/keys.c` is used.
- **@UniXNU** ([`UniXNU/UniXNU-sheng`](https://github.com/UniXNU/UniXNU-sheng) & [`UniXNU/uefi-sheng`](https://github.com/UniXNU/uefi-sheng)):
  `sheng` button/SPMI register addresses (`0x013`, `0x18D`, `0x071`), PSCI reset contract, and `0xB8000000 + 0x02B00000` `cont_splash` framebuffer region.
