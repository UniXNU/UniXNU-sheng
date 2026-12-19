#!/bin/sh
set -eu
[ "$(id -u)" = 0 ] || { echo 'Run with sudo'; exit 1; }
helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
if [ -x "$helper/sheng-fp-login-policy" ]; then
 "$helper/sheng-fp-login-policy" --disable-screensaver || :
 "$helper/sheng-fp-login-policy" --disable-admin || :
fi
launchctl bootout system/org.unixnu.sheng-fingerprint 2>/dev/null || :
rm -f /Library/LaunchDaemons/org.unixnu.sheng-fingerprint.plist
[ ! -L /etc/pam.d/sudo_local ] || exit 1
if [ -f /etc/pam.d/sudo_local ]; then
 tmp=$(mktemp /etc/pam.d/.sheng-fp.XXXXXX)
 sed '/^# BEGIN sheng fingerprint$/,/^# END sheng fingerprint$/d' /etc/pam.d/sudo_local > "$tmp"
 chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" /etc/pam.d/sudo_local
fi
rm -rf '/Library/PreferencePanes/ShengFingerprint.prefPane'
rm -rf '/Library/Security/SecurityAgentPlugins/ShengFingerprint.bundle'
rm -rf '/Applications/Xiaomi Fingerprint.app'
rm -rf /var/run/sheng-fp-tickets
echo 'Fingerprint system integration removed and authorization policies restored. Encrypted DB and helper binaries retained for recovery.'
