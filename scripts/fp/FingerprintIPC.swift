// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin
let fpSocketPath = "/var/run/org.unixnu.sheng-fingerprint.sock"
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
        guard n == 1 else { throw FPIPCError(message: "Fingerprint service response interrupted or timed out") }
        if byte == 10 { return data }; data.append(byte)
    }
    throw FPIPCError(message: "Fingerprint service message too large")
}
func fpWrite(_ fd: Int32, _ data: Data) throws {
    var framed = data; framed.append(10)
    try framed.withUnsafeBytes { bytes in
        var offset = 0
        while offset < bytes.count {
            let n = Darwin.write(fd, bytes.baseAddress!.advanced(by: offset), bytes.count - offset)
            if n < 0 && errno == EINTR { continue }
            guard n > 0 else { throw FPIPCError(message: "Failed to write to fingerprint service") }; offset += n
        }
    }
}
func fpRequest(_ arguments: [String]) throws -> String {
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { throw FPIPCError(message: "Unable to connect to fingerprint service") }
    defer { close(fd) }; fpTimeout(fd)
    var a = fpAddress()
    let rc = withUnsafePointer(to: &a) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) } }
    guard rc == 0 else { throw FPIPCError(message: "Fingerprint service is not running. Check the build and launchd service.") }
    var peer: uid_t = 0, group: gid_t = 0
    guard getpeereid(fd, &peer, &group) == 0, peer == 0 else { throw FPIPCError(message: "Untrusted fingerprint service") }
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
        guard let result = response?["result"] as? String else { throw FPIPCError(message: "Invalid fingerprint service response") }
        return result
    }
}

func fpServe() throws -> Never {
    guard geteuid() == 0 else { throw FPIPCError(message: "Root service required") }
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
                guard getpeereid(client, &uid, &gid) == 0, uid >= 500 else { throw FPIPCError(message: "Local user required") }
                guard let args = try JSONSerialization.jsonObject(with: fpRead(client)) as? [String], args.count >= 3, args.count <= 7,
                      ["list","enroll","delete","rename","enable","disable","enable-lockscreen","disable-lockscreen"].contains(args[0]),
                      args[1] == "--request", UUID(uuidString: args[2]) != nil,
                      args.dropFirst(3).allSatisfy({ $0.utf8.count <= 320 }),
                      !args.contains("--uid") else { throw FPIPCError(message: "Invalid request") }
                let proc = Process(), pipe = Pipe()
                proc.executableURL = URL(fileURLWithPath: "/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-manager")
                proc.arguments = args + ["--uid",String(uid)]
                proc.standardOutput = pipe; proc.standardError = pipe
                try proc.run()
                var previous = Data()
                let progressURL = URL(fileURLWithPath: "/var/run/sheng-fp-ui-\(uid).json")
                while proc.isRunning {
                    if let data = try? Data(contentsOf: progressURL), data != previous,
                       let state = (try? JSONSerialization.jsonObject(with: data)) as? [String:Any],
                       state["request"] as? String == args[2] {
                        try fpWrite(client, JSONSerialization.data(withJSONObject: ["activity":true]))
                        previous = data
                    }
                    Thread.sleep(forTimeInterval: 0.1)
                }
                let output = pipe.fileHandleForReading.readDataToEndOfFile(); proc.waitUntilExit()
                let text = String(decoding: output, as: UTF8.self)
                try fpWrite(client, JSONSerialization.data(withJSONObject: [proc.terminationStatus == 0 ? "result" : "error": text]))
            } catch { try? fpWrite(client, JSONSerialization.data(withJSONObject: ["error": error.localizedDescription])) }
        }
    }
}
