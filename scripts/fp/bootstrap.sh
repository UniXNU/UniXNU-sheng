#!/bin/sh
# System boot provisioning. Source is the root-owned runtime addon, no user installer.
set -eu
[ "$(id -u)" = 0 ] || exit 1
base=${1:-/private/var/ngpu/fingerprint}
helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
for path in /Library/PrivilegedHelperTools "$helper" /var/db/sheng-fp /etc/pam.d/sudo_local; do
 if [ -e "$path" ] || [ -L "$path" ]; then
  [ ! -L "$path" ] && [ "$(stat -f '%u' "$path")" = 0 ] || exit 1
  mode=$(stat -f '%Lp' "$path"); [ $((0$mode & 022)) -eq 0 ] || exit 1
 fi
done
install -d -o root -g wheel -m 755 "$helper"
[ -d /Applications ] || mkdir /Applications
install -d -o root -g wheel -m 700 /var/db/sheng-fp
for name in sheng-fp-cli sheng-fp-manager pam_sheng_fp.so sheng-fp-login-policy; do
 codesign --verify --strict "$base/$name"
 install -o root -g wheel -m 755 "$base/$name" "$helper/$name"
done
codesign --verify --strict "$base/Xiaomi Fingerprint.app"
# Root-owned application files; never use an app-writable helper executable.
if [ -L '/Applications/Xiaomi Fingerprint.app' ]; then rm '/Applications/Xiaomi Fingerprint.app'; fi
ditto "$base/Xiaomi Fingerprint.app" '/Applications/Xiaomi Fingerprint.app'
chown -R root:wheel '/Applications/Xiaomi Fingerprint.app'
chmod -R go-w '/Applications/Xiaomi Fingerprint.app'
# Remove only this package's former timestamped copies, after checking identity.
for previous in /Applications/Xiaomi\ Fingerprint.previous-*.app; do
 [ -d "$previous" ] && [ ! -L "$previous" ] || continue
 bundle=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$previous/Contents/Info.plist" 2>/dev/null || :)
 [ "$bundle" = org.unixnu.sheng.fingerprint ] || continue
 [ "$(stat -f '%u' "$previous")" = 0 ] || continue
 rm -rf "$previous"
done
# Bind group 1 once to the first local admin console account. Retain existing ownership.
if [ ! -e /var/db/sheng-fp/owner_uid ]; then
 uid=$(stat -f '%u' /dev/console)
 [ "$uid" -ge 500 ] && [ "$uid" -lt 65534 ] || exit 75
 user=$(id -nu "$uid")
 id -Gn "$user" | tr ' ' '\n' | grep -qx admin || exit 75
 printf '%s\n' "$uid" > /var/db/sheng-fp/owner_uid
 chmod 600 /var/db/sheng-fp/owner_uid
 printf 'disabled\n' > /var/db/sheng-fp/sudo_disabled
 chmod 600 /var/db/sheng-fp/sudo_disabled
fi
# The existing password stack remains the fallback; fingerprint starts disabled.
grep -q sudo_local /etc/pam.d/sudo || exit 1
if ! grep -q '^# BEGIN sheng fingerprint$' /etc/pam.d/sudo_local 2>/dev/null; then
 tmp=$(mktemp /etc/pam.d/.sheng-fp.XXXXXX)
 trap 'rm -f "$tmp"' EXIT HUP INT TERM
 {
 echo '# BEGIN sheng fingerprint'
 echo 'auth sufficient /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/pam_sheng_fp.so'
 echo '# END sheng fingerprint'
 if [ -f /etc/pam.d/sudo_local ]; then cat /etc/pam.d/sudo_local; fi
 } > "$tmp"
 chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" /etc/pam.d/sudo_local
 trap - EXIT HUP INT TERM
fi
plugin=/Library/Security/SecurityAgentPlugins
install -d -o root -g wheel -m 755 "$plugin"
[ ! -L "$plugin/ShengFingerprint.bundle" ] || exit 1
codesign --verify --strict "$base/ShengFingerprint.bundle"
ditto "$base/ShengFingerprint.bundle" "$plugin/ShengFingerprint.bundle"
chown -R root:wheel "$plugin/ShengFingerprint.bundle"; chmod -R go-w "$plugin/ShengFingerprint.bundle"
"$helper/sheng-fp-login-policy" --enable || logger -t ShengFingerprint 'Screensaver policy retained; see login policy diagnostics'
exec "$helper/sheng-fp-manager" --daemon
