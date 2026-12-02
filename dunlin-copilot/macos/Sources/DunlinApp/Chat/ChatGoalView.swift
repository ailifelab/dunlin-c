import SwiftUI

struct GoalComposerRequest: Equatable, Identifiable {
  let id = UUID()
  let chat: String
  let epoch: Int64
  let objective: String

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
    cancelGoalWake()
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
  @EnvironmentObject private var store: WorkspaceStore
  @State private var presented: GoalComposerRequest?
  @State private var lastTarget: GoalComposerRequest?

  var body: some View {
    Button("目标…") {
      guard let chat = store.selected else { return }
      present(GoalComposerRequest(chat: chat, epoch: store.identityEpoch, objective: ""))
    }
      .buttonStyle(.plain)
      .font(.caption)
      .disabled(store.selected == nil || store.busy || store.workspaceTransitioning)
      .accessibilityIdentifier("goal.open")
      .sheet(item: $presented, onDismiss: continueIfReady) { target in
        if store.identityEpoch == target.epoch {
          ChatGoalPanel(chat: target.chat, initialObjective: target.objective) { goal in
            lastTarget = nil
            guard store.identityEpoch == target.epoch else { return }
            store.scheduleGoal(GoalContinuation(id: goal.id, revision: goal.revision),
                               chat: target.chat, epoch: target.epoch)
          }.environmentObject(store)
        }
      }
      .onChange(of: store.goalComposerRequest) { _, request in
        if let request { present(request); store.goalComposerRequest = nil }
      }
  }

  private func present(_ target: GoalComposerRequest) {
    guard store.selected == target.chat, store.identityEpoch == target.epoch else { return }
    lastTarget = target
    store.cancelGoalWake()
    presented = target
  }

  private func continueIfReady() {
    let target = lastTarget
    lastTarget = nil
    guard let target, store.selected == target.chat, store.identityEpoch == target.epoch,
          !store.busy else { return }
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

  init(chat: String, initialObjective: String, didCreate: @escaping (ChatGoal) -> Void) {
    self.chat = chat
    self.didCreate = didCreate
    _objective = State(initialValue: initialObjective)
  }

  private var canCreate: Bool { !loading && (goal == nil || goal?.phase == "complete") }
  private var proposedObjective: String { objective.trimmingCharacters(in: .whitespacesAndNewlines) }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("聊天目标").font(.headline)
      if loading { ProgressView() }
      if let goal {
        ScrollView {
          Text(verbatim: goal.objective).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
        }.frame(maxHeight: 210)
        Text("\(goal.status) · 已用 \(goal.roundsStarted) / \(goal.maxGoalRounds) 轮")
        if let blocker = goal.blockedReason {
          Text(verbatim: blocker.message).textSelection(.enabled)
        }
        if let latest { Text("第 \(latest.round) 轮 · \(latest.summary)") }
      }
      if canCreate {
        Text("目标内容").font(.subheadline)
        TextEditor(text: $objective).frame(minHeight: 72, maxHeight: 125)
          .accessibilityLabel("目标内容").accessibilityIdentifier("goal.objective")
      }
      if let message { Text(verbatim: message).foregroundStyle(.secondary) }
      HStack {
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
          .disabled(loading || store.busy)
          .accessibilityIdentifier(goal.canPause ? "goal.pause" : "goal.resume")
        }
        Spacer()
        if canCreate {
          Button("开始目标", action: create)
            .buttonStyle(.borderedProminent)
            .disabled(store.busy || proposedObjective.isEmpty || proposedObjective.utf8.count > 16384)
            .accessibilityIdentifier("goal.create")
        }
        Button("关闭") { dismiss() }
          .accessibilityIdentifier("goal.close")
      }
    }
    .padding(20)
    .frame(width: 470)
    .onAppear { refresh() }
  }

  private func create() {
    let value = proposedObjective
    guard canCreate, !store.busy, store.selected == chat,
          !value.isEmpty, value.utf8.count <= 16384 else { return }
    loading = true
    message = nil
    store.workspaceRequest(["op": "goal.create", "chat": chat, "objective": value], as: ChatGoal.self) { reply in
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

  private func refresh() {
    store.workspaceRequest(["op": "goal.get", "chat": chat], as: ChatGoal.self) { reply in
      goal = reply.data
      if !reply.ok { message = "无法读取当前聊天的目标。" }
      loading = false
      store.workspaceRequest(["op": "goal.rounds", "chat": chat], as: [ChatGoalRound].self) { history in
        latest = history.data?.first { $0.goalId == goal?.id }
      }
    }
  }
}
