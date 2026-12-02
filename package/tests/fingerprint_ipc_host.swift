// SPDX-License-Identifier: BSD-2-Clause-Patent
import Foundation
import Darwin
var fds:[Int32]=[0,0];precondition(socketpair(AF_UNIX,SOCK_STREAM,0,&fds)==0)
let reader=fds[0],writer=fds[1];fpTimeout(reader,1);fpTimeout(writer,1)
let finished=DispatchSemaphore(value:0)
DispatchQueue.global().async {
 for _ in 0..<4 {Thread.sleep(forTimeInterval:0.6);try! fpWrite(writer,JSONSerialization.data(withJSONObject:["activity":true]))}
 try! fpWrite(writer,JSONSerialization.data(withJSONObject:["result":"complete"]))
 finished.signal()
}
let start=ProcessInfo.processInfo.systemUptime
let response=try fpReceiveResult(reader)
precondition(response=="complete")
precondition(ProcessInfo.processInfo.systemUptime-start>2)
finished.wait()
do {_ = try fpRead(reader);fatalError("silent peer did not expire")} catch {}
close(reader);close(writer)
print("PASS real socket IPC: activity renews idle timeout beyond total deadline; silence expires")
