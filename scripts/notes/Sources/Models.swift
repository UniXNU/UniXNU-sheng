// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 — Core Data Models, Folders, HEX Colors, Layers & Auto-Backup Store.

import AppKit
import Foundation
import PDFKit

enum PaperTemplate: String, Codable, CaseIterable {
    case blank = "Blank"
    case ruled = "Ruled"
    case collegeRuled = "College Ruled"
    case dotGrid = "Dot Grid"
    case squareGrid = "Square Grid"
    case cornell = "Cornell Notes"
    case dailyPlanner = "Daily Planner"
    case whiteboard = "Whiteboard (Wide)"
    case creamRuled = "Warm Cream"
    case darkBlackboard = "Dark Board"

    var defaultSize: CGSize {
        switch self {
        case .whiteboard: return CGSize(width: 2400, height: 1600)
        default: return CGSize(width: 794, height: 1123)
        }
    }

    var backgroundColor: NSColor {
        switch self {
        case .creamRuled: return NSColor(red: 0.99, green: 0.965, blue: 0.90, alpha: 1.0)
        case .darkBlackboard: return NSColor(red: 0.11, green: 0.13, blue: 0.16, alpha: 1.0)
        case .whiteboard: return NSColor(red: 0.985, green: 0.99, blue: 0.995, alpha: 1.0)
        default: return NSColor(red: 0.995, green: 0.995, blue: 0.99, alpha: 1.0)
        }
    }

    var lineColor: NSColor {
        switch self {
        case .darkBlackboard: return NSColor(white: 1.0, alpha: 0.14)
        case .creamRuled: return NSColor(red: 0.62, green: 0.56, blue: 0.44, alpha: 0.30)
        case .whiteboard: return NSColor(red: 0.40, green: 0.48, blue: 0.58, alpha: 0.16)
        default: return NSColor(red: 0.30, green: 0.48, blue: 0.78, alpha: 0.24)
        }
    }

    var marginColor: NSColor {
        switch self {
        case .darkBlackboard: return NSColor(red: 0.95, green: 0.45, blue: 0.45, alpha: 0.34)
        default: return NSColor(red: 0.88, green: 0.32, blue: 0.36, alpha: 0.36)
        }
    }
}

enum DrawingTool: Int, CaseIterable {
    case fountainPen = 0
    case ballpointPen = 1
    case highlighter = 2
    case studyTape = 3
    case shape = 4
    case eraser = 5
    case lasso = 6
    case textBox = 7
    case stickyNote = 8
    case laser = 9

    var title: String {
        switch self {
        case .fountainPen: return "Fountain"
        case .ballpointPen: return "Pen"
        case .highlighter: return "Highlight"
        case .studyTape: return "Tape"
        case .shape: return "Diagram"
        case .eraser: return "Eraser"
        case .lasso: return "Lasso"
        case .textBox: return "Text"
        case .stickyNote: return "Sticky"
        case .laser: return "Laser"
        }
    }

    var icon: String {
        switch self {
        case .fountainPen: return "✒️"
        case .ballpointPen: return "🖊️"
        case .highlighter: return "🖍️"
        case .studyTape: return "🩹"
        case .shape: return "📐"
        case .eraser: return "🧽"
        case .lasso: return "🪢"
        case .textBox: return "T"
        case .stickyNote: return "📝"
        case .laser: return "🔴"
        }
    }
}

enum PenTipStyle: String, CaseIterable {
    case ballpoint = "Ballpoint"
    case fountain = "Fountain"
    case feltTip = "Fineliner"
    case pencil = "Pencil"

    var toolKind: String {
        switch self {
        case .ballpoint: return "ballpoint"
        case .fountain: return "fountain"
        case .feltTip: return "felttip"
        case .pencil: return "pencil"
        }
    }
}

enum HighlighterTipStyle: String, CaseIterable {
    case chisel = "Chisel"
    case round = "Round"
}

enum EraserSizePreset: String, CaseIterable {
    case small = "S"
    case medium = "M"
    case large = "L"
    case auto = "AUTO"

    var baseRadius: Double {
        switch self {
        case .small: return 10.0
        case .medium: return 20.0
        case .large: return 34.0
        case .auto: return 18.0
        }
    }
}

enum EraserFilter: String, CaseIterable {
    case all = "Erase All"
    case highlighterOnly = "Highlighter Only"
    case pencilOnly = "Pencil Only"
    case tapeOnly = "Tape Only"
    case inkOnly = "Pen Ink Only"
    case shapesOnly = "Shapes Only"
}

enum ShapeKind: String, Codable, CaseIterable {
    case line = "Line"
    case arrow = "Arrow"
    case rectangle = "Rect"
    case roundedCard = "Card"
    case diamond = "Diamond"
    case ellipse = "Circle"
    case triangle = "Triangle"
}

struct RGBA: Codable, Equatable {
    var r: Double
    var g: Double
    var b: Double
    var a: Double

    var nsColor: NSColor {
        NSColor(red: CGFloat(r), green: CGFloat(g), blue: CGFloat(b), alpha: CGFloat(a))
    }

    var hexString: String {
        let ri = max(0, min(255, Int((r * 255.0).rounded())))
        let gi = max(0, min(255, Int((g * 255.0).rounded())))
        let bi = max(0, min(255, Int((b * 255.0).rounded())))
        return String(format: "#%02X%02X%02X", ri, gi, bi)
    }

    init(_ color: NSColor) {
        let c = color.usingColorSpace(.sRGB) ?? NSColor.black
        r = Double(c.redComponent)
        g = Double(c.greenComponent)
        b = Double(c.blueComponent)
        a = Double(c.alphaComponent)
    }

    init(hex: String) {
        var clean = hex.trimmingCharacters(in: .whitespacesAndNewlines)
        if clean.hasPrefix("#") { clean.removeFirst() }
        var rgb: UInt64 = 0x2563EB
        if clean.count == 6, Scanner(string: clean).scanHexInt64(&rgb) {
            r = Double((rgb >> 16) & 0xFF) / 255.0
            g = Double((rgb >> 8) & 0xFF) / 255.0
            b = Double(rgb & 0xFF) / 255.0
            a = 1.0
        } else {
            r = 0.145; g = 0.388; b = 0.922; a = 1.0
        }
    }

    init(r: Double, g: Double, b: Double, a: Double = 1.0) {
        self.r = r; self.g = g; self.b = b; self.a = a
    }
}

struct NoteLayer: Codable, Equatable, Identifiable {
    var id: UUID
    var name: String
    var isVisible: Bool
    var isLocked: Bool

    static func defaultLayer() -> NoteLayer {
        NoteLayer(id: UUID(), name: "Layer 1", isVisible: true, isLocked: false)
    }
}

struct InkPoint: Codable, Equatable {
    var x: Double
    var y: Double
    var pressure: Double

    var cgPoint: CGPoint { CGPoint(x: x, y: y) }
}

struct InkStroke: Codable, Equatable, Identifiable {
    var id: UUID
    var layerID: UUID?
    var toolKind: String // "fountain", "ballpoint", "felttip", "pencil", "highlighter", "highlighter_round", "tape"
    var color: RGBA
    var width: Double
    var points: [InkPoint]
    var locked: Bool?
    var revealed: Bool? // Study Tape peek/reveal state
    var audioOffsetSec: Double? // Recorded audio timestamp for synchronized stroke replay

    var isLocked: Bool { locked ?? false }
    var isRevealed: Bool { revealed ?? false }

    func boundingBox() -> CGRect {
        guard let first = points.first else { return .zero }
        var minX = first.x, maxX = first.x, minY = first.y, maxY = first.y
        for p in points {
            if p.x < minX { minX = p.x }
            if p.x > maxX { maxX = p.x }
            if p.y < minY { minY = p.y }
            if p.y > maxY { maxY = p.y }
        }
        let pad = max(5.0, width)
        return CGRect(x: minX - pad, y: minY - pad, width: (maxX - minX) + pad * 2, height: (maxY - minY) + pad * 2)
    }
}

struct NoteShape: Codable, Equatable, Identifiable {
    var id: UUID
    var layerID: UUID?
    var kind: ShapeKind
    var color: RGBA
    var fillRGBA: RGBA?
    var width: Double
    var x1: Double
    var y1: Double
    var x2: Double
    var y2: Double
    var rotationDeg: Double?
    var locked: Bool?
    var label: String?

    var isLocked: Bool { locked ?? false }
    var rotation: Double { rotationDeg ?? 0.0 }

    func boundingBox() -> CGRect {
        let minX = min(x1, x2), maxX = max(x1, x2)
        let minY = min(y1, y2), maxY = max(y1, y2)
        let pad = max(8.0, width)
        return CGRect(x: minX - pad, y: minY - pad, width: (maxX - minX) + pad * 2, height: (maxY - minY) + pad * 2)
    }
}

struct NoteTextBox: Codable, Equatable, Identifiable {
    var id: UUID
    var layerID: UUID?
    var text: String
    var color: RGBA
    var fontSize: Double
    var x: Double
    var y: Double
    var width: Double
    var height: Double
    var rotationDeg: Double?
    var locked: Bool?
    var fontName: String?

    var isLocked: Bool { locked ?? false }
    var rotation: Double { rotationDeg ?? 0.0 }
    var frame: CGRect { CGRect(x: x, y: y, width: width, height: height) }
}

struct NoteSticky: Codable, Equatable, Identifiable {
    var id: UUID
    var layerID: UUID?
    var text: String
    var bgHex: String
    var x: Double
    var y: Double
    var width: Double
    var height: Double
    var rotationDeg: Double
    var locked: Bool

    var frame: CGRect { CGRect(x: x, y: y, width: width, height: height) }
}

struct NoteTable: Codable, Equatable, Identifiable {
    var id: UUID
    var layerID: UUID?
    var rows: Int
    var cols: Int
    var cells: [[String]]
    var x: Double
    var y: Double
    var width: Double
    var height: Double
    var locked: Bool

    var frame: CGRect { CGRect(x: x, y: y, width: width, height: height) }
}

struct NoteImageItem: Codable, Equatable, Identifiable {
    var id: UUID
    var layerID: UUID?
    var filename: String
    var x: Double
    var y: Double
    var width: Double
    var height: Double
    var rotationDeg: Double?
    var locked: Bool?

    var isLocked: Bool { locked ?? false }
    var rotation: Double { rotationDeg ?? 0.0 }
    var frame: CGRect { CGRect(x: x, y: y, width: width, height: height) }
}

struct AudioClip: Codable, Equatable, Identifiable {
    var id: UUID
    var filename: String
    var createdAt: Date
    var durationSec: Double
    var transcript: String?
    var summary: String?
}

struct NotePage: Codable, Equatable, Identifiable {
    var id: UUID
    var width: Double
    var height: Double
    var template: PaperTemplate
    var pdfFilename: String?
    var pdfPageIndex: Int?
    var layers: [NoteLayer]?
    var strokes: [InkStroke]
    var shapes: [NoteShape]
    var textBoxes: [NoteTextBox]
    var stickies: [NoteSticky]?
    var tables: [NoteTable]?
    var images: [NoteImageItem]
    var audioClips: [AudioClip]?
    var ocrIndexText: String?

    var effectiveLayers: [NoteLayer] {
        if let existing = layers, !existing.isEmpty { return existing }
        return [NoteLayer.defaultLayer()]
    }

    var effectiveStickies: [NoteSticky] { stickies ?? [] }
    var effectiveTables: [NoteTable] { tables ?? [] }
    var effectiveAudioClips: [AudioClip] { audioClips ?? [] }

    mutating func ensureLayers() -> UUID {
        if layers == nil || layers!.isEmpty {
            let def = NoteLayer.defaultLayer()
            layers = [def]
            return def.id
        }
        return layers![0].id
    }

    func isLayerVisible(_ layerID: UUID?) -> Bool {
        let all = effectiveLayers
        guard let lid = layerID, let found = all.first(where: { $0.id == lid }) else {
            return all.first?.isVisible ?? true
        }
        return found.isVisible
    }

    func isLayerLocked(_ layerID: UUID?) -> Bool {
        let all = effectiveLayers
        guard let lid = layerID, let found = all.first(where: { $0.id == lid }) else {
            return all.first?.isLocked ?? false
        }
        return found.isLocked
    }

    static func blank(template: PaperTemplate = .ruled) -> NotePage {
        let sz = template.defaultSize
        let defLayer = NoteLayer.defaultLayer()
        return NotePage(
            id: UUID(),
            width: Double(sz.width),
            height: Double(sz.height),
            template: template,
            pdfFilename: nil,
            pdfPageIndex: nil,
            layers: [defLayer],
            strokes: [],
            shapes: [],
            textBoxes: [],
            stickies: [],
            tables: [],
            images: [],
            audioClips: [],
            ocrIndexText: nil
        )
    }
}

struct Notebook: Codable, Equatable, Identifiable {
    var id: UUID
    var title: String
    var folder: String
    var coverHex: String
    var defaultTemplate: PaperTemplate
    var createdAt: Date
    var updatedAt: Date
    var pages: [NotePage]
}

// MARK: - Storage, Custom Folder Colors & Battery-Saving Auto-Backup

final class NotesStore {
    static let shared = NotesStore()

    let rootURL: URL
    let assetsURL: URL
    let backupsURL: URL
    private(set) var notebooks: [Notebook] = []
    private var pdfCache: [String: PDFDocument] = [:]
    private var imageCache: [String: NSImage] = [:]

    private let backupDirKey = "FocusNotesBackupDirectory"
    private let backupIntervalMinKey = "FocusNotesBackupIntervalMin"
    private let folderColorsKey = "FocusNotesFolderHexColors"
    private var lastBackupDate: Date = .distantPast

    var backupDirectoryPath: String {
        get { UserDefaults.standard.string(forKey: backupDirKey) ?? backupsURL.path }
        set { UserDefaults.standard.set(newValue, forKey: backupDirKey) }
    }

    /// 0 = Off, 15 = Every 15 min (battery-friendly default), 60 = Hourly
    var backupIntervalMinutes: Int {
        get {
            if UserDefaults.standard.object(forKey: backupIntervalMinKey) == nil { return 15 }
            return UserDefaults.standard.integer(forKey: backupIntervalMinKey)
        }
        set { UserDefaults.standard.set(newValue, forKey: backupIntervalMinKey) }
    }

    var folderColors: [String: String] {
        get { (UserDefaults.standard.dictionary(forKey: folderColorsKey) as? [String: String]) ?? ["My Notebooks": "#2563EB", "PDFs": "#DC2626", "Meetings": "#059669", "Planners": "#D97706"] }
        set { UserDefaults.standard.set(newValue, forKey: folderColorsKey) }
    }

    private init() {
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Documents")
        rootURL = docs.appendingPathComponent("FocusNotes", isDirectory: true)
        assetsURL = rootURL.appendingPathComponent("Assets", isDirectory: true)
        backupsURL = rootURL.appendingPathComponent("Backups", isDirectory: true)
        try? FileManager.default.createDirectory(at: rootURL, withIntermediateDirectories: true)
        try? FileManager.default.createDirectory(at: assetsURL, withIntermediateDirectories: true)
        try? FileManager.default.createDirectory(at: backupsURL, withIntermediateDirectories: true)
        loadAll()
        if notebooks.isEmpty {
            let welcome = createNotebook(title: "Quick Notes", folder: "My Notebooks", template: .ruled, coverHex: "#2563EB")
            save(welcome)
        }
    }

    private func fileURL(for id: UUID) -> URL {
        rootURL.appendingPathComponent("\(id.uuidString).focusnote.json")
    }

    func loadAll() {
        notebooks.removeAll()
        let fm = FileManager.default
        guard let urls = try? fm.contentsOfDirectory(at: rootURL, includingPropertiesForKeys: nil) else { return }
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .iso8601
        for url in urls where url.lastPathComponent.hasSuffix(".focusnote.json") {
            if let data = try? Data(contentsOf: url),
               let nb = try? dec.decode(Notebook.self, from: data) {
                notebooks.append(nb)
            }
        }
        notebooks.sort { $0.updatedAt > $1.updatedAt }
    }

    @discardableResult
    func createNotebook(title: String, folder: String, template: PaperTemplate, coverHex: String) -> Notebook {
        let now = Date()
        let nb = Notebook(
            id: UUID(),
            title: title,
            folder: folder,
            coverHex: coverHex,
            defaultTemplate: template,
            createdAt: now,
            updatedAt: now,
            pages: [NotePage.blank(template: template)]
        )
        notebooks.insert(nb, at: 0)
        save(nb)
        return nb
    }

    func save(_ notebook: Notebook) {
        var updated = notebook
        updated.updatedAt = Date()
        if let idx = notebooks.firstIndex(where: { $0.id == updated.id }) {
            notebooks[idx] = updated
        } else {
            notebooks.insert(updated, at: 0)
        }
        notebooks.sort { $0.updatedAt > $1.updatedAt }
        let enc = JSONEncoder()
        enc.dateEncodingStrategy = .iso8601
        if let data = try? enc.encode(updated) {
            try? data.write(to: fileURL(for: updated.id), options: .atomic)
            maybeAutoBackup(notebook: updated, data: data)
        }
    }

    private func maybeAutoBackup(notebook: Notebook, data: Data) {
        let interval = backupIntervalMinutes
        guard interval > 0 else { return }
        let now = Date()
        guard now.timeIntervalSince(lastBackupDate) >= Double(interval * 60) else { return }
        lastBackupDate = now
        let dir = URL(fileURLWithPath: backupDirectoryPath, isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let safeTitle = notebook.title.replacingOccurrences(of: "/", with: "-")
        let dst = dir.appendingPathComponent("\(safeTitle)-\(notebook.id.uuidString.prefix(8)).focusnote.json")
        try? data.write(to: dst, options: .atomic)
    }

    func runBackupNow() -> Int {
        let dir = URL(fileURLWithPath: backupDirectoryPath, isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let enc = JSONEncoder()
        enc.dateEncodingStrategy = .iso8601
        var count = 0
        for nb in notebooks {
            if let data = try? enc.encode(nb) {
                let safeTitle = nb.title.replacingOccurrences(of: "/", with: "-")
                let dst = dir.appendingPathComponent("\(safeTitle)-\(nb.id.uuidString.prefix(8)).focusnote.json")
                if (try? data.write(to: dst, options: .atomic)) != nil {
                    count += 1
                }
            }
        }
        lastBackupDate = Date()
        return count
    }

    func delete(_ id: UUID) {
        notebooks.removeAll { $0.id == id }
        try? FileManager.default.removeItem(at: fileURL(for: id))
    }

    func setFolderColor(folder: String, hex: String) {
        var map = folderColors
        map[folder] = hex
        folderColors = map
    }

    func colorForFolder(_ folder: String, fallbackHex: String) -> NSColor {
        let hex = folderColors[folder] ?? fallbackHex
        return RGBA(hex: hex).nsColor
    }

    func importAsset(from sourceURL: URL, ext: String) -> String? {
        let name = "\(UUID().uuidString).\(ext)"
        let dst = assetsURL.appendingPathComponent(name)
        do {
            try FileManager.default.copyItem(at: sourceURL, to: dst)
            return name
        } catch {
            return nil
        }
    }

    func newAudioAssetURL() -> (filename: String, url: URL) {
        let name = "rec-\(UUID().uuidString.prefix(8)).m4a"
        return (name, assetsURL.appendingPathComponent(name))
    }

    func audioURL(named filename: String) -> URL {
        assetsURL.appendingPathComponent(filename)
    }

    func saveImageAsset(_ image: NSImage) -> String? {
        guard let tiff = image.tiffRepresentation,
              let rep = NSBitmapImageRep(data: tiff),
              let png = rep.representation(using: .png, properties: [:]) else { return nil }
        let name = "\(UUID().uuidString).png"
        let dst = assetsURL.appendingPathComponent(name)
        do {
            try png.write(to: dst, options: .atomic)
            imageCache[name] = image
            return name
        } catch {
            return nil
        }
    }

    func pdfDocument(named filename: String) -> PDFDocument? {
        if let cached = pdfCache[filename] { return cached }
        let url = assetsURL.appendingPathComponent(filename)
        guard let doc = PDFDocument(url: url) else { return nil }
        pdfCache[filename] = doc
        return doc
    }

    func image(named filename: String) -> NSImage? {
        if let cached = imageCache[filename] { return cached }
        let url = assetsURL.appendingPathComponent(filename)
        guard let img = NSImage(contentsOf: url) else { return nil }
        imageCache[filename] = img
        return img
    }
}
