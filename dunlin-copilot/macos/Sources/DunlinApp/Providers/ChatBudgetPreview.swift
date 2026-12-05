import Foundation
import CDesktop

// Estimates describe one backend source snapshot, never a tokenizer guarantee.
// No prompt, source text, credential or configuration is returned by this RPC.
struct ChatBudgetPreview: Decodable {
  let available: Bool
  let reason: String?
  let measure: String
  let fingerprint: String?
  let protectedInput: UInt64?
  let fullInput: UInt64?
  let minimumWindow: UInt64?
  let maximumWindow: UInt64?
  let selectedWindow: UInt64?
  let outputReserve: UInt64?
  let protocolReserve: UInt64?
  let toolCount: Int?
  let canFit: Bool?
  let requiresSummary: Bool?
  let referenceAdvice: ModelReferenceAdvice?

  var hasMeasurement: Bool {
    guard available, measure == "heuristic-token-estimate",
      let fingerprint, fingerprint.count == 64,
      fingerprint.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) || (65...70).contains($0) }),
      protectedInput != nil, fullInput != nil, minimumWindow != nil,
      maximumWindow != nil, selectedWindow != nil, outputReserve != nil,
      protocolReserve != nil, let toolCount, toolCount >= 0, canFit != nil
    else { return false }
    guard let protectedInput, let fullInput, let minimumWindow,
      let maximumWindow, let selectedWindow, let outputReserve, let protocolReserve,
      fullInput >= protectedInput, maximumWindow > 0, selectedWindow > 0,
      outputReserve > 0 else { return false }
    let (inputAndOutput, overflow1) = protectedInput.addingReportingOverflow(outputReserve)
    let (withReserve, overflow2) = inputAndOutput.addingReportingOverflow(protocolReserve)
    let (minimum, overflow3) = withReserve.addingReportingOverflow(1)
    return !overflow1 && !overflow2 && !overflow3 && minimum == minimumWindow
  }

  // Whitelist only policy/capacity edits. Everything model-visible outside this
  // overlay must already match the persisted connection used by the C backend.
  static func matchesPersistedConnection(_ edited: ModelProfile, _ persisted: ModelProfile) -> Bool {
    var candidate = edited
    candidate.name = persisted.name
    candidate.chatVisible = persisted.chatVisible
    candidate.contextLimit = persisted.contextLimit
    candidate.inputLimit = persisted.inputLimit
    candidate.deploymentLimit = persisted.deploymentLimit
    candidate.outputLimit = persisted.outputLimit
    candidate.advertisedOutputLimit = persisted.advertisedOutputLimit
    candidate.maxOutput = persisted.maxOutput
    candidate.contextBudget = persisted.contextBudget
    candidate.contextSource = persisted.contextSource
    candidate.contextReserve = persisted.contextReserve
    candidate.compactionStrategy = persisted.compactionStrategy
    return candidate == persisted
  }
}

// This key is local and ephemeral. Keep the full draft/profile rather than a
// lossy hash; no source file contents are loaded or copied by the native caller.
struct ChatBudgetPreviewKey: Equatable {
  let epoch: Int64
  let directory: URL
  let chat: Chat?
  let selected: String?
  let selectedModel: String
  let input: String
  let draftRevision: UUID?
  var edited: ModelProfile
  let persisted: ModelProfile?
  let revision: Int64
  let context: ContextPreferences
  let knowledge: KnowledgePreferences
  let references: [String: String]
  let project: ProjectRecord?
  let projectContentEpoch: UUID
  let sourceRecord: Int64?
  let sourceDigests: [String]
  let messageRequest: UUID
  let messageSources: [String]
  let attachments: [ChatAttachment]
  let pendingAttachment: ChatAttachment?
  let attachmentRevision: String?
  let opaqueInputPending: Bool
  let general: GeneralPreferences
  let active: Bool
  let ready: Bool
  let transitioning: Bool
  let unsavedCredential: Bool
}

extension WorkspaceStore {
  func chatBudgetPreviewKey(edited: ModelProfile, unsavedCredential: Bool) -> ChatBudgetPreviewKey {
    let chat = selectedChat
    let source = selected.flatMap { reincludeSelections[$0] }
    return ChatBudgetPreviewKey(epoch: identityEpoch, directory: directory,
      chat: chat, selected: selected, selectedModel: profileID, input: draft,
      draftRevision: selected.flatMap { draftRevisions[$0] }, edited: edited,
      persisted: profiles.first { $0.id == edited.id }, revision: configRevision,
      context: contextPreferences, knowledge: knowledgePreferences,
      references: selectedProjectReferences,
      project: projects.first { $0.id == chat?.project }, projectContentEpoch: projectContentEpoch,
      sourceRecord: source?.record, sourceDigests: source?.digests ?? [],
      messageRequest: messageRequestID,
      messageSources: messages.map { "\($0.id):\($0.sourceHash ?? "")" },
      attachments: queuedAttachments, pendingAttachment: pendingAttachment,
      attachmentRevision: attachmentQueueRevision,
      opaqueInputPending: attachmentBusy || !attachmentsLoaded || attachmentSelection != nil
        || screenshotCapture != nil || mediaStarting || mediaCallID != nil,
      general: generalPreferences,
      active: selectedChatBusy || chat?.active == true,
      ready: configurationReady && handle != nil,
      transitioning: workspaceTransitioning || switchingModel || creatingChat || configSaving
        || pendingIdentitySwitch != nil || terminating,
      unsavedCredential: unsavedCredential)
  }

  func previewChatBudget(_ key: ChatBudgetPreviewKey, referencePrice: String? = nil,
                         referencePlanningInput: Int? = nil,
                         completion: @escaping (WorkspaceReply<ChatBudgetPreview>, String?) -> Void) {
    // The ModelEditor owns UUID/disappearance guards. Recheck at the actual
    // production call boundary as well; no readLocalView or new store is used.
    guard key == chatBudgetPreviewKey(edited: key.edited, unsavedCredential: key.unsavedCredential),
      let h = handle, let chat = key.chat, key.unavailableReason == nil,
      let range = key.edited.contextEditorRange else {
      completion(WorkspaceReply(ok: false, error: "聊天或模型已变化，请重新预览。", data: nil), nil)
      return
    }
    let refs: [[String: String]] = chat.project.isEmpty ? [] : key.references.keys.sorted().map {
      ["path": $0, "sha256": key.references[$0]!]
    }
    var context = key.context.request(for: key.edited, budget: range)
    if let record = key.sourceRecord {
      context["reinclude"] = ["record": record, "digests": key.sourceDigests]
    }
    var payload: [String: Any] = [
      "op": "context.preview", "chat": chat.id, "model": key.edited.id,
      "revision": key.revision, "input": key.input,
      "context": context,
      "projectContext": refs,
      "ptcOnly": !chat.project.isEmpty && key.general.projectPTCOnly,
      "inboxAutoTurn": !chat.project.isEmpty && key.general.projectInboxAutoTurn,
      "knowledge": ["memory": key.knowledge.memory, "rag": key.knowledge.rag],
    ]
    if let referencePrice { payload["referencePrice"] = referencePrice }
    if let allowance = referencePlanningInput {
      payload["referencePlanningInput"] = allowance
    }
    guard let bytes = try? JSONSerialization.data(withJSONObject: payload, options: .sortedKeys),
      let raw = String(data: bytes, encoding: .utf8) else {
      completion(WorkspaceReply(ok: false, error: "预算快照编码失败。", data: nil), nil)
      return
    }
    let epoch = identityEpoch
    queue.async {
      let reply = self.decode(dc_workspace_request(h.raw, raw), as: WorkspaceReply<ChatBudgetPreview>.self)
        ?? WorkspaceReply(ok: false, error: "本地服务返回了无效预算结果。", data: nil)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === h else { return }
        completion(reply, raw)
      }
    }
  }
}

extension ChatBudgetPreviewKey {
  // Applying a recommendation edits only C. Other source/strategy/quote/config
  // changes invalidate its original transient Save application.
  func hasSameAdviceSource(as other: ChatBudgetPreviewKey) -> Bool {
    var before = self
    before.edited.contextBudget = other.edited.contextBudget
    return before == other
  }
  var unavailableReason: String? {
    guard ready, !transitioning else { return "配置或聊天正在切换，请稍后刷新预览。" }
    guard let chat, selected == chat.id, chat.model == edited.id, selectedModel == edited.id else {
      return "请先选择使用此模型配置的聊天。以下仍可编辑全局模型能力预算。"
    }
    guard let persisted, !unsavedCredential,
      ChatBudgetPreview.matchesPersistedConnection(edited, persisted) else {
      return "连接、提示词、认证或模型请求选项尚未保存；请先保存模型连接，再预览当前聊天草稿。"
    }
    guard !active else { return "当前回合运行中或恢复状态未确定，暂不预测下一回合预算。" }
    guard attachments.isEmpty, pendingAttachment == nil, !opaqueInputPending else {
      return "附件或媒体仍待确认，或草稿含附件，暂不能准备完整快照；不会忽略这些输入计算下限。"
    }
    guard (edited.compactionStrategy ?? context.strategy) != "external" else {
      return "当前使用外部压缩策略，其动态输入暂不可估算；不会执行外部服务来生成预览。"
    }
    guard edited.contextEditorRange != nil else { return "请先填写可用的窗口、输出和协议余量，再预览当前聊天草稿。" }
    return nil
  }
}
