// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.1 — Android-Matched Dark Precision Popovers (Pen, Highlighter, Eraser),
// Visual Page Grid Popover, Floating Left-Edge Quick Color & Thickness Pill, and Floating Bottom Tool Dock.

import AppKit
import Foundation

// MARK: - Shared Dark Card Styling

private enum DarkCardTheme {
    static let cardBg = NSColor(red: 0.13, green: 0.15, blue: 0.19, alpha: 0.98)
    static let tileBg = NSColor(red: 0.20, green: 0.22, blue: 0.27, alpha: 1.0)
    static let tileSelectedBg = NSColor(red: 0.08, green: 0.30, blue: 0.38, alpha: 1.0)
    static let tileBorder = NSColor(white: 1.0, alpha: 0.12)
    static let cyanAccent = NSColor(red: 0.18, green: 0.78, blue: 0.96, alpha: 1.0)
    static let pillBg = NSColor(red: 0.11, green: 0.13, blue: 0.17, alpha: 0.94)
    static let dangerRed = NSColor(red: 0.92, green: 0.28, blue: 0.30, alpha: 1.0)
    static let subText = NSColor(white: 0.74, alpha: 1.0)

    static func styleSelectableCard(_ btn: NSButton, selected: Bool, cornerRadius: CGFloat = 10) {
        btn.isBordered = false
        btn.wantsLayer = true
        btn.layer?.cornerRadius = cornerRadius
        btn.layer?.backgroundColor = (selected ? tileSelectedBg : tileBg).cgColor
        btn.layer?.borderWidth = selected ? 2.0 : 1.0
        btn.layer?.borderColor = (selected ? cyanAccent : tileBorder).cgColor
        let titleAttr: [NSAttributedString.Key: Any] = [
            .foregroundColor: selected ? NSColor.white : NSColor(white: 0.88, alpha: 1.0),
            .font: NSFont.systemFont(ofSize: 12, weight: selected ? .bold : .semibold),
        ]
        btn.attributedTitle = NSAttributedString(string: btn.title, attributes: titleAttr)
    }

    static func makeHeader(_ text: String) -> NSTextField {
        let lbl = NSTextField(labelWithString: text)
        lbl.font = NSFont.systemFont(ofSize: 17, weight: .bold)
        lbl.textColor = .white
        return lbl
    }

    static func makeSectionLabel(_ text: String) -> NSTextField {
        let lbl = NSTextField(labelWithString: text)
        lbl.font = NSFont.systemFont(ofSize: 11.5, weight: .semibold)
        lbl.textColor = subText
        return lbl
    }

    static func makeDoneButton(target: AnyObject, action: Selector) -> NSButton {
        let b = NSButton(title: "DONE", target: target, action: action)
        b.isBordered = false
        b.wantsLayer = true
        b.layer?.cornerRadius = 8
        b.layer?.backgroundColor = NSColor(red: 0.08, green: 0.30, blue: 0.38, alpha: 0.55).cgColor
        b.attributedTitle = NSAttributedString(
            string: "DONE",
            attributes: [
                .foregroundColor: cyanAccent,
                .font: NSFont.systemFont(ofSize: 12.5, weight: .bold),
            ]
        )
        b.widthAnchor.constraint(equalToConstant: 76).isActive = true
        b.heightAnchor.constraint(equalToConstant: 30).isActive = true
        return b
    }

    static func makeSwitchRow(title: String, isOn: Bool, target: AnyObject, action: Selector) -> (NSStackView, NSSwitch) {
        let lbl = NSTextField(labelWithString: title)
        lbl.font = NSFont.systemFont(ofSize: 13, weight: .medium)
        lbl.textColor = .white
        let sw = NSSwitch()
        sw.state = isOn ? .on : .off
        sw.controlSize = .small
        sw.target = target
        sw.action = action
        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let row = NSStackView(views: [lbl, spacer, sw])
        row.orientation = .horizontal
        row.alignment = .centerY
        row.distribution = .fill
        return (row, sw)
    }
}

// MARK: - 1. Pen Settings Dark Card Popover

final class PenSettingsPopoverVC: NSViewController {
    private let canvas: NoteCanvasView
    private let onChanged: () -> Void
    private let onDismiss: () -> Void

    private var tipButtons: [(PenTipStyle, NSButton)] = []
    private var widthSlider: NSSlider!
    private var widthValueLabel: NSTextField!
    private var holdSwitch: NSSwitch!
    private var scribbleSwitch: NSSwitch!

    init(canvas: NoteCanvasView, onChanged: @escaping () -> Void, onDismiss: @escaping () -> Void) {
        self.canvas = canvas
        self.onChanged = onChanged
        self.onDismiss = onDismiss
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func loadView() {
        let root = NSView(frame: NSRect(x: 0, y: 0, width: 340, height: 292))
        root.wantsLayer = true
        root.layer?.backgroundColor = DarkCardTheme.cardBg.cgColor
        self.view = root

        let mainStack = NSStackView()
        mainStack.orientation = .vertical
        mainStack.alignment = .leading
        mainStack.spacing = 12
        mainStack.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(mainStack)

        mainStack.addArrangedSubview(DarkCardTheme.makeHeader("Pen"))

        // 2x2 Visual Pen Style Grid
        let styles = PenTipStyle.allCases
        let icons = ["🖊️", "✒️", "✏️", "🖍️"]
        let rowA = NSStackView()
        rowA.orientation = .horizontal
        rowA.distribution = .fillEqually
        rowA.spacing = 8
        let rowB = NSStackView()
        rowB.orientation = .horizontal
        rowB.distribution = .fillEqually
        rowB.spacing = 8

        for (i, tip) in styles.enumerated() {
            let icon = i < icons.count ? icons[i] : "✒️"
            let btn = NSButton(title: "\(icon)  \(tip.rawValue.uppercased())", target: self, action: #selector(selectTip(_:)))
            btn.tag = i
            btn.heightAnchor.constraint(equalToConstant: 42).isActive = true
            DarkCardTheme.styleSelectableCard(btn, selected: tip == canvas.activePenTip)
            tipButtons.append((tip, btn))
            if i < 2 { rowA.addArrangedSubview(btn) } else { rowB.addArrangedSubview(btn) }
        }
        rowA.widthAnchor.constraint(equalToConstant: 304).isActive = true
        rowB.widthAnchor.constraint(equalToConstant: 304).isActive = true
        mainStack.addArrangedSubview(rowA)
        mainStack.addArrangedSubview(rowB)

        // Stroke Thickness Slider
        widthValueLabel = DarkCardTheme.makeSectionLabel("Stroke Thickness: \(String(format: "%.1f", canvas.strokeWidth)) pt")
        mainStack.addArrangedSubview(widthValueLabel)
        widthSlider = NSSlider(value: canvas.strokeWidth, minValue: 1.0, maxValue: 14.0, target: self, action: #selector(widthChanged))
        widthSlider.widthAnchor.constraint(equalToConstant: 304).isActive = true
        mainStack.addArrangedSubview(widthSlider)

        // Switches
        let (holdRow, hSw) = DarkCardTheme.makeSwitchRow(
            title: "Hold to Convert to Shape",
            isOn: canvas.holdToConvertToShape,
            target: self,
            action: #selector(holdToggled)
        )
        holdSwitch = hSw
        holdRow.widthAnchor.constraint(equalToConstant: 304).isActive = true
        mainStack.addArrangedSubview(holdRow)

        let (scribbleRow, sSw) = DarkCardTheme.makeSwitchRow(
            title: "Scribble to Erase",
            isOn: canvas.scribbleToErase,
            target: self,
            action: #selector(scribbleToggled)
        )
        scribbleSwitch = sSw
        scribbleRow.widthAnchor.constraint(equalToConstant: 304).isActive = true
        mainStack.addArrangedSubview(scribbleRow)

        // DONE row
        let footerSpacer = NSView()
        footerSpacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let doneBtn = DarkCardTheme.makeDoneButton(target: self, action: #selector(doneClicked))
        let footer = NSStackView(views: [footerSpacer, doneBtn])
        footer.orientation = .horizontal
        footer.widthAnchor.constraint(equalToConstant: 304).isActive = true
        mainStack.addArrangedSubview(footer)

        NSLayoutConstraint.activate([
            mainStack.topAnchor.constraint(equalTo: root.topAnchor, constant: 16),
            mainStack.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 18),
            mainStack.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -18),
            mainStack.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -16),
        ])
        preferredContentSize = NSSize(width: 340, height: 292)
    }

    @objc private func selectTip(_ sender: NSButton) {
        let all = PenTipStyle.allCases
        guard sender.tag >= 0, sender.tag < all.count else { return }
        canvas.activePenTip = all[sender.tag]
        for (tip, btn) in tipButtons {
            DarkCardTheme.styleSelectableCard(btn, selected: tip == canvas.activePenTip)
        }
        onChanged()
    }

    @objc private func widthChanged() {
        canvas.strokeWidth = widthSlider.doubleValue
        widthValueLabel.stringValue = "Stroke Thickness: \(String(format: "%.1f", canvas.strokeWidth)) pt"
        onChanged()
    }

    @objc private func holdToggled() {
        canvas.holdToConvertToShape = (holdSwitch.state == .on)
        onChanged()
    }

    @objc private func scribbleToggled() {
        canvas.scribbleToErase = (scribbleSwitch.state == .on)
        onChanged()
    }

    @objc private func doneClicked() { onDismiss() }
}

// MARK: - 2. Highlighter Settings Dark Card Popover (Matches Android Screenshot)

final class HighlighterSettingsPopoverVC: NSViewController {
    private let canvas: NoteCanvasView
    private let onChanged: () -> Void
    private let onDismiss: () -> Void

    private var tipButtons: [(HighlighterTipStyle, NSButton)] = []
    private var widthSlider: NSSlider!
    private var widthValueLabel: NSTextField!
    private var holdSwitch: NSSwitch!
    private var straightSwitch: NSSwitch!

    init(canvas: NoteCanvasView, onChanged: @escaping () -> Void, onDismiss: @escaping () -> Void) {
        self.canvas = canvas
        self.onChanged = onChanged
        self.onDismiss = onDismiss
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func loadView() {
        let root = NSView(frame: NSRect(x: 0, y: 0, width: 356, height: 256))
        root.wantsLayer = true
        root.layer?.backgroundColor = DarkCardTheme.cardBg.cgColor
        self.view = root

        let mainStack = NSStackView()
        mainStack.orientation = .vertical
        mainStack.alignment = .leading
        mainStack.spacing = 12
        mainStack.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(mainStack)

        mainStack.addArrangedSubview(DarkCardTheme.makeHeader("Highlighter"))

        // Side-by-side CHISEL / ROUND cards matching Android screenshot
        let tipRow = NSStackView()
        tipRow.orientation = .horizontal
        tipRow.distribution = .fillEqually
        tipRow.spacing = 10
        tipRow.widthAnchor.constraint(equalToConstant: 320).isActive = true

        for (i, tip) in HighlighterTipStyle.allCases.enumerated() {
            let icon = (tip == .chisel) ? "📐" : "🖍️"
            let btn = NSButton(title: "\(icon)  \(tip.rawValue.uppercased())", target: self, action: #selector(selectTip(_:)))
            btn.tag = i
            btn.heightAnchor.constraint(equalToConstant: 48).isActive = true
            DarkCardTheme.styleSelectableCard(btn, selected: tip == canvas.activeHighlighterTip, cornerRadius: 11)
            tipButtons.append((tip, btn))
            tipRow.addArrangedSubview(btn)
        }
        mainStack.addArrangedSubview(tipRow)

        // Highlighter Width slider
        widthValueLabel = DarkCardTheme.makeSectionLabel("Highlighter Width: \(Int(canvas.highlighterWidth.rounded())) pt")
        mainStack.addArrangedSubview(widthValueLabel)
        widthSlider = NSSlider(value: canvas.highlighterWidth, minValue: 10.0, maxValue: 44.0, target: self, action: #selector(widthChanged))
        widthSlider.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(widthSlider)

        // Switches
        let (holdRow, hSw) = DarkCardTheme.makeSwitchRow(
            title: "Hold to Convert to Shape",
            isOn: canvas.holdToConvertToShape,
            target: self,
            action: #selector(holdToggled)
        )
        holdSwitch = hSw
        holdRow.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(holdRow)

        let (straightRow, stSw) = DarkCardTheme.makeSwitchRow(
            title: "Draw straight lines",
            isOn: canvas.highlighterStraightLines,
            target: self,
            action: #selector(straightToggled)
        )
        straightSwitch = stSw
        straightRow.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(straightRow)

        let footerSpacer = NSView()
        footerSpacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let doneBtn = DarkCardTheme.makeDoneButton(target: self, action: #selector(doneClicked))
        let footer = NSStackView(views: [footerSpacer, doneBtn])
        footer.orientation = .horizontal
        footer.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(footer)

        NSLayoutConstraint.activate([
            mainStack.topAnchor.constraint(equalTo: root.topAnchor, constant: 16),
            mainStack.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 18),
            mainStack.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -18),
            mainStack.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -16),
        ])
        preferredContentSize = NSSize(width: 356, height: 256)
    }

    @objc private func selectTip(_ sender: NSButton) {
        let all = HighlighterTipStyle.allCases
        guard sender.tag >= 0, sender.tag < all.count else { return }
        canvas.activeHighlighterTip = all[sender.tag]
        for (tip, btn) in tipButtons {
            DarkCardTheme.styleSelectableCard(btn, selected: tip == canvas.activeHighlighterTip, cornerRadius: 11)
        }
        onChanged()
    }

    @objc private func widthChanged() {
        canvas.highlighterWidth = widthSlider.doubleValue
        widthValueLabel.stringValue = "Highlighter Width: \(Int(canvas.highlighterWidth.rounded())) pt"
        onChanged()
    }

    @objc private func holdToggled() {
        canvas.holdToConvertToShape = (holdSwitch.state == .on)
        onChanged()
    }

    @objc private func straightToggled() {
        canvas.highlighterStraightLines = (straightSwitch.state == .on)
        onChanged()
    }

    @objc private func doneClicked() { onDismiss() }
}

// MARK: - 3. Eraser Settings Dark Card Popover

final class EraserSettingsPopoverVC: NSViewController {
    private let canvas: NoteCanvasView
    private let onChanged: () -> Void
    private let onClearPage: () -> Void
    private let onDismiss: () -> Void

    private var sizeButtons: [(EraserSizePreset, NSButton)] = []
    private var filterButtons: [(EraserFilter, NSButton)] = []
    private var entireSwitch: NSSwitch!
    private var autoPrevSwitch: NSSwitch!

    init(canvas: NoteCanvasView, onChanged: @escaping () -> Void, onClearPage: @escaping () -> Void, onDismiss: @escaping () -> Void) {
        self.canvas = canvas
        self.onChanged = onChanged
        self.onClearPage = onClearPage
        self.onDismiss = onDismiss
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func loadView() {
        let root = NSView(frame: NSRect(x: 0, y: 0, width: 356, height: 320))
        root.wantsLayer = true
        root.layer?.backgroundColor = DarkCardTheme.cardBg.cgColor
        self.view = root

        let mainStack = NSStackView()
        mainStack.orientation = .vertical
        mainStack.alignment = .leading
        mainStack.spacing = 11
        mainStack.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(mainStack)

        mainStack.addArrangedSubview(DarkCardTheme.makeHeader("Eraser"))

        // Size Pills (S / M / L / AUTO)
        mainStack.addArrangedSubview(DarkCardTheme.makeSectionLabel("Eraser Size"))
        let sizeRow = NSStackView()
        sizeRow.orientation = .horizontal
        sizeRow.distribution = .fillEqually
        sizeRow.spacing = 8
        sizeRow.widthAnchor.constraint(equalToConstant: 320).isActive = true
        for (i, sz) in EraserSizePreset.allCases.enumerated() {
            let btn = NSButton(title: sz.rawValue, target: self, action: #selector(selectSize(_:)))
            btn.tag = i
            btn.heightAnchor.constraint(equalToConstant: 36).isActive = true
            DarkCardTheme.styleSelectableCard(btn, selected: sz == canvas.eraserSize, cornerRadius: 9)
            sizeButtons.append((sz, btn))
            sizeRow.addArrangedSubview(btn)
        }
        mainStack.addArrangedSubview(sizeRow)

        // Selective Filter Pills (2 rows of 3)
        mainStack.addArrangedSubview(DarkCardTheme.makeSectionLabel("Selective Filter"))
        let fRow1 = NSStackView()
        fRow1.orientation = .horizontal
        fRow1.distribution = .fillEqually
        fRow1.spacing = 6
        fRow1.widthAnchor.constraint(equalToConstant: 320).isActive = true
        let fRow2 = NSStackView()
        fRow2.orientation = .horizontal
        fRow2.distribution = .fillEqually
        fRow2.spacing = 6
        fRow2.widthAnchor.constraint(equalToConstant: 320).isActive = true

        let shortNames: [EraserFilter: String] = [
            .all: "All",
            .highlighterOnly: "Highlighter",
            .pencilOnly: "Pencil",
            .tapeOnly: "Tape",
            .inkOnly: "Pen Ink",
            .shapesOnly: "Shapes",
        ]
        for (i, flt) in EraserFilter.allCases.enumerated() {
            let btn = NSButton(title: shortNames[flt] ?? flt.rawValue, target: self, action: #selector(selectFilter(_:)))
            btn.tag = i
            btn.heightAnchor.constraint(equalToConstant: 32).isActive = true
            DarkCardTheme.styleSelectableCard(btn, selected: flt == canvas.eraserFilter, cornerRadius: 8)
            filterButtons.append((flt, btn))
            if i < 3 { fRow1.addArrangedSubview(btn) } else { fRow2.addArrangedSubview(btn) }
        }
        mainStack.addArrangedSubview(fRow1)
        mainStack.addArrangedSubview(fRow2)

        // Toggles
        let (entireRow, eSw) = DarkCardTheme.makeSwitchRow(
            title: "Erase Entire Stroke",
            isOn: canvas.eraseEntireStroke,
            target: self,
            action: #selector(entireToggled)
        )
        entireSwitch = eSw
        entireRow.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(entireRow)

        let (autoRow, aSw) = DarkCardTheme.makeSwitchRow(
            title: "Auto Select Previous Tool",
            isOn: canvas.autoSelectPreviousTool,
            target: self,
            action: #selector(autoPrevToggled)
        )
        autoPrevSwitch = aSw
        autoRow.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(autoRow)

        // Clear Page (red) + DONE (cyan)
        let clearBtn = NSButton(title: "Clear Page", target: self, action: #selector(clearClicked))
        clearBtn.isBordered = false
        clearBtn.wantsLayer = true
        clearBtn.layer?.cornerRadius = 8
        clearBtn.layer?.backgroundColor = DarkCardTheme.dangerRed.withAlphaComponent(0.18).cgColor
        clearBtn.layer?.borderWidth = 1
        clearBtn.layer?.borderColor = DarkCardTheme.dangerRed.withAlphaComponent(0.55).cgColor
        clearBtn.attributedTitle = NSAttributedString(
            string: "Clear Page",
            attributes: [
                .foregroundColor: DarkCardTheme.dangerRed,
                .font: NSFont.systemFont(ofSize: 12, weight: .bold),
            ]
        )
        clearBtn.widthAnchor.constraint(equalToConstant: 102).isActive = true
        clearBtn.heightAnchor.constraint(equalToConstant: 30).isActive = true

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let doneBtn = DarkCardTheme.makeDoneButton(target: self, action: #selector(doneClicked))
        let footer = NSStackView(views: [clearBtn, spacer, doneBtn])
        footer.orientation = .horizontal
        footer.widthAnchor.constraint(equalToConstant: 320).isActive = true
        mainStack.addArrangedSubview(footer)

        NSLayoutConstraint.activate([
            mainStack.topAnchor.constraint(equalTo: root.topAnchor, constant: 16),
            mainStack.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 18),
            mainStack.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -18),
            mainStack.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -16),
        ])
        preferredContentSize = NSSize(width: 356, height: 320)
    }

    @objc private func selectSize(_ sender: NSButton) {
        let all = EraserSizePreset.allCases
        guard sender.tag >= 0, sender.tag < all.count else { return }
        canvas.eraserSize = all[sender.tag]
        for (sz, btn) in sizeButtons {
            DarkCardTheme.styleSelectableCard(btn, selected: sz == canvas.eraserSize, cornerRadius: 9)
        }
        onChanged()
    }

    @objc private func selectFilter(_ sender: NSButton) {
        let all = EraserFilter.allCases
        guard sender.tag >= 0, sender.tag < all.count else { return }
        canvas.eraserFilter = all[sender.tag]
        for (flt, btn) in filterButtons {
            DarkCardTheme.styleSelectableCard(btn, selected: flt == canvas.eraserFilter, cornerRadius: 8)
        }
        onChanged()
    }

    @objc private func entireToggled() {
        canvas.eraseEntireStroke = (entireSwitch.state == .on)
        onChanged()
    }

    @objc private func autoPrevToggled() {
        canvas.autoSelectPreviousTool = (autoPrevSwitch.state == .on)
        onChanged()
    }

    @objc private func clearClicked() {
        onClearPage()
        onDismiss()
    }

    @objc private func doneClicked() { onDismiss() }
}

// MARK: - 4. Visual Page Grid Popover (⊞ Pages)

final class PageGridPopoverVC: NSViewController {
    private let notebook: Notebook
    private let activePageIndex: Int
    private let onSelectPage: (Int) -> Void
    private let onAddPage: () -> Void
    private let onDuplicatePage: (Int) -> Void
    private let onDeletePage: (Int) -> Void
    private let onDismiss: () -> Void

    init(
        notebook: Notebook,
        activePageIndex: Int,
        onSelectPage: @escaping (Int) -> Void,
        onAddPage: @escaping () -> Void,
        onDuplicatePage: @escaping (Int) -> Void,
        onDeletePage: @escaping (Int) -> Void,
        onDismiss: @escaping () -> Void
    ) {
        self.notebook = notebook
        self.activePageIndex = activePageIndex
        self.onSelectPage = onSelectPage
        self.onAddPage = onAddPage
        self.onDuplicatePage = onDuplicatePage
        self.onDeletePage = onDeletePage
        self.onDismiss = onDismiss
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func loadView() {
        let root = NSView(frame: NSRect(x: 0, y: 0, width: 472, height: 390))
        root.wantsLayer = true
        root.layer?.backgroundColor = DarkCardTheme.cardBg.cgColor
        self.view = root

        let header = DarkCardTheme.makeHeader("Pages (\(notebook.pages.count))")
        let addBtn = NSButton(title: "+ Add Page", target: self, action: #selector(addClicked))
        DarkCardTheme.styleSelectableCard(addBtn, selected: true, cornerRadius: 8)
        addBtn.widthAnchor.constraint(equalToConstant: 96).isActive = true
        addBtn.heightAnchor.constraint(equalToConstant: 28).isActive = true

        let dupBtn = NSButton(title: "Duplicate", target: self, action: #selector(dupClicked))
        DarkCardTheme.styleSelectableCard(dupBtn, selected: false, cornerRadius: 8)
        dupBtn.widthAnchor.constraint(equalToConstant: 80).isActive = true
        dupBtn.heightAnchor.constraint(equalToConstant: 28).isActive = true

        let delBtn = NSButton(title: "Delete", target: self, action: #selector(delClicked))
        delBtn.isEnabled = notebook.pages.count > 1
        DarkCardTheme.styleSelectableCard(delBtn, selected: false, cornerRadius: 8)
        delBtn.widthAnchor.constraint(equalToConstant: 64).isActive = true
        delBtn.heightAnchor.constraint(equalToConstant: 28).isActive = true

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let topBar = NSStackView(views: [header, spacer, addBtn, dupBtn, delBtn])
        topBar.orientation = .horizontal
        topBar.alignment = .centerY
        topBar.spacing = 6
        topBar.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(topBar)

        let scroll = NSScrollView()
        scroll.drawsBackground = false
        scroll.hasVerticalScroller = true
        scroll.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(scroll)

        let gridStack = NSStackView()
        gridStack.orientation = .vertical
        gridStack.alignment = .leading
        gridStack.spacing = 10
        gridStack.edgeInsets = NSEdgeInsets(top: 6, left: 4, bottom: 10, right: 4)
        gridStack.translatesAutoresizingMaskIntoConstraints = false

        let cols = 3
        let count = notebook.pages.count
        var idx = 0
        while idx < count {
            let row = NSStackView()
            row.orientation = .horizontal
            row.spacing = 10
            row.alignment = .top
            for _ in 0..<cols {
                if idx < count {
                    row.addArrangedSubview(makePageCard(index: idx, page: notebook.pages[idx]))
                    idx += 1
                }
            }
            gridStack.addArrangedSubview(row)
        }
        scroll.documentView = gridStack
        NSLayoutConstraint.activate([
            gridStack.topAnchor.constraint(equalTo: scroll.contentView.topAnchor),
            gridStack.leadingAnchor.constraint(equalTo: scroll.contentView.leadingAnchor),
            gridStack.trailingAnchor.constraint(equalTo: scroll.contentView.trailingAnchor),
        ])

        let doneBtn = DarkCardTheme.makeDoneButton(target: self, action: #selector(doneClicked))
        doneBtn.translatesAutoresizingMaskIntoConstraints = false
        root.addSubview(doneBtn)

        NSLayoutConstraint.activate([
            topBar.topAnchor.constraint(equalTo: root.topAnchor, constant: 14),
            topBar.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 16),
            topBar.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -16),

            scroll.topAnchor.constraint(equalTo: topBar.bottomAnchor, constant: 10),
            scroll.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 14),
            scroll.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -14),
            scroll.bottomAnchor.constraint(equalTo: doneBtn.topAnchor, constant: -10),

            doneBtn.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -16),
            doneBtn.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -12),
        ])
        preferredContentSize = NSSize(width: 472, height: 390)
    }

    private func makePageCard(index: Int, page: NotePage) -> NSView {
        let isCurrent = (index == activePageIndex)
        let card = NSView(frame: NSRect(x: 0, y: 0, width: 136, height: 158))
        card.wantsLayer = true
        card.layer?.cornerRadius = 10
        card.layer?.backgroundColor = (isCurrent ? DarkCardTheme.tileSelectedBg : DarkCardTheme.tileBg).cgColor
        card.layer?.borderWidth = isCurrent ? 2.0 : 1.0
        card.layer?.borderColor = (isCurrent ? DarkCardTheme.cyanAccent : DarkCardTheme.tileBorder).cgColor
        card.translatesAutoresizingMaskIntoConstraints = false
        card.widthAnchor.constraint(equalToConstant: 136).isActive = true
        card.heightAnchor.constraint(equalToConstant: 158).isActive = true

        let imgView = NSImageView()
        imgView.imageScaling = .scaleProportionallyUpOrDown
        imgView.wantsLayer = true
        imgView.layer?.cornerRadius = 6
        imgView.layer?.masksToBounds = true
        imgView.layer?.backgroundColor = NSColor.white.cgColor
        if let thumb = PageRenderer.renderOffscreenCache(page, scale: 0.28, selection: RenderSelectionState()) {
            imgView.image = NSImage(cgImage: thumb, size: NSSize(width: CGFloat(thumb.width), height: CGFloat(thumb.height)))
        }
        imgView.translatesAutoresizingMaskIntoConstraints = false
        card.addSubview(imgView)

        let caption = NSTextField(labelWithString: "Page \(index + 1) • \(page.strokes.count)s")
        caption.font = NSFont.systemFont(ofSize: 11, weight: isCurrent ? .bold : .medium)
        caption.textColor = isCurrent ? DarkCardTheme.cyanAccent : .white
        caption.alignment = .center
        caption.translatesAutoresizingMaskIntoConstraints = false
        card.addSubview(caption)

        let tapBtn = NSButton(title: "", target: self, action: #selector(pageCardClicked(_:)))
        tapBtn.isTransparent = true
        tapBtn.tag = index
        tapBtn.translatesAutoresizingMaskIntoConstraints = false
        card.addSubview(tapBtn)

        NSLayoutConstraint.activate([
            imgView.topAnchor.constraint(equalTo: card.topAnchor, constant: 8),
            imgView.leadingAnchor.constraint(equalTo: card.leadingAnchor, constant: 12),
            imgView.trailingAnchor.constraint(equalTo: card.trailingAnchor, constant: -12),
            imgView.heightAnchor.constraint(equalToConstant: 118),

            caption.topAnchor.constraint(equalTo: imgView.bottomAnchor, constant: 5),
            caption.leadingAnchor.constraint(equalTo: card.leadingAnchor, constant: 4),
            caption.trailingAnchor.constraint(equalTo: card.trailingAnchor, constant: -4),

            tapBtn.topAnchor.constraint(equalTo: card.topAnchor),
            tapBtn.bottomAnchor.constraint(equalTo: card.bottomAnchor),
            tapBtn.leadingAnchor.constraint(equalTo: card.leadingAnchor),
            tapBtn.trailingAnchor.constraint(equalTo: card.trailingAnchor),
        ])
        return card
    }

    @objc private func pageCardClicked(_ sender: NSButton) {
        onSelectPage(sender.tag)
        onDismiss()
    }

    @objc private func addClicked() {
        onAddPage()
        onDismiss()
    }

    @objc private func dupClicked() {
        onDuplicatePage(activePageIndex)
        onDismiss()
    }

    @objc private func delClicked() {
        onDeletePage(activePageIndex)
        onDismiss()
    }

    @objc private func doneClicked() { onDismiss() }
}

// MARK: - 5. Floating Left-Edge Quick Color & Thickness Pill (Android Parity)

final class FloatingQuickColorPill: NSView {
    var onSelectColor: ((NSColor, String) -> Void)?
    var onSelectWidth: ((Double) -> Void)?

    private var colorButtons: [(NSColor, String, NSButton)] = []
    private var widthButtons: [(Double, NSButton)] = []

    private let quickColors: [(String, NSColor)] = [
        ("Ink", NSColor(red: 0.10, green: 0.12, blue: 0.18, alpha: 1.0)),
        ("Blue", NSColor(red: 0.11, green: 0.36, blue: 0.88, alpha: 1.0)),
        ("Red", NSColor(red: 0.86, green: 0.17, blue: 0.22, alpha: 1.0)),
        ("Green", NSColor(red: 0.08, green: 0.56, blue: 0.34, alpha: 1.0)),
        ("Amber", NSColor(red: 0.94, green: 0.62, blue: 0.06, alpha: 1.0)),
        ("Yellow", NSColor(red: 0.99, green: 0.88, blue: 0.20, alpha: 1.0)),
    ]
    private let quickWidths: [(Double, CGFloat)] = [(2.0, 8), (4.0, 12), (7.5, 16)]

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.backgroundColor = DarkCardTheme.pillBg.cgColor
        layer?.cornerRadius = 20
        layer?.borderWidth = 1.0
        layer?.borderColor = NSColor(white: 1.0, alpha: 0.14).cgColor

        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .centerX
        stack.spacing = 8
        stack.edgeInsets = NSEdgeInsets(top: 10, left: 7, bottom: 10, right: 7)
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)

        for (i, item) in quickColors.enumerated() {
            let b = NSButton(title: "", target: self, action: #selector(colorTapped(_:)))
            b.isBordered = false
            b.wantsLayer = true
            b.layer?.backgroundColor = item.1.cgColor
            b.layer?.cornerRadius = 11
            b.layer?.borderWidth = i == 0 ? 2.2 : 1.0
            b.layer?.borderColor = (i == 0 ? DarkCardTheme.cyanAccent : NSColor(white: 1.0, alpha: 0.35)).cgColor
            b.toolTip = "Quick Color: \(item.0)"
            b.tag = i
            b.widthAnchor.constraint(equalToConstant: 22).isActive = true
            b.heightAnchor.constraint(equalToConstant: 22).isActive = true
            colorButtons.append((item.1, item.0, b))
            stack.addArrangedSubview(b)
        }

        let sep = NSView()
        sep.wantsLayer = true
        sep.layer?.backgroundColor = NSColor(white: 1.0, alpha: 0.18).cgColor
        sep.widthAnchor.constraint(equalToConstant: 20).isActive = true
        sep.heightAnchor.constraint(equalToConstant: 1).isActive = true
        stack.addArrangedSubview(sep)

        for (i, spec) in quickWidths.enumerated() {
            let b = NSButton(title: "", target: self, action: #selector(widthTapped(_:)))
            b.isBordered = false
            b.wantsLayer = true
            b.layer?.backgroundColor = NSColor(white: 0.90, alpha: 1.0).cgColor
            b.layer?.cornerRadius = spec.1 * 0.5
            b.layer?.borderWidth = i == 0 ? 2.0 : 0.0
            b.layer?.borderColor = DarkCardTheme.cyanAccent.cgColor
            b.toolTip = "Quick Size: \(spec.0) pt"
            b.tag = i
            b.widthAnchor.constraint(equalToConstant: spec.1).isActive = true
            b.heightAnchor.constraint(equalToConstant: spec.1).isActive = true
            widthButtons.append((spec.0, b))
            stack.addArrangedSubview(b)
        }

        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: topAnchor),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor),
            stack.leadingAnchor.constraint(equalTo: leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError() }

    func syncSelection(color: NSColor, width: Double) {
        let targetHex = RGBA(color).hexString
        for (c, _, b) in colorButtons {
            let match = (RGBA(c).hexString == targetHex)
            b.layer?.borderWidth = match ? 2.4 : 1.0
            b.layer?.borderColor = (match ? DarkCardTheme.cyanAccent : NSColor(white: 1.0, alpha: 0.35)).cgColor
        }
        var bestIdx = 0
        var bestDist = Double.greatestFiniteMagnitude
        for (i, pair) in widthButtons.enumerated() {
            let d = abs(pair.0 - width)
            if d < bestDist { bestDist = d; bestIdx = i }
        }
        for (i, pair) in widthButtons.enumerated() {
            pair.1.layer?.borderWidth = (i == bestIdx) ? 2.0 : 0.0
            pair.1.layer?.borderColor = DarkCardTheme.cyanAccent.cgColor
        }
    }

    @objc private func colorTapped(_ sender: NSButton) {
        guard sender.tag >= 0, sender.tag < colorButtons.count else { return }
        let item = colorButtons[sender.tag]
        onSelectColor?(item.0, item.1)
    }

    @objc private func widthTapped(_ sender: NSButton) {
        guard sender.tag >= 0, sender.tag < widthButtons.count else { return }
        onSelectWidth?(widthButtons[sender.tag].0)
    }
}

// MARK: - 6. Floating Bottom Quick-Tool Dock (Matches Android Screenshot)

final class FloatingBottomToolDock: NSView {
    var onSelectTool: ((DrawingTool, NSView) -> Void)?
    var onToggleRuler: (() -> Void)?
    var onShowAI: ((NSView) -> Void)?
    var onHideDock: (() -> Void)?

    private var dockButtons: [DrawingTool: NSButton] = [:]
    private var rulerBtn: NSButton!

    private let dockTools: [DrawingTool] = [
        .fountainPen, .highlighter, .studyTape, .eraser, .lasso, .textBox, .shape
    ]

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.backgroundColor = DarkCardTheme.pillBg.cgColor
        layer?.cornerRadius = 22
        layer?.borderWidth = 1.0
        layer?.borderColor = NSColor(white: 1.0, alpha: 0.14).cgColor

        let stack = NSStackView()
        stack.orientation = .horizontal
        stack.alignment = .centerY
        stack.spacing = 6
        stack.edgeInsets = NSEdgeInsets(top: 6, left: 10, bottom: 6, right: 10)
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)

        for tool in dockTools {
            let b = makeDockBtn(tool.icon, tip: "\(tool.title) (click again for settings)", action: #selector(toolTapped(_:)))
            b.tag = tool.rawValue
            dockButtons[tool] = b
            stack.addArrangedSubview(b)
        }

        rulerBtn = makeDockBtn("📏", tip: "Toggle Translucent Ruler", action: #selector(rulerTapped))
        stack.addArrangedSubview(rulerBtn)

        let aiBtn = makeDockBtn("🤖", tip: "AI Connector (ChatGPT / Claude / Siri)", action: #selector(aiTapped(_:)))
        stack.addArrangedSubview(aiBtn)

        let closeBtn = makeDockBtn("×", tip: "Hide Floating Dock", action: #selector(closeTapped))
        stack.addArrangedSubview(closeBtn)

        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: topAnchor),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor),
            stack.leadingAnchor.constraint(equalTo: leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError() }

    private func makeDockBtn(_ title: String, tip: String, action: Selector) -> NSButton {
        let b = NSButton(title: title, target: self, action: action)
        b.isBordered = false
        b.wantsLayer = true
        b.layer?.cornerRadius = 10
        b.layer?.backgroundColor = NSColor.clear.cgColor
        b.font = NSFont.systemFont(ofSize: 15, weight: .semibold)
        b.toolTip = tip
        b.widthAnchor.constraint(equalToConstant: 36).isActive = true
        b.heightAnchor.constraint(equalToConstant: 32).isActive = true
        return b
    }

    func syncState(activeTool: DrawingTool, rulerVisible: Bool) {
        let effectiveTool: DrawingTool = (activeTool == .ballpointPen) ? .fountainPen : activeTool
        for (tool, btn) in dockButtons {
            let active = (tool == effectiveTool)
            btn.layer?.backgroundColor = (active ? DarkCardTheme.tileSelectedBg : NSColor.clear).cgColor
            btn.layer?.borderWidth = active ? 1.5 : 0.0
            btn.layer?.borderColor = DarkCardTheme.cyanAccent.cgColor
        }
        rulerBtn.layer?.backgroundColor = (rulerVisible ? DarkCardTheme.tileSelectedBg : NSColor.clear).cgColor
        rulerBtn.layer?.borderWidth = rulerVisible ? 1.5 : 0.0
        rulerBtn.layer?.borderColor = DarkCardTheme.cyanAccent.cgColor
    }

    @objc private func toolTapped(_ sender: NSButton) {
        guard let tool = DrawingTool(rawValue: sender.tag) else { return }
        onSelectTool?(tool, sender)
    }

    @objc private func rulerTapped() { onToggleRuler?() }
    @objc private func aiTapped(_ sender: NSButton) { onShowAI?(sender) }
    @objc private func closeTapped() { onHideDock?() }
}
