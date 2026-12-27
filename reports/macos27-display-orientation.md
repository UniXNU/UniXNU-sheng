# macOS display orientation kernel interface

macOS 27.3 build 26C5035r on sheng.

## Kernel SNS orientation publisher

`package/ShengOrient.c` and `package/ShengOrientCore.h` read the
SM8550 ADSP SNS `device_orient` and `accel` reports over the QRTR
`SNS_CLIENT_SVC` service. `package/ShengQrtr.c` dispatches service events
to more than one subscriber, so the orientation client shares the IPC
router with the ambient-light sensor. The state machine converts sensor
reports to integer orientation codes with debounce, hysteresis, flat hold
and shake rejection.

`package/ShengOrientRegistry.cpp` publishes the resulting state in
`IODeviceTree:/chosen`:

- `ShengOrient`: 0, 1, 2 or 3 for 0, 90, 180 or 270 degrees.
- `ShengOrientSeq`: increments on each orientation change.

The macOS `board.toml` kernel arguments enable the publisher with
`orient=1`. Kernel arguments select the source and mapping:
`orient=0|1|2` (off, automatic, accel only), `orient-source=0..2`,
`orient-swap-lr=0|1`, `orient-invert-ud=0|1` and `orient-dwell-ms=N`.
The kernel only publishes orientation state; it does not call display
or user-space rotation APIs. A user-space rotation agent is outside the
scope of this change.

## Display shape and rotation fixups

The same macOS 27.3 configuration prepares the display path for rotated
or scaled output without a hardware rotation engine:

- QuartzCore `IOMFBDisplay::use_assembly_surface` signed-text fixup at
  `dyld_shared_cache_arm64e.03 +0x5de5d24` requests the GPU assembly
  surface for a 1:1 full-frame output while the display is rotated or
  scaled, keeping direct scanout.
- CoreUI display-shape fixups at `dyld_shared_cache_arm64e.03 +0x6fcd28c`
  and `+0x6fcd7b4` suppress the part=9 Dynamic Island shape for the sheng
  panel.
- The `adt.product.u32` properties select the non-occluded
  Eraserhead_1986 shape: `artwork-device-subtype=1986`,
  `partially-occluded-display=0` and `has-round-cornered-mac-display=1`.

## Verification

`python3 scripts/check-orient-host.py` passes 265 checks covering the
orientation state machine, IEEE-754 report decoding, SUID queries and
subscriptions, QRTR service hooks and the `/chosen` publication
sequence. The final `board.toml` display configuration requires a
full-image hardware boot check.
