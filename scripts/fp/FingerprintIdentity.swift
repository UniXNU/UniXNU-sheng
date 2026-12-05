// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Security
import CryptoKit
import Darwin
let fpIdentityDirectory = URL(fileURLWithPath: "/var/db/sheng-fp/token")
let fpIdentityCertificate = fpIdentityDirectory.appendingPathComponent("authentication.der")
private let tokenHelper = "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-token"
private final class FPBytes: @unchecked Sendable {
    private let lock=NSLock()
    private var bytes=Data()
    func append(_ data:Data) { lock.lock(); defer {lock.unlock()}; if bytes.count<32768 {bytes.append(data.prefix(32768-bytes.count))} }
    func value() -> Data {lock.lock(); defer {lock.unlock()}; return bytes}
}
func fpPrivateRead(_ url:URL, maximum:Int=16384) throws -> Data {
    let fd=open(url.path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW)
    guard fd>=0 else {throw FPIPCError(message:"Missing identity file")};defer {close(fd)}
    var st=stat()
    guard fstat(fd,&st)==0,st.st_mode&S_IFMT==S_IFREG,st.st_uid==0,st.st_mode&0o077==0,st.st_nlink==1,
          st.st_size>0,st.st_size<=maximum else {throw FPIPCError(message:"Unsafe identity file")}
    var data=Data(count:Int(st.st_size))
    let count=data.withUnsafeMutableBytes {Darwin.read(fd,$0.baseAddress,Int(st.st_size))}
    guard count==Int(st.st_size) else {throw FPIPCError(message:"Incomplete identity file")};return data
}
func fpProcess(_ path:String,_ arguments:[String],seconds:Int=45) throws -> Data {
    var st=stat()
    guard lstat(path,&st)==0,st.st_mode&S_IFMT==S_IFREG,st.st_uid==0,st.st_mode&0o022==0 else {throw FPIPCError(message:"Unsafe executable: \(path)")}
    let p=Process(),out=Pipe(),err=Pipe(),group=DispatchGroup(),result=FPBytes(),diagnostics=FPBytes()
    p.executableURL=URL(fileURLWithPath:path);p.arguments=arguments;p.standardOutput=out;p.standardError=err
    try fpRunChild(p);defer {fpUntrackChild(p)}
    for (pipe,buffer) in [(out,result),(err,diagnostics)] {
        group.enter();DispatchQueue.global().async {
            while true {let data=pipe.fileHandleForReading.availableData;if data.isEmpty {break};buffer.append(data)}
            group.leave()
        }
    }
    let timer=DispatchSource.makeTimerSource(queue:.global());timer.schedule(deadline: .now() + .seconds(seconds))
    timer.setEventHandler {
        fpTerminateChild(p)
        DispatchQueue.global().asyncAfter(deadline:.now()+3){fpKillChildGroup(p)}
    };timer.resume()
    p.waitUntilExit();group.wait();timer.cancel()
    guard p.terminationReason == .exit, p.terminationStatus==0 else {
        let stage=URL(fileURLWithPath:path).lastPathComponent + ":" + (arguments.first ?? "run")
        let reason=p.terminationReason == .uncaughtSignal ? "signal" : "exit"
        // Do not log arguments: signing inputs and account identifiers are private.
        NSLog("Sheng fingerprint subprocess %@ %@=%d",stage,reason,p.terminationStatus)
        let details=String(decoding:diagnostics.value().suffix(4096),as:UTF8.self)
        throw FPIPCError(message:"\(stage) \(reason)=\(p.terminationStatus)\n\(details)")
    }
    return result.value()
}
func fpTokenRun(_ arguments:[String]) throws -> Data {try fpProcess(tokenHelper,arguments)}
func fpVerifiedSignature(_ digest:Data) throws -> Data {
    guard digest.count==32 else {throw FPIPCError(message:"Invalid signing digest")}
    let data=try fpPrivateRead(fpIdentityCertificate)
    guard let cert=SecCertificateCreateWithData(nil,data as CFData),let key=SecCertificateCopyKey(cert) else {throw FPIPCError(message:"Missing token certificate")}
    let signature=try fpUnhex(String(decoding:fpTokenRun(["sign",fpHex(digest)]),as:UTF8.self))
    guard SecKeyVerifySignature(key,.ecdsaSignatureDigestX962SHA256,digest as CFData,signature as CFData,nil) else {throw FPIPCError(message:"Hardware signature did not verify")}
    return signature
}
// Hardware adapter for OpenHanko's VERIFY -> SIGN lifecycle. A child owns one
// live KeyMint operation and its HAT; no authorization secret leaves that child.
// Public, non-authorizing telemetry. Keep stderr, HATs and key inputs private.
private final class FPAuthNotice: @unchecked Sendable {
    static let shared = FPAuthNotice()
    private let lock = NSLock()
    private var active = ""
    private var ended = false
    private var matched = false
    private var owner: UInt32 = 0
    func begin() -> String {
        lock.lock(); defer { lock.unlock() }
        active = UUID().uuidString; ended = false; matched = false
        let uidData = try? fpPrivateRead(URL(fileURLWithPath: "/var/db/sheng-fp/owner_uid"))
        owner = uidData.flatMap { UInt32(String(decoding: $0, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)) } ?? 0
        write("preparing")
        return active
    }
    private func write(_ phase: String) {
        let item: [String: Any] = ["operation": active, "phase": phase, "owner": owner,
                                  "updated": ProcessInfo.processInfo.systemUptime]
        do {
            let data = try JSONSerialization.data(withJSONObject: item)
            let url = URL(fileURLWithPath: "/var/run/sheng-fp-auth.json")
            try data.write(to: url, options: .atomic)
            guard chmod(url.path, 0o644) == 0 else { throw FPIPCError(message: "Cannot publish fingerprint prompt") }
        } catch { NSLog("Sheng fingerprint prompt state unavailable") }
    }
    func update(_ id: String, _ phase: String) {
        let allowed = ["waiting", "processing", "matched", "success", "no-match", "timeout", "error", "cancelled"]
        guard allowed.contains(phase) else { return }
        lock.lock(); defer { lock.unlock() }
        guard active == id, !ended else { return }
        if matched, ["waiting", "processing"].contains(phase) { return }
        if phase == "matched" { matched = true }
        ended = ["success", "no-match", "timeout", "error", "cancelled"].contains(phase)
        write(phase)
    }
}
private final class FPTokenTransaction: @unchecked Sendable {
    let process=Process(),input=Pipe(),output=Pipe(),diagnostics=FPBytes()
    private var watchdog:DispatchSourceTimer?
    let agreement:Bool
    let notice: String
    private let diagnosticsFinished = DispatchGroup()
    init(agreement:Bool=false) throws {
        self.agreement=agreement
        var st=stat()
        guard lstat(tokenHelper,&st)==0,st.st_mode&S_IFMT==S_IFREG,st.st_uid==0,st.st_mode&0o022==0 else {throw FPIPCError(message:"Unsafe token helper")}
        notice = FPAuthNotice.shared.begin()
        let err=Pipe()
        process.executableURL=URL(fileURLWithPath:tokenHelper);process.arguments=[agreement ? "session-agreement" : "session"]
        process.standardInput=input;process.standardOutput=output;process.standardError=err
        // Closing a card while sending SIGN must not deliver SIGPIPE to the daemon.
        guard fcntl(input.fileHandleForWriting.fileDescriptor,F_SETNOSIGPIPE,1)==0 else {
            FPAuthNotice.shared.update(notice, "error")
            throw FPIPCError(message:"Cannot protect token pipe")
        }
        do { try fpRunChild(process) }
        catch { FPAuthNotice.shared.update(notice, "error"); throw error }
        let child=process,buffer=diagnostics,noticeID=notice,finished=diagnosticsFinished
        finished.enter()
        DispatchQueue.global().async {
            defer { finished.leave() }
            var pending = Data()
            while true {
                let data=err.fileHandleForReading.availableData
                if data.isEmpty { break }
                buffer.append(data)
                for byte in data {
                    if byte == 10 {
                        let line = String(decoding: pending, as: UTF8.self)
                        if line.hasPrefix("SHENG_FP_UI ") {
                            FPAuthNotice.shared.update(noticeID, String(line.dropFirst(12)))
                        }
                        pending.removeAll(keepingCapacity: true)
                    } else if pending.count < 4096 { pending.append(byte) }
                }
            }
            child.waitUntilExit();fpUntrackChild(child)
        }
        let timer=DispatchSource.makeTimerSource(queue:.global())
        timer.schedule(deadline:.now()+35)
        timer.setEventHandler {if child.isRunning {fpTerminateChild(child);DispatchQueue.global().asyncAfter(deadline:.now()+3){if child.isRunning {fpKillChildGroup(child)}}}}
        watchdog=timer;timer.resume()
    }
    func line(seconds:Double,maximum:Int) throws -> Data {
        let deadline=ProcessInfo.processInfo.systemUptime+seconds
        var bytes=Data()
        while bytes.count<=maximum && ProcessInfo.processInfo.systemUptime<deadline {
            var descriptor=pollfd(fd:output.fileHandleForReading.fileDescriptor,events:Int16(POLLIN),revents:0)
            let result=poll(&descriptor,1,100)
            if result<0 {if errno==EINTR {continue};break}
            if result==0 {continue}
            var byte:UInt8=0
            let count=Darwin.read(descriptor.fd,&byte,1)
            if count != 1 {break}
            if byte==10 {return bytes}
            bytes.append(byte)
        }
        let details=String(decoding:diagnostics.value().suffix(2048),as:UTF8.self)
        throw FPIPCError(message:"Token operation ended or timed out\n\(details)")
    }
    func authenticate() throws {
        do {
            guard try line(seconds:20,maximum:5)==Data("ready".utf8) else {throw FPIPCError(message:"Token authentication failed")}
            FPAuthNotice.shared.update(notice, "matched")
        } catch {
            // stdout EOF can arrive before the stderr consumer reads the final
            // no-match/timeout marker. Preserve that specific terminal result.
            _ = diagnosticsFinished.wait(timeout: .now() + 0.2)
            FPAuthNotice.shared.update(notice, "error"); throw error
        }
    }
    func finish(_ digest:Data) throws -> Data {
        guard digest.count==(agreement ? 65 : 32) else {throw FPIPCError(message:"Invalid operation input")}
        try input.fileHandleForWriting.write(contentsOf:digest)
        try input.fileHandleForWriting.close()
        let signature=try fpUnhex(String(decoding:line(seconds:8,maximum:agreement ? 64 : 160),as:UTF8.self))
        process.waitUntilExit()
        guard process.terminationReason == .exit,process.terminationStatus==0 else {throw FPIPCError(message:"Token signing failed")}
        return signature
    }
    func completed() { FPAuthNotice.shared.update(notice, "success") }
    func failed() { FPAuthNotice.shared.update(notice, "error") }
    func cancel() {
        FPAuthNotice.shared.update(notice, "cancelled")
        try? input.fileHandleForWriting.close()
        if process.isRunning {
            fpTerminateChild(process)
            let deadline=ProcessInfo.processInfo.systemUptime+3
            while process.isRunning && ProcessInfo.processInfo.systemUptime<deadline {usleep(20000)}
            if process.isRunning {fpKillChildGroup(process)}
        }
    }
    deinit {watchdog?.cancel();cancel()}
}
final class FPTokenReaderBackend: @unchecked Sendable {
    private let lock=NSLock()
    private var transaction:FPTokenTransaction?
    func cancel() {
        lock.lock();let previous=transaction;transaction=nil;lock.unlock()
        previous?.cancel()
    }
    func authenticate(agreement:Bool=false) -> Bool {
        cancel()
        var currentTransaction:FPTokenTransaction?
        do {
            let next=try FPTokenTransaction(agreement:agreement)
            currentTransaction=next
            lock.lock();transaction=next;lock.unlock()
            try next.authenticate()
            lock.lock();let current=transaction===next;lock.unlock()
            if !current {next.cancel()};return current
        } catch {
            let details=currentTransaction.map {String(decoding:$0.diagnostics.value().suffix(1024),as:UTF8.self).trimmingCharacters(in:.whitespacesAndNewlines)} ?? ""
            cancel()
            if details.isEmpty {NSLog("Sheng token device verification failed: %@",error.localizedDescription)}
            else {NSLog("Sheng token device verification failed: %@ (%@)",error.localizedDescription,details)}
            return false
        }
    }
    func sign(_ digest:Data) -> Data? {
        lock.lock();let current=transaction;transaction=nil;lock.unlock()
        guard let current else {return nil};defer {current.cancel()}
        guard !current.agreement else {return nil}
        do {
            let signature=try current.finish(digest)
            let data=try fpPrivateRead(fpIdentityCertificate)
            guard let cert=SecCertificateCreateWithData(nil,data as CFData),let key=SecCertificateCopyKey(cert),
                  SecKeyVerifySignature(key,.ecdsaSignatureDigestX962SHA256,digest as CFData,signature as CFData,nil) else {throw FPIPCError(message:"Hardware signature did not verify")}
            current.completed()
            return signature
        } catch {
            current.failed()
            let details=String(decoding:current.diagnostics.value().suffix(1024),as:UTF8.self).trimmingCharacters(in:.whitespacesAndNewlines)
            if details.isEmpty {NSLog("Sheng token signature failed: %@",error.localizedDescription)}
            else {NSLog("Sheng token signature failed: %@ (%@)",error.localizedDescription,details)}
            return nil
        }
    }
    func agree(_ point:Data) -> Data? {
        lock.lock();let current=transaction;transaction=nil;lock.unlock()
        guard let current else {return nil};defer {current.cancel()}
        guard current.agreement,point.count==65,point.first==4,
              (try? P256.KeyAgreement.PublicKey(x963Representation:point)) != nil else {return nil}
        do {
            let secret=try current.finish(point)
            guard secret.count==32 else {throw FPIPCError(message:"Invalid hardware agreement result")}
            current.completed()
            return secret
        } catch {
            current.failed()
            NSLog("Sheng token key agreement failed: %@",error.localizedDescription)
            return nil
        }
    }

}

func fpIdentityHash() throws -> String {
    let data=try fpPrivateRead(fpIdentityCertificate)
    guard let cert=SecCertificateCreateWithData(nil,data as CFData),let key=SecCertificateCopyKey(cert),
          let raw=SecKeyCopyExternalRepresentation(key,nil) as Data? else {throw FPIPCError(message:"Missing token public key")}
    return fpHex(Data(Insecure.SHA1.hash(data:raw)))
}
func fpIdentityMaterialReady() -> Bool {
    guard let _=try? fpPrivateRead(fpIdentityDirectory.appendingPathComponent("authentication.blob")),
          let spki=try? fpPrivateRead(fpIdentityDirectory.appendingPathComponent("authentication.spki")),spki.count==91,
          let data=try? fpPrivateRead(fpIdentityCertificate),let cert=SecCertificateCreateWithData(nil,data as CFData),
          let key=SecCertificateCopyKey(cert),let raw=SecKeyCopyExternalRepresentation(key,nil) as Data? else {return false}
    return raw.count==65 && raw==spki.suffix(65)
}
func fpHex(_ data: Data) -> String { data.map { String(format: "%02x", $0) }.joined() }
func fpUnhex(_ text: String) throws -> Data {
    let bytes = Array(text.trimmingCharacters(in: .whitespacesAndNewlines).utf8)
    guard !bytes.isEmpty, bytes.count <= 32768, bytes.count % 2 == 0 else { throw FPIPCError(message: "Invalid token response") }
    var result = Data()
    func digit(_ b: UInt8) -> UInt8? {
        switch b { case 48...57: return b-48; case 97...102: return b-87; case 65...70: return b-55; default: return nil }
    }
    for i in stride(from: 0, to: bytes.count, by: 2) {
        guard let high=digit(bytes[i]), let low=digit(bytes[i+1]) else { throw FPIPCError(message: "Invalid token encoding") }
        result.append(high*16+low)
    }
    return result
}
private func der(_ tag: UInt8, _ body: Data) -> Data {
    let n=body.count; var length=Data()
    if n<128 { length.append(UInt8(n)) }
    else if n<256 { length.append(contentsOf: [0x81,UInt8(n)]) }
    else { length.append(contentsOf: [0x82,UInt8(n>>8),UInt8(n&255)]) }
    return Data([tag])+length+body
}
func fpCreateIdentity(progress:(String) throws -> Void = {_ in}) throws {
    if fpIdentityMaterialReady() {return}
    try progress("请触摸侧边指纹，生成硬件身份")
    _ = try fpTokenRun(["provision"])
    try progress("正在读取 KeyMint 公钥")
    let spki = try fpUnhex(String(decoding: fpTokenRun(["public"]), as: UTF8.self))
    try fpWriteCertificate(spki:spki,to:fpIdentityCertificate,progress:progress)
}
private func fpWriteCertificate(spki:Data,to destination:URL,progress:(String) throws -> Void) throws {
    // KeyMint EXPORT X.509 for EC P-256 has this exact SPKI algorithm prefix.
    let prefix = Data([0x30,0x59,0x30,0x13,0x06,0x07,0x2a,0x86,0x48,0xce,0x3d,0x02,0x01,0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x03,0x01,0x07,0x03,0x42,0x00])
    guard spki.count == 91, spki.starts(with:prefix), spki[26] == 4 else { throw FPIPCError(message: "KeyMint returned unexpected EC public key") }
    let attrs: [CFString:Any] = [kSecAttrKeyType:kSecAttrKeyTypeECSECPrimeRandom,kSecAttrKeyClass:kSecAttrKeyClassPublic,kSecAttrKeySizeInBits:256]
    var error: Unmanaged<CFError>?
    guard let publicKey=SecKeyCreateWithData(spki.suffix(65) as CFData,attrs as CFDictionary,&error) else { throw FPIPCError(message: "Invalid KeyMint public key") }
    if let existing=try? fpPrivateRead(destination), let cert=SecCertificateCreateWithData(nil,existing as CFData),
       let key=SecCertificateCopyKey(cert), let raw=SecKeyCopyExternalRepresentation(key,nil) as Data?, raw==spki.suffix(65) { return }
    let signatureAlgorithm=der(0x30,Data([0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x04,0x03,0x02]))
    let commonName=der(0x30,der(0x31,der(0x30,Data([0x06,0x03,0x55,0x04,0x03])+der(0x0c,Data("Sheng Fingerprint".utf8)))))
    let validity=der(0x30,der(0x17,Data("260101000000Z".utf8))+der(0x17,Data("460101000000Z".utf8)))
    var serial=Data(SHA256.hash(data:spki).prefix(16));serial[0] &= 0x7f;serial[0] |= 1
    let tbs=der(0x30,der(0xa0,der(0x02,Data([2])))+der(0x02,serial)+signatureAlgorithm+commonName+validity+commonName+spki)
    let digest=Data(SHA256.hash(data:tbs))
    try progress("请先抬起手指，再次触摸侧边指纹，签署身份凭据")
    let signature=try fpUnhex(String(decoding:fpTokenRun(["sign",fpHex(digest)]),as:UTF8.self))
    let verificationKey:SecKey
    if destination==fpIdentityCertificate {verificationKey=publicKey}
    else {
        let signerData=try fpPrivateRead(fpIdentityCertificate)
        guard let signer=SecCertificateCreateWithData(nil,signerData as CFData),let key=SecCertificateCopyKey(signer) else {throw FPIPCError(message:"Missing certificate signing identity")}
        verificationKey=key
    }
    guard SecKeyVerifySignature(verificationKey,.ecdsaSignatureDigestX962SHA256,digest as CFData,signature as CFData,&error) else { throw FPIPCError(message:"KeyMint signature did not verify; identity not published") }
    let certificate=der(0x30,tbs+signatureAlgorithm+der(0x03,Data([0])+signature))
    guard SecCertificateCreateWithData(nil,certificate as CFData) != nil else { throw FPIPCError(message:"Invalid generated certificate") }
    var directory=stat()
    guard lstat(fpIdentityDirectory.path,&directory)==0,directory.st_mode&S_IFMT==S_IFDIR,directory.st_uid==0,directory.st_mode&0o077==0 else {throw FPIPCError(message:"Unsafe token directory")}
    let previous=umask(0o077);defer {umask(previous)}
    try certificate.write(to:destination,options:.atomic)
    try FileManager.default.setAttributes([.posixPermissions:0o600],ofItemAtPath:destination.path)
}

let fpAgreementCertificate=fpIdentityDirectory.appendingPathComponent("key-management.der")
func fpAgreementMaterialReady() -> Bool {
    guard (try? fpPrivateRead(fpIdentityDirectory.appendingPathComponent("key-management.blob"))) != nil,
          let spki=try? fpPrivateRead(fpIdentityDirectory.appendingPathComponent("key-management.spki")),spki.count==91,
          let qualified=try? fpPrivateRead(fpIdentityDirectory.appendingPathComponent("key-management.qualified")),qualified==spki,
          let data=try? fpPrivateRead(fpAgreementCertificate),let cert=SecCertificateCreateWithData(nil,data as CFData),
          let key=SecCertificateCopyKey(cert),let raw=SecKeyCopyExternalRepresentation(key,nil) as Data? else {return false}
    return raw.count==65 && raw==spki.suffix(65)
}
func fpCreateAgreementIdentity(progress:(String) throws -> Void) throws {
    if fpAgreementMaterialReady(){return}
    try progress("请触摸侧边指纹，准备钥匙串硬件密钥")
    _ = try fpTokenRun(["provision-agreement"])
    let spki=try fpUnhex(String(decoding:fpTokenRun(["public-agreement"]),as:UTF8.self))
    guard spki.count==91,spki[26]==4 else {throw FPIPCError(message:"Invalid key-management public key")}
    let peer=try P256.KeyAgreement.PublicKey(x963Representation:spki.suffix(65))
    let probe=P256.KeyAgreement.PrivateKey()
    var expected=try probe.sharedSecretFromKeyAgreement(with:peer).withUnsafeBytes{Data($0)}
    defer {expected.resetBytes(in:0..<expected.count)}
    try progress("请抬起再触摸指纹，验证硬件密钥协商")
    let transaction=try FPTokenTransaction(agreement:true);defer {transaction.cancel()}
    try transaction.authenticate()
    var actual=try transaction.finish(probe.publicKey.x963Representation)
    defer {actual.resetBytes(in:0..<actual.count)}
    guard actual.count==32,actual==expected else {throw FPIPCError(message:"Hardware ECDH did not verify")}
    // The ephemeral test key never protects persistent data. Only agreement
    // capability metadata is stored; the shared secret never reaches a file.
    try fpWriteCertificate(spki:spki,to:fpAgreementCertificate,progress:progress)
    let marker=fpIdentityDirectory.appendingPathComponent("key-management.qualified")
    try spki.write(to:marker,options:.atomic)
    try FileManager.default.setAttributes([.posixPermissions:0o600],ofItemAtPath:marker.path)
}
