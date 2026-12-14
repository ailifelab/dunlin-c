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
    guard !active, runStatus == "completed" else { return 0 }
    return todos.filter { $0.status != "completed" }.count
  }
}
extension WorkspaceStore {
  func loadTaskProgress(chat: String, through: Int? = nil) {
    let request = UUID()
    taskProgressRequest = request
    let stamp = chatStreamRunID
    var query: [String: Any] = ["op": "chat.progress", "chat": chat]
    if let through { query["through"] = through }
    readLocalView(query, as: AgentTaskProgress.self) { reply in
      guard self.selected == chat, self.taskProgressRequest == request,
        self.chatStreamRunID == stamp else { return }
      self.taskProgressChat = chat
      self.taskProgress = reply.ok ? reply.data : nil
    }
  }
}
struct AgentTaskProgressView: View {
  let progress: AgentTaskProgress
  let running: Bool
  let chat: String
  @State private var expanded = true
  @State private var showingHistory = false
  private var stopped: Bool {
    guard let status = progress.runStatus, !status.isEmpty else { return false }
    return status != "running" && status != "completed"
  }
  var body: some View {
    DisclosureGroup(isExpanded: $expanded) {
      ScrollView {
        VStack(alignment: .leading, spacing: 7) {
          ForEach(Array(progress.todos.enumerated()), id: \.offset) { _, item in
            HStack(alignment: .top, spacing: 8) {
              Image(systemName: item.status == "completed" ? "checkmark.circle.fill" : item.status == "in_progress" ? "circle.inset.filled" : "circle")
                .foregroundStyle(item.status == "completed" ? Color.green : Color.secondary)
              Text(verbatim: item.content).frame(maxWidth: .infinity, alignment: .leading)
              Text(item.status == "completed" ? "已完成" : item.status == "in_progress" ? (running && progress.active ? "进行中" : "未完成") : "待执行")
                .foregroundStyle(.secondary)
            }
          }
        }.padding(.top, 5)
      }.frame(maxHeight: 180)
      if progress.hasHistory == true {
        Button("进度历史…") { showingHistory = true }
          .accessibilityIdentifier("chat.taskProgress.history")
      }
    } label: {
      if !running, progress.unfinishedAfterReply > 0 {
        Label("回复已结束，清单仍有 \(progress.unfinishedAfterReply) 项未完成", systemImage: "exclamationmark.circle")
          .accessibilityIdentifier("chat.taskProgress.unfinished")
      } else {
        Text("任务进度 · \(progress.counts.completed)/\(progress.todos.count)\(stopped ? " · 已停止，未完成项保留" : "")")
      }
    }.font(.callout).padding(10).background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 9))
      .accessibilityIdentifier("chat.taskProgress")
      .sheet(isPresented: $showingHistory) { TodoHistorySheet(chat: chat) }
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
      if kind == "turnStart" { return "新回合清除进度" }
      if !changed { return "重新提交同一进度" }
      return snapshot.todos.isEmpty ? "已清空任务清单" : "进度更新"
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
        Text("进度历史").font(.title3.weight(.semibold))
        Spacer()
        SheetDismissButton("关闭", dismiss: dismiss).keyboardShortcut(.cancelAction)
      }
      if failed { Text("无法读取进度历史。").foregroundStyle(.secondary) }
      else if rows.isEmpty && !loading { Text("暂无进度更新。").foregroundStyle(.secondary) }
      List(rows) { row in
        VStack(alignment: .leading, spacing: 4) {
          Text(row.title)
            .font(.headline)
          if let proposal = row.proposalSequence {
            Text("提议 #\(proposal) · 结果 #\(row.sourceSequence)").foregroundStyle(.secondary)
          } else { Text("消息 #\(row.sourceSequence)").foregroundStyle(.secondary) }
          ForEach(Array(row.snapshot.todos.enumerated()), id: \.offset) { _, item in
            Text("\(item.content) · \(todoLabel(item.status))")
          }
        }
      }
      if let before { Button("加载更早记录") { load(before) }.disabled(loading) }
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
  case "completed": return "已标记完成"
  case "in_progress": return "进行中"
  default: return "待执行"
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
      case "queued": return "待运行"
      case "running": return "运行中"
      case "waiting": return "等待子任务"
      case "cancel_requested": return "正在取消"
      case "cancelled": return "已取消"
      case "failed": return "失败"
      case "interrupted": return "中断"
      case "succeeded": return "已结算"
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
        Text("项目任务进度").font(.title3.weight(.semibold))
        Spacer()
        Button("刷新") { load(nil) }.disabled(loading)
        SheetDismissButton("关闭", dismiss: dismiss).keyboardShortcut(.cancelAction)
      }
      if failed { Text("无法读取项目进度。").foregroundStyle(.secondary) }
      else if rows.isEmpty && !loading { Text("暂无项目任务。").foregroundStyle(.secondary) }
      List(rows) { row in
        VStack(alignment: .leading, spacing: 4) {
          Text(verbatim: row.title).font(.headline)
          Text("\(row.stateText) · 清单 \(row.counts.completed)/\(row.todos.count)").foregroundStyle(.secondary)
          ForEach(Array(row.todos.enumerated()), id: \.offset) { _, item in
            let state = item.status == "in_progress" && !["running","waiting"].contains(row.jobState)
              ? "未完成" : todoLabel(item.status)
            Text("\(item.content) · \(state)")
          }
        }
      }
      if let before { Button("加载更多") { load(before) }.disabled(loading) }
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
