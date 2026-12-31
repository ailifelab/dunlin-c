import AppKit
import CDesktop
import SwiftUI
import Security
import LocalAuthentication

// C 的校验回调是同步的。只在宿主串行队列等待，系统回复不依赖主线程或该队列。
private final class GuestBiometricResult: @unchecked Sendable {
  private let finished = DispatchSemaphore(value: 0)
  private var decision: Int32 = 0

  func evaluate(_ context: LAContext, reason: String) -> Int32 {
    context.localizedFallbackTitle = appText("identity.use_administrator_password_88117787e")
    context.evaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, localizedReason: reason) { success, error in
      // 只有显式选择密码才转入系统授权。取消、切换用户和其他错误都终止本次操作。
      self.decision = success ? 1 : ((error as? LAError)?.code == .userFallback ? -1 : 0)
      self.finished.signal()
    }
    finished.wait()
    return decision
  }
}

private func verifyGuestAdmin(_ operation: UnsafeMutableRawPointer?) -> Int32 {
  guard !Thread.isMainThread else { return 0 }
  let context = LAContext()
  if dc_macos_guest_admin_member() == 1,
    context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: nil),
    context.biometryType == .touchID {
    let reason = operation.map { String(cString: $0.assumingMemoryBound(to: CChar.self)) } ?? appText("identity.exiting_visitors_mode_99a0ed643")
    let decision = GuestBiometricResult().evaluate(context, reason: reason)
    if decision == 1 { return dc_macos_guest_admin_member() }
    if decision == 0 { return 0 }
  }
  // 非管理员、无可用指纹或明确选择密码时，单独向系统申请管理员授权。
  var auth: AuthorizationRef?
  guard AuthorizationCreate(nil, nil, [], &auth) == errAuthorizationSuccess, let auth else { return 0 }
  defer { AuthorizationFree(auth, [.destroyRights]) }
  return "system.privilege.admin".withCString { name in
    var item = AuthorizationItem(name: name, valueLength: 0, value: nil, flags: 0)
    return withUnsafeMutablePointer(to: &item) { pointer in
      var rights = AuthorizationRights(count: 1, items: pointer)
      return AuthorizationCopyRights(auth, &rights, nil, [.interactionAllowed, .extendRights], nil)
        == errAuthorizationSuccess ? 1 : 0
    }
  }
}

extension DesktopIdentity {
  // 只翻译初始本机身份的系统名称，用户命名和删除确认都使用原始值。
  var interfaceName: String {
    let key = "workspace.local_identity_ac0129db8"
    return id == "local" && appSourceKey(name) == key ? appLabel(name) : name
  }
  var displayName: String {
    kind == "guest" ? (name.isEmpty ? appText("identity.visitors_8b358d0f9") : name) + " · " + id.suffix(8) : interfaceName
  }
}

struct GuestLine: Decodable {
  let role: String
  let content: String
}

extension WorkspaceStore {
  var guestLock: URL { rootDirectory.appendingPathComponent("guest.locked") }

  func enterGuest(_ target: DesktopIdentity) {
    guard !guestLocked, !busy, !hasChatRuns, mediaEngine == nil, !mediaStarting,
      !workspaceTransitioning, !creatingChat, !configSaving, !switchingModel,
      let owner = handle, target.guestRevision != nil, identities.contains(target),
      !target.hidden, target.kind == "guest" else { return }
    // 先落盘再交接，异常退出后必须由管理员解锁才能显示原窗口。
    do { try Data().write(to: guestLock, options: .atomic) }
    catch { self.error = appText("identity.could_lock_identity_a08d47b6e"); return }
    stopInboundMCP()
    guestOwner = owner
    guestWorker = configurationWorker
    handle = nil
    configurationWorker = nil
    guestTarget = target
    guestLocked = true
    guestRequest(nil)
  }

  func leaveGuest() {
    guard guestLocked, !guestPending else { return }
    guestPending = true
    queue.async {
      let verified = verifyGuestAdmin(nil) == 1
      DispatchQueue.main.async {
        self.guestPending = false
        if verified && self.guestLocked { self.finishLeavingGuest() }
      }
    }
  }

  private func finishLeavingGuest() {
    do { try FileManager.default.removeItem(at: guestLock) }
    catch { guestError = appText("identity.couldnt_unlock_guest_mode_63f345972"); return }
    guestLines = []
    guestError = ""
    guestTarget = nil
    handle = guestOwner
    configurationWorker = guestWorker
    guestOwner = nil
    guestWorker = nil
    guestLocked = false
    if handle == nil { retryWorkspaceLoad() } else { startInboundMCP() }
  }

  func guestRequest(_ text: String?) {
    guard guestLocked, !guestPending, let target = guestTarget, let revision = target.guestRevision,
      let owner = guestOwner, let catalog = identityCatalog else { return }
    let model = profiles.first { $0.id == profileID } ?? profiles.first { $0.id == defaultProfileID }
    let source = directory
    let version = configRevision
    guestPending = true
    guestError = ""
    queue.async {
      func request() -> [GuestLine]? {
        guard let binding = dc_guest_bind(catalog.raw, target.id, revision) else { return nil }
        defer { dc_guest_close(binding) }
        guard let text else {
          return self.decode(dc_guest_chat(binding, "{\"op\":\"history\"}", nil, nil), as: [GuestLine].self)
        }
        guard let model, let config = self.coreModelSettings(owner, id: model.id, revision: version).data,
          let data = try? JSONSerialization.data(withJSONObject: config),
          let body = try? JSONSerialization.data(withJSONObject: ["op":"send", "text":text]),
          case .success(let secret) = modelCredential(model, directory: source)
        else { return nil }
        return self.decode(dc_guest_chat(binding, String(decoding: body, as: UTF8.self),
          String(decoding: data, as: UTF8.self), secret), as: [GuestLine].self)
      }
      let rows = request()
      DispatchQueue.main.async {
        self.guestPending = false
        guard self.guestTarget == target else { return }
        if let rows { self.guestLines = rows }
        else { self.guestError = appText("identity.visitor_dialogue_e2e256a9e") }
      }
    }
  }

  func manageGuest(_ operation: String, target: DesktopIdentity?, name: String,
                   confirmed: Bool = false, completion: @escaping (Bool) -> Void) {
    guard !guestLocked, !busy, !workspaceTransitioning, let catalog = identityCatalog,
      !name.utf8.contains(0) else { completion(false); return }
    busy = true
    queue.async {
      let reason = operation == "promote" ? appText("identity.convert_identified_visitors_re_b16973641") :
        (operation == "rename" ? appText("identity.modify_visitor_nickname_e0b6df6e7") : appText("identity.create_visitors_33a9e7270"))
      let result = reason.withCString { prompt in
        self.decode(dc_guest_manage(catalog.raw, operation, target?.id ?? "",
          target?.guestRevision ?? 0, name, confirmed ? 1 : 0, verifyGuestAdmin,
          UnsafeMutableRawPointer(mutating: prompt)), as: WorkspaceReply<[DesktopIdentity]>.self)
      }
      DispatchQueue.main.async {
        self.busy = false
        guard result?.ok == true, let rows = result?.data else { completion(false); return }
        self.identities = rows
        completion(true)
      }
    }
  }
}

struct GuestConversation: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var draft = ""
  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      HStack {
        Text(store.guestTarget?.displayName ?? appText("identity.visitor_mode_locked_f5acb0bff")).font(.title2)
        Spacer()
        Button(appText("identity.administrator_exits_visitor_2055b06df")) { store.leaveGuest() }.disabled(store.guestPending)
      }
      if store.guestTarget != nil {
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 14) {
            ForEach(store.guestLines.indices, id: \.self) { i in
              let line = store.guestLines[i]
              Text(line.role == "user" ? appText("identity.text_b70bb4acc") : appText("common.assistant")).font(.caption).foregroundStyle(.secondary)
              Text(verbatim: line.content).frame(maxWidth: .infinity, alignment: .leading)
            }
          }
        }.defaultScrollAnchor(.bottom)
        HStack {
          TextField(appText("composer_text.input_message_a41045264"), text: $draft, axis: .vertical).lineLimit(1...5)
          Button(appText("common.send")) { store.guestRequest(draft); draft = "" }
            .disabled(draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }.disabled(store.guestPending)
      }
      if store.guestPending { ProgressView() }
      if !store.guestError.isEmpty { Text(store.guestError).foregroundStyle(.red) }
    }.padding(24).frame(minWidth: 450, minHeight: 300)
  }
}


private struct IdentityTransitionSheet: View {
  let source: String
  let target: DesktopIdentity
  let activity: String
  let finish: (Bool) -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      Text(appText("identity.switch_to", target.name)).font(.title2.weight(.semibold))
      Text(target.kind == "shared" ? appText("identity.followed_2265f326e") : appText("identity.followed_chats_c907b955b"))
        .foregroundStyle(.secondary)
      VStack(alignment: .leading, spacing: 10) {
        Label(appText("identity.there_activity_3a5fcac84"), systemImage: "clock").font(.headline)
        Text(appText("identity.request_stop", activity))
        Text(appText("identity.retention", source))
      }.font(.callout).padding(20).frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 10))
      Text(target.kind == "shared" ? appText("identity.family_members_only_see_a0b5695f3") : appText("identity.chats_memories_4f3571d02"))
        .foregroundStyle(.secondary)
      HStack {
        Spacer()
        Button(appText("identity.stay_space_38272a0f3")) { finish(false) }.keyboardShortcut(.cancelAction)
        Button(appText("identity.stop_switch_4dc38dc80")) { finish(true) }.buttonStyle(.borderedProminent)
      }.padding(.top, 12)
    }.padding(28).frame(width: 650)
  }
}

extension WorkspaceStore {
  var currentIdentity: DesktopIdentity? { identities.first(where: { $0.selected }) }
  func identityRequest(_ body: [String: Any], completion: @escaping (Bool) -> Void = { _ in }) {
    guard !guestLocked, !busy, let catalog = identityCatalog,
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
          case "identity_in_use": self.error = appText("identity.identity_still_6d4444709")
          case "identity_unsafe_directory": self.error = appText("identity.identity_directory_missing_f6005d341")
          case "identity_purge_pending": self.error = appText("identity.part_data_87375b22c")
          case "identity_protected", "identity_selected_or_shared_member":
            self.error = appText("identity.unable_6773792ce")
          default: self.error = appText("identity.identity_operation_completed_a98f56ae0") + (result?.error ?? appText("identity.storage_error_46bf069f5"))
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
    !guestLocked && pendingIdentitySwitch == nil && !creatingChat && !switchingModel && !projectSaving
      && !configSaving && !checkingConnection && !workspaceTransitioning && !attachmentInteraction && !localIndexUpdating
      && (!busy || hasChatRuns || !agentWorkers.isEmpty || !helperWorkers.isEmpty || agentQueueRunning)
  }

  func switchIdentity(_ identity: DesktopIdentity) {
    guard canRequestIdentitySwitch, !identity.selected, !identity.hidden else { return }
    if identity.kind == "guest" { enterGuest(identity); return }
    guard busy else { selectSettledIdentity(identity); return }
    guard let window = NSApp.keyWindow ?? NSApp.mainWindow
      ?? NSApp.orderedWindows.first(where: { $0.isVisible && $0.canBecomeKey && $0.sheetParent == nil })
    else { return }
    let epoch = identityEpoch
    let workers = agentWorkers.count + helperWorkers.count
    let activity: String
    if workers > 0 {
      activity = appText("identity.agent_missions_still_running_4de30dd95", "\(workers)")
    } else if compactingChat != nil {
      activity = appText("identity.collating_context_chats_652d1aad9")
    } else if agentQueueRunning {
      activity = appText("identity.collaboration_queue_dispatchin_93cae260d")
    } else {
      activity = appText("identity.chat_progress_9056f2b4b")
    }
    let sheet = NSWindow(contentRect: .zero, styleMask: [.titled, .fullSizeContentView],
                         backing: .buffered, defer: false)
    sheet.title = appText("identity.switch_to", identity.interfaceName)
    sheet.titleVisibility = .hidden
    sheet.titlebarAppearsTransparent = true
    let content = NSHostingView(rootView: IdentityTransitionSheet(
      source: currentIdentity?.name ?? appText("identity.original_status_03108d31a"), target: identity, activity: activity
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
    guard !guestLocked, identity.kind != "guest", identities.contains(identity), !busy, !creatingChat, !switchingModel, !projectSaving, !configSaving, !checkingConnection,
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
    let pendingDrafts = draftQueue
    queue.async {
      pendingDrafts.sync {}
      guard let rawStore = dc_open(path) else {
        DispatchQueue.main.async {
          self.busy = false
          self.error = appText("identity.couldnt_open_selected_identity_current_7dafe68bd")
        }
        return
      }
      guard dc_bind_identity(rawStore, identity.id) != 0 else {
        dc_close(rawStore)
        DispatchQueue.main.async {
          self.busy = false
          self.error = appText("identity.target_data_consistent_3059b68f7")
        }
        return
      }
      _ = dc_configure_platform_grants(rawStore, Bundle.main.bundleIdentifier ?? "org.dunlin.copilot")
      configureMCPVault(rawStore)
      configureWebSearchVault(rawStore)
      let next = NativeStoreReference(raw: rawStore)
      let saved = self.decode(dc_read_macos_preferences(path, 0), as: DesktopSettings.self)
      guard let registry = self.loadConfiguration(next) else {
        DispatchQueue.main.async {
          self.busy = false
          self.error = appText("identity.model_configuration_796681215")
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
          self.error = appText("identity.identity_changed_try_again_chat_f1aff6f7d")
        }
        return
      }
      DispatchQueue.main.async {
        self.stopInboundMCP()
        self.handle = next
        self.configurationWorker = configurationWorker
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
        self.loadAgentLimits()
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
        // 与冷启动一致，先还原偏好再由注册表分别校验当前模型和新聊天默认值。
        self.profileID = saved?.profileID ?? ""
        self.defaultProfileID = saved?.defaultProfileID ?? self.profileID
        self.acceptConfiguration(registry)
        self.conversationPage = "chat"
        self.toolFocusSequence = nil
        self.trajectoryRunFocus = nil
        self.trajectoryCallFocus = nil
        self.modelSwitchPlan = nil
        self.modelSwitchError = ""
        self.modelSwitchRequestID = UUID()
        self.theme = saved?.theme ?? "system"
        self.settingsSection = openMemory ? "记忆与知识库" : (saved?.settingsSection ?? "通用")
        self.knowledgePage = openMemory ? .memory : .overview
        self.showReasoning = saved?.showReasoning ?? false
        self.generalPreferences = saved?.general ?? GeneralPreferences()
        self.mediaPreferences = saved?.media ?? MediaPreferences()
        self.pluginPages = []; self.pluginClients = []; self.pluginPageID = ""
        self.mediaCalls = []; self.mediaTranscripts = []; self.mediaError = ""; self.mediaStatus = appText("identity.get_ready_speak_e44e55dc3")
        self.notificationStatusKey = ""
        self.notificationPending = false
        self.notificationRequestID = UUID()
        self.contextPreferences = saved?.context ?? ContextPreferences()
        self.knowledgePreferences = saved?.knowledge ?? KnowledgePreferences()
        if saved == nil {
          self.error = appText("identity.couldnt_safely_read_selected_identitys_8e2947e57")
        }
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
  @State private var renaming: DesktopIdentity?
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
    if identity.id == "local" { return appText("identity.local_identity_deleted_30b9287d8") }
    if identity.selected { return appText("identity.remove_after_switching_another_b40da661d") }
    let groups = store.identities.filter { !$0.hidden && $0.members.contains(identity.id) }
    return groups.isEmpty ? nil : appText("identity.remove_spaces", groups.map { $0.name }.joined(separator: appText("identity.name_separator")))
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
            Text(String(identity.displayName.prefix(1)))
              .font(.headline).foregroundStyle(.white)
              .frame(width: 36, height: 36)
              .background(identity.kind == "shared" ? Color.green : identity.selected ? store.themeTint : Color.indigo, in: Circle())
              .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 4) {
              Text(identity.displayName).fontWeight(.semibold)
              Text((identity.kind == "guest" ? appText("identity.visitors_dialogue_only_2c86f3530") : identity.kind == "shared" ? appText("identity.home_shared_space_routing_61e799726") : appText("identity.personal_space_51fcaa803"))
                   + (reason.map { " · " + $0 } ?? ""))
                .font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            if identity.selected {
              Text(appText("skills.identity_febfae60a")).font(.callout.weight(.medium)).foregroundStyle(store.themeTint)
            } else {
              Button(appText("identity.switch_037cf2b1b")) { store.switchIdentity(identity) }
                .accessibilityIdentifier("identity.switch.\(identity.id)").disabled(!store.canRequestIdentitySwitch)
            }
            if identity.kind == "guest" {
              Button(appText("identity.change_nickname_df0443436")) { renaming = identity }
            } else if reason == nil {
              Button(appText("mcpsettings.remove_6135d4159")) { update(identity, remove: true) }
                .accessibilityIdentifier("identity.remove.\(identity.id)")
                .help(appText("identity.move_removed_identity_keep_f191799d4"))
                .disabled(store.busy || store.workspaceTransitioning)
            }
          }.frame(minHeight: 66)
          Divider()
        }
        Button(appText("identity.add_identity_8fb3e8f1d")) { adding = true }.accessibilityIdentifier("identity.add")
          .disabled(store.busy).padding(.vertical, 14)
      }.padding(.horizontal, 20).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      Text(appText("identity.removes_data_which_20ea5caea"))
        .font(.callout).foregroundStyle(.secondary)
      Button(appText("identity.clear_identity_chat_0b5649b37")) { cleaningSessions = true }
        .accessibilityIdentifier("identity.sessions.cleanup")
        .disabled(store.busy || store.workspaceTransitioning || store.attachmentInteraction || store.chats.isEmpty)
      if store.identities.contains(where: { $0.hidden }) {
        DisclosureGroup(appText("identity.removed_identity_bd3912fe0"), isExpanded: $expanded) {
          ForEach(store.identities.filter { $0.hidden }) { identity in
            HStack {
              Text(identity.name)
              Spacer()
              if identity.deletionPending == true {
                Text(appText("identity.delete_uncompleted_41bb2fd4b")).foregroundStyle(.secondary)
              } else if let member = store.identities.first(where: { $0.hidden && identity.members.contains($0.id) }) {
                Text(appText("identity.restore_or_delete", member.name)).foregroundStyle(.secondary)
              } else {
                Button(appText("local_index_controls.restore_e0534b8a4")) { update(identity, remove: false) }
                  .accessibilityIdentifier("identity.restore.\(identity.id)")
              }
              Button(identity.deletionPending == true ? appText("identity.continue_delete_ba95deb50") : appText("identity.delete_permanently_0c6742d6c"), role: .destructive) {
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
      .sheet(item: $renaming) { target in
        IdentityEditor(rename: target).settingsSheetSurface(store)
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
      Text(appText("identity.confirm_delete", identity.name)).font(.title2.weight(.semibold))
      Text(appText("identity.chats_attachments_memories_set_71bab674b"))
      Text(appText("identity.service_provider_account_b12b4cdd2"))
        .foregroundStyle(.secondary)
      TextField(appText("identity.enter_identity_name_0a73b408d"), text: $confirmation)
        .textFieldStyle(.roundedBorder).accessibilityIdentifier("identity.delete.name")
        .disabled(working)
      if !issue.isEmpty { Text(issue).foregroundStyle(.red) }
      HStack {
        Button(appText("common.cancel")) { dismiss() }.keyboardShortcut(.cancelAction).disabled(working)
          .accessibilityIdentifier("identity.delete.cancel")
        Spacer()
        if working { ProgressView().controlSize(.small) }
        Button(appText("identity.delete_permanently_4e01a4d26"), role: .destructive) {
          guard ready else { return }
          working = true
          store.error = ""
          store.identityRequest(["op": "purge", "id": identity.id, "confirmName": identity.name]) { ok in
            working = false
            if ok { dismiss() } else { issue = store.error.isEmpty ? appText("identity.status_identity_0ccd9f0b6") : store.error }
          }
        }.disabled(!ready).accessibilityIdentifier("identity.delete.confirm")
      }
    }.padding(24).frame(width: 460).interactiveDismissDisabled(working)
  }
}

private struct IdentitySessionCleanup: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var reviewed: [ReviewedChat] = []
  @State private var total = 0
  @State private var exclusiveBytes: Int64 = 0
  @State private var loaded = false
  @State private var working = false
  @State private var issue = ""
  @State private var epoch: Int64 = 0

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(appText("identity.clear_chat_identity_62774bf20")).font(.title2.weight(.semibold))
      Text(store.currentIdentity?.interfaceName ?? appText("skills.identity_febfae60a")).font(.headline)
      if loaded {
        Text(appText("identity.erase_summary", String(total), String(reviewed.count), ByteCountFormatter.string(fromByteCount: exclusiveBytes, countStyle: .file)))
        if total > reviewed.count { Text(appText("identity.chats_either_cd36df2fd")).foregroundStyle(.secondary) }
      } else if issue.isEmpty { ProgressView(appText("identity.previewing_chats_33d184738")) }
      Text(appText("identity.deletes_chats_drafts_exclusive_9df55ae7c"))
        .foregroundStyle(.secondary)
      if !issue.isEmpty { Text(issue).foregroundStyle(.red) }
      HStack {
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss).keyboardShortcut(.cancelAction)
        Spacer()
        Button(appText("identity.remove_chat_preview_e66b68771"), role: .destructive) { apply() }
          .accessibilityIdentifier("identity.sessions.cleanup.confirm")
          .disabled(!loaded || reviewed.isEmpty || store.busy || store.workspaceTransitioning || epoch != store.identityEpoch)
      }.disabled(working)
    }.padding(28).frame(width: 590).interactiveDismissDisabled(working)
      .onAppear(perform: preview)
      .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }

  private func preview() {
    epoch = store.identityEpoch
    let snapshot = store.chats
    total = snapshot.count
    guard !snapshot.contains(where: { store.isChatRunning($0.id) }) else {
      issue = appText("identity.there_still_ongoing_chats_aae3e9773"); return
    }
    store.reviewChatDeletions(snapshot) { eligible in
      guard epoch == store.identityEpoch else { return }
      reviewed = eligible
      exclusiveBytes = eligible.reduce(0) { $0 + $1.exclusiveBytes }
      loaded = true
    }
  }

  private func apply() {
    guard loaded, epoch == store.identityEpoch, !working else { return }
    working = true
    store.deleteReviewedChats(reviewed) { count in
      working = false
      if count == reviewed.count { dismiss() }
      else { loaded = false; issue = appText("identity.chats_cleared_22f961ef1", "\(count)") }
    }
  }
}

private struct IdentityEditor: View {
  var rename: DesktopIdentity? = nil
  @State private var guest = false
  @State private var candidate: DesktopIdentity?
  @State private var confirming = false

  private func saveGuest(_ op: String) {
    saving = true
    store.manageGuest(op, target: rename ?? candidate, name: trimmed, confirmed: op == "promote") { ok in
      saving = false
      if ok { dismiss() } else { error = appText("identity.saved_check_administrator_321a07f74") }
    }
  }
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
      Text(rename == nil ? appText("identity.add_identity_c5387fc40") : appText("identity.modify_visitor_nickname_e0b6df6e7")).font(.title2.weight(.semibold))
      if rename == nil {
        Toggle(appText("identity.create_visitors_33a9e7270"), isOn: $guest).onChange(of: guest) { _, _ in shared = false; candidate = nil }
      }
      TextField(guest || rename != nil ? appText("identity.visitor_nickname_leaveable_412eaed80") : appText("identity.identity_name_55f1c085b"), text: $name).textFieldStyle(.roundedBorder).accessibilityIdentifier("identity.name")
      if !guest && rename == nil {
        Toggle(appText("identity.family_team_sharing_identity_cab7b67e3"), isOn: $shared).onChange(of: shared) { _, _ in candidate = nil }
        let guests = store.identities.filter { !$0.hidden && $0.kind == "guest" }
        if !shared && !guests.isEmpty {
          // 在表单内保留完整候选和选中状态，避免弹出菜单收起时误建独立账号。
          Text(appText("identity.we_ve_got_visitor_d62d37fed")).font(.headline)
          ScrollView {
            Picker(appText("identity.we_ve_got_visitor_d62d37fed"), selection: $candidate) {
              Text(appText("identity.binding_826c1583f")).tag(nil as DesktopIdentity?)
              ForEach(guests) { row in
                Text(row.displayName).tag(Optional(row))
              }
            }.pickerStyle(.radioGroup).labelsHidden()
              .frame(maxWidth: .infinity, alignment: .leading)
          }.frame(maxHeight: 150)
        }
      }
      if shared {
        Text(appText("identity.shared_space_members_8e1461d17")).font(.headline)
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
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss).keyboardShortcut(.cancelAction)
        Spacer()
        Button(rename == nil ? appText("identity.add_identity_c5387fc40") : appText("identity.save_nickname_a66582489")) {
          guard !saving else { return }
          if rename != nil { saveGuest("rename"); return }
          if guest { saveGuest("create"); return }
          if candidate != nil { confirming = true; return }
          if store.identities.contains(where: { $0.kind != "guest" && $0.name == trimmed }) {
            error = appText("identity.name_already_exists_69ac72cdc"); return
          }
          saving = true
          store.createIdentity(name: trimmed, shared: shared, members: Array(members).sorted()) { ok in
            saving = false
            if ok { dismiss() } else { error = store.error.isEmpty ? appText("identity.couldnt_save_identity_try_again_9c6f74a21") : store.error }
          }
        }.keyboardShortcut(.defaultAction)
          .disabled(store.busy || (!guest && rename == nil && trimmed.isEmpty) || trimmed.utf8.count > 128 || (shared && members.count > 32))
          .accessibilityIdentifier("identity.create")
      }
    }.disabled(saving).interactiveDismissDisabled(saving).padding(24).frame(width: 430)
      .onAppear { if let rename { name = rename.name } }
      .alert(appText("identity.confirming_change_visitors_ec6e15ac9"), isPresented: $confirming) {
        Button(appText("common.cancel"), role: .cancel) {}
        Button(appText("identity.confirm_binding_d45097132")) { saveGuest("promote") }
      } message: {
        Text(appText("identity.convert", candidate?.displayName ?? "", trimmed))
      }
  }
}
