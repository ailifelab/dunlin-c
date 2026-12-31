import SwiftUI

private enum ScheduleKind: String, Codable, CaseIterable, Identifiable {
  case after, at, every, daily, weekly, cron

  var id: String { rawValue }
  var label: String {
    switch self {
    case .after: return appText("chat_schedule.one_time_delay_cb0a31297")
    case .at: return appText("chat_schedule.specified_time_3ad144f12")
    case .every: return appText("chat_schedule.fixed_interval_6c9084f96")
    case .daily: return appText("chat_schedule.chile_eea1694c2")
    case .weekly: return appText("chat_schedule.weekly_92845d3b5")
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
        zoneLabel = appText("chat_schedule.utc_ruled_time_zone_559154778", "\(ruleZone)")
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

private enum ScheduleSection: String, CaseIterable {
  case active, paused, due, history

  var title: String {
    switch self {
    case .active: return appText("interface.active")
    case .paused: return appText("interface.paused")
    case .due: return appText("interface.due")
    case .history: return appText("interface.history")
    }
  }

  func request(chat: String, cursor: ScheduleCursor?) -> [String: Any] {
    var body: [String: Any] = ["chat": chat]
    switch self {
    case .active, .due:
      body["op"] = "schedule.listPage"
      if self == .due { body["dueOnly"] = true }
    case .paused: body["op"] = "schedule.pausedPage"
    case .history: body["op"] = "schedule.history"
    }
    if let cursor { body[self == .history ? "before" : "after"] = cursor.fields }
    return body
  }
}

private enum ScheduleCursor: Decodable {
  case catalog(String, Int64)
  case history(String, Int64, Int64)

  init(from decoder: Decoder) throws {
    struct Keys: Decodable {
      let id: String
      let targetMs, revision, occurrenceMs: Int64?
    }
    let keys = try Keys(from: decoder)
    switch (keys.targetMs, keys.revision, keys.occurrenceMs) {
    case let (target?, nil, nil): self = .catalog(keys.id, target)
    case let (nil, revision?, occurrence?): self = .history(keys.id, revision, occurrence)
    default: throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: appText("chat_schedule.time_job_cursor_invalid_b34052607")))
    }
  }

  var fields: [String: Any] {
    switch self {
    case let .catalog(id, target): return ["id": id, "targetMs": target]
    case let .history(id, revision, occurrence):
      return ["id": id, "revision": revision, "occurrenceMs": occurrence]
    }
  }
}

private struct SchedulePage<Row: Decodable>: Decodable {
  let items: [Row]
  let next: ScheduleCursor?
  let asOfMs: Int64?
}

private struct ScheduleReceipt: Decodable {
  let id, run, state: String
  let revision, occurrenceMs, decisionMs, sourceSequence: Int64

  var key: String { "\(id):\(revision):\(occurrenceMs)" }
  var status: String {
    switch state {
    case "running": return appText("agent_activity.running_1f0eb99b7")
    case "completed": return appText("agent_collaboration.completed_f28461bb4")
    case "failed": return appText("common.failed")
    case "stopped": return appText("grant.stopped_f006455e3")
    case "interrupted": return appText("permission_mode_picker.interrupted_88cf2dc00")
    case "effect_unknown": return appText("chat_schedule.execution_result_unknown_5403a18bf")
    default: return state
    }
  }
}

private extension ChatSchedule {
  func mutation(_ op: String, chat: String) -> [String: Any] {
    // 重复任务推进时版本可能不变，必须同时核对用户看到的触发时间。
    ["op": op, "chat": chat, "id": id, "revision": revision, "targetMs": targetMs]
  }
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
    Button(appText("chat_schedule.time_job_f503121b7")) {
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
  @State private var section = ScheduleSection.active
  @State private var receipts: [ScheduleReceipt] = []
  @State private var asOfMs: Int64?
  @State private var enabling: ChatSchedule?
  @State private var records: [ChatSchedule] = []
  @State private var pagePath: [ScheduleCursor] = []
  @State private var nextPage: ScheduleCursor?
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
      Text(editing ? (draft.original == nil ? appText("chat_schedule.new_time_task_f36aa4aa8") : appText("chat_schedule.modify_timed_job_81c9a2a0d")) : appText("chat_schedule.time_job_3c39e9bde"))
        .font(.headline)
      if editing {
        ScheduleForm(draft: $draft).disabled(loading || !editable)
      } else {
        Picker(appText("chat_schedule.task_list_c5ced4b36"), selection: Binding(get: { section }, set: { choice in
          guard !loading, available, choice != section else { return }
          section = choice
          load([])
        })) {
          ForEach(ScheduleSection.allCases, id: \.self) { Text($0.title).tag($0) }
        }.pickerStyle(.segmented).disabled(loading || !available).accessibilityIdentifier("schedule.section")
        if section == .history {
          List(receipts, id: \.key) { row in
            VStack(alignment: .leading) {
              Text(appText("chat_schedule.plan_determination_8b245937b", "\(row.status)", "\(timestamp(row.occurrenceMs))", "\(timestamp(row.decisionMs))"))
              Text(appText("chat_schedule.version_source_number_b0c1a2c76", "\(row.id)", "\(row.revision)", "\(row.sourceSequence)"))
              Text(appText("chat_schedule.run_5213bca70", "\(row.run)"))
            }.font(.caption).textSelection(.enabled)
          }.overlay { if loaded && receipts.isEmpty { Text(appText("chat_schedule.reply_received_778c37f54")) } }
        } else {
          if let asOfMs { Text(appText("chat_schedule.refreshable_ba728edbe", "\(timestamp(asOfMs))")).font(.caption) }
          if store.isChatRunning(chat) {
            Text(appText("chat_schedule.timed_jobs_suspended_b63771cdf")).font(.caption)
          }
          List(records) { row in
            HStack {
              VStack(alignment: .leading) {
                Text(row.title)
                Text(appText("chat_schedule.plan_fa801b1ef", "\(row.timing.kind.label)", "\(row.nextOccurrence)"))
                  .font(.caption).foregroundStyle(.secondary)
              }
              Spacer()
              if section == .paused {
                Button(appText("chat_schedule.enable_34fcb5013")) { enabling = row }.accessibilityIdentifier("schedule.enable")
                  .disabled(!editable || store.isChatRunning(chat))
              } else {
                Button(appText("chat_schedule.pause_8d12fc0d4")) { toggle(row, enable: false) }.accessibilityIdentifier("schedule.pause")
                  .help(appText("chat_schedule.suspension_follow_up_085953775"))
                  .disabled(!editable || store.isChatRunning(chat))
              }
              Button(appText("chat_schedule.modify_1eff9b7d8")) { beginEditing(row) }
                .disabled(!editable)
                .accessibilityIdentifier("schedule.edit")
              Button(appText("chat_schedule.cancel_task_a728e80e9")) { cancellation = row }
                .disabled(!editable)
                .accessibilityIdentifier("schedule.cancel")
            }.buttonStyle(.borderless)
          }.disabled(loading || !available)
            .overlay { if loaded && records.isEmpty { Text(appText("chat_schedule.there_scheduled_task_226d3b5fd")) } }
        }
      }
      if let error { Text(error).foregroundStyle(.red).accessibilityIdentifier("schedule.error") }
      if let changes = store.pendingChatChanges(for: chat), !changes.schedules.isEmpty {
        Text(appText("chat_schedule.time_changes_processed_ecea6c173", "\(changes.schedules.count)")).foregroundStyle(.secondary)
          .accessibilityIdentifier("schedule.deferred")
      }
      HStack {
        if store.isChatRunning(chat) {
          Button(store.selectedChatStopping ? appText("permission_mode_picker.stopping_8a99be840") : appText("permission_mode_picker.stop_round_510aa7d69")) { store.stopChatRun(chat) }
            .disabled(store.selectedChatStopping).accessibilityIdentifier("schedule.stop")
        }
        if !editing {
          if section == .active {
            Button(appText("chat_schedule.new_0b0f7ee4a")) { beginEditing() }
              .accessibilityIdentifier("schedule.new").disabled(!loaded || loading || !editable)
          }
          Button(appText("common.refresh")) { load([]) }.disabled(loading || !available)
          Spacer()
          if !pagePath.isEmpty || nextPage != nil {
            Button(appText("common.previous")) { load(Array(pagePath.dropLast())) }
              .accessibilityIdentifier("schedule.previousPage")
              .disabled(pagePath.isEmpty || loading || !available)
            Button(appText("common.next")) {
              if let nextPage { load(pagePath + [nextPage]) }
            }
            .accessibilityIdentifier("schedule.nextPage")
            .disabled(nextPage == nil || loading || !available)
          }
          if loading { ProgressView().controlSize(.small) }
          SheetDismissButton(appText("common.close"), dismiss: dismiss).accessibilityIdentifier("schedule.close")
        } else {
          Button(appText("common.back")) { editing = false; load(pagePath) }.disabled(loading)
            .accessibilityIdentifier("schedule.back")
          Spacer()
          if loading { ProgressView().controlSize(.small) }
          Button(store.isChatRunning(chat) ? appText("permission_mode_picker.queue_save_589943100") : appText("common.save"), action: save).buttonStyle(.borderedProminent)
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
    .confirmationDialog(appText("chat_schedule.enable_time_jobs_5f82df659"), isPresented: Binding(
      get: { enabling != nil }, set: { if !$0 { enabling = nil } }), presenting: enabling
    ) { row in
      Button(appText("chat_schedule.confirm_enabled_e08a9527e")) { toggle(row, enable: true) }.accessibilityIdentifier("schedule.confirmEnable")
    } message: { row in
      Text(appText("chat_schedule.expired_tasks_may_performed_2d59c80f8", "\(row.title)", "\(row.nextOccurrence)", "\(row.prompt)"))
    }
    .confirmationDialog(appText("chat_schedule.unscheduled_a29c598fd"), isPresented: Binding(
      get: { cancellation != nil }, set: { if !$0 { cancellation = nil } }), presenting: cancellation
    ) { row in
      Button(appText("chat_schedule.untimed_task_11089ee96"), role: .destructive) { cancel(row) }
        .accessibilityIdentifier("schedule.confirmCancel")
    } message: { row in Text(row.title) }
  }

  private func load(_ path: [ScheduleCursor]) {
    guard available, !loading else { return }
    error = nil
    loading = true
    loaded = false
    records = []
    receipts = []
    asOfMs = nil
    pagePath = []
    nextPage = nil
    let request = section.request(chat: chat, cursor: path.last)
    func fetch<Row: Decodable>(_ type: Row.Type, assign: @escaping ([Row]) -> Void) {
      store.readLocalView(request, as: SchedulePage<Row>.self) { reply in
        loading = false
        guard available else { return }
        guard reply.ok, let page = reply.data else { error = scheduleError(reply.error); return }
        if page.items.isEmpty && !path.isEmpty { load([]); return }
        assign(page.items)
        asOfMs = page.asOfMs
        pagePath = path
        nextPage = page.next
        loaded = true
      }
    }
    if section == .history {
      fetch(ScheduleReceipt.self) { receipts = $0 }
    } else {
      fetch(ChatSchedule.self) { records = $0 }
    }
  }

  private func timestamp(_ ms: Int64) -> String {
    Date(timeIntervalSince1970: Double(ms) / 1000).formatted(date: .abbreviated, time: .standard)
  }

  private func toggle(_ row: ChatSchedule, enable: Bool) {
    guard !store.isChatRunning(chat) else { error = appText("chat_schedule.try_again_after_7173aaecd"); return }
    change(row.mutation(enable ? "schedule.enable" : "schedule.pause", chat: chat))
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
    change(row.mutation("schedule.delete", chat: chat))
  }

  private func change(_ request: [String: Any]) {
    guard editable, !loading else { return }
    if store.isChatRunning(chat) {
      if store.deferChatSchedule(request, chat: chat, epoch: epoch) {
        editing = false
        error = nil
      } else {
        error = appText("chat_schedule.couldnt_queue_schedule_change_e7df19243")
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
    case "schedule_stale", "schedule_not_found": return appText("chat_schedule.task_updated_6d999723d")
    case "schedule_invalid_request": return appText("chat_schedule.check_name_393df77ba")
    case "schedule_invalid_timing": return appText("chat_schedule.time_rule_invalid_733bfdb94")
    case "schedule_root_chat_required": return appText("chat_schedule.only_timed_tasks_primary_e9c10ab06")
    default: return appText("chat_schedule.couldnt_read_save_scheduled_tasks_c0ed486eb")
    }
  }
}

private struct ScheduleForm: View {
  @Binding var draft: ScheduleDraft

  var body: some View {
    Form {
      TextField(appText("chat_schedule.name_d44e9b3d3"), text: $draft.title).accessibilityIdentifier("schedule.title")
      LabeledContent(appText("chat_schedule.implementation_7007f0b16")) {
        TextEditor(text: $draft.prompt).font(.body).frame(minHeight: 70, maxHeight: 86)
          .accessibilityIdentifier("schedule.prompt")
      }
      Picker(appText("chat_schedule.frequency_98cbdc548"), selection: $draft.kind) {
        ForEach(ScheduleKind.allCases) { kind in Text(kind.label).tag(kind) }
      }.accessibilityIdentifier("schedule.kind")
      switch draft.kind {
      case .after, .every:
        TextField(appText("chat_schedule.seconds_7e561b2f0"), text: $draft.seconds).accessibilityIdentifier("schedule.seconds")
      case .at, .daily, .weekly, .cron:
        if draft.kind == .at {
          TextField(appText("chat_schedule.date_yyyy_mm_dd_864ed603c"), text: $draft.date).accessibilityIdentifier("schedule.date")
        }
        if draft.kind == .cron {
          TextField(appText("chat_schedule.five_fields_cron_expression_7ff765eb7"), text: $draft.expression).accessibilityIdentifier("schedule.cron")
        } else {
          TextField(appText("chat_schedule.time_hh_mm_ss_b61a45c0d"), text: $draft.time).accessibilityIdentifier("schedule.time")
        }
        TextField(appText("chat_schedule.time_zone_asia_shanghai_f2d997d99"), text: $draft.timeZone)
          .accessibilityIdentifier("schedule.zone")
        if draft.kind == .weekly {
          LabeledContent(appText("chat_schedule.weeks_c398134d7")) {
            HStack {
              ForEach(Array(appText("chat_schedule.one_two_three_four_five_80caf9b17").enumerated()), id: \.offset) { weekday, name in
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
