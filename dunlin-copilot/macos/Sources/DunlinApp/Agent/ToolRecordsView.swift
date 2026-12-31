import AppKit
import Combine
import SwiftUI
import CDesktop

struct ToolRecord: Decodable, Identifiable {
  struct WebFetch: Decodable {
    let url: String
    let statusCode: Int
    let truncated: Bool
    var status: String { "HTTP \(statusCode)" + (truncated ? appText("tool_records.text_cut_5cbef98dc") : "") }
  }
  let webFetch: WebFetch?
  struct WebSearch: Decodable {
    struct Source: Decodable {
      let url: String
      let title: String?
      let snippet: String
      let publishedAt: String?
    }
    let count: Int
    let firstSource: String?
    let truncated: Bool
    let sources: [Source]?
    var status: String { appText("tool_records.sources_aeeae448b", "\(count)") + (truncated ? appText("tool_records.results_cut_df9a9d550") : "") }
  }
  let webSearch: WebSearch?
  let actionSummary: String?
  var presentationSummary: String {
    if let webFetch { return "\(webFetch.status)\n\(webFetch.url)" }
    return actionSummary ?? appText("tool_records.executive_summary_5fd09b3d7")
  }
  let id: Int64
  let chat: String
  let run: String
  let sourceSequence: Int
  let callID: String
  let name: String
  let arguments: String
  let result: String?
  let resultSequence: Int?
  let stage: String
  let outcome: String?
  let grantID: Int64?
  let waitMs: Int64?
  let started: Int64?
  let executionMs: Int64?
  let committedMs: Int64?
  let created: Int64
  let historical: Bool
  let approvedArguments: String?
  let grantStatus: String?
  let grantAllowed: Bool?
  var approvalDecision: String? {
    if grantStatus == "denied" { return appText("grant_cancellation.rejected_f098218a3") }
    if grantAllowed == true { return appText("tool_records.single_delegation_a7e20e50f") }
    return nil
  }
  let fileReceiptID: String?
  struct Diagnostic: Decodable {
    let cause: String
    let budgetMs: Int64
    let waitMs: Int64
    var label: String {
      switch cause {
      case "timeout": return appText("tool_records.waiting_tool_response_timeout_00eb1f81a")
      case "cancelled": return appText("tool_records.canceled_pending_response_b0b9b9d58")
      case "disconnected": return appText("tool_records.tool_connection_disconnected_6685fe063")
      case "protocol": return appText("tool_records.tool_response_format_invalid_6bf2ad427")
      case "limit", "result_limit": return appText("tool_records.tool_response_beyond_limit_26ac42d98")
      default: return appText("tool_records.failure_identify_specific_reas_4634f9511")
      }
    }
  }
  let diagnostic: Diagnostic?
  let unknownEffect: Bool?
  let schema: String?
  var status: String {
    if unknownEffect == true || stage == "unknown" { return appText("tool_records.effect_unknown_f7ddf906e") }
    switch stage {
    case "proposed": return appText("tool_records.proposed_8d81def9f")
    case "validating": return appText("tool_records.pre_execution_check_8c63097ee")
    case "awaiting": return appText("tool_records.wait_authorization_79209170a")
    case "denied": return appText("tool_records.authorization_denied_d2b58167f")
    case "running": return appText("agent_collaboration.under_implementation_8f38fd93b")
    case "returned": return appText("tool_records.returned_pending_submission_a51741844")
    case "not_executed": return appText("tool_records.not_run_231fe2204")
    case "interrupted": return appText("tool_records.interrupted_results_confirmed_4e2b5860c")
    case "recorded": return appText("tool_records.historical_results_status_unre_60d947188")
    case "committed":
      switch outcome {
      case "completed": return appText("agent_collaboration.completed_f28461bb4")
      case "denied": return appText("tool_records.call_blocked_092a2c5c2")
      case "execution_failed": return appText("tool_records.command_execution_failed_512b190e1")
      case "cancelled": return appText("grant.stopped_f006455e3")
      case "timeout": return appText("tool_records.execute_timeout_01e46bb97")
      default: return outcome == nil ? appText("tool_records.results_submitted_e5470f9a1") : appText("grant.execution_failed_9344597ef")
      }
    default: return stage
    }
  }
  var color: Color {
    if stage == "unknown" || stage == "interrupted" || (outcome != nil && outcome != "completed") {
      return .orange
    }
    if stage == "committed" { return .green }
    return stage == "denied" ? .secondary : .accentColor
  }
  var target: String {
    guard let bytes = arguments.data(using: .utf8),
      let json = (try? JSONSerialization.jsonObject(with: bytes)) as? [String: Any]
    else { return arguments }
    for key in ["description", "path", "file_path", "command", "query", "pattern"] {
      if let text = json[key] as? String, !text.isEmpty { return text }
    }
    return arguments
  }
  var symbol: String {
    if name.contains("write") || name.contains("patch") { return "doc.badge.gearshape" }
    if name.contains("read") { return "doc.text.magnifyingglass" }
    if name.contains("shell") || name.contains("exec") || name.contains("bash") {
      return "terminal"
    }
    if name.contains("search") { return "magnifyingglass" }
    return "wrench.and.screwdriver"
  }
}
private func toolDuration(_ n: Int64) -> String {
  n < 1000 ? "\(n) ms" : String(format: "%.2f s", Double(n) / 1000)
}

struct ToolChatCard: View {
  @EnvironmentObject var store: WorkspaceStore
  let message: Message
  @State private var record: ToolRecord?
  private var actionSummary: String {
    record?.presentationSummary ?? appText("tool_records.results_tool_d8b138c47")
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
    if !message.content.isEmpty && record?.webFetch == nil && record?.webSearch == nil {
      Text(actionSummary).font(.callout).textSelection(.enabled)
        .frame(maxWidth: .infinity, alignment: .leading)
        .accessibilityIdentifier("chat.tool.output.\(message.sequence ?? -1)")
    }
    if let chat = store.selected {
      ForEach(message.committedAttachments) { attachment in
        AttachmentCard(attachment: attachment, chat: chat)
      }
    }
    Button {
      if let sequence = message.sequence { store.inspectTool(sequence: sequence) }
    } label: {
      HStack(spacing: 12) {
        Image(systemName: record?.webSearch != nil ? "magnifyingglass" : record?.webFetch != nil ? "globe" : (record?.symbol ?? "wrench.and.screwdriver")).foregroundStyle(
          record?.color ?? .secondary)
        VStack(alignment: .leading, spacing: 4) {
          Text(record?.webSearch != nil ? appText("settings.search") : record?.webFetch != nil ? appText("tool_records.page_ripping_754a8d8eb") : (record?.name ?? appText("tool_records.tool_call_a8ca3c13e"))).font(.callout.weight(.medium))
          Text(record?.webSearch.map { $0.firstSource ?? appText("tool_records.search_result_e7031f38e") } ?? record?.webFetch?.url ?? record?.target ?? (message.observation == "unknown" ? appText("tool_records.effect_unknown_f7ddf906e") : appText("tool_records.view_call_parameters_results_14ac23cc9")))
            .font(.caption).foregroundStyle(.secondary).lineLimit(1)
        }
        Spacer()
        Text(record?.webSearch?.status ?? record?.webFetch?.status ?? record?.status ?? appText("tool_records.view_records_d0557b30c"))
          .font(.caption).foregroundStyle((record?.webFetch?.statusCode ?? 0) >= 400 ? .orange : (record?.color ?? .secondary))
        Image(systemName: "arrow.up.right.square").font(.caption).foregroundStyle(.secondary)
      }.padding(12).background(Color.primary.opacity(0.025), in: RoundedRectangle(cornerRadius: 10))
    }.buttonStyle(.plain).accessibilityIdentifier("chat.tool.\(message.sequence ?? -1)")
    }
      .task(id: message.sequence) {
        guard let sequence = message.sequence, let chat = store.selected else { return }
        store.readLocalView(
          ["op": "tools.locate", "chat": chat, "sequence": sequence],
          as: TrajectoryPage<ToolRecord>.self
        ) { reply in
          if store.selected == chat { record = reply.data?.items.first }
        }
      }
  }
}

struct ChatToolHistory {
  let messages: [Message]
  private(set) var details: [String: [Message]] = [:]

  init(_ source: [Message]) {
    messages = source.filter { $0.role != "tool" }
    var anchor = "", pending: [Message] = []
    func settle() {
      if !pending.isEmpty { details[anchor] = pending; pending = [] }
    }
    for message in source {
      if message.role == "tool" { pending.append(message); continue }
      if message.role == "user" { settle() }
      anchor = message.id
    }
    settle()
  }

  func scrollTarget(_ sequence: Int) -> String {
    if let group = details.first(where: { $0.value.contains { $0.sequence == sequence } }) {
      return "tool-details:" + group.key
    }
    return "message:\(sequence)"
  }
}

struct ActiveToolSummary: Decodable, Equatable {
  let callID: String
  let summary: String

  static let exitEvents: Set<String> = [
    "tool.post_execute", "tool.outcome_unknown", "tool.finalized", "tool.result", "tool.execution_failed"
  ]
}

struct ChatToolHistorySection: View {
  let anchor: String
  let messages: [Message]
  let focus: Int?
  var active: ActiveToolSummary? = nil
  @State private var expanded = false
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  private var containsFocus: Bool { focus.map { target in messages.contains { $0.sequence == target } } ?? false }

  private var summary: some View {
    VStack(alignment: .leading, spacing: 5) {
      Text(messages.isEmpty ? appText("agent_collaboration.tool_recording_b2c89324c") : appText("tool_records.tool_record_bc9d7ae59", "\(messages.count)"))
      if let active {
        HStack(spacing: 7) {
          Group {
            if reduceMotion {
              Circle().fill(Color.accentColor)
            } else {
              TimelineView(.animation(minimumInterval: 1.0 / 16.0)) { context in
                let wave = sin(context.date.timeIntervalSinceReferenceDate * 4)
                Circle().fill(Color.accentColor).opacity(0.65 + wave * 0.30)
              }
            }
          }.frame(width: 6, height: 6).accessibilityHidden(true)
          Text(verbatim: active.summary).lineLimit(2)
            .help(active.summary)
            .accessibilityIdentifier("chat.tools.running")
        }.font(.caption).foregroundStyle(.secondary)
      }
    }
  }

  var body: some View {
    Group {
      if messages.isEmpty {
        summary.accessibilityElement(children: .contain)
      } else {
        DisclosureGroup(isExpanded: $expanded) {
          VStack(alignment: .leading, spacing: 12) {
            ForEach(messages) { message in ToolChatCard(message: message) }
          }.padding(.top, 8)
        } label: {
          summary
        }
      }
    }
    .padding(12).background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 10))
    .id("tool-details:" + anchor)
    .accessibilityIdentifier("chat.result.tools")
    .onChange(of: containsFocus, initial: true) { _, focused in
      if focused { expanded = true }
    }
  }
}

extension WorkspaceStore {
  func openToolRecords() { openToolRecords(global: false) }

  func openToolRecords(global: Bool) {
    guard !creatingChat, !switchingModel, !workspaceTransitioning, !attachmentInteraction else { return }
    if !busy, let selected { persistDraft(selected) }
    if !global, route == "chat", selected != nil { conversationPage = "tools" }
    else { route = "tools" }
  }
  func inspectTool(sequence: Int) {
    toolFocusSequence = sequence
    openToolRecords()
  }
  func jumpToToolSource(_ sequence: Int) {
    guard let chat = selected else { return }
    if busy {
      // The ordered live commit reader owns the current transcript; an
      // unbounded asynchronous read could include a future stream settlement.
      route = "chat"
      conversationPage = "chat"
      jumpToMessage = sequence
      return
    }
    let stamp = chatStreamRunID
    readLocalView(["op": "chat.messages", "chat": chat], as: [Message].self) { reply in
      guard self.selected == chat, !self.selectedChatBusy, self.chatStreamRunID == stamp else { return }
      if reply.ok, let messages = reply.data {
        self.messages = messages
        self.route = "chat"
        self.conversationPage = "chat"
        self.jumpToMessage = sequence
      } else {
        self.error = reply.error ?? appText("tool_records.text_which_4d2fc071f")
      }
    }
  }
}

struct ToolRecordsView: View {
  var initialChat = ""
  var onChat: ((Int?) -> Void)? = nil
  var onTrace: ((String, String) -> Void)? = nil
  @EnvironmentObject var store: WorkspaceStore
  @State private var chat = ""
  @State private var records: [ToolRecord] = []
  @State private var embeddedReceipt: FileReceiptSelection?
  @State private var selectedID: Int64?
  @State private var detail: ToolRecord?
  @State private var more = false
  @State private var cursor: Int64 = 0
  @State private var query = ""
  @State private var stage = ""
  @State private var error = ""
  @State private var loading = false
  @State private var requestID = UUID()
  @State private var detailRequestID = UUID()
  @State private var tab = "summary"
  @State private var followsTail = true
  @State private var initialized = false
  private let tick = Timer.publish(every: 1.2, on: .main, in: .common).autoconnect()
  var body: some View {
    ZStack {
      recordsBody.opacity(embeddedReceipt == nil ? 1 : 0)
        .allowsHitTesting(embeddedReceipt == nil).accessibilityHidden(embeddedReceipt != nil)
      if let selection = embeddedReceipt {
        FileReceiptView(selection: selection) { embeddedReceipt = nil }.id(selection.id)
      }
    }
  }
  private var recordsBody: some View {
    VStack(spacing: 0) {
      HStack(spacing: 14) {
        Text(appText("tool_records.tool_execution_record_bfe6dcc87")).font(.title2.weight(.semibold))
        Spacer()
        if let onChat {
          Button(appText("tool_records.back_chat_5b8ac6b1b")) { onChat(nil) }.accessibilityIdentifier("tools.backToChat")
        } else if store.route != "chat", let selected = store.selected {
          Button(appText("tool_records.back_chat_5b8ac6b1b")) {
            if store.route == "chat" || store.busy { store.route = "chat"; store.conversationPage = "chat" }
            else { store.openChat(selected) }
          }.accessibilityIdentifier("tools.backToChat")
        }
        if store.busy {
          Label(appText("tool_records.update_real_time_078202f00"), systemImage: "circle.fill").font(.caption).foregroundStyle(.secondary)
        }
        Button {
          load()
        } label: {
          Label(appText("common.refresh"), systemImage: "arrow.clockwise")
        }
        .accessibilityIdentifier("tools.refresh")
      }.padding(.horizontal, 24).padding(.vertical, 20)
      if let selected = store.chats.first(where: {$0.id == chat}) {
        Text(appText("tool_records.source_chat_dfa30d325", "\(selected.title)")).font(.callout).foregroundStyle(.secondary)
          .frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 24).padding(.bottom, 12)
      }
      HStack(spacing: 12) {
        TextField(appText("tool_records.find_tools_files_commands_e199b95ad"), text: $query).textFieldStyle(.roundedBorder)
          .onSubmit { resetAndLoad() }.accessibilityIdentifier("tools.search")
        Picker(appText("tool_records.status_6320b4a87"), selection: $stage) {
          Text(appText("grant.all_status_0a379c1e7")).tag("")
          Text(appText("tool_records.wait_authorization_79209170a")).tag("awaiting")
          Text(appText("agent_activity.running_1f0eb99b7")).tag("running")
          Text(appText("tool_records.results_submitted_e5470f9a1")).tag("committed")
          Text(appText("grant_cancellation.rejected_f098218a3")).tag("denied")
          Text(appText("tool_records.not_run_231fe2204")).tag("not_executed")
          Text(appText("tool_records.effect_unknown_f7ddf906e")).tag("unknown")
          Text(appText("permission_mode_picker.interrupted_88cf2dc00")).tag("interrupted")
        }.labelsHidden().frame(width: 140).accessibilityIdentifier("tools.filter")
        Button(appText("tool_records.find_3003318e7")) { resetAndLoad() }
      }.padding(.horizontal, 24).padding(.bottom, 16)
      Divider()
      HSplitView {
        VStack(spacing: 0) {
          if records.isEmpty {
            if loading {
              ProgressView(appText("tool_records.reading_execution_record_acd0c7a8e")).frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
              ContentUnavailableView(
                query.isEmpty && stage.isEmpty ? appText("tool_records.tool_execution_record_yet_9b9d170b0") : appText("tool_records.matching_tool_logs_5f95b7505"),
                systemImage: "wrench.and.screwdriver",
                description: Text(store.selected == nil ? appText("tool_records.select_chat_sidebar_96bf89ac2") : appText("tool_records.tool_calls_records_associated_a0f3579bb")))
            }
          } else {
            ScrollViewReader { proxy in
              ScrollView {
                LazyVStack(spacing: 0) {
                  if more { Button(appText("tool_records.loading_earlier_calls_0a9989711")) { load(older: true) }.padding(14).disabled(loading) }
                  ForEach(records.sorted { $0.id < $1.id }) { record in
                    Button {
                      selectedID = record.id
                      followsTail = false
                    } label: {
                      recordRow(record)
                    }
                    .buttonStyle(.plain).id(record.id).accessibilityIdentifier(
                      "tools.call.\(record.id)")
                    Divider().padding(.leading, 48)
                  }
                  Color.clear.frame(height: 1).id("tool-tail")
                }
              }.onScrollPhaseChange { _, phase in if phase == .interacting { followsTail = false } }
                .onChange(of: records.map(\.id)) { _, _ in
                  if followsTail { proxy.scrollTo("tool-tail", anchor: .bottom) }
                }
                .onChange(of: selectedID) { _, id in
                  if let id { proxy.scrollTo(id, anchor: .center) }
                }
            }
          }
          if !followsTail && store.busy {
            Button(appText("tool_records.follow_latest_call_ab954ac3d")) {
              followsTail = true
              load()
            }.padding(10)
          }
        }.frame(minWidth: 300, maxWidth: .infinity, maxHeight: .infinity)
        inspector.frame(minWidth: 320, idealWidth: 360, maxWidth: 480, maxHeight: .infinity)
          .background(Color(nsColor: .controlBackgroundColor))
      }
      if !error.isEmpty {
        Text(error).font(.callout).foregroundStyle(.orange).textSelection(.enabled).padding(12)
          .frame(maxWidth: .infinity, alignment: .leading)
      }
    }.background(Color(nsColor: .textBackgroundColor))
      .onAppear {
        chat = initialChat.isEmpty ? (store.selected ?? ""):initialChat
        load()
        locate()
      }
      .onChange(of: store.selected) { _, value in
        chat = initialChat.isEmpty ? (value ?? ""):initialChat
        resetAndLoad()
        locate()
      }
      .onChange(of: stage) { _, _ in resetAndLoad() }
      .onChange(of: selectedID) { _, _ in
        tab = "summary"
        loadDetail()
      }
      .onChange(of: store.toolFocusSequence) { _, _ in locate() }
      .onChange(of: store.busy) { _, busy in
        if !busy {
          load()
          loadDetail()
        }
      }
      .onReceive(tick) { _ in
        if store.busy {
          load()
          loadDetail()
        }
      }
  }
  private func recordRow(_ record: ToolRecord) -> some View {
    HStack(alignment: .top, spacing: 12) {
      Image(systemName: record.symbol).font(.headline).foregroundStyle(record.color).frame(
        width: 20
      ).padding(.top, 2)
      VStack(alignment: .leading, spacing: 7) {
        HStack {
          Text(record.name).font(.callout.weight(.semibold))
          Spacer()
          Text(record.status).font(.caption).foregroundStyle(record.color)
        }
        Text(record.target).font(.system(.callout, design: .monospaced)).lineLimit(2)
          .foregroundStyle(.secondary)
        HStack(spacing: 12) {
          Text(record.historical ? appText("tool_records.early_history_a1be85382") : appText("tool_records.round_2c3d95052", "\(record.run.prefix(8))"))
          if let duration = record.executionMs { Text(toolDuration(duration)) }
          if record.grantID != nil {
            Label(appText("tool_records.record_approvals_5bdd39a0d"), systemImage: "lock.shield").labelStyle(.titleOnly)
          }
        }.font(.caption2).foregroundStyle(.tertiary)
      }
    }.padding(.horizontal, 18).padding(.vertical, 14).contentShape(Rectangle())
      .background(selectedID == record.id ? Color.accentColor.opacity(0.09) : .clear)
  }
  @ViewBuilder private var inspector: some View {
    if let detail {
      VStack(alignment: .leading, spacing: 16) {
        HStack {
          Image(systemName: detail.symbol).foregroundStyle(detail.color)
          Text(detail.name).font(.headline)
          Spacer()
          Text(detail.status).font(.caption).foregroundStyle(detail.color)
        }
        Picker(appText("tool_records.details_979a33295"), selection: $tab) {
          Text(appText("tool_records.overview_fea405f9b")).tag("summary")
          Text(appText("tool_records.parameters_9634fb083")).tag("arguments")
          Text(appText("tool_records.result_bb7ef7349")).tag("result")
          Text(appText("tool_records.definitions_b4d7d450f")).tag("schema")
          Text(appText("tool_records.time_8b6ff4985")).tag("timing")
        }.pickerStyle(.segmented).labelsHidden().accessibilityIdentifier("tools.detail.tabs")
        ScrollView {
          VStack(alignment: .leading, spacing: 18) {
            if tab == "summary" {
              LabeledContent(appText("tool_records.tools_5ca6730d4"), value: detail.name)
              LabeledContent(appText("tool_records.results_presented_f578d9963"), value: detail.resultSequence == nil ? appText("tool_records.confirmed_c098e854e") : appText("tool_records.last_saved_0d18a1c42"))
              LabeledContent(appText("tool_records.call_id_3fbb93469"), value: detail.callID).textSelection(.enabled)
              if detail.historical {
                Text(appText("tool_records.there_complete_implementation_80450c733")).foregroundStyle(.secondary)
              }
              if detail.unknownEffect == true || detail.stage == "unknown" {
                Label(appText("tool_records.external_effects_yet_17c19fa66"), systemImage: "exclamationmark.triangle")
                  .foregroundStyle(.orange)
              }
              if let diagnostic = detail.diagnostic {
                LabeledContent(appText("tool_records.reason_confirmed_fd1a912b3"), value: diagnostic.label)
                LabeledContent(appText("tool_records.wait_response_29e0f1435"), value: appText("tool_records.ms_cap_ms_fd4cb6a66", "\(diagnostic.waitMs)", "\(diagnostic.budgetMs)"))
              } else if detail.unknownEffect == true || detail.stage == "unknown" {
                Text(appText("tool_records.history_calls_d15c552df")).foregroundStyle(.secondary)
              }
              if detail.grantID != nil {
                if let decision = detail.approvalDecision {
                  LabeledContent(appText("tool_records.approval_decisions_81c7e92fd"), value: decision)
                }
                if let status = detail.grantStatus, status != "denied", status != "issued_once" {
                  LabeledContent(appText("tool_records.status_approval_5d9f1d27b"), value: grantLabel(status))
                }
              }
              if let search = detail.webSearch, let sources = search.sources {
                Text(search.status)
                ForEach(sources.indices, id: \.self) { index in
                  let source = sources[index]
                  VStack(alignment: .leading, spacing: 4) {
                    if let title = source.title { Text(verbatim: title).font(.callout.weight(.medium)) }
                    Text(verbatim: source.url).font(.caption).foregroundStyle(.secondary)
                    if let date = source.publishedAt { Text(verbatim: date).font(.caption).foregroundStyle(.secondary) }
                    Text(verbatim: source.snippet)
                  }.textSelection(.enabled)
                }
              } else {
                Text(detail.presentationSummary).textSelection(.enabled)
              }
              DisclosureGroup(appText("tool_records.original_parameters_results_di_0dda0ebf2")) {
                code(detail.arguments)
                if let result = detail.result { code(result) }
              }
            } else if tab == "arguments" {
              Text(appText("tool_records.original_call_parameters_084a6aeb8")).font(.subheadline.weight(.medium))
              code(detail.arguments)
              if let approved = detail.approvedArguments, approved != detail.arguments {
                Text(detail.grantAllowed == true ? appText("tool_records.actual_approved_parameters_8921945a3") : appText("tool_records.parameters_trial_cf62696e8"))
                  .font(.subheadline.weight(.medium))
                code(approved)
              }
            } else if tab == "result" {
              if let result = detail.result {
                code(result)
              } else {
                Text(appText("tool_records.result_5dbedd2c3")).foregroundStyle(.secondary)
              }
            } else if tab == "schema" {
              if let schema = detail.schema {
                code(schema)
              } else {
                Text(appText("tool_records.call_does_c954d5945")).foregroundStyle(.secondary)
              }
            } else {
              if let start = detail.started {
                LabeledContent(
                  appText("grant.start_time_6a9906c79"),
                  value: Date(timeIntervalSince1970: Double(start)).formatted(
                    date: .abbreviated, time: .standard))
              }
              if let wait = detail.waitMs { LabeledContent(appText("tool_records.authorization_wait_8ba916960"), value: toolDuration(wait)) }
              if let execution = detail.executionMs {
                LabeledContent(appText("tool_records.time_consuming_tool_call_86cda7408"), value: toolDuration(execution))
              }
              if let commit = detail.committedMs {
                LabeledContent(appText("tool_records.implementation_result_confirme_a5f127778"), value: toolDuration(commit))
              }
              if detail.executionMs == nil { Text(appText("tool_records.execution_time_records_b37f302e4")).foregroundStyle(.secondary) }
              Text(appText("tool_records.authorizes_waiting_returns_too_b56dd6f1f")).font(.caption).foregroundStyle(
                .secondary)
            }
          }.font(.callout).frame(maxWidth: .infinity, alignment: .leading).padding(.vertical, 4)
        }
        Divider()
        HStack {
          Button(appText("tool_records.chat_original_07f73a698")) {
            let sequence = detail.resultSequence ?? detail.sourceSequence
            if let onChat { onChat(sequence) } else { store.jumpToToolSource(sequence) }
          }
            .accessibilityIdentifier("tools.source")
          Spacer()
          if !detail.historical {
            Button(appText("tool_records.correlation_tracks_95773a140")) {
              if let onTrace { onTrace(detail.run, detail.callID); return }
              store.trajectoryRunFocus = detail.run
              store.trajectoryCallFocus = detail.callID
              store.route = "chat"
              store.conversationPage = "trajectory"
            }
          }
        }
        if let id = detail.fileReceiptID {
          Button(appText("tool_records.view_file_differences_back_b788178c7")) {
            let selection = FileReceiptSelection(id: id, chat: chat, origin: .tools)
            if initialChat.isEmpty { store.selectedReceipt = selection } else { embeddedReceipt = selection }
          }
            .accessibilityIdentifier("tools.fileReceipt")
        }
      }.padding(20)
    } else {
      ContentUnavailableView(
        appText("tool_records.select_call_31729f641"), systemImage: "sidebar.right", description: Text(appText("tool_records.check_here_parameters_results_fe84a3196")))
    }
  }
  private func code(_ value: String) -> some View {
    ToolPayloadView(value: value)
  }
  private func grantLabel(_ status: String) -> String {
    switch status {
    case "awaiting": return appText("tool_records.waiting_decision_4a613de62")
    case "issued_once": return appText("tool_records.only_call_7aad58297")
    case "denied": return appText("grant_cancellation.rejected_f098218a3")
    case "expired": return appText("tool_records.closed_d79b1d0e5")
    case "interrupted": return appText("permission_mode_picker.interrupted_88cf2dc00")
    default: return status
    }
  }
  private func resetAndLoad() {
    records = []
    selectedID = nil
    detail = nil
    cursor = 0
    more = false
    initialized = false
    followsTail = true
    loading = false
    requestID = UUID()
    load()
  }
  private func load(older: Bool = false) {
    guard !chat.isEmpty, !loading else { return }
    loading = true
    let token = UUID()
    requestID = token
    let owner = chat
    store.readLocalView(
      [
        "op": "tools.list", "chat": owner, "before": older ? cursor : 0, "query": query,
        "stage": stage,
      ], as: TrajectoryPage<ToolRecord>.self
    ) { reply in
      guard token == requestID, owner == chat else { return }
      loading = false
      guard reply.ok, let page = reply.data else {
        error = reply.error ?? appText("tool_records.tool_record_01b3da3bb")
        return
      }
      let incoming = Set(page.items.map(\.id))
      records = records.filter { !incoming.contains($0.id) } + page.items
      if older || !initialized {
        cursor = page.nextCursor
        more = page.more
      }
      initialized = true
      error = ""
    }
  }
  private func loadDetail() {
    guard let id = selectedID else {
      detail = nil
      return
    }
    let owner = chat
    let token = UUID()
    detailRequestID = token
    store.readLocalView(["op": "tools.detail", "chat": owner, "id": id], as: ToolRecord.self) {
      reply in
      guard token == detailRequestID, owner == chat, selectedID == id else { return }
      if reply.ok {
        detail = reply.data
      } else {
        detail = nil
        error = reply.error ?? appText("tool_records.call_details_readable_612c7a77a")
      }
    }
  }
  private func locate() {
    guard let sequence = store.toolFocusSequence, !chat.isEmpty else { return }
    let owner = chat
    store.readLocalView(
      ["op": "tools.locate", "chat": owner, "sequence": sequence],
      as: TrajectoryPage<ToolRecord>.self
    ) { reply in
      guard owner == chat, store.toolFocusSequence == sequence else { return }
      if reply.ok, let page = reply.data, let row = page.items.first {
        if !records.contains(where: { $0.id == row.id }) { records.append(row) }
        followsTail = false
        selectedID = row.id
        loadDetail()
      } else {
        error = appText("tool_records.message_traceable_aec6c378d")
      }
    }
  }
}

private struct ToolPayloadView: View {
  let value: String
  @State private var page = 0
  private let pageSize = 20000
  private var range: Range<String.Index> {
    let start =
      value.index(value.startIndex, offsetBy: page * pageSize, limitedBy: value.endIndex)
      ?? value.endIndex
    let end = value.index(start, offsetBy: pageSize, limitedBy: value.endIndex) ?? value.endIndex
    return start..<end
  }
  var body: some View {
    let current = range
    VStack(alignment: .leading, spacing: 8) {
      HStack {
        if page > 0 || current.upperBound < value.endIndex {
          Text(appText("tool_records.original_paragraph_c15a74c7c", "\(page+1)")).foregroundStyle(.secondary)
          Button(appText("tool_records.previous_paragraph_5c73eb92d")) { page = max(0, page - 1) }.disabled(page == 0)
          Button(appText("tool_records.next_paragraph_4cd4dc1f0")) { page += 1 }.disabled(current.upperBound == value.endIndex)
        }
        Spacer()
        Button {
          NSPasteboard.general.clearContents()
          NSPasteboard.general.setString(value, forType: .string)
        } label: {
          Label(appText("tool_records.copy_full_original_c27a0940d"), systemImage: "doc.on.doc")
        }.buttonStyle(.borderless)
      }.font(.caption)
      Text(String(value[current])).font(.system(.callout, design: .monospaced)).textSelection(
        .enabled
      ).frame(maxWidth: .infinity, alignment: .leading)
    }.padding(12).background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 8))
      .onChange(of: value) { _, _ in page = 0 }
  }
}
