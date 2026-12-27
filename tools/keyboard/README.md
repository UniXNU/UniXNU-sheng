# ShengKeyboard 触屏键盘

浮动触屏键盘,给 UniXNU macOS (sheng) 用。CGEvent 注入按键,需要辅助功能权限。

## 构建(CI)
GitHub App 没有 workflows 权限,workflow 文件需要手动加一次:
1. 在本分支 touch-keyboard 上,网页新建文件 `.github/workflows/keyboard.yml`
2. 内容复制本目录的 `keyboard.yml`
3. Actions 页选 keyboard → Run workflow(分支 touch-keyboard)
4. 下载 artifact `ShengKeyboard`,解压得 ShengKeyboard.app

## 安装
1. ShengKeyboard.app 移到 /Applications
2. 右键 → 打开(首次绕过 Gatekeeper;ad-hoc 签名)
3. 系统设置 → 隐私与安全性 → 辅助功能,勾选 ShengKeyboard
4. 菜单栏 ⌨ 图标显示/隐藏;🌐 键 = Ctrl+Space 切中英文输入法

## 已知限制
- 锁屏/登录界面用不了(用户态应用),输密码靠实体键盘或系统辅助键盘
- 单点触控(触控板/触屏数字化仪事件),不支持多指同时按
- ⌘/⌥ 键是单发按键,不能组合快捷键
