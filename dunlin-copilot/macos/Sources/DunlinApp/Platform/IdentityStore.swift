import AppKit
import CDesktop
import SwiftUI

private struct IdentityTransitionSheet: View {
  let source: String
  let target: DesktopIdentity
  let activity: String
  let finish: (Bool) -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      Text("切换到" + target.name).font(.title2.weight(.semibold))
      Text(target.kind == "shared" ? "接下来使用家庭共享的聊天、资料与记忆。" : "接下来使用目标身份的聊天、资料与记忆。")
        .foregroundStyle(.secondary)
      VStack(alignment: .leading, spacing: 10) {
        Label("当前空间还有活动", systemImage: "clock").font(.headline)
        Text(activity + "将请求停止并等待状态确认。")
        Text("草稿、历史与授权记录保留在" + source + "的空间。")
      }.font(.callout).padding(20).frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 10))
      Text(target.kind == "shared" ? "家庭成员只能看到你明确共享的内容。" : "不同身份的聊天和记忆分别保存。")
        .foregroundStyle(.secondary)
      HStack {
        Spacer()
        Button("留在当前空间") { finish(false) }.keyboardShortcut(.cancelAction)
        Button("停止活动并切换") { finish(true) }.buttonStyle(.borderedProminent)
      }.padding(.top, 12)
    }.padding(28).frame(width: 650)
  }
}

extension WorkspaceStore {
  var currentIdentity: DesktopIdentity? { identities.first(where: { $0.selected }) }
  func identityRequest(_ body: [String: Any], completion: @escaping (Bool) -> Void = { _ in }) {
    guard !busy, let catalog = identityCatalog,
      let data = try? JSONSerialization.data(withJSONObject: body),
      let raw = String(data: data, encoding: .utf8)
    else { completion(false); return }
    let epoch = identityEpoch
    queue.async {
      let result = self.decode(
        dc_identity_request(catalog.raw, raw), as: WorkspaceReply<[DesktopIdentity]>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { completion(false); return }
        if let result, result.ok {
          self.identities = result.data ?? []
          completion(true)
        } else {
          if let rows = result?.data { self.identities = rows }
          switch result?.error {
          case "identity_in_use": self.error = "该身份仍在使用中，请关闭相关窗口或等待任务结束后重试。"
          case "identity_unsafe_directory": self.error = "身份目录缺失、已被替换或无法安全访问，已停止删除。"
          case "identity_purge_pending": self.error = "部分数据尚未清理，请检查目录权限并继续删除。"
          case "identity_protected", "identity_selected_or_shared_member":
            self.error = "无法操作该身份，请先切换到其他身份并移除引用它的家庭共享空间。"
          default: self.error = "身份操作未完成：" + (result?.error ?? "存储错误")
          }
          completion(false)
        }
      }
    }
  }
  func createIdentity(name: String, shared: Bool, members: [String], completion: @escaping (Bool) -> Void = { _ in }) {
    let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { completion(false); return }
    identityRequest([
      "op": "create", "id": UUID().uuidString, "name": trimmed,
      "kind": shared ? "shared" : "person", "members": shared ? members : [],
    ], completion: completion)
  }
  var canRequestIdentitySwitch: Bool {
    pendingIdentitySwitch == nil && !creatingChat && !switchingModel && !projectSaving
      && !configSaving && !checkingConnection && !workspaceTransitioning && !attachmentInteraction && !localIndexUpdating
      && (!busy || hasChatRuns || !agentWorkers.isEmpty || !helperWorkers.isEmpty || agentQueueRunning)
  }

  func switchIdentity(_ identity: DesktopIdentity) {
    guard canRequestIdentitySwitch, !identity.selected, !identity.hidden else { return }
    guard busy else { selectSettledIdentity(identity); return }
    guard let window = NSApp.keyWindow ?? NSApp.mainWindow
      ?? NSApp.orderedWindows.first(where: { $0.isVisible && $0.canBecomeKey && $0.sheetParent == nil })
    else { return }
    let epoch = identityEpoch
    let workers = agentWorkers.count + helperWorkers.count
    let activity: String
    if workers > 0 {
      activity = "\(workers) 个 Agent 任务仍在运行。"
    } else if compactingChat != nil {
      activity = "正在整理聊天上下文。"
    } else if agentQueueRunning {
      activity = "协作队列正在调度任务。"
    } else {
      activity = "当前聊天正在执行。"
    }
    let sheet = NSWindow(contentRect: .zero, styleMask: [.titled, .fullSizeContentView],
                         backing: .buffered, defer: false)
    sheet.title = "切换到" + identity.name
    sheet.titleVisibility = .hidden
    sheet.titlebarAppearsTransparent = true
    let content = NSHostingView(rootView: IdentityTransitionSheet(
      source: currentIdentity?.name ?? "原身份", target: identity, activity: activity
    ) { [weak window, weak sheet] proceed in
      guard let window, let sheet else { return }
      window.endSheet(sheet, returnCode: proceed ? .OK : .cancel)
    })
    sheet.contentView = content
    sheet.setContentSize(content.fittingSize)
    window.beginSheet(sheet) { reply in
      guard reply == .OK, self.identityEpoch == epoch,
        self.canRequestIdentitySwitch else { return }
      if self.busy {
        self.pendingIdentitySwitch = (identity, epoch)
        self.agentQueueRunning = false
        self.stop()
      } else {
        self.selectSettledIdentity(identity)
      }
    }
  }

  func finishPendingIdentitySwitch() {
    guard let pending = pendingIdentitySwitch, !busy, !hasChatRuns,
      agentWorkers.isEmpty, helperWorkers.isEmpty else { return }
    pendingIdentitySwitch = nil
    if identityEpoch == pending.epoch { selectSettledIdentity(pending.target) }
  }

  func selectSettledIdentity(_ identity: DesktopIdentity, openMemory: Bool = false) {
    guard !busy, !creatingChat, !switchingModel, !projectSaving, !configSaving, !checkingConnection,
      !workspacePlanning, !workspaceSaving, workspaceReview == nil, !identity.selected,
      !attachmentInteraction, !localIndexUpdating, !identity.hidden, let catalog = identityCatalog
    else { return }
    if let selected { persistDraft(selected) }
    saveSettings()
    localIndexWorker?.cancel()
    cancelLocalQuery()
    busy = true
    let epoch = identityEpoch
    let path = identity.directory
    let template = activeCommandTemplatePath
    let pendingDrafts = draftQueue
    queue.async {
      pendingDrafts.sync {}
      guard let rawStore = dc_open(path) else {
        DispatchQueue.main.async {
          self.busy = false
          self.error = "无法打开目标身份，已保留当前身份。"
        }
        return
      }
      guard dc_bind_identity(rawStore, identity.id) != 0 else {
        dc_close(rawStore)
        DispatchQueue.main.async {
          self.busy = false
          self.error = "目标数据与身份绑定不一致，已保留当前身份。"
        }
        return
      }
      _ = dc_configure_platform_grants(rawStore, Bundle.main.bundleIdentifier ?? "org.dunlin.copilot")
      let templateOpened = template.map { dc_configure_workspace_guest(rawStore, $0) != 0 } ?? false
      configureMCPVault(rawStore)
      configureWebSearchVault(rawStore)
      let next = NativeStoreReference(raw: rawStore)
      let data = try? Data(
        contentsOf: URL(fileURLWithPath: path).appendingPathComponent("settings.json"))
      let saved = data.flatMap { try? JSONDecoder().decode(DesktopSettings.self, from: $0) }
      guard let registry = self.loadConfiguration(next) else {
        DispatchQueue.main.async {
          self.busy = false
          self.error = "目标身份的模型配置无法载入，当前身份保留。"
        }
        return
      }
      let configurationWorker = dc_open_agent_worker(next.raw).map { NativeStoreReference(raw: $0) }
      let request = "{\"op\":\"select\",\"id\":\"\(identity.id)\",\"epoch\":\(epoch)}"
      let result = self.decode(
        dc_identity_request(catalog.raw, request), as: WorkspaceReply<[DesktopIdentity]>.self)
      guard let result, result.ok, let rows = result.data else {
        DispatchQueue.main.async {
          self.busy = false
          self.error = "身份已变化，请重试。当前聊天保留。"
        }
        return
      }
      DispatchQueue.main.async {
        self.stopInboundMCP()
        self.handle = next
        self.configurationWorker = configurationWorker
        self.commandEnvironmentLoaded = templateOpened
        self.localIndexSettings = nil
        self.localIndexQueue = nil
        self.localIndexMessage = ""
        self.directory = URL(fileURLWithPath: path, isDirectory: true)
        self.identities = rows
        clearLegacyModelCredentials()
        self.identityEpoch = rows.first(where: { $0.selected })?.epoch ?? epoch + 1
        self.resetAttachments()
        self.selected = nil
        self.selectedProject = nil
        self.editingProject = nil
        self.projects = []
        self.chats = []
        self.agentRequestID = UUID()
        self.agentQueueReadToken = UUID()
        self.agentSourceRevision = [:]
        self.helperReading = false
        self.agentLiveText = [:]
        self.agentLiveTruncated = []
        self.agentHasOlderJobs = false
        self.agentJobs = []
        self.agentQueueRunning = false
        self.agentQueueProject = ""
        self.agentLoading = false
        self.agentError = ""
        self.activeAgentID = nil
        self.messages = []
        self.turnOutcomes = []
        self.turnOutcomesError = nil
        self.turnOutcomesRequest = UUID()
        self.taskProgress = nil
        self.taskProgressChat = nil
        self.taskProgressRequest = UUID()
        self.messagesLoading = false
        self.messageReadError = nil
        self.messageRequestID = UUID()
        self.projectContentEpoch = UUID()
        self.workspaceReview = nil
        self.workspacePlanning = false
        self.workspaceSaving = false
        self.workspaceReviewError = ""
        self.chatCatalogLoaded = false
        self.stopping = false
        self.drafts = [:]
        self.draftRevisions = [:]
        self.followupQueues = [:]
        self.followupSubmissions = [:]
        self.followupRetrySubmissions = [:]
        self.followupChecks = [:]
        self.futureChatPermissions = [:]
        self.projectReferences = []
        self.selectedProjectReferences = [:]
        self.referencePreviews = [:]
        self.projectReferenceRequestID = UUID()
        self.projectPage = "chats"
        self.draft = ""
        self.live = ""
        self.liveReasoning = ""
        self.liveModelName = nil
        self.activity = []
        self.compactionIssueChat = nil
        self.failedTurn = nil
        self.resetRunIssues()
        self.reincludeSelections = [:]
        self.projectEditorError = ""
        self.fileDirectory = ""
        self.pluginFaultNotice = nil
        self.pluginSettingsPage = .inventory
        self.grants = []
        self.grantsLoading = false
        self.grantOlderCursor = nil
        self.grantRequestID = UUID()
        self.hits = []
        self.jumpToMessage = nil
        self.remembering = nil
        self.searchProject = ""; self.searchDays = 0; self.searchedQuery = nil; self.searchFailure = nil
        self.search = ""
        self.route = "chat"
        self.openedDocument = nil
        self.projectFiles = []
        self.error = ""
        self.skillScope = nil
        self.installedThemes = []
        self.pluginPresentations = []
        self.receiptRows = []
        self.receiptCursor = 0
        self.receiptMore = false
        self.receiptError = ""
        self.cleanupChat = nil
        self.selectedReceipt = nil
        self.receiptRequestID = UUID()
        self.connectionStatus = ""
        self.checkingConnection = false
        self.indexStatus = nil
        self.indexWarning = ""
        self.resetImportReview()
        self.configSaving = false
        self.acceptConfiguration(registry)
        self.conversationPage = "chat"
        self.toolFocusSequence = nil
        self.trajectoryRunFocus = nil
        self.trajectoryCallFocus = nil
        let savedModel = saved?.profileID ?? ""
        self.profileID = savedModel.isEmpty || self.profiles.contains(where: { $0.id == savedModel })
          ? savedModel : (self.profiles.first?.id ?? "")
        self.modelSwitchPlan = nil
        self.modelSwitchError = ""
        self.modelSwitchRequestID = UUID()
        let savedDefault = saved?.defaultProfileID ?? self.profileID
        self.defaultProfileID = savedDefault.isEmpty || self.profiles.contains(where: { $0.id == savedDefault })
          ? savedDefault : self.profileID
        self.theme = saved?.theme ?? "system"
        self.settingsSection = openMemory ? "记忆与知识库" : (saved?.settingsSection ?? "通用")
        self.knowledgePage = openMemory ? .memory : .overview
        self.showReasoning = saved?.showReasoning ?? false
        self.generalPreferences = saved?.general ?? GeneralPreferences()
        self.mediaPreferences = saved?.media ?? MediaPreferences()
        self.pluginPages = []; self.pluginClients = []; self.pluginPageID = ""
        self.mediaCalls = []; self.mediaTranscripts = []; self.mediaError = ""; self.mediaStatus = "准备通话"
        self.notificationStatus = ""
        self.notificationPending = false
        self.notificationRequestID = UUID()
        self.contextPreferences = saved?.context ?? ContextPreferences()
        self.knowledgePreferences = saved?.knowledge ?? KnowledgePreferences()
        self.busy = false
        self.registerMemorySubjects()
        self.configureExtensionAssets()
        self.reloadProjects();self.reload()
        self.prepareIndex()
        self.reloadLocalIndex()
        self.startInboundMCP()
      }
    }
  }
}
struct IdentitiesSettings: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var adding = false
  @State private var cleaningSessions = false
  @State private var deleting: DesktopIdentity?
  @State private var expanded = false
  @State private var updating = false

  private func update(_ identity: DesktopIdentity, remove: Bool) {
    guard !updating, !store.busy, !store.workspaceTransitioning else { return }
    updating = true
    store.error = ""
    store.identityRequest(["op": remove ? "remove" : "restore", "id": identity.id]) { success in
      updating = false
      if success && remove { expanded = true }
    }
  }

  private func restriction(_ identity: DesktopIdentity) -> String? {
    if identity.id == "local" { return "本机身份不可删除" }
    if identity.selected { return "切换到其他身份后可移除" }
    let groups = store.identities.filter { !$0.hidden && $0.members.contains(identity.id) }
    return groups.isEmpty ? nil : "请先移除共享空间“" + groups.map { $0.name }.joined(separator: "”、“") + "”"
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      VStack(alignment: .leading, spacing: 0) {
        ForEach(store.identities.filter { !$0.hidden }.sorted { lhs, rhs in
          if lhs.selected != rhs.selected { return lhs.selected }
          if lhs.kind != rhs.kind { return lhs.kind == "person" }
          return lhs.name.localizedStandardCompare(rhs.name) == .orderedAscending
        }) { identity in
          let reason = restriction(identity)
          HStack(spacing: 14) {
            Text(String(identity.name.prefix(1)))
              .font(.headline).foregroundStyle(.white)
              .frame(width: 36, height: 36)
              .background(identity.kind == "shared" ? Color.green : identity.selected ? store.themeTint : Color.indigo, in: Circle())
              .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 4) {
              Text(identity.name).fontWeight(.semibold)
              Text((identity.kind == "shared" ? "家庭共享空间（路由功能未启用）" : "个人空间")
                   + (reason.map { " · " + $0 } ?? ""))
                .font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            if identity.selected {
              Text("当前身份").font(.callout.weight(.medium)).foregroundStyle(store.themeTint)
            } else {
              Button("切换…") { store.switchIdentity(identity) }
                .accessibilityIdentifier("identity.switch.\(identity.id)").disabled(!store.canRequestIdentitySwitch)
            }
            if reason == nil {
              Button("移除") { update(identity, remove: true) }
                .accessibilityIdentifier("identity.remove.\(identity.id)")
                .help("移至已移除的身份，保留数据，可恢复或永久删除")
                .disabled(store.busy || store.workspaceTransitioning)
            }
          }.frame(minHeight: 66)
          Divider()
        }
        Button("添加身份…") { adding = true }.accessibilityIdentifier("identity.add")
          .disabled(store.busy).padding(.vertical, 14)
      }.padding(.horizontal, 20).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      Text("移除会保留数据，可在“已移除的身份”中恢复或永久删除。家庭成员字段仅为机器人平台预留，路由功能未启用。")
        .font(.callout).foregroundStyle(.secondary)
      Button("清理当前身份的会话…") { cleaningSessions = true }
        .accessibilityIdentifier("identity.sessions.cleanup")
        .disabled(store.busy || store.workspaceTransitioning || store.attachmentInteraction || store.chats.isEmpty)
      if store.identities.contains(where: { $0.hidden }) {
        DisclosureGroup("已移除的身份", isExpanded: $expanded) {
          ForEach(store.identities.filter { $0.hidden }) { identity in
            HStack {
              Text(identity.name)
              Spacer()
              if identity.deletionPending == true {
                Text("删除未完成").foregroundStyle(.secondary)
              } else if let member = store.identities.first(where: { $0.hidden && identity.members.contains($0.id) }) {
                Text("请先恢复或永久删除成员“" + member.name + "”").foregroundStyle(.secondary)
              } else {
                Button("恢复") { update(identity, remove: false) }
                  .accessibilityIdentifier("identity.restore.\(identity.id)")
              }
              Button(identity.deletionPending == true ? "继续删除…" : "永久删除…", role: .destructive) {
                deleting = identity
              }.accessibilityIdentifier("identity.purge.\(identity.id)")
            }.padding(.vertical, 6).disabled(store.busy || store.workspaceTransitioning)
          }
        }
      }
      if !store.error.isEmpty { Text(store.error).foregroundStyle(.red) }
    }.disabled(updating)
      .sheet(item: $deleting) { identity in
        IdentityDeletionSheet(identity: identity).settingsSheetSurface(store)
      }
      .sheet(isPresented: $adding) { IdentityEditor().settingsSheetSurface(store) }
      .sheet(isPresented: $cleaningSessions) { IdentitySessionCleanup().settingsSheetSurface(store) }
      .onChange(of: store.identityEpoch) { _, _ in adding = false; cleaningSessions = false; deleting = nil }
  }
}

private struct IdentityDeletionSheet: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let identity: DesktopIdentity
  @State private var confirmation = ""
  @State private var working = false
  @State private var issue = ""

  private var ready: Bool {
    !working && !store.busy && !store.workspaceTransitioning && identity.epoch == store.identityEpoch
      && confirmation == identity.name && identity.id != "local"
      && store.identities.contains { $0.id == identity.id && $0.hidden && !$0.selected && $0.name == identity.name }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("永久删除“" + identity.name + "”？").font(.title2.weight(.semibold))
      Text("此身份的聊天、附件、记忆、设置和授权记录将从本机删除，无法恢复。")
      Text("保留其他身份、外部项目文件和系统钥匙串中的凭据。不会注销服务商账号。")
        .foregroundStyle(.secondary)
      TextField("输入身份名称以确认", text: $confirmation)
        .textFieldStyle(.roundedBorder).accessibilityIdentifier("identity.delete.name")
        .disabled(working)
      if !issue.isEmpty { Text(issue).foregroundStyle(.red) }
      HStack {
        Button("取消") { dismiss() }.keyboardShortcut(.cancelAction).disabled(working)
          .accessibilityIdentifier("identity.delete.cancel")
        Spacer()
        if working { ProgressView().controlSize(.small) }
        Button("永久删除", role: .destructive) {
          guard ready else { return }
          working = true
          store.error = ""
          store.identityRequest(["op": "purge", "id": identity.id, "confirmName": identity.name]) { ok in
            working = false
            if ok { dismiss() } else { issue = store.error.isEmpty ? "身份状态已变化，请重新确认。" : store.error }
          }
        }.disabled(!ready).accessibilityIdentifier("identity.delete.confirm")
      }
    }.padding(24).frame(width: 460).interactiveDismissDisabled(working)
  }
}

private struct IdentityCleanupPreview: Decodable { let exclusiveBytes: Int64 }

private struct IdentitySessionCleanup: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var reviewed: [Chat] = []
  @State private var exclusiveBytes: Int64 = 0
  @State private var loaded = false
  @State private var working = false
  @State private var issue = ""
  @State private var epoch: Int64 = 0

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("清理当前身份的会话").font(.title2.weight(.semibold))
      Text(store.currentIdentity?.name ?? "当前身份").font(.headline)
      if loaded {
        Text("已预览 \(reviewed.count) 个会话，预计清理 " + ByteCountFormatter.string(fromByteCount: exclusiveBytes, countStyle: .file) + " 专属数据。")
      } else if issue.isEmpty { ProgressView("正在预览会话…") }
      Text("删除预览中这些会话的聊天、草稿和专属附件。独立保存的记忆、项目文件、已执行操作的效果及其他身份的数据会保留。")
        .foregroundStyle(.secondary)
      if !issue.isEmpty { Text(issue).foregroundStyle(.red) }
      HStack {
        SheetDismissButton("取消", dismiss: dismiss).keyboardShortcut(.cancelAction)
        Spacer()
        Button("删除预览中的会话", role: .destructive) { apply() }
          .accessibilityIdentifier("identity.sessions.cleanup.confirm")
          .disabled(!loaded || reviewed.isEmpty || store.busy || store.workspaceTransitioning || epoch != store.identityEpoch)
      }.disabled(working)
    }.padding(28).frame(width: 590).interactiveDismissDisabled(working)
      .onAppear(perform: preview)
      .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }

  private func preview() {
    epoch = store.identityEpoch
    reviewed = store.chats
    guard !reviewed.contains(where: { store.isChatRunning($0.id) }) else {
      issue = "当前身份仍有正在执行的会话，请等待任务停止后再清理。"; return
    }
    func next(_ index: Int) {
      guard epoch == store.identityEpoch else { return }
      guard index < reviewed.count else { loaded = true; return }
      store.workspaceRequest(["op": "chats.cleanup.preview", "id": reviewed[index].id], as: IdentityCleanupPreview.self) { reply in
        guard epoch == store.identityEpoch else { return }
        guard reply.ok, let result = reply.data else { issue = reply.error ?? "会话预览失败，请重新打开。"; return }
        exclusiveBytes += result.exclusiveBytes
        next(index + 1)
      }
    }
    next(0)
  }

  private func apply() {
    guard loaded, epoch == store.identityEpoch, !working else { return }
    working = true
    store.deleteReviewedChats(reviewed) { count in
      working = false
      if count == reviewed.count { dismiss() }
      else { loaded = false; issue = "已清理 \(count) 个会话，其余会话可能仍在运行或存储状态已变化。请重新预览。" }
    }
  }
}

private struct IdentityEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var name = ""
  @State private var shared = false
  @State private var members: Set<String> = []
  @State private var saving = false
  @State private var error = ""
  private var trimmed: String { name.trimmingCharacters(in: .whitespacesAndNewlines) }

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("添加身份").font(.title2.weight(.semibold))
      TextField("身份名称", text: $name).textFieldStyle(.roundedBorder).accessibilityIdentifier("identity.name")
      Toggle("家庭或团队共享身份", isOn: $shared)
      if shared {
        Text("共享空间成员").font(.headline)
        ScrollView {
          VStack(alignment: .leading, spacing: 8) {
            ForEach(store.identities.filter { !$0.hidden && $0.kind == "person" }) { member in
              Toggle(member.name, isOn: Binding(get: { members.contains(member.id) },
                set: { if $0 { members.insert(member.id) } else { members.remove(member.id) } }))
            }
          }.frame(maxWidth: .infinity, alignment: .leading)
        }.frame(maxHeight: 220)
      }
      if !error.isEmpty { Text(error).foregroundStyle(.red) }
      HStack {
        SheetDismissButton("取消", dismiss: dismiss).keyboardShortcut(.cancelAction)
        Spacer()
        Button("添加身份") {
          guard !saving else { return }
          if store.identities.contains(where: { $0.name == trimmed }) {
            error = "这个名称已经存在，请选择其他名称。"; return
          }
          saving = true
          store.createIdentity(name: trimmed, shared: shared, members: Array(members).sorted()) { ok in
            saving = false
            if ok { dismiss() } else { error = store.error.isEmpty ? "无法保存身份，请稍后重试。" : store.error }
          }
        }.keyboardShortcut(.defaultAction)
          .disabled(store.busy || trimmed.isEmpty || trimmed.utf8.count > 128 || (shared && members.count > 32))
          .accessibilityIdentifier("identity.create")
      }
    }.disabled(saving).interactiveDismissDisabled(saving).padding(24).frame(width: 430)
  }
}
