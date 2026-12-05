// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin
let fpSocketPath = "/var/run/org.unixnu.sheng-fingerprint.sock"
private final class FPProcessStore: @unchecked Sendable {
    let lock=NSLock()
    var children:[Int32:Process]=[:]
    var cancelled=false
    func start(_ child:Process) throws {lock.lock();defer {lock.unlock()};guard !cancelled else {throw FPIPCError(message:"操作已取消")};try child.run();children[child.processIdentifier]=child}
    func remove(_ child:Process) {lock.lock();children.removeValue(forKey:child.processIdentifier);lock.unlock()}
    func cancel() {
        lock.lock();cancelled=true;let active=Array(children.values);lock.unlock()
        for child in active {fpTerminateChild(child)}
        let deadline=ProcessInfo.processInfo.systemUptime+3
        while active.contains(where:{$0.isRunning}) && ProcessInfo.processInfo.systemUptime<deadline {usleep(20000)}
        for child in active {fpKillChildGroup(child)}
    }
}
private let fpChildren=FPProcessStore()
private var fpCancellation:DispatchSourceSignal?
private let fpManagerExecutable="/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-manager"
func fpRunChild(_ child:Process) throws {
    guard let path=child.executableURL?.path else {throw FPIPCError(message:"Missing fixed helper")}
    let arguments=child.arguments ?? []
    // launchd does not guarantee HOME. ctkbind uses getenv("HOME")/realpath
    // to initialize its sandbox and exits EX_CONFIG before pairing if absent.
    // Derive this from effective credentials, never from an IPC argument.
    guard let pw=getpwuid(geteuid()),let home=pw.pointee.pw_dir,let name=pw.pointee.pw_name else {
        throw FPIPCError(message:"Fixed helper account environment unavailable")
    }
    var environment=ProcessInfo.processInfo.environment
    environment["HOME"]=String(cString:home)
    environment["USER"]=String(cString:name)
    environment["LOGNAME"]=String(cString:name)
    child.environment=environment
    child.executableURL=URL(fileURLWithPath:fpManagerExecutable)
    child.arguments=["--exec-fixed",path]+arguments
    try fpChildren.start(child)
}
func fpTerminateChild(_ child:Process) {
    _=kill(-child.processIdentifier,SIGTERM)
    if child.isRunning {child.terminate()}
}
func fpKillChildGroup(_ child:Process) {
    _=kill(-child.processIdentifier,SIGKILL)
    if child.isRunning {_=kill(child.processIdentifier,SIGKILL)}
}
func fpExecFixed(_ arguments:[String]) -> Never {
    let allowed=["/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-cli",
        "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-token",
        "/usr/sbin/sc_auth","/usr/bin/codesign",
        "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"]
    let extra=Array(arguments.dropFirst())
    var contextAllowed=false
    if arguments.first=="/usr/bin/pluginkit" {
        contextAllowed=extra==["-m","-i","org.unixnu.sheng.fingerprint.token"]
    }
    if arguments.first=="/bin/launchctl",extra.count>=2,extra[0]=="asuser",
       let uid=UInt32(extra[1]),uid>=500,uid<65534,let pw=getpwuid(uid),let name=pw.pointee.pw_name {
        let query=extra==["asuser",String(uid),"/usr/bin/sudo","-n","-H","-u","#\(uid)","/usr/sbin/sc_auth","identities","--owner-query"]
        // The pairing form has only a fixed owner and a SHA1 public-key hash.
        let ownerPair=extra.count==8 && Array(extra.prefix(7))==["asuser",String(uid),"/usr/sbin/sc_auth","pair","-u",String(cString:name),"-h"] &&
            extra[7].utf8.count==40 && extra[7].utf8.allSatisfy({(48...57).contains($0)||(65...70).contains($0)||(97...102).contains($0)})
        // Queries drop credentials with sudo -H; pairing keeps root credentials
        // in the same owner's bootstrap namespace. No root namespace fallback.
        guard query || ownerPair else {exit(126)}
        let ownerURL=URL(fileURLWithPath:"/var/db/sheng-fp/owner_uid")
        let fd=open(ownerURL.path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW)
        if fd>=0 {
            defer {close(fd)}
            var metadata=stat(),bytes=[UInt8](repeating:0,count:32)
            if fstat(fd,&metadata)==0,metadata.st_mode&S_IFMT==S_IFREG,
               metadata.st_uid==0,metadata.st_mode&0o077==0,metadata.st_nlink==1,
               metadata.st_size>0,metadata.st_size<32 {
                let count=read(fd,&bytes,bytes.count)
                contextAllowed=count==metadata.st_size &&
                    String(decoding:bytes.prefix(max(0,count)),as:UTF8.self).trimmingCharacters(in:.whitespacesAndNewlines)==String(uid)
            }
        }
    }
    guard geteuid()==0,let path=arguments.first,(allowed.contains(path)||contextAllowed),arguments.count<=16,
          arguments.allSatisfy({$0.utf8.count<=4096}) else {exit(126)}
    var st=stat()
    guard lstat(path,&st)==0,st.st_mode&S_IFMT==S_IFREG,st.st_uid==0,st.st_mode&0o022==0 else {exit(126)}
    signal(SIGTERM,SIG_DFL)
    guard setpgid(0,0)==0 else {exit(126)}
    let executionArguments=path=="/bin/launchctl" && arguments.last=="--owner-query" ? Array(arguments.dropLast()) : arguments
    let strings=executionArguments.map {strdup($0)}+[nil]
    strings.withUnsafeBufferPointer {pointer in path.withCString {p in _=execv(p,pointer.baseAddress!)}}
    for string in strings {free(string)}
    exit(127)
}
func fpUntrackChild(_ child:Process) {fpChildren.remove(child)}
func fpEnableCancellation() {
    signal(SIGTERM,SIG_IGN)
    let source=DispatchSource.makeSignalSource(signal:SIGTERM,queue:.global())
    source.setEventHandler {fpChildren.cancel();exit(143)}
    source.resume();fpCancellation=source
}
private final class FPIPCOutput: @unchecked Sendable {
    let lock=NSLock()
    var data=Data()
    func append(_ bytes:Data) {lock.lock();defer {lock.unlock()};if data.count<8192 {data.append(bytes.prefix(8192-data.count))}}
    func value()->Data {lock.lock();defer {lock.unlock()};return data}
}
struct FPIPCError: Error, LocalizedError {
    let message: String
    var errorDescription: String? { message }
}
func fpAddress() -> sockaddr_un {
    var a = sockaddr_un(); a.sun_family = sa_family_t(AF_UNIX)
    let bytes = Array(fpSocketPath.utf8) + [0]
    a.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
    withUnsafeMutableBytes(of: &a.sun_path) { $0.copyBytes(from: bytes) }
    return a
}
func fpTimeout(_ fd: Int32, _ seconds: Int = 300) {
    var timeout = timeval(tv_sec: seconds, tv_usec: 0)
    _ = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout.size(ofValue: timeout)))
    _ = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout.size(ofValue: timeout)))
    var yes: Int32 = 1
    _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout.size(ofValue: yes)))
}
func fpRead(_ fd: Int32) throws -> Data {
    var data = Data(), byte: UInt8 = 0
    while data.count < 16384 {
        let n = Darwin.read(fd, &byte, 1)
        if n < 0 && errno == EINTR { continue }
        guard n == 1 else { throw FPIPCError(message: "指纹服务响应中断或超时") }
        if byte == 10 { return data }; data.append(byte)
    }
    throw FPIPCError(message: "指纹服务消息过大")
}
func fpWrite(_ fd: Int32, _ data: Data) throws {
    var framed = data; framed.append(10)
    try framed.withUnsafeBytes { bytes in
        var offset = 0
        while offset < bytes.count {
            let n = Darwin.write(fd, bytes.baseAddress!.advanced(by: offset), bytes.count - offset)
            if n < 0 && errno == EINTR { continue }
            guard n > 0 else { throw FPIPCError(message: "无法写入指纹服务") }; offset += n
        }
    }
}
func fpRequest(_ arguments: [String]) throws -> String {
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { throw FPIPCError(message: "无法连接指纹系统服务") }
    defer { close(fd) }; fpTimeout(fd)
    var a = fpAddress()
    let rc = withUnsafePointer(to: &a) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) } }
    guard rc == 0 else { throw FPIPCError(message: "指纹系统服务未启动，请检查系统构建和 launchd 服务") }
    var peer: uid_t = 0, group: gid_t = 0
    guard getpeereid(fd, &peer, &group) == 0, peer == 0 else { throw FPIPCError(message: "不可信的指纹服务") }
    try fpWrite(fd, JSONSerialization.data(withJSONObject: arguments))
    return try fpReceiveResult(fd)
}
func fpReceiveResult(_ fd:Int32) throws -> String {
    // Only service-reported activity renews the receive timeout. Continuous
    // enrollment can exceed 300 seconds; a silent hung service still times out.
    while true {
        let response = try JSONSerialization.jsonObject(with: fpRead(fd)) as? [String: Any]
        if response?["activity"] as? Bool == true { continue }
        if let error = response?["error"] as? String { throw FPIPCError(message: error) }
        guard let result = response?["result"] as? String else { throw FPIPCError(message: "无效的指纹服务响应") }
        return result
    }
}

private func fpClientDisconnected(_ fd: Int32) -> Bool {
    var pfd = pollfd(fd: fd, events: Int16(POLLIN | POLLHUP | POLLERR), revents: 0)
    let rc = poll(&pfd, 1, 0)
    if rc > 0 {
        if (pfd.revents & Int16(POLLHUP | POLLERR | POLLNVAL)) != 0 { return true }
        if (pfd.revents & Int16(POLLIN)) != 0 {
            var byte: UInt8 = 0
            let peek = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT)
            if peek == 0 { return true }
        }
    }
    return false
}

func fpServe(onStartup: (() -> Void)? = nil) throws -> Never {
    guard geteuid() == 0 else { throw FPIPCError(message: "Root service required") }
    onStartup?()
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { throw FPIPCError(message: "socket failed") }
    // /var/run is root-owned; only our root daemon creates this endpoint.
    unlink(fpSocketPath)
    var a = fpAddress()
    let rc = withUnsafePointer(to: &a) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) } }
    guard rc == 0, chmod(fpSocketPath, 0o666) == 0, listen(fd, 8) == 0 else { throw FPIPCError(message: "bind/listen failed") }
    let connections = DispatchSemaphore(value: 8)
    while true {
        let client = accept(fd, nil, nil)
        if client < 0 { if errno == EINTR { continue }; throw FPIPCError(message: "accept failed") }
        guard connections.wait(timeout: .now()) == .success else { close(client); continue }
        // Concurrent connections cannot stall the service. The manager's flock
        // rejects concurrent actions; SO_RCVTIMEO bounds incomplete clients.
        DispatchQueue.global().async {
            defer { close(client); connections.signal() }; fpTimeout(client, 5)
            do {
                var uid: uid_t = 0, gid: gid_t = 0
                guard getpeereid(client, &uid, &gid) == 0 else { throw FPIPCError(message: "Peer check failed") }
                let isRoot = uid == 0
                guard isRoot || uid >= 500 else { throw FPIPCError(message: "Local user required") }
                guard let args = try JSONSerialization.jsonObject(with: fpRead(client)) as? [String], args.count >= 3, args.count <= 7,
                      args[1] == "--request", UUID(uuidString: args[2]) != nil,
                      args.dropFirst(3).allSatisfy({ $0.utf8.count <= 320 }),
                      !args.contains("--uid") else { throw FPIPCError(message: "Invalid request") }

                let action = args[0]
                let allowedUser = ["status","list","enroll","delete","rename","enable","disable","enable-lockscreen","disable-lockscreen","enable-login","disable-login","setup-token"]
                let allowedAuth = ["verify-sudo"]
                var targetUID = uid
                if allowedAuth.contains(action) {
                    guard isRoot, args.count == 3 else {
                        throw FPIPCError(message: "Invalid auth request")
                    }
                    let ownerStr = (try? String(contentsOfFile: "/var/db/sheng-fp/owner_uid", encoding: .utf8))?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                    guard let parsed = UInt32(ownerStr), parsed >= 500 else { throw FPIPCError(message: "Owner UID unavailable") }
                    targetUID = parsed
                } else {
                    guard uid >= 500, allowedUser.contains(action) else { throw FPIPCError(message: "Invalid request") }
                }

                let proc = Process(), pipe = Pipe()
                proc.executableURL = URL(fileURLWithPath: "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-manager")
                proc.arguments = args + ["--uid", String(targetUID)]
                proc.standardOutput = pipe; proc.standardError = pipe
                try fpChildren.start(proc);defer {fpUntrackChild(proc)}
                let output=FPIPCOutput(),drain=DispatchGroup()
                drain.enter();DispatchQueue.global().async {
                    while true {let bytes=pipe.fileHandleForReading.availableData;if bytes.isEmpty {break};output.append(bytes)}
                    drain.leave()
                }
                var previous = Data()
                let progressURL = URL(fileURLWithPath: "/var/run/sheng-fp-ui-\(targetUID).json")
                while proc.isRunning {
                    if fpClientDisconnected(client) {
                        proc.terminate()
                        proc.waitUntilExit()
                        return
                    }
                    if let data = try? Data(contentsOf: progressURL), data != previous,
                       let state = (try? JSONSerialization.jsonObject(with: data)) as? [String:Any],
                       state["request"] as? String == args[2] {
                        try fpWrite(client, JSONSerialization.data(withJSONObject: ["activity":true]))
                        previous = data
                    }
                    Thread.sleep(forTimeInterval: 0.08)
                }
                proc.waitUntilExit();drain.wait()
                let succeeded = proc.terminationReason == .exit && proc.terminationStatus == 0
                var text = String(decoding: output.value(), as: UTF8.self)
                if !succeeded && text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                    let reason = proc.terminationReason == .uncaughtSignal ? "signal" : "exit"
                    text = "Fingerprint manager \(reason)=\(proc.terminationStatus)"
                }
                let response=try JSONSerialization.data(withJSONObject: [succeeded ? "result" : "error": text])
                guard response.count<16384 else {throw FPIPCError(message:"指纹服务诊断过长，请读取本机操作日志")}
                try fpWrite(client,response)
            } catch { try? fpWrite(client, JSONSerialization.data(withJSONObject: ["error": error.localizedDescription])) }
        }
    }
}
