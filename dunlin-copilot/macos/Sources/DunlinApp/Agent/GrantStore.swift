import CDesktop
import SwiftUI
import AVFoundation
import AppKit
import Speech

extension WorkspaceStore {
  func reloadGrants(chat: String? = nil, before: Int64 = 0) {
    guard let chat = chat ?? selected, chat == selected, !chat.isEmpty else { return }
    if before != 0 {
      guard !grantsLoading, before == grantOlderCursor,
            currentGrants.contains(where: { $0.recordID == before }) else { return }
    }
    let token = UUID()
    let pageSize = 200
    grantRequestID = token
    grantsLoading = true
    readLocalView(["op": "grants.list", "chat": chat, "before": before, "limit": pageSize],
                  as: [StoredGrant].self) { result in
      guard self.grantRequestID == token, self.selected == chat else { return }
      self.grantsLoading = false
      guard result.ok, let rows = result.data else {
        self.error = self.workspaceError(result.error)
        return
      }
      let values = rows.map(\.record)
      if before == 0 { self.grants = values }
      else { self.grants.append(contentsOf: values) }
      self.grantOlderCursor = rows.count == pageSize ? rows.last?.id : nil
    }
  }
  func revokeGrant(_ record: GrantRecord, report: @escaping (ToolGrantReceipt) -> Void) {
    guard let id = record.recordID else { return }
    let owners = chatGrantCancellationOwners() + agentWorkers.values.map { box in
      GrantCancellationOwner(control: box.grantCancellation, cancel: { box.cancel() })
    }
    readLocalView(["op":"grants.list","recordID":id,"chat":record.chat],as:[StoredGrant].self) { reply in
      guard let current = reply.data?.first, reply.ok else {
        report(ToolGrantReceipt(grant:record, message:appText("grant.authorization_readable_d14b6f423"))); return
      }
      self.requestGrantStop(current.record, owners: owners) { message in report(ToolGrantReceipt(grant:current.record,message:message)) }
    }
  }
  private func requestGrantStop(_ grant: GrantRecord, owners: [GrantCancellationOwner],
                                report: @escaping (String) -> Void) {
    if grantIsActive(grant.status) {
      guard let id = grant.recordID, owners.contains(where: { $0.request(id) }) else {
        reloadGrants(chat: grant.chat)
        report(appText("grant.call_terminated_39167cc19"))
        return
      }
      report(appText("grant.tasks_which_5e392250b"))
      return
    }
    if busy {report(appText("grant.permission_call_no_longer_valid_83e603bc0"));return}
    guard let id=grant.recordID else{return}
    workspaceRequest(["op":"grants.revoke","id":id],as:[String:String].self) { result in
      if result.ok, result.data?["state"] == "already_inactive" {report(appText("grant.authorization_call_4b6cf7f7b"))}
      else if result.ok {report(appText("grant.call_still_being_03a95e497"))}
      else {report(self.workspaceError(result.error))}
    }
  }
}
func grantStatus(_ grant:GrantRecord)->String {
  grantStatusText(status:grant.status,allowed:grant.allowed)
}
private extension StoredGrant {
  var record: GrantRecord {
    GrantRecord(chat: chat, tool: tool, arguments: arguments, allowed: allowed,
      date: Date(timeIntervalSince1970: Double(started)), recordID: id, status: status,
      waitMs: waitMs, decided: decided, ended: ended, origin: origin, execution: execution, audit: audit)
  }
}

struct GrantSettings: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var history = false
  @State private var result: ToolGrantReceipt?
  @State private var rows: [StoredGrant] = []
  @State private var more = false
  @State private var loading = false
  @State private var error = ""
  @State private var readID = UUID()
  @State private var filterChat = ""
  @State private var filterStatus = ""
  @State private var filterTool = ""
  @State private var toolInput = ""
  @State private var originKind = ""
  @State private var originSource = ""
  @State private var originPackage = ""
  @State private var capability = ""
  @State private var executionStatus = ""
  @State private var sourceInput = ""
  @State private var packageInput = ""
  @State private var capabilityInput = ""
  @State private var applicationBatch: ApplicationGrantBatch?
  @State private var platformSnapshot = UUID()

  private var filterKey: [String] {
    [history ? "history" : "active", filterChat, filterStatus, filterTool,
     originKind, originSource, originPackage, capability, executionStatus]
  }
  private func applyTextFilters() {
    filterTool = toolInput.trimmingCharacters(in: .whitespacesAndNewlines)
    originSource = sourceInput.trimmingCharacters(in: .whitespacesAndNewlines)
    originPackage = packageInput.trimmingCharacters(in: .whitespacesAndNewlines)
    capability = capabilityInput
  }
  private func clearFilters() {
    filterChat = ""; filterStatus = ""; filterTool = ""; toolInput = ""
    originKind = ""; originSource = ""; originPackage = ""; capability = ""; executionStatus = ""
    sourceInput = ""; packageInput = ""; capabilityInput = ""
  }

  private func load(before: Int64 = 0) {
    let id = UUID()
    let queryKey = filterKey, epoch = store.identityEpoch
    readID = id
    loading = true
    store.readLocalView(["op": "grants.list", "scope": history ? "history" : "active",
                         "chat": filterChat, "tool": filterTool, "status": filterStatus,
                         "originKind": originKind, "originSource": originSource,
                         "originPackage": originPackage, "capability": capability,
                         "executionStatus": executionStatus,
                         "before": before, "limit": 200], as: [StoredGrant].self) { reply in
      guard readID == id, filterKey == queryKey, store.identityEpoch == epoch else { return }
      loading = false
      guard reply.ok, let page = reply.data else {
        error = reply.error == "invalid_grant_filter"
          ? appText("grant.filter_condition_invalid_ab729158e") : store.workspaceError(reply.error)
        return
      }
      error = ""
      if before == 0 { rows = page } else { rows.append(contentsOf: page) }
      more = page.count == 200
    }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      HStack {
        Text(appText("grant.app_permissions_5b285e79f")).font(.headline)
        Spacer()
        Button(appText("grant.unauthorise_all_applications_0be7b6e6d"), role: .destructive) {
          applicationBatch = store.makeApplicationGrantBatch()
        }.disabled(store.handle == nil || store.pendingIdentitySwitch != nil || store.terminating)
          .accessibilityIdentifier("grant.batch.all")
      }
      Picker(appText("grant.authorized_status_3ca40a586"), selection: $history) {
        Text(appText("grant.force_317c984c9")).tag(false)
        Text(appText("grant.history_5467922dc")).tag(true)
      }.labelsHidden().pickerStyle(.segmented).fixedSize().accessibilityIdentifier("grant.state")
      PlatformGrantList(history: history).id(platformSnapshot)
      Text(appText("grant.tool_call_authorization_da75074d1")).font(.headline)
      HStack(spacing: 16) {
        Picker(appText("agent_collaboration.source_chat_f03c42e84"), selection: $filterChat) {
          Text(appText("grant.chat_all_a03e13b42")).tag("")
          ForEach(store.chats) { Text($0.title).tag($0.id) }
          if !filterChat.isEmpty && !store.chats.contains(where: { $0.id == filterChat }) {
            Text(appText("grant.removed_loaded_chats_009ef0040")).tag(filterChat)
          }
        }.frame(maxWidth: .infinity).accessibilityIdentifier("grant.filter.chat")
        Picker(appText("grant.call_status_62705e953"), selection: $filterStatus) {
          Text(appText("grant.all_status_0a379c1e7")).tag("")
          Text(appText("grant.pending_approval_150fec929")).tag("awaiting")
          Text(appText("grant_cancellation.call_only_7195ff8b1")).tag("issued_once")
          Text(appText("grant_cancellation.rejected_f098218a3")).tag("denied")
          Text(appText("grant_cancellation.single_expired_1fd6373aa")).tag("expired")
          Text(appText("grant.interrupted_pending_reconcilia_8eb113438")).tag("interrupted")
        }.frame(maxWidth: .infinity).accessibilityIdentifier("grant.filter.status")
      }.pickerStyle(.menu)
      observationFilters
      HStack {
        TextField(appText("grant.tool_name_exact_match_c9be5f3e4"), text: $toolInput)
          .accessibilityIdentifier("grant.filter.tool")
          .onSubmit(applyTextFilters)
        TextField(appText("grant.capability_name_exact_match_7fbdb0cf4"), text: $capabilityInput)
          .accessibilityIdentifier("grant.filter.capability").onSubmit(applyTextFilters)
        Button(appText("grant.filter_b5f15473f"), action: applyTextFilters)
          .accessibilityIdentifier("grant.filter.apply")
        Button(appText("grant.clear_filter_657d9cbf4"), action: clearFilters)
          .disabled(filterKey.dropFirst().allSatisfy(\.isEmpty) &&
                    [toolInput, sourceInput, packageInput, capabilityInput].allSatisfy(\.isEmpty))
          .accessibilityIdentifier("grant.filter.clear")
      }
      Text(appText("grant.filter_only_affects_09fdffdab"))
        .font(.callout).foregroundStyle(.secondary)
      ForEach(rows, id: \.id) { row in
        let grant = row.record
        HStack(spacing: 16) {
          VStack(alignment: .leading, spacing: 5) {
            Text(row.tool).fontWeight(.semibold)
            Text(store.chats.first { $0.id == row.chat }?.title ?? appText("grant.dialogue_which_belongs_9c24e7f68"))
              .font(.callout).foregroundStyle(.secondary)
            Button(appText("grant.just_watch_chat_bbb7ca71f")) { filterChat = row.chat }
              .buttonStyle(.link).accessibilityIdentifier("grant.filter.source.\(row.id)")
            ToolGrantObservationView(grant: grant)
            if let origin = row.origin, origin.kind != "unrecorded" {
              Button(appText("grant.look_source_only_437c4e4d4")) {
                originKind = origin.kind; originSource = origin.source; originPackage = origin.package
                sourceInput = origin.source; packageInput = origin.package
              }.buttonStyle(.link).accessibilityIdentifier("grant.filter.origin.\(row.id)")
            }
            DisclosureGroup(appText("grant.call_parameters_93410c30c")) {
              Text(row.arguments).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
            }.font(.callout)
          }
          Spacer()
          VStack(alignment: .trailing, spacing: 4) {
            Text(grantStatus(grant)).font(.callout)
            if row.allowed && row.decided > 0 {
              if row.ended > 0 { Text(appText("grant.authorized_duration_seconds_a06ac810a", "\(max(0, row.ended-row.decided))")) }
              else { Text(Date(timeIntervalSince1970: Double(row.decided)), style: .timer).monospacedDigit() }
            }
            Text(grant.date, format: .dateTime).help(appText("workspace.confirm_waiting_seconds_610370124", String(format: "%.1f", Double(row.waitMs) / 1000)))
          }.font(.caption).foregroundStyle(.secondary)
          Button(history ? appText("grant.check_undo_status_716f1ab2a") : appText("grant.undo_926a50b98")) {
            store.revokeGrant(grant) { result = $0; load() }
          }.accessibilityIdentifier("grant.inspect.\(row.id)")
        }.padding(.horizontal, 18).padding(.vertical, 12)
          .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 9))
      }
      if !error.isEmpty {
        HStack { Text(error).foregroundStyle(.red); Button(appText("common.retry")) { load() } }
      } else if rows.isEmpty && !loading {
        Text(history ? appText("grant.no_historical_tool_permission_matching_4c3ae1b39") : appText("grant.valid_tool_authorization_217d50332"))
          .font(.callout).foregroundStyle(.secondary)
      }
      if more, let last = rows.last {
        Button(appText("grant.loading_earlier_records_5164b0352")) { load(before: last.id) }.disabled(loading)
      }
      if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy") {
        Link(appText("grant.system_microphones_cameras_aut_7f84de74e"), destination: url).font(.callout)
      }
    }.onAppear { load() }
      .onChange(of: filterKey) { _, _ in rows = []; more = false; load() }
      .onChange(of: store.identityEpoch) { _, _ in
        applicationBatch?.invalidate(); applicationBatch = nil
        rows = []; more = false; result = nil
        clearFilters()
        load()
      }
      .onDisappear { readID = UUID(); loading = false; applicationBatch?.invalidate() }
      .onChange(of: store.busy) { _, _ in load() }
      .onReceive(Timer.publish(every: 2, on: .main, in: .common).autoconnect()) { _ in
        if store.busy && !history && !loading && !more { load() }
      }.grantResult($result)
      .sheet(item: $applicationBatch, onDismiss: {
        // 两份列表各自读取。批量撤销返回后不能继续用打开前的账号状态和重试版本。
        platformSnapshot = UUID()
        load()
      }) { batch in
        ApplicationGrantBatchView(batch: batch)
      }
  }
  private var observationFilters: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack(spacing: 16) {
        Picker(appText("grant.source_type_38e1e77b3"), selection: $originKind) {
          Text(appText("grant.all_sources_9f357adb6")).tag("")
          Text(appText("grant.host_tool_8c0c2a0ef")).tag("host")
          Text(appText("settings.plugins")).tag("extension")
          Text(appText("grant.mcp_services_6b3549933")).tag("mcp")
          Text(appText("grant.source_recorded_cd71343e5")).tag("unrecorded")
        }.accessibilityIdentifier("grant.filter.originKind")
        Picker(appText("grant.implementation_800018518"), selection: $executionStatus) {
          Text(appText("grant.status_implementation_e15ddc853")).tag("")
          Text(appText("grant.started_541e65533")).tag("not_started")
          Text(appText("agent_collaboration.under_implementation_8f38fd93b")).tag("running")
          Text(appText("grant.waiting_settlement_48e294edd")).tag("settling")
          Text(appText("agent_collaboration.completed_f28461bb4")).tag("completed")
          Text(appText("agent_collaboration.canceled_a37778f17")).tag("cancelled")
          Text(appText("grant.unauthorized_3558a48a5")).tag("denied")
          Text(appText("grant.execution_failed_9344597ef")).tag("execution_failed")
          Text(appText("grant.tool_failed_a6c975c05")).tag("failed")
          Text(appText("grant.timeout_73ce15fee")).tag("timeout")
          Text(appText("grant.result_unknown_fb7e71452")).tag("unknown")
          Text(appText("grant.interrupted_pending_reconcilia_8eb113438")).tag("interrupted")
          Text(appText("grant.results_yet_faca3713a")).tag("unconfirmed")
          Text(appText("grant.implementation_recorded_62f0892a7")).tag("unrecorded")
        }.accessibilityIdentifier("grant.filter.execution")
      }.pickerStyle(.menu)
      HStack {
        TextField(appText("grant.source_id_exact_match_9b41576ba"), text: $sourceInput)
          .accessibilityIdentifier("grant.filter.originSource").onSubmit(applyTextFilters)
        TextField(appText("grant.plugin_package_name_optional_22144daf5"), text: $packageInput)
          .accessibilityIdentifier("grant.filter.originPackage").onSubmit(applyTextFilters)
      }
    }
  }
}

struct ToolGrantObservationView: View {
  let grant: GrantRecord
  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      Text(grant.origin?.label ?? appText("grant.source_recorded_3b310b297"))
      if let capability = grant.origin?.capability, !capability.isEmpty {
        Text(appText("grant.capacity_4237fcaee", "\(capability)"))
      }
      Text(appText("grant.implementation_799aaa03d", "\(grant.execution?.label ?? appText("grant.status_implementation_recorded_b3cac1e25"))"))
      if let audit = grant.audit {
        switch audit.via {
        case "host_policy": Text(appText("grant.authorisation_help_me_approve_78763c2c7"))
        case "model_review": Text(appText("grant.modifier_model_evaluation_0d5117265"))
        case "turn_class": Text(appText("grant.method_authorization_similar_m_e62e23e09"))
        default: Text(appText("grant.method_authorization_approval_2a3f72539"))
        }
        if audit.via == "host_policy" {
          Text(appText("grant.dunlin_objectives_terms_286392b99"))
        } else if let reason = audit.reason {
          Text(appText("grant.reason_evaluation_1363f7217", "\(reason)"))
        }
        if let risk = audit.riskClass { Text(appText("grant.risk_category_71a5927ff", "\(risk)")) }
        Text((audit.via == "model_review" ? appText("grant.review_period_c6705dadd") : appText("grant.first_time_627f0d702")) + "\(Date(timeIntervalSince1970: Double(audit.firstApprovedAt) / 1000).formatted()) · \(audit.approvedBy)")
      }
    }.font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
  }
}

struct ToolGrantReceipt: Identifiable {
  let grant: GrantRecord
  let message: String
  var id: Int64 { grant.recordID ?? -1 }
}

extension View {
  func grantResult(_ result: Binding<ToolGrantReceipt?>) -> some View {
    sheet(item: result) { ToolGrantReceiptView(receipt: $0) }
  }
}

private struct ReceiptLine: View {
  let label: String
  let value: String
  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 24) {
      Text(label).fontWeight(.medium); Spacer(minLength: 16)
      Text(value).foregroundStyle(.secondary).multilineTextAlignment(.trailing).textSelection(.enabled)
    }.padding(.vertical, 9)
  }
}

private struct ToolGrantReceiptView: View {
  @Environment(\.dismiss) private var dismiss
  @EnvironmentObject var store: WorkspaceStore
  let receipt: ToolGrantReceipt
  @State private var current: StoredGrant?
  @State private var issue = ""
  @State private var loading = false
  @State private var stopMessage = ""
  private var grant: GrantRecord { current?.record ?? receipt.grant }
  private var active: Bool { grantIsActive(grant.status) }
  private func refresh() {
    guard !loading else { return }; loading = true
    store.readLocalView(["op":"grants.list","recordID":receipt.id,"chat":receipt.grant.chat],as:[StoredGrant].self) { reply in
      loading = false
      if reply.ok, let saved = reply.data?.first { current = saved; issue = "" }
      else { issue = appText("grant.authorization_records_f5ff482fe") }
    }
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      Text(appText("grant.permissiond_outcome_0cc7e71c1")).font(.title2.weight(.semibold))
      Text(grant.tool).font(.headline)
      ToolGrantObservationView(grant: grant)
      Text(active ? (stopMessage.isEmpty ? receipt.message : stopMessage) : appText("grant.call_over_documents_2d51a0eb3"))
        .foregroundStyle(.secondary).fixedSize(horizontal:false,vertical:true)
      VStack(spacing: 0) {
        ReceiptLine(label:appText("grant.application_authorized_376833c1c"),value:grantStatus(grant)); Divider()
        ReceiptLine(label:appText("grant.scope_authorization_b8cd22094"),value:appText("grant.limit_tool_call_bb021516a")); Divider()
        ReceiptLine(label:appText("grant.start_time_6a9906c79"),value:grant.date.formatted())
        if grant.decided > 0 {
          Divider()
          if grant.ended > 0 { ReceiptLine(label:appText("grant.grant_duration_dde249789"),value:appText("grant.seconds_523fb6184", "\(max(0,grant.ended-grant.decided))")) }
          else if active { TimelineView(.periodic(from:.now,by:1)){time in
            ReceiptLine(label:appText("grant.grant_duration_dde249789"),value:appText("grant.seconds_523fb6184", "\(max(0,Int64(time.date.timeIntervalSince1970)-grant.decided))"))
          }}
        }
      }.padding(.horizontal,16).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
      if !issue.isEmpty {Text(issue).foregroundStyle(.orange)}
      HStack {
        if !issue.isEmpty { Button(appText("grant.re_check_710b1958f"),action:refresh) }
        else if active { Button(appText("grant.recheck_stop_33353fe9a")) {
          store.revokeGrant(grant){ next in stopMessage=next.message;refresh() }
        }.disabled(loading) }
        Spacer();Button(appText("grant.return_authorization_record_33b5b0359")){dismiss()}.keyboardShortcut(.defaultAction)
      }
    }.padding(26).frame(width:540).onAppear(perform:refresh)
      .onReceive(Timer.publish(every:1,on:.main,in:.common).autoconnect()) { _ in
        if active && issue.isEmpty { refresh() }
      }
  }
}

struct PlatformGrant:Decodable,Identifiable {
  let id:String,chat:String,protocolName:String,scope:String,state:String
  let started:Int64,expires:Int64,revoked:Int64
  let generation:Int64?
  let sequence:Int64?
  enum CodingKeys:String,CodingKey {case id,chat,scope,state,started,expires,revoked,generation,sequence;case protocolName="protocol"}

  // Only an explicit action on the displayed revision may reach the broker.
  var revokeGeneration: Int64? {
    guard let generation, generation >= 0, generation < Int64.max,
          ["active", "expired", "retry", "needs_user"].contains(state) else { return nil }
    return generation
  }

  static func listRequest(chat: String?) -> [String: String] {
    var request = ["op": "grants.platform.list"]
    if let chat { request["chat"] = chat }
    return request
  }
}
private struct RevocationAttempt: Decodable, Identifiable {
  let generation: Int64
  let started: Int64
  let state: String
  var id: Int64 { generation }
}

private struct RevocationHistory: View {
  @EnvironmentObject var store: WorkspaceStore
  let grant: PlatformGrant
  @State private var attempts: [RevocationAttempt] = []
  @State private var requestID = UUID()
  @State private var error = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      if !attempts.isEmpty {
        Text(appText("grant.undo_attempts_3c92e39c7")).font(.headline)
        ScrollView {
          VStack(alignment: .leading, spacing: 6) {
            ForEach(attempts) { attempt in
              HStack {
                Text(appText("grant.text_13b637356", "\(attempt.generation)", "\(outcome(attempt.state))"))
                Spacer()
                Text(Date(timeIntervalSince1970: Double(attempt.started)), format: .dateTime)
                  .font(.caption).foregroundStyle(.secondary)
              }.accessibilityIdentifier("grant.attempt.\(attempt.generation)")
            }
          }
        }.frame(height: min(160, CGFloat(attempts.count) * 30))
      }
      if !error.isEmpty { Text(error).font(.callout).foregroundStyle(.orange) }
    }.onChange(of: "\(grant.id)/\(grant.state)/\(grant.generation ?? 0)", initial: true) { _,_ in
      let selected=UUID();requestID=selected
      store.readLocalView(["op":"grants.platform.attempts","id":grant.id], as:[RevocationAttempt].self) { result in
        guard selected==requestID else { return }
        attempts=result.data ?? [];error=result.ok ? "" : appText("grant.unable_read_attempt_03cf2a73f")
      }
    }
  }
  private func outcome(_ state: String) -> String {
    switch state {
    case "revoked": return grant.protocolName == "oauth-revocation" ? appText("grant.service_provider_confirmed_db2a1e4a8") : appText("grant.system_confirmed_revocation_5e597a5d8")
    case "retry": return appText("grant.unsuccessful_retryable_88fb0f215")
    case "needs_user": return appText("grant.needs_manual_processing_8592bd61c")
    case "revoking": return appText("grant.undoing_ongoing_e9e819e21")
    default: return appText("grant.withdrawal_results_pending_b15fc9c1c")
    }
  }
}

private struct RemoteAccountSecret: Codable {
  let endpoint: String
  let token: String
}

extension WorkspaceStore {
  private func accountKey(_ id: String) -> String {
    "oauth/" + (currentIdentity?.id ?? "local") + "/" + id
  }
  func recordAccount(chat: String, name: String, endpoint: String, token: String,
                     completion: @escaping (Bool) -> Void) {
    guard !busy, let handle, !token.isEmpty, !name.isEmpty,
          let data = try? JSONEncoder().encode(RemoteAccountSecret(endpoint:endpoint, token:token)),
          let secret = String(data:data,encoding:.utf8) else { completion(false); return }
    let epoch = identityEpoch, id = UUID().uuidString, key = accountKey(id)
    queue.async {
      let saved = saveCredential(key, secret)
      let ok = saved && dc_remote_account_record(handle.raw,id,chat,name,endpoint,Int64(Date().timeIntervalSince1970)+86400) != 0
      if saved && !ok, let current = try? readCredential(key, allowInteraction:false).get(),
         current.utf8.elementsEqual(secret.utf8) {
        _ = saveCredential(key,"",allowInteraction:false)
      }
      DispatchQueue.main.async { if self.identityEpoch == epoch { completion(ok) } }
    }
  }
  func revokePlatformGrant(_ row: PlatformGrant,
                           completion: @escaping (WorkspaceReply<[PlatformGrant]>) -> Void) {
    guard let generation = row.revokeGeneration else {
      completion(WorkspaceReply(ok:false, error:"grant_requires_review", data:nil))
      return
    }
    guard row.protocolName == "oauth-revocation" else {
      let query: [String: Any] = ["op":"grants.platform.revoke", "id":row.id, "expectedGeneration":generation]
      workspaceRequest(query,as:[PlatformGrant].self,completion:completion)
      return
    }
    guard let handle else {completion(WorkspaceReply(ok:false,error:"permission_store_unavailable",data:nil));return}
    let key = accountKey(row.id), epoch = identityEpoch
    queue.async {
      let submitted = try? readCredential(key, allowInteraction: false).get()
      let saved = submitted.flatMap { $0.data(using:.utf8) }
        .flatMap { try? JSONDecoder().decode(RemoteAccountSecret.self,from:$0) }
      let raw: UnsafeMutablePointer<CChar>?
      if let saved {
        raw = dc_remote_account_revoke_generation(handle.raw,row.id,saved.endpoint,saved.token,generation)
      } else {
        raw = dc_remote_account_stop_local_generation(handle.raw,row.id,generation)
      }
      let result = self.decode(raw,as:[PlatformGrant].self)
      if saved != nil, let submitted, let result {
        var confirmed = result.first { $0.id == row.id }
        // 全局列表可能没有当前聊天里较早的授权，需按这条授权单独核实。
        if confirmed == nil,
          let request = try? JSONSerialization.data(withJSONObject: ["op":"grants.platform.page","id":row.id,"limit":1]) {
          let raw = dc_workspace_request(handle.raw, String(decoding: request, as: UTF8.self))
          let scoped = self.decode(raw, as: WorkspaceReply<PlatformGrantPage>.self)
          if scoped?.ok == true { confirmed = scoped?.data?.items.first { $0.id == row.id } }
        }
        // 远端应答只证明这一代撤销。沿用当前身份的单写者串行队列，静默复读，
        // 遇到同键换值或钥匙串锁定时保留现值，既不再次弹窗，也不重发撤销。
        if let confirmed, confirmed.state == "revoked", confirmed.generation == generation + 1,
           confirmed.chat == row.chat, confirmed.protocolName == row.protocolName,
           confirmed.started == row.started, confirmed.scope == row.scope,
           let current = try? readCredential(key, allowInteraction:false).get(),
           current.utf8.elementsEqual(submitted.utf8) {
          _ = saveCredential(key, "", allowInteraction:false)
        }
      }
      DispatchQueue.main.async {
        if self.identityEpoch==epoch { completion(WorkspaceReply(ok:result != nil,error:result == nil ? "remote_revoke_failed" : nil,data:result)) }
      }
    }
  }
}

struct PlatformGrantList: View {
  var chat: String? = nil
  var history: Bool? = nil
  @EnvironmentObject private var store: WorkspaceStore

  private struct Scope: Hashable {
    let epoch: Int64
    let chat: String?
  }

  var body: some View {
    PlatformGrantContent(chat: chat, history: history)
      .id(Scope(epoch: store.identityEpoch, chat: chat))
  }
}

private struct PlatformGrantContent: View {
  let chat: String?
  let history: Bool?
  @State private var clockNow=Int64(Date().timeIntervalSince1970)
  private var visibleRows:[PlatformGrant] {rows.filter {row in
    guard let history else{return true}
    return history != (row.state == "active" && clockNow<row.expires)
  }}
  @EnvironmentObject var store:WorkspaceStore
  @State private var rows:[PlatformGrant]=[]
  @State private var error=""
  @State private var pending:PlatformGrant?
  @State private var receipt:PlatformGrant?
  @State private var receiptError=""
  @State private var revoking=false
  @State private var addingAccount=false
  @State private var accountName=""
  @State private var accountEndpoint=""
  @State private var accountToken=""
  @State private var batchSelection:[PlatformGrant]=[]
  @State private var batchConfirmation=false
  @State private var batchPresented=false
  @State private var batchResults:[PermissionRevokeItem]=[]
  @State private var batchStopped=false
  @State private var alive=false
  @State private var readID = UUID()

  private var batchSummary: String {
    let skipped = batchResults.count(where: \.skipped)
    let settled = batchResults.count - skipped
    let progress = appText("grant.items_settled_fad8a8147", "\(settled)", "\(batchSelection.count)")
    return skipped == 0 ? progress : progress + appText("grant.items_implemented_4228a210e", "\(skipped)")
  }

  var body:some View {
    VStack(alignment:.leading,spacing:12) {
      if let chat, !chat.isEmpty {
        Button(appText("grant.associated_remote_account_numb_08213dea6")) { addingAccount=true }.disabled(revoking || store.busy)
      }
      if !visibleRows.isEmpty {
        HStack {
          Text(appText("grant.account_system_permissions_f53fb2280")).font(.headline);Spacer()
          Button(appText("grant.batch_undo_59ecc07c0")) {
            batchSelection=visibleRows.filter{$0.revokeGeneration != nil};batchConfirmation=true
          }.disabled(store.busy || revoking || !visibleRows.contains{$0.revokeGeneration != nil})
        }
        Text(appText("grant.try_9736d6b4e")).font(.caption).foregroundStyle(.secondary)
        ForEach(visibleRows) {row in
          let camera=row.id.hasSuffix("-camera"),speech=row.id.hasSuffix("-speech")
          GroupBox {
            HStack {
              VStack(alignment:.leading,spacing:6) {
                Label(row.protocolName == "oauth-revocation" ? row.scope : speech ? appText("application_grant_batch.local_voice_recognition_6f46260ad"):camera ? appText("application_grant_batch.camera_fac308fba"):appText("application_grant_batch.microphone_714cac30e"),systemImage:row.protocolName == "oauth-revocation" ? "person.crop.circle" : speech ? "text.bubble":camera ? "video":"mic")
                Text(Date(timeIntervalSince1970:Double(row.started)),format:.dateTime).font(.caption).foregroundStyle(.secondary)
                Text(state(row)).font(.caption).foregroundStyle(.secondary)
                TimelineView(.periodic(from:.now,by:1)) {timeline in
                  let now=Int64(timeline.date.timeIntervalSince1970)
                  if row.state == "active" && now<row.expires {
                    Text(appText("grant.application_authorized_6c448217f", "\(max(0,now-row.started))", "\(max(0,row.expires-row.started))"))
                      .font(.caption).foregroundStyle(.secondary)
                  } else if row.revoked>0 {
                    Text(appText("grant.revocation_confirmed_ac657b4b9", "\(Date(timeIntervalSince1970:Double(row.revoked)).formatted())"))
                      .font(.caption).foregroundStyle(.secondary)
                  } else {
                    Text(appText("grant.application_authorization_ee5d8def7", "\(Date(timeIntervalSince1970:Double(row.expires)).formatted())"))
                      .font(.caption).foregroundStyle(.secondary)
                  }
                }
              }
              Spacer()
              if row.state == "needs_user" && row.protocolName == "macos-tcc" {Button(appText("application_grant_batch.open_system_settings_0407dbdaf")) {openPrivacy(camera,speech:speech)}}
              if row.state != "active" {Button(appText("grant.view_results_d06bc6efd")){receiptError="";receipt=row}.accessibilityIdentifier("grant.receipt."+row.id)}
              Button(row.state == "revoked" ? appText("grant.undoed_fef96e34f"):row.state == "retry" ? appText("grant.retry_undo_be8e14be8"):appText("grant.revoke_permission_203a0c286")) {pending=row}.disabled(store.busy || revoking || row.revokeGeneration == nil)
            }.padding(10)
          }
        }
      }
      if !error.isEmpty {Text(error).foregroundStyle(.orange).font(.callout)}
    }.onReceive(Timer.publish(every:1,on:.main,in:.common).autoconnect()) {date in clockNow=Int64(date.timeIntervalSince1970)}
      .onAppear { alive = true; reload() }
      .onDisappear { alive = false; batchStopped = true; readID = UUID() }
      .onChange(of: store.busy) { _, busy in if !busy && !revoking { reload() } }
      .sheet(isPresented:$addingAccount,onDismiss:{accountToken="";accountName="";accountEndpoint=""}) {
        VStack(alignment:.leading,spacing:16) {
          Text(appText("grant.association_remote_account_num_84583e4eb")).font(.title2.bold())
          Text(appText("grant.registers_account_number_used_b2b940ddf"))
          TextField(appText("grant.account_name_19779e668"),text:$accountName).accessibilityIdentifier("grant.account.name")
          TextField(appText("grant.service_provider_token_revokes_22df82f53"),text:$accountEndpoint).accessibilityIdentifier("grant.account.endpoint")
          SecureField(appText("grant.pending_revocation_oauth_token_202a45cb1"),text:$accountToken).accessibilityIdentifier("grant.account.token")
          Text(appText("grant.local_authorization_period_4e358f5d8")).font(.caption)
          if !error.isEmpty {Text(error).foregroundStyle(.red)}
          HStack {Button(appText("common.cancel")){addingAccount=false};Spacer();Button(appText("grant.save_authorization_5365dde53")){
            let epoch = store.identityEpoch
            guard let chat, isCurrentScope(epoch) else { return }
            revoking=true
            store.recordAccount(chat:chat,name:accountName,endpoint:accountEndpoint,token:accountToken){ok in
              guard isCurrentScope(epoch) else { return }
              revoking=false;if ok {addingAccount=false;error="";reload()}else{error=appText("grant.check_account_number_address_5866c3c91")}
            }
          }.disabled(accountToken.isEmpty || accountName.isEmpty || !accountEndpoint.hasPrefix("https://") || revoking)}
        }.textFieldStyle(.roundedBorder).padding(24).frame(width:520)
      }
      .confirmationDialog(appText("grant.revoke_these_permissions_2c21a94a2", "\(batchSelection.count)"),isPresented:$batchConfirmation,titleVisibility:.visible) {
        Button(appText("grant.undo_item_item_c8bda1857"),role:.destructive) {
          batchResults=[];batchStopped=false;revoking=true;batchPresented=true;revokeBatch(at:0)
        }
      } message:{Text(appText("grant.deals_accounts_system_9ff216587"))}
      .sheet(isPresented:$batchPresented) {
        VStack(alignment:.leading,spacing:18) {
          HStack {Text(appText("application_grant_batch.batch_withdrawal_result_38491dc5d")).font(.title2.bold());Spacer()
            if revoking {Button(appText("application_grant_batch.stop_follow_up_projects_1773a80de")){batchStopped=true}.disabled(batchStopped)}
            Button(appText("common.done")){batchPresented=false}.disabled(revoking)
          }
          Text(batchSummary).foregroundStyle(.secondary)
          if revoking {ProgressView(batchStopped ? appText("application_grant_batch.waiting_project_e67f69922"):appText("grant.undoing_425e0dda6"))}
          ScrollView {VStack(alignment:.leading,spacing:12) {
            ForEach(batchResults) {item in
              GroupBox {
                HStack {
                  Text(item.title)
                  Spacer()
                  Text(item.result).foregroundStyle(.secondary)
                  if let grant = item.retryGrant, grant.state == "retry", grant.revokeGeneration != nil {
                    Button(appText("grant.retry_undo_be8e14be8")){retryBatchItem(grant)}.disabled(revoking)
                  }
                }.padding(8)
              }
            }
          }}
          Text(appText("grant.discontinuing_subsequent_proje_cb3fcb96e")).font(.caption).foregroundStyle(.secondary)
        }.padding(24).frame(width:620,height:420).interactiveDismissDisabled(revoking)
      }
      .alert(appText("grant.withdraw_authorization_37a9799b7"),isPresented:Binding(get:{pending != nil},set:{if !$0 {pending=nil}}),presenting:pending) { row in
        Button(appText("grant.undo_926a50b98"),role:.destructive) {revoke(row);pending=nil}
        Button(appText("common.cancel"),role:.cancel) {pending=nil}
      } message: { _ in Text(appText("grant.local_authorization_92965c95a"))}
      .sheet(item:$receipt) { row in
        let remote=row.protocolName=="oauth-revocation"
        let current=rows.first(where:{$0.id==row.id}) ?? row
        VStack(alignment:.leading,spacing:16) {
          Text(remote ? appText("grant.remote_account_cancellation_re_8ba4eef37") : appText("grant.system_authorization_revocation_result_97d43b688")).font(.title2.weight(.semibold))
          Text(permissionTitle(current)).foregroundStyle(.secondary)
          VStack(spacing:0) {
            ReceiptLine(label:appText("grant.application_authorized_376833c1c"),value:current.state=="active" && clockNow<current.expires ? appText("grant.force_317c984c9") : appText("grant.stopped_f006455e3"));Divider()
            ReceiptLine(label:remote ? appText("grant.remote_services_412112c1a") : appText("grant.system_permissions_fdecfb187"),value:state(current));Divider()
            ReceiptLine(label:appText("grant.start_time_6a9906c79"),value:Date(timeIntervalSince1970:Double(current.started)).formatted())
            if current.revoked>0 {
              Divider();ReceiptLine(label:appText("grant.undo_confirmation_c72dff419"),value:Date(timeIntervalSince1970:Double(current.revoked)).formatted())
            }
            Divider();ReceiptLine(label:appText("grant.time_frame_original_32d8fb55d"),value:appText("grant.seconds_523fb6184", "\(max(0,current.expires-current.started))"))
          }.padding(.horizontal,16).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
          RevocationHistory(grant:current)
          if !receiptError.isEmpty {Text(receiptError).foregroundStyle(.orange)}
          if remote && current.state=="needs_user" {
            Text(appText("grant.remove_application_501ea39aa")).foregroundStyle(.secondary)
          }
          HStack {
            if current.state=="needs_user" && !remote {
              Button(appText("application_grant_batch.open_system_settings_0407dbdaf")) {openPrivacy(current.id.hasSuffix("-camera"),speech:current.id.hasSuffix("-speech"))}
            }
            if receiptError.isEmpty && current.revokeGeneration != nil {
              Button(appText("grant.retry_undo_be8e14be8")){revoke(current)}.disabled(store.busy || revoking).accessibilityIdentifier("grant.receipt.retry")
            }
            if revoking {ProgressView().controlSize(.small)}
            Spacer();Button(appText("grant.return_authorization_record_33b5b0359")){receipt=nil}.disabled(revoking).keyboardShortcut(.defaultAction)
              .accessibilityIdentifier("grant.receipt.close")
          }
        }.padding(26).frame(width:560).interactiveDismissDisabled(revoking)
      }
  }
  private func revokeBatch(at index:Int) {
    guard alive else{revoking=false;return}
    guard index<batchSelection.count else{revoking=false;reload();return}
    if batchStopped {
      batchResults += batchSelection.dropFirst(index).map {
        PermissionRevokeItem(id: $0.id, title: permissionTitle($0), result: appText("application_grant_batch.skipped_no_further_actions_taken_9faf02c1b"), skipped: true)
      }
      revoking=false;reload();return
    }
    let row=batchSelection[index]
    revokeInScope(row) {r in
      let updated=r.data?.first{$0.id==row.id}
      let message:String
      if !r.ok {message=r.error == "stop_media_before_revoking" ? appText("grant.unexecuted_finish_call_67ce601f9"):appText("grant.unreconfirmed_update_check_98339ced8")}
      else if let updated {message=state(updated)}
      else {message=appText("grant.read_recheck_3ffab7e2b")}
      batchResults.append(PermissionRevokeItem(id:row.id,title:permissionTitle(row),result:message,retryGrant:r.ok ? updated : nil))
      revokeBatch(at:index+1)
    }
  }
  private func retryBatchItem(_ row:PlatformGrant) {
    guard !revoking else{return}
    revoking=true
    revokeInScope(row){reply in
      if let index=batchResults.firstIndex(where:{$0.id==row.id}) {
        let updated=reply.data?.first(where:{$0.id==row.id})
        batchResults[index]=PermissionRevokeItem(id:row.id,title:permissionTitle(row),
          result:updated.map(state) ?? appText("grant.unreconfirmed_update_check_98339ced8"),retryGrant:reply.ok ? updated : nil)
      }
      revoking=false
      reload()
    }
  }
  private func permissionTitle(_ row:PlatformGrant)->String {
    let name=row.protocolName == "oauth-revocation" ? row.scope : row.id.hasSuffix("-speech") ? appText("application_grant_batch.local_voice_recognition_6f46260ad"):row.id.hasSuffix("-camera") ? appText("application_grant_batch.camera_fac308fba"):appText("application_grant_batch.microphone_714cac30e")
    return "\(name) · \(Date(timeIntervalSince1970:Double(row.started)).formatted())"
  }
  private func state(_ row:PlatformGrant)->String {
    if row.protocolName == "oauth-revocation" {
      switch row.state {
      case "revoked":return appText("grant.service_provider_confirmed_db2a1e4a8")
      case "active":return clockNow<row.expires ? appText("grant.local_authorization_effect_96992f4a1"):appText("grant.local_authorization_expired_da20c95f3")
      case "needs_user":return appText("grant.locally_disabled_handled_e79744247")
      case "retry":return appText("grant.locally_disabled_remotely_with_0d8f20857")
      case "unknown","revoking":return appText("grant.locally_disabled_remote_result_a69e7dc7f")
      default:return appText("grant.local_authorization_terminated_64f5b1ebb")
      }
    }
    switch row.state {case "revoked":return appText("grant.system_permission_reset_comman_4c436ac04")
    case "needs_user":return appText("grant.system_requires_manual_operati_4b46f142f")
    case "retry":return appText("grant.undo_failed_try_again_ca5809340")
    case "unknown":return appText("grant.get_message_aa04dfd85")
    case "revoking":return appText("grant.undoing_dea0bfe22")
    default:
      if row.id.hasSuffix("-speech") {return SFSpeechRecognizer.authorizationStatus() == .authorized ? appText("grant.system_voice_recognition_right_653a96c2a"):appText("grant.system_voice_recognition_privi_53efb5f5e")}
      let status=AVCaptureDevice.authorizationStatus(for:row.id.hasSuffix("-camera") ? .video:.audio)
      return status == .authorized ? appText("grant.system_access_still_authorized_c7134fc4f"):appText("grant.system_permissions_currently_2272bace8")
    }
  }
  private func isCurrentScope(_ epoch: Int64) -> Bool {
    alive && store.identityEpoch == epoch && (chat == nil || chat == (store.selected ?? ""))
  }

  private func readRows(completion: @escaping (WorkspaceReply<[PlatformGrant]>) -> Void) {
    let epoch = store.identityEpoch
    guard isCurrentScope(epoch) else { return }
    if chat == "" { completion(WorkspaceReply(ok: true, error: nil, data: [])); return }
    store.readLocalView(PlatformGrant.listRequest(chat: chat), as: [PlatformGrant].self) { reply in
      if isCurrentScope(epoch) { completion(reply) }
    }
  }

  private func reload() {
    let id = UUID()
    readID = id
    readRows { reply in
      guard readID == id else { return }
      if reply.ok, let current = reply.data {
        rows = current
        error = ""
      } else {
        error = appText("grant.system_permission_records_d2de54bb6")
      }
    }
  }

  private func revokeInScope(
    _ row: PlatformGrant, completion: @escaping (WorkspaceReply<[PlatformGrant]>) -> Void
  ) {
    let epoch = store.identityEpoch
    guard isCurrentScope(epoch), chat == nil || row.chat == chat else { return }
    readID = UUID()
    store.revokePlatformGrant(row) { reply in
      guard isCurrentScope(epoch) else { return }
      if reply.ok, chat != nil { readRows(completion: completion) }
      else { completion(reply) }
    }
  }

  private func revoke(_ row:PlatformGrant) {
    revoking=true;error="";receiptError=""
    revokeInScope(row) { reply in
      revoking=false
      if reply.ok, let current = reply.data, let updated = current.first(where: { $0.id == row.id }) {
        rows = current
        receipt = updated
      } else {
        receiptError=reply.error=="stop_media_before_revoking" ? appText("grant.close_ongoing_call_468ee116c") : appText("grant.withdrawal_confirmed_2295f625c")
        receipt=row
        reload()
      }
    }
  }
  private func openPrivacy(_ camera:Bool,speech:Bool) {if let url=URL(string:"x-apple.systempreferences:com.apple.preference.security?\(speech ? "Privacy_SpeechRecognition":camera ? "Privacy_Camera":"Privacy_Microphone")") {NSWorkspace.shared.open(url)}}
}

private struct PermissionRevokeItem: Identifiable {
  let id: String
  let title: String
  let result: String
  var retryGrant: PlatformGrant? = nil
  var skipped = false
}
