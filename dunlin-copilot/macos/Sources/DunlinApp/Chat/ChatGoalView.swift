import SwiftUI

struct GoalComposerRequest: Equatable, Identifiable {
  let id = UUID()
  let chat: String
  let epoch: Int64
  let objective: String
  var submittedDraft: String? = nil
  var draftRevision: UUID? = nil

  var isResumeCommand: Bool {
    guard objective.isEmpty, let submittedDraft else { return false }
    return Self.objective(in: submittedDraft) == ""
  }

  static func objective(in input: String) -> String? {
    let parts = input.split(maxSplits: 1, whereSeparator: \.isWhitespace)
    guard parts.first == "/goal" else { return nil }
    return parts.count == 2 ? parts[1].trimmingCharacters(in: .whitespacesAndNewlines) : ""
  }
}

struct ChatGoal: Decodable {
  struct Blocker: Decodable { let message: String }
  let id: String
  let revision: Int64
  let objective: String
  let phase: String
  // 续跑开关在写入连接的临时表中，只读快照只有持久化的目标状态。
  let activation: String?
  let roundsStarted: Int64
  let maxGoalRounds: Int64
  let blockedReason: Blocker?

  var status: String {
    switch phase {
    case "active":
      switch activation {
      case "armed": return appText("chat_goal.rerun_enabled_d05d818be")
      case "disarmed": return appText("chat_goal.waiting_recovery_20f8e5ca6")
      default: return appText("chat_goal.target_progress_68bdf5995")
      }
    case "paused": return appText("interface.paused")
    case "blocked": return appText("chat_goal.there_blockage_d362d181a")
    case "complete": return appText("agent_collaboration.completed_f28461bb4")
    default: return phase
    }
  }
  var canPause: Bool { phase == "active" && activation == "armed" }
  var canResume: Bool {
    activation == "disarmed" && ["active", "paused", "blocked"].contains(phase)
      && roundsStarted < maxGoalRounds
  }
}

private struct ChatGoalRound: Decodable {
  let goalId: String
  let round: Int64
  let status: String
  let reason: String
  let settled: Bool?
  let reviewBudget: Bool?
  // 轮次记录晚到、缺失、未结算或效果不明时，不能把已有输入当作新的目标轮次。
  static func settled(_ goal: ChatGoal, latest: ChatGoalRound?) -> Bool {
    guard let latest, latest.goalId == goal.id else { return goal.roundsStarted == 0 }
    return latest.round == goal.roundsStarted && latest.settled == true
  }

  var summary: String {
    switch reason {
    case "goal_complete": return appText("chat_goal.target_completed_9b9e655da")
    case "goal_blocked": return appText("chat_goal.target_way_c6aa596c3")
    case "round_budget": return appText("chat_goal.end_rotational_budget_98d725e02")
    case "owner_recovered": return appText("chat_goal.host_interrupted_67d9b804a")
    case "goal_changed": return appText("chat_goal.target_version_updated_9db475c33")
    case "context_boundary": return appText("chat_goal.context_boundary")
    case "completion_pending": return appText("chat_goal.completion_pending")
    case "budget": return appText("chat_goal.response_budget")
    default:
      switch status {
      case "completed": return appText("tool_records.closed_d79b1d0e5")
      case "running": return appText("agent_activity.running_1f0eb99b7")
      case "cancelled": return appText("grant.stopped_f006455e3")
      case "unknown": return appText("tool_records.effect_unknown_f7ddf906e")
      case "timeout": return appText("agent_collaboration.request_timeout_8b7f52f0d")
      default: return appText("chat_goal.run_incomplete_cb30ff13c")
      }
    }
  }
}

private enum ManualGoalAction: String {
  case block, clear, complete, run

  var title: String {
    switch self {
    case .block: return appText("chat_goal.mark_block_63c9a5d56")
    case .clear: return appText("chat_goal.clear_target_f4d855e82")
    case .complete: return appText("chat_goal.tag_completed_94efe277b")
    case .run: return appText("chat_goal.run_target_aa28b4e0a")
    }
  }
}

private struct GoalReview {
  let action: ManualGoalAction
  let original: ChatGoal
  let model: String
  let configuration: Int64

  func matches(_ current: ChatGoal) -> Bool {
    original.id == current.id && original.revision == current.revision &&
      original.phase == current.phase && original.activation == current.activation &&
      original.roundsStarted == current.roundsStarted && original.maxGoalRounds == current.maxGoalRounds
  }

  // 运行单独走宿主调度；状态写入只使用确认页上看到的目标和版本。
  func mutation(chat: String, reason: String) -> [String: Any]? {
    var body: [String: Any] = ["chat": chat, "id": original.id, "revision": original.revision]
    switch action {
    case .run: return nil
    case .block:
      let text = reason.trimmingCharacters(in: .whitespacesAndNewlines)
      guard original.phase == "active", !text.isEmpty, !text.utf8.contains(0), text.utf8.count <= 4096 else { return nil }
      body["op"] = "goal.blocked"
      body["blockedReason"] = ["code": "user-reported", "message": text]
    case .complete:
      guard original.phase != "complete" else { return nil }
      body["op"] = "goal.complete"
    case .clear: body["op"] = "goal.clear"
    }
    return body
  }

  // 清空只返回删除回执，不含目标正文或阶段。
  struct Receipt: Decodable {
    let id: String
    let revision: Int64
    let phase: String?
    let activation: String?
  }

  func accepted(_ receipt: Receipt) -> Bool {
    guard receipt.id == original.id, receipt.revision == original.revision + 1 else { return false }
    switch action {
    case .clear: return receipt.phase == nil && receipt.activation == nil
    case .block: return receipt.phase == "blocked" && receipt.activation == "disarmed"
    case .complete: return receipt.phase == "complete" && receipt.activation == "disarmed"
    case .run: return false
    }
  }
}

extension WorkspaceStore {
  func changeGoal(_ goal: ChatGoal, chat: String, resume: Bool,
                  allowRun: (() -> Bool)? = nil,
                  completion: @escaping (WorkspaceReply<ChatGoal>) -> Void) {
    cancelGoalWake(chat: chat)
    let epoch = identityEpoch
    workspaceRequest(["op": resume ? "goal.resume" : "goal.pause", "chat": chat,
                      "id": goal.id, "revision": goal.revision], as: ChatGoal.self) { reply in
      guard self.identityEpoch == epoch else { return }
      guard resume else { completion(reply); return }
      guard reply.ok, let next = reply.data, next.id == goal.id, next.revision == goal.revision + 1,
            next.canPause, next.roundsStarted == goal.roundsStarted, next.maxGoalRounds == goal.maxGoalRounds,
            self.selected == chat, !self.selectedChatBusy, self.pendingIdentitySwitch == nil,
            (allowRun?() ?? !self.followupsAwaitRecovery) else {
        completion(WorkspaceReply(ok: false, error: reply.error ?? "goal_unconfirmed", data: nil))
        return
      }
      completion(reply)
      self.scheduleGoal(GoalContinuation(id: next.id, revision: next.revision), chat: chat, epoch: epoch)
    }
  }
}

struct ChatGoalButton: View {
  var openRequest: UUID? = nil
  @EnvironmentObject private var store: WorkspaceStore
  @State private var presented: GoalComposerRequest?
  @State private var lastTarget: GoalComposerRequest?
  @State private var wakeCheck: UUID?

  var body: some View {
    Button(appText("chat_goal.chat_target_a33027fe8")) {
      guard let chat = store.selected else { return }
      present(GoalComposerRequest(chat: chat, epoch: store.identityEpoch, objective: ""))
    }
      .buttonStyle(.plain)
      .font(.system(size:16)).fixedSize()
      .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
      .help(appText("chat_goal.see_target_710dd515d"))
      .accessibilityIdentifier("goal.open")
      .sheet(item: $presented, onDismiss: continueIfReady) { target in
        if store.identityEpoch == target.epoch, store.selected == target.chat {
          ChatGoalPanel(chat: target.chat, epoch: target.epoch, initialObjective: target.objective,
                        holdWake: { lastTarget = nil }, didResume: {
            // 在 changeGoal 安排续跑前消费这次提交的 /goal，否则草稿保护会拦住首轮。
            // 菜单入口及带新目标的输入保留原文。消费时还会核对身份、聊天和草稿版本。
            if target.isResumeCommand { store.consumeGoalDraft(target) }
            lastTarget = nil
          }) { goal in
            lastTarget = nil
            guard store.identityEpoch == target.epoch else { return }
            store.consumeGoalDraft(target)
            store.scheduleGoal(GoalContinuation(id: goal.id, revision: goal.revision),
                               chat: target.chat, epoch: target.epoch)
          }.environmentObject(store)
        }
      }
      .onChange(of: store.selected) { _, _ in lastTarget = nil; presented = nil }
      .onChange(of: store.identityEpoch) { _, _ in lastTarget = nil; presented = nil }
      .onChange(of: store.goalComposerRequest) { _, request in
        if let request { present(request); store.goalComposerRequest = nil }
      }
      .onChange(of: openRequest) { _, request in
        guard request != nil, let chat = store.selected else { return }
        present(GoalComposerRequest(chat: chat, epoch: store.identityEpoch, objective: ""))
      }
  }

  private func present(_ target: GoalComposerRequest) {
    guard store.selected == target.chat, store.identityEpoch == target.epoch else { return }
    wakeCheck = nil
    lastTarget = store.selectedChatBusy ? nil : target
    if !store.selectedChatBusy { store.cancelGoalWake(chat: target.chat) }
    presented = target
  }

  private func continueIfReady() {
    let target = lastTarget
    lastTarget = nil
    guard let target, store.selected == target.chat, store.identityEpoch == target.epoch,
          !store.selectedChatBusy else { return }
    let chat = target.chat
    let epoch = target.epoch
    wakeCheck = target.id
    store.workspaceRequest(["op": "goal.get", "chat": chat], as: ChatGoal.self) { reply in
      guard wakeCheck == target.id, store.identityEpoch == epoch, store.selected == chat, presented == nil,
            !store.selectedChatBusy, reply.ok, let goal = reply.data, goal.canPause else { return }
      store.readLocalView(["op": "goal.rounds", "chat": chat], as: [ChatGoalRound].self) { history in
        guard wakeCheck == target.id, store.identityEpoch == epoch, store.selected == chat, presented == nil,
              !store.selectedChatBusy, !store.followupsAwaitRecovery, history.ok, let rows = history.data,
              ChatGoalRound.settled(goal, latest: rows.first { $0.goalId == goal.id }) else { return }
        wakeCheck = nil
        store.scheduleGoal(GoalContinuation(id: goal.id, revision: goal.revision), chat: chat, epoch: epoch)
      }
    }
  }
}

private struct ChatGoalPanel: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: String
  let epoch: Int64
  let holdWake: () -> Void
  let didResume: () -> Void
  let didCreate: (ChatGoal) -> Void
  @State private var goal: ChatGoal?
  @State private var review: GoalReview?
  @State private var reason = ""
  @State private var latest: ChatGoalRound?
  @State private var loading = true
  @State private var readFailed = false
  @State private var requestID = UUID()
  @State private var message: String?
  @State private var objective: String
  @State private var editing: ChatGoal?
  @State private var roundLimit = ""
  @State private var reviewingConflict = false

  init(chat: String, epoch: Int64, initialObjective: String, holdWake: @escaping () -> Void,
       didResume: @escaping () -> Void,
       didCreate: @escaping (ChatGoal) -> Void) {
    self.chat = chat
    self.epoch = epoch
    self.holdWake = holdWake
    self.didResume = didResume
    self.didCreate = didCreate
    _objective = State(initialValue: initialObjective)
  }

  private var canCreate: Bool { !loading && !readFailed && (goal == nil || goal?.phase == "complete") }
  private var proposedObjective: String { objective.trimmingCharacters(in: .whitespacesAndNewlines) }
  private var validObjective: Bool { !proposedObjective.isEmpty && proposedObjective.utf8.count <= 16384 }
  private var proposedLimit: Int64? {
    let value = roundLimit.trimmingCharacters(in: .whitespacesAndNewlines)
    // Match the C Goal contract's JSON-safe integer range.
    guard let rounds = Int64(value), rounds >= max(1, editing?.roundsStarted ?? 0),
          rounds <= 9_007_199_254_740_991 else { return nil }
    return rounds
  }
  private var canEdit: Bool {
    !loading && !readFailed && !store.selectedChatBusy && store.selected == chat &&
      store.identityEpoch == epoch && store.pendingIdentitySwitch == nil
  }
  private var canRestore: Bool {
    guard reviewingConflict, canEdit, let editing, let goal else { return false }
    return goal.id == editing.id && goal.revision > editing.revision && goal.phase != "complete"
  }
  private var canSubmit: Bool {
    canEdit && !reviewingConflict && validObjective &&
      (proposedLimit != nil || (editing == nil && roundLimit.isEmpty))
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Text(appText("chat_goal.chat_target_99190c527")).font(.headline)
        Spacer()
        if loading { ProgressView().controlSize(.small) }
      }
      ScrollView {
        VStack(alignment: .leading, spacing: 12) {
          goalContent
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(4)
      }
      .scrollBounceBehavior(.basedOnSize)
      // 切换编辑和确认时从开头展示约束，不继承长目标末尾的滚动位置。
      .id(editing != nil)
      .id(review?.action)
      Divider()
      panelActions
    }
    .padding(20)
    // 宿主窗口最小为 1000 × 620。外框保持稳定，避免在渲染中同步调整表单窗口并重入布局。
    .frame(width: 680, height: 500)
    .interactiveDismissDisabled(reviewingConflict || (editing != nil && loading) || review != nil)
    .onAppear { refresh() }
    .onChange(of: store.chatStreamRunID) { _, _ in
      review = nil; reason = ""
      if editing == nil || reviewingConflict { refresh() }
    }
  }

  @ViewBuilder private var goalContent: some View {
    if readFailed {
      HStack {
        Text(appText("chat_goal.couldnt_load_goal_chat_281d7241f")).foregroundStyle(.secondary)
        Button(appText("common.retry"), action: refresh).disabled(loading).accessibilityIdentifier("goal.retry")
      }
    }
    if let message { Text(verbatim: message).foregroundStyle(.secondary) }
    if let review {
      confirmation(review)
      Divider()
    }
    if let goal, editing == nil || (reviewingConflict && !loading) {
      if reviewingConflict { Text(appText("chat_goal.target_d1672f561")).font(.subheadline) }
      Text(appText("chat_goal.used_rounds_a2ab6f365", "\(goal.status)", "\(goal.roundsStarted)", "\(goal.maxGoalRounds)"))
      if goal.phase != "complete", goal.roundsStarted >= goal.maxGoalRounds, !store.selectedChatBusy {
        Text(appText("chat_goal.total_number_rounds_03fe78868")).font(.caption).foregroundStyle(.secondary)
      }
      if let blocker = goal.blockedReason { Text(verbatim: blocker.message).textSelection(.enabled) }
      if let latest { Text(appText("chat_goal.round_78199b6ba", "\(latest.round)", "\(latest.summary)")) }
      if editing == nil, review == nil, !store.selectedChatBusy {
        if latest?.reviewBudget == true {
          Text(appText("chat_goal.review_budget")).font(.caption)
        } else if goal.roundsStarted > 0 && !ChatGoalRound.settled(goal, latest: latest) {
          Text(appText("chat_goal.check_status_420a1c248")).font(.caption)
        }
      }
      if canCreate && review == nil {
        DisclosureGroup(appText("chat_goal.target_d1672f561")) {
          objectiveText(goal)
        }
      } else {
        objectiveText(goal)
      }
    }
    if reviewingConflict {
      Text(appText("chat_goal.my_draft_total_number_4c279146e", "\(roundLimit)")).font(.subheadline)
      Divider()
      Text(verbatim: objective).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
        .accessibilityIdentifier("goal.edit.draft")
      if !loading && !readFailed, let editing {
        if goal?.id != editing.id || goal?.phase == "complete" {
          Text(appText("chat_goal.original_target_042ed26c1")).font(.caption)
        } else if let goal, goal.revision <= editing.revision {
          Text(appText("chat_goal.updated_version_9de79e19c")).font(.caption)
        }
      }
    } else if review == nil && (editing != nil || canCreate) {
      goalEditor
    }
  }

  private func objectiveText(_ goal: ChatGoal) -> some View {
    Text(verbatim: goal.objective)
      .textSelection(.enabled)
      .frame(maxWidth: .infinity, alignment: .leading)
  }

  @ViewBuilder private var goalEditor: some View {
    Text(appText("chat_goal.objective_content_99ec095a2")).font(.subheadline)
    TextEditor(text: $objective)
      .font(.body)
      .scrollContentBackground(.hidden)
      .frame(height: 222)
      .padding(6)
      .background(.background, in: RoundedRectangle(cornerRadius: 6))
      .overlay(RoundedRectangle(cornerRadius: 6).stroke(.quaternary))
      .disabled(loading)
      .accessibilityLabel(appText("chat_goal.objective_content_99ec095a2"))
      .help(appText("chat_goal.describes_work_9b737b162"))
      .accessibilityIdentifier(editing == nil ? "goal.objective" : "goal.edit.objective")
    if proposedObjective.utf8.count > 16384 {
      Text(appText("chat_goal.target_content_exceeds_bytes_1bb3413f2")).font(.caption).foregroundStyle(.secondary)
    }
    HStack {
      Text(appText("chat_goal.total_number_rounds_b72c27678"))
      TextField(appText("chat_goal.total_number_rounds_b72c27678"), text: $roundLimit, prompt: Text(appText("common.default")))
        .disabled(loading)
        .labelsHidden()
        .frame(width: 155)
        .help(appText("chat_goal.limites_total_number_56fd091d9"))
        .accessibilityIdentifier(editing == nil ? "goal.roundLimit" : "goal.edit.rounds")
    }
    if let editing {
      Text(appText("chat_goal.rounds_used_686eb9940", "\(editing.roundsStarted)"))
        .font(.caption).foregroundStyle(.secondary)
    }
    if proposedLimit == nil && (editing != nil || !roundLimit.isEmpty) {
      Text(appText("chat_goal.total_number_rounds_7ef626009", "\(max(1, editing?.roundsStarted ?? 0))"))
        .font(.caption).foregroundStyle(.secondary)
    }
  }

  @ViewBuilder private var panelActions: some View {
    if let goal, editing == nil, review == nil, !store.selectedChatBusy {
      HStack {
        if goal.phase == "active" { actionButton(.block, goal) }
        if goal.phase != "complete" { actionButton(.complete, goal) }
        actionButton(.clear, goal)
        Spacer()
        if goal.canPause || goal.canResume { actionButton(.run, goal) }
      }
    }
    HStack {
      if reviewingConflict {
        Button(appText("chat_goal.discard_draft_70403791a"), role: .destructive, action: finishEdit)
          .disabled(loading)
          .accessibilityIdentifier("goal.edit.discard")
        Spacer()
        if !readFailed {
          Button(appText("chat_goal.view_latest_version_f62c2c020"), action: refresh).disabled(loading)
            .accessibilityIdentifier("goal.edit.latest")
        }
        Button(appText("chat_goal.restore_my_draft_e9bf08b3b"), action: restoreDraft)
          .disabled(!canRestore)
          .accessibilityIdentifier("goal.edit.restore")
      } else if editing != nil {
        Button(appText("common.cancel"), role: .cancel, action: finishEdit)
          .disabled(loading)
          .accessibilityIdentifier("goal.edit.cancel")
        Spacer()
        Button(appText("chat_goal.save_changes_991bb7cfe"), action: saveEdit)
          .buttonStyle(.borderedProminent)
          .disabled(!canSubmit)
          .accessibilityIdentifier("goal.edit.save")
      } else if let review {
        confirmationActions(review)
      } else {
        goalActions
      }
    }
  }

  @ViewBuilder private var goalActions: some View {
    if let goal, goal.canPause || (goal.canResume && latest?.reviewBudget != true) {
      Button(goal.canPause ? appText("chat_goal.stop_running_3082d302d") : appText("chat_goal.restart_run_14cb98427")) {
        guard canEdit, goal.canPause || mayContinue(goal) else { return }
        loading = true
        if goal.canResume { holdWake() }
        store.changeGoal(goal, chat: chat, resume: goal.canResume) { reply in
          if reply.ok, reply.data != nil, goal.canResume { didResume(); dismiss() }
          else {
            message = reply.ok ? nil : appText("chat_goal.target_changed_8292ca0cf")
            refresh()
          }
        }
      }
      .disabled(!canEdit || (goal.canResume && !mayContinue(goal)))
      .help(goal.canPause ? appText("chat_goal.retain_target_after_03a91646f") : appText("chat_goal.retain_saved_target_629c3f3bc"))
      .accessibilityIdentifier(goal.canPause ? "goal.pause" : "goal.resume")
    }
    if let goal, goal.phase != "complete" {
      Button(appText("chat_goal.edit_target_5f405ae40")) {
        guard canEdit, editing == nil else { return }
        message = nil
        objective = goal.objective
        roundLimit = String(goal.maxGoalRounds)
        editing = goal
      }
      .disabled(!canEdit)
      .accessibilityIdentifier("goal.edit")
    }
    Spacer()
    if canCreate {
      Button(appText("chat_goal.start_target_624d662af"), action: create)
        .buttonStyle(.borderedProminent)
        .disabled(!canSubmit)
        .accessibilityIdentifier("goal.create")
    }
    if store.isChatRunning(chat) {
      Button(store.selectedChatStopping ? appText("permission_mode_picker.stopping_8a99be840") : appText("permission_mode_picker.stop_round_510aa7d69")) { store.stopChatRun(chat) }
        .disabled(store.selectedChatStopping).accessibilityIdentifier("goal.stop")
    }
    SheetDismissButton(appText("common.close"), dismiss: dismiss)
      .accessibilityIdentifier("goal.close")
  }

  private func mayContinue(_ goal: ChatGoal, reviewed: Bool = false) -> Bool {
    !store.awaitingTurnRecovery(reviewedBudget: reviewed && latest?.reviewBudget == true) &&
      goal.roundsStarted < goal.maxGoalRounds &&
      ChatGoalRound.settled(goal, latest: latest)
  }

  private func canRun(_ target: GoalReview) -> Bool {
    guard let goal, target.matches(goal), mayContinue(goal, reviewed: true), goal.canPause || goal.canResume,
          store.selectedChat?.model == target.model, !target.model.isEmpty,
          store.configRevision == target.configuration, store.configurationReady, !store.requiresModelSelection,
          !store.switchingModel, !store.configSaving, !store.checkingConnection, !store.creatingChat,
          store.draft.isEmpty, store.pendingAttachment == nil, store.queuedAttachments.isEmpty,
          store.attachmentsLoaded, !store.attachmentInteraction, store.selectedChatChanges == nil,
          !store.selectedFollowupsChecking, store.selectedFollowupQueue?.count == 0,
          store.followupSubmission(for: chat) == nil, !store.needsFollowupAcknowledgment(chat)
    else { return false }
    return true
  }

  private func actionButton(_ action: ManualGoalAction, _ goal: ChatGoal) -> some View {
    Button(action.title + "…") {
      guard canEdit, review == nil else { return }
      // 弹窗原本会在关闭时恢复已启用的续跑。手动核对后，即使取消也不能借关闭触发派发。
      holdWake()
      store.cancelGoalWake(chat: chat)
      message = nil
      reason = ""
      review = GoalReview(action: action, original: goal, model: store.selectedChat?.model ?? "",
                          configuration: store.configRevision)
    }
    .disabled(!canEdit)
    .accessibilityIdentifier("goal." + action.rawValue)
  }

  @ViewBuilder private func confirmation(_ target: GoalReview) -> some View {
    Text(target.action.title + appText("chat_goal.version_2912951bb", "\(target.original.revision)")).font(.headline)
    switch target.action {
    case .block:
      TextField(appText("chat_goal.reasons_interruption_mandatory_e03d4bf09"), text: $reason, axis: .vertical)
        .lineLimit(1...3).disabled(loading).accessibilityIdentifier("goal.block.reason")
      if reason.utf8.count > 4096 { Text(appText("chat_goal.shorten_reason_4e131551e")) }
    case .complete:
      Text(appText("chat_goal.running_stop_751d06d8e"))
    case .clear:
      Text(appText("chat_goal.target_aaba35599"))
    case .run:
      Text(appText("chat_goal.target_chat_context_718c940e2", "\(target.model)", "\(target.original.maxGoalRounds - target.original.roundsStarted)"))
      if !canRun(target) {
        Text(appText("chat_goal.operational_time_1f5ab930f")).foregroundStyle(.secondary)
      }
    }
  }

  @ViewBuilder private func confirmationActions(_ target: GoalReview) -> some View {
    Button(appText("common.cancel"), role: .cancel) { review = nil; reason = "" }
      .disabled(loading).accessibilityIdentifier("goal.action.cancel")
    Spacer()
    Button(appText("goal.confirm_action", target.action.title), role: target.action == .clear ? .destructive : nil) {
      confirm(target)
    }
    .disabled(!canEdit || (target.action == .run ? !canRun(target) : target.mutation(chat: chat, reason: reason) == nil))
    .accessibilityIdentifier("goal." + target.action.rawValue + ".confirm")
  }

  private func confirm(_ target: GoalReview) {
    guard canEdit, review?.action == target.action, let goal, target.matches(goal),
          review?.matches(goal) == true,
          store.handle != nil, !store.terminating, !store.guestLocked, !store.workspaceTransitioning else { return }
    let token = UUID()
    requestID = token
    func current() -> Bool {
      guard requestID == token, store.selected == chat, store.identityEpoch == epoch else { return false }
      guard !store.selectedChatBusy, store.pendingIdentitySwitch == nil, !store.terminating,
            !store.guestLocked, !store.workspaceTransitioning else {
        loading = false
        review = nil
        readFailed = true
        return false
      }
      return true
    }
    func finish(_ note: String?) {
      review = nil
      reason = ""
      message = note
      refresh()
    }
    if target.action != .run {
      guard let body = target.mutation(chat: chat, reason: reason) else { return }
      loading = true
      store.workspaceRequest(body, as: GoalReview.Receipt.self) { reply in
        guard current() else { return }
        let confirmed = reply.ok && reply.data.map(target.accepted) == true
        finish(confirmed ? nil : appText("chat_goal.change_confirmed_448203264"))
      }
      return
    }
    guard canRun(target) else { return }
    loading = true
    // 计划审阅和最新轮次优先。已启用的目标不能再次 resume；只交给原有调度器一次。
    store.workspaceRequest(["op": "plan.draft.get", "chat": chat], as: PlanDraft.self) { plan in
      guard current() else { return }
      guard plan.ok, let draft = plan.data, draft.pendingReview == nil else {
        finish(appText("chat_goal.check_plan_93deb82b5")); return
      }
      store.workspaceRequest(["op": "goal.get", "chat": chat], as: ChatGoal.self) { reply in
        guard current() else { return }
        guard reply.ok, let saved = reply.data, target.matches(saved), canRun(target) else {
          finish(appText("chat_goal.target_chat_status_changed_616bce8d1")); return
        }
        if saved.canPause {
          didResume()
          store.scheduleGoal(GoalContinuation(id: saved.id, revision: saved.revision), chat: chat, epoch: epoch)
          dismiss()
        } else {
          store.changeGoal(saved, chat: chat, resume: true, allowRun: { current() && canRun(target) }) { result in
            guard current() else { return }
            if result.ok { didResume(); dismiss() }
            else { finish(appText("chat_goal.start_unconfirmed_check_goal_turn_0f23b8bf6")) }
          }
        }
      }
    }
  }

  private func create() {
    guard canCreate, canSubmit else { return }
    var request: [String: Any] = ["op": "goal.create", "chat": chat, "objective": proposedObjective]
    if let proposedLimit { request["maxGoalRounds"] = proposedLimit }
    loading = true
    message = nil
    store.workspaceRequest(request, as: ChatGoal.self) { reply in
      if reply.ok, let goal = reply.data {
        didCreate(goal)
        dismiss()
      }
      else {
        message = appText("chat_goal.goal_not_created_check_current_7c521d204")
        refresh()
      }
    }
  }

  private func saveEdit() {
    guard let original = editing, let proposedLimit, canSubmit else { return }
    loading = true
    message = nil
    store.workspaceRequest(["op": "goal.edit", "chat": chat, "id": original.id,
                            "revision": original.revision, "objective": proposedObjective,
                            "maxGoalRounds": proposedLimit], as: ChatGoal.self) { reply in
      guard store.selected == chat, store.identityEpoch == epoch else { return }
      if reply.ok {
        finishEdit()
        refresh()
      } else if reply.error == "goal_stale_revision" || reply.error == "goal_not_found" {
        // 保留原目标和两项输入。回读只更新对照版本，不能自动改用它提交。
        reviewingConflict = true
        message = appText("chat_goal.target_changed_change_saved_16f20e5bf")
        refresh()
      } else {
        loading = false
        message = appText("chat_goal.changes_goal_werent_saved_check_e66eb71cc")
      }
    }
  }

  private func restoreDraft() {
    guard canRestore, let goal else { return }
    editing = goal
    reviewingConflict = false
    message = appText("chat_goal.draft_reinstated_51d882c9a")
  }

  private func finishEdit() {
    reviewingConflict = false
    editing = nil
    objective = ""
    roundLimit = ""
    message = nil
  }

  private func refresh() {
    guard store.selected == chat else { return }
    let request = UUID()
    requestID = request
    let run = store.chatStreamRunID
    let epoch = store.identityEpoch
    loading = true
    readFailed = false
    latest = nil
    let receive: (WorkspaceReply<ChatGoal>) -> Void = { reply in
      guard requestID == request, store.selected == chat, store.identityEpoch == epoch,
            store.chatStreamRunID == run else { return }
      loading = reply.ok && reply.data != nil
      readFailed = !reply.ok
      goal = reply.ok ? reply.data : nil
      guard let current = goal else { return }
      store.readLocalView(["op": "goal.rounds", "chat": chat], as: [ChatGoalRound].self) { history in
        guard requestID == request, store.selected == chat, store.identityEpoch == epoch,
              store.chatStreamRunID == run else { return }
        loading = false
        guard history.ok else { readFailed = true; return }
        latest = history.data?.first { $0.goalId == current.id }
      }
    }
    let query = ["op": "goal.get", "chat": chat]
    // 回合运行时可从只读快照查看进度和停止。空闲后重新向持有开关的连接读取。
    if run != nil {
      store.readLocalView(query, as: ChatGoal.self, completion: receive)
    } else {
      store.workspaceRequest(query, as: ChatGoal.self, completion: receive)
    }
  }
}
