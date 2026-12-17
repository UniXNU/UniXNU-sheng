# macOS keyboard cover and USB-C charge detection

Xiaomi Pad 6S Pro 12.4 (sheng, SM8550), 16 GB, macOS 27.3 build 26C5035r. Measurements were taken on 2026-12-17 CST.

## Result

With the WN8030 keyboard cover attached, a new USB-C charger attachment was not detected: Mac USB-C at boot or after unplug/replug, 120 W and DCP all reported `adap=0`. Removing the cover (without touching USB-C) restored `adap=6` PD and `UCSI connected=Yes` immediately. The charge path was sending the cover state as Xiaomi board SET property `0xe4` (`SHENG_BATTMGR_KEYBOARD_PLUGIN`). The OS1.0.1.0 vendor module's `qti_set_keyboard_plugin` uses `0xdc`, which is also the `XM_BATT_KEYBOARD_PLUGIN` in the Linux sheng charge-coordination series. Changing only that constant (PR #195) restores detection while the cover remains attached.

## Measurements

| Image | Cover | Attachment | `charger` / battery | UCSI |
| --- | --- | --- | --- | --- |
| before (pdprobe27) | attached | Mac USB-C at boot | `on=0 adap=0 mv=494` | status 0, not connected |
| before (pdprobe27) | attached | Mac USB-C unplug/replug | `on=0 adap=0` | status 0, not connected |
| after (pdkeydc28) | attached | Mac USB-C at boot | `adap=6 real=6`, 5.006 V / 1.116 A | connected, status 0x202B0000 |
| after (pdkeydc28) | attached | Mac USB-C unplug/replug | stays `adap=6 real=6` | connected |
| after (pdkeydc28) | attached | 120 W hotplug, 98% | `adap=8 real=8 w=120`, PD verified, auth state 20 / adapter 1, battery +1.4 A | connected, partner 2 |
| after (pdkeydc28) | attached | Xiaomi DCP hotplug, 99% | `adap=2 real=2`, 4.723 V / 1.4 A, battery +0.676 A | DCP does not use UCSI |

The cover stayed enumerated as an I2C HID keyboard (`Product = "Xiaomi Keyboard"`, three IOHIDDevice entries) in every row. The 120 W row was at 98% state of charge and stayed in the low-voltage tail (4.723 V, 2.28 to 1.86 A). Before the property change, with the cover detached, a 120 W cold boot reached 18.27 to 18.40 V with battery +8.2 to +5.9 A and raised capacity from 84% to 92%. The low-state-of-charge 18 V path was not repeated with the cover attached.

## Observations

- Removing the keyboard cover alone, without moving USB-C, changed a failed attachment to `adap=6` in the same boot. Reattaching the cover kept the existing PD contract, but a later USB-C replug failed again while the cover was attached. The cover therefore blocks new detection, not an established contract.
- The WN8030 one-shot staged reset and the UCSI connector refresh from the Linux sheng series were not needed after correcting the property.
- The DCP path bypasses UCSI on this device: `ChargerUsbOnline=1` and `adap=2` can be present with UCSI disconnected; the successful DCP reading above has `UCSIStatus=0`.

## Reproduction checks

```sh
sysctl -n kern.unixnu_charger_diag | grep -E '^battery:|^charger:'
ioreg -l | grep -E 'ChargerAdapterType|ChargerUsbOnline|UCSIConnected|UCSIStatus|UCSIPowerMode|UCSIPartner'
ioreg -c IOHIDDevice -r -l -w0 | grep -c 'Xiaomi Keyboard'
```

The measurements used a 57-argument macOS 27.3 `vendor_boot` with `platform-sleep=1 log-power=1`; the changed image was `/tmp/vendor_boot-pdkeydc28.img` (sha256 `2e66c71c9f9749b1356f7604c02e0ab5ca8416694fbfe75ca1967b5a8e1e3da1`). The source fix is in PR #195.

## References

- Linux sheng keyboard USB-C charge coordination series: <https://github.com/1venLeung/Xiaomi-pad-6s-pro-Linux/blob/14aa76bbc5ca9d00c1be0a1d428412a811636d00/kernel-patches/0002-xiaomi-sheng-keyboard-usbc-charge-coordination.patch#L368> (`XM_BATT_KEYBOARD_PLUGIN 0xdc`).
- Linux one-shot staged charger detection: <https://github.com/1venLeung/Xiaomi-pad-6s-pro-Linux/blob/14aa76bbc5ca9d00c1be0a1d428412a811636d00/kernel-patches/0009-xiaomi-sheng-one-shot-staged-charge-detection.patch>.
