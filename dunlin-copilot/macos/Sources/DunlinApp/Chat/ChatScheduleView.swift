import SwiftUI

private enum ScheduleKind: String, Codable, CaseIterable, Identifiable {
  case after, at, every, daily, weekly, cron

  var id: String { rawValue }
  var label: String {
    switch self {
    case .after: return "延时一次"
    case .at: return "指定时刻"
    case .every: return "固定间隔"
    case .daily: return "每天"
    case .weekly: return "每周"
    case .cron: return "Cron"
    }
  }
}

private struct ScheduleTiming: Decodable {
  let kind: ScheduleKind
  let seconds: Int64?
  let utcMs: Int64?
  let date: String?
  let time: String?
  let timeZone: String?
  let weekdayMask: Int?
  let expression: String?
}

private struct ChatSchedule: Identifiable, Decodable {
  let id: String
  let title: String
  let prompt: String
  let revision: Int64
  let targetMs: Int64
  let timing: ScheduleTiming

  var nextOccurrence: String {
    let target = Date(timeIntervalSince1970: Double(targetMs) / 1000)
    let zone: TimeZone
    let zoneLabel: String
    if let ruleZone = timing.timeZone {
      if let configured = TimeZone(identifier: ruleZone) {
        zone = configured
        zoneLabel = ruleZone
      } else {
        zone = .gmt
        zoneLabel = "UTC（规则时区 \(ruleZone)）"
      }
    } else if timing.utcMs != nil {
      zone = .gmt
      zoneLabel = "UTC"
    } else {
      zone = .current
      zoneLabel = zone.identifier
    }
    let style = Date.FormatStyle(date: .abbreviated, time: .standard, timeZone: zone)
    return "\(target.formatted(style)) \(zoneLabel)"
  }
}

private struct ScheduleCatalogPage: Decodable {
  struct Cursor: Decodable {
    let targetMs: Int64
    let id: String
  }

  let items: [ChatSchedule]
  let next: Cursor?
}

private struct ScheduleDraft {
  let original: ChatSchedule?
  var title = ""
  var prompt = ""
  var kind = ScheduleKind.after
  var seconds = "3600"
  var date = ""
  var time = "09:00:00"
  var timeZone = "UTC"
  var weekdayMask = 1
  var expression = "0 9 * * 1-5"

  init(_ original: ChatSchedule? = nil) {
    self.original = original
    let formatter = DateFormatter()
    formatter.locale = Locale(identifier: "en_US_POSIX")
    formatter.calendar = Calendar(identifier: .gregorian)
    formatter.timeZone = TimeZone(secondsFromGMT: 0)
    formatter.dateFormat = "yyyy-MM-dd"
    date = formatter.string(from: Date().addingTimeInterval(86400))
    guard let original else { return }
    title = original.title
    prompt = original.prompt
    let timing = original.timing
    kind = timing.kind
    if let value = timing.seconds { seconds = String(value) }
    if let value = timing.date { date = value }
    if let value = timing.time { time = value }
    if let value = timing.timeZone { timeZone = value }
    if let value = timing.weekdayMask { weekdayMask = value }
    if let value = timing.expression { expression = value }
    if let ms = timing.utcMs {
      let instant = Date(timeIntervalSince1970: Double(ms) / 1000)
      date = formatter.string(from: instant)
      formatter.dateFormat = "HH:mm:ss.SSS"
      time = formatter.string(from: instant)
      timeZone = "UTC"
    }
  }

  var timing: [String: Any]? {
    var fields: [String: Any] = ["kind": kind.rawValue]
    switch kind {
    case .after, .every:
      guard let count = Int64(seconds), count > 0 else { return nil }
      fields["seconds"] = count
    case .at, .daily, .weekly, .cron:
      fields["timeZone"] = timeZone.trimmingCharacters(in: .whitespacesAndNewlines)
      if kind == .cron {
        fields["expression"] = expression.trimmingCharacters(in: .whitespacesAndNewlines)
      } else {
        let clock = time.trimmingCharacters(in: .whitespacesAndNewlines)
        fields["time"] = clock.count == 5 ? clock + ":00" : clock
      }
      if kind == .at { fields["date"] = date.trimmingCharacters(in: .whitespacesAndNewlines) }
      if kind == .weekly { fields["weekdayMask"] = weekdayMask }
    }
    return fields
  }
}

struct ChatScheduleButton: View {
  var openRequest: UUID? = nil
  private struct Target: Identifiable {
    let id: String
    let epoch: Int64
  }

  @EnvironmentObject private var store: WorkspaceStore
  @State private var presented: Target?

  var body: some View {
    Button("定时任务…") {
      if let chat = store.selected { presented = Target(id: chat, epoch: store.identityEpoch) }
    }
    .buttonStyle(.plain)
    .font(.system(size:16)).fixedSize()
    .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
    .accessibilityIdentifier("schedule.open")
    .sheet(item: $presented) { target in
      ChatSchedulePanel(chat: target.id, epoch: target.epoch).environmentObject(store)
    }
    .onChange(of: openRequest) { _, request in
      if request != nil, let chat = store.selected {
        presented = Target(id: chat, epoch: store.identityEpoch)
      }
    }
  }
}

private struct ChatSchedulePanel: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: String
  let epoch: Int64
  @State private var records: [ChatSchedule] = []
  @State private var pagePath: [ScheduleCatalogPage.Cursor] = []
  @State private var nextPage: ScheduleCatalogPage.Cursor?
  @State private var draft = ScheduleDraft()
  @State private var editing = false
  @State private var cancellation: ChatSchedule?
  @State private var loading = false
  @State private var loaded = false
  @State private var error: String?

  private var available: Bool {
    store.identityEpoch == epoch && store.selected == chat && !store.workspaceTransitioning
      && store.pendingIdentitySwitch == nil
  }

  private var editable: Bool {
    available && (store.canNavigateChats || store.isChatRunning(chat))
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text(editing ? (draft.original == nil ? "新建定时任务" : "修改定时任务") : "定时任务")
        .font(.headline)
      if editing {
        ScheduleForm(draft: $draft).disabled(loading || !editable)
      } else {
        if loaded && records.isEmpty {
          Text("此聊天暂无定时任务。").foregroundStyle(.secondary).frame(maxHeight: .infinity)
        } else {
          List(records) { row in
            HStack {
              VStack(alignment: .leading) {
                Text(row.title)
                Text("\(row.timing.kind.label) · 下次 \(row.nextOccurrence)")
                  .font(.caption).foregroundStyle(.secondary)
              }
              Spacer()
              Button("修改…") { beginEditing(row) }
                .disabled(!editable)
                .accessibilityIdentifier("schedule.edit")
              Button("取消任务…") { cancellation = row }
                .disabled(!editable)
                .accessibilityIdentifier("schedule.cancel")
            }.buttonStyle(.borderless)
          }.disabled(loading || !available)
        }
      }
      if let error { Text(error).foregroundStyle(.red).accessibilityIdentifier("schedule.error") }
      if let changes = store.pendingChatChanges(for: chat), !changes.schedules.isEmpty {
        Text("待处理的定时变更 \(changes.schedules.count) 项").foregroundStyle(.secondary)
          .accessibilityIdentifier("schedule.deferred")
      }
      HStack {
        if store.isChatRunning(chat) {
          Button(store.selectedChatStopping ? "正在停止…" : "停止当前回合") { store.stopChatRun(chat) }
            .disabled(store.selectedChatStopping).accessibilityIdentifier("schedule.stop")
        }
        if !editing {
          Button("新建…") { beginEditing() }
            .accessibilityIdentifier("schedule.new").disabled(!loaded || loading || !editable)
          Button("刷新") { load([]) }.disabled(loading || !available)
          Spacer()
          if !pagePath.isEmpty || nextPage != nil {
            Button("上一页") { load(Array(pagePath.dropLast())) }
              .accessibilityIdentifier("schedule.previousPage")
              .disabled(pagePath.isEmpty || loading || !available)
            Button("下一页") {
              if let nextPage { load(pagePath + [nextPage]) }
            }
            .accessibilityIdentifier("schedule.nextPage")
            .disabled(nextPage == nil || loading || !available)
          }
          if loading { ProgressView().controlSize(.small) }
          SheetDismissButton("关闭", dismiss: dismiss).accessibilityIdentifier("schedule.close")
        } else {
          Button("返回") { editing = false; load(pagePath) }.disabled(loading)
            .accessibilityIdentifier("schedule.back")
          Spacer()
          if loading { ProgressView().controlSize(.small) }
          Button(store.isChatRunning(chat) ? "排队保存" : "保存", action: save).buttonStyle(.borderedProminent)
            .accessibilityIdentifier("schedule.save").disabled(loading || !editable)
        }
      }
    }
    .padding(20)
    .frame(width: 540, height: 430)
    .task { load([]) }
    .onChange(of: store.identityEpoch) { _, _ in dismiss() }
    .onChange(of: store.selected) { _, _ in dismiss() }
    .onChange(of: store.pendingChatChanges(for: chat)?.schedules.count) { _, count in
      if count == nil || count == 0 { if !editing { load(pagePath) } }
    }
    .confirmationDialog("取消定时任务？", isPresented: Binding(
      get: { cancellation != nil }, set: { if !$0 { cancellation = nil } }), presenting: cancellation
    ) { row in
      Button("取消定时任务", role: .destructive) { cancel(row) }
        .accessibilityIdentifier("schedule.confirmCancel")
    } message: { row in Text(row.title) }
  }

  private func load(_ path: [ScheduleCatalogPage.Cursor]) {
    guard available, !loading else { return }
    error = nil
    loading = true
    var request: [String: Any] = ["op": "schedule.listPage", "chat": chat]
    if let after = path.last {
      request["after"] = ["targetMs": after.targetMs, "id": after.id]
    }
    store.readLocalView(request, as: ScheduleCatalogPage.self) { reply in
      guard available else { loading = false; return }
      loading = false
      guard reply.ok, let page = reply.data else { error = scheduleError(reply.error); return }
      if page.items.isEmpty && !path.isEmpty {
        load([])
        return
      }
      records = page.items
      pagePath = path
      nextPage = page.next
      loaded = true
    }
  }

  private func beginEditing(_ row: ChatSchedule? = nil) {
    draft = ScheduleDraft(row)
    error = nil
    editing = true
  }

  private func save() {
    guard let timing = draft.timing else { error = scheduleError("schedule_invalid_timing"); return }
    var request: [String: Any] = ["op": "schedule.create", "chat": chat,
                                   "title": draft.title, "prompt": draft.prompt]
    if let row = draft.original {
      request["op"] = "schedule.update"
      request["id"] = row.id
      request["revision"] = row.revision
      request["targetMs"] = row.targetMs
      if !NSDictionary(dictionary: timing).isEqual(to: ScheduleDraft(row).timing ?? [:]) {
        request["timing"] = timing
      }
    } else {
      request["timing"] = timing
    }
    change(request)
  }

  private func cancel(_ row: ChatSchedule) {
    cancellation = nil
    change(["op": "schedule.delete", "chat": chat, "id": row.id, "revision": row.revision])
  }

  private func change(_ request: [String: Any]) {
    guard editable, !loading else { return }
    if store.isChatRunning(chat) {
      if store.deferChatSchedule(request, chat: chat, epoch: epoch) {
        editing = false
        error = nil
      } else {
        error = "未能排队保存这项定时变更。"
      }
      return
    }
    error = nil
    loading = true
    store.workspaceRequest(request, as: ChatSchedule.self) { reply in
      loading = false
      guard reply.ok else { error = scheduleError(reply.error); return }
      editing = false
      load(request["op"] as? String == "schedule.create" ? [] : pagePath)
    }
  }

  private func scheduleError(_ code: String?) -> String {
    switch code {
    case "schedule_stale", "schedule_not_found": return "任务已更新或取消。请返回并刷新后重试。"
    case "schedule_invalid_request": return "请检查名称和执行内容。"
    case "schedule_invalid_timing": return "时间规则无效。请检查时间、时区或间隔。"
    case "schedule_root_chat_required": return "仅可管理主聊天的定时任务。"
    default: return "无法读取或保存定时任务。请稍后重试。"
    }
  }
}

private struct ScheduleForm: View {
  @Binding var draft: ScheduleDraft

  var body: some View {
    Form {
      TextField("名称", text: $draft.title).accessibilityIdentifier("schedule.title")
      LabeledContent("执行内容") {
        TextEditor(text: $draft.prompt).font(.body).frame(minHeight: 70, maxHeight: 86)
          .accessibilityIdentifier("schedule.prompt")
      }
      Picker("频率", selection: $draft.kind) {
        ForEach(ScheduleKind.allCases) { kind in Text(kind.label).tag(kind) }
      }.accessibilityIdentifier("schedule.kind")
      switch draft.kind {
      case .after, .every:
        TextField("秒数", text: $draft.seconds).accessibilityIdentifier("schedule.seconds")
      case .at, .daily, .weekly, .cron:
        if draft.kind == .at {
          TextField("日期（YYYY-MM-DD）", text: $draft.date).accessibilityIdentifier("schedule.date")
        }
        if draft.kind == .cron {
          TextField("五字段 Cron 表达式", text: $draft.expression).accessibilityIdentifier("schedule.cron")
        } else {
          TextField("时间（HH:mm:ss）", text: $draft.time).accessibilityIdentifier("schedule.time")
        }
        TextField("时区（如 Asia/Shanghai）", text: $draft.timeZone)
          .accessibilityIdentifier("schedule.zone")
        if draft.kind == .weekly {
          LabeledContent("星期") {
            HStack {
              ForEach(Array("一二三四五六日".enumerated()), id: \.offset) { weekday, name in
                let bit = 1 << weekday
                Toggle(String(name), isOn: Binding(get: { draft.weekdayMask & bit != 0 }, set: { on in
                  if on { draft.weekdayMask |= bit } else { draft.weekdayMask &= ~bit }
                })).accessibilityIdentifier("schedule.weekday.\(weekday)")
              }
            }
          }
        }
      }
    }.textFieldStyle(.roundedBorder)
  }
}
