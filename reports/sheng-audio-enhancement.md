# Native DAP development, 2026-11-30

Current av3/av4 status:
- **av3 (DAP stability)**: Stock `Forte.acdb` default CKV enabled Dolby DAP (`0x4615`, `MID 0x100108db`) Volume Leveler (`0x1073c`/`0x1073d`), Media Intelligence dynamic steering (`0x108e5`..`0x108e8`), and Dialogue Enhancer (`0x10738`), causing automatic volume pumping when HAL applied pre-DAP attenuation. `scripts/sheng_stock_audio.py` now overrides those 7 four-byte PIDs from `1` to `0` while keeping DAP enable (`0x10904=1`), static speaker tuning, 4-channel 24-bit TDM, and 6-amplifier CS35L43 Halo Protection. Deployed on `boot_b` (`macOS 27.3 / 26C5035r`, UUID `37775E54-22B2-40B4-AA3B-65D13E0443B3`); user confirmed automatic volume pumping is resolved.
- **av4 (volume curve)**: Preserves all 7 DAP stability overrides and starts coarse step 1 at `-51.0 dB` (previous step 5), rising smoothly to `0.0 dB` (`-51, -48.5, -46, -43.5, -40.5, -37.5, -34.5, -31, -27.5, -24, -20, -16, -12, -8, -4, 0 dB`, with exact mute at step 0 and `-72..-51 dB` fine range below step 1). Deployed on `boot_b` (UUID `CD7B79CB-18B8-436B-A8AB-C5E1B048A0AC`); live HAL binary hash matches the new build and desktop/audio services are running. Subjective listening across steps 1..16 remains pending user confirmation.

## Source and packaging boundary

The existing official board builder calls `prepare-sheng-stock-audio.py`.
`SHENG_STOCK_AUDIO_MANIFEST` selects private schema-1 inputs with exact SHA256:
ACDB, resource and mixer XML, Protection WMFW and six per-amp WMDR files.
No manifest generates an empty descriptor and preserves legacy playback.
Invalid or unsupported inputs fail the build. A present descriptor selects
the stock route at boot; runtime failure cannot opt into legacy. Proprietary
bytes exist only in local inputs and generated build output in
`__DATA_CONST,__const`; their hashes enter the existing source report.

`package.sh` is unchanged. There is no second packaging system.

## System volume and CoreAudio

`hal/ShengAudioVolume.h` adapts the stock `-72 dB` quiet range to the system's
16 coarse steps. The current curve (av4) uses `-51/-48.5/-46/-43.5 dB` at steps
1..4 (`+2.5 dB` per coarse step, `0.625 dB` per quarter step), then `+3.0 dB`
for steps 4..7, `+3.5 dB` for steps 7..10, and `+4.0 dB` for steps 10..16 up to
`0.0 dB`. Below step 1 the slider interpolates from `-72` to `-51 dB`. The inverse
and HAL decibel properties use the same law. Zero scalar mutes exactly. The 0 dB
maximum, TPDF conversion and 480-frame gain slew remain. These values describe
digital attenuation, not measured acoustic SPL.
CoreAudio and shared PCM remain stereo / 16-bit / 48 kHz. The independent
backend is four channels / 24-bit / 48 kHz. No stereo declaration was widened
to approximate downstream processing.

The HAL ignores stored `ShengEffectsMode`, clears the retired shared mode,
reports `xseq` as read-only zero, and accepts only an exact-zero compatibility
write. `AudioProbe` does not include or execute the generic effects engine.
The old mathematical fixture remains a regression input. The builder emits
no settings app.

## Volume and connection-ownership follow-up

The stock input is the locally preserved sheng OS3.0.306.0.WNXCNXM image,
not a claim about the newest firmware. Its ODM music/speaker curve has positive
points 1/-72 dB and 10/-60 dB, media volume maximum index 150 and a final
150/-0.3 dB point. Six amplifier gains remain 18 dB. Applying
index=1+149*scalar directly to macOS produces the following coarse-step jumps:

| System step | Previous digital dB | Candidate digital dB |
| ---: | ---: | ---: |
| 1 | -59.65625 | -60 |
| 2 | -49.4125 | -58 |
| 3 | -40.0625 | -56 |
| 4 | -34.4625 | -54 |
| 16 | 0 | 0 |

Thus 2->3 was +9.35 dB and 3->4 was +5.6 dB. Both become +2 dB in av2 after the Android fine-index audit.
The new curve never exceeds the previous curve at an existing slider scalar;
host regression checks the full range. Quarter steps in the quiet 1..4 range are 0.5 dB; later quarter steps are at most 1.25 dB.
The gain still applies in the HAL before the selected ADSP/DAP graph. This
change does not invent a private post-DAP gain command or interpret unknown
DAX gain units. DAP level-dependent acoustic behavior still needs listening
at safe levels after deployment. The user authorized one official incremental av2 release and boot_b-only deployment on 2026-11-30. The private audit evidence is inputs/logs/av2-volume-stability/AUDIT.md, including all 150 positive Android fine indices and explicit physical-key uncertainty.

The au6 sample at 23:37 Asia/Shanghai identifies boot UUID
A4D55881-933F-4C81-8B75-199E0FED0C0F, Ready without Running, no first fault,
zero late periods, scalar 0.125 and 103977 HAL writes. The previous av1 sample
had Running and 7745280 completed frames; the later sample froze at 7985760,
exactly 5.01 seconds later on the PCM timeline. HAL writes and its written
position continued advancing. The service keeps playback for five seconds
after a STOP request, which is consistent with the observed state change.
These snapshots support the ownership defect; they do not constitute a full
time trace proving every cause of silence. Current dmesg and the scoped
unified-log query returned no matching audio entries.

ShengAudioUserClient::clientClose previously sent both global STOP requests
even if that connection had only mapped a diagnostic page. The diagnostic
reader uses IOServiceOpen/IOServiceClose and therefore stopped another
connection's active playback. The HAL can retain its positive I/O user count
and continue writing without issuing another StartIO. The extracted original
clientClose reproduces two STOP calls from a reader with no START calls.
XNU's IOUserClient::clientDied also calls clientClose, so owner death must
still release its own requests.

ShengAudioClient.h now maintains one reference per direction per connection,
with shared direction counts serialized by the provider's IOLock. An observer
has no references; unowned STOP, repeated START/STOP and repeated close cannot
stop an active owner. Multiple owners keep a direction requested until its
last owner stops or closes. Rejected starts acquire no reference; rejected
explicit stops retain it for retry. Last-owner close releases both directions
as applicable. The ABI, shared-ring ownership and HALO/ADSP protection gates
are unchanged. The existing official source manifest includes the new header.

Do not describe the old au6 IOKit diagnostic reader as side-effect free:
closing its connection can stop playback until the service fix is installed.
Do not add a polling restart or bypass the pause, health or recovery gates.

Validation performed without opening an audio device:

- scripts/check-audio-client-host.py: the production provider and user-client
  close/request methods with ASan/UBSan, observer and multi-owner behavior,
  independent directions, rejected/duplicate/invalid requests, owner close,
  overflow and 3000 concurrent connection lifetimes.
- scripts/check-audio-enhancement-host.py: actual HAL setters/getters and both
  conversions at all 65 quarter-step positions; 10001 curve/inverse and
  previous-gain ceiling samples; existing quantization and effects fixtures.
- ShengAudioService.cpp passes arm64e syntax-only checking with the existing
  official board builder's compile_cpp recipe and its warning/error policy.
  This emits no target object and performs no link or image build.

Private observations, the original-close reproducer, source snapshots and
validation logs are under inputs/logs/audio-volume-stability at the workspace
root. No release, flash, reboot, user volume change or playback test was
performed for this follow-up. Device acceptance remains pending.

## Graph and media propagation

The importer validates complete graph keys, module/container ownership,
connections, default calibration and cross-subgraph dependencies against SGIT.
It emits 29 modules in order b0000002 -> b0000008 -> b000001c -> b0000001,
a 2744-byte GRAPH_OPEN and 162 calibration blocks / 7224 bytes. The three
omitted external connections are outgoing fanouts. External input dependencies
are rejected. Retained edges must connect writer 0x4001 through DAP 0x4615 to
sink 0x4433; removing DAP must disconnect that path. This establishes the
static route boundary, not actual DSP acceptance of omitted fanouts.

Stock tag 0xc00000db resolves to MID 0x100108db. Five DAP instances exist;
the selected speaker instance is 0x4615. Stored calibration becomes real
16-byte APM parameter headers with independent alignment, not a raw GEF
envelope. Enable PID 0x10904=1 is deferred until graph/source configuration.
Production sends the stock default and requires a matching successful GET_CFG
IID/PID, four-byte value 1, valid bounds and no overall or parameter error.

Writer/decoder/converter IDs are 0x4001/0x4003/0x4004. Their stereo source
format is configured independently. All selected subgraphs PREPARE/START in
one APM transaction, following the pinned graphservices client, to allow
inherited media to propagate across connections. STOP/CLOSE reverse the list.
Commands check token, ports, domains, response opcode and original opcode in
basic results. Basic success cannot replace dedicated GET/map/PRM replies.
Stream completions during waits use active endpoints, including stock WR_SHMEM.

The 28-byte TDM schema is resolved against Audioreach graphservices commit
7e4e1dc2ccb3fab85c80ba8ce0c7cf060305f53d, spf/api/modules/pcm_tdm_api.h:

| Field | Selected value |
| --- | --- |
| LPAIF / interface | 0 / 1 |
| Sync source / data-out enable | internal (1) / 1 |
| Slot mask | 15 |
| Slots per frame / width | 4 / 32 bits |
| Sync mode / inversion / data delay | short bit (0) / 0 / 1 BCLK |
| Reserved | 0 |
| Derived bit clock | 6144000 Hz |

Sink media is exactly 48000/24/4, lane mask 2 and clock parameter [0,0,4,0].
Backend MFC media is 48000/24/4 with map [1,2,4,5]. Unsupported variants fail
import; original bytes remain intact. DAP-adjacent MFC formats remain inherited,
and the private adjacent module is included unchanged. PREPARE/START and owned
PCM completions are runtime admission checks, not queries of internal DAP
channel counts. No supported GET for arbitrary DAP port format is established.
APM_PARAM_ID_PORT_MEDIA_FMT_REPORT_CFG is debug logging, not that GET.

## Six-amplifier processing

Stock initial setup directly uses the muted stock transport program and
requires all six amps. The legacy I2S program remains for empty descriptors.
Stock transport uses DSP_A, 24-bit words in 32-bit slots, original RX pairs,
18 dB gain, 4 ms soft ramp, PLL code 0x28 and FS monitor 18/33. These values
are source-derived, not measurements of the Android electrical bus.

| Amp | RX1 / RX2 | TX1 source / slot |
| --- | --- | --- |
| TRL | 0 / 4 | Zero / 0 |
| TLH | 2 / 6 | DSP_TX5 / 1 |
| TLL | 2 / 6 | DSP_TX5 / 0 |
| BLH | 3 / 7 | DSP_TX5 / 3 |
| BLL | 3 / 7 | Zero / 0 |
| BRL | 1 / 5 | DSP_TX5 / 2 |

TX2..4 stay Zero with original slots. Only selected reference transmitters
are enabled. Runtime consumes Noise Gate 16245, DRE off and ASPTX reference
routing; metadata-resolved INP_CND_CH_BAL=0 enforces Channel Swap Off after
HALO starts. The fixed manufacturer reference tree is
ecb48c9495fc9aff0c340f9de53cb944a58b448a.

WMFW windows and WMDR records are checked. HALO transfers are bounded to
128 bytes and failed I/O is drained. The loaded algorithm table supplies
actual XM/YM bases and version checks for every relocation. WMDR offsets
are bytes; control offsets are words. All relocations validate before writes.
Selected inputs contain 55 firmware segments, 182 controls, and
326/313/327/313/326/326 coefficients for TRL/TLH/TLL/BLH/BLL/BRL.

Load keeps cores stopped and output muted. Once ADSP starts TDM and queues
silence, all six cores start and run stock PLAY with HALO/error/AUDIO_STATE
checks. Owned WRITE_DONE progress on the selected writer is required before
opening any amp output. Priming does not consume user PCM. Its completion
restarts playback lead observation rather than inheriting a previous run.
All six must pass; partial failure shuts down the group and withdraws readiness.
Periodic health checks include all four manufacturer DSP fault scratch words. Stop retires DMA and mutes the
whole group before waiting for any PAUSE mailbox, then stops the ADSP graph.

The actual stock OS3 driver exposes Delta Select / delta-%d. The selected
mixer has no nonzero Delta Select request, so the current policy uses base
Protection coefficients. Unsupported nonzero requests are rejected. Old Fast
Use Case music text names are evidence, not interpreted as WMDR inputs.
CAL_AMBIENT=30 follows stock startup; no resistance, calr or checksum is
invented. RX2 slots 4..7 relative to the four-slot frame still need actual bus
and per-unit validation. They do not prove eight program channels.

## Ownership and bounded recovery

Eight active slots check token, map handle, exact address, endpoint and
ports/domains. Stale/duplicate completions and invalid capture bounds cannot
consume identities or refill streams. Tokens do not wrap. The existing 64 KiB
buffer contains output slots below 16 KiB, exclusive OOB scratch at 16..32 KiB
and capture at 32..64 KiB. Stock output and capture have separate maps.
OOB terminal identity, parameter headers, bounds and errors are checked;
unacknowledged configuration memory cannot be overwritten.

Output recovery allows three attempts, five seconds apart. It retires the
stream, shuts down the amps, obtains graph CLOSE and map UNMAP ACKs, then
clears those owners. A shared physical amp reset checks GPIO transitions and
all six saved DEVID/REVID pairs before clearing HALO poison. It reloads the
whole route and restores readiness while muted. Long amp I/O drains stream
completions, including concurrent capture. DSP-down withdraws readiness even while idle. It never resets the shared ADSP,
which also serves charging/PMIC.

Capture recovery uses its own graph-presence mask, CLOSE/UNMAP fencing and
a fresh map/graph before input readiness. It requires completed hardware
bring-up and is independently bounded to three attempts. A lost MAP reply
without a handle stays blocked: neither a stream close nor a software flag
proves that mapping was released. These terminal cases require a new DSP
lifetime or a separately qualified recovery protocol; they are not claimed
recovered.

## Validation and acceptance boundary

The lifecycle fixture extracts production methods and injects failures at
every amp position, startup/output/mute/pause/health operation, DAP reply field,
graph command and recovery fence. It checks silent priming, restart, group
mute, concurrent capture, split maps, no fallback and retry bounds. Host peers
model replies; they do not establish firmware execution.

Current-source evidence under the workspace root:

- inputs/logs/dolby-native-implementation/continuation/tests/results.json:
  host commands/results for GPR, AudioReach, stream, command, volume/HAL,
  lifecycle, stock-C/HALO, importer, official build hook, legacy amp and GENI.
- inputs/logs/dolby-native-implementation/continuation/target-compile/:
  six arm64e objects, compiler logs and source/recipe hashes.
- inputs/logs/dolby-native-implementation/generated/stock-audio.json:
  private input hashes, parsed TDM, route boundary and amp policy.
- inputs/logs/dolby-native-implementation/protocol/runtime-api-sources.json
  and media-api-sources.json: fixed official API/source provenance.
- inputs/logs/dolby-native-implementation/continuation/source-verification.json:
  protected repository/index comparison and packaging/volume checks.

Target objects use cached official XNU/board recipes, iPhoneOS27.2 SDK,
arm64e iOS27 kernel ABI and macOS XNU defines. HAL checks use the macOS SDK.
This does not establish full link/prelink/release or any device checkpoint.
A future official image must reconcile boot dependencies and qualify linked
image capacity. Actual DAP media propagation, clocks/mailboxes, RX2, six-unit
acoustics/protection, failure/restart and default persistence remain hardware
acceptance work. Apple Music Atmos/JOC rendering is a separate content/player
claim. Apple spatial rendering cannot replace this board chain, and
AudioDriverKit does not supply Xiaomi DAP protocol or tuning.

# Historical sp17 generic processing candidate

The current transport is 48 kHz, 16-bit stereo. Six CS35L43 amplifiers consume
slots 0 and 1 in two groups of three. ASP RX1 is the amplifier input name;
it does not mean that both groups receive the same PCM slot. This release
keeps the amplifier routing, 18 dB hardware gain and hardware fault controls.
It does not create six independent output channels.

The portable chain processes each 480-frame period once after CoreAudio's
contexts have mixed into the shared ring, before the ADSP write. It includes
sub-bass filtering, three biquads, a complementary 220 Hz split, stereo-linked
per-band dynamics, optional frequency-limited M/S widening and a linked
-1 dBFS digital peak ceiling. It uses fixed-point arithmetic and no allocation
or floating point in the kernel processing path. The compressor gain law
approximates 2:1 in dB, with 5 ms envelope attack and 150 ms release. It applies
reduction only, without makeup gain. Volume-normalized thresholds avoid
changing the intended dynamics when the user lowers the system volume.

Xiaomi Audio exposes four immediate, persistent choices through a custom
CoreAudio CFPropertyList property: Original (bit-exact bypass after transition),
Balanced (default), Dialogue and Cinema (high-band width 1.2 with normalized
matrix gain). Changes crossfade over 10 ms; stream starts and timeline jumps
clear history. The boot test tone bypasses this processing. The settings app
runs only while open and requires no agent, root helper or polling timer.

The HAL uses the stock ODM music speaker curve's positive indices 1..150,
normalized to scalar 0..1, with a -72 dB reporting floor. Zero scalar mutes.
The last point remains 0 dB to preserve the prior HAL maximum; stock is -0.3 dB.
At scalar 0.0625 the new mapping is -59.65625 dB rather than -31.640625 dB.
These are digital gains, not acoustic measurements. A 10 ms gain slew and TPDF
16-bit conversion reduce discontinuities and low-level quantization artifacts.
The shared control ABI is version 2; matching kernel and HAL must ship together.

This is an initial portable processing chain inspired by the functional blocks
in the stock DAX profile. Its generic coefficients are not converted DAX gains.
No DAP library, Atmos object renderer, Apple AID27 DSP graph, per-driver
crossover or calibrated excursion/temperature model is included. Existing
hardware watchdog/brownout controls remain in place. Digital limiting is not
speaker protection. Positive low-bass boost waits for driver measurements.
Independent driver tuning also requires a validated multi-slot route.

Run `scripts/check-audio-enhancement-host.py` and the existing
`check-audioreach-host.py`. Tests cover curve inversion, quiet-level dither,
actual custom-property marshalling and validation, bypass, spectral response,
stereo linking, bounded peaks, history reset and transitions. Host DSP results
are not speaker response measurements. Qualification also needs the official
release, boot and same-volume listening on the tablet.

`Xiaomi Audio --capabilities` queries system decoder formats and the Apple
spatial mixer component without opening audio I/O. Component presence alone
cannot establish Atmos/JOC rendering. Apple Music Atmos remains a separate
content/player qualification and does not load Xiaomi's DAX tuning.

## Full-link qualification

The first complete native link exceeded the available writable collection data
window by 32 KiB and the prelink overlap check rejected it. The stock byte blobs
are immutable transport/firmware input, so the generator now emits them into
`__DATA_CONST,__const`. The measured remaining constant-data window was 240232
bytes before this change. No collection address, retained segment, hardware
parameter, or overlap check was changed. Pointer tables and runtime state keep
their normal placement. Full release verification must validate the resulting
segment layout before deployment.

## Hardware continuation: first-failure capture

The up2 baseline boots with gpu-bundle-system=0; the user reports its display
and touch working. Its real DAP path still withdraws readiness after playback.
A new passive first-failure record occupies control-page bytes 3648..3695,
after the existing property trace. Publication writes its magic last. It retains
the failing stage, amplifier, last HALO transaction, DSP status and owned PCM
progress before group cleanup can overwrite them. HALO register access remains
serialized on the audio owner thread. The record adds no polling or hardware
reads, and does not relax any output, error, DMA ownership or recovery gate.
The candidate enables the existing log-audio group and preserves up2's GPU
setting. This diagnostic change does not establish the cause or fix of no audio.

The au1 device record identifies stage6, amp0: HALO_STATE at the resolved
0x02800fa8 remains zero after a successful register read, with ADSP up, four
buffers in flight and 44 owned WRITE_DONE completions. This bounds the first
failure to HALO startup rather than graph start or PCM transport. The au2
candidate asserts GLOBAL_EN before starting/waiting for HALO, while AMP_EN is
clear and PCM is Zero. Output remains a separate group qualification step.
The manufacturer driver distinguishes GLOBAL_ENABLES from AMP_EN and leaves
global operation off only in standby; the former sequence waited for HALO with
global operation disabled. The host model now requires global operation before
HALO advances and counts only AMP_EN as speaker activation. Sanitizer coverage
passes 321 transport/relocation and 37207 runtime assertions. Device confirmation
of this power-sequence candidate is still required.

The au2 device still reports the same HALO startup timeout (45 owned periods),
so GLOBAL_EN alone is insufficient. The au3 candidate also moves ASP enables
and all five monitoring ADCs before HALO qualification; TEMPMON adds bit0x400
to the former0x3300 monitor mask. The manufacturer DAPM graph lists ASP inputs
and these monitors as DSP dependencies. Startup-only failure captures sixteen
clock/reset/power/ASP/IRQ/MPU/watchdog words before cleanup, within the still
muted Loaded phase. Audible fault shutdown performs no extra diagnostic reads.
The fault record now ends at byte3760. Host model/runtime checks pass; device
confirmation remains pending. No observed working playback is claimed.

The au3 device captured MPU_ERR and X/PM violation0x10001 with PLL locked,
core enabled and ASP/monitor/global operation active. The au4 candidate places
the original four-bank MPU permissions in the start phase and verifies every
write, after activating the domain and before core execution. Original
wm_halo_bus_error clears MPU status with zero; this is performed and verified
only before execution, followed by IRQ3 W1C. Fresh execution faults remain
terminal. Startup snapshots add violation addresses, permission values and AHB
state, ending at byte3792. Host321+54736 checks pass; no working audio is claimed.

Full-flow follow-up: au4's strict0xffffffff equality had no implemented-bit
mask basis and is not required by the original driver; it stopped before core
execution on an actual XMEM readback3. The request and transfer checks remain,
without that invalid equality assumption. Au5 restores the original same-device
cold core values0x80/0x281 and fixes pause/resume domain restoration. The device
now reaches Running before PLAY; its firmware initializes DACPCM1 to DSP0x36.
Au6 re-establishes the muted host boundary after firmware initialization and
PLAY rather than assuming peripheral routing stays unchanged. The host model
now reproduces firmware routing changes (321/59547 assertions pass). Successful
protected sound remains to be established on hardware.

Au6 device result: first playback Ready+Running,174240 frames,0 late; normal
stop Ready/non-Running,309120 frames; resume Ready+Running,247680 frames,0 late.
No first-failure record is raised. All six HALO/output qualification and periodic
health paths are reached. Generic effects remain0. The user has been asked for
audibility feedback; no acoustic or per-speaker measurement is claimed.

The user now confirms audio works. Stock DAP enable readback and the production
route are established; on/off acoustic comparison and Atmos content decoding
or object-rendering capability have not been demonstrated.
