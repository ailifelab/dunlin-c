import AppKit
import CDesktop
import Combine
import SwiftUI

struct TrajectoryUsage: Decodable {
  let inputTokens: Int64?
  let outputTokens: Int64?
  let totalTokens: Int64?
  let partial: Bool

  var title: String {
    let label = partial ? appText("trajectory.recorded_usage_9e63c63db") : appText("trajectory.token_usage_c3350517b")
    guard let totalTokens else { return label }
    return "\(label) \(totalTokens.formatted()) Token"
  }

  var breakdown: String? {
    var counts: [String] = []
    if let inputTokens { counts.append(appText("trajectory.enter_d144654fa", "\(inputTokens.formatted())")) }
    if let outputTokens { counts.append(appText("trajectory.output_7732c6d72", "\(outputTokens.formatted())")) }
    return counts.isEmpty ? nil : counts.joined(separator: " · ")
  }
}
struct TrajectorySegment: Decodable, Identifiable {
  let cursor: Int64
  let id: String
  let run: String
  let model: String
  let `protocol`: String
  let started: Int64
  let duration: Int64?
  let firstText: Int64?
  let sourceStart: Int64
  let sourceEnd: Int64?
  let status: String
  let partial: Bool
  let usage: TrajectoryUsage?
}
struct TrajectoryEvent: Decodable, Identifiable {
  let id: Int64
  let kind: String
  let ms: Int64
  let attempt: Int
  let body: JSONValue
  let partial: Bool
  var workflowActivity: [String] { workflowActivityLabels(in: body) }
  var title: String {
    switch kind {
    case "turn.start": return appText("trajectory.rounds_begin_e8ffbc807")
    case "turn.end": return appText("trajectory.round_back_cd844be86")
    case "model.request": return appText("trajectory.model_request_enter_42bc41912")
    case "model.response": return appText("trajectory.model_response_output_1cd212a9c")
    case "model.metrics": return appText("trajectory.model_usage_versus_time_consum_8d239f605")
    case "model.visible_text": return appText("trajectory.fluid_visible_text_23dbf03a8")
    case "model.first_visible_text": return appText("trajectory.first_paragraph_request_29663f8eb")
    case "model.request.end": return appText("trajectory.proposal_closed_2b1191831")
    case "model.proposal_retry", "tool.required_retry": return appText("trajectory.proposal_adopted_762a68f80")
    case "model.progress": return appText("trajectory.waiting_model_response_a304ae4ae")
    case "agent.workflow.progress": return workflowActivity.last ?? appText("trajectory.workflow_progress_cb4c845b0")
    case "approval.request": return appText("trajectory.check_tool_permissions_5c89166ef")
    case "approval.model": return appText("trajectory.model_evaluation_process_6b60135b8")
    case "approval.model.end": return appText("trajectory.model_evaluation_over_edecbfc9d")
    case "approval.manual": return appText("trajectory.waiting_confirmation_e47bea01c")
    case "approval.readonly": return appText("trajectory.automatically_release_verifyed_5fdc61d5f")
    case "approval.envelope": return appText("trajectory.basis_authorization_7f8a625f5")
    case "approval.decision":
      let outcome = fields["committed"]?.formatted == "false" ? appText("trajectory.submitted_8032af4a5") :
        fields["interrupted"]?.formatted == "true" ? appText("permission_mode_picker.interrupted_88cf2dc00") :
        fields["allowed"]?.formatted == "true" ? appText("trajectory.released_78de59f65") : appText("grant_cancellation.rejected_f098218a3")
      let via: String?
      if case .string(let value)? = fields["via"] { via = value } else { via = nil }
      switch via {
      case "host_policy": return appText("trajectory.automatically_release_workspac_7cfef942a") + outcome
      case "full_access": return appText("trajectory.automatically_release_full_acc_031963293") + outcome
      case "model_review": return appText("trajectory.model_evaluation_c1fc43e87") + outcome
      case "manual": return appText("trajectory.manual_confirmation_61631608b") + outcome
      case "turn_class": return appText("trajectory.re_approve_same_approval_58f07ddf3") + outcome
      default: return appText("trajectory.delegation_authority_77802278d") + outcome
      }
    case "tool.pre_execute": return appText("trajectory.check_pass_before_tool_f8b9f05e7")
    case "tool.start": return appText("trajectory.start_call_tool_725614180")
    case "tool.post_execute": return appText("trajectory.tool_returned_submitted_96bb2a199")
    case "tool.finalized": return appText("trajectory.results_tool_574384f54")
    case "tool.result": return appText("trajectory.notification_tool_results_86094aac2")
    case "tool.outcome_unknown": return appText("trajectory.external_effects_unknown_305450f63")
    case "source.committed": return appText("trajectory.chat_text_saved_9a7240e7b")
    case "context.compacting": return appText("trajectory.compressing_context_97ac80033")
    case "context.model.request": return appText("trajectory.summary_model_request_input_dcac2bff6")
    case "context.model.response": return appText("trajectory.summary_model_response_output_b7caca8dd")
    case "context.model.metrics": return appText("trajectory.summary_model_usage_53e075551")
    case "context.model.end": return appText("trajectory.summary_request_closed_a1b4e63e8")
    case "context.summary.grounding":
      let kept = fields["kept"]?.formatted ?? "0"
      let dropped = fields["dropped"]?.formatted ?? "0"
      return appText("trajectory.summary_check_original_languag_8fa4f935d", "\(kept)", "\(dropped)")
    case "context.compacted": return appText("trajectory.context_applied_dd0dd27d2")
    case "knowledge.context": return appText("trajectory.knowledge_reference_selected_007ac6247")
    case "admission.result": return appText("trajectory.round_access_results_85d3aada7")
    case "file.operation.request": return appText("trajectory.user_confirm_file_back_db88cf19c")
    case "file.operation.result": return appText("trajectory.file_back_result_9efb92194")
    case "file.operation.rejected": return appText("trajectory.document_exit_check_failed_db1d1a44a")
    case "recovery.abandoned": return appText("trajectory.user_ends_round_866c4635b")
    default: return kind
    }
  }
  var color: Color {
    if kind.contains("unknown") || kind.contains("error") || kind.contains("retry") {
      return .orange
    }
    if kind.hasPrefix("approval") { return .purple }
    if kind.hasPrefix("tool") { return .green }
    if kind.hasPrefix("context") { return .teal }
    return .accentColor
  }
  var fields: [String: JSONValue] {
    if case .object(let value) = body { return value }
    return [:]
  }
  var sourceSequence: Int? {
    if case .integer(let n) = fields["sequence"] { return Int(n) }
    return nil
  }
}
struct TrajectoryPage<Item: Decodable>: Decodable {
  let items: [Item]
  let more: Bool
  let nextCursor: Int64
}
private enum TrajectoryLoad {
  case reset, older, live
}

private struct TrajectoryWindow<Item: Decodable & Identifiable> {
  var items: [Item] = []
  var cursor: Int64 = 0
  var more = false
  var hasLoadedOlder = false
  var request: UUID?
  var requestLoad: TrajectoryLoad?
  var refreshQueued = false

  mutating func begin(_ load: TrajectoryLoad) -> UUID? {
    if load == .live, request != nil {
      refreshQueued = true
      return nil
    }
    if load == .older {
      guard more, cursor > 0, request == nil || requestLoad == .live else { return nil }
      if requestLoad == .live { refreshQueued = true }
    }
    if load == .reset { refreshQueued = false }
    let token = UUID()
    request = token
    requestLoad = load
    return token
  }

  mutating func finish() -> Bool {
    request = nil
    requestLoad = nil
    let queued = refreshQueued
    refreshQueued = false
    return queued
  }

  mutating func accept(
    _ page: TrajectoryPage<Item>, load: TrajectoryLoad, key: KeyPath<Item, Int64>
  ) {
    if load == .older {
      let existing = Set(items.map(\.id))
      items += page.items.filter { !existing.contains($0.id) }
      hasLoadedOlder = true
      more = page.more
      if page.nextCursor > 0 { cursor = page.nextCursor }
    } else if load == .live, page.more, cursor > 0, page.nextCursor > cursor {
      let fresh = Set(page.items.map(\.id))
      items = page.items + items.filter { $0[keyPath: key] < page.nextCursor && !fresh.contains($0.id) }
    } else {
      items = page.items
      cursor = page.nextCursor
      more = page.more
      if load == .reset { hasLoadedOlder = false }
    }
  }
}

struct TrajectoryStatus: Decodable {
  let available: Bool
  let enabled: Bool?
  let capture: Bool?
  let quota: Int64?
  let payloadBytes: Int64?
  let segments: Int64?
}
private struct TraceInterval: Identifiable {
  let id: Int64
  let title: String
  let start: Int64
  var end: Int64?
  let color: Color
}
private struct TraceIntervalBar: View {
  let phase: TraceInterval
  let scale: Int64
  var body: some View {
    GeometryReader { geometry in
      let left: CGFloat = CGFloat(phase.start) / CGFloat(scale) * geometry.size.width
      let width: CGFloat =
        phase.end.map {
          max(
            CGFloat(2),
            CGFloat(max(Int64(0), $0 - phase.start)) / CGFloat(scale) * geometry.size.width)
        } ?? CGFloat(3)
      let clipped: CGFloat = min(width, max(CGFloat(3), geometry.size.width - left))
      let offset: CGFloat = min(left, geometry.size.width - 3)
      let opacity: Double = phase.end == nil ? 0.4 : 0.8
      ZStack(alignment: .leading) {
        Capsule().fill(Color.primary.opacity(0.04))
        Capsule().fill(phase.color.opacity(opacity)).frame(width: clipped).offset(x: offset)
      }
    }
  }
}
extension WorkspaceStore {
  func readTurnView<T: Decodable>(
    _ op: String, chat: String, through: Int?, request: ReferenceWritableKeyPath<WorkspaceStore, UUID>,
    as: T.Type, completion: @escaping (WorkspaceReply<T>) -> Void
  ) {
    let id = UUID(), stamp = chatStreamRunID
    self[keyPath: request] = id
    var query: [String: Any] = ["op": op, "chat": chat]
    if let through { query["through"] = through }
    readLocalView(query, as: T.self) { reply in
      guard self.selected == chat, self[keyPath: request] == id,
        self.chatStreamRunID == stamp else { return }
      completion(reply)
    }
  }
  func readLocalView<T: Decodable>(
    _ body: [String: Any], as: T.Type, completion: @escaping (WorkspaceReply<T>) -> Void
  ) {
    guard let data = try? JSONSerialization.data(withJSONObject: body),
      let raw = String(data: data, encoding: .utf8)
    else { return }
    let path = directory.path
    let principal = currentIdentity?.id ?? ""
    let epoch = identityEpoch
    let read = DispatchWorkItem {
      let result =
        self.decode(dc_read_identity_view(path, principal, raw), as: WorkspaceReply<T>.self)
        ?? WorkspaceReply(ok: false, error: appText("trajectory.local_records_readable_569f55131"), data: nil)
      DispatchQueue.main.async { if self.identityEpoch == epoch { completion(result) } }
    }
    if body["op"] as? String == "permissions.shell.get" {
      scheduleShellRead(read)
    } else {
      DispatchQueue.global(qos: .utility).async(execute: read)
    }
  }
}
private func traceStatus(_ value: String) -> String {
  switch value {
  case "recording": return appText("agent_activity.running_1f0eb99b7")
  case "completed": return appText("agent_collaboration.completed_f28461bb4")
  case "interrupted": return appText("trajectory.process_interrupted_4c67dc5ae")
  case "unknown": return appText("tool_records.effect_unknown_f7ddf906e")
  case "abandoned_unknown": return appText("trajectory.over_working_8967f071a")
  case "abandoned": return appText("trajectory.ended_user_dfc982cb1")
  case "cancelled": return appText("grant.stopped_f006455e3")
  case "denied": return appText("tool_records.call_blocked_092a2c5c2")
  case "failed": return appText("common.failed")
  case "budget": return appText("trajectory.budget_exhausted_bcc889a92")
  case "timeout": return appText("trajectory.timeout_e512cf016")
  case "busy": return appText("trajectory.access_denied_c520940ed")
  default: return value
  }
}
private func milliseconds(_ value: Int64) -> String {
  value < 1000 ? "\(value) ms" : String(format: "%.2f s", Double(value) / 1000)
}
private func trajectoryError(_ value: String?) -> String {
  switch value {
  case "trace_cache_unavailable": return appText("trajectory.track_cache_available_a9dddc5e6")
  case "chat_not_found": return appText("trajectory.get_message_7a5e26de0")
  case "trace_not_found": return appText("trajectory.trajectory_cleared_2b0f663a2")
  case "trace_storage_error": return appText("trajectory.track_cache_complete_1e2c3d5b8")
  case "invalid_trace_query", "invalid_trace_settings": return appText("trajectory.track_query_quota_parameter_7e09706b9")
  default: return value ?? appText("trajectory.track_operation_completed_c810db3e0")
  }
}

struct TrajectoryView: View {
  var initialChat = ""
  var embedded = false
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var chat = ""
  @State private var segmentWindow = TrajectoryWindow<TrajectorySegment>()
  @State private var segmentID: String?
  @State private var eventWindow = TrajectoryWindow<TrajectoryEvent>()
  @State private var selectedEvent: Int64?
  @State private var kind = ""
  @State private var query = ""
  @State private var submittedQuery = ""
  @State private var error = ""
  @State private var exportValue: TraceExport?
  @State private var exportRequest = UUID()
  private let tick = Timer.publish(every: 1.5, on: .main, in: .common).autoconnect()
  private var segments: [TrajectorySegment] { segmentWindow.items }
  private var events: [TrajectoryEvent] { eventWindow.items }
  private var segment: TrajectorySegment? { segments.first { $0.id == segmentID } }
  private var detail: TrajectoryEvent? { events.first { $0.id == selectedEvent } }
  private var intervals: [TraceInterval] {
    var result: [TraceInterval] = []
    var active: [String: Int] = [:]
    for e in events.sorted(by: { $0.id < $1.id }) {
      let isModel = e.kind == "model.request" || e.kind == "context.model.request"
      let isApproval = e.kind == "approval.manual" || e.kind == "approval.model"
      let isTool = e.kind == "tool.start"
      let isEnd =
        e.kind == "model.request.end" || e.kind == "context.model.end"
        || e.kind == "approval.decision" || e.kind == "approval.model.end" || e.kind == "tool.finalized"
        || e.kind == "tool.outcome_unknown"
      var key = ""
      if isModel || e.kind == "model.request.end" || e.kind == "context.model.end" {
        key = "model:\(e.attempt)"
      } else if isApproval || e.kind == "approval.decision" || e.kind == "approval.model.end" {
        key = (e.kind == "approval.model" || e.kind == "approval.model.end" ? "review:" : "approval:")
          + (e.fields["grant"]?.formatted ?? "")
      } else if isTool || e.kind == "tool.finalized" || e.kind == "tool.outcome_unknown" {
        key = "tool:" + e.body.formatted
      }
      if isModel || isApproval || isTool {
        active[key] = result.count
        result.append(
          TraceInterval(
            id: e.id, title: isModel ? appText("trajectory.model_636e3deff", "\(e.attempt)") : isApproval ? e.title : appText("trajectory.tool_submission_e324f282a"),
            start: e.ms, end: nil, color: e.color))
      } else if isEnd, let i = active.removeValue(forKey: key) {
        result[i].end = e.ms
      }
    }
    return result
  }
  var body: some View {
    VStack(spacing: 0) {
      HStack(spacing: 16) {
        VStack(alignment: .leading, spacing: 5) {
          Text(appText("settings.activity")).font(.title2.weight(.semibold))
          Text(store.selectedChat?.title ?? appText("common.chat")).font(.callout).foregroundStyle(.secondary)
        }
        Spacer()
        if store.busy {
          ProgressView().controlSize(.small)
          Text(appText("trajectory.real_time_observation_a26f20d53")).font(.caption).foregroundStyle(.secondary)
        }
        if store.trajectoryRunFocus != nil {
          Button(appText("trajectory.show_all_rounds_5402ca952")) {
            store.trajectoryRunFocus = nil
            store.trajectoryCallFocus = nil
            query = ""
            resetWindows()
            reloadSegments()
          }
        }
        Button {
          reloadSegments()
        } label: {
          Label(appText("common.refresh"), systemImage: "arrow.clockwise")
        }.accessibilityIdentifier("trajectory.refresh")
        Button(appText("trajectory.export_summary_ce6b06a28")) { export(summaryOnly: true) }.disabled(segmentID == nil).accessibilityIdentifier(
          "trajectory.export")
        Menu {
          Button(appText("trajectory.export_desensitization_details_5754f8a7f")) { export(summaryOnly: false) }.disabled(segmentID == nil)
            .accessibilityIdentifier("trajectory.export.details")
          Divider()
          Button(appText("trajectory.clear_chat_track_5a97b1af0"), role: .destructive) { clear() }.disabled(store.busy)
        } label: {
          Image(systemName: "ellipsis")
        }.accessibilityLabel(appText("trajectory.trail_operations_6f00152e1")).menuIndicator(.hidden).help(appText("trajectory.trail_operations_6f00152e1"))
        if !embedded { SheetDismissButton(appText("common.done"), dismiss: dismiss).keyboardShortcut(.cancelAction) }
      }.padding(24)
      Divider()
      HSplitView {
        VStack(alignment: .leading, spacing: 0) {
          Text(appText("trajectory.rounds_restore_records_66857f8ec")).font(.headline).padding(16)
          List(selection: $segmentID) {
            ForEach(segments) { s in
              VStack(alignment: .leading, spacing: 6) {
                HStack {
                  Text(s.model).fontWeight(.medium).lineLimit(1)
                  Spacer()
                  if s.partial {
                    Image(systemName: "exclamationmark.circle").foregroundStyle(.orange).help(
                      appText("trajectory.there_omission_interruption_83aba5aba"))
                  }
                }
                HStack {
                  Text(traceStatus(s.status))
                  Spacer()
                  if let duration = s.duration { Text(milliseconds(duration)) }
                }.font(.caption).foregroundStyle(.secondary)
                if let usage = s.usage {
                  Text(usage.totalTokens == nil ? usage.breakdown ?? usage.title : usage.title)
                    .font(.caption.monospacedDigit()).foregroundStyle(.secondary).lineLimit(1)
                    .accessibilityIdentifier("trajectory.segment-usage.\(s.id)")
                }
                Text(
                  Date(timeIntervalSince1970: Double(s.started) / 1000),
                  format: .dateTime.month().day().hour().minute().second()
                ).font(.caption2).foregroundStyle(.secondary)
                Text(appText("trajectory.round_fe7bc1911", "\(s.run.prefix(8))", "\(s.protocol)")).font(.caption2.monospaced())
                  .foregroundStyle(.tertiary)
              }.padding(.vertical, 7).tag(s.id)
            }
          }.listStyle(.sidebar).accessibilityIdentifier("trajectory.segments")
          if segmentWindow.more {
            Button(appText("trajectory.early_rounds_1c32b86d7")) { reloadSegments(.older) }.padding(12)
          }
          if segments.isEmpty {
            Text(appText("trajectory.chat_does_yet_7245266bb")).font(.caption).foregroundStyle(.secondary).padding(
              16)
          }
        }.frame(minWidth: 220, idealWidth: 245, maxWidth: 300).background(.regularMaterial)
        VStack(alignment: .leading, spacing: 14) {
          if let segment {
            HStack {
              Text(traceStatus(segment.status)).font(.headline)
              Spacer()
              if let first = segment.firstText {
                Text(appText("trajectory.after_starting_received_first__5f5737887", "\(milliseconds(first))")).font(.caption).foregroundStyle(.secondary)
              }
            }
            if let usage = segment.usage {
              VStack(alignment: .leading, spacing: 4) {
                Text(usage.title).font(.callout.weight(.medium)).monospacedDigit()
                if let counts = usage.breakdown {
                  Text(counts).font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                }
                if usage.partial {
                  Text(appText("trajectory.usage_may_c8c60f0aa")).font(.caption).foregroundStyle(.secondary)
                }
              }.accessibilityElement(children: .combine).accessibilityIdentifier("trajectory.usage")
            } else {
              Text(appText("trajectory.available_token_ba30646dc")).font(.caption).foregroundStyle(.secondary)
                .accessibilityIdentifier("trajectory.usage")
            }
            if segment.partial {
              Label(appText("trajectory.there_gap_381cd10d0"), systemImage: "exclamationmark.triangle").font(.caption)
                .foregroundStyle(.orange)
            }
            Text(appText("trajectory.model_response_ends_tool_resul_0db9f412d")).font(.caption).foregroundStyle(.secondary)
            if !intervals.isEmpty { timeline }
            HStack {
              Picker(appText("trajectory.events_c560201b3"), selection: $kind) {
                Text(appText("trajectory.all_5c55a6793")).tag("")
                Text(appText("settings.models")).tag("model.")
                Text(appText("tool_records.tools_5ca6730d4")).tag("tool.")
                Text(appText("trajectory.workstream_c71d0bca4")).tag("agent.workflow.progress")
                Text(appText("trajectory.authorization_6cf2531ab")).tag("approval.")
                Text(appText("trajectory.context_6fc38ef36")).tag("context.")
                Text(appText("trajectory.file_back_93f076106")).tag("file.")
                Text(appText("trajectory.original_354b28c85")).tag("source.")
              }.labelsHidden().frame(width: 120)
              TextField(appText("trajectory.search_trajectory_content_4fc92e174"), text: $query).textFieldStyle(.roundedBorder).onSubmit {
                reloadEvents()
              }.accessibilityIdentifier("trajectory.search")
              Button(appText("tool_records.find_3003318e7")) { reloadEvents() }
            }
            ScrollViewReader { proxy in
              ScrollView {
                LazyVStack(alignment: .leading, spacing: 2) {
                  if eventWindow.more {
                    Button(appText("trajectory.load_earlier_events_661c9ca76")) { reloadEvents(.older) }.frame(maxWidth: .infinity)
                      .padding(8)
                  }
                  ForEach(events.sorted { $0.id < $1.id }) { e in
                    Button {
                      selectedEvent = e.id
                    } label: {
                      HStack(alignment: .top, spacing: 12) {
                        VStack(spacing: 5) {
                          Circle().fill(e.color).frame(width: 8, height: 8)
                          Rectangle().fill(e.color.opacity(0.18)).frame(width: 1, height: 29)
                        }.padding(.top, 5)
                        VStack(alignment: .leading, spacing: 5) {
                          Text(e.title).font(.callout.weight(.medium))
                          HStack {
                            Text("+" + milliseconds(e.ms))
                            if e.attempt > 0 { Text(appText("trajectory.try_3089ab61d", "\(e.attempt)")) }
                            if e.partial { Text(appText("trajectory.partial_records_3442356d6")).foregroundStyle(.orange) }
                          }.font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                        if e.kind == "model.metrics" || e.kind == "context.model.metrics" {
                          Image(systemName: "chart.bar.xaxis").foregroundStyle(.secondary)
                        }
                      }.padding(10).frame(maxWidth: .infinity, alignment: .leading).background(
                        selectedEvent == e.id ? Color.accentColor.opacity(0.10) : .clear,
                        in: RoundedRectangle(cornerRadius: 8))
                    }.buttonStyle(.plain).id(e.id).accessibilityIdentifier(
                      "trajectory.event.\(e.id)")
                  }
                }
              }.onChange(of: events.first?.id) { _, value in
                if let value, selectedEvent == nil, !eventWindow.hasLoadedOlder {
                  proxy.scrollTo(value, anchor: .bottom)
                }
              }
            }
          } else {
            ContentUnavailableView(
              appText("trajectory.select_round_9ffa75e5a"), systemImage: "point.3.connected.trianglepath.dotted",
              description: Text(appText("trajectory.view_sequence_model_57fb4310d")))
          }
        }.padding(20).frame(minWidth: 380, idealWidth: 470)
        inspector.frame(minWidth: 280, idealWidth: 340, maxWidth: 440)
      }
      if !error.isEmpty {
        Text(error).foregroundStyle(.orange).font(.callout).textSelection(.enabled).padding(14)
          .frame(maxWidth: .infinity, alignment: .leading)
      }
    }.frame(width: embedded ? nil : 1150, height: embedded ? nil : 780).onAppear {
      chat = initialChat.isEmpty ? (store.selected ?? ""):initialChat
      if let call = store.trajectoryCallFocus { query = call }
      reloadSegments()
    }
    .onChange(of: segmentID) { _, _ in reloadEvents() }
    .onChange(of: kind) { _, _ in reloadEvents() }
    .onChange(of: store.identityEpoch) { _, _ in
      resetWindows()
      if embedded { reloadSegments() } else { dismiss() }
    }
    .onChange(of: store.selected) { _, value in
      let next = initialChat.isEmpty ? (value ?? "") : initialChat
      guard chat != next else { return }
      chat = next
      resetWindows()
      reloadSegments()
    }
    .onChange(of: store.busy) { _, busy in
      if !busy { reloadSegments(.live) }
    }
    .onReceive(tick) { _ in if store.busy { reloadSegments(.live) } }
    .sheet(item: $exportValue) { TraceExportView(value: $0) }
  }
  private var inspector: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(appText("trajectory.event_details_c039ca857")).font(.headline)
      if let detail {
        Text(detail.title).font(.callout.weight(.medium))
        LabeledContent(appText("trajectory.start_operation_373b428e0"), value: milliseconds(detail.ms)).font(.caption)
        if detail.attempt > 0 { LabeledContent(appText("trajectory.model_try_55dc2bfe2"), value: "\(detail.attempt)").font(.caption) }
        if detail.kind.contains("metrics") {
          Text(appText("trajectory.time_consuming_contains_reques_ed6812958")).font(.caption)
            .foregroundStyle(.secondary)
        }
        if let sequence = detail.sourceSequence, let content = detail.fields["content"],
          case .string = content
        {
          Button(appText("trajectory.positioning_chat_original_ab69583d4", "\(sequence+1)")) {
            store.jumpToToolSource(sequence)
            if !embedded { dismiss() }
          }.accessibilityIdentifier("trajectory.source")
        }
        ScrollView {
          if detail.kind == "agent.workflow.progress" {
            let labels = detail.workflowActivity
            Text(labels.isEmpty ? appText("trajectory.event_stage_837f517c2") : labels.joined(separator: "\n"))
              .frame(maxWidth: .infinity, alignment: .leading)
          } else {
            Text(detail.body.formatted).font(.system(.caption, design: .monospaced)).textSelection(
              .enabled
            ).frame(maxWidth: .infinity, alignment: .leading)
          }
        }
        if detail.partial { Text(appText("trajectory.details_omitted_because_1e689005e")).font(.caption).foregroundStyle(.orange) }
      } else {
        Text(appText("trajectory.select_event_see_d8c4798f7")).font(.callout).foregroundStyle(.secondary)
        Spacer()
      }
    }.padding(20).background(Color(nsColor: .controlBackgroundColor))
  }
  private var timeline: some View {
    let scale = max(1, segment?.duration ?? events.map(\.ms).max() ?? 1)
    return VStack(alignment: .leading, spacing: 7) {
      HStack {
        Text(appText("trajectory.sequence_events_loaded_89f069d19")).font(.caption.weight(.medium))
        Spacer()
        Text(milliseconds(scale)).font(.caption.monospacedDigit()).foregroundStyle(.secondary)
      }
      ScrollView(.vertical) {
        VStack(spacing: 7) {
          ForEach(intervals) { phase in
            HStack(spacing: 10) {
              Text(phase.title).font(.caption).frame(width: 68, alignment: .leading)
              TraceIntervalBar(phase: phase, scale: scale).frame(height: 9).help(
                phase.end.map { milliseconds($0 - phase.start) } ?? appText("trajectory.end_record_694e3f2b9"))
              Text(phase.end.map { milliseconds($0 - phase.start) } ?? appText("trajectory.end_showed_bbe8d70bb")).font(
                .caption2.monospacedDigit()
              ).foregroundStyle(.secondary).frame(width: 57, alignment: .trailing)
            }
          }
        }
      }.frame(maxHeight: 100)
    }.padding(12).background(Color.primary.opacity(0.025), in: RoundedRectangle(cornerRadius: 10))
  }
  private func resetWindows() {
    segmentWindow = .init()
    eventWindow = .init()
    segmentID = nil
    selectedEvent = nil
    error = ""
    exportRequest = UUID()
    exportValue = nil
  }

  private func readWindow<Item: Decodable>(
    _ body: [String: Any], before: Int64, through newestLoaded: Int64?,
    current: @escaping () -> Bool, completion: @escaping (WorkspaceReply<TrajectoryPage<Item>>) -> Void
  ) {
    func read(_ cursor: Int64, accumulated: [Item]) {
      var request = body
      if cursor > 0 { request["before"] = cursor }
      store.readLocalView(request, as: TrajectoryPage<Item>.self) { reply in
        guard current() else { return }
        guard let page = reply.data, reply.ok else { completion(reply); return }
        let items = accumulated + page.items
        // A busy turn can append more than one page between ticks. Join the
        // refreshed head to the loaded window before committing either.
        if let newestLoaded, page.more, page.nextCursor > newestLoaded {
          read(page.nextCursor, accumulated: items)
        } else {
          completion(WorkspaceReply(ok: true, error: nil, data: TrajectoryPage(
            items: items, more: page.more, nextCursor: page.nextCursor)))
        }
      }
    }
    read(before, accumulated: [])
  }

  private func reloadSegments(_ load: TrajectoryLoad = .reset) {
    guard !chat.isEmpty, let token = segmentWindow.begin(load) else { return }
    var body: [String: Any] = ["op": "trace.segments", "chat": chat]
    if let run = store.trajectoryRunFocus { body["run"] = run }
    readWindow(body, before: load == .older ? segmentWindow.cursor : 0,
      through: load == .live ? segments.first?.cursor : nil,
      current: { segmentWindow.request == token }
    ) { (reply: WorkspaceReply<TrajectoryPage<TrajectorySegment>>) in
      let queued = segmentWindow.finish()
      if let page = reply.data, reply.ok {
        segmentWindow.accept(page, load: load, key: \.cursor)
        error = ""
        if !segments.contains(where: { $0.id == segmentID }) {
          segmentID =
            segments.first(where: { $0.run == store.trajectoryRunFocus })?.id ?? segments.first?.id
        } else if load == .live {
          reloadEvents(.live)
        } else if load == .reset {
          reloadEvents()
        }
      } else {
        error = trajectoryError(reply.error)
      }
      if queued { reloadSegments(.live) }
    }
  }

  private func reloadEvents(_ load: TrajectoryLoad = .reset) {
    if load == .reset {
      eventWindow = .init()
      selectedEvent = nil
      submittedQuery = query
    }
    guard let segmentID, let token = eventWindow.begin(load) else { return }
    let body: [String: Any] = [
      "op": "trace.events", "chat": chat, "segment": segmentID, "kind": kind, "query": submittedQuery,
    ]
    readWindow(body, before: load == .older ? eventWindow.cursor : 0,
      through: load == .live ? events.first?.id : nil,
      current: { eventWindow.request == token && self.segmentID == segmentID }
    ) { (reply: WorkspaceReply<TrajectoryPage<TrajectoryEvent>>) in
      let queued = eventWindow.finish()
      if let page = reply.data, reply.ok {
        eventWindow.accept(page, load: load, key: \.id)
        if !events.contains(where: { $0.id == selectedEvent }) { selectedEvent = nil }
        error = ""
      } else {
        if reply.error == "trace_not_found" {
          eventWindow = .init()
          selectedEvent = nil
          segmentWindow.items.removeAll { $0.id == segmentID }
          self.segmentID = segments.first?.id
          return
        }
        error = trajectoryError(reply.error)
      }
      if queued { reloadEvents(.live) }
    }
  }

  private func export(summaryOnly: Bool) {
    guard let segmentID else { return }
    let requestChat = chat
    let request = UUID()
    exportRequest = request
    store.readLocalView(
      ["op": "trace.export", "chat": requestChat, "segment": segmentID, "summaryOnly": summaryOnly],
      as: JSONValue.self
    ) { r in
      guard exportRequest == request, chat == requestChat, self.segmentID == segmentID else { return }
      if let value = r.data, r.ok {
        // 旧版读取服务可能忽略摘要选项，不能把正文当作安全摘要展示。
        if summaryOnly {
          guard case .object(let fields) = value, case .bool(false)? = fields["payloadsIncluded"] else {
            error = appText("trajectory.unable_generate_textless_traje_989169116")
            return
          }
        }
        exportValue = TraceExport(text: value.formatted, summaryOnly: summaryOnly)
      } else {
        error = trajectoryError(r.error)
      }
    }
  }
  private func clear() {
    let alert = NSAlert()
    alert.messageText = appText("trajectory.clear_running_track_2c260ecd3")
    alert.informativeText = appText("trajectory.completed_track_segment_863cfa6d6")
    alert.addButton(withTitle: appText("trajectory.clear_track_214bf6825"))
    alert.addButton(withTitle: appText("common.cancel"))
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    guard alert.runModal() == .alertFirstButtonReturn else { return }
    let requestChat = chat
    store.workspaceRequest(["op": "trace.clear", "chat": requestChat], as: NoData.self) { r in
      guard chat == requestChat else { return }
      if r.ok {
        resetWindows()
        reloadSegments()
      } else {
        error = trajectoryError(r.error)
      }
    }
  }
}
struct TraceExport: Identifiable {
  let id = UUID()
  let text: String
  var summaryOnly = false
}
struct TraceExportView: View {
  let value: TraceExport
  @Environment(\.dismiss) private var dismiss
  @State private var error = ""
  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(appText("trajectory.export_track_preview_58add01ae")).font(.title2.weight(.semibold))
      Text(value.summaryOnly
        ? appText("trajectory.summary_contains_only_cf98f7c30")
        : appText("trajectory.model_key_structured_a165d1421")).font(.callout)
        .foregroundStyle(.secondary)
      ScrollView {
        Text(value.text).font(.system(.callout, design: .monospaced)).textSelection(.enabled).frame(
          maxWidth: .infinity, alignment: .leading)
      }
      HStack {
        Text(error).foregroundStyle(.red)
        Spacer()
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss)
        Button(appText("trajectory.save_json_3660d71ac")) { save() }.buttonStyle(.borderedProminent)
      }
    }.padding(28).frame(width: 820, height: 650)
  }
  private func save() {
    let panel = NSSavePanel()
    panel.nameFieldStringValue = "dunlin-trajectory.json"
    guard panel.runModal() == .OK, let url = panel.url else { return }
    do {
      try Data(value.text.utf8).write(to: url, options: .atomic)
      dismiss()
    } catch { self.error = error.localizedDescription }
  }
}
struct TrajectorySettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var status: TrajectoryStatus?
  @State private var quota = 64
  @State private var error = ""
  var body: some View {
    SettingsPanel(appText("trajectory.local_run_tracks_58afa174e")) {
      if let status, status.available {
        LabeledContent(appText("trajectory.recording_trajectory_models_d0c6536d4")) {
          Toggle(
            appText("trajectory.recording_trajectory_models_d0c6536d4"),
            isOn: Binding(get: { status.enabled ?? false }, set: { update(["enabled": $0]) })
          ).labelsHidden().accessibilityIdentifier("trajectory.enabled")
        }
        LabeledContent(appText("trajectory.keep_unsensitized_input_output_0ba1ac621")) {
          Toggle(
            appText("trajectory.keep_unsensitized_input_output_0ba1ac621"),
            isOn: Binding(get: { status.capture ?? false }, set: { update(["capture": $0]) })
          ).labelsHidden().accessibilityIdentifier("trajectory.capture")
        }
        LabeledContent(appText("trajectory.recording_mode_c79c04e49"), value: appText("trajectory.local_automatically_upload_20c8c8515"))
        LabeledContent(appText("trajectory.track_snippets_03fb5d63b"), value: "\(status.segments ?? 0)")
        LabeledContent(
          appText("trajectory.cache_content_record_costs_47d056c8c"),
          value: ByteCountFormatter.string(
            fromByteCount: status.payloadBytes ?? 0, countStyle: .file))
        HStack {
          Text(appText("trajectory.content_quota_mib_8233dbd07"))
          Spacer()
          TextField(appText("trajectory.content_quota_mib_8233dbd07"), value: $quota, format: .number)
            .labelsHidden().textFieldStyle(.roundedBorder).frame(width: 96)
          Button(appText("trajectory.apply_63c73c473")) { update(["quota": Int64(quota) * 1_048_576]) }.disabled(
            quota < 1 || quota > 4096)
        }
        Text(appText("trajectory.only_cleans_earlier_completed_b65b062b1")).font(
          .caption
        ).foregroundStyle(.secondary)
        Text(appText("trajectory.closes_records_details_2b7b4d91f")).font(.caption).foregroundStyle(
          .secondary)
      } else {
        Text(appText("trajectory.track_caches_available_1f31bc10d")).foregroundStyle(.secondary)
      }
      if !error.isEmpty { Text(error).foregroundStyle(.orange) }
    }.labeledContentStyle(SettingsValueStyle()).toggleStyle(.switch).onAppear {
      store.readLocalView(["op": "trace.status"], as: TrajectoryStatus.self) { r in
        status = r.data
        if let bytes = r.data?.quota { quota = Int(bytes / 1_048_576) }
      }
    }
  }
  private func update(_ changes: [String: Any]) {
    var body = changes
    body["op"] = "trace.config"
    store.workspaceRequest(body, as: TrajectoryStatus.self) { r in
      if r.ok {
        status = r.data
        error = ""
      } else {
        error = trajectoryError(r.error)
      }
    }
  }
}
