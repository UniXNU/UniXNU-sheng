#!/bin/sh
# Install on the tablet, not the build Mac. No enrollment/reset/firmware commands.
set -eu
[ "$(id -u)" = 0 ] || { echo 'Run with sudo on the tablet'; exit 1; }
owner=${1:-${SUDO_USER:-}}
[ -n "$owner" ] && [ "$owner" != root ] || { echo 'Specify the fingerprint owner account'; exit 1; }
uid=$(id -u "$owner")
[ "$uid" -ge 500 ] || { echo 'Select a regular local account'; exit 1; }
[ "$(uname -m)" = arm64 ] || { echo 'arm64 macOS required'; exit 1; }
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$base"
shasum -a 256 -c SHA256SUMS
codesign --verify --strict 'Xiaomi Fingerprint.app'
codesign --verify --strict 'ShengFingerprint.prefPane'
codesign --verify --strict 'ShengFingerprint.bundle'
codesign --verify --strict sheng-fp-manager
codesign --verify --strict sheng-fp-cli
codesign --verify --strict sheng-fp-login-policy
[ ! -L /var/db/sheng-fp ] || { echo 'Unsafe DB directory'; exit 1; }
if [ -e /var/db/sheng-fp/owner_uid ]; then
 [ ! -L /var/db/sheng-fp/owner_uid ] || exit 1
 [ "$(cat /var/db/sheng-fp/owner_uid)" = "$uid" ] || { echo 'Database already assigned to another account'; exit 1; }
fi
for file in /var/db/sheng-fp /var/db/sheng-fp/owner_uid /var/db/sheng-fp/db.bin /var/db/sheng-fp/names.json /Library/PreferencePanes /Library/PrivilegedHelperTools /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint; do
 if [ -e "$file" ] || [ -L "$file" ]; then
  [ ! -L "$file" ] && [ "$(stat -f '%u' "$file")" = 0 ] || { echo "Unsafe path: $file"; exit 1; }
  mode=$(stat -f '%Lp' "$file")
  [ $((0$mode & 022)) -eq 0 ] || { echo "Writable policy path: $file"; exit 1; }
 fi
done
stamp=$(date +%Y%m%d-%H%M%S)
if [ -d /var/db/sheng-fp ]; then cp -Rp /var/db/sheng-fp "/var/db/sheng-fp-backup-$stamp"; fi
install -d -o root -g wheel -m 700 /var/db/sheng-fp
printf '%s\n' "$uid" > /var/db/sheng-fp/owner_uid
chown root:wheel /var/db/sheng-fp/owner_uid
chmod 600 /var/db/sheng-fp/owner_uid

helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
[ ! -L "$helper" ] || exit 1
install -d -o root -g wheel -m 755 "$helper"
install -o root -g wheel -m 755 sheng-fp-cli sheng-fp-manager sheng-fp-login-policy bootstrap.sh uninstall.sh "$helper/"
rm -f "$helper/pam_sheng_fp.so"

runtime="$helper/runtime"
[ ! -L "$runtime" ] || exit 1
install -d -o root -g wheel -m 755 "$runtime"
for name in sheng-fp-cli sheng-fp-manager sheng-fp-login-policy bootstrap.sh; do
 install -o root -g wheel -m 755 "$base/$name" "$runtime/$name"
done
rm -rf "$runtime/Xiaomi Fingerprint.app" "$runtime/ShengFingerprint.bundle" "$runtime/ShengFingerprint.prefPane"
ditto "$base/Xiaomi Fingerprint.app" "$runtime/Xiaomi Fingerprint.app"
ditto "$base/ShengFingerprint.bundle" "$runtime/ShengFingerprint.bundle"
ditto "$base/ShengFingerprint.prefPane" "$runtime/ShengFingerprint.prefPane"
chown -R root:wheel "$runtime"
chmod -R go-w "$runtime"

job=$(mktemp /tmp/sheng-fp-job.XXXXXX)
cp org.unixnu.sheng-fingerprint.plist "$job"
/usr/libexec/PlistBuddy -c "Set :ProgramArguments:1 $helper/bootstrap.sh" "$job"
/usr/libexec/PlistBuddy -c "Add :ProgramArguments:2 string $runtime" "$job"
install -o root -g wheel -m 644 "$job" /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
rm "$job"
launchctl bootout system/org.unixnu.sheng-fingerprint 2>/dev/null || :
launchctl bootstrap system /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
echo "Installed for $owner (UID $uid). Existing fingerprints retained."
echo 'Open System Settings -> 侧边指纹 (or /Applications/Xiaomi Fingerprint.app) to enroll and toggle lockscreen/admin fingerprint.'
