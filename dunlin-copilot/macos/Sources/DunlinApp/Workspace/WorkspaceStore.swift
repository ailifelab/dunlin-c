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
  func authorizeAndSend() {
    guard canRecoverCredential, !selectedChatBusy else { return }
    if let failedTurn, failedTurn.chat == selected {
      run(input: nil, retry: failedTurn.run, expandContext: failedTurn.expandContext, allowCredentialInteraction: true)
    } else if let selected, let goal = chatRunIssues[selected]?.credentialGoal {
      run(input: nil, allowCredentialInteraction: true, goal: goal)
    } else {
      run(input: draft, allowCredentialInteraction: true)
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
  @Published private(set) var quittingChats = false
  @Published private var launchRestarts: [ChatRestart] = []
  private var restartsLoaded = false
  @Published private var providerLimits = ProviderQuotaLimits()
  private var quotaRefreshes: [String: UUID] = [:]

  var selectedQuotaLimit: QuotaRecovery? {
    guard let model = profiles.first(where: { $0.id == profileID }) else { return nil }
    return providerLimits.limit(model)
  }

  var hasCurrentQuotaOutcome: Bool {
    turnOutcomes.contains { $0.isRateLimit && $0.retryRun != nil && !$0.changedModel(profileID) }
  }

  private func saveLimits(_ updated: ProviderQuotaLimits) {
    guard updated != providerLimits else { return }
    providerLimits = updated
    do { try updated.save(directory) }
    catch { self.error = "无法保存本地额度记录，可手动重试。" }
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
    } catch { self.error = "无法保存自动恢复信息，请重新打开聊天后手动继续。" }
  }

  private func forgetRun(_ chat: String) {
    launchRestarts.removeAll { $0.chat == chat }
    do { try ChatRestart.clear(in: directory, chat: chat) }
    catch { self.error = "无法清除任务恢复标记，请检查工作空间权限。" }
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
      guard let current = selectedQuotaLimit else { return nil }
      wait.blocked = current.blocked
      wait.resetDates = current.resetDates
      wait.retryAfter = current.retryAfter
    }
    return wait
  }

  func pauseQuotaWait(_ outcome: AgentTurnOutcome) {
    guard let chat = selected, quotaWait(for: outcome) != nil else { return }
    forgetRun(chat)
  }

  private func enqueueQuota(_ ticket: ChatRestart) {
    do {
      try ticket.save(in: directory)
      launchRestarts.removeAll { $0.chat == ticket.chat }
      launchRestarts.append(ticket)
    } catch {
      forgetRun(ticket.chat)
      self.error = "无法保存额度复查时间，请手动继续。"
    }
  }

  private func waitForQuota(_ run: ChatRun, token: String, model: ModelProfile, previous: QuotaRecovery?) {
    guard let identity = currentIdentity?.id else { return }
    var wait = QuotaRecovery(route: QuotaRecovery.routeKey(model), checkAt: .now)
    wait.automatic = supportsQuotaRead(model)
    wait.retryAfter = run.retryAfter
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

  func switchLivePermissions(_ mode: String, for target: LivePermissionSelection) {
    guard let current = livePermissionSelection, current.chat == target.chat,
          current.epoch == target.epoch, current.run == target.run,
          let control = chatRuns[target.chat]?.livePermissions
    else { return }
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
    agentWorkflowActivity.removeAll()
  }
  func publishWorkflowStop(_ notice: String, chat: String) {
    var issue = chatRunIssues[chat] ?? ChatRunIssue()
    issue.message = notice
    chatRunIssues[chat] = issue
    if selected == chat { publishRunIssue() }
  }
  @Published var agentJobs: [AgentJob] = []
  var agentRequestID = UUID()
  var agentProgressReadAt = Date.distantPast
  @Published var agentHasOlderJobs = false
  @Published var agentQueueRunning = false
  var agentQueueProject = ""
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
      if terminating { localIndexWorker?.cancel(); cancelLocalQuery() }
    }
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
  @Published var mediaStatus = "准备通话"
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
  static let commandEnvironmentUnavailable = "命令执行环境不可用，命令未运行。请打开“设置 → 命令执行环境”查看状态和启用方式。"
  static let commandEnvironmentSignatureUnavailable = "本机命令组件签名校验失败，命令未运行。请打开“设置 → 命令执行环境”查看。"
  @Published var commandEnvironmentLoaded = false
  private(set) var activeCommandTemplatePath: String?
  @Published private(set) var commandTemplateNeedsRestart = false
  @Published private(set) var commandTemplateError = ""
  @Published private(set) var commandTemplate: URL?
  @Published var activity: [String] = []
  @Published private(set) var rateWait: ModelRateWait?
  @Published private var reportedUsage: [String: ReportedUsage] = [:]

  func usageReceipt(for model: ModelProfile) -> ReportedUsage? {
    guard let receipt = reportedUsage[model.id], receipt.matches(model) else { return nil }
    return receipt
  }
  @Published var projects: [ProjectRecord] = []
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
  @Published var generalPreferences = GeneralPreferences()
  @Published var notificationStatus = ""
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

  func showSettings(_ section: String, using openSettings: OpenSettingsAction) {
    settingsSection = section
    openSettings()
  }

  @Published var connectionStatus = ""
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
  @Published var identities: [DesktopIdentity] = []
  var identityCatalog: NativeIdentityReference?
  var identityEpoch: Int64 = 0 {
    didSet {
      if oldValue != identityEpoch {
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
        commandTemplateError = ""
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
    guard selectedChatBusy else { return "发送输入框中的消息。" }
    if let chat = selected, needsFollowupAcknowledgment(chat) { return "请先核对上次排队的回执；草稿已保留。" }
    if let chat = selected, followupSubmission(for: chat) != nil { return "正在保存待发消息，请等待排队回执。" }
    if selectedChatStopping { return "正在停止当前回合；草稿保留，停止后可重新发送。" }
    if attachmentInteraction || !attachmentsLoaded || attachmentQueueRevision == nil {
      return "正在核对待发附件，完成后可排队发送；输入框文字会保留。"
    }
    if draft.utf8.count > 65536 { return "待发消息超过 65536 字节，请缩短正文后排队发送。" }
    return "保存到当前聊天的发送队列；本轮结算后按顺序发送，不打断正在执行的操作。"
  }

  func steerMessage() {
    guard canSteerMessage, let chat = selected, let checkpoint = currentRunCheckpoint else { return }
    enqueueFollowup(chat, steerRun: checkpoint)
  }

  var followupsAwaitRecovery: Bool {
    guard let chat = selectedChat else { return false }
    return chat.active || ["budget_exhausted", "budget", "round_paused", "unknown"].contains(chat.lastStatus ?? "")
      || (failedTurn?.chat == chat.id && chatRunIssues[chat.id]?.settledFollowupFailure != true)
      || needsUnknownEffectReview
  }

  var followupPauseReason: String? {
    guard !selectedChatBusy, let chat = selectedChat else { return nil }
    if needsUnknownEffectReview { return "上一轮效果尚未确认，队列已保留。请先核对工具记录并恢复原回合，避免重复执行。" }
    if followupsAwaitRecovery {
      if ["budget_exhausted", "budget"].contains(chat.lastStatus ?? "") {
        return "上一轮因预算暂停，队列已保留。请先调整预算或继续原回合，再发送队列。"
      }
      if chat.lastStatus == "round_paused" { return "上一轮达到本段轮次上限，队列已保留。请先继续当前任务。" }
      return "上一轮尚待恢复，队列已保留。请先处理会话中的重试或恢复操作；已完成的工具不会重放。"
    }
    if let issue = chatRunIssues[chat.id]?.message, !issue.isEmpty {
      return issue + " 队列已保留，可继续发送队列。"
    }
    if chat.lastStatus == "cancelled" { return "上一轮已停止，队列已保留。仅在你点击继续发送队列后恢复发送。" }
    if ["failed", "timeout", "denied"].contains(chat.lastStatus ?? "") {
      return "上一轮未完成，队列已保留。核对已有结果后，可继续发送队列。"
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
    run(input: head.text, followup: ChatFollowupTarget(chat: chat, item: head))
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
    workspaceRequest(["op": "permissions.shell.get", "chat": chat], as: PersistentBashPreference.self) { reply in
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
    case "active_turn": return "当前回合尚未结束，不能更改持久 Bash。请先处理原回合，再重试。"
    case "persistent_shell_busy": return "持久 Bash 仍在使用，设置未保存。请等待本聊天的命令结束。"
    case "persistent_shell_unavailable": return "当前命令环境不支持持久 Bash，设置未保存。"
    case "chat_missing": return "聊天已变化，无法读取或保存持久 Bash 设置。"
    default: return "无法确认持久 Bash 设置，请核对已保存的状态后重试。"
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
      project.availability = chat.workspaceAvailability ?? "工作区状态尚未确认"
    }
    return project
  }
  let queue = DispatchQueue(label: "org.dunlin.desktop.runtime", qos: .utility)
  let agentMailQueue = DispatchQueue(label: "org.dunlin.desktop.agent-mail", qos: .userInitiated)
  let draftQueue = DispatchQueue(label: "org.dunlin.desktop.chat-drafts", qos: .userInitiated)
  var handle: NativeStoreReference?
  let configurationQueue = DispatchQueue(label: "org.dunlin.desktop.configuration", qos: .utility)
  var configurationWorker: NativeStoreReference?
  private var openingDesktop = false
  var inboundMCP: NativeMCPHost?
  var mcpReviewAlert: ToolApprovalPanel? {
    chatRuns.values.first(where: { $0.remoteTask != nil })?.approval
      ?? selected.flatMap { chatRuns[$0]?.approval }
  }
  var runMCPTaskID: String? { chatRuns.values.compactMap(\.remoteTask).first }
  var directory: URL
  private var commandTemplatePreference: URL {
    rootDirectory.appendingPathComponent("command-environment-path")
  }

  private nonisolated static func discoverCommandTemplate(default directory: URL, preference: URL) -> URL? {
    if let saved = try? String(contentsOf: preference, encoding: .utf8),
       saved.hasPrefix("/") {
      return URL(fileURLWithPath: saved, isDirectory: true)
    }
    // An interrupted install can leave a marker after losing the files needed by the guest cloner.
    let files = ["installed", "disk.img", "auxiliary.img", "hardware-model", "machine-identifier"]
    let complete = files.allSatisfy { name in
      let file = directory.appendingPathComponent(name)
      guard let values = try? file.resourceValues(forKeys: [
        .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey
      ]) else { return false }
      return values.isRegularFile == true && values.isSymbolicLink == false && (values.fileSize ?? 0) > 0
    }
    return complete ? directory : nil
  }

  func chooseCommandTemplate() {
    guard handle != nil else { return }
    let epoch = identityEpoch
    let panel = NSOpenPanel()
    panel.title = "选择已准备好的 macOS 虚拟机目录"
    panel.prompt = "使用此目录"
    panel.canChooseDirectories = true
    panel.canChooseFiles = false
    panel.directoryURL = commandTemplate?.deletingLastPathComponent()
    guard panel.runModal() == .OK, let directory = panel.url, identityEpoch == epoch else { return }
    let template = directory.resolvingSymlinksInPath()
    do {
      let marker = template.appendingPathComponent("installed")
      let values = try marker.resourceValues(forKeys: [.isRegularFileKey, .isSymbolicLinkKey])
      guard values.isRegularFile == true, values.isSymbolicLink != true else {
        commandTemplateError = "这个目录缺少 macOS 安装记录。请选择 Dunlin 安装器完成安装的目录。"
        return
      }
      try Data(template.path.utf8).write(to: commandTemplatePreference, options: .atomic)
      commandTemplate = template
      commandTemplateNeedsRestart = true
      commandTemplateError = ""
    } catch {
      commandTemplateError = "无法登记该目录。请确认 macOS 已安装完成，且应用可以写入本地设置。"
    }
  }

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
    openDesktop()
  }

  func retryWorkspaceLoad() {
    if handle == nil { openDesktop() } else { reload() }
  }

  private func openDesktop() {
    guard handle == nil, !openingDesktop else { return }
    do {
      try FileManager.default.createDirectory(
        at: rootDirectory, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
      try FileManager.default.setAttributes(
        [.posixPermissions: 0o700], ofItemAtPath: rootDirectory.path)
    } catch {
      workspaceStartupError = "无法准备本地工作空间：\(error.localizedDescription)"
      return
    }
    guard let pointer = dc_identity_open(rootDirectory.path) else {
      workspaceStartupError = "身份目录无法打开。请关闭正在使用同一目录的客户端，再重试。"
      return
    }
    let catalog = NativeIdentityReference(raw: pointer)
    guard let result = decode(
      dc_identity_request(catalog.raw, "{\"op\":\"list\"}"),
      as: WorkspaceReply<[DesktopIdentity]>.self
    ), result.ok, let rows = result.data else {
      workspaceStartupError = "无法读取本地身份列表，请检查后重试。"
      return
    }
    let selectedIdentities = rows.filter(\.selected)
    guard selectedIdentities.count == 1, let current = selectedIdentities.first else {
      workspaceStartupError = "无法确定当前本地身份，请检查后重试。"
      return
    }
    openingDesktop = true
    workspaceStartupError = nil
    let selectedDirectory = URL(fileURLWithPath: current.directory, isDirectory: true)
    let defaultTemplate = rootDirectory.appendingPathComponent("workspace-guest-template", isDirectory: true)
    let templatePreference = commandTemplatePreference
    let principal = current.id
    queue.async {
      let template = Self.discoverCommandTemplate(default: defaultTemplate, preference: templatePreference)
      var commandEnvironmentLoaded = false
      let h = dc_open(selectedDirectory.path).flatMap { raw -> NativeStoreReference? in
        guard dc_bind_identity(raw, principal) != 0 else {
          dc_close(raw)
          return nil
        }
        _ = dc_configure_platform_grants(raw, Bundle.main.bundleIdentifier ?? "org.dunlin.copilot")
        commandEnvironmentLoaded = template.map { dc_configure_workspace_guest(raw, $0.path) != 0 } ?? false
        configureMCPVault(raw)
        configureWebSearchVault(raw)
        return NativeStoreReference(raw: raw)
      }
      let templateOpened = commandEnvironmentLoaded
      let registry = h.flatMap { self.loadConfiguration($0) }
      let configurationWorker = h.flatMap { dc_open_agent_worker($0.raw) }.map { NativeStoreReference(raw: $0) }
      DispatchQueue.main.async {
        self.openingDesktop = false
        guard let h else {
          self.workspaceStartupError = "无法打开本地数据。请确认没有另一份 Dunlin C 正在运行。"
          return
        }
        self.directory = selectedDirectory
        self.identityEpoch = current.epoch
        self.identityCatalog = catalog
        self.identities = rows
        self.restoreDesktopSettings()
        self.commandTemplate = template
        self.activeCommandTemplatePath = template?.path
        self.commandTemplateNeedsRestart = false
        self.commandEnvironmentLoaded = templateOpened
        self.handle = h
        self.configurationWorker = configurationWorker
        if let registry {
          self.acceptConfiguration(registry)
        } else {
          self.error = "模型配置无法载入，原始设置保留。请先检查本地配置。"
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
    guard let data = try? Data(contentsOf: directory.appendingPathComponent("settings.json")),
      let saved = try? JSONDecoder().decode(DesktopSettings.self, from: data)
    else { return }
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
        guard !self.quittingChats, !self.terminating else { continue }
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
      let settings = DesktopSettings(
        profileID: profileID, theme: theme,
        showReasoning: showReasoning, context: contextPreferences,
        defaultProfileID: defaultProfileID, knowledge: knowledgePreferences,
        general: generalPreferences, media: mediaPreferences,settingsSection:settingsSection)
      let file = directory.appendingPathComponent("settings.json")
      try JSONEncoder().encode(settings).write(to: file, options: .atomic)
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
          self.error = "聊天目录暂时不可读，原数据保留。"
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
        self.error = "聊天记录暂时不可读，原始数据保留。请先核对恢复状态。"
        self.messageReadError = self.error
      }
    }
  }
  func newChat(workspace: String = "", modelOverride:String? = nil, completion:((String?) -> Void)? = nil) {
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
      error = "项目目录不可用，请在项目属性中重新关联。"
      return
    }
    creatingChat = true
    queue.async {
      let ok = dc_add_chat(h.raw, id, workspace.isEmpty ? "新聊天" : "项目聊天", workspace)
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
          if !saved { self.error = "聊天已创建，但默认模型未保存，请重新选择模型。" }
          completion?(saved ? id : nil)
        } else {
          self.error = "创建聊天失败"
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
    let changes = directory.appendingPathComponent("changes")
    queue.async {
      for id in ids {
        try? FileManager.default.removeItem(at: changes.appendingPathComponent(id + ".json"))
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

  func deleteReviewedChats(_ reviewed: [Chat], preserveMemories: Bool = false, completion: @escaping (Int) -> Void) {
    guard !workspaceTransitioning, !creatingChat, !attachmentInteraction, let h = handle
    else { completion(0); return }
    let epoch = identityEpoch
    let dataDirectory = directory
    let ids = Set(reviewed.map(\.id)).intersection(chats.map(\.id))
      .filter { chatRuns[$0] == nil }
    deletingChats = true
    queue.async {
      let removed = Set(ids.filter { dc_delete_chat_preserving_memories(h.raw, $0, preserveMemories ? 1 : 0) != 0 })
      for id in removed {
        try? FileManager.default.removeItem(at: dataDirectory.appendingPathComponent("changes").appendingPathComponent(id + ".json"))
      }
      DispatchQueue.main.async {
        self.deletingChats = false
        guard self.identityEpoch == epoch else { return }
        self.forgetDeletedChats(removed)
        self.reload()
        self.reloadProjects()
        self.reloadGrants()
        completion(removed.count)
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
          self.indexWarning = "本地索引整理未完成；原始聊天已保留，可在聊天检索设置中查看和重试。"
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
          self.searchFailure = rows == nil ? "本地索引暂不可用，请到检索设置检查整理状态。" : nil
        }
      }
    }
  }
  func send() {
    guard canSendMessage else { return }
    if selectedChatBusy, let chat = selected {
      enqueueFollowup(chat)
      return
    }
    if let chat = selected, let objective = GoalComposerRequest.objective(in: draft) {
      guard pendingAttachment == nil, queuedAttachments.isEmpty else {
        error = "请先移除待发附件，再使用 /goal。"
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
        self.error = "无法编辑这条消息，请刷新聊天或先结束未决回合。"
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
           expandContext:Bool = false, allowCredentialInteraction:Bool = false,
           goal: GoalContinuation? = nil, goalChat: String? = nil, scheduled: ScheduledWake? = nil,
           followup: ChatFollowupTarget? = nil, restart: ChatRestart? = nil) {
    let foreground = agent == nil && remote == nil && scheduled == nil
    guard !quittingChats, (foreground ? canNavigateChats : !busy), !switchingModel, !checkingConnection,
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
      error = "此回合使用不再支持的存档格式，请新建聊天；原记录可查看或删除。"
      return
    }
    if p.hasContextBudgetConflict {
      error = "模型上下文预算、输出预留或输入上限不匹配，请在模型设置中调整。"
      return
    }
    if scheduled == nil && reincludeSelections[id] != nil && p.contextRange == nil {
      error = "请先配置当前模型的上下文预算，以便核对所选原文能否放入请求。"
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
    let visibleGoal = goal != nil && selected == id && input == nil && route == "chat" && conversationPage == "chat"
    let livePermissions = foreground && retry == nil && (runRow?.active == false || followup != nil) &&
      (visibleGoal || (goal == nil && input != nil)) ? NativeLivePermissions() : nil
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
            run.runningTools.append(ActiveToolSummary(callID: text, summary: "正在执行工具…"))
          }
        } else if name == "tool.running_summary" {
          guard let tool = try? JSONDecoder().decode(ActiveToolSummary.self, from: Data(text.utf8)) else { return }
          run.runningTools.removeAll { $0.callID == tool.callID }
          run.runningTools.append(tool)
        } else if ActiveToolSummary.exitEvents.contains(name) {
          run.runningTools.removeAll { $0.callID == text }
          if let label = agentActivityLabel(for: name, payload: text) { run.activity.append(label) }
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
              let settle = run.cursor.apply(ticket)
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
      if let remote, remote.terminalReview {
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
      let decision = DispatchSemaphore(value:0)
      var answer:Int32 = 0
      var waitingForUser = false
      DispatchQueue.main.async {
        guard !box.isCancelled(), self.identityEpoch == runEpoch,
              let run = self.chatRuns[id], run.id == uiRun else { decision.signal(); return }
        self.reviewTool(tool, args, inventory: inventory, risk: risk, review: review, run: run, willPresent: {
          waitingForUser = true
          decision.signal()
        }) { value in answer=value;decision.signal() }
      }
      decision.wait()
      if waitingForUser {
        dc_approval_waiting_for_user()
        decision.wait()
      }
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
      restart == nil && isProject && remote == nil && goal == nil && scheduled == nil && followup == nil
      ? selectedProjectReferences.keys.sorted().map {
        ["path": $0, "sha256": selectedProjectReferences[$0]!]
      } : []
    let projectTurn = runRow.map { !$0.project.isEmpty } ?? false
    let ptcOnly = remote?.ptcOnly == true || (
      projectTurn && generalPreferences.projectPTCOnly && remote == nil && scheduled == nil && selfRunTools != "noTools")
    let autoInbox = generalPreferences.projectInboxAutoTurn && projectTurn && input != nil
      && agent == nil && retry == nil && remote == nil && goal == nil && scheduled == nil && !ptcOnly && followup == nil
    let sourceSelection = remote == nil && goal == nil && scheduled == nil && followup == nil ? reincludeSelections[id] : nil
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
            issue: ChatRunIssue(message: "无法建立本次工具调用的取消控制，尚未执行操作，请重试。"))
        }
        return
      }
      defer { _ = dc_set_approval_audit_provider(h.raw, nil) }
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
        : modelCredential(p, directory: credentialDirectory, allowInteraction: allowCredentialInteraction,
                          admittedTurn: admittedTurn)
      guard case .success(let secret) = credential else {
        if let remote { remote.service.finish(remote.task,state:"failed",text:"Native credential authorization required") }
        DispatchQueue.main.async {
          var issue: ChatRunIssue?
          if scheduled == nil, case .failure(let error) = credential {
            var failure = ChatRunIssue(message: error.localizedDescription)
            failure.turnCredentialIssue = admittedTurn != nil
            if admittedTurn != nil, case .missing = error {
              failure.message = "原回合的 API 密钥已不可用，未发送恢复请求。恢复原钥匙串条目后可继续本轮。"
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
      if remote?.terminalReview == true { settings["desktop_terminal_review"] = true }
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
      if budget != nil || p.knownInputLimit != nil {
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
        let renewalReference = allowCredentialInteraction && p.authentication == "kimi-account"
          ? p.keychainID : nil
        if let retry {
          return withAgentModelVault(authorizedKimiReference: renewalReference) { vault in
            dc_retry_chat_turn_with_vault(h.raw, id, json, retry, &observer, secret, &vault)
          }
        }
        if let goal {
          return withLocalEmbeddingVault(directory: credentialDirectory) { vault in
            dc_goal_continue_with_live_permissions(h.raw, id, json, goal.id, goal.revision,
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
          return withAgentModelVault(authorizedKimiReference: renewalReference) { vault in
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
        if run.restartOnQuit, result["status"] == "cancelled", let token = result["retryRun"] {
          self.rememberRun(run, token: token, exiting: true)
        } else if run.restartable, !run.callbacks.isCancelled(), result["status"] == "failed",
                  let token = result["retryRun"],
                  result["text"] == "model HTTP 429 (quota exhausted)" || result["text"] == "model HTTP 429 (rate limited)" {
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
              issue.message = "本次工具请求未获授权。已完成的操作保留，可在工具记录中查看。"
            case "Local project command helper failed code signature validation":
              issue.message = Self.commandEnvironmentSignatureUnavailable
            case "macOS workspace execution requires a configured Dunlin guest",
                 "macOS background commands require a configured Dunlin workspace guest":
              issue.message = Self.commandEnvironmentUnavailable
            case let reason?:
              issue.message = "工具调用被阻止。" + reason
            case nil:
              issue.message = "工具调用被阻止。可在工具记录中核对授权决定和执行结果。"
            }
          case "busy": issue.message = agentBusyMessage(result["text"])
          case "unknown":
            issue.unknownEffect = true
            issue.message = "执行结果尚未确认，请先核对工具记录，避免重复执行。"
          case "failed" where result["text"] == "model HTTP 429 (quota exhausted)":
            issue.message = "服务商报告额度已用尽或余额不足。请在模型面板核对额度后继续。"
          case "failed" where result["text"] == "model HTTP 429 (rate limited)":
            issue.message = "服务商暂时限流。已完成的工具结果已保存，可稍后继续本轮。"
          case "timeout": issue.message = "请求超时。已完成的操作保留，请查看工具记录。"
          case "budget" where outputLimit:
            issue.message = "模型达到本次输出上限，可以继续本轮。"
          case "budget" where result["text"] == "model context window exceeded":
            issue.message = "本轮内容超过服务端的模型上下文上限。已完成的操作保留，可在工具记录中查看。"
          case "round_paused": issue.message = "已达到本段模型轮次上限。可继续当前任务，已完成的工具结果会保留。"
          case "cancelled": issue.message = issue.compactionFailed ? "已取消整理，原始聊天保留。" : "本次请求已停止，聊天与已完成的操作保留。"
          default: issue.message = "请求未完成：" + (result["text"] ?? "请检查连接后重试")
          }
          if scheduled == nil && agent == nil && remote?.followupBasis == nil && followup == nil && !acceptedInput { self.restoreUnsentDraft(input, chat: id) }
        } else if remote?.followupBasis == nil && goal == nil && scheduled == nil && followup == nil {
          self.reincludeSelections.removeValue(forKey:id)
          if self.selected == id { self.selectedProjectReferences = [:] }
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
                issue: ChatRunIssue(message: "未能保存下一回合的工具权限，请核对聊天状态后继续。"))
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
              issue: ChatRunIssue(message: box.isCancelled() ? "本次请求已停止。"
                : "无法建立聊天执行连接，请重试。"))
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
          self.run(input: head.text, followup: ChatFollowupTarget(chat: chat, item: head))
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
            if valid() { self.turnOutcomesError = "未能提交镜像清单或修改意见，本次删除未获授权。" }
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
        alert.messageText = "允许删除清单中的 \(items.count) 个本机 Docker 镜像？"
        alert.informativeText = "仅本回合有效，每个完整 ID 最多一次。逐项检查标签和所有容器引用，跳过使用中的镜像。不强删，不清理其他镜像。"
        alert.accessoryView = DockerImageChecklist.preview(items)
        alert.addButton(withTitle: "允许清单中的 \(items.count) 项")
        alert.addButton(withTitle: "拒绝")
        alert.buttons[0].setAccessibilityIdentifier("approval.allowChecklist")
        alert.buttons[1].setAccessibilityIdentifier("approval.deny")
        presentChatReview(alert, run: run) { [self] result in
          guard valid(), result == .alertFirstButtonReturn else { finish(nil); return }
          let audit = ToolApprovalAudit(via: "manual", firstApprovedAt: Int64(Date().timeIntervalSince1970 * 1000),
            approvedBy: currentIdentity.map { $0.id + " · " + $0.name } ?? "local user")
          let rest = items.filter { $0.id != current.id }
          guard !rest.isEmpty else { finish(audit); return }
          let ids = rest.map(\.id).joined(separator: "\n")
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
      alert.window.title = "临时路径授权"
      alert.messageText = scope == "directory" ? "允许读写这个目录？" :
        (access == "read" ? "允许读取这个文件？" : "允许读写这个文件？")
      alert.informativeText = path + (scope == "directory" ? "\n范围：此目录及其内的文件。" : "\n范围：仅此文件。")
      alert.informativeText += "\n默认仅本次任务。也可允许到本应用中的这条聊天结束或撤销。"
      for (title, identifier) in [("仅本次任务", "approval.allowOnce"),
                                  ("拒绝", "approval.deny"),
                                  ("本会话有效", "approval.allowSession")] {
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
      alert.addButton(withTitle: "本回合内允许同类")
      alert.buttons.last?.setAccessibilityIdentifier("approval.allowTurnClass")
      alert.buttons.last?.isEnabled = scopedClass != nil
      alert.informativeText += "\n" + (scopedClass?.0.explanation ?? "此操作需要逐次批准。")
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
          if let review = self.chatRuns[chat]?.approval, review.window.title == "临时路径授权" { review.cancel() }
        } else {
          self.error = "无法撤销临时路径授权。"
        }
      }
    }
  }

  private func presentChatReview(_ alert: ToolApprovalPanel, run: ChatRun,
                                 completion: @escaping (NSApplication.ModalResponse) -> Void) {
    if let task = run.remoteTask { alert.informativeText += "\n来源：本机 MCP 任务 " + task }
    alert.informativeText += "\n聊天：" + run.title
    alert.window.setAccessibilityIdentifier("chat.approval." + run.chat)
    run.approval = alert
    // A foreground review is independent of the workspace window and other chats.
    let parent = run.foreground ? nil :
      NSApp.windows.first { $0.isVisible && !($0 is NSPanel) && $0.identifier?.rawValue.hasPrefix("workspace") == true }
        ?? NSApp.windows.first { $0.isVisible && !($0 is NSPanel) }
    alert.present(for: parent) { [weak run] response in
      run?.approval = nil
      completion(response)
    }
  }
  private func reviewPlan(_ arguments: String, run: ChatRun, willPresent: () -> Void,
                          completion: @escaping (Int32) -> Void) {
    guard let values = try? JSONSerialization.jsonObject(with: Data(arguments.utf8)) as? [String: Any],
          let plan = values["plan"] as? String else { completion(0); return }
    let reviewEpoch = identityEpoch
    let alert = ToolApprovalPanel()
    alert.window.title = "审核执行计划"
    alert.messageText = "审核执行计划"
    alert.informativeText = "执行计划中的工具操作仍按当前权限设置处理。"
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
    alert.addButton(withTitle: "批准计划")
    alert.addButton(withTitle: "继续规划")
    alert.addButton(withTitle: "关闭并结束本轮")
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
      feedback.setAccessibilityLabel("退回反馈（可选）")
      feedbackScroll.documentView = feedback
      let status = NSTextField(labelWithString: "")
      stack.addArrangedSubview(scroll)
      stack.addArrangedSubview(NSTextField(labelWithString: "退回反馈（可选）"))
      stack.addArrangedSubview(feedbackScroll)
      stack.addArrangedSubview(status)
      alert.accessoryView = stack
      alert.buttons[1].keyEquivalent = ""
      alert.validateResponse = { [weak self, weak run] response in
        guard response == .alertSecondButtonReturn, !feedback.string.isEmpty else { return true }
        guard feedback.string.utf8.count <= limit else {
          status.stringValue = "反馈须在 \(limit) 字节内。"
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
        status.stringValue = "无法提交反馈。请确认当前审核仍有效。"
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
      alert.messageText = "删除这个本机 Docker 镜像？"
      alert.informativeText = "当前无法显示批量清单。仅允许下方完整 ID 对应的镜像，执行前核对标签与全部容器引用。不强删，不清理其他镜像。"
    } else if removal {
      alert.messageText = "删除本机已停止的容器“" + (values?["name"] as? String ?? "") + "”？"
      alert.informativeText = "此操作可跨项目。容器可写层中的数据将丢失，镜像和卷会保留。仅批准下方这一个容器，执行前会核对完整 ID、名称和退出状态。"
    } else if hostCommand {
      alert.messageText = "允许在本机执行这条命令？"
      alert.informativeText = "签名代理将在命令沙箱外启动下方程序。请核对程序路径和参数，本次授权仅对这条命令有效。"
    } else if delegation {
      alert.messageText = "允许委派这个任务？"
      alert.informativeText = "子任务独立执行，当前回合等待结果。请核对本次任务、模型和上下文。"
    } else if remoteSSH {
      alert.messageText = "允许在已登记远程主机上执行命令？"
      alert.informativeText = "仅使用当前身份登记的目标与严格主机密钥校验。命令由远端 shell 解释，不经过本地 shell；请核对目标名称和完整命令。取消本地 SSH 不保证远端进程停止。"
    } else {
      alert.messageText = fileChange ? "允许修改这个文件？" : externalTool ? "允许调用这个外部工具？" : "允许执行这条命令？"
      alert.informativeText = fileChange ? "本次调用可能修改项目文件。" : externalTool ? "将调用已配置的外部工具服务器，请核对工具名称和本次参数。" : "本次调用可能读取或写入项目文件，并启动本地进程。"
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
    label("工具", heading: true)
    label(tool)
    if !delegation && !remoteSSH && !removal {
      label("工作目录", heading: true)
      label(hostCommand && workspace.isEmpty ? "当前聊天的默认工作目录" : workspace)
    }
    label(imageRemoval ? "请求的命令" : removal ? "目标容器" : fileChange ? "文件操作参数" : (externalTool || delegation) ? "调用参数" : "命令", heading: true)
    if externalTool && values?.isEmpty == true { label("无参数（空 JSON 对象）") }
    let scroll = ApprovalArgumentsView(tool: tool, arguments: arguments, width: 535, height: 230, review: review)
    stack.addArrangedSubview(scroll)
    scroll.widthAnchor.constraint(equalToConstant: 535).isActive = true
    scroll.heightAnchor.constraint(equalToConstant: 230).isActive = true
    if review != nil {
      alert.messageText = "允许执行这些待确认命令？"
      alert.informativeText = remoteSSH ? "请核对已登记的远程目标和待确认命令。" : "本次授权仅用于当前命令组。"
    } else if !removal && !hostCommand {
      label(remoteSSH ? "“仅允许这一次”只批准当前目标和本次命令。" : "“仅允许这一次”仅用于当前调用；“本回合内允许同类”的范围见上方说明。")
    }
    if !fileChange && !delegation && !remoteSSH && !removal { label("停止进程后，已写入的文件会保留。") }
    label("等待审批 · 未开始执行", heading: true)
    alert.accessoryView = stack
    alert.addButton(withTitle: "仅允许这一次")
    alert.addButton(withTitle: "拒绝")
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
      a.messageText = "重命名聊天"
      let field = NSTextField(string: chat.title)
      field.setAccessibilityIdentifier("chat.rename.input")
      field.frame = NSRect(x: 0, y: 0, width: 320, height: 26)
      a.accessoryView = field
      a.addButton(withTitle: "保存")
      a.addButton(withTitle: "取消")
      a.window.initialFirstResponder = field
      guard a.runModal() == .alertFirstButtonReturn, self.identityEpoch == epoch else { return }
      let title = field.stringValue
      self.queue.async {
        let ok = dc_rename_chat(h.raw, chat.id, title)
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else { return }
          if ok != 0 { self.reload() } else { self.error = "重命名失败" }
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
        configImportIssue = "配置文件最多 1 MiB。"
        return
      }
      let data = try Data(contentsOf: url)
      guard data.count <= 1_048_576, let source = String(data: data, encoding: .utf8) else {
        configImportIssue = "请选择有效 UTF-8 静态 JSON／YAML 配置。"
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
    connectionStatus = "正在检查…"
    let epoch = identityEpoch
    let credentialDirectory = directory
    queue.async {
      let credential = modelCredential(p,directory:credentialDirectory,allowInteraction:true)
      guard case .success(let secret) = credential else {
        DispatchQueue.main.async {
          if self.identityEpoch == epoch {
            self.checkingConnection = false
            self.connectionStatus = "未能读取模型凭据，未发送检查请求。"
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
          self.connectionStatus = "连接检查未返回有效结果"
          return
        }
        guard self.configRevision == revision, self.profiles.contains(p) else {
          self.connectionStatus = "配置已变化，请重新测试"
          return
        }
        if !result.ok {
          switch result.httpStatus ?? 0 {
          case 401, 403: self.connectionStatus = "认证未通过（HTTP \(result.httpStatus ?? 0)），请检查模型密钥。"
          case 429: self.connectionStatus = "服务正在限流，请稍后重试。"
          case 300...399: self.connectionStatus = "服务返回重定向，未转发密钥；请填写最终 API 地址。"
          default:
            self.connectionStatus =
              (result.httpStatus ?? 0) > 0 ? "服务返回 HTTP \(result.httpStatus ?? 0)" : "无法连接服务或配置已变化，请重新检查。"
          }
          return
        }
        self.connectionStatus =
          result.listKnown == true
          ? (result.modelFound == true ? "连接正常 · 已找到模型" : "连接正常 · 列表中未找到此模型 ID")
          : "HTTP 可达 · 模型目录格式未知，可保存后通过聊天验证。"
        if result.capabilitiesStored == true, let registry = result.registry {
          self.acceptConfiguration(registry)
          self.saveSettings()
          self.connectionStatus += "；已保存当前连接的能力观察。"
        } else if result.modelFound == true {
          self.connectionStatus += "；能力观察未保存：" + self.configurationError(result.capabilityError)
        }
      }
    }
  }

  @discardableResult
  func openChat(_ id: String, sequence: Int? = nil) -> Bool {
    guard canNavigateChats, pendingIdentitySwitch == nil, !terminating,
      !creatingChat, !switchingModel, !workspaceTransitioning, !attachmentInteraction else { return false }
    guard chats.contains(where: { $0.id == id }) else {
      error = "找不到这段聊天，请刷新列表后重试。原有来源记录仍保留。"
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
