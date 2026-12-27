// SPDX-License-Identifier: BSD-2-Clause-Patent
// Vector macOS squircle app icon generator for Camera.app (1024x1024 PNG).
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

// Base macOS silver-platinum squircle tile
let tile = CGPath(roundedRect: CGRect(x: 90, y: 90, width: 844, height: 844), cornerWidth: 190, cornerHeight: 190, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 18), blur: 34, color: col(0.05, 0.08, 0.14, 0.24))
c.addPath(tile)
c.setFillColor(col(0.92, 0.94, 0.96))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(tile)
c.clip()
linear([col(0.96, 0.97, 0.99), col(0.79, 0.83, 0.88)], CGPoint(x: 512, y: 90), CGPoint(x: 512, y: 934))
c.restoreGState()

c.addPath(tile)
c.setStrokeColor(col(1, 1, 1, 0.85))
c.setLineWidth(3)
c.strokePath()

// Camera top viewfinder hump
let hump = CGMutablePath()
hump.move(to: CGPoint(x: 346, y: 318))
hump.addLine(to: CGPoint(x: 394, y: 248))
hump.addQuadCurve(to: CGPoint(x: 422, y: 238), control: CGPoint(x: 404, y: 238))
hump.addLine(to: CGPoint(x: 602, y: 238))
hump.addQuadCurve(to: CGPoint(x: 630, y: 248), control: CGPoint(x: 620, y: 238))
hump.addLine(to: CGPoint(x: 678, y: 318))
hump.closeSubpath()

// Shutter button on top-left
let shutter = CGPath(roundedRect: CGRect(x: 244, y: 274, width: 76, height: 34), cornerWidth: 14, cornerHeight: 14, transform: nil)
c.addPath(shutter)
c.setFillColor(col(0.28, 0.31, 0.36))
c.fillPath()

// Camera body
let body = CGPath(roundedRect: CGRect(x: 196, y: 306, width: 632, height: 446), cornerWidth: 74, cornerHeight: 74, transform: nil)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 16), blur: 28, color: col(0.04, 0.06, 0.12, 0.34))
c.addPath(hump)
c.addPath(body)
c.setFillColor(col(0.16, 0.18, 0.22))
c.fillPath()
c.restoreGState()

c.saveGState()
c.addPath(hump)
c.addPath(body)
c.clip()
linear([col(0.28, 0.31, 0.37), col(0.14, 0.16, 0.20), col(0.10, 0.12, 0.15)], CGPoint(x: 512, y: 238), CGPoint(x: 512, y: 752))
// Subtle metallic band across camera mid-body
c.setFillColor(col(1, 1, 1, 0.05))
c.fill(CGRect(x: 196, y: 386, width: 632, height: 280))
c.restoreGState()

// Warm amber flash dot + green camera privacy LED dot
c.setFillColor(col(0.99, 0.78, 0.26))
c.fillEllipse(in: CGRect(x: 726, y: 356, width: 40, height: 40))
c.setFillColor(col(0.20, 0.86, 0.44))
c.fillEllipse(in: CGRect(x: 246, y: 364, width: 22, height: 22))

// Outer chrome lens barrel
let center = CGPoint(x: 512, y: 534)
c.saveGState()
c.setShadow(offset: CGSize(width: 0, height: 10), blur: 20, color: col(0, 0, 0, 0.45))
c.setFillColor(col(0.80, 0.83, 0.88))
c.fillEllipse(in: CGRect(x: center.x - 166, y: center.y - 166, width: 332, height: 332))
c.restoreGState()

c.saveGState()
c.addEllipse(in: CGRect(x: center.x - 166, y: center.y - 166, width: 332, height: 332))
c.clip()
linear([col(0.92, 0.94, 0.97), col(0.48, 0.52, 0.58), col(0.76, 0.79, 0.84)], CGPoint(x: 346, y: 368), CGPoint(x: 678, y: 700))
c.restoreGState()

// Inner anodized lens ring
c.setFillColor(col(0.08, 0.09, 0.12))
c.fillEllipse(in: CGRect(x: center.x - 140, y: center.y - 140, width: 280, height: 280))

// Deep sapphire optical glass element
c.saveGState()
c.addEllipse(in: CGRect(x: center.x - 114, y: center.y - 114, width: 228, height: 228))
c.clip()
radial([col(0.18, 0.44, 0.86), col(0.08, 0.16, 0.38), col(0.03, 0.05, 0.11)], CGPoint(x: center.x - 24, y: center.y - 24), 8, 130)
c.restoreGState()

// Inner aperture pupil & teal/violet optical coating glints
c.setFillColor(col(0.02, 0.04, 0.09))
c.fillEllipse(in: CGRect(x: center.x - 52, y: center.y - 52, width: 104, height: 104))
c.setFillColor(col(0.32, 0.78, 0.98, 0.55))
c.fillEllipse(in: CGRect(x: center.x - 74, y: center.y - 76, width: 46, height: 46))
c.setFillColor(col(1, 1, 1, 0.88))
c.fillEllipse(in: CGRect(x: center.x - 62, y: center.y - 66, width: 22, height: 22))
c.setFillColor(col(0.62, 0.40, 0.96, 0.48))
c.fillEllipse(in: CGRect(x: center.x + 28, y: center.y + 32, width: 32, height: 32))

let image = c.makeImage()!
let url = URL(fileURLWithPath: destination)
let output = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(output, image, nil)
precondition(CGImageDestinationFinalize(output))
