// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin
let fm = FileManager.default
let db = URL(fileURLWithPath: "/var/db/sheng-fp")
func fail(_ text:String) -> Never { FileHandle.standardError.write(Data((text+"\n").utf8)); exit(1) }
func secure(_ path:String) throws {
    let a = try fm.attributesOfItem(atPath:path)
    guard a[.type] as? FileAttributeType == .typeRegular,
          (a[.ownerAccountID] as? NSNumber)?.intValue == 0,
          ((a[.posixPermissions] as? NSNumber)?.intValue ?? 0) & 0o022 == 0 else { fail("Unsafe installed file: \(path)") }
}
func save(_ url:URL,_ data:Data,_ mode:Int = 0o600) throws {
    try data.write(to:url,options:.atomic)
    try fm.setAttributes([.posixPermissions:mode],ofItemAtPath:url.path)
}
func json(_ value:Any) throws -> Data { try JSONSerialization.data(withJSONObject:value,options:[.sortedKeys]) }
if CommandLine.arguments == [CommandLine.arguments[0], "--daemon"] {
    // bootstrap.sh can run before authd is ready on early boot; reconcile Lock Screen policy once authd is up.
    DispatchQueue.global(qos: .utility).async {
        let policyBin = "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-login-policy"
        let marker = "/var/db/sheng-fp/screensaver_enabled"
        let disabledMarker = "/var/db/sheng-fp/lockscreen_disabled"
        for delay in [4.0, 12.0] {
            Thread.sleep(forTimeInterval: delay)
            let wantEnable = fm.fileExists(atPath: marker) && !fm.fileExists(atPath: disabledMarker)
            let p = Process()
            p.executableURL = URL(fileURLWithPath: policyBin)
            p.arguments = [wantEnable ? "--enable" : "--disable"]
            p.standardOutput = FileHandle.nullDevice
            p.standardError = FileHandle.nullDevice
            if (try? p.run()) != nil {
                p.waitUntilExit()
                if p.terminationStatus == 0 { break }
            }
        }
    }
    do { try fpServe() } catch { fail(error.localizedDescription) }
}
var args = Array(CommandLine.arguments.dropFirst())
guard geteuid()==0, args.count>=5 else { fail("Administrator authorization required") }
let action = args.removeFirst()
func value(_ key:String) -> String? { guard let i=args.firstIndex(of:key),i+1<args.count else{return nil};return args[i+1] }
guard let uidText=value("--uid"),let uid=UInt32(uidText),let request=value("--request"),UUID(uuidString:request) != nil else { fail("Invalid request") }
let actions=["list","enroll","delete","rename","enable","disable","enable-lockscreen","disable-lockscreen"]
guard actions.contains(action) else { fail("Invalid action") }
do {
    try secure(db.appendingPathComponent("owner_uid").path)
    let owner=try String(contentsOf:db.appendingPathComponent("owner_uid"),encoding:.utf8).trimmingCharacters(in:.whitespacesAndNewlines)
    guard owner==uidText,uid>0 else {fail("This fingerprint database belongs to another account")}
    // Serialize names, enrollment and enable. Disable actions remain available while busy.
    var operationLock: Int32 = -1
    if action != "disable" && action != "disable-lockscreen" {
        operationLock = open("/var/run/sheng-fp-manager.lock", O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC, 0o600)
        var metadata = stat()
        guard operationLock >= 0, fstat(operationLock, &metadata) == 0,
              metadata.st_uid == 0, metadata.st_mode & 0o022 == 0,
              metadata.st_mode & S_IFMT == S_IFREG, metadata.st_nlink == 1,
              flock(operationLock, LOCK_EX|LOCK_NB) == 0 else { fail("Fingerprint service is busy. Try again shortly.") }
    }
    defer { if operationLock >= 0 { close(operationLock) } }
    let progress=URL(fileURLWithPath:"/var/run/sheng-fp-ui-\(uid).json")
    func update(_ text:String,_ amount:Double=0) throws {try save(progress,json(["request":request,"text":text,"progress":amount,"updated":ProcessInfo.processInfo.systemUptime]),0o644)}
    let cli="/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-cli"
    let policyCli="/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-login-policy"
    func runPolicy(_ flag:String) throws {
        try secure(policyCli)
        let process=Process(),pipe=Pipe()
        process.executableURL=URL(fileURLWithPath:policyCli)
        process.arguments=[flag]
        process.standardOutput=pipe;process.standardError=pipe
        try process.run()
        let out=pipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        guard process.terminationStatus==0 else {
            let detail=String(decoding:out,as:UTF8.self).trimmingCharacters(in:.whitespacesAndNewlines)
            fail(detail.isEmpty ? "Failed to update Lock Screen policy" : detail)
        }
    }
    func run(_ arguments:[String]) throws -> String {
        try secure(cli); try update(arguments.first=="enroll" ? "Press and lift your finger repeatedly, adjusting angle" : "Working…")
        let process=Process(),pipe=Pipe();process.executableURL=URL(fileURLWithPath:cli);process.arguments=arguments;process.standardOutput=pipe;process.standardError=pipe
        try process.run();var all="",pending="",amount:Double=0
        while true {
            let data=pipe.fileHandleForReading.availableData
            if data.isEmpty {break};let text=String(decoding:data,as:UTF8.self);all+=text;pending+=text
            if all.utf8.count > 65536 { all=String(all.suffix(32768)) }
            while let end=pending.firstIndex(of:"\n") {
                let line=String(pending[..<end]);pending=String(pending[pending.index(after:end)...])
                if line.contains("activity=") { try update(line.contains("activity=lift") ? "Press your finger again at a slightly different angle" : "Touch detected, capturing…",amount) }
                if let range=line.range(of:"remaining="),let count=Int(line[range.upperBound...].prefix(while:{$0.isNumber})) {
                    try update("Lift your finger and press again at a new angle",max(0,min(1,Double(25-count)/25)))
                    amount=max(0,min(1,Double(25-count)/25))
                }
            }
        }
        process.waitUntilExit()
        guard process.terminationStatus==0 else {
            let errors=all.split(separator:"\n").filter {let s=$0.lowercased();return ["failed","error","unexpected","busy","timeout","did not complete"].contains(where:{s.contains($0)})}
            fail(errors.suffix(3).joined(separator:"\n").isEmpty ? "Fingerprint operation failed or timed out" : errors.suffix(3).joined(separator:"\n"))
        };return all
    }
    let namesURL=db.appendingPathComponent("names.json");var names=[String:String]()
    if fm.fileExists(atPath:namesURL.path) { try secure(namesURL.path);names=(try JSONSerialization.jsonObject(with:Data(contentsOf:namesURL))) as? [String:String] ?? [:] }
    var fid:String?=nil
    if ["delete","rename"].contains(action) {
        guard let text=value("--fid"),let number=UInt32(text),number>0 else {fail("Select a fingerprint")};fid=String(number)
    }
    let disabled=db.appendingPathComponent("sudo_disabled")
    let screensaverMarker=db.appendingPathComponent("screensaver_enabled")
    let lockscreenDisabled=db.appendingPathComponent("lockscreen_disabled")
    func isLockscreenEnabled() -> Bool {
        fm.fileExists(atPath:screensaverMarker.path) && !fm.fileExists(atPath:lockscreenDisabled.path)
    }
    if action=="disable" {
        try save(disabled,Data("disabled\n".utf8))
        try update("sudo fingerprint authentication disabled",1)
        FileHandle.standardOutput.write(try json(["enabled":false,"lockscreen":isLockscreenEnabled()]))
        exit(0)
    }
    if action=="disable-lockscreen" {
        if fm.fileExists(atPath:screensaverMarker.path) { try fm.removeItem(at:screensaverMarker) }
        try save(lockscreenDisabled,Data("disabled\n".utf8),0o600)
        try runPolicy("--disable")
        try update("Lock Screen fingerprint unlock disabled",1)
        FileHandle.standardOutput.write(try json(["enabled":!fm.fileExists(atPath:disabled.path),"lockscreen":false]))
        exit(0)
    }
    if action=="enroll" {_ = try run(["enroll"])}
    if action=="delete",let fid=fid {_ = try run(["delete",fid]);names.removeValue(forKey:fid);try save(namesURL,json(names))}
    if action=="rename",let fid=fid {
        guard let name=value("--name"),!name.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty,name.count<=80 else {fail("Name must be 1 to 80 characters")}
        names[fid]=name;try save(namesURL,json(names))
    }
    let listing=try run(["list"])
    let re=try NSRegularExpression(pattern:"fid=([0-9]+)")
    let ids=re.matches(in:listing,range:NSRange(listing.startIndex...,in:listing)).compactMap {m -> String? in guard let r=Range(m.range(at:1),in:listing) else{return nil};return String(listing[r])}
    if action=="enroll" && !ids.isEmpty && !fm.fileExists(atPath:lockscreenDisabled.path) && !fm.fileExists(atPath:screensaverMarker.path) {
        try save(screensaverMarker,Data("enabled\n".utf8),0o600)
        try? runPolicy("--enable")
    }
    if action=="enable" {guard !ids.isEmpty else {fail("Enroll at least one fingerprint first")};if fm.fileExists(atPath:disabled.path){try fm.removeItem(at:disabled)}}
    if action=="enable-lockscreen" {
        guard !ids.isEmpty else {fail("Enroll at least one fingerprint first")}
        if fm.fileExists(atPath:lockscreenDisabled.path) { try fm.removeItem(at:lockscreenDisabled) }
        try save(screensaverMarker,Data("enabled\n".utf8),0o600)
        try runPolicy("--enable")
    }
    let result:[String:Any]=["fingerprints":ids.enumerated().map{["id":$0.element,"name":names[$0.element] ?? "Fingerprint \($0.offset+1)"]},"enabled": !fm.fileExists(atPath:disabled.path),"lockscreen": isLockscreenEnabled()]
    try update("Done",1);FileHandle.standardOutput.write(try json(result))
} catch {fail(error.localizedDescription)}
