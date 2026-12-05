#!/bin/sh
# System boot provisioning. Source is the root-owned runtime addon, no user installer.
set -eu
[ "$(id -u)" = 0 ] || exit 1
base=${1:-/private/var/ngpu/fingerprint}
helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
for path in /Library/PrivilegedHelperTools "$helper" /var/db/sheng-fp /etc/pam.d/sudo_local /etc/pam.d/screensaver /etc/pam.d/authorization; do
 if [ -e "$path" ] || [ -L "$path" ]; then
  [ ! -L "$path" ] && [ "$(stat -f '%u' "$path")" = 0 ] || exit 1
  mode=$(stat -f '%Lp' "$path"); [ $((0$mode & 022)) -eq 0 ] || exit 1
 fi
done
install -d -o root -g wheel -m 755 "$helper"
[ -d /Applications ] || mkdir /Applications
install -d -o root -g wheel -m 700 /var/db/sheng-fp
# The runtime addon remains in the boot image after uninstall. Honor an
# explicit owner/admin removal across boots; only install.sh re-enables it.
if [ -e /var/db/sheng-fp/service_disabled ]; then
 [ ! -L /var/db/sheng-fp/service_disabled ] && [ "$(stat -f '%u' /var/db/sheng-fp/service_disabled)" = 0 ] || exit 1
 exit 0
fi
for name in sheng-fp-cli sheng-fp-token sheng-fp-manager pam_sheng_fp.so sheng-fp-login-policy; do
 codesign --verify --strict "$base/$name"
 install -o root -g wheel -m 755 "$base/$name" "$helper/$name"
done
if [ -f "$base/sheng-fp-lock-agent" ] && [ -f "$base/org.unixnu.sheng-fingerprint.lock-agent.plist" ]; then
 codesign --verify --strict "$base/sheng-fp-lock-agent"
 install -o root -g wheel -m 755 "$base/sheng-fp-lock-agent" "$helper/sheng-fp-lock-agent"
 install -d -o root -g wheel -m 755 /Library/LaunchAgents
 install -o root -g wheel -m 644 "$base/org.unixnu.sheng-fingerprint.lock-agent.plist" /Library/LaunchAgents/org.unixnu.sheng-fingerprint.lock-agent.plist
fi
codesign --verify --strict "$base/Xiaomi Fingerprint.app"
if [ -L '/Applications/Xiaomi Fingerprint.app' ]; then rm '/Applications/Xiaomi Fingerprint.app'; fi
app_dst='/Applications/Xiaomi Fingerprint.app'
app_src="$base/Xiaomi Fingerprint.app"
app_updated=0
if [ ! -d "$app_dst" ] || \
   ! cmp -s "$app_src/Contents/MacOS/XiaomiFingerprint" "$app_dst/Contents/MacOS/XiaomiFingerprint" || \
   ! cmp -s "$app_src/Contents/PlugIns/ShengFingerprintToken.appex/Contents/MacOS/ShengFingerprintToken" "$app_dst/Contents/PlugIns/ShengFingerprintToken.appex/Contents/MacOS/ShengFingerprintToken" || \
   ! cmp -s "$app_src/Contents/PlugIns/ShengFingerprintToken.appex/Contents/Info.plist" "$app_dst/Contents/PlugIns/ShengFingerprintToken.appex/Contents/Info.plist"; then
 app_updated=1
 ditto "$app_src" "$app_dst"
 chown -R root:wheel "$app_dst"
 chmod -R go-w "$app_dst"
fi
for previous in /Applications/Xiaomi\ Fingerprint.previous-*.app; do
 [ -d "$previous" ] && [ ! -L "$previous" ] || continue
 bundle=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$previous/Contents/Info.plist" 2>/dev/null || :)
 [ "$bundle" = org.unixnu.sheng.fingerprint ] || continue
 [ "$(stat -f '%u' "$previous")" = 0 ] || continue
 rm -rf "$previous"
done
if [ ! -e /var/db/sheng-fp/owner_uid ]; then
 uid=$(stat -f '%u' /dev/console)
 [ "$uid" -ge 500 ] && [ "$uid" -lt 65534 ] || exit 75
 user=$(id -nu "$uid")
 id -Gn "$user" | tr ' ' '\n' | grep -qx admin || exit 75
 printf '%s\n' "$uid" > /var/db/sheng-fp/owner_uid
 chmod 600 /var/db/sheng-fp/owner_uid
 printf 'disabled\n' > /var/db/sheng-fp/sudo_disabled
 chmod 600 /var/db/sheng-fp/sudo_disabled
 printf 'disabled\n' > /var/db/sheng-fp/login_disabled
 chmod 600 /var/db/sheng-fp/login_disabled
fi
grep -q sudo_local /etc/pam.d/sudo || exit 1
inject_pam() {
 pam_file=$1
 if ! grep -q '^# BEGIN sheng fingerprint$' "$pam_file" 2>/dev/null; then
  tmp=$(mktemp /etc/pam.d/.sheng-fp.XXXXXX)
  trap 'rm -f "$tmp"' EXIT HUP INT TERM
  {
   echo '# BEGIN sheng fingerprint'
   echo 'auth sufficient /Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/pam_sheng_fp.so'
   echo '# END sheng fingerprint'
   if [ -f "$pam_file" ]; then cat "$pam_file"; fi
  } > "$tmp"
  chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" "$pam_file"
  trap - EXIT HUP INT TERM
 fi
}
inject_pam /etc/pam.d/sudo_local
# Retire the custom Authorization Plug-in before activating token services.
"$helper/sheng-fp-login-policy" --restore-native
for pam_file in /etc/pam.d/screensaver /etc/pam.d/authorization; do
 [ -f "$pam_file" ] || continue
 tmp=$(mktemp /etc/pam.d/.sheng-native.XXXXXX)
 sed '/^# BEGIN sheng fingerprint$/,/^# END sheng fingerprint$/d' "$pam_file" > "$tmp"
 chown root:wheel "$tmp"; chmod 644 "$tmp"; mv "$tmp" "$pam_file"
done
plugin=/Library/Security/SecurityAgentPlugins/ShengFingerprint.bundle
if [ -d "$plugin" ] && [ ! -L "$plugin" ]; then
 bundle=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$plugin/Contents/Info.plist" 2>/dev/null || :)
 [ "$bundle" != org.unixnu.sheng.fingerprint.authorization ] || rm -rf "$plugin"
fi
rm -f /var/db/sheng-fp/auth_token /var/run/sheng-fp-auth-ui.json
# Old independent GUI flags cannot represent native smart-card policy. Initial
# activation is explicit after hardware identity provisioning and system pairing.
if [ ! -e /var/db/sheng-fp/smartcard-migrated ]; then
 printf 'disabled\n' > /var/db/sheng-fp/smartcard_disabled
 printf 'native-smartcard-v1\n' > /var/db/sheng-fp/smartcard-migrated
 chmod 600 /var/db/sheng-fp/smartcard_disabled /var/db/sheng-fp/smartcard-migrated
fi
# Register trusted code only when installation changed or registration is absent.
# A running extension must not lose its PlugInKit UUID during token acquisition.
if [ "$app_updated" = 1 ] || ! /usr/bin/pluginkit -m -i org.unixnu.sheng.fingerprint.token 2>/dev/null | grep -q 'org.unixnu.sheng.fingerprint.token'; then
 /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f -trusted "$app_dst"
 /usr/bin/pluginkit -a "$app_dst/Contents/PlugIns/ShengFingerprintToken.appex" || true
 /usr/bin/sudo -n -H -u _securityagent "$app_dst/Contents/MacOS/XiaomiFingerprint" --register-only || logger -t ShengFingerprint 'SecurityAgent host registration deferred'
fi
exec "$helper/sheng-fp-manager" --daemon
