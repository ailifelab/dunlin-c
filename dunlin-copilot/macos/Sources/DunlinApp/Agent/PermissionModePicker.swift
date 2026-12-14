import CDesktop
import SwiftUI

let permissionModeChoices = [("request", "请求批准"), ("agent", "帮我批准"), ("full-access", "完全访问")]

private struct PermissionSelection: Decodable { let mode: String }
struct PermissionModePicker: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var mode = "request"
  @State private var loading = true
  @State private var requestID = UUID()
  var body: some View {
    let live = store.livePermissionSelection
    let chat = store.selected
    let epoch = store.identityEpoch
    let next = store.futurePermission(for: chat)
    let futureOnly = live == nil && (store.busy || store.selectedChat?.active == true || next != nil)
    let selectedMode = live?.mode ?? next?.mode ?? mode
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
      if let current = store.selectedChat, current.workspace.isEmpty, current.project.isEmpty {
        Divider()
        Button("撤销本聊天的临时路径授权") {
          guard store.selected == current.id, store.identityEpoch == epoch,
                let selected = store.selectedChat, selected.id == current.id,
                selected.workspace.isEmpty, selected.project.isEmpty else { return }
          store.revokeTemporaryPaths()
        }
        .accessibilityIdentifier("permissions.paths.revoke")
      }
      Divider()
      if live != nil {
        Text("生效范围：本次运行")
        Text("仅影响本次运行接下来需要判断权限的操作。正在等待的审批仍需单独处理。")
      } else if futureOnly {
        Text("生效范围：下一次新回合")
        Text("从下一条新消息起生效。当前回合及恢复审批仍按原规则处理。")
      }
      Text("符合只读规则的操作直接执行。帮我批准会自动处理已核验的项目文件、命令和代理工具。系统级高危或无法核实范围的操作需要确认。完全访问跳过普通审批，保留系统保护。")
    } label: {
      Label {
        let title = permissionModeChoices.first(where: { $0.0 == selectedMode })?.1 ?? "读取权限…"
        Text(title).font(.body).fixedSize()
      } icon: {
        Image(systemName: "lock.shield").font(.body)
      }
    }
    .disabled(chat == nil || store.handle == nil || store.creatingChat || store.pendingIdentitySwitch != nil
      || store.terminating || (live == nil && !futureOnly && loading))
    .accessibilityIdentifier("permissions.mode")
    .accessibilityLabel({
      let title = permissionModeChoices.first(where: { $0.0 == selectedMode })?.1 ?? "读取权限…"
      return title
    }())
    .help(live != nil ? "影响本次运行接下来的工具操作；等待中的审批仍需单独处理"
      : futureOnly ? "从下一次新回合起生效；当前回合仍按原规则处理"
      : "当前聊天的工具权限；只读操作在所有模式下直接执行")
    .task(id: "\(epoch):\(chat ?? "")") { update(nil, chat: chat, epoch: epoch) }
    .onChange(of: store.busy) { _, busy in if !busy { update(nil, chat: chat, epoch: epoch) } }
    .onChange(of: next?.revision) { _, revision in
      if revision == nil && !store.busy { update(nil, chat: chat, epoch: epoch) }
    }
  }
  private func update(_ target: String?, chat requestedChat: String?, epoch: Int64) {
    guard !store.busy, let handle = store.handle, let chat = requestedChat,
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
        // A successful user selection still becomes the identity default when
        // the user navigates to another chat before its reply reaches the UI.
        if target != nil, reply?.ok == true, let value = reply?.data?.mode {
          store.rememberDefaultPermission(value)
        }
        guard store.selected == chat, requestID == token else { return }
        loading = false
        if reply?.ok == true, let value = reply?.data?.mode { mode = value }
        else { store.error = "无法读取或保存聊天的默认工具权限。"; if target == nil { loading = true } }
      }
    }
  }
}

private struct PlanModeSelection: Decodable {
  let active: Bool
  let wanted: Bool
  let revision: Int64
}

struct PlanModeButton: View {
  var toggleRequest: UUID? = nil
  var draftRequest: UUID? = nil
  var selectionChanged: ((Bool?) -> Void)? = nil
  @EnvironmentObject var store: WorkspaceStore
  @State private var selection: PlanModeSelection?
  @State private var requestID = UUID()
  @State private var showDraft = false

  var body: some View {
    HStack(spacing: 6) {
      Button { update(selection.map { !$0.wanted }) } label: {
        Label { Text("计划模式").fixedSize() } icon: {
          NavigationSymbol(name: selection?.wanted == true ? "list.clipboard.fill" : "list.clipboard", slot: 16)
        }
      }
      .disabled(selection == nil || store.selected == nil || store.creatingChat
        || (store.selectedChatBusy && store.livePlanCheckpoint == nil))
      .accessibilityIdentifier("plan.mode")
      .accessibilityValue(selection?.wanted == true ? "开启" : "关闭")
      .help("回合进行时从下一模型步骤生效。工具操作继续遵循当前权限设置。")
      Button("计划草稿…") { showDraft = true }.fixedSize()
        .disabled(store.selected == nil || store.creatingChat || store.pendingIdentitySwitch != nil)
        .accessibilityIdentifier("plan.draft.open")
    }
    .sheet(isPresented: $showDraft, onDismiss: { update(nil) }) {
      if let chat = store.selected {
        PlanDraftPanel(chat: chat).id("\(store.identityEpoch):\(chat)")
      }
    }
    .task(id: "\(store.identityEpoch):\(store.selected ?? ""):\(store.livePlanCheckpoint ?? "")") { update(nil) }
    .onChange(of: store.selectedChatBusy) { _, busy in if !busy { update(nil) } }
    .onChange(of: toggleRequest) { _, request in
      if request != nil { update(selection.map { !$0.wanted }) }
    }
    .onChange(of: draftRequest) { _, request in
      if request != nil { showDraft = true }
    }
    .onChange(of: selection?.wanted, initial: true) { _, wanted in selectionChanged?(wanted) }
  }

  private func update(_ target: Bool?) {
    guard let handle = store.handle, let chat = store.selected,
          store.pendingIdentitySwitch == nil, !store.terminating else { return }
    let checkpoint = store.livePlanCheckpoint
    guard !store.selectedChatBusy || checkpoint != nil else { selection = nil; return }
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
        if response?.ok == true { selection = response?.data }
        else if target != nil {
          store.error = response?.error == "plan_live_scope_changed"
            ? "当前回合已变化或计划仍待审核，请稍后重试。" : "计划模式已变化，请核对后重试。"
          update(nil)
        }
      }
    }
  }
}

struct DraftReview: Decodable, Identifiable {
  let id: Int64
  let draftRevision: Int64?
  let plan: String
  let sha256: String
  let state: String
  let feedback: String?
  var label: String {
    switch state {
    case "submitted", "reviewing": return "待审核"
    case "approved": return "已批准"
    case "returned": return "已退回"
    case "dismissed": return "已关闭"
    case "superseded": return "已被替代"
    case "interrupted": return "已中断"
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

private struct PlanDraftPanel: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: String
  @State private var text = ""
  @State private var saved: PlanDraft?
  @State private var feedback = ""
  @State private var history: [DraftReview] = []
  @State private var before: Int64?
  @State private var loading = false
  @State private var issue = ""
  private var dirty: Bool { text != saved?.plan }
  private var planWritesPending: Bool { store.pendingChatChanges(for: chat)?.plans.isEmpty == false }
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
        Text("计划草稿").font(.title3.weight(.semibold))
        if let saved { Text("版本 \(saved.draftRevision)").foregroundStyle(.secondary) }
        Spacer()
        if store.isChatRunning(chat) {
          Button(store.selectedChatStopping ? "正在停止…" : "停止当前回合") { store.stopChatRun(chat) }
            .disabled(store.selectedChatStopping).accessibilityIdentifier("plan.draft.stop")
        }
        SheetDismissButton("关闭", dismiss: dismiss).disabled(loading)
      }
      TextEditor(text: $text).font(.body.monospaced())
        .disabled(saved == nil || loading)
        .frame(minHeight: 125)
        .accessibilityIdentifier("plan.draft.text")
      HStack {
        Button(store.isChatRunning(chat) ? "排队保存" : "保存草稿") { save() }
          .disabled(!canSave).accessibilityIdentifier("plan.draft.save")
        Button(store.isChatRunning(chat) ? "排队提交审核" : "提交审核") { submit() }
          .disabled(!canSubmit).accessibilityIdentifier("plan.draft.submit")
        if planWritesPending { Text("已排队").font(.caption) }
      }
      if let review = saved?.pendingReview {
        GroupBox("审核草稿版本 \(review.draftRevision ?? 0)") {
          VStack(alignment: .leading, spacing: 7) {
            ScrollView {
              Text(verbatim: review.plan).textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
            }.frame(maxHeight: 130)
            TextField("退回反馈（可选）", text: $feedback)
            HStack {
              Button("批准计划") { decide(review, "approved") }
              Button("退回修改") { decide(review, "returned") }
              Button("关闭审核") { decide(review, "dismissed") }
            }.disabled(store.selectedChatBusy || loading || dirty)
          }.padding(5)
        }
      }
      if !issue.isEmpty { Text(issue).foregroundStyle(.secondary) }
      DisclosureGroup("审核历史") {
        ScrollView {
          VStack(alignment: .leading) {
            ForEach(history) { review in
              DisclosureGroup(review.draftRevision.map { "草稿版本 \($0) · \(review.label)" } ?? "Agent 计划 · \(review.label)") {
                Text(verbatim: review.plan).textSelection(.enabled)
                if let feedback = review.feedback, !feedback.isEmpty {
                  Text(verbatim: feedback).textSelection(.enabled).foregroundStyle(.secondary)
                }
              }
            }
            if let before { Button("加载更早记录") { loadHistory(before) }.disabled(loading) }
          }.frame(maxWidth: .infinity, alignment: .leading)
        }.frame(maxHeight: 160)
      }
    }.padding(16).frame(minWidth: 560)
      .task { load(initial: true); loadHistory(nil) }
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
        case "plan_draft_review_unavailable": issue = "开启计划模式后可以提交草稿。"
        case "invalid_plan_draft_heading": issue = "提交的计划需要以一级 Markdown 标题开头。"
        case "plan_draft_already_reviewed": issue = "此版本已有审核记录，保存新版本后可以再提交。"
        case "plan_draft_changed", "plan_review_changed": issue = "计划已变化，请重新打开后核对。"
        default: issue = "计划操作未完成。请检查草稿、反馈长度与当前回合状态。"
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

  private func save() {
    guard canSave, let saved else { return }
    if store.isChatRunning(chat) {
      if !store.deferPlanDraftSave(chat: chat, revision: saved.draftRevision, text: text) {
        issue = "计划草稿未排队，请核对输入与回合状态。"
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
        issue = "计划审核请求未排队，请核对当前草稿。"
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
