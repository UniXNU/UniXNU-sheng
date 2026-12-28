// SPDX-License-Identifier: BSD-2-Clause-Patent
// Independent Dynamic Morphing Top Bar & Expanded Candidate Grid for OPD2515 Virtual Keyboard.
//
// Strictly decoupled from OPDMultiTouchKeyView's static Retina keyplane bitmap cache:
// candidate updates redraw ONLY this 44 pt strip (0 keyplane rebuilds!).
//
// Modes:
//   1. Composing Mode (Chinese IME / Rime active):
//        [ preedit pill (tap to commit raw) ] | [ horizontally scrollable candidates, min >= 44pt ] | [ chevron.down ]
//   2. Context-Pruned Idle/Typing Mode:
//        3-6 high-frequency items tailored to Normal / URL / Email / Search / Terminal / Password.

import AppKit
import CoreText
import QuartzCore

@MainActor
protocol OPDTopBarDelegate: AnyObject {
    func topBarDidTriggerAction(_ action: OPDTopBarAction, anchorRectInScreen: NSRect)
    func topBarDidSelectCandidate(index: Int, generation: UInt64)
    func topBarDidTapPreeditRaw()
    func topBarDidToggleCandidateGrid()
    func topBarDidRequestMoreCandidates()
}

@MainActor
private final class OPDTopBarDirectTouchGR: NSGestureRecognizer {
    var onDown: ((NSPoint) -> Void)?
    var onMove: ((NSPoint) -> Void)?
    var onUp: ((NSPoint, Bool) -> Void)?

    override init(target: Any?, action: Selector?) {
        super.init(target: target, action: action)
        allowedTouchTypes = [.direct]
        delaysPrimaryMouseButtonEvents = false
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    override func touchesBegan(with event: NSEvent) {
        guard let v = view, let t = event.touches(matching: .began, in: v).first else { return }
        onDown?(t.location(in: v))
        if state == .possible { state = .began }
    }

    override func touchesMoved(with event: NSEvent) {
        guard let v = view, let t = event.touches(matching: .moved, in: v).first else { return }
        onMove?(t.location(in: v))
        if state == .began || state == .changed { state = .changed }
    }

    override func touchesEnded(with event: NSEvent) {
        guard let v = view, let t = event.touches(matching: .ended, in: v).first else {
            onUp?(.zero, true)
            state = .ended
            return
        }
        onUp?(t.location(in: v), false)
        state = .ended
    }

    override func touchesCancelled(with event: NSEvent) {
        onUp?(.zero, true)
        state = .cancelled
    }
}

@MainActor
final class OPDTopBarView: NSView {
    weak var delegate: OPDTopBarDelegate?

    var isDarkAppearance: Bool = true {
        didSet {
            if oldValue != isDarkAppearance {
                symbolCache.removeAll(keepingCapacity: true)
                ctLineCache.removeAll(keepingCapacity: true)
                chipImageCache.removeAll(keepingCapacity: true)
                lastExpandKey = ""
                lastPreeditKey = ""
                needsDisplay = true
            }
        }
    }
    var isFloating: Bool = false {
        didSet {
            if oldValue != isFloating {
                ctLineCache.removeAll(keepingCapacity: true)
                chipImageCache.removeAll(keepingCapacity: true)
                lastExpandKey = ""
                lastPreeditKey = ""
                rebuildItems()
                layoutComposingStrip()
            }
        }
    }
    var isChineseActive: Bool = false { didSet { if oldValue != isChineseActive { rebuildItems() } } }
    var contextKind: OPDInputContextKind = .normal { didSet { if oldValue != contextKind { rebuildItems() } } }
    var isGridExpanded: Bool = false { didSet { if oldValue != isGridExpanded { needsDisplay = true } } }
    var highlightUndo: Bool = false { didSet { if oldValue != highlightUndo { rebuildItems() } } }
    var quickTypeCandidates: [String] = [] { didSet { if oldValue != quickTypeCandidates { rebuildItems() } } }

    var candidateState: OPDCandidateSnapshot = .empty {
        didSet {
            guard oldValue != candidateState else { return }
            let visualChanged =
                oldValue.isComposing != candidateState.isComposing ||
                oldValue.preedit != candidateState.preedit ||
                oldValue.candidates != candidateState.candidates ||
                oldValue.highlightedIndex != candidateState.highlightedIndex ||
                oldValue.page != candidateState.page ||
                oldValue.isLastPage != candidateState.isLastPage
            guard visualChanged else { return }
            let changedList = oldValue.candidates != candidateState.candidates || oldValue.isComposing != candidateState.isComposing
            if changedList {
                lastCandidateRefreshTime = CACurrentMediaTime()
            }
            if !candidateState.isComposing || candidateState.page == 0 {
                scrollOffsetX = 0
            }
            let layoutChanged =
                oldValue.isComposing != candidateState.isComposing ||
                oldValue.preedit != candidateState.preedit ||
                oldValue.candidates != candidateState.candidates ||
                oldValue.page != candidateState.page
            if layoutChanged {
                layoutComposingStrip()
            }
            if window != nil && !isHidden {
                syncSublayers()
            } else {
                needsDisplay = true
            }
        }
    }

    // Read-only telemetry for Gate C performance & cache regression assertions
    private(set) var symbolCacheMissCount: Int = 0
    private(set) var textMeasureMissCount: Int = 0
    private(set) var layoutComposingCount: Int = 0
    private(set) var drawCount: Int = 0

    private struct TextMetrics {
        let width: CGFloat
        let ascent: CGFloat
        let descent: CGFloat
    }
    private struct CachedCTLine {
        let line: CTLine
        let width: CGFloat
        let ascent: CGFloat
        let descent: CGFloat
    }
    private struct LaidOutItem {
        let item: OPDTopBarItem
        let frame: NSRect
    }
    private struct LaidOutCandidate {
        let index: Int
        let text: String
        let frame: NSRect // in unscrolled content coords inside candidateClipRect
    }

    private var laidOutItems: [LaidOutItem] = []
    private var preeditRect: NSRect = .zero
    private var expandRect: NSRect = .zero
    private var candidateClipRect: NSRect = .zero
    private var laidOutCandidates: [LaidOutCandidate] = []
    private var candidateContentWidth: CGFloat = 0
    private var scrollOffsetX: CGFloat = 0

    // Bounded caches: eliminate repeated CoreText measurement, chip rasterization & SF Symbol tinting
    private var textMetricsCache: [String: TextMetrics] = [:]
    private var ctLineCache: [String: CachedCTLine] = [:]
    private var symbolCache: [String: NSImage] = [:]
    private var chipImageCache: [String: CGImage] = [:]
    private(set) var chipCacheMissCount: Int = 0

    // Pure GPU sublayer pool (eliminates 1.07 MB full-bar bitmap upload & RGBA->BGRA swizzle per keystroke!)
    private static let noImplicitActions: [String: CAAction] = [
        "position": NSNull(),
        "bounds": NSNull(),
        "contents": NSNull(),
        "contentsScale": NSNull(),
        "hidden": NSNull(),
        "opacity": NSNull(),
        "backgroundColor": NSNull(),
        "sublayers": NSNull(),
    ]
    private static let nativeBgraBitmapInfo: UInt32 =
        CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue

    private let dividerLayer: CALayer = {
        let l = CALayer()
        l.actions = noImplicitActions
        return l
    }()
    private let preeditLayer: CALayer = {
        let l = CALayer()
        l.actions = noImplicitActions
        l.contentsGravity = .resize
        l.isHidden = true
        return l
    }()
    private let expandLayer: CALayer = {
        let l = CALayer()
        l.actions = noImplicitActions
        l.contentsGravity = .resize
        l.isHidden = true
        return l
    }()
    private let candidateClipLayer: CALayer = {
        let l = CALayer()
        l.actions = noImplicitActions
        l.masksToBounds = true
        l.isHidden = true
        return l
    }()
    private let candidateChipLayers: [CALayer] = (0..<20).map { _ in
        let l = CALayer()
        l.actions = noImplicitActions
        l.contentsGravity = .resize
        l.isHidden = true
        return l
    }
    private let contextItemLayers: [CALayer] = (0..<12).map { _ in
        let l = CALayer()
        l.actions = noImplicitActions
        l.contentsGravity = .resize
        l.isHidden = true
        return l
    }
    private var activeCandLayerCount: Int = 0
    private var activeItemLayerCount: Int = 0
    private var lastExpandKey: String = ""
    private var lastPreeditKey: String = ""

    private func ensureSublayersAttached() {
        guard let root = layer else { return }
        if dividerLayer.superlayer !== root {
            root.actions = Self.noImplicitActions
            root.addSublayer(dividerLayer)
            root.addSublayer(preeditLayer)
            root.addSublayer(candidateClipLayer)
            for cl in candidateChipLayers {
                candidateClipLayer.addSublayer(cl)
            }
            root.addSublayer(expandLayer)
            for il in contextItemLayers {
                root.addSublayer(il)
            }
        }
    }

    // Cached fonts (zero per-frame NSFont allocation)
    private static let fontPreeditDocked   = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
    private static let fontPreeditFloating = NSFont.systemFont(ofSize: 12.0, weight: .semibold)
    private static let fontCandRegDocked   = NSFont.systemFont(ofSize: 17.5, weight: .regular)
    private static let fontCandRegFloating = NSFont.systemFont(ofSize: 15.5, weight: .regular)
    private static let fontCandBoldDocked  = NSFont.systemFont(ofSize: 17.5, weight: .semibold)
    private static let fontCandBoldFloat   = NSFont.systemFont(ofSize: 15.5, weight: .semibold)
    private static let fontItemDocked      = NSFont.systemFont(ofSize: 13.0, weight: .medium)
    private static let fontItemFloating    = NSFont.systemFont(ofSize: 12.0, weight: .medium)

    func debugItemSnapshots() -> [(id: String, label: String, frame: NSRect)] {
        laidOutItems.map { ($0.item.id, $0.item.label, $0.frame) }
    }

    func debugCandidateSnapshots() -> [(index: Int, text: String, frame: NSRect)] {
        laidOutCandidates.map { c in
            let r = NSRect(x: candidateClipRect.minX + c.frame.minX - scrollOffsetX,
                           y: c.frame.minY,
                           width: c.frame.width,
                           height: c.frame.height)
            return (c.index, c.text, r)
        }
    }

    private var pressedID: String?
    private var pressedCandidateIdx: Int?
    private var pressedPreedit: Bool = false
    private var pressedExpand: Bool = false
    private var isDraggingCandidates: Bool = false
    private var dragStartPt: NSPoint = .zero
    private var dragLastX: CGFloat = 0
    private var lastDirectTouchTime: CFTimeInterval = 0
    private var lastCandidateRefreshTime: CFTimeInterval = 0

    override var isFlipped: Bool { true }
    override var isOpaque: Bool { false }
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

        let gr = OPDTopBarDirectTouchGR()
        gr.onDown = { [weak self] pt in
            self?.lastDirectTouchTime = CACurrentMediaTime()
            self?.handlePointerDown(at: pt)
        }
        gr.onMove = { [weak self] pt in
            self?.lastDirectTouchTime = CACurrentMediaTime()
            self?.handlePointerMove(to: pt)
        }
        gr.onUp = { [weak self] pt, cancelled in
            self?.lastDirectTouchTime = CACurrentMediaTime()
            self?.handlePointerUp(at: pt, cancelled: cancelled)
        }
        addGestureRecognizer(gr)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    override func setFrameSize(_ newSize: NSSize) {
        super.setFrameSize(newSize)
        rebuildItems()
        layoutComposingStrip()
    }

    func rebuildItems() {
        let specs = OPDKeyboardLayoutBuilder.topBarItems(
            context: contextKind,
            isChinese: isChineseActive,
            quickTypeCandidates: quickTypeCandidates,
            compact: isFloating,
            highlightUndo: highlightUndo
        )
        let padX: CGFloat = isFloating ? 7 : 10
        let gap: CGFloat = isFloating ? 4 : 6
        let h = max(24, bounds.height - 6)
        let y = (bounds.height - h) * 0.5
        let availW = max(0, bounds.width - padX * 2 - gap * CGFloat(max(0, specs.count - 1)))

        let fixedSum = specs.filter { !$0.isFlexible }.reduce(CGFloat(0)) { $0 + $1.minWidth }
        let flexCount = specs.filter { $0.isFlexible }.count
        let scale = (fixedSum > availW && fixedSum > 0) ? (availW / fixedSum) : 1.0
        let leftover = max(0, availW - fixedSum * scale)
        let flexW = flexCount > 0 ? (leftover / CGFloat(flexCount)) : 0

        laidOutItems.removeAll(keepingCapacity: true)
        var x = padX
        for sp in specs {
            let w = sp.isFlexible ? max(sp.minWidth, flexW) : (sp.minWidth * scale)
            if sp.action != .spacer {
                laidOutItems.append(LaidOutItem(item: sp, frame: NSRect(x: round(x), y: round(y), width: round(w), height: round(h))))
            }
            x += w + gap
        }
        needsDisplay = true
    }

    private func layoutComposingStrip() {
        layoutComposingCount &+= 1
        guard candidateState.isComposing, bounds.width > 40 else {
            preeditRect = .zero
            expandRect = .zero
            candidateClipRect = .zero
            laidOutCandidates.removeAll(keepingCapacity: true)
            candidateContentWidth = 0
            return
        }
        let padX: CGFloat = isFloating ? 7 : 10
        let gap: CGFloat = 6
        let h = max(26, bounds.height - 6)
        let y = round((bounds.height - h) * 0.5)

        // Left: preedit anchor pill (uses cached CoreText metrics, shared with draw)
        let preFont = isFloating ? Self.fontPreeditFloating : Self.fontPreeditDocked
        let preTag = isFloating ? "pf" : "pd"
        let preText = candidateState.preedit.isEmpty ? "…" : candidateState.preedit
        let preTextW = cachedTextMetrics(preText, font: preFont, fontTag: preTag).width
        let maxPreW = min(bounds.width * 0.30, isFloating ? 96 : 168)
        let preW = round(min(max(preTextW + 18, 44), maxPreW))
        preeditRect = NSRect(x: padX, y: y, width: preW, height: h)

        // Right: expand chevron button (min 44 pt)
        let expW: CGFloat = 44
        expandRect = NSRect(x: bounds.width - padX - expW, y: y, width: expW, height: h)

        // Center: scrollable candidate strip
        let clipX = preeditRect.maxX + gap
        let clipW = max(44, expandRect.minX - gap - clipX)
        candidateClipRect = NSRect(x: clipX, y: y, width: clipW, height: h)

        let candFont = isFloating ? Self.fontCandRegFloating : Self.fontCandRegDocked
        let candTag = isFloating ? "crf" : "crd"
        let minChipW: CGFloat = 44.0 // HI spec: even single-char candidates have >= 44 pt tap width!
        laidOutCandidates.removeAll(keepingCapacity: true)
        var cx: CGFloat = 0
        for (idx, word) in candidateState.candidates.enumerated() {
            let tw = cachedTextMetrics(word, font: candFont, fontTag: candTag).width
            let cw = round(max(minChipW, tw + 20))
            laidOutCandidates.append(LaidOutCandidate(index: idx, text: word, frame: NSRect(x: cx, y: 0, width: cw, height: h)))
            cx += cw + 4
        }
        candidateContentWidth = max(0, cx - 4)
        let maxScroll = max(0, candidateContentWidth - candidateClipRect.width)
        scrollOffsetX = min(max(scrollOffsetX, 0), maxScroll)
    }

    // MARK: - Pointer Handling (Direct Touch + Mouse Fallback)

    override func mouseDown(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        handlePointerDown(at: convert(event.locationInWindow, from: nil))
    }

    override func mouseDragged(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        handlePointerMove(to: convert(event.locationInWindow, from: nil))
    }

    override func mouseUp(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        handlePointerUp(at: convert(event.locationInWindow, from: nil), cancelled: false)
    }

    private func handlePointerDown(at pt: NSPoint) {
        dragStartPt = pt
        dragLastX = pt.x
        isDraggingCandidates = false
        let oldID = pressedID
        let oldCand = pressedCandidateIdx
        let oldPre = pressedPreedit
        let oldExp = pressedExpand
        pressedID = nil
        pressedCandidateIdx = nil
        pressedPreedit = false
        pressedExpand = false

        if candidateState.isComposing {
            if preeditRect.contains(pt) {
                pressedPreedit = true
            } else if expandRect.contains(pt) {
                pressedExpand = true
            } else if candidateClipRect.contains(pt) {
                let localX = pt.x - candidateClipRect.minX + scrollOffsetX
                if let hit = laidOutCandidates.first(where: { localX >= $0.frame.minX && localX <= $0.frame.maxX }) {
                    pressedCandidateIdx = hit.index
                }
            }
        } else {
            if let hit = laidOutItems.first(where: { $0.frame.contains(pt) }) {
                pressedID = hit.item.id
            }
        }
        if pressedID != oldID || pressedCandidateIdx != oldCand || pressedPreedit != oldPre || pressedExpand != oldExp {
            needsDisplay = true
        }
    }

    private func handlePointerMove(to pt: NSPoint) {
        guard candidateState.isComposing, candidateClipRect.insetBy(dx: 0, dy: -8).contains(dragStartPt) else { return }
        let dx = pt.x - dragLastX
        dragLastX = pt.x
        if !isDraggingCandidates && abs(pt.x - dragStartPt.x) > 8.0 {
            isDraggingCandidates = true
            pressedCandidateIdx = nil
        }
        if isDraggingCandidates {
            let maxScroll = max(0, candidateContentWidth - candidateClipRect.width)
            scrollOffsetX = min(max(scrollOffsetX - dx, 0), maxScroll)
            if scrollOffsetX >= maxScroll - 24 && !candidateState.isLastPage {
                delegate?.topBarDidRequestMoreCandidates()
            }
            needsDisplay = true
        }
    }

    private func handlePointerUp(at pt: NSPoint, cancelled: Bool) {
        let hadPressed = (pressedID != nil || pressedCandidateIdx != nil || pressedPreedit || pressedExpand)
        defer {
            pressedID = nil
            pressedCandidateIdx = nil
            pressedPreedit = false
            pressedExpand = false
            isDraggingCandidates = false
            if hadPressed {
                needsDisplay = true
            }
        }
        guard !cancelled else { return }

        if candidateState.isComposing {
            if pressedPreedit && preeditRect.contains(pt) {
                delegate?.topBarDidTapPreeditRaw()
                return
            }
            if pressedExpand && expandRect.contains(pt) {
                delegate?.topBarDidToggleCandidateGrid()
                return
            }
            if !isDraggingCandidates, let idx = pressedCandidateIdx, candidateClipRect.contains(pt) {
                // Brief 70 ms accidental-tap guard right after candidate list refreshed while finger wasn't down
                let sinceRefresh = CACurrentMediaTime() - lastCandidateRefreshTime
                guard sinceRefresh >= 0.070 || idx == 0 else { return }
                delegate?.topBarDidSelectCandidate(index: idx, generation: candidateState.generation)
            }
        } else if let pid = pressedID, let hit = laidOutItems.first(where: { $0.item.id == pid && $0.frame.insetBy(dx: -4, dy: -4).contains(pt) }) {
            let screenRect = window.map { $0.convertToScreen(convert(hit.frame, to: nil)) } ?? hit.frame
            delegate?.topBarDidTriggerAction(hit.item.action, anchorRectInScreen: screenRect)
        }
    }

    // MARK: - Pure Sublayer Rendering (Per-Chip Native BGRA8 Cache, Zero 1 MB Full-Bar Upload!)

    override func updateLayer() {
        syncSublayers()
    }

    /// Synchronously updates top bar sublayers (used by offscreen tests & updateLayer).
    func syncLayerNow() {
        syncSublayers()
    }

    private func syncSublayers() {
        ensureSublayersAttached()
        guard bounds.width > 4, bounds.height > 4 else { return }
        drawCount &+= 1
        let scale = max(1.0, window?.backingScaleFactor ?? 2.0)
        let pal = OPDKeyboardPalette.resolve(isDark: isDarkAppearance, isFloating: isFloating)

        dividerLayer.frame = CGRect(x: 10, y: bounds.height - 1.0, width: max(0, bounds.width - 20), height: 0.75)
        dividerLayer.backgroundColor = isDarkAppearance ? CGColor(gray: 1.0, alpha: 0.12) : CGColor(gray: 0.0, alpha: 0.08)

        if candidateState.isComposing {
            hideAllContextItemLayers()
            syncComposingSublayers(pal: pal, scale: scale)
        } else {
            hideComposingSublayers()
            syncContextItemSublayers(pal: pal, scale: scale)
        }
    }

    private func hideComposingSublayers() {
        if !preeditLayer.isHidden { preeditLayer.isHidden = true }
        if !expandLayer.isHidden { expandLayer.isHidden = true }
        if !candidateClipLayer.isHidden { candidateClipLayer.isHidden = true }
        if activeCandLayerCount > 0 {
            for i in 0..<activeCandLayerCount {
                candidateChipLayers[i].isHidden = true
            }
            activeCandLayerCount = 0
        }
    }

    private func hideAllContextItemLayers() {
        if activeItemLayerCount > 0 {
            for i in 0..<activeItemLayerCount {
                contextItemLayers[i].isHidden = true
            }
            activeItemLayerCount = 0
        }
    }

    private func syncComposingSublayers(pal: OPDKeyboardPalette, scale: CGFloat) {
        let scaleTag = Int((scale * 10).rounded())

        // 1. Preedit pill (tiny ~70x38 pt native BGRA8 chip, cached by key)
        if preeditRect.width > 1 && preeditRect.height > 1 {
            let preBg = pressedPreedit ? pal.accentKeyBg : pal.functionKeyBg
            let preFg = pressedPreedit ? pal.accentFg : pal.primaryFg
            let preFont = isFloating ? Self.fontPreeditFloating : Self.fontPreeditDocked
            let preTag = isFloating ? "pf" : "pd"
            let preKey = "pre|\(candidateState.preedit)|\(pressedPreedit ? 1 : 0)|\(isDarkAppearance ? 1 : 0)|\(isFloating ? 1 : 0)|\(Int(preeditRect.width))x\(Int(preeditRect.height))@\(scaleTag)"
            preeditLayer.frame = preeditRect
            preeditLayer.contentsScale = scale
            if preKey != lastPreeditKey || preeditLayer.contents == nil {
                lastPreeditKey = preKey
                preeditLayer.contents = cachedTextChipImage(
                    cacheKey: preKey,
                    size: preeditRect.size,
                    bg: preBg,
                    text: candidateState.preedit,
                    insetX: 6,
                    font: preFont,
                    fontTag: preTag,
                    fg: preFg,
                    truncate: true,
                    scale: scale
                )
            }
            if preeditLayer.isHidden { preeditLayer.isHidden = false }
        } else if !preeditLayer.isHidden {
            preeditLayer.isHidden = true
        }

        // 2. Scrollable visible candidate chips (only visible chips, each ~50x38 pt cached by word+state!)
        candidateClipLayer.frame = candidateClipRect
        if candidateClipLayer.isHidden { candidateClipLayer.isHidden = false }

        let candFont = isFloating ? Self.fontCandRegFloating : Self.fontCandRegDocked
        let candTag = isFloating ? "crf" : "crd"
        let boldFont = isFloating ? Self.fontCandBoldFloat : Self.fontCandBoldDocked
        let boldTag = isFloating ? "cbf" : "cbd"
        let topHighlightAlpha: CGFloat = isDarkAppearance ? 0.65 : 0.90
        let topHighlightBg = OPDRGBA(
            pal.standardKeyBg.r,
            pal.standardKeyBg.g,
            pal.standardKeyBg.b,
            pal.standardKeyBg.a * topHighlightAlpha
        )

        var slot = 0
        for c in laidOutCandidates {
            let localX = c.frame.minX - scrollOffsetX
            if localX + c.frame.width < 0 || localX > candidateClipRect.width { continue }
            guard slot < candidateChipLayers.count else { break }

            let isSel = (c.index == pressedCandidateIdx)
            let isTop = (c.index == candidateState.highlightedIndex)
            let stateTag = isSel ? 2 : (isTop ? 1 : 0)
            let chipKey = "c|\(c.text)|\(stateTag)|\(isDarkAppearance ? 1 : 0)|\(isFloating ? 1 : 0)|\(Int(c.frame.width))x\(Int(c.frame.height))@\(scaleTag)"
            let bg: OPDRGBA? = isSel ? pal.accentKeyBg : (isTop ? topHighlightBg : nil)
            let fg: OPDRGBA = isSel ? pal.accentFg : pal.primaryFg
            let img = cachedTextChipImage(
                cacheKey: chipKey,
                size: c.frame.size,
                bg: bg,
                text: c.text,
                insetX: 0,
                font: isTop ? boldFont : candFont,
                fontTag: isTop ? boldTag : candTag,
                fg: fg,
                truncate: false,
                scale: scale
            )

            let cl = candidateChipLayers[slot]
            cl.frame = CGRect(x: localX, y: 0, width: c.frame.width, height: c.frame.height)
            cl.contentsScale = scale
            if (cl.contents as AnyObject?) !== (img as AnyObject?) {
                cl.contents = img
            }
            if cl.isHidden { cl.isHidden = false }
            slot += 1
        }
        if slot < activeCandLayerCount {
            for i in slot..<activeCandLayerCount {
                candidateChipLayers[i].isHidden = true
            }
        }
        activeCandLayerCount = slot

        // 3. Expand chevron button (44x38 pt, cached once — 0 re-uploads during typing!)
        if expandRect.width > 1 && expandRect.height > 1 {
            let expBg = (pressedExpand || isGridExpanded) ? pal.accentKeyBg : pal.functionKeyBg
            let expFg = (pressedExpand || isGridExpanded) ? pal.accentFg : pal.primaryFg
            let sym = isGridExpanded ? "chevron.up" : "chevron.down"
            let expKey = "exp|\(sym)|\(pressedExpand ? 1 : 0)|\(isGridExpanded ? 1 : 0)|\(isDarkAppearance ? 1 : 0)|\(isFloating ? 1 : 0)|\(Int(expandRect.width))x\(Int(expandRect.height))@\(scaleTag)"
            expandLayer.frame = expandRect
            expandLayer.contentsScale = scale
            if expKey != lastExpandKey || expandLayer.contents == nil {
                lastExpandKey = expKey
                expandLayer.contents = cachedSymbolChipImage(
                    cacheKey: expKey,
                    size: expandRect.size,
                    bg: expBg,
                    symbol: sym,
                    symSize: 13.5,
                    label: nil,
                    font: Self.fontItemDocked,
                    fontTag: "id",
                    fg: expFg,
                    scale: scale
                )
            }
            if expandLayer.isHidden { expandLayer.isHidden = false }
        } else if !expandLayer.isHidden {
            expandLayer.isHidden = true
        }
    }

    private func syncContextItemSublayers(pal: OPDKeyboardPalette, scale: CGFloat) {
        let font = isFloating ? Self.fontItemFloating : Self.fontItemDocked
        let fontTag = isFloating ? "if" : "id"
        let scaleTag = Int((scale * 10).rounded())
        var slot = 0
        for lo in laidOutItems {
            guard slot < contextItemLayers.count, lo.frame.width > 1, lo.frame.height > 1 else { break }
            let isPressed = (lo.item.id == pressedID)
            let isEmph = lo.item.isEmphasized
            let bg: OPDRGBA
            let fg: OPDRGBA
            let bgTag: Int
            if isPressed || isEmph {
                bg = isPressed ? pal.accentKeyPressedBg : pal.accentKeyBg
                fg = pal.accentFg
                bgTag = isPressed ? 3 : 2
            } else if case .quickType = lo.item.action {
                bg = pal.standardKeyBg
                fg = pal.primaryFg
                bgTag = 1
            } else {
                bg = pal.shortcutKeyBg
                fg = pal.primaryFg
                bgTag = 0
            }

            let img: CGImage?
            if let sym = lo.item.symbol, !lo.item.label.isEmpty, lo.frame.width >= 56 {
                let symSize: CGFloat = isFloating ? 11 : 12
                let key = "is|\(sym)|\(lo.item.label)|\(bgTag)|\(isDarkAppearance ? 1 : 0)|\(isFloating ? 1 : 0)|\(Int(lo.frame.width))x\(Int(lo.frame.height))@\(scaleTag)"
                img = cachedSymbolChipImage(cacheKey: key, size: lo.frame.size, bg: bg, symbol: sym, symSize: symSize, label: lo.item.label, font: font, fontTag: fontTag, fg: fg, scale: scale)
            } else if let sym = lo.item.symbol {
                let symSize: CGFloat = isFloating ? 12.5 : 13.5
                let key = "so|\(sym)|\(bgTag)|\(isDarkAppearance ? 1 : 0)|\(isFloating ? 1 : 0)|\(Int(lo.frame.width))x\(Int(lo.frame.height))@\(scaleTag)"
                img = cachedSymbolChipImage(cacheKey: key, size: lo.frame.size, bg: bg, symbol: sym, symSize: symSize, label: nil, font: font, fontTag: fontTag, fg: fg, scale: scale)
            } else {
                let key = "tx|\(lo.item.label)|\(bgTag)|\(isDarkAppearance ? 1 : 0)|\(isFloating ? 1 : 0)|\(Int(lo.frame.width))x\(Int(lo.frame.height))@\(scaleTag)"
                img = cachedTextChipImage(cacheKey: key, size: lo.frame.size, bg: bg, text: lo.item.label, insetX: 4, font: font, fontTag: fontTag, fg: fg, truncate: true, scale: scale)
            }

            let il = contextItemLayers[slot]
            il.frame = lo.frame
            il.contentsScale = scale
            if (il.contents as AnyObject?) !== (img as AnyObject?) {
                il.contents = img
            }
            if il.isHidden { il.isHidden = false }
            slot += 1
        }
        if slot < activeItemLayerCount {
            for i in slot..<activeItemLayerCount {
                contextItemLayers[i].isHidden = true
            }
        }
        activeItemLayerCount = slot
    }

    private func makeNativeBgraContext(size: NSSize, scale: CGFloat) -> CGContext? {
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
        return ctx
    }

    private func cachedTextChipImage(
        cacheKey: String,
        size: NSSize,
        bg: OPDRGBA?,
        text: String,
        insetX: CGFloat,
        font: NSFont,
        fontTag: String,
        fg: OPDRGBA,
        truncate: Bool,
        scale: CGFloat
    ) -> CGImage? {
        if let hit = chipImageCache[cacheKey] { return hit }
        chipCacheMissCount &+= 1
        guard let ctx = makeNativeBgraContext(size: size, scale: scale) else { return nil }
        let localRect = NSRect(origin: .zero, size: size)
        if let bg {
            fillRoundedRect(localRect, radius: 9, color: cgColor(bg), in: ctx)
        }
        drawCenteredCTLine(text, in: localRect.insetBy(dx: insetX, dy: 0), font: font, fontTag: fontTag, color: fg, truncate: truncate, in: ctx)
        guard let img = ctx.makeImage() else { return nil }
        if chipImageCache.count >= 256 {
            chipImageCache.removeAll(keepingCapacity: true)
        }
        chipImageCache[cacheKey] = img
        return img
    }

    private func cachedSymbolChipImage(
        cacheKey: String,
        size: NSSize,
        bg: OPDRGBA,
        symbol: String,
        symSize: CGFloat,
        label: String?,
        font: NSFont,
        fontTag: String,
        fg: OPDRGBA,
        scale: CGFloat
    ) -> CGImage? {
        if let hit = chipImageCache[cacheKey] { return hit }
        chipCacheMissCount &+= 1
        guard let ctx = makeNativeBgraContext(size: size, scale: scale) else { return nil }
        let localRect = NSRect(origin: .zero, size: size)
        fillRoundedRect(localRect, radius: 9, color: cgColor(bg), in: ctx)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        if let label, !label.isEmpty, let tinted = cachedTintedSymbol(symbol, size: symSize, color: fg) {
            let cl = cachedCTLine(label, font: font, fontTag: fontTag, color: fg)
            let totalW = tinted.size.width + 4 + cl.width
            let x0 = round(localRect.midX - totalW * 0.5)
            tinted.draw(in: NSRect(
                x: x0,
                y: round(localRect.midY - tinted.size.height * 0.5),
                width: tinted.size.width,
                height: tinted.size.height
            ))
            let baselineY = round(localRect.midY + (cl.ascent - cl.descent) * 0.5)
            ctx.saveGState()
            ctx.textMatrix = CGAffineTransform(scaleX: 1.0, y: -1.0)
            ctx.textPosition = CGPoint(x: round(x0 + tinted.size.width + 4), y: baselineY)
            CTLineDraw(cl.line, ctx)
            ctx.restoreGState()
        } else {
            drawCachedSymbol(symbol, size: symSize, in: localRect, color: fg)
        }
        NSGraphicsContext.restoreGraphicsState()
        guard let img = ctx.makeImage() else { return nil }
        if chipImageCache.count >= 256 {
            chipImageCache.removeAll(keepingCapacity: true)
        }
        chipImageCache[cacheKey] = img
        return img
    }

    override func draw(_ dirtyRect: NSRect) {
        // Not invoked when wantsUpdateLayer == true; kept as fallback only.
        syncSublayers()
    }

    private func fillRoundedRect(_ rect: CGRect, radius: CGFloat, color: CGColor, in ctx: CGContext) {
        let r = min(radius, min(rect.width, rect.height) * 0.5)
        ctx.setFillColor(color)
        ctx.addPath(CGPath(roundedRect: rect, cornerWidth: r, cornerHeight: r, transform: nil))
        ctx.fillPath()
    }

    private func colorKey(_ c: OPDRGBA) -> String {
        "\(Int((c.r * 255).rounded())),\(Int((c.g * 255).rounded())),\(Int((c.b * 255).rounded())),\(Int((c.a * 255).rounded()))"
    }

    private func cachedTextMetrics(_ text: String, font: NSFont, fontTag: String) -> TextMetrics {
        let key = "\(fontTag)|\(text)"
        if let hit = textMetricsCache[key] { return hit }
        textMeasureMissCount &+= 1
        let attr = NSAttributedString(string: text, attributes: [.font: font])
        let line = CTLineCreateWithAttributedString(attr)
        var ascent: CGFloat = 0
        var descent: CGFloat = 0
        var leading: CGFloat = 0
        let width = CGFloat(CTLineGetTypographicBounds(line, &ascent, &descent, &leading))
        let m = TextMetrics(width: width, ascent: ascent, descent: descent)
        if textMetricsCache.count >= 512 {
            textMetricsCache.removeAll(keepingCapacity: true)
        }
        textMetricsCache[key] = m
        return m
    }

    private func cachedCTLine(_ text: String, font: NSFont, fontTag: String, color: OPDRGBA) -> CachedCTLine {
        let key = "\(fontTag)|\(colorKey(color))|\(text)"
        if let hit = ctLineCache[key] { return hit }
        let attr = NSAttributedString(string: text, attributes: [.font: font, .foregroundColor: nsColor(color)])
        let line = CTLineCreateWithAttributedString(attr)
        var ascent: CGFloat = 0
        var descent: CGFloat = 0
        var leading: CGFloat = 0
        let width = CGFloat(CTLineGetTypographicBounds(line, &ascent, &descent, &leading))
        let cl = CachedCTLine(line: line, width: width, ascent: ascent, descent: descent)
        if ctLineCache.count >= 256 {
            ctLineCache.removeAll(keepingCapacity: true)
        }
        ctLineCache[key] = cl
        // Also populate width cache so subsequent layout passes hit without re-measuring
        let mKey = "\(fontTag)|\(text)"
        if textMetricsCache[mKey] == nil {
            if textMetricsCache.count >= 512 { textMetricsCache.removeAll(keepingCapacity: true) }
            textMetricsCache[mKey] = TextMetrics(width: width, ascent: ascent, descent: descent)
        }
        return cl
    }

    private func drawCenteredCTLine(
        _ text: String,
        in rect: NSRect,
        font: NSFont,
        fontTag: String,
        color: OPDRGBA,
        truncate: Bool,
        in ctx: CGContext
    ) {
        guard !text.isEmpty, rect.width > 1 else { return }
        let cl = cachedCTLine(text, font: font, fontTag: fontTag, color: color)
        var lineToDraw = cl.line
        var drawWidth = cl.width
        if truncate && drawWidth > rect.width {
            let ellip = cachedCTLine("…", font: font, fontTag: fontTag, color: color)
            if let trunc = CTLineCreateTruncatedLine(cl.line, Double(rect.width), .middle, ellip.line) {
                lineToDraw = trunc
                drawWidth = CGFloat(CTLineGetTypographicBounds(trunc, nil, nil, nil))
            }
        }
        let x = round(rect.midX - min(drawWidth, rect.width) * 0.5)
        let baselineY = round(rect.midY + (cl.ascent - cl.descent) * 0.5)
        ctx.saveGState()
        if drawWidth > rect.width {
            ctx.clip(to: rect)
        }
        ctx.textMatrix = CGAffineTransform(scaleX: 1.0, y: -1.0)
        ctx.textPosition = CGPoint(x: x, y: baselineY)
        CTLineDraw(lineToDraw, ctx)
        ctx.restoreGState()
    }

    private func cachedTintedSymbol(_ name: String, size: CGFloat, color: OPDRGBA) -> NSImage? {
        let key = "\(name)|\(Int((size * 10).rounded()))|\(colorKey(color))"
        if let hit = symbolCache[key] { return hit }
        symbolCacheMissCount &+= 1
        let cfg = NSImage.SymbolConfiguration(pointSize: size, weight: .semibold)
        guard let base = NSImage(systemSymbolName: name, accessibilityDescription: name)?.withSymbolConfiguration(cfg) else { return nil }
        let c = nsColor(color)
        let tinted = NSImage(size: base.size, flipped: false) { r in
            base.draw(in: r)
            c.set()
            r.fill(using: .sourceAtop)
            return true
        }
        tinted.isTemplate = false
        if symbolCache.count >= 128 {
            symbolCache.removeAll(keepingCapacity: true)
        }
        symbolCache[key] = tinted
        return tinted
    }

    private func drawCachedSymbol(_ name: String, size: CGFloat, in rect: NSRect, color: OPDRGBA) {
        guard let t = cachedTintedSymbol(name, size: size, color: color) else { return }
        t.draw(in: NSRect(x: round(rect.midX - t.size.width * 0.5), y: round(rect.midY - t.size.height * 0.5), width: t.size.width, height: t.size.height))
    }

    private func nsColor(_ c: OPDRGBA) -> NSColor {
        NSColor(srgbRed: c.r, green: c.g, blue: c.b, alpha: c.a)
    }

    private func cgColor(_ c: OPDRGBA) -> CGColor {
        CGColor(srgbRed: c.r, green: c.g, blue: c.b, alpha: c.a)
    }
}

// MARK: - Expanded Multi-Line Candidate Grid Overlay (replaces keyplane when chevron tapped)

@MainActor
final class OPDCandidateGridView: NSView {
    weak var delegate: OPDTopBarDelegate?
    var isDarkAppearance: Bool = true { didSet { needsDisplay = true } }
    var isFloating: Bool = false { didSet { rebuildGrid() } }
    var candidateState: OPDCandidateSnapshot = .empty {
        didSet {
            if oldValue.page != candidateState.page && candidateState.page == 0 {
                scrollOffsetY = 0
            }
            rebuildGrid()
        }
    }

    private struct GridCell {
        let index: Int
        let text: String
        let frame: NSRect
    }
    private var cells: [GridCell] = []
    private var contentHeight: CGFloat = 0
    private var scrollOffsetY: CGFloat = 0
    private var pressedIdx: Int?
    private var isDragging: Bool = false
    private var dragStartPt: NSPoint = .zero
    private var dragLastY: CGFloat = 0
    private var lastDirectTouchTime: CFTimeInterval = 0

    override var isFlipped: Bool { true }
    override var isOpaque: Bool { false }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override var acceptsFirstResponder: Bool { false }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.backgroundColor = NSColor.clear.cgColor
        allowedTouchTypes = [.direct]

        let gr = OPDTopBarDirectTouchGR()
        gr.onDown = { [weak self] pt in
            self?.lastDirectTouchTime = CACurrentMediaTime()
            self?.handleDown(pt)
        }
        gr.onMove = { [weak self] pt in
            self?.lastDirectTouchTime = CACurrentMediaTime()
            self?.handleMove(pt)
        }
        gr.onUp = { [weak self] pt, c in
            self?.lastDirectTouchTime = CACurrentMediaTime()
            self?.handleUp(pt, cancelled: c)
        }
        addGestureRecognizer(gr)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    override func setFrameSize(_ newSize: NSSize) {
        super.setFrameSize(newSize)
        rebuildGrid()
    }

    private func rebuildGrid() {
        cells.removeAll(keepingCapacity: true)
        guard bounds.width > 40 else { return }
        let pad: CGFloat = 10
        let gap: CGFloat = 6
        let rowH: CGFloat = isFloating ? 40 : 46
        let cols = max(4, Int(floor((bounds.width - pad * 2 + gap) / (isFloating ? 62 : 76))))
        let cellW = floor((bounds.width - pad * 2 - gap * CGFloat(cols - 1)) / CGFloat(cols))

        var x = pad
        var y = pad
        var col = 0
        for (idx, word) in candidateState.candidates.enumerated() {
            let span = word.count >= 4 ? min(cols, 2) : 1
            if col + span > cols {
                col = 0
                x = pad
                y += rowH + gap
            }
            let w = cellW * CGFloat(span) + gap * CGFloat(span - 1)
            cells.append(GridCell(index: idx, text: word, frame: NSRect(x: x, y: y, width: w, height: rowH)))
            col += span
            x += w + gap
        }
        contentHeight = cells.isEmpty ? 0 : (y + rowH + pad)
        scrollOffsetY = min(max(scrollOffsetY, 0), max(0, contentHeight - bounds.height))
        needsDisplay = true
    }

    override func mouseDown(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        handleDown(convert(event.locationInWindow, from: nil))
    }

    override func mouseDragged(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        handleMove(convert(event.locationInWindow, from: nil))
    }

    override func mouseUp(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        handleUp(convert(event.locationInWindow, from: nil), cancelled: false)
    }

    private func handleDown(_ pt: NSPoint) {
        dragStartPt = pt
        dragLastY = pt.y
        isDragging = false
        let cp = NSPoint(x: pt.x, y: pt.y + scrollOffsetY)
        pressedIdx = cells.first(where: { $0.frame.contains(cp) })?.index
        needsDisplay = true
    }

    private func handleMove(_ pt: NSPoint) {
        let dy = pt.y - dragLastY
        dragLastY = pt.y
        if !isDragging && abs(pt.y - dragStartPt.y) > 8.0 {
            isDragging = true
            pressedIdx = nil
        }
        if isDragging {
            let maxS = max(0, contentHeight - bounds.height)
            scrollOffsetY = min(max(scrollOffsetY - dy, 0), maxS)
            if scrollOffsetY >= maxS - 20 && !candidateState.isLastPage {
                delegate?.topBarDidRequestMoreCandidates()
            }
            needsDisplay = true
        }
    }

    private func handleUp(_ pt: NSPoint, cancelled: Bool) {
        defer {
            pressedIdx = nil
            isDragging = false
            needsDisplay = true
        }
        guard !cancelled, !isDragging, let idx = pressedIdx else { return }
        let cp = NSPoint(x: pt.x, y: pt.y + scrollOffsetY)
        if cells.first(where: { $0.index == idx && $0.frame.contains(cp) }) != nil {
            delegate?.topBarDidSelectCandidate(index: idx, generation: candidateState.generation)
        }
    }

    override func draw(_ dirtyRect: NSRect) {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }
        let pal = OPDKeyboardPalette.resolve(isDark: isDarkAppearance, isFloating: isFloating)
        ctx.saveGState()
        ctx.clip(to: bounds)
        let font = NSFont.systemFont(ofSize: isFloating ? 16 : 18.5, weight: .regular)
        let p = NSMutableParagraphStyle()
        p.alignment = .center
        p.lineBreakMode = .byTruncatingTail
        for c in cells {
            let r = c.frame.offsetBy(dx: 0, dy: -scrollOffsetY)
            if r.maxY < 0 || r.minY > bounds.height { continue }
            let isSel = (c.index == pressedIdx)
            let bg = isSel ? pal.accentKeyBg : pal.standardKeyBg
            let fg = isSel ? pal.accentFg : pal.primaryFg
            NSColor(srgbRed: bg.r, green: bg.g, blue: bg.b, alpha: bg.a).setFill()
            NSBezierPath(roundedRect: r, xRadius: 9, yRadius: 9).fill()
            let attrs: [NSAttributedString.Key: Any] = [
                .font: font,
                .foregroundColor: NSColor(srgbRed: fg.r, green: fg.g, blue: fg.b, alpha: fg.a),
                .paragraphStyle: p,
            ]
            let sz = (c.text as NSString).size(withAttributes: attrs)
            let dr = NSRect(x: r.minX + 4, y: round(r.midY - sz.height * 0.5), width: r.width - 8, height: ceil(sz.height))
            (c.text as NSString).draw(in: dr, withAttributes: attrs)
        }
        ctx.restoreGState()
    }
}
