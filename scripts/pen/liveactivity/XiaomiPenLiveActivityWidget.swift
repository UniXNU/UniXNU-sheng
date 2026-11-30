// SPDX-License-Identifier: GPL-2.0-only
import SwiftUI
import WidgetKit
#if canImport(ActivityKit)
import ActivityKit

@available(macOS 27.3, *)
private struct PenDockLiveActivityWidget: Widget {
    var body: some WidgetConfiguration {
        ActivityConfiguration(for: PenDockAttributes.self) { context in
            HStack(spacing: 12) {
                Image(systemName: context.state.docked ? "pencil.tip.crop.circle.badge.plus" : "pencil.tip")
                    .font(.system(size: 24, weight: .semibold))
                    .foregroundStyle(.primary)
                VStack(alignment: .leading, spacing: 2) {
                    Text(context.state.docked ? "触控笔已吸附" : "触控笔已取出")
                        .font(.headline)
                    Text(detailText(for: context.state))
                        .font(.subheadline)
                        .foregroundStyle(.secondary)
                }
                Spacer()
                if context.state.docked && context.state.battery >= 0 {
                    Text("\(context.state.battery)%")
                        .font(.title3.weight(.semibold))
                        .monospacedDigit()
                }
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 12)
        } dynamicIsland: { context in
            DynamicIsland {
                DynamicIslandExpandedRegion(.leading) {
                    Image(systemName: context.state.docked ? "pencil.tip.crop.circle.badge.plus" : "pencil.tip")
                        .font(.system(size: 22, weight: .semibold))
                }
                DynamicIslandExpandedRegion(.trailing) {
                    if context.state.docked && context.state.battery >= 0 {
                        Text("\(context.state.battery)%")
                            .font(.headline.monospacedDigit())
                    }
                }
                DynamicIslandExpandedRegion(.bottom) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(context.state.docked ? "触控笔已吸附" : "触控笔已取出")
                            .font(.headline)
                        Text(detailText(for: context.state))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
            } compactLeading: {
                Image(systemName: context.state.docked ? "pencil.tip.crop.circle.badge.plus" : "pencil.tip")
            } compactTrailing: {
                if context.state.docked && context.state.battery >= 0 {
                    Text("\(context.state.battery)%")
                        .monospacedDigit()
                } else {
                    Text(context.state.docked ? "已吸附" : "已取出")
                }
            } minimal: {
                Image(systemName: "pencil.tip")
            }
        }
    }

    private func detailText(for state: PenDockAttributes.ContentState) -> String {
        if !state.docked {
            return "已离开磁吸位置"
        }
        return state.battery >= 0 ? "电量 \(state.battery)%" : "正在读取电量…"
    }
}

@available(macOS 27.3, *)
@main
struct XiaomiPenLiveActivityBundle: WidgetBundle {
    var body: some Widget {
        PenDockLiveActivityWidget()
    }
}
#endif
