// SPDX-License-Identifier: BSD-2-Clause-Patent
import AppKit
import Foundation
import Darwin
import CoreGraphics

// Desktop feedback for external CTK requests. Reading this file cannot start or
// authorize an operation. Native loginwindow owns the secure lock-screen UI.
final class FingerprintAuthPrompt {
    private var timer: Timer?
    private var panel: NSPanel?
    private let title = NSTextField(labelWithString: "")
    private let detail = NSTextField(wrappingLabelWithString: "")
    private let started = ProcessInfo.processInfo.systemUptime
    private var last = ""
    private var dismissAt: Double = 0

    init() {
        timer = Timer.scheduledTimer(withTimeInterval: 0.10, repeats: true) { [weak self] _ in self?.poll() }
    }
    deinit { timer?.invalidate() }

    private func state() -> [String: Any]? {
        let fd = open("/var/run/sheng-fp-auth.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW)
        guard fd >= 0 else { return nil }; defer { close(fd) }
        var st = stat()
        guard fstat(fd, &st) == 0, st.st_mode & S_IFMT == S_IFREG, st.st_uid == 0,
              st.st_mode & 0o022 == 0, st.st_nlink == 1, st.st_size > 0, st.st_size < 4096 else { return nil }
        var data = Data(count: Int(st.st_size))
        let count = data.withUnsafeMutableBytes { Darwin.read(fd, $0.baseAddress, $0.count) }
        guard count == data.count else { return nil }
        return (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
    }
    private func poll() {
        let now = ProcessInfo.processInfo.systemUptime
        let session = CGSessionCopyCurrentDictionary() as? [String: Any]
        guard session?[kCGSessionOnConsoleKey as String] as? Bool == true,
              session?["CGSSessionScreenIsLocked"] as? Bool != true else { panel?.orderOut(nil); return }
        if dismissAt > 0, now >= dismissAt { panel?.orderOut(nil) }
        guard let item = state(), (item["owner"] as? NSNumber)?.uint32Value == getuid(),
              let updated = item["updated"] as? Double, updated >= started, updated <= now,
              now - updated < 40, let operation = item["operation"] as? String,
              let phase = item["phase"] as? String else {
            if dismissAt == 0 { panel?.orderOut(nil) }
            return
        }
        let key = operation + ":" + phase
        guard key != last else { return }
        let messages: [String: (String, String)] = [
            "preparing": ("正在准备指纹认证", "请先抬起手指，等待这里出现触摸提示。"),
            "waiting": ("现在请触摸侧边指纹键", "传感器已准备好。轻放已录入的手指，等待结果，不必连续按压。"),
            "processing": ("已采集，正在识别", "请等待结果，不必重复触摸。"),
            "matched": ("指纹已通过，正在完成密钥操作", "请等待系统返回结果。"),
            "success": ("指纹密钥操作已完成", "系统登录或钥匙串解锁的结果由系统界面显示。"),
            "no-match": ("本次指纹未匹配", "本次操作已结束，请停止触摸；不会自动重试。"),
            "timeout": ("本次等待已超时", "未在规定时间内完成采集，请停止触摸；不会自动重试。"),
            "error": ("本次指纹操作发生错误", "本次操作已结束，请停止触摸。需要检查设备日志。"),
            "cancelled": ("本次指纹操作已结束", "请停止触摸；不会自动重试。")
        ]
        guard let message = messages[phase] else { return }
        last = key
        if panel == nil {
            let view = NSStackView(views: [title, detail])
            view.orientation = .vertical; view.alignment = .leading; view.spacing = 16
            view.edgeInsets = NSEdgeInsets(top: 24, left: 24, bottom: 24, right: 24)
            title.font = .systemFont(ofSize: 21, weight: .semibold)
            detail.font = .systemFont(ofSize: 15); detail.preferredMaxLayoutWidth = 430
            let window = NSPanel(contentRect: NSRect(x: 0, y: 0, width: 490, height: 180),
                                 styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
            window.title = "指纹认证"; window.level = .floating; window.hidesOnDeactivate = false
            window.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]
            window.contentView = view; window.center(); panel = window
        }
        title.stringValue = message.0; detail.stringValue = message.1
        let terminal = ["success", "no-match", "timeout", "error", "cancelled"].contains(phase)
        dismissAt = terminal ? now + 8 : updated + 40
        panel?.orderFrontRegardless()
    }
}

// MARK: - Animated Vector Fingerprint Progress View
final class FingerprintScanView: NSView {
    private var targetProgress: CGFloat = 0
    private var displayProgress: CGFloat = 0
    private var isScanning: Bool = false
    private var isComplete: Bool = false
    private var pulsePhase: CGFloat = 0        // 0..1 expanding ripple on each touch/sample
    private var rippleActive: Bool = false
    private var breathPhase: CGFloat = 0       // gentle idle/waiting breathing glow
    private var animTimer: Timer?

    private struct RidgeSegment {
        let rx: CGFloat
        let ry: CGFloat
        let start: CGFloat
        let end: CGFloat
    }

    private static let segments: [RidgeSegment] = [
        RidgeSegment(rx: 9,  ry: 13, start: -2.55, end:  0.55),
        RidgeSegment(rx: 9,  ry: 13, start:  1.05, end:  2.75),
        RidgeSegment(rx: 17, ry: 22, start: -2.85, end:  0.25),
        RidgeSegment(rx: 17, ry: 22, start:  0.78, end:  2.65),
        RidgeSegment(rx: 25, ry: 31, start: -2.95, end: -0.10),
        RidgeSegment(rx: 25, ry: 31, start:  0.42, end:  2.45),
        RidgeSegment(rx: 33, ry: 40, start: -2.75, end: -0.35),
        RidgeSegment(rx: 33, ry: 40, start:  0.20, end:  2.10),
        RidgeSegment(rx: 41, ry: 47, start: -2.45, end: -0.70),
        RidgeSegment(rx: 41, ry: 47, start:  0.55, end:  1.85),
    ]

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
    }
    required init?(coder: NSCoder) { fatalError() }

    func setState(progress: Double, scanning: Bool, complete: Bool, triggerPulse: Bool) {
        targetProgress = max(0, min(1, CGFloat(progress)))
        isScanning = scanning
        isComplete = complete
        if triggerPulse {
            pulsePhase = 0.01
            rippleActive = true
        }
        ensureTimer()
        needsDisplay = true
    }

    private func ensureTimer() {
        let needsAnimation = isScanning || rippleActive || abs(displayProgress - targetProgress) > 0.004
        if needsAnimation && animTimer == nil {
            animTimer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60.0, repeats: true) { [weak self] _ in
                self?.stepAnimation()
            }
        } else if !needsAnimation, let t = animTimer {
            t.invalidate()
            animTimer = nil
        }
    }

    private func stepAnimation() {
        let diff = targetProgress - displayProgress
        if abs(diff) > 0.002 {
            displayProgress += diff * 0.18
        } else {
            displayProgress = targetProgress
        }
        if rippleActive {
            pulsePhase += 0.038
            if pulsePhase >= 1.0 {
                pulsePhase = 0
                rippleActive = false
            }
        }
        if isScanning {
            breathPhase += 0.045
            if breathPhase > .pi * 2 { breathPhase -= .pi * 2 }
        } else {
            breathPhase = 0
        }
        needsDisplay = true
        ensureTimer()
    }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        guard let c = NSGraphicsContext.current?.cgContext else { return }
        let cx = bounds.midX
        let cy = bounds.midY
        let discRadius: CGFloat = min(bounds.width, bounds.height) * 0.42

        // 1. Expanding touch ripple ring
        if rippleActive {
            let rippleR = discRadius + pulsePhase * 14.0
            let alpha = (1.0 - pulsePhase) * 0.55
            c.saveGState()
            c.setStrokeColor(NSColor(calibratedRed: 1.0, green: 0.42, blue: 0.14, alpha: alpha).cgColor)
            c.setLineWidth(3.0 * (1.0 - pulsePhase * 0.5))
            c.addEllipse(in: CGRect(x: cx - rippleR, y: cy - rippleR, width: rippleR * 2, height: rippleR * 2))
            c.strokePath()
            c.restoreGState()
        }

        // 2. Breathing halo when waiting for finger during enrollment
        if isScanning {
            let breath = 0.5 + 0.5 * sin(breathPhase)
            let haloR = discRadius + 4.5 + breath * 3.0
            c.saveGState()
            c.setStrokeColor(NSColor(calibratedRed: 1.0, green: 0.45, blue: 0.16, alpha: 0.18 + breath * 0.24).cgColor)
            c.setLineWidth(2.5)
            c.addEllipse(in: CGRect(x: cx - haloR, y: cy - haloR, width: haloR * 2, height: haloR * 2))
            c.strokePath()
            c.restoreGState()
        } else if isComplete {
            let haloR = discRadius + 5.0
            c.saveGState()
            c.setStrokeColor(NSColor(calibratedRed: 0.18, green: 0.78, blue: 0.42, alpha: 0.45).cgColor)
            c.setLineWidth(3.0)
            c.addEllipse(in: CGRect(x: cx - haloR, y: cy - haloR, width: haloR * 2, height: haloR * 2))
            c.strokePath()
            c.restoreGState()
        }

        // 3. Dark circular sensor pad background
        let padRect = CGRect(x: cx - discRadius, y: cy - discRadius, width: discRadius * 2, height: discRadius * 2)
        c.saveGState()
        c.addEllipse(in: padRect)
        c.setFillColor(NSColor(calibratedRed: 0.14, green: 0.17, blue: 0.23, alpha: 1.0).cgColor)
        c.fillPath()
        c.addEllipse(in: padRect)
        c.setStrokeColor(NSColor(calibratedWhite: 1.0, alpha: 0.14).cgColor)
        c.setLineWidth(1.5)
        c.strokePath()
        c.restoreGState()

        // Slight bounce scale when ripple triggers
        let bounce: CGFloat = rippleActive ? (1.0 + 0.045 * sin(pulsePhase * .pi)) : 1.0
        c.saveGState()
        c.translateBy(x: cx, y: cy)
        c.scaleBy(x: bounce, y: bounce)

        // 4. Build all ridge paths (core + 10 concentric segments = 11 paths)
        var paths: [CGPath] = []
        let core = CGMutablePath()
        core.move(to: CGPoint(x: 0, y: 6))
        core.addCurve(to: CGPoint(x: 0, y: -11),
                      control1: CGPoint(x: 5, y: 5),
                      control2: CGPoint(x: 3, y: -7))
        paths.append(core)
        for seg in Self.segments {
            let p = CGMutablePath()
            let steps = 24
            for i in 0...steps {
                let t = seg.start + (seg.end - seg.start) * CGFloat(i) / CGFloat(steps)
                let x = cos(t) * seg.rx
                let y = -sin(t) * seg.ry - 2
                if i == 0 { p.move(to: CGPoint(x: x, y: y)) }
                else { p.addLine(to: CGPoint(x: x, y: y)) }
            }
            paths.append(p)
        }

        c.setLineCap(.round)
        c.setLineJoin(.round)
        c.setLineWidth(3.4)

        // Inactive base ridges
        c.setStrokeColor(NSColor(calibratedWhite: 0.58, alpha: 0.28).cgColor)
        for p in paths {
            c.addPath(p)
            c.strokePath()
        }

        // Active illuminated ridges driven by displayProgress
        let activeColor: CGColor = isComplete
            ? NSColor(calibratedRed: 0.22, green: 0.84, blue: 0.48, alpha: 1.0).cgColor
            : NSColor(calibratedRed: 1.0, green: 0.44, blue: 0.15, alpha: 1.0).cgColor

        let total = CGFloat(paths.count)
        let lit = displayProgress * total
        c.setShadow(offset: .zero, blur: 6, color: activeColor)
        for (idx, p) in paths.enumerated() {
            let segFill = max(0, min(1, lit - CGFloat(idx)))
            if segFill <= 0 { continue }
            c.saveGState()
            c.setStrokeColor(activeColor.copy(alpha: 0.35 + 0.65 * segFill) ?? activeColor)
            c.addPath(p)
            c.strokePath()
            c.restoreGState()
        }
        c.restoreGState()
    }
}

// MARK: - Main Application
final class FingerprintApp: NSObject, NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate {
    var window: NSWindow!
    let table = NSTableView()
    let progress = NSProgressIndicator()
    let scanView = FingerprintScanView(frame: NSRect(x: 0, y: 0, width: 112, height: 112))
    let percentLabel = NSTextField(labelWithString: "就绪")
    let status = NSTextField(labelWithString: "指纹数据保存在设备 TrustZone 加密数据库中")
    let sudoToggle = NSButton(checkboxWithTitle: "启用 sudo 终端指纹认证（关闭时使用密码）", target: nil, action: nil)
    let lockToggle = NSButton(checkboxWithTitle: "启用锁屏指纹解锁（留空按回车触发，输入密码直接回退）", target: nil, action: nil)
    let loginToggle = NSButton(checkboxWithTitle: "启用系统智能卡认证（登录、锁屏与系统授权）", target: nil, action: nil)

    var tabs: NSTabView!
    var tabButtons = [NSButton]()
    var rows = [[String: String]]()
    var buttons = [NSButton]()
    var busy = false
    var timer: Timer?
    var request = ""
    var lastPulse = 0
    var authPrompt: FingerprintAuthPrompt?

    private func label(_ text: String, size: CGFloat = 13, bold: Bool = false, secondary: Bool = false) -> NSTextField {
        let f = NSTextField(wrappingLabelWithString: text)
        f.font = bold ? .systemFont(ofSize: size, weight: .semibold) : .systemFont(ofSize: size)
        if secondary { f.textColor = .secondaryLabelColor }
        f.preferredMaxLayoutWidth = 560
        return f
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        authPrompt = FingerprintAuthPrompt()
        if CommandLine.arguments.contains("--auth-prompts") { return }
        window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 650, height: 600),
            styleMask: [.titled, .closable, .miniaturizable],
            backing: .buffered,
            defer: false
        )
        window.title = "Xiaomi Fingerprint"
        window.center()

        // Header with App Icon + Title (matching Xiaomi Pen)
        let iconView = NSImageView(frame: NSRect(x: 0, y: 0, width: 60, height: 60))
        if let iconPath = Bundle.main.path(forResource: "AppIcon", ofType: "icns"),
           let img = NSImage(contentsOfFile: iconPath) {
            iconView.image = img
        } else {
            iconView.image = NSImage(named: NSImage.applicationIconName)
        }
        iconView.widthAnchor.constraint(equalToConstant: 60).isActive = true
        iconView.heightAnchor.constraint(equalToConstant: 60).isActive = true

        let titleStack = NSStackView(views: [
            label("Xiaomi Fingerprint", size: 22, bold: true),
            label("侧边指纹管理 · Xiaomi Pad 6S Pro · macOS", size: 12, secondary: true)
        ])
        titleStack.orientation = .vertical
        titleStack.alignment = .leading
        titleStack.spacing = 2

        let header = NSStackView(views: [iconView, titleStack])
        header.orientation = .horizontal
        header.alignment = .centerY
        header.spacing = 14

        // Tab bar
        let tabNames = ["指纹管理", "关于"]
        for (i, title) in tabNames.enumerated() {
            let b = NSButton(title: title, target: self, action: #selector(selectTab(_:)))
            b.isBordered = false
            b.font = .systemFont(ofSize: 13, weight: .semibold)
            b.tag = i
            tabButtons.append(b)
        }
        let tabRow = NSStackView(views: tabButtons)
        tabRow.orientation = .horizontal
        tabRow.spacing = 24

        // --- Tab 1: Manage ---
        let manageStack = NSStackView()
        manageStack.orientation = .vertical
        manageStack.alignment = .leading
        manageStack.spacing = 12
        manageStack.edgeInsets = NSEdgeInsets(top: 10, left: 4, bottom: 10, right: 4)

        // Animated scan card
        scanView.translatesAutoresizingMaskIntoConstraints = false
        scanView.widthAnchor.constraint(equalToConstant: 112).isActive = true
        scanView.heightAnchor.constraint(equalToConstant: 112).isActive = true

        percentLabel.font = .systemFont(ofSize: 15, weight: .semibold)
        status.lineBreakMode = .byWordWrapping
        status.maximumNumberOfLines = 3
        status.preferredMaxLayoutWidth = 440
        progress.isIndeterminate = false
        progress.minValue = 0
        progress.maxValue = 1
        progress.widthAnchor.constraint(equalToConstant: 440).isActive = true

        let scanInfo = NSStackView(views: [percentLabel, progress, status])
        scanInfo.orientation = .vertical
        scanInfo.alignment = .leading
        scanInfo.spacing = 8

        let scanRow = NSStackView(views: [scanView, scanInfo])
        scanRow.orientation = .horizontal
        scanRow.alignment = .centerY
        scanRow.spacing = 16
        manageStack.addArrangedSubview(scanRow)

        // Fingerprints list
        let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("finger"))
        column.title = "已录入指纹（最多 5 枚）"
        column.width = 560
        table.addTableColumn(column)
        table.dataSource = self
        table.delegate = self
        table.rowHeight = 30

        let scroll = NSScrollView()
        scroll.documentView = table
        scroll.hasVerticalScroller = true
        scroll.heightAnchor.constraint(equalToConstant: 150).isActive = true
        scroll.widthAnchor.constraint(equalToConstant: 590).isActive = true
        manageStack.addArrangedSubview(scroll)

        // Action buttons
        let bar = NSStackView()
        bar.orientation = .horizontal
        bar.spacing = 10
        for (name, action) in [
            ("刷新", #selector(refresh)),
            ("录入指纹", #selector(enroll)),
            ("重命名", #selector(rename)),
            ("删除", #selector(deleteFinger)),
            ("设置智能卡", #selector(setupToken)),
            ("检查接入", #selector(checkStatus)),
            ("锁定屏幕", #selector(lockScreen))
        ] {
            let b = NSButton(title: name, target: self, action: action)
            b.bezelStyle = .rounded
            buttons.append(b)
            bar.addArrangedSubview(b)
        }
        manageStack.addArrangedSubview(bar)

        // Toggles
        sudoToggle.target = self; sudoToggle.action = #selector(toggleSudo)
        lockToggle.target = self; lockToggle.action = #selector(toggleLockscreen)
        loginToggle.target = self; loginToggle.action = #selector(toggleLogin)
        manageStack.addArrangedSubview(sudoToggle)
        manageStack.addArrangedSubview(loginToggle)

        // --- Tab 2: About (matching Xiaomi Pen style) ---
        let aboutStack = NSStackView(views: [
            label("Xiaomi Fingerprint 0.4", size: 18, bold: true),
            label("@UniXnu · @DinnerABC", size: 14, bold: true),
            label("适用于 Xiaomi Pad 6S Pro（SM8550）的 macOS 侧边指纹管理工具。", size: 14),
            label("指纹采集与模板比对运行在高通 TrustZone（FPC1020 / fpcsheng + keymaster64）中，加密模板库保存于 root 受保护路径 /var/db/sheng-fp/db.bin，绝不保存或模拟输入用户密码。", size: 13),
            label("支持 sudo 终端认证、锁屏解锁（留空按回车触发指纹）及实验性开机登录指纹；所有认证通道均保留原密码回退。锁屏与 PAM 模块需经官方镜像构建纳入 boot Trust Cache 后生效。", size: 13),
            label("原生 Apple Touch ID / CryptoTokenKit / 登录钥匙串自动解封强依赖 Apple SEP，当前平台不支持。", size: 12, secondary: true),
            NSButton(title: "查看说明文档", target: self, action: #selector(openReadme))
        ])
        aboutStack.orientation = .vertical
        aboutStack.alignment = .leading
        aboutStack.spacing = 14
        aboutStack.edgeInsets = NSEdgeInsets(top: 16, left: 8, bottom: 16, right: 8)

        tabs = NSTabView(frame: NSRect(x: 0, y: 0, width: 602, height: 420))
        tabs.tabViewType = .noTabsNoBorder
        let item1 = NSTabViewItem(identifier: "manage"); item1.label = "指纹管理"; item1.view = manageStack
        let item2 = NSTabViewItem(identifier: "about"); item2.label = "关于"; item2.view = aboutStack
        tabs.addTabViewItem(item1)
        tabs.addTabViewItem(item2)
        tabs.widthAnchor.constraint(equalToConstant: 602).isActive = true
        tabs.heightAnchor.constraint(equalToConstant: 430).isActive = true

        let root = NSStackView(views: [header, tabRow, tabs])
        root.orientation = .vertical
        root.alignment = .leading
        root.spacing = 12
        root.translatesAutoresizingMaskIntoConstraints = false

        let content = window.contentView!
        content.addSubview(root)
        NSLayoutConstraint.activate([
            root.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 24),
            root.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -24),
            root.topAnchor.constraint(equalTo: content.topAnchor, constant: 20),
            root.bottomAnchor.constraint(lessThanOrEqualTo: content.bottomAnchor, constant: -16)
        ])

        selectTab(tabButtons[0])
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        status.stringValue = "系统指纹服务已就绪，点击「刷新」读取当前指纹与开关状态。"
        scanView.setState(progress: 0.25, scanning: false, complete: false, triggerPulse: false)
    }

    @objc func selectTab(_ sender: NSButton) {
        tabs.selectTabViewItem(at: sender.tag)
        for b in tabButtons {
            let active = (b === sender)
            b.attributedTitle = NSAttributedString(
                string: b.title,
                attributes: [
                    .foregroundColor: active ? NSColor.controlAccentColor : NSColor.secondaryLabelColor,
                    .font: NSFont.systemFont(ofSize: 13, weight: .semibold)
                ]
            )
        }
    }

    @objc func openReadme() {
        if let path = Bundle.main.path(forResource: "README", ofType: "md") {
            NSWorkspace.shared.open(URL(fileURLWithPath: path))
        }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        !CommandLine.arguments.contains("--auth-prompts")
    }
    func numberOfRows(in tableView: NSTableView) -> Int { rows.count }
    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        NSTextField(labelWithString: "\(rows[row]["name"] ?? "指纹")    #\(rows[row]["id"] ?? "")")
    }
    func selected() -> [String: String]? {
        let i = table.selectedRow
        if i < 0 || i >= rows.count { status.stringValue = "请先选择一枚指纹"; return nil }
        return rows[i]
    }
    func setBusy(_ value: Bool) {
        busy = value
        buttons.forEach { $0.isEnabled = !value }
        sudoToggle.isEnabled = !value
        lockToggle.isEnabled = !value
        loginToggle.isEnabled = !value
    }

    func perform(_ action: String, _ more: [String] = []) {
        guard !busy else { return }
        setBusy(true)
        request = UUID().uuidString
        lastPulse = 0
        progress.doubleValue = 0
        let isEnroll = (action == "enroll")
        percentLabel.stringValue = isEnroll ? "录入进度 0%" : "处理中…"
        status.stringValue = isEnroll ? "请将手指轻放在侧边指纹传感器上…" : "正在连接指纹系统服务…"
        scanView.setState(progress: 0, scanning: isEnroll, complete: false, triggerPulse: isEnroll)

        let args = [action, "--request", request] + more
        let prevSudo = sudoToggle.state
        let prevLock = lockToggle.state
        let prevLogin = loginToggle.state
        let current = request

        timer = Timer.scheduledTimer(withTimeInterval: 0.12, repeats: true) { [weak self] _ in
            guard let self = self,
                  let data = try? Data(contentsOf: URL(fileURLWithPath: "/var/run/sheng-fp-ui-\(getuid()).json")),
                  let item = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                  item["request"] as? String == current else { return }
            let p = item["progress"] as? Double ?? 0
            let pulse = item["pulse"] as? Int ?? 0
            let triggered = pulse > self.lastPulse
            if triggered { self.lastPulse = pulse }
            self.status.stringValue = item["text"] as? String ?? "处理中"
            self.progress.doubleValue = p
            if isEnroll {
                self.percentLabel.stringValue = "录入进度 \(Int((p * 100).rounded()))%"
                self.scanView.setState(progress: p, scanning: true, complete: p >= 1.0, triggerPulse: triggered)
            }
        }

        DispatchQueue.global(qos: .userInitiated).async {
            var result: String?
            var errorText: String?
            do {
                result = try fpRequest(args)
            } catch {
                errorText = error.localizedDescription
            }
            DispatchQueue.main.async {
                self.timer?.invalidate()
                self.timer = nil
                self.setBusy(false)
                if let result = result,
                   let data = result.data(using: .utf8),
                   let state = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] {
                    if let updated = state["fingerprints"] as? [[String: String]] { self.rows = updated }
                    self.table.reloadData()
                    if let en = state["enabled"] as? Bool { self.sudoToggle.state = en ? .on : .off }
                    if let le = state["lockscreen_enabled"] as? Bool { self.lockToggle.state = le ? .on : .off }
                    if let lo = state["login_enabled"] as? Bool { self.loginToggle.state = lo ? .on : .off }
                    self.progress.doubleValue = 1
                    self.percentLabel.stringValue = isEnroll ? "录入完成 100%" : "已录入 \(self.rows.count)/5 枚"
                    self.status.stringValue = "完成 · 已录入 \(self.rows.count)/5 枚"
                    if let message=state["message"] as? String {self.status.stringValue=message}
                    if let backend=state["backend_error"] as? String {self.status.stringValue += " · " + backend}
                    self.scanView.setState(progress: 1.0, scanning: false, complete: isEnroll || !self.rows.isEmpty, triggerPulse: isEnroll)
                } else {
                    self.status.stringValue = errorText ?? "操作未完成，请检查设备或安装状态"
                    self.percentLabel.stringValue = "未完成"
                    self.scanView.setState(progress: self.progress.doubleValue, scanning: false, complete: false, triggerPulse: false)
                    if action == "enable" || action == "disable" { self.sudoToggle.state = prevSudo == .on ? .off : .on }
                    if action == "enable-lockscreen" || action == "disable-lockscreen" { self.lockToggle.state = prevLock == .on ? .off : .on }
                    if action == "enable-login" || action == "disable-login" { self.loginToggle.state = prevLogin == .on ? .off : .on }
                }
            }
        }
    }

    @objc func lockScreen() {
        guard !busy else { return }
        guard let handle = dlopen("/System/Library/PrivateFrameworks/login.framework/login", RTLD_LAZY),
              let symbol = dlsym(handle, "SACLockScreenImmediate") else {
            status.stringValue = "系统锁屏接口不可用，请使用系统菜单锁定屏幕"
            return
        }
        typealias Lock = @convention(c) () -> Void
        unsafeBitCast(symbol, to: Lock.self)()
        dlclose(handle)
    }
    @objc func refresh() { perform("list") }
    @objc func enroll() {
        if rows.count >= 5 { status.stringValue = "最多 5 枚，请先删除一枚"; return }
        perform("enroll")
    }
    @objc func rename() {
        guard let row = selected(), let fid = row["id"] else { return }
        let alert = NSAlert()
        alert.messageText = "重命名指纹"
        let input = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
        input.stringValue = row["name"] ?? ""
        alert.accessoryView = input
        alert.addButton(withTitle: "保存")
        alert.addButton(withTitle: "取消")
        if alert.runModal() == .alertFirstButtonReturn {
            perform("rename", ["--fid", fid, "--name", input.stringValue])
        }
    }
    @objc func deleteFinger() {
        guard let row = selected(), let fid = row["id"] else { return }
        let a = NSAlert()
        a.messageText = "删除所选指纹？"
        a.informativeText = "该指纹将无法继续用于认证。"
        a.addButton(withTitle: "删除")
        a.addButton(withTitle: "取消")
        if a.runModal() == .alertFirstButtonReturn {
            perform("delete", ["--fid", fid])
        }
    }
    @objc func setupToken() { perform("setup-token") }
    @objc func checkStatus() { perform("status") }
    @objc func toggleSudo() { perform(sudoToggle.state == .on ? "enable" : "disable") }
    @objc func toggleLockscreen() { perform(lockToggle.state == .on ? "enable-lockscreen" : "disable-lockscreen") }
    @objc func toggleLogin() { perform(loginToggle.state == .on ? "enable-login" : "disable-login") }
}

// Headless host launch registers the embedded extension for SecurityAgent.
if CommandLine.arguments.dropFirst()==["--register-only"] {
    final class RegisterOnlyDelegate: NSObject, NSApplicationDelegate {
        func applicationWillFinishLaunching(_ notification: Notification) { exit(0) }
    }
    let app = NSApplication.shared
    let delegate = RegisterOnlyDelegate()
    app.delegate = delegate
    app.setActivationPolicy(.prohibited)
    app.run()
}

// An explicit installer launch originates from LaunchServices in the desktop
// session so the standard administrator authorization UI can be displayed.
if CommandLine.arguments.dropFirst()==["--install-runtime"] {
    let installer=Bundle.main.bundleURL.deletingLastPathComponent().appendingPathComponent("install.sh").path
    let quoted="'"+installer.replacingOccurrences(of:"'",with:"'\\''")+"'"
    let user=NSUserName().replacingOccurrences(of:"'",with:"")
    let command="/bin/sh "+quoted+" '"+user+"'"
    let escaped=command.replacingOccurrences(of:"\\",with:"\\\\").replacingOccurrences(of:"\"",with:"\\\"")
    var error:NSDictionary?
    let result=NSAppleScript(source:"do shell script \""+escaped+"\" with administrator privileges")?.executeAndReturnError(&error)
    if let error=error {FileHandle.standardError.write(Data("\(error)\n".utf8));exit(1)}
    print(result?.stringValue ?? "Installed");exit(0)
}
// Registration is handled by the system installer/bootstrap for owner/_securityagent;
// only register on launch if the extension is not already registered so we never
// churn PlugInKit UUIDs while ctkd is actively using the token driver.
let tokenExtension=Bundle.main.bundleURL.appendingPathComponent("Contents/PlugIns/ShengFingerprintToken.appex")
let query=Process();let queryPipe=Pipe()
query.executableURL=URL(fileURLWithPath:"/usr/bin/pluginkit")
query.arguments=["-m","-i","org.unixnu.sheng.fingerprint.token"]
query.standardOutput=queryPipe;query.standardError=FileHandle.nullDevice
try? query.run();query.waitUntilExit()
let existing=String(decoding:queryPipe.fileHandleForReading.readDataToEndOfFile(),as:UTF8.self)
if !existing.contains("org.unixnu.sheng.fingerprint.token") {
    let registration=Process();registration.executableURL=URL(fileURLWithPath:"/usr/bin/pluginkit")
    registration.arguments=["-a",tokenExtension.path];try? registration.run();registration.waitUntilExit()
}
let app = NSApplication.shared
let delegate = FingerprintApp()
app.delegate = delegate
app.setActivationPolicy(CommandLine.arguments.contains("--auth-prompts") ? .accessory : .regular)
app.run()
