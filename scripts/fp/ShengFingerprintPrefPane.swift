// SPDX-License-Identifier: BSD-2-Clause-Patent
import AppKit
import Foundation
import PreferencePanes
import Darwin

@objc(ShengFingerprintPrefPane)
public final class ShengFingerprintPrefPane: NSPreferencePane, NSTableViewDataSource, NSTableViewDelegate {
    private let table = NSTableView()
    private let progress = NSProgressIndicator()
    private let statusLabel = NSTextField(labelWithString: "正在读取侧边指纹状态…")
    private let lockToggle = NSSwitch()
    private let adminToggle = NSSwitch()
    private var rows = [[String: String]]()
    private var buttons = [NSButton]()
    private var busy = false
    private var timer: Timer?
    private var requestID = ""

    public override func loadMainView() -> NSView {
        let root = NSView(frame: NSRect(x: 0, y: 0, width: 620, height: 530))
        root.translatesAutoresizingMaskIntoConstraints = true
        root.autoresizingMask = [.width, .height]

        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 14
        stack.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(stack)
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 24),
            stack.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -24),
            stack.topAnchor.constraint(equalTo: root.topAnchor, constant: 20),
            stack.bottomAnchor.constraint(lessThanOrEqualTo: root.bottomAnchor, constant: -18),
        ])

        // Header
        let headerRow = NSStackView()
        headerRow.orientation = .horizontal
        headerRow.alignment = .centerY
        headerRow.spacing = 12
        if let img = NSImage(systemSymbolName: "touchid", accessibilityDescription: "侧边指纹") {
            let cfg = NSImage.SymbolConfiguration(pointSize: 28, weight: .regular)
            let iv = NSImageView(image: img.withSymbolConfiguration(cfg) ?? img)
            iv.contentTintColor = .controlAccentColor
            headerRow.addArrangedSubview(iv)
        }
        let titleCol = NSStackView()
        titleCol.orientation = .vertical
        titleCol.alignment = .leading
        titleCol.spacing = 2
        let title = NSTextField(labelWithString: "侧边指纹")
        title.font = .boldSystemFont(ofSize: 20)
        let sub = NSTextField(labelWithString: "指纹模板保存在高通 TrustZone 加密数据库中 · 最多 5 枚 · 空载支持自动断电")
        sub.font = .systemFont(ofSize: 12)
        sub.textColor = .secondaryLabelColor
        titleCol.addArrangedSubview(title)
        titleCol.addArrangedSubview(sub)
        headerRow.addArrangedSubview(titleCol)
        stack.addArrangedSubview(headerRow)

        // Card 1: Enrolled Fingerprints
        let listBox = makeCard(title: "已录入指纹")
        let listStack = NSStackView()
        listStack.orientation = .vertical
        listStack.alignment = .leading
        listStack.spacing = 10
        listStack.translatesAutoresizingMaskIntoConstraints = false
        listBox.contentView?.addSubview(listStack)
        if let cv = listBox.contentView {
            NSLayoutConstraint.activate([
                listStack.leadingAnchor.constraint(equalTo: cv.leadingAnchor, constant: 12),
                listStack.trailingAnchor.constraint(equalTo: cv.trailingAnchor, constant: -12),
                listStack.topAnchor.constraint(equalTo: cv.topAnchor, constant: 10),
                listStack.bottomAnchor.constraint(equalTo: cv.bottomAnchor, constant: -10),
            ])
        }

        let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("finger"))
        column.title = "指纹名称与编号"
        column.width = 510
        table.addTableColumn(column)
        table.dataSource = self
        table.delegate = self
        table.rowHeight = 28

        let scroll = NSScrollView()
        scroll.documentView = table
        scroll.hasVerticalScroller = true
        scroll.borderType = .bezelBorder
        scroll.translatesAutoresizingMaskIntoConstraints = false
        scroll.heightAnchor.constraint(equalToConstant: 148).isActive = true
        scroll.widthAnchor.constraint(equalToConstant: 544).isActive = true
        listStack.addArrangedSubview(scroll)

        let bar = NSStackView()
        bar.orientation = .horizontal
        bar.spacing = 8
        for (name, action) in [
            ("刷新", #selector(refresh)),
            ("录入指纹", #selector(enroll)),
            ("重命名", #selector(rename)),
            ("删除", #selector(deleteFinger)),
            ("锁定屏幕测试", #selector(lockScreen)),
        ] {
            let b = NSButton(title: name, target: self, action: action)
            b.bezelStyle = .rounded
            buttons.append(b)
            bar.addArrangedSubview(b)
        }
        listStack.addArrangedSubview(bar)

        progress.isIndeterminate = false
        progress.minValue = 0
        progress.maxValue = 1
        progress.translatesAutoresizingMaskIntoConstraints = false
        progress.widthAnchor.constraint(equalToConstant: 544).isActive = true
        listStack.addArrangedSubview(progress)

        statusLabel.font = .systemFont(ofSize: 12)
        statusLabel.textColor = .secondaryLabelColor
        statusLabel.lineBreakMode = .byWordWrapping
        statusLabel.maximumNumberOfLines = 2
        listStack.addArrangedSubview(statusLabel)

        listBox.translatesAutoresizingMaskIntoConstraints = false
        listBox.widthAnchor.constraint(equalToConstant: 572).isActive = true
        stack.addArrangedSubview(listBox)

        // Card 2: System Integration Toggles
        let policyBox = makeCard(title: "系统解锁与授权")
        let policyStack = NSStackView()
        policyStack.orientation = .vertical
        policyStack.alignment = .leading
        policyStack.spacing = 12
        policyStack.translatesAutoresizingMaskIntoConstraints = false
        policyBox.contentView?.addSubview(policyStack)
        if let cv = policyBox.contentView {
            NSLayoutConstraint.activate([
                policyStack.leadingAnchor.constraint(equalTo: cv.leadingAnchor, constant: 12),
                policyStack.trailingAnchor.constraint(equalTo: cv.trailingAnchor, constant: -12),
                policyStack.topAnchor.constraint(equalTo: cv.topAnchor, constant: 10),
                policyStack.bottomAnchor.constraint(equalTo: cv.bottomAnchor, constant: -10),
            ])
        }

        lockToggle.target = self
        lockToggle.action = #selector(toggleScreensaver)
        policyStack.addArrangedSubview(makeToggleRow(
            title: "使用侧边指纹解锁锁屏",
            caption: "开启后锁屏将展示带指纹引导的解锁界面；关闭即恢复原生壁纸锁屏（首次开机登录仍需输入密码）",
            control: lockToggle
        ))

        adminToggle.target = self
        adminToggle.action = #selector(toggleAdmin)
        policyStack.addArrangedSubview(makeToggleRow(
            title: "使用侧边指纹通过系统管理员授权弹窗",
            caption: "在软件安装与系统管理员授权弹窗中可轻触侧边指纹通过，随时可点击「使用密码」回退",
            control: adminToggle
        ))

        policyBox.translatesAutoresizingMaskIntoConstraints = false
        policyBox.widthAnchor.constraint(equalToConstant: 572).isActive = true
        stack.addArrangedSubview(policyBox)

        self.mainView = root
        return root
    }

    private func makeCard(title: String) -> NSBox {
        let box = NSBox()
        box.title = title
        box.boxType = .primary
        box.titlePosition = .atTop
        return box
    }

    private func makeToggleRow(title: String, caption: String, control: NSSwitch) -> NSStackView {
        let row = NSStackView()
        row.orientation = .horizontal
        row.alignment = .centerY
        row.spacing = 12
        row.translatesAutoresizingMaskIntoConstraints = false
        row.widthAnchor.constraint(equalToConstant: 544).isActive = true

        let textCol = NSStackView()
        textCol.orientation = .vertical
        textCol.alignment = .leading
        textCol.spacing = 2
        let t = NSTextField(labelWithString: title)
        t.font = .systemFont(ofSize: 13, weight: .medium)
        let c = NSTextField(wrappingLabelWithString: caption)
        c.font = .systemFont(ofSize: 11)
        c.textColor = .secondaryLabelColor
        c.preferredMaxLayoutWidth = 470
        textCol.addArrangedSubview(t)
        textCol.addArrangedSubview(c)

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)

        row.addArrangedSubview(textCol)
        row.addArrangedSubview(spacer)
        row.addArrangedSubview(control)
        return row
    }

    public override func mainViewDidLoad() {
        super.mainViewDidLoad()
        performAction("status")
    }

    public override func didSelect() {
        super.didSelect()
        if !busy { performAction("status") }
    }

    public func numberOfRows(in tableView: NSTableView) -> Int { rows.count }

    public func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        NSTextField(labelWithString: "\(rows[row]["name"] ?? "指纹")    #\(rows[row]["id"] ?? "")")
    }

    private func selectedRow() -> [String: String]? {
        let i = table.selectedRow
        if i < 0 || i >= rows.count {
            statusLabel.stringValue = "请先选择一枚指纹"
            return nil
        }
        return rows[i]
    }

    private func setBusy(_ value: Bool) {
        busy = value
        buttons.forEach { $0.isEnabled = !value }
        lockToggle.isEnabled = !value
        adminToggle.isEnabled = !value
    }

    private func performAction(_ action: String, _ more: [String] = []) {
        guard !busy else { return }
        setBusy(true)
        requestID = UUID().uuidString
        progress.doubleValue = 0
        statusLabel.stringValue = "正在连接系统指纹服务…"

        let args = [action, "--request", requestID] + more
        let prevLock = lockToggle.state
        let prevAdmin = adminToggle.state
        let current = requestID

        timer = Timer.scheduledTimer(withTimeInterval: 0.2, repeats: true) { [weak self] _ in
            guard let self = self,
                  let data = try? Data(contentsOf: URL(fileURLWithPath: "/var/run/sheng-fp-ui-\(getuid()).json")),
                  let item = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                  item["request"] as? String == current else { return }
            self.statusLabel.stringValue = item["text"] as? String ?? "处理中…"
            self.progress.doubleValue = item["progress"] as? Double ?? 0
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
                    if let updated = state["fingerprints"] as? [[String: String]] {
                        self.rows = updated
                    }
                    self.table.reloadData()
                    self.lockToggle.state = (state["screensaverEnabled"] as? Bool ?? false) ? .on : .off
                    self.adminToggle.state = (state["adminEnabled"] as? Bool ?? false) ? .on : .off
                    self.progress.doubleValue = 1
                    self.statusLabel.stringValue = "就绪 · 已录入 \(self.rows.count)/5 枚指纹"
                } else {
                    self.statusLabel.stringValue = errorText ?? "操作未完成，请检查指纹服务状态"
                    if action == "screensaver-enable" || action == "screensaver-disable" {
                        self.lockToggle.state = (prevLock == .on) ? .off : .on
                    }
                    if action == "admin-enable" || action == "admin-disable" {
                        self.adminToggle.state = (prevAdmin == .on) ? .off : .on
                    }
                }
            }
        }
    }

    @objc private func refresh() { performAction("status") }

    @objc private func enroll() {
        if rows.count >= 5 {
            statusLabel.stringValue = "最多可录入 5 枚指纹，请先删除一枚"
            return
        }
        performAction("enroll")
    }

    @objc private func rename() {
        guard let row = selectedRow(), let fid = row["id"] else { return }
        let alert = NSAlert()
        alert.messageText = "重命名指纹"
        let input = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
        input.stringValue = row["name"] ?? ""
        alert.accessoryView = input
        alert.addButton(withTitle: "保存")
        alert.addButton(withTitle: "取消")
        if alert.runModal() == .alertFirstButtonReturn {
            performAction("rename", ["--fid", fid, "--name", input.stringValue])
        }
    }

    @objc private func deleteFinger() {
        guard let row = selectedRow(), let fid = row["id"] else { return }
        let a = NSAlert()
        a.messageText = "删除所选指纹？"
        a.informativeText = "该指纹将无法继续用于锁屏或管理员授权。"
        a.addButton(withTitle: "删除")
        a.addButton(withTitle: "取消")
        if a.runModal() == .alertFirstButtonReturn {
            performAction("delete", ["--fid", fid])
        }
    }

    @objc private func toggleScreensaver() {
        performAction(lockToggle.state == .on ? "screensaver-enable" : "screensaver-disable")
    }

    @objc private func toggleAdmin() {
        performAction(adminToggle.state == .on ? "admin-enable" : "admin-disable")
    }

    @objc private func lockScreen() {
        guard !busy else { return }
        guard let handle = dlopen("/System/Library/PrivateFrameworks/login.framework/login", RTLD_LAZY),
              let symbol = dlsym(handle, "SACLockScreenImmediate") else {
            statusLabel.stringValue = "系统锁屏接口不可用，请使用苹果菜单锁定屏幕"
            return
        }
        typealias Lock = @convention(c) () -> Void
        unsafeBitCast(symbol, to: Lock.self)()
        dlclose(handle)
    }
}
