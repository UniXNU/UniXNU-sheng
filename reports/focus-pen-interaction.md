# Focus Pen interaction and macOS application

Research and local implementation review: 2026-11-29.
Target: ordinary Xiaomi Focus Pen / M80p on sheng, macOS 27.3 / 26C5035r.

## Findings from manufacturer documentation

A held pen button plus pen movement is an established desktop scrolling
interaction. Wacom documents Scroll and Pan/Scroll button assignments, adjustable
speed, and distinct hover/contact behaviors. Its ordinary Pen mode uses absolute
positioning. Huion documents customizable pen buttons, mouse actions, per-app
shortcuts and Pan/Scroll. These controls are driver features, not a universal
requirement that every digital pen must use the same button.

- [Wacom button functions](https://101.wacom.com/UserHelp/en/ButtonFunctions.htm)
- [Wacom pen gesture assignment](https://101.wacom.com/UserHelp/en/OSSAssigningTo.htm)
- [Huion shortcut and per-application setup](https://support.huion.com/en/support/solutions/articles/44002648696-how-to-set-up-shortcut-keys)
- [Huion Kamvas 22 Gen 3 manual, Pan/Scroll](https://driverdl.huion.com/instruction/GS2203/User_Manual_Kamvas_22_Gen3_EN.pdf)

Xiaomi names the three physical keys writing/primary, screenshot/secondary and
focus/spotlight. The primary key opens Mi Canvas with a held-key screen contact
and changes brushes in that app. The secondary key provides global/local
screenshots and changes colors in Mi Canvas. The focus key provides presentation
pointer/annotation functions and camera controls. Xiaomi explains that its
virtual laser translates spatial pen motion into planar coordinates; it is not
just the ordinary panel hover cursor. These are HyperOS integrations and cannot
be declared implemented on macOS merely by recognizing the pen.

- [Xiaomi Focus Pen FAQ](https://www.mi.com/uk/support/faq/details/KA-630877/)
- [Xiaomi Focus Pen specifications](https://www.mi.com/global/product/xiaomi-focus-pen/specs/)

This research read public manufacturer information. It did not reboot into
Android or inspect/change this tablet's live HyperOS preferences.

## Recommended behavior

Keep ordinary contact as click/drag/drawing, with no automatic global conversion
of every pen stroke into a scroll. The application cannot reliably infer a
user's intent to select text, move a slider, draw a stroke or scroll an arbitrary
view from that motion alone. Preserve the working sp11 hold-to-scroll action as
the default explicit gesture, including proximity and timeout release.

Recommended eventual key roles are:

| Control | Desktop default | Drawing-app alternative | Current implementation |
| --- | --- | --- | --- |
| Tip | Click, absolute drag | Real-pressure stroke | sp11 user confirmed usable |
| Existing scroll side key A | Hold and move to scroll | Pan canvas | Vertical wheel mode implemented; canvas-specific pan not implemented |
| Other side key B | Right click | Eraser or Undo | Two-state input decoded; configurable action not implemented |
| Focus key | Screenshot or quick controls | Quick tools | Third-key report/transport not integrated |

A/B currently refer to decoded BLE PageDown/PageUp, not a verified physical
primary/secondary labeling. Confirm that correspondence from actual button
input before presenting a Xiaomi physical-key diagram as authoritative.
Do not guess an unobserved third usage or accept arbitrary device reports.

Next driver work should expose bounded scroll speed/direction and an optional
visible scroll toggle for accessibility, then per-app presets. Toggle mode needs
an obvious active indicator and proximity/disconnect cancellation. Default hold
mode is the clearest release behavior. Horizontal wheel and continuous pixel
scrolling should be evaluated with application evidence before changing the
working pointer contract. Configurable actions require an authenticated,
allowlisted agent/daemon control channel; a UI-only preference must not pretend
to change the kernel.

## Application 0.2

The local source now supplies:

- An editable vector-drawn icon, 1024 PNG and macOS ICNS, packaged in the bundle.
- A native three-page control window: device, operations/buttons and about.
- Finder launch/reopen opens the window; the Aqua agent remains menu-only.
  A second normal launch asks the existing instance to show its window rather
  than opening another Bluetooth connector.
- A template menu-bar symbol, optional available battery percentage and tooltip.
- Separate exact HID connection status and anonymous pressure-service health.
- Live 0–8191 pressure display and decoded side-key A/B feedback.
- Bluetooth and Input Monitoring settings links, reconnect and sanitized
  diagnostic copy. Focus-key and custom-action support are explicitly pending.

The existing root daemon atomically publishes a bounded anonymous health JSON
under its root-owned, non-group/world-writable `/private/var/run/unixnu-focus-pen`
directory. The app checks its schema, value ranges and monotonic freshness.
Telemetry does not authorize pairing or input. Its failure does not stop the
pressure bridge. No new permission, global key interception or event injection
is introduced. No addresses, peer identifiers, user names or key material are
included in the health data or copied diagnostic fields.

The icon's canonical source is `scripts/pen/assets/draw-icon.swift`; it uses
CoreGraphics paths, gradients and a transparent outer margin. The bitmap is
rendered locally from that vector source; no remote image generation is used.

The new app and daemon require deployment together through the existing official
runtime/addon workflow. Host compilation, signatures and offscreen UI rendering
are separate from target installation and on-device telemetry qualification.

## Public community case

[WondersReady/FocusPen](https://github.com/WondersReady/FocusPen) documents a
standard three-button Focus Pen enhancement for HyperOS. Its author describes
system-settings integration, global defaults, per-app templates, a quick ring
and separate short/long/double-press focus-key actions. This is a community
LSPosed module, not Xiaomi's stock settings or evidence that macOS can use those
Android services. It supports the design direction of visible modes and per-app
presets; its claimed device coverage is limited. No code, dependency, system APK
or extracted resource from that project was imported into this workspace.

## Adjustable motion in Xiaomi Pen 0.3

The controls page stores scroll speed from 25 to 200 percent; 100 percent is
sp11's original displacement ratio and the default is 50 percent. The bounded
`kern.unixnu_pen_motion` integer contains speed in bits 0..7 and stabilization
0..3 in bits 8..9. It is a local user preference, grants no input access, and
rejects unknown bits and out-of-range speeds. The app saves only successful
changes and reapplies them on menu launch. Older kernels show disabled controls.

The macOS Pen and its companion receive one shared filtered coordinate. The
integer One Euro filter uses measured sample intervals, 1 Hz derivative
smoothing, minimum cutoffs of 12/6/3 Hz, and 0.002 Hz per HID-unit/s of speed.
Range loss, a gap over 100 ms and strength changes reset history. Pressure and
button transitions remain immediate and unfiltered. Disabling stabilization
preserves raw coordinates. These are initial engineering defaults, not panel
noise measurements or a physical calibration.

Scroll mode freezes both services' cursor at the entry position, uses a
48-unit spatial hysteresis and a fractional displacement accumulator, and
caps a report at eight wheel steps without queued excess. Mode/range loss,
a gap over 100 ms or settings changes reanchor without scrolling. Slowly
accumulated travel is preserved; no per-frame minimum displacement is imposed.
Wheel steps still pass through macOS and application scrolling behavior.

Reference: [Casiez et al., CHI 2012](https://gery.casiez.net/publications/CHI2012-casiez.pdf).
ASan/UBSan synthetic replays in `scripts/pen/tests/motion.cpp` cover stationary
noise, variable-rate fast movement, slow scrolling, speed ratios, bounds and
reentry. Their output is not physical writing, latency or jitter validation.

## Application 0.4 input ownership and idle work

Each side key selects scroll, native Page Down/Up, or disabled. The pressure
service applies Apple's per-service UserKeyMapping API only to the M80p BLE
keyboard service (VID 0x22, PID 0x4d80, keyboard usage in DeviceUsagePairs).
Scroll/disabled maps that key to keyboard usage zero; page mode leaves its
native event. Other key mappings are retained. The bridge acknowledges the
exact applied options only after mapping readback agrees. The kernel emits
custom scroll only with that acknowledgement, and suppresses pen barrel bits
for these separately assigned keys. Held keys defer mapping changes until
release. Graceful service exit restores its prior mapping if nobody changed it.
There is no global keyboard remap, event tap, exclusive capture or synthetic
page-key injection. Reference: Apple TN2450.

The speed control is now a 0..50 scale, not the old percentage label. It has
0.01 increments, a numeric field, a separate direction choice, and reserves
half the slider for 0..1. Zero stops scroll. Nonzero gain spans approximately
1..50 percent of the old wheel ratio, so even the smallest setting can emit
one integral wheel step within one full panel traversal. Native wheel steps
remain discrete; this is not a fractional-pixel touchpad scroll path. The
default is speed 10 with balanced stabilization, key A scroll, key B native
Page Up. New settings use a versioned preference; old 25..200-percent writes
are accepted through a capped compatibility conversion.

Hidden connected UI polls at most once per five seconds, unavailable input
once per two seconds, and active connection attempts once per second. Native
BLE delegates reset the schedule on state changes. Hidden controls are never
refreshed; unchanged visible values and menu strings do not trigger setters.
HID lookup matches this model before fetching only transport/address, and
reuses attachment within a tick instead of serializing every HID descriptor.
The root service narrows value callbacks to keyboard elements, skips duplicate
zero pressure, refreshes steady nonzero pressure every 100 ms, and submits
changes/zero release immediately. Event callbacks remain live while its
run-loop timeout is one second. Health output is one second while receiving
input and three seconds while idle. Per-service mapping is refreshed only on
arrival/config change or bounded retry. A process-cached authorization denial
causes orderly exit after 30 seconds, allowing launchd's existing throttle to
start a process that reads the user's current permission. It never writes TCC.

Source compile and replay results are distinct from live conflict/CPU results.
