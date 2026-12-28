// SPDX-License-Identifier: BSD-2-Clause-Patent
// Non-Activating 1:1 iPadOS 26/27 Liquid Glass Virtual Keyboard Panel,
// Floating Mini Mode, Adaptive Light/Dark Appearance, Carbon TIS Globe Picker,
// Extended Variant Bubble, and Optional Edge Trigger Capsule.
//
// STRICT VISUAL RULE: 100% macOS native SF Symbols — ZERO Emoji characters.

import AppKit
import Combine
import CoreGraphics
import Foundation
import QuartzCore
import SwiftUI

/// Lightweight stdout telemetry logger (flushed immediately into /tmp/opd-touch-ui.log).
func opdKbdPerfLog(_ msg: String) {
    let ts = String(format: "%.3f", CACurrentMediaTime())
    fputs("[\(ts)] \(msg)\n", stdout)
    fflush(stdout)
}

// -----------------------------------------------------------------------------
// Stage 1 (P0): Zero-Allocation Pre-Warmed CoreGraphics Variants Bar
// Replaces destructive NSHostingView(.glassEffect) recreation on every 40 pt scrub!
// -----------------------------------------------------------------------------
final class OPDVariantsBarView: NSView {
    var variants: [OPDKeyVariant] = [] { didSet { needsDisplay = true } }
    var selectedIndex: Int = 0 { didSet { if oldValue != selectedIndex { needsDisplay = true } } }
    var isDark: Bool = true { didSet { if oldValue != isDark { needsDisplay = true } } }

    override var isFlipped: Bool { true }
    override var isOpaque: Bool { false }

    override func draw(_ dirtyRect: NSRect) {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }
        ctx.setAllowsAntialiasing(true)
        ctx.setShouldAntialias(true)
        ctx.setShouldSmoothFonts(true)

        let card = bounds.insetBy(dx: 4, dy: 4)
        let bgPath = NSBezierPath(roundedRect: card, xRadius: 14, yRadius: 14)
        (isDark ? NSColor(calibratedWhite: 0.16, alpha: 0.94) : NSColor(calibratedWhite: 0.97, alpha: 0.96)).setFill()
        bgPath.fill()
        (isDark ? NSColor.white.withAlphaComponent(0.24) : NSColor.black.withAlphaComponent(0.14)).setStroke()
        bgPath.lineWidth = 0.8
        bgPath.stroke()

        let cellW: CGFloat = 38.0
        let cellH: CGFloat = card.height - 10.0
        let startX: CGFloat = card.minX + 6.0
        let cellY: CGFloat = card.minY + 5.0
        let font = NSFont.systemFont(ofSize: 20, weight: .medium)

        for (idx, v) in variants.enumerated() {
            let r = NSRect(x: startX + CGFloat(idx) * cellW, y: cellY, width: cellW - 2, height: cellH)
            let isSel = (idx == selectedIndex)
            if isSel {
                let sp = NSBezierPath(roundedRect: r, xRadius: 9, yRadius: 9)
                NSColor(calibratedRed: 0.04, green: 0.52, blue: 1.0, alpha: 0.96).setFill()
                sp.fill()
            }
            let fg: NSColor = isSel ? .white : (isDark ? .white : NSColor(calibratedWhite: 0.1, alpha: 0.96))
            let attrs: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: fg]
            let label = v.display as NSString
            let sz = label.size(withAttributes: attrs)
            label.draw(at: NSPoint(x: round(r.midX - sz.width * 0.5), y: round(r.midY - sz.height * 0.5)), withAttributes: attrs)
        }
    }
}

// -----------------------------------------------------------------------------
// Ultra-Fast GPU-Composited Key Callout Overlay (iPadOS Magnified Preview)
// - Layer-hosting root NSView (0 backing store on full overlay panel!)
// - Single reused GPU CALayer with explicit shadowPath (NO CPU NSShadow blur!)
// - Cached glyph CGImages + fixed-frame overlay panel (0 _windowMoved IPC per tap!)
// -----------------------------------------------------------------------------
@MainActor
final class OPDKeyCalloutOverlayView: NSView {
    private static let noImplicitActions: [String: CAAction] = [
        "position": NSNull(),
        "bounds": NSNull(),
        "contents": NSNull(),
        "contentsScale": NSNull(),
        "hidden": NSNull(),
        "shadowColor": NSNull(),
        "shadowOpacity": NSNull(),
        "shadowPath": NSNull(),
    ]
    private static let nativeBgraBitmapInfo: UInt32 =
        CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue

    private let rootLayer = CALayer()
    private let bubbleLayer = CALayer()
    private var glyphCache: [String: CGImage] = [:]
    private var lastIsDark: Bool?

    override var isFlipped: Bool { false }
    override var isOpaque: Bool { false }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        rootLayer.actions = Self.noImplicitActions
        rootLayer.backgroundColor = nil
        rootLayer.isOpaque = false
        layer = rootLayer
        wantsLayer = true

        bubbleLayer.actions = Self.noImplicitActions
        bubbleLayer.isHidden = true
        bubbleLayer.contentsGravity = .resize
        bubbleLayer.shadowColor = CGColor(gray: 0.0, alpha: 1.0)
        bubbleLayer.shadowOffset = CGSize(width: 0, height: -2.0)
        bubbleLayer.shadowRadius = 6.0
        rootLayer.addSublayer(bubbleLayer)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    func setDark(_ isDark: Bool) {
        guard lastIsDark != isDark else { return }
        lastIsDark = isDark
        glyphCache.removeAll(keepingCapacity: true)
    }

    func show(text: String, isFlick: Bool, isDark: Bool, localRect: NSRect) {
        setDark(isDark)
        let scale = max(1.0, window?.backingScaleFactor ?? 2.0)
        let cardRect = NSRect(x: 5, y: 5, width: max(1, localRect.width - 10), height: max(1, localRect.height - 10))
        let img = cachedBubbleImage(text: text, isFlick: isFlick, isDark: isDark, size: localRect.size, cardRect: cardRect, scale: scale)

        // Update directly without CATransaction.begin()/commit() so callout + key highlight
        // coalesce into the RunLoop's single vsync-aligned CA commit!
        bubbleLayer.frame = localRect
        bubbleLayer.contentsScale = scale
        if (bubbleLayer.contents as AnyObject?) !== (img as AnyObject?) {
            bubbleLayer.contents = img
        }
        bubbleLayer.shadowOpacity = isDark ? 0.45 : 0.24
        bubbleLayer.shadowPath = CGPath(roundedRect: cardRect, cornerWidth: 12.0, cornerHeight: 12.0, transform: nil)
        if bubbleLayer.isHidden { bubbleLayer.isHidden = false }
    }

    func hide() {
        guard !bubbleLayer.isHidden else { return }
        bubbleLayer.isHidden = true
    }

    private func cachedBubbleImage(
        text: String,
        isFlick: Bool,
        isDark: Bool,
        size: NSSize,
        cardRect: NSRect,
        scale: CGFloat
    ) -> CGImage? {
        let key = "\(text)|\(isFlick ? 1 : 0)|\(isDark ? 1 : 0)|\(Int(round(size.width)))x\(Int(round(size.height)))@\(Int((scale * 10).rounded()))"
        if let hit = glyphCache[key] { return hit }
        let pxW = max(1, Int(round(size.width * scale)))
        let pxH = max(1, Int(round(size.height * scale)))
        guard let cs = CGColorSpace(name: CGColorSpace.sRGB),
              let ctx = CGContext(
                data: nil,
                width: pxW,
                height: pxH,
                bitsPerComponent: 8,
                bytesPerRow: 0,
                space: cs,
                bitmapInfo: Self.nativeBgraBitmapInfo
              ) else { return nil }

        ctx.scaleBy(x: scale, y: scale)
        ctx.translateBy(x: 0, y: size.height)
        ctx.scaleBy(x: 1.0, y: -1.0)
        ctx.setAllowsAntialiasing(true)
        ctx.setShouldAntialias(true)
        ctx.setShouldSmoothFonts(true)

        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: ctx, flipped: true)

        let corner: CGFloat = 12.0
        let path = NSBezierPath(roundedRect: cardRect, xRadius: corner, yRadius: corner)
        let fill: NSColor
        if isFlick {
            fill = NSColor(calibratedRed: 0.04, green: 0.52, blue: 1.0, alpha: 0.96)
        } else if isDark {
            fill = NSColor(calibratedWhite: 0.24, alpha: 0.97)
        } else {
            fill = NSColor(calibratedWhite: 0.99, alpha: 0.98)
        }
        fill.setFill()
        path.fill()

        let rim = isFlick
            ? NSColor.white.withAlphaComponent(0.45)
            : (isDark ? NSColor.white.withAlphaComponent(0.32) : NSColor.black.withAlphaComponent(0.14))
        rim.setStroke()
        path.lineWidth = 0.8
        path.stroke()

        let fg: NSColor = (isFlick || isDark) ? .white : NSColor(calibratedWhite: 0.08, alpha: 0.98)
        let fontSize: CGFloat = text.count > 1 ? 20.0 : 28.0
        let font = NSFont.systemFont(ofSize: fontSize, weight: isFlick ? .semibold : .regular)
        let attrs: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: fg]
        let sz = (text as NSString).size(withAttributes: attrs)
        let pt = NSPoint(x: round(cardRect.midX - sz.width * 0.5), y: round(cardRect.midY - sz.height * 0.5))
        (text as NSString).draw(at: pt, withAttributes: attrs)

        NSGraphicsContext.restoreGraphicsState()
        guard let img = ctx.makeImage() else { return nil }
        if glyphCache.count >= 96 {
            glyphCache.removeAll(keepingCapacity: true)
        }
        glyphCache[key] = img
        return img
    }
}

enum OPDKeyboardThemeMode: Int, CaseIterable {
    case system = 0
    case light = 1
    case dark = 2

    var label: String {
        switch self {
        case .system: return "自动"
        case .light:  return "浅色"
        case .dark:   return "深色"
        }
    }

    var symbol: String {
        switch self {
        case .system: return "circle.lefthalf.filled"
        case .light:  return "sun.max.fill"
        case .dark:   return "moon.fill"
        }
    }
}

enum OPDKeyboardPresentationMode: Int, CaseIterable {
    case docked = 0
    case floating = 1
    case split = 2

    var label: String {
        switch self {
        case .docked:   return "停靠"
        case .floating: return "悬浮"
        case .split:    return "分裂"
        }
    }

    var symbol: String {
        switch self {
        case .docked:   return "rectangle.bottomhalf.inset.filled"
        case .floating: return "macwindow.on.rectangle"
        case .split:    return "rectangle.split.2x1"
        }
    }
}

// -----------------------------------------------------------------------------
// Strictly Non-Activating Transparent Floating Panel (NEVER steals key focus!)
// -----------------------------------------------------------------------------
final class OPDNonActivatingPanel: NSPanel {
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
    var debugEventLogging: Bool = false

    override func sendEvent(_ event: NSEvent) {
        if debugEventLogging {
            let t = event.type
            if t == .directTouch || t == .leftMouseDown || t == .leftMouseUp || t == .gesture || t == .beginGesture || t == .endGesture {
                let nTouches = (t == .directTouch || t == .gesture) ? event.allTouches().count : 0
                opdKbdPerfLog(String(format: "[kbd-evt] type=%lu touches=%d pt=(%.1f,%.1f)",
                                     t.rawValue, nTouches, event.locationInWindow.x, event.locationInWindow.y))
            }
        }
        super.sendEvent(event)
    }
}

// -----------------------------------------------------------------------------
// Lightweight GPU-Composited Liquid Glass Backdrop View (Adaptive Light / Dark)
// Replaces full-width real-time `.glassEffect` + `.shadow` shader resampling
// (E3-verified -17% WindowServer CPU & -19..-24 pp lag_late during rapid typing)
// while preserving crisp continuous-corner translucent Liquid Glass optics.
// -----------------------------------------------------------------------------
@MainActor
final class OPDKeyboardBackdropView: NSView {
    private let rootLayer = CALayer()
    private let leftCard = CAGradientLayer()
    private let rightCard = CAGradientLayer()
    private let leftSheen = CAGradientLayer()
    private let rightSheen = CAGradientLayer()

    private var isDark: Bool = true
    private var isFloating: Bool = false
    private var cornerRadius: CGFloat = 20
    private var isSplit: Bool = false

    override var isFlipped: Bool { false }
    override var isOpaque: Bool { false }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        rootLayer.backgroundColor = nil
        rootLayer.isOpaque = false
        layer = rootLayer
        wantsLayer = true

        for (card, sheen) in [(leftCard, leftSheen), (rightCard, rightSheen)] {
            card.cornerCurve = .continuous
            card.borderWidth = 0.75
            card.startPoint = CGPoint(x: 0.5, y: 1.0) // top in non-flipped CALayer
            card.endPoint = CGPoint(x: 0.5, y: 0.0)   // bottom
            sheen.cornerCurve = .continuous
            sheen.startPoint = CGPoint(x: 0.5, y: 1.0)
            sheen.endPoint = CGPoint(x: 0.5, y: 0.0)
            sheen.masksToBounds = true
            card.addSublayer(sheen)
            rootLayer.addSublayer(card)
        }
        rightCard.isHidden = true
        applyAppearanceAndLayout()
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) not used") }

    func configure(isDark: Bool, isFloating: Bool, cornerRadius: CGFloat, isSplit: Bool) {
        self.isDark = isDark
        self.isFloating = isFloating
        self.cornerRadius = cornerRadius
        self.isSplit = isSplit
        applyAppearanceAndLayout()
    }

    override func setFrameSize(_ newSize: NSSize) {
        super.setFrameSize(newSize)
        applyAppearanceAndLayout()
    }

    private func applyAppearanceAndLayout() {
        let pal = OPDKeyboardPalette.resolve(isDark: isDark, isFloating: isFloating)
        // Slightly richer translucent body compensates for removing real-time backdrop blur
        // while preserving >= 4.5:1 WCAG contrast and subtle Liquid Glass depth.
        let baseAlpha = min(0.95, pal.backdropTint.a + (isFloating ? 0.05 : 0.09))
        let topColor: CGColor
        let botColor: CGColor
        let sheenTop: CGColor
        let sheenMid: CGColor
        if isDark {
            topColor = CGColor(srgbRed: pal.backdropTint.r + 0.04, green: pal.backdropTint.g + 0.04, blue: pal.backdropTint.b + 0.05, alpha: baseAlpha)
            botColor = CGColor(srgbRed: pal.backdropTint.r, green: pal.backdropTint.g, blue: pal.backdropTint.b, alpha: min(0.96, baseAlpha + 0.03))
            sheenTop = CGColor(srgbRed: 1.0, green: 1.0, blue: 1.0, alpha: 0.10)
            sheenMid = CGColor(srgbRed: 1.0, green: 1.0, blue: 1.0, alpha: 0.0)
        } else {
            topColor = CGColor(srgbRed: min(1.0, pal.backdropTint.r + 0.08), green: min(1.0, pal.backdropTint.g + 0.08), blue: min(1.0, pal.backdropTint.b + 0.08), alpha: baseAlpha)
            botColor = CGColor(srgbRed: pal.backdropTint.r, green: pal.backdropTint.g, blue: pal.backdropTint.b, alpha: min(0.96, baseAlpha + 0.03))
            sheenTop = CGColor(srgbRed: 1.0, green: 1.0, blue: 1.0, alpha: 0.36)
            sheenMid = CGColor(srgbRed: 1.0, green: 1.0, blue: 1.0, alpha: 0.0)
        }
        let strokeColor = CGColor(
            srgbRed: pal.backdropStroke.r,
            green: pal.backdropStroke.g,
            blue: pal.backdropStroke.b,
            alpha: pal.backdropStroke.a
        )

        let inset: CGFloat = 4.0
        let content = bounds.insetBy(dx: inset, dy: inset)
        guard content.width > 8, content.height > 8 else { return }

        CATransaction.begin()
        CATransaction.setDisableActions(true)

        func styleCard(_ card: CAGradientLayer, _ sheen: CAGradientLayer, frame: CGRect) {
            card.frame = frame
            card.cornerRadius = cornerRadius
            card.colors = [topColor, botColor]
            card.borderColor = strokeColor

            let localBounds = CGRect(origin: .zero, size: frame.size)
            sheen.frame = CGRect(x: 0, y: max(0, frame.height - 28), width: frame.width, height: min(28, frame.height))
            sheen.cornerRadius = cornerRadius
            sheen.maskedCorners = [.layerMinXMaxYCorner, .layerMaxXMaxYCorner]
            sheen.colors = [sheenTop, sheenMid]

            if isFloating {
                card.shadowColor = CGColor(gray: 0.0, alpha: 1.0)
                card.shadowOpacity = 0.28
                card.shadowRadius = 12.0
                card.shadowOffset = CGSize(width: 0, height: -6.0)
                card.shadowPath = CGPath(roundedRect: localBounds, cornerWidth: cornerRadius, cornerHeight: cornerRadius, transform: nil)
            } else {
                card.shadowOpacity = 0.0
                card.shadowPath = nil
            }
        }

        if isSplit {
            let wingW = max(120, content.width * 0.405)
            leftCard.isHidden = false
            rightCard.isHidden = false
            styleCard(leftCard, leftSheen, frame: CGRect(x: content.minX, y: content.minY, width: wingW, height: content.height))
            styleCard(rightCard, rightSheen, frame: CGRect(x: content.maxX - wingW, y: content.minY, width: wingW, height: content.height))
        } else {
            leftCard.isHidden = false
            rightCard.isHidden = true
            styleCard(leftCard, leftSheen, frame: content)
        }

        CATransaction.commit()
    }
}

// -----------------------------------------------------------------------------
// Non-Activating Liquid Glass Popover (Globe IME Picker / Dock-Float Menu / Variants)
// -----------------------------------------------------------------------------
@available(macOS 26.0, *)
private struct OPDGlobePickerView: View {
    let sources: [OPDInputSourceItem]
    let isDark: Bool
    let onSelect: (String) -> Void

    var body: some View {
        let tint = isDark ? Color.black.opacity(0.36) : Color.white.opacity(0.72)
        VStack(alignment: .leading, spacing: 3) {
            ForEach(sources) { src in
                Button {
                    onSelect(src.id)
                } label: {
                    HStack(spacing: 8) {
                        Image(systemName: src.isSelected ? "checkmark" : "globe")
                            .font(.system(size: 11.5, weight: .semibold))
                            .foregroundStyle(src.isSelected ? Color(red: 0.04, green: 0.52, blue: 1.0) : (isDark ? .white.opacity(0.65) : .black.opacity(0.55)))
                            .frame(width: 14)
                        Text(src.localizedName)
                            .font(.system(size: 12.5, weight: src.isSelected ? .semibold : .regular))
                            .foregroundStyle(isDark ? .white : Color(white: 0.10))
                            .lineLimit(1)
                        Spacer(minLength: 4)
                    }
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .background(
                        src.isSelected
                            ? Color(red: 0.04, green: 0.52, blue: 1.0).opacity(isDark ? 0.24 : 0.14)
                            : Color.clear,
                        in: RoundedRectangle(cornerRadius: 8, style: .continuous)
                    )
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
            }
        }
        .padding(7)
        .frame(minWidth: 168)
        .glassEffect(.regular.tint(tint), in: RoundedRectangle(cornerRadius: 16, style: .continuous))
        .padding(6)
        .environment(\.colorScheme, isDark ? .dark : .light)
    }
}

// -----------------------------------------------------------------------------
// Remote-Desktop Style macOS Desktop Combo Deck Popover (Non-Activating Liquid Glass)
// One-tap macOS Window / Mission Control / Edit / System / Terminal shortcuts!
// -----------------------------------------------------------------------------
private struct OPDComboDeckItem: Identifiable {
    let id: String
    let keys: String
    let title: String
    let mods: UInt8
    let usage: UInt8
}

@available(macOS 26.0, *)
private struct OPDComboDeckPopoverView: View {
    let isDark: Bool
    let onFire: (UInt8, UInt8) -> Void
    let onClose: () -> Void

    private static let sections: [(title: String, icon: String, items: [OPDComboDeckItem])] = [
        ("窗口与多任务", "macwindow.on.rectangle", [
            .init(id: "w_tab",   keys: "⌘Tab",  title: "切应用",   mods: OPDHidMod.cmd,                  usage: OPDHidKey.tab),
            .init(id: "w_win",   keys: "⌘`",    title: "切同窗",   mods: OPDHidMod.cmd,                  usage: OPDHidKey.grave),
            .init(id: "w_mc",    keys: "⌃↑",    title: "调度中心", mods: OPDHidMod.ctrl,                 usage: OPDHidKey.upArrow),
            .init(id: "w_full",  keys: "⌃⌘F",   title: "全屏",     mods: OPDHidMod.ctrl | OPDHidMod.cmd, usage: OPDHidKey.f),
            .init(id: "w_left",  keys: "⌃←",    title: "左桌面",   mods: OPDHidMod.ctrl,                 usage: OPDHidKey.leftArrow),
            .init(id: "w_right", keys: "⌃→",    title: "右桌面",   mods: OPDHidMod.ctrl,                 usage: OPDHidKey.rightArrow),
            .init(id: "w_hide",  keys: "⌘H",    title: "隐藏",     mods: OPDHidMod.cmd,                  usage: OPDHidKey.h),
            .init(id: "w_min",   keys: "⌘M",    title: "最小化",   mods: OPDHidMod.cmd,                  usage: OPDHidKey.m),
            .init(id: "w_close", keys: "⌘W",    title: "关标签",   mods: OPDHidMod.cmd,                  usage: OPDHidKey.w),
            .init(id: "w_quit",  keys: "⌘Q",    title: "退出应用", mods: OPDHidMod.cmd,                  usage: OPDHidKey.q),
            .init(id: "w_newt",  keys: "⌘T",    title: "新标签",   mods: OPDHidMod.cmd,                  usage: OPDHidKey.t),
            .init(id: "w_neww",  keys: "⌘N",    title: "新建窗口", mods: OPDHidMod.cmd,                  usage: OPDHidKey.n),
        ]),
        ("编辑与开发", "slider.horizontal.3", [
            .init(id: "e_copy",  keys: "⌘C",    title: "复制",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.c),
            .init(id: "e_paste", keys: "⌘V",    title: "粘贴",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.v),
            .init(id: "e_plain", keys: "⌥⇧⌘V",  title: "纯文本",   mods: OPDHidMod.opt | OPDHidMod.shift | OPDHidMod.cmd, usage: OPDHidKey.v),
            .init(id: "e_cut",   keys: "⌘X",    title: "剪切",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.x),
            .init(id: "e_all",   keys: "⌘A",    title: "全选",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.a),
            .init(id: "e_undo",  keys: "⌘Z",    title: "撤销",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.z),
            .init(id: "e_redo",  keys: "⇧⌘Z",   title: "重做",     mods: OPDHidMod.shift | OPDHidMod.cmd,                 usage: OPDHidKey.z),
            .init(id: "e_find",  keys: "⌘F",    title: "查找",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.f),
            .init(id: "e_save",  keys: "⌘S",    title: "保存",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.s),
            .init(id: "e_rel",   keys: "⌘R",    title: "刷新",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.r),
            .init(id: "e_pal",   keys: "⇧⌘P",   title: "命令板",   mods: OPDHidMod.shift | OPDHidMod.cmd,                 usage: OPDHidKey.p),
            .init(id: "e_pref",  keys: "⌘,",    title: "设置",     mods: OPDHidMod.cmd,                                   usage: OPDHidKey.comma),
        ]),
        ("系统与终端", "terminal", [
            .init(id: "s_spot",  keys: "⌘Space", title: "聚焦搜索", mods: OPDHidMod.cmd,                  usage: OPDHidKey.space),
            .init(id: "s_shot4", keys: "⇧⌘4",    title: "区域截屏", mods: OPDHidMod.shift | OPDHidMod.cmd,usage: OPDHidKey.num4),
            .init(id: "s_shot5", keys: "⇧⌘5",    title: "录屏工具", mods: OPDHidMod.shift | OPDHidMod.cmd,usage: OPDHidKey.num5),
            .init(id: "s_fq",    keys: "⌥⌘Esc",  title: "强制退出", mods: OPDHidMod.opt | OPDHidMod.cmd,  usage: OPDHidKey.escape),
            .init(id: "s_dock",  keys: "⌥⌘D",    title: "程序坞",   mods: OPDHidMod.opt | OPDHidMod.cmd,  usage: OPDHidKey.d),
            .init(id: "s_lock",  keys: "⌃⌘Q",    title: "立即锁屏", mods: OPDHidMod.ctrl | OPDHidMod.cmd, usage: OPDHidKey.q),
            .init(id: "s_cc",    keys: "⌃C",     title: "终端中断", mods: OPDHidMod.ctrl,                 usage: OPDHidKey.c),
            .init(id: "s_cd",    keys: "⌃D",     title: "EOF 退出", mods: OPDHidMod.ctrl,                 usage: OPDHidKey.d),
            .init(id: "s_ck",    keys: "⌘K",     title: "清屏",     mods: OPDHidMod.cmd,                  usage: OPDHidKey.k),
            .init(id: "s_tterm", keys: "⌃`",     title: "切终端",   mods: OPDHidMod.ctrl,                 usage: OPDHidKey.grave),
            .init(id: "s_fdel",  keys: "Del",    title: "前向删",   mods: 0,                              usage: OPDHidKey.forwardDelete),
            .init(id: "s_esc",   keys: "Esc",    title: "退出/取消", mods: 0,                             usage: OPDHidKey.escape),
        ]),
    ]

    private let columns = Array(repeating: GridItem(.flexible(), spacing: 6), count: 4)

    var body: some View {
        let tint = isDark ? Color.black.opacity(0.42) : Color.white.opacity(0.84)
        let fg: Color = isDark ? .white : Color(white: 0.10)
        let subFg: Color = isDark ? .white.opacity(0.66) : Color(white: 0.36)
        let tileBg: Color = isDark ? Color.white.opacity(0.14) : Color.black.opacity(0.06)

        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Image(systemName: "command.square.fill")
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundStyle(Color(red: 0.04, green: 0.52, blue: 1.0))
                Text("macOS 桌面常用组合键")
                    .font(.system(size: 12.5, weight: .semibold))
                    .foregroundStyle(fg)
                Spacer()
                Button(action: onClose) {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 14, weight: .semibold))
                        .foregroundStyle(subFg)
                }
                .buttonStyle(.plain)
            }

            ForEach(Array(Self.sections.enumerated()), id: \.offset) { _, sec in
                VStack(alignment: .leading, spacing: 4) {
                    HStack(spacing: 4) {
                        Image(systemName: sec.icon)
                            .font(.system(size: 10, weight: .semibold))
                            .foregroundStyle(subFg)
                        Text(sec.title)
                            .font(.system(size: 10.5, weight: .semibold))
                            .foregroundStyle(subFg)
                    }
                    LazyVGrid(columns: columns, spacing: 4) {
                        ForEach(sec.items) { item in
                            Button {
                                onFire(item.mods, item.usage)
                            } label: {
                                VStack(spacing: 1) {
                                    Text(item.keys)
                                        .font(.system(size: 11.5, weight: .semibold, design: .rounded))
                                        .foregroundStyle(fg)
                                        .lineLimit(1)
                                    Text(item.title)
                                        .font(.system(size: 9.5, weight: .medium))
                                        .foregroundStyle(subFg)
                                        .lineLimit(1)
                                }
                                .frame(maxWidth: .infinity)
                                .padding(.vertical, 4)
                                .padding(.horizontal, 3)
                                .background(tileBg, in: RoundedRectangle(cornerRadius: 8, style: .continuous))
                                .contentShape(Rectangle())
                            }
                            .buttonStyle(.plain)
                        }
                    }
                }
            }
        }
        .padding(11)
        .frame(width: 424)
        .glassEffect(.regular.tint(tint), in: RoundedRectangle(cornerRadius: 18, style: .continuous))
        .padding(6)
        .environment(\.colorScheme, isDark ? .dark : .light)
    }
}

@available(macOS 26.0, *)
private struct OPDDockFloatMenuView: View {
    let currentMode: OPDKeyboardPresentationMode
    let isDark: Bool
    let onChoose: (OPDKeyboardPresentationMode) -> Void
    let onDismiss: () -> Void

    var body: some View {
        let tint = isDark ? Color.black.opacity(0.36) : Color.white.opacity(0.72)
        VStack(alignment: .leading, spacing: 3) {
            menuRow(icon: "rectangle.bottomhalf.inset.filled", title: "停靠底部全宽", selected: currentMode == .docked) {
                onChoose(.docked)
            }
            menuRow(icon: "macwindow.on.rectangle", title: "悬浮迷你键盘", selected: currentMode == .floating) {
                onChoose(.floating)
            }
            menuRow(icon: "rectangle.split.2x1", title: "分裂拇指键盘", selected: currentMode == .split) {
                onChoose(.split)
            }
            menuRow(icon: "keyboard.chevron.compact.down", title: "收起键盘", selected: false) {
                onDismiss()
            }
        }
        .padding(7)
        .frame(width: 162)
        .glassEffect(.regular.tint(tint), in: RoundedRectangle(cornerRadius: 16, style: .continuous))
        .padding(6)
        .environment(\.colorScheme, isDark ? .dark : .light)
    }

    private func menuRow(icon: String, title: String, selected: Bool, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            HStack(spacing: 8) {
                Image(systemName: selected ? "checkmark" : icon)
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(selected ? Color(red: 0.04, green: 0.52, blue: 1.0) : (isDark ? .white : Color(white: 0.12)))
                    .frame(width: 16)
                Text(title)
                    .font(.system(size: 12.5, weight: selected ? .semibold : .medium))
                    .foregroundStyle(isDark ? .white : Color(white: 0.10))
                Spacer(minLength: 0)
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(
                selected ? Color(red: 0.04, green: 0.52, blue: 1.0).opacity(isDark ? 0.24 : 0.14) : Color.clear,
                in: RoundedRectangle(cornerRadius: 8, style: .continuous)
            )
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
    }
}

@available(macOS 26.0, *)
private struct OPDVariantsBubbleView: View {
    let variants: [OPDKeyVariant]
    let selectedIndex: Int
    let isDark: Bool

    var body: some View {
        let tint = isDark ? Color.black.opacity(0.40) : Color.white.opacity(0.84)
        HStack(spacing: 4) {
            ForEach(Array(variants.enumerated()), id: \.offset) { idx, item in
                let sel = (idx == selectedIndex)
                Text(item.display)
                    .font(.system(size: 17, weight: sel ? .semibold : .regular))
                    .foregroundStyle(sel ? .white : (isDark ? .white : Color(white: 0.10)))
                    .frame(width: 34, height: 36)
                    .background(
                        sel ? Color(red: 0.04, green: 0.52, blue: 1.0) : Color.clear,
                        in: RoundedRectangle(cornerRadius: 8, style: .continuous)
                    )
            }
        }
        .padding(5)
        .glassEffect(.regular.tint(tint), in: RoundedRectangle(cornerRadius: 14, style: .continuous))
        .padding(5)
        .environment(\.colorScheme, isDark ? .dark : .light)
    }
}

// -----------------------------------------------------------------------------
// Optional Draggable Floating Edge Trigger Capsule (Zero-TCC Layer 0 Entry)
// -----------------------------------------------------------------------------
@available(macOS 26.0, *)
private struct OPDEdgeCapsuleView: View {
    let isKeyboardVisible: Bool
    let isDark: Bool

    var body: some View {
        let tint = isDark ? Color.black.opacity(0.28) : Color.white.opacity(0.55)
        ZStack {
            Circle()
                .fill(isKeyboardVisible ? Color(red: 0.04, green: 0.52, blue: 1.0).opacity(0.88) : Color.clear)
                .frame(width: 38, height: 38)
            Image(systemName: isKeyboardVisible ? "keyboard.chevron.compact.down" : "keyboard")
                .font(.system(size: 16, weight: .semibold))
                .foregroundStyle(isKeyboardVisible ? .white : (isDark ? .white.opacity(0.92) : Color(white: 0.12)))
        }
        .frame(width: 38, height: 38)
        .glassEffect(.clear.tint(tint).interactive(), in: .circle)
        .padding(5)
        .environment(\.colorScheme, isDark ? .dark : .light)
    }
}

@available(macOS 26.0, *)
@MainActor
private final class OPDCapsuleDirectTouchGR: NSGestureRecognizer {
    weak var capsuleView: OPDEdgeCapsuleDragView?

    init(capsuleView: OPDEdgeCapsuleDragView) {
        self.capsuleView = capsuleView
        super.init(target: nil, action: nil)
        allowedTouchTypes = [.direct]
        delaysPrimaryMouseButtonEvents = false
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) not used")
    }

    override func touchesBegan(with event: NSEvent) {
        guard let v = capsuleView, let t = event.touches(matching: .began, in: v).first else { return }
        v.handleDirectDown(localPt: t.location(in: v))
        if state == .possible { state = .began }
    }

    override func touchesMoved(with event: NSEvent) {
        guard let v = capsuleView, let t = event.touches(matching: .moved, in: v).first else { return }
        v.handleDirectMove(localPt: t.location(in: v))
        if state == .began || state == .changed { state = .changed }
    }

    override func touchesEnded(with event: NSEvent) {
        guard let v = capsuleView else { return }
        v.handleDirectUp(cancelled: false)
        state = .ended
    }

    override func touchesCancelled(with event: NSEvent) {
        guard let v = capsuleView else { return }
        v.handleDirectUp(cancelled: true)
        state = .cancelled
    }
}

@available(macOS 26.0, *)
final class OPDEdgeCapsuleDragView: NSView {
    var onTap: (() -> Void)?
    var onDragDelta: ((NSPoint, Bool) -> Void)?
    private var downScreenPt: NSPoint = .zero
    private var lastScreenPt: NSPoint = .zero
    private var moved: Bool = false
    private var lastDirectTouchTime: CFTimeInterval = 0

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        allowedTouchTypes = [.direct]
        addGestureRecognizer(OPDCapsuleDirectTouchGR(capsuleView: self))
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) not used")
    }

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    private func screenPt(forLocal pt: NSPoint) -> NSPoint {
        guard let win = window else { return NSEvent.mouseLocation }
        return win.convertPoint(toScreen: convert(pt, to: nil))
    }

    func handleDirectDown(localPt: NSPoint) {
        lastDirectTouchTime = CACurrentMediaTime()
        downScreenPt = screenPt(forLocal: localPt)
        lastScreenPt = downScreenPt
        moved = false
    }

    func handleDirectMove(localPt: NSPoint) {
        lastDirectTouchTime = CACurrentMediaTime()
        let cur = screenPt(forLocal: localPt)
        if hypot(cur.x - downScreenPt.x, cur.y - downScreenPt.y) > 7 {
            moved = true
        }
        if moved {
            onDragDelta?(NSPoint(x: cur.x - lastScreenPt.x, y: cur.y - lastScreenPt.y), false)
            lastScreenPt = cur
        }
    }

    func handleDirectUp(cancelled: Bool) {
        lastDirectTouchTime = CACurrentMediaTime()
        if cancelled {
            moved = false
            return
        }
        if moved {
            onDragDelta?(.zero, true)
        } else {
            onTap?()
        }
        moved = false
    }

    override func mouseDown(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        downScreenPt = NSEvent.mouseLocation
        lastScreenPt = downScreenPt
        moved = false
    }

    override func mouseDragged(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        let cur = NSEvent.mouseLocation
        if hypot(cur.x - downScreenPt.x, cur.y - downScreenPt.y) > 7 {
            moved = true
        }
        if moved {
            onDragDelta?(NSPoint(x: cur.x - lastScreenPt.x, y: cur.y - lastScreenPt.y), false)
            lastScreenPt = cur
        }
    }

    override func mouseUp(with event: NSEvent) {
        if (CACurrentMediaTime() - lastDirectTouchTime) < 0.12 { return }
        if moved {
            onDragDelta?(.zero, true)
        } else {
            onTap?()
        }
    }
}

// -----------------------------------------------------------------------------
// Touch T2: Direct-Touch Precision Long-Press Right-Click Assist (iPadOS Context Menu)
// Stationary hold >= 520 ms (drift <= 8 pt) in Direct Touch mode outside the keyboard
// emits a visual ring pulse + native CGEvent right-click for non-touch macOS/Electron apps.
// Zero polling, zero CPU overhead when idle.
// -----------------------------------------------------------------------------
@available(macOS 26.0, *)
@MainActor
final class OPDPrecisionLongPressAssist {
    var isEnabled: Bool = true {
        didSet { updateMonitors() }
    }
    weak var bridge: OPDTouchBridge?
    var shouldIgnoreScreenPoint: ((NSPoint) -> Bool)?

    private var downMonitor: Any?
    private var dragMonitor: Any?
    private var upMonitor: Any?
    private var holdWork: DispatchWorkItem?
    private var downPt: NSPoint = .zero
    private var active: Bool = false
    private var ringPanel: OPDNonActivatingPanel?

    func start() { updateMonitors() }

    func stop() {
        cancelHold()
        if let m = downMonitor { NSEvent.removeMonitor(m); downMonitor = nil }
        if let m = dragMonitor { NSEvent.removeMonitor(m); dragMonitor = nil }
        if let m = upMonitor   { NSEvent.removeMonitor(m); upMonitor = nil }
        ringPanel?.orderOut(nil)
        ringPanel = nil
    }

    private func updateMonitors() {
        guard isEnabled else {
            stop()
            return
        }
        guard downMonitor == nil else { return }
        downMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown]) { [weak self] _ in
            Task { @MainActor [weak self] in self?.handleDown() }
        }
        dragMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDragged]) { [weak self] _ in
            Task { @MainActor [weak self] in self?.handleMove() }
        }
        upMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseUp]) { [weak self] _ in
            Task { @MainActor [weak self] in self?.cancelHold() }
        }
    }

    private func handleDown() {
        cancelHold()
        // Only activate in Direct Touch mode (mode == 1) and outside our own keyboard/popovers
        guard isEnabled, (bridge?.mode ?? 1) == 1 else { return }
        let pt = NSEvent.mouseLocation
        if shouldIgnoreScreenPoint?(pt) == true { return }
        downPt = pt
        active = true
        let work = DispatchWorkItem { [weak self] in
            Task { @MainActor [weak self] in
                self?.fireLongPressRightClick()
            }
        }
        holdWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.52, execute: work)
    }

    private func handleMove() {
        guard active else { return }
        let cur = NSEvent.mouseLocation
        if hypot(cur.x - downPt.x, cur.y - downPt.y) > 8.0 {
            cancelHold()
        }
    }

    private func cancelHold() {
        active = false
        holdWork?.cancel()
        holdWork = nil
    }

    private func fireLongPressRightClick() {
        guard active else { return }
        active = false
        holdWork = nil
        let pt = NSEvent.mouseLocation
        guard hypot(pt.x - downPt.x, pt.y - downPt.y) <= 8.0 else { return }
        guard let scr = NSScreen.main ?? NSScreen.screens.first else { return }
        // Convert AppKit bottom-left screen point to CGEvent top-left display point
        let cgPt = CGPoint(x: pt.x, y: scr.frame.maxY - pt.y)
        showPulseRing(atScreenPoint: pt)
        if let src = CGEventSource(stateID: .hidSystemState) {
            let rDown = CGEvent(mouseEventSource: src, mouseType: .rightMouseDown, mouseCursorPosition: cgPt, mouseButton: .right)
            let rUp   = CGEvent(mouseEventSource: src, mouseType: .rightMouseUp, mouseCursorPosition: cgPt, mouseButton: .right)
            rDown?.post(tap: .cghidEventTap)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.015) {
                rUp?.post(tap: .cghidEventTap)
            }
        }
    }

    private func showPulseRing(atScreenPoint pt: NSPoint) {
        let sz: CGFloat = 44
        if ringPanel == nil {
            let p = OPDNonActivatingPanel(
                contentRect: NSRect(x: 0, y: 0, width: sz, height: sz),
                styleMask: [.borderless, .nonactivatingPanel],
                backing: .buffered,
                defer: false
            )
            p.isOpaque = false
            p.backgroundColor = .clear
            p.hasShadow = false
            p.ignoresMouseEvents = true
            p.level = NSWindow.Level(rawValue: Int(CGWindowLevelForKey(.assistiveTechHighWindow)) + 3)
            p.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
            let v = NSView(frame: NSRect(x: 0, y: 0, width: sz, height: sz))
            v.wantsLayer = true
            let circle = CAShapeLayer()
            circle.path = CGPath(ellipseIn: CGRect(x: 6, y: 6, width: sz - 12, height: sz - 12), transform: nil)
            circle.fillColor = NSColor(calibratedRed: 0.04, green: 0.52, blue: 1.0, alpha: 0.18).cgColor
            circle.strokeColor = NSColor(calibratedRed: 0.04, green: 0.52, blue: 1.0, alpha: 0.90).cgColor
            circle.lineWidth = 2.0
            v.layer?.addSublayer(circle)
            p.contentView = v
            ringPanel = p
        }
        guard let p = ringPanel else { return }
        p.setFrameOrigin(NSPoint(x: round(pt.x - sz * 0.5), y: round(pt.y - sz * 0.5)))
        p.alphaValue = 1.0
        p.orderFrontRegardless()
        NSAnimationContext.runAnimationGroup({ ctx in
            ctx.duration = 0.24
            p.animator().alphaValue = 0.0
        }, completionHandler: { [weak p] in
            Task { @MainActor in p?.orderOut(nil) }
        })
    }
}

// -----------------------------------------------------------------------------
// Main Virtual Keyboard Controller (Shared Single Instance in OPDTouchControl)
// -----------------------------------------------------------------------------
@available(macOS 26.0, *)
@MainActor
final class OPDKeyboardController: ObservableObject, OPDKeyboardViewDelegate, OPDTopBarDelegate {
    private static let prefKeyTheme       = "KbdThemeMode"
    private static let prefKeyFloat       = "KbdFloatingMode"
    private static let prefKeyLandscape   = "KbdLandscapeLayoutStyle"
    private static let prefKeyCapsule     = "KbdShowEdgeCapsule"
    private static let prefKeyAutoPopup   = "KbdAutoPopupEnabled"
    private static let prefKeyDoubleTap   = "KbdDoubleTapToShowEnabled"
    private static let prefKeyExtSilence  = "KbdSilenceOnExternalKeyboard"
    private static let prefKeyCustomSlots = "KbdCustomShortcuts"
    private static let prefKeySound       = "KbdKeySoundEnabled"
    private static let prefKeyQuickType   = "KbdQuickTypeEnabled"
    private static let prefKeyQuickPath   = "KbdQuickPathEnabled"
    private static let prefKeyHitBias     = "KbdDynamicHitBiasEnabled"
    private static let prefKeyLongPress   = "TouchPrecisionLongPressRightClick"

    @Published private(set) var isVisible: Bool = false
    @Published var presentationMode: OPDKeyboardPresentationMode = .docked {
        didSet {
            dismissPopover()
            UserDefaults.standard.set(presentationMode.rawValue, forKey: Self.prefKeyFloat)
            let floating = (presentationMode == .floating)
            keyView.isCompactFloating = floating
            keyView.isSplitLayout = (presentationMode == .split)
            topBarView.isFloating = floating
            candidateGridView.isFloating = floating
            updateBackdrop()
            if isVisible {
                relayoutPanel(animated: true)
                sendIMEKeyboardState()
            }
        }
    }
    @Published var landscapeLayoutStyle: OPDLandscapeLayoutStyle = .comfort {
        didSet {
            UserDefaults.standard.set(landscapeLayoutStyle.rawValue, forKey: Self.prefKeyLandscape)
            keyView.landscapeStyle = landscapeLayoutStyle
        }
    }
    @Published var themeMode: OPDKeyboardThemeMode = .system {
        didSet {
            UserDefaults.standard.set(themeMode.rawValue, forKey: Self.prefKeyTheme)
            applyEffectiveAppearance()
        }
    }
    @Published var showEdgeCapsule: Bool = false {
        didSet {
            UserDefaults.standard.set(showEdgeCapsule, forKey: Self.prefKeyCapsule)
            updateEdgeCapsuleVisibility()
        }
    }
    @Published var autoPopupEnabled: Bool = true {
        didSet {
            UserDefaults.standard.set(autoPopupEnabled, forKey: Self.prefKeyAutoPopup)
            onAutoPopupSettingChanged?(autoPopupEnabled)
        }
    }
    @Published var doubleTapToShowEnabled: Bool = true {
        didSet {
            UserDefaults.standard.set(doubleTapToShowEnabled, forKey: Self.prefKeyDoubleTap)
        }
    }
    @Published var silenceOnExternalKeyboard: Bool = true {
        didSet {
            UserDefaults.standard.set(silenceOnExternalKeyboard, forKey: Self.prefKeyExtSilence)
        }
    }
    @Published var keySoundEnabled: Bool = true {
        didSet {
            UserDefaults.standard.set(keySoundEnabled, forKey: Self.prefKeySound)
            keyView.keySoundEnabled = keySoundEnabled
        }
    }
    @Published var quickTypeEnabled: Bool = true {
        didSet {
            UserDefaults.standard.set(quickTypeEnabled, forKey: Self.prefKeyQuickType)
            if !quickTypeEnabled {
                quickType.clear()
            }
        }
    }
    @Published var quickPathEnabled: Bool = false {
        didSet {
            UserDefaults.standard.set(quickPathEnabled, forKey: Self.prefKeyQuickPath)
            keyView.quickPathEnabled = quickPathEnabled
        }
    }
    @Published var dynamicHitBiasEnabled: Bool = false {
        didSet {
            UserDefaults.standard.set(dynamicHitBiasEnabled, forKey: Self.prefKeyHitBias)
            keyView.enableDynamicHitBias = dynamicHitBiasEnabled
        }
    }
    @Published var precisionLongPressRightClick: Bool = true {
        didSet {
            UserDefaults.standard.set(precisionLongPressRightClick, forKey: Self.prefKeyLongPress)
            precisionAssist.isEnabled = precisionLongPressRightClick
        }
    }
    @Published var customShortcuts: [OPDCustomShortcut] = OPDCustomShortcut.defaultSlots {
        didSet {
            if let data = try? JSONEncoder().encode(customShortcuts) {
                UserDefaults.standard.set(data, forKey: Self.prefKeyCustomSlots)
            }
        }
    }

    let inputSources = OPDInputSourceManager()
    weak var bridge: OPDTouchBridge?
    weak var focusMonitor: OPDFocusMonitor?
    var onAutoPopupSettingChanged: ((Bool) -> Void)?
    var onManualDismiss: (() -> Void)?
    var onVisibilityChanged: ((Bool) -> Void)?

    private let panel: OPDNonActivatingPanel
    private let containerView: NSView
    private let backdropView: OPDKeyboardBackdropView
    private let topBarView: OPDTopBarView
    private let keyView: OPDMultiTouchKeyView
    private let candidateGridView: OPDCandidateGridView
    private let calloutPanel: OPDNonActivatingPanel
    private let calloutOverlay: OPDKeyCalloutOverlayView
    private let quickType = OPDQuickTypeEngine()
    private let precisionAssist = OPDPrecisionLongPressAssist()
    private var imeIPC: OPDDatagramEndpoint?
    private var lastIMEPongTime: CFTimeInterval = 0
    private var isCandidateGridExpanded: Bool = false
    private var undoHighlightWork: DispatchWorkItem?
    private var popoverPanel: OPDNonActivatingPanel?
    private var popoverGlobalMonitor: Any?
    private var variantsPanel: OPDNonActivatingPanel?
    private var edgeCapsulePanel: OPDNonActivatingPanel?
    private var edgeCapsuleHost: NSHostingView<OPDEdgeCapsuleView>?

    private var floatingOrigin: NSPoint?
    private var customCapsuleOrigin: NSPoint?
    private var lastRectSyncTime: CFTimeInterval = 0
    private var effectiveDark: Bool = true
    private var lastAppliedDark: Bool?
    private var lastBackdropDark: Bool?
    private var lastBackdropFloating: Bool?
    private var lastBackdropRadius: CGFloat = -1
    private var lastBackdropSplit: Bool?
    private var didWarmUp: Bool = false
    private var visibilityGeneration: UInt64 = 0
    private var observers: [NSObjectProtocol] = []
    private var dncObservers: [NSObjectProtocol] = []
    private var lastForeignRedirectTime: CFTimeInterval = 0
    private var foreignRedirectWork: DispatchWorkItem?

    var isTypingRecently: Bool { keyView.isTypingRecently }
    var isComposing: Bool { topBarView.candidateState.isComposing }

    /// Clears active Rime composition & candidate bar when the user taps outside the keyboard
    /// panel (e.g. blank area inside TextEdit) without changing the focused AXTextArea.
    func clearCompositionOnExternalTap() {
        guard topBarView.candidateState.isComposing || !topBarView.candidateState.candidates.isEmpty else { return }
        imeIPC?.send(.clearComposition)
        handleCandidateSnapshot(.empty)
        setCandidateGridExpanded(false)
    }

    private static var keyboardBaseLevel: NSWindow.Level {
        // Match macOS Accessibility Keyboard level (1500) so the keyboard & fallback edge
        // capsule ALWAYS float cleanly above SecurityAgent password sheets and Spotlight.
        NSWindow.Level(rawValue: Int(CGWindowLevelForKey(.assistiveTechHighWindow)))
    }

    init(bridge: OPDTouchBridge) {
        self.bridge = bridge

        let baseLevel = Self.keyboardBaseLevel
        let initRect = NSRect(x: 0, y: 0, width: 656, height: 300)
        panel = OPDNonActivatingPanel(
            contentRect: initRect,
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = false
        panel.isFloatingPanel = true
        panel.hidesOnDeactivate = false
        panel.canBecomeVisibleWithoutLogin = true
        panel.level = baseLevel
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]

        backdropView = OPDKeyboardBackdropView(frame: initRect)

        topBarView = OPDTopBarView(frame: .zero)
        keyView = OPDMultiTouchKeyView(frame: initRect)
        candidateGridView = OPDCandidateGridView(frame: .zero)
        candidateGridView.isHidden = true

        let container = NSView(frame: initRect)
        container.wantsLayer = true
        container.layer?.backgroundColor = NSColor.clear.cgColor
        containerView = container
        backdropView.frame = container.bounds
        backdropView.autoresizingMask = [.width, .height]
        container.addSubview(backdropView)
        container.addSubview(topBarView)
        container.addSubview(keyView)
        container.addSubview(candidateGridView)
        panel.contentView = container

        // Pre-warmed fixed-frame Key Callout overlay panel (ignoresMouseEvents, 0 backing store on root,
        // repositioned ONLY when keyboard panel shows/resizes/drags — ZERO _windowMoved IPC per tap!)
        let calloutRect = NSRect(x: 0, y: 0, width: initRect.width, height: initRect.height + 28)
        calloutPanel = OPDNonActivatingPanel(
            contentRect: calloutRect,
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        calloutPanel.isOpaque = false
        calloutPanel.backgroundColor = .clear
        calloutPanel.hasShadow = false
        calloutPanel.ignoresMouseEvents = true
        calloutPanel.canBecomeVisibleWithoutLogin = true
        calloutPanel.level = NSWindow.Level(rawValue: baseLevel.rawValue + 2)
        calloutPanel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        calloutOverlay = OPDKeyCalloutOverlayView(frame: calloutRect)
        calloutOverlay.autoresizingMask = [.width, .height]
        calloutPanel.contentView = calloutOverlay

        loadPreferences()
        let floating = (presentationMode == .floating)
        keyView.bridge = bridge
        keyView.delegate = self
        keyView.isCompactFloating = floating
        keyView.isSplitLayout = (presentationMode == .split)
        keyView.landscapeStyle = landscapeLayoutStyle
        keyView.keySoundEnabled = keySoundEnabled
        keyView.quickPathEnabled = quickPathEnabled
        keyView.enableDynamicHitBias = dynamicHitBiasEnabled
        topBarView.delegate = self
        topBarView.isFloating = floating
        candidateGridView.delegate = self
        candidateGridView.isFloating = floating
        layoutContainerSubviews(in: container.bounds.size)
        applyEffectiveAppearance(force: true)
    }

    private func topBarHeight(floating: Bool) -> CGFloat {
        floating ? 38.0 : 44.0
    }

    private func layoutContainerSubviews(in size: NSSize) {
        let inset: CGFloat = 4.0
        let innerW = max(20, size.width - inset * 2)
        let innerH = max(40, size.height - inset * 2)
        let floating = (presentationMode == .floating)
        let tbH = topBarHeight(floating: floating)
        let kvH = max(20, innerH - tbH)
        // AppKit container is non-flipped (y=0 at bottom): topBar sits at the TOP!
        backdropView.frame = NSRect(origin: .zero, size: size)
        topBarView.frame = NSRect(x: inset, y: inset + kvH, width: innerW, height: tbH)
        keyView.frame = NSRect(x: inset, y: inset, width: innerW, height: kvH)
        candidateGridView.frame = NSRect(x: inset, y: inset, width: innerW, height: kvH)
    }

    private func syncCalloutPanelFrame(for panelFrame: NSRect) {
        let scr = NSScreen.main ?? NSScreen.screens.first
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let extraTop: CGFloat = 28.0
        let x = round(max(sf.minX, panelFrame.minX - 12.0))
        let maxX = round(min(sf.maxX, panelFrame.maxX + 12.0))
        let w = max(64.0, maxX - x)
        let y = round(panelFrame.minY)
        let maxY = round(min(sf.maxY, panelFrame.maxY + extraTop))
        let h = max(64.0, maxY - y)
        let target = NSRect(x: x, y: y, width: w, height: h)
        if calloutPanel.frame != target {
            calloutPanel.setFrame(target, display: false)
        }
    }

    func start() {
        quickType.onCandidatesUpdated = { [weak self] cands in
            guard let self else { return }
            self.topBarView.quickTypeCandidates = (self.isVisible && !self.inputSources.isChineseActive) ? cands : []
        }
        focusMonitor?.onFocusedElementChanged = { [weak self] ctxKind in
            guard let self else { return }
            self.keyView.clearTypedContext()
            self.keyView.clearOneShotModifiers()
            self.quickType.clear()
            self.topBarView.quickTypeCandidates = []
            self.imeIPC?.send(.clearComposition)
            self.handleCandidateSnapshot(.empty)
            self.setCandidateGridExpanded(false)
            self.applyContextKind(ctxKind)
        }
        precisionAssist.bridge = bridge
        precisionAssist.isEnabled = precisionLongPressRightClick
        precisionAssist.shouldIgnoreScreenPoint = { [weak self] pt in
            self?.containsScreenPoint(pt) ?? false
        }
        precisionAssist.start()

        inputSources.onChange = { [weak self] in
            guard let self else { return }
            self.keyView.currentSourceName = self.inputSources.currentSourceName
            self.keyView.isChineseActive = self.inputSources.isChineseActive
            self.keyView.isCapsLockOn = self.inputSources.isCapsLockOn
            self.topBarView.isChineseActive = self.inputSources.isChineseActive
            if self.inputSources.isChineseActive {
                self.quickType.clear()
            } else {
                self.handleCandidateSnapshot(.empty)
            }
            // Guard against manually selecting a broken/absent system CJK IME (e.g. SCIM/TCIM on
            // macOS 27.3, where even raw HID keys are swallowed by TSM). Automatically redirect
            // to OPD 拼音 once the menu closes (never during an in-progress Globe hop).
            self.foreignRedirectWork?.cancel()
            self.foreignRedirectWork = nil
            if self.inputSources.isForeignChineseActive && !self.inputSources.isSwitchingViaGlobe {
                let now = CACurrentMediaTime()
                if now - self.lastForeignRedirectTime > 1.5 {
                    let badID = self.inputSources.currentSourceID
                    let work = DispatchWorkItem { [weak self] in
                        guard let self, self.inputSources.isForeignChineseActive,
                              !self.inputSources.isSwitchingViaGlobe else { return }
                        self.lastForeignRedirectTime = CACurrentMediaTime()
                        opdKbdPerfLog("[kbd-ime] foreign CJK IME (\(badID)) selected; redirecting to OPD 拼音")
                        self.inputSources.selectOPDPinyin { [weak self] in
                            _ = self?.bridge?.sendConsumerTap(0x029D)
                        }
                    }
                    self.foreignRedirectWork = work
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.25, execute: work)
                }
            }
        }
        inputSources.start()
        keyView.currentSourceName = inputSources.currentSourceName
        keyView.isChineseActive = inputSources.isChineseActive
        keyView.isCapsLockOn = inputSources.isCapsLockOn
        topBarView.isChineseActive = inputSources.isChineseActive

        // Start ultra-low-latency local UNIX-domain IPC for OPDInputMethod (librime)
        let ipc = OPDDatagramEndpoint(
            localPath: OPDKeyboardIPCPaths.keyboardSocketPath(),
            peerPath: OPDKeyboardIPCPaths.inputMethodSocketPath(),
            queueLabel: "org.unixnu.opdkbd.imeipc"
        )
        ipc.onMessage = { [weak self] msg in
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                switch msg {
                case .candidateUpdate(let snap):
                    self.handleCandidateSnapshot(snap)
                case .imePong:
                    self.lastIMEPongTime = CACurrentMediaTime()
                    opdKbdPerfLog("[kbd-ime] pong received")
                    self.sendIMEKeyboardState()
                case .toggleVirtualKeyboard:
                    if self.bridge?.hasExternalHardwareKeyboard == true {
                        opdKbdPerfLog("[kbd-ime] toggleVirtualKeyboard ignored: external keyboard connected")
                        self.sendIMEKeyboardState()
                        return
                    }
                    self.toggle()
                default:
                    break
                }
            }
        }
        ipc.start()
        imeIPC = ipc
        sendIMEKeyboardState()

        // Screen rotation / HiDPI scale change listener
        let nc = NotificationCenter.default
        observers.append(nc.addObserver(
            forName: NSApplication.didChangeScreenParametersNotification,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self else { return }
                self.floatingOrigin = nil
                if self.isVisible {
                    self.relayoutPanel(animated: false)
                }
                self.repositionEdgeCapsule()
            }
        })

        // System Light / Dark appearance change listener
        let dnc = DistributedNotificationCenter.default()
        dncObservers.append(dnc.addObserver(
            forName: Notification.Name("AppleInterfaceThemeChangedNotification"),
            object: nil,
            queue: .main
        ) { [weak self] _ in
            Task { @MainActor [weak self] in
                self?.applyEffectiveAppearance()
            }
        })

        // Remote CLI control notifications (zero-TCC, scriptable for docs/13 visual verification)
        dncObservers.append(dnc.addObserver(
            forName: Notification.Name("org.unixnu.opdkbd.Command"),
            object: nil,
            queue: .main
        ) { [weak self] note in
            let cmd = (note.object as? String) ?? ""
            Task { @MainActor [weak self] in
                self?.handleRemoteCommand(cmd)
            }
        })

        updateEdgeCapsuleVisibility()
        warmUpPanelIfNeeded()
    }

    /// Pre-sizes the panel, warms CoreGraphics SF Symbol cache, and runs a single
    /// invisible off-screen backing-store / Liquid Glass shader commit at startup
    /// so the very first real focus popup pays zero cold-start penalty.
    private func warmUpPanelIfNeeded() {
        guard !didWarmUp else { return }
        didWarmUp = true
        let t0 = CACurrentMediaTime()
        if let sf = (NSScreen.main ?? NSScreen.screens.first)?.frame {
            keyView.isPortrait = (sf.height >= sf.width)
        }
        let target = computeTargetFrame()
        if panel.frame != target {
            panel.setFrame(target, display: false)
        }
        layoutContainerSubviews(in: target.size)
        keyView.syncAllLayersNow()
        keyView.warmUpAudioAndSymbols()
        guard !isVisible else { return }
        panel.ignoresMouseEvents = true
        panel.alphaValue = 0.0
        panel.orderFrontRegardless()
        panel.displayIfNeeded()
        let warmMs = (CACurrentMediaTime() - t0) * 1000.0
        opdKbdPerfLog(String(format: "[kbd-perf] prewarm frame=(%.0f,%.0f,%.0f,%.0f) ms=%.1f",
                             target.origin.x, target.origin.y, target.width, target.height, warmMs))
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.08) { [weak self] in
            guard let self, !self.isVisible else { return }
            self.panel.orderOut(nil)
            self.panel.ignoresMouseEvents = false
        }
    }

    func stop() {
        hide(animated: false, manual: false)
        imeIPC?.send(.keyboardState(visible: false, isDocked: false))
        imeIPC?.stop()
        imeIPC = nil
        undoHighlightWork?.cancel()
        undoHighlightWork = nil
        quickType.clear()
        precisionAssist.stop()
        inputSources.stop()
        for o in observers { NotificationCenter.default.removeObserver(o) }
        observers.removeAll()
        for o in dncObservers { DistributedNotificationCenter.default().removeObserver(o) }
        dncObservers.removeAll()
        edgeCapsulePanel?.orderOut(nil)
        edgeCapsulePanel = nil
    }

    private func loadPreferences() {
        let ud = UserDefaults.standard
        if ud.object(forKey: Self.prefKeyTheme) != nil {
            themeMode = OPDKeyboardThemeMode(rawValue: ud.integer(forKey: Self.prefKeyTheme)) ?? .system
        }
        if ud.object(forKey: Self.prefKeyFloat) != nil {
            presentationMode = OPDKeyboardPresentationMode(rawValue: ud.integer(forKey: Self.prefKeyFloat)) ?? .docked
        }
        if ud.object(forKey: Self.prefKeyLandscape) != nil {
            landscapeLayoutStyle = OPDLandscapeLayoutStyle(rawValue: ud.integer(forKey: Self.prefKeyLandscape)) ?? .comfort
        }
        if ud.object(forKey: Self.prefKeyCapsule) != nil {
            showEdgeCapsule = ud.bool(forKey: Self.prefKeyCapsule)
        }
        if ud.object(forKey: Self.prefKeyAutoPopup) != nil {
            autoPopupEnabled = ud.bool(forKey: Self.prefKeyAutoPopup)
        }
        if ud.object(forKey: Self.prefKeyDoubleTap) != nil {
            doubleTapToShowEnabled = ud.bool(forKey: Self.prefKeyDoubleTap)
        }
        if ud.object(forKey: Self.prefKeyExtSilence) != nil {
            silenceOnExternalKeyboard = ud.bool(forKey: Self.prefKeyExtSilence)
        }
        if ud.object(forKey: Self.prefKeySound) != nil {
            keySoundEnabled = ud.bool(forKey: Self.prefKeySound)
        }
        if ud.object(forKey: Self.prefKeyQuickType) != nil {
            quickTypeEnabled = ud.bool(forKey: Self.prefKeyQuickType)
        }
        if ud.object(forKey: Self.prefKeyQuickPath) != nil {
            quickPathEnabled = ud.bool(forKey: Self.prefKeyQuickPath)
        }
        if ud.object(forKey: Self.prefKeyHitBias) != nil {
            dynamicHitBiasEnabled = ud.bool(forKey: Self.prefKeyHitBias)
        }
        if ud.object(forKey: Self.prefKeyLongPress) != nil {
            precisionLongPressRightClick = ud.bool(forKey: Self.prefKeyLongPress)
        }
        if let data = ud.data(forKey: Self.prefKeyCustomSlots),
           let decoded = try? JSONDecoder().decode([OPDCustomShortcut].self, from: data),
           !decoded.isEmpty {
            customShortcuts = decoded
        }
    }

    private func handleRemoteCommand(_ cmd: String) {
        switch cmd {
        case "show":        show(animated: true)
        case "hide":        hide(animated: true, manual: true)
        case "toggle":      toggle()
        case "docked":      presentationMode = .docked
        case "floating":    presentationMode = .floating
        case "split":       presentationMode = .split
        case "landscape:comfort": landscapeLayoutStyle = .comfort
        case "landscape:pro":     landscapeLayoutStyle = .pro
        case "theme:auto":  themeMode = .system
        case "theme:light": themeMode = .light
        case "theme:dark":  themeMode = .dark
        case "context:normal":    applyContextKind(.normal)
        case "context:url":       applyContextKind(.url)
        case "context:email":     applyContextKind(.email)
        case "context:search":    applyContextKind(.search)
        case "context:password":  applyContextKind(.password)
        case "context:terminal":  applyContextKind(.terminal)
        case "context:messaging": applyContextKind(.messaging)
        case "sound:on":      keySoundEnabled = true
        case "sound:off":     keySoundEnabled = false
        case "quicktype:on":  quickTypeEnabled = true
        case "quicktype:off": quickTypeEnabled = false
        case "quickpath:on":  quickPathEnabled = true
        case "quickpath:off": quickPathEnabled = false
        case "hitbias:on":    dynamicHitBiasEnabled = true
        case "hitbias:off":   dynamicHitBiasEnabled = false
        case "layer:letters": keyView.currentLayer = .letters
        case "layer:numbers": keyView.currentLayer = .numbers
        case "layer:symbols": keyView.currentLayer = .symbols
        case "globe:cycle":   keyboardViewDidRequestGlobeTap()
        case "globe:picker":
            if isVisible {
                let anchor = NSRect(x: panel.frame.minX + 95, y: panel.frame.minY + 46, width: 42, height: 36)
                keyboardViewDidRequestGlobePicker(anchorRectInScreen: anchor)
            }
        case "combo:deck":
            if !isVisible { show(animated: false) }
            let anchor = NSRect(x: panel.frame.maxX - 96, y: panel.frame.maxY - 34, width: 84, height: 30)
            keyboardViewDidRequestComboDeck(anchorRectInScreen: anchor)
        case "combo:close":
            dismissPopover()
        case "capsule:on":  showEdgeCapsule = true
        case "capsule:off": showEdgeCapsule = false
        case "autopopup:on":  autoPopupEnabled = true
        case "autopopup:off": autoPopupEnabled = false
        case "doubletap:on":  doubleTapToShowEnabled = true
        case "doubletap:off": doubleTapToShowEnabled = false
        case "extsilence:on":  silenceOnExternalKeyboard = true
        case "extsilence:off": silenceOnExternalKeyboard = false
        case "debug:touch:on":
            keyView.debugTouchLogging = true
            panel.debugEventLogging = true
            focusMonitor?.debugLogging = true
        case "debug:touch:off":
            keyView.debugTouchLogging = false
            panel.debugEventLogging = false
            focusMonitor?.debugLogging = false
        case "ime:ping":
            imeIPC?.send(.imePing)
        case "dump":
            let f = panel.frame
            let winList = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]] ?? []
            var caretWins = 0
            for w in winList {
                let owner = (w[kCGWindowOwnerName as String] as? String) ?? ""
                if owner.contains("OPDInputMethod") || owner.contains("SCIM") {
                    let alpha = (w[kCGWindowAlpha as String] as? Double) ?? 1.0
                    if alpha > 0.01 { caretWins += 1 }
                }
            }
            let obj: [String: Any] = [
                "visible": isVisible,
                "trusted": AXIsProcessTrusted(),
                "mode": presentationMode.rawValue,
                "landscapeStyle": landscapeLayoutStyle.rawValue,
                "isPortrait": keyView.isPortrait,
                "ctx": keyView.inputContextKind.rawValue,
                "isChinese": inputSources.isChineseActive,
                "sourceID": inputSources.currentSourceID,
                "sourceName": inputSources.currentSourceName,
                "isComposing": topBarView.candidateState.isComposing,
                "preedit": topBarView.candidateState.preedit,
                "candidates": topBarView.candidateState.candidates,
                "rebuilds": keyView.keyplaneRebuildCount,
                "qp": quickPathEnabled,
                "hitBias": dynamicHitBiasEnabled,
                "dark": effectiveDark,
                "caretWins": caretWins,
                "pongAgeSec": lastIMEPongTime > 0 ? round((CACurrentMediaTime() - lastIMEPongTime) * 1000) / 1000 : -1,
                "frame": ["x": f.origin.x, "y": f.origin.y, "w": f.width, "h": f.height],
                "grabberH": keyView.grabberRect.height,
                "cursorMode": keyView.cursorTrackpadActive,
                "undoHighlight": topBarView.highlightUndo,
                "gridExpanded": topBarView.isGridExpanded,
                "topBarCount": topBarView.debugItemSnapshots().count,
                "topBarLabels": topBarView.debugItemSnapshots().map { $0.label.isEmpty ? $0.id : $0.label },
                "keyCount": keyView.cells.count,
                "sources": inputSources.sources.map { $0.id },
                "doubleTapEnabled": doubleTapToShowEnabled,
                "hasExternalKeyboard": bridge?.hasExternalHardwareKeyboard ?? false,
                "secureInput": inputSources.isSecureEventInputEnabled,
                "shiftOneShot": keyView.isShiftOneShotActive,
            ]
            if let data = try? JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys]) {
                try? data.write(to: URL(fileURLWithPath: "/tmp/opd-kbd-state.json"))
            }
        case "dump:keys":
            let scrH = (NSScreen.main ?? NSScreen.screens.first)?.frame.height ?? 840
            let scrW = (NSScreen.main ?? NSScreen.screens.first)?.frame.width ?? 1260
            func toTopLeft(_ rect: NSRect, in view: NSView) -> [String: Any] {
                let winR = view.convert(rect, to: nil)
                let scrR = panel.convertToScreen(winR)
                let tlY = scrH - scrR.maxY
                let cx = scrR.midX
                let cy = tlY + scrR.height * 0.5
                return [
                    "x": round(scrR.minX * 10) / 10,
                    "y": round(tlY * 10) / 10,
                    "w": round(scrR.width * 10) / 10,
                    "h": round(scrR.height * 10) / 10,
                    "cx": round(cx * 10) / 10,
                    "cy": round(cy * 10) / 10,
                    "nx": round((cx / max(scrW, 1)) * 10000) / 10000,
                    "ny": round((cy / max(scrH, 1)) * 10000) / 10000,
                ]
            }
            var keysArr: [[String: Any]] = []
            for cell in keyView.cells {
                var d = toTopLeft(cell.frame, in: keyView)
                d["id"] = cell.spec.id
                if case .character(_, _, let lbl, _, let flickLbl, _, _, _) = cell.spec.role {
                    d["label"] = lbl
                    if let fl = flickLbl { d["flick"] = fl }
                }
                keysArr.append(d)
            }
            var candsArr: [[String: Any]] = []
            for c in topBarView.debugCandidateSnapshots() {
                var d = toTopLeft(c.frame, in: topBarView)
                d["idx"] = c.index
                d["text"] = c.text
                candsArr.append(d)
            }
            var itemsArr: [[String: Any]] = []
            for it in topBarView.debugItemSnapshots() {
                var d = toTopLeft(it.frame, in: topBarView)
                d["id"] = it.id
                d["label"] = it.label
                itemsArr.append(d)
            }
            let payload: [String: Any] = [
                "screen": ["w": scrW, "h": scrH],
                "keys": keysArr,
                "candidates": candsArr,
                "topBarItems": itemsArr,
                "grabber": keyView.grabberRect.isEmpty ? [:] : toTopLeft(keyView.grabberRect, in: keyView),
            ]
            if let data = try? JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys]) {
                try? data.write(to: URL(fileURLWithPath: "/tmp/opd-kbd-keys.json"))
            }
        case "status":
            let f = panel.frame
            opdKbdPerfLog(String(format: "[kbd-status] visible=%d trusted=%d mode=%d ctx=%d qt=%d qp=%d sound=%d warm=%d dark=%d capsule=%d auto=%d dbl=%d extkbd=%d frame=(%.0f,%.0f,%.0f,%.0f)",
                                 isVisible ? 1 : 0, AXIsProcessTrusted() ? 1 : 0,
                                 presentationMode.rawValue, keyView.inputContextKind.rawValue,
                                 quickTypeEnabled ? 1 : 0, quickPathEnabled ? 1 : 0, keySoundEnabled ? 1 : 0,
                                 didWarmUp ? 1 : 0, effectiveDark ? 1 : 0, showEdgeCapsule ? 1 : 0,
                                 autoPopupEnabled ? 1 : 0, doubleTapToShowEnabled ? 1 : 0,
                                 (bridge?.hasExternalHardwareKeyboard ?? false) ? 1 : 0,
                                 f.origin.x, f.origin.y, f.width, f.height))
        default:
            if cmd.hasPrefix("snap:") {
                let path = String(cmd.dropFirst(5))
                if let rep = containerView.bitmapImageRepForCachingDisplay(in: containerView.bounds) {
                    containerView.cacheDisplay(in: containerView.bounds, to: rep)
                    if let png = rep.representation(using: .png, properties: [:]) {
                        try? png.write(to: URL(fileURLWithPath: path))
                    }
                }
            }
        }
    }

    func toggle() {
        if isVisible { hide(animated: true, manual: true) }
        else         { show(animated: true) }
    }

    func show(animated: Bool = true, perfContext: OPDFocusPerfContext? = nil) {
        let tShowStart = CACurrentMediaTime()
        visibilityGeneration &+= 1
        dismissPopover()
        applyEffectiveAppearance()
        // Instant CapsLock flag sync without blocking on full Carbon TIS list IPC
        keyView.isCapsLockOn = CGEventSource.flagsState(.hidSystemState).contains(.maskAlphaShift)

        // Context-Aware Layout & Top Bar Sync (fixes Safari showing Terminal shortcuts!)
        let rawCtx = perfContext?.inputContextKind ?? focusMonitor?.lastInputContextKind ?? .normal
        let ctxKind: OPDInputContextKind = inputSources.isSecureEventInputEnabled ? .password : rawCtx
        applyContextKind(ctxKind)
        setCandidateGridExpanded(false)

        // Update orientation flag before computing frame
        let scr = NSScreen.main ?? NSScreen.screens.first
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let vf = scr?.visibleFrame ?? sf
        keyView.isPortrait = (sf.height >= sf.width)

        let ff = perfContext?.focusedFrameInScreen ?? focusMonitor?.lastFocusedFrameInScreen ?? .zero

        // Floating mode: automatically place the floating keyboard in an unobstructed quadrant
        // without moving or resizing the active application window.
        if presentationMode == .floating && !ff.isEmpty {
            let floatSize = NSSize(width: min(352, vf.width - 16), height: 258)
            floatingOrigin = OPDViewportAvoidancePlanner.planFloatingOrigin(
                focusedFrame: ff,
                floatingSize: floatSize,
                visibleScreenFrame: vf
            )
        }

        // Populate QuickType predictions asynchronously (strictly English normal/search/messaging only)
        if quickTypeEnabled && !inputSources.isChineseActive &&
           (ctxKind == .normal || ctxKind == .messaging || ctxKind == .search) {
            focusMonitor?.readTextBeforeCursorAsync { [weak self] text in
                guard let self, self.isVisible, !text.isEmpty else { return }
                self.quickType.updateContext(
                    text,
                    isPassword: false,
                    isChinese: self.inputSources.isChineseActive,
                    isTerminal: false,
                    isURL: false
                )
            }
        } else {
            quickType.clear()
        }

        let target = computeTargetFrame()
        let frameChanged = (panel.frame != target)
        if frameChanged {
            panel.setFrame(target, display: false)
        }
        layoutContainerSubviews(in: target.size)
        panel.ignoresMouseEvents = false

        if !isVisible {
            isVisible = true
            sendIMEKeyboardState()
            updateEdgeCapsuleAppearance()
            onVisibilityChanged?(true)
            // Push 2D direct-touch rect to kernel immediately before animation finishes
            syncDirectTouchRectToKernel(panelFrame: target, force: true)

            if animated {
                containerView.layer?.removeAllAnimations()
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                containerView.layer?.transform = CATransform3DMakeTranslation(0, -26, 0)
                CATransaction.commit()

                panel.alphaValue = 0.02
                panel.orderFrontRegardless()

                // Pure GPU-composited iPadOS 27.0 critically-damped spring slide-up + fade (curve 7 feel)
                let slide = CASpringAnimation(keyPath: "transform")
                slide.mass = 1.0
                slide.stiffness = 380.0
                slide.damping = 36.0
                slide.initialVelocity = 2.0
                slide.fromValue = NSValue(caTransform3D: CATransform3DMakeTranslation(0, -28, 0))
                slide.toValue = NSValue(caTransform3D: CATransform3DIdentity)
                slide.duration = min(0.3833, slide.settlingDuration)
                containerView.layer?.transform = CATransform3DIdentity
                containerView.layer?.add(slide, forKey: "opdShowSlide")

                NSAnimationContext.runAnimationGroup { ctx in
                    ctx.duration = 0.12
                    ctx.timingFunction = CAMediaTimingFunction(name: .easeOut)
                    panel.animator().alphaValue = 1.0
                }
            } else {
                containerView.layer?.removeAllAnimations()
                containerView.layer?.transform = CATransform3DIdentity
                panel.alphaValue = 1.0
                panel.orderFrontRegardless()
            }

            // Position & arm the fixed-frame callout overlay once per show() (zero per-tap window-move IPC)
            calloutOverlay.hide()
            syncCalloutPanelFrame(for: target)
            if !calloutPanel.isVisible {
                calloutPanel.alphaValue = 1.0
                calloutPanel.orderFrontRegardless()
            }

            let tOrderMs = (CACurrentMediaTime() - tShowStart) * 1000.0
            let gen = visibilityGeneration
            DispatchQueue.main.async { [weak self] in
                guard let self, self.visibilityGeneration == gen else { return }
                // Start AVAudioEngine strictly AFTER orderFrontRegardless() & off @MainActor (RC1 fix)
                if self.isVisible {
                    self.keyView.resumeAudio()
                }
                let tCommitMs = (CACurrentMediaTime() - tShowStart) * 1000.0
                if let p = perfContext {
                    let sinceEventMs = (CACurrentMediaTime() - p.tEventStart) * 1000.0
                    let sinceTapMs = (p.tTapDown > 0 && (tShowStart - p.tTapDown) < 0.8)
                        ? (CACurrentMediaTime() - p.tTapDown) * 1000.0
                        : -1.0
                    opdKbdPerfLog(String(
                        format: "[kbd-perf] show trigger=%@ pid=%d role=%@ ax=%.1fms edit=%.1fms order=%.1fms commit=%.1fms event2frame=%.1fms tap2frame=%.1fms resize=%d warm=%d",
                        p.trigger, p.pid, p.role, p.tAxFetchMs, p.tEditableMs,
                        tOrderMs, tCommitMs, sinceEventMs, sinceTapMs,
                        frameChanged ? 1 : 0, self.didWarmUp ? 1 : 0
                    ))
                } else {
                    opdKbdPerfLog(String(
                        format: "[kbd-perf] show trigger=manual order=%.1fms commit=%.1fms resize=%d warm=%d",
                        tOrderMs, tCommitMs, frameChanged ? 1 : 0, self.didWarmUp ? 1 : 0
                    ))
                }
            }
        } else {
            panel.orderFrontRegardless()
            if frameChanged {
                relayoutPanel(animated: animated)
            } else {
                syncDirectTouchRectToKernel(panelFrame: target, force: true)
            }
        }
    }

    func hide(animated: Bool = true, manual: Bool = false) {
        visibilityGeneration &+= 1
        let gen = visibilityGeneration
        dismissPopover()
        keyboardViewDidHideCallout()
        calloutPanel.orderOut(nil)
        keyboardViewDidHideVariants()
        keyView.resetAllInputState(sendClear: true)
        quickType.clear()
        setCandidateGridExpanded(false)
        imeIPC?.send(.clearComposition)
        handleCandidateSnapshot(.empty)
        topBarView.quickTypeCandidates = []
        if !inputSources.isSecureEventInputEnabled {
            applyContextKind(.normal)
        }
        bridge?.clearDirectTouchRect()

        guard isVisible else {
            keyView.suspendAudio()
            return
        }
        isVisible = false
        keyView.suspendAudio()
        sendIMEKeyboardState()
        updateEdgeCapsuleAppearance()
        onVisibilityChanged?(false)
        if manual { onManualDismiss?() }

        if animated {
            let slide = CABasicAnimation(keyPath: "transform")
            slide.fromValue = NSValue(caTransform3D: CATransform3DIdentity)
            slide.toValue = NSValue(caTransform3D: CATransform3DMakeTranslation(0, -22, 0))
            slide.duration = 0.13
            slide.timingFunction = CAMediaTimingFunction(name: .easeIn)
            containerView.layer?.transform = CATransform3DMakeTranslation(0, -22, 0)
            containerView.layer?.add(slide, forKey: "opdHideSlide")

            NSAnimationContext.runAnimationGroup({ ctx in
                ctx.duration = 0.13
                ctx.timingFunction = CAMediaTimingFunction(name: .easeIn)
                panel.animator().alphaValue = 0.0
            }, completionHandler: { [weak self] in
                Task { @MainActor [weak self] in
                    guard let self, self.visibilityGeneration == gen, !self.isVisible else { return }
                    self.panel.orderOut(nil)
                    self.containerView.layer?.removeAllAnimations()
                    self.containerView.layer?.transform = CATransform3DIdentity
                }
            })
        } else {
            containerView.layer?.removeAllAnimations()
            containerView.layer?.transform = CATransform3DIdentity
            panel.orderOut(nil)
        }
    }

    /// True if screenPoint falls inside our keyboard panel or active popover/capsule (for AX focus filtering).
    func containsScreenPoint(_ pt: NSPoint) -> Bool {
        if isVisible && panel.frame.contains(pt) { return true }
        if let p = popoverPanel, p.isVisible && p.frame.contains(pt) { return true }
        if let c = edgeCapsulePanel, c.isVisible && c.frame.contains(pt) { return true }
        return false
    }

    var currentPanelFrame: NSRect { panel.frame }

    private func computeTargetFrame() -> NSRect {
        let scr = opdBuiltinNSScreen(displayID: bridge?.builtinDisplayID ?? 0)
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let vf = scr?.visibleFrame ?? sf

        if presentationMode == .floating {
            let w: CGFloat = min(352, vf.width - 16)
            let h: CGFloat = 258 // includes 38 pt top bar + 22 pt grabber capsule
            var origin = floatingOrigin ?? NSPoint(
                x: vf.maxX - w - 16,
                y: vf.minY + 18
            )
            origin.x = min(max(origin.x, sf.minX + 6), sf.maxX - w - 6)
            origin.y = min(max(origin.y, sf.minY + 6), vf.maxY - h - 6)
            floatingOrigin = origin
            return NSRect(origin: NSPoint(x: round(origin.x), y: round(origin.y)), size: NSSize(width: round(w), height: round(h)))
        } else if presentationMode == .split {
            // Split Thumb Keyboard (iPadOS style): full-width frame with 22% transparent trackpad center gap
            let marginX: CGFloat = 6
            let marginBottom: CGFloat = 6
            let w = min(vf.width - marginX * 2, 1180)
            let rawH = sf.height * 0.34
            let h = min(max(rawH, 240), min(336, sf.height * 0.37))
            let x = sf.midX - w * 0.5
            let y = sf.minY + marginBottom
            return NSRect(x: round(x), y: round(y), width: round(w), height: round(h))
        } else {
            // Docked full-width iPadOS keyboard: 30%..35% screen height across 2.0x / 2.5x / 2.625x & portrait/landscape
            let marginX: CGFloat = 6
            let marginBottom: CGFloat = 6
            let w = min(vf.width - marginX * 2, 980)
            let rawH = sf.height * 0.335
            let h = min(max(rawH, 236), min(336, sf.height * 0.36))
            let x = sf.midX - w * 0.5
            let y = sf.minY + marginBottom
            return NSRect(x: round(x), y: round(y), width: round(w), height: round(h))
        }
    }

    private func relayoutPanel(animated: Bool) {
        let target = computeTargetFrame()
        let scr = opdBuiltinNSScreen(displayID: bridge?.builtinDisplayID ?? 0)
        if let sf = scr?.frame {
            keyView.isPortrait = (sf.height >= sf.width)
        }
        if animated {
            panel.setFrame(target, display: true, animate: false)
            layoutContainerSubviews(in: target.size)
        } else {
            panel.setFrame(target, display: true)
            layoutContainerSubviews(in: target.size)
        }
        syncCalloutPanelFrame(for: target)
        syncDirectTouchRectToKernel(panelFrame: target, force: true)
    }

    func syncDirectTouchRectToKernel(panelFrame: NSRect, force: Bool) {
        let targetFrame: NSRect
        if isVisible {
            targetFrame = panelFrame
        } else if showEdgeCapsule, let cp = edgeCapsulePanel, cp.isVisible {
            // Keep the tiny 48x48 pt floating edge capsule directly tappable even in Trackpad Mode!
            targetFrame = cp.frame
        } else {
            bridge?.clearDirectTouchRect()
            return
        }
        let now = CACurrentMediaTime()
        if !force && (now - lastRectSyncTime) < (1.0 / 30.0) { return }
        lastRectSyncTime = now

        let builtinId = CGDirectDisplayID(bridge?.builtinDisplayID ?? 0)
        let resolvedId = (builtinId != kCGNullDirectDisplay) ? builtinId : opdResolveBuiltinDisplayID()
        let scr = opdBuiltinNSScreen(displayID: resolvedId)
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let rot = Int32(CGDisplayRotation(resolvedId).rounded())
        if isVisible && presentationMode == .split {
            // Dual direct-touch hit zones (left 40.5% & right 40.5% wings); center 19% gap passes straight through!
            let wingW = round(targetFrame.width * 0.405)
            let leftRect = NSRect(x: targetFrame.minX, y: targetFrame.minY, width: wingW, height: targetFrame.height)
            let rightRect = NSRect(x: targetFrame.maxX - wingW, y: targetFrame.minY, width: wingW, height: targetFrame.height)
            _ = bridge?.syncLogicalPanelFrame(leftRect, inScreenFrame: sf, rotationDeg: rot)
            _ = bridge?.syncSecondaryLogicalPanelFrame(rightRect, inScreenFrame: sf, rotationDeg: rot)
        } else {
            _ = bridge?.syncLogicalPanelFrame(targetFrame, inScreenFrame: sf, rotationDeg: rot)
            _ = bridge?.syncSecondaryLogicalPanelFrame(.zero, inScreenFrame: sf, rotationDeg: rot)
        }
    }

    private func applyEffectiveAppearance(force: Bool = false) {
        let nextDark: Bool
        switch themeMode {
        case .light:
            nextDark = false
        case .dark:
            nextDark = true
        case .system:
            let style = UserDefaults.standard.string(forKey: "AppleInterfaceStyle")
            nextDark = (style?.lowercased() == "dark")
        }
        guard force || lastAppliedDark != nextDark else { return }
        effectiveDark = nextDark
        lastAppliedDark = nextDark
        let appAppearance = NSAppearance(named: effectiveDark ? .darkAqua : .aqua)
        panel.appearance = appAppearance
        calloutPanel.appearance = appAppearance
        calloutOverlay.setDark(effectiveDark)
        keyView.isDarkAppearance = effectiveDark
        topBarView.isDarkAppearance = effectiveDark
        candidateGridView.isDarkAppearance = effectiveDark
        updateBackdrop()
        updateEdgeCapsuleAppearance()
    }

    private func updateBackdrop() {
        let radius: CGFloat = (presentationMode == .floating) ? 22 : 20
        let split = (presentationMode == .split)
        let floating = (presentationMode == .floating)
        guard lastBackdropDark != effectiveDark || lastBackdropFloating != floating || lastBackdropRadius != radius || lastBackdropSplit != split else { return }
        lastBackdropDark = effectiveDark
        lastBackdropFloating = floating
        lastBackdropRadius = radius
        lastBackdropSplit = split
        backdropView.configure(isDark: effectiveDark, isFloating: floating, cornerRadius: radius, isSplit: split)
    }

    // -------------------------------------------------------------------------
    // OPDKeyboardViewDelegate
    // -------------------------------------------------------------------------
    func keyboardViewDidRequestDismiss() {
        hide(animated: true, manual: true)
    }

    func keyboardViewDidRequestGlobeTap() {
        dismissPopover()
        inputSources.cycleNextInputSource { [weak self] in
            // Secure Event Input fallback: HID Consumer 0x029D (AC Next Keyboard Layout / Globe)
            _ = self?.bridge?.sendConsumerTap(0x029D)
        }
    }

    func keyboardViewDidRequestGlobePicker(anchorRectInScreen: NSRect) {
        inputSources.refresh()
        let items = inputSources.sources
        guard !items.isEmpty else {
            keyboardViewDidRequestGlobeTap()
            return
        }
        let view = OPDGlobePickerView(sources: items, isDark: effectiveDark) { [weak self] sid in
            guard let self else { return }
            let isZh = items.first(where: { $0.id == sid })?.isChinese ?? false
            if isZh {
                self.inputSources.switchViaGlobeTo(targetID: sid, remainingHops: 4) { [weak self] in
                    _ = self?.bridge?.sendConsumerTap(0x029D)
                }
            } else {
                self.inputSources.selectInputSource(id: sid)
            }
            self.dismissPopover()
        }
        let h = CGFloat(items.count) * 30 + 26
        showNonActivatingPopover(rootView: view, size: NSSize(width: 196, height: h), anchorRectInScreen: anchorRectInScreen)
    }

    func keyboardViewDidRequestModeMenu(anchorRectInScreen: NSRect) {
        let view = OPDDockFloatMenuView(
            currentMode: presentationMode,
            isDark: effectiveDark,
            onChoose: { [weak self] mode in
                self?.dismissPopover()
                self?.presentationMode = mode
            },
            onDismiss: { [weak self] in
                self?.dismissPopover()
                self?.hide(animated: true, manual: true)
            }
        )
        showNonActivatingPopover(rootView: view, size: NSSize(width: 178, height: 146), anchorRectInScreen: anchorRectInScreen)
    }

    func keyboardViewDidRequestEmoji() {
        dismissPopover()
        // Summon macOS native Character Viewer / Emoji Picker (Ctrl + Cmd + Space)
        let mods = OPDHidMod.ctrl | OPDHidMod.cmd
        var keys: [UInt8] = [OPDHidKey.space]
        _ = bridge?.sendKeyStateMods(mods, keys: &keys, count: 1)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.018) { [weak self] in
            _ = self?.bridge?.sendKeyStateMods(0, keys: nil, count: 0)
        }
    }

    func keyboardViewDidRequestComboDeck(anchorRectInScreen: NSRect) {
        if popoverPanel != nil {
            dismissPopover()
            return
        }
        let view = OPDComboDeckPopoverView(
            isDark: effectiveDark,
            onFire: { [weak self] mods, usage in
                guard let self else { return }
                var keys: [UInt8] = [usage]
                _ = self.bridge?.sendKeyStateMods(mods, keys: &keys, count: 1)
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.020) { [weak self] in
                    _ = self?.bridge?.sendKeyStateMods(0, keys: nil, count: 0)
                }
                self.dismissPopover()
            },
            onClose: { [weak self] in
                self?.dismissPopover()
            }
        )
        showNonActivatingPopover(rootView: view, size: NSSize(width: 436, height: 472), anchorRectInScreen: anchorRectInScreen)
    }

    func keyboardViewDidRequestDictation() {
        dismissPopover()
        // Trigger macOS native Dictation (default Globe/Fn double-tap or DictationIM)
        if let src = CGEventSource(stateID: .hidSystemState) {
            for i in 0..<2 {
                let delay = Double(i) * 0.06
                DispatchQueue.main.asyncAfter(deadline: .now() + delay) {
                    let down = CGEvent(keyboardEventSource: src, virtualKey: 63, keyDown: true)
                    let up   = CGEvent(keyboardEventSource: src, virtualKey: 63, keyDown: false)
                    down?.flags = .maskSecondaryFn
                    down?.post(tap: .cghidEventTap)
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.018) {
                        up?.post(tap: .cghidEventTap)
                    }
                }
            }
        }
        opdKbdPerfLog("[kbd] dictation triggered")
    }

    func keyboardViewDidRequestPinchMorph(shrink: Bool) {
        if shrink && presentationMode != .floating {
            presentationMode = .floating
        } else if !shrink && presentationMode != .docked {
            presentationMode = .docked
        }
    }

    func keyboardViewDidBulkDelete() {
        topBarView.highlightUndo = true
        undoHighlightWork?.cancel()
        let work = DispatchWorkItem { [weak self] in
            self?.topBarView.highlightUndo = false
        }
        undoHighlightWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 3.5, execute: work)
    }

    func keyboardViewDidUpdateTypedContext(_ text: String) {
        guard quickTypeEnabled else { return }
        let ctx = keyView.inputContextKind
        quickType.updateContext(
            text,
            isPassword: ctx == .password,
            isChinese: inputSources.isChineseActive,
            isTerminal: ctx == .terminal,
            isURL: ctx == .url
        )
    }

    // MARK: - Context Sync & OPDInputMethod IPC

    private func applyContextKind(_ kind: OPDInputContextKind) {
        let effectiveKind: OPDInputContextKind = inputSources.isSecureEventInputEnabled ? .password : kind
        keyView.inputContextKind = effectiveKind
        topBarView.contextKind = effectiveKind
        if effectiveKind == .password || effectiveKind == .terminal || effectiveKind == .url {
            quickType.clear()
            topBarView.quickTypeCandidates = []
            keyView.clearOneShotModifiers()
        }
        if effectiveKind == .password {
            imeIPC?.send(.clearComposition)
            handleCandidateSnapshot(.empty)
            if inputSources.isChineseActive, !inputSources.isSecureEventInputEnabled,
               let ascii = inputSources.sources.first(where: { !$0.isChinese }) {
                _ = inputSources.selectInputSource(id: ascii.id)
            }
        }
    }

    func notifyExternalKeyboardChanged(_ connected: Bool) {
        imeIPC?.send(.externalKeyboardState(connected: connected))
    }

    private func sendIMEKeyboardState() {
        imeIPC?.send(.keyboardState(visible: isVisible, isDocked: presentationMode != .floating))
        imeIPC?.send(.externalKeyboardState(connected: bridge?.hasExternalHardwareKeyboard ?? false))
    }

    private func handleCandidateSnapshot(_ snap: OPDCandidateSnapshot) {
        let suppressed = (keyView.inputContextKind == .password) || inputSources.isSecureEventInputEnabled
        let effective = suppressed ? .empty : snap
        // Update ONLY topBarView (and candidateGridView only when expanded) — 0 keyplane bitmap rebuilds!
        topBarView.candidateState = effective
        if isCandidateGridExpanded {
            candidateGridView.candidateState = effective
        }
        if !effective.isComposing && isCandidateGridExpanded {
            setCandidateGridExpanded(false)
        }
    }

    private func setCandidateGridExpanded(_ expanded: Bool) {
        isCandidateGridExpanded = expanded
        topBarView.isGridExpanded = expanded
        if expanded {
            candidateGridView.candidateState = topBarView.candidateState
        }
        candidateGridView.isHidden = !expanded
        keyView.isHidden = expanded
    }

    // MARK: - OPDTopBarDelegate

    func topBarDidTriggerAction(_ action: OPDTopBarAction, anchorRectInScreen: NSRect) {
        switch action {
        case .combo(let mods, let usage):
            keyView.sendComboTap(mods: mods, usage: usage)
            if mods == OPDHidMod.cmd && usage == OPDHidKey.z {
                topBarView.highlightUndo = false
            }
        case .literal(let str):
            keyboardViewDidTypeUnicodeText(str)
        case .pasteAndGo:
            keyView.sendComboTap(mods: OPDHidMod.cmd, usage: OPDHidKey.v)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.045) { [weak self] in
                self?.keyView.sendComboTap(mods: 0, usage: OPDHidKey.enter)
            }
        case .clearField:
            keyView.sendComboTap(mods: OPDHidMod.cmd, usage: OPDHidKey.a)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.025) { [weak self] in
                self?.keyView.sendComboTap(mods: 0, usage: OPDHidKey.backspace)
                self?.keyView.clearTypedContext()
                self?.quickType.clear()
            }
        case .quickType(_, let text):
            let partialCount = quickType.currentPartialWord.count
            keyView.replaceTrailingPartialWord(charsToDelete: partialCount, with: text)
            quickType.clear()
        case .openMoreMenu:
            keyboardViewDidRequestComboDeck(anchorRectInScreen: anchorRectInScreen)
        case .spacer:
            break
        }
    }

    func topBarDidSelectCandidate(index: Int, generation: UInt64) {
        imeIPC?.send(.selectCandidate(index: index, generation: generation))
        if isCandidateGridExpanded {
            setCandidateGridExpanded(false)
        }
    }

    func topBarDidTapPreeditRaw() {
        imeIPC?.send(.commitRaw)
        setCandidateGridExpanded(false)
    }

    func topBarDidToggleCandidateGrid() {
        guard topBarView.candidateState.isComposing else { return }
        setCandidateGridExpanded(!isCandidateGridExpanded)
    }

    func topBarDidRequestMoreCandidates() {
        imeIPC?.send(.pageChange(delta: 1))
    }

    func keyboardViewDidTypeUnicodeText(_ text: String) {
        guard !text.isEmpty, let src = CGEventSource(stateID: .hidSystemState) else { return }
        let units = Array(text.utf16)
        var offset = 0
        while offset < units.count {
            let chunkLen = min(16, units.count - offset)
            var slice = Array(units[offset..<(offset + chunkLen)])
            if let down = CGEvent(keyboardEventSource: src, virtualKey: 0, keyDown: true),
               let up = CGEvent(keyboardEventSource: src, virtualKey: 0, keyDown: false) {
                down.keyboardSetUnicodeString(stringLength: chunkLen, unicodeString: &slice)
                up.keyboardSetUnicodeString(stringLength: chunkLen, unicodeString: &slice)
                down.post(tap: .cghidEventTap)
                up.post(tap: .cghidEventTap)
            }
            offset += chunkLen
        }
    }

    func keyboardViewDidShowVariants(_ variants: [OPDKeyVariant], selectedIndex: Int, anchorRectInScreen: NSRect) {
        let w = CGFloat(variants.count) * 38 + 20
        let h: CGFloat = 56
        if variantsPanel == nil {
            let p = OPDNonActivatingPanel(
                contentRect: NSRect(x: 0, y: 0, width: w, height: h),
                styleMask: [.borderless, .nonactivatingPanel],
                backing: .buffered,
                defer: false
            )
            p.isOpaque = false
            p.backgroundColor = .clear
            p.hasShadow = false
            p.ignoresMouseEvents = true
            p.canBecomeVisibleWithoutLogin = true
            p.level = NSWindow.Level(rawValue: Self.keyboardBaseLevel.rawValue + 2)
            p.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
            p.contentView = OPDVariantsBarView(frame: NSRect(x: 0, y: 0, width: w, height: h))
            variantsPanel = p
        }
        guard let vp = variantsPanel, let bar = vp.contentView as? OPDVariantsBarView else { return }
        bar.isDark = effectiveDark
        bar.variants = variants
        bar.selectedIndex = selectedIndex
        let scr = NSScreen.main ?? NSScreen.screens.first
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let x = min(max(anchorRectInScreen.midX - w * 0.5, sf.minX + 6), sf.maxX - w - 6)
        let y = anchorRectInScreen.maxY + 4
        let targetFrame = NSRect(x: round(x), y: round(y), width: w, height: h)
        if vp.frame != targetFrame {
            vp.setFrame(targetFrame, display: false)
        }
        if !vp.isVisible {
            vp.orderFrontRegardless()
        }
    }

    func keyboardViewDidHideVariants() {
        variantsPanel?.orderOut(nil)
    }

    func keyboardViewDidShowCallout(text: String, isFlick: Bool, anchorRectInScreen: NSRect) {
        guard isVisible, !text.isEmpty else {
            calloutOverlay.hide()
            return
        }
        let w = round(max(anchorRectInScreen.width + 16, 56))
        let h: CGFloat = 62
        let scr = NSScreen.main ?? NSScreen.screens.first
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let x = round(min(max(anchorRectInScreen.midX - w * 0.5, sf.minX + 2), sf.maxX - w - 2))
        // Sit right above the pressed keycap so the enlarged glyph is clearly visible above the fingertip
        let y = round(min(anchorRectInScreen.maxY - 4, sf.maxY - h - 4))

        let pf = calloutPanel.frame
        let localRect = NSRect(
            x: round(min(max(x - pf.minX, 0), max(0, pf.width - w))),
            y: round(min(max(y - pf.minY, 0), max(0, pf.height - h))),
            width: w,
            height: h
        )
        calloutOverlay.show(text: text, isFlick: isFlick, isDark: effectiveDark, localRect: localRect)
    }

    func keyboardViewDidHideCallout() {
        // Pure GPU CALayer hide inside fixed-frame overlay (0 WindowServer window-move/alpha IPC)
        calloutOverlay.hide()
    }

    func keyboardViewDidDragFloating(deltaScreen: NSPoint, ended: Bool) {
        guard presentationMode == .floating else { return }
        let scr = NSScreen.main ?? NSScreen.screens.first
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let vf = scr?.visibleFrame ?? sf
        var f = panel.frame
        f.origin.x = min(max(f.origin.x + deltaScreen.x, sf.minX + 4), sf.maxX - f.width - 4)
        f.origin.y = min(max(f.origin.y + deltaScreen.y, sf.minY + 4), vf.maxY - f.height - 4)
        floatingOrigin = f.origin
        panel.setFrameOrigin(NSPoint(x: round(f.origin.x), y: round(f.origin.y)))
        syncCalloutPanelFrame(for: panel.frame)
        syncDirectTouchRectToKernel(panelFrame: panel.frame, force: ended)
    }

    private func showNonActivatingPopover<V: View>(rootView: V, size: NSSize, anchorRectInScreen: NSRect) {
        dismissPopover()
        let p = OPDNonActivatingPanel(
            contentRect: NSRect(origin: .zero, size: size),
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        p.isOpaque = false
        p.backgroundColor = .clear
        p.hasShadow = false
        p.appearance = NSAppearance(named: effectiveDark ? .darkAqua : .aqua)
        p.canBecomeVisibleWithoutLogin = true
        p.level = NSWindow.Level(rawValue: Self.keyboardBaseLevel.rawValue + 1)
        p.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        let host = NSHostingView(rootView: rootView)
        host.sizingOptions = []
        host.frame = NSRect(origin: .zero, size: size)
        p.contentView = host

        let scr = NSScreen.main ?? NSScreen.screens.first
        let sf = scr?.frame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let x = min(max(anchorRectInScreen.midX - size.width * 0.5, sf.minX + 6), sf.maxX - size.width - 6)
        let y = min(anchorRectInScreen.maxY + 4, sf.maxY - size.height - 28)
        p.setFrame(NSRect(x: round(x), y: round(y), width: size.width, height: size.height), display: true)
        p.orderFrontRegardless()
        popoverPanel = p

        popoverGlobalMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown]) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self, let pop = self.popoverPanel else { return }
                if !pop.frame.contains(NSEvent.mouseLocation) {
                    self.dismissPopover()
                }
            }
        }
    }

    func dismissPopover() {
        if let m = popoverGlobalMonitor {
            NSEvent.removeMonitor(m)
            popoverGlobalMonitor = nil
        }
        popoverPanel?.orderOut(nil)
        popoverPanel = nil
    }

    // -------------------------------------------------------------------------
    // Floating Edge Trigger Capsule (Zero-TCC Manual Trigger above SecurityAgent)
    // Auto-hides while the keyboard panel itself is visible so it never overlaps keys.
    // -------------------------------------------------------------------------
    private func updateEdgeCapsuleVisibility() {
        if !showEdgeCapsule || isVisible {
            edgeCapsulePanel?.orderOut(nil)
            syncDirectTouchRectToKernel(panelFrame: panel.frame, force: true)
            return
        }
        if edgeCapsulePanel == nil {
            let rect = NSRect(x: 0, y: 0, width: 48, height: 48)
            let p = OPDNonActivatingPanel(
                contentRect: rect,
                styleMask: [.borderless, .nonactivatingPanel],
                backing: .buffered,
                defer: false
            )
            p.isOpaque = false
            p.backgroundColor = .clear
            p.hasShadow = false
            p.isFloatingPanel = true
            p.hidesOnDeactivate = false
            p.canBecomeVisibleWithoutLogin = true
            p.level = NSWindow.Level(rawValue: Self.keyboardBaseLevel.rawValue + 1)
            p.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]

            let host = NSHostingView(rootView: OPDEdgeCapsuleView(isKeyboardVisible: isVisible, isDark: effectiveDark))
            host.sizingOptions = []
            host.frame = rect
            let drag = OPDEdgeCapsuleDragView(frame: rect)
            drag.addSubview(host)
            drag.onTap = { [weak self] in
                self?.toggle()
            }
            drag.onDragDelta = { [weak self] delta, ended in
                guard let self, let cp = self.edgeCapsulePanel else { return }
                let sf = (NSScreen.main ?? NSScreen.screens.first)?.visibleFrame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
                var o = cp.frame.origin
                o.x = min(max(o.x + delta.x, sf.minX + 4), sf.maxX - cp.frame.width - 4)
                o.y = min(max(o.y + delta.y, sf.minY + 4), sf.maxY - cp.frame.height - 4)
                if ended {
                    // Snap gently to nearest left/right screen edge and remember position
                    o.x = (o.x + cp.frame.width * 0.5 < sf.midX) ? (sf.minX + 6) : (sf.maxX - cp.frame.width - 6)
                    self.customCapsuleOrigin = NSPoint(x: round(o.x), y: round(o.y))
                }
                cp.setFrameOrigin(NSPoint(x: round(o.x), y: round(o.y)))
                if ended {
                    self.syncDirectTouchRectToKernel(panelFrame: self.panel.frame, force: true)
                }
            }
            p.contentView = drag
            edgeCapsuleHost = host
            edgeCapsulePanel = p
            repositionEdgeCapsule()
        }
        updateEdgeCapsuleAppearance()
        edgeCapsulePanel?.orderFrontRegardless()
        syncDirectTouchRectToKernel(panelFrame: panel.frame, force: true)
    }

    private func repositionEdgeCapsule() {
        guard let cp = edgeCapsulePanel else { return }
        let vf = (NSScreen.main ?? NSScreen.screens.first)?.visibleFrame ?? NSRect(x: 0, y: 0, width: 672, height: 1008)
        let origin = customCapsuleOrigin ?? NSPoint(x: round(vf.maxX - cp.frame.width - 6), y: round(vf.minY + 96))
        let clampedX = min(max(origin.x, vf.minX + 4), vf.maxX - cp.frame.width - 4)
        let clampedY = min(max(origin.y, vf.minY + 4), vf.maxY - cp.frame.height - 4)
        cp.setFrameOrigin(NSPoint(x: round(clampedX), y: round(clampedY)))
        syncDirectTouchRectToKernel(panelFrame: panel.frame, force: true)
    }

    private func updateEdgeCapsuleAppearance() {
        if !showEdgeCapsule || isVisible {
            edgeCapsulePanel?.orderOut(nil)
            return
        }
        edgeCapsulePanel?.appearance = NSAppearance(named: effectiveDark ? .darkAqua : .aqua)
        edgeCapsulePanel?.alphaValue = 0.72
        edgeCapsuleHost?.rootView = OPDEdgeCapsuleView(isKeyboardVisible: isVisible, isDark: effectiveDark)
        if edgeCapsulePanel?.isVisible == false {
            edgeCapsulePanel?.orderFrontRegardless()
        }
    }
}
