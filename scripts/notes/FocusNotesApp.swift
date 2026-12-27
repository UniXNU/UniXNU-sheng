// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes — Free native macOS Pro note-taking & PDF annotation app for Xiaomi Pad 6S Pro
// & Xiaomi Focus Pen. Features pressure-sensitive ink, paper templates, PDF import/export,
// highlighter, shapes, lasso selection, text boxes, image insert, laser pointer, and palm rejection.

import AppKit
import Foundation
import PDFKit
import QuartzCore
import UniformTypeIdentifiers

// MARK: - Data Models (Codable, Portable JSON Persistence in ~/Documents/FocusNotes)

private enum PaperTemplate: String, Codable, CaseIterable {
    case blank = "Blank"
    case ruled = "Ruled"
    case collegeRuled = "College Ruled"
    case dotGrid = "Dot Grid"
    case squareGrid = "Square Grid"
    case cornell = "Cornell Notes"
    case creamRuled = "Warm Cream"
    case darkBlackboard = "Dark Board"

    var backgroundColor: NSColor {
        switch self {
        case .creamRuled: return NSColor(red: 0.99, green: 0.965, blue: 0.90, alpha: 1.0)
        case .darkBlackboard: return NSColor(red: 0.11, green: 0.13, blue: 0.16, alpha: 1.0)
        default: return NSColor(red: 0.995, green: 0.995, blue: 0.99, alpha: 1.0)
        }
    }

    var lineColor: NSColor {
        switch self {
        case .darkBlackboard: return NSColor(white: 1.0, alpha: 0.14)
        case .creamRuled: return NSColor(red: 0.62, green: 0.56, blue: 0.44, alpha: 0.30)
        default: return NSColor(red: 0.30, green: 0.48, blue: 0.78, alpha: 0.24)
        }
    }

    var marginColor: NSColor {
        switch self {
        case .darkBlackboard: return NSColor(red: 0.95, green: 0.45, blue: 0.45, alpha: 0.34)
        default: return NSColor(red: 0.88, green: 0.32, blue: 0.36, alpha: 0.36)
        }
    }
}

private enum DrawingTool: Int, CaseIterable {
    case fountainPen = 0
    case ballpointPen = 1
    case highlighter = 2
    case shape = 3
    case eraser = 4
    case lasso = 5
    case textBox = 6
    case laser = 7

    var title: String {
        switch self {
        case .fountainPen: return "Fountain"
        case .ballpointPen: return "Pen"
        case .highlighter: return "Highlight"
        case .shape: return "Shape"
        case .eraser: return "Eraser"
        case .lasso: return "Lasso"
        case .textBox: return "Text"
        case .laser: return "Laser"
        }
    }

    var icon: String {
        switch self {
        case .fountainPen: return "✒️"
        case .ballpointPen: return "🖊️"
        case .highlighter: return "🖍️"
        case .shape: return "📐"
        case .eraser: return "🧽"
        case .lasso: return "🪢"
        case .textBox: return "T"
        case .laser: return "🔴"
        }
    }
}

private enum ShapeKind: String, Codable, CaseIterable {
    case line = "Line"
    case arrow = "Arrow"
    case rectangle = "Rect"
    case ellipse = "Circle"
    case triangle = "Triangle"
}

private struct RGBA: Codable, Equatable {
    var r: Double
    var g: Double
    var b: Double
    var a: Double

    var nsColor: NSColor {
        NSColor(red: CGFloat(r), green: CGFloat(g), blue: CGFloat(b), alpha: CGFloat(a))
    }

    init(_ color: NSColor) {
        let c = color.usingColorSpace(.sRGB) ?? NSColor.black
        r = Double(c.redComponent)
        g = Double(c.greenComponent)
        b = Double(c.blueComponent)
        a = Double(c.alphaComponent)
    }

    init(r: Double, g: Double, b: Double, a: Double = 1.0) {
        self.r = r; self.g = g; self.b = b; self.a = a
    }
}

private struct InkPoint: Codable, Equatable {
    var x: Double
    var y: Double
    var pressure: Double

    var cgPoint: CGPoint { CGPoint(x: x, y: y) }
}

private struct InkStroke: Codable, Equatable {
    var id: UUID
    var toolKind: String // "fountain", "ballpoint", "highlighter"
    var color: RGBA
    var width: Double
    var points: [InkPoint]

    func boundingBox() -> CGRect {
        guard let first = points.first else { return .zero }
        var minX = first.x, maxX = first.x, minY = first.y, maxY = first.y
        for p in points {
            if p.x < minX { minX = p.x }
            if p.x > maxX { maxX = p.x }
            if p.y < minY { minY = p.y }
            if p.y > maxY { maxY = p.y }
        }
        let pad = max(4.0, width)
        return CGRect(x: minX - pad, y: minY - pad, width: (maxX - minX) + pad * 2, height: (maxY - minY) + pad * 2)
    }
}

private struct NoteShape: Codable, Equatable {
    var id: UUID
    var kind: ShapeKind
    var color: RGBA
    var width: Double
    var x1: Double
    var y1: Double
    var x2: Double
    var y2: Double

    func boundingBox() -> CGRect {
        let minX = min(x1, x2), maxX = max(x1, x2)
        let minY = min(y1, y2), maxY = max(y1, y2)
        let pad = max(6.0, width)
        return CGRect(x: minX - pad, y: minY - pad, width: (maxX - minX) + pad * 2, height: (maxY - minY) + pad * 2)
    }
}

private struct NoteTextBox: Codable, Equatable {
    var id: UUID
    var text: String
    var color: RGBA
    var fontSize: Double
    var x: Double
    var y: Double
    var width: Double
    var height: Double

    var frame: CGRect { CGRect(x: x, y: y, width: width, height: height) }
}

private struct NoteImageItem: Codable, Equatable {
    var id: UUID
    var filename: String
    var x: Double
    var y: Double
    var width: Double
    var height: Double

    var frame: CGRect { CGRect(x: x, y: y, width: width, height: height) }
}

private struct NotePage: Codable, Equatable {
    var id: UUID
    var width: Double
    var height: Double
    var template: PaperTemplate
    var pdfFilename: String?
    var pdfPageIndex: Int?
    var strokes: [InkStroke]
    var shapes: [NoteShape]
    var textBoxes: [NoteTextBox]
    var images: [NoteImageItem]

    static func blank(template: PaperTemplate = .ruled) -> NotePage {
        // Standard A4 / GoodNotes portrait proportion (794 x 1123 pt)
        NotePage(
            id: UUID(),
            width: 794,
            height: 1123,
            template: template,
            pdfFilename: nil,
            pdfPageIndex: nil,
            strokes: [],
            shapes: [],
            textBoxes: [],
            images: []
        )
    }
}

private struct Notebook: Codable, Equatable {
    var id: UUID
    var title: String
    var folder: String
    var coverHex: String
    var defaultTemplate: PaperTemplate
    var createdAt: Date
    var updatedAt: Date
    var pages: [NotePage]
}

// MARK: - Storage & Asset Manager (~/Documents/FocusNotes)

private final class NotesStore {
    static let shared = NotesStore()

    let rootURL: URL
    let assetsURL: URL
    private(set) var notebooks: [Notebook] = []
    private var pdfCache: [String: PDFDocument] = [:]
    private var imageCache: [String: NSImage] = [:]

    private init() {
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents")
        rootURL = docs.appendingPathComponent("FocusNotes", isDirectory: true)
        assetsURL = rootURL.appendingPathComponent("Assets", isDirectory: true)
        try? FileManager.default.createDirectory(at: rootURL, withIntermediateDirectories: true)
        try? FileManager.default.createDirectory(at: assetsURL, withIntermediateDirectories: true)
        loadAll()
        if notebooks.isEmpty {
            let welcome = createNotebook(title: "Quick Notes", folder: "My Notebooks", template: .ruled, coverHex: "#2563EB")
            save(welcome)
        }
    }

    private func fileURL(for id: UUID) -> URL {
        rootURL.appendingPathComponent("\(id.uuidString).focusnote.json")
    }

    func loadAll() {
        notebooks.removeAll()
        let fm = FileManager.default
        guard let urls = try? fm.contentsOfDirectory(at: rootURL, includingPropertiesForKeys: nil) else { return }
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .iso8601
        for url in urls where url.lastPathComponent.hasSuffix(".focusnote.json") {
            if let data = try? Data(contentsOf: url),
               let nb = try? dec.decode(Notebook.self, from: data) {
                notebooks.append(nb)
            }
        }
        notebooks.sort { $0.updatedAt > $1.updatedAt }
    }

    @discardableResult
    func createNotebook(title: String, folder: String, template: PaperTemplate, coverHex: String) -> Notebook {
        let now = Date()
        let nb = Notebook(
            id: UUID(),
            title: title,
            folder: folder,
            coverHex: coverHex,
            defaultTemplate: template,
            createdAt: now,
            updatedAt: now,
            pages: [NotePage.blank(template: template)]
        )
        notebooks.insert(nb, at: 0)
        save(nb)
        return nb
    }

    func save(_ notebook: Notebook) {
        var updated = notebook
        updated.updatedAt = Date()
        if let idx = notebooks.firstIndex(where: { $0.id == updated.id }) {
            notebooks[idx] = updated
        } else {
            notebooks.insert(updated, at: 0)
        }
        notebooks.sort { $0.updatedAt > $1.updatedAt }
        let enc = JSONEncoder()
        enc.dateEncodingStrategy = .iso8601
        if let data = try? enc.encode(updated) {
            try? data.write(to: fileURL(for: updated.id), options: .atomic)
        }
    }

    func delete(_ id: UUID) {
        notebooks.removeAll { $0.id == id }
        try? FileManager.default.removeItem(at: fileURL(for: id))
    }

    func importAsset(from sourceURL: URL, ext: String) -> String? {
        let name = "\(UUID().uuidString).\(ext)"
        let dst = assetsURL.appendingPathComponent(name)
        do {
            try FileManager.default.copyItem(at: sourceURL, to: dst)
            return name
        } catch {
            return nil
        }
    }

    func saveImageAsset(_ image: NSImage) -> String? {
        guard let tiff = image.tiffRepresentation,
              let rep = NSBitmapImageRep(data: tiff),
              let png = rep.representation(using: .png, properties: [:]) else { return nil }
        let name = "\(UUID().uuidString).png"
        let dst = assetsURL.appendingPathComponent(name)
        do {
            try png.write(to: dst, options: .atomic)
            imageCache[name] = image
            return name
        } catch {
            return nil
        }
    }

    func pdfDocument(named filename: String) -> PDFDocument? {
        if let cached = pdfCache[filename] { return cached }
        let url = assetsURL.appendingPathComponent(filename)
        guard let doc = PDFDocument(url: url) else { return nil }
        pdfCache[filename] = doc
        return doc
    }

    func image(named filename: String) -> NSImage? {
        if let cached = imageCache[filename] { return cached }
        let url = assetsURL.appendingPathComponent(filename)
        guard let img = NSImage(contentsOf: url) else { return nil }
        imageCache[filename] = img
        return img
    }
}

// MARK: - Vector Page Renderer (Shared Between Interactive Canvas & Multi-Page PDF Exporter)

private enum PageRenderer {
    static func drawPage(_ page: NotePage, in ctx: CGContext, selectedStrokeIDs: Set<UUID> = [], selectedShapeIDs: Set<UUID> = [], selectedTextIDs: Set<UUID> = [], selectedImageIDs: Set<UUID> = []) {
        let bounds = CGRect(x: 0, y: 0, width: page.width, height: page.height)

        // 1. Background fill
        ctx.saveGState()
        ctx.setFillColor(page.template.backgroundColor.cgColor)
        ctx.fill(bounds)

        // 2. Imported PDF background (if PDF annotation page) or Paper Template
        if let pdfName = page.pdfFilename,
           let pageIdx = page.pdfPageIndex,
           let doc = NotesStore.shared.pdfDocument(named: pdfName),
           let pdfPage = doc.page(at: pageIdx) {
            let media = pdfPage.bounds(for: .mediaBox)
            if media.width > 0 && media.height > 0 {
                ctx.saveGState()
                let scaleX = bounds.width / media.width
                let scaleY = bounds.height / media.height
                let scale = min(scaleX, scaleY)
                let drawW = media.width * scale
                let drawH = media.height * scale
                let dx = (bounds.width - drawW) * 0.5
                let dy = (bounds.height - drawH) * 0.5
                // Canvas uses flipped top-down coordinates; PDF uses bottom-up
                ctx.translateBy(x: dx, y: bounds.height - dy)
                ctx.scaleBy(x: scale, y: -scale)
                ctx.translateBy(x: -media.minX, y: -media.minY)
                pdfPage.draw(with: .mediaBox, to: ctx)
                ctx.restoreGState()
            }
        } else {
            drawTemplate(page.template, in: bounds, ctx: ctx)
        }

        // 3. Embedded images
        for item in page.images {
            if let img = NotesStore.shared.image(named: item.filename),
               let cgImg = img.cgImage(forProposedRect: nil, context: nil, hints: nil) {
                ctx.saveGState()
                let rect = item.frame
                ctx.translateBy(x: rect.minX, y: rect.maxY)
                ctx.scaleBy(x: 1, y: -1)
                ctx.draw(cgImg, in: CGRect(x: 0, y: 0, width: rect.width, height: rect.height))
                ctx.restoreGState()
                if selectedImageIDs.contains(item.id) {
                    drawSelectionOutline(rect, ctx: ctx)
                }
            }
        }

        // 4. Highlighter strokes first (translucent multiply feel under dark ink)
        for stroke in page.strokes where stroke.toolKind == "highlighter" {
            drawStroke(stroke, in: ctx)
            if selectedStrokeIDs.contains(stroke.id) {
                drawSelectionOutline(stroke.boundingBox(), ctx: ctx)
            }
        }

        // 5. Shapes
        for shape in page.shapes {
            drawShape(shape, in: ctx)
            if selectedShapeIDs.contains(shape.id) {
                drawSelectionOutline(shape.boundingBox(), ctx: ctx)
            }
        }

        // 6. Pen strokes (Fountain variable-width & Ballpoint)
        for stroke in page.strokes where stroke.toolKind != "highlighter" {
            drawStroke(stroke, in: ctx)
            if selectedStrokeIDs.contains(stroke.id) {
                drawSelectionOutline(stroke.boundingBox(), ctx: ctx)
            }
        }

        // 7. Text boxes
        for box in page.textBoxes {
            drawTextBox(box, in: ctx)
            if selectedTextIDs.contains(box.id) {
                drawSelectionOutline(box.frame.insetBy(dx: -4, dy: -4), ctx: ctx)
            }
        }

        ctx.restoreGState()
    }

    private static func drawSelectionOutline(_ rect: CGRect, ctx: CGContext) {
        ctx.saveGState()
        ctx.setStrokeColor(NSColor.controlAccentColor.cgColor)
        ctx.setLineWidth(1.5)
        ctx.setLineDash(phase: 0, lengths: [5, 4])
        ctx.stroke(rect)
        ctx.restoreGState()
    }

    private static func drawTemplate(_ template: PaperTemplate, in rect: CGRect, ctx: CGContext) {
        ctx.saveGState()
        let lineCG = template.lineColor.cgColor
        let marginCG = template.marginColor.cgColor

        switch template {
        case .blank:
            break

        case .ruled, .creamRuled, .darkBlackboard:
            let spacing: CGFloat = 34
            ctx.setStrokeColor(lineCG)
            ctx.setLineWidth(1.0)
            var y: CGFloat = 96
            while y < rect.height - 32 {
                ctx.move(to: CGPoint(x: 0, y: y))
                ctx.addLine(to: CGPoint(x: rect.width, y: y))
                y += spacing
            }
            ctx.strokePath()
            ctx.setStrokeColor(marginCG)
            ctx.setLineWidth(1.2)
            ctx.move(to: CGPoint(x: 84, y: 0))
            ctx.addLine(to: CGPoint(x: 84, y: rect.height))
            ctx.strokePath()

        case .collegeRuled:
            let spacing: CGFloat = 25
            ctx.setStrokeColor(lineCG)
            ctx.setLineWidth(0.9)
            var y: CGFloat = 80
            while y < rect.height - 28 {
                ctx.move(to: CGPoint(x: 0, y: y))
                ctx.addLine(to: CGPoint(x: rect.width, y: y))
                y += spacing
            }
            ctx.strokePath()
            ctx.setStrokeColor(marginCG)
            ctx.setLineWidth(1.2)
            ctx.move(to: CGPoint(x: 74, y: 0))
            ctx.addLine(to: CGPoint(x: 74, y: rect.height))
            ctx.strokePath()

        case .dotGrid:
            let step: CGFloat = 28
            ctx.setFillColor(lineCG)
            var y: CGFloat = step
            while y < rect.height - 16 {
                var x: CGFloat = step
                while x < rect.width - 16 {
                    ctx.fillEllipse(in: CGRect(x: x - 1.3, y: y - 1.3, width: 2.6, height: 2.6))
                    x += step
                }
                y += step
            }

        case .squareGrid:
            let step: CGFloat = 28
            ctx.setStrokeColor(lineCG)
            ctx.setLineWidth(0.8)
            var x: CGFloat = step
            while x < rect.width {
                ctx.move(to: CGPoint(x: x, y: 0))
                ctx.addLine(to: CGPoint(x: x, y: rect.height))
                x += step
            }
            var y: CGFloat = step
            while y < rect.height {
                ctx.move(to: CGPoint(x: 0, y: y))
                ctx.addLine(to: CGPoint(x: rect.width, y: y))
                y += step
            }
            ctx.strokePath()

        case .cornell:
            let cueX: CGFloat = 210
            let headerY: CGFloat = 96
            let summaryY: CGFloat = rect.height - 180
            ctx.setStrokeColor(lineCG)
            ctx.setLineWidth(0.9)
            var y: CGFloat = headerY + 32
            while y < summaryY - 12 {
                ctx.move(to: CGPoint(x: cueX, y: y))
                ctx.addLine(to: CGPoint(x: rect.width - 24, y: y))
                y += 30
            }
            var sy: CGFloat = summaryY + 34
            while sy < rect.height - 24 {
                ctx.move(to: CGPoint(x: 24, y: sy))
                ctx.addLine(to: CGPoint(x: rect.width - 24, y: sy))
                sy += 30
            }
            ctx.strokePath()

            ctx.setStrokeColor(marginCG)
            ctx.setLineWidth(1.6)
            ctx.move(to: CGPoint(x: 0, y: headerY))
            ctx.addLine(to: CGPoint(x: rect.width, y: headerY))
            ctx.move(to: CGPoint(x: cueX, y: headerY))
            ctx.addLine(to: CGPoint(x: cueX, y: summaryY))
            ctx.move(to: CGPoint(x: 0, y: summaryY))
            ctx.addLine(to: CGPoint(x: rect.width, y: summaryY))
            ctx.strokePath()
        }
        ctx.restoreGState()
    }

    static func drawStroke(_ stroke: InkStroke, in ctx: CGContext) {
        guard !stroke.points.isEmpty else { return }
        ctx.saveGState()
        let baseColor = stroke.color.nsColor
        let isHighlighter = (stroke.toolKind == "highlighter")
        let isFountain = (stroke.toolKind == "fountain")

        if isHighlighter {
            ctx.setBlendMode(.multiply)
            ctx.setStrokeColor(baseColor.withAlphaComponent(0.34).cgColor)
            ctx.setLineCap(.square)
        } else {
            ctx.setStrokeColor(baseColor.cgColor)
            ctx.setFillColor(baseColor.cgColor)
            ctx.setLineCap(.round)
        }
        ctx.setLineJoin(.round)

        if stroke.points.count == 1 {
            let p = stroke.points[0]
            let r = max(0.8, CGFloat(stroke.width * (isFountain ? max(0.35, p.pressure) : 1.0)) * 0.5)
            ctx.fillEllipse(in: CGRect(x: CGFloat(p.x) - r, y: CGFloat(p.y) - r, width: r * 2, height: r * 2))
            ctx.restoreGState()
            return
        }

        if isFountain {
            // Smooth variable-width pressure-sensitive fountain pen segments (Xiaomi Focus Pen pressure)
            var prevMid = stroke.points[0].cgPoint
            for i in 1..<stroke.points.count {
                let p0 = stroke.points[i - 1]
                let p1 = stroke.points[i]
                let mid = CGPoint(x: (p0.x + p1.x) * 0.5, y: (p0.y + p1.y) * 0.5)
                let avgP = max(0.18, min(1.0, (p0.pressure + p1.pressure) * 0.5))
                let segW = max(0.7, CGFloat(stroke.width) * (0.32 + 1.15 * CGFloat(avgP)))
                ctx.setLineWidth(segW)
                ctx.beginPath()
                ctx.move(to: prevMid)
                ctx.addQuadCurve(to: mid, control: p0.cgPoint)
                ctx.strokePath()
                prevMid = mid
            }
            if let last = stroke.points.last {
                let segW = max(0.7, CGFloat(stroke.width) * (0.32 + 1.15 * CGFloat(max(0.18, last.pressure))))
                ctx.setLineWidth(segW)
                ctx.beginPath()
                ctx.move(to: prevMid)
                ctx.addLine(to: last.cgPoint)
                ctx.strokePath()
            }
        } else {
            // Smooth quadratic spline for crisp Ballpoint & Highlighter strokes
            ctx.setLineWidth(CGFloat(stroke.width))
            ctx.beginPath()
            ctx.move(to: stroke.points[0].cgPoint)
            if stroke.points.count == 2 {
                ctx.addLine(to: stroke.points[1].cgPoint)
            } else {
                for i in 1..<(stroke.points.count - 1) {
                    let cur = stroke.points[i].cgPoint
                    let nxt = stroke.points[i + 1].cgPoint
                    let mid = CGPoint(x: (cur.x + nxt.x) * 0.5, y: (cur.y + nxt.y) * 0.5)
                    ctx.addQuadCurve(to: mid, control: cur)
                }
                ctx.addLine(to: stroke.points.last!.cgPoint)
            }
            ctx.strokePath()
        }
        ctx.restoreGState()
    }

    static func drawShape(_ shape: NoteShape, in ctx: CGContext) {
        ctx.saveGState()
        ctx.setStrokeColor(shape.color.nsColor.cgColor)
        ctx.setLineWidth(CGFloat(shape.width))
        ctx.setLineCap(.round)
        ctx.setLineJoin(.round)

        let p1 = CGPoint(x: shape.x1, y: shape.y1)
        let p2 = CGPoint(x: shape.x2, y: shape.y2)
        let rect = CGRect(x: min(p1.x, p2.x), y: min(p1.y, p2.y), width: abs(p2.x - p1.x), height: abs(p2.y - p1.y))

        switch shape.kind {
        case .line:
            ctx.move(to: p1)
            ctx.addLine(to: p2)
            ctx.strokePath()

        case .arrow:
            ctx.move(to: p1)
            ctx.addLine(to: p2)
            let angle = atan2(p2.y - p1.y, p2.x - p1.x)
            let headLen = max(14.0, CGFloat(shape.width) * 4.2)
            let spread: CGFloat = .pi / 6.5
            let left = CGPoint(x: p2.x - headLen * cos(angle - spread), y: p2.y - headLen * sin(angle - spread))
            let right = CGPoint(x: p2.x - headLen * cos(angle + spread), y: p2.y - headLen * sin(angle + spread))
            ctx.move(to: left)
            ctx.addLine(to: p2)
            ctx.addLine(to: right)
            ctx.strokePath()

        case .rectangle:
            ctx.stroke(rect)

        case .ellipse:
            ctx.strokeEllipse(in: rect)

        case .triangle:
            ctx.move(to: CGPoint(x: rect.midX, y: rect.minY))
            ctx.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
            ctx.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
            ctx.closePath()
            ctx.strokePath()
        }
        ctx.restoreGState()
    }

    static func drawTextBox(_ box: NoteTextBox, in ctx: CGContext) {
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        let para = NSMutableParagraphStyle()
        para.lineBreakMode = .byWordWrapping
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: CGFloat(box.fontSize), weight: .regular),
            .foregroundColor: box.color.nsColor,
            .paragraphStyle: para,
        ]
        (box.text as NSString).draw(in: box.frame, withAttributes: attrs)
        NSGraphicsContext.restoreGraphicsState()
    }

    static func exportPDF(notebook: Notebook, to url: URL) -> Bool {
        var mediaBox = CGRect(x: 0, y: 0, width: 794, height: 1123)
        guard let consumer = CGDataConsumer(url: url as CFURL),
              let pdfCtx = CGContext(consumer: consumer, mediaBox: &mediaBox, nil) else {
            return false
        }
        for page in notebook.pages {
            var box = CGRect(x: 0, y: 0, width: page.width, height: page.height)
            pdfCtx.beginPage(mediaBox: &box)
            pdfCtx.saveGState()
            // Flip PDF context to top-down coordinates matching canvas
            pdfCtx.translateBy(x: 0, y: CGFloat(page.height))
            pdfCtx.scaleBy(x: 1, y: -1)
            drawPage(page, in: pdfCtx)
            pdfCtx.restoreGState()
            pdfCtx.endPage()
        }
        pdfCtx.closePDF()
        return true
    }
}

// MARK: - Interactive Note Canvas (Pressure Ink, Palm Rejection, Lasso, Shapes, Text, Laser)

private final class NoteCanvasView: NSView {
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    var page: NotePage = NotePage.blank() {
        didSet {
            clearSelection()
            needsDisplay = true
        }
    }
    var zoomScale: CGFloat = 1.0 {
        didSet {
            updateFrameSize()
            needsDisplay = true
        }
    }
    var activeTool: DrawingTool = .fountainPen {
        didSet {
            if activeTool != .lasso { clearSelection() }
            commitActiveTextEditor()
            needsDisplay = true
        }
    }
    var activeShapeKind: ShapeKind = .rectangle
    var activeColor: NSColor = NSColor(red: 0.10, green: 0.12, blue: 0.18, alpha: 1.0)
    var strokeWidth: Double = 3.0
    var highlighterWidth: Double = 18.0
    var palmRejectionEnabled: Bool = false

    var onPageMutated: ((NotePage, Bool) -> Void)? // (updatedPage, pushUndo)
    var onStatusMessage: ((String) -> Void)?

    private var activeStroke: InkStroke?
    private var activeShape: NoteShape?
    private var lassoPath: [CGPoint] = []
    private var selectedStrokeIDs: Set<UUID> = []
    private var selectedShapeIDs: Set<UUID> = []
    private var selectedTextIDs: Set<UUID> = []
    private var selectedImageIDs: Set<UUID> = []
    private var draggingSelection: Bool = false
    private var lastDragPagePoint: CGPoint = .zero
    private var tempEraserActive: Bool = false

    // Fading laser trail
    private var laserPoints: [(CGPoint, TimeInterval)] = []
    private var laserTimer: Timer?

    // Inline Text Box Editor
    private var editingTextBoxID: UUID?
    private var inlineTextView: NSTextField?

    // Track stylus proximity for palm rejection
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

    func updateFrameSize() {
        let w = CGFloat(page.width) * zoomScale
        let h = CGFloat(page.height) * zoomScale
        setFrameSize(NSSize(width: w, height: h))
    }

    func clearSelection() {
        selectedStrokeIDs.removeAll()
        selectedShapeIDs.removeAll()
        selectedTextIDs.removeAll()
        selectedImageIDs.removeAll()
        lassoPath.removeAll()
        needsDisplay = true
    }

    var hasSelection: Bool {
        !selectedStrokeIDs.isEmpty || !selectedShapeIDs.isEmpty || !selectedTextIDs.isEmpty || !selectedImageIDs.isEmpty
    }

    func deleteSelection() {
        guard hasSelection else { return }
        page.strokes.removeAll { selectedStrokeIDs.contains($0.id) }
        page.shapes.removeAll { selectedShapeIDs.contains($0.id) }
        page.textBoxes.removeAll { selectedTextIDs.contains($0.id) }
        page.images.removeAll { selectedImageIDs.contains($0.id) }
        clearSelection()
        onPageMutated?(page, true)
        onStatusMessage?("Deleted selected items")
    }

    func recolorSelection(_ color: NSColor) {
        guard !selectedStrokeIDs.isEmpty || !selectedShapeIDs.isEmpty || !selectedTextIDs.isEmpty else { return }
        let rgba = RGBA(color)
        for i in page.strokes.indices where selectedStrokeIDs.contains(page.strokes[i].id) {
            page.strokes[i].color = rgba
        }
        for i in page.shapes.indices where selectedShapeIDs.contains(page.shapes[i].id) {
            page.shapes[i].color = rgba
        }
        for i in page.textBoxes.indices where selectedTextIDs.contains(page.textBoxes[i].id) {
            page.textBoxes[i].color = rgba
        }
        needsDisplay = true
        onPageMutated?(page, true)
    }

    func insertImage(_ image: NSImage) {
        guard let filename = NotesStore.shared.saveImageAsset(image) else { return }
        let imgSz = image.size
        let maxW: Double = page.width * 0.52
        let ratio = (imgSz.width > 0 && imgSz.height > 0) ? Double(imgSz.height / imgSz.width) : 0.75
        let w = min(maxW, max(180, Double(imgSz.width)))
        let h = min(page.height * 0.50, w * ratio)
        let item = NoteImageItem(
            id: UUID(),
            filename: filename,
            x: (page.width - w) * 0.5,
            y: (page.height - h) * 0.35,
            width: w,
            height: h
        )
        page.images.append(item)
        activeTool = .lasso
        selectedImageIDs = [item.id]
        needsDisplay = true
        onPageMutated?(page, true)
        onStatusMessage?("Image inserted — drag with Lasso to reposition")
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
        // Only reject finger strokes when a stylus was active recently (so mouse/trackpad still works when pen isn't in use).
        return (ProcessInfo.processInfo.systemUptime - stylusSeenRecentlyUptime) < 12.0
    }

    override func tabletProximity(with event: NSEvent) {
        if event.isEnteringProximity {
            stylusSeenRecentlyUptime = ProcessInfo.processInfo.systemUptime
        }
        super.tabletProximity(with: event)
    }

    override func rightMouseDown(with event: NSEvent) {
        // Focus Pen barrel button -> instant stroke eraser!
        tempEraserActive = true
        eraseAt(pagePoint(from: event))
    }

    override func rightMouseDragged(with event: NSEvent) {
        if tempEraserActive {
            eraseAt(pagePoint(from: event))
        }
    }

    override func rightMouseUp(with event: NSEvent) {
        if tempEraserActive {
            tempEraserActive = false
            onPageMutated?(page, true)
        }
    }

    override func mouseDown(with event: NSEvent) {
        window?.makeFirstResponder(self)
        commitActiveTextEditor()

        let pt = pagePoint(from: event)
        if shouldRejectAsPalm(event) { return }

        // If Focus Pen inverted eraser end is used, erase automatically
        if event.pointingDeviceType == .eraser {
            tempEraserActive = true
            eraseAt(pt)
            return
        }

        let pressure = Double(event.pressure > 0.01 ? event.pressure : 0.62)

        switch activeTool {
        case .fountainPen, .ballpointPen, .highlighter:
            let kind = activeTool == .fountainPen ? "fountain" : (activeTool == .highlighter ? "highlighter" : "ballpoint")
            let w = activeTool == .highlighter ? highlighterWidth : strokeWidth
            activeStroke = InkStroke(
                id: UUID(),
                toolKind: kind,
                color: RGBA(activeColor),
                width: w,
                points: [InkPoint(x: Double(pt.x), y: Double(pt.y), pressure: pressure)]
            )
            needsDisplay = true

        case .shape:
            activeShape = NoteShape(
                id: UUID(),
                kind: activeShapeKind,
                color: RGBA(activeColor),
                width: strokeWidth,
                x1: Double(pt.x), y1: Double(pt.y),
                x2: Double(pt.x), y2: Double(pt.y)
            )
            needsDisplay = true

        case .eraser:
            eraseAt(pt)

        case .lasso:
            if hasSelection && selectionBoundingRect().insetBy(dx: -14, dy: -14).contains(pt) {
                draggingSelection = true
                lastDragPagePoint = pt
            } else {
                clearSelection()
                // Quick single-tap hit test for text boxes or images
                if let imgHit = page.images.last(where: { $0.frame.contains(pt) }) {
                    selectedImageIDs = [imgHit.id]
                    draggingSelection = true
                    lastDragPagePoint = pt
                    needsDisplay = true
                    return
                }
                if let txtHit = page.textBoxes.last(where: { $0.frame.insetBy(dx: -6, dy: -6).contains(pt) }) {
                    if event.clickCount >= 2 {
                        beginEditingTextBox(txtHit)
                        return
                    }
                    selectedTextIDs = [txtHit.id]
                    draggingSelection = true
                    lastDragPagePoint = pt
                    needsDisplay = true
                    return
                }
                lassoPath = [pt]
                needsDisplay = true
            }

        case .textBox:
            if let existing = page.textBoxes.last(where: { $0.frame.insetBy(dx: -8, dy: -8).contains(pt) }) {
                beginEditingTextBox(existing)
            } else {
                let box = NoteTextBox(
                    id: UUID(),
                    text: "",
                    color: RGBA(activeColor),
                    fontSize: max(15.0, strokeWidth * 5.0),
                    x: max(16, min(Double(pt.x), page.width - 240)),
                    y: max(16, min(Double(pt.y) - 12, page.height - 60)),
                    width: 260,
                    height: 110
                )
                page.textBoxes.append(box)
                beginEditingTextBox(box)
            }

        case .laser:
            addLaserPoint(pt)
        }
    }

    override func mouseDragged(with event: NSEvent) {
        let pt = pagePoint(from: event)
        if tempEraserActive {
            eraseAt(pt)
            return
        }
        if shouldRejectAsPalm(event) { return }

        let pressure = Double(event.pressure > 0.01 ? event.pressure : 0.62)

        switch activeTool {
        case .fountainPen, .ballpointPen, .highlighter:
            guard var st = activeStroke else { return }
            if let last = st.points.last {
                let dx = Double(pt.x) - last.x
                let dy = Double(pt.y) - last.y
                if (dx * dx + dy * dy) < 1.2 { return }
            }
            st.points.append(InkPoint(x: Double(pt.x), y: Double(pt.y), pressure: pressure))
            activeStroke = st
            needsDisplay = true

        case .shape:
            guard var sh = activeShape else { return }
            sh.x2 = Double(pt.x)
            sh.y2 = Double(pt.y)
            activeShape = sh
            needsDisplay = true

        case .eraser:
            eraseAt(pt)

        case .lasso:
            if draggingSelection {
                let dx = Double(pt.x - lastDragPagePoint.x)
                let dy = Double(pt.y - lastDragPagePoint.y)
                lastDragPagePoint = pt
                translateSelection(dx: dx, dy: dy)
                needsDisplay = true
            } else {
                lassoPath.append(pt)
                needsDisplay = true
            }

        case .laser:
            addLaserPoint(pt)

        case .textBox:
            break
        }
    }

    override func mouseUp(with event: NSEvent) {
        if tempEraserActive {
            tempEraserActive = false
            onPageMutated?(page, true)
            return
        }
        if shouldRejectAsPalm(event) { return }

        switch activeTool {
        case .fountainPen, .ballpointPen, .highlighter:
            if let st = activeStroke {
                page.strokes.append(st)
                activeStroke = nil
                needsDisplay = true
                onPageMutated?(page, true)
            }

        case .shape:
            if let sh = activeShape {
                if hypot(sh.x2 - sh.x1, sh.y2 - sh.y1) > 4.0 {
                    page.shapes.append(sh)
                    onPageMutated?(page, true)
                }
                activeShape = nil
                needsDisplay = true
            }

        case .eraser:
            onPageMutated?(page, true)

        case .lasso:
            if draggingSelection {
                draggingSelection = false
                onPageMutated?(page, true)
            } else if lassoPath.count >= 3 {
                selectItemsInsideLasso()
                lassoPath.removeAll()
                needsDisplay = true
            } else {
                lassoPath.removeAll()
                needsDisplay = true
            }

        case .laser, .textBox:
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

    private func eraseAt(_ pt: CGPoint) {
        let radius = max(14.0, strokeWidth * 3.5)
        let beforeStrokes = page.strokes.count
        let beforeShapes = page.shapes.count

        page.strokes.removeAll { stroke in
            guard stroke.boundingBox().insetBy(dx: -radius, dy: -radius).contains(pt) else { return false }
            for p in stroke.points {
                if hypot(p.x - Double(pt.x), p.y - Double(pt.y)) <= radius + stroke.width * 0.5 {
                    return true
                }
            }
            return false
        }
        page.shapes.removeAll { shape in
            shape.boundingBox().insetBy(dx: -6, dy: -6).contains(pt)
        }
        if page.strokes.count != beforeStrokes || page.shapes.count != beforeShapes {
            needsDisplay = true
        }
    }

    private func selectionBoundingRect() -> CGRect {
        var r = CGRect.null
        for s in page.strokes where selectedStrokeIDs.contains(s.id) { r = r.union(s.boundingBox()) }
        for sh in page.shapes where selectedShapeIDs.contains(sh.id) { r = r.union(sh.boundingBox()) }
        for t in page.textBoxes where selectedTextIDs.contains(t.id) { r = r.union(t.frame) }
        for img in page.images where selectedImageIDs.contains(img.id) { r = r.union(img.frame) }
        return r.isNull ? .zero : r
    }

    private func translateSelection(dx: Double, dy: Double) {
        for i in page.strokes.indices where selectedStrokeIDs.contains(page.strokes[i].id) {
            for j in page.strokes[i].points.indices {
                page.strokes[i].points[j].x += dx
                page.strokes[i].points[j].y += dy
            }
        }
        for i in page.shapes.indices where selectedShapeIDs.contains(page.shapes[i].id) {
            page.shapes[i].x1 += dx; page.shapes[i].y1 += dy
            page.shapes[i].x2 += dx; page.shapes[i].y2 += dy
        }
        for i in page.textBoxes.indices where selectedTextIDs.contains(page.textBoxes[i].id) {
            page.textBoxes[i].x += dx; page.textBoxes[i].y += dy
        }
        for i in page.images.indices where selectedImageIDs.contains(page.images[i].id) {
            page.images[i].x += dx; page.images[i].y += dy
        }
    }

    private func selectItemsInsideLasso() {
        let poly = NSBezierPath()
        poly.move(to: lassoPath[0])
        for pt in lassoPath.dropFirst() { poly.line(to: pt) }
        poly.close()

        selectedStrokeIDs = Set(page.strokes.filter { s in
            s.points.contains { poly.contains($0.cgPoint) }
        }.map { $0.id })
        selectedShapeIDs = Set(page.shapes.filter { sh in
            let bb = sh.boundingBox()
            return poly.contains(CGPoint(x: bb.midX, y: bb.midY))
        }.map { $0.id })
        selectedTextIDs = Set(page.textBoxes.filter { t in
            poly.contains(CGPoint(x: t.frame.midX, y: t.frame.midY))
        }.map { $0.id })
        selectedImageIDs = Set(page.images.filter { img in
            poly.contains(CGPoint(x: img.frame.midX, y: img.frame.midY))
        }.map { $0.id })

        let total = selectedStrokeIDs.count + selectedShapeIDs.count + selectedTextIDs.count + selectedImageIDs.count
        if total > 0 {
            onStatusMessage?("Selected \(total) item(s) — drag to move, pick color, or press Delete")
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

    private func beginEditingTextBox(_ box: NoteTextBox) {
        commitActiveTextEditor()
        editingTextBoxID = box.id
        let field = NSTextField(frame: NSRect(
            x: CGFloat(box.x) * zoomScale,
            y: CGFloat(box.y) * zoomScale,
            width: max(180, CGFloat(box.width) * zoomScale),
            height: max(38, CGFloat(box.height) * zoomScale)
        ))
        field.stringValue = box.text
        field.placeholderString = "Type note here (English / বাংলা)…"
        field.font = NSFont.systemFont(ofSize: CGFloat(box.fontSize) * zoomScale)
        field.textColor = box.color.nsColor
        field.isBezeled = true
        field.isEditable = true
        field.drawsBackground = true
        field.backgroundColor = NSColor.white.withAlphaComponent(0.92)
        field.usesSingleLineMode = false
        field.cell?.wraps = true
        field.target = self
        field.action = #selector(inlineTextSubmitted)
        addSubview(field)
        inlineTextView = field
        window?.makeFirstResponder(field)
    }

    @objc private func inlineTextSubmitted() {
        commitActiveTextEditor()
    }

    func commitActiveTextEditor() {
        guard let id = editingTextBoxID, let field = inlineTextView else { return }
        let value = field.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        field.removeFromSuperview()
        inlineTextView = nil
        editingTextBoxID = nil

        if value.isEmpty {
            page.textBoxes.removeAll { $0.id == id }
        } else if let idx = page.textBoxes.firstIndex(where: { $0.id == id }) {
            page.textBoxes[idx].text = value
            onPageMutated?(page, true)
        }
        needsDisplay = true
    }

    override func draw(_ dirtyRect: NSRect) {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }
        ctx.saveGState()
        ctx.scaleBy(x: zoomScale, y: zoomScale)

        PageRenderer.drawPage(
            page,
            in: ctx,
            selectedStrokeIDs: selectedStrokeIDs,
            selectedShapeIDs: selectedShapeIDs,
            selectedTextIDs: selectedTextIDs,
            selectedImageIDs: selectedImageIDs
        )

        if let active = activeStroke {
            PageRenderer.drawStroke(active, in: ctx)
        }
        if let shape = activeShape {
            PageRenderer.drawShape(shape, in: ctx)
        }

        // Active lasso loop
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

        // Fading Laser Pointer trail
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

        ctx.restoreGState()
    }
}

// MARK: - Centered Document Container for NSScrollView

private final class CenteredCanvasDocumentView: NSView {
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

// MARK: - Main Application Window Controller

final class FocusNotesController: NSObject, NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate {
    private var window: NSWindow!
    private var splitView: NSSplitView!
    private var sidebarContainer: NSView!
    private var tableView: NSTableView!
    private var searchField: NSSearchField!
    private var scrollView: NSScrollView!
    private var docContainer: CenteredCanvasDocumentView!
    private var canvas: NoteCanvasView!

    // Toolbar controls
    private var toolButtons: [DrawingTool: NSButton] = [:]
    private var shapePopup: NSPopUpButton!
    private var templatePopup: NSPopUpButton!
    private var colorButtons: [(NSColor, NSButton)] = []
    private var widthSlider: NSSlider!
    private var palmBtn: NSButton!
    private var pageLabel: NSTextField!
    private var statusBarLabel: NSTextField!
    private var zoomLabel: NSTextField!

    private var filteredNotebooks: [Notebook] = []
    private var currentNotebook: Notebook!
    private var currentPageIndex: Int = 0
    private var undoStack: [NotePage] = []
    private var redoStack: [NotePage] = []

    private static let palette: [NSColor] = [
        NSColor(red: 0.10, green: 0.12, blue: 0.18, alpha: 1.0), // Ink Black
        NSColor(red: 0.12, green: 0.36, blue: 0.88, alpha: 1.0), // Royal Blue
        NSColor(red: 0.86, green: 0.16, blue: 0.24, alpha: 1.0), // Crimson Red
        NSColor(red: 0.08, green: 0.58, blue: 0.34, alpha: 1.0), // Emerald Green
        NSColor(red: 0.56, green: 0.24, blue: 0.84, alpha: 1.0), // Violet
        NSColor(red: 0.94, green: 0.56, blue: 0.08, alpha: 1.0), // Amber
        NSColor(red: 0.98, green: 0.84, blue: 0.12, alpha: 1.0), // Highlighter Yellow
        NSColor.white,                                           // Chalk White
    ]

    func applicationDidFinishLaunching(_ notification: Notification) {
        buildMenuBar()
        buildWindow()
        reloadSidebar()
        if let first = NotesStore.shared.notebooks.first {
            openNotebook(first)
        }
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    private func buildMenuBar() {
        let mainMenu = NSMenu()
        let appItem = NSMenuItem()
        mainMenu.addItem(appItem)
        let appMenu = NSMenu()
        appMenu.addItem(withTitle: "About Focus Notes", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "Quit Focus Notes", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appItem.submenu = appMenu

        func addMenuItem(_ menu: NSMenu, title: String, action: Selector, key: String) {
            let item = NSMenuItem(title: title, action: action, keyEquivalent: key)
            item.target = self
            menu.addItem(item)
        }

        let fileItem = NSMenuItem()
        mainMenu.addItem(fileItem)
        let fileMenu = NSMenu(title: "File")
        addMenuItem(fileMenu, title: "New Notebook…", action: #selector(createNewNotebook), key: "n")
        addMenuItem(fileMenu, title: "Add Page", action: #selector(addPage), key: "t")
        fileMenu.addItem(.separator())
        addMenuItem(fileMenu, title: "Import PDF…", action: #selector(importPDF), key: "o")
        addMenuItem(fileMenu, title: "Insert Image…", action: #selector(insertImageFromFile), key: "i")
        addMenuItem(fileMenu, title: "Export Notebook as PDF…", action: #selector(exportPDF), key: "e")
        fileItem.submenu = fileMenu

        let editItem = NSMenuItem()
        mainMenu.addItem(editItem)
        let editMenu = NSMenu(title: "Edit")
        addMenuItem(editMenu, title: "Undo", action: #selector(performUndo), key: "z")
        addMenuItem(editMenu, title: "Redo", action: #selector(performRedo), key: "Z")
        editMenu.addItem(.separator())
        addMenuItem(editMenu, title: "Paste Image / Text", action: #selector(pasteFromClipboard), key: "v")
        addMenuItem(editMenu, title: "Clear Current Page Ink", action: #selector(clearCurrentPage), key: "")
        editItem.submenu = editMenu

        NSApp.mainMenu = mainMenu
    }

    private func buildWindow() {
        let screenFrame = NSScreen.main?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1280, height: 800)
        let w = min(1320, max(920, screenFrame.width * 0.92))
        let h = min(880, max(620, screenFrame.height * 0.90))
        let rect = NSRect(x: screenFrame.midX - w * 0.5, y: screenFrame.midY - h * 0.5, width: w, height: h)

        window = NSWindow(
            contentRect: rect,
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        window.title = "Focus Notes — Pro"
        window.minSize = NSSize(width: 760, height: 520)

        let root = NSView(frame: NSRect(origin: .zero, size: rect.size))
        root.autoresizingMask = [.width, .height]
        window.contentView = root

        // Top Pro Toolbar (2 compact rows: Tools/Colors + Page/PDF/Zoom)
        let toolbarH: CGFloat = 86
        let toolbar = NSVisualEffectView(frame: NSRect(x: 0, y: rect.height - toolbarH, width: rect.width, height: toolbarH))
        toolbar.autoresizingMask = [.width, .minYMargin]
        toolbar.material = .headerView
        toolbar.blendingMode = .withinWindow
        toolbar.state = .active
        buildToolbarContents(in: toolbar)
        root.addSubview(toolbar)

        // Bottom Status Bar
        let statusH: CGFloat = 24
        let statusBar = NSView(frame: NSRect(x: 0, y: 0, width: rect.width, height: statusH))
        statusBar.autoresizingMask = [.width, .maxYMargin]
        statusBarLabel = NSTextField(labelWithString: "Focus Notes Pro ready · Xiaomi Focus Pen pressure & PDF annotation enabled")
        statusBarLabel.font = NSFont.systemFont(ofSize: 11.5)
        statusBarLabel.textColor = .secondaryLabelColor
        statusBarLabel.frame = NSRect(x: 12, y: 4, width: rect.width - 24, height: 16)
        statusBarLabel.autoresizingMask = [.width]
        statusBar.addSubview(statusBarLabel)
        root.addSubview(statusBar)

        // SplitView: Sidebar (Notebooks) + Canvas ScrollView
        splitView = NSSplitView(frame: NSRect(x: 0, y: statusH, width: rect.width, height: rect.height - toolbarH - statusH))
        splitView.autoresizingMask = [.width, .height]
        splitView.isVertical = true
        splitView.dividerStyle = .thin

        sidebarContainer = buildSidebar(height: splitView.bounds.height)
        splitView.addArrangedSubview(sidebarContainer)

        let canvasHost = buildCanvasArea(frame: NSRect(x: 0, y: 0, width: rect.width - 230, height: splitView.bounds.height))
        splitView.addArrangedSubview(canvasHost)
        splitView.setPosition(230, ofDividerAt: 0)
        root.addSubview(splitView)
    }

    private func makeBtn(_ title: String, action: Selector, width: CGFloat = 0, bezel: NSButton.BezelStyle = .rounded) -> NSButton {
        let btn = NSButton(title: title, target: self, action: action)
        btn.bezelStyle = bezel
        btn.font = NSFont.systemFont(ofSize: 12, weight: .medium)
        btn.sizeToFit()
        if width > 0 {
            btn.frame.size.width = width
        }
        return btn
    }

    private func buildToolbarContents(in bar: NSView) {
        // Row 1 (top): Notebook/Page/PDF/Export/Undo/Zoom
        let row1 = NSStackView()
        row1.orientation = .horizontal
        row1.spacing = 6
        row1.alignment = .centerY
        row1.translatesAutoresizingMaskIntoConstraints = false

        let sidebarBtn = makeBtn("☰", action: #selector(toggleSidebar), width: 32)
        let newNbBtn = makeBtn("+ Notebook", action: #selector(createNewNotebook))
        let importPdfBtn = makeBtn("Import PDF", action: #selector(importPDF))
        let insertImgBtn = makeBtn("Image", action: #selector(insertImageFromFile))
        let exportPdfBtn = makeBtn("Export PDF", action: #selector(exportPDF))

        let prevPageBtn = makeBtn("◀", action: #selector(prevPage), width: 30)
        pageLabel = NSTextField(labelWithString: "1 / 1")
        pageLabel.font = NSFont.monospacedDigitSystemFont(ofSize: 12, weight: .semibold)
        pageLabel.alignment = .center
        pageLabel.widthAnchor.constraint(greaterThanOrEqualToConstant: 48).isActive = true
        let nextPageBtn = makeBtn("▶", action: #selector(nextPage), width: 30)
        let addPageBtn = makeBtn("+ Page", action: #selector(addPage))

        templatePopup = NSPopUpButton(frame: .zero, pullsDown: false)
        templatePopup.font = NSFont.systemFont(ofSize: 12)
        for t in PaperTemplate.allCases { templatePopup.addItem(withTitle: t.rawValue) }
        templatePopup.target = self
        templatePopup.action = #selector(templateChanged(_:))

        let undoBtn = makeBtn("↩", action: #selector(performUndo), width: 32)
        let redoBtn = makeBtn("↪", action: #selector(performRedo), width: 32)
        let zoomOutBtn = makeBtn("−", action: #selector(zoomOut), width: 28)
        zoomLabel = NSTextField(labelWithString: "100%")
        zoomLabel.font = NSFont.monospacedDigitSystemFont(ofSize: 11.5, weight: .medium)
        zoomLabel.alignment = .center
        zoomLabel.widthAnchor.constraint(greaterThanOrEqualToConstant: 42).isActive = true
        let zoomInBtn = makeBtn("+", action: #selector(zoomIn), width: 28)
        let fitBtn = makeBtn("Fit", action: #selector(zoomFit), width: 36)

        for v in [sidebarBtn, newNbBtn, importPdfBtn, insertImgBtn, exportPdfBtn,
                  prevPageBtn, pageLabel, nextPageBtn, addPageBtn, templatePopup,
                  undoBtn, redoBtn, zoomOutBtn, zoomLabel, zoomInBtn, fitBtn] as [NSView] {
            row1.addArrangedSubview(v)
        }

        // Row 2 (bottom): Pen/Highlighter/Shapes/Eraser/Lasso/Text/Laser + Colors + Width + Palm Lock
        let row2 = NSStackView()
        row2.orientation = .horizontal
        row2.spacing = 6
        row2.alignment = .centerY
        row2.translatesAutoresizingMaskIntoConstraints = false

        for tool in DrawingTool.allCases {
            let btn = NSButton(title: "\(tool.icon) \(tool.title)", target: self, action: #selector(selectTool(_:)))
            btn.tag = tool.rawValue
            btn.bezelStyle = .rounded
            btn.setButtonType(.pushOnPushOff)
            btn.font = NSFont.systemFont(ofSize: 11.5, weight: .medium)
            toolButtons[tool] = btn
            row2.addArrangedSubview(btn)
        }

        shapePopup = NSPopUpButton(frame: .zero, pullsDown: false)
        shapePopup.font = NSFont.systemFont(ofSize: 11.5)
        for s in ShapeKind.allCases { shapePopup.addItem(withTitle: s.rawValue) }
        shapePopup.target = self
        shapePopup.action = #selector(shapeKindChanged(_:))
        row2.addArrangedSubview(shapePopup)

        for (idx, color) in Self.palette.enumerated() {
            let btn = NSButton(title: "", target: self, action: #selector(selectPaletteColor(_:)))
            btn.tag = idx
            btn.isBordered = false
            btn.wantsLayer = true
            btn.layer?.backgroundColor = color.cgColor
            btn.layer?.cornerRadius = 10
            btn.layer?.borderWidth = 1.6
            btn.layer?.borderColor = NSColor.labelColor.withAlphaComponent(0.35).cgColor
            btn.translatesAutoresizingMaskIntoConstraints = false
            btn.widthAnchor.constraint(equalToConstant: 20).isActive = true
            btn.heightAnchor.constraint(equalToConstant: 20).isActive = true
            colorButtons.append((color, btn))
            row2.addArrangedSubview(btn)
        }

        let customColorBtn = makeBtn("🎨", action: #selector(openColorPanel), width: 32)
        row2.addArrangedSubview(customColorBtn)

        widthSlider = NSSlider(value: 3.0, minValue: 1.0, maxValue: 16.0, target: self, action: #selector(widthChanged(_:)))
        widthSlider.translatesAutoresizingMaskIntoConstraints = false
        widthSlider.widthAnchor.constraint(equalToConstant: 84).isActive = true
        row2.addArrangedSubview(widthSlider)

        palmBtn = NSButton(title: "✋ Palm Lock", target: self, action: #selector(togglePalmRejection))
        palmBtn.bezelStyle = .rounded
        palmBtn.setButtonType(.pushOnPushOff)
        palmBtn.font = NSFont.systemFont(ofSize: 11.5, weight: .medium)
        row2.addArrangedSubview(palmBtn)

        bar.addSubview(row1)
        bar.addSubview(row2)
        NSLayoutConstraint.activate([
            row1.leadingAnchor.constraint(equalTo: bar.leadingAnchor, constant: 10),
            row1.topAnchor.constraint(equalTo: bar.topAnchor, constant: 8),
            row1.heightAnchor.constraint(equalToConstant: 32),

            row2.leadingAnchor.constraint(equalTo: bar.leadingAnchor, constant: 10),
            row2.topAnchor.constraint(equalTo: row1.bottomAnchor, constant: 6),
            row2.heightAnchor.constraint(equalToConstant: 32),
        ])
    }

    private func buildSidebar(height: CGFloat) -> NSView {
        let container = NSVisualEffectView(frame: NSRect(x: 0, y: 0, width: 230, height: height))
        container.material = .sidebar
        container.blendingMode = .withinWindow

        searchField = NSSearchField(frame: NSRect(x: 10, y: height - 38, width: 210, height: 26))
        searchField.autoresizingMask = [.width, .minYMargin]
        searchField.placeholderString = "Search notebooks…"
        searchField.target = self
        searchField.action = #selector(searchChanged)
        container.addSubview(searchField)

        let renameBtn = makeBtn("Rename", action: #selector(renameCurrentNotebook), width: 96)
        renameBtn.frame = NSRect(x: 10, y: 10, width: 100, height: 26)
        renameBtn.autoresizingMask = [.maxYMargin]
        container.addSubview(renameBtn)

        let delBtn = makeBtn("Delete", action: #selector(deleteCurrentNotebook), width: 96)
        delBtn.frame = NSRect(x: 118, y: 10, width: 102, height: 26)
        delBtn.autoresizingMask = [.minXMargin, .maxYMargin]
        container.addSubview(delBtn)

        let tableScroll = NSScrollView(frame: NSRect(x: 0, y: 44, width: 230, height: max(100, height - 90)))
        tableScroll.autoresizingMask = [.width, .height]
        tableScroll.hasVerticalScroller = true
        tableScroll.drawsBackground = false

        tableView = NSTableView(frame: tableScroll.bounds)
        let col = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("nb"))
        col.width = 212
        tableView.addTableColumn(col)
        tableView.headerView = nil
        tableView.backgroundColor = .clear
        tableView.rowHeight = 52
        tableView.dataSource = self
        tableView.delegate = self
        tableScroll.documentView = tableView
        container.addSubview(tableScroll)
        return container
    }

    private func buildCanvasArea(frame: NSRect) -> NSView {
        scrollView = NSScrollView(frame: frame)
        scrollView.autoresizingMask = [.width, .height]
        scrollView.hasVerticalScroller = true
        scrollView.hasHorizontalScroller = true
        scrollView.drawsBackground = true
        scrollView.backgroundColor = NSColor(white: 0.22, alpha: 1.0)

        canvas = NoteCanvasView(frame: NSRect(x: 0, y: 0, width: 794, height: 1123))
        canvas.onPageMutated = { [weak self] updatedPage, pushUndo in
            self?.handlePageMutated(updatedPage, pushUndo: pushUndo)
        }
        canvas.onStatusMessage = { [weak self] msg in
            self?.statusBarLabel.stringValue = msg
        }

        docContainer = CenteredCanvasDocumentView(canvas: canvas)
        scrollView.documentView = docContainer
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(viewportResized),
            name: NSView.frameDidChangeNotification,
            object: scrollView.contentView
        )
        scrollView.contentView.postsFrameChangedNotifications = true
        refreshToolUI()
        return scrollView
    }

    @objc private func viewportResized() {
        docContainer.relayout(in: scrollView.contentView.bounds.size)
    }

    private func reloadSidebar() {
        let q = searchField?.stringValue.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() ?? ""
        if q.isEmpty {
            filteredNotebooks = NotesStore.shared.notebooks
        } else {
            filteredNotebooks = NotesStore.shared.notebooks.filter {
                $0.title.lowercased().contains(q) || $0.folder.lowercased().contains(q)
            }
        }
        tableView?.reloadData()
        if let cur = currentNotebook, let idx = filteredNotebooks.firstIndex(where: { $0.id == cur.id }) {
            tableView?.selectRowIndexes(IndexSet(integer: idx), byExtendingSelection: false)
        }
    }

    private func openNotebook(_ nb: Notebook, pageIndex: Int = 0) {
        canvas.commitActiveTextEditor()
        currentNotebook = nb
        currentPageIndex = max(0, min(nb.pages.count - 1, pageIndex))
        undoStack.removeAll()
        redoStack.removeAll()
        loadCurrentPage()
        window.title = "\(nb.title) — Focus Notes Pro"
        reloadSidebar()
    }

    private func loadCurrentPage() {
        guard currentNotebook != nil, currentPageIndex < currentNotebook.pages.count else { return }
        let page = currentNotebook.pages[currentPageIndex]
        canvas.page = page
        canvas.updateFrameSize()
        docContainer.relayout(in: scrollView.contentView.bounds.size)
        pageLabel.stringValue = "\(currentPageIndex + 1) / \(currentNotebook.pages.count)"
        if let idx = PaperTemplate.allCases.firstIndex(of: page.template) {
            templatePopup.selectItem(at: idx)
        }
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
    }

    private func handlePageMutated(_ updated: NotePage, pushUndo: Bool) {
        guard currentNotebook != nil, currentPageIndex < currentNotebook.pages.count else { return }
        if pushUndo {
            undoStack.append(currentNotebook.pages[currentPageIndex])
            if undoStack.count > 40 { undoStack.removeFirst() }
            redoStack.removeAll()
        }
        currentNotebook.pages[currentPageIndex] = updated
        NotesStore.shared.save(currentNotebook)
    }

    private func refreshToolUI() {
        for (tool, btn) in toolButtons {
            btn.state = (tool == canvas.activeTool) ? .on : .off
        }
        shapePopup?.isEnabled = (canvas.activeTool == .shape)
        palmBtn?.state = canvas.palmRejectionEnabled ? .on : .off
        let curRGBA = RGBA(canvas.activeColor)
        for (color, btn) in colorButtons {
            let match = (RGBA(color) == curRGBA)
            btn.layer?.borderWidth = match ? 2.8 : 1.4
            btn.layer?.borderColor = match ? NSColor.controlAccentColor.cgColor : NSColor.labelColor.withAlphaComponent(0.35).cgColor
        }
    }

    // MARK: - NSTableViewDataSource & Delegate

    func numberOfRows(in tableView: NSTableView) -> Int {
        filteredNotebooks.count
    }

    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        let nb = filteredNotebooks[row]
        let cell = NSView(frame: NSRect(x: 0, y: 0, width: 210, height: 50))
        let swatch = NSView(frame: NSRect(x: 10, y: 12, width: 10, height: 26))
        swatch.wantsLayer = true
        swatch.layer?.cornerRadius = 4
        swatch.layer?.backgroundColor = NSColor.controlAccentColor.cgColor
        cell.addSubview(swatch)

        let title = NSTextField(labelWithString: nb.title)
        title.font = NSFont.systemFont(ofSize: 13, weight: .semibold)
        title.lineBreakMode = .byTruncatingTail
        title.frame = NSRect(x: 28, y: 24, width: 176, height: 18)
        cell.addSubview(title)

        let meta = NSTextField(labelWithString: "\(nb.pages.count) page\(nb.pages.count == 1 ? "" : "s") · \(nb.defaultTemplate.rawValue)")
        meta.font = NSFont.systemFont(ofSize: 11)
        meta.textColor = .secondaryLabelColor
        meta.frame = NSRect(x: 28, y: 8, width: 176, height: 14)
        cell.addSubview(meta)
        return cell
    }

    func tableViewSelectionDidChange(_ notification: Notification) {
        let row = tableView.selectedRow
        guard row >= 0 && row < filteredNotebooks.count else { return }
        let selected = filteredNotebooks[row]
        if selected.id != currentNotebook?.id {
            openNotebook(selected)
        }
    }

    // MARK: - Actions

    @objc private func toggleSidebar() {
        let collapsed = splitView.isSubviewCollapsed(sidebarContainer)
        splitView.setPosition(collapsed ? 230 : 0, ofDividerAt: 0)
    }

    @objc private func searchChanged() {
        reloadSidebar()
    }

    @objc private func createNewNotebook() {
        let alert = NSAlert()
        alert.messageText = "New Notebook"
        alert.informativeText = "Enter a name and choose your starting paper template:"
        let stack = NSStackView(frame: NSRect(x: 0, y: 0, width: 280, height: 62))
        stack.orientation = .vertical
        stack.spacing = 8
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 280, height: 24))
        field.stringValue = "Notebook \(NotesStore.shared.notebooks.count + 1)"
        let tpl = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 280, height: 26))
        for t in PaperTemplate.allCases { tpl.addItem(withTitle: t.rawValue) }
        tpl.selectItem(at: 1) // Ruled
        stack.addArrangedSubview(field)
        stack.addArrangedSubview(tpl)
        alert.accessoryView = stack
        alert.addButton(withTitle: "Create")
        alert.addButton(withTitle: "Cancel")
        if alert.runModal() == .alertFirstButtonReturn {
            let name = field.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            let template = PaperTemplate.allCases[max(0, tpl.indexOfSelectedItem)]
            let nb = NotesStore.shared.createNotebook(
                title: name.isEmpty ? "Untitled Notebook" : name,
                folder: "My Notebooks",
                template: template,
                coverHex: "#2563EB"
            )
            openNotebook(nb)
            statusBarLabel.stringValue = "Created notebook '\(nb.title)' (\(template.rawValue))"
        }
    }

    @objc private func renameCurrentNotebook() {
        guard currentNotebook != nil else { return }
        let alert = NSAlert()
        alert.messageText = "Rename Notebook"
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
        field.stringValue = currentNotebook.title
        alert.accessoryView = field
        alert.addButton(withTitle: "Save")
        alert.addButton(withTitle: "Cancel")
        if alert.runModal() == .alertFirstButtonReturn {
            let name = field.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            if !name.isEmpty {
                currentNotebook.title = name
                NotesStore.shared.save(currentNotebook)
                window.title = "\(name) — Focus Notes Pro"
                reloadSidebar()
            }
        }
    }

    @objc private func deleteCurrentNotebook() {
        guard currentNotebook != nil else { return }
        let alert = NSAlert()
        alert.messageText = "Delete '\(currentNotebook.title)'?"
        alert.informativeText = "This removes the notebook from ~/Documents/FocusNotes."
        alert.addButton(withTitle: "Delete")
        alert.addButton(withTitle: "Cancel")
        if alert.runModal() == .alertFirstButtonReturn {
            NotesStore.shared.delete(currentNotebook.id)
            if NotesStore.shared.notebooks.isEmpty {
                let fresh = NotesStore.shared.createNotebook(title: "Quick Notes", folder: "My Notebooks", template: .ruled, coverHex: "#2563EB")
                openNotebook(fresh)
            } else if let first = NotesStore.shared.notebooks.first {
                openNotebook(first)
            }
        }
    }

    @objc private func importPDF() {
        let panel = NSOpenPanel()
        panel.title = "Import PDF for Annotation"
        panel.allowedContentTypes = [.pdf]
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url else { return }
        guard let doc = PDFDocument(url: url), doc.pageCount > 0 else {
            statusBarLabel.stringValue = "Could not open PDF document."
            return
        }
        guard let assetName = NotesStore.shared.importAsset(from: url, ext: "pdf") else {
            statusBarLabel.stringValue = "Failed to copy PDF into FocusNotes library."
            return
        }

        var pages: [NotePage] = []
        let count = min(doc.pageCount, 300)
        for idx in 0..<count {
            let media = doc.page(at: idx)?.bounds(for: .mediaBox) ?? CGRect(x: 0, y: 0, width: 794, height: 1123)
            let w = max(360, Double(media.width))
            let h = max(360, Double(media.height))
            pages.append(NotePage(
                id: UUID(),
                width: w,
                height: h,
                template: .blank,
                pdfFilename: assetName,
                pdfPageIndex: idx,
                strokes: [],
                shapes: [],
                textBoxes: [],
                images: []
            ))
        }
        let now = Date()
        let title = url.deletingPathExtension().lastPathComponent
        let nb = Notebook(
            id: UUID(),
            title: title,
            folder: "PDFs",
            coverHex: "#DC2626",
            defaultTemplate: .blank,
            createdAt: now,
            updatedAt: now,
            pages: pages
        )
        NotesStore.shared.save(nb)
        openNotebook(nb)
        statusBarLabel.stringValue = "Imported '\(title).pdf' (\(pages.count) pages) — ready for Focus Pen annotation"
    }

    @objc private func insertImageFromFile() {
        let panel = NSOpenPanel()
        panel.title = "Insert Image into Note"
        panel.allowedContentTypes = [.png, .jpeg, .heic, .tiff]
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url, let img = NSImage(contentsOf: url) else { return }
        canvas.insertImage(img)
    }

    @objc private func pasteFromClipboard() {
        let pb = NSPasteboard.general
        if let img = NSImage(pasteboard: pb) {
            canvas.insertImage(img)
            return
        }
        if let str = pb.string(forType: .string), !str.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            let box = NoteTextBox(
                id: UUID(),
                text: str,
                color: RGBA(canvas.activeColor),
                fontSize: 16,
                x: 80,
                y: 120,
                width: min(560, canvas.page.width - 160),
                height: 180
            )
            canvas.page.textBoxes.append(box)
            canvas.needsDisplay = true
            handlePageMutated(canvas.page, pushUndo: true)
            statusBarLabel.stringValue = "Pasted text box onto page"
        }
    }

    @objc private func exportPDF() {
        guard currentNotebook != nil else { return }
        canvas.commitActiveTextEditor()
        let panel = NSSavePanel()
        panel.title = "Export Notebook as PDF"
        panel.nameFieldStringValue = "\(currentNotebook.title).pdf"
        panel.allowedContentTypes = [.pdf]
        guard panel.runModal() == .OK, let url = panel.url else { return }
        if PageRenderer.exportPDF(notebook: currentNotebook, to: url) {
            statusBarLabel.stringValue = "Exported PDF to \(url.lastPathComponent)"
        } else {
            statusBarLabel.stringValue = "Failed to export PDF."
        }
    }

    @objc private func prevPage() {
        guard currentNotebook != nil, currentPageIndex > 0 else { return }
        canvas.commitActiveTextEditor()
        currentPageIndex -= 1
        undoStack.removeAll(); redoStack.removeAll()
        loadCurrentPage()
    }

    @objc private func nextPage() {
        guard currentNotebook != nil, currentPageIndex + 1 < currentNotebook.pages.count else { return }
        canvas.commitActiveTextEditor()
        currentPageIndex += 1
        undoStack.removeAll(); redoStack.removeAll()
        loadCurrentPage()
    }

    @objc private func addPage() {
        guard currentNotebook != nil else { return }
        canvas.commitActiveTextEditor()
        let newPage = NotePage.blank(template: currentNotebook.defaultTemplate)
        currentNotebook.pages.insert(newPage, at: currentPageIndex + 1)
        currentPageIndex += 1
        NotesStore.shared.save(currentNotebook)
        undoStack.removeAll(); redoStack.removeAll()
        loadCurrentPage()
        reloadSidebar()
        statusBarLabel.stringValue = "Added page \(currentPageIndex + 1)"
    }

    @objc private func templateChanged(_ sender: NSPopUpButton) {
        guard currentNotebook != nil, currentPageIndex < currentNotebook.pages.count else { return }
        let tpl = PaperTemplate.allCases[max(0, sender.indexOfSelectedItem)]
        undoStack.append(currentNotebook.pages[currentPageIndex])
        currentNotebook.pages[currentPageIndex].template = tpl
        currentNotebook.defaultTemplate = tpl
        if tpl == .darkBlackboard && RGBA(canvas.activeColor) == RGBA(Self.palette[0]) {
            canvas.activeColor = .white
            refreshToolUI()
        } else if tpl != .darkBlackboard && RGBA(canvas.activeColor) == RGBA(.white) {
            canvas.activeColor = Self.palette[0]
            refreshToolUI()
        }
        NotesStore.shared.save(currentNotebook)
        loadCurrentPage()
        reloadSidebar()
    }

    @objc private func selectTool(_ sender: NSButton) {
        if let tool = DrawingTool(rawValue: sender.tag) {
            canvas.activeTool = tool
            if tool == .highlighter {
                widthSlider.doubleValue = canvas.highlighterWidth
                if RGBA(canvas.activeColor) == RGBA(Self.palette[0]) {
                    canvas.activeColor = Self.palette[6] // Yellow highlighter default
                }
            } else {
                widthSlider.doubleValue = canvas.strokeWidth
            }
            refreshToolUI()
            statusBarLabel.stringValue = "Tool: \(tool.title) (Right-click / Pen barrel button erases anytime)"
        }
    }

    @objc private func shapeKindChanged(_ sender: NSPopUpButton) {
        canvas.activeShapeKind = ShapeKind.allCases[max(0, sender.indexOfSelectedItem)]
        canvas.activeTool = .shape
        refreshToolUI()
    }

    @objc private func selectPaletteColor(_ sender: NSButton) {
        guard sender.tag >= 0 && sender.tag < Self.palette.count else { return }
        let color = Self.palette[sender.tag]
        canvas.activeColor = color
        if canvas.hasSelection {
            canvas.recolorSelection(color)
        }
        refreshToolUI()
    }

    @objc private func openColorPanel() {
        let panel = NSColorPanel.shared
        panel.color = canvas.activeColor
        panel.setTarget(self)
        panel.setAction(#selector(customColorChanged(_:)))
        panel.orderFront(nil)
    }

    @objc private func customColorChanged(_ sender: NSColorPanel) {
        canvas.activeColor = sender.color
        if canvas.hasSelection {
            canvas.recolorSelection(sender.color)
        }
        refreshToolUI()
    }

    @objc private func widthChanged(_ sender: NSSlider) {
        if canvas.activeTool == .highlighter {
            canvas.highlighterWidth = max(6.0, sender.doubleValue * 2.2)
        } else {
            canvas.strokeWidth = sender.doubleValue
        }
    }

    @objc private func togglePalmRejection() {
        canvas.palmRejectionEnabled.toggle()
        refreshToolUI()
        statusBarLabel.stringValue = canvas.palmRejectionEnabled
            ? "Palm Lock ON — ignores palm/finger touches while Focus Pen is active"
            : "Palm Lock OFF — both finger and Focus Pen can draw"
    }

    @objc private func performUndo() {
        guard let prev = undoStack.popLast(), currentNotebook != nil else { return }
        redoStack.append(currentNotebook.pages[currentPageIndex])
        currentNotebook.pages[currentPageIndex] = prev
        NotesStore.shared.save(currentNotebook)
        loadCurrentPage()
    }

    @objc private func performRedo() {
        guard let next = redoStack.popLast(), currentNotebook != nil else { return }
        undoStack.append(currentNotebook.pages[currentPageIndex])
        currentNotebook.pages[currentPageIndex] = next
        NotesStore.shared.save(currentNotebook)
        loadCurrentPage()
    }

    @objc private func clearCurrentPage() {
        guard currentNotebook != nil else { return }
        undoStack.append(currentNotebook.pages[currentPageIndex])
        currentNotebook.pages[currentPageIndex].strokes.removeAll()
        currentNotebook.pages[currentPageIndex].shapes.removeAll()
        NotesStore.shared.save(currentNotebook)
        loadCurrentPage()
        statusBarLabel.stringValue = "Cleared ink & shapes (Cmd+Z to Undo)"
    }

    @objc private func zoomIn() {
        canvas.zoomScale = min(3.0, canvas.zoomScale + 0.15)
        docContainer.relayout(in: scrollView.contentView.bounds.size)
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
    }

    @objc private func zoomOut() {
        canvas.zoomScale = max(0.45, canvas.zoomScale - 0.15)
        docContainer.relayout(in: scrollView.contentView.bounds.size)
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
    }

    @objc private func zoomFit() {
        let vw = max(320, scrollView.contentView.bounds.width - 72)
        canvas.zoomScale = max(0.5, min(2.0, vw / CGFloat(canvas.page.width)))
        docContainer.relayout(in: scrollView.contentView.bounds.size)
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
    }
}

// MARK: - Entry Point

MainActor.assumeIsolated {
    let app = NSApplication.shared
    let controller = FocusNotesController()
    app.delegate = controller
    _ = app.setActivationPolicy(.regular)
    withExtendedLifetime(controller) {
        app.run()
    }
}
