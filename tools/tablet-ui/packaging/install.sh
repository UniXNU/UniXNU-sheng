#!/bin/sh
# Userspace companion installer for ShengTabletUI (Route B1 ready; works standalone too).
# Writes ONLY:
#   /Applications/ShengTabletUI.app
#   /Library/LaunchAgents/org.unixnu.sheng-tablet-ui.plist
#   /Library/Preferences/com.apple.keyboardtype.plist (entry for virtual keyboard 1-1575-0 -> ANSI 40)
#   /usr/local/bin/{sheng-rotate,sheng-hid-probe}
#   /Library/ShengTabletUI/uninstall.sh
# Never touches kernel, boot partitions, fastboot, or authdb.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ "$(id -u)" != "0" ]; then
    echo "请用 sudo 运行: sudo $HERE/install.sh" >&2
    exit 1
fi

APP_NAME="ShengTabletUI.app"
LABEL="org.unixnu.sheng-tablet-ui"
PLIST_DST="/Library/LaunchAgents/${LABEL}.plist"

echo "==> [1/5] Installing ${APP_NAME} to /Applications"
if [ -d "/Applications/$APP_NAME" ]; then
    /usr/bin/pkill -x ShengTabletUI 2>/dev/null || true
    sleep 1
    /bin/rm -rf "/Applications/$APP_NAME"
fi
/usr/bin/ditto "$HERE/$APP_NAME" "/Applications/$APP_NAME"
/bin/rm -f /usr/local/bin/sheng-hid-probe-ent

echo "==> [2/5] Installing probe/rotation tools to /usr/local/bin"
/bin/mkdir -p /usr/local/bin
/bin/cp "$HERE/bin/sheng-rotate" "$HERE/bin/sheng-hid-probe" /usr/local/bin/
/bin/chmod 755 /usr/local/bin/sheng-rotate /usr/local/bin/sheng-hid-probe

echo "==> [3/5] Configuring keyboardtype and default vkbd backend"
KBPLIST=/Library/Preferences/com.apple.keyboardtype.plist
/usr/libexec/PlistBuddy -c 'Add :keyboardtype dict' "$KBPLIST" 2>/dev/null || true
/usr/libexec/PlistBuddy -c 'Delete :keyboardtype:1-1575-0' "$KBPLIST" 2>/dev/null || true
/usr/libexec/PlistBuddy -c 'Add :keyboardtype:1-1575-0 integer 40' "$KBPLIST" 2>/dev/null || \
    /usr/libexec/PlistBuddy -c 'Set :keyboardtype:1-1575-0 40' "$KBPLIST"
/usr/bin/pkill -x KeyboardSetupAssistant 2>/dev/null || true
/usr/bin/defaults delete "$LABEL" ShengKeyboardBackend 2>/dev/null || true

echo "==> [4/5] Installing LaunchAgent ($PLIST_DST)"
/usr/bin/install -m 644 -o root -g wheel "$HERE/$LABEL.plist" "$PLIST_DST"

/bin/mkdir -p /Library/ShengTabletUI
/bin/cp "$HERE/uninstall.sh" /Library/ShengTabletUI/uninstall.sh
/bin/chmod 755 /Library/ShengTabletUI/uninstall.sh

echo "==> [5/5] Starting LaunchAgent in console GUI and LoginWindow sessions"
CONSOLE_USER=$(/usr/bin/stat -f %Su /dev/console 2>/dev/null || echo unixnu)
if [ "$CONSOLE_USER" != "root" ] && [ -n "$CONSOLE_USER" ]; then
    CONSOLE_UID=$(/usr/bin/id -u "$CONSOLE_USER")
    /usr/bin/sudo -u "$CONSOLE_USER" /usr/bin/defaults delete "$LABEL" ShengKeyboardBackend 2>/dev/null || true
    /usr/bin/sudo -u "$CONSOLE_USER" /usr/bin/defaults write "$LABEL" ShengKeyboardBackend -string vkbd 2>/dev/null || true
    /usr/bin/sudo -u "$CONSOLE_USER" /usr/bin/defaults write "$LABEL" ShengRotationAPI -string sls 2>/dev/null || true
fi
/usr/bin/pkill -x ShengTabletUI 2>/dev/null || true
# bootout marks the label disabled in disabled.<uid>.plist, so always run enable AFTER bootout/bootstrap
# for every user domain and gui/0; otherwise future cold boots and loginwindow sessions skip auto-load.
for u in $(/usr/bin/dscl . -list /Users UniqueID 2>/dev/null | /usr/bin/awk '$1 >= 500 {print $1}'; echo 0); do
    uh=$(/usr/bin/dscl . -read /Users/GUID 2>/dev/null >/dev/null; for h in /Users/*; do [ "$(/usr/bin/stat -f %u "$h" 2>/dev/null)" = "$u" ] && echo "$h"; done | head -n 1)
    [ -n "$uh" ] && /bin/rm -f "$uh/Library/LaunchAgents/$LABEL.plist" 2>/dev/null || true
    /bin/launchctl bootout "gui/$u/$LABEL" 2>/dev/null || true
    /bin/launchctl enable "gui/$u/$LABEL" 2>/dev/null || true
    /bin/launchctl bootstrap "gui/$u" "$PLIST_DST" 2>/dev/null || true
    /bin/launchctl enable "gui/$u/$LABEL" 2>/dev/null || true
done
/bin/rm -f /tmp/sheng-tablet-ui.log /tmp/sheng-tablet-ui.err
for u in $(/usr/bin/dscl . -list /Users UniqueID 2>/dev/null | /usr/bin/awk '$1 >= 500 {print $1}'; echo 0); do
    /bin/launchctl enable "gui/$u/$LABEL" 2>/dev/null || true
done

cat <<EOF

安装完成（纯用户态部分，未修改任何分区）。

- 点菜单栏图标，查看「按键注入: …」一项：显示「内核 HID (ShengVkbd)」即内核虚拟键盘已接通；
  若仍显示 CGEvent，请把它下面那行灰色小字（内核键盘连接失败原因）发给我。
- 在备忘录点软键盘打字测试；接上键盘保护套时软键盘可按菜单开关自动收起。
- 锁屏输密码：原生锁屏（壁纸界面）不装插件无法覆盖第三方键盘。
  请点菜单「切到登录窗口输密码（自动弹出软键盘）」，进入 Apple 标准登录界面后软键盘会自动弹出。
  （Option+Cmd+K 快捷键只在桌面会话有效。）
- 手动旋转：菜单里直接点 0° / 90° / 180° / 270°；恢复命令：sheng-rotate --reset

卸载：sudo /Library/ShengTabletUI/uninstall.sh
EOF
