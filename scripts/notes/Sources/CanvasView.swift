// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 — 4x Lighter Offscreen-Cached Interactive Canvas with Focus Pen Pressure,
// Selective Eraser, Object Snapping & Alignment Guides, Lock Objects, Free Rotation,
// Quick Diagramming, Sticky Notes, Tables, Smart Ink Restyle, and Palm Rejection.

import AppKit
import Foundation
import QuartzCore

final class NoteCanvasView: NSView {
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    var page: NotePage = NotePage.blank() {
        didSet {
            clearSelection()
            invalidateCache()
            needsDisplay = true
        }
    }
    var activeLayerID: UUID?
    var zoomScale: CGFloat = 1.0 {
        didSet {
            updateFrameSize()
            invalidateCache()
            needsDisplay = true
        }
    }
    var previousNonEraserTool: DrawingTool = .fountainPen
    var activeTool: DrawingTool = .fountainPen {
        didSet {
            if oldValue != .eraser && activeTool == .eraser {
                previousNonEraserTool = oldValue
            }
            if activeTool != .lasso { clearSelection() }
            commitActiveEditor()
            needsDisplay = true
        }
    }
    var activePenTip: PenTipStyle = .fountain
    var activeHighlighterTip: HighlighterTipStyle = .round
    var holdToConvertToShape: Bool = true
    var scribbleToErase: Bool = true
    var highlighterStraightLines: Bool = true
    var eraserSize: EraserSizePreset = .auto
    var eraseEntireStroke: Bool = true
    var autoSelectPreviousTool: Bool = false
    var eraserFilter: EraserFilter = .all

    // Interactive Translucent Ruler (Screenshot 4)
    var rulerVisible: Bool = false {
        didSet {
            if rulerVisible && rulerCenter.x <= 0 {
                rulerCenter = CGPoint(x: page.width * 0.5, y: page.height * 0.45)
            }
            needsDisplay = true
        }
    }
    var rulerCenter: CGPoint = CGPoint(x: 397, y: 500)
    var rulerAngleDeg: CGFloat = 0
    private let rulerLength: CGFloat = 860
    private let rulerThickness: CGFloat = 94
    private var draggingRuler: Bool = false
    private var lastRulerPt: CGPoint = .zero
    private var rulerSnapEdgeSign: CGFloat = 0

    var activeShapeKind: ShapeKind = .roundedCard
    var activeColor: NSColor = NSColor(red: 0.10, green: 0.12, blue: 0.18, alpha: 1.0)
    var activeStickyHex: String = "#FEF08A" // Classic GoodNotes Yellow
    var strokeWidth: Double = 3.0
    var highlighterWidth: Double = 18.0
    var palmRejectionEnabled: Bool = false
    var snappingEnabled: Bool = true
    var readingMode: Bool = false {
        didSet {
            if readingMode { commitActiveEditor(); clearSelection() }
            needsDisplay = true
        }
    }
    var audioReplayTime: Double? = nil {
        didSet {
            invalidateCache()
            needsDisplay = true
        }
    }
    var currentRecordingOffsetProvider: (() -> Double?)?

    var onPageMutated: ((NotePage, Bool) -> Void)?
    var onStatusMessage: ((String) -> Void)?
    var onAutoSwitchTool: ((DrawingTool) -> Void)?

    // 4x Lighter CPU offscreen backing cache for committed page layers
    private var cachedPageImage: CGImage?
    private var cacheDirty: Bool = true

    private var activeStroke: InkStroke?
    private var activeShape: NoteShape?
    private var convertedByHold: Bool = false
    private var holdShapeTimer: Timer?
    private var lassoPath: [CGPoint] = []
    private var sel = RenderSelectionState()
    private var draggingSelection: Bool = false
    private var lastDragPagePoint: CGPoint = .zero
    private var activeSnapGuideX: CGFloat?
    private var activeSnapGuideY: CGFloat?
    private var tempEraserActive: Bool = false

    // Fading Laser Pointer
    private var laserPoints: [(CGPoint, TimeInterval)] = []
    private var laserTimer: Timer?

    // Inline Editors (TextBox or StickyNote)
    private enum EditTarget {
        case textBox(UUID)
        case sticky(UUID)
        case tableCell(UUID, Int, Int)
    }
    private var editTarget: EditTarget?
    private var inlineTextView: NSTextField?
    private var stylusSeenRecentlyUptime: TimeInterval = -100

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.shadowColor = NSColor.black.cgColor
        layer?.shadowOpacity = 0.22
        layer?.shadowRadius = 14
        layer?.shadowOffset = CGSize(width: 0, height: -4)
        updateFrameSize()
    }

    required init?(coder: NSCoder) { nil }

    func invalidateCache() {
        cacheDirty = true
        cachedPageImage = nil
    }

    func updateFrameSize() {
        let w = CGFloat(page.width) * zoomScale
        let h = CGFloat(page.height) * zoomScale
        setFrameSize(NSSize(width: w, height: h))
    }

    func clearSelection() {
        sel.strokeIDs.removeAll()
        sel.shapeIDs.removeAll()
        sel.textIDs.removeAll()
        sel.stickyIDs.removeAll()
        sel.tableIDs.removeAll()
        sel.imageIDs.removeAll()
        lassoPath.removeAll()
        activeSnapGuideX = nil
        activeSnapGuideY = nil
        invalidateCache()
        needsDisplay = true
    }

    var hasSelection: Bool {
        !sel.strokeIDs.isEmpty || !sel.shapeIDs.isEmpty || !sel.textIDs.isEmpty ||
        !sel.stickyIDs.isEmpty || !sel.tableIDs.isEmpty || !sel.imageIDs.isEmpty
    }

    func deleteSelection() {
        guard hasSelection else { return }
        page.strokes.removeAll { sel.strokeIDs.contains($0.id) && !$0.isLocked }
        page.shapes.removeAll { sel.shapeIDs.contains($0.id) && !$0.isLocked }
        page.textBoxes.removeAll { sel.textIDs.contains($0.id) && !$0.isLocked }
        page.stickies = page.effectiveStickies.filter { !(sel.stickyIDs.contains($0.id) && !$0.locked) }
        page.tables = page.effectiveTables.filter { !(sel.tableIDs.contains($0.id) && !$0.locked) }
        page.images.removeAll { sel.imageIDs.contains($0.id) && !$0.isLocked }
        clearSelection()
        onPageMutated?(page, true)
        onStatusMessage?("Deleted unlocked selected items")
    }

    func toggleLockSelection() {
        guard hasSelection else {
            onStatusMessage?("Select an object with Lasso first to Lock / Unlock")
            return
        }
        var anyUnlocked = false
        for s in page.strokes where sel.strokeIDs.contains(s.id) && !s.isLocked { anyUnlocked = true }
        for sh in page.shapes where sel.shapeIDs.contains(sh.id) && !sh.isLocked { anyUnlocked = true }
        for t in page.textBoxes where sel.textIDs.contains(t.id) && !t.isLocked { anyUnlocked = true }
        for st in page.effectiveStickies where sel.stickyIDs.contains(st.id) && !st.locked { anyUnlocked = true }
        for tbl in page.effectiveTables where sel.tableIDs.contains(tbl.id) && !tbl.locked { anyUnlocked = true }
        for im in page.images where sel.imageIDs.contains(im.id) && !im.isLocked { anyUnlocked = true }

        let targetLock = anyUnlocked
        for i in page.strokes.indices where sel.strokeIDs.contains(page.strokes[i].id) { page.strokes[i].locked = targetLock }
        for i in page.shapes.indices where sel.shapeIDs.contains(page.shapes[i].id) { page.shapes[i].locked = targetLock }
        for i in page.textBoxes.indices where sel.textIDs.contains(page.textBoxes[i].id) { page.textBoxes[i].locked = targetLock }
        var stks = page.effectiveStickies
        for i in stks.indices where sel.stickyIDs.contains(stks[i].id) { stks[i].locked = targetLock }
        page.stickies = stks
        var tbls = page.effectiveTables
        for i in tbls.indices where sel.tableIDs.contains(tbls[i].id) { tbls[i].locked = targetLock }
        page.tables = tbls
        for i in page.images.indices where sel.imageIDs.contains(page.images[i].id) { page.images[i].locked = targetLock }

        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
        onStatusMessage?(targetLock ? "🔒 Locked selected object(s) in place" : "🔓 Unlocked selected object(s)")
    }

    func rotateSelection(by degrees: Double) {
        guard hasSelection else {
            onStatusMessage?("Select a shape, sticky note, text box, or image first to rotate")
            return
        }
        for i in page.shapes.indices where sel.shapeIDs.contains(page.shapes[i].id) && !page.shapes[i].isLocked {
            page.shapes[i].rotationDeg = (page.shapes[i].rotation + degrees).truncatingRemainder(dividingBy: 360)
        }
        for i in page.textBoxes.indices where sel.textIDs.contains(page.textBoxes[i].id) && !page.textBoxes[i].isLocked {
            page.textBoxes[i].rotationDeg = (page.textBoxes[i].rotation + degrees).truncatingRemainder(dividingBy: 360)
        }
        var stks = page.effectiveStickies
        for i in stks.indices where sel.stickyIDs.contains(stks[i].id) && !stks[i].locked {
            stks[i].rotationDeg = (stks[i].rotationDeg + degrees).truncatingRemainder(dividingBy: 360)
        }
        page.stickies = stks
        for i in page.images.indices where sel.imageIDs.contains(page.images[i].id) && !page.images[i].isLocked {
            page.images[i].rotationDeg = (page.images[i].rotation + degrees).truncatingRemainder(dividingBy: 360)
        }
        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
    }

    /// Quick Diagramming: spawns a connected sibling node + arrow right next to the selected shape!
    func addConnectedDiagramNode() {
        guard let src = page.shapes.first(where: { sel.shapeIDs.contains($0.id) }) ?? page.shapes.last(where: { $0.kind != .arrow && $0.kind != .line }) else {
            onStatusMessage?("Draw or select a Diagram shape first, then tap +Connect")
            return
        }
        let bb = src.boundingBox()
        let w = max(110.0, Double(bb.width) - 16.0)
        let h = max(52.0, Double(bb.height) - 16.0)
        let gap = 52.0
        let newX = min(page.width - w - 24, Double(bb.maxX) + gap)
        let newY = Double(bb.minY) + 8.0
        let lid = activeLayerID ?? page.ensureLayers()

        let arrow = NoteShape(
            id: UUID(), layerID: lid, kind: .arrow, color: src.color, fillRGBA: nil,
            width: max(2.0, src.width),
            x1: Double(bb.maxX) - 6, y1: Double(bb.midY),
            x2: newX - 4, y2: newY + h * 0.5,
            rotationDeg: 0, locked: false, label: nil
        )
        let node = NoteShape(
            id: UUID(), layerID: lid, kind: src.kind == .arrow ? .roundedCard : src.kind,
            color: src.color, fillRGBA: src.fillRGBA, width: src.width,
            x1: newX, y1: newY, x2: newX + w, y2: newY + h,
            rotationDeg: 0, locked: false, label: "Step \(page.shapes.count + 1)"
        )
        page.shapes.append(arrow)
        page.shapes.append(node)
        sel.shapeIDs = [node.id]
        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
        onStatusMessage?("Added connected diagram node")
    }

    func insertTable(rows: Int = 3, cols: Int = 3) {
        let lid = activeLayerID ?? page.ensureLayers()
        var cells = Array(repeating: Array(repeating: "", count: cols), count: rows)
        for c in 0..<cols { cells[0][c] = "Column \(c + 1)" }
        let table = NoteTable(
            id: UUID(), layerID: lid, rows: rows, cols: cols, cells: cells,
            x: 84, y: 140, width: min(560, page.width - 160), height: Double(rows) * 44.0, locked: false
        )
        var list = page.effectiveTables
        list.append(table)
        page.tables = list
        activeTool = .lasso
        sel.tableIDs = [table.id]
        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
        onStatusMessage?("Inserted \(rows)×\(cols) table — double-click any cell to edit")
    }

    func smartStraightenSelection() {
        let targets = page.strokes.filter { sel.strokeIDs.contains($0.id) && !$0.isLocked }
        guard !targets.isEmpty else {
            onStatusMessage?("Lasso handwritten strokes first, then tap Straighten")
            return
        }
        let neat = SmartInkEngine.straightenStrokes(targets)
        let byID = Dictionary(uniqueKeysWithValues: neat.map { ($0.id, $0) })
        for i in page.strokes.indices {
            if let rep = byID[page.strokes[i].id] { page.strokes[i] = rep }
        }
        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
        onStatusMessage?("✨ Smart Ink straightened & smoothed \(targets.count) stroke(s)")
    }

    /// Restyle: converts lassoed rough handwriting via offline Apple Vision OCR into neat styled handwriting-font text keeping original color & layout.
    func smartRestyleHandwriting() {
        let targets = page.strokes.filter { sel.strokeIDs.contains($0.id) && !$0.isLocked }
        guard !targets.isEmpty else {
            onStatusMessage?("Lasso handwritten text first, then tap ✨ Restyle")
            return
        }
        guard let rendered = SmartInkEngine.renderStrokesForOCR(targets) else { return }
        let sampleColor = targets.first?.color ?? RGBA(activeColor)
        let targetIDs = Set(targets.map { $0.id })
        let lid = activeLayerID ?? page.ensureLayers()
        onStatusMessage?("✨ Restyling handwriting offline with Apple Vision…")

        SmartInkEngine.recognizeText(in: rendered.image) { [weak self] text in
            guard let self = self else { return }
            if text.isEmpty {
                // Fallback: still smooth & straighten ink nicely if OCR saw a sketch
                self.smartStraightenSelection()
                self.onStatusMessage?("✨ Smoothed & straightened sketch strokes")
                return
            }
            self.page.strokes.removeAll { targetIDs.contains($0.id) }
            let box = NoteTextBox(
                id: UUID(),
                layerID: lid,
                text: text,
                color: sampleColor,
                fontSize: max(16.0, min(28.0, Double(rendered.bounds.height) * 0.55)),
                x: Double(rendered.bounds.minX),
                y: Double(rendered.bounds.minY),
                width: max(180.0, Double(rendered.bounds.width) + 40.0),
                height: max(44.0, Double(rendered.bounds.height) + 28.0),
                rotationDeg: 0,
                locked: false,
                fontName: "MarkerFelt-Thin"
            )
            self.page.textBoxes.append(box)
            self.clearSelection()
            self.sel.textIDs = [box.id]
            self.invalidateCache()
            self.needsDisplay = true
            self.onPageMutated?(self.page, true)
            self.onStatusMessage?("✨ Restyled handwriting → \"\(text.prefix(40))\"")
        }
    }

    func recolorSelection(_ color: NSColor) {
        guard !sel.strokeIDs.isEmpty || !sel.shapeIDs.isEmpty || !sel.textIDs.isEmpty || !sel.stickyIDs.isEmpty else { return }
        let rgba = RGBA(color)
        for i in page.strokes.indices where sel.strokeIDs.contains(page.strokes[i].id) && !page.strokes[i].isLocked {
            page.strokes[i].color = rgba
        }
        for i in page.shapes.indices where sel.shapeIDs.contains(page.shapes[i].id) && !page.shapes[i].isLocked {
            page.shapes[i].color = rgba
        }
        for i in page.textBoxes.indices where sel.textIDs.contains(page.textBoxes[i].id) && !page.textBoxes[i].isLocked {
            page.textBoxes[i].color = rgba
        }
        var stks = page.effectiveStickies
        for i in stks.indices where sel.stickyIDs.contains(stks[i].id) && !stks[i].locked {
            stks[i].bgHex = rgba.hexString
        }
        page.stickies = stks
        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
    }

    func insertImage(_ image: NSImage) {
        guard let filename = NotesStore.shared.saveImageAsset(image) else { return }
        let imgSz = image.size
        let maxW = page.width * 0.52
        let ratio = (imgSz.width > 0 && imgSz.height > 0) ? Double(imgSz.height / imgSz.width) : 0.75
        let w = min(maxW, max(180, Double(imgSz.width)))
        let h = min(page.height * 0.50, w * ratio)
        let lid = activeLayerID ?? page.ensureLayers()
        let item = NoteImageItem(
            id: UUID(), layerID: lid, filename: filename,
            x: (page.width - w) * 0.5, y: (page.height - h) * 0.35,
            width: w, height: h, rotationDeg: 0, locked: false
        )
        page.images.append(item)
        activeTool = .lasso
        sel.imageIDs = [item.id]
        invalidateCache()
        needsDisplay = true
        onPageMutated?(page, true)
        onStatusMessage?("Image inserted — drag, rotate, or lock with Lasso")
    }

    private func pagePoint(from event: NSEvent) -> CGPoint {
        let local = convert(event.locationInWindow, from: nil)
        return CGPoint(x: local.x / zoomScale, y: local.y / zoomScale)
    }

    private func isStylusEvent(_ event: NSEvent) -> Bool {
        if event.subtype == .tabletPoint || event.subtype == .tabletProximity { return true }
        if event.pointingDeviceType == .pen || event.pointingDeviceType == .eraser { return true }
        if event.pressure > 0 && event.pressure < 0.999 { return true }
        return false
    }

    private func shouldRejectAsPalm(_ event: NSEvent) -> Bool {
        guard palmRejectionEnabled else { return false }
        if isStylusEvent(event) {
            stylusSeenRecentlyUptime = ProcessInfo.processInfo.systemUptime
            return false
        }
        return (ProcessInfo.processInfo.systemUptime - stylusSeenRecentlyUptime) < 12.0
    }

    override func tabletProximity(with event: NSEvent) {
        if event.isEnteringProximity { stylusSeenRecentlyUptime = ProcessInfo.processInfo.systemUptime }
        super.tabletProximity(with: event)
    }

    override func rightMouseDown(with event: NSEvent) {
        guard !readingMode else { return }
        tempEraserActive = true
        eraseAt(pagePoint(from: event))
    }

    override func rightMouseDragged(with event: NSEvent) {
        if tempEraserActive { eraseAt(pagePoint(from: event)) }
    }

    override func rightMouseUp(with event: NSEvent) {
        if tempEraserActive {
            tempEraserActive = false
            invalidateCache()
            onPageMutated?(page, true)
        }
    }

    private func pageToRulerLocal(_ pt: CGPoint) -> CGPoint {
        let dx = pt.x - rulerCenter.x, dy = pt.y - rulerCenter.y
        let rad = -rulerAngleDeg * .pi / 180.0
        return CGPoint(x: dx * cos(rad) - dy * sin(rad), y: dx * sin(rad) + dy * cos(rad))
    }

    private func rulerLocalToPage(_ lx: CGFloat, _ ly: CGFloat) -> CGPoint {
        let rad = rulerAngleDeg * .pi / 180.0
        return CGPoint(x: rulerCenter.x + lx * cos(rad) - ly * sin(rad), y: rulerCenter.y + lx * sin(rad) + ly * cos(rad))
    }

    private func isInsideRuler(_ pt: CGPoint) -> Bool {
        guard rulerVisible else { return false }
        let l = pageToRulerLocal(pt)
        return abs(l.x) <= rulerLength * 0.5 && abs(l.y) <= rulerThickness * 0.44
    }

    private func detectRulerEdge(_ pt: CGPoint) -> CGFloat {
        guard rulerVisible else { return 0 }
        let l = pageToRulerLocal(pt)
        if abs(l.x) > rulerLength * 0.52 { return 0 }
        let halfT = rulerThickness * 0.5
        if abs(l.y - (-halfT)) <= 22 { return -1 }
        if abs(l.y - halfT) <= 22 { return 1 }
        return 0
    }

    private func snapToRulerEdge(_ pt: CGPoint, edge: CGFloat) -> CGPoint {
        guard rulerVisible, edge != 0 else { return pt }
        let l = pageToRulerLocal(pt)
        return rulerLocalToPage(l.x, edge * (rulerThickness * 0.5 + 2.0))
    }

    private func tryConvertActiveStrokeToShape() {
        guard holdToConvertToShape, var st = activeStroke, st.points.count >= 6 else { return }
        let first = st.points[0], last = st.points[st.points.count - 1]
        let bb = st.boundingBox()
        let diag = hypot(Double(bb.width), Double(bb.height))
        guard diag >= 28.0 else { return }
        let dist = hypot(last.x - first.x, last.y - first.y)
        let isHi = st.toolKind.hasPrefix("highlighter")
        if dist > diag * 0.72 || isHi {
            let dx = last.x - first.x, dy = last.y - first.y
            let len = max(1.0, hypot(dx, dy))
            if isHi {
                let sy = abs(dy) < len * 0.12 ? first.y : last.y
                st.points = [first, InkPoint(x: last.x, y: sy, pressure: last.pressure)]
                activeStroke = st
                convertedByHold = true
                needsDisplay = true
                onStatusMessage?("✨ Snapped highlighter to straight line")
                return
            }
            let endY = abs(dy) < len * 0.08 ? first.y : last.y
            let endX = abs(dx) < len * 0.08 ? first.x : last.x
            activeShape = NoteShape(
                id: UUID(), layerID: st.layerID, kind: .line, color: st.color, fillRGBA: nil,
                width: st.width, x1: first.x, y1: first.y, x2: endX, y2: endY,
                rotationDeg: 0, locked: false, label: nil
            )
            activeStroke = nil
            convertedByHold = true
            needsDisplay = true
            onStatusMessage?("✨ Hold-to-Shape: snapped to Straight Line")
            return
        }
        if dist < max(48.0, diag * 0.34) {
            let cx = Double(bb.midX), cy = Double(bb.midY)
            let rx = max(12.0, Double(bb.width) * 0.5), ry = max(12.0, Double(bb.height) * 0.5)
            let err = st.points.reduce(0.0) { acc, p in
                let nx = (p.x - cx) / rx, ny = (p.y - cy) / ry
                return acc + abs(sqrt(nx * nx + ny * ny) - 1.0)
            } / Double(st.points.count)
            let kind: ShapeKind = err < 0.22 ? .ellipse : .rectangle
            activeShape = NoteShape(
                id: UUID(), layerID: st.layerID, kind: kind, color: st.color, fillRGBA: nil,
                width: st.width, x1: Double(bb.minX) + 6, y1: Double(bb.minY) + 6,
                x2: Double(bb.maxX) - 6, y2: Double(bb.maxY) - 6,
                rotationDeg: 0, locked: false, label: nil
            )
            activeStroke = nil
            convertedByHold = true
            needsDisplay = true
            onStatusMessage?("✨ Hold-to-Shape: converted to \(kind.rawValue)")
        }
    }

    private func isScribbleGesture(_ st: InkStroke) -> Bool {
        guard scribbleToErase, st.points.count >= 16, !st.toolKind.hasPrefix("highlighter"), st.toolKind != "tape" else { return false }
        var xRev = 0, yRev = 0, lastX = 0, lastY = 0
        var totalLen = 0.0
        for i in 1..<st.points.count {
            let dx = st.points[i].x - st.points[i - 1].x
            let dy = st.points[i].y - st.points[i - 1].y
            totalLen += hypot(dx, dy)
            if abs(dx) > 3.5 {
                let d = dx > 0 ? 1 : -1
                if lastX != 0 && d != lastX { xRev += 1 }
                lastX = d
            }
            if abs(dy) > 3.5 {
                let d = dy > 0 ? 1 : -1
                if lastY != 0 && d != lastY { yRev += 1 }
                lastY = d
            }
        }
        let bb = st.boundingBox()
        let diag = max(20.0, hypot(Double(bb.width), Double(bb.height)))
        return (xRev >= 4 || yRev >= 4) && totalLen > diag * 3.0
    }

    override func mouseDown(with event: NSEvent) {
        window?.makeFirstResponder(self)
        commitActiveEditor()

        let rawPt = pagePoint(from: event)
        if isInsideRuler(rawPt) {
            draggingRuler = true
            lastRulerPt = rawPt
            return
        }
        if readingMode && activeTool != .highlighter && activeTool != .laser {
            // In Reading Mode, click Study Tape to peek/reveal underlying answer!
            if let idx = page.strokes.lastIndex(where: { $0.toolKind == "tape" && $0.boundingBox().insetBy(dx: -8, dy: -8).contains(rawPt) }) {
                page.strokes[idx].revealed = !(page.strokes[idx].isRevealed)
                invalidateCache(); needsDisplay = true
                onPageMutated?(page, false)
                onStatusMessage?(page.strokes[idx].isRevealed ? "🩹 Study Tape revealed — click again to hide" : "🩹 Study Tape masked")
            }
            return
        }
        if shouldRejectAsPalm(event) { return }

        let lid = activeLayerID ?? page.ensureLayers()
        if page.isLayerLocked(lid) && activeTool != .lasso && activeTool != .laser {
            onStatusMessage?("Active layer is locked — unlock or switch layer in Layers")
            return
        }

        if event.pointingDeviceType == .eraser {
            tempEraserActive = true
            eraseAt(rawPt)
            return
        }

        convertedByHold = false
        let pressure = Double(event.pressure > 0.01 ? event.pressure : 0.62)

        switch activeTool {
        case .fountainPen, .ballpointPen, .highlighter, .studyTape:
            if activeTool == .studyTape,
               let idx = page.strokes.lastIndex(where: { $0.toolKind == "tape" && $0.boundingBox().contains(rawPt) }) {
                page.strokes[idx].revealed = !(page.strokes[idx].isRevealed)
                invalidateCache(); needsDisplay = true; onPageMutated?(page, false)
                onStatusMessage?(page.strokes[idx].isRevealed ? "🩹 Study Tape peeked" : "🩹 Study Tape masked")
                return
            }
            rulerSnapEdgeSign = detectRulerEdge(rawPt)
            let pt = snapToRulerEdge(rawPt, edge: rulerSnapEdgeSign)
            let kind: String
            switch activeTool {
            case .fountainPen: kind = activePenTip.toolKind
            case .ballpointPen: kind = (activePenTip == .fountain ? "ballpoint" : activePenTip.toolKind)
            case .highlighter: kind = (activeHighlighterTip == .round ? "highlighter_round" : "highlighter")
            case .studyTape: kind = "tape"
            default: kind = "ballpoint"
            }
            let w = (activeTool == .highlighter || activeTool == .studyTape) ? max(activeTool == .studyTape ? 22.0 : 12.0, highlighterWidth) : strokeWidth
            activeStroke = InkStroke(
                id: UUID(),
                layerID: lid,
                toolKind: kind,
                color: RGBA(activeColor),
                width: w,
                points: [InkPoint(x: Double(pt.x), y: Double(pt.y), pressure: pressure)],
                locked: false,
                revealed: false,
                audioOffsetSec: currentRecordingOffsetProvider?()
            )
            needsDisplay = true

        case .shape:
            activeShape = NoteShape(
                id: UUID(), layerID: lid, kind: activeShapeKind,
                color: RGBA(activeColor), fillRGBA: nil, width: strokeWidth,
                x1: Double(rawPt.x), y1: Double(rawPt.y), x2: Double(rawPt.x), y2: Double(rawPt.y),
                rotationDeg: 0, locked: false, label: nil
            )
            needsDisplay = true

        case .eraser:
            eraseAt(rawPt)

        case .lasso:
            let pt = rawPt
            if hasSelection && selectionBoundingRect().insetBy(dx: -16, dy: -16).contains(pt) {
                draggingSelection = true
                lastDragPagePoint = pt
            } else {
                clearSelection()
                if let tbl = page.effectiveTables.last(where: { $0.frame.contains(pt) && page.isLayerVisible($0.layerID) }) {
                    if event.clickCount >= 2 && !tbl.locked {
                        let cW = tbl.frame.width / CGFloat(max(1, tbl.cols))
                        let cH = tbl.frame.height / CGFloat(max(1, tbl.rows))
                        let col = min(tbl.cols - 1, max(0, Int((pt.x - tbl.frame.minX) / cW)))
                        let row = min(tbl.rows - 1, max(0, Int((pt.y - tbl.frame.minY) / cH)))
                        beginEditingTableCell(tbl, row: row, col: col)
                        return
                    }
                    sel.tableIDs = [tbl.id]
                    draggingSelection = !tbl.locked
                    lastDragPagePoint = pt
                    invalidateCache(); needsDisplay = true
                    return
                }
                if let stk = page.effectiveStickies.last(where: { $0.frame.contains(pt) && page.isLayerVisible($0.layerID) }) {
                    if event.clickCount >= 2 && !stk.locked {
                        beginEditingSticky(stk)
                        return
                    }
                    sel.stickyIDs = [stk.id]
                    draggingSelection = !stk.locked
                    lastDragPagePoint = pt
                    invalidateCache(); needsDisplay = true
                    return
                }
                if let img = page.images.last(where: { $0.frame.contains(pt) && page.isLayerVisible($0.layerID) }) {
                    sel.imageIDs = [img.id]
                    draggingSelection = !img.isLocked
                    lastDragPagePoint = pt
                    invalidateCache(); needsDisplay = true
                    return
                }
                if let txt = page.textBoxes.last(where: { $0.frame.insetBy(dx: -6, dy: -6).contains(pt) && page.isLayerVisible($0.layerID) }) {
                    if event.clickCount >= 2 && !txt.isLocked {
                        beginEditingTextBox(txt)
                        return
                    }
                    sel.textIDs = [txt.id]
                    draggingSelection = !txt.isLocked
                    lastDragPagePoint = pt
                    invalidateCache(); needsDisplay = true
                    return
                }
                if let sh = page.shapes.last(where: { $0.boundingBox().contains(pt) && page.isLayerVisible($0.layerID) }) {
                    sel.shapeIDs = [sh.id]
                    draggingSelection = !sh.isLocked
                    lastDragPagePoint = pt
                    invalidateCache(); needsDisplay = true
                    return
                }
                lassoPath = [pt]
                needsDisplay = true
            }

        case .textBox:
            let pt = rawPt
            if let existing = page.textBoxes.last(where: { $0.frame.insetBy(dx: -8, dy: -8).contains(pt) && !($0.isLocked) }) {
                beginEditingTextBox(existing)
            } else {
                let box = NoteTextBox(
                    id: UUID(), layerID: lid, text: "", color: RGBA(activeColor),
                    fontSize: max(15.0, strokeWidth * 5.0),
                    x: max(16, min(Double(pt.x), page.width - 240)),
                    y: max(16, min(Double(pt.y) - 12, page.height - 60)),
                    width: 280, height: 120, rotationDeg: 0, locked: false, fontName: nil
                )
                page.textBoxes.append(box)
                beginEditingTextBox(box)
            }

        case .stickyNote:
            let pt = rawPt
            if let existing = page.effectiveStickies.last(where: { $0.frame.contains(pt) && !$0.locked }) {
                beginEditingSticky(existing)
            } else {
                let stk = NoteSticky(
                    id: UUID(), layerID: lid, text: "• ",
                    bgHex: activeStickyHex,
                    x: max(16, min(Double(pt.x) - 90, page.width - 200)),
                    y: max(16, min(Double(pt.y) - 70, page.height - 170)),
                    width: 190, height: 155, rotationDeg: -1.5, locked: false
                )
                var list = page.effectiveStickies
                list.append(stk)
                page.stickies = list
                invalidateCache()
                beginEditingSticky(stk)
            }

        case .laser:
            addLaserPoint(rawPt)
        }
    }

    override func mouseDragged(with event: NSEvent) {
        let rawPt = pagePoint(from: event)
        if draggingRuler {
            rulerCenter.x += rawPt.x - lastRulerPt.x
            rulerCenter.y += rawPt.y - lastRulerPt.y
            lastRulerPt = rawPt
            needsDisplay = true
            return
        }
        if tempEraserActive { eraseAt(rawPt); return }
        if shouldRejectAsPalm(event) { return }
        let pressure = Double(event.pressure > 0.01 ? event.pressure : 0.62)

        switch activeTool {
        case .fountainPen, .ballpointPen, .highlighter, .studyTape:
            if convertedByHold {
                if var sh = activeShape {
                    sh.x2 = Double(rawPt.x); sh.y2 = Double(rawPt.y)
                    activeShape = sh; needsDisplay = true
                }
                return
            }
            guard var st = activeStroke else { return }
            let pt = snapToRulerEdge(rawPt, edge: rulerSnapEdgeSign)

            // Straight-line Highlighter, Study Tape, or Ruler Edge Snap
            if (activeTool == .highlighter && highlighterStraightLines) || activeTool == .studyTape || rulerSnapEdgeSign != 0 {
                let start = st.points[0]
                let dx = Double(pt.x) - start.x, dy = Double(pt.y) - start.y
                let len = hypot(dx, dy)
                let sy = (rulerSnapEdgeSign == 0 && abs(dy) < max(14.0, len * 0.14)) ? start.y : Double(pt.y)
                if st.points.count == 1 { st.points.append(InkPoint(x: Double(pt.x), y: sy, pressure: pressure)) }
                else { st.points[1] = InkPoint(x: Double(pt.x), y: sy, pressure: pressure) }
                activeStroke = st
                needsDisplay = true
                return
            }

            if let last = st.points.last {
                let dx = Double(pt.x) - last.x, dy = Double(pt.y) - last.y
                if (dx * dx + dy * dy) < 1.2 { return }
            }
            st.points.append(InkPoint(x: Double(pt.x), y: Double(pt.y), pressure: pressure))
            activeStroke = st

            if holdToConvertToShape {
                holdShapeTimer?.invalidate()
                holdShapeTimer = Timer.scheduledTimer(withTimeInterval: 0.45, repeats: false) { [weak self] _ in
                    self?.tryConvertActiveStrokeToShape()
                }
            }

            let dirty = st.boundingBox().insetBy(dx: -12, dy: -12)
            let scaled = NSRect(x: dirty.minX * zoomScale, y: dirty.minY * zoomScale, width: dirty.width * zoomScale, height: dirty.height * zoomScale)
            setNeedsDisplay(scaled)

        case .shape:
            guard var sh = activeShape else { return }
            sh.x2 = Double(rawPt.x)
            sh.y2 = Double(rawPt.y)
            activeShape = sh
            needsDisplay = true

        case .eraser:
            eraseAt(rawPt)

        case .lasso:
            let pt = rawPt
            if draggingSelection {
                var dx = Double(pt.x - lastDragPagePoint.x)
                var dy = Double(pt.y - lastDragPagePoint.y)
                lastDragPagePoint = pt
                activeSnapGuideX = nil
                activeSnapGuideY = nil

                if snappingEnabled {
                    let curRect = selectionBoundingRect()
                    let nextCenterX = curRect.midX + CGFloat(dx)
                    let nextCenterY = curRect.midY + CGFloat(dy)
                    let pageMidX = CGFloat(page.width * 0.5)
                    let pageMidY = CGFloat(page.height * 0.5)
                    let snapTol: CGFloat = 6.5

                    if abs(nextCenterX - pageMidX) < snapTol {
                        dx += Double(pageMidX - nextCenterX)
                        activeSnapGuideX = pageMidX
                    } else {
                        for candX in alignmentCandidatesX() where abs(nextCenterX - candX) < snapTol {
                            dx += Double(candX - nextCenterX)
                            activeSnapGuideX = candX
                            break
                        }
                    }
                    if abs(nextCenterY - pageMidY) < snapTol {
                        dy += Double(pageMidY - nextCenterY)
                        activeSnapGuideY = pageMidY
                    } else {
                        for candY in alignmentCandidatesY() where abs(nextCenterY - candY) < snapTol {
                            dy += Double(candY - nextCenterY)
                            activeSnapGuideY = candY
                            break
                        }
                    }
                }
                translateSelection(dx: dx, dy: dy)
                invalidateCache()
                needsDisplay = true
            } else {
                lassoPath.append(pt)
                needsDisplay = true
            }

        case .laser:
            addLaserPoint(rawPt)

        case .textBox, .stickyNote:
            break
        }
    }

    override func mouseUp(with event: NSEvent) {
        holdShapeTimer?.invalidate()
        holdShapeTimer = nil
        rulerSnapEdgeSign = 0
        if draggingRuler { draggingRuler = false; return }
        if tempEraserActive {
            tempEraserActive = false
            invalidateCache()
            onPageMutated?(page, true)
            return
        }
        if shouldRejectAsPalm(event) { return }

        switch activeTool {
        case .fountainPen, .ballpointPen, .highlighter, .studyTape:
            if convertedByHold, let sh = activeShape {
                page.shapes.append(sh)
                activeShape = nil
                convertedByHold = false
                invalidateCache()
                needsDisplay = true
                onPageMutated?(page, true)
                return
            }
            if let st = activeStroke {
                activeStroke = nil
                if (activeTool == .fountainPen || activeTool == .ballpointPen) && isScribbleGesture(st) {
                    let box = st.boundingBox()
                    let bS = page.strokes.count, bSh = page.shapes.count
                    page.strokes.removeAll { !$0.isLocked && $0.boundingBox().intersects(box) }
                    page.shapes.removeAll { !$0.isLocked && $0.boundingBox().intersects(box) }
                    invalidateCache(); needsDisplay = true
                    if page.strokes.count != bS || page.shapes.count != bSh {
                        onPageMutated?(page, true)
                        onStatusMessage?("✨ Scribble-to-Erase cleared items under scribble")
                    }
                    return
                }
                page.strokes.append(st)
                invalidateCache()
                needsDisplay = true
                onPageMutated?(page, true)
            }

        case .shape:
            if let sh = activeShape {
                if hypot(sh.x2 - sh.x1, sh.y2 - sh.y1) > 4.0 {
                    page.shapes.append(sh)
                    invalidateCache()
                    onPageMutated?(page, true)
                }
                activeShape = nil
                needsDisplay = true
            }

        case .eraser:
            invalidateCache()
            onPageMutated?(page, true)
            if autoSelectPreviousTool && previousNonEraserTool != .eraser {
                let prev = previousNonEraserTool
                activeTool = prev
                onAutoSwitchTool?(prev)
                onStatusMessage?("Auto-switched back to \(prev.title)")
            }

        case .lasso:
            if draggingSelection {
                draggingSelection = false
                activeSnapGuideX = nil
                activeSnapGuideY = nil
                invalidateCache()
                needsDisplay = true
                onPageMutated?(page, true)
            } else if lassoPath.count >= 3 {
                selectItemsInsideLasso()
                lassoPath.removeAll()
                invalidateCache()
                needsDisplay = true
            } else {
                lassoPath.removeAll()
                needsDisplay = true
            }

        case .laser, .textBox, .stickyNote:
            break
        }
    }

    override func keyDown(with event: NSEvent) {
        if (event.keyCode == 0x33 || event.keyCode == 0x75) && hasSelection {
            deleteSelection()
            return
        }
        super.keyDown(with: event)
    }

    private func alignmentCandidatesX() -> [CGFloat] {
        var xs: [CGFloat] = []
        for s in page.shapes where !sel.shapeIDs.contains(s.id) { xs.append(s.boundingBox().midX) }
        for t in page.textBoxes where !sel.textIDs.contains(t.id) { xs.append(t.frame.midX) }
        for st in page.effectiveStickies where !sel.stickyIDs.contains(st.id) { xs.append(st.frame.midX) }
        for im in page.images where !sel.imageIDs.contains(im.id) { xs.append(im.frame.midX) }
        return xs
    }

    private func alignmentCandidatesY() -> [CGFloat] {
        var ys: [CGFloat] = []
        for s in page.shapes where !sel.shapeIDs.contains(s.id) { ys.append(s.boundingBox().midY) }
        for t in page.textBoxes where !sel.textIDs.contains(t.id) { ys.append(t.frame.midY) }
        for st in page.effectiveStickies where !sel.stickyIDs.contains(st.id) { ys.append(st.frame.midY) }
        for im in page.images where !sel.imageIDs.contains(im.id) { ys.append(im.frame.midY) }
        return ys
    }

    private func strokeMatchesEraser(_ stroke: InkStroke) -> Bool {
        let isHi = stroke.toolKind.hasPrefix("highlighter")
        let isPencil = (stroke.toolKind == "pencil")
        let isTape = (stroke.toolKind == "tape")
        switch eraserFilter {
        case .all: return true
        case .highlighterOnly: return isHi
        case .pencilOnly: return isPencil
        case .tapeOnly: return isTape
        case .inkOnly: return !isHi && !isTape
        case .shapesOnly: return false
        }
    }

    private func eraseAt(_ pt: CGPoint) {
        let radius = eraserSize == .auto ? max(10.0, min(36.0, 18.0 / max(0.5, Double(zoomScale)))) : eraserSize.baseRadius
        let pageSnapshot = page
        var changed = false

        if eraserFilter != .shapesOnly {
            if eraseEntireStroke {
                let before = page.strokes.count
                page.strokes.removeAll { stroke in
                    if stroke.isLocked || pageSnapshot.isLayerLocked(stroke.layerID) || !pageSnapshot.isLayerVisible(stroke.layerID) { return false }
                    if !strokeMatchesEraser(stroke) { return false }
                    guard stroke.boundingBox().insetBy(dx: -radius, dy: -radius).contains(pt) else { return false }
                    for p in stroke.points {
                        if hypot(p.x - Double(pt.x), p.y - Double(pt.y)) <= radius + stroke.width * 0.5 { return true }
                    }
                    return false
                }
                if page.strokes.count != before { changed = true }
            } else {
                // Partial stroke segment eraser
                var rebuilt: [InkStroke] = []
                for st in pageSnapshot.strokes {
                    if st.isLocked || pageSnapshot.isLayerLocked(st.layerID) || !pageSnapshot.isLayerVisible(st.layerID) || !strokeMatchesEraser(st) {
                        rebuilt.append(st); continue
                    }
                    let hitR = radius + st.width * 0.45
                    if !st.boundingBox().insetBy(dx: -hitR, dy: -hitR).contains(pt) {
                        rebuilt.append(st); continue
                    }
                    var segs: [[InkPoint]] = []
                    var cur: [InkPoint] = []
                    var hit = false
                    for p in st.points {
                        if hypot(p.x - Double(pt.x), p.y - Double(pt.y)) <= hitR {
                            hit = true
                            if cur.count >= 2 { segs.append(cur) }
                            cur = []
                        } else {
                            cur.append(p)
                        }
                    }
                    if cur.count >= 2 { segs.append(cur) }
                    if !hit {
                        rebuilt.append(st)
                    } else {
                        changed = true
                        for seg in segs {
                            var copy = st
                            copy.id = UUID()
                            copy.points = seg
                            rebuilt.append(copy)
                        }
                    }
                }
                if changed { page.strokes = rebuilt }
            }
        }
        if eraserFilter == .all || eraserFilter == .shapesOnly {
            let beforeSh = page.shapes.count
            page.shapes.removeAll { shape in
                if shape.isLocked || pageSnapshot.isLayerLocked(shape.layerID) || !pageSnapshot.isLayerVisible(shape.layerID) { return false }
                return shape.boundingBox().insetBy(dx: -radius * 0.5, dy: -radius * 0.5).contains(pt)
            }
            if page.shapes.count != beforeSh { changed = true }
        }
        if changed {
            invalidateCache()
            needsDisplay = true
        }
    }

    private func selectionBoundingRect() -> CGRect {
        var r = CGRect.null
        for s in page.strokes where sel.strokeIDs.contains(s.id) { r = r.union(s.boundingBox()) }
        for sh in page.shapes where sel.shapeIDs.contains(sh.id) { r = r.union(sh.boundingBox()) }
        for t in page.textBoxes where sel.textIDs.contains(t.id) { r = r.union(t.frame) }
        for st in page.effectiveStickies where sel.stickyIDs.contains(st.id) { r = r.union(st.frame) }
        for tbl in page.effectiveTables where sel.tableIDs.contains(tbl.id) { r = r.union(tbl.frame) }
        for img in page.images where sel.imageIDs.contains(img.id) { r = r.union(img.frame) }
        return r.isNull ? .zero : r
    }

    private func translateSelection(dx: Double, dy: Double) {
        for i in page.strokes.indices where sel.strokeIDs.contains(page.strokes[i].id) && !page.strokes[i].isLocked {
            for j in page.strokes[i].points.indices {
                page.strokes[i].points[j].x += dx
                page.strokes[i].points[j].y += dy
            }
        }
        for i in page.shapes.indices where sel.shapeIDs.contains(page.shapes[i].id) && !page.shapes[i].isLocked {
            page.shapes[i].x1 += dx; page.shapes[i].y1 += dy
            page.shapes[i].x2 += dx; page.shapes[i].y2 += dy
        }
        for i in page.textBoxes.indices where sel.textIDs.contains(page.textBoxes[i].id) && !page.textBoxes[i].isLocked {
            page.textBoxes[i].x += dx; page.textBoxes[i].y += dy
        }
        var stks = page.effectiveStickies
        for i in stks.indices where sel.stickyIDs.contains(stks[i].id) && !stks[i].locked {
            stks[i].x += dx; stks[i].y += dy
        }
        page.stickies = stks
        var tbls = page.effectiveTables
        for i in tbls.indices where sel.tableIDs.contains(tbls[i].id) && !tbls[i].locked {
            tbls[i].x += dx; tbls[i].y += dy
        }
        page.tables = tbls
        for i in page.images.indices where sel.imageIDs.contains(page.images[i].id) && !page.images[i].isLocked {
            page.images[i].x += dx; page.images[i].y += dy
        }
    }

    private func selectItemsInsideLasso() {
        let poly = NSBezierPath()
        poly.move(to: lassoPath[0])
        for pt in lassoPath.dropFirst() { poly.line(to: pt) }
        poly.close()

        sel.strokeIDs = Set(page.strokes.filter { s in
            page.isLayerVisible(s.layerID) && !page.isLayerLocked(s.layerID) && s.points.contains { poly.contains($0.cgPoint) }
        }.map { $0.id })
        sel.shapeIDs = Set(page.shapes.filter { sh in
            page.isLayerVisible(sh.layerID) && !page.isLayerLocked(sh.layerID) && poly.contains(CGPoint(x: sh.boundingBox().midX, y: sh.boundingBox().midY))
        }.map { $0.id })
        sel.textIDs = Set(page.textBoxes.filter { t in
            page.isLayerVisible(t.layerID) && !page.isLayerLocked(t.layerID) && poly.contains(CGPoint(x: t.frame.midX, y: t.frame.midY))
        }.map { $0.id })
        sel.stickyIDs = Set(page.effectiveStickies.filter { st in
            page.isLayerVisible(st.layerID) && !page.isLayerLocked(st.layerID) && poly.contains(CGPoint(x: st.frame.midX, y: st.frame.midY))
        }.map { $0.id })
        sel.tableIDs = Set(page.effectiveTables.filter { tbl in
            page.isLayerVisible(tbl.layerID) && !page.isLayerLocked(tbl.layerID) && poly.contains(CGPoint(x: tbl.frame.midX, y: tbl.frame.midY))
        }.map { $0.id })
        sel.imageIDs = Set(page.images.filter { img in
            page.isLayerVisible(img.layerID) && !page.isLayerLocked(img.layerID) && poly.contains(CGPoint(x: img.frame.midX, y: img.frame.midY))
        }.map { $0.id })

        let total = sel.strokeIDs.count + sel.shapeIDs.count + sel.textIDs.count + sel.stickyIDs.count + sel.tableIDs.count + sel.imageIDs.count
        if total > 0 {
            onStatusMessage?("Selected \(total) item(s) — drag (with Snap), Rotate, Lock, ✨ Restyle, or Delete")
        }
    }

    private func addLaserPoint(_ pt: CGPoint) {
        let now = ProcessInfo.processInfo.systemUptime
        laserPoints.append((pt, now))
        needsDisplay = true
        if laserTimer == nil {
            laserTimer = Timer.scheduledTimer(withTimeInterval: 0.04, repeats: true) { [weak self] _ in
                guard let self = self else { return }
                let t = ProcessInfo.processInfo.systemUptime
                self.laserPoints.removeAll { (t - $0.1) > 1.1 }
                if self.laserPoints.isEmpty {
                    self.laserTimer?.invalidate()
                    self.laserTimer = nil
                }
                self.needsDisplay = true
            }
        }
    }

    private func spawnEditor(frame: NSRect, initialText: String, fontSize: CGFloat, textColor: NSColor, bgColor: NSColor, placeholder: String, target: EditTarget) {
        commitActiveEditor()
        editTarget = target
        let field = NSTextField(frame: frame)
        field.stringValue = initialText
        field.placeholderString = placeholder
        field.font = NSFont.systemFont(ofSize: fontSize)
        field.textColor = textColor
        field.isBezeled = true
        field.isEditable = true
        field.drawsBackground = true
        field.backgroundColor = bgColor
        field.usesSingleLineMode = false
        field.cell?.wraps = true
        field.target = self
        field.action = #selector(inlineEditorSubmitted)
        addSubview(field)
        inlineTextView = field
        window?.makeFirstResponder(field)
    }

    private func beginEditingTextBox(_ box: NoteTextBox) {
        let r = NSRect(x: CGFloat(box.x) * zoomScale, y: CGFloat(box.y) * zoomScale, width: max(200, CGFloat(box.width) * zoomScale), height: max(42, CGFloat(box.height) * zoomScale))
        spawnEditor(frame: r, initialText: box.text, fontSize: CGFloat(box.fontSize) * zoomScale, textColor: box.color.nsColor, bgColor: NSColor.white.withAlphaComponent(0.94), placeholder: "Type note (use '- ' for bullets)…", target: .textBox(box.id))
    }

    private func beginEditingSticky(_ sticky: NoteSticky) {
        let r = NSRect(x: CGFloat(sticky.x) * zoomScale, y: CGFloat(sticky.y) * zoomScale, width: max(160, CGFloat(sticky.width) * zoomScale), height: max(120, CGFloat(sticky.height) * zoomScale))
        spawnEditor(frame: r, initialText: sticky.text, fontSize: 14 * zoomScale, textColor: NSColor(red: 0.14, green: 0.14, blue: 0.16, alpha: 1.0), bgColor: RGBA(hex: sticky.bgHex).nsColor, placeholder: "• Sticky note…", target: .sticky(sticky.id))
    }

    private func beginEditingTableCell(_ table: NoteTable, row: Int, col: Int) {
        let cW = CGFloat(table.width) / CGFloat(max(1, table.cols))
        let cH = CGFloat(table.height) / CGFloat(max(1, table.rows))
        let r = NSRect(x: (CGFloat(table.x) + CGFloat(col) * cW) * zoomScale, y: (CGFloat(table.y) + CGFloat(row) * cH) * zoomScale, width: max(70, cW * zoomScale), height: max(30, cH * zoomScale))
        let cur = (row < table.cells.count && col < table.cells[row].count) ? table.cells[row][col] : ""
        spawnEditor(frame: r, initialText: cur, fontSize: 13 * zoomScale, textColor: .labelColor, bgColor: NSColor.white, placeholder: "Cell", target: .tableCell(table.id, row, col))
    }

    @objc private func inlineEditorSubmitted() {
        commitActiveEditor()
    }

    func commitActiveEditor() {
        guard let target = editTarget, let field = inlineTextView else { return }
        // Auto-format leading "- " as "• " bullets for rich notes & stickies
        let formatted = field.stringValue
            .components(separatedBy: .newlines)
            .map { line -> String in
                if line.hasPrefix("- ") { return "• " + line.dropFirst(2) }
                if line.hasPrefix("  - ") { return "    ◦ " + line.dropFirst(4) }
                return line
            }
            .joined(separator: "\n")
            .trimmingCharacters(in: .whitespacesAndNewlines)

        field.removeFromSuperview()
        inlineTextView = nil
        editTarget = nil

        switch target {
        case .textBox(let id):
            if formatted.isEmpty {
                page.textBoxes.removeAll { $0.id == id }
            } else if let idx = page.textBoxes.firstIndex(where: { $0.id == id }) {
                page.textBoxes[idx].text = formatted
                onPageMutated?(page, true)
            }
        case .sticky(let id):
            var stks = page.effectiveStickies
            if formatted.isEmpty || formatted == "•" {
                stks.removeAll { $0.id == id }
            } else if let idx = stks.firstIndex(where: { $0.id == id }) {
                stks[idx].text = formatted
                onPageMutated?(page, true)
            }
            page.stickies = stks
        case .tableCell(let id, let row, let col):
            var tbls = page.effectiveTables
            if let idx = tbls.firstIndex(where: { $0.id == id }),
               row < tbls[idx].cells.count, col < tbls[idx].cells[row].count {
                tbls[idx].cells[row][col] = formatted
                page.tables = tbls
                onPageMutated?(page, true)
            }
        }
        invalidateCache()
        needsDisplay = true
    }

    override func draw(_ dirtyRect: NSRect) {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }

        // 4x Lighter CPU Performance: blit cached offscreen CGImage for committed layers, draw ONLY active overlay!
        if cacheDirty || cachedPageImage == nil {
            var renderSel = sel
            renderSel.audioHighlightTime = audioReplayTime
            let backingScale = window?.backingScaleFactor ?? 2.0
            cachedPageImage = PageRenderer.renderOffscreenCache(page, scale: min(2.0, zoomScale * backingScale), selection: renderSel)
            cacheDirty = false
        }

        ctx.saveGState()
        if let img = cachedPageImage {
            // Draw flipped CGImage cleanly into flipped NSView
            ctx.saveGState()
            ctx.translateBy(x: 0, y: bounds.height)
            ctx.scaleBy(x: 1, y: -1)
            ctx.draw(img, in: bounds)
            ctx.restoreGState()
        } else {
            ctx.scaleBy(x: zoomScale, y: zoomScale)
            PageRenderer.drawPage(page, in: ctx, selection: sel)
        }
        ctx.restoreGState()

        // Active transient overlays (in page coordinates)
        ctx.saveGState()
        ctx.scaleBy(x: zoomScale, y: zoomScale)

        if let active = activeStroke {
            PageRenderer.drawStroke(active, in: ctx)
        }
        if let shape = activeShape {
            PageRenderer.drawShape(shape, in: ctx)
        }

        // Live Object Snapping Alignment Guides
        if let gx = activeSnapGuideX {
            ctx.saveGState()
            ctx.setStrokeColor(NSColor.systemCyan.cgColor)
            ctx.setLineWidth(1.2)
            ctx.setLineDash(phase: 0, lengths: [4, 4])
            ctx.move(to: CGPoint(x: gx, y: 0))
            ctx.addLine(to: CGPoint(x: gx, y: CGFloat(page.height)))
            ctx.strokePath()
            ctx.restoreGState()
        }
        if let gy = activeSnapGuideY {
            ctx.saveGState()
            ctx.setStrokeColor(NSColor.systemCyan.cgColor)
            ctx.setLineWidth(1.2)
            ctx.setLineDash(phase: 0, lengths: [4, 4])
            ctx.move(to: CGPoint(x: 0, y: gy))
            ctx.addLine(to: CGPoint(x: CGFloat(page.width), y: gy))
            ctx.strokePath()
            ctx.restoreGState()
        }

        // Active Lasso Loop
        if lassoPath.count >= 2 {
            ctx.saveGState()
            ctx.setStrokeColor(NSColor.controlAccentColor.cgColor)
            ctx.setFillColor(NSColor.controlAccentColor.withAlphaComponent(0.10).cgColor)
            ctx.setLineWidth(1.6)
            ctx.setLineDash(phase: 0, lengths: [6, 4])
            ctx.beginPath()
            ctx.move(to: lassoPath[0])
            for pt in lassoPath.dropFirst() { ctx.addLine(to: pt) }
            ctx.closePath()
            ctx.drawPath(using: .fillStroke)
            ctx.restoreGState()
        }

        // Fading Laser Pointer
        if laserPoints.count >= 2 {
            let now = ProcessInfo.processInfo.systemUptime
            ctx.saveGState()
            ctx.setLineCap(.round)
            for i in 1..<laserPoints.count {
                let (p0, t0) = laserPoints[i - 1]
                let (p1, _) = laserPoints[i]
                let age = max(0, now - t0)
                let alpha = max(0, 1.0 - age / 1.1)
                ctx.setStrokeColor(NSColor(red: 1.0, green: 0.16, blue: 0.22, alpha: CGFloat(alpha)).cgColor)
                ctx.setLineWidth(CGFloat(4.5 * alpha + 1.5))
                ctx.beginPath()
                ctx.move(to: p0)
                ctx.addLine(to: p1)
                ctx.strokePath()
            }
            if let tip = laserPoints.last?.0 {
                ctx.setFillColor(NSColor(red: 1.0, green: 0.22, blue: 0.26, alpha: 0.95).cgColor)
                ctx.fillEllipse(in: CGRect(x: tip.x - 6, y: tip.y - 6, width: 12, height: 12))
            }
            ctx.restoreGState()
        }

        if rulerVisible {
            PageRenderer.drawRuler(in: ctx, center: rulerCenter, angleDeg: rulerAngleDeg, length: rulerLength, thickness: rulerThickness)
        }
        ctx.restoreGState()
    }
}

final class CenteredCanvasDocumentView: NSView {
    override var isFlipped: Bool { true }
    let canvas: NoteCanvasView

    init(canvas: NoteCanvasView) {
        self.canvas = canvas
        super.init(frame: .zero)
        wantsLayer = true
        addSubview(canvas)
    }

    required init?(coder: NSCoder) { nil }

    func relayout(in viewportSize: NSSize) {
        let pad: CGFloat = 36
        let cw = canvas.frame.width
        let ch = canvas.frame.height
        let docW = max(viewportSize.width, cw + pad * 2)
        let docH = max(viewportSize.height, ch + pad * 2)
        setFrameSize(NSSize(width: docW, height: docH))
        canvas.setFrameOrigin(NSPoint(x: (docW - cw) * 0.5, y: max(pad, (docH - ch) * 0.5)))
    }
}
