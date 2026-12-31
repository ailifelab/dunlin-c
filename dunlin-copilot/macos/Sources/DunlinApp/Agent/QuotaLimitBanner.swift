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
    guard let wait else { return appText("quota_limit_banner.progress_saved_89d0c19f6") }
    func time(_ date: Date) -> String {
      date.formatted(date: Calendar.current.isDate(date, inSameDayAs: now) ? .omitted : .abbreviated,
                     time: .standard)
    }
    let resets = (wait.resetDates ?? [:])
      .filter { wait.blocked.contains($0.key) && $0.value > now }
      .sorted { ($0.value, $0.key) < ($1.value, $1.key) }
    var lines = [String]()
    if !resets.isEmpty {
      lines.append(resets.map { appText("quota.reset_time", QuotaRecovery.label($0.key), time($0.value)) }
        .joined(separator: "   ·   "))
    }
    if let date = wait.retryAfter, date > now, date > (resets.last?.value ?? .distantPast) {
      lines.append(appText("quota.retry_time", time(date)))
    }
    if automatic {
      if wait.checkAt <= now {
        lines.append(appText("quota_limit_banner.amount_being_reviewed_21419f4b1"))
      } else if wait.lookupUnavailable || lines.isEmpty {
        let prefix = wait.lookupUnavailable ? appText("quota_limit_banner.rest_information_8f0b3e8bf") : ""
        lines.append(prefix + appText("quota.next_check", time(wait.checkAt)))
      } else {
        lines.append(appText("quota_limit_banner.amount_review_after_a0ea9f412"))
      }
    } else {
      lines.append(wait.pauseReceipt == nil ? appText("quota_limit_banner.progress_saved_b83728e35") : appText("quota_limit_banner.automatic_continuation_suspend_07c4d00bc"))
    }
    return lines.joined(separator: "\n")
  }

  var body: some View {
    let ticket = store.quotaWait(for: outcome)
    let wait = ticket ?? store.selectedQuotaLimit
    let automatic = ticket != nil && ticket?.automatic != false
    TimelineView(.periodic(from: .now, by: 1)) { tick in
      LimitBanner(title: wait?.limitTitle ?? appText("quota_limit_banner.services_restricted_tasks_susp_bebbc2a2c"),
                  detail: detail(wait, automatic: automatic, now: tick.date)) {
        VStack(alignment: .trailing, spacing: 7) {
          Button(appText("quota_limit_banner.retry_manually_2a00db095")) { store.retryTurn(outcome) }
            .buttonStyle(.bordered)
            .disabled(!store.canRetryTurn(outcome) || store.switchingModel)
            .help(appText("quota_limit_banner.retry_round_immediately_21058e8d8"))
            .accessibilityIdentifier("chat.outcome.retry")
          if automatic, let ticket {
            Button(appText("quota_limit_banner.suspend_automatic_continuation_da90f696c")) { store.pauseQuotaContinuation(outcome, expected: ticket) }
              .buttonStyle(.link)
              .help(appText("quota_limit_banner.stop_autorecovering_still_retr_c8f87d0bb"))
              .disabled(store.selectedChatBusy)
              .accessibilityIdentifier("chat.outcome.quota.pause")
          } else if let receipt = ticket?.pauseReceipt {
            Button(appText("quota_limit_banner.clear_pending_record_3be7c9789")) {
              guard store.quotaWait(for: outcome)?.pauseReceipt == receipt else { return }
              store.pauseQuotaWait(outcome)
            }
            .buttonStyle(.link)
            .help(appText("quota_limit_banner.only_removes_suspended_level_ee1f2f047"))
            .disabled(store.selectedChatBusy)
            .accessibilityIdentifier("chat.outcome.quota.clear")
          }
          if outcome.hasToolResults == true {
            Button(appText("agent_turn_outcome.view_records_f0d717054")) { showingRecord = true }
              .buttonStyle(.link)
              .workspacePopover(isPresented: $showingRecord) {
                ScrollView {
                  Text(verbatim: outcome.displayText).textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading).padding()
                }.frame(width: 360, height: 240)
              }
          }
        }.fixedSize()
      }
    }
  }
}
