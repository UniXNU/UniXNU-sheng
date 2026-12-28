// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native macOS 27 QuickType Prediction Engine (backed by NSSpellChecker + inline predictions)
// & Zero-Latency Synthesized iPadOS Key-Click Audio Feedback (AudioToolbox/AVAudioEngine).

import AppKit
import AVFoundation
import Foundation

// -----------------------------------------------------------------------------
// 1. Native macOS 27 QuickType Prediction & Autocorrect Engine
// -----------------------------------------------------------------------------
@MainActor
final class OPDQuickTypeEngine {
    private(set) var candidates: [String] = []
    private(set) var currentPartialWord: String = ""
    var onCandidatesUpdated: (([String]) -> Void)?

    private var spellDocTag: Int = 0
    private var requestSeq: Int = 0
    private var debounceWork: DispatchWorkItem?

    init() {
        spellDocTag = NSSpellChecker.uniqueSpellDocumentTag()
    }

    deinit {
        let tag = spellDocTag
        DispatchQueue.main.async {
            NSSpellChecker.shared.closeSpellDocument(withTag: tag)
        }
    }

    func clear() {
        debounceWork?.cancel()
        currentPartialWord = ""
        if !candidates.isEmpty {
            candidates = []
            onCandidatesUpdated?([])
        }
    }

    /// Update QuickType suggestions asynchronously from the text preceding the caret.
    /// Strictly disabled for passwords, Chinese IME (handled by OPDInputMethod candidate bar),
    /// terminal/code editors, and URL bars (per Apple HI spec).
    func updateContext(
        _ textBeforeCursor: String,
        isPassword: Bool = false,
        isChinese: Bool = false,
        isTerminal: Bool = false,
        isURL: Bool = false
    ) {
        debounceWork?.cancel()
        guard !isPassword, !isChinese, !isTerminal, !isURL else {
            clear()
            return
        }
        let trimmed = textBeforeCursor
        guard !trimmed.isEmpty else {
            clear()
            return
        }

        // Extract trailing partial word (ASCII letters / apostrophe)
        var wordStart = trimmed.endIndex
        while wordStart > trimmed.startIndex {
            let prev = trimmed.index(before: wordStart)
            let ch = trimmed[prev]
            if ch.isLetter || ch == "'" {
                wordStart = prev
            } else {
                break
            }
        }
        let partial = String(trimmed[wordStart..<trimmed.endIndex])
        currentPartialWord = partial

        // Debounce (75 ms) so rapid 25 ms 2-thumb rollover bursts coalesce without triggering
        // AppleSpell XPC mid-rollover (e.g. right after spacebar).
        let work = DispatchWorkItem { [weak self] in
            self?.queryNativeSpellChecker(fullText: trimmed, partial: partial)
        }
        debounceWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.075, execute: work)
    }

    private func queryNativeSpellChecker(fullText: String, partial: String) {
        requestSeq &+= 1
        let seq = requestSeq
        let nsStr = fullText as NSString
        let totalLen = nsStr.length
        guard totalLen > 0 else {
            applyCandidates([], seq: seq)
            return
        }

        let partialLen = (partial as NSString).length
        let wordRange = NSRange(location: max(0, totalLen - partialLen), length: partialLen)
        let tag = spellDocTag

        // Request Apple native on-device Transformer inline predictions + spelling corrections + completions
        var opts: [NSSpellChecker.OptionKey: Any] = [:]
        if #available(macOS 14.0, *) {
            opts[NSSpellChecker.OptionKey.generateInlinePredictionsKey] = true
        }
        let types: NSTextCheckingResult.CheckingType = [.spelling, .correction]
        let selectedRange = NSRange(location: totalLen, length: 0)

        NSSpellChecker.shared.requestCandidates(
            forSelectedRange: selectedRange,
            in: fullText,
            types: types.rawValue,
            options: opts,
            inSpellDocumentWithTag: tag
        ) { [weak self] _, results in
            var out: [String] = []
            var seen = Set<String>()

            func push(_ s: String) {
                let t = s.trimmingCharacters(in: .whitespacesAndNewlines)
                guard !t.isEmpty, t.count <= 24, seen.insert(t.lowercased()).inserted else { return }
                out.append(t)
            }

            // Slot 0: quoted literal if user is mid-word (exact iPadOS QuickType convention: `"probe" | probes | probed`)
            if !partial.isEmpty {
                push(partial)
            }
            for r in results {
                if let rep = r.replacementString {
                    push(rep)
                }
                if out.count >= 4 { break }
            }

            // Supplement with native NSSpellChecker completions & guesses when mid-word
            if !partial.isEmpty && out.count < 3 && wordRange.location + wordRange.length <= totalLen {
                if let corr = NSSpellChecker.shared.correction(forWordRange: wordRange, in: fullText, language: "en", inSpellDocumentWithTag: tag) {
                    push(corr)
                }
                if let comps = NSSpellChecker.shared.completions(forPartialWordRange: wordRange, in: fullText, language: "en", inSpellDocumentWithTag: tag) {
                    for c in comps.prefix(4) {
                        push(c)
                        if out.count >= 3 { break }
                    }
                }
                if out.count < 3, let guesses = NSSpellChecker.shared.guesses(forWordRange: wordRange, in: fullText, language: "en", inSpellDocumentWithTag: tag) {
                    for g in guesses.prefix(3) {
                        push(g)
                        if out.count >= 3 { break }
                    }
                }
            }

            let final3 = Array(out.prefix(3))
            Task { @MainActor [weak self] in
                self?.applyCandidates(final3, seq: seq)
            }
        }
    }

    private func applyCandidates(_ list: [String], seq: Int) {
        guard seq == requestSeq else { return }
        if candidates != list {
            candidates = list
            onCandidatesUpdated?(list)
        }
    }
}

// -----------------------------------------------------------------------------
// 2. Zero-Latency Pre-Synthesized iPadOS Key-Click Sound Engine
//    All AVAudioEngine creation, start(), buffer scheduling, and teardown run
//    strictly off @MainActor on a dedicated serial queue so show()/play() NEVER
//    block UI frames, while hide()/disable cleanly tears down the AudioUnit
//    (preserving NO_SPEAKER_ASSERTION at idle).
// -----------------------------------------------------------------------------
private final class WeakAudioCoreBox {
    weak var core: OPDKeySoundAudioCore?
    init(_ core: OPDKeySoundAudioCore) { self.core = core }
}

final class OPDKeySoundAudioCore: @unchecked Sendable {
    private static let registryLock = NSLock()
    private static var registry: [WeakAudioCoreBox] = []
    private static let queueTagKey = DispatchSpecificKey<UInt8>()

    private let queue = DispatchQueue(label: "org.unixnu.opdkbd.audio", qos: .userInitiated)
    private let stateLock = NSLock()
    private var desiredActive: Bool = false

    // Accessed strictly on `queue`
    private var engine: AVAudioEngine?
    private var player: AVAudioPlayerNode?
    private var bufLetter: AVAudioPCMBuffer?
    private var bufMod: AVAudioPCMBuffer?
    private var bufDelete: AVAudioPCMBuffer?
    private var bufSpace: AVAudioPCMBuffer?
    private var isStarted: Bool = false
    private var consecutiveFailures: Int = 0
    private var nextRetryMonotonic: CFAbsoluteTime = 0
    private var idleStop: DispatchWorkItem?
    /// A running engine keeps the system from sleeping, and the keyboard stays visible on the login and lock screens. So
    /// the engine stops when no key was pressed for this long; the next key starts it again.
    private static let idleStopDelay: TimeInterval = 15

    init() {
        queue.setSpecific(key: Self.queueTagKey, value: 1)
        Self.register(self)
    }

    deinit {
        Self.pruneRegistry()
    }

    private static func register(_ core: OPDKeySoundAudioCore) {
        registryLock.lock()
        registry.removeAll { $0.core == nil }
        registry.append(WeakAudioCoreBox(core))
        registryLock.unlock()
    }

    private static func pruneRegistry() {
        registryLock.lock()
        registry.removeAll { $0.core == nil }
        registryLock.unlock()
    }

    /// Synchronously tears down every live keyboard audio engine before invoking
    /// `SACSwitchToLoginWindow()` (UID 0 switch), preventing `UpdateAudioState`
    /// from firing mid-switch while `audioaccessoryd` exits (GitHub Issue #48).
    static func suspendAllSync(timeout: TimeInterval = 0.5) {
        registryLock.lock()
        registry.removeAll { $0.core == nil }
        let cores = registry.compactMap { $0.core }
        registryLock.unlock()
        for core in cores {
            core.suspendSync(timeout: timeout)
        }
    }

    func warmUpAsync() {
        queue.async { [self] in
            ensureBuffersPreparedOnQueue()
        }
    }

    func resumeAsync() {
        stateLock.lock()
        desiredActive = true
        stateLock.unlock()
        queue.async { [self] in
            // Fresh show() resets retry backoff so route recovery works immediately
            consecutiveFailures = 0
            nextRetryMonotonic = 0
            guard isDesiredActive() else { return }
            ensureStartedOnQueue()
            if isStarted { scheduleIdleStopOnQueue() }
        }
    }

    private func scheduleIdleStopOnQueue() {
        idleStop?.cancel()
        let item = DispatchWorkItem { [weak self] in self?.teardownOnQueue() }
        idleStop = item
        queue.asyncAfter(deadline: .now() + Self.idleStopDelay, execute: item)
    }

    func suspendAsync() {
        stateLock.lock()
        desiredActive = false
        stateLock.unlock()
        queue.async { [self] in
            teardownOnQueue()
        }
    }

    /// Marks the engine inactive and synchronously drains `org.unixnu.opdkbd.audio`
    /// (bounded by `timeout`) so `AVAudioEngine` teardown finishes before the console
    /// switches to `loginwindow` (UID 0).
    func suspendSync(timeout: TimeInterval = 0.5) {
        stateLock.lock()
        desiredActive = false
        stateLock.unlock()
        if DispatchQueue.getSpecific(key: Self.queueTagKey) != nil {
            teardownOnQueue()
            return
        }
        let sema = DispatchSemaphore(value: 0)
        queue.async { [self] in
            teardownOnQueue()
            sema.signal()
        }
        let clamped = max(0.05, timeout)
        _ = sema.wait(timeout: .now() + clamped)
    }

    func playAsync(_ style: OPDKeySoundEngine.ClickStyle) {
        stateLock.lock()
        let active = desiredActive
        stateLock.unlock()
        guard active else { return }
        queue.async { [self] in
            guard isDesiredActive() else { return }
            if !isStarted {
                let now = CFAbsoluteTimeGetCurrent()
                if now < nextRetryMonotonic { return }
                ensureStartedOnQueue()
            }
            guard isStarted, isDesiredActive(), let player else { return }
            scheduleIdleStopOnQueue()
            let buf: AVAudioPCMBuffer?
            switch style {
            case .letter:   buf = bufLetter
            case .modifier: buf = bufMod
            case .delete:   buf = bufDelete
            case .space:    buf = bufSpace
            }
            guard let buf else { return }
            player.scheduleBuffer(buf, at: nil, options: .interrupts, completionHandler: nil)
            if !player.isPlaying {
                player.play()
            }
        }
    }

    private func isDesiredActive() -> Bool {
        stateLock.lock()
        let v = desiredActive
        stateLock.unlock()
        return v
    }

    private func ensureBuffersPreparedOnQueue() {
        guard bufLetter == nil else { return }
        let fmt = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 1)!
        // Crisp 7-9 ms damped resonant impulse modeled after iPadOS Tock.caf (zero asset files needed!)
        bufLetter = synthClick(format: fmt, freqHz: 1520.0, durMs: 7.0, gain: 0.42)
        bufMod    = synthClick(format: fmt, freqHz: 1080.0, durMs: 8.5, gain: 0.48)
        bufDelete = synthClick(format: fmt, freqHz: 860.0,  durMs: 9.0, gain: 0.50)
        bufSpace  = synthClick(format: fmt, freqHz: 1240.0, durMs: 8.0, gain: 0.45)
    }

    private func ensureStartedOnQueue() {
        guard !isStarted, isDesiredActive() else { return }
        let now = CFAbsoluteTimeGetCurrent()
        if now < nextRetryMonotonic { return }
        ensureBuffersPreparedOnQueue()
        let eng = AVAudioEngine()
        let node = AVAudioPlayerNode()
        eng.attach(node)
        let fmt = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 1)!
        eng.connect(node, to: eng.mainMixerNode, format: fmt)
        eng.mainMixerNode.outputVolume = 0.28

        do {
            try eng.start()
            // If keyboard hid while eng.start() was blocking on coreaudiod, immediately tear down
            // so zero Speaker PreventUserIdleSystemSleep assertions leak!
            guard isDesiredActive() else {
                node.stop()
                eng.stop()
                eng.reset()
                return
            }
            node.play()
            engine = eng
            player = node
            isStarted = true
            consecutiveFailures = 0
            nextRetryMonotonic = 0
        } catch {
            node.stop()
            eng.stop()
            eng.reset()
            engine = nil
            player = nil
            isStarted = false
            consecutiveFailures = min(consecutiveFailures + 1, 5)
            // Exponential backoff (1s, 2s, 4s, 8s, 16s) avoids tight retry loops if coreaudiod is unavailable
            let delay = min(16.0, pow(2.0, Double(consecutiveFailures - 1)))
            nextRetryMonotonic = CFAbsoluteTimeGetCurrent() + delay
        }
    }

    private func teardownOnQueue() {
        idleStop?.cancel()
        idleStop = nil
        guard isStarted || engine != nil else { return }
        player?.stop()
        engine?.stop()
        engine?.reset()
        player = nil
        engine = nil
        isStarted = false
    }

    private func synthClick(format: AVAudioFormat, freqHz: Double, durMs: Double, gain: Float) -> AVAudioPCMBuffer? {
        let frames = AVAudioFrameCount(format.sampleRate * durMs / 1000.0)
        guard let buf = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: frames) else { return nil }
        buf.frameLength = frames
        guard let ch = buf.floatChannelData?[0] else { return nil }
        let sr = format.sampleRate
        for i in 0..<Int(frames) {
            let t = Double(i) / sr
            let env = Float(exp(-t * 620.0))
            let attack = min(1.0, Float(i) / 14.0)
            let tone = sin(2.0 * Double.pi * freqHz * t) * 0.65 + sin(2.0 * Double.pi * freqHz * 2.18 * t) * 0.35
            ch[i] = Float(tone) * env * attack * gain
        }
        return buf
    }
}

@MainActor
final class OPDKeySoundEngine {
    enum ClickStyle: Sendable {
        case letter
        case modifier
        case delete
        case space
    }

    var enabled: Bool = true {
        didSet {
            if !enabled {
                core.suspendAsync()
            } else if isVisibleRequested {
                core.resumeAsync()
            }
        }
    }

    private let core = OPDKeySoundAudioCore()
    private var isVisibleRequested: Bool = false

    /// Pre-synthesize click PCM buffers asynchronously WITHOUT starting AVAudioEngine while
    /// keyboard is hidden (avoids permanent coreaudiod Speaker PreventUserIdleSystemSleep).
    func warmUp() {
        core.warmUpAsync()
    }

    /// Asynchronously start AVAudioEngine off @MainActor when keyboard becomes visible
    /// (zero blocking on show() / orderFrontRegardless()).
    func resume() {
        isVisibleRequested = true
        guard enabled else { return }
        core.resumeAsync()
    }

    /// Tear down AVAudioEngine asynchronously when keyboard hides or key clicks are disabled
    /// so coreaudiod releases the Speaker AudioUnit / PreventUserIdleSystemSleep lock.
    func suspend() {
        isVisibleRequested = false
        core.suspendAsync()
    }

    /// Synchronously tear down AVAudioEngine (bounded by `timeout`) before switching console
    /// to UID 0 lockscreen so `audiomxd` does not observe mid-switch `UpdateAudioState` churn.
    func suspendSync(timeout: TimeInterval = 0.5) {
        isVisibleRequested = false
        core.suspendSync(timeout: timeout)
    }

    func play(_ style: ClickStyle) {
        guard enabled else { return }
        core.playAsync(style)
    }
}
