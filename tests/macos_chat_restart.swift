import Foundation
import AppKit

@main struct ChatRestartFixture {
  @MainActor static func main() async throws {
    if CommandLine.arguments[1] == "timing" { checkQuotaTiming(); return }
    _ = NSApplication.shared
    let store = WorkspaceStore()
    let mode = CommandLine.arguments[1], chat = "goal-fixture"
    let refresh = mode == "refreshOK" || mode == "refreshFail"
    let autoQuota = refresh || ["depleted", "pauseWait", "restored"].contains(mode)
    if autoQuota {
      store.supportsQuotaRead = { _ in true }
      store.quotaReader = { _, _ in
        let percent = mode == "restored" || mode == "refreshOK" ? 82.0 : 0.0
        let reset = Int64(Date.now.timeIntervalSince1970) + (mode == "pauseWait" ? 600 : refresh ? 1200 : 4)
        return ProviderUsageSnapshot(balances: nil, windows: [
          .init(window: "5h", remainingPercent: percent, resetEpoch: reset),
          .init(window: "7d", remainingPercent: 45, resetEpoch: reset + 600)
        ], remainingTokens: nil)
      }
    }
    func wait(_ label: String, _ ready: () -> Bool) async {
      for _ in 0..<350 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(40))
      }
      print("FAIL", mode, label, store.error, store.turnOutcomes.map { $0.text })
      exit(2)
    }
    await wait("catalog") { store.configurationReady && store.chats.contains { $0.id == chat } }
    let previous = store.selected
    if previous != chat { precondition(store.openChat(chat)) }
    store.selectChat(from: previous, to: chat)
    if mode == "auto" || mode == "restored" {
      await wait("automatic continuation") { !store.busy && store.selectedChat?.lastStatus == "completed" }
    } else if refresh {
      await wait("retry available") { store.turnOutcomes.last.map(store.canRetryTurn) == true }
      let model = store.profiles.first { $0.id == store.profileID }!
      let before = store.selectedQuotaLimit!
      precondition(before.blocked.contains("5h") && before.resumeAfter! > .now)
      store.retryTurn(store.turnOutcomes.last!)
      await wait("refresh on either result") {
        !store.busy && store.usageReceipt(for: model)?.snapshot.windows?.first?.remainingPercent == (mode == "refreshOK" ? 82 : 0)
      }
      let persisted = ProviderQuotaLimits.load(store.directory).limit(model)
      precondition(persisted == store.selectedQuotaLimit)
      if mode == "refreshOK" {
        precondition(persisted == nil && store.selectedChat?.lastStatus == "completed")
      } else {
        precondition(persisted!.resumeAfter! > before.resumeAfter! && store.selectedChat?.lastStatus != "completed")
      }
    } else if mode == "manual" || mode == "refill" || mode == "switch" {
      await wait("saved result") { store.turnOutcomes.last.map(store.canRetryTurn) == true }
      let outcome = store.turnOutcomes.last!
      precondition(outcome.originalProfileID == store.profileID)
      precondition(mode == "manual" ? outcome.isPaused : outcome.isRateLimit)
      try await Task.sleep(for: .milliseconds(1300))
      precondition(!store.busy && store.selectedChat?.lastStatus != "completed")
      if mode == "switch" {
        store.previewModelSwitch(to: "alternate")
        await wait("preview") { store.modelSwitchPlan != nil }
        store.applyModelSwitch(store.modelSwitchPlan!)
        await wait("switched") {
          store.selectedChat?.model == "alternate" && store.turnOutcomes.last.map(store.canRetryTurn) == true
        }
        let saved = store.turnOutcomes.last!
        precondition(saved.changedModel(store.profileID))
        store.prepareOutcomeContinuation(saved)
        precondition(store.draft.contains("继续"))
        store.send()
      } else {
        store.retryTurn(outcome)
      }
      await wait("manual continuation") { !store.busy && store.selectedChat?.lastStatus == "completed" }
    } else {
      store.draft = "restart fixture"
      await wait("ready") { store.canSendMessage }
      store.send()
      if autoQuota {
        await wait("quota deadline") {
          guard let outcome = store.turnOutcomes.last, let wait = store.quotaWait(for: outcome) else { return false }
          return wait.blocked.contains("5h") && wait.checkAt > Date.now
        }
        if mode == "pauseWait" {
          store.pauseQuotaWait(store.turnOutcomes.last!)
          precondition(ChatRestart.read(in: store.directory, chat: chat) == nil)
        }
      } else if mode == "quota" {
        await wait("quota") { !store.busy && store.turnOutcomes.last?.isRateLimit == true }
      } else {
        await wait("committed request") {
          FileManager.default.fileExists(atPath: CommandLine.arguments[2]) &&
            ChatRestart.read(in: store.directory, chat: chat) != nil
        }
        if mode == "crash" { _exit(79) }
        if mode == "quit" { precondition(store.pauseChatsForQuit()) }
        else { store.stopChatRun(chat) }
        await wait("settled") { !store.busy }
        precondition((ChatRestart.read(in: store.directory, chat: chat)?.exiting == true) == (mode == "quit"))
      }
    }
    let issue: String? = await withCheckedContinuation { callback in
      store.preparePluginTermination { callback.resume(returning: $0) }
    }
    precondition(issue == nil, issue ?? "")
    print("PASS", mode)
  }
}

private func checkQuotaTiming() {
  typealias Snapshot = ProviderUsageSnapshot
  let now = Date(timeIntervalSince1970: 1800000000)
  var wait = QuotaRecovery(route: "fixture", checkAt: now)
  func snapshot(_ short: Double, _ week: Double, _ month: Double) -> Snapshot {
    Snapshot(balances: [.init(currency: "CNY", amount: "0", kind: "available")], windows: [
      .init(window: "5h", remainingPercent: short, resetEpoch: 1800000050),
      .init(window: "7d", remainingPercent: week, resetEpoch: 1800000080),
      .init(window: "month", remainingPercent: month, resetEpoch: 1800000120)
    ], remainingTokens: nil)
  }
  var shared = ModelProfile()
  shared.providerID = "account"
  var peer = shared
  peer.id = "another"
  peer.model = "another"
  var limits = ProviderQuotaLimits()
  var capped = wait
  _ = capped.observe(snapshot(0,0,42), now: now)
  limits.set(capped, for: shared)
  limits.expire(at: now.addingTimeInterval(50))
  precondition(limits.limit(peer)?.blocked == ["7d"])
  peer.credentialRevision = 1
  precondition(limits.limit(peer) == nil)
  peer.credentialRevision = nil
  peer.providerID = nil
  precondition(limits.limit(peer) == nil)
  limits.expire(at: now.addingTimeInterval(80))
  precondition(limits.limit(shared) == nil)
  print("PASS shared provider, credential isolation, separate reset deadlines")
  precondition(!wait.observe(snapshot(76.5,0,42), now: now))
  precondition(wait.limitTitle.contains("7 天") && !wait.limitTitle.contains("5 小时"))
  precondition(wait.checkAt.timeIntervalSince(now) == 80)
  let fiveOnly = Snapshot(balances:nil, windows:[.init(window:"5h", remainingPercent:95)], remainingTokens:nil)
  precondition(!wait.observe(fiveOnly, now: now.addingTimeInterval(50)) && wait.blocked.contains("7d"))
  precondition(!wait.observe(snapshot(70,60,50), now: now.addingTimeInterval(79)))
  precondition(wait.observe(snapshot(70,60,50), now: now.addingTimeInterval(80)))
  wait = QuotaRecovery(route:"fixture",checkAt:now)
  wait.needsPlanEvidence = true
  precondition(!wait.observe(fiveOnly, now: now))
  precondition(!wait.observe(fiveOnly, now: wait.checkAt))
  let fiveEmpty = Snapshot(balances:nil, windows:[.init(window:"5h",remainingPercent:0)],remainingTokens:nil)
  precondition(!wait.observe(fiveEmpty,now:now))
  precondition(!wait.observe(fiveOnly,now:wait.checkAt))
  wait.retryAfter = now.addingTimeInterval(500)
  precondition(!wait.observe(snapshot(70,0,50), now: now) && wait.checkAt == wait.retryAfter)
  precondition(!wait.observe(snapshot(70,60,50), now: now.addingTimeInterval(400)))
  precondition(wait.observe(snapshot(70,60,50), now: now.addingTimeInterval(500)))
  print("PASS 5h positive, weekly empty, early stale positive, missing weekly and Retry-After")
  wait = QuotaRecovery(route:"fixture",checkAt:now)
  precondition(!wait.observe(snapshot(0,0,0), now: now) && wait.checkAt.timeIntervalSince(now) == 50)
  precondition(!wait.observe(snapshot(70,0,0), now: wait.checkAt) && wait.checkAt.timeIntervalSince(now) == 80)
  precondition(!wait.observe(snapshot(70,60,0), now: wait.checkAt) && wait.checkAt.timeIntervalSince(now) == 120)
  precondition(!wait.observe(nil, now: wait.checkAt) && wait.lookupUnavailable)
  let partial = Snapshot(balances:nil, windows:[.init(window:"month", remainingPercent:50)], remainingTokens:nil)
  precondition(!wait.observe(partial, now: wait.checkAt) && wait.lookupUnavailable)
  precondition(wait.observe(snapshot(70,60,50), now: wait.checkAt))
  let timed = Snapshot(balances:nil, windows:[.init(window:"timed",remainingPercent:0,minutes:300,
    resetAt:"2027-01-15T08:01:00Z")], remainingTokens:nil)
  wait = QuotaRecovery(route:"fixture",checkAt:now)
  precondition(!wait.observe(timed,now:now) && wait.checkAt == timed.windows![0].resetDate)
  for kind in ["recharge","available"] {
    wait = QuotaRecovery(route:"fixture",checkAt:now)
    for amount in ["0","-0.2","0.001"] {
      let actual = wait.observe(Snapshot(balances:[.init(currency:"CNY",amount:amount,kind:kind)],
        windows:nil,remainingTokens:nil),now:wait.checkAt)
      precondition(actual == (amount == "0.001"))
    }
  }
  wait = QuotaRecovery(route:"fixture",checkAt:now)
  precondition(!wait.observe(snapshot(1,1,1),now:now) && wait.checkAt > now)
  print("PASS overlapping resets, unavailable and partial reads, optional wallet, balances and initial cooldown")
}
