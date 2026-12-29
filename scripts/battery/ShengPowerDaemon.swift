// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi HyperOS-style root power & charging daemon for Xiaomi Pad 6S Pro (sheng, macOS 27.3).
// Manages persistent power profiles, hardware 60/120 Hz panel refresh, 80% battery protection,
// manual charge bypass, charging speed (120W Boost / Cool / Gentle), nighttime smart charging,
// auto battery saver at <= 20%, and HyperOS-grade macOS pmset power tuning.
import Foundation
import Darwin

struct PowerConfig: Codable {
    var profile: String = "saver"       // "saver" | "balanced" | "performance"
    var chargeLimit: Int = 0            // 0 (off/100%), or 60..95
    var chargeBypass: Bool = false      // hold current battery % on AC
    var chargeSpeed: Int = 0            // 0 = 120W Boost, 1 = Cool ~45W, 2 = Gentle ~20W
    var panelHz: Int = 60               // 60 | 120
    var nightCharge: Bool = false       // hold 80% gentle 22:30..06:30, finish by 07:00
    var autoSaverPct: Int = 20          // 0 = off, else threshold %
    var pmsetOptimized: Bool = true     // apply HyperOS-style macOS pmset settings
}

final class ShengPowerDaemon {
    let configDir = URL(fileURLWithPath: "/var/db/sheng-power")
    let configURL = URL(fileURLWithPath: "/var/db/sheng-power/config.json")
    let socketPath = "/var/run/sheng-power.sock"

    let stateQueue = DispatchQueue(label: "org.unixnu.sheng-power.state")
    var config = PowerConfig()
    var bypassTargetPct: Int = 0
    var autoSaverEngaged: Bool = false
    var lastAppliedPmsetProfile: String = ""
    var bgTimer: DispatchSourceTimer?

    func loadConfig() {
        let fm = FileManager.default
        try? fm.createDirectory(at: configDir, withIntermediateDirectories: true,
                                attributes: [.posixPermissions: 0o700])
        if let data = try? Data(contentsOf: configURL),
           let decoded = try? JSONDecoder().decode(PowerConfig.self, from: data) {
            config = sanitize(decoded)
        } else {
            saveConfig()
        }
    }

    func sanitize(_ c: PowerConfig) -> PowerConfig {
        var out = c
        if !["saver", "balanced", "performance"].contains(out.profile) {
            out.profile = "saver"
        }
        if out.chargeLimit != 0 {
            out.chargeLimit = max(60, min(95, out.chargeLimit))
        }
        out.chargeSpeed = max(0, min(2, out.chargeSpeed))
        out.panelHz = (out.panelHz == 120) ? 120 : 60
        if out.autoSaverPct != 0 {
            out.autoSaverPct = max(10, min(40, out.autoSaverPct))
        }
        return out
    }

    func saveConfig() {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        if let data = try? enc.encode(config) {
            try? data.write(to: configURL, options: .atomic)
            try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: configURL.path)
        }
    }

    func readSysctlString(_ name: String) -> String {
        var size: size_t = 0
        guard sysctlbyname(name, nil, &size, nil, 0) == 0, size > 0, size < 65536 else { return "" }
        var buf = [CChar](repeating: 0, count: size + 1)
        guard sysctlbyname(name, &buf, &size, nil, 0) == 0 else { return "" }
        return String(cString: buf)
    }

    func readSysctlInt(_ name: String) -> Int? {
        var val: Int32 = 0
        var size = MemoryLayout<Int32>.size
        guard sysctlbyname(name, &val, &size, nil, 0) == 0 else { return nil }
        return Int(val)
    }

    @discardableResult
    func writeSysctlInt(_ name: String, _ value: Int) -> Bool {
        var v = Int32(value)
        return sysctlbyname(name, nil, nil, &v, MemoryLayout<Int32>.size) == 0
    }

    @discardableResult
    func runCommand(_ path: String, _ args: [String]) -> Int32 {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: path)
        p.arguments = args
        p.standardOutput = FileHandle.nullDevice
        p.standardError = FileHandle.nullDevice
        do {
            try p.run()
            p.waitUntilExit()
            return p.terminationStatus
        } catch {
            return -1
        }
    }

    func parseKV(_ line: String) -> [String: String] {
        var out: [String: String] = [:]
        for tok in line.split(whereSeparator: { $0 == " " || $0 == "\t" }) {
            let parts = tok.split(separator: "=", maxSplits: 1)
            if parts.count == 2 {
                out[String(parts[0])] = String(parts[1])
            }
        }
        return out
    }

    func collectTelemetry() -> [String: Any] {
        let chgDiag = readSysctlString("kern.unixnu_charger_diag")
        let pmDiag = readSysctlString("kern.unixnu_pm_settings")
        let dispDiag = readSysctlString("kern.unixnu_disp_diag")

        var batKV: [String: String] = [:]
        var rawKV: [String: String] = [:]
        var chgKV: [String: String] = [:]
        var pdKV: [String: String] = [:]
        var pumpKV: [String: String] = [:]
        var thermKV: [String: String] = [:]

        for rawLine in chgDiag.split(separator: "\n") {
            let line = String(rawLine)
            if line.hasPrefix("battery:") {
                batKV = parseKV(String(line.dropFirst("battery:".count)))
            } else if line.hasPrefix("battery-raw:") {
                rawKV = parseKV(String(line.dropFirst("battery-raw:".count)))
            } else if line.hasPrefix("charger:") {
                chgKV = parseKV(String(line.dropFirst("charger:".count)))
            } else if line.hasPrefix("charger-pd:") {
                pdKV = parseKV(String(line.dropFirst("charger-pd:".count)))
            } else if line.hasPrefix("charger-pumps:") {
                pumpKV = parseKV(String(line.dropFirst("charger-pumps:".count)))
            } else if line.hasPrefix("charger-thermal:") {
                thermKV = parseKV(String(line.dropFirst("charger-thermal:".count)))
            }
        }

        let pmKV = parseKV(pmDiag)
        var panelRateRow = ""
        for rawLine in dispDiag.split(separator: "\n") {
            if rawLine.hasPrefix("[panel rate]") {
                panelRateRow = String(rawLine)
                break
            }
        }

        let pct = Int(batKV["pct"] ?? "") ?? -1
        let mv = Int(batKV["mv"] ?? "") ?? 0
        let ma = Int(batKV["ma"] ?? "") ?? 0
        let tempTenth = Int(batKV["temp"] ?? "") ?? 0
        let fullMah = Int(batKV["full"] ?? "") ?? 0
        let designMah = Int(batKV["design"] ?? "") ?? 10000
        let cycles = Int(batKV["cycles"] ?? "") ?? 0
        let usbOnline = (Int(chgKV["on"] ?? "") ?? 0) != 0 || (Int(pmKV["ac"] ?? "") ?? 0) != 0
        let adapterWatts = Int(pdKV["watts"] ?? "") ?? (Int(chgKV["w"] ?? "") ?? 0)
        let fastChg = (Int(pdKV["fast"] ?? "") ?? 0) != 0
        let quickChg = (Int(pdKV["quick"] ?? "") ?? 0) != 0
        let usbMv = Int(chgKV["mv"] ?? "") ?? 0
        let usbMa = Int(chgKV["ma"] ?? "") ?? 0
        let fccMa = Int(chgKV["fcc"] ?? "") ?? 0
        let thermLvl = Int(chgKV["lvl"] ?? "") ?? 0
        let virtSkinMc = Int(thermKV["v"] ?? "") ?? -999999
        let livePanelHz = readSysctlInt("kern.unixnu_panel_hz") ?? config.panelHz
        let livePowerMode = readSysctlInt("kern.unixnu_power_mode") ?? 1
        let liveChargeLimit = readSysctlInt("kern.unixnu_charge_limit") ?? 0
        let liveChargeSpeed = readSysctlInt("kern.unixnu_charge_speed") ?? 0

        // Negative mA in AppleSmartBattery means discharging, positive means charging.
        let watts = Double(mv) * Double(ma) / 1_000_000.0
        let usbWatts = Double(usbMv) * Double(usbMa) / 1_000_000.0
        let healthPct: Int = (designMah > 0 && fullMah > 0) ? min(100, Int(round(Double(fullMah) * 100.0 / Double(designMah)))) : 100

        var proto = "On Battery"
        if usbOnline {
            if fastChg && adapterWatts >= 67 {
                proto = "Xiaomi \(adapterWatts)W HyperCharge"
            } else if fastChg || quickChg {
                proto = adapterWatts > 0 ? "MiPPS Fast Charge (\(adapterWatts)W)" : "MiPPS Fast Charge"
            } else if adapterWatts >= 18 || usbWatts >= 15.0 {
                proto = adapterWatts > 0 ? "USB-PD (\(adapterWatts)W)" : "USB-PD Fast Charge"
            } else {
                proto = "USB Charging"
            }
        }

        return [
            "pct": pct,
            "mv": mv,
            "ma": ma,
            "watts": (watts * 10.0).rounded() / 10.0,
            "usbWatts": (usbWatts * 10.0).rounded() / 10.0,
            "tempC": (Double(tempTenth) / 10.0 * 10.0).rounded() / 10.0,
            "skinTempC": virtSkinMc > -500000 ? (Double(virtSkinMc) / 1000.0 * 10.0).rounded() / 10.0 : -1.0,
            "fullMah": fullMah,
            "designMah": designMah,
            "healthPct": healthPct,
            "cycles": cycles,
            "usbOnline": usbOnline,
            "protocol": proto,
            "adapterWatts": adapterWatts,
            "fccMa": fccMa,
            "thermalLevel": thermLvl,
            "pumps": pumpKV["ok"] ?? "0/0",
            "gauges": "\(rawKV["g1"] ?? "-") | \(rawKV["g2"] ?? "-")",
            "panelHz": livePanelHz,
            "panelRateRow": panelRateRow,
            "powerMode": livePowerMode,
            "effectiveChargeLimit": liveChargeLimit,
            "effectiveChargeSpeed": liveChargeSpeed,
            "nightActive": isNightWindowNow() && config.nightCharge,
            "autoSaverActive": autoSaverEngaged,
            "config": [
                "profile": config.profile,
                "chargeLimit": config.chargeLimit,
                "chargeBypass": config.chargeBypass,
                "chargeSpeed": config.chargeSpeed,
                "panelHz": config.panelHz,
                "nightCharge": config.nightCharge,
                "autoSaverPct": config.autoSaverPct,
                "pmsetOptimized": config.pmsetOptimized,
            ]
        ]
    }

    func isNightWindowNow() -> Bool {
        let cal = Calendar.current
        let comps = cal.dateComponents([.hour, .minute], from: Date())
        let mins = (comps.hour ?? 12) * 60 + (comps.minute ?? 0)
        // 22:30 (1350) .. 06:30 (390)
        return mins >= 1350 || mins < 390
    }

    func applyPmset(effectiveProfile: String, force: Bool = false) {
        guard config.pmsetOptimized || force else { return }
        if !force && lastAppliedPmsetProfile == effectiveProfile { return }
        lastAppliedPmsetProfile = effectiveProfile
        let lpmBattery = (effectiveProfile == "saver") ? "1" : "0"
        _ = runCommand("/usr/bin/pmset", [
            "-b",
            "lowpowermode", lpmBattery,
            "powernap", "0",
            "tcpkeepalive", "0",
            "proximitywake", "0",
            "womp", "0",
            "ttyskeepawake", "0",
            "lessbright", "1",
            "halfdim", "1",
            "hibernatemode", "0",
            "standby", "1",
            "standbydelaylow", "60",
            "standbydelayhigh", "120",
            "displaysleep", effectiveProfile == "saver" ? "2" : "5",
            "sleep", effectiveProfile == "saver" ? "4" : "10",
            "disksleep", "5"
        ])
        _ = runCommand("/usr/bin/pmset", [
            "-c",
            "lowpowermode", "0",
            "powernap", "0",
            "womp", "0",
            "displaysleep", "10",
            "sleep", "15"
        ])
    }

    func reconcile(forcePmset: Bool = false) {
        let chgDiag = readSysctlString("kern.unixnu_charger_diag")
        var pct = -1
        var usbOnline = false
        for rawLine in chgDiag.split(separator: "\n") {
            let line = String(rawLine)
            if line.hasPrefix("battery:") {
                let kv = parseKV(String(line.dropFirst("battery:".count)))
                pct = Int(kv["pct"] ?? "") ?? -1
            } else if line.hasPrefix("charger:") {
                let kv = parseKV(String(line.dropFirst("charger:".count)))
                usbOnline = (Int(kv["on"] ?? "") ?? 0) != 0
            }
        }

        // HyperOS Auto Battery Saver below threshold on battery, auto-restore on AC.
        if config.autoSaverPct > 0 && !usbOnline && pct > 0 && pct <= config.autoSaverPct {
            autoSaverEngaged = true
        } else if usbOnline || config.autoSaverPct == 0 || (pct > config.autoSaverPct + 3) {
            autoSaverEngaged = false
        }

        let effectiveProfile = autoSaverEngaged ? "saver" : config.profile
        let kernelMode: Int
        switch effectiveProfile {
        case "saver": kernelMode = 1
        case "performance": kernelMode = 2
        default: kernelMode = 0
        }
        _ = writeSysctlInt("kern.unixnu_power_mode", kernelMode)

        // Hardware panel refresh rate (auto-drop to 60 Hz when Auto Battery Saver engages).
        let wantHz = autoSaverEngaged ? 60 : config.panelHz
        _ = writeSysctlInt("kern.unixnu_panel_hz", wantHz)

        // Effective charge limit & speed: Bypass > Nighttime Smart Charging > User Limit/Speed.
        var wantLimit = config.chargeLimit
        var wantSpeed = config.chargeSpeed

        if config.chargeBypass {
            if bypassTargetPct == 0 && pct > 0 {
                bypassTargetPct = max(60, min(95, pct))
            }
            if bypassTargetPct >= 60 {
                wantLimit = bypassTargetPct
            }
        } else {
            bypassTargetPct = 0
            if config.nightCharge && isNightWindowNow() {
                if wantLimit == 0 || wantLimit > 80 {
                    wantLimit = 80
                }
                wantSpeed = 2 // Gentle overnight ~20W
            }
        }

        _ = writeSysctlInt("kern.unixnu_charge_limit", wantLimit)
        _ = writeSysctlInt("kern.unixnu_charge_speed", wantSpeed)
        applyPmset(effectiveProfile: effectiveProfile, force: forcePmset)
    }

    func handleRequest(_ data: Data) -> Data {
        guard let req = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let cmd = req["cmd"] as? String else {
            return (try? JSONSerialization.data(withJSONObject: ["ok": false, "error": "invalid json"])) ?? Data()
        }
        var result: [String: Any] = ["ok": true]
        stateQueue.sync {
            switch cmd {
            case "status":
                result["telemetry"] = collectTelemetry()
            case "set":
                var next = config
                if let v = req["profile"] as? String { next.profile = v }
                if let v = req["chargeLimit"] as? Int { next.chargeLimit = v }
                if let v = req["chargeBypass"] as? Bool {
                    next.chargeBypass = v
                    if !v { bypassTargetPct = 0 }
                }
                if let v = req["chargeSpeed"] as? Int { next.chargeSpeed = v }
                if let v = req["panelHz"] as? Int { next.panelHz = v }
                if let v = req["nightCharge"] as? Bool { next.nightCharge = v }
                if let v = req["autoSaverPct"] as? Int { next.autoSaverPct = v }
                if let v = req["pmsetOptimized"] as? Bool { next.pmsetOptimized = v }
                config = sanitize(next)
                saveConfig()
                reconcile(forcePmset: false)
                result["telemetry"] = collectTelemetry()
            case "optimize_pmset":
                config.pmsetOptimized = true
                saveConfig()
                reconcile(forcePmset: true)
                result["telemetry"] = collectTelemetry()
            default:
                result = ["ok": false, "error": "unknown command"]
            }
        }
        return (try? JSONSerialization.data(withJSONObject: result)) ?? Data()
    }

    func serve() {
        loadConfig()
        stateQueue.sync { reconcile(forcePmset: true) }

        // Lightweight 60-second background timer for Nighttime Charging, Bypass, and Auto Saver.
        let timer = DispatchSource.makeTimerSource(queue: stateQueue)
        timer.schedule(deadline: .now() + 60, repeating: 60, leeway: .seconds(15))
        timer.setEventHandler { [weak self] in
            self?.reconcile(forcePmset: false)
        }
        timer.resume()
        self.bgTimer = timer

        unlink(socketPath)
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { exit(1) }

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let pathBytes = socketPath.utf8CString
        withUnsafeMutableBytes(of: &addr.sun_path) { raw in
            for i in 0..<min(pathBytes.count, raw.count - 1) {
                raw[i] = UInt8(bitPattern: pathBytes[i])
            }
        }
        let bindRes = withUnsafePointer(to: &addr) { ptr -> Int32 in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                bind(fd, sa, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard bindRes == 0 else { close(fd); exit(1) }
        chmod(socketPath, 0o666)
        guard listen(fd, 8) == 0 else { close(fd); exit(1) }

        while true {
            let client = accept(fd, nil, nil)
            if client < 0 { usleep(100_000); continue }
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                defer { close(client) }
                var peerUid: uid_t = 0
                var peerGid: gid_t = 0
                guard getpeereid(client, &peerUid, &peerGid) == 0,
                      (peerUid == 0 || (peerUid >= 500 && peerUid < 65534)) else {
                    return
                }
                var tv = timeval(tv_sec: 2, tv_usec: 0)
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
                var buf = [UInt8](repeating: 0, count: 8192)
                let n = read(client, &buf, buf.count)
                guard n > 0, let self = self else { return }
                let resp = self.handleRequest(Data(buf[0..<n]))
                resp.withUnsafeBytes { raw in
                    if let base = raw.baseAddress {
                        _ = write(client, base, raw.count)
                    }
                }
            }
        }
    }
}

guard geteuid() == 0 else {
    fputs("sheng-power-daemon requires root\n", stderr)
    exit(1)
}
ShengPowerDaemon().serve()
