// SPDX-License-Identifier: BSD-2-Clause-Patent
import AppKit
import Foundation
import Darwin
final class FingerprintApp:NSObject,NSApplicationDelegate,NSTableViewDataSource,NSTableViewDelegate {
    var window:NSWindow!;let table=NSTableView();let progress=NSProgressIndicator();let status=NSTextField(labelWithString:"指纹数据保存在设备 TrustZone 加密数据库中")
    let toggle=NSButton(checkboxWithTitle:"启用 sudo 指纹认证（关闭时使用密码）",target:nil,action:nil)
    var rows=[[String:String]]();var buttons=[NSButton]();var busy=false;var timer:Timer?;var request=""
    func applicationDidFinishLaunching(_ notification:Notification) {
        window=NSWindow(contentRect:NSRect(x:0,y:0,width:640,height:460),styleMask:[.titled,.closable,.miniaturizable],backing:.buffered,defer:false);window.title="Xiaomi Fingerprint";window.center()
        let stack=NSStackView();stack.orientation = .vertical;stack.alignment = .leading;stack.spacing=16;stack.translatesAutoresizingMaskIntoConstraints=false
        window.contentView!.addSubview(stack);NSLayoutConstraint.activate([stack.leadingAnchor.constraint(equalTo:window.contentView!.leadingAnchor,constant:24),stack.trailingAnchor.constraint(equalTo:window.contentView!.trailingAnchor,constant:-24),stack.topAnchor.constraint(equalTo:window.contentView!.topAnchor,constant:24),stack.bottomAnchor.constraint(equalTo:window.contentView!.bottomAnchor,constant:-24)])
        let title=NSTextField(labelWithString:"管理侧边指纹 · 最多 5 枚");title.font = .boldSystemFont(ofSize:20);stack.addArrangedSubview(title)
        let column=NSTableColumn(identifier:NSUserInterfaceItemIdentifier("finger"));column.title="已录入指纹";column.width=530;table.addTableColumn(column);table.dataSource=self;table.delegate=self;table.rowHeight=32
        let scroll=NSScrollView();scroll.documentView=table;scroll.hasVerticalScroller=true;scroll.heightAnchor.constraint(equalToConstant:190).isActive=true;scroll.widthAnchor.constraint(equalToConstant:590).isActive=true;stack.addArrangedSubview(scroll)
        let bar=NSStackView();bar.orientation = .horizontal
        for (name,action) in [("刷新",#selector(refresh)),("录入指纹",#selector(enroll)),("重命名",#selector(rename)),("删除",#selector(deleteFinger))] {
            let b=NSButton(title:name,target:self,action:action);b.bezelStyle = .rounded;buttons.append(b);bar.addArrangedSubview(b)
        };stack.addArrangedSubview(bar)
        toggle.target=self;toggle.action=#selector(toggleSudo);stack.addArrangedSubview(toggle)
        progress.isIndeterminate=false;progress.minValue=0;progress.maxValue=1;progress.widthAnchor.constraint(equalToConstant:590).isActive=true;stack.addArrangedSubview(progress)
        status.lineBreakMode = .byWordWrapping;status.maximumNumberOfLines=3;stack.addArrangedSubview(status)
        window.makeKeyAndOrderFront(nil);NSApp.activate(ignoringOtherApps:true)
        status.stringValue="点击刷新读取指纹；管理操作需要管理员授权。"
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender:NSApplication)->Bool {true}
    func numberOfRows(in tableView:NSTableView)->Int {rows.count}
    func tableView(_ tableView:NSTableView,viewFor tableColumn:NSTableColumn?,row:Int)->NSView? {NSTextField(labelWithString:"\(rows[row]["name"] ?? "指纹")    #\(rows[row]["id"] ?? "")")}
    func selected()->[String:String]? {let i=table.selectedRow;if i<0 || i>=rows.count {status.stringValue="请先选择一枚指纹";return nil};return rows[i]}
    func setBusy(_ value:Bool) {busy=value;buttons.forEach{$0.isEnabled = !value};toggle.isEnabled = !value}
    func quote(_ text:String)->String {"'"+text.replacingOccurrences(of:"'",with:"'\\''")+"'"}
    func appleQuote(_ text:String)->String {"\""+text.replacingOccurrences(of:"\\",with:"\\\\").replacingOccurrences(of:"\"",with:"\\\"")+"\""}
    func perform(_ action:String,_ more:[String]=[]) {
        guard !busy else{return};setBusy(true);request=UUID().uuidString;progress.doubleValue=0;status.stringValue="等待管理员授权…"
        let args=["/Library/PrivilegedHelperTools/org.unixnu.sheng-fingerprint/sheng-fp-manager",action,"--uid",String(getuid()),"--request",request]+more
        let script="do shell script "+appleQuote(args.map(quote).joined(separator:" "))+" with administrator privileges"
        let previousToggle = toggle.state
        let current=request
        timer=Timer.scheduledTimer(withTimeInterval:0.2,repeats:true){[weak self] _ in
            guard let self=self,let data=try? Data(contentsOf:URL(fileURLWithPath:"/var/run/sheng-fp-ui-\(getuid()).json")),let item=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any],item["request"] as? String==current else{return}
            self.status.stringValue=item["text"] as? String ?? "处理中";self.progress.doubleValue=item["progress"] as? Double ?? 0
        }
        DispatchQueue.global(qos:.userInitiated).async {
            var result:String?;var errorText:String?
            do {
                let process=Process(),pipe=Pipe()
                process.executableURL=URL(fileURLWithPath:"/usr/bin/osascript");process.arguments=["-e",script]
                process.standardOutput=pipe;process.standardError=pipe
                try process.run();let output=pipe.fileHandleForReading.readDataToEndOfFile();process.waitUntilExit()
                let text=String(decoding:output,as:UTF8.self)
                if process.terminationStatus==0 {result=text} else {errorText=text}
            } catch {errorText=error.localizedDescription}
            DispatchQueue.main.async {
                self.timer?.invalidate();self.timer=nil;self.setBusy(false)
                if let result=result,let data=result.data(using:.utf8),let state=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any] {
                    if let updated=state["fingerprints"] as? [[String:String]] {self.rows=updated};self.table.reloadData();self.toggle.state=(state["enabled"] as? Bool ?? false) ? .on:.off;self.progress.doubleValue=1;self.status.stringValue="完成 · 已录入 \(self.rows.count)/5 枚"
                } else {self.status.stringValue=errorText ?? "操作未完成，请检查设备或安装状态";if action == "enable" || action == "disable" { self.toggle.state = previousToggle == .on ? .off:.on }}
            }
        }
    }
    @objc func refresh(){perform("list")}
    @objc func enroll(){if rows.count>=5 {status.stringValue="最多5枚，请先删除一枚";return};perform("enroll")}
    @objc func rename(){guard let row=selected(),let fid=row["id"] else{return};let alert=NSAlert();alert.messageText="重命名指纹";let input=NSTextField(frame:NSRect(x:0,y:0,width:260,height:24));input.stringValue=row["name"] ?? "";alert.accessoryView=input;alert.addButton(withTitle:"保存");alert.addButton(withTitle:"取消");if alert.runModal() == .alertFirstButtonReturn {perform("rename",["--fid",fid,"--name",input.stringValue])}}
    @objc func deleteFinger(){guard let row=selected(),let fid=row["id"] else{return};let a=NSAlert();a.messageText="删除所选指纹？";a.informativeText="该指纹将无法继续用于认证。";a.addButton(withTitle:"删除");a.addButton(withTitle:"取消");if a.runModal() == .alertFirstButtonReturn {perform("delete",["--fid",fid])}}
    @objc func toggleSudo(){perform(toggle.state == .on ? "enable":"disable")}
}
let app=NSApplication.shared;let delegate=FingerprintApp();app.delegate=delegate;app.setActivationPolicy(.regular);app.run()
