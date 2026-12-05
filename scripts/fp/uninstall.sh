#!/bin/sh
set -eu
[ "$(id -u)" = 0 ] || { echo 'Run with sudo'; exit 1; }
[ ! -L /var/db/sheng-fp ] || exit 1
install -d -o root -g wheel -m 700 /var/db/sheng-fp
[ ! -L /var/db/sheng-fp/service_disabled ] || exit 1
printf 'disabled\n' > /var/db/sheng-fp/service_disabled
chmod 600 /var/db/sheng-fp/service_disabled
/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-login-policy --disable
launchctl bootout system/org.unixnu.sheng-fingerprint 2>/dev/null || :
rm -f /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
rm -f /Library/LaunchAgents/org.unixnu.sheng-fingerprint.lock-agent.plist
owner_uid=$(cat /var/db/sheng-fp/owner_uid 2>/dev/null || :)
case "$owner_uid" in
 ''|*[!0-9]*) :;;
 *) launchctl bootout "gui/$owner_uid/org.unixnu.sheng-fingerprint.lock-agent" 2>/dev/null || :;;
esac
for pam_file in /etc/pam.d/sudo_local /etc/pam.d/screensaver /etc/pam.d/authorization; do
 [ ! -L "$pam_file" ] || exit 1
 if [ -f "$pam_file" ]; then
  tmp=$(mktemp /etc/pam.d/.sheng-fp.XXXXXX)
  sed '/^# BEGIN sheng fingerprint$/,/^# END sheng fingerprint$/d' "$pam_file" > "$tmp"
  chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" "$pam_file"
 fi
done
[ ! -L /var/db/sheng-fp ] || exit 1
if [ -d /var/db/sheng-fp ]; then
 printf 'disabled\n' > /var/db/sheng-fp/sudo_disabled
 printf 'disabled\n' > /var/db/sheng-fp/lockscreen_disabled
 printf 'disabled\n' > /var/db/sheng-fp/login_disabled
fi
printf 'disabled\n' > /var/db/sheng-fp/smartcard_disabled
chmod 600 /var/db/sheng-fp/smartcard_disabled
# Pairing is retained with the encrypted hardware identity for recovery. An
# absent card cannot authenticate. Never remove other smart-card associations.
plugin=/Library/Security/SecurityAgentPlugins/ShengFingerprint.bundle
if [ -d "$plugin" ] && [ ! -L "$plugin" ]; then
 id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$plugin/Contents/Info.plist" 2>/dev/null || :)
 [ "$id" != org.unixnu.sheng.fingerprint.authorization ] || rm -rf "$plugin"
fi
rm -f /var/db/sheng-fp/auth_token /var/run/sheng-fp-auth-ui.json
rm -f /var/run/org.unixnu.sheng-fingerprint.sock /var/run/sheng-fp-auth-policy.json /var/run/sheng-fp-reader.json
rm -rf '/Applications/Xiaomi Fingerprint.app'
echo 'Native login retained; fingerprint service and sudo integration disabled. Encrypted DB retained for recovery.'
