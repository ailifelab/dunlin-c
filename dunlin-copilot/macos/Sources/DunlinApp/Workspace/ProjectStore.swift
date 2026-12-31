import AppKit
import CDesktop
import CryptoKit
import SwiftUI

enum ProjectRemovalMode: String, CaseIterable {
  case keep, archive, delete

  var title: String {
    switch self {
    case .keep: return appText("project.disconnect_keep_chats_6ea60990e")
    case .archive: return appText("project.disconnect_archive_chats_82e740caa")
    case .delete: return appText("project.permanently_delete_project_chats_e5de29411")
    }
  }

  static func choice(_ response: NSApplication.ModalResponse) -> Self? {
    let first = NSApplication.ModalResponse.alertFirstButtonReturn.rawValue
    return allCases.enumerated().first { first + $0.offset == response.rawValue }?.element
  }
}

struct ProjectRemovalReview: Equatable {
  let project: ProjectRecord
  let members: [Chat]
  let cleanup: [ChatCleanupPreview]
  let fingerprint: SHA256.Digest

  @MainActor func alert() -> NSAlert {
    let alert = NSAlert()
    alert.alertStyle = .warning
    alert.messageText = appText("project.remove_item_784ad68c4", "\(project.name)")
    let archived = members.filter(\.archived).count
    let messages = cleanup.reduce(0) { $0 + $1.messages }
    let memories = cleanup.reduce(0) { $0 + $1.memories }
    alert.informativeText = appText("project.total_chats_which_37c0b7e9e", "\(members.count)", "\(archived)", "\(messages)", "\(memories)")
    let path = NSTextField(wrappingLabelWithString: project.path)
    path.isSelectable = true
    path.frame = NSRect(x: 0, y: 0, width: 420, height: 44)
    path.setAccessibilityIdentifier("project.remove.path")
    alert.accessoryView = path
    for mode in ProjectRemovalMode.allCases {
      let button = alert.addButton(withTitle: mode.title)
      button.hasDestructiveAction = mode == .delete
      button.keyEquivalent = ""
      button.setAccessibilityIdentifier(mode == .delete ? "project.remove.confirm" : "project.remove." + mode.rawValue)
    }
    let cancel = alert.addButton(withTitle: appText("common.cancel"))
    cancel.keyEquivalent = "\u{1b}"
    cancel.setAccessibilityIdentifier("project.remove.cancel")
    alert.window.defaultButtonCell = nil
    return alert
  }
}

extension WorkspaceStore {
  func invalidateProjectContent() {
    projectContentEpoch = UUID()
    projectReferenceRequestID = UUID()
    selectedProjectReferences = [:]
    referencePreviews = [:]
    projectReferences = []
    projectFiles = []
    fileDirectory = ""
    openedDocument = nil
  }
  func workspaceRequest<T: Decodable>(
    _ body: [String: Any], as type: T.Type, mailbox: Bool = false,
    completion: @escaping (WorkspaceReply<T>) -> Void
  ) {
    guard let handle,
      let data = try? JSONSerialization.data(withJSONObject: body, options: .sortedKeys),
      let raw = String(data: data, encoding: .utf8)
    else {
      completion(WorkspaceReply(ok: false, error: appText("project.local_storage_ready_ce1eddb26"), data: nil))
      return
    }
    let epoch = identityEpoch
    let principal = currentIdentity?.id ?? ""
    let requestQueue = mailbox ? agentMailQueue : queue
    requestQueue.async {
      if let code = dc_identity_access_error(handle.raw, principal) {
        let error = String(cString: code)
        DispatchQueue.main.async {
          if self.identityEpoch == epoch { completion(WorkspaceReply(ok: false, error: error, data: nil)) }
        }
        return
      }
      let reply = mailbox ? dc_agent_mail_request(handle.raw, raw) : dc_workspace_request(handle.raw, raw)
      let result =
        self.decode(reply, as: WorkspaceReply<T>.self)
        ?? WorkspaceReply(ok: false, error: appText("project.local_service_returned_invalid_f4d837c87"), data: nil)
      DispatchQueue.main.async { if self.identityEpoch == epoch { completion(result) } }
    }
  }
  func workspaceError(_ code: String?) -> String {
    switch code {
    case "identity_access_denied", "identity_not_bound": return appText("project.identity_92dc92407", "\(code ?? "identity_access_denied")")
    case "duplicate_name_or_directory_or_revision_conflict": return appText("project.project_name_directory_7a58908d3")
    case "unavailable_or_overlapping_directory": return appText("project.directory_does_exist_50e1f6bde")
    case "active_checkpoint": return appText("project.there_still_uncompleted_rounds_9dd2dd27a")
    case "directory_identity_changed": return appText("project.directory_which_c97df20e9")
    case "revision_conflict": return appText("project.properties_updated_db1fa28d0")
    case "invalid_project", "invalid_name": return appText("project.complete_valid_project_name_d5a694ae9")
    case "project_unavailable": return appText("project.project_directory_c4f1d16f0")
    case "reference_version_conflict": return appText("project.information_changed_03f43121c")
    case "unsafe_or_unreadable_path": return appText("project.document_readable_only_8ea32163e")
    default: return code ?? appText("extensions.operation_failed_0c3b4cf7a")
    }
  }
  func reloadProjects() {
    let request = UUID()
    pendingProjectList = (request, [:])
    workspaceRequest(["op": "projects.list"], as: [ProjectRecord].self) { result in
      guard let pending = self.pendingProjectList, pending.request == request else { return }
      self.pendingProjectList = nil
      if result.ok {
        // 读写在同一串行队列执行，但主线程可能在收到列表前已响应新的点击。
        // 仅合并这次读取之后的收展意图，保留存储返回的项目顺序、删除和属性更新。
        var updated = result.data ?? []
        for i in updated.indices {
          if let expanded = pending.expansion[updated[i].id] {
            updated[i].expanded = expanded
          }
        }
        self.projects = updated
      } else {
        self.error = self.workspaceError(result.error)
      }
    }
  }
  // 项目主页和列表只切换视图，沿用聊天导航准入。管理操作仍按各自的忙碌和权限条件检查。
  var canBrowseProjects: Bool {
    canNavigateChats && !guestLocked && pendingIdentitySwitch == nil && !terminating
      && !creatingChat && !switchingModel && !workspaceTransitioning && !attachmentInteraction && !projectSaving
  }
  func browseProjects() {
    guard canBrowseProjects else { return }
    route = "projects"
    reloadProjects()
  }
  func openProject(_ project: ProjectRecord) {
    guard canBrowseProjects, let project = projects.first(where: { $0.id == project.id }) else { return }
    if let selected { persistDraft(selected) }
    selectedProject = project.id
    route = "project"
    projectPage = "chats"
    invalidateProjectContent()
    fileDirectory = ""
    projectFiles = []
    openedDocument = nil
    reloadProjects()
    if project.available { listProjectFiles(project.id) }
    reloadProjectReferences(project)
  }
  func editProject(_ project: ProjectRecord) {
    guard !busy, !workspaceTransitioning else { return }
    let canonical = projects.first(where: { $0.id == project.id }) ?? project
    projectEditorError = ""
    editingProject = canonical
    if canonical.revision > 0 {
      selectedProject = canonical.id
      route = "projectSettings"
    }
  }
  func chooseProjectDefaultFolder(_ project: ProjectRecord) {
    guard !busy, !projectSaving, !workspaceTransitioning,
      let canonical = projects.first(where: { $0.id == project.id }) else { return }
    let panel = NSOpenPanel()
    panel.canChooseFiles = false
    panel.canChooseDirectories = true
    panel.canCreateDirectories = true
    panel.prompt = appText("project.select_default_folder_979ad3d44")
    panel.message = appText("project.different_directories_used_onl_71f482262")
    guard panel.runModal() == .OK, let url = panel.url?.resolvingSymlinksInPath() else { return }
    var next = canonical
    next.path = url.path
    next.bookmark = (try? url.bookmarkData(options: .minimalBookmark).base64EncodedString()) ?? ""
    saveProject(next, relink: true, navigate: false)
  }
  func saveProject(
    _ project: ProjectRecord, relink: Bool = false, navigate: Bool = true,
    versions: [String: String]? = nil
  ) {
    guard !busy, !projectSaving,
      let data = try? JSONEncoder().encode(project),
      var body = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
    else { return }
    body["op"] = project.revision == 0 ? "projects.create" : "projects.update"
    body["relink"] = relink
    if let versions { body["contextVersions"] = versions }
    projectSaving = true
    workspaceRequest(body, as: ProjectRecord.self) { result in
      self.projectSaving = false
      if result.ok, let saved = result.data {
        self.invalidateProjectContent()
        if let index = self.projects.firstIndex(where: { $0.id == saved.id }) {
          self.projects[index] = saved
        }
        if navigate {
          self.editingProject = nil
          self.projectEditorError = ""
          self.selectedProject = saved.id
          self.route = "project"
        }
        self.reloadProjects()
        self.reload()
        if self.currentProject?.id == saved.id { self.reloadProjectReferences(saved) }
        if saved.available && self.currentProject?.id == saved.id {
          self.listProjectFiles(saved.id)
        }
      } else {
        if navigate {
          self.projectEditorError = self.workspaceError(result.error)
        } else {
          self.error = self.workspaceError(result.error)
        }
      }
    }
  }
  func toggleProjectExpansion(_ id: String) {
    guard canBrowseProjects, let i = projects.firstIndex(where: { $0.id == id }) else { return }
    // 行按钮的快照可能尚未刷新，快速连点也要基于当前值翻转。
    let value = !projects[i].expanded
    pendingProjectList?.expansion[id] = value
    projects[i].expanded = value
    workspaceRequest(
      ["op": "projects.expanded", "id": id, "value": value], as: NoData.self
    ) {
      if !$0.ok {
        self.error = self.workspaceError($0.error)
        self.reloadProjects()
      }
    }
  }
  func removeProject(_ project: ProjectRecord) {
    guard !workspaceTransitioning, !projectSaving, !creatingChat, !attachmentInteraction,
      !terminating, !guestLocked, pendingIdentitySwitch == nil, let owner = handle,
      let principal = currentIdentity?.id else {
      error = appText("project.workspaces_available_d6df5c85d")
      projectEditorError = error
      return
    }
    /* 其他项目任务运行时仍可移除非运行项目；目标项目自身有运行中聊天仍阻止。 */
    guard !projectHasRunningChats(project.id) else {
      error = appText("project.item_still_e54eca78f")
      projectEditorError = error
      return
    }
    let epoch = identityEpoch
    let pendingDrafts = draftQueue
    deletingChats = true
    // 等待菜单关闭和已有草稿写入，复核范围包含归档聊天，不使用卡片上的未归档数代替。
    queue.async {
      pendingDrafts.sync {}
      let review = self.projectRemovalReview(owner, principal, project)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === owner else { return }
        guard let review, !self.projectHasRunningChats(project.id),
          !self.terminating, !self.guestLocked, self.pendingIdentitySwitch == nil else {
          self.projectRemovalFailed(appText("project.project_changed_there_bab780dc9"))
          return
        }
        let response = review.alert().runModal()
        guard self.identityEpoch == epoch, self.handle === owner else { return }
        guard let mode = ProjectRemovalMode.choice(response) else {
          self.deletingChats = false
          return
        }
        guard !self.terminating, !self.guestLocked, self.pendingIdentitySwitch == nil,
          !self.projectHasRunningChats(project.id), !self.projectSaving, !self.creatingChat else {
          self.projectRemovalFailed(appText("project.status_changed_30855ca72"))
          return
        }
        self.queue.async {
          let result = self.applyProjectRemoval(owner, principal, review, mode)
          DispatchQueue.main.async {
            guard self.identityEpoch == epoch, self.handle === owner else { return }
            self.finishProjectRemoval(review, mode, result)
          }
        }
      }
    }
  }

  private func projectRemovalFailed(_ reason: String) {
    deletingChats = false
    error = reason
    projectEditorError = reason
  }

  private func finishProjectRemoval(_ review: ProjectRemovalReview, _ mode: ProjectRemovalMode,
                                    _ result: WorkspaceReply<ProjectRemovalReceipt>?) {
    guard let result, result.ok else {
      projectRemovalFailed(result.map { workspaceError($0.error) } ?? appText("project.removal_unconfirmed_refresh_check_resul_3bc351e06"))
      reloadProjects()
      reload()
      return
    }
    deletingChats = false
    editingProject = nil
    projectEditorError = ""
    selectedProject = nil
    invalidateProjectContent()
    if mode == .delete, let removed = result.data {
      forgetRemovedProjectChats(removed.deletedChats)
    }
    knowledgeProjectRemoved.send(review.project.id)
    route = "projects"
    if searchProject == review.project.id {
      invalidateHistorySearch()
      searchProject = ""
    } else {
      refreshHistorySearchAfterMove()
    }
    reloadProjects()
    reload()
    reloadGrants()
  }

  // 在同一属主队列连续复核、提交，不把界面缓存的成员列表当作删除范围。
  nonisolated func projectRemovalReview(_ owner: NativeStoreReference, _ principal: String,
                                        _ expected: ProjectRecord) -> ProjectRemovalReview? {
    guard dc_identity_access_error(owner.raw, principal) == nil,
      let list = decode(dc_workspace_request(owner.raw, #"{"op":"projects.list"}"#),
                        as: WorkspaceReply<[ProjectRecord]>.self), list.ok,
      let project = list.data?.first(where: { $0.id == expected.id }),
      project.revision == expected.revision,
      let chats = decode(dc_chats(owner.raw), as: [Chat].self) else { return nil }
    let members = chats.filter { $0.project == project.id }.sorted { $0.id < $1.id }
    guard members.filter({ !$0.archived }).count == project.chatCount else { return nil }
    var cleanup: [ChatCleanupPreview] = []
    var hash = SHA256()
    for chat in members {
      guard !chat.active,
        let query = try? JSONEncoder().encode(["op": "chats.cleanup.preview", "id": chat.id]),
        let summary = decode(dc_workspace_request(owner.raw, String(decoding: query, as: UTF8.self)),
                             as: WorkspaceReply<ChatCleanupPreview>.self),
        summary.ok, let counts = summary.data,
        let metadata = try? JSONEncoder().encode(["op": "chats.metadata", "id": chat.id]),
        let draft = decode(dc_workspace_request(owner.raw, String(decoding: metadata, as: UTF8.self)),
                           as: WorkspaceReply<ChatMetadata>.self), draft.ok, let value = draft.data,
        let history = dc_messages(owner.raw, chat.id) else { return nil }
      defer { dc_free(history) }
      // 同长度替换也必须重审。只保留摘要，不把消息和草稿带入弹窗或日志。
      hash.update(data: Data(SHA256.hash(data: Data(value.draft.utf8))))
      hash.update(bufferPointer: UnsafeRawBufferPointer(start: history, count: strlen(history) + 1))
      cleanup.append(counts)
    }
    return ProjectRemovalReview(project: project, members: members, cleanup: cleanup, fingerprint: hash.finalize())
  }

  struct ProjectRemovalReceipt: Decodable { let deletedChats: [String] }

  nonisolated func applyProjectRemoval(_ owner: NativeStoreReference, _ principal: String,
                                       _ review: ProjectRemovalReview, _ mode: ProjectRemovalMode)
    -> WorkspaceReply<ProjectRemovalReceipt>?
  {
    guard projectRemovalReview(owner, principal, review.project) == review else {
      return WorkspaceReply(ok: false, error: appText("project.item_chat_beb2c6b9c"), data: nil)
    }
    var body: [String: Any] = ["op": "projects.remove", "id": review.project.id,
                               "revision": review.project.revision, "mode": mode.rawValue]
    if mode == .delete { body["confirmed"] = true }
    guard let data = try? JSONSerialization.data(withJSONObject: body),
      dc_identity_access_error(owner.raw, principal) == nil,
      let reply = decode(dc_workspace_request(owner.raw, String(decoding: data, as: UTF8.self)),
                         as: WorkspaceReply<ProjectRemovalReceipt>.self) else { return nil }
    guard reply.ok else { return reply }
    // 写入已返回成功时，回读异常只能提示核对，不能再次发送移除请求。
    guard dc_identity_access_error(owner.raw, principal) == nil,
      let list = decode(dc_workspace_request(owner.raw, #"{"op":"projects.list"}"#),
                        as: WorkspaceReply<[ProjectRecord]>.self), list.ok,
      let projects = list.data, !projects.contains(where: { $0.id == review.project.id }),
      let chats = decode(dc_chats(owner.raw), as: [Chat].self),
      !chats.contains(where: { $0.project == review.project.id }) else { return nil }
    let ids = Set(review.members.map(\.id))
    let retained = chats.filter { ids.contains($0.id) }.sorted { $0.id < $1.id }
    if mode == .delete {
      guard retained.isEmpty, reply.data?.deletedChats.sorted() == review.members.map(\.id) else { return nil }
    } else {
      guard retained.count == review.members.count else { return nil }
      for (old, new) in zip(review.members, retained) {
        guard new.id == old.id, new.project.isEmpty, new.workspace == old.workspace,
          new.archived == (mode == .archive || old.archived) else { return nil }
      }
    }
    return reply
  }

  func updateChat(_ chat: Chat, field: String, value: Any) {
    guard !busy else { return }
    workspaceRequest(
      ["op": "chats.update", "id": chat.id, "field": field, "value": value], as: NoData.self
    ) {
      if $0.ok {
        if field == "project" { self.refreshHistorySearchAfterMove() }
        if field == "archived", let archived = value as? Bool, archived, self.selected == chat.id {
          self.selected = nil
          self.messages = []
          self.route = "archive"
        }
        self.reload()
        self.reloadProjects()
      } else {
        self.error = self.workspaceError($0.error)
      }
    }
  }
  func editDraft(_ value: String) {
    guard draft != value else { return }
    draft = value
    if let selected { draftRevisions[selected] = UUID() }
    scheduleDraftSave()
  }
  private func scheduleDraftSave() {
    draftSave?.cancel()
    guard canNavigateChats, route == "chat", let id = selected else { return }
    drafts[id] = draft
    let epoch = identityEpoch
    let task = DispatchWorkItem { [weak self] in
      guard let self, self.identityEpoch == epoch, self.selected == id, self.canNavigateChats else { return }
      self.persistDraft(id)
    }
    draftSave = task
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.35, execute: task)
  }
  func persistDraft(_ id: String, text: String? = nil) {
    guard chats.contains(where: { $0.id == id }) else { return }
    let value = text ?? draft
    // 读回前显示的空白不代表用户清空了草稿。主动删除会先把空串记入 drafts。
    // 切项目、换身份、退出和外部回合结算都要经过这道检查。
    guard drafts[id] != nil || !value.isEmpty else { return }
    drafts[id] = value
    if let submission = followupSubmission(for: id),
       submission.text == value && submission.draftRevision == draftRevisions[id] { return }
    let body = ["op": "chats.update", "id": id, "field": "draft", "value": value]
    guard let handle, let data = try? JSONSerialization.data(withJSONObject: body) else {
      error = appText("project.drafts_saved_b5eafb24b")
      return
    }
    let epoch = identityEpoch
    draftQueue.async {
      let reply = dc_chat_draft_request(handle.raw, String(decoding: data, as: UTF8.self))
      let result = self.decode(reply, as: WorkspaceReply<NoData>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.selected == id, result?.ok != true else { return }
        self.error = appText("project.draft_saved_a0eab04f8") + self.workspaceError(result?.error)
      }
    }
  }
  func restoreChatMetadata(_ id: String) {
    workspaceRequest(["op": "chats.metadata", "id": id], as: ChatMetadata.self) { result in
      guard self.selected == id, self.route == "chat", let value = result.data else { return }
      // Command 可能在草稿返回前开始续聊。允许恢复未读的草稿，保留本地编辑和运行中的模型。
      if self.drafts[id] == nil {
        if self.draft.isEmpty { self.draft = value.draft }
        self.drafts[id] = self.draft
      }
      guard !self.selectedChatBusy else { return }
      if !value.model.isEmpty, self.profiles.contains(where: { $0.id == value.model }) {
        self.profileID = value.model
      } else if self.selectedChat?.active == true {
        self.profileID = ""
        self.error = appText("project.original_model_configuration_341d7e6c6")
      } else if let project = self.currentProject,
        self.profiles.contains(where: { $0.id == project.model })
      {
        self.profileID = project.model
      } else {
        self.profileID = self.defaultProfileID
      }
    }
  }
  func listProjectFiles(_ id: String, path: String = "") {
    guard !busy else { return }
    fileDirectory = path
    let scope = projectContentEpoch
    workspaceRequest(projectFileRequest("files.list", project: id, path: path), as: [ProjectFile].self) {
      result in
      guard self.currentProject?.id == id, self.fileDirectory == path,
        self.projectContentEpoch == scope else { return }
      if result.ok {
        self.projectFiles = (result.data ?? []).sorted {
          $0.directory != $1.directory
            ? $0.directory : $0.name.localizedStandardCompare($1.name) == .orderedAscending
        }
      } else {
        self.error = self.workspaceError(result.error)
      }
    }
  }
  func readProjectDocument(
    _ project: ProjectRecord, path: String,
    completion: ((ProjectDocument) -> Void)? = nil
  ) {
    let scope = projectContentEpoch
    workspaceRequest(
      projectFileRequest("files.read", project: project.id, path: path), as: ProjectDocument.self
    ) { result in
      guard self.projectContentEpoch == scope, self.currentProject?.id == project.id,
        self.currentProject?.path == project.path else { return }
      if result.ok, let doc = result.data {
        if self.currentProject?.id == project.id { self.referencePreviews[path] = doc }
        if let completion {
          completion(doc)
        } else if self.currentProject?.id == project.id {
          self.openedDocument = doc
        }
      } else {
        self.error = self.workspaceError(result.error)
      }
    }
  }
  func pinContext(_ project: ProjectRecord, path: String) {
    guard !busy else { return }
    readProjectDocument(project, path: path) { doc in
      guard self.currentProject?.id == project.id else { return }
      var next = project
      if !next.context.contains(path) {
        next.context.append(path)
        self.saveProject(next, navigate: false, versions: [path: doc.sha256])
      }
    }
  }
  func unpinContext(_ project: ProjectRecord, path: String) {
    selectedProjectReferences.removeValue(forKey: path)
    var next = project
    next.context.removeAll { $0 == path }
    saveProject(next, navigate: false)
  }
  func reloadProjectReferences(_ project: ProjectRecord) {
    let requestID = UUID()
    projectReferenceRequestID = requestID
    workspaceRequest(
      projectFileRequest("files.references", project: project.id), as: [ProjectReferenceState].self
    ) { result in
      guard self.currentProject?.id == project.id, self.projectReferenceRequestID == requestID
      else { return }
      if result.ok {
        self.projectReferences = result.data ?? []
      } else {
        self.error = self.workspaceError(result.error)
      }
    }
  }
  private func projectFileRequest(_ op: String, project: String, path: String? = nil) -> [String: Any] {
    var body: [String: Any] = ["op": op, "project": project]
    if let path { body["path"] = path }
    if route == "chat", let chat = selectedChat, chat.project == project { body["chat"] = chat.id }
    return body
  }
  func selectProjectReference(_ project: ProjectRecord, path: String, enabled: Bool) {
    guard !busy else { return }
    if !enabled {
      selectedProjectReferences.removeValue(forKey: path)
      return
    }
    let chat = selected
    let epoch = projectReferenceRequestID
    readProjectDocument(project, path: path) { doc in
      guard self.currentProject?.id == project.id, self.selected == chat,
        self.projectReferenceRequestID == epoch
      else { return }
      self.selectedProjectReferences[path] = doc.sha256
    }
  }
  func acknowledgeProjectReference(_ project: ProjectRecord, path: String) {
    guard !busy, let doc = referencePreviews[path],
      let row = projectReferences.first(where: { $0.path == path }), row.currentSHA == doc.sha256
    else {
      error = appText("project.preview_document_0f369c412")
      return
    }
    saveProject(project, navigate: false, versions: [path: doc.sha256])
  }
}
