import AppKit
import CDesktop
import Combine
import Security
import SwiftUI

// Known/accepted ImplicitStrongCapture diagnostic: an inner weak self capture
// differs from the outer run closure's strong ownership. execute explicitly
// retains self for the run. finish must stay weak because deferredFollowupResumes
// stores completion; making it strong creates Store -> deferred callback -> Store.
// Keep both capture lists and the existing run lifetime; do not refactor finish
// or finishAndCheckFollowups merely to silence this diagnostic.

// Opaque C references cross queues as values; all dereferences occur on queue.
final class NativeStoreReference: @unchecked Sendable {
  let raw: OpaquePointer
  init(raw: OpaquePointer) { self.raw = raw }
  deinit { dc_close(raw) }
}
final class NativeIdentityReference: @unchecked Sendable {
  let raw: OpaquePointer
  init(raw: OpaquePointer) { self.raw = raw }
  deinit { dc_identity_close(raw) }
}
// Callbacks remain alive until dc_run returns; cancellation has its own lock.
private struct NativeHooksReference: @unchecked Sendable { let value: dc_hooks }
struct GoalContinuation: Sendable {
  let id: String
  let revision: Int64
}
struct ScheduledWake: Sendable {
  let chat: String
  let model: String
  let decision: Int64
}
// C owns the atomic mode. Swift retains the control across the worker call.
final class NativeLivePermissions: @unchecked Sendable {
  let raw: OpaquePointer
  init?() {
    guard let control = dc_live_permissions_open() else { return nil }
    raw = control
  }
  init?(directory: URL, chat: String) {
    guard let control = dc_live_permissions_open_for_chat(directory.path, chat) else { return nil }
    raw = control
  }
  deinit { dc_live_permissions_close(raw) }
}

struct PersistentBashPreference: Decodable {
  let supported: Bool
  let enabled: Bool
}

struct LivePermissionSelection {
  let chat: String
  let epoch: Int64
  let run: UUID
  let mode: String
}

@MainActor private final class ChatRun {
  let chat: String
  let profile: String
  let credentialReference: String
  let workspace: String
  let title: String
  let remoteTask: String?
  let foreground: Bool
  let allowsChatNavigation: Bool
  let callbacks = Callbacks()
  let epoch: Int64
  let livePermissions: NativeLivePermissions?
  let id: UUID
  var cursor = ChatStreamCursor()
  var live = ""
  var reasoning = ""
  var reasoningKind = "reasoning"
  var model: String?
  var rateWait: ModelRateWait?
  var retryAfter: Date?
  var quotaSnapshot: ProviderUsageSnapshot?
  var refreshQuotaAfterRun: ModelProfile?
  var activity: [String] = []
  var childSummary: String?
  var runningTools: [ActiveToolSummary] = []
  var compacting = false
  var approval: ToolApprovalPanel?
  var imageQuestion: DockerImageQuestion?
  var imageGrant = ImageChecklistGrant()
  var checkpointRun: String?
  var restartable = false
  var restartOnQuit = false
  let credentialRevision: Int?
  let workspaceRevision: Int64?
  var capturedConfiguration = false

  init(chat: String, profile: ModelProfile, row: Chat?, remoteTask: String?, foreground: Bool, scheduled: Bool, epoch: Int64,
       livePermissions: NativeLivePermissions?, after sequence: Int) {
    self.chat = chat
    self.profile = profile.id
    self.credentialRevision = profile.credentialRevision
    self.workspaceRevision = row?.workspaceRevision
    self.credentialReference = profile.keychainID
    self.epoch = epoch
    self.livePermissions = livePermissions
    workspace = row?.workspace ?? ""
    title = row?.title ?? chat
    self.remoteTask = remoteTask
    self.foreground = foreground
    allowsChatNavigation = foreground || scheduled
    id = cursor.start(after: sequence)
  }

  func cancel() {
    callbacks.cancel()
    imageGrant = ImageChecklistGrant()
    imageQuestion?.answer(.cancel)
    approval?.cancel()
  }
}

private struct ChatRunIssue {
  var message = ""
  var unknownEffect = false
  var retry: (chat: String, run: String, expandContext: Bool)?
  var settledFollowupFailure = false
  var compactionFailed = false
  var compactionCancelled = false
  var credential: (epoch: Int64, chat: String, model: String)?
  var recoverableCredential = false
  var turnCredentialIssue = false
  var credentialGoal: GoalContinuation?
}

@MainActor final class WorkspaceStore: ObservableObject {
  private var goalChecks: [String: UUID] = [:]
  private var goalWakes: [String: Task<Void, Never>] = [:]
  private var scanningSchedule = false
  private var scheduleCursor: String?
  private var scheduleEpoch: Int64?
  private var scheduleAttempts: [String: ContinuousClock.Instant] = [:]
  @Published var chats: [Chat] = []
  @Published var selected: String?
  private var preparedSelection: (epoch: Int64, chat: String?)?
  @Published var messages: [Message] = []
  @Published var turnOutcomes: [AgentTurnOutcome] = []
  @Published var turnOutcomesError: String?
  var turnOutcomesRequest = UUID()
  @Published var taskProgress: AgentTaskProgress?
  var taskProgressChat: String?
  var taskProgressRequest = UUID()
  @Published var messagesLoading = false
  @Published var messageReadError: String?
  @Published var chatCatalogLoaded = false
  @Published var deletingChats = false
  @Published var cleanupChat: Chat?
  @Published var creatingChat = false
  var messageRequestID = UUID()
  var projectContentEpoch = UUID()
  @Published var jumpToMessage: Int?
  @Published var remembering: MemorySelection?
  @Published var draft = ""
  @Published var goalComposerRequest: GoalComposerRequest?
  @Published var credentialRecovery: (epoch: Int64, chat: String, model: String)?
  private var credentialFailure: (epoch: Int64, chat: String, model: String, message: String)?
  var hasTurnCredentialIssue: Bool { selected.flatMap { chatRunIssues[$0]?.turnCredentialIssue } == true }
  var canRecoverCredential: Bool {
    guard let recovery = credentialRecovery else { return false }
    let savedAction = failedTurn?.chat == selected || chatRunIssues[recovery.chat]?.credentialGoal != nil
    return recovery.epoch == identityEpoch && recovery.chat == selected
      && recovery.model == profileID &&
      (canSendMessage || (savedAction && selectedChatReadyToSend && !selectedChatBusy))
  }
  func retryAfterCredentialFailure() {
    guard canRecoverCredential, !selectedChatBusy else { return }
    if let failedTurn, failedTurn.chat == selected {
      run(input: nil, retry: failedTurn.run, expandContext: failedTurn.expandContext)
    } else if let selected, let goal = chatRunIssues[selected]?.credentialGoal {
      run(input: nil, goal: goal)
    } else {
      run(input: draft)
    }
  }
  func clearCredentialFailure(chat: String, model: String) {
    guard let failure = credentialFailure, failure.epoch == identityEpoch,
          failure.chat == chat, failure.model == model else { return }
    chatRunIssues.removeValue(forKey: chat)
    if error == failure.message { error = "" }
    credentialFailure = nil
    credentialRecovery = nil
  }
  @Published var pendingAttachment: ChatAttachment?
  @Published var queuedAttachments: [ChatAttachment] = []
  var attachmentQueueRevision: String?
  @Published var attachmentsLoaded = false
  @Published var attachmentBusy = false
  @Published var attachmentError = ""
  @Published var attachmentSelection: AttachmentSelection?
  var attachmentRequestID = UUID()
  var fileDropGeneration = UUID()
  @Published var screenshotCapture: ScreenshotCapture?
  @Published var live = ""
  @Published var liveReasoning = ""
  @Published var liveReasoningKind = "reasoning"
  @Published var liveModelName: String?
  @Published private(set) var activeToolSummary: ActiveToolSummary?
  private var chatRuns: [String: ChatRun] = [:]
  var imageQuestion: DockerImageQuestion? { selected.flatMap { chatRuns[$0]?.imageQuestion } }
  @Published private(set) var quittingChats = false {
    // 聊天可能还在同一条队列上等执行器，不能等聊天结算后才唤醒下载。
    didSet { if quittingChats { cancelPausedDownloads() } }
  }
  @Published private var launchRestarts: [ChatRestart] = []
  private var restartsLoaded = false
  @Published private var providerLimits = ProviderQuotaLimits()
  private var quotaRefreshes: [String: UUID] = [:]

  var selectedQuotaLimit: QuotaRecovery? {
    guard let model = profiles.first(where: { $0.id == profileID }) else { return nil }
    return providerLimits.limit(model)
  }

  var hasCurrentQuotaOutcome: Bool {
    turnOutcomes.contains { $0.limitView(profileID).current }
  }

  private func saveLimits(_ updated: ProviderQuotaLimits) {
    guard updated != providerLimits else { return }
    providerLimits = updated
    do { try updated.save(directory) }
    catch { self.error = appText("workspace.could_save_local_amount_5a0bc36bb") }
  }

  private func expireLimits() {
    var updated = providerLimits
    updated.expire(at: .now)
    if updated != providerLimits {
      for model in profiles where updated.limit(model) != providerLimits.limit(model) {
        reportedUsage.removeValue(forKey: model.id)
      }
      saveLimits(updated)
    }
  }

  private func recordLimit(_ wait: QuotaRecovery, model: ModelProfile) {
    guard !wait.blocked.isEmpty || wait.retryAfter != nil else { return }
    var updated = providerLimits
    updated.set(wait, for: model)
    updated.expire(at: .now)
    saveLimits(updated)
  }

  private func applyUsage(_ snapshot: ProviderUsageSnapshot, model: ModelProfile) {
    let key = ProviderQuotaLimits.key(model)
    for peer in profiles where ProviderQuotaLimits.key(peer) == key {
      reportedUsage[peer.id] = ReportedUsage(model: peer, snapshot: snapshot)
    }
    var fresh = QuotaRecovery(route: QuotaRecovery.routeKey(model), checkAt: .now)
    let old = providerLimits.limit(model)
    fresh.known = old?.known ?? []
    fresh.blocked = old?.blocked ?? []
    _ = fresh.observe(snapshot, now: .now)
    if !fresh.blocked.isEmpty {
      for window in fresh.blocked where fresh.resetDates?[window] == nil {
        if let date = old?.resetDates?[window] { fresh.resetDates?[window] = date }
      }
      recordLimit(fresh, model: model)
    } else if !fresh.lookupUnavailable {
      var updated = providerLimits
      updated.set(nil, for: model)
      saveLimits(updated)
    }
  }

  private func refreshAfterRetry(_ model: ModelProfile, chat: String) {
    let key = ProviderQuotaLimits.key(model)
    let request = UUID(), epoch = identityEpoch, directory = self.directory, read = quotaReader
    quotaRefreshes[key] = request
    Task {
      let snapshot = await Task.detached(priority: .utility) { read(model, directory) }.value
      guard self.identityEpoch == epoch, self.quotaRefreshes[key] == request else { return }
      self.quotaRefreshes.removeValue(forKey: key)
      guard self.profiles.contains(where: { $0.id == model.id && ProviderQuotaLimits.key($0) == key }),
            let snapshot else { return }
      self.applyUsage(snapshot, model: model)
      if var ticket = self.launchRestarts.first(where: { $0.chat == chat && $0.profile == model.id }),
         ticket.quota?.automatic == true {
        _ = ticket.quota?.observe(snapshot, now: .now)
        self.enqueueQuota(ticket)
      }
    }
  }
  var quotaReader: @Sendable (ModelProfile, URL) -> ProviderUsageSnapshot? = {
    ProviderUsageView.recoverySnapshot($0, directory: $1)
  }
  var supportsQuotaRead: (ModelProfile) -> Bool = {
    dc_provider_usage_supported($0.authentication ?? "auto", $0.endpoint) != 0
  }
  private var checkingRestart = false
  private var quitRestarts: Set<String> = []

  private func rememberRun(_ run: ChatRun, token: String, exiting: Bool) {
    guard run.restartable, let identity = currentIdentity?.id else { return }
    do {
      try ChatRestart(identity: identity, chat: run.chat, profile: run.profile,
        credentialRevision: run.credentialRevision, workspaceRevision: run.workspaceRevision,
        run: token, exiting: exiting).save(in: directory)
    } catch { self.error = appText("workspace.couldnt_save_automatic_recovery_details_99ec744d3") }
  }

  private func forgetRun(_ chat: String) {
    launchRestarts.removeAll { $0.chat == chat }
    do { try ChatRestart.clear(in: directory, chat: chat) }
    catch { self.error = appText("workspace.couldnt_clear_recovery_marker_check_3373a4db5") }
  }

  func pauseChatsForQuit() -> Bool {
    guard !chatRuns.isEmpty, chatRuns.values.allSatisfy({ $0.restartable }),
          agentWorkers.isEmpty, helperWorkers.isEmpty, mediaCallID == nil else { return false }
    quittingChats = true
    for run in chatRuns.values where !run.callbacks.isCancelled() {
      quitRestarts.insert(run.chat)
      run.restartOnQuit = true
      if let token = run.checkpointRun { rememberRun(run, token: token, exiting: true) }
      run.cancel()
    }
    return true
  }

  func cancelChatQuit() {
    quittingChats = false
    for chat in quitRestarts {
      chatRuns[chat]?.restartOnQuit = false
      forgetRun(chat)
    }
    quitRestarts.removeAll()
  }

  func quotaWait(for outcome: AgentTurnOutcome) -> QuotaRecovery? {
    guard var wait = launchRestarts.first(where: { $0.chat == selected && $0.run == outcome.retryRun })?.quota
    else { return nil }
    if wait.automatic == false {
      guard let current = selectedQuotaLimit else { return wait.pauseReceipt == nil ? nil : wait }
      wait.blocked = current.blocked
      wait.resetDates = current.resetDates
      wait.retryAfter = current.retryAfter
    }
    return wait
  }

  private func currentQuotaTicket(_ ticket: ChatRestart, outcome: AgentTurnOutcome) -> Bool {
    guard ticket.identity == currentIdentity?.id, ticket.run == outcome.retryRun,
          let row = chats.first(where: { $0.id == ticket.chat }),
          row.model == ticket.profile, row.workspaceRevision == ticket.workspaceRevision,
          let model = profiles.first(where: { $0.id == ticket.profile }),
          ticket.credentialRevision == model.credentialRevision,
          ticket.quota?.route == QuotaRecovery.routeKey(model) else { return false }
    return ticket.permits(outcome, active: row.active)
  }

  func pauseQuotaFromCommand(_ request: QuotaPauseRequest) {
    guard request.epoch == identityEpoch, request.identity == currentIdentity?.id,
          !quittingChats, !isChatRunning(request.chat) else { return }
    // 读取完成后重新核对身份、运行和票据。不能让旧请求暂停重开的聊天。
    let owner = handle
    let deadline = ContinuousClock.now.advanced(by: .seconds(2))
    readLocalView(["op":"chat.outcomes", "chat":request.chat], as: [AgentTurnOutcome].self) { reply in
      guard ContinuousClock.now < deadline, self.handle === owner, owner != nil,
            request.epoch == self.identityEpoch, request.identity == self.currentIdentity?.id,
            self.pendingIdentitySwitch == nil, !self.workspaceTransitioning, !self.guestLocked,
            !self.terminating, !self.quittingChats, !self.isChatRunning(request.chat),
            reply.ok, let outcome = reply.data?.last,
            let ticket = self.launchRestarts.first(where: { $0.chat == request.chat }),
            self.currentQuotaTicket(ticket, outcome: outcome) else { return }
      do { try request.apply(to: &self.launchRestarts, in: self.directory) }
      catch { self.error = appText("workspace.couldnt_save_quota_pause_check_606ca6b87") }
    }
  }

  func pauseQuotaContinuation(_ outcome: AgentTurnOutcome, expected: QuotaRecovery) {
    guard let chat = selected, pendingIdentitySwitch == nil, !workspaceTransitioning, !guestLocked,
          !terminating, !quittingChats, !isChatRunning(chat),
          let index = launchRestarts.firstIndex(where: { $0.chat == chat }) else { return }
    let ticket = launchRestarts[index]
    guard ticket.quota == expected, currentQuotaTicket(ticket, outcome: outcome) else {
      error = appText("workspace.level_waiting_704382ea5")
      return
    }
    do {
      let receipt = UUID().uuidString.replacingOccurrences(of: "-", with: "").lowercased()
      guard let paused = try ticket.pausingQuota(in: directory, receipt: receipt) else {
        error = appText("workspace.volume_review_record_807780d07")
        return
      }
      launchRestarts[index] = paused
    } catch { self.error = appText("workspace.could_save_pause_931e6a60f") }
  }

  // 明确结束等待才清理记录。取消旧窗口中的等待不能影响同一聊天后来的任务。
  func pauseQuotaWait(_ outcome: AgentTurnOutcome) {
    guard let chat = selected, pendingIdentitySwitch == nil, !workspaceTransitioning, !guestLocked,
          !terminating, !quittingChats, !isChatRunning(chat), quotaWait(for: outcome) != nil,
          let ticket = launchRestarts.first(where: { $0.chat == chat }),
          ticket.identity == currentIdentity?.id, ticket.run == outcome.retryRun else { return }
    guard ChatRestart.read(in: directory, chat: chat) == ticket else {
      error = appText("workspace.amount_pending_change_5eaab709a")
      return
    }
    do {
      try ChatRestart.clear(in: directory, chat: chat)
      launchRestarts.removeAll { $0 == ticket }
    } catch { self.error = appText("workspace.could_clear_amount_c88e07370") }
  }

  private func enqueueQuota(_ ticket: ChatRestart) {
    do {
      try ticket.save(in: directory)
      launchRestarts.removeAll { $0.chat == ticket.chat }
      launchRestarts.append(ticket)
    } catch {
      forgetRun(ticket.chat)
      self.error = appText("workspace.couldnt_save_next_quota_check_6f06bb9c5")
    }
  }

  private func waitForQuota(_ run: ChatRun, token: String, model: ModelProfile, previous: QuotaRecovery?) {
    guard let identity = currentIdentity?.id else { return }
    var wait = QuotaRecovery(route: QuotaRecovery.routeKey(model), checkAt: .now)
    wait.automatic = supportsQuotaRead(model)
    wait.retryAfter = run.retryAfter
    // 首次 429 还没有缓存，也要从第一张票据起遵守服务商的等待期限。
    if let deadline = wait.retryAfter { wait.checkAt = max(wait.checkAt, deadline) }
    wait.needsPlanEvidence = QuotaRecovery.isPlan(model)
    if let previous { wait.retryDepth = min(previous.retryDepth + 1, 5) }
    if let snapshot = run.quotaSnapshot,
       snapshot.windows?.contains(where: { $0.remainingPercent == 0 || $0.remaining == 0 }) == true {
      _ = wait.observe(snapshot, now: .now)
    }
    // A subsequent 429 may carry just Retry-After or only one window.
    // It cannot clear a longer-lived limit that the response omitted.
    if let cached = providerLimits.limit(model) {
      wait.known.formUnion(cached.known)
      wait.blocked.formUnion(cached.blocked)
      var dates = cached.resetDates ?? [:]
      dates.merge(wait.resetDates ?? [:]) { _, latest in latest }
      wait.resetDates = dates
      wait.retryAfter = [wait.retryAfter, cached.retryAfter].compactMap { $0 }.max()
      if let deadline = wait.resumeAfter { wait.checkAt = max(wait.checkAt, deadline) }
    }
    recordLimit(wait, model: model)
    if wait.automatic == false && wait.blocked.isEmpty && wait.retryAfter == nil {
      forgetRun(run.chat)
      return
    }
    enqueueQuota(ChatRestart(identity: identity, chat: run.chat, profile: run.profile,
      credentialRevision: run.credentialRevision, workspaceRevision: run.workspaceRevision,
      run: token, exiting: false, quota: wait))
  }

  private var canCheckRestarts: Bool {
    !busy && !terminating && !quittingChats && configurationReady && pendingIdentitySwitch == nil &&
      !switchingModel && !configSaving && !checkingConnection && !creatingChat && !workspaceTransitioning
  }

  private func restoreNextChat() {
    guard !checkingRestart, canCheckRestarts,
          let ticket = launchRestarts.first(where: { $0.quota?.automatic != false && ($0.quota?.checkAt ?? .distantPast) <= Date.now }) else { return }
    guard currentIdentity?.id == ticket.identity else {
      launchRestarts.removeAll { $0 == ticket }
      return
    }
    checkingRestart = true
    validateRestart(ticket, quotaConfirmed: false)
  }

  private func validateRestart(_ ticket: ChatRestart, quotaConfirmed: Bool) {
    let epoch = identityEpoch
    readLocalView(["op":"chat.outcomes", "chat":ticket.chat], as: [AgentTurnOutcome].self) { reply in
      self.checkingRestart = false
      guard self.identityEpoch == epoch, self.currentIdentity?.id == ticket.identity,
            self.canCheckRestarts, self.launchRestarts.contains(ticket) else { return }
      guard ChatRestart.read(in: self.directory, chat: ticket.chat) == ticket,
            reply.ok, let outcome = reply.data?.last,
            let row = self.chats.first(where: { $0.id == ticket.chat }),
            !row.archived, row.workspaceAvailable != false, row.unsupportedCheckpoint != true,
            row.model == ticket.profile, row.workspaceRevision == ticket.workspaceRevision,
            let model = self.profiles.first(where: { $0.id == ticket.profile }),
            model.credentialRevision == ticket.credentialRevision,
            self.pendingChatChanges(for: ticket.chat) == nil,
            ticket.permits(outcome, active: row.active) else {
        self.forgetRun(ticket.chat)
        return
      }
      if let wait = ticket.quota {
        guard wait.route == QuotaRecovery.routeKey(model) else { self.forgetRun(ticket.chat); return }
        guard self.quotaRefreshes[ProviderQuotaLimits.key(model)] == nil else { return }
        if let until = self.providerLimits.limit(model)?.resumeAfter, until > Date.now, wait.blocked.isEmpty {
          var deferred = ticket
          deferred.quota?.checkAt = until
          self.enqueueQuota(deferred)
          return
        }
        if !quotaConfirmed {
          self.checkingRestart = true
          let read = self.quotaReader, directory = self.directory
          Task {
            let snapshot = await Task.detached(priority: .utility) { read(model, directory) }.value
            guard self.identityEpoch == epoch else { return }
            self.checkingRestart = false
            guard self.launchRestarts.contains(ticket), !self.terminating, !self.quittingChats else { return }
            if let snapshot { self.applyUsage(snapshot, model: model) }
            var updated = ticket
            updated.quota?.needsPlanEvidence = QuotaRecovery.isPlan(model)
            if updated.quota?.observe(snapshot, now: .now) == true {
              self.checkingRestart = true
              self.validateRestart(ticket, quotaConfirmed: true)
            } else {
              self.enqueueQuota(updated)
            }
          }
          return
        }
      }
      self.forgetRun(ticket.chat)
      self.run(input: nil, retry: row.active ? nil : ticket.run, restart: ticket)
    }
  }
  private var chatRunIssues: [String: ChatRunIssue] = [:]
  var canNavigateChats: Bool { !busy || chatRuns.values.contains(where: \.allowsChatNavigation) }
  var selectedChatBusy: Bool { selected.map(isChatRunning) == true || (busy && !canNavigateChats) }
  var selectedChatStopping: Bool { selected.flatMap { chatRuns[$0] }?.callbacks.isCancelled() ?? stopping }
  func isChatRunning(_ chat: String) -> Bool { chatRuns[chat] != nil }
  var hasChatRuns: Bool { !chatRuns.isEmpty }
  var configurationWaitingForAdmission: Bool { chatRuns.values.contains { !$0.capturedConfiguration } }
  var runningModelIDs: Set<String> { Set(chatRuns.values.map(\.profile)) }
  var runningCredentialReferences: Set<String> { Set(chatRuns.values.map(\.credentialReference)) }
  func modelInUse(_ id: String) -> Bool {
    runningModelIDs.contains(id) || chats.contains { $0.model == id && $0.locksModelConfiguration }
  }
  var chatStreamRunID: UUID? { selected.flatMap { chatRuns[$0]?.id } }

  func pendingReviewID(for chat: String) -> UUID? {
    guard pendingIdentitySwitch == nil, !terminating,
          let run = chatRuns[chat], run.epoch == identityEpoch,
          let panel = run.approval, !run.callbacks.isCancelled() else { return nil }
    return panel.presentationID
  }

  var selectedReviewID: UUID? { selected.flatMap { pendingReviewID(for: $0) } }

  func showPendingRequest(_ id: UUID) {
    // 查看只恢复现有窗口。身份、请求或所选聊天发生变化时旧按钮不再生效。
    guard route == "chat", conversationPage == "chat", let chat = selected,
          pendingReviewID(for: chat) == id else { return }
    chatRuns[chat]?.approval?.showPendingRequest()
  }

  var currentRunCheckpoint: String? {
    guard route == "chat", conversationPage == "chat", pendingIdentitySwitch == nil, !terminating,
          let chat = selected, let run = chatRuns[chat], run.foreground, run.epoch == identityEpoch,
          !run.callbacks.isCancelled() else { return nil }
    return run.checkpointRun
  }

  var livePlanCheckpoint: String? { currentRunCheckpoint }

  var livePermissionSelection: LivePermissionSelection? {
    guard route == "chat", conversationPage == "chat",
          let chat = selected, let run = chatRuns[chat], run.epoch == identityEpoch,
          pendingIdentitySwitch == nil, !terminating, !run.callbacks.isCancelled(),
          let control = run.livePermissions, let mode = dc_live_permissions_get(control.raw)
    else { return nil }
    return LivePermissionSelection(chat: chat, epoch: run.epoch, run: run.id, mode: String(cString: mode))
  }

  func currentPermissionControl(_ target: LivePermissionSelection) -> NativeLivePermissions? {
    guard let current = livePermissionSelection, current.chat == target.chat,
          current.epoch == target.epoch, current.run == target.run else { return nil }
    return chatRuns[target.chat]?.livePermissions
  }

  func switchLivePermissions(_ mode: String, for target: LivePermissionSelection) {
    guard let control = currentPermissionControl(target) else { return }
    if dc_live_permissions_set(control.raw, mode) != 0 {
      rememberDefaultPermission(mode)
      objectWillChange.send()
    }
  }

  private func publishRun() {
    let run = selected.flatMap { chatRuns[$0] }
    live = run?.live ?? ""
    liveReasoning = run?.reasoning ?? ""
    liveReasoningKind = run?.reasoningKind ?? "reasoning"
    liveModelName = run?.model
    rateWait = run?.rateWait
    activity = run?.activity ?? []
    if currentChildren != run?.childSummary { currentChildren = run?.childSummary }
    let currentTool = run?.runningTools.last
    if activeToolSummary != currentTool { activeToolSummary = currentTool }
    compactingChat = run?.compacting == true ? run?.chat : nil
  }
  private func publishRunIssue() {
    let issue = selected.flatMap { chatRunIssues[$0] }
    error = issue?.message ?? ""
    failedTurn = issue?.retry
    compactionIssueChat = issue?.compactionFailed == true ? selected : nil
    compactionCancelled = issue?.compactionCancelled == true
    credentialFailure = issue?.credential.map { ($0.epoch, $0.chat, $0.model, issue?.message ?? "") }
    credentialRecovery = issue?.recoverableCredential == true ? issue?.credential : nil
  }
  func dismissRunIssue() {
    if let selected { chatRunIssues.removeValue(forKey: selected) }
    publishRunIssue()
  }
  func resetRunIssues() {
    chatRunIssues.removeAll()
    workerChildren.removeAll()
    agentWorkflowActivity.removeAll()
  }
  func publishWorkflowStop(_ notice: String, chat: String) {
    var issue = chatRunIssues[chat] ?? ChatRunIssue()
    issue.message = notice
    chatRunIssues[chat] = issue
    if selected == chat { publishRunIssue() }
  }
  @Published var agentLimits: AgentLimits?
  @Published var agentJobs: [AgentJob] = []
  var agentRequestID = UUID()
  var agentProgressReadAt = Date.distantPast
  @Published var agentHasOlderJobs = false
  @Published var agentQueueRunning = false
  var agentQueueProject = ""
  @Published private(set) var currentChildren: String?
  @Published var workerChildren: [String: String] = [:]
  @Published var agentWorkflowActivity: [String: String] = [:]
  @Published var agentLiveText:[String:String] = [:]
  @Published var agentLiveTruncated:Set<String> = []
  @Published var agentSourceRevision:[String:Int] = [:]
  @Published var agentRunningIDs:Set<String> = []
  var agentWorkers:[String:Callbacks] = [:]
  @Published var manualAgentPermissions: ManualAgentPermissions?
  var helperWorkers:[String:Callbacks] = [:]
  var helperReading=false
  var agentQueueReadToken=UUID()
  var agentWorkerProjects:[String:String] = [:]
  @Published var terminating = false {
    didSet {
      if terminating {
        cancelPausedDownloads()
        localIndexWorker?.cancel()
        cancelLocalQuery()
      }
    }
  }
  // 设置页和商店都能发起下载。按控制器身份弱登记，退出只取消仍在等用户恢复的下载。
  private struct PausedDownload { weak var controller: Callbacks? }
  private var pausedDownloads: [PausedDownload] = []

  func setCompatibilityDownloadPaused(_ paused: Bool, for controller: Callbacks) -> Bool {
    let shouldPause = paused && !quittingChats && !terminating && !controller.isCancelled()
    pausedDownloads.removeAll { $0.controller == nil || $0.controller === controller }
    if shouldPause { pausedDownloads.append(PausedDownload(controller: controller)) }
    controller.setDownloadPaused(shouldPause)
    return shouldPause
  }

  private func cancelPausedDownloads() {
    for download in pausedDownloads { download.controller?.cancel() }
    pausedDownloads.removeAll()
  }

  var nativeAgentReading = false
  var nativeAgentFailures:Set<String> = []
  var nativeAgentEpoch:Int64 = -1
  var agentApprovalRequests:[AgentApprovalRequest] = []
  var agentApprovalPresenting = false
  var agentActiveApproval: (request: AgentApprovalRequest, window: NSWindow, cancel: () -> Void)?
  @Published var agentLoading = false
  @Published var agentError = ""
  @Published var activeAgentID: String?
  @Published var mediaPreferences = MediaPreferences()
  @Published var mediaVisible = false
  @Published var mediaVideo = false
  @Published var mediaPreview: Data?
  @Published var mediaStatus = appText("identity.get_ready_speak_e44e55dc3")
  @Published var mediaError = ""
  @Published var mediaCallID: String?
  @Published var mediaStarted: Date?
  @Published var mediaCalls: [MediaCallRecord] = []
  @Published var mediaTranscripts: [MediaTranscript] = []
  var mediaTranscriptRequestID = UUID()
  var mediaEngine: MediaCallEngine?
  var mediaLastFrame: TimeInterval = -10
  var mediaStartedUptime: TimeInterval = 0
  var mediaFramePending = false
  var mediaFrameFailed = false
  @Published var mediaRecordWarning = ""
  var mediaStartToken = UUID()
  var mediaStarting = false
  @Published var knowledgePage: KnowledgePageRoute = .overview
  let knowledgeProjectRemoved = PassthroughSubject<String, Never>()
  var pendingIdentitySwitch: (target: DesktopIdentity, epoch: Int64)?
  @Published var busy = false {
    didSet {
      if !busy, pendingIdentitySwitch != nil {
        DispatchQueue.main.async { self.finishPendingIdentitySwitch() }
      }
    }
  }
  @Published var stopping = false
  @Published var compactingChat: String?
  @Published var reincludeSelections: [String:ContextSourceSelection] = [:]
  @Published var compactionIssueChat: String?
  @Published var compactionCancelled = false
  @Published var failedTurn: (chat:String, run:String, expandContext:Bool)?
  @Published var error = ""
  @Published private(set) var workspaceStartupError: String?
  static var commandEnvironmentUnavailable: String { appText("workspace.command_execution_environment_07ba85799") }
  static var commandEnvironmentSignatureUnavailable: String { appText("workspace.local_command_component_signat_37f1924e6") }
  @Published var activity: [String] = []
  @Published private(set) var rateWait: ModelRateWait?
  @Published private var reportedUsage: [String: ReportedUsage] = [:]

  func usageReceipt(for model: ModelProfile) -> ReportedUsage? {
    guard let receipt = reportedUsage[model.id], receipt.matches(model) else { return nil }
    return receipt
  }
  @Published var projects: [ProjectRecord] = []
  // 只在项目列表读取期间记住较新的收展操作，不跨身份保留，也不长期遮盖外部变更。
  var pendingProjectList: (request: UUID, expansion: [String: Bool])?
  @Published var route = "chat"
  @Published var selectedProject: String?
  @Published var editingProject: ProjectRecord?
  @Published var projectSaving = false
  @Published var projectPage = "chats"
  @Published var projectReferences: [ProjectReferenceState] = []
  @Published var selectedProjectReferences: [String: String] = [:]
  @Published var referencePreviews: [String: ProjectDocument] = [:]
  var projectReferenceRequestID = UUID()
  @Published var projectEditorError = ""
  @Published var projectFiles: [ProjectFile] = []
  @Published var fileDirectory = ""
  @Published var openedDocument: ProjectDocument?
  @Published var skillScope: SkillScope?
  @Published var search = "" {
    didSet {
      if search != oldValue {
        submittedHistoryQuery = nil
        hits = []
        searchedQuery = nil
        searchFailure = nil
      }
    }
  }
  @Published var searchProject = ""
  @Published var searchDays = 0
  @Published var searchedQuery: String?
  @Published var searchFailure: String?
  @Published var hits: [SearchHit] = []
  @Published private(set) var historySearchGeneration = UUID()
  private var submittedHistoryQuery: String?
  @Published var profiles: [ModelProfile] = []
  @Published var providers: [ProviderProfile] = []
  @Published var configImportPlan: ConfigImportPlan?
  @Published var configImportReview: ConfigImportPlan?
  @Published var configImportFilename = ""
  @Published var configImportIssue = ""
  var configImportRequest = UUID()
  func resetImportReview() {
    configImportRequest = UUID()
    configImportFilename = ""
    configImportIssue = ""
    configImportReview = nil
    configImportPlan = nil
  }
  @Published var configSaving = false
  @Published var configurationReady = false
  var configRevision: Int64 = 0
  var deploymentConfirmationRequest: UUID?
  @Published var profileID = ""
  @Published var modelSwitchPlan: ModelSwitchReview?
  @Published var modelSwitchError = ""
  @Published var switchingModel = false
  var modelSwitchRequestID = UUID()
  @Published var workspaceReview: ChatWorkspaceReview?
  @Published var workspacePlanning = false
  @Published var workspaceSaving = false
  @Published var workspaceReviewError = ""
  @Published var defaultProfileID = ""
  @Published var theme = "system"
  @Published var pluginPages: [PluginPage] = []
  let companionPanel = CompanionPanel()
  @Published var pluginClients: [PluginClient] = []
  @Published var pluginFaultNotice: PluginFaultNotice?
  @Published var pluginSettingsPage: PluginSettingsPage = .inventory
  var extensionHealthTimer:Timer?
  var extensionHealthEpoch:Int64?
  var extensionHealthRequest: UUID?
  var extensionLastFault:Int64?

  @Published var pluginPageID = ""
  @Published var installedThemes: [InstalledTheme] = []
  @Published var pluginPresentations: [PluginPresentation] = []
  @Published var showReasoning = false
  @Published var generalPreferences = GeneralPreferences() {
    didSet {
      if generalPreferences.language != oldValue.language {
        AppLanguage.shared.apply(generalPreferences.language)
        updateReplyLanguage(handle)
        updateReplyLanguage(configurationWorker)
      }
    }
  }
  @Published var notificationStatusKey = ""
  @Published var notificationPending = false
  var notificationRequestID = UUID()
  @Published var contextPreferences = ContextPreferences()
  @Published var knowledgePreferences = KnowledgePreferences()
  @Published var inspectorVisible = true
  @Published var grants: [GrantRecord] = []
  @Published var grantsLoading = false
  @Published var grantOlderCursor: Int64?
  @Published var receiptRows: [FileReceipt] = []
  @Published var receiptMore = false
  @Published var receiptError = ""
  @Published var selectedReceipt: FileReceiptSelection?
  @Published var conversationPage = "chat"
  @Published var toolFocusSequence: Int?
  @Published var trajectoryRunFocus: String?
  @Published var trajectoryCallFocus: String?
  var receiptCursor: Int64 = 0
  var receiptRequestID = UUID()
  var grantRequestID = UUID()
  @Published var settingsSection = "通用"
  // 仅供窗口间一次性定位，不写入偏好或跨身份恢复。
  @Published var effortEditorRequest: (model: String, epoch: Int64)?

  func showSettings(_ section: String, using openSettings: OpenSettingsAction) {
    settingsSection = section
    openSettings()
  }

  // 根据导入回执显示结果，不从已翻译的提示文字推断操作类型。
  @Published var importedModelCount: Int?
  @Published var connectionStatus = "" { didSet { importedModelCount = nil } }
  @Published var checkingConnection = false
  @Published var connectionTests: [ProviderConnectionTest] = []
  @Published var modelIssues: [ModelConfigIssue] = []
  @Published var indexWarning = ""
  @Published var indexStatus: HistoryIndexStatus?
  @Published var localIndexSettings: LocalIndexSettings?
  @Published var localIndexQueue: LocalIndexQueueStatus?
  @Published var localIndexMessage = ""
  @Published var localIndexUpdating = false
  var localIndexWorker: LocalIndexWorker?
  var localQueryWorker: LocalIndexWorker?
  var localIndexNextTick = DispatchTime.now()
  @Published var guestLocked = false
  @Published var guestTarget: DesktopIdentity?
  @Published var guestLines: [GuestLine] = []
  @Published var guestPending = false
  @Published var guestError = ""
  var guestOwner: NativeStoreReference?
  var guestWorker: NativeStoreReference?
  @Published var identities: [DesktopIdentity] = []
  var identityCatalog: NativeIdentityReference?
  var identityEpoch: Int64 = 0 {
    didSet {
      if oldValue != identityEpoch {
        pendingProjectList = nil
        cancelGoalWake()
        preparedSelection = nil
        scanningSchedule = false
        scheduleEpoch = nil
        scheduleCursor = nil
        scheduleAttempts.removeAll()
        credentialFailure = nil
        credentialRecovery = nil
        goalComposerRequest = nil
        followupEdits.removeAll()
        deferredFollowupResumes.removeAll()
        deferredChatChanges.removeAll()
        persistentBashScope = nil
        persistentBashRequest = UUID()
        pendingShellRead?.item.cancel()
        pendingShellRead = nil
        persistentBashSaving = false
        persistentBashPreference = nil
        persistentBashLoading = false
        persistentBashError = nil
        if deploymentConfirmationRequest != nil {
          deploymentConfirmationRequest = nil
          configSaving = false
        }
        accountAuthorizationSessions = nil
        reportedUsage.removeAll()
        providerLimits = ProviderQuotaLimits()
        quotaRefreshes.removeAll()
        checkingRestart = false
        launchRestarts.removeAll()
        restartsLoaded = false
        rateWait = nil
      }
    }
  }
  private var accountAuthorizationSessions: AccountAuthorizationSessions?
  func authorizationSessions() -> AccountAuthorizationSessions {
    if let sessions = accountAuthorizationSessions, sessions.directory == directory {
      return sessions
    }
    let sessions = AccountAuthorizationSessions(directory: directory)
    accountAuthorizationSessions = sessions
    return sessions
  }
  var drafts: [String: String] = [:]
  var draftRevisions: [String: UUID] = [:]
  @Published var followupQueues: [String: (epoch: Int64, queue: ChatFollowupQueue)] = [:]
  @Published var followupSubmissions: [String: ChatFollowupSubmission] = [:]
  @Published var followupRetrySubmissions: [String: ChatFollowupSubmission] = [:]
  @Published var followupEdits: [String: (epoch: Int64, token: UUID)] = [:]
  @Published var followupChecks: [String: UUID] = [:] {
    didSet { deferredFollowupResumes = deferredFollowupResumes.filter { followupChecks[$0.key] == $0.value.attempt } }
  }
  private var deferredFollowupResumes: [String: (epoch: Int64, attempt: UUID, resume: () -> Void)] = [:]
  @Published private(set) var persistentBashPreference: PersistentBashPreference?
  @Published private(set) var persistentBashLoading = false
  @Published private(set) var persistentBashError: String?
  private var persistentBashScope: (chat: String, epoch: Int64)?
  private var persistentBashRequest = UUID()
  private var persistentBashSaving = false
  private let shellReadQueue = DispatchQueue(label: "org.dunlin.desktop.shell-preference", qos: .utility)
  private var pendingShellRead: (id: UUID, item: DispatchWorkItem)?
  @Published var futureChatPermissions: [String: FutureChatPermission] = [:]
  @Published var deferredChatChanges: [String: DeferredChatChanges] = [:]
  var deferredChatChangesDidResolve: ((String, Int64) -> Void)?
  var draftSave: DispatchWorkItem?
  var currentGrants: [GrantRecord] { grants.filter { $0.chat == selected } }
  var workspaceTransitioning: Bool { deletingChats || workspacePlanning || workspaceSaving || workspaceReview != nil }
  var selectedChat: Chat? { chats.first { $0.id == selected } }
  var needsUnknownEffectReview: Bool {
    guard let chat = selectedChat else { return false }
    return chatRunIssues[chat.id]?.unknownEffect == true ||
      (chat.active && (chat.lastStatus == "unknown" || turnOutcomes.contains { $0.requiresRecovery == true }))
  }
  var requiresModelSelection: Bool {
    guard let chat = selectedChat else { return false }
    return !profiles.contains(where: { $0.id == chat.model })
  }
  private var composerAvailable: Bool {
    !creatingChat && !switchingModel && !checkingConnection && !configSaving
      && !workspaceTransitioning && pendingIdentitySwitch == nil && !terminating
      && configurationReady && handle != nil
  }

  private var canSubmitFollowupText: Bool {
    composerAvailable && !draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
      && draft.utf8.count <= 65536 && GoalComposerRequest.objective(in: draft) == nil
      && selected.map { followupSubmission(for: $0) == nil && !needsFollowupAcknowledgment($0) } == true
  }

  var canQueueMessage: Bool {
    guard composerAvailable, let chat = selected, let run = chatRuns[chat],
          run.epoch == identityEpoch, !run.callbacks.isCancelled(),
          route == "chat", conversationPage == "chat", !attachmentInteraction,
          attachmentsLoaded, attachmentQueueRevision != nil,
          followupSubmission(for: chat) == nil, !needsFollowupAcknowledgment(chat) else { return false }
    return (!draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ||
      pendingAttachment != nil || !queuedAttachments.isEmpty)
      && draft.utf8.count <= 65536 && GoalComposerRequest.objective(in: draft) == nil
  }

  var canSendMessage: Bool {
    guard composerAvailable, let chat = selected,
          followupSubmission(for: chat) == nil, !needsFollowupAcknowledgment(chat) else { return false }
    // A tracked running chat queues input. Its active checkpoint and model
    // selection need not satisfy the admission rules for a new idle turn.
    if chatRuns[chat] != nil { return canQueueMessage }
    guard !selectedChatBusy else { return false }
    return !requiresModelSelection && !selectedFollowupsChecking && selectedFollowupQueue?.count == 0
      && selectedChatReadyToSend && profiles.contains(where: { $0.id == profileID })
      && !messagesLoading && messageReadError == nil && attachmentsLoaded && !attachmentInteraction
      && (!draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || pendingAttachment != nil || !queuedAttachments.isEmpty)
  }

  var canSteerMessage: Bool {
    // The durable chat.commit run identity is authoritative. Live permission
    // controls and plan mode are separate capabilities, not steering identity.
    currentRunCheckpoint != nil && canSubmitFollowupText && !attachmentInteraction
      && pendingAttachment == nil && queuedAttachments.isEmpty
  }

  var sendMessageHelp: String {
    guard selectedChatBusy else { return appText("workspace.sends_message_5092843d6") }
    if let chat = selected, needsFollowupAcknowledgment(chat) { return appText("workspace.check_last_queuing_2c3df688d") }
    if let chat = selected, followupSubmission(for: chat) != nil { return appText("workspace.delete_folder_79ef6d846") }
    if selectedChatStopping { return appText("workspace.stopping_round_drafts_d723b7b53") }
    if attachmentInteraction || !attachmentsLoaded || attachmentQueueRevision == nil {
      return appText("workspace.appends_being_processed_3c277c4ea")
    }
    if draft.utf8.count > 65536 { return appText("workspace.sent_more_b7050ca23") }
    return appText("workspace.saves_queue_24915debb")
  }

  func steerMessage() {
    guard canSteerMessage, let chat = selected, let checkpoint = currentRunCheckpoint else { return }
    enqueueFollowup(chat, steerRun: checkpoint)
  }

  var followupsAwaitRecovery: Bool {
    awaitingTurnRecovery(reviewedBudget: false)
  }

  // 仅目标确认页可带入共享层核对过的预算终止记录。排队消息仍需单独恢复。
  func awaitingTurnRecovery(reviewedBudget: Bool) -> Bool {
    guard let chat = selectedChat else { return false }
    let status = chat.lastStatus ?? ""
    return chat.active || ["round_paused", "unknown"].contains(status)
      || (!reviewedBudget && ["budget_exhausted", "budget"].contains(status))
      || (failedTurn?.chat == chat.id && chatRunIssues[chat.id]?.settledFollowupFailure != true)
      || needsUnknownEffectReview
  }

  var followupPauseReason: String? {
    guard !selectedChatBusy, let chat = selectedChat else { return nil }
    if needsUnknownEffectReview { return appText("workspace.queued_check_tool_08939ee23") }
    if followupsAwaitRecovery {
      if ["budget_exhausted", "budget"].contains(chat.lastStatus ?? "") {
        return appText("workspace.queue_retained_e9039aa31")
      }
      if chat.lastStatus == "round_paused" { return appText("workspace.previous_round_reached_cf015aab6") }
      return appText("workspace.previous_round_yet_64a321e4a")
    }
    if let issue = chatRunIssues[chat.id]?.message, !issue.isEmpty {
      return appText("workspace.queue_reserved_2f307cc06")
    }
    if chat.lastStatus == "cancelled" { return appText("workspace.last_round_3565a96e0") }
    if ["failed", "timeout", "denied"].contains(chat.lastStatus ?? "") {
      return appText("workspace.previous_round_74b976a53")
    }
    return nil
  }

  var canContinueFollowups: Bool {
    !followupsAwaitRecovery && composerAvailable && !requiresModelSelection
      && !selectedChatBusy && !selectedFollowupsChecking && selectedChatReadyToSend
      && selectedFollowupQueue?.head != nil && selectedChatChanges == nil && attachmentsLoaded && !attachmentInteraction
      && selected.map { !isEditingFollowup(in: $0) } == true
  }

  func continueQueuedFollowups() {
    guard canContinueFollowups, let chat = selected, let head = selectedFollowupQueue?.head else { return }
    run(input: head.text, followup: ChatFollowupTarget(chat: chat, item: head, includeSelections: true))
  }
  // 读取终端偏好会在 C 层核验整个签名包。先排在已提交的写入之后，再交给独立只读连接。
  // 快速切换时最多核验一次并等待最后一次请求，不并发扫描资源，不缓存可用性结论。
  func scheduleShellRead(_ item: DispatchWorkItem) {
    let id = UUID()
    pendingShellRead?.item.cancel()
    pendingShellRead = (id, item)
    // 只把请求编号交给写入队列，待派发项的替换、取消和释放都留在主线程。
    queue.async { [self] in
      DispatchQueue.main.async { [self] in
        guard let pending = pendingShellRead, pending.id == id else { return }
        pending.item.notify(queue: .main) {
          if self.pendingShellRead?.id == id { self.pendingShellRead = nil }
        }
        shellReadQueue.async(execute: pending.item)
      }
    }
  }

  var selectedPersistentBashPreference: PersistentBashPreference? {
    guard persistentBashScope?.chat == selected, persistentBashScope?.epoch == identityEpoch else { return nil }
    return persistentBashPreference
  }

  var canChangePersistentBashPreference: Bool {
    selectedPersistentBashPreference?.supported == true && !persistentBashLoading
      && selectedChat?.active == false && !selectedChatBusy && !needsUnknownEffectReview
      && !selectedFollowupsChecking && selectedChatChanges == nil && !workspaceTransitioning
      && !creatingChat && !switchingModel && !configSaving && configurationReady
      && pendingIdentitySwitch == nil && !terminating && handle != nil
  }

  func refreshPersistentBashPreference(keepError: Bool = false) {
    // Automatic refresh must not discard a pending mutation's failure reply.
    if persistentBashSaving, persistentBashScope?.chat == selected,
       persistentBashScope?.epoch == identityEpoch, configurationReady,
       pendingIdentitySwitch == nil, !terminating { return }
    let request = UUID()
    persistentBashRequest = request
    guard configurationReady, pendingIdentitySwitch == nil, !terminating,
          let chat = selected, let handle else {
      persistentBashScope = nil
      persistentBashSaving = false
      persistentBashPreference = nil
      persistentBashLoading = false
      persistentBashError = nil
      return
    }
    let epoch = identityEpoch
    if persistentBashScope?.chat != chat || persistentBashScope?.epoch != epoch {
      persistentBashSaving = false
      persistentBashPreference = nil
    }
    persistentBashScope = (chat, epoch)
    persistentBashLoading = true
    if !keepError { persistentBashError = nil }
    readLocalView(["op": "permissions.shell.get", "chat": chat], as: PersistentBashPreference.self) { reply in
      guard self.selected == chat, self.identityEpoch == epoch, self.handle === handle,
            self.persistentBashRequest == request else { return }
      self.persistentBashLoading = false
      if reply.ok, let preference = reply.data {
        self.persistentBashPreference = preference
      } else {
        self.persistentBashPreference = nil
        let message = self.persistentBashFailure(reply.error)
        self.persistentBashError = message
        self.error = message
      }
    }
  }

  func setPersistentBashPreference(_ enabled: Bool, chat: String, epoch: Int64) {
    guard selected == chat, identityEpoch == epoch, canChangePersistentBashPreference,
          let handle else { return }
    let request = UUID()
    persistentBashRequest = request
    persistentBashLoading = true
    persistentBashSaving = true
    persistentBashError = nil
    // Only the shared service changes the preference; no optimistic toggle,
    // config override, UserDefaults or mutation retry after an uncertain reply.
    workspaceRequest(["op": "permissions.shell.set", "chat": chat, "enabled": enabled],
                     as: PersistentBashPreference.self) { reply in
      guard self.selected == chat, self.identityEpoch == epoch, self.handle === handle,
            self.persistentBashRequest == request else { return }
      self.persistentBashLoading = false
      self.persistentBashSaving = false
      if reply.ok, let preference = reply.data {
        self.persistentBashPreference = preference
      } else {
        let message = self.persistentBashFailure(reply.error)
        self.persistentBashError = message
        self.error = message
        self.refreshPersistentBashPreference(keepError: true)
      }
    }
  }

  private func persistentBashFailure(_ code: String?) -> String {
    switch code {
    case "active_turn": return appText("workspace.round_510d64b0f")
    case "persistent_shell_busy": return appText("workspace.enduring_bash_still_f12278e66")
    case "persistent_shell_unavailable": return appText("workspace.command_environment_does_438a85a56")
    case "chat_missing": return appText("workspace.chat_changed_read_fda08e97d")
    default: return appText("workspace.unable_confirm_lasting_bash_0c8a61c31")
    }
  }

  private var selectedChatReadyToSend: Bool {
    guard let chat = selectedChat else { return false }
    return chat.active != true && preparedSelection?.chat == chat.id && chat.model == profileID
  }
  var isProject: Bool { selectedChat.map { !$0.project.isEmpty } ?? false }
  var currentProject: ProjectRecord? {
    guard var project = projects.first(where: {
      $0.id
        == (["project", "projectSettings"].contains(route)
          ? selectedProject : selectedChat?.project)
    }) else { return nil }
    if route == "chat", let chat = selectedChat, let available = chat.workspaceAvailable {
      project.path = chat.workspace
      project.device = chat.workspaceDevice ?? ""
      project.inode = chat.workspaceInode ?? ""
      project.available = available
      project.availability = chat.workspaceAvailability ?? appText("workspace.workspace_status_confirmed_c76165f5b")
    }
    return project
  }
  let queue = DispatchQueue(label: "org.dunlin.desktop.runtime", qos: .utility)
  let agentMailQueue = DispatchQueue(label: "org.dunlin.desktop.agent-mail", qos: .userInitiated)
  let draftQueue = DispatchQueue(label: "org.dunlin.desktop.chat-drafts", qos: .userInitiated)
  private func updateReplyLanguage(_ reference: NativeStoreReference?) {
    guard let reference else { return }
    _ = dc_set_reply_language(reference.raw, AppLanguage.shared.code)
  }
  var handle: NativeStoreReference? {
    didSet { updateReplyLanguage(handle) }
  }
  let configurationQueue = DispatchQueue(label: "org.dunlin.desktop.configuration", qos: .utility)
  var configurationWorker: NativeStoreReference? {
    didSet { updateReplyLanguage(configurationWorker) }
  }
  private var openingDesktop = false
  var inboundMCP: NativeMCPHost?
  var mcpReviewAlert: ToolApprovalPanel? {
    currentMCPRun?.approval
      ?? selected.flatMap { chatRuns[$0]?.approval }
  }
  private var currentMCPRun: ChatRun? {
    chatRuns.values.first { $0.remoteTask != nil && $0.epoch == identityEpoch }
  }
  var runMCPTaskID: String? { currentMCPRun?.remoteTask }
  var directory: URL
  let rootDirectory: URL
  init() {
    NativeCommandSearchPath.install()
    let args = ProcessInfo.processInfo.arguments
    if let i = args.firstIndex(of: "--data-dir"), i + 1 < args.count {
      directory = URL(fileURLWithPath: args[i + 1], isDirectory: true)
    } else if let acceptance = Bundle.main.object(
      forInfoDictionaryKey: "DunlinAcceptanceDataDirectory") as? String
    {
      directory = URL(fileURLWithPath: acceptance, isDirectory: true)
    } else {
      directory = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[
        0
      ].appendingPathComponent("Dunlin C", isDirectory: true)
    }
    rootDirectory = directory
    deferredChatChangesDidResolve = { [weak self] chat, epoch in
      guard let self, self.identityEpoch == epoch,
            let pending = self.deferredFollowupResumes[chat], pending.epoch == epoch,
            self.followupChecks[chat] == pending.attempt else { return }
      self.deferredFollowupResumes.removeValue(forKey: chat)
      self.reload(refreshMessages: false) { [weak self] loaded in
        guard let self, self.identityEpoch == epoch, self.followupChecks[chat] == pending.attempt else { return }
        if loaded && self.selected == chat { pending.resume() }
        else { self.followupChecks.removeValue(forKey: chat) }
      }
    }
    guestLocked = FileManager.default.fileExists(atPath: guestLock.path)
    if !guestLocked { openDesktop() }
  }

  func retryWorkspaceLoad() {
    if handle == nil { openDesktop() } else { reload() }
  }

  private func openDesktop() {
    guard !guestLocked, handle == nil, !openingDesktop else { return }
    do {
      try FileManager.default.createDirectory(
        at: rootDirectory, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
      try FileManager.default.setAttributes(
        [.posixPermissions: 0o700], ofItemAtPath: rootDirectory.path)
    } catch {
      workspaceStartupError = appText("workspace.prepare_local_workspace_795688d20", "\(error.localizedDescription)")
      return
    }
    guard let pointer = dc_identity_open(rootDirectory.path) else {
      workspaceStartupError = appText("workspace.couldnt_open_identity_folder_close_61d843e0f")
      return
    }
    let catalog = NativeIdentityReference(raw: pointer)
    guard let result = decode(
      dc_identity_request(catalog.raw, "{\"op\":\"list\"}"),
      as: WorkspaceReply<[DesktopIdentity]>.self
    ), result.ok, let rows = result.data else {
      workspaceStartupError = appText("workspace.couldnt_read_local_identities_check_81b1b44f3")
      return
    }
    let selectedIdentities = rows.filter(\.selected)
    guard selectedIdentities.count == 1, let current = selectedIdentities.first, current.kind != "guest" else {
      workspaceStartupError = appText("workspace.check_try_again_845c649d4")
      return
    }
    openingDesktop = true
    workspaceStartupError = nil
    let selectedDirectory = URL(fileURLWithPath: current.directory, isDirectory: true)
    let principal = current.id
    queue.async {
      let h = dc_open(selectedDirectory.path).flatMap { raw -> NativeStoreReference? in
        guard dc_bind_identity(raw, principal) != 0 else {
          dc_close(raw)
          return nil
        }
        _ = dc_configure_platform_grants(raw, Bundle.main.bundleIdentifier ?? "org.dunlin.copilot")
        configureMCPVault(raw)
        configureWebSearchVault(raw)
        return NativeStoreReference(raw: raw)
      }
      let registry = h.flatMap { self.loadConfiguration($0) }
      let configurationWorker = h.flatMap { dc_open_agent_worker($0.raw) }.map { NativeStoreReference(raw: $0) }
      DispatchQueue.main.async {
        self.openingDesktop = false
        guard let h else {
          self.workspaceStartupError = appText("workspace.couldnt_open_local_data_check_767c04696")
          return
        }
        self.directory = selectedDirectory
        self.identityEpoch = current.epoch
        self.identityCatalog = catalog
        self.identities = rows
        self.restoreDesktopSettings()
        self.loadAgentLimits()
        self.handle = h
        self.configurationWorker = configurationWorker
        if let registry {
          self.acceptConfiguration(registry)
        } else {
          self.error = appText("workspace.model_configuration_af3106ec6")
        }
        self.registerMemorySubjects()
        self.configureExtensionAssets()
        self.reloadProjects()
        self.reload { loaded in
          guard loaded else { return }
          self.restoreNextChat()
        }
        self.prepareIndex()
        self.reloadLocalIndex()
        self.startInboundMCP()
        self.startDesktopPolling()
      }
    }
  }

  private func restoreDesktopSettings() {
    guard let saved = decode(dc_read_macos_preferences(directory.path, 0), as: DesktopSettings.self)
    else {
      error = appText("workspace.couldnt_safely_read_identitys_settings_22e5b918a")
      return
    }
    profileID = saved.profileID
    defaultProfileID = saved.defaultProfileID ?? saved.profileID
    theme = saved.theme
    settingsSection = saved.settingsSection ?? "通用"
    showReasoning = saved.showReasoning
    generalPreferences = saved.general ?? GeneralPreferences()
    mediaPreferences = saved.media ?? MediaPreferences()
    contextPreferences = saved.context ?? ContextPreferences()
    knowledgePreferences = saved.knowledge ?? KnowledgePreferences()
  }

  private func startDesktopPolling() {
    Task { [weak self] in
      while !Task.isCancelled {
        try? await Task.sleep(for: .seconds(1))
        guard let self else { return }
        guard !self.guestLocked, !self.quittingChats, !self.terminating else { continue }
        self.expireLimits()
        self.restoreNextChat()
        self.pollScheduledWake()
        self.pollLocalIndex()
      }
    }
  }
  func rememberDefaultPermission(_ mode: String) {
    guard ["request", "agent", "full-access"].contains(mode), handle != nil,
      pendingIdentitySwitch == nil, !terminating else { return }
    generalPreferences.defaultPermissionMode = mode
    saveSettings()
  }

  func saveSettings() {
    guard handle != nil else { return }
    do {
      // 退出、切换身份和修改外观也会保存。原文件不可读时不能把缺省值写回去。
      guard decode(dc_read_macos_preferences(directory.path, 0), as: DesktopSettings.self) != nil else {
        error = appText("workspace.read_identity_6f9e5a885")
        return
      }
      let settings = DesktopSettings(
        profileID: profileID, theme: theme,
        showReasoning: showReasoning, context: contextPreferences,
        defaultProfileID: defaultProfileID, knowledge: knowledgePreferences,
        general: generalPreferences, media: mediaPreferences,settingsSection:settingsSection)
      let file = directory.appendingPathComponent("settings.json")
      let encoded = try JSONEncoder().encode(settings)
      guard encoded.count <= 65536,
        let known = try JSONSerialization.jsonObject(with: encoded) as? [String: Any]
      else {
        error = appText("workspace.sets_more_kib_f2907eb4b")
        return
      }
      // 保留 C 侧或后续版本写入的未知字段（如 hostExecDockerHost），
      // 只替换本模型认识的顶层设置键，避免整份重写时静默丢配置。
      var merged: [String: Any] = [:]
      if let existing = try? Data(contentsOf: file),
        let current = try? JSONSerialization.jsonObject(with: existing) as? [String: Any] {
        merged = current
      }
      for key in ["profileID", "theme", "showReasoning", "context", "defaultProfileID",
                  "knowledge", "general", "media", "settingsSection"] {
        merged.removeValue(forKey: key)
      }
      for (key, value) in known { merged[key] = value }
      let data = try JSONSerialization.data(withJSONObject: merged, options: [.sortedKeys])
      guard data.count <= 65536 else {
        error = appText("workspace.sets_more_kib_f2907eb4b")
        return
      }
      try data.write(to: file, options: .atomic)
      try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: file.path)
    } catch { self.error = error.localizedDescription }
  }

  nonisolated func decode<T: Decodable>(_ pointer: UnsafeMutablePointer<CChar>?, as: T.Type)
    -> T?
  {
    guard let pointer else { return nil }
    defer { dc_free(pointer) }
    return try? JSONDecoder().decode(T.self, from: Data(String(cString: pointer).utf8))
  }
  func reload(refreshMessages: Bool = true, completion: ((Bool) -> Void)? = nil) {
    guard let h = handle else { completion?(false); return }
    let epoch = identityEpoch
    queue.async {
      let rows = self.decode(dc_chats(h.raw), as: [Chat].self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        guard let rows else {
          self.error = appText("workspace.chat_directory_readable_db21bfec2")
          completion?(false)
          return
        }
        let priorChat = self.selectedChat
        self.chats = rows
        if let priorChat, let current = self.selectedChat,
          priorChat.project != current.project || priorChat.workspace != current.workspace
            || priorChat.workspaceRevision != current.workspaceRevision
            || priorChat.workspaceAvailable != current.workspaceAvailable
        {
          self.invalidateProjectContent()
          if let project = self.currentProject { self.reloadProjectReferences(project) }
        }
        self.chatCatalogLoaded = true
        if !self.restartsLoaded {
          self.restartsLoaded = true
          self.providerLimits = ProviderQuotaLimits.load(self.directory)
          self.expireLimits()
          self.launchRestarts = ChatRestart.pending(in: self.directory)
        }
        if self.selected == nil && self.route == "chat" {
          self.selected = rows.first(where: { !$0.archived })?.id
          if self.selected == nil && !self.profiles.isEmpty && !self.creatingChat && !self.busy {
            self.newChat()
          }
        }
        if refreshMessages { self.loadMessages() }
        completion?(true)
      }
    }
  }
  func loadMessages() {
    guard canNavigateChats, handle != nil, let id = selected else { return }
    let runID = chatRuns[id]?.id
    let request = UUID()
    messageRequestID = request
    messagesLoading = true
    messageReadError = nil
    // A chat worker can initialize attachment storage after the owner opened.
    readLocalView(["op": "chat.messages", "chat": id], as: [Message].self) { reply in
      guard self.selected == id, self.chatRuns[id]?.id == runID,
        self.canNavigateChats, self.messageRequestID == request else { return }
      self.messagesLoading = false
      if reply.ok, let rows = reply.data {
        // A live commit may have published a newer snapshot while this read was in flight.
        if runID != nil,
           (rows.compactMap(\.sequence).max() ?? -1) < (self.messages.compactMap(\.sequence).max() ?? -1) {
          return
        }
        self.messages = rows
        self.loadTaskProgress(chat: id)
        self.loadTurnOutcomes(chat: id)
      } else {
        self.error = appText("workspace.chat_records_temporarily_unrea_034465139")
        self.messageReadError = self.error
      }
    }
  }
  func newChat(workspace: String = "", modelOverride:String? = nil, fromExternalTask: Bool = false,
               completion:((String?) -> Void)? = nil) {
    guard canNavigateChats, pendingIdentitySwitch == nil, !terminating,
          !creatingChat, !switchingModel, !workspaceTransitioning, !attachmentInteraction, let h = handle
    else { completion?(nil); return }
    let epoch = identityEpoch
    let model = modelOverride ??
      projects.first(where: { $0.path == workspace }).flatMap { p in
        profiles.contains(where: { $0.id == p.model && $0.isChatVisible }) ? p.model : nil
      } ?? defaultProfileID
    let id = UUID().uuidString
    if !workspace.isEmpty, let p = projects.first(where: { $0.path == workspace }), !p.available {
      error = appText("workspace.project_directory_8453edcab")
      completion?(nil)
      return
    }
    creatingChat = true
    queue.async {
      let title = workspace.isEmpty ? appText("common.new_chat") : appText("workspace.item_chat_dc089a9cb")
      // 外部新任务没有用户在本地选择的权限。创建时就固定逐次审批，避免继承其他聊天的默认值。
      let ok = fromExternalTask
        ? dc_add_chat_with_request_mode(h.raw, id, title, workspace)
        : dc_add_chat(h.raw, id, title, workspace)
      var modelSaved = false
      if ok != 0,
        let data = try? JSONSerialization.data(withJSONObject: [
          "op": "chats.update", "id": id, "field": "model", "value": model,
        ]), let request = String(data: data, encoding: .utf8)
      {
        modelSaved =
          self.decode(dc_workspace_request(h.raw, request), as: WorkspaceReply<NoData>.self)?.ok
          == true
      }
      let saved = modelSaved
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        self.creatingChat = false
        if ok != 0 {
          self.route = "chat"
          self.selected = id
          self.profileID = model
          self.messages = []
          self.reload()
          self.reloadProjects()
          if !saved { self.error = appText("workspace.chat_created_but_a8b56184e") }
          completion?(saved ? id : nil)
        } else {
          self.error = appText("workspace.failed_create_chat_a2e5764a2")
          completion?(nil)
        }
      }
    }
  }
  func addProject() {
    guard !busy else { return }
    projectEditorError = ""
    editingProject = ProjectRecord()
  }
  func removeChat(_ chat: Chat) {
    guard !workspaceTransitioning, handle != nil,
          chats.contains(where: { $0.id == chat.id }), chatRuns[chat.id] == nil else { return }
    let epoch = identityEpoch
    DispatchQueue.main.async { [weak self] in
      guard let self, self.identityEpoch == epoch, !self.workspaceTransitioning,
        let current = self.chats.first(where: { $0.id == chat.id }), !self.isChatRunning(chat.id) else { return }
      self.cleanupChat = current
    }
  }

  func projectHasRunningChats(_ project: String) -> Bool {
    chats.contains { $0.project == project && chatRuns[$0.id] != nil }
  }

  func forgetRemovedProjectChats(_ ids: [String]) {
    let removed = Set(ids)
    if let handle, let principal = currentIdentity?.id, !removed.isEmpty {
      let epoch = identityEpoch
      queue.async {
        let pending = removed.filter { dc_clear_removed_chat_cache(handle.raw, principal, $0) != DC_CHAT_REMOVED }
        if !pending.isEmpty {
          DispatchQueue.main.async {
            if self.identityEpoch == epoch { self.error = appText("chat_batch.cache_pending", "\(pending.count)") }
          }
        }
      }
    }
    forgetDeletedChats(removed)
  }

  private func forgetDeletedChats(_ removed: Set<String>) {
    chats.removeAll { removed.contains($0.id) }
    hits.removeAll { removed.contains($0.chat) }
    for id in removed {
      drafts.removeValue(forKey: id)
      reincludeSelections.removeValue(forKey: id)
    }
    if let selected, removed.contains(selected) {
      draftSave?.cancel()
      resetAttachments()
      draft = ""
      self.selected = nil
      messages = []
      if chats.isEmpty { route = "archive" }
    }
  }

  func deleteReviewedChats(_ reviewed: [Chat], preserveMemories: Bool = false,
                           reviews: [String: String], stoppedSchedule: Bool = false, stoppedTurn: Bool = false,
                           completion: @escaping (Int) -> Void) {
    // 归档子集即使只剩一个也不能推导出用户已确认清理中断的回合。
    guard !workspaceTransitioning, !creatingChat, !attachmentInteraction, let h = handle,
          let principal = currentIdentity?.id,
          !(stoppedSchedule && stoppedTurn),
          !(stoppedSchedule || stoppedTurn) || (reviewed.count == 1 && reviews[reviewed[0].id] != nil)
    else { completion(0); return }
    let epoch = identityEpoch
    let current = Set(chats.map(\.id))
    let ids = Set(reviewed.map(\.id)).intersection(current).filter { chatRuns[$0] == nil }
    guard !ids.isEmpty else { completion(0); return }
    deletingChats = true
    queue.async {
      var pending = 0, unknown = 0
      let removed = Set(ids.filter { id in
        guard let stamp = reviews[id] else { return false }
        let outcome = dc_commit_reviewed_chat(h.raw, principal, id, preserveMemories ? 1 : 0, stamp,
                                              stoppedTurn ? 2 : stoppedSchedule ? 1 : 0)
        if outcome == DC_CHAT_CACHE_PENDING { pending += 1 }
        if outcome == DC_CHAT_REMOVAL_UNKNOWN { unknown += 1 }
        return outcome == DC_CHAT_REMOVED || outcome == DC_CHAT_CACHE_PENDING
      })
      DispatchQueue.main.async { [pending, unknown] in
        self.deletingChats = false
        guard self.identityEpoch == epoch else { return }
        self.forgetDeletedChats(removed)
        self.reload()
        self.reloadProjects()
        self.reloadGrants()
        completion(removed.count)
        var issues = [String]()
        if pending > 0 { issues.append(appText("chat_batch.cache_pending", "\(pending)")) }
        if unknown > 0 { issues.append(appText("chat_batch.unknown", "\(unknown)")) }
        if !issues.isEmpty { self.error = issues.joined(separator: "\n") }
      }
    }
  }

  func prepareIndex() {
    guard let h = handle else { return }
    let epoch = identityEpoch
    queue.async(qos:.utility, flags:.enforceQoS) {
      let more = dc_index_pending(h.raw, 16)
      if more > 0 {
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) {
          if self.identityEpoch == epoch { self.prepareIndex() }
        }
      } else if more < 0 {
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else { return }
          self.indexWarning = appText("workspace.local_indexing_complete_afcf3f837")
          self.reloadIndexStatus()
        }
      } else {
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else { return }
          self.indexWarning = ""
          self.reloadIndexStatus()
        }
      }
    }
  }
  func invalidateHistorySearch() {
    historySearchGeneration = UUID()
    submittedHistoryQuery = nil
    hits = []
    searchedQuery = nil
    searchFailure = nil
  }

  func refreshHistorySearchAfterMove() {
    let resubmit = submittedHistoryQuery == search
    invalidateHistorySearch()
    if resubmit { find() }
  }

  func find() {
    guard canNavigateChats, let h = handle else { return }
    let query = search
    submittedHistoryQuery = query
    let project = searchProject, days = searchDays
    let since = days == 0 ? 0 : Int64(Date().addingTimeInterval(-Double(days) * 86400).timeIntervalSince1970 * 1000)
    let epoch = identityEpoch
    let generation = historySearchGeneration
    queue.async {
      let rows = self.decode(dc_search_filtered(h.raw, query, project.isEmpty ? nil : project, since), as: [SearchHit].self)
      DispatchQueue.main.async {
        if self.identityEpoch == epoch && self.historySearchGeneration == generation
          && self.search == query && self.searchProject == project && self.searchDays == days {
          self.hits = rows ?? []
          self.searchedQuery = query
          self.searchFailure = rows == nil ? appText("workspace.local_indexes_available_9bc40ce55") : nil
        }
      }
    }
  }
  func send() {
    guard !guestLocked else { return }
    guard canSendMessage else { return }
    if selectedChatBusy, let chat = selected {
      enqueueFollowup(chat)
      return
    }
    if let chat = selected, let objective = GoalComposerRequest.objective(in: draft) {
      guard pendingAttachment == nil, queuedAttachments.isEmpty else {
        error = appText("workspace.remove_attachments_before_4b17b263f")
        return
      }
      goalComposerRequest = GoalComposerRequest(chat: chat, epoch: identityEpoch, objective: objective,
        submittedDraft: draft, draftRevision: draftRevisions[chat])
      persistDraft(chat)
      return
    }
    run(input: draft)
  }
  func consumeGoalDraft(_ request: GoalComposerRequest) {
    guard request.epoch == identityEpoch, selected == request.chat,
          let original = request.submittedDraft, draft == original,
          request.draftRevision == draftRevisions[request.chat] else { return }
    editDraft("")
    draftSave?.cancel()
    persistDraft(request.chat, text: "")
  }

  func resume() { run(input: nil) }
  func retryFailedTurn() {
    guard let failedTurn, failedTurn.chat == selected else{return}
    run(input:nil,retry:failedTurn.run,expandContext:failedTurn.expandContext)
  }
  func retryTurn(_ outcome: AgentTurnOutcome) {
    guard !outcome.changedModel(profileID), canRetryTurn(outcome), let retry = outcome.retryRun else { return }
    run(input: nil, retry: retry, expandContext: outcome.expandContext == true)
  }
  func canRetryTurn(_ outcome: AgentTurnOutcome) -> Bool {
    outcome.retryRun != nil && turnOutcomes.contains(outcome) && !selectedChatBusy &&
      !messagesLoading && !attachmentInteraction && selectedChatReadyToSend && !canRecoverCredential &&
      !needsUnknownEffectReview
  }
  func canResumeInterruptedTurn(_ outcome: AgentTurnOutcome) -> Bool {
    outcome.resumeRun != nil && turnOutcomes.contains(outcome) && selectedChat?.active == true &&
      selectedChat?.model == profileID && composerAvailable && !selectedChatBusy &&
      !messagesLoading && !attachmentInteraction && !canRecoverCredential
  }
  func resumeInterruptedTurn(_ outcome: AgentTurnOutcome) {
    guard canResumeInterruptedTurn(outcome), let chat = selected else { return }
    let epoch = identityEpoch
    readLocalView(["op": "chat.outcomes", "chat": chat], as: [AgentTurnOutcome].self) { reply in
      guard self.identityEpoch == epoch, self.selected == chat, self.canResumeInterruptedTurn(outcome),
        reply.ok, reply.data?.contains(outcome) == true else { return }
      self.resume()
    }
  }

  func canEditLatestMessage(_ message: Message) -> Bool {
    !selectedChatBusy && !creatingChat && !workspaceTransitioning && !attachmentInteraction &&
      !switchingModel && pendingIdentitySwitch == nil && !terminating && !messagesLoading &&
      messageReadError == nil && selectedChat?.active == false &&
      messages.last(where: { $0.role == "user" })?.id == message.id &&
      message.sequence != nil && message.sourceHash != nil &&
      !message.content.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
  }
  func editLatestMessage(_ message: Message) {
    guard canEditLatestMessage(message), let parent = selected,
          let sequence = message.sequence, let hash = message.sourceHash else { return }
    let child = UUID().uuidString
    creatingChat = true
    workspaceRequest(["op": "chat.editLatest", "chat": parent, "child": child,
                      "sequence": sequence, "sourceHash": hash], as: NoData.self) { result in
      guard result.ok else {
        self.creatingChat = false
        self.error = appText("workspace.couldnt_edit_message_refresh_chat_0ec80c941")
        return
      }
      self.drafts[child] = message.content
      self.reload(refreshMessages: false) { loaded in
        self.creatingChat = false
        if loaded && self.selected == parent { _ = self.openChat(child) }
      }
    }
  }
  func run(input: String?, agent: AgentJob? = nil, retry:String? = nil, remote:NativeMCPRun? = nil,
           expandContext:Bool = false,
           goal: GoalContinuation? = nil, goalChat: String? = nil, scheduled: ScheduledWake? = nil,
           followup: ChatFollowupTarget? = nil, restart: ChatRestart? = nil) {
    let foreground = agent == nil && remote == nil && scheduled == nil
    guard !guestLocked, !quittingChats, (foreground ? canNavigateChats : !busy), !switchingModel, !checkingConnection,
      !configSaving, configurationReady, !workspaceTransitioning, pendingIdentitySwitch == nil,
      !terminating, !creatingChat, let owner = handle,
      let id = restart?.chat ?? scheduled?.chat ?? followup?.chat ?? goalChat ?? selected, chatRuns[id] == nil, followupChecks[id] == nil,
      followup == nil || pendingChatChanges(for: id) == nil,
      let p = profiles.first(where: {
        $0.id == (restart?.profile ?? scheduled?.model ?? (followup == nil && goalChat == nil ? profileID : chats.first { $0.id == id }?.model))
      })
    else { return }
    let runRow = chats.first { $0.id == id }
    let backgroundSchedule = scheduled != nil && selected != id
    cancelGoalWake(chat: id)
    if runRow?.unsupportedCheckpoint == true {
      error = appText("workspace.round_uses_archive_beaf703b4")
      return
    }
    if p.hasContextBudgetConflict {
      error = appText("workspace.model_context_budgets_output_p_697371d06")
      return
    }
    // 自动排队、后台任务及恢复不能代用正在编辑的下一轮选择。
    let useSelection = foreground && goal == nil && restart == nil && retry == nil &&
      selected == id && input != nil && (followup?.includeSelections ?? true)
    let sourceSelection = useSelection ? reincludeSelections[id] : nil
    if sourceSelection != nil && p.contextRange == nil {
      error = appText("workspace.configure_context_budget_07725398f")
      return
    }
    // 发送和执行之间可能等待检索。先固定本条消息的缺省权限，失败时保留用户草稿。
    let visibleGoal = goal != nil && selected == id && input == nil && route == "chat" && conversationPage == "chat"
    let needsLivePermissions = foreground && retry == nil && (runRow?.active == false || followup != nil)
      && (visibleGoal || (goal == nil && input != nil))
    let livePermissions = needsLivePermissions ? NativeLivePermissions(directory: directory, chat: id) : nil
    if needsLivePermissions && livePermissions == nil {
      error = appText("workspace.couldnt_read_tool_permissions_run_e1d1968fc")
      return
    }
    if restart == nil && scheduled == nil && followup == nil && selected == id {
      jumpToMessage = nil
      credentialFailure = nil
      credentialRecovery = nil
      draftSave?.cancel()
    }
    if let input, agent == nil, remote?.followupBasis == nil, followup == nil {
      persistDraft(id)
      drafts[id] = ""
      draft = ""
      _ = input
    }
    activeAgentID = agent?.id
    let nextPermission = foreground && input != nil && retry == nil ? futurePermission(for: id) : nil
    let run = ChatRun(chat: id, profile: p, row: runRow, remoteTask: remote?.task, foreground: foreground, scheduled: scheduled != nil,
                      epoch: identityEpoch, livePermissions: livePermissions,
                      after: selected == id ? messages.compactMap(\.sequence).max() ?? -1 : -1)
    run.restartable = foreground && goal == nil && followup == nil && goalChat == nil
    if run.restartable {
      quotaRefreshes.removeValue(forKey: ProviderQuotaLimits.key(p))
      if restart == nil && (retry != nil || providerLimits.limit(p) != nil) {
        run.refreshQuotaAfterRun = p
      }
      forgetRun(id)
      if let restart, runRow?.active == true {
        run.checkpointRun = restart.run
        rememberRun(run, token: restart.run, exiting: false)
      }
    }
    chatRuns[id] = run
    let uiRun = run.id
    busy = true
    stopping = false
    if selected == id {
      messageRequestID = UUID()
      messagesLoading = false
      chatRunIssues.removeValue(forKey: id)
      publishRun()
      publishRunIssue()
    }
    let runEpoch = identityEpoch
    let credentialDirectory = directory
    if scheduled == nil { saveSettings() }
    let box = run.callbacks
    box.externalCancelled = { remote.map { $0.service.cancelled($0.task) } ?? false }
    box.event = { name, text in
      DispatchQueue.main.async {
        guard self.identityEpoch == runEpoch, let run = self.chatRuns[id], run.id == uiRun else { return }
        if name == "model.quota" {
          guard let windows = try? JSONDecoder().decode([ProviderUsageSnapshot.Window].self, from: Data(text.utf8)),
                !windows.isEmpty, windows.count <= 2, windows.allSatisfy({ $0.displayText != nil }),
                let model = self.profiles.first(where: { $0.id == run.profile }),
                model.keychainID == run.credentialReference, model.endpoint == p.endpoint,
                model.credentialRevision == p.credentialRevision, model.authentication == p.authentication else { return }
          let snapshot = ProviderUsageSnapshot(balances: nil, windows: windows, remainingTokens: nil)
          self.applyUsage(snapshot, model: model)
          run.quotaSnapshot = snapshot
          return
        }
        if name == "model.retry_after_ms", let ms = UInt64(text) {
          run.retryAfter = Date.now.addingTimeInterval(min(Double(ms) / 1000, Date.distantFuture.timeIntervalSinceNow))
          return
        }
        if name == "model.retry.scheduled" || name == "model.retry.resumed" {
          run.rateWait = ModelRateWait(payload: text)
        } else if name == "model.retry.started" || name == "model.request" {
          run.rateWait = nil
          run.retryAfter = nil
          run.quotaSnapshot = nil
        }
        if name == "permissions.live" {
          if self.selected == id { self.objectWillChange.send() }
          return
        }
        if name == "chat.steer.committed" {
          self.readFollowups(id)
          return
        }
        if name == "model.request" {
          _ = run.cursor.requested(uiRun)
          run.live = ""
          run.reasoning = ""
          run.reasoningKind = "reasoning"
          run.model =
            (text.data(using: .utf8).flatMap {
              (try? JSONSerialization.jsonObject(with: $0)) as? [String: Any]
            })?["model"] as? String
        } else if name == "tool.start" {
          if !run.runningTools.contains(where: { $0.callID == text }) {
            run.runningTools.append(ActiveToolSummary(callID: text, summary: appText("workspace.executing_tools_1e3efa0ac")))
          }
        } else if name == "tool.running_summary" {
          guard let tool = try? JSONDecoder().decode(ActiveToolSummary.self, from: Data(text.utf8)) else { return }
          run.runningTools.removeAll { $0.callID == tool.callID }
          run.runningTools.append(tool)
        } else if ActiveToolSummary.exitEvents.contains(name) {
          run.runningTools.removeAll { $0.callID == text }
          if let label = agentActivityLabel(for: name, payload: text) { run.activity.append(label) }
        } else if name == "agent.children" || name == "agent.children.states" {
          guard let summary = childAgentSummary(text) else { return }
          run.childSummary = summary
          // 状态事件不携带任务正文。仅在协作页可见时，按当前身份重新读取任务与失败分类。
          if name == "agent.children.states", self.route == "agents" { self.reloadAgentJobs() }
        } else if name == "agent.child.progress" {
          if Date().timeIntervalSince(self.agentProgressReadAt)>0.5 {
            self.agentProgressReadAt = Date();self.reloadAgentJobs()
          }
        } else if name == "delta" {
          run.live += text
        } else if name == "reasoning.delta" || name == "reasoning.summary" {
          run.reasoning += text
          run.reasoningKind = name == "reasoning.summary" ? "summary" : "reasoning"
        } else if name == "chat.commit",
          let data = text.data(using: .utf8),
          let commit = try? JSONDecoder().decode(ChatCommit.self, from: data), commit.chat == id,
          let ticket = run.cursor.ticket(uiRun, through: commit.through, settlesModel: commit.settlesModel)
        {
          if run.checkpointRun != commit.run {
            run.imageGrant = ImageChecklistGrant()
            run.checkpointRun = commit.run
            if !run.callbacks.isCancelled() || run.restartOnQuit {
              self.rememberRun(run, token: commit.run, exiting: run.restartOnQuit)
            }
            if self.selected == id { self.objectWillChange.send() }
          }
          if commit.titleChanged == true { self.reload(refreshMessages: false) }
          self.readLocalView(
            ["op": "chat.messages", "chat": id, "through": commit.through], as: [Message].self
          ) { reply in
            guard self.chatRuns[id]?.id == uiRun, reply.ok, let rows = reply.data,
              let settle = run.cursor.applySnapshot(ticket)
            else { return }
            if settle {
              run.live = ""
              run.reasoning = ""
              run.model = nil
            }
            guard self.selected == id else { return }
            if commit.through >= (self.messages.compactMap(\.sequence).max() ?? -1) {
              self.messages = rows
              self.loadTaskProgress(chat: id, through: commit.through)
              self.loadTurnOutcomes(chat: id, through: commit.through)
            }
            self.publishRun()
          }
        } else if let label = agentActivityLabel(for: name, payload: text) {
          if name == "context.compacting" { run.compacting = true }
          if name == "context.compacted" || name == "context.compaction_skipped" { run.compacting = false }
          run.activity.append(label)
        } else { return }
        if self.selected == id { self.publishRun() }
      }
    }
    box.approve = { [weak box] tool, args in
      guard let box else { return 0 }
      if box.isCancelled() || (remote != nil && tool == "temporary_path_access") { return 0 }
      let review = dc_current_command_review().map { String(cString: $0) }
      let risk = dc_current_approval_risk().map { String(cString: $0) }
      if let remote, remote.terminalReview || remote.reviewExceptionsInTerminal {
        guard remote.service.beginReview(remote.task,tool:tool,arguments:args) else { return 0 }
        dc_approval_waiting_for_user()
        var value = remote.service.pollReview(remote.task,cancelled:box.isCancelled())
        while value < 0 {
          Thread.sleep(forTimeInterval:0.025)
          value = remote.service.pollReview(remote.task,cancelled:box.isCancelled())
        }
        remote.service.phase(remote.task,"running")
        return box.isCancelled() ? 0 : value
      }
      if let remote { remote.service.phase(remote.task,"waiting_approval") }
      // Query the authenticated broker on the synchronous callback thread.
      let inventory: [LocalDockerImage] = {
        guard LocalDockerImage.requested(tool, args) != nil, let raw = dc_current_image_inventory() else { return [] }
        defer { dc_free(raw) }
        return LocalDockerImage.inventory(String(cString: raw))
      }()
      guard let decision = NativeApproval() else {
        if let remote { remote.service.phase(remote.task,"running") }
        return 0
      }
      DispatchQueue.main.async {
        guard !box.isCancelled(), self.identityEpoch == runEpoch,
              let run = self.chatRuns[id], run.id == uiRun else { decision.cancel(); return }
        self.reviewTool(tool, args, inventory: inventory, risk: risk, review: review, run: run,
                        willPresent: decision.present, completion: decision.finish)
      }
      let answer = decision.wait(box)
      if let remote { remote.service.phase(remote.task,"running") }
      return box.isCancelled() ? 0 : answer
    }
    let context = Unmanaged.passUnretained(box).toOpaque()
    let hooks = dc_hooks(
      user: context,
      event: { ctx, name, text in
        guard let ctx, let name, let text else { return }
        Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().event(
          String(cString: name), String(cString: text))
      },
      approve: { ctx, name, args in
        guard let ctx, let name, let args else { return 0 }
        if Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() { return 0 }
        let tool = String(cString: name)
        let body = String(cString: args)
        return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().approve(tool, body)
      },
      cancelled: { ctx in
        guard let ctx else { return 1 }
        return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() ? 1 : 0
      })
    let nativeHooks = NativeHooksReference(value: hooks)
    let runProject = projects.first { $0.id == runRow?.project }
    let selfRunTools = remote.map { $0.tools == "ask" ? "ask" : "noTools" } ?? (runProject?.policy ?? "ask")
    let explicitReferences =
      useSelection && isProject
      ? selectedProjectReferences.keys.sorted().map {
        ["path": $0, "sha256": selectedProjectReferences[$0]!]
      } : []
    let projectTurn = runRow.map { !$0.project.isEmpty } ?? false
    let ptcOnly = remote?.ptcOnly == true || (
      projectTurn && generalPreferences.projectPTCOnly && remote == nil && scheduled == nil && selfRunTools != "noTools")
    let autoInbox = generalPreferences.projectInboxAutoTurn && projectTurn && input != nil
      && useSelection && !ptcOnly
    let contextPolicy = contextPreferences
    let knowledgePolicy = knowledgePreferences
    let configurationRevision = configRevision
    let principal = currentIdentity?.id ?? ""
    let restoringTurn = retry != nil || (input == nil && agent == nil && remote == nil && goal == nil
      && scheduled == nil && followup == nil && runRow?.active == true)
    let turnTimeoutSeconds = input != nil && agent == nil && remote == nil && goal == nil && scheduled == nil
      ? generalPreferences.turnTimeoutSeconds : nil
    let attachmentID = input == nil || remote != nil || followup != nil ? nil : pendingAttachment?.id
    let queueRevision = input == nil || remote != nil || followup != nil ? nil : attachmentQueueRevision
    let preparesKnowledge = knowledgePolicy.rag && input != nil && runRow?.active != true
      && agent == nil && retry == nil && remote == nil && goal == nil && scheduled == nil
    let pendingDrafts = draftQueue
    let execute: @Sendable (NativeStoreReference, String?) -> Void = { [self] h, prepared in
      var auditProvider = dc_approval_audit_provider(user: nativeHooks.value.user, take: { ctx, tool, arguments, output in
        guard let ctx, let tool, let arguments, let output else { return 0 }
        return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().takeApprovalAudit(
          tool: String(cString: tool), arguments: String(cString: arguments), output: output)
      })
      guard let control = box.grantCancellation.raw,
            dc_set_grant_cancellation(h.raw, control) != 0,
            dc_set_approval_audit_provider(h.raw, &auditProvider) != 0 else {
        DispatchQueue.main.async {
          self.finishRunAdmission(id: id, runID: uiRun, input: input,
            restoreDraft: followup == nil,
            issue: ChatRunIssue(message: appText("workspace.unable_create_cancellation_d8382b116")))
        }
        return
      }
      defer { _ = dc_set_approval_audit_provider(h.raw, nil) }
      // 服务线程只唤醒匹配的执行根，解除绑定后才释放回调。
      let ownerRoot = dc_owner_root_attach(h.raw, { context in
        guard let context else { return }
        Unmanaged<Callbacks>.fromOpaque(context).takeUnretainedValue().cancel()
      }, Unmanaged.passUnretained(box).toOpaque())
      defer { withExtendedLifetime((box, h)) { dc_owner_root_detach(ownerRoot) } }
      // The run may clear the submitted draft only after its queued save.
      pendingDrafts.sync {}
      let mapped = self.coreModelSettings(h, id: p.id, revision: configurationRevision)
      guard var settings = mapped.data else {
        if let remote { remote.service.finish(remote.task,state:"failed",text:"Native model configuration unavailable") }
        DispatchQueue.main.async {
          self.finishRunAdmission(id: id, runID: uiRun, input: input,
            restoreDraft: scheduled == nil && agent == nil && remote?.followupBasis == nil && followup == nil,
            issue: backgroundSchedule ? nil : ChatRunIssue(message: self.configurationError(mapped.error)))
        }
        return
      }
      let admittedTurn: TurnCredentialRoute?
      if restoringTurn {
        let recovery = self.turnCredential(h, principal: principal, chat: id, profile: p.id, retry: retry)
        guard let recovery, recovery.ok else {
          DispatchQueue.main.async {
            self.finishRunAdmission(id: id, runID: uiRun, input: nil, restoreDraft: false,
              issue: ChatRunIssue(message: self.configurationError(recovery?.error)))
          }
          return
        }
        admittedTurn = recovery.data
        admittedTurn?.apply(to: &settings)
      } else {
        admittedTurn = nil
      }
      if let remote { remote.service.phase(remote.task,"waiting_credential") }
      let credential = box.isCancelled() ? .success("")
        : modelCredential(p, directory: credentialDirectory, allowInteraction: false,
                          admittedTurn: admittedTurn)
      guard case .success(let secret) = credential else {
        if let remote { remote.service.finish(remote.task,state:"failed",text:"Native credential authorization required") }
        DispatchQueue.main.async {
          var issue: ChatRunIssue?
          if scheduled == nil, case .failure(let error) = credential {
            var failure = ChatRunIssue(message: error.localizedDescription)
            failure.turnCredentialIssue = admittedTurn != nil
            if admittedTurn != nil, case .missing = error {
              failure.message = appText("workspace.api_key_00297b5a6")
            }
            if agent == nil && remote == nil {
              failure.credential = (runEpoch, id, p.id)
              if let retry { failure.retry = (id, retry, expandContext) }
              failure.credentialGoal = goal
              switch error {
              case .cancelled, .denied:
                failure.recoverableCredential = true
              case .unavailable(let status) where status == errSecInteractionNotAllowed || status == errSecDatabaseLocked:
                failure.recoverableCredential = true
              default: break
              }
            }
            issue = failure
          }
          self.finishRunAdmission(id: id, runID: uiRun, input: input,
            restoreDraft: scheduled == nil && agent == nil && remote?.followupBasis == nil && followup == nil, issue: issue)
        }
        return
      }
      DispatchQueue.main.async {
        guard let current = self.chatRuns[id], current.id == uiRun, self.identityEpoch == runEpoch else { return }
        self.objectWillChange.send()
        current.capturedConfiguration = true
      }
      if input != nil && agent == nil && remote == nil && scheduled == nil && goal == nil && retry == nil {
        settings["desktop_topic_title"] = true
      }
      if let queueRevision { settings["desktop_attachment_queue"] = queueRevision }
      if let basis = remote?.followupBasis { settings["desktop_followup_basis"] = basis }
      if let delivery = remote?.delivery { settings["desktop_delivery"] = delivery }
      if let selection = remote?.turnInput { settings["desktop_turn_input"] = selection }
      if remote?.commandInput == true { settings["desktop_command_input"] = true }
      if remote?.terminalReview == true {
        settings["desktop_terminal_review"] = true
        if remote?.persistentShell == true { settings["desktop_persistent_shell"] = true }
      }
      if remote != nil { settings["desktop_native_round_budget"] = true }
      if let turnTimeoutSeconds, settings["task_timeout_ms"] == nil {
        let milliseconds = turnTimeoutSeconds * 1_000
        settings["task_timeout_ms"] = milliseconds
        if settings["timeout_ms"] == nil { settings["timeout_ms"] = milliseconds }
      }
      settings["stream"] = true
      // Public-text delivery stays stable across local display toggles, so a
      // visibility preference never changes the frozen continuation identity.
      settings["show_reasoning"] = true
      settings["desktop_tools"] = selfRunTools
      if ptcOnly { settings["desktop_ptc_only"] = true }
      if autoInbox { settings["desktop_inbox_profile"] = "dsh-rc3" }
      if projectTurn { settings["desktop_project_context"] = explicitReferences }
      if knowledgePolicy.memory || knowledgePolicy.rag {
        settings["desktop_knowledge"] = [
          "memory": knowledgePolicy.memory, "rag": knowledgePolicy.rag,
        ]
      }
      let budget = p.contextRange
      if budget != nil || p.knownInputLimit != nil || (contextPolicy.automatic && !p.hasKnownContextWindow) {
        if p.maxOutput > 0, let budget { settings["max_tokens"] = Int(budget.output) }
        var policy = contextPolicy.request(for:p, budget:budget)
        if expandContext, let budget { policy["selectedLimit"] = Int(budget.maximum) }
        if let sourceSelection { policy["reinclude"] = ["record":sourceSelection.record,"digests":sourceSelection.digests] }
        settings["desktop_context"] = policy
      } else if !contextPolicy.automatic {
        settings["desktop_context_recovery"] = false
      }
      let json =
        String(
          data: (try? JSONSerialization.data(withJSONObject: settings, options: .sortedKeys))
            ?? Data(), encoding: .utf8) ?? "{}"
      var observer = nativeHooks.value
      var inputCommitted: Int32 = 0
      let checkpointFailed = remote.map { !$0.service.phase($0.task,"running") } ?? false
      let raw: UnsafeMutablePointer<CChar>? = withExtendedLifetime(livePermissions) {
        if checkpointFailed || box.isCancelled() { return nil }
        if let task = agent { return dc_agent_execute(h.raw, task.id, json, secret, &observer) }
        if let retry {
          return withAgentModelVault { vault in
            dc_retry_chat_turn_with_vault(h.raw, id, json, retry, &observer, secret, &vault)
          }
        }
        if let goal {
          return withLocalEmbeddingVault(directory: credentialDirectory) { vault in
            dc_chat_worker_continue_goal_with_live_permissions(h.raw, id, json, goal.id, goal.revision,
            &observer, secret, &vault, livePermissions?.raw)
          }
        }
        if let scheduled {
          return withLocalEmbeddingVault(directory: credentialDirectory) { vault in
            return dc_schedule_tick_with_knowledge(h.raw, id, json, scheduled.decision, &observer, secret, &vault)
          }
        }
        func send(_ text: UnsafePointer<CChar>?, _ draft: UnsafePointer<CChar>?) -> UnsafeMutablePointer<CChar>? {
          if remote != nil {
            return withLocalEmbeddingVault(directory: credentialDirectory) { embedding in
              dc_run_native_message_with_knowledge(h.raw,id,json,text,&observer,secret,&inputCommitted,&embedding)
            }
          }
          return withAgentModelVault { vault in
            if let followup {
              return dc_run_chat_followup(h.raw, id, p.id, followup.item.id, json, text,
                &observer, secret, &inputCommitted, &vault, prepared, livePermissions?.raw)
            }
            if autoInbox {
              return withLocalEmbeddingVault(directory: credentialDirectory) { embedding in
                dc_run_message_with_live_permissions(h.raw, id, json, text, &observer, secret, draft,
                  &inputCommitted, &vault, prepared, &embedding, livePermissions?.raw)
              }
            }
            return dc_run_message_with_live_permissions(h.raw, id, json, text, &observer, secret, draft,
              &inputCommitted, &vault, prepared, nil, livePermissions?.raw)
          }
        }
        return input.map { value in
          value.withCString { text in
            if let attachmentID {
              return attachmentID.withCString { send(text,$0) }
            }
            return send(text,nil)
          }
        }
        ?? send(nil,nil)
      }
      let acceptedInput = inputCommitted != 0
      var result: [String: String] = checkpointFailed
        ? ["status": "failed", "error": "Native durable execution checkpoint failed"]
        : box.isCancelled() ? ["status": "cancelled"] : [:]
      if let raw {
        result =
          (try? JSONDecoder().decode([String: String].self, from: Data(String(cString: raw).utf8)))
          ?? [:]
        dc_free(raw)
      }
      if let remote { remote.finish(result,secret:secret) }
      if result["error"] == "account_token_expired" {
        var failedProfile = p
        if let admittedTurn { failedProfile.authentication = admittedTurn.authentication }
        rejectDeepSeekCredential(failedProfile,directory:credentialDirectory,secret:secret)
      }
      let checkGoal = agent == nil && remote == nil && retry == nil &&
        (goal != nil || acceptedInput) && result["status"] == "completed" && !box.isCancelled()
      DispatchQueue.main.async {
        guard self.identityEpoch == runEpoch, let run = self.chatRuns[id], run.id == uiRun else { return }
        if result["status"] == "unknown" || result["status"] == nil {
          self.pendingIdentitySwitch = nil
        }
        let safeTerminal = result["status"] == "completed" ||
          (result["status"] == "failed" && result["followupTerminal"] == "settled")
        let drainID = foreground && safeTerminal && !box.isCancelled() ? UUID() : nil
        if let drainID { self.followupChecks[id] = drainID }
        let limitReason = AgentTurnOutcome.limitReason(result["text"])
        if run.restartOnQuit, result["status"] == "cancelled", let token = result["retryRun"] {
          self.rememberRun(run, token: token, exiting: true)
        } else if run.restartable, !run.callbacks.isCancelled(), result["status"] == "failed",
                  let token = result["retryRun"],
                  limitReason != DC_AGENT_NO_RATE_LIMIT {
          self.waitForQuota(run, token: token, model: p, previous: restart?.quota)
        } else if run.restartable {
          self.forgetRun(id)
        }
        self.endChatRun(id)
        var issue = ChatRunIssue()
        issue.settledFollowupFailure = result["followupTerminal"] == "settled"
        let outputLimit = result["budgetKind"] == "model_output"
        if let token=result["retryRun"], agent == nil, result["status"] != "unknown" {
          issue.retry=(id,token,result["contextRetry"] == "expand")
        }
        if run.compacting && result["status"] != "completed" && !outputLimit {
          issue.compactionFailed = true
          issue.compactionCancelled = result["status"] == "cancelled"
        }
        if scheduled != nil && (backgroundSchedule || result["status"] == "busy") {
          // The original chat keeps the result and its durable receipt.
        } else if goal != nil && result["status"] == "busy" {
          issue.message = ""
        } else if result["status"] != "completed" {
          switch result["status"] {
          case "denied":
            switch result["text"] {
            case "permission denied":
              issue.message = appText("workspace.tool_request_8b81dc787")
            case "Local project command helper failed code signature validation":
              issue.message = Self.commandEnvironmentSignatureUnavailable
            case "macOS workspace execution requires an authenticated local executor",
                 "macOS background command execution is unavailable":
              issue.message = Self.commandEnvironmentUnavailable
            case let reason?:
              issue.message = appText("workspace.tool_call_stopped_ae5843243") + reason
            case nil:
              issue.message = appText("workspace.tool_call_blocked_32214bc46")
            }
          case "busy": issue.message = agentBusyMessage(result["text"])
          case "unknown":
            issue.unknownEffect = true
            issue.message = appText("workspace.implementation_results_yet_acc4c502e")
          case "failed" where limitReason == DC_AGENT_QUOTA_EXHAUSTED:
            issue.message = appText("workspace.service_provider_reports_8d2583612")
          case "failed" where limitReason == DC_AGENT_RATE_LIMITED:
            issue.message = appText("workspace.service_provider_temporarily_6c63b1a65")
          case "timeout": issue.message = appText("workspace.request_timeout_completed_oper_cec8c14a5")
          case "budget" where outputLimit:
            issue.message = appText("workspace.model_reaches_847c42872")
          case "budget" where result["text"] == "model context window exceeded":
            issue.message = appText("workspace.contents_round_539963048")
          case "round_paused": issue.message = appText("workspace.maximum_number_models_857b41ced")
          case "cancelled": issue.message = issue.compactionFailed ? appText("workspace.canceled_original_chat_reserve_4783af3ed") : appText("workspace.request_stopped_5a62a4b1a")
          default: issue.message = ModelConnectionFeedback.chat(result,
            authentication: admittedTurn?.authentication ?? p.authentication)
            ?? (appText("workspace.request_completed_2b749830e") + (result["text"].map(appLabel) ?? appText("workspace.check_connection_try_b3dcf38e0")))
          }
          if scheduled == nil && agent == nil && remote?.followupBasis == nil && followup == nil && !acceptedInput { self.restoreUnsentDraft(input, chat: id) }
        }
        if useSelection && (acceptedInput || result["status"] == "completed") {
          if let sourceSelection, let current = self.reincludeSelections[id],
             current.record == sourceSelection.record, current.digests == sourceSelection.digests {
            self.reincludeSelections.removeValue(forKey: id)
          }
          if self.selected == id && !explicitReferences.isEmpty { self.selectedProjectReferences = [:] }
        }
        if scheduled == nil || !backgroundSchedule { self.chatRunIssues[id] = issue }
        if self.selected == id {
          self.publishRunIssue()
          self.loadMessages()
          self.reloadPendingAttachment()
          self.reloadGrants(chat: id)
          self.reloadReceipts()
        }
        if restart == nil && scheduled == nil && followup == nil && (goal == nil || self.selected == id) { self.persistDraft(id, text: self.selected == id ? self.draft : self.drafts[id] ?? "") }
        self.reload(refreshMessages: false)
        self.reloadProjects()
        self.prepareIndex()
        let finish: (Bool) -> Void = { [weak self] followed in
          guard let self, !followed else { return }
          if checkGoal && self.followupQueue(for: id)?.count == 0 {
            self.continueGoalAfterRun(owner: owner, worker: h, chat: id, epoch: runEpoch, finishedRun: uiRun)
          } else if !((goal != nil || scheduled != nil) && result["status"] == "busy") {
            self.notifyCompletion(run: uiRun, succeeded: result["status"] == "completed")
          }
        }
        if let drainID {
          self.finishAndCheckFollowups(id, epoch: runEpoch, attempt: drainID, owner: owner,
                                       worker: h, handoffGoal: checkGoal, completion: finish)
        } else {
          if followup != nil { self.readFollowups(id) }
          finish(false)
        }
        self.activeAgentID = nil
        if agent != nil {
          if result["status"] != "completed" { self.agentQueueRunning = false }
          self.reloadAgentJobs(startNext: self.agentQueueRunning)
        }
      }
    }
    let dispatch: @Sendable (NativeStoreReference, DispatchQueue) -> Void = { store, storeQueue in
      if preparesKnowledge, let input {
        let query = LocalIndexWorker(store: store, queue: storeQueue, directory: credentialDirectory)
        DispatchQueue.global(qos: .userInitiated).async {
          let prepared = query.prepareTurn(chat: id, prompt: input, cancelled: { box.isCancelled() })
          storeQueue.async { execute(store, prepared) }
        }
      } else {
        storeQueue.async { execute(store, nil) }
      }
    }
    // Chat workers copy the matching activation and return it at settlement.
    if foreground {
      queue.async {
        if let nextPermission {
          let request = ["op": "permissions.set", "chat": id, "mode": nextPermission.mode]
          let data = try? JSONSerialization.data(withJSONObject: request)
          let reply = data.flatMap {
            self.decode(dc_workspace_request(owner.raw, String(decoding: $0, as: UTF8.self)),
                        as: WorkspaceReply<NoData>.self)
          }
          guard reply?.ok == true else {
            DispatchQueue.main.async {
              self.finishRunAdmission(id: id, runID: uiRun, input: input, restoreDraft: followup == nil,
                issue: ChatRunIssue(message: appText("workspace.couldnt_save_tool_permissions_next_df8065ce0")))
            }
            return
          }
          DispatchQueue.main.async {
            if self.futurePermission(for: id)?.revision == nextPermission.revision {
              self.futureChatPermissions.removeValue(forKey: id)
            }
          }
        }
        guard let raw = dc_open_chat_worker(owner.raw, id) else {
          DispatchQueue.main.async {
            self.finishRunAdmission(id: id, runID: uiRun, input: input, restoreDraft: followup == nil,
              issue: ChatRunIssue(message: box.isCancelled() ? appText("workspace.request_discontinued_43a8db5c9")
                : appText("workspace.couldnt_connect_chat_service_try_e9a8a64e6")))
          }
          return
        }
        dispatch(NativeStoreReference(raw: raw), DispatchQueue(label: "org.dunlin.desktop.chat", qos: .userInitiated))
      }
    } else {
      dispatch(owner, queue)
    }
  }

  private func finishAndCheckFollowups(_ chat: String, epoch: Int64, attempt: UUID,
                                       owner: NativeStoreReference, worker: NativeStoreReference,
                                       handoffGoal: Bool, requiresSelection: Bool = false,
                                       completion: @escaping (Bool) -> Void) {
    guard identityEpoch == epoch, followupChecks[chat] == attempt else { return }
    if pendingChatChanges(for: chat) != nil {
      deferredFollowupResumes[chat] = (epoch, attempt, { [weak self] in
        self?.finishAndCheckFollowups(chat, epoch: epoch, attempt: attempt, owner: owner,
                                      worker: worker, handoffGoal: handoffGoal, requiresSelection: true,
                                      completion: completion)
      })
      applyDeferredChatChanges(chat: chat, epoch: epoch, shouldContinue: { [weak self] in
        self?.followupChecks[chat] == attempt
      }) { [weak self] ready in
        if ready { self?.deferredChatChangesDidResolve?(chat, epoch) }
      }
      return
    }
    readFollowups(chat) { queue in
      guard self.identityEpoch == epoch, self.followupChecks[chat] == attempt else { return }
      if requiresSelection && self.selected != chat {
        self.followupChecks.removeValue(forKey: chat)
        return
      }
      guard let head = queue?.head else {
        self.followupChecks.removeValue(forKey: chat)
        completion(false)
        return
      }
      let start: (Bool) -> Void = { allowed in
        guard self.identityEpoch == epoch, self.followupChecks[chat] == attempt else { return }
        self.followupChecks.removeValue(forKey: chat)
        if requiresSelection && self.selected != chat { return }
        if allowed {
          self.run(input: head.text, followup: ChatFollowupTarget(chat: chat, item: head, includeSelections: false))
        }
        completion(self.isChatRunning(chat))
      }
      if handoffGoal && owner !== worker {
        self.queue.async {
          let allowed = dc_chat_worker_handoff_goal(owner.raw, worker.raw) != 0
          DispatchQueue.main.async { start(allowed) }
        }
      } else {
        start(true)
      }
    }
  }

  private func continueGoalAfterRun(owner: NativeStoreReference, worker: NativeStoreReference,
                                    chat: String, epoch: Int64, finishedRun: UUID) {
    goalChecks[chat] = finishedRun
    queue.async {
      var revision: Int64 = 0
      let handedOff = worker === owner || dc_chat_worker_handoff_goal(owner.raw, worker.raw) != 0
      let raw = handedOff ? dc_goal_next(owner.raw, chat, &revision) : nil
      let next: GoalContinuation? = raw.map { raw in
        defer { dc_free(raw) }
        return GoalContinuation(id: String(cString: raw), revision: revision)
      }
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.goalChecks[chat] == finishedRun else { return }
        self.goalChecks.removeValue(forKey: chat)
        guard let next else {
          self.notifyCompletion(run: finishedRun, succeeded: true)
          return
        }
        guard self.chatRuns[chat] == nil, self.goalWakes[chat] == nil else { return }
        self.scheduleGoal(next, chat: chat, epoch: epoch)
      }
    }
  }

  private func endChatRun(_ chat: String) {
    // 外部取消可先于 MCP 轮询结束等待。趁本回合仍可定位，关闭它自己的未决面板。
    chatRuns[chat]?.approval?.cancel()
    if let model = chatRuns[chat]?.refreshQuotaAfterRun {
      refreshAfterRetry(model, chat: chat)
    }
    chatRuns[chat]?.callbacks.turnClasses.invalidate()
    chatRuns.removeValue(forKey: chat)
    if chatRuns.isEmpty {
      busy = false
      stopping = false
    }
    if selected == chat { publishRun() }
  }

  private func restoreUnsentDraft(_ input: String?, chat: String) {
    guard let input, (drafts[chat] ?? "").isEmpty else { return }
    if selected == chat {
      guard draft.isEmpty else { return }
      draft = input
    }
    drafts[chat] = input
  }

  private func finishRunAdmission(id: String, runID: UUID, input: String?, restoreDraft: Bool,
                                  issue: ChatRunIssue?) {
    guard chatRuns[id]?.id == runID else { return }
    if chatRuns[id]?.restartable == true { forgetRun(id) }
    endChatRun(id)
    activeAgentID = nil
    agentQueueRunning = false
    if restoreDraft { restoreUnsentDraft(input, chat: id) }
    if let issue { chatRunIssues[id] = issue }
    if selected == id {
      publishRunIssue()
      loadMessages()
    }
  }

  private struct DueChat: Decodable { let chat: String; let model: String }
  private func pollScheduledWake() {
    guard !scanningSchedule, !busy, goalWakes.isEmpty, !workspaceTransitioning, pendingIdentitySwitch == nil,
          configurationReady, chatCatalogLoaded, !switchingModel, !checkingConnection,
          !configSaving,
          NSApp.windows.contains(where: { !($0 is NSPanel) && ($0.isVisible || $0.isMiniaturized) }),
          let h = handle else { return }
    let epoch = identityEpoch
    if scheduleEpoch != epoch {
      scheduleEpoch = epoch
      scheduleCursor = nil
      scheduleAttempts.removeAll()
    }
    let now = Int64(Date().timeIntervalSince1970 * 1_000)
    let cursor = scheduleCursor
    scanningSchedule = true
    queue.async {
      let candidate = self.decode(dc_schedule_next_due(h.raw, now, cursor), as: DueChat.self)
      DispatchQueue.main.async {
        self.scanningSchedule = false
        guard self.identityEpoch == epoch, self.pendingIdentitySwitch == nil, !self.busy, self.goalWakes.isEmpty,
              NSApp.windows.contains(where: { !($0 is NSPanel) && ($0.isVisible || $0.isMiniaturized) }),
              let candidate, self.chats.contains(where: { $0.id == candidate.chat }) else { return }
        self.scheduleCursor = candidate.chat
        if candidate.chat == self.selected &&
          (!self.draft.isEmpty || self.pendingAttachment != nil || !self.queuedAttachments.isEmpty) { return }
        let uptime = ContinuousClock().now
        self.scheduleAttempts = self.scheduleAttempts.filter { $0.value.duration(to: uptime) < .seconds(10) }
        guard self.scheduleAttempts[candidate.chat] == nil else { return }
        self.scheduleAttempts[candidate.chat] = uptime
        self.run(input: nil, scheduled: ScheduledWake(chat: candidate.chat, model: candidate.model, decision: now))
      }
    }
  }
  func scheduleGoal(_ goal: GoalContinuation, chat: String, epoch: Int64) {
    guard epoch == identityEpoch, selected == chat || chats.contains(where: { $0.id == chat }) else { return }
    cancelGoalWake(chat: chat)
    goalWakes[chat] = Task { [weak self] in
      try? await Task.sleep(for: .milliseconds(180))
      guard !Task.isCancelled, let self else { return }
      goalWakes.removeValue(forKey: chat)
      guard identityEpoch == epoch, pendingIdentitySwitch == nil, canNavigateChats,
            !isChatRunning(chat), pendingChatChanges(for: chat) == nil,
            followupSubmission(for: chat) == nil, !needsFollowupAcknowledgment(chat),
            (drafts[chat] ?? "").isEmpty else { return }
      if selected == chat && (!draft.isEmpty || pendingAttachment != nil ||
          !queuedAttachments.isEmpty || attachmentInteraction) { return }
      // C rechecks persistent drafts, attachments, revision and activation at admission.
      run(input: nil, goal: goal, goalChat: chat)
    }
  }
  func cancelGoalWake(chat: String? = nil) {
    if let chat {
      goalChecks.removeValue(forKey: chat)
      goalWakes.removeValue(forKey: chat)?.cancel()
    } else {
      goalChecks.removeAll()
      for task in goalWakes.values { task.cancel() }
      goalWakes.removeAll()
    }
  }
  // Capture these owners before an asynchronous grant lookup. The C control
  // validates the exact active grant at the cancellation linearization point.
  func chatGrantCancellationOwners() -> [GrantCancellationOwner] {
    chatRuns.values.filter { $0.epoch == identityEpoch }.map { run in
      GrantCancellationOwner(control: run.callbacks.grantCancellation, cancel: { [weak self, weak run] in
        guard let self, let run else { return }
        if self.chatRuns[run.chat] === run { self.stopChatRun(run.chat) }
        else { run.callbacks.cancel() }
      })
    }
  }
  func stopChatRun(_ chat: String) {
    cancelGoalWake(chat: chat)
    guard let run = chatRuns[chat] else { return }
    run.restartOnQuit = false
    forgetRun(chat)
    run.cancel()
    if selected == chat { publishRun() }
  }

  func stopSelectedChat() {
    if let selected, isChatRunning(selected) || goalWakes[selected] != nil || goalChecks[selected] != nil { stopChatRun(selected) }
    else if let selected, followupChecks.removeValue(forKey: selected) != nil { return }
    else if !canNavigateChats { stop() }
  }

  func stop() {
    // MCP 独占执行期间，轮询已在主线程匹配任务。不能连带撤销其他聊天的目标唤醒。
    if let run = currentMCPRun {
      stopping = true
      run.cancel()
      if selected == run.chat { publishRun() }
      return
    }
    cancelGoalWake()
    if !helperWorkers.isEmpty {for worker in helperWorkers.values {worker.cancel()};stopping=true;if agentWorkers.isEmpty {return}}
    if !agentWorkers.isEmpty {
      agentQueueRunning=false;stopping=true
      for worker in agentWorkers.values {worker.cancel()}
      return
    }
    if mediaCallID != nil {endMediaCall();return}
    agentQueueRunning = false
    guard !chatRuns.isEmpty else { return }
    stopping = true
    for run in chatRuns.values { run.restartOnQuit = false; forgetRun(run.chat); run.cancel() }
    publishRun()
  }
  private func reviewImages(_ current: LocalDockerImage, inventory: [LocalDockerImage],
                            arguments: String, run: ChatRun, willPresent: () -> Void,
                            completion: @escaping (Int32) -> Void) {
    let checkpointID = run.checkpointRun
    func valid() -> Bool {
      run.checkpointRun == checkpointID && identityEpoch == run.epoch && chatRuns[run.chat] === run && !run.callbacks.isCancelled()
    }
    func finish(_ audit: ToolApprovalAudit?) {
      let allowed = valid() && audit != nil
      guard run.callbacks.recordApprovalAudit(allowed ? audit : nil, tool: "host_exec", arguments: arguments)
      else { run.imageGrant = ImageChecklistGrant(); completion(0); return }
      if selected == run.chat {
        grants.append(GrantRecord(chat: run.chat, tool: "host_exec", arguments: arguments,
                                  allowed: allowed, audit: allowed ? audit : nil))
      }
      completion(allowed ? 1 : 0)
    }
    guard valid() else { completion(0); return }
    if let audit = run.imageGrant.take(current) { finish(audit); return }
    run.imageGrant = ImageChecklistGrant()
    func steer(_ text: String, then: @escaping () -> Void) {
      guard valid(), let handle, let checkpoint = run.checkpointRun else { finish(nil); return }
      let request = ["op":"chat.followups.enqueue", "chat":run.chat, "steerRun":checkpoint,
                     "id":UUID().uuidString.lowercased(), "text":text]
      guard let data = try? JSONEncoder().encode(request) else { finish(nil); return }
      draftQueue.async {
        let raw = dc_chat_draft_request(handle.raw, String(decoding: data, as: UTF8.self))
        let reply = self.decode(raw, as: WorkspaceReply<ChatFollowupQueue>.self)
        DispatchQueue.main.async {
          guard valid(), self.handle === handle, reply?.ok == true else {
            if valid() { self.turnOutcomesError = appText("workspace.mirror_list_amendments_619faa5cc") }
            finish(nil); return
          }
          self.readFollowups(run.chat)
          then()
        }
      }
    }
    willPresent()
    let choices = [current] + inventory.filter { $0.id != current.id }
    run.imageQuestion = DockerImageQuestion(choices) { [self] answer in
      run.imageQuestion = nil
      objectWillChange.send()
      guard valid() else { finish(nil); return }
      switch answer {
      case .cancel: finish(nil)
      case .revise(let note): steer(note) { finish(nil) }
      case .review(let items):
        guard !items.isEmpty, Set(items).isSubset(of: choices) else { finish(nil); return }
        let alert = ToolApprovalPanel()
        alert.messageText = appText("workspace.allows_removal_local_f05953ad8", "\(items.count)")
        alert.informativeText = appText("workspace.round_valid_only_bdb1754bb")
        alert.accessoryView = DockerImageChecklist.preview(items)
        alert.addButton(withTitle: appText("workspace.items_permitted_list_2e32c657a", "\(items.count)"))
        alert.addButton(withTitle: appText("common.deny"))
        alert.buttons[0].setAccessibilityIdentifier("approval.allowChecklist")
        alert.buttons[1].setAccessibilityIdentifier("approval.deny")
        presentChatReview(alert, run: run) { [self] result in
          guard valid(), result == .alertFirstButtonReturn else { finish(nil); return }
          let audit = ToolApprovalAudit(via: "manual", firstApprovedAt: Int64(Date().timeIntervalSince1970 * 1000),
            approvedBy: currentIdentity.map { $0.id + " · " + $0.name } ?? "local user")
          let rest = items.filter { $0.id != current.id }
          guard !rest.isEmpty else { finish(audit); return }
          let ids = rest.map(\.id).joined(separator: "\n")
          // 这是交给模型的执行约束，须逐字保留工具名与清单边界，界面翻译不能改写。
          let instruction = "清单中剩余待处理的本机镜像如下。每个完整 ID 单独调用 host_exec 的 docker image rm，核对 job_output。不要重复或扩大删除范围。\n" + ids
          steer(instruction) {
            run.imageGrant.replace(rest, audit: audit)
            finish(items.contains(current) ? audit : nil)
          }
        }
      }
    }
    objectWillChange.send()
  }

  private func reviewTool(_ tool: String, _ arguments: String, inventory: [LocalDockerImage], risk: String?, review: String?, run: ChatRun,
                          willPresent: () -> Void,
                          completion: @escaping (Int32) -> Void) {
    if tool == "temporary_path_access" {
      guard let fields = try? JSONSerialization.jsonObject(with: Data(arguments.utf8)) as? [String: String],
            let path = fields["path"], let scope = fields["scope"], let access = fields["access"],
            path.hasPrefix("/"), ["file", "directory"].contains(scope),
            ["read", "readWrite"].contains(access) else { completion(0); return }
      let alert = ToolApprovalPanel()
      alert.window.identifier = NSUserInterfaceItemIdentifier("approval.temporary-path")
      alert.window.title = appText("workspace.temporary_path_authorization_fd706b269")
      alert.messageText = scope == "directory" ? appText("workspace.allow_read_write_624130b9e") :
        (access == "read" ? appText("workspace.allow_read_file_e102876de") : appText("workspace.allow_read_write_ccddda3d5"))
      alert.informativeText = path + (scope == "directory" ? appText("workspace.scope_catalogue_b800df43a") : appText("workspace.scope_document_alone_9132cd73c"))
      alert.informativeText += appText("workspace.defaults_only_task_95c46241e")
      for (title, identifier) in [(appText("workspace.mission_only_e280104fd"), "approval.allowOnce"),
                                  (appText("common.deny"), "approval.deny"),
                                  (appText("workspace.ben_good_chater_7fedfba51"), "approval.allowSession")] {
        alert.addButton(withTitle: title)
        alert.buttons.last?.setAccessibilityIdentifier(identifier)
      }
      alert.buttons[0].keyEquivalent = ""
      alert.window.defaultButtonCell = nil
      willPresent()
      presentChatReview(alert, run: run) { response in
        let choice: Int32 = run.callbacks.isCancelled() ? 0 :
          (response == .alertFirstButtonReturn ? 1 : (response == .alertThirdButtonReturn ? 2 : 0))
        if self.selected == run.chat {
          self.grants.append(GrantRecord(chat: run.chat, tool: tool, arguments: arguments, allowed: choice != 0))
        }
        completion(choice)
      }
      return
    }
    if tool == "exit_plan_mode" {
      reviewPlan(arguments, run: run, willPresent: willPresent, completion: completion)
      return
    }
    if run.foreground, run.remoteTask == nil, review == nil, risk == "host-effect",
       let id = LocalDockerImage.requested(tool, arguments),
       let current = inventory.first(where: { $0.id == id }) {
      reviewImages(current, inventory: inventory, arguments: arguments, run: run,
                   willPresent: willPresent, completion: completion)
      return
    }
    let scopedClass = risk.flatMap { risk -> (TurnToolClass, String)? in
      guard review == nil, risk != "blocked",
            let kind = TurnToolClass.classify(tool, arguments, workspace: run.workspace),
            kind.executable != "workspace-file" || risk == "workspace-write" else { return nil }
      return (kind, risk)
    }
    guard identityEpoch == run.epoch, chatRuns[run.chat] === run, !run.callbacks.isCancelled() else {
      run.callbacks.turnClasses.invalidate(); completion(0); return
    }
    if let (kind, risk) = scopedClass, let source = run.callbacks.turnClasses.source(for: kind, risk: risk) {
      guard run.callbacks.recordApprovalAudit(source, tool: tool, arguments: arguments) else { completion(0); return }
      if selected == run.chat { grants.append(GrantRecord(chat: run.chat, tool: tool, arguments: arguments, allowed: true, audit: source)) }
      completion(1)
      return
    }
    let alert = toolReviewAlert(tool, arguments, workspace: run.workspace, review: review)
    if review == nil && tool != "docker_remove_stopped" && tool != "host_exec" {
      alert.addButton(withTitle: appText("workspace.allows_same_type_cb2781d66"))
      alert.buttons.last?.setAccessibilityIdentifier("approval.allowTurnClass")
      alert.buttons.last?.isEnabled = scopedClass != nil
      alert.informativeText += "\n" + (scopedClass?.0.explanation ?? appText("workspace.operation_requires_approval_a45d238cd"))
    }
    willPresent()
    presentChatReview(alert, run: run) { [self] result in
      var allowed = (result == .alertFirstButtonReturn || result == .alertThirdButtonReturn) &&
        !run.callbacks.isCancelled() && identityEpoch == run.epoch && chatRuns[run.chat] === run
      var audit: ToolApprovalAudit?
      if allowed {
        audit = ToolApprovalAudit(via: "manual", firstApprovedAt: Int64(Date().timeIntervalSince1970 * 1000),
          approvedBy: currentIdentity.map { $0.id + " · " + $0.name } ?? "local user")
        if result == .alertThirdButtonReturn {
          allowed = scopedClass.map { run.callbacks.turnClasses.remember(audit!, for: $0.0, risk: $0.1) } ?? false
        }
      }
      if !run.callbacks.recordApprovalAudit(allowed ? audit : nil, tool: tool, arguments: arguments) {
        run.callbacks.turnClasses.invalidate()
        allowed = false
      }
      if selected == run.chat {
        grants.append(GrantRecord(chat: run.chat, tool: tool, arguments: arguments, allowed: allowed, audit: allowed ? audit : nil))
      }
      completion(allowed ? 1 : 0)
    }
  }

  func revokeTemporaryPaths() {
    guard let handle, let chat = selected else { return }
    let epoch = identityEpoch
    queue.async {
      let revoked = dc_revoke_temporary_paths(handle.raw, chat) != 0
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.selected == chat else { return }
        if revoked {
          if let review = self.chatRuns[chat]?.approval, review.window.identifier?.rawValue == "approval.temporary-path" { review.cancel() }
        } else {
          self.error = appText("workspace.couldnt_revoke_temporary_path_access_2f3ae2645")
        }
      }
    }
  }

  private func presentChatReview(_ alert: ToolApprovalPanel, run: ChatRun,
                                 completion: @escaping (NSApplication.ModalResponse) -> Void) {
    if let task = run.remoteTask { alert.informativeText += appText("workspace.source_local_mcp_tasks_848a78517") + task }
    alert.informativeText += appText("workspace.chat_0b0df44e3") + run.title
    alert.window.setAccessibilityIdentifier("chat.approval." + run.chat)
    objectWillChange.send()
    run.approval = alert
    // 前台请求独立显示。切换聊天或应用后，原聊天仍能找回这一个窗口。
    let parent = run.foreground ? nil :
      NSApp.windows.first { $0.isVisible && !($0 is NSPanel) && $0.identifier?.rawValue.hasPrefix("workspace") == true }
        ?? NSApp.windows.first { $0.isVisible && !($0 is NSPanel) }
    alert.present(for: parent) { [weak self, weak run, weak alert] response in
      if let run, let alert, run.approval === alert {
        self?.objectWillChange.send()
        run.approval = nil
      }
      completion(response)
    }
  }
  private func reviewPlan(_ arguments: String, run: ChatRun, willPresent: () -> Void,
                          completion: @escaping (Int32) -> Void) {
    guard let values = try? JSONSerialization.jsonObject(with: Data(arguments.utf8)) as? [String: Any],
          let plan = values["plan"] as? String else { completion(0); return }
    let reviewEpoch = identityEpoch
    let alert = ToolApprovalPanel()
    alert.window.title = appText("workspace.review_implementation_plan_f0aac9c2c")
    alert.messageText = appText("workspace.review_implementation_plan_f0aac9c2c")
    alert.informativeText = appText("workspace.tool_operation_d431d7428")
    let scroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 535, height: 230))
    scroll.widthAnchor.constraint(equalToConstant: 535).isActive = true
    scroll.heightAnchor.constraint(equalToConstant: 230).isActive = true
    scroll.hasVerticalScroller = true
    scroll.borderType = .bezelBorder
    let text = NSTextView(frame: scroll.bounds)
    text.string = plan
    text.isEditable = false
    text.isSelectable = true
    text.isVerticallyResizable = true
    text.textContainer?.widthTracksTextView = true
    text.textContainerInset = NSSize(width: 6, height: 7)
    text.setAccessibilityIdentifier("plan.review.text")
    scroll.documentView = text
    alert.accessoryView = scroll
    alert.addButton(withTitle: appText("permission_mode_picker.approval_plan_daed57d0a"))
    alert.addButton(withTitle: appText("workspace.continue_planning_680ea97da"))
    alert.addButton(withTitle: appText("workspace.close_close_a6fa73c99"))
    alert.closeResponse = .alertThirdButtonReturn
    alert.buttons[0].setAccessibilityIdentifier("plan.review.approve")
    alert.buttons[1].setAccessibilityIdentifier("plan.review.return")
    alert.buttons[2].setAccessibilityIdentifier("plan.review.dismiss")
    if let limit = values["feedbackLimit"] as? Int, limit > 0,
       let chat = values["chat"] as? String, chat == run.chat, let review = values["review"] as? Int64,
       let revision = values["revision"] as? Int64, let sha = values["sha256"] as? String,
       let handle {
      let stack = NSStackView()
      stack.orientation = .vertical
      stack.alignment = .leading
      stack.spacing = 6
      let feedbackScroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 535, height: 74))
      feedbackScroll.widthAnchor.constraint(equalToConstant: 535).isActive = true
      feedbackScroll.heightAnchor.constraint(equalToConstant: 74).isActive = true
      feedbackScroll.hasVerticalScroller = true
      feedbackScroll.borderType = .bezelBorder
      let feedback = NSTextView(frame: feedbackScroll.bounds)
      feedback.isRichText = false
      feedback.isVerticallyResizable = true
      feedback.textContainer?.widthTracksTextView = true
      feedback.textContainerInset = NSSize(width: 6, height: 7)
      feedback.setAccessibilityIdentifier("plan.review.feedback")
      feedback.setAccessibilityLabel(appText("permission_mode_picker.return_feedback_optional_aa5bf9c7f"))
      feedbackScroll.documentView = feedback
      let status = NSTextField(labelWithString: "")
      stack.addArrangedSubview(scroll)
      stack.addArrangedSubview(NSTextField(labelWithString: appText("permission_mode_picker.return_feedback_optional_aa5bf9c7f")))
      stack.addArrangedSubview(feedbackScroll)
      stack.addArrangedSubview(status)
      alert.accessoryView = stack
      alert.buttons[1].keyEquivalent = ""
      alert.validateResponse = { [weak self, weak run] response in
        guard response == .alertSecondButtonReturn, !feedback.string.isEmpty else { return true }
        guard feedback.string.utf8.count <= limit else {
          status.stringValue = appText("workspace.feedback_must_within_bytes_0642152d7", "\(limit)")
          return false
        }
        guard self?.handle === handle, let run, !run.callbacks.isCancelled() else { return true }
        let request: [String: Any] = [
          "op": "plan.feedback", "chat": chat, "review": review, "revision": revision,
          "sha256": sha, "feedback": feedback.string
        ]
        if let data = try? JSONSerialization.data(withJSONObject: request),
           let reply = dc_plan_feedback_request(handle.raw, String(decoding: data, as: UTF8.self)) {
          defer { dc_free(reply) }
          if let result = try? JSONDecoder().decode(WorkspaceReply<Bool>.self, from: Data(String(cString: reply).utf8)),
             result.ok { return true }
        }
        status.stringValue = appText("workspace.possible_a1e6eadff")
        return false
      }
    }
    willPresent()
    presentChatReview(alert, run: run) { [self] response in
      guard identityEpoch == reviewEpoch, !run.callbacks.isCancelled(),
            response != .abort else { completion(-1); return }
      completion(response == .alertFirstButtonReturn ? 1 : response == .alertThirdButtonReturn ? 2 : 0)
    }
  }

  private func toolReviewAlert(_ tool: String, _ arguments: String, workspace: String, review: String?) -> ToolApprovalPanel {
    let alert = ToolApprovalPanel()
    let fileChange = ["write_file", "patch_file", "write", "edit"].contains(tool)
    let externalTool = tool.hasPrefix("mcp__") || tool.hasPrefix("ext_")
    let delegation = tool == "delegate_agent"
    let remoteSSH = tool == "ssh_exec"
    let values = try? JSONSerialization.jsonObject(with: Data(arguments.utf8)) as? [String: Any]
    let hostCommand = tool == "host_exec"
    let argv = values?["argv"] as? [String] ?? []
    let imageRemoval = hostCommand && (values?["program"] as? String) == "/usr/local/bin/docker"
      && (argv.first == "rmi" || argv.starts(with: ["image", "rm"]) || argv.starts(with: ["image", "remove"]))
    let removal = tool == "docker_remove_stopped" || imageRemoval
    if imageRemoval {
      alert.messageText = appText("workspace.remove_local_docker_mirror_54b3e62ff")
      alert.informativeText = appText("workspace.batch_list_a83167ae5")
    } else if removal {
      alert.messageText = appText("approval.remove_stopped_container", values?["name"] as? String ?? "")
      alert.informativeText = appText("workspace.cross_items_6da0612a3")
    } else if hostCommand {
      alert.messageText = appText("workspace.allow_order_4f7e4a76d")
      alert.informativeText = appText("workspace.signature_agent_start_7cd42acae")
    } else if delegation {
      let scope = values?["tools"] as? String
      if scope == "project" || scope == "managed" {
        alert.messageText = appText("workspace.allowing_project_f61996797")
        alert.informativeText = scope == "managed"
          ? appText("workspace.whole_group_activated_38069b7fe")
          : appText("workspace.subtasks_able_read_3b4d87c92")
      } else {
        alert.messageText = appText("workspace.allow_assignment_1fc74e84f")
        alert.informativeText = appText("workspace.sub_task_carried_6b7a94a22")
      }
    } else if remoteSSH && values?["write"] != nil {
      alert.messageText = appText("workspace.allow_writing_remote_temporary_ddcbcac7c")
      alert.informativeText = appText("workspace.check_target_path_90693a7e5")
    } else if remoteSSH {
      alert.messageText = appText("workspace.allow_orders_executed_7fa43e86a")
      alert.informativeText = appText("workspace.only_target_d77c051af")
    } else {
      alert.messageText = fileChange ? appText("workspace.allow_modify_file_510ffbd88") : externalTool ? appText("workspace.allow_call_external_bc249744a") : appText("workspace.allow_order_f6a1be0df")
      alert.informativeText = fileChange ? appText("workspace.call_may_modify_d03e9844d") : externalTool ? appText("workspace.configured_external_tool_serve_63700ab80") : appText("workspace.call_may_read_9d667179e")
    }
    let stack = NSStackView()
    stack.orientation = .vertical
    stack.alignment = .leading
    stack.spacing = 10
    stack.frame = NSRect(x: 0, y: 0, width: 540, height: fileChange ? 295 : 350)
    func label(_ value: String, heading: Bool = false) {
      let field = NSTextField(wrappingLabelWithString: value)
      field.font = heading ? .boldSystemFont(ofSize: 14) : .systemFont(ofSize: 14)
      field.isSelectable = true
      field.preferredMaxLayoutWidth = 535
      stack.addArrangedSubview(field)
    }
    label(appText("tool_records.tools_5ca6730d4"), heading: true)
    label(tool)
    if !delegation && !remoteSSH && !removal {
      label(appText("mcpsettings.working_directory_3db7b06b5"), heading: true)
      label(hostCommand && workspace.isEmpty ? appText("workspace.default_working_directory_5689fca57") : workspace)
    }
    label(imageRemoval ? appText("workspace.request_command_975aede09") : removal ? appText("workspace.target_container_4210fc8f9") : fileChange ? appText("workspace.file_action_parameters_81523bf07") : (externalTool || delegation) ? appText("grant.call_parameters_93410c30c") : appText("plugin_workbench.command_928f87d45"), heading: true)
    if externalTool && values?.isEmpty == true { label(appText("workspace.arguments_empty_json_object_05ef073f1")) }
    let scroll = ApprovalArgumentsView(tool: tool, arguments: arguments, width: 535, height: 230, review: review)
    stack.addArrangedSubview(scroll)
    scroll.widthAnchor.constraint(equalToConstant: 535).isActive = true
    scroll.heightAnchor.constraint(equalToConstant: 230).isActive = true
    if review != nil {
      alert.messageText = appText("workspace.allow_these_pending_orders_f9a4dda6c")
      alert.informativeText = remoteSSH ? appText("workspace.check_registered_remote_target_71f38f6bc") : appText("workspace.authorization_used_6a2a8ecae")
    } else if !removal && !hostCommand {
      label(remoteSSH ? appText("workspace.only_time_only_approves_c807af6c4") : appText("workspace.only_time_allowed_cdf116af9"))
    }
    if !fileChange && !delegation && !remoteSSH && !removal { label(appText("workspace.process_discontinued_bb6eb8095")) }
    label(appText("workspace.pending_approval_started_11c80850d"), heading: true)
    alert.accessoryView = stack
    alert.addButton(withTitle: appText("common.allow_once"))
    alert.addButton(withTitle: appText("common.deny"))
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    alert.buttons[0].setAccessibilityIdentifier("approval.allowOnce")
    alert.buttons[1].setAccessibilityIdentifier("approval.deny")
    return alert
  }
  func renameChat(_ chat: Chat) {
    let epoch = identityEpoch
    // Let the context menu finish tracking before starting the modal event loop.
    DispatchQueue.main.async { [weak self] in
      guard let self, self.identityEpoch == epoch, !self.busy, let h = self.handle else { return }
      let a = NSAlert()
      a.messageText = appText("workspace.rename_chat_a421221ab")
      let field = NSTextField(string: chat.title)
      field.setAccessibilityIdentifier("chat.rename.input")
      field.frame = NSRect(x: 0, y: 0, width: 320, height: 26)
      a.accessoryView = field
      a.addButton(withTitle: appText("common.save"))
      a.addButton(withTitle: appText("common.cancel"))
      a.window.initialFirstResponder = field
      guard a.runModal() == .alertFirstButtonReturn, self.identityEpoch == epoch else { return }
      let title = field.stringValue
      self.queue.async {
        let ok = dc_rename_chat(h.raw, chat.id, title)
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else { return }
          if ok != 0 { self.reload() } else { self.error = appText("workspace.rename_failed_e367f53ae") }
        }
      }
    }
  }
  func importModel() {
    let panel = NSOpenPanel()
    panel.canChooseDirectories = false
    panel.allowsMultipleSelection = false
    guard panel.runModal() == .OK, let url = panel.url else { return }
    previewConfigurationFile(url)
  }

  func previewConfigurationFile(_ url: URL) {
    resetImportReview()
    configImportFilename = url.lastPathComponent
    settingsSection = "导入配置"
    do {
      let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
      guard let bytes = attributes[.size] as? NSNumber, bytes.intValue <= 1_048_576 else {
        configImportIssue = appText("workspace.profiles_up_mib_1ac609cb0")
        return
      }
      let data = try Data(contentsOf: url)
      guard data.count <= 1_048_576, let source = String(data: data, encoding: .utf8) else {
        configImportIssue = appText("workspace.select_valid_utf_static_6a0ea23b7")
        return
      }
      previewConfiguration(source, reviewFirst: true)
    } catch { configImportIssue = error.localizedDescription }
  }

  func testConnection(profile: String? = nil) {
    guard !busy, !checkingConnection, !configSaving, configurationReady,
      let h = handle, let p = profiles.first(where: { $0.id == (profile ?? defaultProfileID) })
    else { return }
    let revision = configRevision
    checkingConnection = true
    connectionStatus = appText("workspace.checking_6b72c3d68")
    let epoch = identityEpoch
    let credentialDirectory = directory
    queue.async {
      let credential = modelCredential(p,directory:credentialDirectory,allowInteraction:false)
      guard case .success(let secret) = credential else {
        DispatchQueue.main.async {
          if self.identityEpoch == epoch {
            self.checkingConnection = false
            self.connectionStatus = appText("workspace.model_documents_were_read_2325df51a")
            if case .failure(let error) = credential {
              self.connectionStatus = error.localizedDescription
            }
          }
        }
        return
      }
      let result = self.decode(dc_probe_model_capabilities(h.raw, p.id, revision, secret, nil), as: ModelProbe.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        self.checkingConnection = false
        guard let result else {
          self.connectionStatus = appText("workspace.connection_check_did_return_2440d7ebd")
          return
        }
        guard self.configRevision == revision, self.profiles.contains(p) else {
          self.connectionStatus = appText("workspace.configuration_changed_a8a268fd5")
          return
        }
        if !result.ok {
          self.connectionStatus = ModelConnectionFeedback.inventory(
            httpStatus: result.httpStatus, error: result.error, authentication: p.authentication)
          return
        }
        self.connectionStatus =
          result.listKnown == true
          ? (result.modelFound == true ? appText("workspace.connection_normal_we_37c68aec0") : appText("workspace.connection_normal_model_id_2872f0c99"))
          : appText("workspace.http_format_6a5522aaf")
        if result.capabilitiesStored == true, let registry = result.registry {
          self.acceptConfiguration(registry)
          self.saveSettings()
          self.connectionStatus += appText("workspace.capacity_observations_connecti_c0932dcbe")
        } else if result.modelFound == true {
          self.connectionStatus += appText("workspace.capability_observation_preserv_5849a0df4") + self.configurationError(result.capabilityError)
        }
      }
    }
  }

  @discardableResult
  func openChat(_ id: String, sequence: Int? = nil) -> Bool {
    guard canNavigateChats, pendingIdentitySwitch == nil, !terminating,
      !creatingChat, !switchingModel, !workspaceTransitioning, !attachmentInteraction else { return false }
    guard chats.contains(where: { $0.id == id }) else {
      error = appText("workspace.chat_not_found_refresh_list_c282b00fa")
      return false
    }
    // Selection alone has no change event when returning to the same chat
    // from a project page, or jumping from that chat's tool/trajectory page.
    let sameChat = selected == id
    conversationPage = "chat"
    jumpToMessage = sequence
    error = ""
    route = "chat"
    selected = id
    if sameChat {
      publishRunIssue()
      loadMessages()
    } else {
      selectChat(from: nil, to: id)
      jumpToMessage = sequence
    }
    return true
  }

  func selectChat(from _: String?, to new: String?) {
    guard selected == new else { return }
    if let context = preparedSelection, context.epoch == identityEpoch, context.chat == new {
      return
    }
    let outgoing = preparedSelection?.epoch == identityEpoch ? preparedSelection?.chat : nil
    preparedSelection = (identityEpoch, new)
    resetAttachments()
    messageRequestID = UUID()
    messagesLoading = false
    messageReadError = nil
    conversationPage = "chat"
    toolFocusSequence = nil
    trajectoryRunFocus = nil
    trajectoryCallFocus = nil
    invalidateProjectContent()
    // The empty composer shown while metadata loads is not yet a draft.
    if let outgoing, (!isChatRunning(outgoing) || !draft.isEmpty),
      (drafts[outgoing] != nil || !draft.isEmpty),
      chats.contains(where: { $0.id == outgoing })
    {
      persistDraft(outgoing)
    }
    if new != nil { route = "chat" }
    draft = new.flatMap { drafts[$0] } ?? ""
    if let row = selectedChat { profileID = row.model }
    publishRun()
    publishRunIssue()
    messages = []
    turnOutcomes = []
    turnOutcomesError = nil
    turnOutcomesRequest = UUID()
    receiptRows = []
    receiptMore = false
    receiptError = ""
    selectedReceipt = nil
    receiptRequestID = UUID()
    grantRequestID = UUID()
    grantsLoading = false
    grantOlderCursor = nil
    loadMessages()
    reloadPendingAttachment()
    reloadReceipts()
    if let new { reloadGrants(chat: new) }
    if let new {
      restoreChatMetadata(new)
      readFollowups(new)
    }
    if let project = currentProject { reloadProjectReferences(project) }
  }

}
