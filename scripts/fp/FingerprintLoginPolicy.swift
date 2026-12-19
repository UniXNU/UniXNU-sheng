// SPDX-License-Identifier: BSD-2-Clause-Patent
// Manage screensaver and system.privilege.admin authorizationdb rules safely.
// Initial console login mechanisms (system.login.console) remain untouched.
import Foundation
import Darwin

enum LoginPolicyAction: String {
    case enable = "--enable"
    case disable = "--disable"
    case enableScreensaver = "--enable-screensaver"
    case disableScreensaver = "--disable-screensaver"
    case enableAdmin = "--enable-admin"
    case disableAdmin = "--disable-admin"
}

enum PolicyTarget {
    case screensaver
    case admin

    var right: String {
        switch self {
        case .screensaver: return "system.login.screensaver"
        case .admin: return "system.privilege.admin"
        }
    }

    var fingerprintRight: String {
        switch self {
        case .screensaver: return "org.unixnu.sheng-fingerprint.unlock"
        case .admin: return "org.unixnu.sheng-fingerprint.admin"
        }
    }

    var fallbackRight: String {
        switch self {
        case .screensaver: return "org.unixnu.sheng-fingerprint.password-fallback"
        case .admin: return "org.unixnu.sheng-fingerprint.admin-fallback"
        }
    }

    var mechanisms: [String] {
        switch self {
        case .screensaver: return ["ShengFingerprint:unlock-ui", "ShengFingerprint:unlock,privileged"]
        case .admin: return ["ShengFingerprint:admin-ui", "ShengFingerprint:admin,privileged"]
        }
    }

    var defaultBackupURL: URL {
        switch self {
        case .screensaver: return URL(fileURLWithPath: "/var/db/sheng-fp/screensaver-original.plist")
        case .admin: return URL(fileURLWithPath: "/var/db/sheng-fp/admin-original.plist")
        }
    }

    var label: String {
        switch self {
        case .screensaver: return "Screensaver"
        case .admin: return "Admin"
        }
    }
}

enum LoginPolicyError: Error, LocalizedError {
    case message(String)
    var errorDescription: String? {
        switch self {
        case .message(let text): return text
        }
    }
}

protocol AuthorizationDBStore {
    func read(right: String) throws -> [String: Any]
    func write(right: String, value: [String: Any]) throws
}

struct SecurityAuthorizationDBStore: AuthorizationDBStore {
    private func runSecurity(_ args: [String], input: Data? = nil) throws -> Data {
        let p = Process(), out = Pipe(), err = Pipe(), stdin = Pipe()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/security")
        p.arguments = ["authorizationdb"] + args
        p.standardOutput = out
        p.standardError = err
        if input != nil { p.standardInput = stdin }
        try p.run()
        if let data = input {
            try stdin.fileHandleForWriting.write(contentsOf: data)
            try stdin.fileHandleForWriting.close()
        }
        let data = out.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        let errData = err.fileHandleForReading.readDataToEndOfFile()
        guard p.terminationStatus == 0 else {
            let detail = String(decoding: errData, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            if detail.isEmpty {
                throw LoginPolicyError.message("security authorizationdb \(args.joined(separator: " ")) failed with status \(p.terminationStatus)")
            }
            throw LoginPolicyError.message("security authorizationdb \(args.joined(separator: " ")) failed (\(p.terminationStatus)): \(detail)")
        }
        return data
    }

    func read(right: String) throws -> [String: Any] {
        let raw = try runSecurity(["read", right])
        guard let plist = try PropertyListSerialization.propertyList(from: raw, format: nil) as? [String: Any] else {
            throw LoginPolicyError.message("Unexpected authorizationdb format for \(right)")
        }
        return plist
    }

    func write(right: String, value: [String: Any]) throws {
        let xml = try PropertyListSerialization.data(fromPropertyList: value, format: .xml, options: 0)
        _ = try runSecurity(["write", right], input: xml)
    }
}

enum BackupLoadResult {
    case valid([String: Any])
    case missing
    case corruptRegular(String)
    case unsafe(String)
}

enum PolicyOutcome: Equatable {
    case unchanged
    case enabled
    case restoredFromBackup
    case restoredFromFallback
    case restoredStockDefault
}

struct FingerprintLoginPolicy {
    static let right = PolicyTarget.screensaver.right
    static let fingerprint = PolicyTarget.screensaver.fingerprintRight
    static let fallback = PolicyTarget.screensaver.fallbackRight
    static let adminRight = PolicyTarget.admin.right
    static let adminFingerprint = PolicyTarget.admin.fingerprintRight
    static let adminFallback = PolicyTarget.admin.fallbackRight
    static let stockRuleName = "use-login-window-ui"
    static let defaultBackupURL = PolicyTarget.screensaver.defaultBackupURL
    static let defaultAdminBackupURL = PolicyTarget.admin.defaultBackupURL
    static let maxBackupBytes: off_t = 65536

    // Stock macOS system.login.screensaver policy.
    static let stockScreensaverRule: [String: Any] = [
        "class": "rule",
        "comment": "The owner or any administrator can unlock the screensaver, set rule to \"authenticate-session-owner-or-admin\" to enable SecurityAgent.",
        "rule": [stockRuleName],
        "version": 1,
    ]

    // Stock macOS system.privilege.admin policy.
    static let stockAdminRule: [String: Any] = [
        "allow-root": true,
        "authenticate-user": true,
        "class": "user",
        "comment": "Used by AuthorizationExecuteWithPrivileges(...).",
        "group": "admin",
        "session-owner": false,
        "shared": false,
        "timeout": 300,
        "tries": 10000,
        "version": 0,
    ]

    let store: AuthorizationDBStore
    let target: PolicyTarget
    let backupURL: URL
    let expectedOwnerUID: uid_t

    init(
        store: AuthorizationDBStore = SecurityAuthorizationDBStore(),
        target: PolicyTarget = .screensaver,
        backupURL: URL? = nil,
        expectedOwnerUID: uid_t = 0
    ) {
        self.store = store
        self.target = target
        self.backupURL = backupURL ?? target.defaultBackupURL
        self.expectedOwnerUID = expectedOwnerUID
    }

    static func ruleNames(in policy: [String: Any]) -> [String] {
        if let list = policy["rule"] as? [String] { return list }
        if let single = policy["rule"] as? String { return [single] }
        return []
    }

    static func kOfN(in policy: [String: Any]) -> Int? {
        if let n = policy["k-of-n"] as? Int { return n }
        if let n = policy["k-of-n"] as? NSNumber { return n.intValue }
        return nil
    }

    static func boolValue(_ raw: Any?) -> Bool? {
        if let b = raw as? Bool { return b }
        if let n = raw as? NSNumber { return n.boolValue }
        return nil
    }

    static func isOurPolicy(_ policy: [String: Any], target: PolicyTarget = .screensaver) -> Bool {
        policy["class"] as? String == "rule"
            && ruleNames(in: policy) == [target.fingerprintRight, target.fallbackRight]
            && kOfN(in: policy) == 1
    }

    static func isStockPolicy(_ policy: [String: Any], target: PolicyTarget = .screensaver) -> Bool {
        switch target {
        case .screensaver:
            return policy["class"] as? String == "rule"
                && ruleNames(in: policy) == [stockRuleName]
        case .admin:
            return policy["class"] as? String == "user"
                && policy["group"] as? String == "admin"
                && boolValue(policy["authenticate-user"]) == true
                && policy["rule"] == nil
                && policy["mechanisms"] == nil
        }
    }

    static func normalizedStockPolicy(_ policy: [String: Any], target: PolicyTarget = .screensaver) -> [String: Any] {
        var copy = policy
        switch target {
        case .screensaver:
            copy["rule"] = [stockRuleName]
        case .admin:
            break
        }
        return copy
    }

    static func factoryStockRule(for target: PolicyTarget) -> [String: Any] {
        switch target {
        case .screensaver: return stockScreensaverRule
        case .admin: return stockAdminRule
        }
    }

    private func isSafeRegularMetadata(_ st: stat) -> Bool {
        (st.st_mode & S_IFMT) == S_IFREG
            && st.st_uid == expectedOwnerUID
            && (st.st_mode & 0o077) == 0
            && st.st_nlink == 1
    }

    func inspectBackup() -> BackupLoadResult {
        let fd = open(backupURL.path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)
        if fd < 0 {
            let err = errno
            if err == ENOENT { return .missing }
            if err == ELOOP { return .unsafe("Backup path is a symlink") }
            return .unsafe("Cannot open backup (errno \(err))")
        }
        defer { close(fd) }

        var st = stat()
        guard fstat(fd, &st) == 0 else { return .unsafe("fstat failed on backup") }
        guard isSafeRegularMetadata(st) else { return .unsafe("Unsafe backup metadata") }
        guard st.st_size > 0 && st.st_size <= Self.maxBackupBytes else {
            return .corruptRegular("Invalid backup size (\(st.st_size))")
        }

        var data = Data()
        data.reserveCapacity(Int(st.st_size))
        var buf = [UInt8](repeating: 0, count: 4096)
        while true {
            let n = read(fd, &buf, buf.count)
            if n > 0 {
                data.append(buf, count: n)
                if off_t(data.count) > Self.maxBackupBytes {
                    return .corruptRegular("Backup exceeded maximum size")
                }
            } else if n == 0 {
                break
            } else if errno == EINTR {
                continue
            } else {
                return .corruptRegular("Read error on backup (errno \(errno))")
            }
        }

        guard let parsed = try? PropertyListSerialization.propertyList(from: data, format: nil),
              let dict = parsed as? [String: Any] else {
            return .corruptRegular("Backup plist is malformed or not a dictionary")
        }
        guard Self.isStockPolicy(dict, target: target) else {
            return .corruptRegular("Backup plist does not represent stock \(target.label.lowercased()) policy")
        }
        return .valid(dict)
    }

    private func removeSafeRegularBackup() {
        var st = stat()
        guard lstat(backupURL.path, &st) == 0, isSafeRegularMetadata(st) else { return }
        _ = unlink(backupURL.path)
    }

    private func writeBackupAtomically(_ data: Data) throws {
        let fd = open(backupURL.path, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0o600)
        guard fd >= 0 else {
            let err = errno
            if err == EEXIST {
                throw LoginPolicyError.message("Existing backup with a different active policy; review before migration")
            }
            throw LoginPolicyError.message("Failed creating backup (errno \(err))")
        }
        var closed = false
        defer { if !closed { close(fd) } }
        let wrote: Bool = data.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return data.isEmpty }
            var offset = 0
            while offset < data.count {
                let n = Darwin.write(fd, base.advanced(by: offset), data.count - offset)
                if n > 0 {
                    offset += n
                } else if n < 0 && errno == EINTR {
                    continue
                } else {
                    return false
                }
            }
            return true
        }
        guard wrote, fchmod(fd, 0o600) == 0 else {
            close(fd)
            closed = true
            _ = unlink(backupURL.path)
            throw LoginPolicyError.message("Failed writing backup plist")
        }
        close(fd)
        closed = true
    }

    private func fallbackOrStockPolicy() -> ([String: Any], PolicyOutcome) {
        if let fb = try? store.read(right: target.fallbackRight), Self.isStockPolicy(fb, target: target) {
            return (Self.normalizedStockPolicy(fb, target: target), .restoredFromFallback)
        }
        return (Self.factoryStockRule(for: target), .restoredStockDefault)
    }

    private func isEnableAction(_ action: LoginPolicyAction) -> Bool {
        switch action {
        case .enable, .enableScreensaver, .enableAdmin: return true
        case .disable, .disableScreensaver, .disableAdmin: return false
        }
    }

    @discardableResult
    func run(_ action: LoginPolicyAction, log: ((String) -> Void)? = nil) throws -> PolicyOutcome {
        let current = try store.read(right: target.right)
        let ours = Self.isOurPolicy(current, target: target)
        let enable = isEnableAction(action)

        if !enable {
            guard ours else {
                if Self.isStockPolicy(current, target: target) {
                    removeSafeRegularBackup()
                }
                return .unchanged
            }

            switch inspectBackup() {
            case .valid(let original):
                try store.write(right: target.right, value: Self.normalizedStockPolicy(original, target: target))
                removeSafeRegularBackup()
                return .restoredFromBackup
            case .missing:
                let (policy, outcome) = fallbackOrStockPolicy()
                try store.write(right: target.right, value: policy)
                log?("\(target.label) backup missing; restored stock \(target.label.lowercased()) policy")
                return outcome
            case .corruptRegular(let reason):
                let (policy, outcome) = fallbackOrStockPolicy()
                try store.write(right: target.right, value: policy)
                removeSafeRegularBackup()
                log?("\(target.label) backup invalid (\(reason)); restored stock \(target.label.lowercased()) policy")
                return outcome
            case .unsafe(let reason):
                let (policy, outcome) = fallbackOrStockPolicy()
                try store.write(right: target.right, value: policy)
                log?("\(target.label) backup unsafe (\(reason)); restored stock \(target.label.lowercased()) policy without reading backup")
                return outcome
            }
        }

        if ours {
            // Refresh mechanism list in-place so upgrading from headless unlock -> unlock-ui + unlock stays atomic.
            let desiredMech: [String: Any] = [
                "class": "evaluate-mechanisms",
                "mechanisms": target.mechanisms,
                "shared": false,
                "tries": 1,
            ]
            let existing = try? store.read(right: target.fingerprintRight)
            if (existing?["mechanisms"] as? [String]) != target.mechanisms {
                try store.write(right: target.fingerprintRight, value: desiredMech)
            }
            return .unchanged
        }

        // Preserve custom/managed policies: only migrate the observed stock rule.
        guard Self.isStockPolicy(current, target: target) else {
            throw LoginPolicyError.message("Custom \(target.label.lowercased()) policy retained; no automatic change")
        }
        var existing = stat()
        if lstat(backupURL.path, &existing) == 0 {
            throw LoginPolicyError.message("Existing backup with a different active policy; review before migration")
        }
        let original = try PropertyListSerialization.data(fromPropertyList: current, format: .xml, options: 0)
        try writeBackupAtomically(original)
        do {
            try store.write(right: target.fallbackRight, value: current)
            try store.write(right: target.fingerprintRight, value: [
                "class": "evaluate-mechanisms",
                "mechanisms": target.mechanisms,
                "shared": false,
                "tries": 1,
            ])
            var ruleDict: [String: Any] = [
                "class": "rule",
                "rule": [target.fingerprintRight, target.fallbackRight],
                "k-of-n": 1,
                "shared": false,
                "comment": "Sheng fingerprint or preserved original \(target.label.lowercased()) policy",
            ]
            if target == .admin {
                ruleDict["allow-root"] = true
                if let timeout = current["timeout"] { ruleDict["timeout"] = timeout }
            }
            try store.write(right: target.right, value: ruleDict)
        } catch {
            removeSafeRegularBackup()
            throw error
        }
        return .enabled
    }
}

enum FingerprintLoginPolicyCLI {
    static func fail(_ text: String) -> Never {
        FileHandle.standardError.write(Data((text + "\n").utf8))
        exit(1)
    }

    static func main() {
        guard geteuid() == 0, CommandLine.arguments.count == 2 else {
            fail("Root and --enable[-screensaver]|--disable[-screensaver]|--enable-admin|--disable-admin required")
        }
        guard let action = LoginPolicyAction(rawValue: CommandLine.arguments[1]) else {
            fail("Unknown action")
        }
        let target: PolicyTarget = (action == .enableAdmin || action == .disableAdmin) ? .admin : .screensaver
        do {
            let policy = FingerprintLoginPolicy(target: target)
            let outcome = try policy.run(action) { note in
                FileHandle.standardError.write(Data((note + "\n").utf8))
            }
            if outcome == .enabled {
                print("\(target.label) fingerprint policy configured; original password rule retained")
            }
            exit(0)
        } catch {
            fail(error.localizedDescription)
        }
    }
}

#if SHENG_FP_LOGIN_POLICY_TEST
runFingerprintLoginPolicyHostTests()
#else
FingerprintLoginPolicyCLI.main()
#endif
