import SwiftUI

extension WorkspaceStore {
  func loadTurnOutcomes(chat: String, through: Int? = nil) {
    let request = UUID()
    turnOutcomesRequest = request
    let stamp = chatStreamRunID
    var query: [String: Any] = ["op": "chat.outcomes", "chat": chat]
    if let through { query["through"] = through }
    readLocalView(query, as: [AgentTurnOutcome].self) { reply in
      guard self.selected == chat, self.turnOutcomesRequest == request,
        self.chatStreamRunID == stamp else { return }
      self.turnOutcomes = reply.ok ? (reply.data ?? []) : []
      self.turnOutcomesError = reply.ok ? nil : "本轮结果记录暂不可读，原始聊天仍保留。"
    }
  }

  func prepareOutcomeContinuation(_ outcome: AgentTurnOutcome, draftText: String? = nil) {
    guard !busy, !messagesLoading, !attachmentInteraction, outcome.canContinue,
      turnOutcomes.contains(outcome), draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    else { return }
    if let draftText {
      draft = draftText
    } else if outcome.isOutputLimit && outcome.hasToolResults != true {
      draft = "请继续回答上一条请求。先给出最重要的结论，剩余内容分成简短的几部分，每次只回答一部分。"
    } else {
      draft = "请依据前面已经实际完成的工具结果，继续尚未完成的部分。不要重做已经完成的操作。如果当前工具缺少必要的宿主授权能力，请明确说明阻碍和可行下一步，不要绕过限制或声称已经完成。"
      if outcome.isOutputLimit { draft += "请把剩余内容分段，每次只完成一小部分。" }
    }
  }
}

struct AgentTurnOutcomeView: View {
  @ObservedObject var store: WorkspaceStore
  let outcome: AgentTurnOutcome
  let openRecovery: () -> Void
  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      Label(outcome.requiresRecovery == true ? "工具结果尚未确认" :
              outcome.needsReceiptCheck ? (outcome.isOutputLimit ? "输出续跑待核对" : "工具纠错续跑待核对") :
              outcome.isOutputLimit ? "回复达到输出上限，已截断" :
              outcome.isFileConflict ? "文件版本冲突" :
              outcome.interruptionKind == "tool_batch" ? "工具批次中断" :
              outcome.resumeRun != nil ? "模型请求中断" :
              outcome.retryRun != nil ? "本轮请求未完成" : "本轮结果 · 系统记录",
            systemImage: outcome.retryRun != nil || outcome.resumeRun != nil ||
              outcome.requiresRecovery == true || outcome.needsReceiptCheck
              ? "exclamationmark.circle" : "info.circle")
        .font(.caption).foregroundStyle(.secondary)
      Text(verbatim: outcome.text).textSelection(.enabled)
        .frame(maxWidth: .infinity, alignment: .leading)
      if outcome.isOutputLimit && outcome.retryRun != nil
          && outcome.requiresRecovery != true && !outcome.needsReceiptCheck {
        Text("点击“继续本轮”会重新请求模型，未保存的截断文本不会带入；已保存的聊天和工具结果保留。")
          .font(.callout).foregroundStyle(.secondary)
      }
      if outcome.commandIssue == "permission" && outcome.requiresRecovery != true {
        Text("可核对原命令及已有结果，调整目标位置后再继续。")
          .font(.callout).foregroundStyle(.secondary)
        HStack {
          if !outcome.needsReceiptCheck {
            Button("查看工具记录", action: store.openToolRecords)
              .disabled(store.selectedChatBusy)
              .accessibilityIdentifier("chat.outcome.command-records")
          }
          if outcome.canSkipBlockedCommand == true {
            Group {
              Button("我已处理…") {
                store.prepareOutcomeContinuation(outcome, draftText:
                  "我已处理刚才因系统权限受阻的步骤。请先核对当前状态，依据已保存的工具结果继续剩余事项。不要重跑刚才的命令或重复已完成的操作。")
              }.accessibilityIdentifier("chat.outcome.command-handled")
              Button("跳过受阻步骤…") {
                store.prepareOutcomeContinuation(outcome, draftText:
                  "请跳过刚才因系统权限受阻的命令，依据已保存的工具结果继续其他未完成事项。先核对这条命令是否已产生部分效果，不要重跑它或重复已完成的操作。")
              }.accessibilityIdentifier("chat.outcome.skip-command")
            }.disabled(store.busy || store.messagesLoading || store.attachmentInteraction
              || !store.draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
          }
        }
      }
      if let detail = outcome.detail, !detail.isEmpty {
        if outcome.status == 4 { // AH_BUDGET from the shared C outcome projection.
          ScrollView { Text(verbatim: detail).font(.callout).textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading) }.frame(maxHeight: 160)
            .accessibilityIdentifier("chat.outcome.budget-detail")
        } else {
          DisclosureGroup("技术详情") {
            ScrollView { Text(verbatim: detail).font(.caption.monospaced()).textSelection(.enabled)
              .frame(maxWidth: .infinity, alignment: .leading) }.frame(maxHeight: 160)
          }
        }
      }
      if outcome.requiresRecovery == true {
        Button("核对未决结果", action: openRecovery)
          .disabled(store.selectedChatBusy || store.selectedChat?.active != true)
          .accessibilityIdentifier("chat.outcome.recovery")
      } else if outcome.needsReceiptCheck {
        Button("查看工具记录", action: store.openToolRecords)
          .disabled(store.selectedChatBusy)
          .accessibilityIdentifier("chat.outcome.receipt-check")
      } else if outcome.resumeRun != nil {
        Button("继续本轮") { store.resumeInterruptedTurn(outcome) }
          .disabled(!store.canResumeInterruptedTurn(outcome))
          .accessibilityIdentifier("chat.outcome.resume")
      } else if outcome.retryRun != nil {
        Button(outcome.expandContext == true ? "使用模型上限继续本轮" :
                outcome.isOutputLimit || outcome.isFileConflict ? "继续本轮" : "重试") { store.retryTurn(outcome) }
          .disabled(!store.canRetryTurn(outcome))
          .accessibilityIdentifier("chat.outcome.retry")
      } else if outcome.canContinue && !outcome.isOutputLimit && outcome.status == 3
        && outcome.canSkipBlockedCommand != true {
        Button("继续未完成部分…") { store.prepareOutcomeContinuation(outcome) }
          .disabled(store.busy || store.messagesLoading || store.attachmentInteraction
            || !store.draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
          .help("填入继续请求，确认后发送；保留已保存的执行结果。")
      }
    }.padding(14).background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 12))
      .accessibilityElement(children: .contain)
      .accessibilityIdentifier("chat.outcome." + outcome.id)
  }
}
