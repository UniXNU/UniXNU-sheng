// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal compatibility shims so OPPO Keyboard/*.swift (8 core files) compile and run
// without OPPO's FocusMonitor (AX / OPDUnlock coupled), control center, or hardware stack.

import AppKit
import CoreGraphics

// MARK: - Display resolution helpers (sheng native landscape 3048x2032)

func shengNormalizeDeg(_ deg: Int) -> Int {
    let m = ((deg % 360) + 360) % 360
    switch m {
    case 45..<135:  return 90
    case 135..<225: return 180
    case 225..<315: return 270
    default:        return 0
    }
}

func opdResolveBuiltinDisplayID() -> CGDirectDisplayID {
    var ids = [CGDirectDisplayID](repeating: kCGNullDirectDisplay, count: 16)
    var count: UInt32 = 0
    if CGGetOnlineDisplayList(UInt32(ids.count), &ids, &count) == .success, count > 0 {
        for i in 0..<Int(count) where CGDisplayIsBuiltin(ids[i]) != 0 {
            return ids[i]
        }
        // Geometry fallback: unrotated native panel pixel size 3048x2032.
        for i in 0..<Int(count) {
            let w = Int(CGDisplayPixelsWide(ids[i]))
            let h = Int(CGDisplayPixelsHigh(ids[i]))
            if min(w, h) == 2032 && max(w, h) == 3048 {
                return ids[i]
            }
        }
    }
    return CGMainDisplayID()
}

func opdBuiltinNSScreen(displayID: UInt32 = 0) -> NSScreen? {
    let targetID = displayID != 0 ? displayID : UInt32(opdResolveBuiltinDisplayID())
    if let match = NSScreen.screens.first(where: {
        ($0.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber)?.uint32Value == targetID
    }) {
        return match
    }
    return NSScreen.screens.first ?? NSScreen.main
}

// MARK: - Input context kinds (mirror OPDFocusMonitor.swift enum contract)

enum OPDInputContextKind: Int, Equatable, Sendable {
    case normal = 0
    case url = 1
    case email = 2
    case search = 3
    case password = 4
    case terminal = 5
    case messaging = 6

    var returnKeyLabel: String {
        switch self {
        case .url:       return "前往"
        case .search:    return "搜索"
        case .messaging: return "发送"
        case .password, .email: return "完成"
        case .terminal, .normal: return "换行"
        }
    }

    var returnKeySymbol: String {
        switch self {
        case .url:       return "arrow.right"
        case .search:    return "magnifyingglass"
        case .messaging: return "paperplane.fill"
        case .password, .email: return "checkmark"
        case .terminal, .normal: return "return"
        }
    }
}

// MARK: - FocusMonitor stubs (OPDKeyboardPanel optional references only)

@available(macOS 26.0, *)
struct OPDFocusPerfContext {
    let trigger: String
    let pid: pid_t
    let role: String
    let tTapDown: CFTimeInterval
    let tEventStart: CFTimeInterval
    let tAxFetchMs: Double
    let tEditableMs: Double
    var focusedFrameInScreen: NSRect = .zero
    var inputContextKind: OPDInputContextKind = .normal
}

/// Route A does not run OPDFocusMonitor (it requires Accessibility and hooks into OPDUnlock).
/// This inert stub satisfies OPDKeyboardPanel's optional focusMonitor hooks; keyboard is
/// shown/hidden via the menu bar, edge capsule, Carbon hotkey, or external input source settings.
@available(macOS 26.0, *)
@MainActor
final class OPDFocusMonitor {
    var onFocusedElementChanged: ((OPDInputContextKind) -> Void)?
    var debugLogging: Bool = false
    private(set) var lastFocusedFrameInScreen: NSRect = .zero
    private(set) var lastInputContextKind: OPDInputContextKind = .normal

    func readTextBeforeCursorAsync(completion: @escaping @MainActor (String) -> Void) {
        completion("")
    }
}
