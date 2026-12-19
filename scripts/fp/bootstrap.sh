#!/bin/sh
# System boot provisioning. Source is the root-owned runtime addon, no user installer.
set -eu
[ "$(id -u)" = 0 ] || exit 1
base=${1:-/private/var/ngpu/fingerprint}
helper=/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint
prefdir=/Library/PreferencePanes
for path in /Library/PrivilegedHelperTools "$helper" /var/db/sheng-fp "$prefdir"; do
 if [ -e "$path" ] || [ -L "$path" ]; then
  [ ! -L "$path" ] && [ "$(stat -f '%u' "$path")" = 0 ] || exit 1
  mode=$(stat -f '%Lp' "$path"); [ $((0$mode & 022)) -eq 0 ] || exit 1
 fi
done
install -d -o root -g wheel -m 755 "$helper"
install -d -o root -g wheel -m 755 "$prefdir"
[ -d /Applications ] || mkdir /Applications
install -d -o root -g wheel -m 700 /var/db/sheng-fp
install -d -o root -g wheel -m 700 /var/run/sheng-fp-tickets

for name in sheng-fp-cli sheng-fp-manager sheng-fp-login-policy; do
 codesign --verify --strict "$base/$name"
 install -o root -g wheel -m 755 "$base/$name" "$helper/$name"
done
# Remove deprecated terminal sudo PAM module if left from older builds.
if [ -f "$helper/pam_sheng_fp.so" ] && [ ! -L "$helper/pam_sheng_fp.so" ]; then
 rm -f "$helper/pam_sheng_fp.so"
fi

# Safely strip any legacy sheng fingerprint block from /etc/pam.d/sudo_local.
sheng_fp_cleanup_sudo_local() {
 pam_file=$1
 pam_expected_uid=${2:-0}
 [ -f "$pam_file" ] && [ ! -L "$pam_file" ] || return 0
 [ "$(stat -f '%u' "$pam_file" 2>/dev/null || :)" = "$pam_expected_uid" ] || return 0
 pam_mode=$(stat -f '%Lp' "$pam_file" 2>/dev/null || printf '777')
 [ $((0$pam_mode & 022)) -eq 0 ] || return 0
 grep -q '^# BEGIN sheng fingerprint$' "$pam_file" || return 0
 pam_dir=$(dirname "$pam_file")
 tmp=$(mktemp "$pam_dir/.sheng-fp-cleanup.XXXXXX")
 trap 'rm -f "$tmp"' EXIT HUP INT TERM
 sed '/^# BEGIN sheng fingerprint$/,/^# END sheng fingerprint$/d' "$pam_file" > "$tmp"
 if [ "$(id -u)" = 0 ]; then chown root:wheel "$tmp"; fi
 chmod 644 "$tmp"
 mv "$tmp" "$pam_file"
 trap - EXIT HUP INT TERM
}
sheng_fp_cleanup_sudo_local /etc/pam.d/sudo_local 0

# Install System Settings PreferencePane (侧边指纹).
[ ! -L "$prefdir/ShengFingerprint.prefPane" ] || exit 1
codesign --verify --strict "$base/ShengFingerprint.prefPane"
rm -rf "$prefdir/ShengFingerprint.prefPane"
ditto "$base/ShengFingerprint.prefPane" "$prefdir/ShengFingerprint.prefPane"
chown -R root:wheel "$prefdir/ShengFingerprint.prefPane"
chmod -R go-w "$prefdir/ShengFingerprint.prefPane"

# Install transitional fallback App (without sudo PAM controls).
codesign --verify --strict "$base/Xiaomi Fingerprint.app"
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
fi

plugin=/Library/Security/SecurityAgentPlugins
install -d -o root -g wheel -m 755 "$plugin"
[ ! -L "$plugin/ShengFingerprint.bundle" ] || exit 1
codesign --verify --strict "$base/ShengFingerprint.bundle"
rm -rf "$plugin/ShengFingerprint.bundle"
ditto "$base/ShengFingerprint.bundle" "$plugin/ShengFingerprint.bundle"
chown -R root:wheel "$plugin/ShengFingerprint.bundle"
chmod -R go-w "$plugin/ShengFingerprint.bundle"

# Evaluate opt-in markers safely: default to stock rules unless explicitly enabled and not escaped.
sheng_fp_policy_action() {
 fp_dir=$1
 fp_expected_uid=${2:-0}
 fp_en_name=$3
 fp_dis_name=$4
 fp_marker="$fp_dir/$fp_en_name"
 fp_disabled="$fp_dir/$fp_dis_name"
 if [ -f "$fp_marker" ] && [ ! -L "$fp_marker" ] && [ "$(stat -f '%u' "$fp_marker" 2>/dev/null || :)" = "$fp_expected_uid" ]; then
  fp_marker_mode=$(stat -f '%Lp' "$fp_marker" 2>/dev/null || printf '777')
  if [ $((0$fp_marker_mode & 022)) -eq 0 ] && [ ! -e "$fp_disabled" ] && [ ! -L "$fp_disabled" ]; then
   printf '%s\n' --enable
   return 0
  fi
 fi
 printf '%s\n' --disable
}
sheng_fp_screensaver_action() {
 sheng_fp_policy_action "$1" "${2:-0}" screensaver_enabled lockscreen_disabled
}
sheng_fp_admin_action() {
 sheng_fp_policy_action "$1" "${2:-0}" admin_enabled admin_disabled
}

fp_screensaver_action=$(sheng_fp_screensaver_action /var/db/sheng-fp 0)
if [ "$fp_screensaver_action" = --enable ]; then
 "$helper/sheng-fp-login-policy" --enable-screensaver || logger -t ShengFingerprint 'Screensaver policy retained; see login policy diagnostics'
else
 "$helper/sheng-fp-login-policy" --disable-screensaver || logger -t ShengFingerprint 'Screensaver policy restore skipped; see login policy diagnostics'
fi

fp_admin_action=$(sheng_fp_admin_action /var/db/sheng-fp 0)
if [ "$fp_admin_action" = --enable ]; then
 "$helper/sheng-fp-login-policy" --enable-admin || logger -t ShengFingerprint 'Admin policy retained; see login policy diagnostics'
else
 "$helper/sheng-fp-login-policy" --disable-admin || logger -t ShengFingerprint 'Admin policy restore skipped; see login policy diagnostics'
fi

exec "$helper/sheng-fp-manager" --daemon
