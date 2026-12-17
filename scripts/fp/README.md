# Xiaomi Fingerprint system service

The sheng macOS runtime enables `payload.runtime.fingerprint = true`. With the
paired UniXNU runtime integration (PR #347), normal packaging compiles and signs
Xiaomi Fingerprint.app, its root service, CLI and PAM module, merges them into
the owner addon and includes all six Mach-O CDHashes in the owner trust cache.
The device changes are in PR #168. Merge the core integration before the device
selection; older core builders do not know this capability. iPadOS is unchanged.
No user installation, Python runtime or per-operation admin prompt is required.
Before the first build, place the stock signed fpcsheng.mbn and keymint.mbn from
your own sheng firmware dump in `.cache/firmware/qcom/sm8550/sheng/`. They must match
`firmware/fingerprint/manifest.json`. `stage-fingerprint-firmware.py` checks both
files before writing any staged output; normal runtime packaging embeds them
under `/private/var/ngpu/firmware/qcom/sm8550/sheng/`. Missing/mismatched inputs stop
the build with the exact path rather than produce an unusable application.
These proprietary inputs are never committed or fetched from an unverified URL.

At boot `org.unixnu.sheng-fingerprint` loads the root-owned bootstrap from the
addon. It publishes the application under /Applications and copies signed helper
binaries into /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint.
It binds group 1 once to the first regular local admin console account; before
that login, launchd retries every 15 seconds. Existing owner_uid, encrypted db.bin,
labels and the sudo enable/disable choice survive updates. Fresh ownership starts
with sudo fingerprint disabled. Refresh and enable the App switch explicitly.

The GUI runs as the user. Its root daemon accepts only six fixed actions over a
local socket, authenticates the kernel-provided peer UID and the root-owned owner
record, serializes management actions and invokes a fixed protected CLI. Disable
remains available while enrollment is busy. The GUI never supplies a trusted UID
or arbitrary command path. The daemon never executes shell text from the GUI.
Root privileges apply to this service's fixed actions. This does not grant the GUI
all TCC permissions, Apple Secure Enclave/Touch ID identity, login authorization,
secure tokens, full-disk access or keychain unlock.

### Lock Screen and screensaver policy

By default, boot provisioning keeps macOS's stock `system.login.screensaver` rule
(`["use-login-window-ui"]`) so `loginwindow` renders the native full-screen wallpaper
and clock Lock Screen instead of falling back to `SecurityAgent`'s legacy black
password modal. On every boot without explicit opt-in, `bootstrap.sh` runs
`sheng-fp-login-policy --disable` so persistent Data volumes rewritten by older builds
automatically restore stock `["use-login-window-ui"]` (using
`/var/db/sheng-fp/screensaver-original.plist`, or falling back to
`org.unixnu.sheng-fingerprint.password-fallback` / the stock `use-login-window-ui` rule
if the backup is missing or corrupt). Custom/managed third-party screensaver rules are
never modified. `sudo` PAM fingerprint authentication, `Xiaomi Fingerprint.app`,
enrollment and `sheng-fp-cli` remain fully active under this default.

To explicitly opt in to the headless privileged `SecurityAgent` screensaver
Authorization Plug-in (which replaces the native wallpaper Lock Screen with
`SecurityAgent`'s password modal), create a root-owned, non-group/world-writable marker
file `/var/db/sheng-fp/screensaver_enabled` (for example
`sudo install -o root -g wheel -m 600 /dev/null /var/db/sheng-fp/screensaver_enabled`)
and reboot (or run
`sudo /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-login-policy --enable`).
When opted in, the plug-in checks that the console is locked and owned by the configured
UID, checks an enrolled template database (`db.bin`) and optional username context, and
allows only a successful protected CLI identify. It refuses unrelated users/unlocked
sessions, bounds the child to 12 seconds and keeps the original password rule as the
second branch of a `k-of-n=1` policy. It does not modify `system.login.console` or
provide first-boot login, CryptoTokenKit or keychain unsealing. The original rule is
saved under `/var/db/sheng-fp/screensaver-original.plist` and removed after restoration.
To return to the stock native Lock Screen, remove `/var/db/sheng-fp/screensaver_enabled`
(or create `/var/db/sheng-fp/lockscreen_disabled`, which takes precedence and disables
the plug-in immediately) and run `sheng-fp-login-policy --disable` or reboot.

The App supports five templates, streamed enrollment progress, local display
names, deletion and a sudo switch. The stock TA has a pool of eight algorithm
instances; repeated BIO_INIT consumes it. CLI/PAM now share a root-only receipt
keyed by kern.bootsessionuuid and initialize once per boot while holding the
operation lock. A pending/failed initialization is not retried in the same boot.
The specific error -243285912 (0xf17fc068, mapped from algorithm result 104)
comes from the stock pool-limit branch. After an older CLI exhausts that pool,
restart once after updating. Preserve db.bin; no re-enrollment is required.
Do not mix old CLI/PAM binaries with this lifecycle or bypass it with raw commands.

## Development and recovery

On the build Mac, from this device checkout:

```sh
python3 scripts/check-fingerprint-app-host.py
python3 scripts/check-fingerprint-db-host.py
python3 scripts/check-fingerprint-host.py
python3 scripts/build-fingerprint-app.py /tmp/sheng-fingerprint-system
```

The standalone output is for development updates to an existing installation;
`install.sh <local-account>` is not part of the normal release workflow. It must
only run on the tablet. Never point a root launchd job at user-writable /tmp files.
The optional uninstall script unloads the service, removes only the marked PAM
block and retains the encrypted database. A later runtime boot provisions it again.

For manual operations use the protected helper directory's sheng-fp-cli. To disable
fingerprint sudo immediately from an existing root/password session, create
/var/db/sheng-fp/sudo_disabled. Busy, errors and unrelated accounts retain the PAM
password path. sudo timestamp caching or a NOPASSWD rule can skip PAM entirely;
check that policy before interpreting a password-free sudo as fingerprint success.
Polling deadlines cannot guarantee a blocked synchronous kernel/TA call returns.
Host lifecycle/policy/DB checks and compilation are separate from device enrollment,
sudo and login qualification. System login and keychain support are not claimed.

## Enrollment timeout and application identity

Each touch/capture/lift refreshes the 30-second idle period. There is no 40-touch
limit and no overall 300-second GUI deadline while the service reports new
activity. A finger held without lifting also expires after 30 seconds; rejected
images may be retried after a real lift. Progress frames reset the IPC receive
wait only when the manager publishes new activity. A silent hung service remains
bounded. The UI shows the actual idle/transport/TA error instead of one generic
failure. Only /Applications/Xiaomi Fingerprint.app is published; updates retain
the same bundle identifier and remove only verified timestamped legacy copies.
The in-app Lock Screen button invokes the system lock interface in its GUI session.
Screensaver fingerprint operation must still be qualified on the target OS.
