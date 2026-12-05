// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin
import Security
let fm = FileManager.default
let db = URL(fileURLWithPath: "/var/db/sheng-fp")
let authPolicyURL = URL(fileURLWithPath: "/var/run/sheng-fp-auth-policy.json")
if geteuid()==0 {umask(0o077)}
func readerState() -> [String:Any] {
    guard let data=try? fpPrivateRead(URL(fileURLWithPath:"/var/run/sheng-fp-reader.json")),
          let state=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any],
          let pid=state["pid"] as? Int32,pid==getpid() || pid==getppid() else {return [:]}
    return state
}
func smartCardAllowed() -> Bool {
    let domain="com.apple.security.smartcard" as CFString
    for host in [kCFPreferencesCurrentHost,kCFPreferencesAnyHost] {
        if let allowed=CFPreferencesCopyValue("allowSmartCard" as CFString,domain,kCFPreferencesAnyUser,host) as? NSNumber,
           !allowed.boolValue {return false}
        if let disabled=CFPreferencesCopyValue("DisabledTokens" as CFString,domain,kCFPreferencesAnyUser,host) as? [String],
           disabled.contains("org.unixnu.sheng.fingerprint.token") {return false}
    }
    return true
}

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

func publishAuthPolicy(includePairingQuery: Bool = true) {
    let ownerPath = db.appendingPathComponent("owner_uid").path
    let dbBinPath = db.appendingPathComponent("db.bin").path
    let ownerText = (try? String(contentsOfFile: ownerPath, encoding: .utf8))?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
    let ownerUID = UInt32(ownerText) ?? 0
    var ownerName = ""
    if ownerUID >= 500, let pw = getpwuid(ownerUID), let namePtr = pw.pointee.pw_name {
        ownerName = String(cString: namePtr)
    }
    let dbAttrs = try? fm.attributesOfItem(atPath: dbBinPath)
    let dbSize = (dbAttrs?[.size] as? NSNumber)?.intValue ?? 0
    let enrolled = ownerUID >= 500 && !ownerName.isEmpty && dbSize > 0
    let ready = fpIdentityMaterialReady()
    var paired=false
    if includePairingQuery, ready,let hash=try? fpIdentityHash(),let associations=try? fpProcess("/usr/sbin/sc_auth",["list","-u",ownerName],seconds:2) {
        paired=String(decoding:associations,as:UTF8.self).lowercased().contains(hash.lowercased())
    }
    let login = enrolled && ready && paired && smartCardAllowed() && !fm.fileExists(atPath: db.appendingPathComponent("smartcard_disabled").path)
    let lockscreen = login
    if let data = try? json([
        "enrolled": enrolled,
        "lockscreen": lockscreen,
        "login": login,
        "owner_uid": ownerUID,
        "owner_name": ownerName
    ]) {
        try? save(authPolicyURL, data, 0o644)
    }
}

if CommandLine.arguments.dropFirst().first == "--exec-fixed" {
    fpExecFixed(Array(CommandLine.arguments.dropFirst(2)))
}
fpEnableCancellation()
if CommandLine.arguments == [CommandLine.arguments[0], "--daemon"] {
    do { try fpServe(onStartup: {
        publishAuthPolicy()
        let backend=FPTokenReaderBackend()
        sheng_fp_reader_start_with_agreement({backend.authenticate()}, {digest in backend.sign(digest)}, {backend.authenticate(agreement:true)}, {point in backend.agree(point)}, {backend.cancel()})
    }) } catch { fail(error.localizedDescription) }
}
var args = Array(CommandLine.arguments.dropFirst())
guard geteuid()==0, args.count>=5 else { fail("Administrator authorization required") }
let action = args.removeFirst()
func value(_ key:String) -> String? { guard let i=args.firstIndex(of:key),i+1<args.count else{return nil};return args[i+1] }
guard let uidText=value("--uid"),let uid=UInt32(uidText),let request=value("--request"),UUID(uuidString:request) != nil else { fail("Invalid request") }
let actions=["status","list","enroll","delete","rename","enable","disable","enable-lockscreen","disable-lockscreen","enable-login","disable-login","setup-token","verify-sudo"]
guard actions.contains(action) else { fail("Invalid action") }
let disableActions=["disable","disable-lockscreen","disable-login"]

do {
    try secure(db.appendingPathComponent("owner_uid").path)
    let owner=try String(contentsOf:db.appendingPathComponent("owner_uid"),encoding:.utf8).trimmingCharacters(in:.whitespacesAndNewlines)
    guard owner==uidText,uid>0 else {fail("This fingerprint database belongs to another account")}
    let cli="/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-cli"
    let sudoDisabled=db.appendingPathComponent("sudo_disabled")
    let lockDisabled=db.appendingPathComponent("smartcard_disabled")
    let loginDisabled=lockDisabled

    // Serialize all sensor/policy operations. Disable actions remain available while busy.
    var operationLock: Int32 = -1
    if !disableActions.contains(action) && action != "status" {
        operationLock = open("/var/run/sheng-fp-manager.lock", O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC, 0o600)
        var metadata = stat()
        guard operationLock >= 0, fstat(operationLock, &metadata) == 0,
              metadata.st_uid == 0, metadata.st_mode & 0o022 == 0,
              metadata.st_mode & S_IFMT == S_IFREG, metadata.st_nlink == 1,
              flock(operationLock, LOCK_EX|LOCK_NB) == 0 else { fail("指纹服务忙，请稍后再试") }
    }
    defer { if operationLock >= 0 { close(operationLock) } }

    if action == "verify-sudo" {
        guard !fm.fileExists(atPath:sudoDisabled.path),fpIdentityMaterialReady() else {fail("disabled or identity unavailable")}
        var challenge=Data(count:32)
        guard challenge.withUnsafeMutableBytes({SecRandomCopyBytes(kSecRandomDefault,32,$0.baseAddress!)})==errSecSuccess else {fail("Random challenge unavailable")}
        _ = try fpVerifiedSignature(challenge)
        guard !fm.fileExists(atPath:sudoDisabled.path) else {fail("disabled")}
        print("matched");exit(0)
    }

    let progress=URL(fileURLWithPath:"/var/run/sheng-fp-ui-\(uid).json")
    var pulseCount = 0
    func update(_ text:String,_ amount:Double=0,_ phase:String="working") throws {
        try save(progress,json(["request":request,"text":text,"progress":amount,"phase":phase,"pulse":pulseCount,"updated":ProcessInfo.processInfo.systemUptime]),0o644)
    }
    func statusPayload(_ ids:[String]?=nil,_ names:[String:String]=[:], includePairingQuery: Bool = true) -> [String:Any] {
        let ready=fpIdentityMaterialReady()
        let paired=includePairingQuery ? ((try? pairingPresent()) ?? false) : false
        let loginRequested = !fm.fileExists(atPath:loginDisabled.path)
        let sudoRequested = !fm.fileExists(atPath:sudoDisabled.path)
        let allowed=smartCardAllowed()
        let reader=readerState(),registered=reader["registered"] as? Bool ?? false
        let present=reader["card_advertised"] as? Bool ?? false
        var payload:[String:Any] = [
            "identity_ready":ready,"paired":paired,"identity_paired":paired,
            "key_management_ready":fpAgreementMaterialReady(),"keychain_pairing_verified":false,
            "automatic_lock_trigger_supported":false,"system_smartcard_allowed":allowed,
            "reader_registered":registered,"card_advertised":present,
            "login_requested":loginRequested,"sudo_requested":sudoRequested,
            "enabled": ready && sudoRequested,
            "lockscreen_enabled": ready && paired && allowed && registered && present && loginRequested,
            "login_enabled": ready && paired && allowed && registered && present && loginRequested,
            "message": !registered ? "读卡器尚未注册，请检查服务与系统接口" : (!allowed ? "系统策略禁用了此智能卡，原生密码认证保持可用" : (!ready ? "硬件身份尚未生成，系统密码登录保持可用" :
                (!paired ? "硬件身份已生成，尚未完成系统配对" : (fpAgreementMaterialReady() ? "认证身份已配对，硬件密钥协商已验证；系统钥匙串配对和锁屏仍待验证" : "认证身份已配对；请完成智能卡设置以准备钥匙串硬件密钥"))
            ))
        ]
        if let ids = ids {
            payload["fingerprints"] = ids.enumerated().map{["id":$0.element,"name":names[$0.element] ?? "指纹 \($0.offset+1)"]}
        }
        if let data=try? fpPrivateRead(db.appendingPathComponent("last-operation-error.json")),
           let record=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any],
           let error=record["error"] as? String,
           let range=error.range(of:"KeyMint[^\\n]*status=-[0-9]+",options:.regularExpression) {
            payload["backend_error"]=String(error[range].prefix(160))
        }
        return payload
    }
    func pairingPresent() throws -> Bool {
        guard fpIdentityMaterialReady(),let pw=getpwuid(uid),let name=pw.pointee.pw_name else {return false}
        let hash=try fpIdentityHash()
        let paired=String(decoding:try fpProcess("/usr/sbin/sc_auth",["list","-u",String(cString:name)],seconds:5),as:UTF8.self).lowercased()
        return paired.contains(hash.lowercased())
    }
    if action=="status" {
        publishAuthPolicy()
        FileHandle.standardOutput.write(try json(statusPayload()));exit(0)
    }
    func pairToken() throws {
        guard smartCardAllowed() else {throw FPIPCError(message:"系统策略禁用了此智能卡，请检查原生智能卡配置")}
        guard let pw=getpwuid(uid),let name=pw.pointee.pw_name else {throw FPIPCError(message:"Unknown token owner")}
        let hash=try fpIdentityHash(),username=String(cString:name)
        func ownerIdentities() throws -> Data {
            try fpProcess("/bin/launchctl",["asuser",String(uid),"/usr/bin/sudo","-n","-H","-u","#\(uid)","/usr/sbin/sc_auth","identities","--owner-query"],seconds:10)
        }
        // Installation registers trusted code before reader startup. Do not
        // re-register a live extension while enumerating or pairing its token.
        var found=false
        for _ in 0..<20 {
            let identities=String(decoding:(try? ownerIdentities()) ?? Data(),as:UTF8.self).lowercased()
            if identities.contains(hash.lowercased()) {found=true;break}
            Thread.sleep(forTimeInterval:1)
        }
        guard found else {throw FPIPCError(message:"系统尚未枚举指纹智能卡；请检查读卡器和扩展注册日志")}
        if !(try pairingPresent()) {
            _ = try fpProcess("/bin/launchctl",["asuser",String(uid),"/usr/sbin/sc_auth","pair","-u",username,"-h",hash])
        }
        let paired=String(decoding:try fpProcess("/usr/sbin/sc_auth",["list","-u",username]),as:UTF8.self).lowercased()
        guard paired.contains(hash.lowercased()) else {throw FPIPCError(message:"智能卡配对读回失败")}
    }
    if action=="setup-token" {
        try fpCreateIdentity {try update($0,0,"wait")}
        try fpCreateAgreementIdentity {try update($0,0,"wait")}
        try update("正在等待系统枚举并配对智能卡",0,"working")
        let wasDisabled=fm.fileExists(atPath:loginDisabled.path)
        if wasDisabled {try fm.removeItem(at:loginDisabled)}
        do {try pairToken()} catch {
            if wasDisabled {try save(loginDisabled,Data("disabled\n".utf8))}
            throw error
        }
        try? fm.removeItem(at:db.appendingPathComponent("last-operation-error.json"))
        publishAuthPolicy();try update("硬件身份已配对，可用于系统智能卡认证",1,"done")
        FileHandle.standardOutput.write(try json(statusPayload()));exit(0)
    }
    if disableActions.contains(action) {
        let target = action=="disable" ? sudoDisabled : (action=="disable-lockscreen" ? lockDisabled : loginDisabled)
        try save(target,Data("disabled\n".utf8))
        publishAuthPolicy(includePairingQuery: false)
        let label = action=="disable" ? "已关闭 sudo 指纹认证" : (action=="disable-lockscreen" ? "已关闭锁屏指纹解锁" : "已关闭开机登录指纹解锁")
        try update(label,1,"done")
        FileHandle.standardOutput.write(try json(statusPayload(includePairingQuery: false)))
        exit(0)
    }
    func run(_ arguments:[String]) throws -> String {
        try secure(cli); try update(arguments.first=="enroll" ? "请按下并抬起手指，逐步变换角度" : "正在处理…",0,arguments.first=="enroll" ? "wait" : "working")
        let process=Process(),pipe=Pipe();process.executableURL=URL(fileURLWithPath:cli);process.arguments=arguments;process.standardOutput=pipe;process.standardError=pipe
        try fpRunChild(process);defer {fpUntrackChild(process)}
        var all="",pending="",amount:Double=0
        while true {
            let data=pipe.fileHandleForReading.availableData
            if data.isEmpty {break};let text=String(decoding:data,as:UTF8.self);all+=text;pending+=text
            if all.utf8.count > 65536 { all=String(all.suffix(32768)) }
            while let end=pending.firstIndex(of:"\n") {
                let line=String(pending[..<end]);pending=String(pending[pending.index(after:end)...])
                if line.contains("activity=") {
                    if line.contains("activity=lift") {
                        try update("请再次按下手指，逐步变换角度",amount,"lift")
                    } else {
                        pulseCount += 1
                        try update("已检测到触摸，正在采样…",amount,"touch")
                    }
                }
                if let range=line.range(of:"remaining="),let count=Int(line[range.upperBound...].prefix(while:{$0.isNumber})) {
                    amount=max(0,min(1,Double(25-count)/25))
                    pulseCount += 1
                    try update("请抬起手指，换角度再次按下",amount,"sample")
                }
            }
        }
        process.waitUntilExit()
        guard process.terminationStatus==0 else {
            let errors=all.split(separator:"\n").filter {let s=$0.lowercased();return ["failed","error","unexpected","busy","timeout","did not complete"].contains(where:{s.contains($0)})}
            fail(errors.suffix(3).joined(separator:"\n").isEmpty ? "指纹操作失败或超时" : errors.suffix(3).joined(separator:"\n"))
        };return all
    }
    let namesURL=db.appendingPathComponent("names.json");var names=[String:String]()
    if fm.fileExists(atPath:namesURL.path) { try secure(namesURL.path);names=(try JSONSerialization.jsonObject(with:Data(contentsOf:namesURL))) as? [String:String] ?? [:] }
    var fid:String?=nil
    if ["delete","rename"].contains(action) {
        guard let text=value("--fid"),let number=UInt32(text),number>0 else {fail("请选择指纹")};fid=String(number)
    }
    if action=="enroll" {_ = try run(["enroll"])}
    if action=="delete",let fid=fid {_ = try run(["delete",fid]);names.removeValue(forKey:fid);try save(namesURL,json(names))}
    if action=="rename",let fid=fid {
        guard let name=value("--name"),!name.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty,name.count<=80 else {fail("名称需为1至80个字符")}
        names[fid]=name;try save(namesURL,json(names))
    }
    let listing=try run(["list"])
    let re=try NSRegularExpression(pattern:"fid=([0-9]+)")
    let ids=re.matches(in:listing,range:NSRange(listing.startIndex...,in:listing)).compactMap {m -> String? in guard let r=Range(m.range(at:1),in:listing) else{return nil};return String(listing[r])}
    if action=="delete" && ids.isEmpty {
        try save(sudoDisabled,Data("disabled\n".utf8));try save(loginDisabled,Data("disabled\n".utf8))
    }
    if action=="enable" {guard (try? fpIdentityHash()) != nil else {fail("请先设置智能卡身份")};guard !ids.isEmpty else {fail("请先录入至少一枚指纹")};if fm.fileExists(atPath:sudoDisabled.path){try fm.removeItem(at:sudoDisabled)}}
    if action=="enable-lockscreen" || action=="enable-login" {
        guard fpAgreementMaterialReady() else {fail("请先完成智能卡设置，验证钥匙串硬件密钥")}
        guard !ids.isEmpty,(try? fpIdentityHash()) != nil else {fail("请先录入指纹并设置智能卡身份")}
        let wasDisabled=fm.fileExists(atPath:loginDisabled.path)
        if wasDisabled {try fm.removeItem(at:loginDisabled)}
        do {try pairToken()} catch {if wasDisabled {try save(loginDisabled,Data("disabled\n".utf8))};throw error}
    }
    publishAuthPolicy()
    try update("完成",1,"done");FileHandle.standardOutput.write(try json(statusPayload(ids,names)))
} catch {
    NSLog("Sheng fingerprint action %@ failed",action)
    // The database directory is root-private; never put helper diagnostics,
    // template identifiers or account details in the public progress file.
    try? save(db.appendingPathComponent("last-operation-error.json"),json([
        "action":action,"request":request,"error":String(error.localizedDescription.prefix(4096)),
        "uptime":ProcessInfo.processInfo.systemUptime]))
    if action == "setup-token" {
        let progress=URL(fileURLWithPath:"/var/run/sheng-fp-ui-\(uid).json")
        try? save(progress,json(["request":request,"text":"智能卡设置失败，请查看本次操作诊断","phase":"error","progress":0,"updated":ProcessInfo.processInfo.systemUptime]),0o644)
    }
    fail(error.localizedDescription)
}
