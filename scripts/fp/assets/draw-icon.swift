// SPDX-License-Identifier: BSD-2-Clause-Patent
// Canonical, editable vector drawing for the Xiaomi Fingerprint application icon.
import Foundation
import CoreGraphics
import ImageIO
import UniformTypeIdentifiers

let destination = CommandLine.arguments[1]
let space = CGColorSpaceCreateDeviceRGB()
let c = CGContext(data: nil, width: 1024, height: 1024, bitsPerComponent: 8, bytesPerRow: 0,
                  space: space, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
c.translateBy(x: 0, y: 1024)
c.scaleBy(x: 1, y: -1)

func color(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> CGColor {
    CGColor(red: r, green: g, blue: b, alpha: a)
}
func linearGradient(_ colors: [CGColor], _ a: CGPoint, _ b: CGPoint) {
    c.drawLinearGradient(CGGradient(colorsSpace: space, colors: colors as CFArray, locations: nil)!,
                         start: a, end: b, options: [])
}

// 1. macOS squircle tile (matching Xiaomi Pen visual language)
let tile = CGPath(roundedRect: CGRect(x: 90, y: 90, width: 844, height: 844),
                  cornerWidth: 190, cornerHeight: 190, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 18), blur: 34, color: color(0.08, 0.10, 0.15, 0.20))
c.addPath(tile)
c.setFillColor(color(0.96, 0.96, 0.94))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(tile)
c.clip()
linearGradient([color(1.0, 1.0, 0.99), color(0.87, 0.90, 0.92)],
               CGPoint(x: 180, y: 90), CGPoint(x: 840, y: 950))
c.restoreGState()

c.addPath(tile)
c.setStrokeColor(color(1, 1, 1, 0.85))
c.setLineWidth(3)
c.strokePath()

// 2. Dark metallic sensor medallion in the center
let center = CGPoint(x: 512, y: 512)
let discRect = CGRect(x: 204, y: 204, width: 616, height: 616)
let disc = CGPath(ellipseIn: discRect, transform: nil)

c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 18), blur: 32, color: color(0.05, 0.08, 0.13, 0.30))
c.addPath(disc)
c.setFillColor(color(0.14, 0.18, 0.24))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(disc)
c.clip()
linearGradient([color(0.24, 0.29, 0.37), color(0.11, 0.14, 0.19), color(0.17, 0.21, 0.28)],
               CGPoint(x: 260, y: 204), CGPoint(x: 760, y: 820))
// Subtle top sheen
c.addEllipse(in: CGRect(x: 250, y: 150, width: 524, height: 290))
c.setFillColor(color(1, 1, 1, 0.07))
c.fillPath()
c.restoreGState()

// Metallic bevel ring
c.addPath(disc)
c.setStrokeColor(color(0.65, 0.72, 0.80, 0.35))
c.setLineWidth(5)
c.strokePath()

// 3. Layered vector fingerprint ridges in vibrant Xiaomi orange -> coral gradient
let ridges = CGMutablePath()
let radii: [(rx: CGFloat, ry: CGFloat, start: CGFloat, end: CGFloat)] = [
    (46,  64,  -2.55,  0.55),
    (46,  64,   1.05,  2.75),
    (92,  118, -2.85,  0.25),
    (92,  118,  0.78,  2.65),
    (138, 170, -2.95, -0.10),
    (138, 170,  0.42,  2.45),
    (184, 218, -2.75, -0.35),
    (184, 218,  0.20,  2.10),
    (226, 258, -2.45, -0.70),
    (226, 258,  0.55,  1.85),
]

for r in ridges_array() {
    ridges.addPath(r)
}

func ridges_array() -> [CGPath] {
    var result: [CGPath] = []
    // Core loop
    let core = CGMutablePath()
    core.move(to: CGPoint(x: center.x, y: center.y - 26))
    core.addCurve(to: CGPoint(x: center.x, y: center.y + 52),
                  control1: CGPoint(x: center.x + 22, y: center.y - 24),
                  control2: CGPoint(x: center.x + 14, y: center.y + 34))
    result.append(core)

    for seg in radii {
        let p = CGMutablePath()
        let steps = 40
        for i in 0...steps {
            let t = seg.start + (seg.end - seg.start) * CGFloat(i) / CGFloat(steps)
            let x = center.x + cos(t) * seg.rx
            let y = center.y + sin(t) * seg.ry + 6
            if i == 0 { p.move(to: CGPoint(x: x, y: y)) }
            else { p.addLine(to: CGPoint(x: x, y: y)) }
        }
        result.append(p)
    }
    return result
}

// Soft glow behind fingerprint ridges
c.saveGState()
c.setShadow(offset: .zero, blur: 18, color: color(1.0, 0.42, 0.14, 0.45))
c.addPath(ridges)
c.setLineCap(.round)
c.setLineJoin(.round)
c.setLineWidth(24)
c.setStrokeColor(color(1.0, 0.44, 0.14, 0.9))
c.strokePath()
c.restoreGState()

// Crisp gradient fill on stroked ridge path
let stroked = ridges.copy(strokingWithWidth: 23, lineCap: .round, lineJoin: .round, miterLimit: 4)
c.saveGState()
c.addPath(stroked)
c.clip()
linearGradient([color(1.0, 0.58, 0.24), color(1.0, 0.38, 0.12), color(0.95, 0.24, 0.16)],
               CGPoint(x: 300, y: 260), CGPoint(x: 724, y: 764))
c.restoreGState()

let image = c.makeImage()!
let url = URL(fileURLWithPath: destination)
let output = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(output, image, nil)
precondition(CGImageDestinationFinalize(output))
