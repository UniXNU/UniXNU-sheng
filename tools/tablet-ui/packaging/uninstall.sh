#!/bin/sh
# Uninstall ShengTabletUI (pure userspace). Never touches kernel, boot, or authdb.
set -u

if [ "$(id -u)" -ne 0 ]; then
    echo "请使用 sudo 运行：sudo ./uninstall.sh"
    exit 1
fi

/bin/echo "正在停止 ShengTabletUI ..."
/usr/bin/pkill -x ShengTabletUI 2>/dev/null || true
/usr/bin/pkill -9 -x ShengTabletUI 2>/dev/null || true

# Remove LaunchAgent from every logged-in / background GUI session that might hold it.
for uid in $(/usr/bin/id -u unixnu 2>/dev/null; /usr/bin/stat -f '%u' /dev/console 2>/dev/null; /usr/bin/dscl . -list /Users UniqueID 2>/dev/null | /usr/bin/awk '$1 >= 500 {print $1}'; echo 0); do
    /bin/launchctl bootout "gui/${uid}/org.unixnu.sheng-tablet-ui" 2>/dev/null || true
    /bin/launchctl enable "gui/${uid}/org.unixnu.sheng-tablet-ui" 2>/dev/null || true
done

/bin/rm -f /Library/LaunchAgents/org.unixnu.sheng-tablet-ui.plist
/bin/rm -rf /Applications/ShengTabletUI.app
/bin/rm -f /usr/local/bin/sheng-rotate /usr/local/bin/sheng-hid-probe /usr/local/bin/sheng-hid-probe-ent
/bin/rm -f /Library/Preferences/com.apple.keyboardtype.plist~

# Keep custom UserDefaults harmless, remove app support artifacts.
for home in /Users/*; do
    [ -d "$home/Library/Preferences" ] || continue
    /bin/rm -f "$home/Library/Preferences/org.unixnu.sheng-tablet-ui.plist" 2>/dev/null || true
done

/bin/rm -rf /Library/ShengTabletUI

/bin/echo "已卸载 ShengTabletUI（虚拟键盘 App、LaunchAgent 与辅助命令行工具均已移除）。"
/bin/echo "注：/Library/Preferences/com.apple.keyboardtype.plist 中针对虚拟键盘的键值保留无副作用。"
exit 0
