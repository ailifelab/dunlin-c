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
      : row.id.hasSuffix("-speech") ? "本地语音识别" : row.id.hasSuffix("-camera") ? "摄像头" : "麦克风"
    }
  }
  var chat: String {
    switch self { case .tool(let row): return row.chat; case .platform(let row): return row.chat }
  }
  var detail: String {
    switch self {
    case .tool(let row): return "工具调用 #\(row.id) · 参数版本 \(row.argsHash.prefix(8))…"
    case .platform(let row): return "\(row.protocolName) · \(row.id) · 版本 \(row.generation.map(String.init) ?? "未记录")"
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
  private var seen = Set<String>()
  private var index = 0
  private var alive = true
  private var preparing = false
  private var pending: UUID?

  init(host: ApplicationGrantBatchHost) { self.host = host }

  func recovery(for target: ApplicationGrantTarget) -> ApplicationGrantBatch {
    let next = ApplicationGrantBatch(host: host)
    next.scopedRecovery = true
    next.preparing = true
    guard phase == .done, valid(token), case .platform(let original) = target else {
      next.fail("请返回授权记录重新核对。"); return next
    }
    let id = next.token, request = next.beginRead()
    host.platforms(0, original.id) { [weak next] reply in
      guard let next, next.accept(request, token: id) else { return }
      switch reply {
      case .failure(let error): next.fail(error.message)
      case .success(let page):
        guard page.items.count == 1, let row = page.items.first, Self.samePlatform(original, row),
              ["retry", "needs_user"].contains(row.state), row.generation != nil else {
          next.fail("这项授权已变化或不能安全重试，请核对原记录。未知结果不会重放。"); return
        }
        next.targets = [.platform(row)]
        next.phase = .review
      }
    }
    return next
  }

  var summary: String {
    let settled = results.filter { $0.disposition == .settled }.count
    let review = results.filter { $0.disposition == .needsReview }.count
    let skipped = results.filter { $0.disposition == .skipped }.count
    return "已结算 \(settled) / \(targets.count) 项 · 待核对 \(review) 项 · 未执行 \(skipped) 项"
  }

  func prepare() {
    guard phase == .preparing, !preparing, alive, host.isCurrent() else { return }
    preparing = true
    readTools(before: 0, token: token)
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
      results.append(.init(target: current, disposition: .needsReview,
        message: "已结束等待；当前操作的结果尚未确认，请稍后在授权记录核对。不会重新发起。"))
      index += 1
    }
    token = UUID()
    finishSkipped("未执行 · 已停止后续项目")
  }

  func invalidate() { alive = false; stopped = true; token = UUID() }

  private func valid(_ id: UUID) -> Bool { alive && token == id && host.isCurrent() }
  private func beginRead() -> UUID { let request = UUID(); pending = request; return request }
  private func accept(_ request: UUID, token id: UUID) -> Bool {
    guard valid(id), pending == request else { return false }
    pending = nil
    return true
  }

  private func fail(_ message: String) { issue = message; phase = .failed; token = UUID() }

  private func readTools(before: Int64, token id: UUID) {
    guard valid(id) else { return }
    let request = beginRead()
    host.tools(before, nil) { [weak self] reply in
      guard let self, self.accept(request, token: id) else { return }
      switch reply {
      case .failure(let error): self.fail(error.message)
      case .success(let rows):
        var previous: Int64? = before == 0 ? nil : before
        for row in rows {
          guard row.id > 0, previous == nil || row.id < previous!, self.seen.insert("tool:\(row.id)").inserted else {
            self.fail("授权分页发生变化，尚未执行撤销。请重新准备清单。"); return
          }
          previous = row.id
          if Self.active(row) { self.targets.append(.tool(row)) }
        }
        if rows.count == 200, let last = rows.last {
          self.host.schedule { [weak self] in self?.readTools(before: last.id, token: id) }
        } else { self.readPlatforms(before: 0, token: id) }
      }
    }
  }

  private func readPlatforms(before: Int64, token id: UUID) {
    guard valid(id) else { return }
    let request = beginRead()
    host.platforms(before, nil) { [weak self] reply in
      guard let self, self.accept(request, token: id) else { return }
      switch reply {
      case .failure(let error): self.fail(error.message)
      case .success(let page):
        var previous: Int64? = before == 0 ? nil : before
        for row in page.items {
          guard let sequence = row.sequence, sequence > 0, previous == nil || sequence < previous!,
                self.seen.insert("platform:\(row.id)").inserted else {
            self.fail("系统或账号授权分页发生变化，尚未执行撤销。请重新准备清单。"); return
          }
          previous = sequence
          if row.state != "revoked" { self.targets.append(.platform(row)) }
        }
        if let cursor = page.nextCursor {
          guard cursor == page.items.last?.sequence, cursor > 0, before == 0 || cursor < before else {
            self.fail("系统或账号授权游标无效，尚未执行撤销。"); return
          }
          self.host.schedule { [weak self] in self?.readPlatforms(before: cursor, token: id) }
        } else { self.phase = .review }
      }
    }
  }

  private func advance(_ id: UUID) {
    guard valid(id), phase == .running else { return }
    if stopped { finishSkipped("未执行 · 已停止后续项目"); return }
    guard index < targets.count else { current = nil; phase = .done; return }
    let target = targets[index]
    current = target
    switch target {
    case .tool(let row): readTool(row, token: id, requested: false)
    case .platform(let row): readPlatform(row, token: id, expectedGeneration: nil)
    }
  }

  private static func active(_ row: StoredGrant) -> Bool { ["awaiting", "issued_once"].contains(row.status) }
  private static func sameTool(_ lhs: StoredGrant, _ rhs: StoredGrant) -> Bool {
    lhs.id == rhs.id && lhs.chat == rhs.chat && lhs.tool == rhs.tool && lhs.argsHash == rhs.argsHash
      && lhs.started == rhs.started
      && (lhs.execution?.recordID == nil || lhs.execution?.recordID == rhs.execution?.recordID)
  }

  private func readTool(_ original: StoredGrant, token id: UUID, requested: Bool) {
    guard valid(id) else { return }
    let request = beginRead()
    host.tools(0, original) { [weak self] reply in
      guard let self, self.accept(request, token: id) else { return }
      switch reply {
      case .failure(let error): self.storageFailure(error.message)
      case .success(let rows):
        guard rows.count == 1, let row = rows.first, Self.sameTool(original, row) else {
          self.finish(.needsReview, "记录已变化或不可读，未停止其他调用。", token: id); return
        }
        if !Self.active(row) {
          if ["proposed", "validating", "awaiting", "running", "returned"].contains(row.execution?.stage ?? "") {
            self.host.schedule { [weak self] in self?.readTool(original, token: id, requested: true) }
          } else {
            let uncertain = ["unknown", "interrupted", "unconfirmed", "unrecorded"].contains(row.execution?.status ?? "unrecorded")
            self.finish(uncertain ? .needsReview : .settled,
              uncertain ? "授权已失效；执行结果待核对，不会重放。" : "授权已失效 · \(row.execution?.label ?? "执行情况未记录")。历史效果保留。", token: id)
          }
          return
        }
        if !requested {
          guard !self.stopped else { self.finishSkipped("未执行 · 已停止后续项目"); return }
          guard self.host.cancel(row) else {
            self.finish(.needsReview, "原执行器已结束或已变化，未停止其他调用。", token: id); return
          }
        }
        self.host.schedule { [weak self] in self?.readTool(original, token: id, requested: true) }
      }
    }
  }

  private static func samePlatform(_ lhs: PlatformGrant, _ rhs: PlatformGrant) -> Bool {
    lhs.id == rhs.id && lhs.chat == rhs.chat && lhs.protocolName == rhs.protocolName && lhs.scope == rhs.scope
      && lhs.started == rhs.started && lhs.expires == rhs.expires && lhs.sequence == rhs.sequence
  }

  private func readPlatform(_ original: PlatformGrant, token id: UUID, expectedGeneration: Int64?) {
    guard valid(id) else { return }
    let request = beginRead()
    host.platforms(0, original.id) { [weak self] reply in
      guard let self, self.accept(request, token: id) else { return }
      switch reply {
      case .failure(let error): self.storageFailure(error.message)
      case .success(let page):
        guard page.items.count == 1, let row = page.items.first, Self.samePlatform(original, row),
              let generation = row.generation, generation >= 0 else {
          self.finish(.needsReview, "记录已变化，未再次发起撤销。", token: id); return
        }
        if let expectedGeneration {
          guard generation == expectedGeneration else {
            self.finish(.needsReview, "撤销版本已变化，结果待核对；不会重新发起。", token: id); return
          }
          if row.state == "revoking" {
            self.host.schedule { [weak self] in self?.readPlatform(original, token: id, expectedGeneration: generation) }
          } else { self.finishPlatform(row, token: id) }
          return
        }
        guard row.generation == original.generation else {
          self.finish(.needsReview, "授权在确认后已变化，未再次发起撤销。", token: id); return
        }
        if row.state == "revoked" { self.finishPlatform(row, token: id); return }
        if row.state == "unknown" {
          self.finish(.needsReview, "已有撤销的结果未知，未重放。请核对系统或服务商状态。", token: id); return
        }
        if row.state == "revoking" {
          self.host.schedule { [weak self] in self?.readPlatform(original, token: id, expectedGeneration: generation) }
          return
        }
        guard !self.stopped else { self.finishSkipped("未执行 · 已停止后续项目"); return }
        guard generation < Int64.max else {
          self.finish(.needsReview, "撤销版本无效，未发起请求。", token: id); return
        }
        let revokeRequest = self.beginRead()
        self.host.revoke(row) { [weak self] ok in
          guard let self, self.accept(revokeRequest, token: id) else { return }
          // Even an error may follow a durable revocation intent. Always re-read;
          // never replay based on the transport callback or a truncated list.
          self.readPlatformAfterRequest(original, token: id, generation: generation, replyOK: ok)
        }
      }
    }
  }

  private func readPlatformAfterRequest(_ original: PlatformGrant, token id: UUID, generation: Int64, replyOK: Bool) {
    guard valid(id) else { return }
    let request = beginRead()
    host.platforms(0, original.id) { [weak self] reply in
      guard let self, self.accept(request, token: id) else { return }
      switch reply {
      case .failure(let error): self.storageFailure(error.message)
      case .success(let page):
        guard page.items.count == 1, let row = page.items.first, Self.samePlatform(original, row),
              row.generation == generation + 1 else {
          self.finish(.needsReview, replyOK ? "撤销结果未能关联到本次版本，请重新核对。"
            : "撤销未获确认；请先结束相关通话并核对系统、账号或存储状态。", token: id); return
        }
        if row.state == "revoking" {
          self.host.schedule { [weak self] in self?.readPlatform(original, token: id, expectedGeneration: generation + 1) }
        } else { self.finishPlatform(row, token: id) }
      }
    }
  }

  private func finishPlatform(_ row: PlatformGrant, token id: UUID) {
    let message: String
    switch row.state {
    case "revoked": message = row.protocolName == "oauth-revocation" ? "服务商已确认撤销。" : "系统权限重置命令已成功返回；可在系统设置核对权限。"
    case "needs_user": message = "本地授权已停用；需要在系统设置或服务商页面手动处理。"
    case "retry": message = "本地授权已停用；撤销未成功，请核对后手动重试。"
    default: message = "本地授权已停用；撤销结果待确认，不会自动重放。"
    }
    finish(row.state == "revoked" ? .settled : .needsReview, message, token: id,
           retryable: ["retry", "needs_user"].contains(row.state))
  }

  private func finish(_ disposition: ApplicationGrantBatchResult.Disposition, _ message: String, token id: UUID,
                      retryable: Bool = false) {
    guard valid(id), let current else { return }
    results.append(.init(target: current, disposition: disposition, message: message, retryable: retryable))
    self.current = nil
    index += 1
    host.schedule { [weak self] in self?.advance(id) }
  }

  private func finishSkipped(_ message: String) {
    results += targets.dropFirst(index).map { .init(target: $0, disposition: .skipped, message: message) }
    current = nil
    phase = .done
  }

  private func storageFailure(_ message: String) {
    issue = message
    if let current {
      results.append(.init(target: current, disposition: .needsReview, message: "存储读取失败，无法确认当前操作：\(message)"))
      index += 1
    }
    token = UUID()
    finishSkipped("未执行 · 存储读取失败")
  }
}
