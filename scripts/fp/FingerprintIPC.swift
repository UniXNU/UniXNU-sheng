// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin

let fpSocketPath = "/var/run/org.unixnu.sheng-fingerprint.sock"

struct FPIPCError: Error, LocalizedError {
    let message: String
    var errorDescription: String? { message }
}

enum FPIPCClientRole: Equatable {
    case localUser(uid_t)
    case securityAgent
}

let fpUserActions: Set<String> = [
    "status", "list", "enroll", "delete", "rename",
    "screensaver-enable", "screensaver-disable",
    "admin-enable", "admin-disable",
]

let fpAuthActions: Set<String> = [
    "auth-identify", "auth-cancel",
]

func fpResolveSecurityAgentUID() -> uid_t {
    if let pw = getpwnam("_securityagent") {
        return pw.pointee.pw_uid
    }
    return 92
}

func fpValidateRequest(peerUID: uid_t, securityAgentUID: uid_t, args: [String]) -> FPIPCClientRole? {
    guard args.count >= 3, args.count <= 7 else { return nil }
    guard args[1] == "--request", UUID(uuidString: args[2]) != nil else { return nil }
    guard args.dropFirst(3).allSatisfy({ $0.utf8.count <= 320 }) else { return nil }
    guard !args.contains("--uid"), !args.contains("--auth-client") else { return nil }

    let action = args[0]
    if peerUID == securityAgentUID {
        guard fpAuthActions.contains(action) else { return nil }
        if action == "auth-identify" {
            guard args.count == 5, args[3] == "--mode",
                  args[4] == "unlock" || args[4] == "admin" else { return nil }
        } else {
            guard args.count == 3 else { return nil }
        }
        return .securityAgent
    }

    if peerUID >= 500 && peerUID < 65534 {
        guard fpUserActions.contains(action) else { return nil }
        return .localUser(peerUID)
    }
    return nil
}

func fpAddress() -> sockaddr_un {
    var a = sockaddr_un()
    a.sun_family = sa_family_t(AF_UNIX)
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
        if byte == 10 { return data }
        data.append(byte)
    }
    throw FPIPCError(message: "指纹服务消息过大")
}

func fpWrite(_ fd: Int32, _ data: Data) throws {
    var framed = data
    framed.append(10)
    try framed.withUnsafeBytes { bytes in
        var offset = 0
        while offset < bytes.count {
            let n = Darwin.write(fd, bytes.baseAddress!.advanced(by: offset), bytes.count - offset)
            if n < 0 && errno == EINTR { continue }
            guard n > 0 else { throw FPIPCError(message: "无法写入指纹服务") }
            offset += n
        }
    }
}

func fpRequest(_ arguments: [String]) throws -> String {
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { throw FPIPCError(message: "无法连接指纹系统服务") }
    defer { close(fd) }
    fpTimeout(fd)
    var a = fpAddress()
    let rc = withUnsafePointer(to: &a) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
        }
    }
    guard rc == 0 else { throw FPIPCError(message: "指纹系统服务未启动，请检查系统构建和 launchd 服务") }
    var peer: uid_t = 0, group: gid_t = 0
    guard getpeereid(fd, &peer, &group) == 0, peer == 0 else { throw FPIPCError(message: "不可信的指纹服务") }
    try fpWrite(fd, JSONSerialization.data(withJSONObject: arguments))
    return try fpReceiveResult(fd)
}

func fpReceiveResult(_ fd: Int32) throws -> String {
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

final class ActiveAuthRegistry {
    private let lock = NSLock()
    private var pids = [String: pid_t]()

    func register(request: String, pid: pid_t) {
        lock.lock()
        pids[request] = pid
        lock.unlock()
    }

    func unregister(request: String) {
        lock.lock()
        pids.removeValue(forKey: request)
        lock.unlock()
    }

    func cancel(request: String) -> Bool {
        lock.lock()
        let pid = pids.removeValue(forKey: request)
        lock.unlock()
        guard let pid = pid, pid > 0 else { return false }
        _ = kill(pid, SIGTERM)
        return true
    }
}

func fpServe() throws -> Never {
    guard geteuid() == 0 else { throw FPIPCError(message: "Root service required") }
    let securityAgentUID = fpResolveSecurityAgentUID()
    let activeAuth = ActiveAuthRegistry()

    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { throw FPIPCError(message: "socket failed") }
    // /var/run is root-owned; only our root daemon creates this endpoint.
    unlink(fpSocketPath)
    var a = fpAddress()
    let rc = withUnsafePointer(to: &a) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
        }
    }
    guard rc == 0, chmod(fpSocketPath, 0o666) == 0, listen(fd, 8) == 0 else {
        throw FPIPCError(message: "bind/listen failed")
    }
    let connections = DispatchSemaphore(value: 8)
    while true {
        let client = accept(fd, nil, nil)
        if client < 0 { if errno == EINTR { continue }; throw FPIPCError(message: "accept failed") }
        guard connections.wait(timeout: .now()) == .success else { close(client); continue }
        // Concurrent connections cannot stall the service. The manager's flock
        // rejects concurrent actions; SO_RCVTIMEO bounds incomplete clients.
        DispatchQueue.global().async {
            defer { close(client); connections.signal() }
            fpTimeout(client, 5)
            do {
                var uid: uid_t = 0, gid: gid_t = 0
                guard getpeereid(client, &uid, &gid) == 0 else {
                    throw FPIPCError(message: "Peer credential check failed")
                }
                guard let args = try JSONSerialization.jsonObject(with: fpRead(client)) as? [String],
                      let role = fpValidateRequest(peerUID: uid, securityAgentUID: securityAgentUID, args: args) else {
                    throw FPIPCError(message: "Invalid or unauthorized request")
                }

                if role == .securityAgent && args[0] == "auth-cancel" {
                    let cancelled = activeAuth.cancel(request: args[2])
                    let body = try String(decoding: JSONSerialization.data(withJSONObject: ["cancelled": cancelled]), as: UTF8.self)
                    try fpWrite(client, JSONSerialization.data(withJSONObject: ["result": body]))
                    return
                }

                let proc = Process(), pipe = Pipe()
                proc.executableURL = URL(fileURLWithPath: "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-manager")
                switch role {
                case .localUser(let userUID):
                    proc.arguments = args + ["--uid", String(userUID)]
                case .securityAgent:
                    proc.arguments = args + ["--auth-client"]
                }
                proc.standardOutput = pipe
                proc.standardError = pipe
                try proc.run()

                if role == .securityAgent {
                    activeAuth.register(request: args[2], pid: proc.processIdentifier)
                }
                defer {
                    if role == .securityAgent {
                        activeAuth.unregister(request: args[2])
                    }
                }

                var previous = Data()
                let progressURL: URL? = {
                    if case .localUser(let userUID) = role {
                        return URL(fileURLWithPath: "/var/run/sheng-fp-ui-\(userUID).json")
                    }
                    return nil
                }()
                var lastBeat = ProcessInfo.processInfo.systemUptime
                while proc.isRunning {
                    if let progressURL = progressURL,
                       let data = try? Data(contentsOf: progressURL), data != previous,
                       let state = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                       state["request"] as? String == args[2] {
                        try fpWrite(client, JSONSerialization.data(withJSONObject: ["activity": true]))
                        previous = data
                    } else if role == .securityAgent && ProcessInfo.processInfo.systemUptime - lastBeat >= 1.0 {
                        try fpWrite(client, JSONSerialization.data(withJSONObject: ["activity": true]))
                        lastBeat = ProcessInfo.processInfo.systemUptime
                    }
                    Thread.sleep(forTimeInterval: 0.1)
                }
                let output = pipe.fileHandleForReading.readDataToEndOfFile()
                proc.waitUntilExit()
                let text = String(decoding: output, as: UTF8.self)
                try fpWrite(client, JSONSerialization.data(withJSONObject: [proc.terminationStatus == 0 ? "result" : "error": text]))
            } catch {
                try? fpWrite(client, JSONSerialization.data(withJSONObject: ["error": error.localizedDescription]))
            }
        }
    }
}
