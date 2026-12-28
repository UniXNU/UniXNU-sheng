// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 — Main macOS Application, Multi-Tab Bar, Two-Level Liquid Glass Toolbar,
// Reading Mode, Context Search, Layers Manager, Meeting Assistant, Calendar Sync, AI Connector & Auto-Backup.

import AppKit
import Foundation
import PDFKit
import UniformTypeIdentifiers

@main
struct FocusNotesMain {
    static func main() {
        let app = NSApplication.shared
        let delegate = FocusNotesAppDelegate()
        app.delegate = delegate
        app.setActivationPolicy(.regular)
        app.activate(ignoringOtherApps: true)
        app.run()
    }
}

final class FocusNotesAppDelegate: NSObject, NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate, NSSearchFieldDelegate {
    private var window: NSWindow!
    private var sidebarView: NSVisualEffectView!
    private var sidebarWidthConstraint: NSLayoutConstraint!
    private var sidebarVisible: Bool = true
    private var readingMode: Bool = false

    private var tableView: NSTableView!
    private var searchField: NSSearchField!
    private var searchResults: [(notebook: Notebook, pageIndex: Int, snippet: String)] = []
    private var isSearching: Bool = false

    private var tabBarStack: NSStackView!
    private var row2Glass: NSVisualEffectView!
    private var row2HeightConstraint: NSLayoutConstraint!

    private var scrollView: NSScrollView!
    private var docView: CenteredCanvasDocumentView!
    private var canvas: NoteCanvasView!

    private var pageIndicatorLabel: NSTextField!
    private var statusLabel: NSTextField!
    private var zoomLabel: NSTextField!
    private var layerIndicatorButton: NSButton!

    private var toolButtons: [DrawingTool: NSButton] = [:]
    private var shapePopup: NSPopUpButton!
    private var eraserPopup: NSPopUpButton!
    private var templatePopup: NSPopUpButton!
    private var widthSlider: NSSlider!
    private var palmButton: NSButton!
    private var snapButton: NSButton!
    private var rulerButton: NSButton!
    private var readingModeButton: NSButton!
    private var recordButton: NSButton!
    private var replayButton: NSButton!
    private var customColorWell: NSColorWell!
    private var pagesGridButton: NSButton!
    private var activePopover: NSPopover?
    private var quickColorPill: FloatingQuickColorPill!
    private var floatingDock: FloatingBottomToolDock!
    private var restoreDockBtn: NSButton!

    // Multi-Tab State
    private var openNotebookIDs: [UUID] = []
    private var activeNotebookIndex: Int = 0
    private var activePageIndex: Int = 0
    private var undoStack: [NotePage] = []
    private var redoStack: [NotePage] = []

    private let audioController = MeetingAudioController()

    private let paletteColors: [(String, NSColor)] = [
        ("Ink", NSColor(red: 0.10, green: 0.12, blue: 0.18, alpha: 1.0)),
        ("Blue", NSColor(red: 0.11, green: 0.36, blue: 0.88, alpha: 1.0)),
        ("Red", NSColor(red: 0.86, green: 0.17, blue: 0.22, alpha: 1.0)),
        ("Green", NSColor(red: 0.08, green: 0.56, blue: 0.34, alpha: 1.0)),
        ("Amber", NSColor(red: 0.94, green: 0.62, blue: 0.06, alpha: 1.0)),
        ("Violet", NSColor(red: 0.50, green: 0.22, blue: 0.85, alpha: 1.0)),
        ("Yellow", NSColor(red: 0.99, green: 0.88, blue: 0.20, alpha: 1.0)),
        ("White", NSColor(white: 0.98, alpha: 1.0)),
    ]

    private let stickyPresets: [(String, String)] = [
        ("Yellow", "#FEF08A"),
        ("Mint", "#BBF7D0"),
        ("Sky", "#BAE6FD"),
        ("Pink", "#FBCFE8"),
        ("Lavender", "#DDD6FE"),
    ]

    private var currentNotebook: Notebook? {
        guard activeNotebookIndex >= 0, activeNotebookIndex < NotesStore.shared.notebooks.count else { return nil }
        return NotesStore.shared.notebooks[activeNotebookIndex]
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        setupMenus()
        setupAudioCallbacks()
        setupWindow()
        if let first = NotesStore.shared.notebooks.first {
            openNotebookIDs = [first.id]
        }
        loadActiveNotebook(index: 0, pageIndex: 0)
        rebuildTabBar()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func application(_ sender: NSApplication, openFile filename: String) -> Bool {
        let url = URL(fileURLWithPath: filename)
        if url.pathExtension.lowercased() == "pdf" {
            importPDF(from: url)
            return true
        }
        return false
    }

    private func setupAudioCallbacks() {
        audioController.onStatus = { [weak self] msg in
            self?.setStatus(msg)
        }
        audioController.onPlaybackTick = { [weak self] time in
            self?.canvas.audioReplayTime = time
        }
    }

    private func makeMenuItem(_ title: String, action: Selector, key: String = "", mods: NSEvent.ModifierFlags = [.command]) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: action, keyEquivalent: key)
        item.keyEquivalentModifierMask = mods
        item.target = self
        return item
    }

    private func setupMenus() {
        let mainMenu = NSMenu()

        // App Menu
        let appItem = NSMenuItem()
        let appMenu = NSMenu()
        appMenu.addItem(makeMenuItem("About Focus Notes Pro 2.0", action: #selector(showAbout)))
        appMenu.addItem(NSMenuItem.separator())
        appMenu.addItem(makeMenuItem("Auto-Backup Settings…", action: #selector(showBackupSettings), key: ","))
        appMenu.addItem(NSMenuItem.separator())
        appMenu.addItem(NSMenuItem(title: "Quit Focus Notes", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
        appItem.submenu = appMenu
        mainMenu.addItem(appItem)

        // File Menu
        let fileItem = NSMenuItem()
        let fileMenu = NSMenu(title: "File")
        fileMenu.addItem(makeMenuItem("New Notebook", action: #selector(createNewNotebook), key: "n"))
        fileMenu.addItem(makeMenuItem("New Whiteboard (Wide)", action: #selector(createNewWhiteboard), key: "w", mods: [.command, .shift]))
        fileMenu.addItem(makeMenuItem("New Daily Planner", action: #selector(createNewPlanner), key: "d", mods: [.command, .shift]))
        fileMenu.addItem(makeMenuItem("New Page", action: #selector(addNewPage), key: "t"))
        fileMenu.addItem(NSMenuItem.separator())
        fileMenu.addItem(makeMenuItem("Import PDF…", action: #selector(importPDFAction), key: "i"))
        fileMenu.addItem(makeMenuItem("Insert Image…", action: #selector(insertImageAction), key: "i", mods: [.command, .shift]))
        fileMenu.addItem(NSMenuItem.separator())
        fileMenu.addItem(makeMenuItem("Export Vector PDF (Sharp Zoom)…", action: #selector(exportVectorPDFAction), key: "e"))
        fileMenu.addItem(makeMenuItem("Export Flattened PDF (Exact Look)…", action: #selector(exportFlattenedPDFAction), key: "e", mods: [.command, .shift]))
        fileMenu.addItem(NSMenuItem.separator())
        fileMenu.addItem(makeMenuItem("Run Backup Now", action: #selector(runBackupNowAction), key: "b", mods: [.command, .shift]))
        fileItem.submenu = fileMenu
        mainMenu.addItem(fileItem)

        // Edit Menu
        let editItem = NSMenuItem()
        let editMenu = NSMenu(title: "Edit")
        editMenu.addItem(makeMenuItem("Undo", action: #selector(undoAction), key: "z"))
        editMenu.addItem(makeMenuItem("Redo", action: #selector(redoAction), key: "z", mods: [.command, .shift]))
        editMenu.addItem(NSMenuItem.separator())
        editMenu.addItem(makeMenuItem("Smart Restyle Handwriting (Vision OCR)", action: #selector(restyleHandwritingAction), key: "r", mods: [.command, .shift]))
        editMenu.addItem(makeMenuItem("Straighten & Smooth Strokes", action: #selector(straightenStrokesAction)))
        editMenu.addItem(makeMenuItem("Lock / Unlock Selected Object", action: #selector(toggleLockSelectionAction), key: "l"))
        editMenu.addItem(makeMenuItem("Rotate Selected +15°", action: #selector(rotateSelectionCWAction), key: "]"))
        editMenu.addItem(makeMenuItem("Rotate Selected -15°", action: #selector(rotateSelectionCCWAction), key: "["))
        editMenu.addItem(makeMenuItem("Delete Selected", action: #selector(deleteSelectionAction)))
        editMenu.addItem(NSMenuItem.separator())
        editMenu.addItem(makeMenuItem("Clear Current Page", action: #selector(clearPageAction)))
        editItem.submenu = editMenu
        mainMenu.addItem(editItem)

        // Insert & Smart Menu
        let smartItem = NSMenuItem()
        let smartMenu = NSMenu(title: "Smart")
        smartMenu.addItem(makeMenuItem("Insert Table (3×3)", action: #selector(insertTableAction)))
        smartMenu.addItem(makeMenuItem("Add Connected Diagram Node", action: #selector(addConnectedNodeAction)))
        smartMenu.addItem(makeMenuItem("Manage Layers…", action: #selector(showLayersSheet)))
        smartMenu.addItem(NSMenuItem.separator())
        smartMenu.addItem(makeMenuItem("Pen Settings (Ballpoint/Fountain/Fineliner/Pencil & Gestures)…", action: #selector(showPenSettingsSheet)))
        smartMenu.addItem(makeMenuItem("Highlighter Settings (Chisel/Round & Straight Lines)…", action: #selector(showHighlighterSettingsSheet)))
        smartMenu.addItem(makeMenuItem("Eraser Settings (S/M/L/AUTO, Partial Trim & Selective Erase)…", action: #selector(showEraserSettingsSheet)))
        smartMenu.addItem(makeMenuItem("Toggle Translucent Ruler", action: #selector(toggleRulerAction)))
        smartMenu.addItem(makeMenuItem("Rotate Ruler +15°", action: #selector(rotateRulerCWAction)))
        let stickyColorItem = NSMenuItem(title: "Sticky Note Color", action: nil, keyEquivalent: "")
        let stickySub = NSMenu(title: "Sticky Note Color")
        for (idx, preset) in stickyPresets.enumerated() {
            let item = makeMenuItem("\(preset.0) (\(preset.1))", action: #selector(selectStickyPreset(_:)))
            item.tag = idx
            stickySub.addItem(item)
        }
        stickyColorItem.submenu = stickySub
        smartMenu.addItem(stickyColorItem)
        smartMenu.addItem(NSMenuItem.separator())
        smartMenu.addItem(makeMenuItem("Start / Stop Meeting Recording", action: #selector(toggleRecordingAction)))
        smartMenu.addItem(makeMenuItem("Replay Audio with Strokes", action: #selector(togglePlaybackAction)))
        smartMenu.addItem(makeMenuItem("Transcribe & Summarize Audio Offline", action: #selector(transcribeAudioAction)))
        smartMenu.addItem(NSMenuItem.separator())
        smartMenu.addItem(makeMenuItem("Sync Today's Calendar to Page", action: #selector(syncCalendarAction)))
        smartMenu.addItem(makeMenuItem("Index Current Page Handwriting (OCR)", action: #selector(indexCurrentPageOCR)))
        smartMenu.addItem(NSMenuItem.separator())
        smartMenu.addItem(makeMenuItem("Copy Page Markdown for ChatGPT / Claude / Siri", action: #selector(copyPageForAIAction)))
        smartMenu.addItem(makeMenuItem("Import AI Markdown / Table / Diagram…", action: #selector(importAIMarkdownAction)))
        smartItem.submenu = smartMenu
        mainMenu.addItem(smartItem)

        // View Menu
        let viewItem = NSMenuItem()
        let viewMenu = NSMenu(title: "View")
        viewMenu.addItem(makeMenuItem("Toggle Sidebar", action: #selector(toggleSidebar), key: "s", mods: [.command, .control]))
        viewMenu.addItem(makeMenuItem("Toggle Reading Mode", action: #selector(toggleReadingMode), key: "r", mods: [.command, .option]))
        viewMenu.addItem(makeMenuItem("Zoom In", action: #selector(zoomInAction), key: "="))
        viewMenu.addItem(makeMenuItem("Zoom Out", action: #selector(zoomOutAction), key: "-"))
        viewMenu.addItem(makeMenuItem("Reset Zoom (100%)", action: #selector(zoomResetAction), key: "0"))
        viewItem.submenu = viewMenu
        mainMenu.addItem(viewItem)

        NSApp.mainMenu = mainMenu
    }

    private func setupWindow() {
        let screen = NSScreen.main?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1360, height: 860)
        let winW = min(1420, max(1060, screen.width * 0.94))
        let winH = min(900, max(700, screen.height * 0.92))
        let rect = NSRect(x: screen.midX - winW * 0.5, y: screen.midY - winH * 0.5, width: winW, height: winH)

        window = NSWindow(
            contentRect: rect,
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        window.title = "Focus Notes Pro 2.1"
        window.minSize = NSSize(width: 900, height: 600)
        window.titlebarAppearsTransparent = true
        window.backgroundColor = NSColor(red: 0.13, green: 0.15, blue: 0.19, alpha: 1.0)

        let root = NSView(frame: rect)
        root.translatesAutoresizingMaskIntoConstraints = false
        window.contentView = root

        // LEVEL 1 TOOLBAR (Liquid Glass): Sidebar, Pages Grid, Multi-Tabs, Reading Mode, Page Nav, Fit, Zoom, PDF Export
        let row1Glass = NSVisualEffectView()
        row1Glass.material = .titlebar
        row1Glass.blendingMode = .withinWindow
        row1Glass.state = .active
        row1Glass.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(row1Glass)

        let row1Stack = NSStackView()
        row1Stack.orientation = .horizontal
        row1Stack.spacing = 6
        row1Stack.edgeInsets = NSEdgeInsets(top: 4, left: 10, bottom: 4, right: 10)
        row1Stack.translatesAutoresizingMaskIntoConstraints = false
        row1Glass.addSubview(row1Stack)

        row1Stack.addArrangedSubview(makeGlassBtn("☰", tip: "Toggle Notebooks Sidebar", action: #selector(toggleSidebar)))
        pagesGridButton = makeGlassBtn("⊞ Pages", tip: "Visual Page Grid (Jump / Add / Duplicate / Delete)", action: #selector(showPageGridPopover(_:)))
        row1Stack.addArrangedSubview(pagesGridButton)

        // Multi-Tab Strip inside Scrollable Container
        tabBarStack = NSStackView()
        tabBarStack.orientation = .horizontal
        tabBarStack.spacing = 4
        tabBarStack.translatesAutoresizingMaskIntoConstraints = false
        let tabContainer = NSView()
        tabContainer.translatesAutoresizingMaskIntoConstraints = false
        tabContainer.addSubview(tabBarStack)
        NSLayoutConstraint.activate([
            tabBarStack.leadingAnchor.constraint(equalTo: tabContainer.leadingAnchor),
            tabBarStack.centerYAnchor.constraint(equalTo: tabContainer.centerYAnchor),
            tabContainer.heightAnchor.constraint(equalToConstant: 30),
        ])
        tabContainer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        row1Stack.addArrangedSubview(tabContainer)

        let flexSpacer = NSView()
        flexSpacer.setContentHuggingPriority(.fittingSizeCompression, for: .horizontal)
        row1Stack.addArrangedSubview(flexSpacer)

        readingModeButton = makeGlassBtn("📖 Read", tip: "Dedicated Reading Mode (collapses editing tools)", action: #selector(toggleReadingMode))
        row1Stack.addArrangedSubview(readingModeButton)

        row1Stack.addArrangedSubview(makeGlassBtn("↶", tip: "Undo (⌘Z)", action: #selector(undoAction)))
        row1Stack.addArrangedSubview(makeGlassBtn("↷", tip: "Redo (⇧⌘Z)", action: #selector(redoAction)))

        row1Stack.addArrangedSubview(makeGlassBtn("◀", tip: "Previous Page", action: #selector(prevPageAction)))
        pageIndicatorLabel = NSTextField(labelWithString: "1 / 1")
        pageIndicatorLabel.font = NSFont.monospacedDigitSystemFont(ofSize: 12, weight: .semibold)
        pageIndicatorLabel.alignment = .center
        pageIndicatorLabel.widthAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
        row1Stack.addArrangedSubview(pageIndicatorLabel)
        row1Stack.addArrangedSubview(makeGlassBtn("▶", tip: "Next Page", action: #selector(nextPageAction)))
        row1Stack.addArrangedSubview(makeGlassBtn("+Pg", tip: "Add Page", action: #selector(addNewPage)))
        row1Stack.addArrangedSubview(makeGlassBtn("⊡ Fit", tip: "Fit Page to Window", action: #selector(fitPageToWindowAction)))

        row1Stack.addArrangedSubview(makeGlassBtn("−", tip: "Zoom Out", action: #selector(zoomOutAction)))
        zoomLabel = NSTextField(labelWithString: "100%")
        zoomLabel.font = NSFont.monospacedDigitSystemFont(ofSize: 11, weight: .medium)
        zoomLabel.alignment = .center
        zoomLabel.widthAnchor.constraint(equalToConstant: 40).isActive = true
        row1Stack.addArrangedSubview(zoomLabel)
        row1Stack.addArrangedSubview(makeGlassBtn("+", tip: "Zoom In", action: #selector(zoomInAction)))

        templatePopup = NSPopUpButton(frame: .zero, pullsDown: false)
        templatePopup.controlSize = .small
        templatePopup.font = NSFont.systemFont(ofSize: 11)
        for tpl in PaperTemplate.allCases { templatePopup.addItem(withTitle: tpl.rawValue) }
        templatePopup.target = self
        templatePopup.action = #selector(templateChanged)
        row1Stack.addArrangedSubview(templatePopup)

        row1Stack.addArrangedSubview(makeGlassBtn("PDF↓", tip: "Export Vector or Flattened PDF", action: #selector(showExportPDFMenu(_:))))
        row1Stack.addArrangedSubview(makeGlassBtn("☁️", tip: "Auto-Backup Settings", action: #selector(showBackupSettings)))

        // LEVEL 2 TOOLBAR (Responsive Editing & Smart Pro Tools — hidden cleanly in Reading Mode!)
        row2Glass = NSVisualEffectView()
        row2Glass.material = .headerView
        row2Glass.blendingMode = .withinWindow
        row2Glass.state = .active
        row2Glass.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(row2Glass)

        let row2Scroll = NSScrollView()
        row2Scroll.drawsBackground = false
        row2Scroll.hasHorizontalScroller = false
        row2Scroll.hasVerticalScroller = false
        row2Scroll.translatesAutoresizingMaskIntoConstraints = false
        row2Glass.addSubview(row2Scroll)

        let row2Stack = NSStackView()
        row2Stack.orientation = .horizontal
        row2Stack.alignment = .centerY
        row2Stack.spacing = 5
        row2Stack.edgeInsets = NSEdgeInsets(top: 4, left: 10, bottom: 4, right: 10)
        row2Stack.translatesAutoresizingMaskIntoConstraints = false
        row2Scroll.documentView = row2Stack
        NSLayoutConstraint.activate([
            row2Stack.topAnchor.constraint(equalTo: row2Scroll.contentView.topAnchor),
            row2Stack.leadingAnchor.constraint(equalTo: row2Scroll.contentView.leadingAnchor),
            row2Stack.heightAnchor.constraint(equalTo: row2Scroll.contentView.heightAnchor),
        ])

        // Drawing Tools (Android-matched icon + readable label pills; click active Pen/Highlight/Eraser for dark precision card)
        for tool in DrawingTool.allCases {
            let btn = makeGlassBtn("\(tool.icon) \(tool.title)", tip: "\(tool.title) (click again for precision settings)", action: #selector(selectTool(_:)))
            btn.tag = tool.rawValue
            toolButtons[tool] = btn
            row2Stack.addArrangedSubview(btn)
        }

        // Shape Kind & Quick Diagram +Connect
        shapePopup = NSPopUpButton(frame: .zero, pullsDown: false)
        shapePopup.controlSize = .small
        shapePopup.font = NSFont.systemFont(ofSize: 11)
        for kind in ShapeKind.allCases { shapePopup.addItem(withTitle: kind.rawValue) }
        shapePopup.selectItem(withTitle: ShapeKind.roundedCard.rawValue)
        shapePopup.target = self
        shapePopup.action = #selector(shapeKindChanged)
        row2Stack.addArrangedSubview(shapePopup)

        row2Stack.addArrangedSubview(makeGlassBtn("+Conn", tip: "Quick Diagramming: add connected node + arrow", action: #selector(addConnectedNodeAction)))

        // Selective Eraser Filter
        eraserPopup = NSPopUpButton(frame: .zero, pullsDown: false)
        eraserPopup.controlSize = .small
        eraserPopup.font = NSFont.systemFont(ofSize: 11)
        for f in EraserFilter.allCases { eraserPopup.addItem(withTitle: f.rawValue) }
        eraserPopup.target = self
        eraserPopup.action = #selector(eraserFilterChanged)
        row2Stack.addArrangedSubview(eraserPopup)

        // Palette Swatches + Custom Color Well
        for (idx, item) in paletteColors.enumerated() {
            let sw = NSButton(frame: NSRect(x: 0, y: 0, width: 19, height: 19))
            sw.title = ""
            sw.isBordered = false
            sw.wantsLayer = true
            sw.layer?.backgroundColor = item.1.cgColor
            sw.layer?.cornerRadius = 9.5
            sw.layer?.borderWidth = idx == 0 ? 2.2 : 1.0
            sw.layer?.borderColor = (idx == 0 ? NSColor.controlAccentColor : NSColor.separatorColor).cgColor
            sw.toolTip = item.0
            sw.tag = 500 + idx
            sw.target = self
            sw.action = #selector(selectSwatch(_:))
            sw.widthAnchor.constraint(equalToConstant: 19).isActive = true
            sw.heightAnchor.constraint(equalToConstant: 19).isActive = true
            row2Stack.addArrangedSubview(sw)
        }

        customColorWell = NSColorWell(frame: NSRect(x: 0, y: 0, width: 24, height: 22))
        customColorWell.color = NSColor(red: 0.10, green: 0.12, blue: 0.18, alpha: 1.0)
        customColorWell.toolTip = "Custom Color (RGB/HEX)"
        customColorWell.target = self
        customColorWell.action = #selector(customColorChanged)
        customColorWell.widthAnchor.constraint(equalToConstant: 26).isActive = true
        customColorWell.heightAnchor.constraint(equalToConstant: 22).isActive = true
        row2Stack.addArrangedSubview(customColorWell)

        widthSlider = NSSlider(value: 3.0, minValue: 1.0, maxValue: 14.0, target: self, action: #selector(widthChanged))
        widthSlider.controlSize = .small
        widthSlider.widthAnchor.constraint(equalToConstant: 66).isActive = true
        widthSlider.toolTip = "Stroke Thickness"
        row2Stack.addArrangedSubview(widthSlider)

        // Smart Pro Controls: Table, Layers, Snap, Lock, Rotate, Restyle, Meeting Audio, Calendar, AI, Palm
        row2Stack.addArrangedSubview(makeGlassBtn("⊞", tip: "Insert Editable Table (3×3)", action: #selector(insertTableAction)))
        layerIndicatorButton = makeGlassBtn("🗂️ L1", tip: "Manage Layers (Add / Hide / Lock)", action: #selector(showLayersSheet))
        row2Stack.addArrangedSubview(layerIndicatorButton)

        snapButton = makeGlassBtn("🧲", tip: "Object Snapping & Alignment Guides: ON", action: #selector(toggleSnapAction))
        snapButton.contentTintColor = .controlAccentColor
        row2Stack.addArrangedSubview(snapButton)

        rulerButton = makeGlassBtn("📏 Ruler", tip: "Toggle Translucent Graduated Ruler (drag to move, draw along edge to snap)", action: #selector(toggleRulerAction))
        row2Stack.addArrangedSubview(rulerButton)
        row2Stack.addArrangedSubview(makeGlassBtn("↻R", tip: "Rotate Translucent Ruler +15°", action: #selector(rotateRulerCWAction)))

        row2Stack.addArrangedSubview(makeGlassBtn("🔒", tip: "Lock / Unlock Selected Object", action: #selector(toggleLockSelectionAction)))
        row2Stack.addArrangedSubview(makeGlassBtn("↻", tip: "Rotate Selected +15°", action: #selector(rotateSelectionCWAction)))
        row2Stack.addArrangedSubview(makeGlassBtn("✨ Restyle", tip: "Offline Smart Ink Restyle (Apple Vision OCR)", action: #selector(restyleHandwritingAction)))
        row2Stack.addArrangedSubview(makeGlassBtn("Straighten", tip: "Straighten & Smooth Selected Strokes", action: #selector(straightenStrokesAction)))

        recordButton = makeGlassBtn("🎙️", tip: "Record Audio (Synced with Handwriting)", action: #selector(toggleRecordingAction))
        row2Stack.addArrangedSubview(recordButton)
        replayButton = makeGlassBtn("▶️", tip: "Replay Audio with Synchronized Stroke Animation", action: #selector(togglePlaybackAction))
        row2Stack.addArrangedSubview(replayButton)
        row2Stack.addArrangedSubview(makeGlassBtn("📝 Sum", tip: "Offline Audio Transcription & Meeting Summary", action: #selector(transcribeAudioAction)))

        row2Stack.addArrangedSubview(makeGlassBtn("📅", tip: "Sync Today's Calendar Events onto Page", action: #selector(syncCalendarAction)))
        row2Stack.addArrangedSubview(makeGlassBtn("🤖 AI", tip: "ChatGPT / Claude / Siri Connector (Export & Import)", action: #selector(showAIMenu(_:))))
        row2Stack.addArrangedSubview(makeGlassBtn("🖼️", tip: "Insert Image", action: #selector(insertImageAction)))

        palmButton = makeGlassBtn("✋", tip: "Palm Rejection: OFF", action: #selector(togglePalmRejection))
        row2Stack.addArrangedSubview(palmButton)

        // SIDEBAR (Notebooks, Custom Folder HEX Colors & Global Offline Context Search)
        sidebarView = NSVisualEffectView()
        sidebarView.material = .sidebar
        sidebarView.blendingMode = .withinWindow
        sidebarView.state = .active
        sidebarView.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(sidebarView)

        let sideHeader = NSTextField(labelWithString: "Focus Notes Pro 2.1")
        sideHeader.font = NSFont.systemFont(ofSize: 15, weight: .bold)
        sideHeader.translatesAutoresizingMaskIntoConstraints = false
        sidebarView.addSubview(sideHeader)

        searchField = NSSearchField()
        searchField.placeholderString = "Context Search (text, PDF, OCR, audio)…"
        searchField.controlSize = .small
        searchField.delegate = self
        searchField.translatesAutoresizingMaskIntoConstraints = false
        sidebarView.addSubview(searchField)

        let ocrBtn = makeGlassBtn("🔍 Index Page OCR", tip: "Run offline Vision OCR on current page so handwriting is searchable", action: #selector(indexCurrentPageOCR))
        ocrBtn.translatesAutoresizingMaskIntoConstraints = false
        sidebarView.addSubview(ocrBtn)

        let sideBtnRow1 = NSStackView(views: [
            makeGlassBtn("+ Note", tip: "New Notebook", action: #selector(createNewNotebook)),
            makeGlassBtn("Board", tip: "New Wide Whiteboard (4x Lighter CPU)", action: #selector(createNewWhiteboard)),
            makeGlassBtn("Plan", tip: "New Daily Planner", action: #selector(createNewPlanner)),
        ])
        sideBtnRow1.orientation = .horizontal
        sideBtnRow1.distribution = .fillEqually
        sideBtnRow1.spacing = 4
        sideBtnRow1.translatesAutoresizingMaskIntoConstraints = false
        sidebarView.addSubview(sideBtnRow1)

        let sideBtnRow2 = NSStackView(views: [
            makeGlassBtn("Import PDF", tip: "Import & Annotate PDF", action: #selector(importPDFAction)),
            makeGlassBtn("🎨 Folder", tip: "Set Custom HEX Folder Color", action: #selector(setFolderColorAction)),
        ])
        sideBtnRow2.orientation = .horizontal
        sideBtnRow2.distribution = .fillEqually
        sideBtnRow2.spacing = 4
        sideBtnRow2.translatesAutoresizingMaskIntoConstraints = false
        sidebarView.addSubview(sideBtnRow2)

        let tableScroll = NSScrollView()
        tableScroll.hasVerticalScroller = true
        tableScroll.drawsBackground = false
        tableScroll.translatesAutoresizingMaskIntoConstraints = false

        tableView = NSTableView()
        let col = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("nb"))
        col.width = 216
        tableView.addTableColumn(col)
        tableView.headerView = nil
        tableView.backgroundColor = .clear
        tableView.rowHeight = 52
        tableView.dataSource = self
        tableView.delegate = self
        tableScroll.documentView = tableView
        sidebarView.addSubview(tableScroll)

        // MAIN CANVAS WORKSPACE
        canvas = NoteCanvasView(frame: NSRect(x: 0, y: 0, width: 794, height: 1123))
        canvas.currentRecordingOffsetProvider = { [weak self] in self?.audioController.currentRecordingOffsetSec }
        canvas.onPageMutated = { [weak self] updatedPage, pushUndo in
            self?.handlePageMutated(updatedPage, pushUndo: pushUndo)
        }
        canvas.onStatusMessage = { [weak self] msg in
            self?.setStatus(msg)
        }

        docView = CenteredCanvasDocumentView(canvas: canvas)
        scrollView = NSScrollView()
        scrollView.hasVerticalScroller = true
        scrollView.hasHorizontalScroller = true
        scrollView.backgroundColor = NSColor(red: 0.14, green: 0.16, blue: 0.20, alpha: 1.0)
        scrollView.drawsBackground = true
        scrollView.documentView = docView
        scrollView.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(scrollView)

        // ANDROID-MATCHED FLOATING LEFT-EDGE QUICK COLOR & THICKNESS PILL
        quickColorPill = FloatingQuickColorPill(frame: .zero)
        quickColorPill.translatesAutoresizingMaskIntoConstraints = false
        quickColorPill.onSelectColor = { [weak self] color, name in
            guard let self = self else { return }
            self.canvas.activeColor = color
            self.canvas.activeStickyHex = RGBA(color).hexString
            self.customColorWell.color = color
            if self.canvas.hasSelection { self.canvas.recolorSelection(color) }
            self.quickColorPill.syncSelection(color: color, width: self.canvas.strokeWidth)
            self.setStatus("Quick Color: \(name) (\(RGBA(color).hexString))")
        }
        quickColorPill.onSelectWidth = { [weak self] width in
            guard let self = self else { return }
            self.canvas.strokeWidth = width
            self.canvas.highlighterWidth = max(12.0, width * 5.0)
            self.widthSlider.doubleValue = width
            self.quickColorPill.syncSelection(color: self.canvas.activeColor, width: width)
            self.setStatus("Quick Stroke Thickness: \(String(format: "%.1f", width)) pt")
        }
        root.addSubview(quickColorPill)

        // ANDROID-MATCHED FLOATING BOTTOM QUICK-TOOL DOCK
        floatingDock = FloatingBottomToolDock(frame: .zero)
        floatingDock.translatesAutoresizingMaskIntoConstraints = false
        floatingDock.onSelectTool = { [weak self] tool, anchor in
            self?.handleToolSelection(tool, anchor: anchor)
        }
        floatingDock.onToggleRuler = { [weak self] in
            self?.toggleRulerAction()
        }
        floatingDock.onShowAI = { [weak self] anchor in
            guard let self = self, let btn = anchor as? NSButton else { return }
            self.showAIMenu(btn)
        }
        floatingDock.onHideDock = { [weak self] in
            self?.floatingDock.isHidden = true
            self?.restoreDockBtn.isHidden = false
        }
        root.addSubview(floatingDock)

        restoreDockBtn = NSButton(title: "🧰", target: self, action: #selector(restoreFloatingDockAction))
        restoreDockBtn.isBordered = false
        restoreDockBtn.wantsLayer = true
        restoreDockBtn.layer?.backgroundColor = NSColor(red: 0.11, green: 0.13, blue: 0.17, alpha: 0.94).cgColor
        restoreDockBtn.layer?.cornerRadius = 17
        restoreDockBtn.layer?.borderWidth = 1.0
        restoreDockBtn.layer?.borderColor = NSColor(red: 0.18, green: 0.78, blue: 0.96, alpha: 0.75).cgColor
        restoreDockBtn.font = NSFont.systemFont(ofSize: 15)
        restoreDockBtn.toolTip = "Show Floating Tool Dock"
        restoreDockBtn.isHidden = true
        restoreDockBtn.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(restoreDockBtn)

        // STATUS BAR
        statusLabel = NSTextField(labelWithString: "Focus Notes Pro 2.1 • Tap Pen / Highlighter / Eraser again for dark precision settings • Floating Dock & Quick Colors")
        statusLabel.font = NSFont.systemFont(ofSize: 11)
        statusLabel.textColor = .secondaryLabelColor
        statusLabel.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(statusLabel)

        sidebarWidthConstraint = sidebarView.widthAnchor.constraint(equalToConstant: 244)
        row2HeightConstraint = row2Glass.heightAnchor.constraint(equalToConstant: 42)

        NSLayoutConstraint.activate([
            row1Glass.topAnchor.constraint(equalTo: root.topAnchor),
            row1Glass.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            row1Glass.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            row1Glass.heightAnchor.constraint(equalToConstant: 40),

            row1Stack.leadingAnchor.constraint(equalTo: row1Glass.leadingAnchor),
            row1Stack.trailingAnchor.constraint(equalTo: row1Glass.trailingAnchor),
            row1Stack.topAnchor.constraint(equalTo: row1Glass.topAnchor),
            row1Stack.bottomAnchor.constraint(equalTo: row1Glass.bottomAnchor),

            row2Glass.topAnchor.constraint(equalTo: row1Glass.bottomAnchor),
            row2Glass.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            row2Glass.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            row2HeightConstraint,

            row2Scroll.leadingAnchor.constraint(equalTo: row2Glass.leadingAnchor),
            row2Scroll.trailingAnchor.constraint(equalTo: row2Glass.trailingAnchor),
            row2Scroll.topAnchor.constraint(equalTo: row2Glass.topAnchor),
            row2Scroll.bottomAnchor.constraint(equalTo: row2Glass.bottomAnchor),

            sidebarView.topAnchor.constraint(equalTo: row2Glass.bottomAnchor),
            sidebarView.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            sidebarView.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -24),
            sidebarWidthConstraint,

            sideHeader.topAnchor.constraint(equalTo: sidebarView.topAnchor, constant: 10),
            sideHeader.leadingAnchor.constraint(equalTo: sidebarView.leadingAnchor, constant: 12),

            searchField.topAnchor.constraint(equalTo: sideHeader.bottomAnchor, constant: 8),
            searchField.leadingAnchor.constraint(equalTo: sidebarView.leadingAnchor, constant: 10),
            searchField.trailingAnchor.constraint(equalTo: sidebarView.trailingAnchor, constant: -10),

            ocrBtn.topAnchor.constraint(equalTo: searchField.bottomAnchor, constant: 6),
            ocrBtn.leadingAnchor.constraint(equalTo: sidebarView.leadingAnchor, constant: 10),
            ocrBtn.trailingAnchor.constraint(equalTo: sidebarView.trailingAnchor, constant: -10),

            sideBtnRow1.topAnchor.constraint(equalTo: ocrBtn.bottomAnchor, constant: 6),
            sideBtnRow1.leadingAnchor.constraint(equalTo: sidebarView.leadingAnchor, constant: 10),
            sideBtnRow1.trailingAnchor.constraint(equalTo: sidebarView.trailingAnchor, constant: -10),

            sideBtnRow2.topAnchor.constraint(equalTo: sideBtnRow1.bottomAnchor, constant: 4),
            sideBtnRow2.leadingAnchor.constraint(equalTo: sidebarView.leadingAnchor, constant: 10),
            sideBtnRow2.trailingAnchor.constraint(equalTo: sidebarView.trailingAnchor, constant: -10),

            tableScroll.topAnchor.constraint(equalTo: sideBtnRow2.bottomAnchor, constant: 8),
            tableScroll.leadingAnchor.constraint(equalTo: sidebarView.leadingAnchor, constant: 6),
            tableScroll.trailingAnchor.constraint(equalTo: sidebarView.trailingAnchor, constant: -6),
            tableScroll.bottomAnchor.constraint(equalTo: sidebarView.bottomAnchor, constant: -6),

            scrollView.topAnchor.constraint(equalTo: row2Glass.bottomAnchor),
            scrollView.leadingAnchor.constraint(equalTo: sidebarView.trailingAnchor),
            scrollView.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            scrollView.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -24),

            quickColorPill.leadingAnchor.constraint(equalTo: scrollView.leadingAnchor, constant: 14),
            quickColorPill.centerYAnchor.constraint(equalTo: scrollView.centerYAnchor),

            floatingDock.centerXAnchor.constraint(equalTo: scrollView.centerXAnchor),
            floatingDock.bottomAnchor.constraint(equalTo: scrollView.bottomAnchor, constant: -16),

            restoreDockBtn.trailingAnchor.constraint(equalTo: scrollView.trailingAnchor, constant: -18),
            restoreDockBtn.bottomAnchor.constraint(equalTo: scrollView.bottomAnchor, constant: -18),
            restoreDockBtn.widthAnchor.constraint(equalToConstant: 34),
            restoreDockBtn.heightAnchor.constraint(equalToConstant: 34),

            statusLabel.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 12),
            statusLabel.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -12),
            statusLabel.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -4),
        ])

        NotificationCenter.default.addObserver(
            self,
            selector: #selector(windowDidResize),
            name: NSWindow.didResizeNotification,
            object: window
        )

        updateToolHighlights()
        quickColorPill.syncSelection(color: canvas.activeColor, width: canvas.strokeWidth)
        window.makeKeyAndOrderFront(nil)
        relayoutCanvas()
    }

    private func makeGlassBtn(_ title: String, tip: String, action: Selector) -> NSButton {
        let b = NSButton(title: title, target: self, action: action)
        b.bezelStyle = .rounded
        b.controlSize = .small
        b.font = NSFont.systemFont(ofSize: 11.5, weight: .medium)
        b.toolTip = tip
        return b
    }

    private func setStatus(_ msg: String) {
        statusLabel.stringValue = msg
    }

    // MARK: - Multi-Tab Management

    private func rebuildTabBar() {
        for v in tabBarStack.arrangedSubviews {
            tabBarStack.removeArrangedSubview(v)
            v.removeFromSuperview()
        }
        let currentID = currentNotebook?.id
        // Prune deleted tabs
        openNotebookIDs = openNotebookIDs.filter { id in NotesStore.shared.notebooks.contains(where: { $0.id == id }) }
        if openNotebookIDs.isEmpty, let first = NotesStore.shared.notebooks.first {
            openNotebookIDs = [first.id]
        }

        for (idx, id) in openNotebookIDs.prefix(6).enumerated() {
            guard let nb = NotesStore.shared.notebooks.first(where: { $0.id == id }) else { continue }
            let isCurrent = (id == currentID)
            let label = String(nb.title.prefix(16)) + (nb.title.count > 16 ? "…" : "")
            let btn = NSButton(title: isCurrent ? "● \(label)" : label, target: self, action: #selector(selectTabAction(_:)))
            btn.bezelStyle = .rounded
            btn.controlSize = .small
            btn.tag = idx
            btn.font = NSFont.systemFont(ofSize: 11, weight: isCurrent ? .bold : .regular)
            btn.contentTintColor = isCurrent ? .controlAccentColor : .labelColor
            tabBarStack.addArrangedSubview(btn)

            if openNotebookIDs.count > 1 {
                let closeBtn = NSButton(title: "×", target: self, action: #selector(closeTabAction(_:)))
                closeBtn.bezelStyle = .inline
                closeBtn.controlSize = .mini
                closeBtn.tag = idx
                closeBtn.toolTip = "Close Tab"
                tabBarStack.addArrangedSubview(closeBtn)
            }
        }
        let plusTab = makeGlassBtn("+", tip: "New Notebook Tab", action: #selector(createNewNotebook))
        tabBarStack.addArrangedSubview(plusTab)
    }

    @objc private func selectTabAction(_ sender: NSButton) {
        let idx = sender.tag
        guard idx >= 0, idx < openNotebookIDs.count else { return }
        let id = openNotebookIDs[idx]
        if let nbIdx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == id }) {
            loadActiveNotebook(index: nbIdx, pageIndex: 0)
            rebuildTabBar()
        }
    }

    @objc private func closeTabAction(_ sender: NSButton) {
        let idx = sender.tag
        guard openNotebookIDs.count > 1, idx >= 0, idx < openNotebookIDs.count else { return }
        let removedID = openNotebookIDs.remove(at: idx)
        if currentNotebook?.id == removedID, let nextID = openNotebookIDs.first,
           let nextIdx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == nextID }) {
            loadActiveNotebook(index: nextIdx, pageIndex: 0)
        }
        rebuildTabBar()
    }

    // MARK: - Notebook & Page Loading

    private func loadActiveNotebook(index: Int, pageIndex: Int) {
        guard index >= 0, index < NotesStore.shared.notebooks.count else { return }
        activeNotebookIndex = index
        let nb = NotesStore.shared.notebooks[index]
        if !openNotebookIDs.contains(nb.id) {
            openNotebookIDs.append(nb.id)
        }
        activePageIndex = max(0, min(pageIndex, max(0, nb.pages.count - 1)))
        undoStack.removeAll()
        redoStack.removeAll()
        audioController.stopPlayback()
        displayCurrentPage()
        tableView.reloadData()
        if !isSearching {
            tableView.selectRowIndexes(IndexSet(integer: activeNotebookIndex), byExtendingSelection: false)
        }
        window.title = "Focus Notes Pro 2.0 — \(nb.title)"
        rebuildTabBar()
    }

    private func displayCurrentPage() {
        guard let nb = currentNotebook, activePageIndex < nb.pages.count else { return }
        let page = nb.pages[activePageIndex]
        canvas.page = page
        if canvas.activeLayerID == nil || !page.effectiveLayers.contains(where: { $0.id == canvas.activeLayerID }) {
            canvas.activeLayerID = page.effectiveLayers.first?.id
        }
        canvas.updateFrameSize()
        relayoutCanvas()
        pageIndicatorLabel.stringValue = "\(activePageIndex + 1) / \(nb.pages.count)"
        templatePopup.selectItem(withTitle: page.template.rawValue)
        updateLayerButtonTitle()
    }

    private func updateLayerButtonTitle() {
        let layers = canvas.page.effectiveLayers
        let idx = layers.firstIndex(where: { $0.id == canvas.activeLayerID }) ?? 0
        let lockMark = layers[idx].isLocked ? "🔒" : ""
        layerIndicatorButton.title = "🗂️ L\(idx + 1)/\(layers.count)\(lockMark)"
    }

    private func handlePageMutated(_ updatedPage: NotePage, pushUndo: Bool) {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count else { return }
        if pushUndo {
            undoStack.append(nb.pages[activePageIndex])
            if undoStack.count > 45 { undoStack.removeFirst() }
            redoStack.removeAll()
        }
        nb.pages[activePageIndex] = updatedPage
        NotesStore.shared.save(nb)
        if let newIdx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == nb.id }) {
            activeNotebookIndex = newIdx
        }
        if !isSearching {
            tableView.reloadData()
            tableView.selectRowIndexes(IndexSet(integer: activeNotebookIndex), byExtendingSelection: false)
        }
    }

    @objc private func windowDidResize() { relayoutCanvas() }

    private func relayoutCanvas() {
        docView.relayout(in: scrollView.contentView.bounds.size)
    }

    private func updateToolHighlights() {
        let cyan = NSColor(red: 0.18, green: 0.78, blue: 0.96, alpha: 1.0)
        let selectedBg = NSColor(red: 0.08, green: 0.30, blue: 0.38, alpha: 0.85)
        for (tool, btn) in toolButtons {
            let active = (tool == canvas.activeTool)
            btn.contentTintColor = active ? cyan : .labelColor
            btn.wantsLayer = true
            btn.layer?.cornerRadius = 7
            btn.layer?.backgroundColor = active ? selectedBg.cgColor : NSColor.clear.cgColor
            btn.layer?.borderWidth = active ? 1.2 : 0.0
            btn.layer?.borderColor = cyan.cgColor
        }
        floatingDock?.syncState(activeTool: canvas.activeTool, rulerVisible: canvas.rulerVisible)
    }

    // MARK: - Search (Offline Context Search)

    func controlTextDidChange(_ obj: Notification) {
        let q = searchField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        if q.isEmpty {
            isSearching = false
            searchResults = []
        } else {
            isSearching = true
            searchResults = SmartInkEngine.searchNotebooks(q, in: NotesStore.shared.notebooks)
            setStatus("Context Search: \(searchResults.count) match(es) across notebooks, PDFs, OCR & audio")
        }
        tableView.reloadData()
    }

    @objc private func indexCurrentPageOCR() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count else { return }
        let page = nb.pages[activePageIndex]
        guard let img = PageRenderer.renderOffscreenCache(page, scale: 2.0, selection: RenderSelectionState()) else { return }
        setStatus("🔍 Running offline Apple Vision OCR on Page \(activePageIndex + 1)…")
        SmartInkEngine.recognizeText(in: img) { [weak self] text in
            guard let self = self else { return }
            nb.pages[self.activePageIndex].ocrIndexText = text
            self.canvas.page = nb.pages[self.activePageIndex]
            NotesStore.shared.save(nb)
            if text.isEmpty {
                self.setStatus("Vision OCR complete — no handwritten text detected on this page")
            } else {
                self.setStatus("🔍 Indexed \(text.count) chars of handwriting offline — now searchable in Context Search!")
            }
        }
    }

    // MARK: - Toolbar Actions & Android-Matched Dark Popovers

    @objc private func toggleSidebar() {
        sidebarVisible.toggle()
        sidebarWidthConstraint.constant = sidebarVisible ? 244 : 0
        sidebarView.isHidden = !sidebarVisible
        relayoutCanvas()
    }

    @objc private func toggleReadingMode() {
        readingMode.toggle()
        canvas.readingMode = readingMode
        row2Glass.isHidden = readingMode
        row2HeightConstraint.constant = readingMode ? 0 : 42
        quickColorPill.isHidden = readingMode
        if readingMode {
            floatingDock.isHidden = true
            restoreDockBtn.isHidden = true
        } else {
            floatingDock.isHidden = false
            restoreDockBtn.isHidden = true
        }
        readingModeButton.title = readingMode ? "✏️ Edit" : "📖 Read"
        readingModeButton.contentTintColor = readingMode ? .systemOrange : .labelColor
        setStatus(readingMode ? "📖 Reading Mode ON — editing toolbar collapsed (Highlighter & Laser still work)" : "✏️ Editing Mode restored")
        relayoutCanvas()
    }

    @objc private func restoreFloatingDockAction() {
        floatingDock.isHidden = false
        restoreDockBtn.isHidden = true
    }

    @objc private func fitPageToWindowAction() {
        let availW = max(300, scrollView.contentView.bounds.width - 64)
        let availH = max(300, scrollView.contentView.bounds.height - 64)
        let pageW = max(100, CGFloat(canvas.page.width))
        let pageH = max(100, CGFloat(canvas.page.height))
        let fitScale = min(availW / pageW, availH / pageH)
        canvas.zoomScale = max(0.35, min(2.5, fitScale))
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
        relayoutCanvas()
        setStatus("⊡ Fit page to window (\(zoomLabel.stringValue))")
    }

    private func showDarkPopover(_ vc: NSViewController, relativeTo anchor: NSView, edge: NSRectEdge = .minY) {
        activePopover?.close()
        let pop = NSPopover()
        pop.behavior = .transient
        pop.appearance = NSAppearance(named: .darkAqua)
        pop.contentViewController = vc
        pop.contentSize = vc.preferredContentSize
        activePopover = pop
        pop.show(relativeTo: anchor.bounds, of: anchor, preferredEdge: edge)
    }

    private func closeActivePopover() {
        activePopover?.close()
        activePopover = nil
    }

    private func handleToolSelection(_ tool: DrawingTool, anchor: NSView) {
        let sameGroup = (canvas.activeTool == tool) ||
            ((tool == .fountainPen || tool == .ballpointPen) && (canvas.activeTool == .fountainPen || canvas.activeTool == .ballpointPen))
        let edge: NSRectEdge = anchor.isDescendant(of: floatingDock) ? .maxY : .minY
        canvas.activeTool = tool
        canvas.onAutoSwitchTool = { [weak self] _ in self?.updateToolHighlights() }
        updateToolHighlights()
        if sameGroup {
            switch tool {
            case .fountainPen, .ballpointPen:
                presentPenPopover(relativeTo: anchor, edge: edge)
            case .highlighter:
                presentHighlighterPopover(relativeTo: anchor, edge: edge)
            case .eraser:
                presentEraserPopover(relativeTo: anchor, edge: edge)
            default:
                break
            }
        } else {
            let hint = (tool == .fountainPen || tool == .ballpointPen || tool == .highlighter || tool == .eraser)
                ? " — tap again for dark precision settings"
                : ""
            setStatus("Tool: \(tool.title)\(hint)")
        }
    }

    @objc private func selectTool(_ sender: NSButton) {
        guard let tool = DrawingTool(rawValue: sender.tag) else { return }
        handleToolSelection(tool, anchor: sender)
    }

    @objc private func toggleRulerAction() {
        canvas.rulerVisible.toggle()
        rulerButton.contentTintColor = canvas.rulerVisible ? .controlAccentColor : .labelColor
        floatingDock?.syncState(activeTool: canvas.activeTool, rulerVisible: canvas.rulerVisible)
        setStatus(canvas.rulerVisible ? "📏 Translucent Ruler ON — drag to move, draw along edge to snap, click ↻R to rotate" : "📏 Ruler hidden")
    }

    @objc private func rotateRulerCWAction() {
        if !canvas.rulerVisible {
            canvas.rulerVisible = true
            rulerButton.contentTintColor = .controlAccentColor
            floatingDock?.syncState(activeTool: canvas.activeTool, rulerVisible: true)
        }
        canvas.rulerAngleDeg = (canvas.rulerAngleDeg + 15.0).truncatingRemainder(dividingBy: 360.0)
        canvas.needsDisplay = true
        setStatus("📏 Ruler angle: \(Int(canvas.rulerAngleDeg.rounded()))°")
    }

    private func presentPenPopover(relativeTo anchor: NSView, edge: NSRectEdge) {
        let vc = PenSettingsPopoverVC(
            canvas: canvas,
            onChanged: { [weak self] in
                guard let self = self else { return }
                self.widthSlider.doubleValue = self.canvas.strokeWidth
                self.quickColorPill.syncSelection(color: self.canvas.activeColor, width: self.canvas.strokeWidth)
                self.setStatus("Pen: \(self.canvas.activePenTip.rawValue) • \(String(format: "%.1f", self.canvas.strokeWidth)) pt • Hold-to-Shape: \(self.canvas.holdToConvertToShape ? "ON" : "OFF") • Scribble-Erase: \(self.canvas.scribbleToErase ? "ON" : "OFF")")
            },
            onDismiss: { [weak self] in self?.closeActivePopover() }
        )
        showDarkPopover(vc, relativeTo: anchor, edge: edge)
    }

    private func presentHighlighterPopover(relativeTo anchor: NSView, edge: NSRectEdge) {
        let vc = HighlighterSettingsPopoverVC(
            canvas: canvas,
            onChanged: { [weak self] in
                guard let self = self else { return }
                self.setStatus("Highlighter (\(self.canvas.activeHighlighterTip.rawValue)) • \(Int(self.canvas.highlighterWidth.rounded())) pt • Straight Lines: \(self.canvas.highlighterStraightLines ? "ON" : "OFF")")
            },
            onDismiss: { [weak self] in self?.closeActivePopover() }
        )
        showDarkPopover(vc, relativeTo: anchor, edge: edge)
    }

    private func presentEraserPopover(relativeTo anchor: NSView, edge: NSRectEdge) {
        let vc = EraserSettingsPopoverVC(
            canvas: canvas,
            onChanged: { [weak self] in
                guard let self = self else { return }
                self.eraserPopup.selectItem(withTitle: self.canvas.eraserFilter.rawValue)
                self.setStatus("Eraser: \(self.canvas.eraserSize.rawValue) • \(self.canvas.eraserFilter.rawValue) • \(self.canvas.eraseEntireStroke ? "Entire Stroke" : "Partial Trim")")
            },
            onClearPage: { [weak self] in self?.clearPageAction() },
            onDismiss: { [weak self] in self?.closeActivePopover() }
        )
        showDarkPopover(vc, relativeTo: anchor, edge: edge)
    }

    @objc private func showPenSettingsSheet() {
        let anchor: NSView = toolButtons[.fountainPen] ?? row2Glass
        presentPenPopover(relativeTo: anchor, edge: .minY)
    }

    @objc private func showHighlighterSettingsSheet() {
        let anchor: NSView = toolButtons[.highlighter] ?? row2Glass
        presentHighlighterPopover(relativeTo: anchor, edge: .minY)
    }

    @objc private func showEraserSettingsSheet() {
        let anchor: NSView = toolButtons[.eraser] ?? row2Glass
        presentEraserPopover(relativeTo: anchor, edge: .minY)
    }

    @objc private func showPageGridPopover(_ sender: NSButton) {
        guard let nb = currentNotebook else { return }
        let vc = PageGridPopoverVC(
            notebook: nb,
            activePageIndex: activePageIndex,
            onSelectPage: { [weak self] idx in
                guard let self = self, let cur = self.currentNotebook, idx >= 0, idx < cur.pages.count else { return }
                self.activePageIndex = idx
                self.undoStack.removeAll(); self.redoStack.removeAll()
                self.displayCurrentPage()
                self.setStatus("Jumped to Page \(idx + 1) / \(cur.pages.count)")
            },
            onAddPage: { [weak self] in self?.addNewPage() },
            onDuplicatePage: { [weak self] idx in
                guard let self = self, var cur = self.currentNotebook, idx >= 0, idx < cur.pages.count else { return }
                var copy = cur.pages[idx]
                copy.id = UUID()
                cur.pages.insert(copy, at: idx + 1)
                self.activePageIndex = idx + 1
                NotesStore.shared.save(cur)
                self.displayCurrentPage()
                self.setStatus("Duplicated Page \(idx + 1) → Page \(idx + 2)")
            },
            onDeletePage: { [weak self] idx in
                guard let self = self, var cur = self.currentNotebook, cur.pages.count > 1, idx >= 0, idx < cur.pages.count else { return }
                cur.pages.remove(at: idx)
                self.activePageIndex = min(idx, cur.pages.count - 1)
                NotesStore.shared.save(cur)
                self.displayCurrentPage()
                self.setStatus("Deleted page — now on \(self.activePageIndex + 1) / \(cur.pages.count)")
            },
            onDismiss: { [weak self] in self?.closeActivePopover() }
        )
        showDarkPopover(vc, relativeTo: sender, edge: .minY)
    }

    @objc private func shapeKindChanged() {
        let idx = shapePopup.indexOfSelectedItem
        if idx >= 0 && idx < ShapeKind.allCases.count {
            canvas.activeShapeKind = ShapeKind.allCases[idx]
            canvas.activeTool = .shape
            updateToolHighlights()
        }
    }

    @objc private func eraserFilterChanged() {
        let idx = eraserPopup.indexOfSelectedItem
        if idx >= 0 && idx < EraserFilter.allCases.count {
            canvas.eraserFilter = EraserFilter.allCases[idx]
            canvas.activeTool = .eraser
            updateToolHighlights()
            setStatus("Selective Eraser: \(canvas.eraserFilter.rawValue)")
        }
    }

    @objc private func selectSwatch(_ sender: NSButton) {
        let idx = sender.tag - 500
        guard idx >= 0 && idx < paletteColors.count else { return }
        let color = paletteColors[idx].1
        canvas.activeColor = color
        canvas.activeStickyHex = RGBA(color).hexString
        customColorWell.color = color
        if canvas.hasSelection {
            canvas.recolorSelection(color)
        }
        quickColorPill.syncSelection(color: color, width: canvas.strokeWidth)
        setStatus("Color: \(paletteColors[idx].0) (\(RGBA(color).hexString))")
    }

    @objc private func customColorChanged() {
        let c = customColorWell.color
        canvas.activeColor = c
        canvas.activeStickyHex = RGBA(c).hexString
        if canvas.hasSelection { canvas.recolorSelection(c) }
        quickColorPill.syncSelection(color: c, width: canvas.strokeWidth)
        setStatus("Custom color: \(RGBA(c).hexString)")
    }

    @objc private func selectStickyPreset(_ sender: NSMenuItem) {
        let idx = sender.tag
        guard idx >= 0 && idx < stickyPresets.count else { return }
        canvas.activeStickyHex = stickyPresets[idx].1
        canvas.activeTool = .stickyNote
        updateToolHighlights()
        setStatus("Sticky Note color: \(stickyPresets[idx].0) (\(stickyPresets[idx].1))")
    }

    @objc private func widthChanged() {
        canvas.strokeWidth = widthSlider.doubleValue
        canvas.highlighterWidth = max(12.0, widthSlider.doubleValue * 5.0)
        quickColorPill.syncSelection(color: canvas.activeColor, width: canvas.strokeWidth)
    }

    @objc private func togglePalmRejection() {
        canvas.palmRejectionEnabled.toggle()
        palmButton.contentTintColor = canvas.palmRejectionEnabled ? .controlAccentColor : .labelColor
        palmButton.toolTip = canvas.palmRejectionEnabled ? "Palm Rejection: ON (Pen Priority)" : "Palm Rejection: OFF"
        setStatus(canvas.palmRejectionEnabled ? "✋ Palm Rejection ON (Focus Pen priority)" : "✋ Palm Rejection OFF")
    }

    @objc private func toggleSnapAction() {
        canvas.snappingEnabled.toggle()
        snapButton.contentTintColor = canvas.snappingEnabled ? .controlAccentColor : .labelColor
        snapButton.toolTip = canvas.snappingEnabled ? "Object Snapping & Alignment Guides: ON" : "Object Snapping: OFF"
        setStatus(canvas.snappingEnabled ? "🧲 Object Snapping & Alignment Guides ON" : "🧲 Object Snapping OFF")
    }

    @objc private func templateChanged() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count else { return }
        let idx = templatePopup.indexOfSelectedItem
        guard idx >= 0 && idx < PaperTemplate.allCases.count else { return }
        let tpl = PaperTemplate.allCases[idx]
        undoStack.append(nb.pages[activePageIndex])
        nb.pages[activePageIndex].template = tpl
        nb.pages[activePageIndex].width = Double(tpl.defaultSize.width)
        nb.pages[activePageIndex].height = Double(tpl.defaultSize.height)
        nb.defaultTemplate = tpl
        NotesStore.shared.save(nb)
        displayCurrentPage()
        setStatus("Page template: \(tpl.rawValue)")
    }

    // MARK: - Smart Editing, Diagramming, Tables, Lock & Rotate

    @objc private func addConnectedNodeAction() { canvas.addConnectedDiagramNode() }
    @objc private func insertTableAction() { canvas.insertTable(rows: 3, cols: 3) }
    @objc private func toggleLockSelectionAction() { canvas.toggleLockSelection() }
    @objc private func rotateSelectionCWAction() { canvas.rotateSelection(by: 15.0) }
    @objc private func rotateSelectionCCWAction() { canvas.rotateSelection(by: -15.0) }
    @objc private func deleteSelectionAction() { canvas.deleteSelection() }
    @objc private func restyleHandwritingAction() { canvas.smartRestyleHandwriting() }
    @objc private func straightenStrokesAction() { canvas.smartStraightenSelection() }

    // MARK: - Layers Manager

    @objc private func showLayersSheet() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count else { return }
        var page = nb.pages[activePageIndex]
        _ = page.ensureLayers()
        var layers = page.effectiveLayers

        let alert = NSAlert()
        alert.messageText = "Layers Manager (Page \(activePageIndex + 1))"
        alert.informativeText = "Choose active layer, toggle visibility (👁) or lock (🔒), or add a new layer."

        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 6
        stack.frame = NSRect(x: 0, y: 0, width: 340, height: CGFloat(max(1, layers.count) * 28 + 36))

        let activePopup = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 320, height: 24), pullsDown: false)
        var visChecks: [NSButton] = []
        var lockChecks: [NSButton] = []

        for (i, layer) in layers.enumerated() {
            activePopup.addItem(withTitle: "Active: \(layer.name)")
            if layer.id == canvas.activeLayerID { activePopup.selectItem(at: i) }
            let row = NSStackView()
            row.orientation = .horizontal
            row.spacing = 10
            let nameLbl = NSTextField(labelWithString: layer.name)
            nameLbl.widthAnchor.constraint(equalToConstant: 120).isActive = true
            let vis = NSButton(checkboxWithTitle: "Visible", target: nil, action: nil)
            vis.state = layer.isVisible ? .on : .off
            let lck = NSButton(checkboxWithTitle: "Locked", target: nil, action: nil)
            lck.state = layer.isLocked ? .on : .off
            visChecks.append(vis)
            lockChecks.append(lck)
            row.addArrangedSubview(nameLbl)
            row.addArrangedSubview(vis)
            row.addArrangedSubview(lck)
            stack.addArrangedSubview(row)
        }
        stack.insertArrangedSubview(activePopup, at: 0)
        alert.accessoryView = stack

        alert.addButton(withTitle: "Apply")
        alert.addButton(withTitle: "+ Add Layer")
        alert.addButton(withTitle: "Cancel")

        let resp = alert.runModal()
        if resp == .alertFirstButtonReturn {
            for i in layers.indices {
                layers[i].isVisible = (visChecks[i].state == .on)
                layers[i].isLocked = (lockChecks[i].state == .on)
            }
            page.layers = layers
            nb.pages[activePageIndex] = page
            NotesStore.shared.save(nb)
            let selIdx = max(0, min(activePopup.indexOfSelectedItem, layers.count - 1))
            canvas.activeLayerID = layers[selIdx].id
            canvas.page = page
            updateLayerButtonTitle()
            setStatus("Updated \(layers.count) layer(s) — active: \(layers[selIdx].name)")
        } else if resp == .alertSecondButtonReturn {
            let newLayer = NoteLayer(id: UUID(), name: "Layer \(layers.count + 1)", isVisible: true, isLocked: false)
            layers.append(newLayer)
            page.layers = layers
            nb.pages[activePageIndex] = page
            NotesStore.shared.save(nb)
            canvas.activeLayerID = newLayer.id
            canvas.page = page
            updateLayerButtonTitle()
            setStatus("Added \(newLayer.name)")
        }
    }

    // MARK: - Meeting Assistant (Audio Recording, Synchronized Replay, Offline Summary)

    @objc private func toggleRecordingAction() {
        if audioController.isRecording {
            if let clip = audioController.stopRecording(), var nb = currentNotebook, activePageIndex < nb.pages.count {
                var clips = nb.pages[activePageIndex].effectiveAudioClips
                clips.append(clip)
                nb.pages[activePageIndex].audioClips = clips
                NotesStore.shared.save(nb)
                canvas.page = nb.pages[activePageIndex]
                recordButton.title = "🎙️"
                recordButton.contentTintColor = .labelColor
                setStatus("Saved \(Int(clip.durationSec.rounded()))s audio note — tap ▶️ to replay strokes or 📝 Sum to summarize")
            }
        } else {
            if audioController.startRecording() {
                recordButton.title = "⏹"
                recordButton.contentTintColor = .systemRed
            }
        }
    }

    @objc private func togglePlaybackAction() {
        if audioController.isPlaying {
            audioController.stopPlayback()
            replayButton.title = "▶️"
            return
        }
        guard let clip = canvas.page.effectiveAudioClips.last else {
            setStatus("No audio recorded on this page yet — tap 🎙️ first")
            return
        }
        replayButton.title = "⏹"
        audioController.play(clip: clip)
    }

    @objc private func transcribeAudioAction() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count,
              var clips = nb.pages[activePageIndex].audioClips, !clips.isEmpty else {
            setStatus("Record a meeting clip with 🎙️ first, then tap 📝 Sum")
            return
        }
        let lastIdx = clips.count - 1
        setStatus("📝 Transcribing & summarizing meeting offline via Apple Speech…")
        audioController.transcribeAndSummarize(clip: clips[lastIdx]) { [weak self] transcript, summary in
            guard let self = self else { return }
            clips[lastIdx].transcript = transcript
            clips[lastIdx].summary = summary
            nb.pages[self.activePageIndex].audioClips = clips
            let lid = self.canvas.activeLayerID ?? nb.pages[self.activePageIndex].ensureLayers()
            let box = NoteTextBox(
                id: UUID(), layerID: lid, text: summary,
                color: RGBA(hex: "#0F172A"), fontSize: 13.5,
                x: 64, y: 110, width: min(640, nb.pages[self.activePageIndex].width - 128), height: 260,
                rotationDeg: 0, locked: false, fontName: nil
            )
            nb.pages[self.activePageIndex].textBoxes.append(box)
            NotesStore.shared.save(nb)
            self.canvas.page = nb.pages[self.activePageIndex]
            self.setStatus("📝 Inserted offline Meeting Summary onto page")
        }
    }

    // MARK: - Calendar Sync & AI Connector

    @objc private func syncCalendarAction() {
        setStatus("📅 Syncing today's Calendar events…")
        CalendarPlannerSync.fetchTodaySchedule { [weak self] lines, errorMsg in
            guard let self = self else { return }
            if let err = errorMsg, lines.isEmpty {
                self.setStatus("📅 \(err)")
                return
            }
            guard var nb = self.currentNotebook, self.activePageIndex < nb.pages.count else { return }
            let lid = self.canvas.activeLayerID ?? nb.pages[self.activePageIndex].ensureLayers()
            let content = "TODAY'S CALENDAR\n" + lines.joined(separator: "\n")
            let box = NoteTextBox(
                id: UUID(), layerID: lid, text: content,
                color: RGBA(hex: "#1E3A8A"), fontSize: 14,
                x: 82, y: 130, width: 320, height: min(500, Double(lines.count) * 28 + 50),
                rotationDeg: 0, locked: false, fontName: nil
            )
            nb.pages[self.activePageIndex].textBoxes.append(box)
            NotesStore.shared.save(nb)
            self.canvas.page = nb.pages[self.activePageIndex]
            self.setStatus("📅 Added \(lines.count) calendar event(s) to page")
        }
    }

    @objc private func showAIMenu(_ sender: NSButton) {
        let menu = NSMenu()
        menu.addItem(makeMenuItem("Copy Page Markdown for ChatGPT / Claude / Siri", action: #selector(copyPageForAIAction)))
        menu.addItem(makeMenuItem("Import AI Markdown / Table / Diagram (A -> B -> C)…", action: #selector(importAIMarkdownAction)))
        menu.popUp(positioning: nil, at: NSPoint(x: 0, y: sender.bounds.height), in: sender)
    }

    @objc private func copyPageForAIAction() {
        let title = currentNotebook?.title ?? "Focus Note"
        let md = AIConnector.exportPageAsMarkdown(canvas.page, title: title)
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(md, forType: .string)
        setStatus("🤖 Copied page Markdown (\(md.count) chars) to Clipboard for ChatGPT / Claude / Siri")
    }

    @objc private func importAIMarkdownAction() {
        let alert = NSAlert()
        alert.messageText = "Import AI Output (ChatGPT / Claude / Markdown)"
        alert.informativeText = "Paste Markdown bullets, tables (| Col1 | Col2 |), or flow diagrams (Idea -> Plan -> Ship):"

        let scroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 440, height: 180))
        scroll.hasVerticalScroller = true
        let tv = NSTextView(frame: scroll.bounds)
        tv.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        tv.string = NSPasteboard.general.string(forType: .string) ?? "- Key point 1\n- Key point 2\n\nIdea -> Design -> Build -> Ship"
        scroll.documentView = tv
        alert.accessoryView = scroll
        alert.addButton(withTitle: "Import to Page")
        alert.addButton(withTitle: "Cancel")

        if alert.runModal() == .alertFirstButtonReturn,
           var nb = currentNotebook, activePageIndex < nb.pages.count {
            let lid = canvas.activeLayerID ?? nb.pages[activePageIndex].ensureLayers()
            undoStack.append(nb.pages[activePageIndex])
            let summary = AIConnector.importMarkdown(tv.string, into: &nb.pages[activePageIndex], layerID: lid)
            NotesStore.shared.save(nb)
            canvas.page = nb.pages[activePageIndex]
            setStatus("🤖 \(summary)")
        }
    }

    // MARK: - Folder Colors & Auto-Backup Settings

    @objc private func setFolderColorAction() {
        let folder = currentNotebook?.folder ?? "My Notebooks"
        let alert = NSAlert()
        alert.messageText = "Folder Color (HEX / RGB)"
        alert.informativeText = "Set custom color for folder \"\(folder)\":"
        let box = NSStackView(frame: NSRect(x: 0, y: 0, width: 260, height: 30))
        box.orientation = .horizontal
        box.spacing = 8
        let well = NSColorWell(frame: NSRect(x: 0, y: 0, width: 44, height: 26))
        well.color = NotesStore.shared.colorForFolder(folder, fallbackHex: "#2563EB")
        let hexField = NSTextField(string: RGBA(well.color).hexString)
        hexField.placeholderString = "#2563EB"
        box.addArrangedSubview(well)
        box.addArrangedSubview(hexField)
        alert.accessoryView = box
        alert.addButton(withTitle: "Save Color")
        alert.addButton(withTitle: "Cancel")

        if alert.runModal() == .alertFirstButtonReturn {
            let typed = hexField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            let chosenHex = (typed.hasPrefix("#") && typed.count == 7 && typed != RGBA(well.color).hexString) ? typed : RGBA(well.color).hexString
            NotesStore.shared.setFolderColor(folder: folder, hex: chosenHex)
            tableView.reloadData()
            setStatus("🎨 Folder \"\(folder)\" color set to \(chosenHex)")
        }
    }

    @objc private func showBackupSettings() {
        let alert = NSAlert()
        alert.messageText = "Battery-Saving Auto-Backup"
        alert.informativeText = "Back up notebooks automatically to a local, iCloud Drive, Google Drive, or OneDrive folder."

        let stack = NSStackView(frame: NSRect(x: 0, y: 0, width: 380, height: 74))
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 8

        let pathField = NSTextField(string: NotesStore.shared.backupDirectoryPath)
        pathField.widthAnchor.constraint(equalToConstant: 370).isActive = true

        let freqPopup = NSPopUpButton(frame: .zero, pullsDown: false)
        freqPopup.addItems(withTitles: ["Off (Manual Only)", "Every 15 Minutes (Battery-Saving)", "Hourly (Lowest Power)"])
        switch NotesStore.shared.backupIntervalMinutes {
        case 0: freqPopup.selectItem(at: 0)
        case 60: freqPopup.selectItem(at: 2)
        default: freqPopup.selectItem(at: 1)
        }

        stack.addArrangedSubview(pathField)
        stack.addArrangedSubview(freqPopup)
        alert.accessoryView = stack
        alert.addButton(withTitle: "Save & Backup Now")
        alert.addButton(withTitle: "Choose Folder…")
        alert.addButton(withTitle: "Cancel")

        let resp = alert.runModal()
        if resp == .alertSecondButtonReturn {
            let panel = NSOpenPanel()
            panel.canChooseDirectories = true
            panel.canChooseFiles = false
            panel.canCreateDirectories = true
            if panel.runModal() == .OK, let url = panel.url {
                NotesStore.shared.backupDirectoryPath = url.path
                let count = NotesStore.shared.runBackupNow()
                setStatus("☁️ Backed up \(count) notebook(s) to \(url.lastPathComponent)")
            }
        } else if resp == .alertFirstButtonReturn {
            NotesStore.shared.backupDirectoryPath = pathField.stringValue
            let mins = [0, 15, 60][max(0, min(2, freqPopup.indexOfSelectedItem))]
            NotesStore.shared.backupIntervalMinutes = mins
            let count = NotesStore.shared.runBackupNow()
            setStatus("☁️ Auto-Backup saved (\(mins == 0 ? "Off" : "\(mins)m")) — backed up \(count) notebook(s)")
        }
    }

    @objc private func runBackupNowAction() {
        let count = NotesStore.shared.runBackupNow()
        setStatus("☁️ Backed up \(count) notebook(s) to \(NotesStore.shared.backupDirectoryPath)")
    }

    // MARK: - Notebook, Page, PDF & Image Operations

    @objc private func undoAction() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count, let prev = undoStack.popLast() else { return }
        redoStack.append(nb.pages[activePageIndex])
        nb.pages[activePageIndex] = prev
        NotesStore.shared.save(nb)
        displayCurrentPage()
        setStatus("Undo")
    }

    @objc private func redoAction() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count, let next = redoStack.popLast() else { return }
        undoStack.append(nb.pages[activePageIndex])
        nb.pages[activePageIndex] = next
        NotesStore.shared.save(nb)
        displayCurrentPage()
        setStatus("Redo")
    }

    @objc private func clearPageAction() {
        guard var nb = currentNotebook, activePageIndex < nb.pages.count else { return }
        undoStack.append(nb.pages[activePageIndex])
        nb.pages[activePageIndex].strokes.removeAll { !$0.isLocked }
        nb.pages[activePageIndex].shapes.removeAll { !$0.isLocked }
        nb.pages[activePageIndex].textBoxes.removeAll { !$0.isLocked }
        nb.pages[activePageIndex].stickies = nb.pages[activePageIndex].effectiveStickies.filter { $0.locked }
        nb.pages[activePageIndex].tables = nb.pages[activePageIndex].effectiveTables.filter { $0.locked }
        nb.pages[activePageIndex].images.removeAll { !$0.isLocked }
        NotesStore.shared.save(nb)
        displayCurrentPage()
        setStatus("Cleared unlocked items on page")
    }

    @objc private func prevPageAction() {
        guard activePageIndex > 0 else { return }
        activePageIndex -= 1
        undoStack.removeAll(); redoStack.removeAll()
        displayCurrentPage()
    }

    @objc private func nextPageAction() {
        guard let nb = currentNotebook, activePageIndex + 1 < nb.pages.count else { return }
        activePageIndex += 1
        undoStack.removeAll(); redoStack.removeAll()
        displayCurrentPage()
    }

    @objc private func addNewPage() {
        guard var nb = currentNotebook else { return }
        nb.pages.insert(NotePage.blank(template: nb.defaultTemplate), at: activePageIndex + 1)
        activePageIndex += 1
        NotesStore.shared.save(nb)
        displayCurrentPage()
        setStatus("Added page \(activePageIndex + 1)")
    }

    @objc private func zoomInAction() {
        canvas.zoomScale = min(3.0, canvas.zoomScale + 0.15)
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
        relayoutCanvas()
    }

    @objc private func zoomOutAction() {
        canvas.zoomScale = max(0.35, canvas.zoomScale - 0.15)
        zoomLabel.stringValue = "\(Int((canvas.zoomScale * 100).rounded()))%"
        relayoutCanvas()
    }

    @objc private func zoomResetAction() {
        canvas.zoomScale = 1.0
        zoomLabel.stringValue = "100%"
        relayoutCanvas()
    }

    @objc private func createNewNotebook() {
        promptNewNotebook(defaultTitle: "Notebook \(NotesStore.shared.notebooks.count + 1)", defaultFolder: "My Notebooks", defaultTemplate: .ruled)
    }

    @objc private func createNewWhiteboard() {
        let nb = NotesStore.shared.createNotebook(title: "Whiteboard \(NotesStore.shared.notebooks.count + 1)", folder: "My Notebooks", template: .whiteboard, coverHex: "#0EA5E9")
        openNotebookIDs.append(nb.id)
        if let idx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == nb.id }) {
            loadActiveNotebook(index: idx, pageIndex: 0)
            canvas.zoomScale = 0.65
            zoomLabel.stringValue = "65%"
            relayoutCanvas()
        }
        setStatus("Created wide Whiteboard (2400×1600, 4x lighter offscreen CPU cache)")
    }

    @objc private func createNewPlanner() {
        let fmt = DateFormatter()
        fmt.dateFormat = "MMM d Planner"
        let nb = NotesStore.shared.createNotebook(title: fmt.string(from: Date()), folder: "Planners", template: .dailyPlanner, coverHex: "#D97706")
        openNotebookIDs.append(nb.id)
        if let idx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == nb.id }) {
            loadActiveNotebook(index: idx, pageIndex: 0)
        }
        setStatus("Created Daily Planner — tap 📅 to sync today's Calendar events")
    }

    private func promptNewNotebook(defaultTitle: String, defaultFolder: String, defaultTemplate: PaperTemplate) {
        let alert = NSAlert()
        alert.messageText = "New Notebook"
        alert.informativeText = "Enter title, folder, and paper template:"

        let stack = NSStackView(frame: NSRect(x: 0, y: 0, width: 280, height: 84))
        stack.orientation = .vertical
        stack.spacing = 6
        let titleField = NSTextField(string: defaultTitle)
        let folderField = NSTextField(string: defaultFolder)
        let tplPopup = NSPopUpButton(frame: .zero, pullsDown: false)
        for tpl in PaperTemplate.allCases { tplPopup.addItem(withTitle: tpl.rawValue) }
        tplPopup.selectItem(withTitle: defaultTemplate.rawValue)
        stack.addArrangedSubview(titleField)
        stack.addArrangedSubview(folderField)
        stack.addArrangedSubview(tplPopup)
        alert.accessoryView = stack
        alert.addButton(withTitle: "Create")
        alert.addButton(withTitle: "Cancel")

        if alert.runModal() == .alertFirstButtonReturn {
            let title = titleField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            let folder = folderField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            let tpl = PaperTemplate.allCases[max(0, tplPopup.indexOfSelectedItem)]
            let nb = NotesStore.shared.createNotebook(
                title: title.isEmpty ? "Untitled Note" : title,
                folder: folder.isEmpty ? "My Notebooks" : folder,
                template: tpl,
                coverHex: NotesStore.shared.folderColors[folder] ?? "#2563EB"
            )
            openNotebookIDs.append(nb.id)
            if let idx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == nb.id }) {
                loadActiveNotebook(index: idx, pageIndex: 0)
            }
        }
    }

    @objc private func importPDFAction() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.pdf]
        panel.allowsMultipleSelection = false
        if panel.runModal() == .OK, let url = panel.url {
            importPDF(from: url)
        }
    }

    private func importPDF(from url: URL) {
        guard let filename = NotesStore.shared.importAsset(from: url, ext: "pdf"),
              let doc = NotesStore.shared.pdfDocument(named: filename),
              doc.pageCount > 0 else {
            setStatus("Failed to import PDF")
            return
        }
        var pages: [NotePage] = []
        let count = min(doc.pageCount, 200)
        for i in 0..<count {
            let bounds = doc.page(at: i)?.bounds(for: .mediaBox) ?? CGRect(x: 0, y: 0, width: 794, height: 1123)
            let w = max(400, min(1400, Double(bounds.width)))
            let h = max(400, min(1800, Double(bounds.height)))
            var pg = NotePage.blank(template: .blank)
            pg.width = w; pg.height = h; pg.pdfFilename = filename; pg.pdfPageIndex = i
            pages.append(pg)
        }
        let now = Date()
        let title = url.deletingPathExtension().lastPathComponent
        let nb = Notebook(
            id: UUID(), title: title, folder: "PDFs", coverHex: "#DC2626",
            defaultTemplate: .blank, createdAt: now, updatedAt: now, pages: pages
        )
        NotesStore.shared.save(nb)
        openNotebookIDs.append(nb.id)
        if let idx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == nb.id }) {
            loadActiveNotebook(index: idx, pageIndex: 0)
        }
        setStatus("Imported PDF \"\(title)\" (\(pages.count) pages) — text is searchable via Context Search")
    }

    @objc private func insertImageAction() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.image]
        panel.allowsMultipleSelection = false
        if panel.runModal() == .OK, let url = panel.url, let img = NSImage(contentsOf: url) {
            canvas.insertImage(img)
        }
    }

    @objc private func showExportPDFMenu(_ sender: NSButton) {
        let menu = NSMenu()
        menu.addItem(makeMenuItem("Export Vector PDF (Sharp at Any Zoom)…", action: #selector(exportVectorPDFAction)))
        menu.addItem(makeMenuItem("Export Flattened PDF (2× Exact Visual Fidelity)…", action: #selector(exportFlattenedPDFAction)))
        menu.popUp(positioning: nil, at: NSPoint(x: 0, y: sender.bounds.height), in: sender)
    }

    @objc private func exportVectorPDFAction() { exportPDF(mode: .vector) }
    @objc private func exportFlattenedPDFAction() { exportPDF(mode: .flattened) }

    private func exportPDF(mode: PDFExportMode) {
        guard let nb = currentNotebook else { return }
        let suffix = mode == .vector ? "vector" : "flattened"
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.pdf]
        panel.nameFieldStringValue = "\(nb.title)-\(suffix).pdf"
        if panel.runModal() == .OK, let url = panel.url {
            if PageRenderer.exportPDF(notebook: nb, to: url, mode: mode) {
                setStatus("Exported \(mode == .vector ? "Vector" : "Flattened") PDF → \(url.lastPathComponent)")
            } else {
                setStatus("PDF export failed")
            }
        }
    }

    @objc private func showAbout() {
        let alert = NSAlert()
        alert.messageText = "Focus Notes Pro 2.0"
        alert.informativeText = """
        Free, open-source, 100% offline Pro Handwriting, Whiteboard, PDF & Meeting Notebook for macOS and iPadOS.

        Highlights:
        • 4x Lighter CPU offscreen-cached canvas & wide Whiteboards
        • Xiaomi Focus Pen pressure, Palm Rejection, Selective Eraser & Lasso
        • Layers Manager (Hide/Lock), Object Snapping, Lock Objects, Free Rotation
        • Sticky Notes, Editable Tables, Quick Diagramming (+Connect)
        • Smart Ink Restyle & Straighten (Offline Apple Vision OCR)
        • Global Context Search across handwriting, PDFs, stickies & transcripts
        • Meeting Assistant: Audio Recording, Synchronized Stroke Replay & Offline Summary
        • Daily Planner + EventKit Calendar Sync
        • Vector & Flattened PDF Export + Battery-Saving Auto-Backup
        • ChatGPT / Claude / Siri Markdown & Diagram Connector
        """
        alert.runModal()
    }

    // MARK: - Sidebar TableView DataSource & Delegate

    func numberOfRows(in tableView: NSTableView) -> Int {
        isSearching ? searchResults.count : NotesStore.shared.notebooks.count
    }

    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        let id = NSUserInterfaceItemIdentifier("nbCell")
        let dotID = NSUserInterfaceItemIdentifier("dot")
        let cell = (tableView.makeView(withIdentifier: id, owner: self) as? NSTableCellView) ?? {
            let v = NSTableCellView(frame: NSRect(x: 0, y: 0, width: 216, height: 50))
            v.identifier = id
            let dot = NSView(frame: NSRect(x: 6, y: 18, width: 10, height: 10))
            dot.wantsLayer = true
            dot.layer?.cornerRadius = 5
            dot.identifier = dotID
            let title = NSTextField(labelWithString: "")
            title.font = NSFont.systemFont(ofSize: 12.5, weight: .semibold)
            title.lineBreakMode = .byTruncatingTail
            title.frame = NSRect(x: 22, y: 24, width: 186, height: 18)
            title.tag = 11
            let sub = NSTextField(labelWithString: "")
            sub.font = NSFont.systemFont(ofSize: 10.5)
            sub.textColor = .secondaryLabelColor
            sub.lineBreakMode = .byTruncatingTail
            sub.frame = NSRect(x: 22, y: 6, width: 186, height: 15)
            sub.tag = 12
            v.addSubview(dot)
            v.addSubview(title)
            v.addSubview(sub)
            return v
        }()

        let dotView = cell.subviews.first(where: { $0.identifier == dotID })
        if isSearching {
            guard row < searchResults.count else { return cell }
            let hit = searchResults[row]
            dotView?.layer?.backgroundColor = NSColor.controlAccentColor.cgColor
            (cell.viewWithTag(11) as? NSTextField)?.stringValue = hit.notebook.title
            (cell.viewWithTag(12) as? NSTextField)?.stringValue = hit.snippet
            return cell
        }

        guard row < NotesStore.shared.notebooks.count else { return cell }
        let nb = NotesStore.shared.notebooks[row]
        let folderColor = NotesStore.shared.colorForFolder(nb.folder, fallbackHex: nb.coverHex)
        dotView?.layer?.backgroundColor = folderColor.cgColor
        (cell.viewWithTag(11) as? NSTextField)?.stringValue = nb.title
        (cell.viewWithTag(12) as? NSTextField)?.stringValue = "\(nb.folder) • \(nb.pages.count)p"
        return cell
    }

    func tableViewSelectionDidChange(_ notification: Notification) {
        let row = tableView.selectedRow
        guard row >= 0 else { return }
        if isSearching {
            guard row < searchResults.count else { return }
            let hit = searchResults[row]
            if let nbIdx = NotesStore.shared.notebooks.firstIndex(where: { $0.id == hit.notebook.id }) {
                loadActiveNotebook(index: nbIdx, pageIndex: hit.pageIndex)
            }
        } else if row < NotesStore.shared.notebooks.count && row != activeNotebookIndex {
            loadActiveNotebook(index: row, pageIndex: 0)
        }
    }
}
