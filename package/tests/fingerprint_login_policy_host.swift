// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin

final class MemoryAuthorizationDBStore: AuthorizationDBStore {
    var rights: [String: [String: Any]]
    var writeCount = 0
    var failWriteRight: String? = nil

    init(_ initial: [String: [String: Any]]) {
        self.rights = initial
    }

    func read(right: String) throws -> [String: Any] {
        guard let value = rights[right] else {
            throw LoginPolicyError.message("Missing right: \(right)")
        }
        return value
    }

    func write(right: String, value: [String: Any]) throws {
        if failWriteRight == right {
            throw LoginPolicyError.message("Injected write failure for \(right)")
        }
        writeCount += 1
        rights[right] = value
    }
}

private func assertTrue(_ cond: Bool, _ msg: String) {
    if !cond {
        FileHandle.standardError.write(Data(("FAIL: \(msg)\n").utf8))
        exit(1)
    }
}

private func makeTempDir() -> URL {
    let base = FileManager.default.temporaryDirectory
        .appendingPathComponent("fp-login-policy-test-\(UUID().uuidString)", isDirectory: true)
    do {
        try FileManager.default.createDirectory(at: base, withIntermediateDirectories: true)
        return base
    } catch {
        assertTrue(false, "Failed creating temp dir: \(error)")
        exit(1)
    }
}

private func writeRegularFile(_ url: URL, data: Data, mode: mode_t = 0o600) {
    let fd = open(url.path, O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, mode)
    assertTrue(fd >= 0, "open failed for \(url.path)")
    data.withUnsafeBytes { raw in
        if let base = raw.baseAddress, data.count > 0 {
            let n = Darwin.write(fd, base, data.count)
            assertTrue(n == data.count, "write failed for \(url.path)")
        }
    }
    assertTrue(fchmod(fd, mode) == 0, "fchmod failed for \(url.path)")
    close(fd)
}

private func plistData(_ obj: Any) -> Data {
    do {
        return try PropertyListSerialization.data(fromPropertyList: obj, format: .xml, options: 0)
    } catch {
        assertTrue(false, "plist serialization failed: \(error)")
        exit(1)
    }
}

private func pathExistsLstat(_ url: URL) -> Bool {
    var st = stat()
    return lstat(url.path, &st) == 0
}

private func sampleStockPolicy(tag: String = "original-stock") -> [String: Any] {
    [
        "class": "rule",
        "comment": "Stock screensaver (\(tag))",
        "created": 700000000.0,
        "modified": 700000100.0,
        "rule": ["use-login-window-ui"],
        "version": 1,
    ]
}

private func sampleOurPolicy() -> [String: Any] {
    [
        "class": "rule",
        "rule": [FingerprintLoginPolicy.fingerprint, FingerprintLoginPolicy.fallback],
        "k-of-n": 1,
        "shared": false,
        "comment": "Sheng fingerprint or preserved original password policy",
    ]
}

func runFingerprintLoginPolicyHostTests() {
    let uid = geteuid()
    assertTrue(uid != 0, "Host test must not run as root")

    // 1. Predicate checks (including String vs [String] rule and NSNumber k-of-n).
    assertTrue(FingerprintLoginPolicy.isStockPolicy(sampleStockPolicy()), "stock array rule recognized")
    assertTrue(FingerprintLoginPolicy.isStockPolicy(["class": "rule", "rule": "use-login-window-ui"]), "stock string rule recognized")
    assertTrue(!FingerprintLoginPolicy.isStockPolicy(sampleOurPolicy()), "our rule is not stock")
    assertTrue(FingerprintLoginPolicy.isOurPolicy(sampleOurPolicy()), "our rule recognized")
    assertTrue(
        FingerprintLoginPolicy.isOurPolicy([
            "class": "rule",
            "rule": [FingerprintLoginPolicy.fingerprint, FingerprintLoginPolicy.fallback],
            "k-of-n": NSNumber(value: 1),
        ]),
        "NSNumber k-of-n recognized"
    )
    assertTrue(
        !FingerprintLoginPolicy.isOurPolicy([
            "class": "rule",
            "rule": ["com.thirdparty.plugin", "use-login-window-ui"],
            "k-of-n": 1,
        ]),
        "third-party k-of-n rule not treated as ours"
    )

    // 2. Full roundtrip: enable -> idempotent enable -> disable (valid backup) -> re-enable.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        let stock = sampleStockPolicy(tag: "roundtrip")
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: stock])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)

        let o1 = try! policy.run(.enable)
        assertTrue(o1 == .enabled, "first enable succeeds")
        assertTrue(FingerprintLoginPolicy.isOurPolicy(store.rights[FingerprintLoginPolicy.right]!), "active right is ours")
        assertTrue(FingerprintLoginPolicy.isStockPolicy(store.rights[FingerprintLoginPolicy.fallback]!), "fallback right preserves stock")
        assertTrue(pathExistsLstat(backup), "backup file created")
        var st = stat()
        assertTrue(lstat(backup.path, &st) == 0 && (st.st_mode & 0o777) == 0o600, "backup created mode 0600")

        let writesAfterEnable = store.writeCount
        let o2 = try! policy.run(.enable)
        assertTrue(o2 == .unchanged && store.writeCount == writesAfterEnable, "repeat enable is no-op")

        let o3 = try! policy.run(.disable)
        assertTrue(o3 == .restoredFromBackup, "disable restores from valid backup")
        let restored = store.rights[FingerprintLoginPolicy.right]!
        assertTrue(FingerprintLoginPolicy.isStockPolicy(restored), "restored right is stock")
        assertTrue(restored["comment"] as? String == "Stock screensaver (roundtrip)", "original metadata preserved")
        assertTrue(!pathExistsLstat(backup), "backup removed after restore")

        let o4 = try! policy.run(.enable)
        assertTrue(o4 == .enabled, "re-enable works cleanly after disable removed backup")
    }

    // 3. Disable with missing backup + valid password-fallback right.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        let store = MemoryAuthorizationDBStore([
            FingerprintLoginPolicy.right: sampleOurPolicy(),
            FingerprintLoginPolicy.fallback: sampleStockPolicy(tag: "from-fallback"),
        ])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        var logs = [String]()
        let outcome = try! policy.run(.disable) { logs.append($0) }
        assertTrue(outcome == .restoredFromFallback, "missing backup falls back to password-fallback right")
        assertTrue(FingerprintLoginPolicy.isStockPolicy(store.rights[FingerprintLoginPolicy.right]!), "right restored to stock")
        assertTrue(store.rights[FingerprintLoginPolicy.right]!["comment"] as? String == "Stock screensaver (from-fallback)", "fallback metadata preserved")
        assertTrue(!logs.isEmpty, "diagnostic logged when backup missing")
    }

    // 4. Disable with BOTH backup missing AND password-fallback missing (or corrupt).
    for fallbackValue in [nil as [String: Any]?, sampleOurPolicy(), ["class": "rule", "rule": ["com.other.rule"]]] {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        var initial: [String: [String: Any]] = [FingerprintLoginPolicy.right: sampleOurPolicy()]
        if let fb = fallbackValue {
            initial[FingerprintLoginPolicy.fallback] = fb
        }
        let store = MemoryAuthorizationDBStore(initial)
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "falls back to factory stock rule when backup and fallback unavailable/invalid")
        let restored = store.rights[FingerprintLoginPolicy.right]!
        assertTrue(FingerprintLoginPolicy.isStockPolicy(restored), "restored right is stock use-login-window-ui")
        assertTrue(!FingerprintLoginPolicy.isOurPolicy(restored), "restored right is no longer ours")
        assertTrue(FingerprintLoginPolicy.kOfN(in: restored) == nil, "factory stock rule has no k-of-n")
    }

    // 5. Disable with corrupt regular backups (empty, garbage XML, array plist, empty dict, recursive our rule, oversized).
    let corruptPayloads: [(String, Data)] = [
        ("empty", Data()),
        ("garbage", Data("<<<not a plist>>>".utf8)),
        ("array-plist", plistData(["use-login-window-ui"])),
        ("empty-dict", plistData([String: Any]())),
        ("recursive-ours", plistData(sampleOurPolicy())),
        ("oversized", Data(repeating: 0x20, count: 70000)),
    ]
    for (label, payload) in corruptPayloads {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        writeRegularFile(backup, data: payload, mode: 0o600)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "corrupt backup (\(label)) restores stock default")
        assertTrue(FingerprintLoginPolicy.isStockPolicy(store.rights[FingerprintLoginPolicy.right]!), "corrupt backup (\(label)) produces stock rule")
        assertTrue(!pathExistsLstat(backup), "corrupt regular backup (\(label)) cleaned up after restore")
        // Verify subsequent opt-in --enable succeeds after cleanup.
        assertTrue((try! policy.run(.enable)) == .enabled, "re-enable succeeds after corrupt (\(label)) cleanup")
    }

    // 6. Disable with UNSAFE backups (symlink, directory, loose permissions 0644, hard link, wrong owner).
    // Must NEVER trust backup contents, must still restore stock, and must NOT unlink unsafe paths.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        // 6a. Symlink to a spoofed plist
        let target = dir.appendingPathComponent("spoof.plist")
        writeRegularFile(target, data: plistData(sampleStockPolicy(tag: "SPOOFED")), mode: 0o600)
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        assertTrue(symlink(target.path, backup.path) == 0, "symlink creation failed")
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "symlink backup ignored; restored stock default")
        assertTrue(store.rights[FingerprintLoginPolicy.right]!["comment"] as? String != "Stock screensaver (SPOOFED)", "symlink content not trusted")
        assertTrue(pathExistsLstat(backup), "unsafe symlink not unlinked")
    }
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        // 6b. Loose permissions (0644)
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        writeRegularFile(backup, data: plistData(sampleStockPolicy(tag: "LOOSE")), mode: 0o644)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "0644 backup rejected; restored stock default")
        assertTrue(store.rights[FingerprintLoginPolicy.right]!["comment"] as? String != "Stock screensaver (LOOSE)", "0644 content not trusted")
        assertTrue(pathExistsLstat(backup), "0644 backup not silently unlinked")
    }
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        // 6c. Hard link (nlink == 2)
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        let alias = dir.appendingPathComponent("alias.plist")
        writeRegularFile(backup, data: plistData(sampleStockPolicy(tag: "HARDLINK")), mode: 0o600)
        assertTrue(link(backup.path, alias.path) == 0, "hardlink creation failed")
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "hard-linked backup rejected; restored stock default")
        assertTrue(store.rights[FingerprintLoginPolicy.right]!["comment"] as? String != "Stock screensaver (HARDLINK)", "hard-linked content not trusted")
        assertTrue(pathExistsLstat(backup), "hard-linked backup not unlinked")
    }
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        // 6d. Wrong owner UID
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        writeRegularFile(backup, data: plistData(sampleStockPolicy(tag: "WRONGOWNER")), mode: 0o600)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid + 1)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "wrong-owner backup rejected; restored stock default")
        assertTrue(store.rights[FingerprintLoginPolicy.right]!["comment"] as? String != "Stock screensaver (WRONGOWNER)", "wrong-owner content not trusted")
        assertTrue(pathExistsLstat(backup), "wrong-owner backup not unlinked")
    }
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        // 6e. Directory at backup path
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        try! FileManager.default.createDirectory(at: backup, withIntermediateDirectories: true)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredStockDefault, "directory at backup path ignored; restored stock default")
        assertTrue(pathExistsLstat(backup), "directory at backup path not removed")
    }

    // 7. Custom third-party screensaver rules MUST NOT be clobbered on --disable OR --enable.
    let customPolicies: [(String, [String: Any])] = [
        ("thirdparty-k-of-n", ["class": "rule", "rule": ["com.thirdparty.auth", "use-login-window-ui"], "k-of-n": 1]),
        ("securityagent-explicit", ["class": "rule", "rule": ["authenticate-session-owner-or-admin"]]),
        ("custom-mechanisms", ["class": "evaluate-mechanisms", "mechanisms": ["ThirdParty:unlock"]]),
    ]
    for (label, custom) in customPolicies {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        writeRegularFile(backup, data: plistData(sampleStockPolicy()), mode: 0o600)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: custom])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)

        let disableOutcome = try! policy.run(.disable)
        assertTrue(disableOutcome == .unchanged, "custom policy (\(label)) untouched on --disable")
        assertTrue(store.writeCount == 0, "custom policy (\(label)) causes zero writes on --disable")
        assertTrue(pathExistsLstat(backup), "custom policy (\(label)) leaves existing backup untouched")

        var enableThrew = false
        do {
            _ = try policy.run(.enable)
        } catch {
            enableThrew = true
        }
        assertTrue(enableThrew, "custom policy (\(label)) rejected on --enable")
        assertTrue(store.writeCount == 0, "custom policy (\(label)) causes zero writes on --enable")
    }

    // 8. Already-stock cleans up stale safe backup from pre-1a084d0 --disable; dangling symlink rejected on --enable.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        writeRegularFile(backup, data: plistData(sampleStockPolicy()), mode: 0o600)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleStockPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)

        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .unchanged && store.writeCount == 0, "already-stock --disable does not write authdb")
        assertTrue(!pathExistsLstat(backup), "already-stock --disable cleans up stale regular backup")

        // Dangling symlink at backup path must block --enable via lstat.
        assertTrue(symlink("/nonexistent/target", backup.path) == 0, "dangling symlink creation failed")
        var threw = false
        do {
            _ = try policy.run(.enable)
        } catch {
            threw = true
        }
        assertTrue(threw && store.writeCount == 0, "dangling symlink at backup path blocks --enable")
    }

    // 9. --enable rolls back newly created backup if authorizationdb write fails.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleStockPolicy()])
        store.failWriteRight = FingerprintLoginPolicy.right
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)

        var threw = false
        do {
            _ = try policy.run(.enable)
        } catch {
            threw = true
        }
        assertTrue(threw, "write failure propagates from --enable")
        assertTrue(!pathExistsLstat(backup), "fresh backup rolled back on --enable write failure")
    }

    // 10. Backup storing scalar string "use-login-window-ui" normalizes to ["use-login-window-ui"] on restore.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        writeRegularFile(backup, data: plistData(["class": "rule", "rule": "use-login-window-ui", "version": 1]), mode: 0o600)
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.right: sampleOurPolicy()])
        let policy = FingerprintLoginPolicy(store: store, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.disable)
        assertTrue(outcome == .restoredFromBackup, "string-rule stock backup restored")
        assertTrue(store.rights[FingerprintLoginPolicy.right]!["rule"] as? [String] == ["use-login-window-ui"], "restored rule normalized to array")
    }

    // 11. In-place upgrade of legacy headless unlock mechanism -> unlock-ui + unlock,privileged.
    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("screensaver-original.plist")
        let store = MemoryAuthorizationDBStore([
            FingerprintLoginPolicy.right: sampleOurPolicy(),
            FingerprintLoginPolicy.fingerprint: [
                "class": "evaluate-mechanisms",
                "mechanisms": ["ShengFingerprint:unlock,privileged"],
                "shared": false,
                "tries": 1,
            ],
        ])
        let policy = FingerprintLoginPolicy(store: store, target: .screensaver, backupURL: backup, expectedOwnerUID: uid)
        let outcome = try! policy.run(.enableScreensaver)
        assertTrue(outcome == .unchanged, "already-our rule stays unchanged at top level")
        let mechs = store.rights[FingerprintLoginPolicy.fingerprint]!["mechanisms"] as? [String]
        assertTrue(mechs == ["ShengFingerprint:unlock-ui", "ShengFingerprint:unlock,privileged"], "legacy headless mechanism upgraded to UI+privileged")
    }

    // 12. Admin policy (system.privilege.admin) full roundtrip, custom-rule protection, and corrupt/missing backup recovery.
    let stockAdmin: [String: Any] = [
        "allow-root": true,
        "authenticate-user": true,
        "class": "user",
        "comment": "Stock admin (roundtrip)",
        "group": "admin",
        "session-owner": false,
        "shared": false,
        "timeout": 300,
        "tries": 10000,
        "version": 0,
    ]
    assertTrue(FingerprintLoginPolicy.isStockPolicy(stockAdmin, target: .admin), "stock admin recognized")
    assertTrue(!FingerprintLoginPolicy.isStockPolicy(sampleStockPolicy(), target: .admin), "screensaver stock not admin stock")

    do {
        let dir = makeTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("admin-original.plist")
        let store = MemoryAuthorizationDBStore([FingerprintLoginPolicy.adminRight: stockAdmin])
        let policy = FingerprintLoginPolicy(store: store, target: .admin, backupURL: backup, expectedOwnerUID: uid)

        assertTrue((try! policy.run(.enableAdmin)) == .enabled, "admin enable succeeds")
        assertTrue(FingerprintLoginPolicy.isOurPolicy(store.rights[FingerprintLoginPolicy.adminRight]!, target: .admin), "active admin rule is ours")
        assertTrue(FingerprintLoginPolicy.boolValue(store.rights[FingerprintLoginPolicy.adminRight]!["allow-root"]) == true, "allow-root preserved on admin rule")
        let adminMechs = store.rights[FingerprintLoginPolicy.adminFingerprint]!["mechanisms"] as? [String]
        assertTrue(adminMechs == ["ShengFingerprint:admin-ui", "ShengFingerprint:admin,privileged"], "admin uses admin-ui + admin,privileged")
        assertTrue(FingerprintLoginPolicy.isStockPolicy(store.rights[FingerprintLoginPolicy.adminFallback]!, target: .admin), "admin fallback preserves stock")
        assertTrue(pathExistsLstat(backup), "admin backup created")

        let wBefore = store.writeCount
        assertTrue((try! policy.run(.enableAdmin)) == .unchanged && store.writeCount == wBefore, "repeat admin enable is no-op")

        assertTrue((try! policy.run(.disableAdmin)) == .restoredFromBackup, "admin disable restores from valid backup")
        let restored = store.rights[FingerprintLoginPolicy.adminRight]!
        assertTrue(FingerprintLoginPolicy.isStockPolicy(restored, target: .admin), "restored admin is stock")
        assertTrue(restored["comment"] as? String == "Stock admin (roundtrip)", "original admin metadata preserved")
        assertTrue(!pathExistsLstat(backup), "admin backup removed after restore")

        // Missing admin backup falls back to stockAdminRule when fallback also missing
        assertTrue((try! policy.run(.enableAdmin)) == .enabled, "admin re-enable succeeds")
        _ = unlink(backup.path)
        store.rights.removeValue(forKey: FingerprintLoginPolicy.adminFallback)
        assertTrue((try! policy.run(.disableAdmin)) == .restoredStockDefault, "missing admin backup+fallback restores factory stock")
        assertTrue(FingerprintLoginPolicy.isStockPolicy(store.rights[FingerprintLoginPolicy.adminRight]!, target: .admin), "factory admin stock valid")

        // Custom admin rule is never modified
        let customAdmin: [String: Any] = ["class": "user", "group": "wheel", "authenticate-user": true]
        store.rights[FingerprintLoginPolicy.adminRight] = customAdmin
        let wCustom = store.writeCount
        assertTrue((try! policy.run(.disableAdmin)) == .unchanged && store.writeCount == wCustom, "custom admin untouched on disable")
        var adminThrew = false
        do { _ = try policy.run(.enableAdmin) } catch { adminThrew = true }
        assertTrue(adminThrew && store.writeCount == wCustom, "custom admin rejected on enable")
    }

    print("PASS login policy: screensaver + admin stock/backup/fallback/custom-rule/upgrade/rollback verified")
}
