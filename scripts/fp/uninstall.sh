#!/bin/sh
set -eu
[ "$(id -u)" = 0 ] || { echo 'Run with sudo'; exit 1; }
/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-login-policy --disable
launchctl bootout system/org.unixnu.sheng-fingerprint 2>/dev/null || :
rm -f /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
[ ! -L /etc/pam.d/sudo_local ] || exit 1
if [ -f /etc/pam.d/sudo_local ]; then
 tmp=$(mktemp /etc/pam.d/.sheng-fp.XXXXXX)
 sed '/^# BEGIN sheng fingerprint$/,/^# END sheng fingerprint$/d' /etc/pam.d/sudo_local > "$tmp"
 chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" /etc/pam.d/sudo_local
fi
[ ! -L /var/db/sheng-fp ] || exit 1
if [ -d /var/db/sheng-fp ]; then printf 'disabled\n' > /var/db/sheng-fp/sudo_disabled; fi
rm -rf '/Applications/Xiaomi Fingerprint.app'
echo 'PAM integration removed and fingerprint sudo disabled. Encrypted DB and helper binaries retained for recovery.'
