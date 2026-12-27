// SPDX-License-Identifier: BSD-2-Clause-Patent
// Vector macOS squircle app icon generator for Touch Keyboard.app (1024x1024 PNG).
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

// Vibrant macOS indigo-to-azure squircle tile
let tile = CGPath(roundedRect: CGRect(x: 90, y: 90, width: 844, height: 844), cornerWidth: 190, cornerHeight: 190, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 18), blur: 34, color: col(0.05, 0.12, 0.30, 0.28))
c.addPath(tile)
c.setFillColor(col(0.14, 0.42, 0.94))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(tile)
c.clip()
linear([col(0.18, 0.62, 0.99), col(0.15, 0.36, 0.92), col(0.24, 0.18, 0.72)], CGPoint(x: 200, y: 90), CGPoint(x: 840, y: 934))
c.restoreGState()

c.addPath(tile)
c.setStrokeColor(col(1, 1, 1, 0.35))
c.setLineWidth(3)
c.strokePath()

// Frosted keyboard deck tray
let deck = CGPath(roundedRect: CGRect(x: 176, y: 278, width: 672, height: 468), cornerWidth: 64, cornerHeight: 64, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 16), blur: 26, color: col(0.04, 0.08, 0.24, 0.34))
c.addPath(deck)
c.setFillColor(col(1, 1, 1, 0.20))
c.fillPath()
c.restoreGState()
c.addPath(deck)
c.setStrokeColor(col(1, 1, 1, 0.42))
c.setLineWidth(3)
c.strokePath()

// Helper to draw tactile white/tinted keycap with subtle bottom shadow
func drawKey(_ rect: CGRect, fill: CGColor, radius: CGFloat = 22) {
    let p = CGPath(roundedRect: rect, cornerWidth: radius, cornerHeight: radius, transform: nil)
    c.saveGState()
    c.setShadow(offset: CGSize(width: 0, height: 6), blur: 10, color: col(0.05, 0.10, 0.28, 0.24))
    c.addPath(p)
    c.setFillColor(fill)
    c.fillPath()
    c.restoreGState()
}

let keyWhite = col(0.98, 0.99, 1.0, 0.96)
let keySoft = col(0.86, 0.93, 1.0, 0.88)

// Row 1: 6 keys
for i in 0..<6 {
    let x = 216 + CGFloat(i) * 102
    drawKey(CGRect(x: x, y: 326, width: 82, height: 80), fill: keyWhite)
}
// Row 2: 5 centered keys + accent return pill
for i in 0..<5 {
    let x = 242 + CGFloat(i) * 100
    drawKey(CGRect(x: x, y: 428, width: 80, height: 80), fill: keyWhite)
}
drawKey(CGRect(x: 742, y: 428, width: 66, height: 80), fill: col(0.32, 0.86, 0.98, 0.95))

// Row 3: shift + 4 keys + backspace
drawKey(CGRect(x: 216, y: 530, width: 106, height: 78), fill: keySoft)
for i in 0..<4 {
    let x = 342 + CGFloat(i) * 92
    drawKey(CGRect(x: x, y: 530, width: 74, height: 78), fill: keyWhite)
}
drawKey(CGRect(x: 710, y: 530, width: 98, height: 78), fill: keySoft)

// Row 4: globe language switch key + wide spacebar + dismiss key
drawKey(CGRect(x: 216, y: 630, width: 112, height: 76), fill: col(0.99, 0.84, 0.28, 0.96))
drawKey(CGRect(x: 348, y: 630, width: 342, height: 76), fill: keyWhite, radius: 24)
drawKey(CGRect(x: 710, y: 630, width: 98, height: 76), fill: keySoft)

// Minimal globe emblem inside language key
let gx: CGFloat = 272
let gy: CGFloat = 668
c.setStrokeColor(col(0.14, 0.22, 0.42, 0.92))
c.setLineWidth(5)
c.strokeEllipse(in: CGRect(x: gx - 21, y: gy - 21, width: 42, height: 42))
c.strokeEllipse(in: CGRect(x: gx - 10, y: gy - 21, width: 20, height: 42))
c.move(to: CGPoint(x: gx - 21, y: gy))
c.addLine(to: CGPoint(x: gx + 21, y: gy))
c.strokePath()

// Subtle 4-point sparkle in top-right representing Writing Tools
let sx: CGFloat = 784
let sy: CGFloat = 210
let star = CGMutablePath()
star.move(to: CGPoint(x: sx, y: sy - 42))
star.addQuadCurve(to: CGPoint(x: sx + 42, y: sy), control: CGPoint(x: sx + 8, y: sy - 8))
star.addQuadCurve(to: CGPoint(x: sx, y: sy + 42), control: CGPoint(x: sx + 8, y: sy + 8))
star.addQuadCurve(to: CGPoint(x: sx - 42, y: sy), control: CGPoint(x: sx - 8, y: sy + 8))
star.addQuadCurve(to: CGPoint(x: sx, y: sy - 42), control: CGPoint(x: sx - 8, y: sy - 8))
star.closeSubpath()
c.addPath(star)
c.setFillColor(col(1, 0.96, 0.72, 0.95))
c.fillPath()

let image = c.makeImage()!
let url = URL(fileURLWithPath: destination)
let output = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(output, image, nil)
precondition(CGImageDestinationFinalize(output))
