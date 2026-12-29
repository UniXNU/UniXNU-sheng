# macOS sleep and wake

The sheng integration uses the ArmCpu platform-sleep interface and
`patches/xnu-12377/sheng-platform-sleep.patch`. Select `platform-sleep=1` to
register the board wake sources. ArmCpu reads `platform-sleep-wake-after=N`,
which adds a timer wake after N seconds.

A short power-key press sleeps only with `platform-sleep=1`. The board holds the
press for 420 ms ([#154](https://github.com/UniXNU/UniXNU-sheng/pull/154)) so
that loginwindow accepts it; without the argument `package/ShengSleep.cpp` does
nothing and there is no system sleep to enter.

| Function | Behavior |
| --- | --- |
| CPU suspend | Secondary cores use PSCI CPU_OFF. The boot core waits with the board wake sources enabled. |
| Resume | The driver restores interrupts and timer state, sends self-IPIs and bounds the resume signaling wait. |
| Watchdog | A board tick feeds the inherited firmware watchdog every 10 seconds during sleep. |
| Lid and power key | The board reports the wake source and requests a full user wake. |
| Backlight | Restore after two presented frames, at most 1500 ms; use 600 ms when frame counts are unavailable. |
| Touchpad | A report gap above 60 ms resets the contact position and accumulated motion. |
| Touchscreen | Closing the cover releases contacts and gates reports until the cover opens. |
| Previous log | `kern.unixnu_prev_log` exposes the bounded copy retained when the current UFS log writer starts. |

## Verification

Existing host checks passed: ArmCpu sleep decisions and deadlines, GIC MMIO
instruction forms at `-Os` and `-O2`, board wake sources, backlight readiness,
touchscreen lid gating, keyboard trace, keyboard HID, WN8030 firmware commands,
previous-log decoding and launch policy. Modified driver and board sources
compiled against the configured macOS XNU IOKit, startup and BSD records.
The complete local kernel built and prelinked successfully as
`6fa125bb57e9ed1e832aa465e3181556a52999749bd33c646ef2211e29ffde3e`.
Full image CI: [44039582833](https://github.com/UniXNU/UniXNU-sheng/actions/runs/44039582833).

The source author's device records include a
[60001 ms timer wake](https://github.com/zus12873/UniXNU/commit/1f7c45387aa66ee735efcf8d16db2dc40b76bc69),
a [power-key wake](https://github.com/zus12873/UniXNU/commit/b08b4087a20f07d25a7d4728b300f62bce8c5885)
and a [lid wake](https://github.com/zus12873/UniXNU/commit/db511b2f8789095ae0753ca1f69bc11637aa0a5e).
Those records use the author's 12 GiB unit. Physical sleep and wake verification
on the 8 GiB unit is pending.

Count a sleep only when ArmCpu entered it: `sleeps` in the `[sleep]` row of
`kern.unixnu_disp_diag`, and in the `sheng sleep:` log line, must increase. A
dark display is not a sleep. `woke by nothing (intid 0) after 0 ms; sleeps 0`
means that macOS announced the sleep and powered back on before the CPUs waited.
The 8 GiB unit has shown this one second after the sleep began, with HID
activity as the reason in the power log; the cause is open.

Integration: [ArmCpu #7](https://github.com/UniXNU/ArmCpu/pull/7),
[UniXNU #299](https://github.com/UniXNU/UniXNU/pull/299) and
[UniXNU-sheng #127](https://github.com/UniXNU/UniXNU-sheng/pull/127).

## Boot CPU suspend and RPMh residency on a 12 GiB tablet

On a dual-boot sheng running macOS 27.3 (26C5035r), the boot CPU resumed
through the reset vector after three power-key waits and one lid wait in
a single boot. Both valid RPMh samples showed **zero CXSD and DDR
residency**. These results apply to the experimental kernels listed below.
They leave system-wide suspend and the 8 GiB model unverified.

### Test conditions and controls

The test used `platform-sleep=1` and requested PSCI core suspend
(`0x40000004`). Cluster suspend and system sleep sets stayed disabled.
The [power evidence](../porting.toml) records the full local device commit
IDs. The watchdog guard and read-only probe were local changes. The
additional diagnostic fields below require that instrumentation.

| Device revision | Platform waits (ms) | Result |
| --- | --- | --- |
| `98715f6` | 211337, 207021 | Both power-key waits used WFI. Each recorded one tick refusal and no PSCI attempt. |
| `d254e80` | 86473, 810699, 268577 | Three power-key waits each recorded one power-down. Discard the last wait's RPMh sample because the compiled probe lacked the counter reads. |
| `54fd6f3` | 477397, 1840353 | Two power-key waits with the probe off each recorded one power-down. |
| `54fd6f3` | 757175, 351277 | Power-key and lid wakes with the corrected probe. Both recorded one power-down. |

The two later revisions checked the inherited watchdog at boot and again
before core suspend. Both STATUS calls returned zero in x0 and x1, so the
board skipped a redundant disable. These trials did not exercise suspension
and restoration of a running watchdog.

### Measuring the two wake routes

On the instrumented kernel, set `kern.unixnu_sleep_rpmh_stats=1` before
the first snapshot. Run `sysctl -n kern.unixnu_disp_diag` before and after
one wait on battery, disconnecting SSH in between. Keep the boot session
and probe setting unchanged within each pair. Repeat with the other wake
source, then restore `kern.unixnu_sleep_rpmh_stats=0`. The probe reads the
three tagged RPMh records twice at each boundary and rejects inconsistent
reads.

For each pair, `[sleep arm] entries`, `[sleep psci] att` and `pd` each
advanced once, with no inline return, error, tick refusal or watchdog
tick. Check the board's wake counters as well as the pending interrupt
number. Only `pwr` advanced for INTID 513 and only `lid` advanced for
INTID 240. Each interval yielded one sample and no invalid reads.

| Wake | ArmCpu (ms) | Probe ticks at 19.2 MHz | Probe (ms) | AOSD | CXSD | DDR |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Power key | 757175 | 14537711803 | 757172.490 | 0% | 0% | 0% |
| Lid open | 351277 | 6744470454 | 351274.503 | 0% | 0% | 0% |

The probe interval lies inside the ArmCpu wait. Divide the probe ticks by
19200 to get milliseconds. The two windows were 2.510 ms and 2.497 ms
shorter than their corresponding ArmCpu waits. Residency is the change
in accumulated ticks divided by the probe ticks. Each record had zero new
entries and zero additional ticks in both windows. The aggregate DDR record
cannot distinguish self-refresh modes. The samples do not measure standby
power.

SH0, MC0 and ACV requests were zero in both snapshots at suspend entry.
The video driver still reported its vote. Display quiescence allowed
multimedia vote changes, but the system mask was zero. These software
requests alone cannot identify which resource prevented deeper sleep.

### Resume checks

The operator confirmed display and input on both sampled wakes.
WindowServer kept its PID and Wi-Fi completed M3 on both cycles. The
backlight received a confirmed frame without fallback on each wake.
After lid open, the two backlight engines acknowledged the driver event
in 667 ms. Time to a visible image was not measured separately.

Across the lid snapshot pair, 10 of 851 UFS interrupt waits reached their
1 ms limit. Neither endpoint showed old requests, poisoned slots or
verification errors. The snapshots include awake time. They cannot
locate those waits within suspend or establish a failed I/O command.
