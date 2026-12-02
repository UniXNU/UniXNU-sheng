# Xiaomi Fingerprint stage 2

This is the first native AppKit management/PAM integration package for sheng.
It does not implement lock-screen login or CryptoTokenKit.

## Build

From the device checkout on a Mac with Xcode:

```sh
python3 scripts/check-fingerprint-app-host.py
python3 scripts/check-fingerprint-db-host.py
python3 scripts/check-fingerprint-host.py
python3 scripts/build-fingerprint-app.py /tmp/sheng-fingerprint-stage2
```

The build produces the App, native privileged manager, CLI, PAM module, signed
artifacts, SHA256SUMS and install/uninstall scripts. It does not deploy anything.
No Python runtime is needed on the tablet.

## Install on the tablet

Copy the complete output directory to the tablet, then run there:

```sh
sudo sh /tmp/sheng-fingerprint-stage2/install.sh dinnerabc
open '/Applications/Xiaomi Fingerprint.app'
```

Use the actual local account name instead of dinnerabc if different. The
installer binds the existing group-1 database to that account's numeric UID,
backs up its files, preserves existing sudo_local rules and installs a marked
optional PAM block. Fingerprint sudo starts disabled. Refresh in the App and
explicitly enable its switch to use it. Do not run installation on the build Mac.

The App provides a list (up to five templates in the inspected TA), streamed
enrollment progress, local display-name editing, deletion, and a sudo switch.
Managing fingerprints requires administrator authorization. Labels are metadata;
TA fingerprint IDs and the encrypted database remain authoritative. Names live in
/var/db/sheng-fp/names.json. The existing encrypted db.bin is retained.

App/PAM/CLI coordinate through a root-owned operation lock. A busy or unavailable
sensor falls back to the existing password path in PAM. Only the bound account
can use this fingerprint database for sudo. The switch can disable authentication
without contacting the TA. The helper binaries live under
/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint, not the writable App.
After installation use that directory's sheng-fp-cli for manual operations;
older CLI versions do not honor the new operation lock.

A sudo timestamp cache can suppress authentication. To request a fresh prompt:

```sh
sudo -k
sudo whoami
```

Keep a working password/root session during first installation. To immediately
disable the fingerprint path using that session:

```sh
sudo touch /var/db/sheng-fp/sudo_disabled
```

To remove only this package's PAM integration, preserving encrypted data:

```sh
sudo sh /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/uninstall.sh
```

This package has host compilation/signature and policy/DB regression coverage.
App interaction and actual sudo authentication remain to be qualified on sheng.
Polling timeouts do not guarantee a hung synchronous kernel/TA call returns.
Do not infer system-login, secure-token or keychain unlocking support.
