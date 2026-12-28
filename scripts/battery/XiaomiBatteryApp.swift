// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi Battery — HyperOS-style Battery, Charging & Power Manager for Xiaomi Pad 6S Pro (macOS 27.3).
import AppKit
import Foundation
import Darwin

final class PowerClient {
    static let socketPath = "/var/run/sheng-power.sock"

    static func send(_ payload: [String: Any]) -> [String: Any]? {
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { return nil }
        defer { close(fd) }

        var tv = timeval(tv_sec: 2, tv_usec: 0)
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let bytes = socketPath.utf8CString
        withUnsafeMutableBytes(of: &addr.sun_path) { raw in
            for i in 0..<min(bytes.count, raw.count - 1) {
                raw[i] = UInt8(bitPattern: bytes[i])
            }
        }
        let rc = withUnsafePointer(to: &addr) { ptr -> Int32 in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                connect(fd, sa, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard rc == 0, let body = try? JSONSerialization.data(withJSONObject: payload) else { return nil }
        let written = body.withUnsafeBytes { raw -> Int in
            guard let base = raw.baseAddress else { return -1 }
            return write(fd, base, raw.count)
        }
        guard written == body.count else { return nil }
        shutdown(fd, SHUT_WR)

        var out = Data()
        var buf = [UInt8](repeating: 0, count: 4096)
        while true {
            let n = read(fd, &buf, buf.count)
            if n <= 0 { break }
            out.append(contentsOf: buf[0..<n])
            if out.count > 65536 { break }
        }
        return (try? JSONSerialization.jsonObject(with: out)) as? [String: Any]
    }
}

final class BatteryCardView: NSView {
    let titleLabel = NSTextField(labelWithString: "")
    let valueLabel = NSTextField(labelWithString: "—")
    let subLabel = NSTextField(labelWithString: "")

    init(title: String) {
        super.init(frame: .zero)
        wantsLayer = true
        layer?.cornerRadius = 12
        layer?.backgroundColor = NSColor.controlBackgroundColor.withAlphaComponent(0.65).cgColor
        layer?.borderWidth = 1
        layer?.borderColor = NSColor.separatorColor.withAlphaComponent(0.35).cgColor

        titleLabel.stringValue = title
        titleLabel.font = .systemFont(ofSize: 11, weight: .semibold)
        titleLabel.textColor = .secondaryLabelColor

        valueLabel.font = .monospacedDigitSystemFont(ofSize: 18, weight: .bold)
        valueLabel.textColor = .labelColor

        subLabel.font = .systemFont(ofSize: 11, weight: .regular)
        subLabel.textColor = .secondaryLabelColor
        subLabel.lineBreakMode = .byTruncatingTail

        let stack = NSStackView(views: [titleLabel, valueLabel, subLabel])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 4
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 12),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -12),
            stack.topAnchor.constraint(equalTo: topAnchor, constant: 10),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -10),
        ])
    }

    required init?(coder: NSCoder) { fatalError() }
}

final class XiaomiBatteryApp: NSObject, NSApplicationDelegate, NSWindowDelegate {
    var statusItem: NSStatusItem!
    var window: NSWindow!
    var refreshTimer: Timer?
    var syncingUI = false

    // Header widgets
    let pctLabel = NSTextField(labelWithString: "—%")
    let protoLabel = NSTextField(labelWithString: "Connecting to power daemon…")
    let badgeLabel = NSTextField(labelWithString: "")
    let levelBar = NSProgressIndicator()

    // 4 telemetry cards
    let powerCard = BatteryCardView(title: "LIVE POWER")
    let thermalCard = BatteryCardView(title: "THERMAL & FCC")
    let hardwareCard = BatteryCardView(title: "DISPLAY & PUMPS")
    let healthCard = BatteryCardView(title: "BATTERY HEALTH")

    // HyperOS controls
    let profileSeg = NSSegmentedControl(labels: ["Battery Saver", "Balanced", "Performance"], trackingMode: .selectOne, target: nil, action: nil)
    let hzSeg = NSSegmentedControl(labels: ["60 Hz (Battery)", "120 Hz (Smooth)"], trackingMode: .selectOne, target: nil, action: nil)
    let limitSeg = NSSegmentedControl(labels: ["100%", "90%", "85%", "80%", "70%"], trackingMode: .selectOne, target: nil, action: nil)
    let speedSeg = NSSegmentedControl(labels: ["120W Boost", "Cool (~45W)", "Gentle (~20W)"], trackingMode: .selectOne, target: nil, action: nil)

    let bypassCheck = NSButton(checkboxWithTitle: "Bypass Charging (Hold current % on AC — zero heat/wear)", target: nil, action: nil)
    let nightCheck = NSButton(checkboxWithTitle: "Nighttime Smart Charging (80% gentle 22:30–06:30, finish before wake)", target: nil, action: nil)
    let autoSaverCheck = NSButton(checkboxWithTitle: "Auto Battery Saver when unplugged & battery ≤ 20%", target: nil, action: nil)

    let footerStatus = NSTextField(labelWithString: "HyperOS Battery & Charging Engine ready")

    let limitValues = [0, 90, 85, 80, 70]
    let profileValues = ["saver", "balanced", "performance"]

    func applicationDidFinishLaunching(_ notification: Notification) {
        buildStatusItem()
        buildWindow()

        let menuOnly = CommandLine.arguments.contains("--menu")
        if !menuOnly {
            showWindow()
        }
        refreshNow()
        rescheduleTimer(fast: !menuOnly)
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        showWindow()
        return true
    }

    func windowWillClose(_ notification: Notification) {
        rescheduleTimer(fast: false)
    }

    func rescheduleTimer(fast: Bool) {
        refreshTimer?.invalidate()
        refreshTimer = Timer.scheduledTimer(withTimeInterval: fast ? 4.0 : 15.0, repeats: true) { [weak self] _ in
            self?.refreshNow()
        }
    }

    func buildStatusItem() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        statusItem.button?.title = "🔋 —"
        statusItem.button?.font = .monospacedDigitSystemFont(ofSize: 12, weight: .medium)

        let menu = NSMenu()
        let openItem = NSMenuItem(title: "Open Battery & Performance…", action: #selector(showWindow), keyEquivalent: "o")
        openItem.target = self
        menu.addItem(openItem)
        menu.addItem(.separator())

        let saverItem = NSMenuItem(title: "Mode: Battery Saver (60 Hz + LPM)", action: #selector(quickSaver), keyEquivalent: "")
        saverItem.target = self
        menu.addItem(saverItem)

        let balItem = NSMenuItem(title: "Mode: Balanced", action: #selector(quickBalanced), keyEquivalent: "")
        balItem.target = self
        menu.addItem(balItem)

        let perfItem = NSMenuItem(title: "Mode: Performance (120 Hz)", action: #selector(quickPerformance), keyEquivalent: "")
        perfItem.target = self
        menu.addItem(perfItem)

        menu.addItem(.separator())
        let lim80 = NSMenuItem(title: "Battery Protection: 80% Limit", action: #selector(quickLimit80), keyEquivalent: "")
        lim80.target = self
        menu.addItem(lim80)

        let lim100 = NSMenuItem(title: "Charge to 100% (Off)", action: #selector(quickLimit100), keyEquivalent: "")
        lim100.target = self
        menu.addItem(lim100)

        menu.addItem(.separator())
        let quitItem = NSMenuItem(title: "Quit Menu Bar Monitor", action: #selector(quitApp), keyEquivalent: "q")
        quitItem.target = self
        menu.addItem(quitItem)
        statusItem.menu = menu
    }

    func buildWindow() {
        window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 580, height: 640),
            styleMask: [.titled, .closable, .miniaturizable],
            backing: .buffered,
            defer: false
        )
        window.title = "Xiaomi Battery & Performance"
        window.delegate = self
        window.isReleasedWhenClosed = false
        window.center()

        let root = NSStackView()
        root.orientation = .vertical
        root.alignment = .leading
        root.spacing = 14
        root.translatesAutoresizingMaskIntoConstraints = false
        window.contentView!.addSubview(root)
        NSLayoutConstraint.activate([
            root.leadingAnchor.constraint(equalTo: window.contentView!.leadingAnchor, constant: 20),
            root.trailingAnchor.constraint(equalTo: window.contentView!.trailingAnchor, constant: -20),
            root.topAnchor.constraint(equalTo: window.contentView!.topAnchor, constant: 18),
            root.bottomAnchor.constraint(equalTo: window.contentView!.bottomAnchor, constant: -16),
        ])

        // Header
        let headerRow = NSStackView()
        headerRow.orientation = .horizontal
        headerRow.alignment = .centerY
        headerRow.spacing = 14

        pctLabel.font = .monospacedDigitSystemFont(ofSize: 36, weight: .bold)
        pctLabel.textColor = .systemGreen

        protoLabel.font = .systemFont(ofSize: 15, weight: .semibold)
        badgeLabel.font = .systemFont(ofSize: 12, weight: .medium)
        badgeLabel.textColor = .secondaryLabelColor

        let titleCol = NSStackView(views: [protoLabel, badgeLabel])
        titleCol.orientation = .vertical
        titleCol.alignment = .leading
        titleCol.spacing = 3

        headerRow.addArrangedSubview(pctLabel)
        headerRow.addArrangedSubview(titleCol)
        root.addArrangedSubview(headerRow)

        levelBar.isIndeterminate = false
        levelBar.minValue = 0
        levelBar.maxValue = 100
        levelBar.controlSize = .regular
        levelBar.translatesAutoresizingMaskIntoConstraints = false
        root.addArrangedSubview(levelBar)
        levelBar.widthAnchor.constraint(equalTo: root.widthAnchor).isActive = true

        // 2x2 Telemetry Grid
        let row1 = NSStackView(views: [powerCard, thermalCard])
        row1.orientation = .horizontal
        row1.distribution = .fillEqually
        row1.spacing = 10
        row1.translatesAutoresizingMaskIntoConstraints = false
        root.addArrangedSubview(row1)
        row1.widthAnchor.constraint(equalTo: root.widthAnchor).isActive = true

        let row2 = NSStackView(views: [hardwareCard, healthCard])
        row2.orientation = .horizontal
        row2.distribution = .fillEqually
        row2.spacing = 10
        row2.translatesAutoresizingMaskIntoConstraints = false
        root.addArrangedSubview(row2)
        row2.widthAnchor.constraint(equalTo: root.widthAnchor).isActive = true

        func sectionTitle(_ text: String) -> NSTextField {
            let l = NSTextField(labelWithString: text)
            l.font = .systemFont(ofSize: 12, weight: .bold)
            l.textColor = .secondaryLabelColor
            return l
        }

        func labeledRow(_ label: String, _ control: NSView) -> NSStackView {
            let l = NSTextField(labelWithString: label)
            l.font = .systemFont(ofSize: 13, weight: .medium)
            l.widthAnchor.constraint(equalToConstant: 150).isActive = true
            let s = NSStackView(views: [l, control])
            s.orientation = .horizontal
            s.alignment = .centerY
            s.spacing = 10
            return s
        }

        root.addArrangedSubview(sectionTitle("HYPEROS POWER & DISPLAY"))
        profileSeg.target = self; profileSeg.action = #selector(onProfileChanged)
        hzSeg.target = self; hzSeg.action = #selector(onHzChanged)
        root.addArrangedSubview(labeledRow("Power Mode", profileSeg))
        root.addArrangedSubview(labeledRow("Hardware Refresh", hzSeg))

        root.addArrangedSubview(sectionTitle("HYPEROS CHARGING & BATTERY PROTECTION"))
        limitSeg.target = self; limitSeg.action = #selector(onLimitChanged)
        speedSeg.target = self; speedSeg.action = #selector(onSpeedChanged)
        root.addArrangedSubview(labeledRow("Charge Limit", limitSeg))
        root.addArrangedSubview(labeledRow("Charging Speed", speedSeg))

        bypassCheck.target = self; bypassCheck.action = #selector(onCheckChanged)
        nightCheck.target = self; nightCheck.action = #selector(onCheckChanged)
        autoSaverCheck.target = self; autoSaverCheck.action = #selector(onCheckChanged)
        root.addArrangedSubview(bypassCheck)
        root.addArrangedSubview(nightCheck)
        root.addArrangedSubview(autoSaverCheck)

        // Bottom Actions
        let optBtn = NSButton(title: "Apply HyperOS macOS pmset Optimizations", target: self, action: #selector(onOptimizePmset))
        optBtn.bezelStyle = .rounded
        let refBtn = NSButton(title: "Refresh", target: self, action: #selector(refreshNow))
        refBtn.bezelStyle = .rounded

        let btnRow = NSStackView(views: [optBtn, refBtn])
        btnRow.orientation = .horizontal
        btnRow.spacing = 10
        root.addArrangedSubview(btnRow)

        footerStatus.font = .systemFont(ofSize: 11)
        footerStatus.textColor = .secondaryLabelColor
        root.addArrangedSubview(footerStatus)
    }

    @objc func showWindow() {
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        rescheduleTimer(fast: true)
        refreshNow()
    }

    @objc func quitApp() { NSApp.terminate(nil) }

    @objc func quickSaver() { sendUpdate(["profile": "saver", "panelHz": 60]) }
    @objc func quickBalanced() { sendUpdate(["profile": "balanced"]) }
    @objc func quickPerformance() { sendUpdate(["profile": "performance", "panelHz": 120]) }
    @objc func quickLimit80() { sendUpdate(["chargeLimit": 80, "chargeBypass": false]) }
    @objc func quickLimit100() { sendUpdate(["chargeLimit": 0, "chargeBypass": false]) }

    @objc func onProfileChanged() {
        guard !syncingUI else { return }
        let idx = max(0, min(profileValues.count - 1, profileSeg.selectedSegment))
        var req: [String: Any] = ["profile": profileValues[idx]]
        if profileValues[idx] == "saver" { req["panelHz"] = 60 }
        if profileValues[idx] == "performance" { req["panelHz"] = 120 }
        sendUpdate(req)
    }

    @objc func onHzChanged() {
        guard !syncingUI else { return }
        sendUpdate(["panelHz": hzSeg.selectedSegment == 1 ? 120 : 60])
    }

    @objc func onLimitChanged() {
        guard !syncingUI else { return }
        let idx = max(0, min(limitValues.count - 1, limitSeg.selectedSegment))
        sendUpdate(["chargeLimit": limitValues[idx], "chargeBypass": false])
    }

    @objc func onSpeedChanged() {
        guard !syncingUI else { return }
        sendUpdate(["chargeSpeed": max(0, min(2, speedSeg.selectedSegment))])
    }

    @objc func onCheckChanged() {
        guard !syncingUI else { return }
        sendUpdate([
            "chargeBypass": bypassCheck.state == .on,
            "nightCharge": nightCheck.state == .on,
            "autoSaverPct": autoSaverCheck.state == .on ? 20 : 0,
        ])
    }

    @objc func onOptimizePmset() {
        footerStatus.stringValue = "Applying HyperOS macOS pmset power optimizations…"
        DispatchQueue.global(qos: .userInitiated).async {
            let resp = PowerClient.send(["cmd": "optimize_pmset"])
            DispatchQueue.main.async {
                if let tel = resp?["telemetry"] as? [String: Any] {
                    self.applyTelemetry(tel)
                    self.footerStatus.stringValue = "Applied pmset battery profile (PowerNap/TCPKeepAlive/WOMP off, aggressive sleep)"
                } else {
                    self.footerStatus.stringValue = "Could not reach sheng-power-daemon."
                }
            }
        }
    }

    func sendUpdate(_ fields: [String: Any]) {
        var req = fields
        req["cmd"] = "set"
        DispatchQueue.global(qos: .userInitiated).async {
            let resp = PowerClient.send(req)
            DispatchQueue.main.async {
                if let tel = resp?["telemetry"] as? [String: Any] {
                    self.applyTelemetry(tel)
                    self.footerStatus.stringValue = "Updated & saved to /var/db/sheng-power/config.json"
                } else {
                    self.footerStatus.stringValue = "Power daemon unavailable (reboot into latest boot.img)."
                }
            }
        }
    }

    @objc func refreshNow() {
        DispatchQueue.global(qos: .utility).async {
            let resp = PowerClient.send(["cmd": "status"])
            DispatchQueue.main.async {
                if let tel = resp?["telemetry"] as? [String: Any] {
                    self.applyTelemetry(tel)
                } else {
                    self.statusItem.button?.title = "🔋 --"
                    self.protoLabel.stringValue = "Power daemon offline"
                    self.footerStatus.stringValue = "Waiting for org.unixnu.sheng-power daemon…"
                }
            }
        }
    }

    func applyTelemetry(_ t: [String: Any]) {
        let pct = t["pct"] as? Int ?? -1
        let mv = t["mv"] as? Int ?? 0
        let ma = t["ma"] as? Int ?? 0
        let watts = t["watts"] as? Double ?? 0
        let usbWatts = t["usbWatts"] as? Double ?? 0
        let tempC = t["tempC"] as? Double ?? 0
        let skinC = t["skinTempC"] as? Double ?? -1
        let healthPct = t["healthPct"] as? Int ?? 100
        let fullMah = t["fullMah"] as? Int ?? 0
        let designMah = t["designMah"] as? Int ?? 10000
        let cycles = t["cycles"] as? Int ?? 0
        let usbOnline = t["usbOnline"] as? Bool ?? false
        let proto = t["protocol"] as? String ?? "Unknown"
        let fccMa = t["fccMa"] as? Int ?? 0
        let thermLvl = t["thermalLevel"] as? Int ?? 0
        let pumps = t["pumps"] as? String ?? "0/0"
        let panelHz = t["panelHz"] as? Int ?? 60
        let effLimit = t["effectiveChargeLimit"] as? Int ?? 0
        let nightActive = t["nightActive"] as? Bool ?? false
        let autoSaver = t["autoSaverActive"] as? Bool ?? false

        // Menu bar readout
        let displayW = usbOnline && usbWatts > abs(watts) ? usbWatts : abs(watts)
        if pct >= 0 {
            let icon = usbOnline ? "⚡" : "🔋"
            statusItem.button?.title = String(format: "%@ %d%% %.1fW", icon, pct, displayW)
        } else {
            statusItem.button?.title = "🔋 --"
        }

        pctLabel.stringValue = pct >= 0 ? "\(pct)%" : "—%"
        pctLabel.textColor = (pct >= 0 && pct <= 20 && !usbOnline) ? .systemRed : (usbOnline ? .systemGreen : .labelColor)
        levelBar.doubleValue = Double(max(0, min(100, pct)))
        protoLabel.stringValue = proto

        var badges: [String] = []
        if effLimit > 0 { badges.append("Charge Limit \(effLimit)%") }
        if nightActive { badges.append("Night Protection Active") }
        if autoSaver { badges.append("Auto Saver Active") }
        badges.append("\(panelHz) Hz Hardware")
        badgeLabel.stringValue = badges.joined(separator: "  ·  ")

        let sign = watts >= 0 ? "+" : ""
        powerCard.valueLabel.stringValue = String(format: "%@%.1f W", sign, watts)
        powerCard.subLabel.stringValue = String(format: "%.2f V · %d mA (USB %.1f W)", Double(mv) / 1000.0, ma, usbWatts)

        thermalCard.valueLabel.stringValue = skinC > 0
            ? String(format: "%.1f°C / Skin %.1f°C", tempC, skinC)
            : String(format: "%.1f°C Battery", tempC)
        thermalCard.subLabel.stringValue = "Thermal L\(thermLvl) · FCC \(fccMa) mA"

        hardwareCard.valueLabel.stringValue = "\(panelHz) Hz · Pumps \(pumps)"
        let modeIdx = t["powerMode"] as? Int ?? 1
        let modeName = modeIdx == 1 ? "Low Power" : (modeIdx == 2 ? "High Power" : "Auto")
        hardwareCard.subLabel.stringValue = "Kernel Mode: \(modeName)"

        healthCard.valueLabel.stringValue = "\(healthPct)% Health"
        healthCard.subLabel.stringValue = "\(fullMah)/\(designMah) mAh · \(cycles) cycles"

        if let cfg = t["config"] as? [String: Any] {
            syncingUI = true
            let prof = cfg["profile"] as? String ?? "saver"
            profileSeg.selectedSegment = profileValues.firstIndex(of: prof) ?? 0
            let cfgHz = cfg["panelHz"] as? Int ?? 60
            hzSeg.selectedSegment = (cfgHz == 120) ? 1 : 0
            let lim = cfg["chargeLimit"] as? Int ?? 0
            limitSeg.selectedSegment = limitValues.firstIndex(of: lim) ?? 0
            let spd = cfg["chargeSpeed"] as? Int ?? 0
            speedSeg.selectedSegment = max(0, min(2, spd))
            bypassCheck.state = (cfg["chargeBypass"] as? Bool ?? false) ? .on : .off
            nightCheck.state = (cfg["nightCharge"] as? Bool ?? false) ? .on : .off
            autoSaverCheck.state = ((cfg["autoSaverPct"] as? Int ?? 20) > 0) ? .on : .off
            syncingUI = false
        }
    }
}

let app = NSApplication.shared
let delegate = XiaomiBatteryApp()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
