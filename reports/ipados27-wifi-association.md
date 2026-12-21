# iPadOS 27 Wi-Fi association

WifiNet accepts 592-byte and 656-byte association requests. Both use version 1;
network fields start at 0x0c and 0x10 respectively. Credentials support open
networks, passphrases and 32-byte PMKs. Authentication queries return WPA2
personal as 0x10 and support 12-byte and 16-byte reply buffers.

## Scanning in Settings

On 24A446, `Apple80211ScanAsync` waits for event 10 even when scan type 3
asks for held results. WifiNet rewinds the result list and schedules the
event after 20 ms on a cache hit. An empty cache follows the ordinary scan
policy. Both the single-network and multiple-network requests use this path.

Repeated cache requests share the pending completion. A cache hit preserves
an on-air scan or the two-second delay for a throttled scan. If the radio
accepts a new scan, its callback takes over. A refusal leaves the timer
intact. Each timer invocation carries a generation so a late callback
cannot finish a newer request. The driver releases the scan lock before
posting the event.

## Completion

A new accepted join clears the visible connection snapshot and records a
pending request. Success follows port authorization. For a 656-byte request,
event 9 carries `result` at `0x214` and `has_result` at `0x218`.

| Consumer | Result payload | Including the 16-byte interface name |
| --- | ---: | ---: |
| iPadOS 27.0.1 (24A446) | 540 bytes | 556 bytes |
| macOS 27.3 (26C5035r) | 548 bytes | 564 bytes |

Only the macOS layout in this table appends the joined BSSID and two bytes
of padding. The 592-byte request path sends the interface name alone and
the caller queries the result. The arm64e profile in UniXNU already selects
`native-wifi-association-event.patch` for the larger kernel events.

On 24A446, cipher 10 accepts 8–63 bytes and also accepts a 64-byte SAE
password if it has no NUL and contains at least one non-hex character.
The supplicant interprets 64 hex digits as a PMK, so WifiNet rejects that
ambiguous cipher-10 request. Cipher 6 still takes a 32-byte PMK.
The raw iPadOS 27 interface uses software checksums by default.
`wifi-hw-csum=1` opts into offload for comparison.

Cancellation ends a pending request once. An unanswered join expires after
30 seconds and queues disconnect. Switching networks drains teardown before
queuing the next request. Disconnect and power-off clear IFF_RUNNING and
publish BSD/Apple80211 link-down, SSID and BSSID events. Connection generations
filter delayed authorization and key events.

Saved credentials come from the OS, so a previously joined network can
connect while its password sheet is empty. RSSI comes from the association
BSS and cached peer state, refreshed once per second with a 3 dB event threshold.

## Verification

Run these checks from the device repository with its submodules initialized.
The event fixture reads the prepared 24A446 XNU tree in the sibling UniXNU
checkout. The firmware fixture reads the pinned WCN7850 files from the
board cache.

```sh
python3 scripts/check-wifi-association.py
python3 scripts/check-wifi-event.py
python3 scripts/check-wifi-firmware.py
python3 scripts/check-wifi-rx.py
```

The association fixture runs the production handlers with simulated radio,
timer and event endpoints under ASan and UBSan. It covers iPadOS 27,
macOS 27 and the earlier raw interface. The firmware fixture uses a mock VFS
for the optional test join file.

Earlier device checks covered WPA2, DHCP, traffic and join-result delivery.
To qualify this change on 24A446, use `wifi-aj=0`, open Settings repeatedly
with an empty and a populated list, and check that new results still appear.
Join a test network, verify DHCP and bidirectional traffic, then disconnect
and rejoin. Check timeout, cancellation, signal display and the 64-byte SAE
case separately. These device checks remain pending for this revision.

Build, packaging and firmware details are in
[Wi-Fi implementation](ipados27-wifi-mainline-migration.md).
