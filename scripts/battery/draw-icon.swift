// SPDX-License-Identifier: BSD-2-Clause-Patent
// Renders a crisp 1024x1024 HyperCharge squircle icon for Xiaomi Battery.app.
import AppKit
import Foundation

guard CommandLine.arguments.count == 2 else {
    fputs("usage: draw-icon.swift <out.png>\n", stderr)
    exit(1)
}
let outURL = URL(fileURLWithPath: CommandLine.arguments[1])
let size = 1024
guard let rep = NSBitmapImageRep(
    bitmapDataPlanes: nil,
    pixelsWide: size, pixelsHigh: size,
    bitsPerSample: 8, samplesPerPixel: 4,
    hasAlpha: true, isPlanar: false,
    colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0
) else { exit(1) }

NSGraphicsContext.saveGraphicsState()
guard let ctx = NSGraphicsContext(bitmapImageRep: rep) else { exit(1) }
NSGraphicsContext.current = ctx
let cg = ctx.cgContext

let rect = CGRect(x: 56, y: 56, width: 912, height: 912)
let squircle = CGPath(roundedRect: rect, cornerWidth: 210, cornerHeight: 210, transform: nil)
cg.saveGState()
cg.addPath(squircle)
cg.clip()

let cs = CGColorSpaceCreateDeviceRGB()
let bgColors = [
    CGColor(colorSpace: cs, components: [0.05, 0.72, 0.42, 1.0])!,
    CGColor(colorSpace: cs, components: [0.02, 0.44, 0.28, 1.0])!,
    CGColor(colorSpace: cs, components: [0.01, 0.24, 0.17, 1.0])!,
] as CFArray
if let grad = CGGradient(colorsSpace: cs, colors: bgColors, locations: [0.0, 0.55, 1.0]) {
    cg.drawLinearGradient(grad, start: CGPoint(x: 512, y: 968), end: CGPoint(x: 512, y: 56), options: [])
}
cg.restoreGState()

// Subtle glass rim
cg.setStrokeColor(CGColor(colorSpace: cs, components: [1, 1, 1, 0.22])!)
cg.setLineWidth(12)
cg.addPath(squircle)
cg.strokePath()

// Battery body
let bodyRect = CGRect(x: 205, y: 318, width: 560, height: 388)
let bodyPath = CGPath(roundedRect: bodyRect, cornerWidth: 72, cornerHeight: 72, transform: nil)
cg.setFillColor(CGColor(colorSpace: cs, components: [1, 1, 1, 0.14])!)
cg.addPath(bodyPath)
cg.fillPath()
cg.setStrokeColor(CGColor(colorSpace: cs, components: [1, 1, 1, 0.94])!)
cg.setLineWidth(34)
cg.addPath(bodyPath)
cg.strokePath()

// Battery cap
let capRect = CGRect(x: 785, y: 422, width: 48, height: 180)
let capPath = CGPath(roundedRect: capRect, cornerWidth: 24, cornerHeight: 24, transform: nil)
cg.setFillColor(CGColor(colorSpace: cs, components: [1, 1, 1, 0.92])!)
cg.addPath(capPath)
cg.fillPath()

// Glowing fill bars inside battery
let fillRect = CGRect(x: 248, y: 360, width: 390, height: 304)
let fillPath = CGPath(roundedRect: fillRect, cornerWidth: 40, cornerHeight: 40, transform: nil)
let fillColors = [
    CGColor(colorSpace: cs, components: [0.55, 1.0, 0.72, 0.95])!,
    CGColor(colorSpace: cs, components: [0.16, 0.90, 0.50, 0.95])!,
] as CFArray
cg.saveGState()
cg.addPath(fillPath)
cg.clip()
if let fgrad = CGGradient(colorsSpace: cs, colors: fillColors, locations: [0.0, 1.0]) {
    cg.drawLinearGradient(fgrad, start: CGPoint(x: 248, y: 664), end: CGPoint(x: 638, y: 360), options: [])
}
cg.restoreGState()

// HyperCharge lightning bolt
let bolt = CGMutablePath()
bolt.move(to: CGPoint(x: 528, y: 676))
bolt.addLine(to: CGPoint(x: 382, y: 492))
bolt.addLine(to: CGPoint(x: 478, y: 492))
bolt.addLine(to: CGPoint(x: 444, y: 348))
bolt.addLine(to: CGPoint(x: 604, y: 532))
bolt.addLine(to: CGPoint(x: 506, y: 532))
bolt.closeSubpath()
cg.setFillColor(CGColor(colorSpace: cs, components: [1.0, 0.96, 0.35, 1.0])!)
cg.addPath(bolt)
cg.fillPath()

NSGraphicsContext.restoreGraphicsState()
guard let png = rep.representation(using: .png, properties: [:]) else { exit(1) }
try png.write(to: outURL)
