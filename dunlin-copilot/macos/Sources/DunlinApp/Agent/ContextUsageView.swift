import CDesktop
import SwiftUI

/* 上下文占用信息：窗口来自模型能力（contextBudget 覆盖 contextLimit），
 * 已用取服务商最近一次主回合请求统计的输入 token。外层只用 iPhone 风格单色电池
 * 图形表示剩余窗口比例，不显示数值也不按用量变色；精确数值留在点击后的信息窗。 */
struct ContextUsageCompaction: Decodable {
  let active: Bool
  let tokens: Int64?
  let sourceMessages: Int64?
  let beforeBytes: Int64?
  let afterBytes: Int64?
}

/* 面向普通用户的数量缩写：1.2k / 65.5k / 1.0M，不显示多余小数。 */
func contextTokenText(_ value: Int64) -> String {
  let magnitude = Double(value)
  if value >= 1_000_000 {
    let text = String(format: "%.1f", magnitude / 1_000_000)
    return (text.hasSuffix(".0") ? String(text.dropLast(2)) : text) + "M"
  }
  if value >= 1_000 {
    let text = String(format: "%.1f", magnitude / 1_000)
    return (text.hasSuffix(".0") ? String(text.dropLast(2)) : text) + "k"
  }
  return "\(value)"
}

struct ContextUsageInfo: Decodable {
  let available: Bool
  let chat: String?
  let model: String?
  let archived: Bool?
  let window: Int64?
  let maximum: Int64?
  let outputReserve: Int64?
  let overheadReserve: Int64?
  let inputBudget: Int64?
  let usedTokens: Int64?
  let outputTokens: Int64?
  let remainingTokens: Int64?
  let usedPercent: Int64?
  let fullTokens: Int64?
  let compaction: ContextUsageCompaction?
  let source: String?
  let reason: String?

  var percentText: String? {
    guard let usedPercent else { return nil }
    return String(format: "%.1f%%", Double(usedPercent) / 100.0)
  }

  /* 电池填充对应剩余上下文窗口；没有观测用量时保持空电量外形。 */
  var remainingFraction: Double {
    guard let usedPercent else { return 0 }
    let used = min(10000, max(0, usedPercent))
    return Double(10000 - used) / 10000.0
  }
}

/* iPhone 默认风格电池：单色圆角外框、右侧小触点与按剩余窗口比例填充的内部电量。
 * 不显示数值、不按用量区间变色；细节通过点击后的信息窗查看。 */
struct ContextBatteryIndicator: View {
  let fraction: Double
  let available: Bool
  var body: some View {
    let ink: Color = .primary.opacity(available ? 1 : 0.35)
    HStack(spacing: 1) {
      ZStack(alignment: .leading) {
        RoundedRectangle(cornerRadius: 3).stroke(ink, lineWidth: 1)
        RoundedRectangle(cornerRadius: 1.5).fill(ink)
          .frame(width: max(fraction > 0 ? 2 : 0, 18 * fraction), height: 8)
          .offset(x: 2)
      }.frame(width: 22, height: 12)
      RoundedRectangle(cornerRadius: 1).fill(ink).frame(width: 2, height: 5)
    }.accessibilityHidden(true)
  }
}

struct ContextUsagePanel: View {
  let info: ContextUsageInfo?
  let error: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      // 标识放在标题上。放在容器会覆盖每个数值的无障碍标识，无法单独定位历史压缩或完整会话。
      Text(appText("context_usage.context_occupied_ba08613d9")).font(.headline).accessibilityIdentifier("context.panel")
      if let info, info.available {
        Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 6) {
          row(appText("context_usage.occupation_recent_request_3a7ff7ac2"),
              info.usedTokens.map { "\(contextTokenText($0)) tokens" } ?? (info.reason ?? appText("context_usage.request_yet_c2e79e2f9")),
              id: "context.used")
          row(appText("context_usage.window_8dfcdd68d"), info.window.map { "\(contextTokenText($0)) tokens" } ?? appText("common.unknown"), id: "context.window")
          if let maximum = info.maximum, let window = info.window, maximum != window {
            row(appText("context_usage.maximum_window_model_6fe08db69"), "\(contextTokenText(maximum)) tokens", id: "context.maximum")
          }
          row(appText("context_usage.percentage_cc87b27b6"), info.percentText ?? "—", id: "context.percent")
          row(appText("context_usage.remaining_d6822b041"), info.remainingTokens.map { "\(contextTokenText($0)) tokens" } ?? "—", id: "context.remaining")
          let compacted = info.compaction?.active == true ? (info.compaction?.tokens ?? 0) : nil
          row(appText("context_usage.history_compression_ac26235a6"), compacted.map {
            "\(contextTokenText($0)) tokens" + ((info.compaction?.sourceMessages ?? 0) > 0 ? appText("context_usage.compressed_messages_22b456a5e", "\(info.compaction!.sourceMessages!)") : "")
          } ?? (info.compaction == nil ? "—" : appText("context_usage.text_484d55613")), id: "context.compaction")
          row(appText("context_usage.full_chat_d8dde7265"), info.fullTokens.map { "\(contextTokenText($0)) tokens" } ?? "—", id: "context.full")
          row(appText("context_usage.output_set_up_3a326d1bc"), info.outputReserve.map { "\(contextTokenText($0)) tokens" } ?? "—", id: "context.output")
          if let overhead = info.overheadReserve {
            row(appText("context_usage.protocol_set_up_4a1a019d4"), "\(contextTokenText(overhead)) tokens", id: "context.overhead")
          }
          if let budget = info.inputBudget {
            row(appText("context_usage.available_input_budget_b155ef2a6"), "\(contextTokenText(budget)) tokens", id: "context.inputBudget")
          }
        }
        Text(appText("context_usage.amount_use_19e5450d1"))
          .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      } else {
        Text(info?.reason.map(appLabel) ?? error ?? appText("context_usage.dialogue_98cc1d5c2"))
          .font(.callout).foregroundStyle(.secondary)
          .accessibilityIdentifier("context.reason")
      }
    }
    .padding(14)
    .frame(minWidth: 280, maxWidth: 360, alignment: .leading)
  }

  @ViewBuilder private func row(_ label: String, _ value: String, id: String) -> some View {
    GridRow {
      Text(label).font(.caption).foregroundStyle(.secondary)
      Text(value).font(.callout.monospacedDigit()).accessibilityIdentifier(id)
    }
  }
}

struct ContextUsageButton: View {
  private struct Query: Hashable {
    let epoch: Int64
    let chat: String?
    let messages: Int
    let busy: Bool
    let details: Bool
  }

  @EnvironmentObject var store: WorkspaceStore
  @State private var info: ContextUsageInfo?
  @State private var error: String?
  @State private var showing = false
  @State private var active: Query?
  @State private var loaded: Query?

  private var query: Query {
    Query(epoch: store.identityEpoch, chat: store.selected, messages: store.messages.count,
          busy: store.selectedChatBusy, details: showing)
  }

  var body: some View {
    let current = query
    // 新会话的读取在布局后才开始。即使旧请求还没完成，也不能短暂展示其他会话的用量。
    let sameChat = loaded?.epoch == current.epoch && loaded?.chat == current.chat
    let visibleInfo = sameChat ? info : nil
    Button {
      showing.toggle()
    } label: {
      ContextBatteryIndicator(fraction: visibleInfo?.available == true ? (visibleInfo?.remainingFraction ?? 0) : 0,
                              available: visibleInfo?.available == true)
        .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .accessibilityIdentifier("context.info")
    .accessibilityLabel(appText("context_usage.window_left_context_47d69c82e"))
    .help(appText("context_usage.click_see_exact_07d6e1852"))
    .workspacePopover(isPresented: $showing, arrowEdge: .top) {
      ContextUsagePanel(info: visibleInfo, error: sameChat ? error : nil)
    }
    .workspaceSnapshot(current) {
      guard current == query else { return }
      if !sameChat {
        loaded = nil
        info = nil
        error = nil
      }
      load()
    }
  }

  private func load() {
    guard !store.terminating else { return }
    let current = query
    guard let chat = current.chat, !chat.isEmpty else {
      info = nil
      error = nil
      return
    }
    // 同一身份只保留一次在途读取。切换身份后旧回调会被读视图丢弃，不能等待它。
    guard active?.epoch != current.epoch else { return }
    active = current
    store.readLocalView(["op": "context.usage", "chat": chat, "indicatorOnly": !current.details],
                        as: ContextUsageInfo.self) { reply in
      guard active == current else { return }
      active = nil
      // 读期间若会话、消息或面板状态变化，只补读最后一个状态。
      guard current == query else {
        load()
        return
      }
      loaded = current
      if reply.ok, let data = reply.data {
        info = data
        error = nil
      } else {
        info = nil
        error = reply.error
      }
    }
  }
}
