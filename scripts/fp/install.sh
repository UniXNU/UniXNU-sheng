#!/bin/sh
# Install on the tablet, not the build Mac. No enrollment/reset/firmware commands.
set -eu
[ "$(id -u)" = 0 ] || { echo 'Run with sudo on the tablet'; exit 1; }
owner=${1:-${SUDO_USER:-}}
[ -n "$owner" ] && [ "$owner" != root ] || { echo 'Specify the fingerprint owner account'; exit 1; }
uid=$(id -u "$owner")
[ "$uid" -ge 500 ] || { echo 'Select a regular local account'; exit 1; }
[ "$(uname -m)" = arm64 ] || { echo 'arm64 macOS required'; exit 1; }
grep -q 'sudo_local' /etc/pam.d/sudo || { echo 'sudo does not include sudo_local; no policy changed'; exit 1; }
base=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$base"
shasum -a 256 -c SHA256SUMS
codesign --verify --strict 'Xiaomi Fingerprint.app'
codesign --verify --strict sheng-fp-manager
codesign --verify --strict sheng-fp-cli
codesign --verify --strict pam_sheng_fp.so
[ ! -L /var/db/sheng-fp ] || { echo 'Unsafe DB directory'; exit 1; }
new_owner=1
if [ -e /var/db/sheng-fp/owner_uid ]; then
  new_owner=0
  [ ! -L /var/db/sheng-fp/owner_uid ] || exit 1
  [ "$(cat /var/db/sheng-fp/owner_uid)" = "$uid" ] || { echo 'Database already assigned to another account'; exit 1; }
fi
for file in /var/db/sheng-fp /var/db/sheng-fp/owner_uid /var/db/sheng-fp/sudo_disabled /var/db/sheng-fp/lockscreen_disabled /var/db/sheng-fp/login_disabled /var/db/sheng-fp/db.bin /var/db/sheng-fp/names.json /etc/pam.d/sudo_local /etc/pam.d/screensaver /etc/pam.d/authorization /Library/PrivilegedHelperTools /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint; do
 if [ -e "$file" ] || [ -L "$file" ]; then
  [ ! -L "$file" ] && [ "$(stat -f '%u' "$file")" = 0 ] || { echo "Unsafe path: $file"; exit 1; }
  mode=$(stat -f '%Lp' "$file")
  [ $((0$mode & 022)) -eq 0 ] || { echo "Writable policy path: $file"; exit 1; }
 fi
done
stamp=$(date +%Y%m%d-%H%M%S)
if [ -d /var/db/sheng-fp ]; then cp -Rp /var/db/sheng-fp "/var/db/sheng-fp-backup-$stamp"; fi
install -d -o root -g wheel -m 700 /var/db/sheng-fp
rm -f /var/db/sheng-fp/service_disabled
printf '%s\n' "$uid" > /var/db/sheng-fp/owner_uid
chown root:wheel /var/db/sheng-fp/owner_uid
chmod 600 /var/db/sheng-fp/owner_uid
if [ "$new_owner" = 1 ]; then
 printf 'disabled\n' > /var/db/sheng-fp/sudo_disabled
 chmod 600 /var/db/sheng-fp/sudo_disabled
fi
if [ "$new_owner" = 1 ]; then
 printf 'disabled\n' > /var/db/sheng-fp/login_disabled
 chmod 600 /var/db/sheng-fp/login_disabled
fi
helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
[ ! -L "$helper" ] || exit 1
install -d -o root -g wheel -m 755 "$helper"
runtime="$helper/runtime"
[ ! -L "$runtime" ] || exit 1
install -d -o root -g wheel -m 755 "$runtime"
for name in sheng-fp-cli sheng-fp-token sheng-fp-manager pam_sheng_fp.so sheng-fp-lock-agent sheng-fp-login-policy bootstrap.sh uninstall.sh; do
 install -o root -g wheel -m 755 "$base/$name" "$runtime/$name"
done
install -o root -g wheel -m 755 "$base/uninstall.sh" "$helper/uninstall.sh"
install -o root -g wheel -m 644 "$base/org.unixnu.sheng-fingerprint.lock-agent.plist" "$runtime/org.unixnu.sheng-fingerprint.lock-agent.plist"
ditto "$base/Xiaomi Fingerprint.app" "$runtime/Xiaomi Fingerprint.app"
chown -R root:wheel "$runtime";chmod -R go-w "$runtime"
job=$(mktemp /tmp/sheng-fp-job.XXXXXX)
trap 'rm -f "$job"' EXIT HUP INT TERM
cp org.unixnu.sheng-fingerprint.plist "$job"
/usr/libexec/PlistBuddy -c "Set :ProgramArguments:1 $runtime/bootstrap.sh" "$job"
/usr/libexec/PlistBuddy -c "Add :ProgramArguments:2 string $runtime" "$job"
install -o root -g wheel -m 644 "$job" /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
launchctl bootout system/org.unixnu.sheng-fingerprint 2>/dev/null || :
launchctl bootstrap system /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
echo "Installed native authentication migration for $owner. Existing fingerprints retained."
