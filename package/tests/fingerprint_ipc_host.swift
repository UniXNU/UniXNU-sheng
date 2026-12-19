// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin

// 1. Socket activity renewal and silent timeout
var fds: [Int32] = [0, 0]
precondition(socketpair(AF_UNIX, SOCK_STREAM, 0, &fds) == 0)
let reader = fds[0], writer = fds[1]
fpTimeout(reader, 1); fpTimeout(writer, 1)
let finished = DispatchSemaphore(value: 0)
DispatchQueue.global().async {
    for _ in 0..<4 {
        Thread.sleep(forTimeInterval: 0.6)
        try! fpWrite(writer, JSONSerialization.data(withJSONObject: ["activity": true]))
    }
    try! fpWrite(writer, JSONSerialization.data(withJSONObject: ["result": "complete"]))
    finished.signal()
}
let start = ProcessInfo.processInfo.systemUptime
let response = try fpReceiveResult(reader)
precondition(response == "complete")
precondition(ProcessInfo.processInfo.systemUptime - start > 2)
finished.wait()
do { _ = try fpRead(reader); fatalError("silent peer did not expire") } catch {}
close(reader); close(writer)

// 2. Role-isolated IPC validation (UID 501 local user vs UID 92 _securityagent)
let req = UUID().uuidString
let saUID: uid_t = 92

// Local user permitted actions
for act in ["status", "list", "enroll", "delete", "rename", "screensaver-enable", "screensaver-disable", "admin-enable", "admin-disable"] {
    precondition(fpValidateRequest(peerUID: 501, securityAgentUID: saUID, args: [act, "--request", req]) == .localUser(501), "local user should allow \(act)")
}
// Local user rejected actions (must never mint tickets, cancel auth, use removed sudo actions, or spoof flags)
for bad in [
    ["auth-identify", "--request", req, "--mode", "unlock"],
    ["auth-identify", "--request", req, "--mode", "admin"],
    ["auth-cancel", "--request", req],
    ["enable", "--request", req],
    ["disable", "--request", req],
    ["list", "--request", req, "--uid", "501"],
    ["list", "--request", req, "--auth-client"],
    ["list", "--request", "not-a-uuid"],
] {
    precondition(fpValidateRequest(peerUID: 501, securityAgentUID: saUID, args: bad) == nil, "local user must reject \(bad)")
}

// _securityagent permitted actions
precondition(fpValidateRequest(peerUID: saUID, securityAgentUID: saUID, args: ["auth-identify", "--request", req, "--mode", "unlock"]) == .securityAgent)
precondition(fpValidateRequest(peerUID: saUID, securityAgentUID: saUID, args: ["auth-identify", "--request", req, "--mode", "admin"]) == .securityAgent)
precondition(fpValidateRequest(peerUID: saUID, securityAgentUID: saUID, args: ["auth-cancel", "--request", req]) == .securityAgent)

// _securityagent rejected actions (must never enroll, delete, rename, list, or toggle policies)
for bad in [
    ["status", "--request", req],
    ["list", "--request", req],
    ["enroll", "--request", req],
    ["delete", "--request", req, "--fid", "1"],
    ["rename", "--request", req, "--fid", "1", "--name", "x"],
    ["screensaver-enable", "--request", req],
    ["admin-enable", "--request", req],
    ["auth-identify", "--request", req, "--mode", "root"],
    ["auth-identify", "--request", req],
    ["auth-cancel", "--request", req, "--mode", "unlock"],
    ["auth-identify", "--request", req, "--mode", "unlock", "--auth-client"],
] {
    precondition(fpValidateRequest(peerUID: saUID, securityAgentUID: saUID, args: bad) == nil, "_securityagent must reject \(bad)")
}

// Root / nobody / system UIDs rejected over user socket
precondition(fpValidateRequest(peerUID: 0, securityAgentUID: saUID, args: ["status", "--request", req]) == nil)
precondition(fpValidateRequest(peerUID: 65534, securityAgentUID: saUID, args: ["status", "--request", req]) == nil)
precondition(fpValidateRequest(peerUID: 200, securityAgentUID: saUID, args: ["status", "--request", req]) == nil)

print("PASS real socket IPC + UID-92 role isolation: activity renewal, silence timeout, strict user/_securityagent separation")
