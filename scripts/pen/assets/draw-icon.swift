// SPDX-License-Identifier: BSD-2-Clause-Patent
// Canonical, editable vector drawing for the Xiaomi Pen application icon.
import Foundation
import CoreGraphics
import ImageIO
import UniformTypeIdentifiers
let destination = CommandLine.arguments[1]
let space = CGColorSpaceCreateDeviceRGB()
let c = CGContext(data:nil,width:1024,height:1024,bitsPerComponent:8,bytesPerRow:0,space:space,bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue)!
c.translateBy(x:0,y:1024);c.scaleBy(x:1,y:-1)
func color(_ r:CGFloat,_ g:CGFloat,_ b:CGFloat,_ a:CGFloat=1)->CGColor {CGColor(red:r,green:g,blue:b,alpha:a)}
func gradient(_ colors:[CGColor],_ a:CGPoint,_ b:CGPoint) {c.drawLinearGradient(CGGradient(colorsSpace:space,colors:colors as CFArray,locations:nil)!,start:a,end:b,options:[])}
let tile=CGPath(roundedRect:CGRect(x:90,y:90,width:844,height:844),cornerWidth:190,cornerHeight:190,transform:nil)
c.saveGState();c.setShadow(offset:CGSize(width:0,height:18),blur:34,color:color(0.08,0.10,0.15,0.19));c.addPath(tile);c.setFillColor(color(0.96,0.96,0.94));c.fillPath();c.restoreGState()
c.saveGState();c.addPath(tile);c.clip();gradient([color(1,1,0.99),color(0.87,0.90,0.91)],CGPoint(x:200,y:100),CGPoint(x:820,y:960));c.restoreGState()
c.addPath(tile);c.setStrokeColor(color(1,1,1,0.8));c.setLineWidth(3);c.strokePath()
let ink=CGMutablePath();ink.move(to:CGPoint(x:254,y:714));ink.addCurve(to:CGPoint(x:696,y:731),control1:CGPoint(x:468,y:810),control2:CGPoint(x:515,y:552))
c.addPath(ink);c.setLineCap(.round);c.setLineWidth(62);c.setStrokeColor(color(1,0.40,0.12));c.strokePath()
c.saveGState();c.translateBy(x:362,y:675);c.rotate(by:.pi/4)
let body=CGPath(roundedRect:CGRect(x:-48,y:-526,width:96,height:442),cornerWidth:46,cornerHeight:46,transform:nil)
c.saveGState();c.setShadow(offset:CGSize(width:15,height:12),blur:22,color:color(0.03,0.06,0.09,0.26));c.addPath(body);c.setFillColor(color(0.16,0.20,0.25));c.fillPath();c.restoreGState()
c.saveGState();c.addPath(body);c.clip();gradient([color(0.38,0.44,0.51),color(0.12,0.16,0.22),color(0.23,0.28,0.35)],CGPoint(x:-48,y:0),CGPoint(x:48,y:0));c.restoreGState()
let tip=CGMutablePath();tip.move(to:CGPoint(x:-43,y:-91));tip.addLine(to:CGPoint(x:43,y:-91));tip.addLine(to:CGPoint(x:11,y:-12));tip.addQuadCurve(to:CGPoint(x:-11,y:-12),control:CGPoint(x:0,y:9));tip.closeSubpath();c.addPath(tip);c.setFillColor(color(0.75,0.79,0.82));c.fillPath()
let nib=CGMutablePath();nib.move(to:CGPoint(x:-12,y:-16));nib.addLine(to:CGPoint(x:12,y:-16));nib.addLine(to:CGPoint(x:0,y:10));nib.closeSubpath();c.addPath(nib);c.setFillColor(color(0.15,0.19,0.24));c.fillPath()
for y in [-295,-370] {let button=CGPath(roundedRect:CGRect(x:6,y:y,width:21,height:52),cornerWidth:10,cornerHeight:10,transform:nil);c.addPath(button);c.setFillColor(color(0.64,0.70,0.76));c.fillPath()}
c.addEllipse(in:CGRect(x:-11,y:-493,width:22,height:22));c.setFillColor(color(1,0.43,0.16));c.fillPath();c.restoreGState()
let image=c.makeImage()!;let url=URL(fileURLWithPath:destination)
let output=CGImageDestinationCreateWithURL(url as CFURL,UTType.png.identifier as CFString,1,nil)!
CGImageDestinationAddImage(output,image,nil);precondition(CGImageDestinationFinalize(output))
