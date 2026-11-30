# Native Focus Pen connection candidate

Local port dated 2026-11-28, for sheng macOS 27.3 (26C5035r).
This is an implementation and host qualification record, not a working-pen claim.

## Source identity

Device baseline: 993f6bdd2c0eb01181f69a25a302eb6eed1e4059.
Core baseline: fdf81eaa832ce5c850d3c53c698407aa722a4653.
Both use the local feat/sheng-focus-pen-macos branch with uncommitted changes.
Existing display, CPU, storage, HID and Bluetooth changes remain separate inputs.
The pen submodule stays at 114061452959a547aaa08f9ca5aa54033394ca2f plus
its existing dispatch change. QcaBluetooth stays at
a47409377c4f150fa8a92e5c6199a1c9bb376e2b plus existing advertising diagnostics.

The user explicitly requested adaptation of the two third-party projects.
[scripts/pen/UPSTREAM.json](../scripts/pen/UPSTREAM.json) pins their revisions and
licenses; no third-party prebuilt or independent Bluetooth stack is included.
[The port notes](../scripts/pen/README.md) describe the native interfaces,
30-second attempt, five-second freshness, exact-address and placement rules,
licenses and excluded upstream features.

## Changes

- An independent PMIC read codec exposes a versioned ShengPenState dictionary.
  Address halves are checked twice. Battery/charge requests keep priority and
  their timer; pen timeouts do not advance another protocol's request.
- Native BLE discovery, a real system pairing request and native system profile
  connection replace BlueZ. Private selectors and delegate signatures are checked
  before clients start. Interactive authentication is left to system settings.
- M80p report 5 parsing is shared with the pressure bridge, which selects a
  pressure-emitting HID collection and clears pressure/buttons on removal/exit.
- A signed status app, Aqua LaunchAgent and existing root daemon identity are
  merged by the official runtime builder before executable trust enumeration.
  Corresponding adaptation source and notices accompany the status app.

## Checks

Using Xcode 27.2 (27B52), SDK 27.2 and Python 3.14:

~~~sh
python3 scripts/check-pen-port-host.py --out /path/to/test-output
python3 scripts/check-battery-host.py
python3 scripts/check-charger-auth-host.py
python3 scripts/check-pen-addon-host.py --core /path/to/UniXNU --out /path/to/empty-output
~~~

C/Objective-C tests use warnings as errors and AddressSanitizer/UBSan. Tests cover
PMIC read IDs, unrelated/short replies, failures/timeouts, double address reads,
freshness, channel invalidation, stable-address policy, scan/connect cadence,
expiry, keeping the window across undocking, placement display, zero pressure/release, malformed reports and schema rejection.
A wrapper extracts the actual production pump, timeout and pen timer methods to
exercise priority, request serialization and timer ownership. Existing battery
checks report 7,220 assertions; charger authentication regression checks pass.
The existing independent Pen HID/dispatch contract check passes.

The addon integration test executes the actual focus_pen runtime block against
a synthetic base, compiles/signs both arm64e programs, verifies jobs, source and
licenses, preserves an unrelated entry, checks idempotent merge and confirms
both executable CDHashes through the real trust enumerator. It is not a full
runtime release, system image or installed application.

ShengBattery.cpp also passes isolated compilation with the recorded official
IOPlatformExpert arm64e kernel recipe. One existing UCSI signedness warning
remains at an unchanged expression. This does not qualify kernel linking.
An unprivileged read-only --probe-api on the running 26C5035r target confirms
interface presence without creating a Bluetooth session; no scan/pair is implied.
Private logs and hashes of the local tested sources remain in the workspace's
inputs/logs/pen-macos-port directory and are not repository content.

## Earlier deployment observations

The sp5 official release was flashed only to boot_b and booted on 26C5035r.
Both pen jobs started automatically and installed program hashes matched its
manifest. A bounded 55-second run of its trusted installed connector received
420 discovery reports, all rejected because retrieveAddressForPeripheral:
returned _NSInlineData rather than NSString. There were zero exact matches;
connection and pairing were never reached. Its addressLength=0 field was
only populated for strings and is not an observed zero-length NSData.
The original menu agent was restored after the bounded capture.

The follow-up source accepts only six-byte NSData in display/network order
and now logs its actual length. Bare/Public strings remain supported; other
data lengths and reversed/neighbor identities cannot select the target.
Bleak 3.1.0's own CoreBluetooth scanner and utils.bytes_to_address use the
same six-byte display order. They are interface references only, not new
dependencies or copied implementation:
https://bleak.readthedocs.io/en/latest/_modules/bleak/backends/corebluetooth/scanner.html
https://bleak.readthedocs.io/en/latest/_modules/bleak/backends/corebluetooth/utils.html
This follow-up is not included in sp5. Its actual data length, byte order,
target match and link behavior still need a separately built target image.

On the running sp4 / 26C5035r system, a bounded read-only redocking observation
captured cleared and restored PMIC identity, hall transitions and valid status
with no reported read errors. A read-only query of OtherDevices found a
Xiaomi Focus Pen with a Public-prefixed address exactly matching that PMIC
identity. The user's separate AIMA candidate has another public address.
Neither record had a previous connection timestamp, and no BLE pressure HID
was present. The old parser rejects the cache's 24-character public form.
The updated parser accepts only that known prefix or the original bare form,
with regression coverage through the actual discovery callback. Anonymized
callback diagnostics are added for target validation; cache representation
alone does not establish the live getter's format or prove the root cause.

The sp3 official release booted with ShengPenState and the pressure daemon.
Its app was installed at /Applications/Xiaomi Pen.app by the selected macOS
profile, but its agent incorrectly used /private/var/ngpu/Applications.
The sp4 official release now uses the actual macOS destination; the addon check
resolves the agent executable against its Applications/ entries. It was flashed
only to boot_b and booted with build-tag=sp4 and a fresh boot UUID. Target launchd
reports both the status app and pressure daemon running from automatic startup;
their installed executable SHA-256 values match the release manifest. Data is
mounted and the original host seed remains unchanged. The target HID inventory
at that snapshot contains the existing SPI digitizer, but no BLE pressure pen.
This verifies the deployment path repair, not a successful real pen connection.
Native API presence does not prove
private-method authorization, the target address representation, PMIC replies,
magnetic wake/advertising, pairing, HID attachment or nonzero pressure.
The existing THP coordinate implementation is reused; full upstream floating-point
filters and Focus Pen Pro controls are not ported. Target installation requires
a matching kernel and runtime built by the official release workflow, followed
by actual docking, BLE HID/report 5, pressure, tip-up and application-event checks.
The sp3 deployment changed only boot_b and preserved the existing installation.
These earlier captures did not establish real pairing or pressure success.

## sp6 target progress and exact-identity consent candidate

The sp6 official release was independently verified, flashed only to boot_b
and booted with a new UUID. Both installed program hashes matched its manifest;
the pressure daemon and menu agent started automatically. A bounded trusted
capture observed six-byte NSData and successful parsing, with 367 reports,
zero parser rejections and no exact match in its initial 30-second window.
The 180-second capture exited 0 and restored the original menu agent. A later
read-only cache query found the exact PMIC identity in OtherDevices with a
nonzero link timestamp, no paired entry and no BLE pressure HID. The user then
reported the app's manual-pairing status while the system settings had no pen.
The request's numeric type was not logged by sp6 and remains unknown.

At the user's request, the next candidate adds an exact-current-PMIC whitelist
for native type-0 consent. It requires the owned pending connection, matching
peer and pairing agent, a fresh stable power identity, an unexpired attempt,
a fresh resolved-address match and the response selector's complete ABI.
It sends one native accept=YES/data={} response. Host inspection of Apple's
IOBluetoothDevicePair shows this response shape for type 0; this host evidence
does not establish the target request type. Numeric/PIN, unknown, stale or
mismatched requests retain the manual fallback, with no invented credentials.
Actual production callback tests cover acceptance, duplicates and rejection
boundaries under ASan/UBSan without Bluetooth clients. Native pair completion,
system profile attachment, report 5 and pressure are still target gates.

## sp7 hardware evidence and sp8 tablet candidate (2026-11-29)

The sp7 official image (boot UUID C90DE27E-A20C-47D4-A392-EDD69070A6AE,
macOS 27.3 / 26C5035r) paired the exact PMIC identity and attached M80p BLE HID.
After the user granted Input Monitoring normally, the installed pressure daemon
remained running. A 180-second capture received 2,680 BLE report-5 callbacks
(880 nonzero, maximum 7,276) and 3,519 SPI report-4 callbacks (1,595 tip-down
and nonzero, maximum 7,231). The user explicitly reported that application
clicks still failed. Historical last-exit status is not the running job's result.

A subsequent 90-second read-only capture covered user-confirmed held contact,
a slow stroke, lift and taps. It received 3,276 BLE callbacks (1,980 nonzero)
and 4,881 SPI callbacks (3,551 tip-down/nonzero). Desktop tablet point events
numbered 4,874, with 3,551 primary-button masks but zero measured tablet
pressure. Five session button-down/up pairs do not qualify application clicks.
The two matching BLE collections carried identical reports; each had 1,638
callbacks, p95 delivery intervals about 103 ms and maximum about 311 ms.
Positive-pressure samples also crossed the old 100 ms freshness bound.
Private raw captures and reproducible summaries remain in
inputs/logs/sp7-pen-whitelist in the workspace, outside repository publication.

The pinned IOHIDFamily source (f53ac321 feed) creates a zero-pressure Finger
parent in handleDigitizerCollectionReport. Its single-transducer path maps
Tip Switch to button 0 and sends tablet/absolute-pointer events with pressure.
The sp8 source sets collection dispatch false only for the independent macOS
Pen, leaving multi-finger dispatch true. This corrects the earlier hypothesis
that enabling collection dispatch was required for desktop pen events.

The BLE pressure freshness bound is separately 500 ms, covering the observed
311 ms batch gap. Zero-pressure reports, removal and exit clear state as
before; SPI coordinate-loss release remains 100 ms. The consumer samples
Mach time after the pressure timestamp and checks ordering before subtraction.
ASan/UBSan host checks replay the measured gaps, explicit zero, expiry and
converted tick units using the production helper in TouchPen.h.

The sp8 changes are host candidates, not deployed or hardware-qualified at
this record update. The next test must verify nonzero desktop pressure,
application clicks, held strokes, lift/release and reconnect behavior using
the matching official kernel/runtime image.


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


sp11 follows the user's sp10 confirmation of pressure and clicking, with no
dragging. The contact service now reports 16-bit absolute X/Y and primary
button together. Movement while held emits a new report even when the button
is unchanged; stationary duplicate samples are suppressed. Hover stays up.
Range loss releases at the last valid coordinate rather than jumping to zero.
The matched 26C5035r HIDDriverKit contains parsePointerElement and
handleAbsolutePointerReport, including Button-page and GenericDesktop X/Y
processing. Original Pen pressure reports remain. Real application dragging
and scrolling still require matching-image validation.


The first barrel key (BLE Page Down, flag bit 2) provides explicit page-scroll
mode while the pen is in range. Absolute position and a signed relative Wheel
share the companion report. Vertical motion accumulates in normalized units
and emits bounded wheel steps; entering/leaving the mode resets the remainder.
The companion primary button and original Pen tip/barrel/pressure are released
in scroll mode to avoid drawing, selection or a context menu while scrolling.
Releasing the key restores ordinary real-pressure drag/drawing. Range loss
clears scroll state. This key mode preserves normal pen drawing semantics.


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
