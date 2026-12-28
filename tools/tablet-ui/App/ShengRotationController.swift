// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-userspace manual display rotation controller for sheng (Route A).
// Uses MonitorPanel MPDisplay setOrientation: or SkyLight SLSSetDisplayRotation via dlopen.
// Does not require kernel changes unless sheng's DPU pipeline rejects non-R0 rotation modes
// (that is exactly what Route A on-device testing checks).

import AppKit
import CoreGraphics

typealias SLSRotationFn = @convention(c) (CGDirectDisplayID, UInt32) -> CGError

@MainActor
final class ShengRotationController: NSObject {
    static let prefAPI = "ShengRotationAPI"           // "sls" (default) | "mp"
    static let prefHUD = "ShengRotationHUD"           // Bool (default true)
    static let prefKeepScale = "ShengRotationKeepScale" // Bool (default true)

    private(set) var lastMessage: String = ""

    var preferredAPI: String {
        get { UserDefaults.standard.string(forKey: Self.prefAPI) ?? "sls" }
        set { UserDefaults.standard.set(newValue, forKey: Self.prefAPI) }
    }

    var showHUD: Bool {
        get { UserDefaults.standard.object(forKey: Self.prefHUD) as? Bool ?? true }
        set { UserDefaults.standard.set(newValue, forKey: Self.prefHUD) }
    }

    var preserveScale: Bool {
        get { UserDefaults.standard.object(forKey: Self.prefKeepScale) as? Bool ?? true }
        set { UserDefaults.standard.set(newValue, forKey: Self.prefKeepScale) }
    }

    private var hudPanel: NSPanel?
    private var hudHideWork: DispatchWorkItem?

    func currentRotationDeg(for display: CGDirectDisplayID? = nil) -> Int {
        let d = display ?? opdResolveBuiltinDisplayID()
        return shengNormalizeDeg(Int(CGDisplayRotation(d).rounded()))
    }

    private func findMode(width: Int, height: Int, hidpiOnly: Bool = true, display: CGDirectDisplayID) -> CGDisplayMode? {
        let opts = [kCGDisplayShowDuplicateLowResolutionModes as String: true] as CFDictionary
        guard let modes = CGDisplayCopyAllDisplayModes(display, opts) as? [CGDisplayMode] else { return nil }
        var best: CGDisplayMode? = nil
        var bestAreaDiff = Int.max
        for m in modes {
            let mw = m.width
            let mh = m.height
            let pw = m.pixelWidth
            if mw != width || mh != height { continue }
            if hidpiOnly && pw != mw * 2 { continue }
            let areaDiff = abs(m.pixelWidth * m.pixelHeight - width * height * 4)
            if areaDiff < bestAreaDiff {
                bestAreaDiff = areaDiff
                best = m
            }
        }
        return best
    }

    private func preserveHiDPISize(display: CGDirectDisplayID, prevW: Int, prevH: Int, targetDeg: Int) {
        // Expected point size after orientation change: swap if landscape <-> portrait flips.
        let wasLandscape = prevW >= prevH
        let nowLandscape = (targetDeg % 180 == 0)
        let tw = (wasLandscape == nowLandscape) ? prevW : prevH
        let th = (wasLandscape == nowLandscape) ? prevH : prevW
        let cur = CGDisplayCopyDisplayMode(display)
        if cur?.width == tw && cur?.height == th { return }

        guard let mode = findMode(width: tw, height: th, hidpiOnly: true, display: display)
            ?? findMode(width: tw, height: th, hidpiOnly: false, display: display) else {
            lastMessage = "未找到匹配尺寸 \(tw)x\(th) 的显示模式（已保持系统当前模式）"
            return
        }
        var cfg: CGDisplayConfigRef?
        CGBeginDisplayConfiguration(&cfg)
        guard let cfg else { return }
        CGConfigureDisplayWithDisplayMode(cfg, display, mode, nil)
        let err = CGCompleteDisplayConfiguration(cfg, CGConfigureOption(rawValue: 1))
        if err != .success {
            lastMessage = "恢复缩放模式失败 err=\(err.rawValue)"
        }
    }

    @discardableResult
    func rotate(toDeg rawDeg: Int, api explicitAPI: String? = nil, showToast: Bool = true) -> Bool {
        let deg = shengNormalizeDeg(rawDeg)
        let d = opdResolveBuiltinDisplayID()
        let curMode = CGDisplayCopyDisplayMode(d)
        let prevW = curMode.map { $0.width } ?? Int(CGDisplayBounds(d).width)
        let prevH = curMode.map { $0.height } ?? Int(CGDisplayBounds(d).height)

        let api = explicitAPI ?? preferredAPI
        var ok = applyRotation(display: d, deg: deg, api: api)
        if !ok {
            // Cross-API fallback so user never gets stuck on a black screen after one API fails.
            let fallback = (api == "mp") ? "sls" : "mp"
            ok = applyRotation(display: d, deg: deg, api: fallback)
            if ok { lastMessage = "\(api) 接口失败，已通过 \(fallback) 接口旋转到 \(deg)°" }
        }

        if ok {
            usleep(150_000) // allow WindowServer orientation commit
            // SkyLight rotation renders on the native canvas; only restore mode if WindowServer
            // actually changed pixel dimensions. MonitorPanel switches IOMFB mode and needs explicit resize.
            let modeAfter = CGDisplayCopyDisplayMode(d)
            let pixelChanged = modeAfter.map { m in
                m.pixelWidth != (curMode?.pixelWidth ?? m.pixelWidth) ||
                m.pixelHeight != (curMode?.pixelHeight ?? m.pixelHeight)
            } ?? false
            if preserveScale && (api == "mp" || pixelChanged) {
                preserveHiDPISize(display: d, prevW: prevW, prevH: prevH, targetDeg: deg)
            }
            if showHUD && showToast { showRotationHUD(deg: deg, message: nil) }
        } else if showToast {
            showRotationHUD(deg: deg, message: "旋转失败：\(lastMessage)")
        }
        return ok
    }

    private func applyRotation(display: CGDirectDisplayID, deg: Int, api: String) -> Bool {
        if api == "sls" {
            guard let handle = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_NOW),
                  let sym = dlsym(handle, "SLSSetDisplayRotation") else {
                lastMessage = "SkyLight SLSSetDisplayRotation 符号不可用"
                return false
            }
            let fn = unsafeBitCast(sym, to: SLSRotationFn.self)
            let err = fn(display, UInt32(deg))
            if err != .success {
                lastMessage = "SLSSetDisplayRotation 返回 \(err.rawValue)"
                return false
            }
            lastMessage = "已通过 SkyLight 旋转到 \(deg)°"
            return true
        }

        // MonitorPanel MPDisplay setOrientation:
        _ = dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_NOW)
        guard let mgrCls = NSClassFromString("MPDisplayMgr") as? NSObject.Type else {
            lastMessage = "MPDisplayMgr 类不存在"
            return false
        }
        let mgr = mgrCls.init()
        guard let msgSendRaw = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "objc_msgSend") else {
            lastMessage = "objc_msgSend 不可用"
            return false
        }
        typealias MsgSendObjInt = @convention(c) (AnyObject, Selector, Int32) -> AnyObject?
        typealias MsgSendVoidInt = @convention(c) (AnyObject, Selector, Int32) -> Void
        typealias MsgSendObj = @convention(c) (AnyObject, Selector) -> AnyObject?
        let msgObjInt = unsafeBitCast(msgSendRaw, to: MsgSendObjInt.self)
        let msgVoidInt = unsafeBitCast(msgSendRaw, to: MsgSendVoidInt.self)
        let msgObj = unsafeBitCast(msgSendRaw, to: MsgSendObj.self)

        let selWithID = NSSelectorFromString("displayWithID:")
        var mp: AnyObject?
        if mgr.responds(to: selWithID) {
            // MPDisplayMgr displayWithID: takes a scalar int display id (NOT an object pointer).
            mp = msgObjInt(mgr, selWithID, Int32(display))
        }
        if mp == nil, mgr.responds(to: NSSelectorFromString("mainDisplay")) {
            mp = msgObj(mgr, NSSelectorFromString("mainDisplay"))
        }
        guard let displayObj = mp else {
            lastMessage = "未获取到内屏 MPDisplay 对象"
            return false
        }
        let selSet = NSSelectorFromString("setOrientation:")
        guard displayObj.responds(to: selSet) else {
            lastMessage = "MPDisplay setOrientation: 不可用"
            return false
        }
        msgVoidInt(displayObj, selSet, Int32(deg))
        lastMessage = "已通过 MonitorPanel 旋转到 \(deg)°"
        return true
    }

    private func showRotationHUD(deg: Int, message: String?) {
        hudHideWork?.cancel()
        let content = message ?? {
            let names = [0: "横屏 0°", 90: "竖屏 90°", 180: "反向横屏 180°", 270: "反向竖屏 270°"]
            return names[deg] ?? "\(deg)°"
        }()

        let panel: NSPanel
        if let existing = hudPanel {
            panel = existing
        } else {
            panel = NSPanel(contentRect: NSRect(x: 0, y: 0, width: 260, height: 72),
                            styleMask: [.borderless, .nonactivatingPanel],
                            backing: .buffered, defer: false)
            panel.isOpaque = false
            panel.backgroundColor = .clear
            panel.hasShadow = true
            panel.level = NSWindow.Level(rawValue: Int(CGWindowLevelForKey(.assistiveTechHighWindow)))
            panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
            hudPanel = panel
        }

        let effect = NSVisualEffectView(frame: NSRect(x: 0, y: 0, width: 260, height: 72))
        effect.material = .hudWindow
        effect.blendingMode = .behindWindow
        effect.state = .active
        effect.wantsLayer = true
        effect.layer?.cornerRadius = 18
        effect.layer?.masksToBounds = true

        let label = NSTextField(labelWithString: content)
        label.font = NSFont.systemFont(ofSize: message == nil ? 20 : 14, weight: .semibold)
        label.textColor = message == nil ? .white : .systemRed
        label.alignment = .center
        label.frame = NSRect(x: 8, y: 22, width: 244, height: 28)
        effect.addSubview(label)
        panel.contentView = effect

        let scr = opdBuiltinNSScreen() ?? NSScreen.main
        if let sf = scr?.visibleFrame {
            let x = sf.midX - 130
            let y = sf.maxY - 150
            panel.setFrameOrigin(NSPoint(x: x, y: y))
        }
        panel.alphaValue = 1.0
        panel.orderFrontRegardless()

        let work = DispatchWorkItem { [weak panel] in
            guard let panel else { return }
            NSAnimationContext.runAnimationGroup({ ctx in
                ctx.duration = 0.25
                panel.animator().alphaValue = 0.0
            }, completionHandler: {
                panel.orderOut(nil)
            })
        }
        hudHideWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + (message == nil ? 1.1 : 3.0), execute: work)
    }
}


// MARK: - Kernel IMU auto-rotation listener (Route B2)

@MainActor
final class ShengAutoRotateMonitor {
    private weak var rotCtrl: ShengRotationController?
    private var timer: Timer?
    private var lastSeq: Int = -1
    private(set) var available = false

    private let keyEnabled = "ShengAutoRotate"

    init() {
        UserDefaults.standard.register(defaults: [keyEnabled: true])
    }

    var isEnabled: Bool {
        get { UserDefaults.standard.bool(forKey: keyEnabled) }
        set { UserDefaults.standard.set(newValue, forKey: keyEnabled) }
    }

    func toggle() {
        isEnabled.toggle()
    }

    func start(rotCtrl: ShengRotationController) {
        self.rotCtrl = rotCtrl
        timer?.invalidate()
        let t = Timer(timeInterval: 0.25, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated {
                self?.tick()
            }
        }
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    private func readNum(_ service: io_service_t, _ key: String) -> Int? {
        guard let cf = IORegistryEntryCreateCFProperty(service, key as CFString, kCFAllocatorDefault, 0) else { return nil }
        let obj = cf.takeRetainedValue()
        return (obj as? NSNumber)?.intValue
    }

    private func tick() {
        var it: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("ShengVkbdDevice"), &it) == KERN_SUCCESS else { return }
        defer { IOObjectRelease(it) }
        var deg: Int? = nil
        var seq: Int? = nil
        var entry = IOIteratorNext(it)
        while entry != 0 {
            if let d = readNum(entry, "ShengOrient") {
                deg = ((d % 360) + 360) % 360
                seq = readNum(entry, "ShengOrientSeq") ?? d
                IOObjectRelease(entry)
                break
            }
            IOObjectRelease(entry)
            entry = IOIteratorNext(it)
        }
        guard let target = deg, let s = seq else {
            available = false
            return
        }
        available = true
        guard s != lastSeq else { return }
        lastSeq = s
        guard isEnabled, [0, 90, 180, 270].contains(target), let rc = rotCtrl else { return }
        if rc.currentRotationDeg() != target {
            _ = rc.rotate(toDeg: target)
        }
    }
}
