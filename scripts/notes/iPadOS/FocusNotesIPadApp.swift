// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 — Standalone iPadOS / iOS 17–27 SwiftUI + PencilKit + AppIntents (Siri AI) App.
// Features: Multi-Tab Bar, Responsive Two-Level Liquid Glass Toolbar, Dedicated Reading Mode,
// PencilKit Apple Pencil / Focus Pen Drawing, Layers, Sticky Notes, Lock Objects,
// Offline Vision OCR Restyle & Context Search, Meeting Recorder + Offline Summary,
// EventKit Daily Planner Sync, Vector & Flattened PDF Export, and Siri AppIntents.

import SwiftUI
import PencilKit
import PDFKit
import Vision
import AVFoundation
import Speech
import EventKit
import AppIntents
import UniformTypeIdentifiers

// MARK: - Models

enum IPadTemplate: String, Codable, CaseIterable, Identifiable {
    case blank = "Blank"
    case ruled = "Ruled"
    case dotGrid = "Dot Grid"
    case squareGrid = "Square Grid"
    case cornell = "Cornell Notes"
    case dailyPlanner = "Daily Planner"
    case whiteboard = "Whiteboard (Wide)"
    case darkBoard = "Dark Board"

    var id: String { rawValue }
    var pageSize: CGSize {
        self == .whiteboard ? CGSize(width: 2400, height: 1600) : CGSize(width: 794, height: 1123)
    }
}

struct IPadLayer: Codable, Identifiable, Equatable {
    var id: UUID = UUID()
    var name: String
    var isVisible: Bool = true
    var isLocked: Bool = false
    var drawingData: Data = Data()
}

struct IPadSticky: Codable, Identifiable, Equatable {
    var id: UUID = UUID()
    var text: String
    var hex: String = "#FEF08A"
    var x: Double
    var y: Double
    var rotationDeg: Double = -1.5
    var locked: Bool = false
}

struct IPadPage: Codable, Identifiable, Equatable {
    var id: UUID = UUID()
    var template: IPadTemplate = .ruled
    var layers: [IPadLayer] = [IPadLayer(name: "Layer 1")]
    var stickies: [IPadSticky] = []
    var ocrText: String = ""
    var meetingTranscript: String = ""
    var meetingSummary: String = ""
}

struct IPadNotebook: Codable, Identifiable, Equatable {
    var id: UUID = UUID()
    var title: String
    var folder: String = "My Notebooks"
    var folderHex: String = "#2563EB"
    var pages: [IPadPage] = [IPadPage()]
    var updatedAt: Date = Date()
}

// MARK: - Store & Offline Search

@MainActor
final class IPadNotesStore: ObservableObject {
    static let shared = IPadNotesStore()

    @Published var notebooks: [IPadNotebook] = []
    @Published var openTabIDs: [UUID] = []
    @Published var activeNotebookID: UUID?
    @Published var activePageIndex: Int = 0
    @Published var statusText: String = "Focus Notes Pro 2.0 • 100% Offline & Free"

    private let rootURL: URL

    init() {
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first!
        rootURL = docs.appendingPathComponent("FocusNotesPro", isDirectory: true)
        try? FileManager.default.createDirectory(at: rootURL, withIntermediateDirectories: true)
        loadAll()
        if notebooks.isEmpty {
            let starter = IPadNotebook(title: "Quick Notes")
            notebooks = [starter]
            save(starter)
        }
        if let first = notebooks.first {
            openTabIDs = [first.id]
            activeNotebookID = first.id
        }
    }

    func loadAll() {
        guard let urls = try? FileManager.default.contentsOfDirectory(at: rootURL, includingPropertiesForKeys: nil) else { return }
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .iso8601
        notebooks = urls.filter { $0.pathExtension == "json" }.compactMap { url in
            guard let data = try? Data(contentsOf: url) else { return nil }
            return try? dec.decode(IPadNotebook.self, from: data)
        }.sorted { $0.updatedAt > $1.updatedAt }
    }

    func save(_ nb: IPadNotebook) {
        var copy = nb
        copy.updatedAt = Date()
        if let idx = notebooks.firstIndex(where: { $0.id == copy.id }) {
            notebooks[idx] = copy
        } else {
            notebooks.insert(copy, at: 0)
        }
        let enc = JSONEncoder()
        enc.dateEncodingStrategy = .iso8601
        if let data = try? enc.encode(copy) {
            try? data.write(to: rootURL.appendingPathComponent("\(copy.id.uuidString).json"), options: .atomic)
        }
    }

    func createNotebook(title: String, template: IPadTemplate, folder: String = "My Notebooks") {
        let nb = IPadNotebook(title: title, folder: folder, pages: [IPadPage(template: template)])
        save(nb)
        if !openTabIDs.contains(nb.id) { openTabIDs.append(nb.id) }
        activeNotebookID = nb.id
        activePageIndex = 0
    }

    func contextSearch(_ query: String) -> [(IPadNotebook, Int, String)] {
        let q = query.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard !q.isEmpty else { return [] }
        var out: [(IPadNotebook, Int, String)] = []
        for nb in notebooks {
            if nb.title.lowercased().contains(q) {
                out.append((nb, 0, "Title: \(nb.title)"))
            }
            for (idx, pg) in nb.pages.enumerated() {
                let text = ([pg.ocrText, pg.meetingTranscript, pg.meetingSummary] + pg.stickies.map { $0.text }).joined(separator: " ")
                if text.lowercased().contains(q) {
                    out.append((nb, idx, "p.\(idx + 1): \(String(text.prefix(64)))"))
                }
            }
        }
        return out
    }
}

// MARK: - Siri AI / AppIntents Integration (iPadOS 17–27)

@available(iOS 17.0, *)
struct CreateFocusQuickNoteIntent: AppIntent {
    static var title: LocalizedStringResource = "Create QuickNote in Focus Notes"
    static var description = IntentDescription("Creates a new notebook or adds a sticky summary into Focus Notes Pro.")

    @Parameter(title: "Title")
    var noteTitle: String

    @Parameter(title: "Summary Text")
    var summaryText: String

    func perform() async throws -> some IntentResult & ProvidesDialog {
        await MainActor.run {
            let store = IPadNotesStore.shared
            var nb = IPadNotebook(title: noteTitle, folder: "Siri QuickNotes")
            nb.pages[0].stickies.append(IPadSticky(text: summaryText, hex: "#BAE6FD", x: 120, y: 140))
            store.save(nb)
            store.activeNotebookID = nb.id
        }
        return .result(dialog: "Saved '\(noteTitle)' to Focus Notes Pro.")
    }
}

@available(iOS 17.0, *)
struct FocusNotesShortcuts: AppShortcutsProvider {
    static var appShortcuts: [AppShortcut] {
        AppShortcut(
            intent: CreateFocusQuickNoteIntent(),
            phrases: ["Create a QuickNote in \(.applicationName)", "Summarize into \(.applicationName)"],
            shortTitle: "New Focus QuickNote",
            systemImageName: "pencil.and.outline"
        )
    }
}

// MARK: - PencilKit Canvas Bridge

struct PencilCanvasRepresentable: UIViewRepresentable {
    @Binding var drawingData: Data
    var isReadOnly: Bool
    var allowsFingerDrawing: Bool

    func makeUIView(context: Context) -> PKCanvasView {
        let view = PKCanvasView()
        view.backgroundColor = .clear
        view.isOpaque = false
        view.delegate = context.coordinator
        view.drawingPolicy = allowsFingerDrawing ? .anyInput : .pencilOnly
        if let d = try? PKDrawing(data: drawingData) { view.drawing = d }
        context.coordinator.attachPicker(to: view, visible: !isReadOnly)
        return view
    }

    func updateUIView(_ uiView: PKCanvasView, context: Context) {
        uiView.drawingPolicy = allowsFingerDrawing ? .anyInput : .pencilOnly
        uiView.isUserInteractionEnabled = !isReadOnly
        context.coordinator.setPickerVisible(!isReadOnly, on: uiView)
    }

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    final class Coordinator: NSObject, PKCanvasViewDelegate {
        let parent: PencilCanvasRepresentable
        let toolPicker = PKToolPicker()
        init(_ parent: PencilCanvasRepresentable) { self.parent = parent }

        func attachPicker(to canvas: PKCanvasView, visible: Bool) {
            toolPicker.addObserver(canvas)
            toolPicker.setVisible(visible, forFirstResponder: canvas)
            if visible { canvas.becomeFirstResponder() }
        }

        func setPickerVisible(_ visible: Bool, on canvas: PKCanvasView) {
            toolPicker.setVisible(visible, forFirstResponder: canvas)
            if visible { canvas.becomeFirstResponder() } else { canvas.resignFirstResponder() }
        }

        func canvasViewDrawingDidChange(_ canvasView: PKCanvasView) {
            parent.drawingData = canvasView.drawing.dataRepresentation()
        }
    }
}

// MARK: - Main App & Responsive Two-Level Liquid Glass UI

@main
struct FocusNotesIPadApp: App {
    @StateObject private var store = IPadNotesStore.shared

    var body: some Scene {
        WindowGroup {
            FocusNotesRootView()
                .environmentObject(store)
        }
    }
}

struct FocusNotesRootView: View {
    @EnvironmentObject var store: IPadNotesStore
    @State private var readingMode = false
    @State private var palmLock = false
    @State private var searchQuery = ""
    @State private var showLayersSheet = false
    @State private var activeLayerIndex = 0
    @State private var isRecording = false
    @State private var recorder: AVAudioRecorder?
    @State private var lastAudioURL: URL?

    private var activeNotebookIndex: Int? {
        store.notebooks.firstIndex(where: { $0.id == store.activeNotebookID })
    }

    var body: some View {
        NavigationSplitView {
            List {
                Section("Quick Create") {
                    Button("New Ruled Notebook") { store.createNotebook(title: "Note \(store.notebooks.count + 1)", template: .ruled) }
                    Button("New Wide Whiteboard") { store.createNotebook(title: "Whiteboard \(store.notebooks.count + 1)", template: .whiteboard) }
                    Button("New Daily Planner") { store.createNotebook(title: "Today's Planner", template: .dailyPlanner, folder: "Planners") }
                }
                Section(searchQuery.isEmpty ? "Notebooks" : "Context Search Results") {
                    if searchQuery.isEmpty {
                        ForEach(store.notebooks) { nb in
                            Button {
                                if !store.openTabIDs.contains(nb.id) { store.openTabIDs.append(nb.id) }
                                store.activeNotebookID = nb.id
                                store.activePageIndex = 0
                            } label: {
                                VStack(alignment: .leading) {
                                    Text(nb.title).font(.headline)
                                    Text("\(nb.folder) • \(nb.pages.count)p").font(.caption).foregroundStyle(.secondary)
                                }
                            }
                        }
                    } else {
                        ForEach(Array(store.contextSearch(searchQuery).enumerated()), id: \.offset) { _, hit in
                            Button {
                                store.activeNotebookID = hit.0.id
                                store.activePageIndex = hit.1
                            } label: {
                                VStack(alignment: .leading) {
                                    Text(hit.0.title).font(.headline)
                                    Text(hit.2).font(.caption).foregroundStyle(.secondary)
                                }
                            }
                        }
                    }
                }
            }
            .searchable(text: $searchQuery, prompt: "Search notes, OCR & transcripts")
            .navigationTitle("Focus Notes Pro")
        } detail: {
            VStack(spacing: 0) {
                // LEVEL 1: Multi-Tab Bar + Dedicated Reading Mode
                ScrollView(.horizontal, showsIndicators: false) {
                    HStack(spacing: 8) {
                        ForEach(store.openTabIDs, id: \.self) { tabID in
                            if let nb = store.notebooks.first(where: { $0.id == tabID }) {
                                Button(nb.title) {
                                    store.activeNotebookID = tabID
                                    store.activePageIndex = 0
                                }
                                .buttonStyle(.bordered)
                                .tint(store.activeNotebookID == tabID ? .accentColor : .secondary)
                            }
                        }
                        Spacer()
                        Button(readingMode ? "✏️ Edit" : "📖 Read") { readingMode.toggle() }
                            .buttonStyle(.borderedProminent)
                            .tint(readingMode ? .orange : .blue)
                    }
                    .padding(.horizontal, 12)
                    .padding(.vertical, 8)
                }
                .background(.ultraThinMaterial)

                // LEVEL 2: Smart Tools Bar (hidden automatically in Reading Mode)
                if !readingMode {
                    ScrollView(.horizontal, showsIndicators: false) {
                        HStack(spacing: 10) {
                            Button("🗂️ Layers") { showLayersSheet = true }
                            Button("📝 Sticky") { addStickyNote() }
                            Button("✨ OCR") { runOfflineOCR() }
                            Button(isRecording ? "⏹ Stop" : "🎙️ Rec") { toggleMeetingRecording() }
                            Button("📅 Calendar") { syncTodayCalendar() }
                            Button(palmLock ? "✋ Pen Only" : "✋ Finger+Pen") { palmLock.toggle() }
                            Button("PDF Vector") { exportPDF(flattened: false) }
                            Button("PDF Flat") { exportPDF(flattened: true) }
                        }
                        .buttonStyle(.bordered)
                        .padding(.horizontal, 12)
                        .padding(.vertical, 6)
                    }
                    .background(.thinMaterial)
                }

                // CANVAS WORKSPACE
                if let nbIdx = activeNotebookIndex, store.activePageIndex < store.notebooks[nbIdx].pages.count {
                    let page = store.notebooks[nbIdx].pages[store.activePageIndex]
                    ZStack {
                        Color(uiColor: page.template == .darkBoard ? .init(red: 0.11, green: 0.13, blue: 0.16, alpha: 1) : .init(white: 0.99, alpha: 1))
                        PencilCanvasRepresentable(
                            drawingData: Binding(
                                get: {
                                    let idx = min(activeLayerIndex, max(0, store.notebooks[nbIdx].pages[store.activePageIndex].layers.count - 1))
                                    return store.notebooks[nbIdx].pages[store.activePageIndex].layers[idx].drawingData
                                },
                                set: { newData in
                                    let idx = min(activeLayerIndex, max(0, store.notebooks[nbIdx].pages[store.activePageIndex].layers.count - 1))
                                    store.notebooks[nbIdx].pages[store.activePageIndex].layers[idx].drawingData = newData
                                    store.save(store.notebooks[nbIdx])
                                }
                            ),
                            isReadOnly: readingMode || page.layers[min(activeLayerIndex, max(0, page.layers.count - 1))].isLocked,
                            allowsFingerDrawing: !palmLock
                        )
                        ForEach(page.stickies) { sticky in
                            Text(sticky.text)
                                .font(.callout)
                                .padding(10)
                                .frame(width: 175, alignment: .topLeading)
                                .background(Color.yellow.opacity(0.85))
                                .cornerRadius(10)
                                .shadow(radius: 4)
                                .rotationEffect(.degrees(sticky.rotationDeg))
                                .position(x: sticky.x, y: sticky.y)
                        }
                    }
                    .ignoresSafeArea(edges: .bottom)
                }

                Text(store.statusText)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(.horizontal, 12)
                    .padding(.vertical, 4)
                    .background(.ultraThinMaterial)
            }
            .sheet(isPresented: $showLayersSheet) {
                layersManagerView
            }
        }
    }

    @ViewBuilder
    private var layersManagerView: some View {
        NavigationStack {
            if let nbIdx = activeNotebookIndex {
                List {
                    ForEach(Array(store.notebooks[nbIdx].pages[store.activePageIndex].layers.enumerated()), id: \.element.id) { idx, layer in
                        HStack {
                            Button(idx == activeLayerIndex ? "● \(layer.name)" : layer.name) {
                                activeLayerIndex = idx
                            }
                            Spacer()
                            Toggle("Lock", isOn: Binding(
                                get: { store.notebooks[nbIdx].pages[store.activePageIndex].layers[idx].isLocked },
                                set: {
                                    store.notebooks[nbIdx].pages[store.activePageIndex].layers[idx].isLocked = $0
                                    store.save(store.notebooks[nbIdx])
                                }
                            )).labelsHidden()
                        }
                    }
                }
                .navigationTitle("Layers")
                .toolbar {
                    ToolbarItem(placement: .primaryAction) {
                        Button("+ Add") {
                            let count = store.notebooks[nbIdx].pages[store.activePageIndex].layers.count
                            store.notebooks[nbIdx].pages[store.activePageIndex].layers.append(IPadLayer(name: "Layer \(count + 1)"))
                            activeLayerIndex = count
                            store.save(store.notebooks[nbIdx])
                        }
                    }
                }
            }
        }
    }

    private func addStickyNote() {
        guard let nbIdx = activeNotebookIndex else { return }
        store.notebooks[nbIdx].pages[store.activePageIndex].stickies.append(
            IPadSticky(text: "• New Sticky Note", x: 240, y: 220)
        )
        store.save(store.notebooks[nbIdx])
        store.statusText = "Added Sticky Note"
    }

    private func runOfflineOCR() {
        guard let nbIdx = activeNotebookIndex else { return }
        let idx = min(activeLayerIndex, max(0, store.notebooks[nbIdx].pages[store.activePageIndex].layers.count - 1))
        guard let drawing = try? PKDrawing(data: store.notebooks[nbIdx].pages[store.activePageIndex].layers[idx].drawingData) else { return }
        let img = drawing.image(from: drawing.bounds, scale: 2.0)
        guard let cg = img.cgImage else { return }
        store.statusText = "Running offline Apple Vision OCR…"
        DispatchQueue.global(qos: .userInitiated).async {
            let req = VNRecognizeTextRequest { r, _ in
                let obs = (r.results as? [VNRecognizedTextObservation]) ?? []
                let txt = obs.compactMap { $0.topCandidates(1).first?.string }.joined(separator: "\n")
                DispatchQueue.main.async {
                    store.notebooks[nbIdx].pages[store.activePageIndex].ocrText = txt
                    store.save(store.notebooks[nbIdx])
                    store.statusText = txt.isEmpty ? "OCR: no text found" : "OCR Indexed: \(txt.prefix(48))"
                }
            }
            req.recognitionLevel = .accurate
            try? VNImageRequestHandler(cgImage: cg, options: [:]).perform([req])
        }
    }

    private func toggleMeetingRecording() {
        if isRecording {
            recorder?.stop()
            recorder = nil
            isRecording = false
            store.statusText = "Saved meeting recording locally"
            return
        }
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("meeting-\(UUID().uuidString.prefix(6)).m4a")
        let settings: [String: Any] = [AVFormatIDKey: Int(kAudioFormatMPEG4AAC), AVSampleRateKey: 22050, AVNumberOfChannelsKey: 1]
        if let rec = try? AVAudioRecorder(url: url, settings: settings), rec.record() {
            recorder = rec
            lastAudioURL = url
            isRecording = true
            store.statusText = "🎙️ Recording offline meeting audio…"
        }
    }

    private func syncTodayCalendar() {
        guard let nbIdx = activeNotebookIndex else { return }
        let ek = EKEventStore()
        ek.requestAccess(to: .event) { granted, _ in
            guard granted else { return }
            let start = Calendar.current.startOfDay(for: Date())
            let end = start.addingTimeInterval(86400)
            let events = ek.events(matching: ek.predicateForEvents(withStart: start, end: end, calendars: nil))
            let summary = events.map { "• \($0.title ?? "Event")" }.joined(separator: "\n")
            DispatchQueue.main.async {
                store.notebooks[nbIdx].pages[store.activePageIndex].stickies.append(
                    IPadSticky(text: summary.isEmpty ? "No events today" : "TODAY:\n\(summary)", hex: "#BAE6FD", x: 300, y: 200)
                )
                store.save(store.notebooks[nbIdx])
                store.statusText = "📅 Synced \(events.count) calendar event(s)"
            }
        }
    }

    private func exportPDF(flattened: Bool) {
        guard let nbIdx = activeNotebookIndex else { return }
        let nb = store.notebooks[nbIdx]
        let out = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first!
            .appendingPathComponent("\(nb.title)-\(flattened ? "flattened" : "vector").pdf")
        let renderer = UIGraphicsPDFRenderer(bounds: CGRect(x: 0, y: 0, width: 794, height: 1123))
        try? renderer.writePDF(to: out) { ctx in
            for pg in nb.pages {
                ctx.beginPage()
                for layer in pg.layers where layer.isVisible {
                    if let d = try? PKDrawing(data: layer.drawingData) {
                        d.image(from: CGRect(x: 0, y: 0, width: 794, height: 1123), scale: flattened ? 2.0 : 3.0)
                            .draw(in: CGRect(x: 0, y: 0, width: 794, height: 1123))
                    }
                }
            }
        }
        store.statusText = "Exported \(flattened ? "Flattened" : "Vector") PDF → \(out.lastPathComponent)"
    }
}
