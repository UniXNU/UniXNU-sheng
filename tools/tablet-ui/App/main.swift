// SPDX-License-Identifier: BSD-2-Clause-Patent
// ShengTabletUI — sheng virtual keyboard + manual display rotation host app.
// Prefers the Route B1 kernel ShengVkbdDevice HID keyboard over Feature Report 7; never edits authdb.

import AppKit
import Carbon.HIToolbox
import Combine
import CoreGraphics

@MainActor
final class ShengAppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private var bridge: OPDTouchBridge!
    private var kbd: OPDKeyboardController!
    private var rotCtrl: ShengRotationController!
    private let autoRotMonitor = ShengAutoRotateMonitor()
    private var statusItem: NSStatusItem!
    private var statusMenu: NSMenu!
    private var hotKeyRef: EventHotKeyRef?
    private var cancellables = Set<AnyCancellable>()
    private var edgeCapsuleOverride: Bool?

    private var isLoginWindowSession: Bool {
        // OPPO rule: LoginWindow LaunchAgents run with euid == 0.
        return geteuid() < 500
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.accessory)

        // Sensible first-run defaults for sheng Route A.
        UserDefaults.standard.register(defaults: [
            "KbdShowEdgeCapsule": true,            // small on-screen capsule to summon keyboard with one tap
            "KbdSilenceOnExternalKeyboard": true,  // auto-hide when WN8030 cover keyboard is attached
            "KbdAutoPopupEnabled": false,          // AX auto-popup intentionally off for minimal footprint
            "KbdDoubleTapToShowEnabled": false,
            "TouchPrecisionLongPressRightClick": false,
            "ShengKeyboardBackend": "vkbd",      // Route B1 kernel HID keyboard default
            "ShengRotationAPI": "sls",
            "ShengRotationHUD": true,
            "ShengRotationKeepScale": true,
        ])

        bridge = OPDTouchBridge()
        bridge.start()
        kbd = OPDKeyboardController(bridge: bridge)
        rotCtrl = ShengRotationController()

        // Keep menu bar status label in sync with keyboard visibility & presentation mode.
        kbd.$isVisible
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in self?.updateStatusIcon() }
            .store(in: &cancellables)
        kbd.$presentationMode
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in self?.updateStatusIcon() }
            .store(in: &cancellables)

        kbd.start()
        if kbd.showEdgeCapsule == false {
            kbd.showEdgeCapsule = true
        }

        if isLoginWindowSession {
            // LoginWindow (root) session: no NSStatusItem (no SystemUIServer on loginwindow),
            // relax log permissions so Aqua instance can also write, and show keyboard explicitly.
            chmod("/tmp/sheng-tablet-ui.log", 0o666)
            chmod("/tmp/sheng-tablet-ui.err", 0o666)
            NSWorkspace.shared.notificationCenter.addObserver(
                self, selector: #selector(loginWindowSessionBecameActive),
                name: NSWorkspace.sessionDidBecomeActiveNotification, object: nil)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { [weak self] in
                self?.showKeyboardInLoginWindow()
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.5) { [weak self] in
                self?.showKeyboardInLoginWindow()
            }
            print("[ShengTabletUI] LoginWindow session: auto-showing soft keyboard pid=\(getpid()) euid=\(geteuid()) backend=\(bridge.activeBackendDescription)")
            fflush(stdout)
            return
        }

        bridge.onExternalKeyboardChanged = { [weak self] connected in
            Task { @MainActor [weak self] in
                guard let self else { return }
                if connected && self.kbd.silenceOnExternalKeyboard && self.kbd.isVisible {
                    self.kbd.hide(animated: true)
                }
            }
        }
        NotificationCenter.default.addObserver(self, selector: #selector(appDidBecomeActive),
                                               name: NSApplication.didBecomeActiveNotification, object: nil)

        setupStatusItem()
        autoRotMonitor.start(rotCtrl: rotCtrl)
        registerToggleHotKey()

        print("[ShengTabletUI] started pid=\(getpid()) euid=\(geteuid()) session=\(isLoginWindowSession ? "LoginWindow/Root" : "Aqua") backend=\(bridge.activeBackendDescription)")
        fflush(stdout)
    }

    func applicationWillTerminate(_ notification: Notification) {
        if let ref = hotKeyRef { UnregisterEventHotKey(ref) }
        bridge?.stop()
    }

    private func updateStatusIcon() {
        guard let button = statusItem?.button else { return }
        let img = NSImage(systemSymbolName: kbd.isVisible ? "keyboard.fill" : "keyboard", accessibilityDescription: "ShengTabletUI")
        img?.isTemplate = true
        button.image = img
        button.toolTip = "ShengTabletUI（Option+Cmd+K 呼出/收起软键盘）"
    }

    private func setupStatusItem() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        updateStatusIcon()
        statusMenu = NSMenu()
        statusMenu.delegate = self
        statusMenu.autoenablesItems = false
        statusItem.menu = statusMenu
    }

    // MARK: - Carbon global hotkey (Option+Cmd+K, zero Accessibility prompt)

    private func registerToggleHotKey() {
        var spec = EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed))
        let handler: EventHandlerUPP = { _, _, userData in
            guard let userData else { return noErr }
            let me = Unmanaged<ShengAppDelegate>.fromOpaque(userData).takeUnretainedValue()
            Task { @MainActor in me.kbd.toggle() }
            return noErr
        }
        let ptr = Unmanaged.passUnretained(self).toOpaque()
        InstallEventHandler(GetApplicationEventTarget(), handler, 1, &spec, ptr, nil)
        let hotKeyID = EventHotKeyID(signature: fourCharCode("SKBD"), id: 1)
        RegisterEventHotKey(UInt32(kVK_ANSI_K), UInt32(cmdKey | optionKey), hotKeyID, GetApplicationEventTarget(), 0, &hotKeyRef)
    }

    private func fourCharCode(_ s: String) -> OSType {
        var result: OSType = 0
        for u in s.utf8 { result = (result << 8) | OSType(u) }
        return result
    }

    // MARK: - NSMenuDelegate live menu builder

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        bridge.refreshNow()

        let backendItem = NSMenuItem(title: "按键注入: \(bridge.activeBackendDescription)", action: nil, keyEquivalent: "")
        backendItem.isEnabled = false
        menu.addItem(backendItem)

        let backendSub = NSMenu()
        for (label, key) in [("内核虚拟键盘 ShengVkbd（路线B1，推荐）", "vkbd"), ("仅 CGEvent 合成事件（桌面兼容回退）", "cgevent"), ("自动（内核键盘优先，失败回退CGEvent）", "auto")] {
            let item = NSMenuItem(title: label, action: #selector(selectBackend(_:)), keyEquivalent: "")
            item.target = self
            item.representedObject = key
            item.state = (bridge.currentBackendSetting == key) ? .on : .off
            backendSub.addItem(item)
        }
        let backendMenuItem = NSMenuItem(title: "切换注入后端…", action: nil, keyEquivalent: "")
        backendMenuItem.submenu = backendSub
        menu.addItem(backendMenuItem)

        if bridge.usingCGEventBackend && !bridge.accessibilityTrusted {
            let tcc = NSMenuItem(title: "授权辅助功能权限（CGEvent 打字必需）…", action: #selector(openAccessibilitySettings), keyEquivalent: "")
            tcc.target = self
            menu.addItem(tcc)
        }
        if let msg = bridge.lastStatusMessage, !msg.isEmpty {
            let m = NSMenuItem(title: msg, action: nil, keyEquivalent: "")
            m.isEnabled = false
            menu.addItem(m)
        }

        menu.addItem(.separator())

        let toggleTitle = kbd.isVisible ? "收起软键盘" : "显示软键盘"
        let toggle = NSMenuItem(title: toggleTitle, action: #selector(toggleKeyboard), keyEquivalent: "k")
        toggle.keyEquivalentModifierMask = [.command, .option]
        toggle.target = self
        menu.addItem(toggle)

        let capsule = NSMenuItem(title: "屏幕边缘小胶囊（轻点呼出键盘）", action: #selector(toggleEdgeCapsule), keyEquivalent: "")
        capsule.target = self
        capsule.state = kbd.showEdgeCapsule ? .on : .off
        menu.addItem(capsule)

        let dock = NSMenuItem(title: "键盘布局：底部 Dock", action: #selector(useDockMode), keyEquivalent: "")
        dock.target = self
        dock.state = (kbd.presentationMode == .docked) ? .on : .off
        menu.addItem(dock)

        let floating = NSMenuItem(title: "键盘布局：悬浮小窗", action: #selector(useFloatingMode), keyEquivalent: "")
        floating.target = self
        floating.state = (kbd.presentationMode == .floating) ? .on : .off
        menu.addItem(floating)

        let extHide = NSMenuItem(title: "接上键盘保护套时自动隐藏软键盘", action: #selector(toggleExtSilence), keyEquivalent: "")
        extHide.target = self
        extHide.state = kbd.silenceOnExternalKeyboard ? .on : .off
        menu.addItem(extHide)

        let extState = NSMenuItem(title: bridge.hasExternalHardwareKeyboard ? "外接物理键盘：已连接" : "外接物理键盘：未连接", action: nil, keyEquivalent: "")
        extState.isEnabled = false
        menu.addItem(extState)

        let loginWindow = NSMenuItem(title: "切到登录窗口输密码（自动弹出软键盘）", action: #selector(switchToLoginWindow), keyEquivalent: "")
        loginWindow.target = self
        menu.addItem(loginWindow)

        let nativeLock = NSMenuItem(title: "原生锁屏（Ctrl+Cmd+Q，原生界面无第三方键盘）", action: #selector(lockNativeScreen), keyEquivalent: "")
        nativeLock.target = self
        menu.addItem(nativeLock)

        menu.addItem(.separator())

        let curDeg = rotCtrl.currentRotationDeg()
        let rotHeader = NSMenuItem(title: "屏幕旋转（当前 \(curDeg)° · \(bridge.builtinDisplayID != 0 ? "内屏" : "默认屏")）", action: nil, keyEquivalent: "")
        rotHeader.isEnabled = false
        menu.addItem(rotHeader)

        for (deg, label) in [(0, "横屏 0°"), (90, "竖屏 90°"), (180, "反向横屏 180°"), (270, "反向竖屏 270°")] {
            let item = NSMenuItem(title: "转到 " + label, action: #selector(rotateManual(_:)), keyEquivalent: "")
            item.target = self
            item.tag = deg
            item.state = (curDeg == deg) ? .on : .off
            menu.addItem(item)
        }

        let keepScale = NSMenuItem(title: "旋转后保持 HiDPI 缩放尺寸", action: #selector(toggleKeepScale), keyEquivalent: "")
        keepScale.target = self
        keepScale.state = rotCtrl.preserveScale ? .on : .off
        menu.addItem(keepScale)

        let hudToggle = NSMenuItem(title: "旋转时显示提示气泡", action: #selector(toggleRotHUD), keyEquivalent: "")
        hudToggle.target = self
        hudToggle.state = rotCtrl.showHUD ? .on : .off
        menu.addItem(hudToggle)

        let apiSub = NSMenu()
        for (label, key) in [("MonitorPanel（MPDisplay，OPPO默认）", "mp"), ("SkyLight（SLSSetDisplayRotation）", "sls")] {
            let item = NSMenuItem(title: label, action: #selector(selectRotationAPI(_:)), keyEquivalent: "")
            item.target = self
            item.representedObject = key
            item.state = (rotCtrl.preferredAPI == key) ? .on : .off
            apiSub.addItem(item)
        }
        let apiItem = NSMenuItem(title: "旋转接口选择…", action: nil, keyEquivalent: "")
        apiItem.submenu = apiSub
        menu.addItem(apiItem)

        let arToggle = NSMenuItem(title: "使用自动旋转（跟随重力感应）", action: #selector(toggleAutoRotate), keyEquivalent: "")
        arToggle.target = self
        arToggle.state = autoRotMonitor.isEnabled ? .on : .off
        menu.addItem(arToggle)
        let arState = NSMenuItem(title: autoRotMonitor.available ? "重力传感器：已连接" : "重力传感器：未就绪（待 IMU 数据）", action: nil, keyEquivalent: "")
        arState.isEnabled = false
        menu.addItem(arState)

        menu.addItem(.separator())

        let reopen = NSMenuItem(title: "重新检测键盘与显示状态", action: #selector(refreshState), keyEquivalent: "r")
        reopen.keyEquivalentModifierMask = []
        reopen.target = self
        menu.addItem(reopen)

        let quit = NSMenuItem(title: "退出 ShengTabletUI", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        menu.addItem(quit)
    }

    @objc private func selectBackend(_ sender: NSMenuItem) {
        guard let key = sender.representedObject as? String else { return }
        _ = bridge.setBackendSetting(key)
        bridge.refreshNow()
    }

    @objc private func openAccessibilitySettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func toggleKeyboard() { kbd.toggle() }

    @objc private func loginWindowSessionBecameActive() {
        showKeyboardInLoginWindow()
    }

    @objc private func appDidBecomeActive() {
        bridge.refreshNow()
    }

    private func showKeyboardInLoginWindow() {
        bridge.refreshNow()
        kbd.showEdgeCapsule = true
        kbd.show(animated: false)
        print("[ShengTabletUI] LoginWindow show(animated:false) -> visible=\(kbd.isVisible) status=\(bridge.lastStatusMessage ?? "-")")
        fflush(stdout)
    }

    @objc private func toggleEdgeCapsule() {
        kbd.showEdgeCapsule.toggle()
    }

    @objc private func useDockMode() { kbd.presentationMode = .docked }
    @objc private func useFloatingMode() { kbd.presentationMode = .floating }

    @objc private func toggleExtSilence() {
        kbd.silenceOnExternalKeyboard.toggle()
        UserDefaults.standard.set(kbd.silenceOnExternalKeyboard, forKey: "KbdSilenceOnExternalKeyboard")
        if kbd.silenceOnExternalKeyboard && bridge.hasExternalHardwareKeyboard && kbd.isVisible {
            kbd.hide(animated: true)
        }
    }

    @objc private func rotateManual(_ sender: NSMenuItem) {
        let target = sender.tag
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            _ = self.rotCtrl.rotate(toDeg: target)
        }
    }

    @objc private func toggleKeepScale() { rotCtrl.preserveScale.toggle() }
    @objc private func toggleAutoRotate() { autoRotMonitor.toggle() }
    @objc private func toggleRotHUD() { rotCtrl.showHUD.toggle() }

    @objc private func selectRotationAPI(_ sender: NSMenuItem) {
        guard let key = sender.representedObject as? String else { return }
        rotCtrl.preferredAPI = key
    }

    @objc private func refreshState() {
        bridge.refreshNow()
    }

    @objc private func switchToLoginWindow() {
        // Same loginwindow session switch OPPO uses (Path 2B), without touching authdb or OPDUnlock.
        // Launches the LaunchAgent in LoginWindow session (LimitLoadToSessionType includes LoginWindow)
        // where the soft keyboard can be summoned via its edge capsule to type into Apple's native password field.
        typealias SACVoidFn = @convention(c) () -> Void
        guard let handle = dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/A/login", RTLD_LAZY),
              let sym = dlsym(handle, "SACSwitchToLoginWindow") else {
            bridge.clearAllKeys()
            return
        }
        let fn = unsafeBitCast(sym, to: SACVoidFn.self)
        fn()
    }

    @objc private func lockNativeScreen() {
        typealias SACVoidFn = @convention(c) () -> Void
        if let handle = dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/A/login", RTLD_LAZY),
           let sym = dlsym(handle, "SACLockScreenImmediate") {
            let fn = unsafeBitCast(sym, to: SACVoidFn.self)
            fn()
        }
    }
}

// Redirect stdout/stderr to per-user log file (never use launchd StandardOutPath in /tmp — causes EX_CONFIG 78).
if let logDir = NSHomeDirectory() as NSString? {
    let dir = (logDir as String) + "/Library/Logs"
    try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
    let path = dir + "/ShengTabletUI.log"
    freopen(path, "a", stdout)
    freopen(path, "a", stderr)
}
MainActor.assumeIsolated {
    let app = NSApplication.shared
    let delegate = ShengAppDelegate()
    app.delegate = delegate
    app.run()
}
