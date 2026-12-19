# Xiaomi Fingerprint system service

The sheng macOS runtime enables `payload.runtime.fingerprint = true`. With the
paired UniXNU runtime integration (PR #347), normal packaging compiles and signs:

- `ShengFingerprint.prefPane` (installed to `/Library/PreferencePanes/`, shown in System Settings sidebar as `侧边指纹`)
- `ShengFingerprint.bundle` (`SFAuthorizationPluginView` UI + root-verified privileged mechanisms for screensaver unlock and `system.privilege.admin`)
- `sheng-fp-manager` (root LaunchDaemon IPC broker + ticket issuer)
- `sheng-fp-cli` (protected root QSEE TA CLI)
- `sheng-fp-login-policy` (safe atomic `authorizationdb` manager for `system.login.screensaver` and `system.privilege.admin`)
- `Xiaomi Fingerprint.app` (transitional fallback UI mirroring the System Settings pane)

Terminal `sudo` PAM (`pam_sheng_fp.so`) has been removed; `bootstrap.sh` safely
strips any legacy `# BEGIN sheng fingerprint` block from `/etc/pam.d/sudo_local`
and cleans up stale helper modules while preserving unrelated PAM lines.

All six Mach-O CDHashes are merged into the owner trust cache automatically by
`UniXNU/scripts/build-boot-runtime.py`.

## Security model

- **No password handling**: neither the preference pane nor `ShengFingerprint.bundle`
  ever reads, caches, or types the user's macOS password.
- **Role-isolated IPC** (`/var/run/org.unixnu.sheng-fingerprint.sock`):
  - Local console owner (`uid >= 500`, verified against root-owned `/var/db/sheng-fp/owner_uid`)
    may invoke only `status`, `list`, `enroll`, `delete`, `rename`, `screensaver-enable`,
    `screensaver-disable`, `admin-enable`, `admin-disable`. Regular users cannot call
    `auth-identify` or mint authentication tickets.
  - `_securityagent` (UID 92) may invoke only `auth-identify` and `auth-cancel` and
    cannot enroll, delete, rename, or alter policies.
- **Single-use root tickets**: after QSEE TA `identify` succeeds, root `sheng-fp-manager`
  writes a root-only `0600` ticket in `/var/run/sheng-fp-tickets` (`0700`, 8 s monotonic TTL,
  bound to `mode` and `owner_uid`). The downstream `,privileged` mechanism in `authorizationhost`
  atomically reads and unlinks the ticket and re-checks `/dev/console` ownership and
  `IOConsoleLocked` before returning `kAuthorizationResultAllow`.
- **On-demand power gating**: clicking "使用密码" or dismissing the prompt sends `auth-cancel`,
  terminating `sheng-fp-cli` immediately so `kern.unixnu_fp_power=1` cuts `ldob9 (3.3 V)`.
- **Emergency escape hatches**:
  - Creating `/var/db/sheng-fp/lockscreen_disabled` immediately bypasses screensaver fingerprint.
  - Creating `/var/db/sheng-fp/admin_disabled` immediately bypasses admin dialog fingerprint.
  - `system.login.console` (initial boot login / keychain unseal) is never modified.

## Development and host checks

```sh
python3 UniXNU-sheng/scripts/check-fingerprint-app-host.py
python3 UniXNU-sheng/scripts/check-fingerprint-db-host.py
python3 UniXNU-sheng/scripts/check-fingerprint-host.py
python3 UniXNU-sheng/scripts/build-fingerprint-app.py /tmp/sheng-fingerprint-system
python3 UniXNU/scripts/check-fingerprint-runtime-host.py --device UniXNU-sheng
```
