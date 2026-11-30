// SPDX-License-Identifier: GPL-2.0-only
import Foundation
#if canImport(ActivityKit)
import ActivityKit

@available(macOS 27.3, *)
private final class PenLiveActivityController: @unchecked Sendable {
    static let shared = PenLiveActivityController()
    private let lock = NSLock()
    private var currentActivity: Activity<PenDockAttributes>?
    private var dismissTask: Task<Void, Never>?
    private var dockedState = false

    func show(docked: Bool, battery: Int) -> Bool {
        guard ActivityAuthorizationInfo().areActivitiesEnabled else {
            return false
        }
        let state = PenDockAttributes.ContentState(docked: docked, battery: battery)
        let content = ActivityContent(state: state, staleDate: Date().addingTimeInterval(6))
        lock.lock()
        dismissTask?.cancel()
        dockedState = docked
        let existing = currentActivity
        lock.unlock()

        if let existing {
            Task {
                await existing.update(content)
            }
            scheduleDismiss(for: existing)
            return true
        }

        do {
            let activity = try Activity<PenDockAttributes>.request(
                attributes: PenDockAttributes(),
                content: content,
                pushType: nil
            )
            lock.lock()
            currentActivity = activity
            lock.unlock()
            scheduleDismiss(for: activity)
            return true
        } catch {
            return false
        }
    }

    func updateBattery(_ battery: Int) {
        guard battery >= 0 else { return }
        lock.lock()
        guard dockedState, let activity = currentActivity else {
            lock.unlock()
            return
        }
        lock.unlock()
        let content = ActivityContent(
            state: PenDockAttributes.ContentState(docked: true, battery: battery),
            staleDate: Date().addingTimeInterval(6)
        )
        Task {
            await activity.update(content)
        }
    }

    func dismiss() {
        lock.lock()
        dismissTask?.cancel()
        dismissTask = nil
        let activity = currentActivity
        currentActivity = nil
        lock.unlock()
        if let activity {
            Task {
                await activity.end(nil, dismissalPolicy: .immediate)
            }
        }
    }

    private func scheduleDismiss(for activity: Activity<PenDockAttributes>) {
        let task = Task { [weak self] in
            try? await Task.sleep(nanoseconds: 4_000_000_000)
            guard !Task.isCancelled else { return }
            await activity.end(nil, dismissalPolicy: .immediate)
            self?.clearIfCurrent(activity.id)
        }
        lock.lock()
        dismissTask = task
        lock.unlock()
    }

    private func clearIfCurrent(_ id: String) {
        lock.lock()
        if currentActivity?.id == id {
            currentActivity = nil
        }
        lock.unlock()
    }
}
#endif

@_cdecl("sheng_pen_live_activity_show")
public func sheng_pen_live_activity_show(_ docked: Bool, _ battery: Int32) -> Bool {
#if canImport(ActivityKit)
    if #available(macOS 27.3, *) {
        return PenLiveActivityController.shared.show(docked: docked, battery: Int(battery))
    }
#endif
    return false
}

@_cdecl("sheng_pen_live_activity_update_battery")
public func sheng_pen_live_activity_update_battery(_ battery: Int32) {
#if canImport(ActivityKit)
    if #available(macOS 27.3, *) {
        PenLiveActivityController.shared.updateBattery(Int(battery))
    }
#endif
}

@_cdecl("sheng_pen_live_activity_dismiss")
public func sheng_pen_live_activity_dismiss() {
#if canImport(ActivityKit)
    if #available(macOS 27.3, *) {
        PenLiveActivityController.shared.dismiss()
    }
#endif
}
