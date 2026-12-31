import CDesktop
import Foundation
import Combine

struct PlatformGrantPage: Decodable {
  let items: [PlatformGrant]
  let nextCursor: Int64?
}

struct GrantBatchError: Error {
  let message: String
}

// Presentation orchestration only. The injected C-backed host owns permissions,
// exact-call cancellation and durable effect settlement. Call on the main queue.
struct ApplicationGrantBatchHost {
  var isCurrent: () -> Bool
  var tools: (Int64, StoredGrant?, @escaping (Result<[StoredGrant], GrantBatchError>) -> Void) -> Void
  var platforms: (Int64, String?, @escaping (Result<PlatformGrantPage, GrantBatchError>) -> Void) -> Void
  var cancel: (StoredGrant) -> Bool
  var revoke: (PlatformGrant, @escaping (Bool) -> Void) -> Void
  typealias ScheduledAction = @MainActor @Sendable () -> Void
  var schedule: (@escaping ScheduledAction) -> Void

  static func scheduleOnMain(_ callback: @escaping ScheduledAction) {
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.15, execute: callback)
  }
}

enum ApplicationGrantTarget: Identifiable {
  case tool(StoredGrant)
  case platform(PlatformGrant)

  var id: String {
    switch self { case .tool(let row): return "tool:\(row.id)"; case .platform(let row): return "platform:\(row.id)" }
  }
  var title: String {
    switch self {
    case .tool(let row): return row.tool
    case .platform(let row): return row.protocolName == "oauth-revocation" ? row.scope
      : row.id.hasSuffix("-speech") ? appText("application_grant_batch.local_voice_recognition_6f46260ad") : row.id.hasSuffix("-camera") ? appText("application_grant_batch.camera_fac308fba") : appText("application_grant_batch.microphone_714cac30e")
    }
  }
  var chat: String {
    switch self { case .tool(let row): return row.chat; case .platform(let row): return row.chat }
  }
  var detail: String {
    switch self {
    case .tool(let row): return appText("application_grant_batch.tool_call_parameter_version_78ddeeb1b", "\(row.id)", "\(row.argsHash.prefix(8))")
    case .platform(let row): return appText("application_grant_batch.version_aad060ebc", "\(row.protocolName)", "\(row.id)", "\(row.generation.map(String.init) ?? appText("application_grant_batch.unrecorded_7450cc5b1"))")
    }
  }
}

struct ApplicationGrantBatchResult: Identifiable {
  enum Disposition { case settled, needsReview, skipped }
  let target: ApplicationGrantTarget
  let disposition: Disposition
  let message: String
  var retryable = false
  var id: String { target.id }
}

final class ApplicationGrantBatch: ObservableObject, Identifiable {
  let id = UUID()
  enum Phase: Hashable { case preparing, review, running, done, failed }
  @Published private(set) var phase: Phase = .preparing
  @Published private(set) var targets: [ApplicationGrantTarget] = []
  @Published private(set) var results: [ApplicationGrantBatchResult] = []
  @Published private(set) var current: ApplicationGrantTarget?
  @Published private(set) var stopped = false
  @Published private(set) var issue = ""
  private(set) var scopedRecovery = false
  private let host: ApplicationGrantBatchHost
  private var token = UUID()
  private var toolCursor: Int64 = 0
  private var platformIDs = Set<String>()
  private var index = 0
  private var alive = true
  private var preparing = false
  private var pending: UUID?
  private weak var parentBatch: ApplicationGrantBatch?

  init(host: ApplicationGrantBatchHost) { self.host = host }

  func recovery(for target: ApplicationGrantTarget) -> ApplicationGrantBatch {
    let next = ApplicationGrantBatch(host: host)
    next.scopedRecovery = true
    next.preparing = true
    guard phase == .done, valid(token), case .platform(let original) = target,
      let prior = results.first(where: { $0.id == target.id }), prior.retryable,
      case .platform(let recorded) = prior.target, Self.samePlatform(original, recorded),
      recorded.generation == original.generation, recorded.state == original.state else {
      next.fail(appText("application_grant_batch.return_authorization_record_655945839")); return next
    }
    next.parentBatch = self
    next.read(host.platforms, 0, original.id) { next, page in
      guard page.items.count == 1, let row = page.items.first, Self.samePlatform(original, row),
            ["retry", "needs_user"].contains(row.state), row.state == original.state,
            row.generation != nil, row.generation == original.generation else {
        next.fail(appText("application_grant_batch.authorization_changed_a43e89e38")); return
      }
      next.targets = [.platform(row)]
      next.phase = .review
    }
    return next
  }

  var summary: String {
    let settled = results.lazy.filter { $0.disposition == .settled }.count
    let review = results.lazy.filter { $0.disposition == .needsReview }.count
    let skipped = results.lazy.filter { $0.disposition == .skipped }.count
    return appText("application_grant_batch.closed_unreconciled_unexecuted_a0da99578", "\(settled)", "\(targets.count)", "\(review)", "\(skipped)")
  }

  func prepare() {
    guard phase == .preparing, !preparing, alive, host.isCurrent() else { return }
    preparing = true
    readTools(token: token)
  }

  // Only an explicit confirm dispatches effects; preparation is read-only.
  func confirm() {
    guard phase == .review, !targets.isEmpty, valid(token) else { return }
    phase = .running
    advance(token)
  }

  func stopRemaining() {
    guard phase == .running else { return }
    stopped = true
  }

  // Ends UI observation, not the in-flight C operation. No synthetic C receipt.
  func endWaiting() {
    guard phase == .running, stopped else { return }
    if let current {
      record(.init(target: current, disposition: .needsReview,
        message: appText("application_grant_batch.completed_pending_results_a8c3f3bc6")))
      index += 1
    }
    token = UUID()
    finishSkipped(appText("application_grant_batch.skipped_no_further_actions_taken_9faf02c1b"))
  }

  func invalidate() { alive = false; stopped = true; token = UUID() }

  private func valid(_ id: UUID) -> Bool { alive && token == id && host.isCurrent() }
  private func beginRead() -> UUID { let request = UUID(); pending = request; return request }
  private func accept(_ request: UUID, token id: UUID) -> Bool {
    guard valid(id), pending == request else { return false }
    pending = nil
    return true
  }

  // One main-queue delivery gate for both host readers. Do not retain the batch
  // while waiting, or treat a failed read during execution as an empty page.
  private func read<Key, Page>(
    _ fetch: (Int64, Key?, @escaping (Result<Page, GrantBatchError>) -> Void) -> Void,
    _ before: Int64, _ key: Key?, _ consume: @escaping (ApplicationGrantBatch, Page) -> Void
  ) {
    let id = token, request = beginRead(), preparingList = phase == .preparing
    fetch(before, key) { [weak self] reply in
      guard let self, self.accept(request, token: id) else { return }
      switch reply {
      case .success(let page): consume(self, page)
      case .failure(let error):
        if preparingList { self.fail(error.message) }
        else { self.storageFailure(error.message) }
      }
    }
  }

  private func fail(_ message: String) { issue = message; phase = .failed; token = UUID() }

  private func readTools(token id: UUID) {
    guard valid(id) else { return }
    read(host.tools, toolCursor, nil) { batch, rows in
      for row in rows {
        guard dl_grant_page_advance(&batch.toolCursor, row.id) != 0 else {
          batch.fail(appText("application_grant_batch.re_preparate_list_1e89f0056")); return
        }
        if grantIsActive(row.status) { batch.targets.append(.tool(row)) }
      }
      if rows.count == 200 {
        batch.host.schedule { [weak batch] in batch?.readTools(token: id) }
      } else { batch.readPlatforms(before: 0, token: id) }
    }
  }

  private func readPlatforms(before: Int64, token id: UUID) {
    guard valid(id) else { return }
    read(host.platforms, before, nil) { batch, page in
      var previous = before
      for row in page.items {
        guard let sequence = row.sequence, dl_grant_page_advance(&previous, sequence) != 0,
              batch.platformIDs.insert(row.id).inserted else {
          batch.fail(appText("application_grant_batch.system_account_break_ef96953f2")); return
        }
        if row.state != "revoked" { batch.targets.append(.platform(row)) }
      }
      if let cursor = page.nextCursor {
        guard !page.items.isEmpty, cursor == previous else {
          batch.fail(appText("application_grant_batch.system_account_authorization_df807f051")); return
        }
        batch.host.schedule { [weak batch] in batch?.readPlatforms(before: cursor, token: id) }
      } else { batch.phase = .review }
    }
  }

  private func advance(_ id: UUID) {
    guard valid(id), phase == .running else { return }
    if stopped { finishSkipped(appText("application_grant_batch.skipped_no_further_actions_taken_9faf02c1b")); return }
    guard index < targets.count else { current = nil; phase = .done; return }
    let target = targets[index]
    current = target
    switch target {
    case .tool(let row): readTool(row, token: id, requested: false)
    case .platform(let row): readPlatform(row, token: id, expectedGeneration: nil)
    }
  }

  private static func sameTool(_ lhs: StoredGrant, _ rhs: StoredGrant) -> Bool {
    lhs.id == rhs.id && lhs.chat == rhs.chat && lhs.tool == rhs.tool && lhs.argsHash == rhs.argsHash
      && lhs.started == rhs.started
      && (lhs.execution?.recordID == nil || lhs.execution?.recordID == rhs.execution?.recordID)
  }

  private func readTool(_ original: StoredGrant, token id: UUID, requested: Bool) {
    guard valid(id) else { return }
    read(host.tools, 0, original) { batch, rows in
      guard rows.count == 1, let row = rows.first, Self.sameTool(original, row) else {
        batch.finish(.needsReview, appText("application_grant_batch.records_changed_5f93e054e"), token: id); return
      }
      if !grantIsActive(row.status) {
        if ["proposed", "validating", "awaiting", "running", "returned"].contains(row.execution?.stage ?? "") {
          batch.host.schedule { [weak batch] in batch?.readTool(original, token: id, requested: true) }
        } else {
          let uncertain = ["unknown", "interrupted", "unconfirmed", "unrecorded"].contains(row.execution?.status ?? "unrecorded")
          batch.finish(uncertain ? .needsReview : .settled,
            uncertain ? appText("application_grant_batch.authorization_longer_8c7b24b9d") : appText("application_grant_batch.authorization_longer_35b1e5565", "\(row.execution?.label ?? appText("application_grant_batch.status_implementation_recorded_a5ce67a7a"))"), token: id)
        }
        return
      }
      if !requested {
        guard !batch.stopped else { batch.finishSkipped(appText("application_grant_batch.skipped_no_further_actions_taken_9faf02c1b")); return }
        guard batch.host.cancel(row) else {
          batch.finish(.needsReview, appText("application_grant_batch.original_implementer_closed_900bdc8c7"), token: id); return
        }
      }
      batch.host.schedule { [weak batch] in batch?.readTool(original, token: id, requested: true) }
    }
  }

  private static func samePlatform(_ lhs: PlatformGrant, _ rhs: PlatformGrant) -> Bool {
    lhs.id == rhs.id && lhs.chat == rhs.chat && lhs.protocolName == rhs.protocolName && lhs.scope == rhs.scope
      && lhs.started == rhs.started && lhs.expires == rhs.expires && lhs.sequence == rhs.sequence
  }

  private func readPlatform(_ original: PlatformGrant, token id: UUID, expectedGeneration: Int64?) {
    guard valid(id) else { return }
    read(host.platforms, 0, original.id) { batch, page in
      guard page.items.count == 1, let row = page.items.first, Self.samePlatform(original, row),
            let generation = row.generation, generation >= 0 else {
        batch.finish(.needsReview, appText("application_grant_batch.records_changed_019336837"), token: id); return
      }
      if let expectedGeneration {
        guard generation == expectedGeneration else {
          batch.finish(.needsReview, appText("application_grant_batch.withdrawal_version_changed_02ff93d9c"), token: id); return
        }
        if row.state == "revoking" {
          batch.host.schedule { [weak batch] in batch?.readPlatform(original, token: id, expectedGeneration: generation) }
        } else { batch.finishPlatform(row, token: id) }
        return
      }
      guard row.generation == original.generation else {
        batch.finish(.needsReview, appText("application_grant_batch.authorization_changed_after_c78b68a39"), token: id); return
      }
      if row.state == "revoked" { batch.finishPlatform(row, token: id); return }
      if row.state == "unknown" {
        batch.finish(.needsReview, appText("application_grant_batch.result_revocation_a3cc1f80a"), token: id); return
      }
      if row.state == "revoking" {
        batch.host.schedule { [weak batch] in batch?.readPlatform(original, token: id, expectedGeneration: generation) }
        return
      }
      guard !batch.stopped else { batch.finishSkipped(appText("application_grant_batch.skipped_no_further_actions_taken_9faf02c1b")); return }
      guard generation < Int64.max else {
        batch.finish(.needsReview, appText("application_grant_batch.revoking_version_invalid_767510a8a"), token: id); return
      }
      let revokeRequest = batch.beginRead()
      batch.host.revoke(row) { [weak batch] ok in
        guard let batch, batch.accept(revokeRequest, token: id) else { return }
        // Even an error may follow a durable revocation intent. Always re-read;
        // never replay based on the transport callback or a truncated list.
        batch.readPlatformAfterRequest(original, token: id, generation: generation, replyOK: ok)
      }
    }
  }

  private func readPlatformAfterRequest(_ original: PlatformGrant, token id: UUID, generation: Int64, replyOK: Bool) {
    guard valid(id) else { return }
    read(host.platforms, 0, original.id) { batch, page in
      guard page.items.count == 1, let row = page.items.first, Self.samePlatform(original, row),
            row.generation == generation + 1 else {
        batch.finish(.needsReview, replyOK ? appText("application_grant_batch.result_revocation_32ab932dd")
          : appText("application_grant_batch.unreconfirmed_terminate_call_f559b39fb"), token: id); return
      }
      if row.state == "revoking" {
        batch.host.schedule { [weak batch] in batch?.readPlatform(original, token: id, expectedGeneration: generation + 1) }
      } else { batch.finishPlatform(row, token: id) }
    }
  }

  private func finishPlatform(_ row: PlatformGrant, token id: UUID) {
    // 核对通过后保留实际结算版本，后续确认只能针对这份回执。
    guard valid(id), case .platform(let prior) = current, Self.samePlatform(prior, row) else { return }
    current = .platform(row)
    let message: String
    switch row.state {
    case "revoked": message = row.protocolName == "oauth-revocation" ? appText("application_grant_batch.provider_confirmed_7588e3741") : appText("application_grant_batch.system_permission_reset_comman_de8a4a252")
    case "needs_user": message = appText("application_grant_batch.local_authorizations_disabled__a2effcd57")
    case "retry": message = appText("application_grant_batch.local_authorization_disabled_f22911468")
    default: message = appText("application_grant_batch.local_authorization_disabled_w_20fceafd9")
    }
    finish(row.state == "revoked" ? .settled : .needsReview, message, token: id,
           retryable: ["retry", "needs_user"].contains(row.state))
  }

  private func finish(_ disposition: ApplicationGrantBatchResult.Disposition, _ message: String, token id: UUID,
                      retryable: Bool = false) {
    guard valid(id), let current else { return }
    let receipt = ApplicationGrantBatchResult(target: current, disposition: disposition, message: message, retryable: retryable)
    record(receipt)
    self.current = nil
    index += 1
    host.schedule { [weak self] in self?.advance(id) }
  }

  private func record(_ receipt: ApplicationGrantBatchResult) {
    results.append(receipt)
    parentBatch?.applyRecovery(receipt)
  }

  // 单项重试有自己的确认和回执。仅将同一授权的新结果带回仍有效的上层清单，
  // 保留原顺序和独立审计记录。返回上层时不得再次派发撤销。
  private func applyRecovery(_ receipt: ApplicationGrantBatchResult) {
    guard phase == .done, valid(token), case .platform(let updated) = receipt.target,
      let slot = results.firstIndex(where: { $0.id == receipt.id }), results[slot].retryable,
      case .platform(let original) = results[slot].target, Self.samePlatform(original, updated),
      let previous = original.generation, let current = updated.generation, current >= previous
    else { return }
    results[slot] = receipt
    parentBatch?.applyRecovery(receipt)
  }

  private func finishSkipped(_ message: String) {
    results += targets.dropFirst(index).map { .init(target: $0, disposition: .skipped, message: message) }
    current = nil
    phase = .done
  }

  private func storageFailure(_ message: String) {
    issue = message
    if let current {
      record(.init(target: current, disposition: .needsReview, message: appText("application_grant_batch.storage_reading_failed_confirm_93717380f", "\(message)")))
      index += 1
    }
    token = UUID()
    finishSkipped(appText("application_grant_batch.unexecuted_storage_reading_fai_80bfadd80"))
  }
}
