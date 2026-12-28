// SPDX-License-Identifier: BSD-2-Clause-Patent
import AppKit
import Foundation
import Darwin
final class FingerprintApp:NSObject,NSApplicationDelegate,NSTableViewDataSource,NSTableViewDelegate {
    var window:NSWindow!;let table=NSTableView();let progress=NSProgressIndicator();let status=NSTextField(labelWithString:"Fingerprint data is stored in the device TrustZone encrypted database.")
    let toggle=NSButton(checkboxWithTitle:"Enable sudo fingerprint authentication (password fallback when off)",target:nil,action:nil)
    let lockToggle=NSButton(checkboxWithTitle:"Enable Lock Screen fingerprint unlock (password fallback after 8s)",target:nil,action:nil)
    var rows=[[String:String]]();var buttons=[NSButton]();var busy=false;var timer:Timer?;var request=""
    func applicationDidFinishLaunching(_ notification:Notification) {
        window=NSWindow(contentRect:NSRect(x:0,y:0,width:660,height:490),styleMask:[.titled,.closable,.miniaturizable],backing:.buffered,defer:false);window.title="Xiaomi Fingerprint";window.center()
        let stack=NSStackView();stack.orientation = .vertical;stack.alignment = .leading;stack.spacing=14;stack.translatesAutoresizingMaskIntoConstraints=false
        window.contentView!.addSubview(stack);NSLayoutConstraint.activate([stack.leadingAnchor.constraint(equalTo:window.contentView!.leadingAnchor,constant:24),stack.trailingAnchor.constraint(equalTo:window.contentView!.trailingAnchor,constant:-24),stack.topAnchor.constraint(equalTo:window.contentView!.topAnchor,constant:24),stack.bottomAnchor.constraint(equalTo:window.contentView!.bottomAnchor,constant:-24)])
        let title=NSTextField(labelWithString:"Manage Side Fingerprint · Up to 5 Fingers");title.font = .boldSystemFont(ofSize:20);stack.addArrangedSubview(title)
        let column=NSTableColumn(identifier:NSUserInterfaceItemIdentifier("finger"));column.title="Enrolled Fingerprints";column.width=550;table.addTableColumn(column);table.dataSource=self;table.delegate=self;table.rowHeight=32
        let scroll=NSScrollView();scroll.documentView=table;scroll.hasVerticalScroller=true;scroll.heightAnchor.constraint(equalToConstant:190).isActive=true;scroll.widthAnchor.constraint(equalToConstant:610).isActive=true;stack.addArrangedSubview(scroll)
        let bar=NSStackView();bar.orientation = .horizontal
        for (name,action) in [("Refresh",#selector(refresh)),("Enroll",#selector(enroll)),("Rename",#selector(rename)),("Delete",#selector(deleteFinger)),("Lock Screen",#selector(lockScreen))] {
            let b=NSButton(title:name,target:self,action:action);b.bezelStyle = .rounded;buttons.append(b);bar.addArrangedSubview(b)
        };stack.addArrangedSubview(bar)
        toggle.target=self;toggle.action=#selector(toggleSudo);stack.addArrangedSubview(toggle)
        lockToggle.target=self;lockToggle.action=#selector(toggleLockScreen);stack.addArrangedSubview(lockToggle)
        progress.isIndeterminate=false;progress.minValue=0;progress.maxValue=1;progress.widthAnchor.constraint(equalToConstant:610).isActive=true;stack.addArrangedSubview(progress)
        status.lineBreakMode = .byWordWrapping;status.maximumNumberOfLines=3;stack.addArrangedSubview(status)
        window.makeKeyAndOrderFront(nil);NSApp.activate(ignoringOtherApps:true)
        status.stringValue="Loading enrolled fingerprints…"
        DispatchQueue.main.async { self.refresh() }
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender:NSApplication)->Bool {true}
    func numberOfRows(in tableView:NSTableView)->Int {rows.count}
    func tableView(_ tableView:NSTableView,viewFor tableColumn:NSTableColumn?,row:Int)->NSView? {NSTextField(labelWithString:"\(rows[row]["name"] ?? "Fingerprint")    #\(rows[row]["id"] ?? "")")}
    func selected()->[String:String]? {let i=table.selectedRow;if i<0 || i>=rows.count {status.stringValue="Select a fingerprint first.";return nil};return rows[i]}
    func setBusy(_ value:Bool) {busy=value;buttons.forEach{$0.isEnabled = !value};toggle.isEnabled = !value;lockToggle.isEnabled = !value}
    func perform(_ action:String,_ more:[String]=[]) {
        guard !busy else{return};setBusy(true);request=UUID().uuidString;progress.doubleValue=0;status.stringValue="Connecting to fingerprint service…"
        let args=[action,"--request",request]+more
        let previousToggle = toggle.state
        let previousLockToggle = lockToggle.state
        let current=request
        timer=Timer.scheduledTimer(withTimeInterval:0.2,repeats:true){[weak self] _ in
            guard let self=self,let data=try? Data(contentsOf:URL(fileURLWithPath:"/var/run/sheng-fp-ui-\(getuid()).json")),let item=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any],item["request"] as? String==current else{return}
            self.status.stringValue=item["text"] as? String ?? "Working…";self.progress.doubleValue=item["progress"] as? Double ?? 0
        }
        DispatchQueue.global(qos:.userInitiated).async {
            var result:String?;var errorText:String?
            do {
                result = try fpRequest(args)
            } catch {errorText=error.localizedDescription}
            DispatchQueue.main.async {
                self.timer?.invalidate();self.timer=nil;self.setBusy(false)
                if let result=result,let data=result.data(using:.utf8),let state=(try? JSONSerialization.jsonObject(with:data)) as? [String:Any] {
                    if let updated=state["fingerprints"] as? [[String:String]] {self.rows=updated};self.table.reloadData()
                    self.toggle.state=(state["enabled"] as? Bool ?? false) ? .on:.off
                    self.lockToggle.state=(state["lockscreen"] as? Bool ?? false) ? .on:.off
                    self.progress.doubleValue=1;self.status.stringValue="Done · \(self.rows.count)/5 enrolled"
                } else {
                    self.status.stringValue=errorText ?? "Operation failed. Check device or service status."
                    if action == "enable" || action == "disable" { self.toggle.state = previousToggle == .on ? .off:.on }
                    if action == "enable-lockscreen" || action == "disable-lockscreen" { self.lockToggle.state = previousLockToggle == .on ? .off:.on }
                }
            }
        }
    }
    @objc func lockScreen(){
        guard !busy else{return}
        guard let handle=dlopen("/System/Library/PrivateFrameworks/login.framework/login",RTLD_LAZY),let symbol=dlsym(handle,"SACLockScreenImmediate") else {status.stringValue="System lock screen API unavailable. Use the Apple menu to lock.";return}
        typealias Lock = @convention(c) () -> Void
        unsafeBitCast(symbol,to:Lock.self)()
        dlclose(handle)
    }
    @objc func refresh(){perform("list")}
    @objc func enroll(){if rows.count>=5 {status.stringValue="Maximum 5 fingerprints. Delete one first.";return};perform("enroll")}
    @objc func rename(){guard let row=selected(),let fid=row["id"] else{return};let alert=NSAlert();alert.messageText="Rename Fingerprint";let input=NSTextField(frame:NSRect(x:0,y:0,width:260,height:24));input.stringValue=row["name"] ?? "";alert.accessoryView=input;alert.addButton(withTitle:"Save");alert.addButton(withTitle:"Cancel");if alert.runModal() == .alertFirstButtonReturn {perform("rename",["--fid",fid,"--name",input.stringValue])}}
    @objc func deleteFinger(){guard let row=selected(),let fid=row["id"] else{return};let a=NSAlert();a.messageText="Delete Selected Fingerprint?";a.informativeText="This fingerprint will no longer be accepted for authentication.";a.addButton(withTitle:"Delete");a.addButton(withTitle:"Cancel");if a.runModal() == .alertFirstButtonReturn {perform("delete",["--fid",fid])}}
    @objc func toggleSudo(){perform(toggle.state == .on ? "enable":"disable")}
    @objc func toggleLockScreen(){perform(lockToggle.state == .on ? "enable-lockscreen":"disable-lockscreen")}
}
let app=NSApplication.shared;let delegate=FingerprintApp();app.delegate=delegate;app.setActivationPolicy(.regular);app.run()
