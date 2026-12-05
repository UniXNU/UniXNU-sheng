# Xiaomi Fingerprint

The sheng fingerprint service manages FPC1020 templates and a QSEE KeyMint
identity. Native loginwindow, the native lock screen and system authorization
remain responsible for their own interfaces. This package does not register a
Touch ID provider or replace Apple authentication mechanisms.

## Architecture

The root manager owns the smart-card reader transport and serializes sensor
operations through the shared operation lock. The CryptoTokenKit extension
publishes the certificate and the EC P-256 authentication key. Signing requests
reach the original FPC and KeyMint trusted applications. Every signature needs
a fresh fingerprint hardware authentication token bound to the KeyMint operation
handle. The manager verifies each signature against the published certificate.
There is no normal-world private key or reusable software authentication receipt.

The board reader uses TKSmartCardSlotEngine/TKSlotParameters SPI and the
com.apple.private.ctk.slot-type entitlement. This adapter is tied to the selected
macOS profile. CTK registration, signature enforcement and actual login require
device qualification; source compilation alone does not establish support.

## Setup and use

Open Xiaomi Fingerprint, retain or enroll templates, then choose Set up smart
card. Provisioning requests a fingerprint to obtain the hardware secure user ID
and another fingerprint to sign the identity certificate. Existing identity keys
are retained. The service waits for system enumeration and pairs only its own
public-key hash with the database owner through sc_auth. Password authentication
remains available. Smart-card authentication is a single system facility used
by login, lock and authorization; it does not have separate custom GUI policies.

Rejected captures are retried within the original identification deadline;
transport failures and fingerprint mismatches still fail authentication. Setup
reports provisioning, public-key export, certificate signing and pairing as
separate progress messages. Failed operations save bounded diagnostics in the
root-private `last-operation-error.json` database file. Public progress contains
only the failure state; subprocess logs record the stage and exit status without
signing inputs or hardware authentication tokens.

The sudo switch enables the sudo_local PAM adapter. It asks the same root service
to sign a random challenge and verifies that signature; PAM never operates the
sensor itself. Failure returns PAM_IGNORE so the system password stack can run.
GUI PAM services are not modified. The key-management candidate exposes a
separate P-256 ECDH identity only after a hardware agreement self-check. System
keychain wrapping and password-free desktop entry still need device qualification.

## Desktop authentication feedback

While Xiaomi Fingerprint is open, it monitors root-owned, bounded status in
`/var/run/sheng-fp-auth.json` for external CryptoTokenKit operations. The
`--auth-prompts` launch mode runs only this desktop monitor without the settings
window. It does not start authentication or enable smart-card login. This mode
must be launched explicitly; this change does not install a new login agent.

The helper publishes waiting only after sensor wakeup setup succeeds, then
publishes capture processing. The manager reports hardware authentication and
the final signature or agreement result separately. The panel distinguishes
timeout, no match and device error; it never treats a key operation as proof
that the desktop or keychain unlocked. Terminal failures do not auto-retry.
The status contains only operation ID, phase, owner UID and uptime. The GUI
checks root ownership, permissions, file type, owner UID and freshness, and
hides its panel outside the unlocked console session. It does not provide a
native loginwindow or secure lock-screen prompt.

These source changes require a matching official runtime and owner trust-cache
build before device use. Desktop display timing, sensor capture behavior and
password-free keychain unlock remain unqualified until observed on the device.

## Migration and removal

At installation and every boot, sheng-fp-login-policy restores saved original
console/screensaver rights when it finds retired ShengFingerprint mechanisms.
It never installs custom authentication rules. The bootstrap removes the old
GUI PAM blocks and Authorization Plug-in, clears legacy authentication receipts,
and registers the token extension for root, _securityagent and the owner.
Uninstall disables the service and sudo adapter, restores native policy, and
retains encrypted templates and hardware identity material for recovery.

Use the official runtime build to include every Mach-O in the matching owner
trust cache. Do not disable library validation, add NOPASSWD: ALL, save account
passwords, simulate typing, regenerate installation keys, or reset persistent
Data. Build and device qualification results are recorded in the workspace
HANDOFF.md separately.

The KeyMint adapter configures its TA instance before token operations with the
running macOS product version. Android system and vendor security patch levels
are unavailable and reported as zero. It does not set verified boot state or
claim Android attestation support. TA acceptance requires device verification.

## Complete setup and recovery flow

The app's Check integration action requests read-only status from the broker.
It does not open the sensor. Status distinguishes private identity material,
matching public key and certificate, native account pairing, system smart-card
policy and requested/enabled settings. A certificate alone is not a ready login
identity. The last KeyMint command error is reported separately when available.

Setup retains an existing opaque key, exports its public key, signs and verifies
the certificate, registers the extension for system authentication, waits for
system enumeration, pairs only its owner's public-key hash and reads the pairing
back. Existing matching pairing is retained. Failure restores the prior card
presence setting. Removing the last template disables sudo and card presence;
keys and existing associations remain available for explicit recovery.

CTK uses the OpenHanko device-authentication lifecycle: SIGN can return
security-status-not-satisfied, beginAuth creates an independent auth operation,
and finish explicitly requests reader VERIFY. Authentication can also precede
SIGN. The root helper creates a KeyMint operation and obtains its challenge-bound
FPC HAT during VERIFY. The following SIGN supplies a digest to that same hardware
operation. It consumes a random, single-use reader receipt within eight seconds;
the helper aborts after ten idle seconds, cancellation or disconnect. The HAT
never leaves the root child. The manager verifies the completed signature.
Certificate APDUs support ISO 7816 GET RESPONSE chaining. Card removal, reset,
identity replacement and verification failure invalidate pending operations.

The broker drains bounded child output while waiting, cancels its tracked
helpers when its client disconnects, and rejects oversized responses. The sudo
adapter stays silent when no certificate exists, accepts only the root broker's
exact successful signing response and falls back to the system PAM stack.

Uninstall writes a persistent service-disabled marker before stopping the job.
The boot-image addon honors this marker across reboots. Explicit installation
removes it. Encrypted templates, opaque identity material and account pairing are
retained; uninstall does not silently regenerate or destroy credentials.

Login-keychain auto-unlock remains unimplemented: this sign-only identity does
not advertise ECDH or RSA decryption. Native login, lock and authorization need
hardware/system qualification after KeyMint key generation succeeds; none of
these readiness fields claims that qualification. FileVault unlock and Touch ID
provider integration are outside this adapter's current implementation.

The reader also publishes root-owned transport metadata. Read-only status accepts
it only from the current broker process, distinguishing reader registration and
advertised card presence from key/certificate and account-pairing readiness.
The helper supervisor executes only a fixed root-owned tool allowlist, without a
shell command string, in separate process groups. Cancellation/timeout terminates
the group, allowing hardware helpers to abort a pending KeyMint operation before
the bounded forced-stop fallback. Fingerprint waits also stop if their parent
exits. These paths require device qualification; compilation is not a claim of
race-free or successful native authentication behavior.

Pairing queries run in the database owner's bootstrap session with that owner's
UID and home directory. The root fixed-tool runner permits only the exact
owner-bound identities command and the read-only extension lookup. Pairing stays
privileged and is read back from the account record. Installation registers
updated trusted code once, before reader startup; unchanged boots and pairing
queries preserve a live extension's registration. Existing verified hardware
identity material is reused without another provisioning touch.

Fixed subprocesses derive HOME, USER and LOGNAME from their effective account.
This supplies the real home required by ctkbind sandbox initialization when the
manager originates from launchd. It does not change pairing privileges.

Privileged pairing enters the owner bootstrap namespace while retaining root
credentials. The fixed runner checks the protected owner, account name and
40-digit public-key hash. Pairing does not register an already live extension.

The system LaunchDaemon explicitly runs as root:wheel. The manager is not
App Sandbox constrained and performs privileged hardware, configuration and
pairing operations. The UI stays in the desktop session; the CTK extension
retains its system-required smart-card sandbox. Root UID and bootstrap session
selection are independent.

wmf31 device validation completed physical fingerprint-backed CTK signing and
native account pairing. sc_auth list and identities report the paired identity.
The signing-only key does not unlock the login keychain; macOS still requests
the user password for that keychain after smart-card login. Lock-screen and
login behavior require separate direct qualification.

## OpenHanko source reuse

`OpenHankoAuthOperation.m` ports the upstream TokenSession PIN format, VERIFY
template, secure reader interaction and PinpadAuthOperation into the existing
Objective-C extension. The upstream MIT license, exact source and adaptation
notes are in `third_party/openhanko` and included in the App resources. The pin is
`9b505f4ea8a8bf171e44bd10bfd3e923f394008d`. No external firmware is installed.
The sheng adapter keeps the existing FPC/KeyMint backend, certificate, templates
and account hash. It omits upstream host-PIN fallback because the board has no
PIN verifier. It does not import an unlocked time window or simulated keystrokes.

The .bio2 instance refreshes immutable CTK metadata without changing the public
key. Host tests cover auth-first and sign-first, single consumption, expiry,
cancellation, powerdown, identity replacement, host-PIN refusal and actual Apple
slot-engine routing with simulated hardware. Root-child pipe tests cover EOF,
cancellation, idle expiry and failure aborts. Native activation and real FPC/HAT
signing with this lifecycle still require device validation. Some macOS callers
may still collect a PIN in their own UI; no universal PIN-free UI is claimed.

## Key-management candidate (0.8)

Set up smart card retains the authentication key and prepares a separate KeyMint
AGREE_KEY identity. Both identities require operation-bound fingerprint HATs.
An ephemeral P-256 peer verifies the hardware shared secret before the management
certificate is published. Shared secrets, private keys and HATs are never saved
in metadata or logs. The management certificate is signed by the retained
authentication identity. Existing management blobs are retained, never rotated
by an update or a failed setup.

The reader binds each single-use receipt to signing or key agreement. A receipt
for one purpose cannot authorize the other. Both paths abort on cancellation,
expiry, card removal, reset and identity replacement. Key exchange accepts only
a validated 65-byte P-256 point, encodes the peer as SPKI for KeyMint, and returns
exactly 32 bytes through the CTK operation. A different hardware operation may
need another fingerprint; a single-touch experience is not yet qualified.

Status reports identity pairing, qualified key-management material and system
keychain qualification separately. A paired signing hash is not evidence of a
saved keychain unlock credential. System keychain pairing remains unverified
until a native, end-to-end device test establishes it. Completing that initial
system setup can require one password authorization in Apple's UI.

The current native lock screen starts CTK authentication after an explicit
submit. Automatic touch-only activation is not implemented by this candidate.
No keyboard event, account password storage or replacement login mechanism is
used to simulate it. This package does not implement SEP or FileVault support.
