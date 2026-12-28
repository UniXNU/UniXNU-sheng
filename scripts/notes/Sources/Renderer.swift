// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 — High-Performance Layer-Aware Renderer, Offscreen Cache (4x Lighter CPU),
// Vector PDF Export & 2x Flattened PDF Export.

import AppKit
import Foundation
import PDFKit

enum PDFExportMode {
    case vector
    case flattened
}

struct RenderSelectionState {
    var strokeIDs: Set<UUID> = []
    var shapeIDs: Set<UUID> = []
    var textIDs: Set<UUID> = []
    var stickyIDs: Set<UUID> = []
    var tableIDs: Set<UUID> = []
    var imageIDs: Set<UUID> = []
    var audioHighlightTime: Double? = nil
}

enum PageRenderer {
    /// Renders an entire page (respecting layer visibility, rotation, locks, and optional audio replay time).
    static func drawPage(_ page: NotePage, in ctx: CGContext, selection: RenderSelectionState = RenderSelectionState()) {
        let bounds = CGRect(x: 0, y: 0, width: page.width, height: page.height)

        ctx.saveGState()
        ctx.setFillColor(page.template.backgroundColor.cgColor)
        ctx.fill(bounds)

        // 1. Imported PDF page background OR Paper/Planner/Whiteboard Template
        if let pdfName = page.pdfFilename,
           let pageIdx = page.pdfPageIndex,
           let doc = NotesStore.shared.pdfDocument(named: pdfName),
           let pdfPage = doc.page(at: pageIdx) {
            let media = pdfPage.bounds(for: .mediaBox)
            if media.width > 0 && media.height > 0 {
                ctx.saveGState()
                let scale = min(bounds.width / media.width, bounds.height / media.height)
                let drawW = media.width * scale
                let drawH = media.height * scale
                let dx = (bounds.width - drawW) * 0.5
                let dy = (bounds.height - drawH) * 0.5
                ctx.translateBy(x: dx, y: bounds.height - dy)
                ctx.scaleBy(x: scale, y: -scale)
                ctx.translateBy(x: -media.minX, y: -media.minY)
                pdfPage.draw(with: .mediaBox, to: ctx)
                ctx.restoreGState()
            }
        } else {
            drawTemplate(page.template, in: bounds, ctx: ctx)
        }

        // 2. Render each visible layer in order (bottom to top)
        let layers = page.effectiveLayers
        let defaultLayerID = layers.first?.id

        for layer in layers where layer.isVisible {
            let lid = layer.id
            let matches: (UUID?) -> Bool = { itemLayer in
                if let il = itemLayer { return il == lid }
                return lid == defaultLayerID
            }

            // Images
            for item in page.images where matches(item.layerID) {
                drawImageItem(item, in: ctx)
                if selection.imageIDs.contains(item.id) {
                    drawSelectionOutline(item.frame, locked: item.isLocked, ctx: ctx)
                }
            }

            // Tables
            for table in page.effectiveTables where matches(table.layerID) {
                drawTable(table, in: ctx)
                if selection.tableIDs.contains(table.id) {
                    drawSelectionOutline(table.frame, locked: table.locked, ctx: ctx)
                }
            }

            // Highlighters underneath pen ink (Chisel + Round)
            for stroke in page.strokes where (stroke.toolKind == "highlighter" || stroke.toolKind == "highlighter_round") && matches(stroke.layerID) {
                let dim = isDimmedForAudio(stroke, playTime: selection.audioHighlightTime)
                drawStroke(stroke, in: ctx, dimmed: dim)
                if selection.strokeIDs.contains(stroke.id) {
                    drawSelectionOutline(stroke.boundingBox(), locked: stroke.isLocked, ctx: ctx)
                }
            }

            // Shapes & Diagram nodes
            for shape in page.shapes where matches(shape.layerID) {
                drawShape(shape, in: ctx)
                if selection.shapeIDs.contains(shape.id) {
                    drawSelectionOutline(shape.boundingBox(), locked: shape.isLocked, ctx: ctx)
                }
            }

            // Pen & Graphite Pencil strokes
            for stroke in page.strokes where stroke.toolKind != "highlighter" && stroke.toolKind != "highlighter_round" && stroke.toolKind != "tape" && matches(stroke.layerID) {
                let dim = isDimmedForAudio(stroke, playTime: selection.audioHighlightTime)
                drawStroke(stroke, in: ctx, dimmed: dim)
                if selection.strokeIDs.contains(stroke.id) {
                    drawSelectionOutline(stroke.boundingBox(), locked: stroke.isLocked, ctx: ctx)
                }
            }

            // Sticky Notes (with free rotation)
            for sticky in page.effectiveStickies where matches(sticky.layerID) {
                drawSticky(sticky, in: ctx)
                if selection.stickyIDs.contains(sticky.id) {
                    drawSelectionOutline(sticky.frame, locked: sticky.locked, ctx: ctx)
                }
            }

            // Text Boxes (with bullets, indentation & rotation)
            for box in page.textBoxes where matches(box.layerID) {
                drawTextBox(box, in: ctx)
                if selection.textIDs.contains(box.id) {
                    drawSelectionOutline(box.frame.insetBy(dx: -4, dy: -4), locked: box.isLocked, ctx: ctx)
                }
            }

            // Study Tape sits above text & ink to mask answers until tapped to peek!
            for stroke in page.strokes where stroke.toolKind == "tape" && matches(stroke.layerID) {
                drawStroke(stroke, in: ctx, dimmed: false)
                if selection.strokeIDs.contains(stroke.id) {
                    drawSelectionOutline(stroke.boundingBox(), locked: stroke.isLocked, ctx: ctx)
                }
            }
        }

        ctx.restoreGState()
    }

    private static func isDimmedForAudio(_ stroke: InkStroke, playTime: Double?) -> Bool {
        guard let t = playTime, let offset = stroke.audioOffsetSec else { return false }
        return offset > t
    }

    /// Creates an offscreen CGImage cache of committed page content (4x lighter CPU during active handwriting).
    static func renderOffscreenCache(_ page: NotePage, scale: CGFloat, selection: RenderSelectionState) -> CGImage? {
        let clampedScale = max(1.0, min(2.0, scale))
        let pw = max(1, Int((CGFloat(page.width) * clampedScale).rounded()))
        let ph = max(1, Int((CGFloat(page.height) * clampedScale).rounded()))
        // Guard whiteboard memory footprint (~2400x1600 -> cap pixel dimension at 3600px)
        let maxDim = max(pw, ph)
        let effScale = maxDim > 3600 ? clampedScale * (3600.0 / CGFloat(maxDim)) : clampedScale
        let w = max(1, Int((CGFloat(page.width) * effScale).rounded()))
        let h = max(1, Int((CGFloat(page.height) * effScale).rounded()))

        let space = CGColorSpaceCreateDeviceRGB()
        guard let ctx = CGContext(
            data: nil,
            width: w,
            height: h,
            bitsPerComponent: 8,
            bytesPerRow: 0,
            space: space,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        ) else { return nil }

        // Flip to top-down coordinates
        ctx.translateBy(x: 0, y: CGFloat(h))
        ctx.scaleBy(x: effScale, y: -effScale)
        drawPage(page, in: ctx, selection: selection)
        return ctx.makeImage()
    }

    private static func drawSelectionOutline(_ rect: CGRect, locked: Bool, ctx: CGContext) {
        ctx.saveGState()
        ctx.setStrokeColor((locked ? NSColor.systemOrange : NSColor.controlAccentColor).cgColor)
        ctx.setLineWidth(1.6)
        ctx.setLineDash(phase: 0, lengths: locked ? [3, 3] : [6, 4])
        ctx.stroke(rect)
        if locked {
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
            let attrs: [NSAttributedString.Key: Any] = [
                .font: NSFont.systemFont(ofSize: 11, weight: .bold),
                .foregroundColor: NSColor.systemOrange,
            ]
            ("🔒" as NSString).draw(at: CGPoint(x: rect.maxX - 16, y: rect.minY - 14), withAttributes: attrs)
            NSGraphicsContext.restoreGraphicsState()
        }
        ctx.restoreGState()
    }

    private static func applyRotation(_ deg: Double, around center: CGPoint, in ctx: CGContext) {
        guard abs(deg) > 0.05 else { return }
        ctx.translateBy(x: center.x, y: center.y)
        ctx.rotate(by: CGFloat(deg) * .pi / 180.0)
        ctx.translateBy(x: -center.x, y: -center.y)
    }

    private static func drawImageItem(_ item: NoteImageItem, in ctx: CGContext) {
        guard let img = NotesStore.shared.image(named: item.filename),
              let cgImg = img.cgImage(forProposedRect: nil, context: nil, hints: nil) else { return }
        let rect = item.frame
        ctx.saveGState()
        applyRotation(item.rotation, around: CGPoint(x: rect.midX, y: rect.midY), in: ctx)
        ctx.translateBy(x: rect.minX, y: rect.maxY)
        ctx.scaleBy(x: 1, y: -1)
        ctx.draw(cgImg, in: CGRect(x: 0, y: 0, width: rect.width, height: rect.height))
        ctx.restoreGState()
    }

    private static func drawSticky(_ sticky: NoteSticky, in ctx: CGContext) {
        let rect = sticky.frame
        let bg = RGBA(hex: sticky.bgHex).nsColor
        ctx.saveGState()
        applyRotation(sticky.rotationDeg, around: CGPoint(x: rect.midX, y: rect.midY), in: ctx)
        ctx.setShadow(offset: CGSize(width: 0, height: 5), blur: 10, color: NSColor.black.withAlphaComponent(0.18).cgColor)
        let path = CGPath(roundedRect: rect, cornerWidth: 10, cornerHeight: 10, transform: nil)
        ctx.addPath(path)
        ctx.setFillColor(bg.cgColor)
        ctx.fillPath()
        ctx.setShadow(offset: .zero, blur: 0, color: nil)

        // Top accent bar on sticky note
        let headerRect = CGRect(x: rect.minX, y: rect.minY, width: rect.width, height: 14)
        ctx.setFillColor(NSColor.black.withAlphaComponent(0.08).cgColor)
        ctx.fill(headerRect)

        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        let para = NSMutableParagraphStyle()
        para.lineBreakMode = .byWordWrapping
        para.lineSpacing = 3
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 14, weight: .medium),
            .foregroundColor: NSColor(red: 0.14, green: 0.14, blue: 0.16, alpha: 1.0),
            .paragraphStyle: para,
        ]
        (sticky.text as NSString).draw(in: rect.insetBy(dx: 12, dy: 20), withAttributes: attrs)
        NSGraphicsContext.restoreGraphicsState()
        ctx.restoreGState()
    }

    private static func drawTable(_ table: NoteTable, in ctx: CGContext) {
        let rect = table.frame
        let rCount = max(1, table.rows)
        let cCount = max(1, table.cols)
        let cellW = rect.width / CGFloat(cCount)
        let cellH = rect.height / CGFloat(rCount)

        ctx.saveGState()
        // Header row subtle tint
        ctx.setFillColor(NSColor.controlAccentColor.withAlphaComponent(0.10).cgColor)
        ctx.fill(CGRect(x: rect.minX, y: rect.minY, width: rect.width, height: cellH))

        ctx.setStrokeColor(NSColor(red: 0.25, green: 0.30, blue: 0.40, alpha: 0.65).cgColor)
        ctx.setLineWidth(1.2)
        ctx.stroke(rect)

        for r in 1..<rCount {
            let y = rect.minY + CGFloat(r) * cellH
            ctx.move(to: CGPoint(x: rect.minX, y: y))
            ctx.addLine(to: CGPoint(x: rect.maxX, y: y))
        }
        for c in 1..<cCount {
            let x = rect.minX + CGFloat(c) * cellW
            ctx.move(to: CGPoint(x: x, y: rect.minY))
            ctx.addLine(to: CGPoint(x: x, y: rect.maxY))
        }
        ctx.strokePath()

        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        for r in 0..<rCount {
            for c in 0..<cCount {
                let text = (r < table.cells.count && c < table.cells[r].count) ? table.cells[r][c] : ""
                guard !text.isEmpty else { continue }
                let cellRect = CGRect(
                    x: rect.minX + CGFloat(c) * cellW + 6,
                    y: rect.minY + CGFloat(r) * cellH + 5,
                    width: max(8, cellW - 12),
                    height: max(8, cellH - 10)
                )
                let attrs: [NSAttributedString.Key: Any] = [
                    .font: NSFont.systemFont(ofSize: 13, weight: r == 0 ? .semibold : .regular),
                    .foregroundColor: NSColor(red: 0.12, green: 0.14, blue: 0.18, alpha: 1.0),
                ]
                (text as NSString).draw(in: cellRect, withAttributes: attrs)
            }
        }
        NSGraphicsContext.restoreGraphicsState()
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

        case .dotGrid, .whiteboard:
            let step: CGFloat = template == .whiteboard ? 36 : 28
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

        case .dailyPlanner:
            let headerY: CGFloat = 86
            let midX: CGFloat = rect.width * 0.52
            ctx.setStrokeColor(marginCG)
            ctx.setLineWidth(1.5)
            ctx.move(to: CGPoint(x: 28, y: headerY))
            ctx.addLine(to: CGPoint(x: rect.width - 28, y: headerY))
            ctx.move(to: CGPoint(x: midX, y: headerY + 12))
            ctx.addLine(to: CGPoint(x: midX, y: rect.height - 32))
            ctx.strokePath()

            // Left column: Hourly schedule 07:00..22:00
            ctx.setStrokeColor(lineCG)
            ctx.setLineWidth(0.9)
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
            let hdrAttrs: [NSAttributedString.Key: Any] = [
                .font: NSFont.systemFont(ofSize: 20, weight: .bold),
                .foregroundColor: NSColor(red: 0.16, green: 0.22, blue: 0.34, alpha: 0.85),
            ]
            ("DAILY PLANNER" as NSString).draw(at: CGPoint(x: 32, y: 40), withAttributes: hdrAttrs)
            let subAttrs: [NSAttributedString.Key: Any] = [
                .font: NSFont.systemFont(ofSize: 12, weight: .semibold),
                .foregroundColor: NSColor(red: 0.34, green: 0.42, blue: 0.56, alpha: 0.80),
            ]
            ("SCHEDULE" as NSString).draw(at: CGPoint(x: 32, y: headerY + 14), withAttributes: subAttrs)
            ("TOP PRIORITIES & NOTES" as NSString).draw(at: CGPoint(x: midX + 20, y: headerY + 14), withAttributes: subAttrs)

            let hrAttrs: [NSAttributedString.Key: Any] = [
                .font: NSFont.monospacedDigitSystemFont(ofSize: 11, weight: .medium),
                .foregroundColor: NSColor(red: 0.36, green: 0.42, blue: 0.52, alpha: 0.72),
            ]
            for idx in 0..<16 {
                let y = headerY + 46 + CGFloat(idx) * 58
                if y >= rect.height - 36 { break }
                let hrLabel = String(format: "%02d:00", 7 + idx)
                (hrLabel as NSString).draw(at: CGPoint(x: 32, y: y - 7), withAttributes: hrAttrs)
                ctx.move(to: CGPoint(x: 78, y: y))
                ctx.addLine(to: CGPoint(x: midX - 18, y: y))
            }
            // Right column: To-do checkboxes + ruled notes
            for idx in 0..<24 {
                let y = headerY + 46 + CGFloat(idx) * 38
                if y >= rect.height - 36 { break }
                if idx < 8 {
                    ctx.stroke(CGRect(x: midX + 20, y: y - 10, width: 13, height: 13))
                    ctx.move(to: CGPoint(x: midX + 42, y: y + 3))
                    ctx.addLine(to: CGPoint(x: rect.width - 28, y: y + 3))
                } else {
                    ctx.move(to: CGPoint(x: midX + 20, y: y + 3))
                    ctx.addLine(to: CGPoint(x: rect.width - 28, y: y + 3))
                }
            }
            ctx.strokePath()
            NSGraphicsContext.restoreGraphicsState()
        }
        ctx.restoreGState()
    }

    static func drawStroke(_ stroke: InkStroke, in ctx: CGContext, dimmed: Bool = false) {
        guard !stroke.points.isEmpty else { return }
        ctx.saveGState()
        let baseColor = stroke.color.nsColor
        let alphaScale: CGFloat = dimmed ? 0.18 : 1.0
        let isChiselHi = (stroke.toolKind == "highlighter")
        let isRoundHi = (stroke.toolKind == "highlighter_round")
        let isHighlighter = isChiselHi || isRoundHi
        let isFountain = (stroke.toolKind == "fountain")
        let isPencil = (stroke.toolKind == "pencil")
        let isFeltTip = (stroke.toolKind == "felttip")
        let isTape = (stroke.toolKind == "tape")

        if isTape {
            ctx.setStrokeColor(baseColor.withAlphaComponent(stroke.isRevealed ? 0.18 : 0.96).cgColor)
            ctx.setLineCap(.square)
            ctx.setLineJoin(.round)
            ctx.setLineWidth(max(18.0, CGFloat(stroke.width)))
            ctx.beginPath()
            ctx.move(to: stroke.points[0].cgPoint)
            for p in stroke.points.dropFirst() { ctx.addLine(to: p.cgPoint) }
            ctx.strokePath()
            ctx.setStrokeColor((stroke.isRevealed ? baseColor : NSColor.white.withAlphaComponent(0.5)).cgColor)
            ctx.setLineWidth(1.5)
            ctx.setLineDash(phase: 0, lengths: [8, 8])
            ctx.beginPath()
            ctx.move(to: stroke.points[0].cgPoint)
            for p in stroke.points.dropFirst() { ctx.addLine(to: p.cgPoint) }
            ctx.strokePath()
            ctx.restoreGState()
            return
        }

        if isHighlighter {
            ctx.setBlendMode(.multiply)
            ctx.setStrokeColor(baseColor.withAlphaComponent(0.34 * alphaScale).cgColor)
            ctx.setLineCap(isChiselHi ? .square : .round)
        } else if isPencil {
            ctx.setStrokeColor(baseColor.withAlphaComponent(0.62 * alphaScale).cgColor)
            ctx.setFillColor(baseColor.withAlphaComponent(0.62 * alphaScale).cgColor)
            ctx.setLineCap(.round)
            ctx.setLineDash(phase: 0, lengths: [3.2, 1.1])
        } else {
            ctx.setStrokeColor(baseColor.withAlphaComponent(baseColor.alphaComponent * alphaScale).cgColor)
            ctx.setFillColor(baseColor.withAlphaComponent(baseColor.alphaComponent * alphaScale).cgColor)
            ctx.setLineCap(.round)
        }
        ctx.setLineJoin(.round)

        if stroke.points.count == 1 {
            let p = stroke.points[0]
            let r = max(0.8, CGFloat(stroke.width * ((isFountain || isPencil) ? max(0.35, p.pressure) : 1.0)) * 0.5)
            ctx.fillEllipse(in: CGRect(x: CGFloat(p.x) - r, y: CGFloat(p.y) - r, width: r * 2, height: r * 2))
            ctx.restoreGState()
            return
        }

        if isFountain || isPencil {
            var prevMid = stroke.points[0].cgPoint
            for i in 1..<stroke.points.count {
                let p0 = stroke.points[i - 1]
                let p1 = stroke.points[i]
                let mid = CGPoint(x: (p0.x + p1.x) * 0.5, y: (p0.y + p1.y) * 0.5)
                let avgP = max(0.18, min(1.0, (p0.pressure + p1.pressure) * 0.5))
                if isPencil {
                    ctx.setStrokeColor(baseColor.withAlphaComponent((0.36 + 0.45 * CGFloat(avgP)) * alphaScale).cgColor)
                    ctx.setLineWidth(max(1.0, CGFloat(stroke.width) * (0.65 + 0.55 * CGFloat(avgP))))
                } else {
                    ctx.setLineWidth(max(0.7, CGFloat(stroke.width) * (0.32 + 1.15 * CGFloat(avgP))))
                }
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
            ctx.setLineWidth(CGFloat(isFeltTip ? stroke.width * 1.18 : stroke.width))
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

    static func drawRuler(in ctx: CGContext, center: CGPoint, angleDeg: CGFloat, length: CGFloat, thickness: CGFloat) {
        ctx.saveGState()
        ctx.translateBy(x: center.x, y: center.y)
        ctx.rotate(by: angleDeg * .pi / 180.0)

        let halfL = length * 0.5
        let halfT = thickness * 0.5
        let rect = CGRect(x: -halfL, y: -halfT, width: length, height: thickness)
        ctx.setFillColor(NSColor(red: 0.96, green: 0.97, blue: 0.98, alpha: 0.80).cgColor)
        ctx.fill(rect)
        ctx.setStrokeColor(NSColor(red: 0.28, green: 0.33, blue: 0.41, alpha: 0.65).cgColor)
        ctx.setLineWidth(1.4)
        ctx.stroke(rect)

        ctx.setStrokeColor(NSColor(red: 0.12, green: 0.16, blue: 0.23, alpha: 0.78).cgColor)
        ctx.setLineWidth(1.2)
        let subStep: CGFloat = 12.0
        let total = Int(halfL / subStep)
        for i in -total...total {
            let x = CGFloat(i) * subStep
            let len: CGFloat = (i % 8 == 0) ? 20 : ((i % 4 == 0) ? 14 : 8)
            ctx.move(to: CGPoint(x: x, y: -halfT))
            ctx.addLine(to: CGPoint(x: x, y: -halfT + len))
            ctx.move(to: CGPoint(x: x, y: halfT))
            ctx.addLine(to: CGPoint(x: x, y: halfT - len))
        }
        ctx.strokePath()

        ctx.setStrokeColor(NSColor(red: 0.39, green: 0.45, blue: 0.55, alpha: 0.60).cgColor)
        ctx.setLineWidth(3.5)
        ctx.setLineDash(phase: 0, lengths: [4, 9])
        let dialR = min(halfT * 0.60, 32.0)
        ctx.strokeEllipse(in: CGRect(x: -dialR, y: -dialR, width: dialR * 2, height: dialR * 2))

        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        let numAttrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 13, weight: .bold),
            .foregroundColor: NSColor(red: 0.12, green: 0.16, blue: 0.23, alpha: 0.86),
        ]
        for i in -total...total where i != 0 && i % 8 == 0 {
            let x = CGFloat(i) * subStep
            let lbl = "\(abs(i / 8))" as NSString
            lbl.draw(at: CGPoint(x: x - 4, y: -halfT + 22), withAttributes: numAttrs)
        }
        let degAttrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 16, weight: .bold),
            .foregroundColor: NSColor(red: 0.12, green: 0.16, blue: 0.23, alpha: 0.90),
        ]
        let norm = (Int(angleDeg.rounded()) % 360 + 360) % 360
        let disp = norm > 180 ? norm - 360 : norm
        ("\(disp)°" as NSString).draw(at: CGPoint(x: -14, y: -10), withAttributes: degAttrs)
        NSGraphicsContext.restoreGraphicsState()
        ctx.restoreGState()
    }

    static func drawShape(_ shape: NoteShape, in ctx: CGContext) {
        ctx.saveGState()
        let p1 = CGPoint(x: shape.x1, y: shape.y1)
        let p2 = CGPoint(x: shape.x2, y: shape.y2)
        let rect = CGRect(x: min(p1.x, p2.x), y: min(p1.y, p2.y), width: abs(p2.x - p1.x), height: abs(p2.y - p1.y))
        applyRotation(shape.rotation, around: CGPoint(x: rect.midX, y: rect.midY), in: ctx)

        ctx.setStrokeColor(shape.color.nsColor.cgColor)
        ctx.setLineWidth(CGFloat(shape.width))
        ctx.setLineCap(.round)
        ctx.setLineJoin(.round)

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
            if let fill = shape.fillRGBA {
                ctx.setFillColor(fill.nsColor.cgColor)
                ctx.fill(rect)
            }
            ctx.stroke(rect)

        case .roundedCard:
            let path = CGPath(roundedRect: rect, cornerWidth: 14, cornerHeight: 14, transform: nil)
            ctx.addPath(path)
            ctx.setFillColor((shape.fillRGBA?.nsColor ?? shape.color.nsColor.withAlphaComponent(0.10)).cgColor)
            ctx.fillPath()
            ctx.addPath(path)
            ctx.strokePath()

        case .diamond:
            ctx.move(to: CGPoint(x: rect.midX, y: rect.minY))
            ctx.addLine(to: CGPoint(x: rect.maxX, y: rect.midY))
            ctx.addLine(to: CGPoint(x: rect.midX, y: rect.maxY))
            ctx.addLine(to: CGPoint(x: rect.minX, y: rect.midY))
            ctx.closePath()
            ctx.setFillColor((shape.fillRGBA?.nsColor ?? shape.color.nsColor.withAlphaComponent(0.08)).cgColor)
            ctx.drawPath(using: .fillStroke)

        case .ellipse:
            if let fill = shape.fillRGBA {
                ctx.setFillColor(fill.nsColor.cgColor)
                ctx.fillEllipse(in: rect)
            }
            ctx.strokeEllipse(in: rect)

        case .triangle:
            ctx.move(to: CGPoint(x: rect.midX, y: rect.minY))
            ctx.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
            ctx.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
            ctx.closePath()
            ctx.strokePath()
        }

        if let label = shape.label, !label.isEmpty {
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
            let para = NSMutableParagraphStyle()
            para.alignment = .center
            let attrs: [NSAttributedString.Key: Any] = [
                .font: NSFont.systemFont(ofSize: 13.5, weight: .semibold),
                .foregroundColor: shape.color.nsColor,
                .paragraphStyle: para,
            ]
            (label as NSString).draw(in: rect.insetBy(dx: 8, dy: max(4, (rect.height - 20) * 0.5)), withAttributes: attrs)
            NSGraphicsContext.restoreGraphicsState()
        }
        ctx.restoreGState()
    }

    static func drawTextBox(_ box: NoteTextBox, in ctx: CGContext) {
        ctx.saveGState()
        let rect = box.frame
        applyRotation(box.rotation, around: CGPoint(x: rect.midX, y: rect.midY), in: ctx)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)
        let para = NSMutableParagraphStyle()
        para.lineBreakMode = .byWordWrapping
        para.lineSpacing = 3
        let font: NSFont
        if let fn = box.fontName, let custom = NSFont(name: fn, size: CGFloat(box.fontSize)) {
            font = custom
        } else {
            font = NSFont.systemFont(ofSize: CGFloat(box.fontSize), weight: .regular)
        }
        let attrs: [NSAttributedString.Key: Any] = [
            .font: font,
            .foregroundColor: box.color.nsColor,
            .paragraphStyle: para,
        ]
        (box.text as NSString).draw(in: rect, withAttributes: attrs)
        NSGraphicsContext.restoreGraphicsState()
        ctx.restoreGState()
    }

    /// Exports either crisp Vector PDF or 2x high-DPI Flattened PDF.
    static func exportPDF(notebook: Notebook, to url: URL, mode: PDFExportMode) -> Bool {
        var mediaBox = CGRect(x: 0, y: 0, width: 794, height: 1123)
        guard let consumer = CGDataConsumer(url: url as CFURL),
              let pdfCtx = CGContext(consumer: consumer, mediaBox: &mediaBox, nil) else {
            return false
        }
        for page in notebook.pages {
            var box = CGRect(x: 0, y: 0, width: page.width, height: page.height)
            pdfCtx.beginPage(mediaBox: &box)
            if mode == .flattened, let flatImg = renderOffscreenCache(page, scale: 2.0, selection: RenderSelectionState()) {
                pdfCtx.draw(flatImg, in: box)
            } else {
                pdfCtx.saveGState()
                pdfCtx.translateBy(x: 0, y: CGFloat(page.height))
                pdfCtx.scaleBy(x: 1, y: -1)
                drawPage(page, in: pdfCtx)
                pdfCtx.restoreGState()
            }
            pdfCtx.endPage()
        }
        pdfCtx.closePDF()
        return true
    }
}
