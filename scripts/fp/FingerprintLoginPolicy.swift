// SPDX-License-Identifier: BSD-2-Clause-Patent
// Change only the screensaver right. Initial login mechanisms remain intact.
import Foundation
import Darwin
let fm=FileManager.default
let right="system.login.screensaver"
let fingerprint="org.unixnu.sheng-fingerprint.unlock"
let fallback="org.unixnu.sheng-fingerprint.password-fallback"
let backup=URL(fileURLWithPath:"/var/db/sheng-fp/screensaver-original.plist")
func fail(_ text:String)->Never {FileHandle.standardError.write(Data((text+"\n").utf8));exit(1)}
func security(_ args:[String],_ input:Data?=nil)throws->Data {
 let p=Process(),out=Pipe(),err=Pipe(),stdin=Pipe();p.executableURL=URL(fileURLWithPath:"/usr/bin/security");p.arguments=["authorizationdb"]+args;p.standardOutput=out;p.standardError=err
 if input != nil {p.standardInput=stdin};try p.run()
 if let data=input {stdin.fileHandleForWriting.write(data);try stdin.fileHandleForWriting.close()}
 let data=out.fileHandleForReading.readDataToEndOfFile();p.waitUntilExit();guard p.terminationStatus==0 else {throw NSError(domain:"Authorization policy",code:Int(p.terminationStatus))};return data
}
func read(_ name:String)throws->[String:Any] {try PropertyListSerialization.propertyList(from:security(["read",name]),format:nil) as? [String:Any] ?? [:]}
func write(_ name:String,_ value:[String:Any])throws {_ = try security(["write",name],PropertyListSerialization.data(fromPropertyList:value,format:.xml,options:0))}
guard geteuid()==0,CommandLine.arguments.count==2 else {fail("Root and --enable/--disable required")}
do {
 let current=try read(right),rules=current["rule"] as? [String] ?? []
 let ours=current["class"] as? String == "rule" && rules == [fingerprint,fallback] && current["k-of-n"] as? Int == 1
 if CommandLine.arguments[1]=="--disable" {
  guard ours else {exit(0)}
  let a=try fm.attributesOfItem(atPath:backup.path)
  guard a[.type] as? FileAttributeType == .typeRegular,(a[.ownerAccountID] as? NSNumber)?.intValue == 0,((a[.posixPermissions] as? NSNumber)?.intValue ?? 0)&0o077 == 0 else {fail("Unsafe backup")}
  let original=try PropertyListSerialization.propertyList(from:Data(contentsOf:backup),format:nil) as! [String:Any]
  try write(right,original);exit(0)
 }
 guard CommandLine.arguments[1]=="--enable" else {fail("Unknown action")}
 if ours {exit(0)}
 // Preserve custom/managed policies: only migrate the observed stock rule.
 guard current["class"] as? String == "rule",rules == ["use-login-window-ui"] else {fail("Custom screensaver policy retained; no automatic change")}
 if fm.fileExists(atPath:backup.path) {fail("Existing backup with a different active policy; review before migration")}
 let original=try PropertyListSerialization.data(fromPropertyList:current,format:.xml,options:0)
 try original.write(to:backup,options:.withoutOverwriting);try fm.setAttributes([.posixPermissions:0o600],ofItemAtPath:backup.path)
 try write(fallback,current)
 try write(fingerprint,["class":"evaluate-mechanisms","mechanisms":["ShengFingerprint:unlock,privileged"],"shared":false,"tries":1])
 try write(right,["class":"rule","rule":[fingerprint,fallback],"k-of-n":1,"shared":false,"comment":"Sheng fingerprint or preserved original password policy"])
 print("Screensaver fingerprint policy configured; original password rule retained")
} catch {fail(error.localizedDescription)}
