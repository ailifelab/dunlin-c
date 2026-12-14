import SwiftUI

struct GoalComposerRequest: Equatable, Identifiable {
  let id = UUID()
  let chat: String
  let epoch: Int64
  let objective: String
  var submittedDraft: String? = nil
  var draftRevision: UUID? = nil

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
  let activation: String
  let roundsStarted: Int64
  let maxGoalRounds: Int64
  let blockedReason: Blocker?

  var status: String {
    switch phase {
    case "active": return activation == "armed" ? "续跑已启用" : "等待恢复"
    case "paused": return "已暂停"
    case "blocked": return "遇到阻塞"
    case "complete": return "已完成"
    default: return phase
    }
  }
  var canPause: Bool { phase == "active" && activation == "armed" }
  var canResume: Bool { phase != "complete" && !canPause && roundsStarted < maxGoalRounds }
}

private struct ChatGoalRound: Decodable {
  let goalId: String
  let round: Int64
  let status: String
  let reason: String
  var summary: String {
    switch reason {
    case "goal_complete": return "目标已完成"
    case "goal_blocked": return "目标遇到阻塞"
    case "round_budget": return "轮次预算用尽"
    case "owner_recovered": return "宿主中断"
    case "goal_changed": return "目标版本已更新"
    default:
      switch status {
      case "completed": return "已结束"
      case "running": return "运行中"
      case "cancelled": return "已停止"
      case "unknown": return "效果未知"
      case "timeout": return "请求超时"
      default: return "运行未完成"
      }
    }
  }
}

extension WorkspaceStore {
  func changeGoal(_ goal: ChatGoal, chat: String, resume: Bool,
                  completion: @escaping (WorkspaceReply<ChatGoal>) -> Void) {
    cancelGoalWake(chat: chat)
    let epoch = identityEpoch
    workspaceRequest(["op": resume ? "goal.resume" : "goal.pause", "chat": chat,
                      "id": goal.id, "revision": goal.revision], as: ChatGoal.self) { reply in
      guard self.identityEpoch == epoch else { return }
      completion(reply)
      if resume, reply.ok, let next = reply.data {
        self.scheduleGoal(GoalContinuation(id: next.id, revision: next.revision), chat: chat, epoch: epoch)
      }
    }
  }
}

struct ChatGoalButton: View {
  var openRequest: UUID? = nil
  @EnvironmentObject private var store: WorkspaceStore
  @State private var presented: GoalComposerRequest?
  @State private var lastTarget: GoalComposerRequest?

  var body: some View {
    Button("聊天目标…") {
      guard let chat = store.selected else { return }
      present(GoalComposerRequest(chat: chat, epoch: store.identityEpoch, objective: ""))
    }
      .buttonStyle(.plain)
      .font(.system(size:16)).fixedSize()
      .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
      .accessibilityIdentifier("goal.open")
      .sheet(item: $presented, onDismiss: continueIfReady) { target in
        if store.identityEpoch == target.epoch {
          ChatGoalPanel(chat: target.chat, initialObjective: target.objective) { goal in
            lastTarget = nil
            guard store.identityEpoch == target.epoch else { return }
            store.consumeGoalDraft(target)
            store.scheduleGoal(GoalContinuation(id: goal.id, revision: goal.revision),
                               chat: target.chat, epoch: target.epoch)
          }.environmentObject(store)
        }
      }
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
    store.workspaceRequest(["op": "goal.get", "chat": chat], as: ChatGoal.self) { reply in
      guard store.identityEpoch == epoch, let goal = reply.data, goal.canPause else { return }
      store.scheduleGoal(GoalContinuation(id: goal.id, revision: goal.revision), chat: chat, epoch: epoch)
    }
  }
}

private struct ChatGoalPanel: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: String
  let didCreate: (ChatGoal) -> Void
  @State private var goal: ChatGoal?
  @State private var latest: ChatGoalRound?
  @State private var loading = true
  @State private var message: String?
  @State private var objective: String
  @State private var editing: ChatGoal?
  @State private var roundLimit = ""

  init(chat: String, initialObjective: String, didCreate: @escaping (ChatGoal) -> Void) {
    self.chat = chat
    self.didCreate = didCreate
    _objective = State(initialValue: initialObjective)
  }

  private var canCreate: Bool { !loading && (goal == nil || goal?.phase == "complete") }
  private var proposedObjective: String { objective.trimmingCharacters(in: .whitespacesAndNewlines) }
  private var validObjective: Bool { !proposedObjective.isEmpty && proposedObjective.utf8.count <= 16384 }
  private var proposedLimit: Int64? {
    let value = roundLimit.trimmingCharacters(in: .whitespacesAndNewlines)
    // Match the C Goal contract's JSON-safe integer range.
    guard let rounds = Int64(value), rounds >= max(1, editing?.roundsStarted ?? 0),
          rounds <= 9_007_199_254_740_991 else { return nil }
    return rounds
  }
  private var canSubmit: Bool {
    !loading && !store.selectedChatBusy && store.selected == chat && validObjective &&
      (proposedLimit != nil || (editing == nil && roundLimit.isEmpty))
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("聊天目标").font(.headline)
      if loading { ProgressView() }
      if let goal, editing == nil {
        ScrollView {
          Text(verbatim: goal.objective).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
        }.frame(maxHeight: 210)
        Text("\(goal.status) · 已用 \(goal.roundsStarted) / \(goal.maxGoalRounds) 轮")
        if let blocker = goal.blockedReason {
          Text(verbatim: blocker.message).textSelection(.enabled)
        }
        if let latest { Text("第 \(latest.round) 轮 · \(latest.summary)") }
      }
      if editing != nil || canCreate {
        Text("目标内容").font(.subheadline)
        TextEditor(text: $objective).frame(minHeight: 72, maxHeight: 125)
          .accessibilityLabel("目标内容")
          .accessibilityIdentifier(editing == nil ? "goal.objective" : "goal.edit.objective")
        HStack {
          Text("总轮数")
          TextField("总轮数", text: $roundLimit, prompt: Text("默认"))
            .labelsHidden()
            .frame(width: 155)
            .accessibilityIdentifier(editing == nil ? "goal.roundLimit" : "goal.edit.rounds")
        }
        if let editing {
          Text("已用 \(editing.roundsStarted) 轮，修改后保留轮次记录。")
            .font(.caption).foregroundStyle(.secondary)
        }
        if proposedLimit == nil && (editing != nil || !roundLimit.isEmpty) {
          Text("总轮数至少为 \(max(1, editing?.roundsStarted ?? 0))，请输入有效整数。")
            .font(.caption).foregroundStyle(.secondary)
        }
      }
      if let message { Text(verbatim: message).foregroundStyle(.secondary) }
      HStack {
        if editing != nil {
          Button("取消", role: .cancel) {
            editing = nil
            message = nil
          }
          .disabled(loading)
          .accessibilityIdentifier("goal.edit.cancel")
          Spacer()
          Button("保存修改", action: saveEdit)
            .buttonStyle(.borderedProminent)
            .disabled(!canSubmit)
            .accessibilityIdentifier("goal.edit.save")
        } else {
          goalActions
        }
      }
    }
    .padding(20)
    .frame(width: 470)
    .onAppear { refresh() }
  }

  @ViewBuilder private var goalActions: some View {
    if let goal, goal.canPause || goal.canResume {
      Button(goal.canPause ? "暂停续跑" : "恢复续跑") {
        loading = true
        store.changeGoal(goal, chat: chat, resume: goal.canResume) { reply in
          if reply.ok && goal.canResume { dismiss() }
          else {
            message = reply.ok ? nil : "目标已变化，请核对当前版本。"
            refresh()
          }
        }
      }
      .disabled(loading || store.selectedChatBusy)
      .accessibilityIdentifier(goal.canPause ? "goal.pause" : "goal.resume")
    }
    if let goal, goal.phase != "complete" {
      Button("编辑目标…") {
        message = nil
        objective = goal.objective
        roundLimit = String(goal.maxGoalRounds)
        editing = goal
      }
      .disabled(loading || store.selectedChatBusy)
      .accessibilityIdentifier("goal.edit")
    }
    Spacer()
    if canCreate {
      Button("开始目标", action: create)
        .buttonStyle(.borderedProminent)
        .disabled(!canSubmit)
        .accessibilityIdentifier("goal.create")
    }
    if store.isChatRunning(chat) {
      Button(store.selectedChatStopping ? "正在停止…" : "停止当前回合") { store.stopChatRun(chat) }
        .disabled(store.selectedChatStopping).accessibilityIdentifier("goal.stop")
    }
    SheetDismissButton("关闭", dismiss: dismiss)
      .accessibilityIdentifier("goal.close")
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
        message = "目标未创建，请检查本轮状态后重试。"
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
      if reply.ok {
        editing = nil
        refresh()
      } else if reply.error == "goal_stale_revision" || reply.error == "goal_not_found" {
        editing = nil
        message = "目标已变化，请核对当前版本后重试。"
        refresh()
      } else {
        loading = false
        message = "目标修改未保存，请核对当前状态后重试。"
      }
    }
  }

  private func refresh() {
    store.readLocalView(["op": "goal.get", "chat": chat], as: ChatGoal.self) { reply in
      guard store.selected == chat else { return }
      goal = reply.data
      if !reply.ok { message = "无法读取当前聊天的目标。" }
      loading = false
      store.readLocalView(["op": "goal.rounds", "chat": chat], as: [ChatGoalRound].self) { history in
        guard store.selected == chat else { return }
        latest = history.data?.first { $0.goalId == goal?.id }
      }
    }
  }
}
