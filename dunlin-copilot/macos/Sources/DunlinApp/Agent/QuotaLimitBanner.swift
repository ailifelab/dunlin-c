import SwiftUI

struct LimitBanner<Actions: View>: View {
  @EnvironmentObject private var store: WorkspaceStore
  let title: String
  let detail: String
  @ViewBuilder let actions: () -> Actions

  var body: some View {
    HStack(alignment: .center, spacing: 12) {
      Image(systemName: "clock")
        .font(.title3).foregroundStyle(.secondary)
        .accessibilityHidden(true)
      VStack(alignment: .leading, spacing: 4) {
        Text(title).font(.headline).monospacedDigit()
        Text(detail).font(.callout).foregroundStyle(.secondary)
          .monospacedDigit().lineSpacing(2)
      }
      .lineLimit(nil).fixedSize(horizontal: false, vertical: true)
      .frame(maxWidth: .infinity, alignment: .leading)
      actions()
    }
    .fixedSize(horizontal: false, vertical: true)
    .padding(.horizontal, 16).padding(.vertical, 12)
    .background {
      RoundedRectangle(cornerRadius: 14, style: .continuous)
        .fill(store.themeSurface)
        .shadow(color: .black.opacity(0.09), radius: 8, y: 2)
    }
    .overlay {
      RoundedRectangle(cornerRadius: 14, style: .continuous)
        .strokeBorder(Color.primary.opacity(0.10)).allowsHitTesting(false)
    }
    .accessibilityElement(children: .contain)
    .accessibilityIdentifier("chat.rateLimit")
  }
}

struct QuotaLimitBanner: View {
  @ObservedObject var store: WorkspaceStore
  let outcome: AgentTurnOutcome
  @State private var showingRecord = false

  private func detail(_ wait: QuotaRecovery?, automatic: Bool, now: Date) -> String {
    guard let wait else { return "进度已保存，可手动重试。" }
    func time(_ date: Date) -> String {
      date.formatted(date: Calendar.current.isDate(date, inSameDayAs: now) ? .omitted : .abbreviated,
                     time: .standard)
    }
    let resets = (wait.resetDates ?? [:])
      .filter { wait.blocked.contains($0.key) && $0.value > now }
      .sorted { ($0.value, $0.key) < ($1.value, $1.key) }
    var lines = [String]()
    if !resets.isEmpty {
      lines.append(resets.map { QuotaRecovery.label($0.key) + "额度重置时间 " + time($0.value) }
        .joined(separator: "   ·   "))
    }
    if let date = wait.retryAfter, date > now, date > (resets.last?.value ?? .distantPast) {
      lines.append("服务商建议重试时间  " + time(date))
    }
    if automatic {
      if wait.checkAt <= now {
        lines.append("正在复查额度，恢复后自动继续。")
      } else if wait.lookupUnavailable || lines.isEmpty {
        let prefix = wait.lookupUnavailable ? "余量信息不完整，" : ""
        lines.append(prefix + time(wait.checkAt) + " 复查，恢复后自动继续。")
      } else {
        lines.append("重置后复查额度，恢复后自动继续。")
      }
    } else {
      lines.append("进度已保存，额度恢复后请手动重试。")
    }
    return lines.joined(separator: "\n")
  }

  var body: some View {
    let ticket = store.quotaWait(for: outcome)
    let wait = ticket ?? store.selectedQuotaLimit
    let automatic = ticket != nil && ticket?.automatic != false
    TimelineView(.periodic(from: .now, by: 1)) { tick in
      LimitBanner(title: wait?.limitTitle ?? "服务商限流，任务已暂停",
                  detail: detail(wait, automatic: automatic, now: tick.date)) {
        VStack(alignment: .trailing, spacing: 7) {
          Button("手动重试") { store.retryTurn(outcome) }
            .buttonStyle(.bordered)
            .disabled(!store.canRetryTurn(outcome) || store.switchingModel)
            .help("立即重试本轮，结束后重新查询额度。")
            .accessibilityIdentifier("chat.outcome.retry")
          if automatic {
            Button("暂停自动继续") { store.pauseQuotaWait(outcome) }
              .buttonStyle(.link)
              .help("停止自动恢复，仍可手动重试")
              .disabled(store.selectedChatBusy)
              .accessibilityIdentifier("chat.outcome.quota.pause")
          }
          if outcome.hasToolResults == true {
            Button("查看本轮记录") { showingRecord = true }
              .buttonStyle(.link)
              .popover(isPresented: $showingRecord) {
                ScrollView {
                  Text(verbatim: outcome.text).textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading).padding()
                }.frame(width: 360, height: 240)
              }
          }
        }.fixedSize()
      }
    }
  }
}
