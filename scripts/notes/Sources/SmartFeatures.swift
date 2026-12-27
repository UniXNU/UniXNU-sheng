// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 — Offline Smart Ink (Restyle / Straighten / Vision OCR),
// Context Search, Meeting Assistant (AVFoundation + Speech + Summary),
// EventKit Calendar Sync, and ChatGPT/Claude Markdown Connector.

import AppKit
import AVFoundation
import EventKit
import Foundation
import PDFKit
import Speech
import Vision

// MARK: - Smart Ink (Restyle, Straighten, Smooth & Offline Vision OCR)

enum SmartInkEngine {
    /// Smooths jittery strokes with Chaikin midpoint subdivision & gentle pressure smoothing.
    static func smoothStrokes(_ strokes: [InkStroke]) -> [InkStroke] {
        strokes.map { stroke in
            guard stroke.points.count >= 4 else { return stroke }
            var pts = stroke.points
            var out: [InkPoint] = [pts[0]]
            for i in 0..<(pts.count - 1) {
                let a = pts[i], b = pts[i + 1]
                let q = InkPoint(x: a.x * 0.75 + b.x * 0.25, y: a.y * 0.75 + b.y * 0.25, pressure: a.pressure * 0.75 + b.pressure * 0.25)
                let r = InkPoint(x: a.x * 0.25 + b.x * 0.75, y: a.y * 0.25 + b.y * 0.75, pressure: a.pressure * 0.25 + b.pressure * 0.75)
                out.append(q)
                out.append(r)
            }
            out.append(pts[pts.count - 1])
            // Decimate slightly so stroke point counts stay lean for 4x lighter performance
            if out.count > 120 {
                var thinned: [InkPoint] = [out[0]]
                for idx in stride(from: 2, to: out.count - 1, by: 2) {
                    thinned.append(out[idx])
                }
                thinned.append(out[out.count - 1])
                pts = thinned
            } else {
                pts = out
            }
            var copy = stroke
            copy.points = pts
            return copy
        }
    }

    /// Computes linear regression baseline tilt of selected handwriting strokes and straightens them horizontally.
    static func straightenStrokes(_ strokes: [InkStroke]) -> [InkStroke] {
        var allPts: [InkPoint] = []
        for s in strokes { allPts.append(contentsOf: s.points) }
        guard allPts.count >= 4 else { return strokes }

        let n = Double(allPts.count)
        let meanX = allPts.reduce(0.0) { $0 + $1.x } / n
        let meanY = allPts.reduce(0.0) { $0 + $1.y } / n
        var num = 0.0, den = 0.0
        for p in allPts {
            let dx = p.x - meanX
            let dy = p.y - meanY
            num += dx * dy
            den += dx * dx
        }
        guard den > 1e-3 else { return smoothStrokes(strokes) }
        var angle = atan2(num, den)
        // Clamp deskew to +/- 28 degrees so vertical diagrams don't flip sideways
        let maxAngle = 28.0 * .pi / 180.0
        angle = max(-maxAngle, min(maxAngle, angle))
        let cosA = cos(-angle)
        let sinA = sin(-angle)

        let rotated = strokes.map { stroke -> InkStroke in
            var copy = stroke
            copy.points = stroke.points.map { p in
                let dx = p.x - meanX
                let dy = p.y - meanY
                return InkPoint(
                    x: meanX + dx * cosA - dy * sinA,
                    y: meanY + dx * sinA + dy * cosA,
                    pressure: p.pressure
                )
            }
            return copy
        }
        return smoothStrokes(rotated)
    }

    /// Runs 100% offline Apple Vision OCR on a CGImage (selected strokes or full page).
    static func recognizeText(in cgImage: CGImage, completion: @escaping (String) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async {
            let req = VNRecognizeTextRequest { request, _ in
                let obs = (request.results as? [VNRecognizedTextObservation]) ?? []
                let lines = obs.compactMap { $0.topCandidates(1).first?.string }
                let joined = lines.joined(separator: "\n").trimmingCharacters(in: .whitespacesAndNewlines)
                DispatchQueue.main.async {
                    completion(joined)
                }
            }
            req.recognitionLevel = .accurate
            req.usesLanguageCorrection = true
            let handler = VNImageRequestHandler(cgImage: cgImage, options: [:])
            do {
                try handler.perform([req])
            } catch {
                DispatchQueue.main.async { completion("") }
            }
        }
    }

    /// Renders only the given strokes onto a white bitmap for high-accuracy Vision handwriting OCR (Restyle).
    static func renderStrokesForOCR(_ strokes: [InkStroke]) -> (image: CGImage, bounds: CGRect)? {
        guard !strokes.isEmpty else { return nil }
        var unionRect = CGRect.null
        for s in strokes { unionRect = unionRect.union(s.boundingBox()) }
        guard !unionRect.isNull, unionRect.width > 2, unionRect.height > 2 else { return nil }
        let padded = unionRect.insetBy(dx: -24, dy: -24)
        let scale: CGFloat = 2.0
        let w = max(64, min(2400, Int((padded.width * scale).rounded())))
        let h = max(64, min(2400, Int((padded.height * scale).rounded())))
        let space = CGColorSpaceCreateDeviceRGB()
        guard let ctx = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: 0, space: space, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else {
            return nil
        }
        ctx.setFillColor(NSColor.white.cgColor)
        ctx.fill(CGRect(x: 0, y: 0, width: w, height: h))
        ctx.translateBy(x: 0, y: CGFloat(h))
        ctx.scaleBy(x: scale, y: -scale)
        ctx.translateBy(x: -padded.minX, y: -padded.minY)
        for s in strokes {
            var dark = s
            dark.color = RGBA(r: 0.05, g: 0.05, b: 0.08, a: 1.0)
            PageRenderer.drawStroke(dark, in: ctx)
        }
        guard let img = ctx.makeImage() else { return nil }
        return (img, unionRect)
    }

    /// Context Search across all notebooks: titles, typed text boxes, sticky notes, tables, PDF text, audio transcripts, and cached OCR.
    static func searchNotebooks(_ query: String, in notebooks: [Notebook]) -> [(notebook: Notebook, pageIndex: Int, snippet: String)] {
        let q = query.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard !q.isEmpty else { return [] }
        var hits: [(Notebook, Int, String)] = []

        for nb in notebooks {
            if nb.title.lowercased().contains(q) {
                hits.append((nb, 0, "Title: \(nb.title)"))
            }
            for (idx, page) in nb.pages.enumerated() {
                var corpus: [String] = []
                for b in page.textBoxes { corpus.append(b.text) }
                for st in page.effectiveStickies { corpus.append(st.text) }
                for tbl in page.effectiveTables {
                    for row in tbl.cells { corpus.append(row.joined(separator: " ")) }
                }
                for clip in page.effectiveAudioClips {
                    if let t = clip.transcript { corpus.append(t) }
                    if let s = clip.summary { corpus.append(s) }
                }
                if let ocr = page.ocrIndexText { corpus.append(ocr) }
                if let pdfName = page.pdfFilename, let pIdx = page.pdfPageIndex,
                   let pdfText = NotesStore.shared.pdfDocument(named: pdfName)?.page(at: pIdx)?.string {
                    corpus.append(pdfText)
                }
                let joined = corpus.joined(separator: " ")
                if let range = joined.lowercased().range(of: q) {
                    let start = joined.index(range.lowerBound, offsetBy: -20, limitedBy: joined.startIndex) ?? joined.startIndex
                    let end = joined.index(range.upperBound, offsetBy: 40, limitedBy: joined.endIndex) ?? joined.endIndex
                    let snip = String(joined[start..<end]).replacingOccurrences(of: "\n", with: " ")
                    hits.append((nb, idx, "p.\(idx + 1): …\(snip)…"))
                    if hits.count >= 40 { return hits }
                }
            }
        }
        return hits
    }
}

// MARK: - Meeting Assistant (Audio Recording, Playback Stroke Replay & Offline Transcription/Summary)

final class MeetingAudioController: NSObject, AVAudioPlayerDelegate {
    private var recorder: AVAudioRecorder?
    private var player: AVAudioPlayer?
    private var currentRecordingFilename: String?
    private var recordingStartUptime: TimeInterval = 0
    private var playbackTimer: Timer?

    var isRecording: Bool { recorder?.isRecording ?? false }
    var isPlaying: Bool { player?.isPlaying ?? false }

    var currentRecordingOffsetSec: Double? {
        guard isRecording else { return nil }
        return max(0, ProcessInfo.processInfo.systemUptime - recordingStartUptime)
    }

    var onPlaybackTick: ((Double?) -> Void)?
    var onStatus: ((String) -> Void)?

    func startRecording() -> Bool {
        stopPlayback()
        let (filename, url) = NotesStore.shared.newAudioAssetURL()
        let settings: [String: Any] = [
            AVFormatIDKey: Int(kAudioFormatMPEG4AAC),
            AVSampleRateKey: 22050.0,
            AVNumberOfChannelsKey: 1,
            AVEncoderAudioQualityKey: AVAudioQuality.medium.rawValue,
        ]
        do {
            let rec = try AVAudioRecorder(url: url, settings: settings)
            rec.prepareToRecord()
            guard rec.record() else { return false }
            recorder = rec
            currentRecordingFilename = filename
            recordingStartUptime = ProcessInfo.processInfo.systemUptime
            onStatus?("🎙️ Recording audio — strokes are timestamped for replay")
            return true
        } catch {
            onStatus?("Microphone error: \(error.localizedDescription)")
            return false
        }
    }

    func stopRecording() -> AudioClip? {
        guard let rec = recorder, let filename = currentRecordingFilename else { return nil }
        let dur = max(0.5, ProcessInfo.processInfo.systemUptime - recordingStartUptime)
        rec.stop()
        recorder = nil
        currentRecordingFilename = nil
        return AudioClip(id: UUID(), filename: filename, createdAt: Date(), durationSec: dur, transcript: nil, summary: nil)
    }

    func play(clip: AudioClip) {
        stopPlayback()
        let url = NotesStore.shared.audioURL(named: clip.filename)
        do {
            let p = try AVAudioPlayer(contentsOf: url)
            p.delegate = self
            p.prepareToPlay()
            p.play()
            player = p
            onStatus?("▶️ Playing audio with synchronized stroke replay…")
            playbackTimer = Timer.scheduledTimer(withTimeInterval: 0.08, repeats: true) { [weak self] _ in
                guard let self = self, let pl = self.player, pl.isPlaying else { return }
                self.onPlaybackTick?(pl.currentTime)
            }
        } catch {
            onStatus?("Playback failed: \(error.localizedDescription)")
        }
    }

    func stopPlayback() {
        playbackTimer?.invalidate()
        playbackTimer = nil
        player?.stop()
        player = nil
        onPlaybackTick?(nil)
    }

    func audioPlayerDidFinishPlaying(_ player: AVAudioPlayer, successfully flag: Bool) {
        stopPlayback()
        onStatus?("Audio playback finished")
    }

    /// Offline-first transcription using Apple Speech framework + extractive Meeting Summary.
    func transcribeAndSummarize(clip: AudioClip, completion: @escaping (String, String) -> Void) {
        let url = NotesStore.shared.audioURL(named: clip.filename)
        SFSpeechRecognizer.requestAuthorization { status in
            guard status == .authorized else {
                DispatchQueue.main.async {
                    completion("", "Enable Speech Recognition in System Settings → Privacy & Security to transcribe audio offline.")
                }
                return
            }
            guard let recognizer = SFSpeechRecognizer(locale: Locale(identifier: "en-US")) ?? SFSpeechRecognizer(),
                  recognizer.isAvailable else {
                DispatchQueue.main.async {
                    completion("", "Speech recognizer unavailable on this system.")
                }
                return
            }
            let req = SFSpeechURLRecognitionRequest(url: url)
            if recognizer.supportsOnDeviceRecognition {
                req.requiresOnDeviceRecognition = true
            }
            recognizer.recognitionTask(with: req) { result, error in
                if let res = result, res.isFinal {
                    let text = res.bestTranscription.formattedString
                    let summary = Self.extractiveSummary(from: text)
                    DispatchQueue.main.async { completion(text, summary) }
                } else if let err = error {
                    DispatchQueue.main.async {
                        completion("", "Transcription note: \(err.localizedDescription)")
                    }
                }
            }
        }
    }

    /// 100% offline extractive Meeting Summary generator (Key Points + Action Items).
    static func extractiveSummary(from transcript: String) -> String {
        let cleaned = transcript.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !cleaned.isEmpty else { return "No speech detected in recording." }
        let sentences = cleaned
            .replacingOccurrences(of: "! ", with: "!\n")
            .replacingOccurrences(of: "? ", with: "?\n")
            .replacingOccurrences(of: ". ", with: ".\n")
            .components(separatedBy: .newlines)
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { $0.count >= 10 }

        let actionKeywords = ["need to", "will ", "should ", "action", "todo", "follow up", "deadline", "tomorrow", "send", "review", "fix", "prepare", "finish"]
        let actions = sentences.filter { s in
            let l = s.lowercased()
            return actionKeywords.contains(where: { l.contains($0) })
        }
        let keyPoints = Array(sentences.prefix(4))

        var out: [String] = ["MEETING SUMMARY"]
        if !keyPoints.isEmpty {
            out.append("Key Points:")
            for kp in keyPoints { out.append("• \(kp)") }
        }
        if !actions.isEmpty {
            out.append("Action Items:")
            for act in actions.prefix(4) { out.append("☐ \(act)") }
        }
        return out.joined(separator: "\n")
    }
}

// MARK: - EventKit Calendar Sync for Daily Planner

enum CalendarPlannerSync {
    static func fetchTodaySchedule(completion: @escaping ([String], String?) -> Void) {
        let store = EKEventStore()
        let finish: () -> Void = {
            let cal = Calendar.current
            let start = cal.startOfDay(for: Date())
            let end = cal.date(byAdding: .day, value: 1, to: start) ?? start.addingTimeInterval(86400)
            let pred = store.predicateForEvents(withStart: start, end: end, calendars: nil)
            let events = store.events(matching: pred).sorted { $0.startDate < $1.startDate }
            let fmt = DateFormatter()
            fmt.dateFormat = "HH:mm"
            let lines = events.map { ev -> String in
                let timeStr = ev.isAllDay ? "All Day" : fmt.string(from: ev.startDate)
                return "• \(timeStr) — \(ev.title ?? "Event")"
            }
            DispatchQueue.main.async {
                completion(lines, lines.isEmpty ? "No calendar events scheduled for today." : nil)
            }
        }
        store.requestAccess(to: .event) { granted, err in
            if granted {
                finish()
            } else {
                DispatchQueue.main.async {
                    completion([], err?.localizedDescription ?? "Calendar access not granted (enable in Privacy & Security → Calendars).")
                }
            }
        }
    }
}

// MARK: - AI / ChatGPT / Claude Markdown & Diagram Connector

enum AIConnector {
    /// Builds a clean Markdown prompt from the current page (text boxes, stickies, tables, OCR, transcripts) for ChatGPT / Claude / Siri.
    static func exportPageAsMarkdown(_ page: NotePage, title: String) -> String {
        var lines: [String] = ["# \(title)"]
        if let ocr = page.ocrIndexText, !ocr.isEmpty {
            lines.append("\n## Handwritten Notes (OCR)\n\(ocr)")
        }
        if !page.textBoxes.isEmpty {
            lines.append("\n## Text Notes")
            for b in page.textBoxes { lines.append(b.text) }
        }
        if !page.effectiveStickies.isEmpty {
            lines.append("\n## Sticky Notes")
            for st in page.effectiveStickies { lines.append("- \(st.text)") }
        }
        for tbl in page.effectiveTables {
            lines.append("\n## Table")
            for row in tbl.cells {
                lines.append("| " + row.joined(separator: " | ") + " |")
            }
        }
        for clip in page.effectiveAudioClips {
            if let sum = clip.summary, !sum.isEmpty {
                lines.append("\n## Audio Summary\n\(sum)")
            }
        }
        return lines.joined(separator: "\n")
    }

    /// Parses pasted ChatGPT/Claude Markdown (bullets, tables, or `A -> B -> C` diagram flows) directly onto a page!
    static func importMarkdown(_ raw: String, into page: inout NotePage, layerID: UUID?) -> String {
        let lines = raw.components(separatedBy: .newlines)
        var tableRows: [[String]] = []
        var diagramChain: [String] = []
        var textLines: [String] = []

        for line in lines {
            let trimmed = line.trimmingCharacters(in: .whitespaces)
            if trimmed.isEmpty { continue }
            if trimmed.hasPrefix("|") && trimmed.hasSuffix("|") {
                if trimmed.contains("---") { continue }
                let cols = trimmed.split(separator: "|").map { $0.trimmingCharacters(in: .whitespaces) }
                if !cols.isEmpty { tableRows.append(cols) }
            } else if trimmed.contains("->") && diagramChain.isEmpty {
                diagramChain = trimmed.components(separatedBy: "->").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
            } else {
                let clean = trimmed
                    .replacingOccurrences(of: "### ", with: "")
                    .replacingOccurrences(of: "## ", with: "")
                    .replacingOccurrences(of: "# ", with: "")
                    .replacingOccurrences(of: "- ", with: "• ")
                    .replacingOccurrences(of: "* ", with: "• ")
                textLines.append(clean)
            }
        }

        var cursorY: Double = 96
        if !textLines.isEmpty {
            let box = NoteTextBox(
                id: UUID(),
                layerID: layerID,
                text: textLines.joined(separator: "\n"),
                color: RGBA(r: 0.12, g: 0.14, b: 0.18, a: 1.0),
                fontSize: 15,
                x: 84,
                y: cursorY,
                width: min(620, page.width - 140),
                height: min(420, Double(textLines.count) * 24 + 32),
                rotationDeg: 0,
                locked: false,
                fontName: nil
            )
            page.textBoxes.append(box)
            cursorY += box.height + 24
        }

        if !tableRows.isEmpty {
            let maxCols = tableRows.map { $0.count }.max() ?? 2
            let norm = tableRows.map { r -> [String] in
                r.count < maxCols ? r + Array(repeating: "", count: maxCols - r.count) : r
            }
            var tables = page.effectiveTables
            tables.append(NoteTable(
                id: UUID(),
                layerID: layerID,
                rows: norm.count,
                cols: maxCols,
                cells: norm,
                x: 84,
                y: min(cursorY, page.height - 220),
                width: min(620, page.width - 140),
                height: Double(max(2, norm.count)) * 38.0,
                locked: false
            ))
            page.tables = tables
            cursorY += Double(norm.count) * 38.0 + 30
        }

        if diagramChain.count >= 2 {
            let nodeW = 136.0, nodeH = 54.0, gap = 42.0
            var x = 84.0
            let y = min(cursorY, page.height - 120)
            for (idx, label) in diagramChain.prefix(4).enumerated() {
                page.shapes.append(NoteShape(
                    id: UUID(),
                    layerID: layerID,
                    kind: .roundedCard,
                    color: RGBA(hex: "#2563EB"),
                    fillRGBA: RGBA(r: 0.145, g: 0.388, b: 0.922, a: 0.10),
                    width: 2.2,
                    x1: x, y1: y, x2: x + nodeW, y2: y + nodeH,
                    rotationDeg: 0,
                    locked: false,
                    label: label
                ))
                if idx + 1 < min(4, diagramChain.count) {
                    page.shapes.append(NoteShape(
                        id: UUID(),
                        layerID: layerID,
                        kind: .arrow,
                        color: RGBA(hex: "#2563EB"),
                        fillRGBA: nil,
                        width: 2.2,
                        x1: x + nodeW + 4, y1: y + nodeH * 0.5,
                        x2: x + nodeW + gap - 4, y2: y + nodeH * 0.5,
                        rotationDeg: 0,
                        locked: false,
                        label: nil
                    ))
                }
                x += nodeW + gap
            }
        }
        return "Imported AI content (\(textLines.count) lines, \(tableRows.count) table rows, \(diagramChain.count) diagram nodes)"
    }
}
