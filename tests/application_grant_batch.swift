import Foundation
import CDesktop

private func tool(_ id: Int64, status: String = "issued_once", stage: String = "running",
                  outcome: String = "running", hash: String = "0123456789abcdef") -> StoredGrant {
  StoredGrant(id: id, chat: "owned-\(id)", tool: "shell", arguments: "{\"token\":\"must-not-render\"}",
    argsHash: hash, allowed: true, status: status, started: 100, decided: 100, ended: status == "expired" ? 101 : 0,
    waitMs: 0, origin: nil, execution: ToolGrantExecution(recordID: id, stage: stage, outcome: outcome, status: outcome))
}
private func platform(_ id: Int64, state: String = "active", generation: Int64 = 0) -> PlatformGrant {
  PlatformGrant(id: "lease-\(id)", chat: "owned", protocolName: "oauth-revocation", scope: "owned-account",
    state: state, started: 100, expires: 200, revoked: state == "revoked" ? 150 : 0, generation: generation, sequence: id)
}
private final class Fixture {
  var current = true
  var tools: [Int64: StoredGrant] = [:]
  var platforms: [String: PlatformGrant] = [:]
  var requests: [String] = []
  var scheduled: [ApplicationGrantBatchHost.ScheduledAction] = []
  var pendingRevokes: [(Bool) -> Void] = []
  var pendingToolReads: [() -> Void] = []
  var failReads = false
  var delayToolRead = false
  var toolPage: ((Int64) -> [StoredGrant])?
  var platformPage: ((Int64) -> PlatformGrantPage)?
  var malformedCursor = false
  var cancel: (Int64) -> Bool = { _ in true }
  var toolReads = 0

  func make() -> ApplicationGrantBatch {
    ApplicationGrantBatch(host: ApplicationGrantBatchHost(
      isCurrent: { self.current },
      tools: { before, exact, reply in
        self.toolReads += 1
        let deliver = {
          if self.failReads { reply(.failure(.init(message: "owned storage fault"))); return }
          if let exact { reply(.success(self.tools[exact.id].map { [$0] } ?? [])) }
          else if let page = self.toolPage { reply(.success(page(before))) }
          else { reply(.success(Array(self.tools.values.filter { before == 0 || $0.id < before }.sorted { $0.id > $1.id }.prefix(200)))) }
        }
        if self.delayToolRead { self.pendingToolReads.append(deliver) } else { deliver() }
      },
      platforms: { before, exact, reply in
        if self.failReads { reply(.failure(.init(message: "owned storage fault"))); return }
        if let exact { reply(.success(PlatformGrantPage(items: self.platforms[exact].map { [$0] } ?? [], nextCursor: nil))) }
        else if let page = self.platformPage { reply(.success(page(before))) }
        else {
          let all = self.platforms.values.filter { before == 0 || $0.sequence! < before }.sorted { $0.sequence! > $1.sequence! }
          let page = Array(all.prefix(200))
          reply(.success(PlatformGrantPage(items: page, nextCursor: self.malformedCursor ? 999 : all.count > 200 ? page.last?.sequence : nil)))
        }
      },
      cancel: { row in self.requests.append("tool:\(row.id)"); return self.cancel(row.id) },
      revoke: { row, reply in self.requests.append("platform:\(row.id)"); self.pendingRevokes.append(reply) },
      schedule: { self.scheduled.append($0) }
    ))
  }
  @MainActor func tick() { precondition(!scheduled.isEmpty); scheduled.removeFirst()() }
  @MainActor func drain(_ limit: Int = 1000) {
    var n = 0
    while !scheduled.isEmpty { precondition(n < limit, "unexpected unbounded polling"); tick(); n += 1 }
  }
}

@main @MainActor struct ApplicationGrantBatchChecks {
  static func main() {
    mainQueueDelivery()
    completeSnapshotAndCancel()
    invalidPages()
    actualCancellationAndSettlement()
    stopAndEndWait()
    staleOwnerAndStorage()
    platformReceipts()
    pendingAndUnknown()
    duplicateAndLateCallbacks()
    print("PASS actual production batch coordinator: complete401+401 snapshot, exact C ownership, settlement, stop, stale/late/error/unknown safety")
  }

  private static func mainQueueDelivery() {
    let start = DispatchTime.now()
    var delivered = false
    ApplicationGrantBatchHost.scheduleOnMain {
      MainActor.preconditionIsolated()
      dispatchPrecondition(condition: .onQueue(.main))
      precondition(!delivered)
      delivered = true
    }
    precondition(!delivered, "grant polling must not reenter the caller")
    let deadline = Date().addingTimeInterval(5)
    while !delivered && Date() < deadline {
      RunLoop.main.run(until: Date().addingTimeInterval(0.01))
    }
    precondition(delivered && DispatchTime.now().uptimeNanoseconds - start.uptimeNanoseconds >= 150_000_000)
    print("PASS delayed grant callback on main actor and main queue")
  }

  private static func completeSnapshotAndCancel() {
    let f = Fixture()
    for id in 1...401 { f.tools[Int64(id)] = tool(Int64(id)); let p = platform(Int64(id)); f.platforms[p.id] = p }
    let b = f.make(); b.prepare(); b.prepare(); f.drain()
    precondition(b.phase == .review && b.targets.count == 802 && Set(b.targets.map(\.id)).count == 802)
    precondition(f.toolReads == 3 && f.requests.isEmpty)
    precondition(!b.targets.map(\.detail).joined().contains("must-not-render"))
    b.invalidate(); b.confirm(); f.drain(); precondition(f.requests.isEmpty)
    let bad = Fixture(); let p = platform(1); bad.platforms[p.id] = p; bad.malformedCursor = true
    let invalid = bad.make(); invalid.prepare(); precondition(invalid.phase == .failed && bad.requests.isEmpty)
  }

  private static func invalidPages() {
    for ids: [Int64] in [[0], [-1], [1, 1], [2, 3], [201], [202]] {
      let f = Fixture()
      f.toolPage = { before in
        (before == 0 ? Array((Int64(201)...400).reversed()) : ids).map { tool($0) }
      }
      let b = f.make(); b.prepare(); f.drain(); b.confirm()
      precondition(b.phase == .failed && f.requests.isEmpty && f.toolReads == 2)
    }
    let f = Fixture()
    f.platformPage = { before in
      let row = PlatformGrant(id: "same", chat: "owned", protocolName: "oauth-revocation", scope: "owned-account",
        state: "active", started: 100, expires: 200, revoked: 0, generation: 0, sequence: before == 0 ? 2 : 1)
      return PlatformGrantPage(items: [row], nextCursor: before == 0 ? 2 : nil)
    }
    let b = f.make(); b.prepare(); f.drain(); b.confirm()
    precondition(b.phase == .failed && f.requests.isEmpty)
    precondition(b.summary == "已结算 0 / 1 项 · 待核对 0 项 · 未执行 0 项")
    print("PASS invalid tool order, repeated boundary, duplicate platform ID with descending sequence")
  }

  private static func actualCancellationAndSettlement() {
    let f = Fixture(); f.tools = [2: tool(2), 1: tool(1)]
    let one = NativeGrantCancellation(), two = NativeGrantCancellation(), unrelated = NativeGrantCancellation()
    let a = dl_grant_cancellation_begin(one.raw, 2)!, c = dl_grant_cancellation_begin(two.raw, 1)!
    let u = dl_grant_cancellation_begin(unrelated.raw, 99)!
    defer { dl_grant_cancellation_end(a); dl_grant_cancellation_end(c); dl_grant_cancellation_end(u) }
    var wakes = 0
    let owners = [one, two].map { GrantCancellationOwner(control: $0, cancel: { wakes += 1 }) }
    f.cancel = { id in owners.contains { $0.request(id) } }
    let b = f.make(); b.prepare(); precondition(b.phase == .review); b.confirm()
    precondition(f.requests == ["tool:2"] && b.results.isEmpty && wakes == 1)
    f.tick(); precondition(f.requests == ["tool:2"] && b.results.isEmpty)
    f.tools[2] = tool(2, status: "expired", stage: "returned", outcome: "settling")
    f.tick(); precondition(b.results.isEmpty)
    f.tools[2] = tool(2, status: "expired", stage: "committed", outcome: "completed")
    f.tick(); precondition(b.results.count == 1 && f.requests == ["tool:2"])
    f.tick(); precondition(f.requests == ["tool:2", "tool:1"] && wakes == 2)
    f.tools[1] = tool(1, status: "expired", stage: "unknown", outcome: "unknown")
    f.drain(); precondition(b.phase == .done && b.results.count == 2 && b.results.last?.disposition == .needsReview)
    precondition(dl_grant_cancellation_requested(unrelated.raw) == 0)
  }

  private static func stopAndEndWait() {
    let f = Fixture(); f.tools = [2: tool(2), 1: tool(1)]
    let b = f.make(); b.prepare(); b.confirm(); b.stopRemaining()
    precondition(b.phase == .running && b.results.isEmpty)
    f.tools[2] = tool(2, status: "expired", stage: "committed", outcome: "cancelled")
    f.drain(); precondition(f.requests == ["tool:2"] && b.results.map(\.disposition) == [.settled, .skipped])
    let g = Fixture(); g.tools = [2: tool(2), 1: tool(1)]
    let waiting = g.make(); waiting.prepare(); waiting.confirm(); waiting.stopRemaining(); waiting.endWaiting()
    precondition(waiting.phase == .done && waiting.results.map(\.disposition) == [.needsReview, .skipped])
    g.tools[2] = tool(2, status: "expired", stage: "committed", outcome: "completed")
    g.drain(); precondition(g.requests == ["tool:2"] && waiting.results.count == 2)
  }

  private static func staleOwnerAndStorage() {
    let f = Fixture(); f.tools[1] = tool(1)
    let b = f.make(); b.prepare(); f.tools[1] = tool(1, hash: "different"); b.confirm(); f.drain()
    precondition(f.requests.isEmpty && b.results.first?.disposition == .needsReview)
    let old = NativeGrantCancellation(), replacement = NativeGrantCancellation()
    let expired = dl_grant_cancellation_begin(old.raw, 1)!
    let g = Fixture(); g.tools[1] = tool(1); g.cancel = { old.request($0) }
    let original = g.make(); original.prepare(); dl_grant_cancellation_end(expired)
    let fresh = dl_grant_cancellation_begin(replacement.raw, 1)!; defer { dl_grant_cancellation_end(fresh) }
    original.confirm(); g.drain()
    precondition(original.results.first?.disposition == .needsReview && dl_grant_cancellation_requested(replacement.raw) == 0)
    let h = Fixture(); h.tools = [2: tool(2), 1: tool(1)]
    let failure = h.make(); failure.prepare(); h.failReads = true; failure.confirm(); h.drain()
    precondition(h.requests.isEmpty && failure.phase == .done && failure.results.map(\.disposition) == [.needsReview, .skipped])
  }

  private static func platformReceipts() {
    let f = Fixture(); for id in 1...3 { let p = platform(Int64(id)); f.platforms[p.id] = p }
    let b = f.make(); b.prepare(); b.confirm()
    precondition(f.requests == ["platform:lease-3"] && b.results.isEmpty)
    f.platforms["lease-3"] = platform(3, state: "revoking", generation: 1)
    let callback = f.pendingRevokes.removeFirst(); callback(true); callback(true)
    precondition(b.results.isEmpty); f.tick(); precondition(f.requests.count == 1)
    f.platforms["lease-3"] = platform(3, state: "needs_user", generation: 1)
    f.tick(); precondition(b.results.first?.disposition == .needsReview)
    f.tick(); precondition(f.requests == ["platform:lease-3", "platform:lease-2"])
    f.platforms["lease-2"] = platform(2, state: "unknown", generation: 1)
    f.pendingRevokes.removeFirst()(false); f.tick()
    precondition(f.requests.last == "platform:lease-1")
    f.platforms["lease-1"] = platform(1, state: "revoked", generation: 1)
    f.pendingRevokes.removeFirst()(true); f.drain()
    precondition(b.phase == .done && b.results.map(\.disposition) == [.needsReview, .needsReview, .settled])
    precondition(f.requests.count == 3)
    precondition(b.results[0].retryable && !b.results[1].retryable)
    // An older result is recoverable by its exact ID, independent of list caps.
    let recovery = b.recovery(for: b.results[0].target)
    precondition(recovery.scopedRecovery && recovery.phase == .review && recovery.targets.count == 1 && f.requests.count == 3)
    recovery.confirm(); precondition(f.requests.last == "platform:lease-3" && f.requests.count == 4)
    f.platforms["lease-3"] = platform(3, state: "revoked", generation: 2)
    f.pendingRevokes.removeFirst()(true); f.drain()
    precondition(recovery.phase == .done && recovery.results.count == 1 && recovery.results[0].disposition == .settled)
    precondition(b.results.count == 3)
    precondition(b.results.map(\.disposition) == [.settled, .needsReview, .settled] && !b.results[0].retryable)
    guard case .platform(let latest) = b.results[0].target else { preconditionFailure("授权类型改变") }
    precondition(latest.generation == 2 && latest.state == "revoked")
    let unknownRecovery = b.recovery(for: b.results[1].target)
    precondition(unknownRecovery.phase == .failed && f.requests.count == 4)

    // 结束等待或读取失败都没有确认撤销结果，上层不能继续提供此前版本的重试入口。
    for interrupted in [true, false] {
      let h = Fixture()
      h.platforms["lease-7"] = platform(7)
      let parent = h.make(); parent.prepare(); parent.confirm()
      h.platforms["lease-7"] = platform(7, state: "retry", generation: 1)
      h.pendingRevokes.removeFirst()(false); h.drain()
      let target = parent.results[0].target
      h.platforms["lease-7"] = platform(7, state: "retry", generation: 2)
      precondition(parent.recovery(for: target).phase == .failed && h.requests.count == 1)
      h.platforms["lease-7"] = platform(7, state: "retry", generation: 1)
      let child = parent.recovery(for: target)
      precondition(child.phase == .review)
      child.confirm()
      if interrupted { child.stopRemaining(); child.endWaiting() } else { h.failReads = true }
      let delivery = h.pendingRevokes.removeFirst()
      delivery(false); delivery(true); h.drain()
      h.failReads = false
      precondition(child.phase == .done && parent.results.count == 1 && h.requests.count == 2)
      precondition(!parent.results[0].retryable && parent.results[0].disposition == .needsReview)
      precondition(parent.results[0].message == child.results[0].message)
      precondition(parent.recovery(for: target).phase == .failed && h.requests.count == 2)
    }
    print("PASS 同步最新撤销回执，过期、结束等待、读取失败及重复回调均不重放")
  }

  private static func pendingAndUnknown() {
    let f = Fixture(); let p = platform(2, state: "revoking", generation: 1), q = platform(1, state: "unknown", generation: 1)
    f.platforms = [p.id: p, q.id: q]
    let b = f.make(); b.prepare(); b.confirm(); precondition(f.requests.isEmpty)
    f.platforms[p.id] = platform(2, state: "revoked", generation: 1); f.drain()
    precondition(f.requests.isEmpty && b.phase == .done && b.results.map(\.disposition) == [.settled, .needsReview])
    let g = Fixture(); let a = platform(1); g.platforms[a.id] = a
    let changed = g.make(); changed.prepare(); g.platforms[a.id] = platform(1, generation: 4); changed.confirm(); g.drain()
    precondition(g.requests.isEmpty && changed.results.first?.disposition == .needsReview)
  }

  private static func duplicateAndLateCallbacks() {
    let f = Fixture(); f.tools[1] = tool(1); let b = f.make(); b.prepare()
    f.delayToolRead = true; b.confirm(); let pending = f.pendingToolReads.removeFirst()
    pending(); pending(); precondition(f.requests == ["tool:1"])
    b.invalidate(); f.current = false; f.drain()
    precondition(f.requests.count == 1 && b.results.isEmpty)
    let g = Fixture(); g.tools[1] = tool(1); let cancelled = g.make(); g.delayToolRead = true; cancelled.prepare()
    cancelled.invalidate(); g.pendingToolReads.removeFirst()(); precondition(cancelled.targets.isEmpty && g.requests.isEmpty)
  }
}
