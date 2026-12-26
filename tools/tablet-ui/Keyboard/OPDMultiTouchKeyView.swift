// SPDX-License-Identifier: BSD-2-Clause-Patent
// Custom Multi-Touch NSView for OPD2515 Apple HI-Aligned Virtual Keyboard.
//
// Core architectural guarantees (Phase 0):
//   - Direct multi-touch (NSTouch allowedTouchTypes = [.direct]) + mouse fallback
//   - Driven directly by production OPDKeyStrokeStateMachine (Touch-Up + Rollover,
//     including spacebar -> zero "thec at" key swaps!)
//   - Driven directly by OPDHidStateComposer (transient quick-tap pulses NEVER
//     overwrite held 6KRO keys -> zero ghost double-typing!)
//   - Zero "emit-then-Backspace" hacks for Key Flicks or long-press variants
//   - Key Flicks: 14-18 pt, ±35°, primary glyph shifts up & fades, secondary glyph centers & enlarges
//   - Modifier 3-state (One-Shot / Double-Tap Lock / Physical Chord) + Chord Slide (e.g. Cmd -> C)
//     + subtle corner shortcut hints on C/V/X/Z/A/S when Cmd is engaged
//   - Spacebar 220 ms long-press -> 2D cursor trackpad + 2nd finger tap text selection
//   - Backspace hold acceleration (char -> word) + left-swipe batch word delete (notifies Undo highlight)
//   - Top bar is strictly external (OPDTopBarView); candidate updates cause 0 keyplane rebuilds!
//   - WCAG 2.1 >= 4.5:1 palette via OPDKeyboardPalette (3 clear visual weight tiers)
//   - 100% native SF Symbols — ZERO Emoji characters

import AppKit
import QuartzCore

struct OPDKeyCell {
    let spec: OPDKeySpec
    let frame: NSRect
}

@MainActor
protocol OPDKeyboardViewDelegate: AnyObject {
    func keyboardViewDidRequestDismiss()
    func keyboardViewDidRequestModeMenu(anchorRectInScreen: NSRect)
    func keyboardViewDidRequestGlobeTap()
    func keyboardViewDidRequestGlobePicker(anchorRectInScreen: NSRect)
    func keyboardViewDidRequestEmoji()
    func keyboardViewDidRequestDictation()
    func keyboardViewDidRequestPinchMorph(shrink: Bool)
    func keyboardViewDidUpdateTypedContext(_ text: String)
    func keyboardViewDidBulkDelete()
    func keyboardViewDidTypeUnicodeText(_ text: String)
    func keyboardViewDidShowVariants(_ variants: [OPDKeyVariant], selectedIndex: Int, anchorRectInScreen: NSRect)
    func keyboardViewDidHideVariants()
    func keyboardViewDidShowCallout(text: String, isFlick: Bool, anchorRectInScreen: NSRect)
    func keyboardViewDidHideCallout()
    func keyboardViewDidDragFloating(deltaScreen: NSPoint, ended: Bool)
}

@MainActor
private final class OPDDirectTouchGestureRecognizer: NSGestureRecognizer {
    weak var keyView: OPDMultiTouchKeyView?

    init(keyView: OPDMultiTouchKeyView) {
        self.keyView = keyView
        super.init(target: nil, action: nil)
        allowedTouchTypes = [.direct]
        delaysPrimaryMouseButtonEvents = false
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    override func touchesBegan(with event: NSEvent) {
        keyView?.handleDirectTouchEvent(event, phase: .began)
        if state == .possible { state = .began }
        else if state == .began || state == .changed { state = .changed }
    }

    override func touchesMoved(with event: NSEvent) {
        keyView?.handleDirectTouchEvent(event, phase: .moved)
        if state == .began || state == .changed { state = .changed }
    }

    override func touchesEnded(with event: NSEvent) {
        keyView?.handleDirectTouchEvent(event, phase: .ended)
        if keyView?.hasActiveDirectContacts == false { state = .ended }
    }

    override func touchesCancelled(with event: NSEvent) {
        keyView?.handleDirectTouchEvent(event, phase: .cancelled)
        if keyView?.hasActiveDirectContacts == false { state = .cancelled }
    }
}

@MainActor
final class OPDMultiTouchKeyView: NSView {
    weak var delegate: OPDKeyboardViewDelegate?
    weak var bridge: OPDTouchBridge?

    // Telemetry counters for automated Gate C tests:
    //   - keyplaneRebuildCount: candidate updates & keypresses MUST cause 0 keyplane rebuilds!
    //   - fullViewDrawCount: wantsUpdateLayer=true -> 0 full-view NSView draw(_:) backing-store uploads!
    //   - highlightLayerUpdateCount: lightweight CALayer press highlight updates
    private(set) var keyplaneRebuildCount: Int = 0
    private(set) var fullViewDrawCount: Int = 0
    private(set) var highlightLayerUpdateCount: Int = 0

    // Pure GPU sublayer hierarchy (zero full-view CABackingStore upload per keypress!)
    // Implicit actions disabled permanently on sublayers so rapid taps coalesce cleanly
    // into the RunLoop's single vsync-aligned CA commit (zero synchronous per-tap commits!).
    private static let noImplicitActions: [String: CAAction] = [
        "position": NSNull(),
        "bounds": NSNull(),
        "contents": NSNull(),
        "contentsScale": NSNull(),
        "hidden": NSNull(),
        "opacity": NSNull(),
        "path": NSNull(),
    ]
    private static let nativeBgraBitmapInfo: UInt32 =
        CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue

    private let keyplaneLayer: CALayer = {
        let l = CALayer()
        l.actions = noImplicitActions
        l.contentsGravity = .resize
        return l
    }()
    private let highlightLayers: [CALayer] = (0..<6).map { _ in
        let l = CALayer()
        l.actions = noImplicitActions
        l.isHidden = true
        l.contentsGravity = .resize
        return l
    }
    private let cursorHudLayer: CALayer = {
        let l = CALayer()
        l.actions = noImplicitActions
        l.isHidden = true
        l.contentsGravity = .resize
        return l
    }()
    private let quickPathLayer: CAShapeLayer = {
        let l = CAShapeLayer()
        l.actions = noImplicitActions
        l.isHidden = true
        l.fillColor = nil
        l.strokeColor = CGColor(srgbRed: 0.04, green: 0.48, blue: 0.96, alpha: 0.65)
        l.lineWidth = 6.0
        l.lineCap = .round
        l.lineJoin = .round
        return l
    }()
    private var activeHighlightCount: Int = 0
    private var pressedKeyImageCache: [String: CGImage] = [:]
    private var cursorHudImageCache: [String: CGImage] = [:]
    private(set) var cursorHudCacheMissCount: Int = 0
    private(set) var quickPathLayerUpdateCount: Int = 0

    // Pre-rendered static Retina keyplane bitmap cache (keeps dimmed + normal variants warm)
    private var keyplaneImageCache: [String: CGImage] = [:]
    private var cachedKeyplaneImage: CGImage?
    private var cachedKeyplaneSig: String = ""

    private func invalidateKeyplaneCache() {
        keyplaneImageCache.removeAll(keepingCapacity: true)
        cachedKeyplaneImage = nil
        cachedKeyplaneSig = ""
        pressedKeyImageCache.removeAll(keepingCapacity: true)
        cursorHudImageCache.removeAll(keepingCapacity: true)
    }

    private func ensureSublayersAttached() {
        guard let root = layer else { return }
        if keyplaneLayer.superlayer !== root {
            keyplaneLayer.contentsGravity = .resize
            root.addSublayer(keyplaneLayer)
            for hl in highlightLayers {
                root.addSublayer(hl)
            }
            root.addSublayer(cursorHudLayer)
            root.addSublayer(quickPathLayer)
        }
    }

    private func currentKeyplaneCacheSignature(shiftEngaged: Bool, cmdEngaged: Bool) -> String {
        let scale = window?.backingScaleFactor ?? 2.0
        var modSig = 0
        for (bit, st) in modifierTracker.states { modSig ^= (Int(bit) &* 17 &+ st.rawValue) }
        return "\(Int(bounds.width))x\(Int(bounds.height))@\(Int(scale * 10))|\(isDarkAppearance ? 1 : 0)|\(currentLayer.rawValue)|\(shiftEngaged ? 1 : 0)|\(cmdEngaged ? 1 : 0)|\(isCapsLockOn ? 1 : 0)|\(isChineseActive ? 1 : 0)|\(isCompactFloating ? 1 : 0)|\(isSplitLayout ? 1 : 0)|\(isPortrait ? 1 : 0)|\(landscapeStyle.rawValue)|\(inputContextKind.rawValue)|\(currentSourceName)|\(cells.count)|\(modSig)|\(cursorTrackpadActive ? 1 : 0)"
    }

    private func ensureStaticKeyplaneCache(shiftEngaged: Bool, cmdEngaged: Bool) -> CGImage? {
        guard bounds.width > 4, bounds.height > 4 else { return nil }
        let sig = currentKeyplaneCacheSignature(shiftEngaged: shiftEngaged, cmdEngaged: cmdEngaged)
        if sig == cachedKeyplaneSig, let img = cachedKeyplaneImage {
            return img
        }
        if let hit = keyplaneImageCache[sig] {
            cachedKeyplaneImage = hit
            cachedKeyplaneSig = sig
            return hit
        }
        keyplaneRebuildCount &+= 1
        let scale = max(1.0, window?.backingScaleFactor ?? 2.0)
        let pxW = max(1, Int(round(bounds.width * scale)))
        let pxH = max(1, Int(round(bounds.height * scale)))
        guard let cs = CGColorSpace(name: CGColorSpace.sRGB),
              let ctx = CGContext(
                data: nil,
                width: pxW,
                height: pxH,
                bitsPerComponent: 8,
                bytesPerRow: 0,
                space: cs,
                bitmapInfo: Self.nativeBgraBitmapInfo
              ) else { return nil }

        ctx.scaleBy(x: scale, y: scale)
        ctx.translateBy(x: 0, y: bounds.height)
        ctx.scaleBy(x: 1.0, y: -1.0)
        ctx.setAllowsAntialiasing(true)
        ctx.setShouldAntialias(true)
        ctx.setShouldSmoothFonts(true)

        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)

        for cell in cells {
            drawKeyCell(cell, isPressed: false, isFlicking: false, isChordTarget: false, shiftEngaged: shiftEngaged, cmdEngaged: cmdEngaged, in: ctx)
        }
        drawGrabberIfNeeded()
        NSGraphicsContext.restoreGraphicsState()

        let img = ctx.makeImage()
        if let img {
            if keyplaneImageCache.count >= 4 {
                keyplaneImageCache.removeAll(keepingCapacity: true)
            }
            keyplaneImageCache[sig] = img
        }
        cachedKeyplaneImage = img
        cachedKeyplaneSig = sig
        return img
    }

    private func drawGrabberIfNeeded() {
        guard isCompactFloating && !grabberRect.isEmpty else { return }
        let pal = OPDKeyboardPalette.resolve(isDark: isDarkAppearance, isFloating: true)
        let gw: CGFloat = 58
        let gh: CGFloat = 5.0
        let gr = NSRect(x: round((bounds.width - gw) * 0.5), y: round(grabberRect.midY - gh * 0.5), width: gw, height: gh)
        let path = NSBezierPath(roundedRect: gr, xRadius: gh * 0.5, yRadius: gh * 0.5)
        nsColor(pal.grabberFill).setFill()
        path.fill()
    }

    // MARK: - Configuration Properties

    var isDarkAppearance: Bool = true {
        didSet {
            if oldValue != isDarkAppearance {
                symbolCache.removeAll(keepingCapacity: true)
                invalidateKeyplaneCache()
                needsDisplay = true
            }
        }
    }
    var isCompactFloating: Bool = false { didSet { if oldValue != isCompactFloating { rebuildLayout() } } }
    var isSplitLayout: Bool = false { didSet { if oldValue != isSplitLayout { rebuildLayout() } } }
    var isPortrait: Bool = true { didSet { if oldValue != isPortrait { rebuildLayout() } } }
    var landscapeStyle: OPDLandscapeLayoutStyle = .comfort { didSet { if oldValue != landscapeStyle { rebuildLayout() } } }
    var inputContextKind: OPDInputContextKind = .normal {
        didSet {
            if oldValue != inputContextKind {
                syncEngineFlags()
                rebuildLayout()
            }
        }
    }
    /// Default OFF per HI spec — opt-in only!
    var quickPathEnabled: Bool = false
    /// Default OFF per HI spec — pure geometric accuracy until opt-in!
    var enableDynamicHitBias: Bool = false {
        didSet { stateMachine.config.enableDynamicHitBias = enableDynamicHitBias }
    }
    var enableDoubleSpacePeriod: Bool = true {
        didSet { stateMachine.config.enableDoubleSpacePeriod = enableDoubleSpacePeriod }
    }
    var enableAutoCapitalize: Bool = true {
        didSet { stateMachine.config.enableAutoCapitalize = enableAutoCapitalize }
    }
    var keySoundEnabled: Bool = true { didSet { soundEngine.enabled = keySoundEnabled } }
    var currentLayer: OPDKeyboardLayer = .letters {
        didSet {
            if oldValue != currentLayer {
                stateMachine.setLayerIsNonLetters(currentLayer != .letters)
                rebuildLayout()
            }
        }
    }
    var isChineseActive: Bool = false {
        didSet {
            if oldValue != isChineseActive {
                syncEngineFlags()
                if isChineseActive {
                    // Never carry an English auto-cap one-shot Shift into Chinese pinyin composing
                    // (otherwise typing 'n' sends Shift+N and bypasses IME composition -> "Nihao").
                    _ = modifierTracker.consumeOneShots()
                    stateMachine.clearContext()
                    invalidateKeyplaneCache()
                }
                rebuildLayout()
            }
        }
    }
    var currentSourceName: String = "English" {
        didSet {
            if oldValue != currentSourceName {
                invalidateKeyplaneCache()
                needsDisplay = true
            }
        }
    }
    var isCapsLockOn: Bool = false {
        didSet {
            if oldValue != isCapsLockOn {
                invalidateKeyplaneCache()
                needsDisplay = true
            }
        }
    }
    var debugTouchLogging: Bool = false

    private func syncEngineFlags() {
        stateMachine.isChineseActive = isChineseActive
        stateMachine.isTerminalOrCode = (inputContextKind == .terminal)
        stateMachine.isPasswordField = (inputContextKind == .password)
        stateMachine.contextAllowsAutoCap = (inputContextKind == .normal || inputContextKind == .messaging)
    }

    // MARK: - Core Engines

    private let stateMachine = OPDKeyStrokeStateMachine(config: OPDEngineConfig(enableDynamicHitBias: false))
    private var modifierTracker = OPDModifierTracker()
    private var hidComposer = OPDHidStateComposer()
    private let soundEngine = OPDKeySoundEngine()
    private var lastSentReport: OPDHidReport = .empty

    // Proper value-equality key for NSTouch.identity
    private struct TouchContactID: Hashable, @unchecked Sendable {
        let key: AnyHashable

        init(touch: NSTouch) {
            if let obj = touch.identity as? NSObject {
                self.key = AnyHashable(obj)
            } else {
                self.key = AnyHashable(ObjectIdentifier(touch.identity as AnyObject))
            }
        }

        init(mouseToken: NSObject) {
            self.key = AnyHashable(mouseToken)
        }

        init(syntheticID: Int) {
            self.key = AnyHashable("synth:\(syntheticID)")
        }
    }

    var isQuickPathTrailVisible: Bool { !quickPathLayer.isHidden && quickPathLayer.path != nil }
    var quickPathTrailGeometryFlipped: Bool { quickPathLayer.isGeometryFlipped }
    var quickPathTrailBoundingBox: CGRect { quickPathLayer.path?.boundingBoxOfPath ?? .zero }
    var isCursorHudVisible: Bool { !cursorHudLayer.isHidden && cursorHudLayer.contents != nil }
    var activeChordSlideTargetID: String? { contacts.values.compactMap { $0.chordSlideTargetID }.first }
    var lastCursorStepsEmitted: Int { cursorStepsEmitted }

    func injectSyntheticTouchDown(id: Int, point: NSPoint, source: String = "synth") {
        handleContactDown(id: TouchContactID(syntheticID: id), at: point, source: source)
    }

    func injectSyntheticTouchMove(id: Int, point: NSPoint) {
        handleContactMove(id: TouchContactID(syntheticID: id), to: point)
    }

    func injectSyntheticTouchUp(id: Int, cancelled: Bool = false) {
        handleContactUp(id: TouchContactID(syntheticID: id), cancelled: cancelled)
    }

    private(set) var cells: [OPDKeyCell] = []
    private var cellByID: [String: OPDKeyCell] = [:]
    private var engineKeyRects: [OPDEngineKeyRect] = []
    private(set) var grabberRect: NSRect = .zero

    private struct ActiveContact {
        let numericID: Int
        var keyID: String
        var spec: OPDKeySpec
        var cellFrame: NSRect
        let startPoint: NSPoint
        var currentPoint: NSPoint
        let downTime: CFTimeInterval
        var heldHidUsage: UInt8
        var heldModBit: UInt8
        var usedModifierAsChord: Bool
        var chordSlideTargetID: String?
        var isPreviewingFlick: Bool
        var didFlick: Bool
        var isCursorDrag: Bool
        var cursorAnchor: NSPoint
        var cursorLastMoveTime: CFTimeInterval
        var cursorAccumX: CGFloat
        var cursorAccumY: CGFloat
        var isShowingVariants: Bool
        var variantIndex: Int
        var didBulkSwipeDelete: Bool
        var longPressWork: DispatchWorkItem?
        var repeatTimer: Timer?
    }

    private var contacts: [TouchContactID: ActiveContact] = [:]
    private var nextNumericTouchID: Int = 1
    private let mouseContactToken = NSObject()
    private var lastDirectTouchTime: CFTimeInterval = 0
    private var lastDirectGRTime: CFTimeInterval = 0
    private var lastCharCommitTime: CFTimeInterval = 0
    private var isDraggingGrabber: Bool = false
    private var grabberLastScreenPt: NSPoint = .zero

    // 2D Cursor Trackpad state
    private(set) var cursorTrackpadActive: Bool = false
    private var cursorSelectingText: Bool = false
    private var cursorSelectFingerID: TouchContactID?
    private var cursorLastDir: UInt8 = 0
    private var cursorStepsEmitted: Int = 0

    // Opt-in QuickPath state
    private var quickPathPoints: [CGPoint] = []
    private var quickPathContactID: TouchContactID?
    private var quickPathVisitedKeys: Set<String> = []
    private var quickPathActive: Bool = false
    private var lastPinchActionTime: CFTimeInterval = 0
    private var recentlyEndedDirectIDs: [TouchContactID: CFTimeInterval] = [:]

    /// True shortly after the user committed a key on this virtual keyboard (guards against
    /// spurious mid-typing auto-hide when WebKit/AX transiently returns non-editable).
    var isTypingRecently: Bool {
        (CACurrentMediaTime() - lastCharCommitTime) < 0.45 || !contacts.isEmpty
    }

    // 0 ms press highlight + 68 ms smooth visual hold
    private static let minVisualHoldSec: CFTimeInterval = 0.068
    private var visualHoldUntil: [String: CFTimeInterval] = [:]
    private var visualHoldFrames: [String: NSRect] = [:]
    private var visualHoldCleanupWork: DispatchWorkItem?

    private var activeCalloutKeyID: String?
    private var calloutHideWork: DispatchWorkItem?

    // Strictly serialized pulse + callback queue (zero Backspace/Unicode race!)
    private struct QueuedTap {
        let mods: UInt8
        let usage: UInt8
        let isCursorStep: Bool
        let completion: (() -> Void)?
    }
    private var quickTapQueue: [QueuedTap] = []
    private var quickTapDraining: Bool = false

    private var watchdogHeartbeatTimer: Timer?
    private var symbolCache: [String: NSImage] = [:]

    override var isFlipped: Bool { true }
    override var wantsUpdateLayer: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override var acceptsFirstResponder: Bool { false }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layerContentsRedrawPolicy = .onSetNeedsDisplay
        layer?.backgroundColor = NSColor.clear.cgColor
        ensureSublayersAttached()
        allowedTouchTypes = [.direct]
        wantsRestingTouches = false
        addGestureRecognizer(OPDDirectTouchGestureRecognizer(keyView: self))
        let pinch = NSMagnificationGestureRecognizer(target: self, action: #selector(handlePinchGesture(_:)))
        addGestureRecognizer(pinch)
        syncEngineFlags()
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    @objc private func handlePinchGesture(_ gr: NSMagnificationGestureRecognizer) {
        let now = CACurrentMediaTime()
        guard now - lastPinchActionTime > 0.55 else { return }
        // Never hijack active rapid 2-thumb typing!
        guard contacts.count >= 2, (now - lastCharCommitTime) > 0.14, !cursorTrackpadActive else { return }
        if gr.magnification <= -0.24 {
            lastPinchActionTime = now
            resetAllInputState(sendClear: false)
            delegate?.keyboardViewDidRequestPinchMorph(shrink: true)
        } else if gr.magnification >= 0.24 {
            lastPinchActionTime = now
            resetAllInputState(sendClear: false)
            delegate?.keyboardViewDidRequestPinchMorph(shrink: false)
        }
    }

    // MARK: - Public API

    func warmUpAudioAndSymbols() {
        soundEngine.warmUp()
        let pal = OPDKeyboardPalette.resolve(isDark: isDarkAppearance, isFloating: isCompactFloating)
        let fg = nsColor(pal.primaryFg)
        let commonSymbols = [
            "delete.left", "delete.left.fill", "capslock", "capslock.fill",
            "return", "arrow.right", "magnifyingglass", "paperplane.fill", "checkmark",
            "shift", "shift.fill", "globe", "face.smiling", "control", "option", "command",
            "arrow.left", "arrow.up", "arrow.down", "arrow.right",
            "keyboard.chevron.compact.down", "hand.draw", "arrow.right.to.line",
        ]
        for s in commonSymbols {
            _ = cachedTintedSymbol(name: s, pointSize: 15, weight: .medium, color: fg)
        }
    }

    func resumeAudio() { soundEngine.resume() }
    func suspendAudio() { soundEngine.suspend() }

    /// Strictly serialized replacement: sends `charsToDelete` Backspaces first, waits for the
    /// final Backspace to release + 12 ms settle, THEN emits `replacement` (zero ordering race!).
    func replaceTrailingPartialWord(charsToDelete: Int, with replacement: String) {
        let n = max(0, charsToDelete)
        stateMachine.replaceTrailingContext(deleteCount: n, replacement: replacement + " ")
        let payload = replacement + " "
        if n == 0 {
            delegate?.keyboardViewDidTypeUnicodeText(payload)
            delegate?.keyboardViewDidUpdateTypedContext(stateMachine.typedBuffer)
            return
        }
        for i in 0..<n {
            let isLast = (i == n - 1)
            enqueueQuickTap(mods: 0, usage: OPDHidKey.backspace, completion: isLast ? { [weak self] in
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.012) { [weak self] in
                    guard let self else { return }
                    self.delegate?.keyboardViewDidTypeUnicodeText(payload)
                    self.delegate?.keyboardViewDidUpdateTypedContext(self.stateMachine.typedBuffer)
                }
            } : nil)
        }
    }

    func sendComboTap(mods: UInt8, usage: UInt8) {
        enqueueQuickTap(mods: mods, usage: usage)
    }

    func clearTypedContext() {
        stateMachine.clearContext()
    }

    func setExternalTypedContext(_ ctx: String) {
        stateMachine.setExternalContext(ctx)
    }

    var currentTypedContext: String { stateMachine.typedBuffer }

    var hasActiveDirectContacts: Bool {
        let mouseID = TouchContactID(mouseToken: mouseContactToken)
        return contacts.keys.contains { $0 != mouseID } || isDraggingGrabber
    }

    func resetAllInputState(sendClear: Bool) {
        for (_, c) in contacts {
            c.longPressWork?.cancel()
            c.repeatTimer?.invalidate()
        }
        contacts.removeAll()
        stateMachine.reset()
        visualHoldUntil.removeAll()
        visualHoldFrames.removeAll()
        visualHoldCleanupWork?.cancel()
        visualHoldCleanupWork = nil
        calloutHideWork?.cancel()
        calloutHideWork = nil
        activeCalloutKeyID = nil
        quickTapQueue.removeAll()
        quickTapDraining = false
        stopHeartbeat()
        cursorTrackpadActive = false
        cursorSelectingText = false
        cursorSelectFingerID = nil
        cursorLastDir = 0
        cursorStepsEmitted = 0
        quickPathActive = false
        quickPathPoints.removeAll(keepingCapacity: true)
        quickPathVisitedKeys.removeAll(keepingCapacity: true)
        quickPathContactID = nil
        isDraggingGrabber = false
        recentlyEndedDirectIDs.removeAll(keepingCapacity: true)
        delegate?.keyboardViewDidHideCallout()
        delegate?.keyboardViewDidHideVariants()
        modifierTracker.clearAll()
        hidComposer.clearAll()
        lastSentReport = .empty
        if sendClear {
            bridge?.clearAllKeys()
        }
        invalidateKeyplaneCache()
        needsDisplay = true
    }

    // MARK: - Layout

    override func setFrameSize(_ newSize: NSSize) {
        let oldSize = frame.size
        super.setFrameSize(newSize)
        if cells.isEmpty || abs(newSize.width - oldSize.width) > 0.25 || abs(newSize.height - oldSize.height) > 0.25 {
            rebuildLayout()
        }
    }

    func rebuildLayout() {
        cells.removeAll(keepingCapacity: true)
        cellByID.removeAll(keepingCapacity: true)
        let b = bounds
        guard b.width > 40, b.height > 40 else { return }

        let padX: CGFloat = isCompactFloating ? 7 : 8
        let padTop: CGFloat = isCompactFloating ? 5 : 7
        let grabberH: CGFloat = isCompactFloating ? 22 : 0
        // Docked safe bottom margin avoids home-bar swipe gesture conflicts!
        let padBottom: CGFloat = isCompactFloating ? 3 : 12
        let rowGap: CGFloat = isCompactFloating ? 5 : 7
        let keyGap: CGFloat = isCompactFloating ? 4 : 6

        let rows = OPDKeyboardLayoutBuilder.mainRows(
            layer: currentLayer,
            isChinese: isChineseActive,
            compact: isCompactFloating,
            isSplit: isSplitLayout,
            isPortrait: isPortrait,
            landscapeStyle: landscapeStyle,
            contextKind: inputContextKind
        )

        let usableH = max(b.height - padTop - padBottom - grabberH, 80)
        let rowCount = CGFloat(rows.count)
        let rowH = floor((usableH - rowGap * (rowCount - 1)) / rowCount)

        var y = padTop
        for row in rows {
            layoutRow(row, y: y, height: rowH, padX: padX, gap: keyGap, width: b.width)
            y += rowH + rowGap
        }

        if isCompactFloating {
            grabberRect = NSRect(x: 0, y: b.height - grabberH - padBottom, width: b.width, height: grabberH + padBottom)
        } else {
            grabberRect = .zero
        }

        engineKeyRects = cells.compactMap { cell -> OPDEngineKeyRect? in
            if case .spacer = cell.spec.role { return nil }
            switch cell.spec.role {
            case .character(_, _, let lbl, _, let flickLbl, _, _, _):
                let isL = lbl.count == 1 && lbl.first?.isLetter == true
                return OPDEngineKeyRect(id: cell.spec.id, primaryChar: lbl.lowercased(), flickChar: flickLbl, isLetter: isL, isCharacter: true, hitFrame: cell.frame)
            case .space:
                return OPDEngineKeyRect(id: cell.spec.id, primaryChar: " ", isSpace: true, isCharacter: false, hitFrame: cell.frame)
            case .backspace:
                return OPDEngineKeyRect(id: cell.spec.id, primaryChar: "backspace", isBackspace: true, isCharacter: false, hitFrame: cell.frame)
            case .enter:
                return OPDEngineKeyRect(id: cell.spec.id, primaryChar: "\n", isReturn: true, isCharacter: false, hitFrame: cell.frame)
            case .modifier(let bit, _, _):
                return OPDEngineKeyRect(id: cell.spec.id, primaryChar: cell.spec.id, isShift: bit == OPDHidMod.shift, isModifier: true, isCharacter: false, hitFrame: cell.frame)
            default:
                return OPDEngineKeyRect(id: cell.spec.id, primaryChar: cell.spec.id, isCharacter: false, hitFrame: cell.frame)
            }
        }
        invalidateKeyplaneCache()
        needsDisplay = true
    }

    private func layoutRow(_ specs: [OPDKeySpec], y: CGFloat, height: CGFloat, padX: CGFloat, gap: CGFloat, width: CGFloat) {
        guard !specs.isEmpty else { return }
        let totalWeight = specs.reduce(CGFloat(0)) { $0 + $1.weight }
        let availW = width - padX * 2 - gap * CGFloat(specs.count - 1)
        var x = padX
        for (idx, sp) in specs.enumerated() {
            let w: CGFloat
            if idx == specs.count - 1 {
                w = max(width - padX - x, 14)
            } else {
                w = round(availW * (sp.weight / totalWeight))
            }
            let cell = OPDKeyCell(spec: sp, frame: NSRect(x: x, y: y, width: w, height: height))
            cells.append(cell)
            cellByID[sp.id] = cell
            x += w + gap
        }
    }

    private func cellAt(_ pt: NSPoint) -> OPDKeyCell? {
        if let hit = OPDDynamicHitTester.hitTest(
            point: pt,
            keys: engineKeyRects,
            recentContext: stateMachine.typedBuffer,
            config: stateMachine.config
        ) {
            return cellByID[hit.id]
        }
        return nil
    }

    // MARK: - Direct Touch & Mouse Routing

    func handleDirectTouchEvent(_ event: NSEvent, phase: NSTouch.Phase) {
        let now = CACurrentMediaTime()
        lastDirectTouchTime = now
        lastDirectGRTime = now

        let mouseID = TouchContactID(mouseToken: mouseContactToken)
        if phase == .began {
            let liveTouching = Set(event.touches(matching: .touching, in: self).map { TouchContactID(touch: $0) })
            let staleIDs = contacts.keys.filter { $0 != mouseID && !liveTouching.contains($0) }
            for sid in staleIDs {
                handleContactUp(id: sid, cancelled: false)
            }
        }

        if !recentlyEndedDirectIDs.isEmpty {
            recentlyEndedDirectIDs = recentlyEndedDirectIDs.filter { now - $0.value < 0.25 }
        }

        // Catch any live touching finger whose .began AppKit omitted while dispatching another
        // finger's event (e.g. rapid 25 ms 2-thumb rollover from space -> next letter).
        if !isDraggingGrabber {
            for lt in event.touches(matching: .touching, in: self) {
                guard lt.phase != .began && lt.phase != .ended && lt.phase != .cancelled else { continue }
                let ltid = TouchContactID(touch: lt)
                if contacts[ltid] == nil && cursorSelectFingerID != ltid && recentlyEndedDirectIDs[ltid] == nil {
                    let lpt = lt.location(in: self)
                    if !(isCompactFloating && grabberRect.contains(lpt)) {
                        handleContactDown(id: ltid, at: lpt, source: "directGR-live-began")
                    }
                }
            }
        }

        for t in event.touches(matching: phase, in: self) {
            let pt = t.location(in: self)
            let tid = TouchContactID(touch: t)
            switch phase {
            case .began:
                recentlyEndedDirectIDs.removeValue(forKey: tid)
                if isCompactFloating && grabberRect.contains(pt) {
                    isDraggingGrabber = true
                    grabberLastScreenPt = screenPoint(forLocal: pt)
                    continue
                }
                if contacts[tid] != nil {
                    handleContactUp(id: tid, cancelled: false)
                }
                handleContactDown(id: tid, at: pt, source: "directGR")
            case .moved:
                if isDraggingGrabber {
                    let sp = screenPoint(forLocal: pt)
                    let delta = NSPoint(x: sp.x - grabberLastScreenPt.x, y: sp.y - grabberLastScreenPt.y)
                    grabberLastScreenPt = sp
                    delegate?.keyboardViewDidDragFloating(deltaScreen: delta, ended: false)
                    continue
                }
                // AppKit can coalesce .began into .moved during rapid 25 ms 2-thumb rollover
                if contacts[tid] == nil && cursorSelectFingerID != tid && recentlyEndedDirectIDs[tid] == nil {
                    handleContactDown(id: tid, at: pt, source: "directGR-move-began")
                }
                handleContactMove(id: tid, to: pt)
            case .ended, .cancelled:
                if isDraggingGrabber {
                    isDraggingGrabber = false
                    delegate?.keyboardViewDidDragFloating(deltaScreen: .zero, ended: true)
                    continue
                }
                // Recover a very fast tap whose .began + .ended were coalesced into one NSEvent
                if phase == .ended && contacts[tid] == nil && cursorSelectFingerID != tid && recentlyEndedDirectIDs[tid] == nil {
                    handleContactDown(id: tid, at: pt, source: "directGR-end-began")
                }
                recentlyEndedDirectIDs[tid] = now
                handleContactUp(id: tid, cancelled: phase == .cancelled)
            default:
                break
            }
        }
    }

    override func mouseDown(with event: NSEvent) {
        let mouseID = TouchContactID(mouseToken: mouseContactToken)
        if !contacts.isEmpty && contacts[mouseID] == nil { return }
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.08 { return }
        let pt = convert(event.locationInWindow, from: nil)
        if isCompactFloating && grabberRect.contains(pt) {
            isDraggingGrabber = true
            grabberLastScreenPt = NSEvent.mouseLocation
            return
        }
        handleContactDown(id: mouseID, at: pt, source: "mouse")
    }

    override func mouseDragged(with event: NSEvent) {
        if isDraggingGrabber {
            let sp = NSEvent.mouseLocation
            let delta = NSPoint(x: sp.x - grabberLastScreenPt.x, y: sp.y - grabberLastScreenPt.y)
            grabberLastScreenPt = sp
            delegate?.keyboardViewDidDragFloating(deltaScreen: delta, ended: false)
            return
        }
        let mouseID = TouchContactID(mouseToken: mouseContactToken)
        if contacts[mouseID] == nil { return }
        handleContactMove(id: mouseID, to: convert(event.locationInWindow, from: nil))
    }

    override func mouseUp(with event: NSEvent) {
        if isDraggingGrabber {
            isDraggingGrabber = false
            delegate?.keyboardViewDidDragFloating(deltaScreen: .zero, ended: true)
            return
        }
        let mouseID = TouchContactID(mouseToken: mouseContactToken)
        if contacts[mouseID] == nil { return }
        handleContactUp(id: mouseID, cancelled: false)
    }

    // MARK: - Core Contact Lifecycle (Unified Rollover + Zero-Hack Flicks/Variants)

    private func handleContactDown(id: TouchContactID, at pt: NSPoint, source: String) {
        if cursorTrackpadActive {
            cursorSelectingText = true
            cursorSelectFingerID = id
            soundEngine.play(.modifier)
            syncOverlayLayers()
            return
        }

        guard let cell = cellAt(pt) else { return }
        if case .spacer = cell.spec.role { return }
        let now = CACurrentMediaTime()

        // 0 ms tactile key-click sound
        switch cell.spec.role {
        case .character, .literalText:
            soundEngine.play(.letter)
        case .space:
            soundEngine.play(.space)
        case .backspace, .forwardDelete:
            soundEngine.play(.delete)
        default:
            soundEngine.play(.modifier)
        }

        if debugTouchLogging {
            opdKbdPerfLog(String(format: "[kbd-touch] down src=%@ key=%@ pt=(%.1f,%.1f) active=%d",
                                 source, cell.spec.id, pt.x, pt.y, contacts.count + 1))
        }

        quickTapQueue.removeAll { $0.isCursorStep }

        // 0 ms visual highlight + 68 ms minimum visual hold
        visualHoldUntil[cell.spec.id] = now + Self.minVisualHoldSec
        visualHoldFrames[cell.spec.id] = cell.frame
        scheduleVisualHoldCleanup()

        // Mark any physically held modifier as used in a physical chord
        for (otherID, var other) in contacts {
            if case .modifier = other.spec.role {
                other.usedModifierAsChord = true
                other.chordSlideTargetID = nil
                contacts[otherID] = other
            }
        }

        // Sync Shift state into engine before rollover evaluation
        stateMachine.shiftEngaged = (modifierTracker.state(for: OPDHidMod.shift) != .off) || contacts.values.contains { $0.heldModBit == OPDHidMod.shift }

        let numID = nextNumericTouchID
        nextNumericTouchID &+= 1
        var contact = ActiveContact(
            numericID: numID,
            keyID: cell.spec.id,
            spec: cell.spec,
            cellFrame: cell.frame,
            startPoint: pt,
            currentPoint: pt,
            downTime: now,
            heldHidUsage: 0,
            heldModBit: 0,
            usedModifierAsChord: false,
            chordSlideTargetID: nil,
            isPreviewingFlick: false,
            didFlick: false,
            isCursorDrag: false,
            cursorAnchor: pt,
            cursorLastMoveTime: now,
            cursorAccumX: 0,
            cursorAccumY: 0,
            isShowingVariants: false,
            variantIndex: 0,
            didBulkSwipeDelete: false,
            longPressWork: nil,
            repeatTimer: nil
        )

        let engineRect = engineKeyRects.first(where: { $0.id == cell.spec.id })

        switch cell.spec.role {
        case .character(let usage, let primaryShift, let label, let shiftedLabel, _, _, _, let variants):
            let nonShiftMods = effectiveAllMods() & ~OPDHidMod.shift
            if nonShiftMods != 0 {
                // Physical/sticky shortcut chord (e.g. Cmd+C): fire immediately as a pulse and consume one-shot
                contacts[id] = contact
                let mods = effectiveAllMods() | (primaryShift ? OPDHidMod.shift : 0)
                enqueueQuickTap(mods: mods, usage: usage)
                consumeOneShotModifiersAfterKey()
                lastCharCommitTime = now
            } else {
                // Normal typing: delegate to OPDKeyStrokeStateMachine (commits earlier overlapping touch via Rollover!)
                let actions = stateMachine.handleTouchDown(touchID: numID, point: pt, timestamp: now, keys: engineKeyRects, preResolvedKey: engineRect)
                contacts[id] = contact
                dispatchEngineActions(actions, now: now)

                let shiftNow = isShiftVisuallyEngaged()
                let displayGlyph = shiftNow ? (shiftedLabel ?? label.uppercased()) : label
                showCallout(keyID: cell.spec.id, text: displayGlyph, isFlick: false, cellFrame: cell.frame)

                // Opt-in QuickPath (default OFF, strictly disabled in Chinese!)
                if quickPathEnabled && !isChineseActive && currentLayer == .letters && contacts.count == 1 && label.count == 1 && label.first?.isLetter == true {
                    quickPathContactID = id
                    quickPathPoints = [pt]
                    quickPathVisitedKeys = [cell.spec.id]
                    quickPathActive = false
                }

                // Long-press variants (440 ms stationary hold) — ZERO Backspace hack!
                if !variants.isEmpty {
                    let work = DispatchWorkItem { [weak self] in
                        guard let self, var c = self.contacts[id], !c.didFlick, !c.isCursorDrag else { return }
                        // Only open variants if not already rollover-committed
                        if self.stateMachine.activeTouches[c.numericID]?.committed == true { return }
                        c.isShowingVariants = true
                        c.variantIndex = 0
                        self.contacts[id] = c
                        self.stateMachine.markCommitted(touchID: c.numericID, cancelledByGesture: true)
                        self.hideCalloutImmediately()
                        self.delegate?.keyboardViewDidShowVariants(
                            variants,
                            selectedIndex: 0,
                            anchorRectInScreen: self.screenRect(forLocal: c.cellFrame)
                        )
                    }
                    contacts[id]?.longPressWork = work
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.44, execute: work)
                }
            }

        case .space:
            let actions = stateMachine.handleTouchDown(touchID: numID, point: pt, timestamp: now, keys: engineKeyRects, preResolvedKey: engineRect)
            contacts[id] = contact
            dispatchEngineActions(actions, now: now)
            // 220 ms long-press enters 2D cursor trackpad
            let work = DispatchWorkItem { [weak self] in
                guard let self, let c = self.contacts[id], !c.isCursorDrag else { return }
                if self.stateMachine.activeTouches[c.numericID]?.committed == true { return }
                self.enterCursorTrackpadMode(id: id)
            }
            contacts[id]?.longPressWork = work
            DispatchQueue.main.asyncAfter(deadline: .now() + stateMachine.config.spaceCursorHoldDelaySec, execute: work)

        case .enter:
            let actions = stateMachine.handleTouchDown(touchID: numID, point: pt, timestamp: now, keys: engineKeyRects, preResolvedKey: engineRect)
            contacts[id] = contact
            dispatchEngineActions(actions, now: now)

        case .backspace:
            let actions = stateMachine.handleTouchDown(touchID: numID, point: pt, timestamp: now, keys: engineKeyRects, preResolvedKey: engineRect)
            contacts[id] = contact
            dispatchEngineActions(actions, now: now)
            scheduleBackspaceRepeat(for: id)

        case .forwardDelete:
            contacts[id] = contact
            enqueueQuickTap(mods: effectiveAllMods(), usage: OPDHidKey.forwardDelete)
            scheduleGenericRepeat(for: id, usage: OPDHidKey.forwardDelete)

        case .tab:
            contacts[id] = contact
            enqueueQuickTap(mods: effectiveAllMods(), usage: OPDHidKey.tab)
            consumeOneShotModifiersAfterKey()

        case .capsLock:
            contacts[id] = contact
            enqueueQuickTap(mods: 0, usage: OPDHidKey.capsLock)

        case .arrow(let usage, _):
            contacts[id] = contact
            enqueueQuickTap(mods: effectiveAllMods(), usage: usage)
            consumeOneShotModifiersAfterKey()
            scheduleGenericRepeat(for: id, usage: usage)

        case .modifier(let bit, _, _):
            contact.heldModBit = bit
            contacts[id] = contact
            syncHeldHidState()
            if bit == OPDHidMod.shift || bit == OPDHidMod.cmd {
                invalidateKeyplaneCache()
                needsDisplay = true
                return
            }

        case .globe:
            contacts[id] = contact
            let work = DispatchWorkItem { [weak self] in
                guard let self, let c = self.contacts[id] else { return }
                self.contacts[id]?.didFlick = true
                self.delegate?.keyboardViewDidRequestGlobePicker(anchorRectInScreen: self.screenRect(forLocal: c.cellFrame))
            }
            contacts[id]?.longPressWork = work
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.36, execute: work)

        case .dismiss:
            contacts[id] = contact
            let work = DispatchWorkItem { [weak self] in
                guard let self, let c = self.contacts[id] else { return }
                self.contacts[id]?.didFlick = true
                self.delegate?.keyboardViewDidRequestModeMenu(anchorRectInScreen: self.screenRect(forLocal: c.cellFrame))
            }
            contacts[id]?.longPressWork = work
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.36, execute: work)

        case .layerSwitch(let target, _):
            contacts[id] = contact
            currentLayer = target

        case .emoji:
            contacts[id] = contact
            delegate?.keyboardViewDidRequestEmoji()

        case .dictation:
            contacts[id] = contact
            delegate?.keyboardViewDidRequestDictation()

        case .literalText(let str):
            contacts[id] = contact
            delegate?.keyboardViewDidTypeUnicodeText(str)
            stateMachine.replaceTrailingContext(deleteCount: 0, replacement: str)
            delegate?.keyboardViewDidUpdateTypedContext(stateMachine.typedBuffer)

        case .combo(let mods, let usage, _, _):
            contacts[id] = contact
            enqueueQuickTap(mods: mods, usage: usage)
            consumeOneShotModifiersAfterKey()

        case .shortcutPage, .quickTypeCandidate, .comboDeck, .spacer:
            return
        }

        invalidateKeyRect(cell.frame)
    }

    private func handleContactMove(id: TouchContactID, to pt: NSPoint) {
        guard var c = contacts[id] else { return }
        let now = CACurrentMediaTime()
        c.currentPoint = pt

        // 1. 2D Cursor Trackpad
        if c.isCursorDrag {
            let fdx = pt.x - c.cursorAnchor.x
            var fdy = pt.y - c.cursorAnchor.y
            let dt = max(now - c.cursorLastMoveTime, 0.006)
            c.cursorAnchor = pt
            c.cursorLastMoveTime = now

            if abs(fdx) > abs(fdy) * 3.0 { fdy *= 0.25 }
            let speed = hypot(fdx, fdy) / dt
            let gain = 1.0 + min(max((speed - 180.0) / 520.0, 0.0), 1.2)
            c.cursorAccumX += fdx * gain
            c.cursorAccumY += fdy * gain

            let stepX: CGFloat = 11.0
            let stepY: CGFloat = 18.0
            let mods = modifierTracker.stickyMask() | (cursorSelectingText ? OPDHidMod.shift : 0)
            var emitted = 0
            var dirChanged = false

            while abs(c.cursorAccumX) >= stepX && emitted < 4 {
                let right = c.cursorAccumX > 0
                let usage = right ? OPDHidKey.rightArrow : OPDHidKey.leftArrow
                enqueueQuickTap(mods: mods, usage: usage, isCursorStep: true)
                c.cursorAccumX += right ? -stepX : stepX
                cursorStepsEmitted += 1
                if cursorLastDir != usage { cursorLastDir = usage; dirChanged = true }
                emitted += 1
            }
            while abs(c.cursorAccumY) >= stepY && emitted < 4 {
                let down = c.cursorAccumY > 0
                let usage = down ? OPDHidKey.downArrow : OPDHidKey.upArrow
                enqueueQuickTap(mods: mods, usage: usage, isCursorStep: true)
                c.cursorAccumY += down ? -stepY : stepY
                cursorStepsEmitted += 1
                if cursorLastDir != usage { cursorLastDir = usage; dirChanged = true }
                emitted += 1
            }
            contacts[id] = c
            if dirChanged { syncOverlayLayers() }
            return
        }

        // 2. Modifier Chord Slide (hold Cmd/Opt/Ctrl -> slide onto target letter key!)
        if c.heldModBit != 0 && !c.usedModifierAsChord {
            let prevTarget = c.chordSlideTargetID
            if let hovered = cellAt(pt), hovered.spec.id != c.keyID,
               case .character = hovered.spec.role {
                c.chordSlideTargetID = hovered.spec.id
            } else {
                c.chordSlideTargetID = nil
            }
            contacts[id] = c
            if prevTarget != c.chordSlideTargetID {
                if let p = prevTarget, let pc = cellByID[p] { invalidateKeyRect(pc.frame) }
                if let n = c.chordSlideTargetID, let nc = cellByID[n] { invalidateKeyRect(nc.frame) }
            }
            return
        }

        // 3. Long-press variants scrub
        if c.isShowingVariants,
           case .character(_, _, _, _, _, _, _, let variants) = c.spec.role,
           !variants.isEmpty {
            let relX = pt.x - c.startPoint.x
            let idx = max(0, min(variants.count - 1, Int(floor((relX + 22) / 40.0))))
            if idx != c.variantIndex {
                c.variantIndex = idx
                contacts[id] = c
                delegate?.keyboardViewDidShowVariants(variants, selectedIndex: idx, anchorRectInScreen: screenRect(forLocal: c.cellFrame))
            } else {
                contacts[id] = c
            }
            return
        }

        let rawDx = pt.x - c.startPoint.x
        let rawDy = pt.y - c.startPoint.y

        // 4. Opt-in QuickPath (default OFF, disabled in Chinese)
        if quickPathEnabled && !isChineseActive && quickPathContactID == id && contacts.count == 1 && !c.didFlick && !c.isShowingVariants {
            if let lastPt = quickPathPoints.last, hypot(pt.x - lastPt.x, pt.y - lastPt.y) >= 4.0 {
                quickPathPoints.append(pt)
                if let hovered = cellAt(pt), case .character(_, _, let hl, _, _, _, _, _) = hovered.spec.role,
                   hl.count == 1 && hl.first?.isLetter == true {
                    quickPathVisitedKeys.insert(hovered.spec.id)
                }
                if !quickPathActive && quickPathVisitedKeys.count >= 2 && hypot(rawDx, rawDy) >= 40.0 && !(rawDy >= 16 && rawDy > abs(rawDx) * 1.2) {
                    quickPathActive = true
                    c.longPressWork?.cancel()
                    c.longPressWork = nil
                    stateMachine.markCommitted(touchID: c.numericID, cancelledByGesture: true)
                    hideCalloutImmediately()
                }
                if quickPathActive {
                    contacts[id] = c
                    syncOverlayLayers()
                    return
                }
            }
        }

        // 5. Spacebar early horizontal glide -> 2D cursor trackpad
        if c.spec.role == .space, contacts.count == 1 {
            let elapsed = now - c.downTime
            if elapsed >= 0.18 && abs(rawDx) >= 14 && abs(rawDx) > abs(rawDy) * 1.25 {
                contacts[id] = c
                enterCursorTrackpadMode(id: id)
                return
            }
            if abs(rawDy) > 30 {
                c.longPressWork?.cancel()
                c.longPressWork = nil
            }
            contacts[id] = c
            return
        }

        // 6. Delegate move to OPDKeyStrokeStateMachine (Key Flicks, Backspace swipe-delete, slide-correction)
        if case .backspace = c.spec.role {
            let actions = stateMachine.handleTouchMove(touchID: c.numericID, point: pt, timestamp: now, keys: engineKeyRects)
            if !actions.isEmpty {
                c.longPressWork?.cancel()
                c.longPressWork = nil
                c.repeatTimer?.invalidate()
                c.repeatTimer = nil
                c.didBulkSwipeDelete = true
                contacts[id] = c
                dispatchEngineActions(actions, now: now)
                delegate?.keyboardViewDidBulkDelete()
                return
            }
        } else if case .character = c.spec.role {
            let wasPreviewing = c.isPreviewingFlick
            let prevKeyID = c.keyID
            let actions = stateMachine.handleTouchMove(touchID: c.numericID, point: pt, timestamp: now, keys: engineKeyRects)
            if let smTouch = stateMachine.activeTouches[c.numericID] {
                c.isPreviewingFlick = smTouch.previewingFlick
                if smTouch.committedFlick {
                    c.didFlick = true
                    c.longPressWork?.cancel()
                    c.longPressWork = nil
                }
                if smTouch.key.id != prevKeyID, let newCell = cellByID[smTouch.key.id] {
                    let oldFrame = c.cellFrame
                    c.keyID = newCell.spec.id
                    c.spec = newCell.spec
                    c.cellFrame = newCell.frame
                    invalidateKeyRect(oldFrame)
                    invalidateKeyRect(newCell.frame)
                    if case .character(_, _, let lbl, let shLbl, _, _, _, _) = newCell.spec.role {
                        let g = isShiftVisuallyEngaged() ? (shLbl ?? lbl.uppercased()) : lbl
                        showCallout(keyID: newCell.spec.id, text: g, isFlick: false, cellFrame: newCell.frame)
                    }
                }
                if c.isPreviewingFlick != wasPreviewing {
                    if case .character(_, _, let lbl, let shLbl, let fl, _, _, _) = c.spec.role {
                        if c.isPreviewingFlick, let fl, !fl.isEmpty {
                            showCallout(keyID: c.keyID, text: fl, isFlick: true, cellFrame: c.cellFrame)
                        } else {
                            let g = isShiftVisuallyEngaged() ? (shLbl ?? lbl.uppercased()) : lbl
                            showCallout(keyID: c.keyID, text: g, isFlick: false, cellFrame: c.cellFrame)
                        }
                    }
                    invalidateKeyRect(c.cellFrame)
                }
            }
            if !actions.isEmpty {
                contacts[id] = c
                dispatchEngineActions(actions, now: now)
                return
            }
        }

        if hypot(rawDx, rawDy) > 16 {
            c.longPressWork?.cancel()
            c.longPressWork = nil
        }
        contacts[id] = c
    }

    private func handleContactUp(id: TouchContactID, cancelled: Bool) {
        if cursorSelectFingerID == id {
            cursorSelectFingerID = nil
            cursorSelectingText = false
            syncOverlayLayers()
            return
        }

        // Opt-in QuickPath finalize
        if quickPathContactID == id {
            let wasQP = quickPathActive
            let pathCopy = quickPathPoints
            quickPathContactID = nil
            quickPathActive = false
            quickPathPoints.removeAll(keepingCapacity: true)
            quickPathVisitedKeys.removeAll(keepingCapacity: true)
            if wasQP && !cancelled, let c = contacts.removeValue(forKey: id) {
                c.longPressWork?.cancel()
                c.repeatTimer?.invalidate()
                stateMachine.handleTouchCancel(touchID: c.numericID)
                let letterKeys = engineKeyRects.filter { $0.isLetter }
                let cands = OPDQuickPathDecoder.decode(path: pathCopy, letterKeys: letterKeys, maxResults: 3)
                if let best = cands.first {
                    let finalWord = isShiftVisuallyEngaged() ? best.prefix(1).uppercased() + best.dropFirst() : best
                    consumeOneShotModifiersAfterKey()
                    replaceTrailingPartialWord(charsToDelete: 0, with: finalWord)
                }
                syncOverlayLayers()
                syncHighlightLayers()
                return
            }
        }

        guard let c = contacts.removeValue(forKey: id) else { return }
        let now = CACurrentMediaTime()
        c.longPressWork?.cancel()
        c.repeatTimer?.invalidate()

        if c.isCursorDrag {
            stateMachine.handleTouchCancel(touchID: c.numericID)
            cursorTrackpadActive = false
            cursorSelectingText = false
            cursorSelectFingerID = nil
            cursorLastDir = 0
            cursorStepsEmitted = 0
            quickTapQueue.removeAll { $0.isCursorStep }
            stateMachine.clearContext()
            syncAllLayersNow()
            return
        }

        if c.isShowingVariants {
            delegate?.keyboardViewDidHideVariants()
            stateMachine.handleTouchCancel(touchID: c.numericID)
            if !cancelled,
               case .character(_, _, _, _, _, _, _, let variants) = c.spec.role,
               c.variantIndex >= 0 && c.variantIndex < variants.count {
                let chosen = variants[c.variantIndex]
                if let uni = chosen.unicodeText, chosen.usage == 0 {
                    delegate?.keyboardViewDidTypeUnicodeText(uni)
                    stateMachine.replaceTrailingContext(deleteCount: 0, replacement: uni)
                } else {
                    enqueueQuickTap(mods: chosen.mods, usage: chosen.usage)
                    stateMachine.replaceTrailingContext(deleteCount: 0, replacement: chosen.display)
                }
            }
            invalidateKeyRect(c.cellFrame)
            return
        }

        // Schedule callout dismissal
        if activeCalloutKeyID == c.keyID {
            let holdUntil = visualHoldUntil[c.keyID] ?? now
            let remaining = max(holdUntil - now, c.didFlick ? 0.08 : 0.0)
            if remaining > 0.004 {
                calloutHideWork?.cancel()
                let keyBeingReleased = c.keyID
                let work = DispatchWorkItem { [weak self] in
                    guard let self, self.activeCalloutKeyID == keyBeingReleased else { return }
                    self.activeCalloutKeyID = nil
                    self.delegate?.keyboardViewDidHideCallout()
                }
                calloutHideWork = work
                DispatchQueue.main.asyncAfter(deadline: .now() + remaining, execute: work)
            } else {
                hideCalloutImmediately()
            }
        }

        var needFullRedraw = false
        if cancelled {
            stateMachine.handleTouchCancel(touchID: c.numericID)
            if c.heldModBit != 0 {
                syncHeldHidState()
                invalidateKeyplaneCache()
                needFullRedraw = true
            }
        } else {
            switch c.spec.role {
            case .modifier(let bit, _, _):
                if let targetID = c.chordSlideTargetID,
                   let targetCell = cellByID[targetID],
                   case .character(let usage, let primaryShift, _, _, _, _, _, _) = targetCell.spec.role {
                    // Chord Slide completed! (e.g. Cmd -> C)
                    let mods = bit | modifierTracker.stickyMask() | (primaryShift ? OPDHidMod.shift : 0)
                    enqueueQuickTap(mods: mods, usage: usage)
                    modifierTracker.setState(.off, for: bit)
                    modifierTracker.consumeOneShots()
                } else if !c.usedModifierAsChord {
                    modifierTracker.toggleTap(bit: bit, timestamp: now)
                }
                syncHeldHidState()
                if bit == OPDHidMod.shift || bit == OPDHidMod.cmd {
                    invalidateKeyplaneCache()
                    needFullRedraw = true
                }

            case .character, .space, .enter, .backspace:
                let actions = stateMachine.handleTouchUp(touchID: c.numericID, point: c.currentPoint, timestamp: now, keys: engineKeyRects)
                dispatchEngineActions(actions, now: now)

            case .globe:
                if !c.didFlick { delegate?.keyboardViewDidRequestGlobeTap() }

            case .dismiss:
                if !c.didFlick { delegate?.keyboardViewDidRequestDismiss() }

            default:
                break
            }
        }

        if needFullRedraw {
            needsDisplay = true
        } else {
            invalidateKeyRect(c.cellFrame)
            if let tid = c.chordSlideTargetID, let tc = cellByID[tid] { invalidateKeyRect(tc.frame) }
        }
    }

    private func dispatchEngineActions(_ actions: [OPDEngineAction], now: CFTimeInterval) {
        guard !actions.isEmpty else { return }
        var contextDirty = false
        for act in actions {
            switch act {
            case .emitChar(let keyID, _, let isFlick, let uppercase):
                guard let cell = cellByID[keyID],
                      case .character(let usage, let primaryShift, _, _, _, let flickUsage, let flickShift, _) = cell.spec.role else { continue }
                let outUsage = (isFlick ? flickUsage : nil) ?? usage
                let needShift = isFlick ? flickShift : (primaryShift || uppercase || isShiftPhysuallyHeld())
                let mods = (modifierTracker.stickyMask() & ~OPDHidMod.shift) | (needShift ? OPDHidMod.shift : 0)
                enqueueQuickTap(mods: mods, usage: outUsage)
                consumeOneShotModifiersAfterKey()
                lastCharCommitTime = now
                contextDirty = true

            case .emitSpace:
                enqueueQuickTap(mods: effectiveAllMods(), usage: OPDHidKey.space)
                consumeOneShotModifiersAfterKey()
                lastCharCommitTime = now
                contextDirty = true

            case .emitDoubleSpacePeriod:
                enqueueQuickTap(mods: 0, usage: OPDHidKey.backspace)
                enqueueQuickTap(mods: 0, usage: OPDHidKey.period)
                enqueueQuickTap(mods: 0, usage: OPDHidKey.space)
                lastCharCommitTime = now
                contextDirty = true

            case .emitBackspace(let wordLevel):
                let mods = wordLevel ? OPDHidMod.opt : (effectiveAllMods() & ~OPDHidMod.shift)
                enqueueQuickTap(mods: mods, usage: OPDHidKey.backspace)
                if wordLevel { delegate?.keyboardViewDidBulkDelete() }
                contextDirty = true

            case .emitReturn:
                enqueueQuickTap(mods: effectiveAllMods(), usage: OPDHidKey.enter)
                consumeOneShotModifiersAfterKey()
                delegate?.keyboardViewDidUpdateTypedContext("")

            case .requestAutoCapitalize(let on):
                let cur = modifierTracker.state(for: OPDHidMod.shift)
                if on && cur == .off {
                    modifierTracker.setState(.oneShot, for: OPDHidMod.shift)
                    invalidateKeyplaneCache()
                    needsDisplay = true
                } else if !on && cur == .oneShot {
                    modifierTracker.setState(.off, for: OPDHidMod.shift)
                    invalidateKeyplaneCache()
                    needsDisplay = true
                }

            case .requestReturnToLettersLayer:
                if currentLayer != .letters {
                    currentLayer = .letters
                }
            }
        }
        if contextDirty && !isChineseActive {
            delegate?.keyboardViewDidUpdateTypedContext(stateMachine.typedBuffer)
        }
    }

    private func enterCursorTrackpadMode(id: TouchContactID) {
        guard var c = contacts[id], !c.isCursorDrag else { return }
        let now = CACurrentMediaTime()
        c.longPressWork?.cancel()
        c.longPressWork = nil
        c.isCursorDrag = true
        c.cursorAnchor = c.currentPoint
        c.cursorLastMoveTime = now
        c.cursorAccumX = 0
        c.cursorAccumY = 0
        contacts[id] = c
        stateMachine.markCommitted(touchID: c.numericID, cancelledByGesture: true)
        hideCalloutImmediately()
        cursorTrackpadActive = true
        cursorLastDir = 0
        cursorStepsEmitted = 0
        soundEngine.play(.modifier)
        syncAllLayersNow()
    }

    // MARK: - Auto-Repeat

    private func scheduleBackspaceRepeat(for id: TouchContactID) {
        let work = DispatchWorkItem { [weak self] in
            guard let self, self.contacts[id] != nil else { return }
            var wordTickToggle = false
            let timer = Timer.scheduledTimer(withTimeInterval: 0.055, repeats: true) { [weak self] t in
                Task { @MainActor [weak self] in
                    guard let self, self.contacts[id] != nil else {
                        t.invalidate()
                        return
                    }
                    let now = CACurrentMediaTime()
                    let act = self.stateMachine.handleBackspaceRepeatTick(timestamp: now)
                    if case .emitBackspace(let wordLevel) = act, wordLevel {
                        wordTickToggle.toggle()
                        if wordTickToggle {
                            self.dispatchEngineActions([act], now: now)
                            self.soundEngine.play(.delete)
                        }
                    } else {
                        self.dispatchEngineActions([act], now: now)
                    }
                }
            }
            self.contacts[id]?.repeatTimer = timer
        }
        contacts[id]?.longPressWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.36, execute: work)
    }

    private func scheduleGenericRepeat(for id: TouchContactID, usage: UInt8) {
        let work = DispatchWorkItem { [weak self] in
            guard let self, self.contacts[id] != nil else { return }
            let timer = Timer.scheduledTimer(withTimeInterval: 0.06, repeats: true) { [weak self] t in
                Task { @MainActor [weak self] in
                    guard let self, self.contacts[id] != nil else {
                        t.invalidate()
                        return
                    }
                    self.enqueueQuickTap(mods: self.effectiveAllMods(), usage: usage)
                }
            }
            self.contacts[id]?.repeatTimer = timer
        }
        contacts[id]?.longPressWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.36, execute: work)
    }

    // MARK: - HID 6KRO Composer & Serialized Pulse Queue (Zero Overwrite / Zero Race!)

    private func effectiveAllMods() -> UInt8 {
        var m = modifierTracker.stickyMask()
        for (_, c) in contacts { m |= c.heldModBit }
        return m
    }

    private func isShiftPhysuallyHeld() -> Bool {
        contacts.values.contains { $0.heldModBit == OPDHidMod.shift }
    }

    var isShiftOneShotActive: Bool {
        modifierTracker.state(for: OPDHidMod.shift) == .oneShot
    }

    func clearOneShotModifiers() {
        if modifierTracker.consumeOneShots() {
            invalidateKeyplaneCache()
            needsDisplay = true
        }
    }

    private func isShiftVisuallyEngaged() -> Bool {
        modifierTracker.state(for: OPDHidMod.shift) != .off || isCapsLockOn || isShiftPhysuallyHeld()
    }

    private func isCmdVisuallyEngaged() -> Bool {
        modifierTracker.state(for: OPDHidMod.cmd) != .off || contacts.values.contains { $0.heldModBit == OPDHidMod.cmd }
    }

    private func consumeOneShotModifiersAfterKey() {
        if modifierTracker.consumeOneShots() {
            invalidateKeyplaneCache()
            needsDisplay = true
        }
    }

    private func syncHeldHidState() {
        var heldMods: UInt8 = 0
        var heldKeys: [UInt8] = []
        for (_, c) in contacts {
            heldMods |= c.heldModBit
            if c.heldHidUsage != 0 && !heldKeys.contains(c.heldHidUsage) {
                heldKeys.append(c.heldHidUsage)
            }
        }
        hidComposer.setHeld(mods: heldMods, keys: heldKeys)
        emitComposedReport()
    }

    private func emitComposedReport() {
        let rep = hidComposer.effectiveReport()
        guard rep != lastSentReport else { return }
        lastSentReport = rep
        if rep.mods == 0 && rep.keys.isEmpty {
            _ = bridge?.clearAllKeys()
            stopHeartbeat()
        } else {
            rep.keys.withUnsafeBufferPointer { ptr in
                _ = bridge?.sendKeyStateMods(rep.mods, keys: ptr.baseAddress, count: UInt32(ptr.count))
            }
            ensureHeartbeatRunning()
        }
    }

    private func enqueueQuickTap(mods: UInt8, usage: UInt8, isCursorStep: Bool = false, completion: (() -> Void)? = nil) {
        if isCursorStep {
            let pendingCursor = quickTapQueue.filter { $0.isCursorStep }.count
            if pendingCursor >= 3, let firstIdx = quickTapQueue.firstIndex(where: { $0.isCursorStep }) {
                quickTapQueue.remove(at: firstIdx)
            }
        }
        quickTapQueue.append(QueuedTap(mods: mods, usage: usage, isCursorStep: isCursorStep, completion: completion))
        if !quickTapDraining {
            drainNextQuickTap()
        }
    }

    private func drainNextQuickTap() {
        guard !quickTapQueue.isEmpty else {
            quickTapDraining = false
            return
        }
        quickTapDraining = true
        let next = quickTapQueue.removeFirst()
        hidComposer.beginPulse(mods: next.mods, usage: next.usage)
        emitComposedReport()

        let holdDelay = next.isCursorStep ? 0.005 : 0.006
        let gapDelay  = next.isCursorStep ? 0.004 : 0.004
        DispatchQueue.main.asyncAfter(deadline: .now() + holdDelay) { [weak self] in
            guard let self else { return }
            self.hidComposer.endPulse()
            self.emitComposedReport()
            next.completion?()
            if self.quickTapQueue.isEmpty {
                self.quickTapDraining = false
            } else {
                DispatchQueue.main.asyncAfter(deadline: .now() + gapDelay) { [weak self] in
                    self?.drainNextQuickTap()
                }
            }
        }
    }

    private func ensureHeartbeatRunning() {
        guard watchdogHeartbeatTimer == nil else { return }
        watchdogHeartbeatTimer = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self else { return }
                let rep = self.hidComposer.effectiveReport()
                if rep.mods == 0 && rep.keys.isEmpty {
                    self.stopHeartbeat()
                } else {
                    rep.keys.withUnsafeBufferPointer { ptr in
                        _ = self.bridge?.sendKeyStateMods(rep.mods, keys: ptr.baseAddress, count: UInt32(ptr.count))
                    }
                }
            }
        }
    }

    private func stopHeartbeat() {
        watchdogHeartbeatTimer?.invalidate()
        watchdogHeartbeatTimer = nil
    }

    // MARK: - Visual Hold & Callout Helpers

    private func invalidateKeyRect(_ rect: NSRect) {
        _ = rect
        syncHighlightLayers()
    }

    private func scheduleVisualHoldCleanup() {
        let now = CACurrentMediaTime()
        var expiredAny = false
        for (kid, exp) in visualHoldUntil where exp <= now {
            visualHoldUntil.removeValue(forKey: kid)
            if visualHoldFrames.removeValue(forKey: kid) != nil { expiredAny = true }
        }
        if expiredAny {
            syncHighlightLayers()
        }
        visualHoldCleanupWork?.cancel()
        visualHoldCleanupWork = nil
        guard let earliest = visualHoldUntil.values.min() else { return }
        let delay = max(earliest - now + 0.002, 0.006)
        let work = DispatchWorkItem { [weak self] in
            self?.scheduleVisualHoldCleanup()
        }
        visualHoldCleanupWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: work)
    }

    private func showCallout(keyID: String, text: String, isFlick: Bool, cellFrame: NSRect) {
        calloutHideWork?.cancel()
        calloutHideWork = nil
        activeCalloutKeyID = keyID
        delegate?.keyboardViewDidShowCallout(text: text, isFlick: isFlick, anchorRectInScreen: screenRect(forLocal: cellFrame))
    }

    private func hideCalloutImmediately() {
        calloutHideWork?.cancel()
        calloutHideWork = nil
        activeCalloutKeyID = nil
        delegate?.keyboardViewDidHideCallout()
    }

    private func screenPoint(forLocal pt: NSPoint) -> NSPoint {
        guard let win = window else { return pt }
        return win.convertPoint(toScreen: convert(pt, to: nil))
    }

    private func screenRect(forLocal rect: NSRect) -> NSRect {
        guard let win = window else { return rect }
        return win.convertToScreen(convert(rect, to: nil))
    }

    // MARK: - Pure CALayer Rendering (Static Keyplane Layer + Pooled Highlight Layers)

    override func updateLayer() {
        syncStaticKeyplaneLayer()
        syncHighlightLayers()
        syncOverlayLayers()
    }

    /// Force-sync static keyplane & highlight layers synchronously (useful for tests/offscreen capture).
    func syncAllLayersNow() {
        syncStaticKeyplaneLayer()
        syncHighlightLayers()
        syncOverlayLayers()
    }

    private func syncStaticKeyplaneLayer() {
        ensureSublayersAttached()
        guard bounds.width > 4, bounds.height > 4 else { return }
        let shiftEngaged = isShiftVisuallyEngaged()
        let cmdEngaged = isCmdVisuallyEngaged()
        let scale = max(1.0, window?.backingScaleFactor ?? 2.0)
        guard let baseImg = ensureStaticKeyplaneCache(shiftEngaged: shiftEngaged, cmdEngaged: cmdEngaged) else { return }
        keyplaneLayer.frame = bounds
        keyplaneLayer.contentsScale = scale
        if (keyplaneLayer.contents as AnyObject?) !== (baseImg as AnyObject) {
            keyplaneLayer.contents = baseImg
        }
    }

    private func syncHighlightLayers() {
        ensureSublayersAttached()
        let now = CACurrentMediaTime()
        var pressedIDs = Set<String>()
        var flickedIDs = Set<String>()
        var chordTargets = Set<String>()
        if !cursorTrackpadActive {
            for (_, c) in contacts {
                pressedIDs.insert(c.keyID)
                if c.didFlick || c.isPreviewingFlick { flickedIDs.insert(c.keyID) }
                if let tid = c.chordSlideTargetID { chordTargets.insert(tid) }
            }
            for (kid, exp) in visualHoldUntil where exp > now {
                pressedIDs.insert(kid)
            }
        }
        if pressedIDs.isEmpty && flickedIDs.isEmpty && chordTargets.isEmpty {
            if activeHighlightCount == 0 { return }
            for i in 0..<activeHighlightCount {
                highlightLayers[i].isHidden = true
            }
            activeHighlightCount = 0
            highlightLayerUpdateCount &+= 1
            return
        }

        let shiftEngaged = isShiftVisuallyEngaged()
        let cmdEngaged = isCmdVisuallyEngaged()
        let scale = max(1.0, window?.backingScaleFactor ?? 2.0)

        var unionIDs = pressedIDs
        unionIDs.formUnion(flickedIDs)
        unionIDs.formUnion(chordTargets)

        var slot = 0
        for kid in unionIDs {
            guard slot < highlightLayers.count, let cell = cellByID[kid] else { continue }
            let isP = pressedIDs.contains(kid)
            let isF = flickedIDs.contains(kid)
            let isCT = chordTargets.contains(kid)
            guard let img = cachedPressedKeyImage(
                for: cell,
                isPressed: isP,
                isFlicking: isF,
                isChordTarget: isCT,
                shiftEngaged: shiftEngaged,
                cmdEngaged: cmdEngaged,
                scale: scale
            ) else { continue }
            let hl = highlightLayers[slot]
            hl.frame = cell.frame
            hl.contentsScale = scale
            if (hl.contents as AnyObject?) !== (img as AnyObject) {
                hl.contents = img
            }
            if hl.isHidden { hl.isHidden = false }
            slot += 1
        }
        if slot < activeHighlightCount {
            for i in slot..<activeHighlightCount {
                highlightLayers[i].isHidden = true
            }
        }
        activeHighlightCount = slot
        highlightLayerUpdateCount &+= 1
    }

    private func syncOverlayLayers() {
        ensureSublayersAttached()
        let scale = max(1.0, window?.backingScaleFactor ?? 2.0)

        if cursorTrackpadActive, bounds.width > 40, bounds.height > 40 {
            let pillW: CGFloat = isCompactFloating ? 210 : 254
            let pillH: CGFloat = isCompactFloating ? 40 : 46
            let pr = NSRect(x: round((bounds.width - pillW) * 0.5), y: round((bounds.height - pillH) * 0.48), width: pillW, height: pillH)
            cursorHudLayer.frame = pr
            cursorHudLayer.contentsScale = scale
            let hudImg = cachedCursorHudImage(size: pr.size, scale: scale)
            if (cursorHudLayer.contents as AnyObject?) !== (hudImg as AnyObject?) {
                cursorHudLayer.contents = hudImg
            }
            if cursorHudLayer.isHidden { cursorHudLayer.isHidden = false }
        } else if !cursorHudLayer.isHidden {
            cursorHudLayer.isHidden = true
        }

        if quickPathActive && quickPathPoints.count >= 2 {
            let cgPath = CGMutablePath()
            cgPath.move(to: quickPathPoints[0])
            for pt in quickPathPoints.dropFirst() {
                cgPath.addLine(to: pt)
            }
            quickPathLayer.frame = bounds
            quickPathLayer.path = cgPath
            quickPathLayer.isHidden = false
            quickPathLayerUpdateCount &+= 1
        } else if !quickPathLayer.isHidden {
            quickPathLayer.isHidden = true
            quickPathLayer.path = nil
        }
    }

    private func cachedPressedKeyImage(
        for cell: OPDKeyCell,
        isPressed: Bool,
        isFlicking: Bool,
        isChordTarget: Bool,
        shiftEngaged: Bool,
        cmdEngaged: Bool,
        scale: CGFloat
    ) -> CGImage? {
        let key = "\(cell.spec.id)|\(isPressed ? 1 : 0)|\(isFlicking ? 1 : 0)|\(isChordTarget ? 1 : 0)|\(shiftEngaged ? 1 : 0)|\(cmdEngaged ? 1 : 0)|\(isDarkAppearance ? 1 : 0)|\(isCompactFloating ? 1 : 0)|\(Int((scale * 10).rounded()))"
        if let hit = pressedKeyImageCache[key] { return hit }
        let w = cell.frame.width
        let h = cell.frame.height
        guard w > 1, h > 1 else { return nil }
        let pxW = max(1, Int(round(w * scale)))
        let pxH = max(1, Int(round(h * scale)))
        guard let cs = CGColorSpace(name: CGColorSpace.sRGB),
              let ctx = CGContext(
                data: nil,
                width: pxW,
                height: pxH,
                bitsPerComponent: 8,
                bytesPerRow: 0,
                space: cs,
                bitmapInfo: Self.nativeBgraBitmapInfo
              ) else { return nil }
        ctx.scaleBy(x: scale, y: scale)
        ctx.translateBy(x: 0, y: h)
        ctx.scaleBy(x: 1.0, y: -1.0)
        ctx.translateBy(x: -cell.frame.minX, y: -cell.frame.minY)
        ctx.setAllowsAntialiasing(true)
        ctx.setShouldAntialias(true)
        ctx.setShouldSmoothFonts(true)

        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        drawKeyCell(
            cell,
            isPressed: isPressed,
            isFlicking: isFlicking,
            isChordTarget: isChordTarget,
            shiftEngaged: shiftEngaged,
            cmdEngaged: cmdEngaged,
            forOverlay: true,
            in: ctx
        )
        NSGraphicsContext.restoreGraphicsState()

        guard let img = ctx.makeImage() else { return nil }
        if pressedKeyImageCache.count >= 128 {
            pressedKeyImageCache.removeAll(keepingCapacity: true)
        }
        pressedKeyImageCache[key] = img
        return img
    }

    private func cachedCursorHudImage(size: NSSize, scale: CGFloat) -> CGImage? {
        let key = "\(cursorLastDir)|\(cursorSelectingText ? 1 : 0)|\(isDarkAppearance ? 1 : 0)|\(isCompactFloating ? 1 : 0)|\(Int(round(size.width)))x\(Int(round(size.height)))@\(Int((scale * 10).rounded()))"
        if let hit = cursorHudImageCache[key] { return hit }
        cursorHudCacheMissCount &+= 1
        guard let img = renderCursorHudImage(size: size, scale: scale) else { return nil }
        if cursorHudImageCache.count >= 24 {
            cursorHudImageCache.removeAll(keepingCapacity: true)
        }
        cursorHudImageCache[key] = img
        return img
    }

    private func renderCursorHudImage(size: NSSize, scale: CGFloat) -> CGImage? {
        let pxW = max(1, Int(round(size.width * scale)))
        let pxH = max(1, Int(round(size.height * scale)))
        guard let cs = CGColorSpace(name: CGColorSpace.sRGB),
              let ctx = CGContext(
                data: nil,
                width: pxW,
                height: pxH,
                bitsPerComponent: 8,
                bytesPerRow: 0,
                space: cs,
                bitmapInfo: Self.nativeBgraBitmapInfo
              ) else { return nil }
        ctx.scaleBy(x: scale, y: scale)
        ctx.translateBy(x: 0, y: size.height)
        ctx.scaleBy(x: 1.0, y: -1.0)
        ctx.setAllowsAntialiasing(true)
        ctx.setShouldAntialias(true)
        ctx.setShouldSmoothFonts(true)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        drawCursorTrackpadHUD(in: NSRect(origin: .zero, size: size), ctx: ctx)
        NSGraphicsContext.restoreGraphicsState()
        return ctx.makeImage()
    }

    override func draw(_ dirtyRect: NSRect) {
        // Not invoked when wantsUpdateLayer == true; kept only as a fallback for legacy callers.
        fullViewDrawCount &+= 1
        syncAllLayersNow()
    }

    private func drawCursorTrackpadHUD(in pr: NSRect, ctx: CGContext) {
        let path = NSBezierPath(roundedRect: pr, xRadius: pr.height * 0.5, yRadius: pr.height * 0.5)
        let pal = OPDKeyboardPalette.resolve(isDark: isDarkAppearance, isFloating: isCompactFloating)
        nsColor(pal.accentKeyBg).setFill()
        path.fill()
        NSColor.white.withAlphaComponent(0.35).setStroke()
        path.lineWidth = 0.8
        path.stroke()

        let dirSym: String
        switch cursorLastDir {
        case OPDHidKey.leftArrow:  dirSym = "arrow.left"
        case OPDHidKey.rightArrow: dirSym = "arrow.right"
        case OPDHidKey.upArrow:    dirSym = "arrow.up"
        case OPDHidKey.downArrow:  dirSym = "arrow.down"
        default:                   dirSym = "hand.draw"
        }
        drawSFSymbol(dirSym, pointSize: 14.5, weight: .semibold, in: NSRect(x: pr.minX + 14, y: pr.minY, width: 20, height: pr.height), color: .white, ctx: ctx)
        let hudText = cursorSelectingText ? "选区模式 · 拖动选择文本" : "光标触控板 · 第二指轻点选字"
        drawCenteredText(hudText, in: NSRect(x: pr.minX + 36, y: pr.minY, width: pr.width - 44, height: pr.height), font: .systemFont(ofSize: 12.5, weight: .semibold), color: .white)
    }

    private func drawKeyCell(
        _ cell: OPDKeyCell,
        isPressed: Bool,
        isFlicking: Bool,
        isChordTarget: Bool,
        shiftEngaged: Bool,
        cmdEngaged: Bool,
        forOverlay: Bool = false,
        in ctx: CGContext
    ) {
        if case .spacer = cell.spec.role { return }
        let pal = OPDKeyboardPalette.resolve(isDark: isDarkAppearance, isFloating: isCompactFloating)
        // Overlay highlight layer stays flush with cell.frame (cleanly covering the unpressed keycap)
        // and shifts glyph/content down +0.75 pt for tactile press depth without exposing top seams.
        let r = (isPressed && !forOverlay) ? cell.frame.offsetBy(dx: 0, dy: 0.75) : cell.frame
        let contentOffsetY: CGFloat = (isPressed && forOverlay) ? 0.75 : 0.0
        let corner: CGFloat = isCompactFloating ? 7.0 : 9.0
        let dimAll = cursorTrackpadActive

        var modState: OPDModifierState = .off
        var isActiveAccent = isChordTarget
        if !dimAll {
            switch cell.spec.role {
            case .modifier(let bit, _, _):
                modState = modifierTracker.state(for: bit)
                isActiveAccent = (modState != .off) || contacts.values.contains { $0.heldModBit == bit }
            case .capsLock:
                isActiveAccent = isCapsLockOn
            default:
                break
            }
        }

        let bgColor: NSColor
        let fgColor: NSColor
        let secColor: NSColor

        if dimAll {
            bgColor = isDarkAppearance ? NSColor.white.withAlphaComponent(0.08) : NSColor.white.withAlphaComponent(0.32)
            fgColor = isDarkAppearance ? NSColor.white.withAlphaComponent(0.10) : NSColor.black.withAlphaComponent(0.10)
            secColor = fgColor
        } else if isActiveAccent || cell.spec.style == .accent {
            bgColor = nsColor(isPressed ? pal.accentKeyPressedBg : pal.accentKeyBg)
            fgColor = nsColor(pal.accentFg)
            secColor = nsColor(pal.accentFg).withAlphaComponent(0.85)
        } else {
            let rawBg: OPDRGBA
            switch cell.spec.style {
            case .standard, .spacebar:
                rawBg = isPressed ? pal.standardKeyPressedBg : pal.standardKeyBg
            case .function, .shortcut:
                rawBg = isPressed ? pal.functionKeyPressedBg : pal.functionKeyBg
            case .accent:
                rawBg = pal.accentKeyBg
            }
            // Overlay highlight fills opaquely so the unpressed keycap underneath never double-blends
            bgColor = forOverlay
                ? NSColor(srgbRed: rawBg.r, green: rawBg.g, blue: rawBg.b, alpha: 1.0)
                : nsColor(rawBg)
            fgColor = nsColor(pal.primaryFg)
            secColor = nsColor(pal.secondaryFg)
        }

        if !dimAll && !isPressed && !forOverlay {
            let shadowRect = NSRect(x: r.minX, y: r.minY + 1.15, width: r.width, height: r.height)
            (isDarkAppearance ? NSColor.black.withAlphaComponent(0.42) : NSColor.black.withAlphaComponent(0.20)).setFill()
            NSBezierPath(roundedRect: shadowRect, xRadius: corner, yRadius: corner).fill()
        }

        let path = NSBezierPath(roundedRect: r, xRadius: corner, yRadius: corner)
        bgColor.setFill()
        path.fill()

        let rimColor: NSColor = isPressed
            ? (isDarkAppearance ? NSColor.white.withAlphaComponent(0.65) : nsColor(pal.accentKeyBg).withAlphaComponent(0.6))
            : (isDarkAppearance ? NSColor.white.withAlphaComponent(0.16) : NSColor.white.withAlphaComponent(0.70))
        rimColor.setStroke()
        path.lineWidth = isPressed ? 1.0 : 0.6
        path.stroke()

        let gr = contentOffsetY == 0 ? r : r.offsetBy(dx: 0, dy: contentOffsetY)

        if dimAll { return }

        if modState == .locked {
            let ul = NSRect(x: gr.midX - 8, y: gr.maxY - 5, width: 16, height: 2.0)
            NSColor.white.setFill()
            NSBezierPath(roundedRect: ul, xRadius: 1, yRadius: 1).fill()
        }

        if case .capsLock = cell.spec.role {
            let dot = NSRect(x: gr.minX + 6, y: gr.minY + 6, width: 5, height: 5)
            (isCapsLockOn ? NSColor.white : secColor.withAlphaComponent(0.45)).setFill()
            NSBezierPath(ovalIn: dot).fill()
        }

        switch cell.spec.role {
        case .character(_, _, let label, let shiftedLabel, let flickLabel, _, _, _):
            let mainText = shiftEngaged ? (shiftedLabel ?? label.uppercased()) : label
            if isFlicking, let fl = flickLabel, !fl.isEmpty {
                // HI spec: when flick reaches threshold, primary shifts up & fades, secondary centers & enlarges!
                let upFont = NSFont.systemFont(ofSize: isCompactFloating ? 11 : 12.5, weight: .regular)
                drawCenteredText(mainText, in: NSRect(x: gr.minX, y: gr.minY + 2, width: gr.width, height: 14), font: upFont, color: secColor.withAlphaComponent(0.45))
                let bigFont = NSFont.systemFont(ofSize: isCompactFloating ? 19 : 22, weight: .semibold)
                drawCenteredText(fl, in: gr.offsetBy(dx: 0, dy: 5), font: bigFont, color: isActiveAccent ? .white : nsColor(pal.accentKeyBg))
            } else {
                let mainSize: CGFloat = isCompactFloating ? 16.5 : 20
                let mainFont = NSFont.systemFont(ofSize: mainSize, weight: isPressed ? .medium : .regular)
                let mainOffsetY: CGFloat = (flickLabel != nil && !isCompactFloating) ? 3.5 : 0
                drawCenteredText(mainText, in: gr.offsetBy(dx: 0, dy: mainOffsetY), font: mainFont, color: fgColor)

                if cmdEngaged, let hint = OPDModifierTracker.cmdShortcutHints[label.lowercased()], !isCompactFloating {
                    // Subtle corner shortcut hint when Cmd is engaged (C/V/X/Z/A/S)
                    let hFont = NSFont.systemFont(ofSize: 9.0, weight: .semibold)
                    let hColor = nsColor(pal.accentKeyBg)
                    let attr: [NSAttributedString.Key: Any] = [.font: hFont, .foregroundColor: hColor]
                    let sz = (hint as NSString).size(withAttributes: attr)
                    (hint as NSString).draw(at: NSPoint(x: gr.maxX - sz.width - 4.5, y: gr.minY + 2.5), withAttributes: attr)
                } else if let fl = flickLabel, !fl.isEmpty {
                    let flFont = NSFont.systemFont(ofSize: isCompactFloating ? 9.5 : 10.5, weight: .medium)
                    let attr: [NSAttributedString.Key: Any] = [.font: flFont, .foregroundColor: secColor]
                    let sz = (fl as NSString).size(withAttributes: attr)
                    (fl as NSString).draw(at: NSPoint(x: gr.maxX - sz.width - (isCompactFloating ? 3.5 : 5.5), y: gr.minY + (isCompactFloating ? 1.5 : 2.5)), withAttributes: attr)
                }
            }

        case .space:
            let font = NSFont.systemFont(ofSize: isCompactFloating ? 12 : 13.5, weight: .medium)
            drawCenteredText(currentSourceName, in: gr, font: font, color: secColor)

        case .enter:
            if let lbl = cell.spec.secondaryHint, !lbl.isEmpty, gr.width >= 58 {
                let font = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
                drawCenteredText(lbl, in: gr, font: font, color: fgColor)
            } else if let sym = cell.spec.sfSymbol {
                drawSFSymbol(sym, pointSize: 15.5, weight: .semibold, in: gr, color: fgColor, ctx: ctx)
            }

        case .layerSwitch(_, let label):
            drawCenteredText(label, in: gr, font: .systemFont(ofSize: isCompactFloating ? 12 : 13.5, weight: .medium), color: fgColor)

        case .literalText(let text):
            drawCenteredText(text, in: gr, font: .systemFont(ofSize: 13.5, weight: .medium), color: fgColor)

        case .modifier(let bit, let sym, _):
            let filled = (bit == OPDHidMod.shift && (modState != .off || contacts.values.contains { $0.heldModBit == bit })) ? "shift.fill" : sym
            drawSFSymbol(filled, pointSize: isCompactFloating ? 13.5 : 15.5, weight: .medium, in: gr, color: fgColor, ctx: ctx)

        case .capsLock:
            drawSFSymbol(isCapsLockOn ? "capslock.fill" : "capslock", pointSize: 15, weight: .medium, in: gr, color: fgColor, ctx: ctx)

        case .backspace:
            drawSFSymbol(isPressed ? "delete.left.fill" : "delete.left", pointSize: isCompactFloating ? 14.5 : 16.5, weight: .medium, in: gr, color: fgColor, ctx: ctx)

        default:
            if let sym = cell.spec.sfSymbol {
                drawSFSymbol(sym, pointSize: isCompactFloating ? 14 : 15.5, weight: .medium, in: gr, color: fgColor, ctx: ctx)
            }
        }
    }

    private func nsColor(_ c: OPDRGBA) -> NSColor {
        NSColor(srgbRed: c.r, green: c.g, blue: c.b, alpha: c.a)
    }

    private func drawCenteredText(_ text: String, in rect: NSRect, font: NSFont, color: NSColor) {
        let attr: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: color]
        let sz = (text as NSString).size(withAttributes: attr)
        (text as NSString).draw(at: NSPoint(x: round(rect.midX - sz.width * 0.5), y: round(rect.midY - sz.height * 0.5)), withAttributes: attr)
    }

    private func drawSFSymbol(_ name: String, pointSize: CGFloat, weight: NSFont.Weight, in rect: NSRect, color: NSColor, ctx: CGContext) {
        _ = ctx
        guard let img = cachedTintedSymbol(name: name, pointSize: pointSize, weight: weight, color: color) else { return }
        let isz = img.size
        img.draw(in: NSRect(x: round(rect.midX - isz.width * 0.5), y: round(rect.midY - isz.height * 0.5), width: isz.width, height: isz.height))
    }

    private func cachedTintedSymbol(name: String, pointSize: CGFloat, weight: NSFont.Weight, color: NSColor) -> NSImage? {
        let rgb = color.usingColorSpace(.sRGB) ?? color
        let key = "\(name)|\(Int((pointSize * 10).rounded()))|\(Int((weight.rawValue * 100).rounded()))|\(Int(rgb.redComponent * 255)),\(Int(rgb.greenComponent * 255)),\(Int(rgb.blueComponent * 255)),\(Int(rgb.alphaComponent * 255))"
        if let hit = symbolCache[key] { return hit }
        let cfg = NSImage.SymbolConfiguration(pointSize: pointSize, weight: weight)
        guard let base = NSImage(systemSymbolName: name, accessibilityDescription: name)?.withSymbolConfiguration(cfg) else { return nil }
        let tinted = NSImage(size: base.size, flipped: false) { dst in
            base.draw(in: dst)
            color.set()
            dst.fill(using: .sourceAtop)
            return true
        }
        tinted.isTemplate = false
        if symbolCache.count > 256 { symbolCache.removeAll(keepingCapacity: true) }
        symbolCache[key] = tinted
        return tinted
    }
}
