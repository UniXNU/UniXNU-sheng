// ShengKeyboard — floating touch keyboard for UniXNU macOS on Xiaomi Pad 6S Pro.
// Single-file AppKit app. Injects keys with CGEvent (needs Accessibility permission).
import AppKit
import ApplicationServices

// MARK: - Key model

struct KeyDef {
    var label: String          // normal label
    var shifted: String?       // shifted label (nil = same)
    var code: CGKeyCode        // virtual keycode (US layout)
    var width: CGFloat = 1     // relative width units
    var action: Action = .key
    enum Action { case key, shift, delete, space, ret, globe, hide, toggleSize }
}

let kVK: [String: CGKeyCode] = [
    "a":0,"s":1,"d":2,"f":3,"h":4,"g":5,"z":6,"x":7,"c":8,"v":9,
    "b":11,"q":12,"w":13,"e":14,"r":15,"y":16,"t":17,
    "1":18,"2":19,"3":20,"4":21,"6":22,"5":23,"=":24,"9":25,"7":26,"-":27,"8":28,"0":29,
    "]":30,"o":31,"u":32,"[":33,"i":34,"p":35,"return":36,"l":37,"j":38,"'":39,
    "k":40,";":41,"\\":42,",":43,"/":44,"n":45,"m":46,".":47,"tab":48,"space":49,
    "`":50,"delete":51,"escape":53,"command":55,"shift":56,"capslock":57,"option":58,"control":59,
]

func row(_ s: String) -> [KeyDef] {
    s.map { ch in
        let l = String(ch)
        return KeyDef(label: l, shifted: nil, code: kVK[l.lowercased()] ?? 0)
    }
}

let numberRow: [KeyDef] = [
    KeyDef(label:"1",shifted:"!",code:18), KeyDef(label:"2",shifted:"@",code:19),
    KeyDef(label:"3",shifted:"#",code:20), KeyDef(label:"4",shifted:"$",code:21),
    KeyDef(label:"5",shifted:"%",code:23), KeyDef(label:"6",shifted:"^",code:22),
    KeyDef(label:"7",shifted:"&",code:26), KeyDef(label:"8",shifted:"*",code:28),
    KeyDef(label:"9",shifted:"(",code:25), KeyDef(label:"0",shifted:")",code:29),
    KeyDef(label:"-",shifted:"_",code:27), KeyDef(label:"=",shifted:"+",code:24),
    KeyDef(label:"⌫",shifted:nil,code:51,width:1.5,action:.delete),
]

func letterRows() -> [[KeyDef]] {
    var r1 = row("qwertyuiop")
    r1.append(KeyDef(label:"⌫",shifted:nil,code:51,width:1.5,action:.delete))
    var r2 = [KeyDef(label:"⇥",shifted:nil,code:48,width:1.5)]
    r2 += row("asdfghjkl")
    r2.append(KeyDef(label:"⏎",shifted:nil,code:36,width:1.5,action:.ret))
    var r3 = [KeyDef(label:"⇧",shifted:nil,code:56,width:1.8,action:.shift)]
    r3 += row("zxcvbnm")
    r3.append(KeyDef(label:",",shifted:"<",code:43))
    r3.append(KeyDef(label:".",shifted:">",code:47))
    r3.append(KeyDef(label:"/",shifted:"?",code:44))
    r3.append(KeyDef(label:"⇧",shifted:nil,code:56,width:1.8,action:.shift))
    let r4: [KeyDef] = [
        KeyDef(label:"🌐",shifted:nil,code:49,width:1.5,action:.globe),
        KeyDef(label:"⌘",shifted:nil,code:55,width:1.2),
        KeyDef(label:"空格",shifted:nil,code:49,width:6,action:.space),
        KeyDef(label:"⌥",shifted:nil,code:58,width:1.2),
        KeyDef(label:"⇕",shifted:nil,code:0,width:1.2,action:.toggleSize),
        KeyDef(label:"⌄",shifted:nil,code:0,width:1.2,action:.hide),
    ]
    return [r1, r2, r3, r4]
}

// MARK: - Key button

final class KeyButton: NSButton {
    var def: KeyDef!
    var onPress: ((KeyDef) -> Void)?
    private var repeatTimer: Timer?
    private var repeatDelay: Timer?

    override func mouseDown(with event: NSEvent) {
        highlight(true)
        onPress?(def)
        if def.action == .delete || def.action == .space {
            repeatDelay = Timer.scheduledTimer(withTimeInterval: 0.45, repeats: false) { [weak self] _ in
                guard let self else { return }
                self.repeatTimer = Timer.scheduledTimer(withTimeInterval: 0.07, repeats: true) { [weak self] _ in
                    guard let self else { return }
                    self.onPress?(self.def)
                }
            }
        }
    }
    override func mouseUp(with event: NSEvent) {
        highlight(false)
        repeatDelay?.invalidate(); repeatTimer?.invalidate()
        repeatDelay = nil; repeatTimer = nil
    }
    func highlight(_ on: Bool) {
        layer?.backgroundColor = (on ? NSColor.systemBlue : NSColor(white: 0.25, alpha: 0.9)).cgColor
    }
}

// MARK: - Panel

final class KeyboardPanel: NSPanel {
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate {
    var panel: KeyboardPanel!
    var statusItem: NSStatusItem!
    var buttons: [KeyButton] = []
    var shiftOn = false
    var capsLock = false
    var lastShiftTap: Date?
    var compact = false
    let source = CGEventSource(stateID: .hidSystemState)

    func applicationDidFinishLaunching(_ n: Notification) {
        // Accessibility prompt
        let opts = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary
        if !AXIsProcessTrustedWithOptions(opts) {
            let a = NSAlert()
            a.messageText = "需要辅助功能权限"
            a.informativeText = "请在 系统设置 → 隐私与安全性 → 辅助功能 中勾选 ShengKeyboard，否则按键无法注入到其他应用。"
            a.addButton(withTitle: "打开设置")
            a.addButton(withTitle: "稍后")
            if a.runModal() == .alertFirstButtonReturn {
                NSWorkspace.shared.open(URL(string:
                    "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")!)
            }
        }
        buildPanel()
        buildStatusItem()
        panel.orderFrontRegardless()
    }

    func buildStatusItem() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        statusItem.button?.title = "⌨"
        let menu = NSMenu()
        menu.addItem(withTitle: "显示/隐藏键盘", action: #selector(togglePanel), keyEquivalent: "k")
        menu.addItem(withTitle: "切换大小", action: #selector(toggleSize), keyEquivalent: "")
        menu.addItem(.separator())
        menu.addItem(withTitle: "退出", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        statusItem.menu = menu
    }

    @objc func togglePanel() {
        if panel.isVisible { panel.orderOut(nil) } else { panel.orderFrontRegardless() }
    }
    @objc func toggleSize() { compact.toggle(); layoutKeys() }

    func buildPanel() {
        let screen = NSScreen.main?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1200, height: 800)
        let h: CGFloat = 340
        panel = KeyboardPanel(
            contentRect: NSRect(x: screen.minX, y: screen.minY, width: screen.width, height: h),
            styleMask: [.nonactivatingPanel, .fullSizeContentView],
            backing: .buffered, defer: false)
        panel.level = .floating
        panel.isFloatingPanel = true
        panel.hidesOnDeactivate = false
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]
        panel.backgroundColor = NSColor(white: 0.12, alpha: 0.92)
        panel.isMovableByWindowBackground = true
        layoutKeys()
    }

    func layoutKeys() {
        guard let content = panel.contentView else { return }
        content.subviews.forEach { $0.removeFromSuperview() }
        buttons.removeAll()
        var rows = letterRows()
        if !compact { rows.insert(numberRow, at: 0) }
        let bounds = content.bounds
        let pad: CGFloat = 6
        let rowH = (bounds.height - pad * CGFloat(rows.count + 1)) / CGFloat(rows.count)
        for (ri, rowDefs) in rows.enumerated() {
            let totalW = rowDefs.reduce(0) { $0 + $1.width }
            let unit = (bounds.width - pad * CGFloat(rowDefs.count + 1)) / totalW
            var x = pad
            let y = bounds.height - pad - rowH - CGFloat(ri) * (rowH + pad)
            for def in rowDefs {
                let w = unit * def.width
                let b = KeyButton(frame: NSRect(x: x, y: y, width: w, height: rowH))
                b.def = def
                b.isBordered = false
                b.wantsLayer = true
                b.layer?.cornerRadius = 8
                b.layer?.backgroundColor = NSColor(white: 0.25, alpha: 0.9).cgColor
                b.font = .systemFont(ofSize: compact ? 20 : 22, weight: .medium)
                b.contentTintColor = .white
                b.onPress = { [weak self] d in self?.handle(d) }
                content.addSubview(b)
                buttons.append(b)
                x += w + pad
            }
        }
        refreshLabels()
    }

    func refreshLabels() {
        let upper = shiftOn || capsLock
        for b in buttons {
            let d = b.def!
            switch d.action {
            case .shift:
                b.title = capsLock ? "⇪" : "⇧"
                b.layer?.backgroundColor = upper
                    ? NSColor.systemBlue.cgColor
                    : NSColor(white: 0.25, alpha: 0.9).cgColor
            case .key:
                if let s = d.shifted { b.title = upper ? s : d.label }
                else { b.title = upper ? d.label.uppercased() : d.label }
            default:
                b.title = d.label
            }
        }
    }

    func post(_ code: CGKeyCode, flags: CGEventFlags = []) {
        for down in [true, false] {
            if let e = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: down) {
                e.flags = flags
                e.post(tap: .cghidEventTap)
            }
        }
    }

    func handle(_ d: KeyDef) {
        switch d.action {
        case .hide:
            panel.orderOut(nil)
        case .toggleSize:
            compact.toggle(); layoutKeys()
        case .shift:
            let now = Date()
            if let last = lastShiftTap, now.timeIntervalSince(last) < 0.35 {
                capsLock.toggle(); shiftOn = false; lastShiftTap = nil
            } else {
                if capsLock { capsLock = false } else { shiftOn.toggle() }
                lastShiftTap = now
            }
            refreshLabels()
        case .globe:
            // Ctrl+Space: switch input source (Chinese/English)
            post(49, flags: .maskControl)
        case .space:
            post(49)
        case .delete:
            post(51)
        case .ret:
            post(36)
        case .key:
            let upper = shiftOn || capsLock
            post(d.code, flags: upper ? .maskShift : [])
            if shiftOn { shiftOn = false; refreshLabels() }
        }
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let delegate = AppDelegate()
app.delegate = delegate
app.run()
