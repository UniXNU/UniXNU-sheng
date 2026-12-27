// SPDX-License-Identifier: BSD-2-Clause-Patent
// Vector macOS squircle app icon generator for Xiaomi Fingerprint.app (1024x1024 PNG).
import Foundation
import CoreGraphics
import ImageIO
import UniformTypeIdentifiers

let destination = CommandLine.arguments[1]
let space = CGColorSpaceCreateDeviceRGB()
let c = CGContext(data: nil, width: 1024, height: 1024, bitsPerComponent: 8, bytesPerRow: 0, space: space, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
c.translateBy(x: 0, y: 1024)
c.scaleBy(x: 1, y: -1)

func col(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> CGColor {
    CGColor(red: r, green: g, blue: b, alpha: a)
}
func linear(_ colors: [CGColor], _ a: CGPoint, _ b: CGPoint) {
    c.drawLinearGradient(CGGradient(colorsSpace: space, colors: colors as CFArray, locations: nil)!, start: a, end: b, options: [.drawsBeforeStartLocation, .drawsAfterEndLocation])
}
func radial(_ colors: [CGColor], _ center: CGPoint, _ r0: CGFloat, _ r1: CGFloat) {
    c.drawRadialGradient(CGGradient(colorsSpace: space, colors: colors as CFArray, locations: nil)!, startCenter: center, startRadius: r0, endCenter: center, endRadius: r1, options: [.drawsAfterEndLocation])
}

// Clean pearl-white macOS Touch ID style squircle tile
let tile = CGPath(roundedRect: CGRect(x: 90, y: 90, width: 844, height: 844), cornerWidth: 190, cornerHeight: 190, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 18), blur: 34, color: col(0.10, 0.06, 0.12, 0.20))
c.addPath(tile)
c.setFillColor(col(0.99, 0.99, 0.99))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(tile)
c.clip()
linear([col(1.0, 0.995, 0.995), col(0.93, 0.94, 0.96)], CGPoint(x: 512, y: 90), CGPoint(x: 512, y: 934))
// Soft rose ambient halo behind fingerprint ridges
radial([col(0.98, 0.24, 0.36, 0.14), col(0.98, 0.24, 0.36, 0.0)], CGPoint(x: 512, y: 512), 40, 340)
c.restoreGState()

c.addPath(tile)
c.setStrokeColor(col(1, 1, 1, 0.9))
c.setLineWidth(3)
c.strokePath()

// Build crisp concentric fingerprint ridges into a path so we can paint with a rich crimson-coral gradient
let ridges = CGMutablePath()
let cx: CGFloat = 512
let cy: CGFloat = 516

func addOvalArc(rx: CGFloat, ry: CGFloat, startDeg: CGFloat, endDeg: CGFloat) {
    let steps = 48
    for i in 0...steps {
        let t = CGFloat(i) / CGFloat(steps)
        let deg = startDeg + (endDeg - startDeg) * t
        let rad = deg * .pi / 180.0
        let pt = CGPoint(x: cx + cos(rad) * rx, y: cy + sin(rad) * ry)
        if i == 0 {
            ridges.move(to: pt)
        } else {
            ridges.addLine(to: pt)
        }
    }
}

// Inner core whorl
addOvalArc(rx: 34, ry: 52, startDeg: -155, endDeg: 95)
// Ring 2
addOvalArc(rx: 78, ry: 106, startDeg: -175, endDeg: 40)
addOvalArc(rx: 78, ry: 106, startDeg: 78, endDeg: 162)
// Ring 3
addOvalArc(rx: 124, ry: 162, startDeg: -200, endDeg: -15)
addOvalArc(rx: 124, ry: 162, startDeg: 18, endDeg: 138)
// Ring 4
addOvalArc(rx: 170, ry: 218, startDeg: -215, endDeg: -58)
addOvalArc(rx: 170, ry: 218, startDeg: -26, endDeg: 85)
addOvalArc(rx: 170, ry: 218, startDeg: 112, endDeg: 150)
// Ring 5
addOvalArc(rx: 216, ry: 272, startDeg: -205, endDeg: -115)
addOvalArc(rx: 216, ry: 272, startDeg: -82, endDeg: 26)
addOvalArc(rx: 216, ry: 272, startDeg: 58, endDeg: 122)
// Ring 6 (outer crown & sides)
addOvalArc(rx: 262, ry: 320, startDeg: -165, endDeg: -22)
addOvalArc(rx: 262, ry: 320, startDeg: 8, endDeg: 68)

// Stroke ridges with smooth round caps and crimson-to-rose gradient
let stroked = ridges.copy(strokingWithWidth: 26, lineCap: .round, lineJoin: .round, miterLimit: 4)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 6), blur: 12, color: col(0.86, 0.14, 0.28, 0.22))
c.addPath(stroked)
c.setFillColor(col(0.92, 0.18, 0.34))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(stroked)
c.clip()
linear([col(1.0, 0.34, 0.42), col(0.90, 0.14, 0.32), col(0.74, 0.10, 0.28)], CGPoint(x: 240, y: 180), CGPoint(x: 780, y: 840))
c.restoreGState()

let image = c.makeImage()!
let url = URL(fileURLWithPath: destination)
let output = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(output, image, nil)
precondition(CGImageDestinationFinalize(output))
