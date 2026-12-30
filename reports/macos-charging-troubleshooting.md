# macOS USB-C charging troubleshooting (sheng)

Field notes from Xiaomi Pad 6S Pro 12.4 (sheng, SM8550) running macOS 27.3 build 26C5035r, December 2026. Each item was observed on the device; the linked PRs carry the full measurements.

## Do not trust the status flags alone

`IsCharging=Yes`, `ChargerPdVerified=1`, USB auth `state=20` and `adapter=1` do not prove that the battery is gaining charge.

- A 120 W PPS attachment at 8.8 V showed `IsCharging=Yes` and about +74 mA battery current for 14 minutes while the fuel gauge did not move.
- The same device later reached 17.9 V and raised capacity from 1% to 18% in about four minutes.
- At 98% the 120 W attachment stayed in the 4.7 V tail with battery +1.4 A. That verifies detection, not high-power charging.

Count a charge only when `battery-raw` g1/g2 and `CurrentCapacity` rise over time beside the battery voltage. `InstantAmperage` and `fastboot battery-voltage` are not proof by themselves.

## Do not repeat these settings

- **`log-sys=1` hangs the boot at the Xiaomi logo.** One A/B image with it stopped there; the following image without it booted. Use `log-power=1` with the tag-specific `LogPower` entries in `BootLog.c`. PR #196 adds `pmic` and `usb` to that map so `[pmic chg]`, `[pmic typec]` and `[usb ucsi]` rows appear without the whole LogSys group.
- **`ucsi-delay=10` did not help.** With the delay, CC attach -> VBUS_ERROR -> detach happened at about t=4-6 s, before UCSI started at t=14 s. The failure is earlier than the UCSI PPM reset.
- **Do not copy `USB_ADAP_TYPE=14` from x1e-pd-fix to sheng.** The sheng adapter type uses 6 (PD) and 8 (PD_PPS). Writing 14 produced `adap=2, real=130, auth state 0` until reboot.
- **`USB_TYPE` (property 6) read 1 (SDP) for every port we tested.** Property 7 (`USB_ADAP_TYPE`) carried 6 and 8. Read the adapter property.

## Keyboard cover

With the WN8030 keyboard cover attached, new charger attachments were not detected: Mac USB-C at boot or after unplug/replug, 120 W and DCP all showed `adap=0`. Removing the cover without moving USB-C restored `adap=6` in the same boot; reattaching kept an existing PD contract but a later replug failed again. Fixing the cover-state XM property from 0xe4 to 0xdc restores detection while the cover stays enumerated (PR #195, [evidence](macos-keyboard-usbc-charge.md)).

## DCP is not a UCSI attachment

The Xiaomi DCP path does not go through UCSI. With the DCP recognized (`ChargerUsbOnline=1`, `ChargerAdapterType=2`, `ChargerRealType=2`, 4.7 V / 1.4 A), UCSI can stay `status=0` and `connected=No`. Do not use UCSI connection as the success test for DCP. A Mac USB-C PD attachment is different: it reported UCSI `status=0x202B0000` with `connected=Yes`.

## PMIC sampling notes

- On sheng, **both SID 0 and SID 7 expose pages 0x29 and 0x2b**. The previous first-match scan selected SID 0; the charger PMIC is the PM8550B at SID 7. PR #196 prefers SID 7 and records the candidate map in `[pmic diag]`.
- Reading the Type-C registers is diagnostic. The values observed on one run were `0x48=00030000 0x4c=00030000 0x50=00010006 0x5c=00030000 0x60=00000000 0x70=10000000`.
- A passive `[usb pan] n=0` does **not** prove that altmode traffic is absent. The OnePlus usbc-pan protocol needs an enable/ack client (owner 0x800c, opcode 0x15), which this passive diagnostic did not implement.

## Property IDs differ between vendor firmware versions

The Xiaomi board property IDs in the OS1.0.1.0 vendor module differ from the OS4.0.24 table. On this OS1.0.1.0 build, `PD_VERIFIED=0x14`, `PDO2=0x15`, `SVID=0x13`, `Adapter ID=0x12`, `SlaveAuthentic=0x9d` and `keyboard plugin=0xdc`. Do not take a property number from another firmware table.

## A/B slot bookkeeping

Fastboot decrements `slot-retry-count:a` on every boot attempt, even when macOS reaches the desktop. Check it in fastboot and run `fastboot set_active a` before it reaches 0; that resets it to 7. When the data port is occupied by a charger, enter fastboot with the Mac cable and swap cables again before booting.

## Related

- [Keyboard cover charge detection](macos-keyboard-usbc-charge.md) (PR #195)
- [PMIC SID / Type-C diagnostics](https://github.com/UniXNU/UniXNU-sheng/pull/196)
