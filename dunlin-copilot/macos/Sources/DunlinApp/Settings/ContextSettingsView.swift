import AppKit
import SwiftUI

struct ContextSourceSelection {
  let record: Int64
  let digests: [String]
}
private struct ContextSource: Decodable, Identifiable {
  let seq: Int, digest: String, text: String
  var id: Int { seq }
  var selectionKey: String { "\(seq):\(digest)" }
}

enum ContextThreshold {
  static let range = 0.25...0.95
  static func bounded(_ value: Double) -> Double {
    // 旧偏好可能超出范围，先限制为可显示的值，再换算为整数百分比。
    guard value.isFinite else { return 0.8 }
    return min(range.upperBound, max(range.lowerBound, value))
  }
  static func integer(_ text: String, in range: ClosedRange<Int>) -> Int? {
    guard text.utf8.allSatisfy({ (48...57).contains($0) }), let value = Int(text), range.contains(value)
    else { return nil }
    return value
  }
  static func percent(_ value: Double) -> Int { Int((bounded(value) * 100).rounded()) }
  static func retentionPercent(_ value: Double?) -> Int {
    guard let value, value.isFinite else { return 16 }
    return Int((min(0.50, max(0.05, value)) * 100).rounded())
  }
}

struct ContextStrategyInventory {
  private(set) var request: UUID?
  private var epoch: Int64?
  private var rows: [ExtensionRow]?

  mutating func begin(epoch: Int64) -> UUID {
    let request = UUID()
    self = Self(request: request, epoch: epoch)
    return request
  }

  mutating func receive(_ rows: [ExtensionRow]?, request: UUID, epoch: Int64) -> Bool {
    guard self.request == request, self.epoch == epoch else { return false }
    self.rows = rows
    return true
  }

  func rows(for epoch: Int64) -> [ExtensionRow]? {
    self.epoch == epoch ? rows : nil
  }

  static func reference(for row: ExtensionRow) -> [String: String] {
    ["source": row.source, "package": row.package, "version": row.version]
  }

  static func isAvailable(_ reference: [String: String], in rows: [ExtensionRow]) -> Bool {
    rows.contains { reference == Self.reference(for: $0) && isAvailable($0) }
  }

  static func isAvailable(_ row: ExtensionRow) -> Bool {
    guard row.enabled, row.active, let version = row.selected else { return false }
    return version.manifest.contextStrategy == "extractive-v1" && !version.quarantined && version.reason.isEmpty
  }
}

@MainActor
private func readContextStrategies(
  _ store: WorkspaceStore, inventory: Binding<ContextStrategyInventory>,
  completion: @escaping ([ExtensionRow]?) -> Void = { _ in }
) {
  let epoch = store.identityEpoch
  let request = inventory.wrappedValue.begin(epoch: epoch)
  store.extensionRequest(["op": "extensions.list"], as: [ExtensionRow].self) { result in
    guard store.identityEpoch == epoch,
      inventory.wrappedValue.receive(result.ok ? result.data : nil, request: request, epoch: epoch)
    else { return }
    completion(inventory.wrappedValue.rows(for: epoch))
  }
}

struct ContextSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var records: [CompactionRecord] = []
  @State private var recordsRequest: UUID?
  @State private var error = ""
  @State private var reading: CompactionRecord?
  @State private var sourceRequest: (id: UUID, chat: String, epoch: Int64)?
  @State private var summary = ""
  @State private var sourceError = ""
  @State private var sources: [ContextSource] = []
  @State private var selectedSources: Set<String> = []
  @State private var choosingSources = false
  @State private var previewSource: ContextSource?
  @State private var confirmOmitImages = false
  @State private var percentDraft: String?
  @State private var summaryDraft: String?
  @State private var showBudgetDetails = false
  @State private var strategyInventory = ContextStrategyInventory()

  // 两项均会自动保存。保持严格小于关系，避免下一次发送才因非法组合失败。
  private var retained: Int { ContextThreshold.retentionPercent(store.contextPreferences.retainRatio) }
  private var byTurns: Bool { store.contextPreferences.retainCompleteTurns == true }
  private var retentionDescription: String {
    byTurns ? appText("context_settings.recent_full_rounds_555185496", "\(store.contextPreferences.retainTurns)") : appText("context_settings.original_abb03c6e2", "\(retained)")
  }
  private var completeTurns: Binding<Bool> {
    Binding(get: { byTurns }, set: { enabled in
      // 一次提交整组设置，避免两个宿主读到切换到一半的策略。
      var prefs = store.contextPreferences
      prefs.retainCompleteTurns = enabled
      if !enabled && prefs.retainRatio == nil { prefs.retainRatio = 0.16 }
      store.contextPreferences = prefs
    })
  }
  private var minimumTrigger: Int {
    let saved = store.contextPreferences.retainRatio ?? 0.16
    guard saved.isFinite, saved > 0, saved <= 0.50 else { return 25 }
    return max(25, retained + 1)
  }
  private var threshold: Binding<Double> {
    Binding(get: { max(Double(minimumTrigger) / 100, ContextThreshold.bounded(store.contextPreferences.threshold)) },
            set: {
              percentDraft = nil
              store.contextPreferences.threshold = Double(max(minimumTrigger, ContextThreshold.percent($0))) / 100
            })
  }

  private var savedStrategyAvailable: Bool {
    guard let reference = store.contextPreferences.external else { return false }
    return ContextStrategyInventory.isAvailable(reference, in: strategyInventory.rows(for: store.identityEpoch) ?? [])
  }

  private var defaultStrategy: Binding<String> {
    Binding(get: { self.store.contextPreferences.strategy }, set: { [self] strategy in
      if strategy != "external" {
        store.contextPreferences.strategy = strategy
        reloadStrategyInventory()
      } else if let reference = store.contextPreferences.external, savedStrategyAvailable {
        let previousStrategy = store.contextPreferences.strategy
        readContextStrategies(store, inventory: $strategyInventory) { [self] rows in
          guard store.contextPreferences.strategy == previousStrategy, store.contextPreferences.external == reference,
            ContextStrategyInventory.isAvailable(reference, in: rows ?? []) else { return }
          store.contextPreferences.strategy = "external"
        }
      }
    })
  }

  private func reloadStrategyInventory() {
    guard store.contextPreferences.external != nil else {
      strategyInventory = ContextStrategyInventory()
      return
    }
    readContextStrategies(store, inventory: $strategyInventory)
  }
  let openStrategies: () -> Void
  @Environment(\.dismiss) private var dismiss
  var body: some View {
    VStack(alignment:.leading,spacing:24) {
      VStack(alignment: .leading, spacing: 0) {
        option(appText("context_settings.auto_compression_5c8f67f07"), appText("context_settings.identity_open_70ea78edf")) {
          Toggle(appText("context_settings.auto_compression_5c8f67f07"), isOn: $store.contextPreferences.automatic).labelsHidden()
            .accessibilityIdentifier("context.automatic")
        }
        Divider()
        option(appText("context_settings.default_policy_8088cc83b"), appText("context_settings.default_use_semantic_summaries_e1771b24b")) {
          Picker(appText("context_settings.default_policy_8088cc83b"), selection: defaultStrategy) {
            if store.contextPreferences.strategy == "external" || savedStrategyAvailable {
              Text(store.contextPreferences.external?["package"] ?? appText("context_settings.external_strategy_51d52952c"))
                .tag("external").disabled(!savedStrategyAvailable)
            }
            Text(appText("context_settings.semantic_summary_recent_origin_b19425722")).tag("semantic")
            Text(appText("context_settings.full_rotation_reserve_local_f5ff18f78")).tag("recent")
          }.labelsHidden().accessibilityIdentifier("context.strategy")
        }
        Divider()
        if (store.contextPreferences.external != nil || store.contextPreferences.strategy == "external") && !savedStrategyAvailable {
          option(appText("context_settings.external_strategy_optional_f630d889f"), appText("context_settings.check_whether_fixed_version_835131076")) {
            Button(appText("grant.re_check_710b1958f"), action: reloadStrategyInventory)
              .accessibilityIdentifier("context.strategy.recheck")
          }
          Divider()
        }
        if store.contextPreferences.strategy == "semantic" {
          option(appText("context_settings.model_used_summary_ceb5550e2"), appText("context_settings.additional_model_request_efd353842")) {
            Text(appText("context_settings.follow_model_66ac12cd4")).foregroundStyle(.secondary)
          }
        } else {
          option(appText("context_settings.how_sort_fb6903f9b"), store.contextPreferences.strategy == "recent"
            ? appText("context_settings.keeps_last_full_round_14508ee12") : appText("context_settings.selected_earlier_original_0ae3587cd")) {
            Text(store.contextPreferences.strategy == "recent" ? appText("context_settings.local_145dd31e9") : store.contextPreferences.external?["package"] ?? appText("context_settings.external_strategy_51d52952c"))
              .foregroundStyle(.secondary)
          }
        }
        Divider()
        option(appText("context_settings.trigger_reservation_4b2f9af21"), byTurns
               ? appText("context_settings.resumes_proportion_balance_9e4100f72")
               : appText("context_settings.calculates_trigger_point_9dc2b1b10")) {
          Button(showBudgetDetails ? appText("context_settings.collapse_parameters_bf76bc5ea") : appText("context_settings.budget_f1ac09294", "\(ContextThreshold.percent(store.contextPreferences.threshold))", "\(retentionDescription)")) {
            showBudgetDetails.toggle()
          }.accessibilityIdentifier("context.budget.details")
            .help(appText("context_settings.expands_closes_trigger_98f83554b"))
        }
        if !ContextThreshold.range.contains(store.contextPreferences.threshold) {
          HStack {
            Text(appText("context_settings.saves_trigger_threshold_exceed_2821349cd"))
            Button(appText("context_settings.restore_3e6331ada")) { threshold.wrappedValue = 0.8 }
              .help(appText("context_settings.only_trigger_threshold_9876117d6"))
          }.foregroundStyle(.orange).padding([.horizontal, .bottom], 16)
        }
        if !byTurns, let ratio = store.contextPreferences.retainRatio,
           !(0.05...0.50).contains(ratio) || ratio >= store.contextPreferences.threshold {
          HStack {
            Text(appText("context_settings.originals_should_kept_between_4960cdad7"))
            Button(appText("context_settings.restore_7978b59be")) { store.contextPreferences.retainRatio = 0.16 }
              .accessibilityIdentifier("context.retention.reset")
          }.foregroundStyle(.orange).padding([.horizontal, .bottom], 16)
        }
        if showBudgetDetails {
          VStack(alignment: .leading, spacing: 12) {
            Text(appText("context_settings.save_80386eb09"))
              .font(.callout).foregroundStyle(.secondary)
            let thresholdHelp = appText("context_settings.default_optional_abf03d8bf", "\(minimumTrigger)")
            Slider(value: threshold, in: (Double(minimumTrigger) / 100)...0.95, step: 0.01) {
              Text(appText("context_settings.budget_entered_9e42f9bcb", "\(ContextThreshold.percent(threshold.wrappedValue))"))
            }.help(thresholdHelp).accessibilityHint(thresholdHelp)
            budgetField(appText("context_settings.trigger_threshold_e5647c9c7"), id: "context.threshold.precise", hint: thresholdHelp,
                        current: ContextThreshold.percent(store.contextPreferences.threshold), range: minimumTrigger...95, draft: $percentDraft) {
              threshold.wrappedValue = Double($0) / 100
            }
            Toggle(appText("context_settings.keep_full_turn_2f89cfaa5"), isOn: completeTurns)
              .accessibilityIdentifier("context.retention.turns")
              .help(appText("context_settings.number_retain_turns_86b1f352c"))
            if byTurns {
              Stepper(appText("context_settings.keeps_latest_complete_rounds_29783ce02", "\(store.contextPreferences.retainTurns)"),
                      value: $store.contextPreferences.retainTurns, in: 1...8)
                .accessibilityIdentifier("context.retention")
            } else {
              let maximumRetained = min(50, ContextThreshold.percent(store.contextPreferences.threshold) - 1)
              Stepper(appText("context_settings.keep_most_recent_approximately_505c05ae0", "\(retained)"),
                      value: Binding(get: { min(retained, maximumRetained) },
                                     set: { store.contextPreferences.retainRatio = Double($0) / 100 }),
                      in: 5...maximumRetained)
                .accessibilityIdentifier("context.retention")
                .help(appText("context_settings.default_retain_currently_optio_fd7e3c5a2", "\(maximumRetained)"))
            }
            budgetField(appText("context_settings.summary_length_upper_limit_tok_04ea4ee4d"), id: "context.summary-output",
                        hint: appText("context_settings.default_fill_68bc9dc9c"),
                        current: store.contextPreferences.summaryOutput, range: 1...8192, draft: $summaryDraft) {
              store.contextPreferences.summaryOutput = $0
            }
            Button(appText("context_settings.configure_model_window_context_0a1cb2368")) { store.settingsSection = "模型" }
              .help(appText("context_settings.opens_list_models_27d3909b3"))
          }.padding([.horizontal,.bottom], 16)
        }
      }.background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      Text(appText("context_settings.supplementary_phase_24f3f66be")).font(.headline)
      VStack(alignment: .leading, spacing: 0) {
        option(appText("context_settings.shorten_too_long_tool_output_e86ae1071"), appText("context_settings.default_closes_saves_tail_4304ac7ce")) {
          Toggle(appText("context_settings.shorten_too_long_tool_output_e86ae1071"), isOn: Binding(get: { store.contextPreferences.shortenToolOutput == true }, set: { store.contextPreferences.shortenToolOutput = $0 }))
            .labelsHidden().accessibilityIdentifier("context.shorten.tools")
        }
        Divider()
        option(appText("context_settings.remove_history_picture_content_70103233e"), appText("context_settings.default_closes_only_affect_7bd9ed519")) {
          Toggle(appText("context_settings.remove_history_picture_content_70103233e"), isOn: Binding(get: { store.contextPreferences.omitHistoryImages == true }, set: { if $0 { confirmOmitImages = true } else { store.contextPreferences.omitHistoryImages = false } }))
            .labelsHidden().accessibilityIdentifier("context.omit.images")
        }
      }.background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      if percentDraft == nil && summaryDraft == nil {
        PreferenceReadback(snapshot: .context(store.contextPreferences),
          hint: appText("context_settings.checks_automatic_compression_d_cb191f5f7"))
      } else {
        Text(appText("context_settings.budget_unused_9def4831a")).foregroundStyle(.secondary)
      }
      HStack { Spacer(); Button(appText("context_settings.manage_compression_policy_ce672f078"), action: openStrategies)
        .accessibilityIdentifier("context.strategies.open") }
      HStack {
        Text(appText("context_settings.record_chat_f3a9da721")).font(.headline)
        Spacer()
        Button(appText("common.refresh"), action: reload).disabled(store.selected == nil || recordsRequest != nil)
          .help(appText("context_settings.rereads_archive_records_8a1c8d80e"))
      }
      if store.selected == nil {Text(appText("context_settings.select_chat_look_70f4a60ac")).foregroundStyle(.secondary)}
      else if recordsRequest != nil { ProgressView(appText("context_settings.reading_sorting_records_210c8b71a")).controlSize(.small) }
      else if records.isEmpty && error.isEmpty {
        Text(store.contextPreferences.automatic
          ? appText("context_settings.there_record_yet_b4b76b8bf")
          : appText("context_settings.record_available_automatic_c909be01a")).foregroundStyle(.secondary)
      }
      ForEach(records) { row in
        GroupBox {
          VStack(alignment:.leading,spacing:8) {
            HStack {
              Text(row.strategy == "semantic" ? appText("context_settings.semantic_summary_7026fb8d0"):row.strategy.hasPrefix("external:") ? appText("context_settings.external_strategy_51d52952c"):appText("context_settings.recent_original_230778f8e")).fontWeight(.semibold)
              Spacer();Text(row.status == "committed" ? appText("context_settings.application_request_view_992441921"):row.status == "cancelled" ? appText("context_settings.synchronising_folder_ed17c9b79"):appText("context_settings.applied_04b0607b5")).foregroundStyle(.secondary)
            }
            Text(appText("context_settings.unk_bytes_sources_request_info_731ba3522", "\(row.beforeBytes)", "\(row.afterBytes)", "\(row.sourceCount)")).font(.callout)
            Text(appText("context_settings.input_measure_utf_bytes_estima_d3a6c0ed8")).font(.caption).foregroundStyle(.secondary)
            Text(appText("context_settings.source_summary_0ab255454", "\(row.sourceHash)")).font(.caption2.monospaced()).textSelection(.enabled)
            Button(appText("context_settings.view_record_source_aa968c4fc")) {
              guard let chat = store.selected else { return }
              let identity = store.identityEpoch
              // 关闭后立即重开同一条记录时，记录编号与聊天都相同，仍需区分两次读取。
              let request = UUID()
              sourceRequest = (request, chat, identity)
              reading = row; summary = ""; sourceError = ""; sources=[];choosingSources=false
              previewSource = nil
              selectedSources = store.reincludeSelections[chat].flatMap { $0.record==row.id ? Set($0.digests):nil } ?? []
              store.workspaceRequest(["op":"context.sources","chat":chat,"id":row.id],as:[ContextSource].self){result in
                guard sourceRequest?.id == request, reading?.id == row.id,
                      store.selected == chat, store.identityEpoch == identity else { return }
                sources = result.data ?? []
                if result.error == "context_source_budget" {
                  sourceError = appText("context_settings.time_original_version_a855be276")
                } else if !result.ok {
                  sourceError = appText("context_settings.couldnt_read_source_compaction_go_41c34f80e")
                }
              }
              store.workspaceRequest(["op":"context.record","chat":chat,"id":row.id],as:String.self) { result in
                guard sourceRequest?.id == request, reading?.id == row.id,
                      store.selected == chat, store.identityEpoch == identity else { return }
                summary = result.ok ? (result.data ?? "") : appText("context_settings.couldnt_read_record_820ae03c3")
              }
            }
            if !row.error.isEmpty {Text(row.error).font(.caption).foregroundStyle(.orange)}
          }.padding(10)
        }
      }
      if !error.isEmpty {Text(error).foregroundStyle(.red)}
    }
    .alert(appText("context_settings.remove_history_pictures_follow_519f6a07c"),isPresented:$confirmOmitImages){
      Button(appText("common.cancel"),role:.cancel){}
      Button(appText("extensions.enable_f4f0ead11")){store.contextPreferences.omitHistoryImages=true}
    } message:{Text(appText("context_settings.previous_round_sent_only_3b3078fd2"))}
    .sheet(item: $reading) { row in
      VStack(alignment: .leading, spacing: 18) {
        Text(appText("context_settings.context_record_ea0957798")).font(.title2.bold())
        Text([row.strategy == "semantic" ? appText("context_settings.semantic_summary_recent_origin_b19425722") : row.strategy.hasPrefix("external:") ? appText("context_settings.external_strategy_51d52952c") : appText("context_settings.recent_original_230778f8e"),
              Date(timeIntervalSince1970: Double(row.created)).formatted(date: .abbreviated, time: .shortened)]
          .joined(separator: " · ")).foregroundStyle(.secondary)
        HStack(spacing: 12) {
          metric(String(row.beforeBytes), appText("context_settings.before_sorting_bytes_8d1d7ba2b"))
          metric(String(row.afterBytes), appText("context_settings.collapse_bytes_3ed76e6a5"))
          metric(String(row.sourceCount), appText("context_settings.source_message_e3862fc0f"))
        }
        if !sourceError.isEmpty { Text(sourceError).foregroundStyle(.orange) }
        if let previewSource {
          Text(appText("context_settings.full_original_141c00073")).font(.headline)
          ScrollView {
            Text(verbatim: previewSource.text)
              .textSelection(.enabled)
              .frame(maxWidth: .infinity, alignment: .leading)
              .accessibilityIdentifier("context.source.fullText")
          }
          HStack {
            Button(appText("context_settings.return_original_selection_ef0310053")) { self.previewSource = nil }
            Spacer()
          }
        } else if choosingSources {
          Text(appText("context_settings.select_original_language_7ac8489ac")).font(.headline)
          ScrollView {
            VStack(alignment: .leading, spacing: 12) {
              ForEach(sources) { item in
                VStack(alignment: .leading, spacing: 4) {
                  Toggle(isOn: Binding(
                    get: { selectedSources.contains(item.selectionKey) },
                    set: { if $0 { selectedSources.insert(item.selectionKey) } else { selectedSources.remove(item.selectionKey) } }
                  )) {
                    Text(item.text).lineLimit(6).textSelection(.enabled)
                  }.toggleStyle(.checkbox)
                  Button(appText("context_settings.view_full_original_44317971a")) { previewSource = item }
                    .accessibilityIdentifier("context.source.preview.\(item.seq)")
                }
              }
            }
          }
          HStack {Button(appText("context_settings.synchronising_folder_04fcfa015")){choosingSources=false};Spacer();Button(appText("context_settings.apply_selection_750ad390e")){
            guard let chat = store.selected, let request = sourceRequest,
                  request.chat == chat, request.epoch == store.identityEpoch, reading?.id == row.id
            else { reading = nil; return }
            store.reincludeSelections[chat]=selectedSources.isEmpty ? nil : ContextSourceSelection(record:row.id,digests:selectedSources.sorted())
            reading=nil
          }.disabled(selectedSources.count>32)}
          if selectedSources.count > 32 {
            Text(appText("context_settings.maximum_included_77d3747b5", "\(selectedSources.count)"))
              .font(.callout).foregroundStyle(.secondary)
          }
        } else {
        Text(appText("context_settings.content_covered_summary_f6b3659b4")).font(.headline)
        ScrollView { Text(summary.isEmpty ? appText("context_settings.record_summarized_387e70ecb") : summary).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding(14) }
          .frame(maxWidth: .infinity).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
        Text(appText("context_settings.summary_may_omit_details_e5db02fce")).font(.callout).foregroundStyle(.secondary)
        Text(appText("context_settings.source_check_requests_e9ff25a25", "\(row.sourceCount)")).font(.caption)
        Text(row.sourceHash).font(.caption.monospaced()).textSelection(.enabled)
        HStack {
          Button(appText("context_settings.view_source_chat_f8ae56c0f")) {
            if let id = store.selected, store.openChat(id) { reading = nil; dismiss() }
          }
          Button(appText("context_settings.reincorporate_selected_origina_01fa80993")){choosingSources=true}.disabled(sources.isEmpty)
          Button(appText("context_settings.change_default_compression_pol_aef3c781c")) { reading = nil; openStrategies() }
          Spacer(); Button(appText("common.done")) { reading = nil }
        }
        }
      }.padding(26).frame(width: 720, height: 520).background(store.themeBackground)
    }
    .onAppear {
      reload()
      reloadStrategyInventory()
    }
    .onChange(of: store.selected) { _, _ in reload() }
    .onChange(of: store.identityEpoch) { _, _ in
      confirmOmitImages = false
      percentDraft = nil
      summaryDraft = nil
      reload()
      reloadStrategyInventory()
    }
    .onChange(of: store.contextPreferences.external) { _, _ in reloadStrategyInventory() }
    .onDisappear { strategyInventory = ContextStrategyInventory() }
  }
  // 整数输入先留在本页，避免半截数字或越界值进入自动保存。
  private func budgetField(_ title: String, id: String, hint: String, current: Int, range: ClosedRange<Int>,
                           draft: Binding<String?>, apply: @escaping (Int) -> Void) -> some View {
    let value = draft.wrappedValue.flatMap { ContextThreshold.integer($0, in: range) }
    let epoch = store.identityEpoch
    let commit = {
      guard store.identityEpoch == epoch, let text = draft.wrappedValue,
        let value = ContextThreshold.integer(text, in: range) else { return }
      apply(value)
      draft.wrappedValue = nil
    }
    return VStack(alignment: .leading, spacing: 4) {
      LabeledContent(title) {
        TextField(title, text: Binding(get: { draft.wrappedValue ?? String(current) }, set: { draft.wrappedValue = $0 }))
          .labelsHidden().frame(width: 100).onSubmit(commit)
          .help(hint).accessibilityHint(hint).accessibilityIdentifier(id)
        if draft.wrappedValue != nil {
          Button(appText("trajectory.apply_63c73c473"), action: commit).disabled(value == nil)
            .help(appText("context_settings.press_return_apply_changes_0544e7053"))
          Button(appText("common.cancel")) { draft.wrappedValue = nil }.help(appText("context_settings.discard_input_keep_value_da9a05792", "\(current)"))
        }
      }
      if draft.wrappedValue != nil && value == nil {
        Text(appText("context_settings.enter_integer_number_fd82f0d31", "\(range.lowerBound)", "\(range.upperBound)", "\(current)"))
          .font(.callout).foregroundStyle(.orange)
      }
    }
  }
  private func option<Control: View>(_ title: String, _ subtitle: String, @ViewBuilder control: () -> Control) -> some View {
    HStack(spacing: 20) {
      VStack(alignment: .leading, spacing: 5) {
        Text(title).font(.body.weight(.semibold))
        Text(subtitle).font(.callout).foregroundStyle(.secondary)
      }.frame(minWidth: 210, alignment: .leading)
        .fixedSize(horizontal: false, vertical: true).help(subtitle)
      Spacer(minLength: 0)
      // 策略和预算值必须可读。优先让左侧说明换行，给长译名留出宽度。
      control().layoutPriority(1).help(subtitle).accessibilityHint(subtitle)
    }.padding(16).toggleStyle(.switch)
  }
  private func metric(_ value: String, _ label: String) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      Text(value).font(.title2.weight(.semibold)).monospacedDigit()
      Text(label).font(.caption).foregroundStyle(.secondary)
    }.padding(14).frame(maxWidth: .infinity, alignment: .leading)
      .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
  }
  private func reload() {
    reading = nil
    sourceRequest = nil
    previewSource = nil
    sources = []
    selectedSources = []
    choosingSources = false
    sourceError = ""
    summary = ""
    records = []
    error = ""
    recordsRequest = nil
    let identity = store.identityEpoch
    guard let id=store.selected else {return}
    let request = UUID()
    recordsRequest = request
    store.workspaceRequest(["op":"context.records","chat":id],as:[CompactionRecord].self) { result in
      guard recordsRequest == request, store.identityEpoch == identity, store.selected == id else {return}
      recordsRequest = nil
      if result.ok {records=result.data ?? [];error=""} else {error=store.workspaceError(result.error)}
    }
  }
}

struct ContextStrategiesView: View {
  @EnvironmentObject var store: WorkspaceStore
  let goBack: () -> Void
  private struct Candidate: Identifiable {
    let url: URL
    let manifest: ExtensionManifest
    var id: URL { url }
  }
  @State private var candidate: Candidate?
  @State private var compatibility: CompatibilityStatus?
  @State private var showModelRequirements = false
  @State private var strategyInventory = ContextStrategyInventory()
  @State private var issue=""
  private var extensions: [ExtensionRow] { strategyInventory.rows(for: store.identityEpoch) ?? [] }
  private func reloadExtensions() {
    store.extensionRequest(["op":"compat.status"], as: CompatibilityStatus.self) { compatibility = $0.data }
    reloadStrategyInventory()
  }

  private func reloadStrategyInventory() {
    readContextStrategies(store, inventory: $strategyInventory) { rows in
      if rows == nil { issue = appText("context_settings.couldnt_read_strategy_list_f71c9ba55") }
    }
  }

  private func chooseExternal(_ row: ExtensionRow) {
    let reference = ContextStrategyInventory.reference(for: row)
    guard ContextStrategyInventory.isAvailable(reference, in: extensions) else { return }
    let previousStrategy = store.contextPreferences.strategy
    let previousReference = store.contextPreferences.external
    readContextStrategies(store, inventory: $strategyInventory) { rows in
      guard store.contextPreferences.strategy == previousStrategy,
        store.contextPreferences.external == previousReference else { return }
      guard ContextStrategyInventory.isAvailable(reference, in: rows ?? []) else {
        issue = appText("context_settings.fixed_version_external_4f7e95c5a")
        return
      }
      issue = ""
      store.contextPreferences.external = reference
      store.contextPreferences.strategy = "external"
    }
  }
  private func install(host: String? = nil){
    let panel=NSOpenPanel();panel.canChooseDirectories=true;panel.canChooseFiles=false;panel.allowsMultipleSelection=false
    guard panel.runModal() == .OK,let url=panel.url else{return}
    installDirectory(url, host: host)
  }
  private func installDirectory(_ url: URL, host: String? = nil){
    let file=url.appendingPathComponent("dunlin.json")
    guard let size=try? file.resourceValues(forKeys:[.fileSizeKey]).fileSize, size<=65536,
          let data=try? Data(contentsOf:file),
          let manifest=try? JSONDecoder().decode(ExtensionManifest.self,from:data),
          manifest.contextStrategy == "extractive-v1" else {
      issue=appText("context_settings.directory_does_929e29cc4")
      return
    }
    if let host, manifest.engines.host != host {
      issue = appText("context_settings.select_compression_policy_6af1d5e5b")
      return
    }
    if manifest.engines.host == "node-dsh", compatibility?.healthy != true {
      issue = appText("context_settings.dsh_compatible_environment_nee_0707d964c")
      return
    }
    candidate=Candidate(url:url,manifest:manifest)
  }
  private func confirmInstall(_ url:URL){
    let epoch = store.identityEpoch
    let request = strategyInventory.request
    store.extensionRequest(["op":"extensions.import","path":url.path],as:[ExtensionRow].self){r in
      if r.ok {
        if let request, store.identityEpoch == epoch {
          _ = strategyInventory.receive(r.data, request: request, epoch: epoch)
        }
        issue = appText("context_settings.installed_confirm_permissions_ea3d22e5c")
      } else { issue = extensionReason(r.error ?? appText("catalog.installing_failed_a8581cc00")) }
    }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      Button(appText("context_settings.returns_context_compression_8dfee49d8"), action: goBack)
      ForEach(["semantic", "recent"], id: \.self) { id in
        HStack(spacing: 18) {
          VStack(alignment: .leading, spacing: 6) {
            Text(id == "semantic" ? appText("context_settings.semantic_summary_recent_origin_b19425722") : appText("context_settings.retain_complete_cycle_8ae57ea24")).font(.headline)
            Text(id == "semantic" ? appText("context_settings.retain_recent_details_old_hist_63256b5f7") : appText("context_settings.local_requests_sent_earlier_a50c0302c"))
              .foregroundStyle(.secondary)
          }
          Spacer()
          Button(store.contextPreferences.strategy == id ? appText("context_settings.selected_52eb49cfb") : appText("context_settings.select_ecf483701")) {
            store.contextPreferences.strategy = id
            reloadStrategyInventory()
          }.disabled(store.contextPreferences.strategy == id).accessibilityIdentifier("strategy.select." + id)
        }.padding(20).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      }
      HStack { Text(appText("context_settings.external_compression_policy_76bd8c4cb")).font(.headline);Spacer();Button(appText("context_settings.install_directory_97836d42c")){install()} }
      VStack(alignment: .leading, spacing: 0) {
        HStack(spacing: 18) {
          VStack(alignment: .leading, spacing: 5) {
            Text(appText("context_settings.dsh_compression_fit_5e6c2e77a")).font(.headline)
            Text(compatibility?.healthy == true
              ? appText("context_settings.fixed_version_policy_ba82ad1f3")
              : appText("context_settings.dsh_compatible_environment_nee_0707d964c")).foregroundStyle(.secondary)
          }
          Spacer()
          Button(appText("context_settings.install_directory_97836d42c")) { install(host: "node-dsh") }
            .disabled(compatibility?.healthy != true).accessibilityIdentifier("strategy.install.dsh")
        }.padding(16)
        Divider()
        HStack(spacing: 18) {
          VStack(alignment: .leading, spacing: 5) {
            Text("LLMLingua-2").font(.headline)
            Text(appText("context_settings.independent_python_environment_1a3dd16c0")).foregroundStyle(.secondary)
          }
          Spacer()
          Button(showModelRequirements ? appText("context_settings.collapse_details_0ae731251") : appText("context_settings.view_details_a748cc074")) { showModelRequirements.toggle() }
            .accessibilityIdentifier("strategy.details.llmlingua")
        }.padding(16)
        if showModelRequirements {
          Text(appText("context_settings.adaptor_weight_7a00fc7d9"))
            .font(.callout).foregroundStyle(.secondary).padding([.horizontal,.bottom], 16)
        }
      }.background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      if !extensions.contains(where:{$0.package=="dunlin-extractive"}) {
        HStack {
          VStack(alignment:.leading){Text(appText("context_settings.local_extract_c32f34366")).font(.headline);Text(appText("context_settings.independent_python_host_keep_o_1fd4c3395")).foregroundStyle(.secondary)}
          Spacer()
          Button(appText("context_settings.install_local_extracts_bfc3b9221")){
            if let url=Bundle.main.resourceURL?.appendingPathComponent("ContextStrategies/extractive"){installDirectory(url)}
          }.accessibilityIdentifier("strategy.install.extractive")
        }
      }
      ForEach(extensions.filter{$0.selected?.manifest.contextStrategy == "extractive-v1"}) { row in
        HStack {
          Text(row.package + " · " + row.version);Spacer()
          let reference = ContextStrategyInventory.reference(for: row)
          if ContextStrategyInventory.isAvailable(row) {
            let selected = store.contextPreferences.strategy == "external" && store.contextPreferences.external == reference
            Button(selected ? appText("context_settings.selected_52eb49cfb") : appText("context_settings.select_external_policy_49feba20e")) { chooseExternal(row) }
              .disabled(selected).accessibilityIdentifier("strategy.select." + row.package)
          } else {Button(appText("context_settings.go_enable_891874a7c")){store.settingsSection="插件"}}
        }
      }
      if !issue.isEmpty {Text(issue).foregroundStyle(.secondary)}
      Text(appText("context_settings.strategy_change_takes_effect_820b5ac6a")).font(.callout).foregroundStyle(.secondary)
    }.onAppear(perform: reloadExtensions)
      .onChange(of: store.identityEpoch) { _, _ in reloadExtensions() }
      .onDisappear { strategyInventory = ContextStrategyInventory() }
      .sheet(item:$candidate){ item in
        VStack(alignment:.leading,spacing:18) {
          Text(item.manifest.displayName ?? item.manifest.packageId).font(.title2.bold())
          Text(appText("context_settings.external_compression_strategy_de9dacd61")+item.manifest.version).foregroundStyle(.secondary)
          Label(appText("context_settings.keep_disabled_after_installati_613c2dacd"), systemImage: "info.circle").padding(14)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 9))
          Grid(alignment: .leading, horizontalSpacing: 18, verticalSpacing: 16) {
            GridRow { Text(appText("context_settings.implementation_environment_de9fe25fb")); Text(item.manifest.engines.host ?? appText("catalog.stated_524a0bd8b")) }
            GridRow { Text(appText("context_settings.package_version_8c73677f9")); Text(item.manifest.version) }
            GridRow { Text(appText("context_settings.content_access_9c80d7a93")); Text(appText("context_settings.earlier_language_selected_c45ec1de8")) }
            if !item.manifest.capabilities.isEmpty {
              GridRow { Text(appText("extensions.capacity_apply_a6a1d5271")); Text(item.manifest.capabilities.joined(separator: appText("common.list_separator"))) }
            }
            GridRow { Text(appText("context_settings.install_source_39a2339aa")); Text(item.url.path).lineLimit(3).textSelection(.enabled) }
          }.padding(16).frame(maxWidth: .infinity, alignment: .leading)
            .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
          Text(appText("context_settings.allows_confirm_ec22a90d4")).font(.callout).foregroundStyle(.secondary)
          HStack {Button(appText("common.cancel")){candidate=nil};Spacer();Button(appText("context_settings.confirm_installation_a0f42f891")){
            candidate=nil;confirmInstall(item.url)
          }.buttonStyle(.borderedProminent)}
        }.padding(24).frame(width:640,height:480).background(store.themeBackground)
      }
  }
}
