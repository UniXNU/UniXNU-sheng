// SPDX-License-Identifier: BSD-2-Clause-Patent
// Vector macOS squircle app icon generator for Focus Notes.app (1024x1024 PNG).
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

// Warm golden-amber to coral macOS squircle cover tile
let tile = CGPath(roundedRect: CGRect(x: 90, y: 90, width: 844, height: 844), cornerWidth: 190, cornerHeight: 190, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 18), blur: 34, color: col(0.28, 0.14, 0.04, 0.28))
c.addPath(tile)
c.setFillColor(col(0.98, 0.66, 0.16))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(tile)
c.clip()
linear([col(1.0, 0.80, 0.24), col(0.96, 0.52, 0.16), col(0.88, 0.30, 0.22)], CGPoint(x: 200, y: 90), CGPoint(x: 840, y: 934))
c.restoreGState()

c.addPath(tile)
c.setStrokeColor(col(1, 1, 1, 0.45))
c.setLineWidth(3)
c.strokePath()

// Crisp ivory notebook page card
let pageRect = CGRect(x: 222, y: 204, width: 580, height: 632)
let page = CGPath(roundedRect: pageRect, cornerWidth: 56, cornerHeight: 56, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 16), blur: 28, color: col(0.22, 0.08, 0.02, 0.30))
c.addPath(page)
c.setFillColor(col(0.995, 0.99, 0.975))
c.fillPath()
c.restoreGState()

// Ruled lines & red margin inside notebook page
c.saveGState()
c.addPath(page)
c.clip()
c.setStrokeColor(col(0.25, 0.50, 0.86, 0.28))
c.setLineWidth(4)
for y in stride(from: 330, through: 740, by: 78) {
    c.move(to: CGPoint(x: 222, y: CGFloat(y)))
    c.addLine(to: CGPoint(x: 802, y: CGFloat(y)))
}
c.strokePath()

c.setStrokeColor(col(0.92, 0.30, 0.34, 0.42))
c.setLineWidth(4.5)
c.move(to: CGPoint(x: 320, y: 204))
c.addLine(to: CGPoint(x: 320, y: 836))
c.strokePath()

// Bookmark ribbon at top-right of page
let ribbon = CGMutablePath()
ribbon.move(to: CGPoint(x: 686, y: 204))
ribbon.addLine(to: CGPoint(x: 748, y: 204))
ribbon.addLine(to: CGPoint(x: 748, y: 344))
ribbon.addLine(to: CGPoint(x: 717, y: 312))
ribbon.addLine(to: CGPoint(x: 686, y: 344))
ribbon.closeSubpath()
c.addPath(ribbon)
c.setFillColor(col(0.92, 0.22, 0.28))
c.fillPath()

// Flowing blue handwritten ink wave on the notebook page
let wave = CGMutablePath()
wave.move(to: CGPoint(x: 354, y: 650))
wave.addCurve(to: CGPoint(x: 560, y: 590), control1: CGPoint(x: 420, y: 540), control2: CGPoint(x: 492, y: 690))
wave.addCurve(to: CGPoint(x: 676, y: 626), control1: CGPoint(x: 604, y: 530), control2: CGPoint(x: 644, y: 646))
c.addPath(wave)
c.setLineCap(.round)
c.setLineWidth(26)
c.setStrokeColor(col(0.14, 0.42, 0.94))
c.strokePath()
c.restoreGState()

// Angled sleek Focus Pen nib resting over the ink stroke
c.saveGState()
c.translateBy(x: 576, y: 572)
c.rotate(by: .pi / 4.2)
let barrel = CGPath(roundedRect: CGRect(x: -34, y: -350, width: 68, height: 280), cornerWidth: 32, cornerHeight: 32, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 12, height: 14), blur: 20, color: col(0.05, 0.08, 0.16, 0.34))
c.addPath(barrel)
c.setFillColor(col(0.14, 0.18, 0.26))
c.fillPath()
c.restoreGState()
c.saveGState()
c.addPath(barrel)
c.clip()
linear([col(0.32, 0.38, 0.48), col(0.12, 0.15, 0.22)], CGPoint(x: -34, y: 0), CGPoint(x: 34, y: 0))
c.restoreGState()

let cone = CGMutablePath()
cone.move(to: CGPoint(x: -31, y: -74))
cone.addLine(to: CGPoint(x: 31, y: -74))
cone.addLine(to: CGPoint(x: 8, y: -8))
cone.addLine(to: CGPoint(x: -8, y: -8))
cone.closeSubpath()
c.addPath(cone)
c.setFillColor(col(0.84, 0.87, 0.91))
c.fillPath()

let tip = CGMutablePath()
tip.move(to: CGPoint(x: -9, y: -12))
tip.addLine(to: CGPoint(x: 9, y: -12))
tip.addLine(to: CGPoint(x: 0, y: 12))
tip.closeSubpath()
c.addPath(tip)
c.setFillColor(col(0.14, 0.42, 0.94))
c.fillPath()
c.restoreGState()

let image = c.makeImage()!
let url = URL(fileURLWithPath: destination)
let output = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(output, image, nil)
precondition(CGImageDestinationFinalize(output))
