import CDesktop
import SwiftUI
struct AgentTaskProgress: Decodable {
  struct Item: Decodable { let content: String; let status: String }
  struct Counts: Decodable { let pending: Int; let inProgress: Int; let completed: Int }
  let todos: [Item]
  let counts: Counts
  let sourceSequence: Int64
  let active: Bool
  let runStatus: String?
  let hasHistory: Bool?

  // A completed provider turn does not close outstanding commitments.
  var unfinishedAfterReply: Int {
    dc_agent_unfinished_after_reply(active, runStatus == "completed", todos.count, counts.completed)
  }
}
extension WorkspaceStore {
  func loadTaskProgress(chat: String, through: Int? = nil) {
    readTurnView("chat.progress", chat: chat, through: through, request: \.taskProgressRequest,
      as: AgentTaskProgress.self) { reply in
      self.taskProgressChat = chat
      self.taskProgress = reply.ok ? reply.data : nil
    }
  }
}
struct AgentTaskProgressView: View {
  let progress: AgentTaskProgress
  let running: Bool
  let chat: String
  // 进度回执会频繁刷新，不能反复撑开清单挤走正在阅读的消息。展开只跟随用户操作。
  @State private var expanded = false
  @State private var showingHistory = false
  private var stopped: Bool {
    guard let status = progress.runStatus, !status.isEmpty else { return false }
    return status != "running" && status != "completed"
  }
  var body: some View {
    Group {
      if progress.todos.isEmpty {
        // 新一轮普通问答没有清单。保留历史入口，不把上一轮的完成情况显示成 0/0。
        if progress.hasHistory == true { historyButton }
      } else {
        currentProgress
      }
    }.font(.callout).padding(.horizontal, 10).padding(.vertical, 6)
      .background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 9))
      .sheet(isPresented: $showingHistory) { TodoHistorySheet(chat: chat) }
  }
  private var historyButton: some View {
    Button(appText("agent_task_progress.progress_history_f28633b92")) { showingHistory = true }
      .buttonStyle(.borderless).controlSize(.small)
      .accessibilityIdentifier("chat.taskProgress.history")
  }
  @ViewBuilder private var summary: some View {
    let unfinished = progress.unfinishedAfterReply
    if !running, unfinished > 0 {
      Label(appText("agent_task_progress.response_closed_list_remaining_e43ca94dc", "\(unfinished)"), systemImage: "exclamationmark.circle")
        .accessibilityIdentifier("chat.taskProgress.unfinished")
    } else {
      Text(appText("agent_task_progress.task_progress_3577bd5f9", "\(progress.counts.completed)", "\(progress.todos.count)", "\(stopped ? appText("agent_task_progress.discontinued_completed_cf2fbb1d7") : "")"))
        .monospacedDigit()
        .accessibilityIdentifier("chat.taskProgress")
    }
  }
  private var currentProgress: some View {
    HStack(alignment: .firstTextBaseline, spacing: 10) {
      DisclosureGroup(isExpanded: $expanded) {
        ScrollView {
          VStack(alignment: .leading, spacing: 7) {
            ForEach(Array(progress.todos.enumerated()), id: \.offset) { _, item in
              HStack(alignment: .firstTextBaseline, spacing: 8) {
                Image(systemName: item.status == "completed" ? "checkmark.circle.fill" : item.status == "in_progress" ? "circle.inset.filled" : "circle")
                  .foregroundStyle(item.status == "completed" ? Color.green : Color.secondary)
                  .accessibilityHidden(true)
                Text(verbatim: item.content).fixedSize(horizontal: false, vertical: true)
                  .frame(maxWidth: .infinity, alignment: .leading)
                Text(item.status == "completed" ? appText("agent_collaboration.completed_f28461bb4") : item.status == "in_progress" ? (running && progress.active ? appText("agent_task_progress.ongoing_dc9591e56") : appText("agent_collaboration.completed_6707de42c")) : appText("agent_task_progress.pending_execution_637da5612"))
                  .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
              }
            }
          }.padding(.top, 5)
        }.frame(maxHeight: 180)
          .accessibilityIdentifier("chat.taskProgress.list")
      } label: {
        HStack(spacing: 8) {
          summary.fixedSize(horizontal: false, vertical: true).layoutPriority(1)
          if !expanded, running, progress.active,
             let current = progress.todos.first(where: { $0.status == "in_progress" }) {
            Text(verbatim: current.content).foregroundStyle(.secondary)
              .lineLimit(1).truncationMode(.middle).help(Text(verbatim: current.content))
              .accessibilityIdentifier("chat.taskProgress.current")
          }
        }
      }.frame(maxWidth: .infinity, alignment: .leading)
      // 历史入口始终可达。与展开按钮分离，避免键盘或鼠标选中历史时误切当前清单。
      if progress.hasHistory == true { historyButton.fixedSize(horizontal: true, vertical: false) }
    }
  }
}

struct TodoHistorySheet: View {
  struct Snapshot: Decodable {
    let todos: [AgentTaskProgress.Item]
    let counts: AgentTaskProgress.Counts
  }
  struct Entry: Decodable, Identifiable {
    let sourceSequence: Int64
    let proposalSequence: Int64?
    let kind: String
    let changed: Bool
    let snapshot: Snapshot
    var id: Int64 { sourceSequence }
    var title: String {
      if kind == "turnStart" { return appText("agent_task_progress.new_round_clear_progress_ff57eaae1") }
      if !changed { return appText("agent_task_progress.resubmission_same_progress_cf2bead75") }
      return snapshot.todos.isEmpty ? appText("agent_task_progress.quantified_list_tasks_ae14fbe73") : appText("agent_task_progress.update_progress_d1be57086", "\(snapshot.counts.completed)", "\(snapshot.todos.count)")
    }
  }
  struct Page: Decodable { let items: [Entry]; let nextBefore: Int64? }
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: String
  @State private var rows: [Entry] = []
  @State private var before: Int64?
  @State private var failed = false
  @State private var loading = true

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Text(appText("agent_task_progress.progress_history_8d7301a1e")).font(.title3.weight(.semibold))
        Spacer()
        SheetDismissButton(appText("common.close"), dismiss: dismiss).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("chat.taskProgress.history.close")
      }
      if failed { Text(appText("agent_task_progress.couldnt_load_progress_history_9075c972c")).foregroundStyle(.secondary) }
      else if rows.isEmpty && !loading { Text(appText("agent_task_progress.progress_update_available_91a86dab9")).foregroundStyle(.secondary) }
      List(rows) { row in
        VStack(alignment: .leading, spacing: 4) {
          Text(row.title)
            .font(.headline)
          if let proposal = row.proposalSequence {
            Text(appText("agent_task_progress.proposal_results_bf134f0d1", "\(proposal)", "\(row.sourceSequence)")).foregroundStyle(.secondary)
          } else { Text(appText("agent_task_progress.message_65e5acc9f", "\(row.sourceSequence)")).foregroundStyle(.secondary) }
          ForEach(Array(row.snapshot.todos.enumerated()), id: \.offset) { _, item in
            Text("\(item.content) · \(todoLabel(item.status))")
          }
        }
      }
      if let before { Button(appText("agent_task_progress.loading_earlier_records_0f1f2e041")) { load(before) }.disabled(loading) }
    }.padding(18).frame(minWidth: 500, minHeight: 350)
      .onAppear { load(nil) }
  }
  private func load(_ cursor: Int64?) {
    var query: [String: Any] = ["op":"chat.progress.history", "chat":chat]
    query["before"] = cursor
    loading = true
    store.readLocalView(query, as: Page.self) { reply in
      loading = false
      failed = !reply.ok
      if let page = reply.data {
        rows += page.items.filter { row in !rows.contains { $0.id == row.id } }
        before = page.nextBefore
      }
    }
  }
}

private func todoLabel(_ status: String) -> String {
  switch status {
  case "completed": return appText("agent_task_progress.marked_completed_9594c825d")
  case "in_progress": return appText("agent_task_progress.ongoing_dc9591e56")
  default: return appText("agent_task_progress.pending_execution_637da5612")
  }
}

struct ProjectAgentProgressSheet: View {
  struct Entry: Decodable, Identifiable {
    let chat: String
    let title: String
    let jobState: String
    let todos: [AgentTaskProgress.Item]
    let counts: AgentTaskProgress.Counts
    var id: String { chat }
    var stateText: String {
      switch jobState {
      case "queued": return appText("agent_task_progress.run_a92ef96c8")
      case "running": return appText("agent_activity.running_1f0eb99b7")
      case "waiting": return appText("agent_task_progress.waiting_child_mission_7b9496921")
      case "cancel_requested": return appText("agent_activity.canceling_0b58e0113")
      case "cancelled": return appText("agent_collaboration.canceled_a37778f17")
      case "failed": return appText("common.failed")
      case "interrupted": return appText("agent_activity.interrupt_f9d19345a")
      case "succeeded": return appText("agent_task_progress.cleared_374d13aec")
      default: return jobState
      }
    }
  }
  struct Page: Decodable {
    let items: [Entry]
    let nextBefore: Int64?
    let snapshotThrough: Int64
  }
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let project: String
  @State private var rows: [Entry] = []
  @State private var before: Int64?
  @State private var snapshotThrough: Int64?
  @State private var loading = true
  @State private var failed = false

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Text(appText("agent_task_progress.progress_project_tasks_b928ad064")).font(.title3.weight(.semibold))
        Spacer()
        Button(appText("common.refresh")) { load(nil) }.disabled(loading)
        SheetDismissButton(appText("common.close"), dismiss: dismiss).keyboardShortcut(.cancelAction)
      }
      if failed { Text(appText("agent_task_progress.couldnt_load_project_progress_457ee80fd")).foregroundStyle(.secondary) }
      else if rows.isEmpty && !loading { Text(appText("agent_task_progress.no_tasks_project_yet_44b3b8bd7")).foregroundStyle(.secondary) }
      List(rows) { row in
        VStack(alignment: .leading, spacing: 4) {
          Text(verbatim: row.title).font(.headline)
          Text(appText("agent_task_progress.list_09d97d554", "\(row.stateText)", "\(row.counts.completed)", "\(row.todos.count)")).foregroundStyle(.secondary)
          ForEach(Array(row.todos.enumerated()), id: \.offset) { _, item in
            let state = item.status == "in_progress" && !["running","waiting"].contains(row.jobState)
              ? appText("agent_collaboration.completed_6707de42c") : todoLabel(item.status)
            Text("\(item.content) · \(state)")
          }
        }
      }
      if let before { Button(appText("agent_task_progress.load_more_af90a08fe")) { load(before) }.disabled(loading) }
    }.padding(18).frame(minWidth: 500, minHeight: 350)
      .onAppear { load(nil) }
  }

  private func load(_ cursor: Int64?) {
    var query: [String: Any] = ["op":"agents.progress", "project":project]
    if let cursor {
      query["before"] = cursor
      query["snapshotThrough"] = snapshotThrough
    }
    loading = true
    store.readLocalView(query, as: Page.self) { reply in
      loading = false
      failed = !reply.ok
      if let page = reply.data {
        if cursor == nil { rows = page.items }
        else { rows += page.items.filter { row in !rows.contains { $0.id == row.id } } }
        before = page.nextBefore
        snapshotThrough = page.snapshotThrough
      }
    }
  }
}
