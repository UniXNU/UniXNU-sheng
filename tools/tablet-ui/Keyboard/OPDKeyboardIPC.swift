// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ultra-low-latency (< 0.05 ms) local UNIX-domain datagram IPC shared between:
//   - OPDInputMethod.app (InputMethodKit + librime host)
//   - OPDTouchControl.app (iPadOS virtual keyboard + docked candidate bar)
//
// Zero launchd Mach bootstrap dependencies, auto-recovers across restarts,
// strictly user-private (0600 permissions under /tmp/opd2515-ime-<uid>-*.sock).

import Darwin
import Foundation

public struct OPDCandidateSnapshot: Codable, Equatable, Sendable {
    public let isComposing: Bool
    public let isAsciiMode: Bool
    public let preedit: String
    public let caretIndex: Int
    public let candidates: [String]
    public let highlightedIndex: Int
    public let page: Int
    public let isLastPage: Bool
    public let generation: UInt64

    public init(
        isComposing: Bool = false,
        isAsciiMode: Bool = false,
        preedit: String = "",
        caretIndex: Int = 0,
        candidates: [String] = [],
        highlightedIndex: Int = 0,
        page: Int = 0,
        isLastPage: Bool = true,
        generation: UInt64 = 0
    ) {
        self.isComposing = isComposing
        self.isAsciiMode = isAsciiMode
        self.preedit = preedit
        self.caretIndex = caretIndex
        self.candidates = candidates
        self.highlightedIndex = highlightedIndex
        self.page = page
        self.isLastPage = isLastPage
        self.generation = generation
    }

    public static let empty = OPDCandidateSnapshot()
}

public enum OPDIMEMessage: Codable, Equatable, Sendable {
    // OPDInputMethod -> OPDTouchControl
    case candidateUpdate(OPDCandidateSnapshot)
    case imePong
    case toggleVirtualKeyboard

    // OPDTouchControl -> OPDInputMethod
    case keyboardState(visible: Bool, isDocked: Bool)
    case externalKeyboardState(connected: Bool)
    case selectCandidate(index: Int, generation: UInt64)
    case pageChange(delta: Int)
    case commitRaw
    case clearComposition
    case toggleAsciiMode
    case imePing
}

public enum OPDKeyboardIPCPaths {
    public static func keyboardSocketPath(uid: uid_t = getuid()) -> String {
        "/tmp/opd2515-ime-\(uid)-kbd.sock"
    }
    public static func inputMethodSocketPath(uid: uid_t = getuid()) -> String {
        "/tmp/opd2515-ime-\(uid)-im.sock"
    }
}

/// Non-blocking UNIX-domain SOCK_DGRAM endpoint with DispatchSource receive handler.
public final class OPDDatagramEndpoint: @unchecked Sendable {
    private let localPath: String
    private let peerPath: String
    private var fd: Int32 = -1
    private var boundInode: ino_t = 0
    private var readSource: DispatchSourceRead?
    private let ioQueue: DispatchQueue
    private let encoder = JSONEncoder()
    private let decoder = JSONDecoder()

    public var onMessage: ((OPDIMEMessage) -> Void)?

    public init(localPath: String, peerPath: String, queueLabel: String) {
        self.localPath = localPath
        self.peerPath = peerPath
        self.ioQueue = DispatchQueue(label: queueLabel, qos: .userInteractive)
    }

    deinit {
        stop()
    }

    @discardableResult
    public func start() -> Bool {
        stop()
        let s = socket(AF_UNIX, SOCK_DGRAM, 0)
        guard s >= 0 else { return false }

        // Increase datagram buffer for large candidate pages (up to 64 KiB)
        var bufSize: Int32 = 65536
        _ = setsockopt(s, SOL_SOCKET, SO_RCVBUF, &bufSize, socklen_t(MemoryLayout<Int32>.size))
        _ = setsockopt(s, SOL_SOCKET, SO_SNDBUF, &bufSize, socklen_t(MemoryLayout<Int32>.size))
        var noSigPipe: Int32 = 1
        _ = setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.size))
        _ = fcntl(s, F_SETFL, O_NONBLOCK)

        unlink(localPath)
        guard var addr = makeSockAddr(path: localPath) else {
            close(s)
            return false
        }
        let bindRC = withUnsafePointer(to: &addr) { ptr in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                bind(s, sa, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard bindRC == 0 else {
            close(s)
            return false
        }
        chmod(localPath, 0o600)
        var st = stat()
        if stat(localPath, &st) == 0 {
            boundInode = st.st_ino
        } else {
            boundInode = 0
        }
        fd = s

        let src = DispatchSource.makeReadSource(fileDescriptor: s, queue: ioQueue)
        src.setEventHandler { [weak self] in
            self?.drainIncoming()
        }
        src.setCancelHandler {
            close(s)
        }
        readSource = src
        src.resume()
        return true
    }

    public func stop() {
        let hadSocket = (readSource != nil || fd >= 0)
        if let src = readSource {
            src.cancel()
            readSource = nil
            fd = -1
        } else if fd >= 0 {
            close(fd)
            fd = -1
        }
        if hadSocket && boundInode != 0 {
            // Only unlink if localPath still points to our own bound socket inode
            // (prevents a dying old process from unlinking a newly spawned instance's socket).
            var st = stat()
            if stat(localPath, &st) == 0 && st.st_ino == boundInode {
                unlink(localPath)
            }
        }
        boundInode = 0
    }

    public func send(_ message: OPDIMEMessage) {
        guard let data = try? encoder.encode(message) else { return }
        ioQueue.async { [weak self] in
            guard let self, self.fd >= 0 else { return }
            guard var dst = self.makeSockAddr(path: self.peerPath) else { return }
            data.withUnsafeBytes { raw in
                guard let base = raw.baseAddress else { return }
                _ = withUnsafePointer(to: &dst) { ptr in
                    ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                        sendto(self.fd, base, raw.count, 0, sa, socklen_t(MemoryLayout<sockaddr_un>.size))
                    }
                }
            }
        }
    }

    private func drainIncoming() {
        var buf = [UInt8](repeating: 0, count: 65536)
        while fd >= 0 {
            let n = recv(fd, &buf, buf.count, 0)
            if n <= 0 { break }
            let data = Data(bytes: buf, count: n)
            if let msg = try? decoder.decode(OPDIMEMessage.self, from: data) {
                onMessage?(msg)
            }
        }
    }

    private func makeSockAddr(path: String) -> sockaddr_un? {
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let bytes = Array(path.utf8)
        let maxLen = MemoryLayout.size(ofValue: addr.sun_path)
        guard bytes.count < maxLen else { return nil }
        withUnsafeMutableBytes(of: &addr.sun_path) { raw in
            raw.initializeMemory(as: UInt8.self, repeating: 0)
            for i in 0..<bytes.count {
                raw[i] = bytes[i]
            }
        }
        return addr
    }
}
