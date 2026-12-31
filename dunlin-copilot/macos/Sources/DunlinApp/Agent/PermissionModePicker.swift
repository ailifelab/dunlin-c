import CDesktop
import CryptoKit
import SwiftUI

var permissionModeChoices: [(String, String)] { [("request", appText("common.request")), ("agent", appText("common.agent")), ("full-access", appText("common.full_access"))] }

private struct PermissionSelection: Decodable { let mode: String }
private struct PathReviewScope: Identifiable {
  let id = UUID()
  let chat: String
  let epoch: Int64
}

private struct TemporaryPathReview: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let scope: PathReviewScope
  @State private var counts: (grants: Int64, runs: Int64, revoked: Int64)?
  @State private var records: [StoredGrant] = []
  @State private var loading = false
  @State private var failed = false
  @State private var more = false
  private var current: Bool {
    store.selected == scope.chat && store.identityEpoch == scope.epoch &&
      store.selectedChat?.project.isEmpty == true && store.selectedChat?.workspace.isEmpty == true
  }
  private func accessLabel(_ record: StoredGrant) -> String {
    // 只显示已知范围和访问方式，旧记录缺字段时不推断，也不展示路径或工具原参。
    struct Detail: Decodable { let scope, access: String }
    guard record.arguments.utf8.count <= 32768,
          let detail = try? JSONDecoder().decode(Detail.self, from: Data(record.arguments.utf8)) else {
      return appText("permission_mode_picker.scope_recorded_b214a47e3")
    }
    switch (detail.scope, detail.access) {
    case ("file", "read"): return appText("permission_mode_picker.documents_read_only_d1a813563")
    case ("file", "readWrite"): return appText("permission_mode_picker.documentation_reading_writing_08f74fe67")
    case ("directory", "read"): return appText("permission_mode_picker.contents_read_only_1c68924ee")
    case ("directory", "readWrite"): return appText("permission_mode_picker.contents_reading_writing_0767efa04")
    default: return appText("permission_mode_picker.scope_recorded_b214a47e3")
    }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      Text(appText("permission_mode_picker.temporary_path_authorization_b5575af80")).font(.title2.bold())
      if current, let counts {
        Text(appText("permission_mode_picker.effective_permission_related_permission_b8b81e5a6", "\(counts.grants)", "\(counts.runs)", "\(counts.revoked)"))
          .accessibilityIdentifier("permissions.paths.counts")
      } else if !loading {
        Text(appText("permission_mode_picker.couldnt_read_current_permissions_cb49e166d")).foregroundStyle(.secondary)
      }
      Text(appText("settings.grants")).font(.headline)
      if current {
        List(records, id: \.id) { row in
          HStack {
            Text(verbatim: "#\(row.id)")
            Text(Date(timeIntervalSince1970: Double(row.started)), format: .dateTime.year().month().day().hour().minute())
            Spacer()
            Text(accessLabel(row))
            Text(grantStatusText(status: row.status, allowed: row.allowed))
          }.accessibilityIdentifier("permissions.paths.record.\(row.id)")
        }
        .overlay {
          if !loading && !failed && records.isEmpty { Text(appText("permission_mode_picker.there_record_6a2a5d7c5")).foregroundStyle(.secondary) }
        }
      }
      if failed { Text(appText("permission_mode_picker.authorization_record_failed_77ea706c5")).foregroundStyle(.orange) }
      HStack {
        Button(appText("common.refresh")) { load() }.accessibilityIdentifier("permissions.paths.refresh")
          .disabled(!current || loading)
        if more, let last = records.last {
          Button(appText("permission_mode_picker.early_records_acd8d2d33")) { load(before: last.id) }.disabled(!current || loading)
        }
        if loading { ProgressView().controlSize(.small) }
        Spacer()
        SheetDismissButton(appText("common.close"), dismiss: dismiss).accessibilityIdentifier("permissions.paths.close")
      }
    }
    .padding(24).frame(width: 490, height: 370)
    .onAppear { load() }
    .onChange(of: current) { _, valid in if !valid { dismiss() } }
  }

  private func load(before: Int64 = 0) {
    guard !loading, current, let handle = store.handle else { return }
    // 授权记录是历史，不能用历史推断进程中的临时权限。两者只展示同一身份的当前聊天。
    var grants: Int64 = 0, runs: Int64 = 0, revoked: Int64 = 0
    counts = dc_temporary_path_counts(handle.raw, scope.chat, &grants, &runs, &revoked) != 0
      ? (grants, runs, revoked) : nil
    if before == 0 { records = []; more = false }
    loading = true
    failed = false
    store.readLocalView(["op": "grants.list", "chat": scope.chat, "tool": "temporary_path_access",
                         "before": before, "limit": 50], as: [StoredGrant].self) { reply in
      guard current else { return }
      loading = false
      guard reply.ok, let page = reply.data,
            page.allSatisfy({ $0.chat == scope.chat && $0.tool == "temporary_path_access" }) else {
        failed = true
        return
      }
      records.append(contentsOf: page)
      more = page.count == 50
    }
  }
}

struct PermissionModePicker: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var saved: (chat: String, epoch: Int64, mode: String)?
  @State private var loading = true
  @State private var requestID = UUID()
  @State private var pathReview: PathReviewScope?
  var body: some View {
    let live = store.livePermissionSelection
    let chat = store.selected
    let epoch = store.identityEpoch
    let next = store.futurePermission(for: chat)
    // 其它聊天可以同时运行。只显示当前身份、当前聊天已读回的权限。
    let futureOnly = live == nil && (store.selectedChatBusy || store.selectedChat?.active == true || next != nil)
    let current = saved?.chat == chat && saved?.epoch == epoch ? saved?.mode : nil
    let selectedMode = live?.mode ?? next?.mode ?? current
    let title = permissionModeChoices.first(where: { $0.0 == selectedMode })?.1
      ?? (futureOnly ? appText("permission_mode_picker.next_round_permissions_adefddfd4") : loading ? appText("permission_mode_picker.read_permissions_3a74ee10b") : appText("permission_mode_picker.select_permissions_01234259b"))
    // 读取接口只返回生效模式。不能根据它与身份默认值是否相同推断单聊有没有单独保存。
    let scopeHint = live != nil ? appText("permission_mode_picker.round_uses_new_permissions_dd22fd2c3")
      : futureOnly ? appText("permission_mode_picker.save_chat_next_time_721979a33")
      : appText("permission_mode_picker.these_permissions_are_saved_chat_7340f1635")
    let defaultHint = appText("permission_mode_picker.selection_also_updates_6233cb617")
    Menu {
      ForEach(permissionModeChoices, id: \.0) { value, title in
        Button {
          if let live { store.switchLivePermissions(value, for: live) }
          else if futureOnly, let chat { store.stageFuturePermission(value, chat: chat, epoch: epoch) }
          else { update(value, chat: chat, epoch: epoch) }
        } label: {
          if selectedMode == value { Label(title, systemImage: "checkmark") } else { Text(title) }
        }.accessibilityIdentifier("permissions.mode.\(value)")
      }
      if let live, live.mode != "request", let host = store.inboundMCP {
        Button(appText("permission_mode_picker.copy_round_narrow_permission_3b01f93cb")) {
          guard let control = store.currentPermissionControl(live) else { return }
          host.copyNarrowCommand(chat: live.chat, task: nil, control: control) {
            $0.currentPermissionControl(live)
          }
        }
      }
      if let current = store.selectedChat, current.workspace.isEmpty, current.project.isEmpty {
        Divider()
        Button(appText("permission_mode_picker.view_temporary_path_authorizat_3e97e26ee")) {
          guard store.selected == current.id, store.identityEpoch == epoch else { return }
          pathReview = PathReviewScope(chat: current.id, epoch: epoch)
        }
        .accessibilityIdentifier("permissions.paths.inspect")
        Button(appText("permission_mode_picker.unenabling_temporary_path_auth_b566099a4")) {
          guard store.selected == current.id, store.identityEpoch == epoch,
                let selected = store.selectedChat, selected.id == current.id,
                selected.workspace.isEmpty, selected.project.isEmpty else { return }
          store.revokeTemporaryPaths()
        }
        .accessibilityIdentifier("permissions.paths.revoke")
      }
      Divider()
      Text(scopeHint)
      Text(defaultHint)
      Text(appText("permission_mode_picker.directly_executes_operations_c_2b1502268"))
    } label: {
      Label {
        Text(title).font(.body).fixedSize()
      } icon: {
        Image(systemName: "lock.shield").font(.body).accessibilityLabel(title)
      }
    }
    .disabled(chat == nil || store.handle == nil || store.creatingChat || store.pendingIdentitySwitch != nil
      || store.terminating || (live == nil && !futureOnly && loading))
    .accessibilityIdentifier("permissions.mode")
    .accessibilityLabel(title)
    .sheet(item: $pathReview) { TemporaryPathReview(scope: $0) }
    .help(scopeHint + defaultHint)
    .task(id: "\(epoch):\(chat ?? "")") { update(nil, chat: chat, epoch: epoch) }
    .onChange(of: store.selectedChatBusy) { _, busy in if !busy { update(nil, chat: chat, epoch: epoch) } }
    .onChange(of: store.generalPreferences.defaultPermissionMode) { _, _ in
      if live == nil && next == nil { update(nil, chat: chat, epoch: epoch) }
    }
    .onChange(of: next?.revision) { _, revision in
      if revision == nil { update(nil, chat: chat, epoch: epoch) }
    }
  }
  private func update(_ target: String?, chat requestedChat: String?, epoch: Int64) {
    guard !store.selectedChatBusy, let handle = store.handle, let chat = requestedChat,
          store.selected == chat, store.identityEpoch == epoch,
          target == nil || store.selectedChat?.active != true else { return }
    let token = UUID()
    requestID = token; loading = true
    var body = ["op": target == nil ? "permissions.get" : "permissions.set", "chat": chat]
    if let target { body["mode"] = target }
    guard let data = try? JSONSerialization.data(withJSONObject: body), let raw = String(data: data, encoding: .utf8) else { loading = false; return }
    store.queue.async {
      let reply = store.decode(dc_workspace_request(handle.raw, raw), as: WorkspaceReply<PermissionSelection>.self)
      DispatchQueue.main.async {
        guard store.identityEpoch == epoch else { return }
        // 保存期间切换聊天时，成功选择仍是该身份的默认值，不能覆盖新聊天的显示。
        if target != nil, reply?.ok == true, let value = reply?.data?.mode {
          store.rememberDefaultPermission(value)
        }
        guard store.selected == chat, requestID == token else { return }
        loading = false
        if reply?.ok == true, let value = reply?.data?.mode { saved = (chat, epoch, value) }
        else {
          if target == nil { saved = nil }
          store.error = appText("permission_mode_picker.couldnt_read_save_default_tool_ab9f53670")
        }
      }
    }
  }
}

private struct PlanModeSelection: Decodable, Equatable {
  let active: Bool
  let wanted: Bool
  let revision: Int64
}

struct PlanModeButton: View {
  private struct StatusKey: Hashable {
    let epoch: Int64
    let chat: String?
    let checkpoint: String?
    let busy: Bool
  }

  var toggleRequest: UUID? = nil
  var draftRequest: UUID? = nil
  var selectionChanged: ((Bool?) -> Void)? = nil
  @EnvironmentObject var store: WorkspaceStore
  @State private var selection: PlanModeSelection?
  @State private var requestID = UUID()
  @State private var showDraft = false

  private var currentStatus: StatusKey {
    StatusKey(epoch: store.identityEpoch, chat: store.selected,
              checkpoint: store.livePlanCheckpoint, busy: store.selectedChatBusy)
  }

  var body: some View {
    let status = currentStatus
    HStack(spacing: 6) {
      Button { update(selection.map { !$0.wanted }) } label: {
        Label { Text(appText("permission_mode_picker.plan_mode_7cbb85b7e")).fixedSize() } icon: {
          NavigationSymbol(name: selection?.wanted == true ? "list.clipboard.fill" : "list.clipboard", slot: 16)
        }
      }
      .disabled(selection == nil || store.selected == nil || store.creatingChat
        || (store.selectedChatBusy && store.livePlanCheckpoint == nil))
      .accessibilityIdentifier("plan.mode")
      .accessibilityValue(selection?.wanted == true ? appText("permission_mode_picker.open_8da97ddda") : appText("common.close"))
      .help(appText("permission_mode_picker.rounds_carried_out_a0d7a145c"))
      Button(appText("permission_mode_picker.draft_plan_24ede6473")) { showDraft = true }.fixedSize()
        .disabled(store.selected == nil || store.creatingChat || store.pendingIdentitySwitch != nil)
        .accessibilityIdentifier("plan.draft.open")
    }
    .sheet(isPresented: $showDraft, onDismiss: { update(nil) }) {
      if let chat = store.selected {
        PlanDraftPanel(chat: chat).id("\(store.identityEpoch):\(chat)")
      }
    }
    // 任务结束常与检查点清空在同一帧。两者只需一次最新状态读取，显式切换仍逐次提交。
    .workspaceSnapshot(status) {
      guard status == currentStatus else { return }
      update(nil)
    }
    .onChange(of: toggleRequest) { _, request in
      if request != nil { update(selection.map { !$0.wanted }) }
    }
    .onChange(of: draftRequest) { _, request in
      if request != nil { showDraft = true }
    }
  }

  // 同一次读取直接刷新菜单和按钮。只有显示值发生变化才通知父视图。
  private func display(_ value: PlanModeSelection?) {
    guard value != selection else { return }
    let changed = value?.wanted != selection?.wanted
    selection = value
    if changed { selectionChanged?(value?.wanted) }
  }

  private func update(_ target: Bool?) {
    guard let handle = store.handle, let chat = store.selected,
          store.pendingIdentitySwitch == nil, !store.terminating else { return }
    let checkpoint = store.livePlanCheckpoint
    guard !store.selectedChatBusy || checkpoint != nil else { requestID = UUID(); display(nil); return }
    let epoch = store.identityEpoch, token = UUID()
    var request: [String: Any] = ["op": "plan.status", "chat": chat]
    if let target, let selection {
      request["op"] = checkpoint == nil ? "plan.set" : "plan.setActive"
      request["enabled"] = target
      request["revision"] = selection.revision
      if let checkpoint { request["run"] = checkpoint }
    }
    requestID = token
    selection = nil
    guard let data = try? JSONSerialization.data(withJSONObject: request),
          let raw = String(data: data, encoding: .utf8) else { return }
    let concurrent = checkpoint != nil
    let queue = concurrent ? store.draftQueue : store.queue
    queue.async {
      let result = concurrent ? dc_chat_draft_request(handle.raw, raw) : dc_workspace_request(handle.raw, raw)
      let response = store.decode(result, as: WorkspaceReply<PlanModeSelection>.self)
      DispatchQueue.main.async {
        guard store.selected == chat, store.identityEpoch == epoch, requestID == token,
              store.livePlanCheckpoint == checkpoint else { return }
        if response?.ok == true { display(response?.data) }
        else if target != nil {
          store.error = response?.error == "plan_live_scope_changed"
            ? appText("permission_mode_picker.round_subject_77f7c1320") : appText("permission_mode_picker.plan_model_changed_63b81a6d2")
          update(nil)
        }
      }
    }
  }
}

struct DraftReview: Decodable, Identifiable, Equatable {
  let id: Int64
  let revision: Int64
  let run: String
  let draftRevision: Int64?
  let plan: String
  let sha256: String
  let state: String
  let feedback: String?
  var restorable: Bool {
    ["approved", "returned", "dismissed", "superseded", "interrupted"].contains(state)
      && id > 0 && revision > 0 && (draftRevision ?? 1) > 0
      && !plan.isEmpty && plan.utf8.count <= 16384
  }
  var label: String {
    switch state {
    case "submitted", "reviewing": return appText("permission_mode_picker.pending_review_7bf25421c")
    case "approved": return appText("permission_mode_picker.approved_b42cb548c")
    case "returned": return appText("permission_mode_picker.returned_2e46e85c1")
    case "dismissed": return appText("permission_mode_picker.closed_6744b4c6a")
    case "superseded": return appText("permission_mode_picker.replaced_84fb40a63")
    case "interrupted": return appText("permission_mode_picker.interrupted_88cf2dc00")
    default: return state
    }
  }
}

struct PlanDraft: Decodable {
  let draftRevision: Int64
  let plan: String
  let pendingReview: DraftReview?
}

struct PlanDraftHistory: Decodable {
  let items: [DraftReview]
  let nextBefore: Int64?
}

private struct PlanDraftRestore: Identifiable {
  let id = UUID()
  let chat: String
  let principal: String
  let epoch: Int64
  let review: DraftReview
  let draft: PlanDraft
  let mode: PlanModeSelection

  @MainActor func confirm(in store: WorkspaceStore, completion: @escaping (PlanDraft?) -> Void) {
    guard store.selected == chat, store.currentIdentity?.id == principal, store.identityEpoch == epoch,
          !principal.isEmpty, store.pendingIdentitySwitch == nil, !store.guestLocked, !store.terminating,
          !store.selectedChatBusy, store.pendingChatChanges(for: chat)?.plans.isEmpty != false,
          let handle = store.handle, review.restorable, draft.pendingReview == nil,
          draft.draftRevision >= 0, draft.draftRevision < Int64.max else { completion(nil); return }

    // 与普通草稿共用写者和保存入口。重读和保存之间不能插入另一项审核提交。
    store.queue.async {
      func request<T: Decodable>(_ op: String, _ fields: [String: Any], as type: T.Type) -> T? {
        var body = fields
        body["op"] = op
        body["chat"] = chat
        guard let data = try? JSONSerialization.data(withJSONObject: body),
              dc_identity_access_error(handle.raw, principal) == nil,
              let reply = store.decode(dc_workspace_request(handle.raw, String(decoding: data, as: UTF8.self)),
                                       as: WorkspaceReply<T>.self), reply.ok else { return nil }
        return reply.data
      }
      func restore() -> PlanDraft? {
        // 历史按编号倒序，游标严格小于。只接受精确命中的首行及其原始字节。
        let cursor = review.id == Int64.max ? [:] : ["before": review.id + 1]
        guard let row = request("plan.reviews", cursor, as: PlanDraftHistory.self)?.items.first,
              row == review, row.plan.utf8.elementsEqual(review.plan.utf8),
              SHA256.hash(data: Data(row.plan.utf8)).map({ String(format: "%02x", $0) }).joined() == row.sha256,
              request("plan.status", [:], as: PlanModeSelection.self) == mode,
              let current = request("plan.draft.get", [:], as: PlanDraft.self),
              current.pendingReview == nil, current.draftRevision == draft.draftRevision,
              current.plan.utf8.elementsEqual(draft.plan.utf8) else { return nil }
        return request("plan.draft.save", ["draftRevision": draft.draftRevision, "plan": row.plan], as: PlanDraft.self)
      }
      let saved = restore()
      DispatchQueue.main.async {
        guard store.identityEpoch == epoch, store.currentIdentity?.id == principal,
              store.selected == chat else { completion(nil); return }
        completion(saved)
      }
    }
  }
}

private struct PlanDraftPanel: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: String
  @State private var text = ""
  @State private var saved: PlanDraft?
  @State private var feedback = ""
  @State private var history: [DraftReview] = []
  @State private var restoration: PlanDraftRestore?
  @State private var before: Int64?
  @State private var loading = false
  @State private var issue = ""
  private var dirty: Bool { text != saved?.plan }
  private var planWritesPending: Bool { store.pendingChatChanges(for: chat)?.plans.isEmpty == false }
  private var canRestore: Bool {
    !loading && saved != nil && saved?.pendingReview == nil && !dirty && !planWritesPending
      && store.selected == chat && !store.selectedChatBusy && store.pendingIdentitySwitch == nil
  }
  private var canSave: Bool {
    !loading && saved != nil && dirty && !planWritesPending && (!store.selectedChatBusy || store.isChatRunning(chat))
  }
  private var canSubmit: Bool {
    guard !loading, let saved, saved.pendingReview == nil else { return false }
    if store.selectedChatBusy {
      return store.canDeferPlanDraftSubmit(chat: chat, revision: saved.draftRevision, text: text, dirty: dirty)
    }
    return !planWritesPending && !dirty && saved.draftRevision > 0
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text(appText("permission_mode_picker.draft_plan_719074ee2")).font(.title3.weight(.semibold))
        if let saved { Text(appText("permission_mode_picker.version_ce0744e60", "\(saved.draftRevision)")).foregroundStyle(.secondary) }
        Spacer()
        if store.isChatRunning(chat) {
          Button(store.selectedChatStopping ? appText("permission_mode_picker.stopping_8a99be840") : appText("permission_mode_picker.stop_round_510aa7d69")) { store.stopChatRun(chat) }
            .disabled(store.selectedChatStopping).accessibilityIdentifier("plan.draft.stop")
        }
        SheetDismissButton(appText("common.close"), dismiss: dismiss).disabled(loading)
      }
      TextEditor(text: $text).font(.body.monospaced())
        .disabled(saved == nil || loading)
        .frame(minHeight: 125)
        .accessibilityIdentifier("plan.draft.text")
      HStack {
        Button(store.isChatRunning(chat) ? appText("permission_mode_picker.queue_save_589943100") : appText("permission_mode_picker.save_draft_5329e3f0e")) { save() }
          .disabled(!canSave).accessibilityIdentifier("plan.draft.save")
        Button(store.isChatRunning(chat) ? appText("permission_mode_picker.queued_review_8fcb040bb") : appText("permission_mode_picker.submitted_review_034829aca")) { submit() }
          .disabled(!canSubmit).accessibilityIdentifier("plan.draft.submit")
        if planWritesPending { Text(appText("permission_mode_picker.queue_3cc874543")).font(.caption) }
      }
      if let review = saved?.pendingReview {
        GroupBox(appText("permission_mode_picker.review_draft_versions_df472526a", "\(review.draftRevision ?? 0)")) {
          VStack(alignment: .leading, spacing: 7) {
            ScrollView {
              Text(verbatim: review.plan).textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
            }.frame(maxHeight: 130)
            TextField(appText("permission_mode_picker.return_feedback_optional_aa5bf9c7f"), text: $feedback)
            HStack {
              Button(appText("permission_mode_picker.approval_plan_daed57d0a")) { decide(review, "approved") }
              Button(appText("permission_mode_picker.revert_changes_0f30cbc43")) { decide(review, "returned") }
              Button(appText("permission_mode_picker.close_audit_a6fb52087")) { decide(review, "dismissed") }
            }.disabled(store.selectedChatBusy || loading || dirty)
          }.padding(5)
        }
      }
      if !issue.isEmpty { Text(issue).foregroundStyle(.secondary) }
      DisclosureGroup(appText("permission_mode_picker.audit_history_ef5cfdb87")) {
        ScrollView {
          VStack(alignment: .leading) {
            ForEach(history) { review in
              DisclosureGroup(review.draftRevision.map { appText("permission_mode_picker.draft_version_4122182cb", "\($0)", "\(review.label)") } ?? appText("permission_mode_picker.agent_plan_7b0dae33d", "\(review.label)")) {
                if review.restorable {
                  Button(appText("permission_mode_picker.restore_new_draft_414df873a")) { previewRestore(review) }
                    .disabled(!canRestore)
                    .accessibilityIdentifier("plan.draft.restore.\(review.id)")
                }
                Text(verbatim: review.plan).textSelection(.enabled)
                if let feedback = review.feedback, !feedback.isEmpty {
                  Text(verbatim: feedback).textSelection(.enabled).foregroundStyle(.secondary)
                }
              }
            }
            if let before { Button(appText("agent_task_progress.loading_earlier_records_0f1f2e041")) { loadHistory(before) }.disabled(loading) }
          }.frame(maxWidth: .infinity, alignment: .leading)
        }.frame(maxHeight: 160)
      }
    }.padding(16).frame(minWidth: 560)
      .task { load(initial: true); loadHistory(nil) }
    .alert(item: $restoration) { choice in
      Alert(title: Text(appText("permission_mode_picker.resume_new_draft_f8faba593")),
            message: Text(verbatim: appText("permission_mode_picker.sha_replace_draft_6d4c6f53c", "\(choice.chat)", "\(choice.review.id)", "\(choice.review.sha256)", "\(choice.draft.draftRevision)")),
            primaryButton: .destructive(Text(appText("permission_mode_picker.restore_draft_d20d05c1b"))) { restore(choice) },
            secondaryButton: .cancel(Text(appText("common.cancel"))))
    }
    .onChange(of: planWritesPending) { _, pending in
      if !pending { load(); loadHistory(nil) }
    }
  }

  private func request<T: Decodable>(_ op: String, _ values: [String: Any], as type: T.Type,
        success: @escaping (T) -> Void) {
    let reading = op == "plan.draft.get"
    guard store.selected == chat, reading || !store.selectedChatBusy else { return }
    var body = values
    body["op"] = op
    body["chat"] = chat
    loading = true
    issue = ""
    let finish: (WorkspaceReply<T>) -> Void = { response in
      guard store.selected == chat else { return }
      loading = false
      if response.ok, let data = response.data { success(data) }
      else {
        let error = response.error ?? ""
        switch error {
        case "plan_draft_review_unavailable": issue = appText("permission_mode_picker.draft_submitted_0e15c31e6")
        case "invalid_plan_draft_heading": issue = appText("permission_mode_picker.submitted_plan_needs_cbb85b22c")
        case "plan_draft_already_reviewed": issue = appText("permission_mode_picker.version_reviewed_c5bf08312")
        case "plan_draft_changed", "plan_review_changed": issue = appText("permission_mode_picker.plan_changed_eeb8b0c64")
        default: issue = appText("permission_mode_picker.planned_operation_5350cdb30")
        }
      }
    }
    if reading { store.readLocalView(body, as: type, completion: finish) }
    else { store.workspaceRequest(body, as: type, completion: finish) }
  }

  private func load(initial: Bool = false) {
    request("plan.draft.get", [:], as: PlanDraft.self) { value in
      if initial || !dirty { text = value.plan }
      saved = value
    }
  }

  private func previewRestore(_ review: DraftReview) {
    guard canRestore, let saved, let principal = store.currentIdentity?.id else { return }
    let epoch = store.identityEpoch
    loading = true
    store.readLocalView(["op": "plan.status", "chat": chat], as: PlanModeSelection.self) { reply in
      loading = false
      guard reply.ok, let mode = reply.data, store.identityEpoch == epoch, canRestore else {
        issue = appText("permission_mode_picker.could_check_27d9611f9")
        return
      }
      restoration = PlanDraftRestore(chat: chat, principal: principal, epoch: epoch,
                                     review: review, draft: saved, mode: mode)
    }
  }

  private func restore(_ choice: PlanDraftRestore) {
    guard canRestore, choice.chat == chat, saved?.draftRevision == choice.draft.draftRevision,
          text.utf8.elementsEqual(choice.draft.plan.utf8) else {
      issue = appText("permission_mode_picker.draft_2dabcf02c")
      return
    }
    loading = true
    issue = ""
    choice.confirm(in: store) { value in
      loading = false
      guard let value else {
        issue = appText("permission_mode_picker.recovery_results_6865ae03f")
        return
      }
      saved = value
      text = value.plan
      feedback = ""
      loadHistory(nil)
    }
  }

  private func save() {
    guard canSave, let saved else { return }
    if store.isChatRunning(chat) {
      if !store.deferPlanDraftSave(chat: chat, revision: saved.draftRevision, text: text) {
        issue = appText("permission_mode_picker.draft_plan_f9fabf62c")
      }
      return
    }
    request("plan.draft.save", ["draftRevision": saved.draftRevision, "plan":text], as: PlanDraft.self) { value in
      self.saved = value
      loadHistory(nil)
    }
  }

  private func submit() {
    guard canSubmit, let saved else { return }
    if store.isChatRunning(chat) {
      if !store.deferPlanDraftSubmit(chat: chat, revision: saved.draftRevision, text: text, dirty: dirty) {
        issue = appText("permission_mode_picker.requests_planned_audits_dbb185b9d")
      }
      return
    }
    request("plan.draft.submit", ["draftRevision": saved.draftRevision], as: DraftReview.self) { _ in
      load()
      loadHistory(nil)
    }
  }

  private func decide(_ review: DraftReview, _ decision: String) {
    guard let revision = review.draftRevision else { return }
    var fields: [String: Any] = ["review":review.id, "draftRevision":revision,
                                 "sha256":review.sha256, "decision":decision]
    if decision == "returned", !feedback.isEmpty { fields["feedback"] = feedback }
    request("plan.draft.decide", fields, as: DraftReview.self) { _ in
      feedback = ""
      load()
      loadHistory(nil)
    }
  }

  private func loadHistory(_ cursor: Int64?) {
    var body: [String: Any] = ["op":"plan.reviews","chat":chat]
    body["before"] = cursor
    store.readLocalView(body, as: PlanDraftHistory.self) { response in
      guard store.selected == chat, let data = response.data, response.ok else { return }
      if cursor == nil { history = data.items }
      else { history += data.items.filter { item in !history.contains { $0.id == item.id } } }
      before = data.nextBefore
    }
  }
}
