import SwiftUI

extension WorkspaceStore {
  func loadTurnOutcomes(chat: String, through: Int? = nil) {
    readTurnView("chat.outcomes", chat: chat, through: through, request: \.turnOutcomesRequest,
      as: [AgentTurnOutcome].self) { reply in
      self.turnOutcomes = reply.ok ? (reply.data ?? []) : []
      self.turnOutcomesError = reply.ok ? nil : appText("agent_turn_outcome.record_cce805468")
    }
  }

  func prepareOutcomeContinuation(_ outcome: AgentTurnOutcome, draftText: String? = nil) {
    guard !busy, !messagesLoading, !attachmentInteraction, outcome.canContinue,
      turnOutcomes.contains(outcome), draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    else { return }
    if let draftText {
      draft = draftText
    } else if outcome.isOutputLimit && outcome.hasToolResults != true {
      draft = appText("agent_turn_outcome.continue_previous_5144630f8")
    } else {
      draft = appText("agent_turn_outcome.do_redo_what_82bf4f555")
      if outcome.isOutputLimit { draft += appText("agent_turn_outcome.complete_only_small_part_3f82e211a") }
    }
  }
}

// Reauthorization creates a new login generation even for the same user.
// A terminal turn may start a new, user-reviewed message, never a silent
// credential substitution into the saved request.
private struct KimiRetryCheck: Equatable {
  let chat: String
  let run: String
  let epoch: Int64
  let profile: ModelProfile

  func changedLogin(_ route: TurnCredentialRoute) -> Bool {
    guard route.authentication == "kimi-account", profile.authentication == route.authentication,
      let old = route.credentialID, !old.isEmpty, let current = profile.credentialID,
      !current.isEmpty, current != old, route.providerID == profile.providerID,
      route.endpoint == profile.endpoint, route.protocolName == profile.protocolName,
      route.model == profile.model else { return false }
    return true
  }
}

struct AgentTurnOutcomeView: View {
  @ObservedObject var store: WorkspaceStore
  let outcome: AgentTurnOutcome
  let openRecovery: () -> Void
  @State private var previousLogin: KimiRetryCheck?

  private var retryCheck: KimiRetryCheck? {
    guard let run = outcome.retryRun, outcome.canContinue, !outcome.needsReview,
      let chat = store.selected,
      store.selectedChat?.active == false,
      let profile = store.profiles.first(where: { $0.id == store.profileID }),
      profile.authentication == "kimi-account" else { return nil }
    return KimiRetryCheck(chat: chat, run: run, epoch: store.identityEpoch, profile: profile)
  }

  private func checkLogin(_ check: KimiRetryCheck?) async {
    previousLogin = nil
    guard let check, let handle = store.handle, let principal = store.currentIdentity?.id else { return }
    let changed = await withCheckedContinuation { continuation in
      store.queue.async { [store] in
        let reply = store.turnCredential(handle, principal: principal, chat: check.chat,
          profile: check.profile.id, retry: check.run)
        continuation.resume(returning: reply?.ok == true && reply?.data.map(check.changedLogin) == true)
      }
    }
    guard !Task.isCancelled, changed, retryCheck == check else { return }
    previousLogin = check
  }

  private var canPrepare: Bool {
    store.canRetryTurn(outcome) && !store.busy && store.draft.isEmpty &&
      store.pendingAttachment == nil && store.queuedAttachments.isEmpty
  }
  private var historicalLimit: Bool {
    guard outcome.isRateLimit, outcome.retryRun == nil, outcome.resumeRun == nil,
          !outcome.canContinue, !outcome.needsReview,
          outcome.commandIssue == nil, outcome.canSkipBlockedCommand != true else { return false }
    return store.messages.contains {
      $0.role == "assistant" && ($0.sequence ?? -1) > outcome.through && !$0.content.isEmpty
    }
  }

  var body: some View {
    Group {
      if historicalLimit {
        DisclosureGroup(appText("agent_turn_outcome.previous_restricted_flow_recor_a885c55d5")) { outcomeCard }
          .font(.callout).foregroundStyle(.secondary)
          .accessibilityIdentifier("chat.quota.history")
      } else if outcome.limitView(store.profileID).show_notice && previousLogin == nil {
        QuotaLimitBanner(store: store, outcome: outcome)
      } else {
        outcomeCard
      }
    }.task(id: retryCheck) { await checkLogin(retryCheck) }
  }

  private var outcomeCard: some View {
    VStack(alignment: .leading, spacing: 10) {
      Label(outcome.requiresRecovery == true ? appText("agent_turn_outcome.results_tool_29cde3ab5") :
              outcome.needsReceiptCheck ? (outcome.isOutputLimit ? appText("agent_turn_outcome.output_continues_checked_eea11e203") : appText("agent_turn_outcome.tool_scrambling_pending_check_e2445cc4e")) :
              outcome.isOutputLimit ? appText("agent_turn_outcome.reply_reached_output_limit_cut_efb9bd45f") :
              outcome.isFileConflict ? appText("agent_turn_outcome.document_version_conflict_ec499ea91") :
              outcome.interruptionKind == "tool_batch" ? appText("agent_turn_outcome.tool_batch_interrupted_a90cff123") :
              outcome.resumeRun != nil ? appText("agent_turn_outcome.model_request_aborted_43bd1687a") :
              outcome.isPaused ? appText("agent_turn_outcome.task_suspended_26a6ba96c") :
              outcome.isRateLimit ? appText("agent_turn_outcome.inadequate_restricted_requests_e0c442af6") :
              outcome.retryRun != nil ? appText("agent_turn_outcome.request_completed_79122c085") : appText("agent_turn_outcome.results_round_4606300f3"),
            systemImage: outcome.retryRun != nil || outcome.resumeRun != nil || outcome.needsReview
              ? "exclamationmark.circle" : "info.circle")
        .font(.caption).foregroundStyle(.secondary)
      if outcome.isRateLimit, let wait = store.quotaWait(for: outcome), !wait.blocked.isEmpty {
        Text(appText("task.limit_saved", wait.limitTitle))
        DisclosureGroup(appText("agent_turn_outcome.view_records_f0d717054")) {
          Text(verbatim: outcome.displayText).textSelection(.enabled)
            .accessibilityRepresentation { Text(verbatim: outcome.displayText).textSelection(.disabled) }
        }
      } else {
        // macOS 可选文本会在同一位置暴露两份静态正文。保留鼠标选取，读屏只提供一个文本节点。
        Text(verbatim: outcome.displayText).textSelection(.enabled)
          .frame(maxWidth: .infinity, alignment: .leading)
          .accessibilityRepresentation { Text(verbatim: outcome.displayText).textSelection(.disabled) }
      }
      ChatCopyButton(text: outcome.displayText, label: appText("agent_turn_outcome.copy_roundtip_3c2e13f3e"))
        .accessibilityIdentifier("chat.outcome.copy")
      if outcome.isOutputLimit && outcome.retryRun != nil && !outcome.needsReview {
        Text(appText("agent_turn_outcome.click_continue_round_53c9425fd"))
          .font(.callout).foregroundStyle(.secondary)
      }
      if outcome.commandIssue == "permission" && outcome.requiresRecovery != true {
        Text(appText("agent_turn_outcome.original_order_its_769e18eab"))
          .font(.callout).foregroundStyle(.secondary)
        HStack {
          if !outcome.needsReceiptCheck {
            Button(appText("agent_turn_outcome.view_tool_records_36ba28662"), action: store.openToolRecords)
              .disabled(store.selectedChatBusy)
              .accessibilityIdentifier("chat.outcome.command-records")
          }
          if outcome.canSkipBlockedCommand == true {
            Group {
              Button(appText("agent_turn_outcome.ve_taken_care_5f5905ca8")) {
                store.prepareOutcomeContinuation(outcome, draftText:
                  appText("agent_turn_outcome.addressed_steps_1b69155ea"))
              }.accessibilityIdentifier("chat.outcome.command-handled")
              Button(appText("agent_turn_outcome.skip_block_steps_e4641545b")) {
                store.prepareOutcomeContinuation(outcome, draftText:
                  appText("agent_turn_outcome.skip_command_5333f7971"))
              }.accessibilityIdentifier("chat.outcome.skip-command")
            }.disabled(store.busy || store.messagesLoading || store.attachmentInteraction
              || !store.draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
          }
        }
      }
      if let detail = outcome.visibleDetail {
        if outcome.status == 4 { // AH_BUDGET from the shared C outcome projection.
          ScrollView { Text(verbatim: detail).font(.callout).textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading) }.frame(maxHeight: 160)
            .accessibilityIdentifier("chat.outcome.budget-detail")
        } else {
          DisclosureGroup(appText("agent_turn_outcome.technical_details_c26fb419d")) {
            ScrollView { Text(verbatim: detail).font(.caption.monospaced()).textSelection(.enabled)
              .frame(maxWidth: .infinity, alignment: .leading) }.frame(maxHeight: 160)
          }
        }
      }
      if outcome.requiresRecovery == true {
        Button(appText("agent_turn_outcome.reconciliation_outstanding_res_ca9bff3b3"), action: openRecovery)
          .disabled(store.selectedChatBusy || store.selectedChat?.active != true)
          .accessibilityIdentifier("chat.outcome.recovery")
      } else if outcome.needsReceiptCheck {
        Button(appText("agent_turn_outcome.view_tool_records_36ba28662"), action: store.openToolRecords)
          .disabled(store.selectedChatBusy)
          .accessibilityIdentifier("chat.outcome.receipt-check")
      } else if outcome.resumeRun != nil {
        Button(appText("agent_turn_outcome.continue_round_6bb58b485")) { store.resumeInterruptedTurn(outcome) }
          .disabled(!store.canResumeInterruptedTurn(outcome))
          .accessibilityIdentifier("chat.outcome.resume")
      } else if outcome.retryRun != nil && outcome.changedModel(store.profileID) {
        Button(appText("agent_turn_outcome.continue_model_166d6260a")) {
          guard canPrepare else { return }
          store.prepareOutcomeContinuation(outcome)
        }
        .disabled(!canPrepare)
        .help(appText("agent_turn_outcome.fill_continuing_request_2b5d0bd81"))
        .accessibilityIdentifier("chat.outcome.switch.continue")
      } else if let previousLogin, previousLogin == retryCheck {
        Text(appText("agent_turn_outcome.original_round_uses_5ee149803"))
          .font(.callout).foregroundStyle(.secondary)
        Button(appText("agent_turn_outcome.continue_kimi_6a3188690")) {
          guard previousLogin == retryCheck, canPrepare else { return }
          store.prepareOutcomeContinuation(outcome)
        }
        .disabled(!canPrepare)
        .help(appText("agent_turn_outcome.fill_continuing_request_check_3b84b79d1"))
        .accessibilityIdentifier("chat.outcome.kimi.continue")
      } else if outcome.retryRun != nil {
        if !outcome.isRateLimit {
          Button(outcome.isPaused ? appText("agent_collaboration.continue_mission_f00c443e1") : outcome.expandContext == true ? appText("agent_turn_outcome.use_model_ceilings_continue_543fbffef") :
                  outcome.isOutputLimit || outcome.isFileConflict ? appText("agent_turn_outcome.continue_round_6bb58b485") : appText("common.retry")) { store.retryTurn(outcome) }
            .disabled(!store.canRetryTurn(outcome))
            .accessibilityIdentifier("chat.outcome.retry")
        }
      } else if outcome.canContinue && !outcome.isOutputLimit && outcome.status == 3
        && outcome.canSkipBlockedCommand != true {
        Button(appText("agent_turn_outcome.continue_uncompleted_portion_5bf8d233c")) { store.prepareOutcomeContinuation(outcome) }
          .disabled(store.busy || store.messagesLoading || store.attachmentInteraction
            || !store.draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
          .help(appText("agent_turn_outcome.enter_request_continuation_96eaeb91c"))
      }
    }.padding(14).background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 12))
      .accessibilityElement(children: .contain)
      .accessibilityIdentifier("chat.outcome." + outcome.id)
  }
}
