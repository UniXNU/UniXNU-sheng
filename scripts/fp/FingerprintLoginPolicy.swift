// SPDX-License-Identifier: BSD-2-Clause-Patent
// Change only the screensaver right. Initial login mechanisms remain intact.
import Foundation
import Darwin

enum LoginPolicyAction: String {
    case enable = "--enable"
    case disable = "--disable"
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
    static let right = "system.login.screensaver"
    static let fingerprint = "org.unixnu.sheng-fingerprint.unlock"
    static let fallback = "org.unixnu.sheng-fingerprint.password-fallback"
    static let stockRuleName = "use-login-window-ui"
    static let defaultBackupURL = URL(fileURLWithPath: "/var/db/sheng-fp/screensaver-original.plist")
    static let maxBackupBytes: off_t = 65536

    // Stock macOS system.login.screensaver policy (matches /System/Library/Security/authorization.plist).
    static let stockScreensaverRule: [String: Any] = [
        "class": "rule",
        "comment": "The owner or any administrator can unlock the screensaver, set rule to \"authenticate-session-owner-or-admin\" to enable SecurityAgent.",
        "rule": [stockRuleName],
        "version": 1,
    ]

    let store: AuthorizationDBStore
    let backupURL: URL
    let expectedOwnerUID: uid_t

    init(
        store: AuthorizationDBStore = SecurityAuthorizationDBStore(),
        backupURL: URL = FingerprintLoginPolicy.defaultBackupURL,
        expectedOwnerUID: uid_t = 0
    ) {
        self.store = store
        self.backupURL = backupURL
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

    static func isOurPolicy(_ policy: [String: Any]) -> Bool {
        guard policy["class"] as? String == "rule" else { return false }
        let names = ruleNames(in: policy)
        if names == [fingerprint, fallback] && kOfN(in: policy) == 1 { return true }
        return names.contains(fingerprint)
    }

    static func isStockPolicy(_ policy: [String: Any]) -> Bool {
        policy["class"] as? String == "rule"
            && ruleNames(in: policy) == [stockRuleName]
    }

    static func normalizedStockPolicy(_ policy: [String: Any]) -> [String: Any] {
        var copy = policy
        copy["rule"] = [stockRuleName]
        return copy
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
        guard Self.isStockPolicy(dict) else {
            return .corruptRegular("Backup plist does not represent stock screensaver policy")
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
        if let fb = try? store.read(right: Self.fallback), Self.isStockPolicy(fb) {
            return (Self.normalizedStockPolicy(fb), .restoredFromFallback)
        }
        return (Self.stockScreensaverRule, .restoredStockDefault)
    }

    @discardableResult
    func run(_ action: LoginPolicyAction, log: ((String) -> Void)? = nil) throws -> PolicyOutcome {
        let current = try store.read(right: Self.right)
        let ours = Self.isOurPolicy(current)

        switch action {
        case .disable:
            guard ours else {
                // Already stock: clean up any stale safe regular backup left by older --disable runs.
                // Custom third-party rules are never modified and their directory state is left untouched.
                if Self.isStockPolicy(current) {
                    removeSafeRegularBackup()
                }
                return .unchanged
            }

            switch inspectBackup() {
            case .valid(let original):
                try store.write(right: Self.right, value: Self.normalizedStockPolicy(original))
                removeSafeRegularBackup()
                return .restoredFromBackup
            case .missing:
                let (policy, outcome) = fallbackOrStockPolicy()
                try store.write(right: Self.right, value: policy)
                log?("Screensaver backup missing; restored stock screensaver policy")
                return outcome
            case .corruptRegular(let reason):
                let (policy, outcome) = fallbackOrStockPolicy()
                try store.write(right: Self.right, value: policy)
                removeSafeRegularBackup()
                log?("Screensaver backup invalid (\(reason)); restored stock screensaver policy")
                return outcome
            case .unsafe(let reason):
                let (policy, outcome) = fallbackOrStockPolicy()
                try store.write(right: Self.right, value: policy)
                log?("Screensaver backup unsafe (\(reason)); restored stock screensaver policy without reading backup")
                return outcome
            }

        case .enable:
            let securityAgentFallback: [String: Any] = [
                "class": "rule",
                "rule": ["authenticate-session-owner-or-admin"],
                "version": 1,
            ]
            if ours {
                if let fb = try? store.read(right: Self.fallback), Self.isStockPolicy(fb) {
                    try store.write(right: Self.fallback, value: securityAgentFallback)
                    return .enabled
                }
                return .unchanged
            }
            // Preserve custom/managed policies: only migrate the observed stock rule.
            guard Self.isStockPolicy(current) else {
                throw LoginPolicyError.message("Custom screensaver policy retained; no automatic change")
            }
            var existing = stat()
            if lstat(backupURL.path, &existing) == 0 {
                throw LoginPolicyError.message("Existing backup with a different active policy; review before migration")
            }
            let original = try PropertyListSerialization.data(fromPropertyList: current, format: .xml, options: 0)
            try writeBackupAtomically(original)
            do {
                try store.write(right: Self.fallback, value: securityAgentFallback)
                try store.write(right: Self.fingerprint, value: [
                    "class": "evaluate-mechanisms",
                    "mechanisms": ["ShengFingerprint:unlock,privileged"],
                    "shared": false,
                    "tries": 1,
                ])
                try store.write(right: Self.right, value: [
                    "class": "rule",
                    "rule": [Self.fingerprint, Self.fallback],
                    "k-of-n": 1,
                    "shared": false,
                    "comment": "Sheng fingerprint or SecurityAgent password fallback",
                ])
            } catch {
                removeSafeRegularBackup()
                throw error
            }
            return .enabled
        }
    }
}

enum FingerprintLoginPolicyCLI {
    static func fail(_ text: String) -> Never {
        FileHandle.standardError.write(Data((text + "\n").utf8))
        exit(1)
    }

    static func main() {
        guard geteuid() == 0, CommandLine.arguments.count == 2 else {
            fail("Root and --enable/--disable required")
        }
        guard let action = LoginPolicyAction(rawValue: CommandLine.arguments[1]) else {
            fail("Unknown action")
        }
        do {
            let policy = FingerprintLoginPolicy()
            let outcome = try policy.run(action) { note in
                FileHandle.standardError.write(Data((note + "\n").utf8))
            }
            if outcome == .enabled {
                print("Screensaver fingerprint policy configured; original password rule retained")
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
