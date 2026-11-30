# Xiaomi Focus Pen native macOS port

Local adaptation dated 2026-11-28. Target: sheng, macOS 27.3 (26C5035r),
ordinary Focus Pen / M80p, Bluetooth VID 0022 PID 4d80.
The sp7 image has paired with the physical M80p and delivered nonzero BLE and
SPI pressure after normal Input Monitoring authorization. Application clicking
still failed. Compiled code alone is not evidence of working pen interaction.


## Application 0.2 and current qualification

The user confirmed sp11 usable after the absolute drag and explicit wheel
changes. This is user evidence, separate from captured tablet-pressure metrics.
See `reports/focus-pen-interaction.md` for manufacturer research and recommended
three-key behavior. The current A/B names follow decoded BLE key values; the
physical Xiaomi primary/secondary correspondence still needs verification.

Version 0.2 adds a native control window, packaged icon, live anonymous daemon
health/pressure and two-key indicators. Finder launch/reopen opens the window;
`--menu` starts quietly. `--status` remains the read-only CLI. The app and updated
daemon must be deployed together through the official runtime builder. The
root-owned `/private/var/run/unixnu-focus-pen/status.json` contains bounded
anonymous telemetry only and is never an input/pairing authorization source.
This paragraph describes the historical 0.2 build; current controls are
described in the 0.4 section below. Focus-key reports remain unimplemented. No additional entitlement was added.

## Data path

ShengBattery reads the firmware's pen address, hall, placement, battery and
transmitter properties (board GET 0x50, property IDs 0x53–0x5b). It publishes
version 1 ShengPenState snapshots in IORegistry. The battery service
(battery=1 with its ADSP service available) and touch-pen=1
are required; the status app reports unavailable state on the older kernel.
The reads share the existing serialized PMIC channel, below battery and
charging requests. Pen requests have a 500 ms timeout; snapshots expire after five seconds. Address low/high
are read twice per cycle. Channel loss invalidates the cache. No pen power
or charging property is written.

xiaomi-pen-status replaces Linux sysfs/Qt/BlueZ with IOKit, AppKit and
Apple's existing BLE client. It requires fresh identity fields and the same
exact address in two distinct snapshots. As in the actual Linux auto-connect
function, valid MAC data starts a 30-second window; taking the pen off the dock
does not cancel or extend it. BLE discovery is checked every two seconds; native
pair/service-connect requests are limited to once every five seconds.
Bluetooth must already be on. The app scans using its own CBCentralManager;
it never toggles global scan, power, discoverability or erases a pairing.

Native address resolution and first pairing use version-sensitive private
CoreBluetooth selectors (retrieveAddressForPeripheral:,
sharedPairingAgent, pairPeer:). The program validates selector signatures
before creating clients, compares the resolved address exactly and never
chooses a device by its name. It requests BLE connection, waits for the
connection callback, requests native pairing, then asks BluetoothManager
for the system profile connection. Pair success is read separately from link
connection; neither proves HID attachment. At the user's request, native type-0
consent can be acknowledged only for this program's pending connection to the
exact current PMIC identity. The callback rechecks fresh power identity, the
resolved peripheral address, the active stable-identity window, the pairing
agent and response-method ABI. Duplicate requests are acknowledged once.
The response uses accept=YES and an empty dictionary, matching the host native
IOBluetoothDevicePair consent path. Numeric/PIN and unknown request types keep
the manual fallback and emit anonymous type/reason diagnostics. The port does
not invent a PIN, accept a numeric comparison or replace SMP. This candidate
was included in sp7; its exact native request type was not captured on target.

The sp5 / 26C5035r live discovery callback returned NSData instances, whereas
the device cache uses Public followed by a colon-delimited address. Its
string-only parser rejected all 420 reports in a bounded attempt, before any
connection or pairing. That capture did not measure the data's length or
establish its byte order. The follow-up parser accepts exactly six address
octets in display/network order, as used by Bleak's CoreBluetooth backend,
as well as bare/Public strings. It never tries the reversed address, matches
by name or treats arbitrary data as text. Other data lengths, typed Random
strings, unknown prefixes and malformed strings are rejected. Diagnostics
record the actual byte length for NSData, return class, parse outcome and
exact-target counts without addresses, UUIDs or other devices' names. The
sp6 official image booted and its trusted capture measured six-byte NSData
and successful parsing with zero rejected addresses. The first 30-second scan
had no exact match; the user later observed the manual pairing status after
redocking. A read-only cache check found the exact PMIC identity with a previous
link timestamp, but no paired entry or BLE pressure HID. The request type and
completed pairing were not verified in sp6. The consent whitelist passes
actual-production-callback host tests; sp7 subsequently paired and attached BLE HID.

The menu shows connection status, fresh battery and magnetic placement state, with retry,
system-settings and source/license entries. A per-user lock prevents a second
auto connector. Quit, invalid/stale identity, timeout and Bluetooth power loss
stop this app's scan and release only its own peripheral connection.
Runtime API and entitlement checks still require the target OS and real pen;
ABI presence alone does not prove authorization or successful pairing.

unixnu-focus-pen retains launchd identity org.unixnu.focus-pen. It reads
only M80p BLE HID, decodes report 5 (little-endian, 0–8191) and forwards
pressure/buttons through the existing root-only kern.unixnu_pen_input.
The existing kernel THP path supplies position/range/tilt; a fresh BLE pressure
sample supplies contact. Hover never fabricates a tip-down or mouse click.
The independent macOS Pen uses single-transducer dispatch
(DigitizerCollectionDispatch=false); the multi-finger device keeps collection
dispatch. The bounded BLE pressure cache is 500 ms, covering measured report
batch gaps up to 311 ms. Explicit zero, HID removal and daemon exit clear
pressure. SPI coordinate loss retains its separate 100 ms release bound.
The sp7 collection path produced tablet events with zero pressure despite
nonzero SPI input; the revised dispatch and timing need sp8 device validation.
An ordinary GATT connection is insufficient: the system must attach BLE HID
and deliver report 5 before contact can work.

## Build and inspect

From this device checkout, using the selected workflow's Xcode:

~~~sh
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
python3 scripts/build-focus-pen.py --out /path/to/empty-output
python3 scripts/check-pen-port-host.py --out /path/to/empty-test-output
~~~

The build script compiles and signs only the addon layer; it neither installs
nor operates Bluetooth. The official runtime builder merges bin,
Applications, Library/LaunchDaemons and Library/LaunchAgents before
collecting executable trust hashes. The pressure bridge is a root daemon;
the status app is an Aqua-session LaunchAgent. The macOS profile installs
Applications/ entries at /Applications, and the agent launches
/Applications/Xiaomi Pen.app/Contents/MacOS/xiaomi-pen-status. Use the official release and
installation-policy workflow to produce any system image.

Run the app's executable with --status to read IORegistry, or --probe-api
to inspect ABI availability. Neither creates a Bluetooth session. --watch
observes power state without Bluetooth. --watch --auto and --menu are
active modes and may request system Bluetooth permission/pairing. Keep private
addresses and raw device logs out of Git. No full image build, deployment,
reboot or real pairing is implied by these host tools.

## Provenance and remaining scope

UPSTREAM.json pins the sources. The status adaptation and portable policy
are GPL-2.0-only; see licenses/GPL-2.0.txt. The pressure parser is adapted
from xiaomi-sheng-thp under Apache-2.0; see licenses/Apache-2.0.txt.
The source and build/signing instructions accompany the status app in
Contents/Resources. The kernel protocol codec is an independent wire-format
implementation, with the same-device Linux source used only to confirm IDs.

This is the ordinary Focus Pen connection/status/pressure path. The full
upstream floating-point/Kalman THP decoder, Linux finger filtering, Focus Pen
Pro FE11/pinch/firmware controls, and charging control are outside this port.
The existing native THP position implementation is reused. sp7 verified PMIC
identity, pairing, BLE HID and nonzero pressure through the kernel/SPI bridge.
The user granted Input Monitoring through normal system settings; the daemon
retains that requirement. Application clicks, desktop pressure, continuous
strokes, release and reconnect stability still require matching-image tests.
No functionality is marked complete based only on a scan request.


The sp9 follow-up retains a stable PMIC identity only while Apple's native
pairing record still identifies that exact peer. It remembers that paired
address across app launches; a different nonzero PMIC identity replaces it.
PMIC zero-address snapshots no longer tear down a paired pen's connection.
Pairing consent still reads the unmodified fresh power snapshot and never
uses the retained identity. The app checks the exact-address M80p BLE HID
registry service, independently of whether this app requested a connection.
It keeps its owned BLE client on HID attachment, shows the pending phase
between rate-limited requests, and starts bounded reconnect windows for an
already paired peer. The independent Pen publishes DigitizerTipThreshold=0
on the device and HIDEventServiceProperties so real nonzero contact can click
without the target service's observed default 75-percent threshold. Pressure
and range gating, explicit release and the separate touch screen remain.
sp8 booted successfully, but its actual DriverKit Digitizer collectionDispatch
was still true despite the device false property. This property alone does
not prove single-transducer dispatch or restored desktop pressure. sp9 still
requires matching-image application pressure/click evidence.


sp10 addresses the user-confirmed sp9 undock failure: native BluetoothManager
paired can disappear while the exact BLE HID remains. The app latches an
already confirmed peer identity for its session and also accepts that peer's
exact attached HID when restoring the saved identity. Zero PMIC address no
longer cancels that active peer. New consent continues to require live PMIC.
For macOS compatibility, a separate standard Mouse HID named Sheng Focus Pen
Contact reports only primary-button transitions with zero relative motion.
It is fed by the same serialized production Pen report: successful absolute
coordinate delivery, in-range, real tip-down and nonzero bounded BLE pressure
are all required. Hover never presses it; pressure/coordinate loss and explicit
release send button-up. The original Pen descriptor and pressure reports stay
available. This supplies native pointer clicking without relying on the
DriverKit collection parent's pressure or the ineffective device threshold.
It does not establish pressure-sensitive tablet drawing, which remains pending.


Automatic magnetic pairing follow-up: current target identity always comes
from the tablet's live ShengPenState, not a compiled address or a user's list.
Cached identity supports undocked operation but no longer counts as a native
paired credential. Forget returns to exact discovery, BLE connection and native
pairing. Connected HID peripherals can be resolved by exact runtime address.
A same-address redock requires a second fresh snapshot and starts a new window;
continued valid docking retries a bounded 30-second attempt after 15 seconds
quiet time. Off-dock expiration does not retry. Type-0 consent remains automatic
only for the owned exact peer, fresh stable PMIC identity and valid window;
PIN/numeric/unknown requests remain in the system-supported manual path.
This supports compatible M80p pens on installations exposing this board's
magnetic PMIC identity; it does not imply generic pairing on unrelated hardware.


sp13 follows user-confirmed connected operation after one redock, with zero
pressure-service reports. An HID registry object is not bond proof: connected
state now requires native pairing plus exact HID. Link/pair failures discard
the stale peripheral and schedule exact rediscovery after two seconds within
the existing bounded window, without requiring a physical redock. Pairing
continues to use current PMIC identity and native type-0 consent.
The daemon publishes IOHIDCheckAccess(ListenEvent) separately from open result.
Normal user authorization reopens its existing manager; revocation clears
pressure/buttons and closes monitoring. No permission database is modified.
The sp12 TCC record was read-only confirmed to match the old pressure daemon's
CDHash rather than the new binary; the new service needs normal user approval.
Main window and About show @UniXnu · @DinnerABC, with a Show Service action for
locating the exact program in Input Monitoring settings.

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

## Application 0.5 magnetic capsule

An app-owned top-centre capsule reports a confirmed magnetic attach with its
fresh battery percentage, or a confirmed removal. It closes after three
seconds, never becomes key/main and ignores mouse input. The device page has
a Show Dock Notice checkbox. Initial app startup is silent; two distinct fresh
Hall snapshots confirm a transition. Missing BLE identity, an invalid/stale
power snapshot or unknown battery never means removal. Unknown battery says
it is being read; a fresh value updates the visible capsule without extending
its timeout. Repeated snapshots do not repeat a notice. This is a native
AppKit HUD, with no third-party island app, global event tap or notification
permission requirement.

ShengBattery sends kIOMessageServicePropertyChange only on valid physical Hall
edges. The session app listens through an IOKit interest notification and
rechecks the current snapshot. Only debounce and the visible three-second
notice temporarily use the one-second state cadence. Existing five-second
hidden/connected cadence remains between transitions. Bluetooth pairing
authorization and pressure processing do not use this UI policy. The pressure
daemon source/signing identity is unchanged in this version.

Source and host preview qualification do not establish that a new kernel/App
image has been deployed or that actual attach/remove latency is measured.

## Application 0.6 hardware compatibility, kernel BLE intake, 3-key actions and dock-only pairing

### Hardware compatibility and porting scope

- **Required hardware combination**: **Xiaomi Pad 6S Pro (`sheng`) + Xiaomi Focus Pen (`M80p`, BLE HID `VendorID 0x22 / ProductID 0x4d80`)**.
- **Dynamic per-pen identity**: No individual pen Bluetooth address or serial number is hardcoded. The target pen's public BLE address is read dynamically at runtime from `ShengBattery`'s `ShengPenState` upon magnetic attachment, so any Xiaomi Focus Pen (`0x22:0x4d80`) works out of the box on any Xiaomi Pad 6S Pro running this build.
- **Other pen generations / models**: Other Xiaomi styluses (such as Xiaomi Smart Pen Gen 1 or Gen 2) may use different BLE `ProductID` values, pressure report formats, or button HID usages and require verifying their VID/PID and HID report descriptor before adapting.

### Summary of 0.6 changes

- **Dock-only pairing & faster fresh pairing**: Unpaired pens only start BLE discovery, connection, and native type-0 pairing consent while physically magnetically docked (`Hall3 == 0 || Hall4 == 0` with `PlaceError == 0`). Forgetting a pen off-dock clears cached paired state and stays silent without prompting, so users without a pen are never disturbed. Discovery and pairing callbacks immediately advance the state machine, and the top-centre capsule shows connecting/pairing progress through to connected state.
- **Kernel-direct BLE pressure & 3-key intake (zero TCC permissions)**: `ShengHidInput` observes the `0x22:0x4d80` `IOHIDUserDevice` directly in kernel space (Report 5 little-endian 13-bit pressure `0..8191`, Report 2 keyboard usages `0x4e` A near tip, `0x4b` B near tail, `0x6e` Focus top dot) and exports read-only telemetry via `kern.unixnu_pen_ble_state`. `unixnu-focus-pen` no longer opens `IOHIDManager` or requires Input Monitoring / Accessibility permissions.
- **Drag arbitration & V3 3-key 13-action mapping**: `Sheng Focus Pen Digitizer` yields while `Sheng Focus Pen Contact` holds primary drag to avoid pointer/WindowServer stutter. All three physical keys support 13 independent actions (scroll, native key, disabled, right/middle click, and kernel-emitted shortcuts `⌘⇧4`, `⌘Z`, `⌘⇧Z`, `⌘C`, `⌘V`, `⌘Space`, `E`, `B`) including off-screen air clicks.
- **Dynamic Island-style capsule & dual-SDK build**: `PenDockCapsule` provides a spring-animated, non-activating top-centre HUD across macOS 27.2 and 27.3; `scripts/build-focus-pen.py` auto-detects Xcode SDK version (building cleanly on both 27.2 and 27.3).
