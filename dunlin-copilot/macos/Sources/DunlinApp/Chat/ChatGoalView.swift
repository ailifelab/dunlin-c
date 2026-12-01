import SwiftUI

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
  private struct Target: Identifiable {
    let chat: String
    let epoch: Int64
    var id: String { chat }
  }

  @EnvironmentObject private var store: WorkspaceStore
  @State private var presented: Target?
  @State private var lastTarget: Target?

  var body: some View {
    Button("目标…") {
      guard let chat = store.selected else { return }
      let target = Target(chat: chat, epoch: store.identityEpoch)
      lastTarget = target
      store.cancelGoalWake()
      presented = target
    }
      .buttonStyle(.plain)
      .font(.caption)
      .disabled(store.selected == nil || store.busy || store.workspaceTransitioning)
      .accessibilityIdentifier("goal.open")
      .sheet(item: $presented, onDismiss: continueIfReady) { target in
        if store.identityEpoch == target.epoch {
          ChatGoalPanel(chat: target.chat).environmentObject(store)
        }
      }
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
  @State private var goal: ChatGoal?
  @State private var latest: ChatGoalRound?
  @State private var loading = true
  @State private var message: String?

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
      } else if !loading && message == nil {
        Text("当前聊天还没有目标。")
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
        Button("关闭") { dismiss() }
          .accessibilityIdentifier("goal.close")
      }
    }
    .padding(20)
    .frame(width: 470)
    .onAppear { refresh() }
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
