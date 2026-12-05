// SPDX-License-Identifier: BSD-2-Clause-Patent
// One-way migration from the retired Authorization Plug-in to native policy.
// Smart-card identities are paired through sc_auth, never by replacing authdb.
import Foundation
import Darwin
let fm = FileManager.default
func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data((message + "\n").utf8)); exit(1)
}
func security(_ arguments: [String], _ input: Data? = nil) throws -> Data {
    let process = Process(), output = Pipe(), errors = Pipe(), source = Pipe()
    process.executableURL = URL(fileURLWithPath: "/usr/bin/security")
    process.arguments = ["authorizationdb"] + arguments
    process.standardOutput = output; process.standardError = errors
    if input != nil { process.standardInput = source }
    try process.run()
    if let input = input { source.fileHandleForWriting.write(input); try source.fileHandleForWriting.close() }
    let result = output.fileHandleForReading.readDataToEndOfFile()
    process.waitUntilExit()
    guard process.terminationStatus == 0 else { throw NSError(domain: "authdb migration", code: Int(process.terminationStatus)) }
    return result
}
func restore(_ right: String, _ backup: String) throws {
    let current = try PropertyListSerialization.propertyList(from: security(["read", right]), format: nil) as? [String: Any] ?? [:]
    let entries = (current["mechanisms"] as? [String] ?? []) + (current["rule"] as? [String] ?? [])
    guard entries.contains(where: { $0.hasPrefix("ShengFingerprint:") || $0.hasPrefix("org.unixnu.sheng-fingerprint.") }) else {
        print("\(right): existing native/custom policy retained"); return
    }
    var metadata = stat()
    guard lstat(backup, &metadata) == 0, metadata.st_mode & S_IFMT == S_IFREG,
          metadata.st_uid == 0, metadata.st_mode & 0o077 == 0, metadata.st_nlink == 1 else {
        fail("Refusing unsafe or missing original policy backup: \(backup)")
    }
    let original = try Data(contentsOf: URL(fileURLWithPath: backup))
    guard let saved = try PropertyListSerialization.propertyList(from: original, format: nil) as? [String: Any] else { fail("Invalid original policy") }
    let savedEntries = (saved["mechanisms"] as? [String] ?? []) + (saved["rule"] as? [String] ?? [])
    guard !savedEntries.contains(where: { $0.contains("ShengFingerprint") || $0.contains("org.unixnu.sheng-fingerprint") }) else { fail("Backup contains retired policy") }
    _ = try security(["write", right], original)
    let readback = try PropertyListSerialization.propertyList(from: security(["read", right]), format: nil) as? [String: Any] ?? [:]
    for key in ["class", "mechanisms", "rule"] {
        guard String(describing: readback[key]) == String(describing: saved[key]) else { fail("Native policy readback mismatch") }
    }
    print("\(right): restored original policy")
}
guard geteuid() == 0, CommandLine.arguments.count == 2,
      ["--restore-native", "--disable", "--enable", "--enable-console", "--disable-console"].contains(CommandLine.arguments[1]) else { fail("Root and --restore-native required") }
do {
    try restore("system.login.console", "/var/db/sheng-fp/console-original.plist")
    try restore("system.login.screensaver", "/var/db/sheng-fp/screensaver-original.plist")
} catch { fail(error.localizedDescription) }
