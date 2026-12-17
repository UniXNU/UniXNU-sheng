// SPDX-License-Identifier: GPL-2.0-only
import Foundation
#if canImport(ActivityKit)
import ActivityKit

@available(macOS 27.3, *)
public struct PenDockAttributes: ActivityAttributes {
    public struct ContentState: Codable, Hashable {
        public var docked: Bool
        public var battery: Int // -1 = unknown, 0..100 = percentage

        public init(docked: Bool, battery: Int) {
            self.docked = docked
            self.battery = battery
        }
    }

    public var title: String

    public init(title: String = "Xiaomi Pen") {
        self.title = title
    }
}
#endif
