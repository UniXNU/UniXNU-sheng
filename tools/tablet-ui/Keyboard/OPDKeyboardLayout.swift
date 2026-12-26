// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple HI-Aligned 4-Row Virtual Keyboard Layout Builder for OPD2515 (8.8" OLED).
//
// Orientation & Mode Separation:
//   - Portrait Docked (handheld 2-thumb): minimal 4-row layout — NO left Tab/CapsLock,
//     NO bottom 4 arrow keys, wide spacebar (~45%), spacious letter keys (>= 52 pt @ 2.5x).
//   - Landscape Comfort (default): removes redundant right Cmd and 4 arrow keys.
//   - Landscape Pro (desk/terminal): retains Tab, CapsLock, Ctrl/Opt/Cmd, and arrow cluster.
//   - Floating Mini: compact 4-row layout with prominent bottom Grabber capsule.
//   - Split Thumb: symmetric 40.5% / 19% / 40.5% dual wings.
//
// STRICT VISUAL RULE: ZERO Emoji characters anywhere. Every icon is a native SF Symbol.

import CoreGraphics
import Foundation

enum OPDKeyboardLayer: Int {
    case letters = 0
    case numbers = 1
    case symbols = 2
}

enum OPDLandscapeLayoutStyle: Int, CaseIterable {
    case comfort = 0
    case pro = 1

    var label: String {
        switch self {
        case .comfort: return "舒适"
        case .pro:     return "Pro（含方向键）"
        }
    }
}

enum OPDShortcutBarPage: Int, CaseIterable {
    case quickType = 0
    case daily = 1
    case terminal = 2
    case functionKeys = 3
}

struct OPDKeyVariant: Equatable {
    let display: String
    let usage: UInt8
    let mods: UInt8
    let unicodeText: String?

    init(display: String, usage: UInt8, mods: UInt8, unicodeText: String? = nil) {
        self.display = display
        self.usage = usage
        self.mods = mods
        self.unicodeText = unicodeText
    }
}

enum OPDKeyRole: Equatable {
    case character(
        usage: UInt8,
        primaryShift: Bool,
        label: String,
        shiftedLabel: String?,
        flickLabel: String?,
        flickUsage: UInt8?,
        flickShift: Bool,
        variants: [OPDKeyVariant]
    )
    case modifier(bit: UInt8, symbol: String, compactLabel: String)
    case capsLock
    case backspace
    case forwardDelete
    case enter
    case tab
    case space
    case globe
    case emoji
    case dictation
    case dismiss
    case layerSwitch(target: OPDKeyboardLayer, label: String)
    case arrow(usage: UInt8, symbol: String)
    case combo(mods: UInt8, usage: UInt8, symbol: String?, label: String)
    case shortcutPage(OPDShortcutBarPage)
    case quickTypeCandidate(index: Int, text: String)
    case comboDeck
    case literalText(String)
    case spacer
}

enum OPDKeyStyle: Equatable {
    case standard
    case function
    case accent
    case shortcut
    case spacebar
}

struct OPDKeySpec: Identifiable, Equatable {
    let id: String
    let role: OPDKeyRole
    let style: OPDKeyStyle
    let weight: CGFloat
    let sfSymbol: String?
    let secondaryHint: String?

    init(
        id: String,
        role: OPDKeyRole,
        style: OPDKeyStyle = .standard,
        weight: CGFloat = 1.0,
        sfSymbol: String? = nil,
        secondaryHint: String? = nil
    ) {
        self.id = id
        self.role = role
        self.style = style
        self.weight = weight
        self.sfSymbol = sfSymbol
        self.secondaryHint = secondaryHint
    }
}

struct OPDCustomShortcut: Codable, Equatable, Identifiable {
    let id: String
    var label: String
    var symbol: String?
    var mods: UInt8
    var usage: UInt8

    static let presets: [OPDCustomShortcut] = [
        OPDCustomShortcut(id: "newtab",    label: "新标签",  symbol: "plus.square",      mods: OPDHidMod.cmd,                    usage: 0x17),
        OPDCustomShortcut(id: "cmdpal",    label: "命令板",  symbol: "command.square",   mods: OPDHidMod.cmd | OPDHidMod.shift,  usage: 0x13),
        OPDCustomShortcut(id: "termback",  label: "终端切换", symbol: "apple.terminal",   mods: OPDHidMod.ctrl,                   usage: 0x35),
        OPDCustomShortcut(id: "reload",    label: "刷新",    symbol: "arrow.clockwise",  mods: OPDHidMod.cmd,                    usage: 0x15),
        OPDCustomShortcut(id: "back",      label: "返回",    symbol: "chevron.left",     mods: OPDHidMod.cmd,                    usage: 0x2F),
        OPDCustomShortcut(id: "forward",   label: "前进",    symbol: "chevron.right",    mods: OPDHidMod.cmd,                    usage: 0x30),
        OPDCustomShortcut(id: "quit",      label: "退出",    symbol: "power",            mods: OPDHidMod.cmd,                    usage: 0x14),
        OPDCustomShortcut(id: "shot4",     label: "截屏",    symbol: "camera.viewfinder",mods: OPDHidMod.cmd | OPDHidMod.shift,  usage: 0x21),
        OPDCustomShortcut(id: "forcequit", label: "强制退出", symbol: "xmark.octagon",    mods: OPDHidMod.cmd | OPDHidMod.opt,    usage: 0x29),
    ]

    static let defaultSlots: [OPDCustomShortcut] = [presets[0], presets[1], presets[2]]
}

// Standard USB HID Usage Page 0x07 modifier bits & key codes
enum OPDHidMod {
    static let ctrl:  UInt8 = 0x01
    static let shift: UInt8 = 0x02
    static let opt:   UInt8 = 0x04
    static let cmd:   UInt8 = 0x08
}

enum OPDHidKey {
    static let a: UInt8 = 0x04
    static let c: UInt8 = 0x06
    static let d: UInt8 = 0x07
    static let e: UInt8 = 0x08
    static let f: UInt8 = 0x09
    static let h: UInt8 = 0x0B
    static let k: UInt8 = 0x0E
    static let l: UInt8 = 0x0F
    static let m: UInt8 = 0x10
    static let n: UInt8 = 0x11
    static let p: UInt8 = 0x13
    static let q: UInt8 = 0x14
    static let r: UInt8 = 0x15
    static let s: UInt8 = 0x16
    static let t: UInt8 = 0x17
    static let v: UInt8 = 0x19
    static let w: UInt8 = 0x1A
    static let x: UInt8 = 0x1B
    static let z: UInt8 = 0x1D

    static let num1: UInt8 = 0x1E
    static let num2: UInt8 = 0x1F
    static let num3: UInt8 = 0x20
    static let num4: UInt8 = 0x21
    static let num5: UInt8 = 0x22
    static let num6: UInt8 = 0x23
    static let num7: UInt8 = 0x24
    static let num8: UInt8 = 0x25
    static let num9: UInt8 = 0x26
    static let num0: UInt8 = 0x27

    static let enter: UInt8 = 0x28
    static let escape: UInt8 = 0x29
    static let backspace: UInt8 = 0x2A
    static let tab: UInt8 = 0x2B
    static let space: UInt8 = 0x2C
    static let minus: UInt8 = 0x2D
    static let equal: UInt8 = 0x2E
    static let lBracket: UInt8 = 0x2F
    static let rBracket: UInt8 = 0x30
    static let backslash: UInt8 = 0x31
    static let semicolon: UInt8 = 0x33
    static let quote: UInt8 = 0x34
    static let grave: UInt8 = 0x35
    static let comma: UInt8 = 0x36
    static let period: UInt8 = 0x37
    static let slash: UInt8 = 0x38
    static let capsLock: UInt8 = 0x39

    static let f1: UInt8 = 0x3A
    static let home: UInt8 = 0x4A
    static let pageUp: UInt8 = 0x4B
    static let forwardDelete: UInt8 = 0x4C
    static let end: UInt8 = 0x4D
    static let pageDown: UInt8 = 0x4E
    static let rightArrow: UInt8 = 0x4F
    static let leftArrow: UInt8 = 0x50
    static let downArrow: UInt8 = 0x51
    static let upArrow: UInt8 = 0x52
}

// MARK: - Top Bar Action Model (Context-Pruned, 3–6 items for normal text)

enum OPDTopBarAction: Equatable {
    case combo(mods: UInt8, usage: UInt8)
    case literal(String)
    case pasteAndGo
    case clearField
    case quickType(index: Int, text: String)
    case openMoreMenu
    case spacer
}

struct OPDTopBarItem: Identifiable, Equatable {
    let id: String
    let label: String
    let symbol: String?
    let action: OPDTopBarAction
    let isEmphasized: Bool
    let isFlexible: Bool
    let minWidth: CGFloat

    init(
        id: String,
        label: String = "",
        symbol: String? = nil,
        action: OPDTopBarAction,
        isEmphasized: Bool = false,
        isFlexible: Bool = false,
        minWidth: CGFloat = 44.0
    ) {
        self.id = id
        self.label = label
        self.symbol = symbol
        self.action = action
        self.isEmphasized = isEmphasized
        self.isFlexible = isFlexible
        self.minWidth = minWidth
    }
}

enum OPDKeyboardLayoutBuilder {
    /// Context-pruned top bar items (rendered independently by OPDTopBarView).
    static func topBarItems(
        context: OPDInputContextKind,
        isChinese: Bool,
        quickTypeCandidates: [String],
        compact: Bool,
        highlightUndo: Bool = false
    ) -> [OPDTopBarItem] {
        switch context {
        case .password:
            // Strictly hide ALL predictions & candidates in password fields!
            return [
                OPDTopBarItem(id: "pw_spacer_l", action: .spacer, isFlexible: true, minWidth: 8),
                OPDTopBarItem(id: "pw_paste", label: "粘贴", symbol: "doc.on.clipboard", action: .combo(mods: OPDHidMod.cmd, usage: OPDHidKey.v), minWidth: 64),
                OPDTopBarItem(id: "pw_clear", label: "清空", symbol: "xmark.circle", action: .clearField, minWidth: 64),
                OPDTopBarItem(id: "pw_spacer_r", action: .spacer, isFlexible: true, minWidth: 8),
            ]

        case .url:
            // Suppress Chinese/QuickType suggestions in URL bars; surface URL helpers
            var items: [OPDTopBarItem] = [
                OPDTopBarItem(id: "url_com", label: ".com", action: .literal(".com"), minWidth: 48),
                OPDTopBarItem(id: "url_sl",  label: "/",    action: .literal("/"),    minWidth: 44),
                OPDTopBarItem(id: "url_col", label: ":",    action: .literal(":"),    minWidth: 44),
                OPDTopBarItem(id: "url_sp",  action: .spacer, isFlexible: true, minWidth: 8),
                OPDTopBarItem(id: "url_pg",  label: compact ? "前往" : "粘贴并前往", symbol: "arrow.right.circle", action: .pasteAndGo, isEmphasized: true, minWidth: compact ? 58 : 96),
            ]
            if !compact {
                items.append(OPDTopBarItem(id: "more", symbol: "ellipsis", action: .openMoreMenu, minWidth: 44))
            }
            return items

        case .email:
            var items: [OPDTopBarItem] = [
                OPDTopBarItem(id: "em_at",  label: "@",    action: .literal("@"),    minWidth: 44),
                OPDTopBarItem(id: "em_com", label: ".com", action: .literal(".com"), minWidth: 48),
                OPDTopBarItem(id: "em_dot", label: ".",    action: .literal("."),    minWidth: 44),
                OPDTopBarItem(id: "em_sp",  action: .spacer, isFlexible: true, minWidth: 8),
                OPDTopBarItem(id: "em_paste", label: "粘贴", symbol: "doc.on.clipboard", action: .combo(mods: OPDHidMod.cmd, usage: OPDHidKey.v), minWidth: 56),
            ]
            if !compact {
                items.append(OPDTopBarItem(id: "more", symbol: "ellipsis", action: .openMoreMenu, minWidth: 44))
            }
            return items

        case .terminal:
            // Terminal / code editor strip (zero autocorrect)
            var items: [OPDTopBarItem] = [
                OPDTopBarItem(id: "tm_esc", label: "Esc", action: .combo(mods: 0, usage: OPDHidKey.escape), minWidth: compact ? 38 : 44),
                OPDTopBarItem(id: "tm_tab", label: "Tab", action: .combo(mods: 0, usage: OPDHidKey.tab),    minWidth: compact ? 38 : 44),
                OPDTopBarItem(id: "tm_cc",  label: "⌃C",  action: .combo(mods: OPDHidMod.ctrl, usage: OPDHidKey.c), minWidth: compact ? 36 : 44),
                OPDTopBarItem(id: "tm_cd",  label: "⌃D",  action: .combo(mods: OPDHidMod.ctrl, usage: OPDHidKey.d), minWidth: compact ? 36 : 44),
                OPDTopBarItem(id: "tm_cr",  label: "⌃R",  action: .combo(mods: OPDHidMod.ctrl, usage: OPDHidKey.r), minWidth: compact ? 36 : 44),
            ]
            if !compact {
                items += [
                    OPDTopBarItem(id: "tm_pipe",  label: "|", action: .literal("|"), minWidth: 44),
                    OPDTopBarItem(id: "tm_minus", label: "-", action: .literal("-"), minWidth: 44),
                    OPDTopBarItem(id: "tm_tilde", label: "~", action: .literal("~"), minWidth: 44),
                    OPDTopBarItem(id: "tm_sp", action: .spacer, isFlexible: true, minWidth: 4),
                ]
            }
            items.append(OPDTopBarItem(id: "more", symbol: "ellipsis", action: .openMoreMenu, minWidth: compact ? 36 : 44))
            return items

        case .normal, .messaging, .search:
            var items: [OPDTopBarItem] = [
                OPDTopBarItem(
                    id: "tb_undo",
                    label: (highlightUndo && !compact) ? "撤销" : "",
                    symbol: "arrow.uturn.backward",
                    action: .combo(mods: OPDHidMod.cmd, usage: OPDHidKey.z),
                    isEmphasized: highlightUndo,
                    minWidth: highlightUndo ? (compact ? 44 : 66) : 44
                ),
            ]
            if !compact {
                items.append(OPDTopBarItem(
                    id: "tb_redo",
                    symbol: "arrow.uturn.forward",
                    action: .combo(mods: OPDHidMod.cmd | OPDHidMod.shift, usage: OPDHidKey.z),
                    minWidth: 44
                ))
            }

            let showQT = !isChinese && !quickTypeCandidates.isEmpty
            if showQT {
                for (idx, cand) in quickTypeCandidates.prefix(3).enumerated() {
                    let display = (idx == 0 && quickTypeCandidates.count > 1) ? "\"\(cand)\"" : cand
                    items.append(OPDTopBarItem(
                        id: "qt_\(idx)",
                        label: display,
                        action: .quickType(index: idx, text: cand),
                        isFlexible: true,
                        minWidth: 48
                    ))
                }
            } else {
                items.append(OPDTopBarItem(id: "tb_sp", action: .spacer, isFlexible: true, minWidth: 16))
            }

            if context == .search && !compact {
                items.append(OPDTopBarItem(id: "tb_clear", symbol: "xmark.circle", action: .clearField, minWidth: 44))
            }
            items.append(OPDTopBarItem(
                id: "tb_paste",
                label: compact ? "" : "粘贴",
                symbol: "doc.on.clipboard",
                action: .combo(mods: OPDHidMod.cmd, usage: OPDHidKey.v),
                minWidth: compact ? 44 : 62
            ))
            items.append(OPDTopBarItem(id: "more", symbol: "ellipsis", action: .openMoreMenu, minWidth: 44))
            return items
        }
    }

    private static func normalizeSplitRow(left: [OPDKeySpec], right: [OPDKeySpec], gapID: String) -> [OPDKeySpec] {
        let targetWing: CGFloat = 40.5
        let gapWeight: CGFloat = 19.0
        let leftSum = max(0.01, left.reduce(0) { $0 + $1.weight })
        let rightSum = max(0.01, right.reduce(0) { $0 + $1.weight })
        let scaledLeft = left.map { k in
            OPDKeySpec(id: k.id, role: k.role, style: k.style, weight: k.weight * (targetWing / leftSum), sfSymbol: k.sfSymbol, secondaryHint: k.secondaryHint)
        }
        let scaledRight = right.map { k in
            OPDKeySpec(id: k.id, role: k.role, style: k.style, weight: k.weight * (targetWing / rightSum), sfSymbol: k.sfSymbol, secondaryHint: k.secondaryHint)
        }
        let gap = OPDKeySpec(id: gapID, role: .spacer, style: .standard, weight: gapWeight)
        return scaledLeft + [gap] + scaledRight
    }

    /// Build the 4 main keyboard rows (below the independent OPDTopBarView).
    static func mainRows(
        layer: OPDKeyboardLayer,
        isChinese: Bool,
        compact: Bool,
        isSplit: Bool = false,
        isPortrait: Bool = true,
        landscapeStyle: OPDLandscapeLayoutStyle = .comfort,
        contextKind: OPDInputContextKind = .normal
    ) -> [[OPDKeySpec]] {
        let showDesktopSideKeys = !compact && !isPortrait && !isSplit && (landscapeStyle == .pro)
        let showArrowCluster = !compact && !isPortrait && !isSplit && (landscapeStyle == .pro)
        let baseRows: [[OPDKeySpec]]
        switch layer {
        case .letters:
            baseRows = letterRows(isChinese: isChinese, compact: compact, showSideKeys: showDesktopSideKeys, showArrows: showArrowCluster, isPortrait: isPortrait, contextKind: contextKind)
        case .numbers:
            baseRows = numberRows(isChinese: isChinese, compact: compact, showSideKeys: showDesktopSideKeys, showArrows: showArrowCluster, isPortrait: isPortrait, contextKind: contextKind)
        case .symbols:
            baseRows = symbolRows(isChinese: isChinese, compact: compact, showSideKeys: showDesktopSideKeys, showArrows: showArrowCluster, isPortrait: isPortrait, contextKind: contextKind)
        }
        guard isSplit && !compact else { return baseRows }
        return baseRows.enumerated().map { (rIdx, row) in
            let filtered = row.filter { $0.role != .spacer }
            var left: [OPDKeySpec] = []
            var right: [OPDKeySpec] = []
            if rIdx == 3 {
                let spaceIdx = filtered.firstIndex(where: { $0.role == .space }) ?? (filtered.count / 2)
                left = Array(filtered.prefix(spaceIdx)) + [OPDKeySpec(id: "space_l", role: .space, style: .spacebar, weight: 2.3)]
                right = [OPDKeySpec(id: "space_r", role: .space, style: .spacebar, weight: 2.3)] + Array(filtered.suffix(from: min(filtered.count, spaceIdx + 1)))
            } else {
                let splitIdx = max(1, (filtered.count + 1) / 2)
                left = Array(filtered.prefix(splitIdx))
                right = Array(filtered.suffix(filtered.count - splitIdx))
            }
            return normalizeSplitRow(left: left, right: right, gapID: "split_gap_\(rIdx)")
        }
    }

    private static func returnKey(contextKind: OPDInputContextKind, compact: Bool, weight: CGFloat) -> OPDKeySpec {
        let label = compact ? nil : contextKind.returnKeyLabel
        return OPDKeySpec(
            id: "ret",
            role: .enter,
            style: .accent,
            weight: weight,
            sfSymbol: contextKind.returnKeySymbol,
            secondaryHint: label
        )
    }

    private static func letterRows(
        isChinese: Bool,
        compact: Bool,
        showSideKeys: Bool,
        showArrows: Bool,
        isPortrait: Bool,
        contextKind: OPDInputContextKind
    ) -> [[OPDKeySpec]] {
        let r1: [OPDKeySpec] = (showSideKeys ? [
            OPDKeySpec(id: "tab", role: .tab, style: .function, weight: 1.25, sfSymbol: "arrow.right.to.line"),
        ] : []) + [
            flick("q", 0x14, "q", "Q", "1", OPDHidKey.num1, false, [v("1", OPDHidKey.num1, 0), v("`", OPDHidKey.grave, 0)]),
            flick("w", 0x1A, "w", "W", "2", OPDHidKey.num2, false),
            flick("e", 0x08, "e", "E", "3", OPDHidKey.num3, false, [v("3", OPDHidKey.num3, 0), v("=", OPDHidKey.equal, 0)]),
            flick("r", 0x15, "r", "R", "4", OPDHidKey.num4, false),
            flick("t", 0x17, "t", "T", "5", OPDHidKey.num5, false),
            flick("y", 0x1C, "y", "Y", "6", OPDHidKey.num6, false),
            flick("u", 0x18, "u", "U", "7", OPDHidKey.num7, false),
            flick("i", 0x0C, "i", "I", "8", OPDHidKey.num8, false),
            flick("o", 0x12, "o", "O", "9", OPDHidKey.num9, false),
            flick("p", 0x13, "p", "P", "0", OPDHidKey.num0, false),
        ] + [
            OPDKeySpec(id: "bs", role: .backspace, style: .function, weight: compact ? 1.35 : (showSideKeys ? 1.45 : 1.30), sfSymbol: "delete.left"),
        ]

        let r2Lead: [OPDKeySpec]
        if showSideKeys {
            r2Lead = [OPDKeySpec(id: "caps", role: .capsLock, style: .function, weight: 1.55, sfSymbol: "capslock")]
        } else if !compact {
            // Subtle iPadOS stagger indent on home row without wasting a full CapsLock column
            r2Lead = [OPDKeySpec(id: "r2_pad", role: .spacer, style: .standard, weight: 0.42)]
        } else {
            r2Lead = [OPDKeySpec(id: "r2_pad", role: .spacer, style: .standard, weight: 0.30)]
        }
        let r2: [OPDKeySpec] = r2Lead + [
            flick("a", 0x04, "a", "A", "@", OPDHidKey.num2, true),
            flick("s", 0x16, "s", "S", "#", OPDHidKey.num3, true),
            flick("d", 0x07, "d", "D", "$", OPDHidKey.num4, true),
            flick("f", 0x09, "f", "F", "&", OPDHidKey.num7, true),
            flick("g", 0x0A, "g", "G", "*", OPDHidKey.num8, true),
            flick("h", 0x0B, "h", "H", isChinese ? "（" : "(", OPDHidKey.num9, true, [v("(", OPDHidKey.num9, OPDHidMod.shift), v("[", OPDHidKey.lBracket, 0), v("{", OPDHidKey.lBracket, OPDHidMod.shift)]),
            flick("j", 0x0D, "j", "J", isChinese ? "）" : ")", OPDHidKey.num0, true, [v(")", OPDHidKey.num0, OPDHidMod.shift), v("]", OPDHidKey.rBracket, 0), v("}", OPDHidKey.rBracket, OPDHidMod.shift)]),
            flick("k", 0x0E, "k", "K", "'", OPDHidKey.quote, false),
            flick("l", 0x0F, "l", "L", isChinese ? "“" : "\"", OPDHidKey.quote, true),
        ] + [
            returnKey(contextKind: contextKind, compact: compact, weight: compact ? 1.45 : (showSideKeys ? 1.65 : 1.72)),
        ]

        let commaLbl = isChinese ? "，" : ","
        let dotLbl   = isChinese ? "。" : "."
        let exclamLbl = isChinese ? "！" : "!"
        let questLbl  = isChinese ? "？" : "?"

        var r3: [OPDKeySpec] = [
            OPDKeySpec(id: "lshift", role: .modifier(bit: OPDHidMod.shift, symbol: "shift", compactLabel: "⇧"), style: .function, weight: compact ? 1.30 : (showSideKeys ? 1.45 : 1.25), sfSymbol: "shift"),
            flick("z", 0x1D, "z", "Z", "%", OPDHidKey.num5, true),
            flick("x", 0x1B, "x", "X", "-", OPDHidKey.minus, false),
            flick("c", 0x06, "c", "C", "+", OPDHidKey.equal, true),
            flick("v", 0x19, "v", "V", "=", OPDHidKey.equal, false),
            flick("b", 0x05, "b", "B", isChinese ? "、" : "/", OPDHidKey.slash, false),
            flick("n", 0x11, "n", "N", isChinese ? "；" : ";", OPDHidKey.semicolon, false),
            flick("m", 0x10, "m", "M", isChinese ? "：" : ":", OPDHidKey.semicolon, true),
        ]
        if !compact {
            r3 += [
                OPDKeySpec(id: "comma", role: .character(usage: OPDHidKey.comma, primaryShift: false, label: commaLbl, shiftedLabel: isChinese ? "《" : "<", flickLabel: exclamLbl, flickUsage: OPDHidKey.num1, flickShift: true, variants: [
                    v(commaLbl, OPDHidKey.comma, 0),
                    v(isChinese ? "《" : "<", OPDHidKey.comma, OPDHidMod.shift),
                    v(exclamLbl, OPDHidKey.num1, OPDHidMod.shift),
                    v(isChinese ? "；" : ";", OPDHidKey.semicolon, 0),
                ]), weight: 0.92),
                OPDKeySpec(id: "dot", role: .character(usage: OPDHidKey.period, primaryShift: false, label: dotLbl, shiftedLabel: isChinese ? "》" : ">", flickLabel: questLbl, flickUsage: OPDHidKey.slash, flickShift: true, variants: [
                    v(dotLbl, OPDHidKey.period, 0),
                    v(isChinese ? "》" : ">", OPDHidKey.period, OPDHidMod.shift),
                    v(questLbl, OPDHidKey.slash, OPDHidMod.shift),
                    v(isChinese ? "：" : ":", OPDHidKey.semicolon, OPDHidMod.shift),
                ]), weight: 0.92),
            ]
        }
        r3.append(OPDKeySpec(id: "rshift", role: .modifier(bit: OPDHidMod.shift, symbol: "shift", compactLabel: "⇧"), style: .function, weight: compact ? 1.30 : (showSideKeys ? 1.45 : 1.25), sfSymbol: "shift"))

        let r4 = bottomRow(layer: .letters, compact: compact, isPortrait: isPortrait, showArrows: showArrows, showDesktopMods: !isPortrait && !compact, contextKind: contextKind)
        return [r1, r2, r3, r4]
    }

    private static func numberRows(
        isChinese: Bool,
        compact: Bool,
        showSideKeys: Bool,
        showArrows: Bool,
        isPortrait: Bool,
        contextKind: OPDInputContextKind
    ) -> [[OPDKeySpec]] {
        let r1: [OPDKeySpec] = (showSideKeys ? [
            OPDKeySpec(id: "tab", role: .tab, style: .function, weight: 1.25, sfSymbol: "arrow.right.to.line"),
        ] : []) + [
            sym("1", OPDHidKey.num1, false, "1", "!"),
            sym("2", OPDHidKey.num2, false, "2", "@"),
            sym("3", OPDHidKey.num3, false, "3", "#"),
            sym("4", OPDHidKey.num4, false, "4", "$"),
            sym("5", OPDHidKey.num5, false, "5", "%"),
            sym("6", OPDHidKey.num6, false, "6", "^"),
            sym("7", OPDHidKey.num7, false, "7", "&"),
            sym("8", OPDHidKey.num8, false, "8", "*"),
            sym("9", OPDHidKey.num9, false, "9", "("),
            sym("0", OPDHidKey.num0, false, "0", ")"),
        ] + [
            OPDKeySpec(id: "bs", role: .backspace, style: .function, weight: compact ? 1.35 : 1.35, sfSymbol: "delete.left"),
        ]

        let r2: [OPDKeySpec] = (showSideKeys ? [
            OPDKeySpec(id: "sym_sw1", role: .layerSwitch(target: .symbols, label: "#+="), style: .function, weight: 1.55),
        ] : []) + [
            sym("at",     OPDHidKey.num2,      true,  "@"),
            sym("hash",   OPDHidKey.num3,      true,  "#"),
            sym("dollar", OPDHidKey.num4,      true,  isChinese ? "¥" : "$"),
            sym("amp",    OPDHidKey.num7,      true,  "&"),
            sym("star",   OPDHidKey.num8,      true,  "*"),
            sym("lparen", OPDHidKey.num9,      true,  isChinese ? "（" : "("),
            sym("rparen", OPDHidKey.num0,      true,  isChinese ? "）" : ")"),
            sym("quote",  OPDHidKey.quote,     false, "'"),
            sym("dquote", OPDHidKey.quote,     true,  isChinese ? "“”" : "\""),
        ] + [
            returnKey(contextKind: contextKind, compact: compact, weight: compact ? 1.45 : 1.65),
        ]

        var r3: [OPDKeySpec] = [
            OPDKeySpec(id: "sym_sw2", role: .layerSwitch(target: .symbols, label: "#+="), style: .function, weight: compact ? 1.30 : 1.30),
            sym("pct",   OPDHidKey.num5,      true,  "%"),
            sym("minus", OPDHidKey.minus,     false, "-"),
            sym("plus",  OPDHidKey.equal,     true,  "+"),
            sym("eq",    OPDHidKey.equal,     false, "="),
            sym("slash", OPDHidKey.slash,     false, isChinese ? "、" : "/"),
            sym("semi",  OPDHidKey.semicolon, false, isChinese ? "；" : ";"),
            sym("colon", OPDHidKey.semicolon, true,  isChinese ? "：" : ":"),
        ]
        if !compact {
            r3 += [
                sym("bang",  OPDHidKey.num1,   true,  isChinese ? "！" : "!"),
                sym("quest", OPDHidKey.slash,  true,  isChinese ? "？" : "?"),
            ]
        }
        r3.append(OPDKeySpec(id: "sym_sw3", role: .layerSwitch(target: .symbols, label: "#+="), style: .function, weight: compact ? 1.30 : 1.30))

        return [r1, r2, r3, bottomRow(layer: .numbers, compact: compact, isPortrait: isPortrait, showArrows: showArrows, showDesktopMods: !isPortrait && !compact, contextKind: contextKind)]
    }

    private static func symbolRows(
        isChinese: Bool,
        compact: Bool,
        showSideKeys: Bool,
        showArrows: Bool,
        isPortrait: Bool,
        contextKind: OPDInputContextKind
    ) -> [[OPDKeySpec]] {
        let r1: [OPDKeySpec] = (showSideKeys ? [
            OPDKeySpec(id: "tab", role: .tab, style: .function, weight: 1.25, sfSymbol: "arrow.right.to.line"),
        ] : []) + [
            sym("lb",    OPDHidKey.lBracket,  false, isChinese ? "【" : "["),
            sym("rb",    OPDHidKey.rBracket,  false, isChinese ? "】" : "]"),
            sym("lbr",   OPDHidKey.lBracket,  true,  "{"),
            sym("rbr",   OPDHidKey.rBracket,  true,  "}"),
            sym("hash2", OPDHidKey.num3,      true,  "#"),
            sym("pct2",  OPDHidKey.num5,      true,  "%"),
            sym("caret", OPDHidKey.num6,      true,  "^"),
            sym("star2", OPDHidKey.num8,      true,  "*"),
            sym("plus2", OPDHidKey.equal,     true,  "+"),
            sym("eq2",   OPDHidKey.equal,     false, "="),
        ] + [
            OPDKeySpec(id: "bs", role: .backspace, style: .function, weight: compact ? 1.35 : 1.35, sfSymbol: "delete.left"),
        ]

        let r2: [OPDKeySpec] = (showSideKeys ? [
            OPDKeySpec(id: "num_sw1", role: .layerSwitch(target: .numbers, label: "123"), style: .function, weight: 1.55),
        ] : []) + [
            sym("under", OPDHidKey.minus,     true,  "_"),
            sym("bsl",   OPDHidKey.backslash, false, "\\"),
            sym("pipe",  OPDHidKey.backslash, true,  "|"),
            sym("tilde", OPDHidKey.grave,     true,  "~"),
            sym("lt",    OPDHidKey.comma,     true,  isChinese ? "《" : "<"),
            sym("gt",    OPDHidKey.period,    true,  isChinese ? "》" : ">"),
            sym("grave", OPDHidKey.grave,     false, "`"),
            sym("dot2",  OPDHidKey.period,    false, isChinese ? "。" : "."),
            sym("cma2",  OPDHidKey.comma,     false, isChinese ? "，" : ","),
        ] + [
            returnKey(contextKind: contextKind, compact: compact, weight: compact ? 1.45 : 1.65),
        ]

        var r3: [OPDKeySpec] = [
            OPDKeySpec(id: "num_sw2", role: .layerSwitch(target: .numbers, label: "123"), style: .function, weight: compact ? 1.30 : 1.30),
            sym("s_bang", OPDHidKey.num1,      true,  isChinese ? "！" : "!"),
            sym("s_qst",  OPDHidKey.slash,     true,  isChinese ? "？" : "?"),
            sym("s_at",   OPDHidKey.num2,      true,  "@"),
            sym("s_dlr",  OPDHidKey.num4,      true,  "$"),
            sym("s_amp",  OPDHidKey.num7,      true,  "&"),
            sym("s_qt",   OPDHidKey.quote,     false, "'"),
            sym("s_dqt",  OPDHidKey.quote,     true,  "\""),
        ]
        if !compact {
            r3 += [
                sym("s_sl",  OPDHidKey.slash,     false, "/"),
                sym("s_col", OPDHidKey.semicolon, true,  ":"),
            ]
        }
        r3.append(OPDKeySpec(id: "num_sw3", role: .layerSwitch(target: .numbers, label: "123"), style: .function, weight: compact ? 1.30 : 1.30))

        return [r1, r2, r3, bottomRow(layer: .symbols, compact: compact, isPortrait: isPortrait, showArrows: showArrows, showDesktopMods: !isPortrait && !compact, contextKind: contextKind)]
    }

    private static func bottomRow(
        layer: OPDKeyboardLayer,
        compact: Bool,
        isPortrait: Bool,
        showArrows: Bool,
        showDesktopMods: Bool,
        contextKind: OPDInputContextKind
    ) -> [OPDKeySpec] {
        let swTarget: OPDKeyboardLayer = (layer == .letters) ? .numbers : .letters
        let swLabel = (layer == .letters) ? ".?123" : "ABC"

        if compact {
            return [
                OPDKeySpec(id: "layer_l", role: .layerSwitch(target: swTarget, label: swLabel), style: .function, weight: 1.30),
                OPDKeySpec(id: "globe",   role: .globe, style: .function, weight: 1.0, sfSymbol: "globe"),
                OPDKeySpec(id: "cmd_l",   role: .modifier(bit: OPDHidMod.cmd, symbol: "command", compactLabel: "⌘"), style: .function, weight: 0.95, sfSymbol: "command"),
                OPDKeySpec(id: "space",   role: .space, style: .spacebar, weight: 4.50),
                OPDKeySpec(id: "dismiss", role: .dismiss, style: .function, weight: 1.20, sfSymbol: "keyboard.chevron.compact.down"),
            ]
        }

        if isPortrait {
            // Portrait handheld 2-thumb: minimal 6-key bottom row, wide spacebar (~49% width!)
            var row: [OPDKeySpec] = [
                OPDKeySpec(id: "layer_l", role: .layerSwitch(target: swTarget, label: swLabel), style: .function, weight: 1.28),
                OPDKeySpec(id: "globe",   role: .globe, style: .function, weight: 1.00, sfSymbol: "globe"),
                OPDKeySpec(id: "emoji",   role: .emoji, style: .function, weight: 0.96, sfSymbol: "face.smiling"),
            ]
            if contextKind == .url {
                row.append(OPDKeySpec(id: "space", role: .space, style: .spacebar, weight: 3.90))
                row.append(OPDKeySpec(id: "url_sl", role: .literalText("/"), style: .function, weight: 0.95))
            } else {
                row.append(OPDKeySpec(id: "space", role: .space, style: .spacebar, weight: 5.20))
            }
            row += [
                OPDKeySpec(id: "cmd_l",   role: .modifier(bit: OPDHidMod.cmd, symbol: "command", compactLabel: "⌘"), style: .function, weight: 1.00, sfSymbol: "command"),
                OPDKeySpec(id: "dismiss", role: .dismiss, style: .function, weight: 1.18, sfSymbol: "keyboard.chevron.compact.down"),
            ]
            return row
        }

        // Landscape (Comfort vs Pro)
        var row: [OPDKeySpec] = [
            OPDKeySpec(id: "layer_l", role: .layerSwitch(target: swTarget, label: swLabel), style: .function, weight: 1.18),
            OPDKeySpec(id: "globe",   role: .globe, style: .function, weight: 0.98, sfSymbol: "globe"),
            OPDKeySpec(id: "emoji",   role: .emoji, style: .function, weight: 0.92, sfSymbol: "face.smiling"),
        ]
        if showDesktopMods {
            row += [
                OPDKeySpec(id: "ctrl_l", role: .modifier(bit: OPDHidMod.ctrl, symbol: "control", compactLabel: "⌃"), style: .function, weight: 0.88, sfSymbol: "control"),
                OPDKeySpec(id: "opt_l",  role: .modifier(bit: OPDHidMod.opt,  symbol: "option",  compactLabel: "⌥"), style: .function, weight: 0.88, sfSymbol: "option"),
                OPDKeySpec(id: "cmd_l",  role: .modifier(bit: OPDHidMod.cmd,  symbol: "command", compactLabel: "⌘"), style: .function, weight: 0.96, sfSymbol: "command"),
            ]
        }
        row.append(OPDKeySpec(id: "space", role: .space, style: .spacebar, weight: showArrows ? 4.40 : 6.20))
        if showArrows {
            row += [
                OPDKeySpec(id: "arr_l", role: .arrow(usage: OPDHidKey.leftArrow,  symbol: "arrow.left"),  style: .function, weight: 0.82, sfSymbol: "arrow.left"),
                OPDKeySpec(id: "arr_u", role: .arrow(usage: OPDHidKey.upArrow,    symbol: "arrow.up"),    style: .function, weight: 0.82, sfSymbol: "arrow.up"),
                OPDKeySpec(id: "arr_d", role: .arrow(usage: OPDHidKey.downArrow,  symbol: "arrow.down"),  style: .function, weight: 0.82, sfSymbol: "arrow.down"),
                OPDKeySpec(id: "arr_r", role: .arrow(usage: OPDHidKey.rightArrow, symbol: "arrow.right"), style: .function, weight: 0.82, sfSymbol: "arrow.right"),
            ]
        }
        row.append(OPDKeySpec(id: "dismiss", role: .dismiss, style: .function, weight: 1.15, sfSymbol: "keyboard.chevron.compact.down"))
        return row
    }

    private static func mergedIPadVariants(for keyLabel: String, explicit: [OPDKeyVariant]) -> [OPDKeyVariant] {
        var out = explicit
        var seen = Set(explicit.map { $0.display })
        for sym in OPDIPadOSVariants.variants(for: keyLabel) {
            if seen.insert(sym).inserted {
                out.append(OPDKeyVariant(display: sym, usage: 0, mods: 0, unicodeText: sym))
            }
        }
        return Array(out.prefix(10))
    }

    private static func flick(
        _ id: String,
        _ usage: UInt8,
        _ lower: String,
        _ upper: String,
        _ flickLbl: String,
        _ flickUsage: UInt8,
        _ flickShift: Bool,
        _ variants: [OPDKeyVariant] = []
    ) -> OPDKeySpec {
        let allVars = mergedIPadVariants(for: lower, explicit: variants)
        return OPDKeySpec(
            id: id,
            role: .character(
                usage: usage,
                primaryShift: false,
                label: lower,
                shiftedLabel: upper,
                flickLabel: flickLbl,
                flickUsage: flickUsage,
                flickShift: flickShift,
                variants: allVars
            ),
            style: .standard,
            weight: 1.0
        )
    }

    private static func sym(
        _ id: String,
        _ usage: UInt8,
        _ shift: Bool,
        _ label: String,
        _ flickLbl: String? = nil
    ) -> OPDKeySpec {
        OPDKeySpec(
            id: id,
            role: .character(
                usage: usage,
                primaryShift: shift,
                label: label,
                shiftedLabel: label,
                flickLabel: flickLbl,
                flickUsage: nil,
                flickShift: false,
                variants: []
            ),
            style: .standard,
            weight: 1.0
        )
    }

    private static func v(_ display: String, _ usage: UInt8, _ mods: UInt8) -> OPDKeyVariant {
        OPDKeyVariant(display: display, usage: usage, mods: mods)
    }
}
