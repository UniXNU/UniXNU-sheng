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
if [ -e /var/db/sheng-fp/owner_uid ]; then
  [ ! -L /var/db/sheng-fp/owner_uid ] || exit 1
  [ "$(cat /var/db/sheng-fp/owner_uid)" = "$uid" ] || { echo 'Database already assigned to another account'; exit 1; }
fi
# Refuse unsafe existing policy/DB paths before any installation writes.
for file in /var/db/sheng-fp /var/db/sheng-fp/owner_uid /var/db/sheng-fp/sudo_disabled /var/db/sheng-fp/db.bin /var/db/sheng-fp/names.json /etc/pam.d/sudo_local /Library/PrivilegedHelperTools /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint; do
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
# Start disabled; the App's switch explicitly enables it after a successful DB read.
printf 'disabled\n' > /var/db/sheng-fp/sudo_disabled
chmod 600 /var/db/sheng-fp/sudo_disabled
helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
[ ! -L "$helper" ] || exit 1
install -d -o root -g wheel -m 755 "$helper"
install -o root -g wheel -m 755 sheng-fp-cli sheng-fp-manager pam_sheng_fp.so "$helper/"
install -o root -g wheel -m 755 uninstall.sh "$helper/uninstall.sh"
if [ -e '/Applications/Xiaomi Fingerprint.app' ]; then mv '/Applications/Xiaomi Fingerprint.app' "/Applications/Xiaomi Fingerprint.previous-$stamp.app"; fi
ditto 'Xiaomi Fingerprint.app' '/Applications/Xiaomi Fingerprint.app'
chown -R root:wheel '/Applications/Xiaomi Fingerprint.app'
chmod -R go-w '/Applications/Xiaomi Fingerprint.app'
[ ! -L /etc/pam.d/sudo_local ] || { echo 'Unsafe sudo_local symlink'; exit 1; }
if [ -e /etc/pam.d/sudo_local ]; then
 cp -p /etc/pam.d/sudo_local "/var/db/sheng-fp/sudo_local-backup-$stamp"
else
 touch /etc/pam.d/sudo_local
fi
if ! grep -q '^# BEGIN sheng fingerprint$' /etc/pam.d/sudo_local; then
 tmp=$(mktemp /etc/pam.d/.sheng-fp.XXXXXX)
 {
  echo '# BEGIN sheng fingerprint'
  echo 'auth sufficient /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/pam_sheng_fp.so'
  echo '# END sheng fingerprint'
  cat /etc/pam.d/sudo_local
 } > "$tmp"
 chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" /etc/pam.d/sudo_local
fi
echo "Installed for $owner (UID $uid). Existing fingerprints retained."
echo 'Open /Applications/Xiaomi Fingerprint.app, refresh and explicitly enable sudo fingerprint.'
