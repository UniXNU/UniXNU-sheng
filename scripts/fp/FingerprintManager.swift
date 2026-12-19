// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin

let fm = FileManager.default
let db = URL(fileURLWithPath: "/var/db/sheng-fp")
let helperDir = "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint"
let cliPath = "\(helperDir)/sheng-fp-cli"
let policyPath = "\(helperDir)/sheng-fp-login-policy"
let ticketDir = "/var/run/sheng-fp-tickets"

// Track active CLI child so SIGTERM (from auth-cancel) kills sheng-fp-cli immediately
// and releases the kernel control socket so kern.unixnu_fp_power=1 cuts ldob9 at once.
var gActiveChildPid: pid_t = 0
func handleTerminateSignal(_ sig: Int32) {
    let child = gActiveChildPid
    if child > 0 {
        _ = kill(child, SIGTERM)
        usleep(50000)
        _ = kill(child, SIGKILL)
    }
    _exit(128 + sig)
}

func fail(_ text: String) -> Never {
    FileHandle.standardError.write(Data((text + "\n").utf8))
    exit(1)
}

func secureRegular(_ path: String, maxModeMask: mode_t = 0o022) throws {
    var st = stat()
    guard lstat(path, &st) == 0,
          (st.st_mode & S_IFMT) == S_IFREG,
          st.st_uid == 0,
          (st.st_mode & maxModeMask) == 0,
          st.st_nlink == 1 else {
        fail("Unsafe installed file: \(path)")
    }
}

func isSafeMarker(_ path: String, modeMask: mode_t = 0o022) -> Bool {
    var st = stat()
    guard lstat(path, &st) == 0 else { return false }
    return (st.st_mode & S_IFMT) == S_IFREG && st.st_uid == 0 && (st.st_mode & modeMask) == 0 && st.st_nlink == 1
}

func pathExistsAny(_ path: String) -> Bool {
    var st = stat()
    return lstat(path, &st) == 0
}

func removeSafeRegularIfPresent(_ path: String) {
    if isSafeMarker(path, modeMask: 0o077) || isSafeMarker(path, modeMask: 0o022) {
        _ = unlink(path)
    }
}

func save(_ url: URL, _ data: Data, _ mode: Int = 0o600) throws {
    try data.write(to: url, options: .atomic)
    try fm.setAttributes([.posixPermissions: mode], ofItemAtPath: url.path)
}

func json(_ value: Any) throws -> Data {
    try JSONSerialization.data(withJSONObject: value, options: [.sortedKeys])
}

func monotonicMs() -> UInt64 {
    var ts = timespec()
    guard clock_gettime(CLOCK_MONOTONIC, &ts) == 0 else { return 0 }
    return UInt64(ts.tv_sec) * 1000 &+ UInt64(ts.tv_nsec) / 1_000_000
}

func readOwnerUID() throws -> UInt32 {
    try secureRegular(db.appendingPathComponent("owner_uid").path, maxModeMask: 0o077)
    let raw = try String(contentsOf: db.appendingPathComponent("owner_uid"), encoding: .utf8)
        .trimmingCharacters(in: .whitespacesAndNewlines)
    guard let owner = UInt32(raw), owner >= 500, owner < 65534 else {
        fail("Invalid owner_uid record")
    }
    return owner
}

func policyMarkerActive(enabledFile: String, disabledFile: String) -> Bool {
    let enPath = db.appendingPathComponent(enabledFile).path
    let disPath = db.appendingPathComponent(disabledFile).path
    return isSafeMarker(enPath) && !pathExistsAny(disPath)
}

func acquireOperationLock() -> Int32 {
    let fd = open("/var/run/sheng-fp-manager.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0o600)
    var metadata = stat()
    guard fd >= 0, fstat(fd, &metadata) == 0,
          metadata.st_uid == 0, (metadata.st_mode & 0o022) == 0,
          (metadata.st_mode & S_IFMT) == S_IFREG, metadata.st_nlink == 1,
          flock(fd, LOCK_EX | LOCK_NB) == 0 else {
        if fd >= 0 { close(fd) }
        fail("指纹服务忙，请稍后再试")
    }
    return fd
}

func runLoginPolicy(_ flag: String) throws {
    try secureRegular(policyPath)
    let p = Process(), pipe = Pipe()
    p.executableURL = URL(fileURLWithPath: policyPath)
    p.arguments = [flag]
    p.standardOutput = pipe
    p.standardError = pipe
    try p.run()
    let data = pipe.fileHandleForReading.readDataToEndOfFile()
    p.waitUntilExit()
    guard p.terminationStatus == 0 else {
        let msg = String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
        fail(msg.isEmpty ? "授权策略更新失败" : msg)
    }
}

func ensureTicketDir() throws {
    var st = stat()
    if lstat(ticketDir, &st) != 0 {
        guard mkdir(ticketDir, 0o700) == 0 else { fail("Cannot create ticket directory") }
        guard chmod(ticketDir, 0o700) == 0 else { fail("Cannot secure ticket directory") }
    } else {
        guard (st.st_mode & S_IFMT) == S_IFDIR, st.st_uid == 0, (st.st_mode & 0o077) == 0 else {
            fail("Unsafe ticket directory")
        }
    }
}

func sweepExpiredTickets(nowMs: UInt64) {
    guard let entries = try? fm.contentsOfDirectory(atPath: ticketDir) else { return }
    for name in entries where name.hasSuffix(".ticket") {
        let path = "\(ticketDir)/\(name)"
        var st = stat()
        guard lstat(path, &st) == 0, (st.st_mode & S_IFMT) == S_IFREG, st.st_uid == 0 else { continue }
        if let text = try? String(contentsOfFile: path, encoding: .utf8),
           let line = text.split(separator: "\n").first(where: { $0.hasPrefix("expires_mono_ms=") }),
           let exp = UInt64(line.dropFirst("expires_mono_ms=".count)),
           nowMs <= exp {
            continue
        }
        _ = unlink(path)
    }
}

func mintTicket(mode: String, ownerUID: UInt32) throws -> String {
    try ensureTicketDir()
    let now = monotonicMs()
    guard now > 0 else { fail("Monotonic clock unavailable") }
    sweepExpiredTickets(nowMs: now)

    var bytes = [UInt8](repeating: 0, count: 16)
    arc4random_buf(&bytes, bytes.count)
    let nonce = bytes.map { String(format: "%02x", $0) }.joined()
    let path = "\(ticketDir)/\(nonce).ticket"
    let payload = "mode=\(mode)\nowner=\(ownerUID)\nexpires_mono_ms=\(now + 8000)\n"

    let fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0o600)
    guard fd >= 0 else { fail("Failed creating auth ticket") }
    let data = Data(payload.utf8)
    let ok: Bool = data.withUnsafeBytes { raw in
        guard let base = raw.baseAddress else { return false }
        return Darwin.write(fd, base, data.count) == data.count
    }
    let modeOk = fchmod(fd, 0o600) == 0
    close(fd)
    guard ok && modeOk else {
        _ = unlink(path)
        fail("Failed writing auth ticket")
    }
    return nonce
}

func handleAuthIdentify(mode: String) throws -> Never {
    signal(SIGTERM, handleTerminateSignal)
    signal(SIGINT, handleTerminateSignal)

    guard mode == "unlock" || mode == "admin" else { fail("Invalid auth mode") }
    let ownerUID = try readOwnerUID()

    var consoleSt = stat()
    guard stat("/dev/console", &consoleSt) == 0, consoleSt.st_uid == ownerUID else {
        fail("Console owner mismatch")
    }
    let enabledFile = (mode == "unlock") ? "screensaver_enabled" : "admin_enabled"
    let disabledFile = (mode == "unlock") ? "lockscreen_disabled" : "admin_disabled"
    guard policyMarkerActive(enabledFile: enabledFile, disabledFile: disabledFile) else {
        fail("Fingerprint policy disabled")
    }
    var dbSt = stat()
    let dbBinPath = db.appendingPathComponent("db.bin").path
    guard lstat(dbBinPath, &dbSt) == 0,
          (dbSt.st_mode & S_IFMT) == S_IFREG, dbSt.st_uid == 0,
          (dbSt.st_mode & 0o077) == 0, dbSt.st_nlink == 1, dbSt.st_size > 0 else {
        fail("No enrolled fingerprints")
    }

    let opLock = acquireOperationLock()
    defer { close(opLock) }

    try secureRegular(cliPath)
    let proc = Process(), pipe = Pipe()
    proc.executableURL = URL(fileURLWithPath: cliPath)
    proc.arguments = ["identify", "25000"]
    proc.standardOutput = pipe
    proc.standardError = pipe
    try proc.run()
    gActiveChildPid = proc.processIdentifier
    _ = pipe.fileHandleForReading.readDataToEndOfFile()
    proc.waitUntilExit()
    gActiveChildPid = 0

    guard proc.terminationStatus == 0 else {
        fail("指纹未匹配或已超时")
    }
    // Re-verify console owner and policy right before issuing single-use ticket.
    guard stat("/dev/console", &consoleSt) == 0, consoleSt.st_uid == ownerUID,
          policyMarkerActive(enabledFile: enabledFile, disabledFile: disabledFile) else {
        fail("Session state changed")
    }
    let nonce = try mintTicket(mode: mode, ownerUID: ownerUID)
    FileHandle.standardOutput.write(try json(["ticket": nonce]))
    exit(0)
}

if CommandLine.arguments == [CommandLine.arguments[0], "--daemon"] {
    do { try fpServe() } catch { fail(error.localizedDescription) }
}

var args = Array(CommandLine.arguments.dropFirst())
guard geteuid() == 0, args.count >= 4 else { fail("Administrator authorization required") }
let action = args.removeFirst()
func value(_ key: String) -> String? {
    guard let i = args.firstIndex(of: key), i + 1 < args.count else { return nil }
    return args[i + 1]
}

if action == "auth-identify" {
    guard args.contains("--auth-client"),
          let req = value("--request"), UUID(uuidString: req) != nil,
          let mode = value("--mode") else { fail("Invalid auth request") }
    do { try handleAuthIdentify(mode: mode) } catch { fail(error.localizedDescription) }
}

guard let uidText = value("--uid"), let uid = UInt32(uidText),
      let request = value("--request"), UUID(uuidString: request) != nil else { fail("Invalid request") }
guard fpUserActions.contains(action) else { fail("Invalid action") }

do {
    let ownerUID = try readOwnerUID()
    guard ownerUID == uid else { fail("此指纹数据库属于其他本地账户") }

    let operationLock = acquireOperationLock()
    defer { close(operationLock) }

    let progress = URL(fileURLWithPath: "/var/run/sheng-fp-ui-\(uid).json")
    func update(_ text: String, _ amount: Double = 0) throws {
        try save(progress, json(["request": request, "text": text, "progress": amount, "updated": ProcessInfo.processInfo.systemUptime]), 0o644)
    }

    func runCLI(_ arguments: [String]) throws -> String {
        try secureRegular(cliPath)
        try update(arguments.first == "enroll" ? "请按下并抬起侧边指纹键，逐步变换角度" : "正在处理…")
        let process = Process(), pipe = Pipe()
        process.executableURL = URL(fileURLWithPath: cliPath)
        process.arguments = arguments
        process.standardOutput = pipe
        process.standardError = pipe
        try process.run()
        var all = "", pending = "", amount: Double = 0
        while true {
            let data = pipe.fileHandleForReading.availableData
            if data.isEmpty { break }
            let text = String(decoding: data, as: UTF8.self)
            all += text
            pending += text
            if all.utf8.count > 65536 { all = String(all.suffix(32768)) }
            while let end = pending.firstIndex(of: "\n") {
                let line = String(pending[..<end])
                pending = String(pending[pending.index(after: end)...])
                if line.contains("activity=") {
                    try update(line.contains("activity=lift") ? "请再次按下手指，逐步变换角度" : "已检测到触摸，正在采样…", amount)
                }
                if let range = line.range(of: "remaining="),
                   let count = Int(line[range.upperBound...].prefix(while: { $0.isNumber })) {
                    amount = max(0, min(1, Double(25 - count) / 25))
                    try update("请抬起手指，换角度再次按下", amount)
                }
            }
        }
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            let errors = all.split(separator: "\n").filter {
                let s = $0.lowercased()
                return ["failed", "error", "unexpected", "busy", "timeout", "did not complete"].contains(where: { s.contains($0) })
            }
            fail(errors.suffix(3).joined(separator: "\n").isEmpty ? "指纹操作失败或超时" : errors.suffix(3).joined(separator: "\n"))
        }
        return all
    }

    let namesURL = db.appendingPathComponent("names.json")
    var names = [String: String]()
    if fm.fileExists(atPath: namesURL.path) {
        try secureRegular(namesURL.path)
        names = (try JSONSerialization.jsonObject(with: Data(contentsOf: namesURL))) as? [String: String] ?? [:]
    }

    var fid: String? = nil
    if ["delete", "rename"].contains(action) {
        guard let text = value("--fid"), let number = UInt32(text), number > 0 else { fail("请选择指纹") }
        fid = String(number)
    }

    if action == "enroll" {
        _ = try runCLI(["enroll"])
    } else if action == "delete", let fid = fid {
        _ = try runCLI(["delete", fid])
        names.removeValue(forKey: fid)
        try save(namesURL, json(names))
    } else if action == "rename", let fid = fid {
        guard let name = value("--name"), !name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
              name.count <= 80 else { fail("名称需为 1 至 80 个字符") }
        names[fid] = name
        try save(namesURL, json(names))
    }

    let listing = try runCLI(["list"])
    let re = try NSRegularExpression(pattern: "fid=([0-9]+)")
    let ids = re.matches(in: listing, range: NSRange(listing.startIndex..., in: listing)).compactMap { m -> String? in
        guard let r = Range(m.range(at: 1), in: listing) else { return nil }
        return String(listing[r])
    }

    // If user deleted their last fingerprint, safely disable both policies so auth never stalls.
    if ids.isEmpty && action == "delete" {
        removeSafeRegularIfPresent(db.appendingPathComponent("screensaver_enabled").path)
        removeSafeRegularIfPresent(db.appendingPathComponent("admin_enabled").path)
        try? runLoginPolicy("--disable-screensaver")
        try? runLoginPolicy("--disable-admin")
    }

    switch action {
    case "screensaver-enable":
        guard !ids.isEmpty else { fail("请先录入至少一枚指纹") }
        let enURL = db.appendingPathComponent("screensaver_enabled")
        removeSafeRegularIfPresent(db.appendingPathComponent("lockscreen_disabled").path)
        try save(enURL, Data("enabled\n".utf8), 0o600)
        do {
            try runLoginPolicy("--enable-screensaver")
        } catch {
            removeSafeRegularIfPresent(enURL.path)
            throw error
        }
    case "screensaver-disable":
        removeSafeRegularIfPresent(db.appendingPathComponent("screensaver_enabled").path)
        try runLoginPolicy("--disable-screensaver")
    case "admin-enable":
        guard !ids.isEmpty else { fail("请先录入至少一枚指纹") }
        let enURL = db.appendingPathComponent("admin_enabled")
        removeSafeRegularIfPresent(db.appendingPathComponent("admin_disabled").path)
        try save(enURL, Data("enabled\n".utf8), 0o600)
        do {
            try runLoginPolicy("--enable-admin")
        } catch {
            removeSafeRegularIfPresent(enURL.path)
            throw error
        }
    case "admin-disable":
        removeSafeRegularIfPresent(db.appendingPathComponent("admin_enabled").path)
        try runLoginPolicy("--disable-admin")
    default:
        break
    }

    let screensaverEnabled = policyMarkerActive(enabledFile: "screensaver_enabled", disabledFile: "lockscreen_disabled")
    let adminEnabled = policyMarkerActive(enabledFile: "admin_enabled", disabledFile: "admin_disabled")
    let result: [String: Any] = [
        "fingerprints": ids.enumerated().map { ["id": $0.element, "name": names[$0.element] ?? "指纹 \($0.offset + 1)"] },
        "screensaverEnabled": screensaverEnabled,
        "adminEnabled": adminEnabled,
    ]
    try update("完成", 1)
    FileHandle.standardOutput.write(try json(result))
} catch {
    fail(error.localizedDescription)
}
