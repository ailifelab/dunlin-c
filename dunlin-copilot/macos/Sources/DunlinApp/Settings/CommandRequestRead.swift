import CDesktop
import Darwin
import Foundation

enum CommandRequestRead: Equatable, Sendable {
  case unavailable, missing
  case found(String, Phase, Bool, Bool, Bool)

  enum Phase: String, Decodable, Sendable {
    case queued, running, waiting_credential, waiting_approval, waiting_budget
    case completed, failed, cancelled, unknown, interrupted
  }

  // 查询前后都读身份快照，不跨线程借用写者。目录、代次或访客锁有变化时丢弃结果。
  struct Scope: Hashable, Sendable {
    let root: URL
    let directory: URL
    let identity: String
    let epoch: Int64

    private struct Snapshot: Decodable {
      let ok: Bool
      let data: [Row]
      struct Row: Decodable {
        let id, directory, kind: String
        let epoch: Int64
        let selected, hidden: Bool
      }
    }

    func isCurrent() -> Bool {
      var info = stat()
      guard lstat(root.appendingPathComponent("guest.locked").path, &info) == -1, errno == ENOENT,
            let raw = dc_identity_snapshot(root.path) else { return false }
      defer { dc_free(raw) }
      guard let snapshot = try? JSONDecoder().decode(Snapshot.self, from: Data(bytes: raw, count: strlen(raw))),
            snapshot.ok else { return false }
      let selected = snapshot.data.filter(\.selected)
      guard selected.count == 1, let row = selected.first, !row.hidden,
            row.kind == "person" || row.kind == "shared", row.id == identity, row.epoch == epoch,
            row.directory == directory.path, let path = realpath(row.directory, nil) else { return false }
      defer { free(path) }
      return String(cString: path).utf8.elementsEqual(row.directory.utf8)
    }
  }

  // 普通查询只投影状态，正文仅在用户显式打开单页后进入视图。
  private struct Reply: Decodable {
    let jsonrpc: String
    let id: Int
    let result: Result
    struct Result: Decodable {
      let ok: Bool
      let data: Record
    }
    struct Record: Decodable {
      let id, origin, error, result_error: String?
      let state: Phase?
      let cancel_requested, effects_may_have_occurred, native_recovery_required: Bool?
    }
  }

  static func valid(_ value: String) -> Bool {
    (1...128).contains(value.utf8.count) && value.utf8.allSatisfy {
      (65...90).contains($0) || (97...122).contains($0) || (48...57).contains($0) || $0 == 45 || $0 == 95
    }
  }

  static func decode(_ data: Data) -> Self {
    guard let reply = try? JSONDecoder().decode(Reply.self, from: data),
          reply.jsonrpc == "2.0", reply.id == 1 else { return .unavailable }
    let item = reply.result.data
    guard reply.result.ok else { return item.error == "native_request_not_found" ? .missing : .unavailable }
    guard item.origin == "command", item.error == nil, item.result_error == nil, let id = item.id,
          id.hasPrefix("task_"), id.utf8.count == 37,
          id.utf8.dropFirst(5).allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }),
          let phase = item.state, let cancelled = item.cancel_requested,
          let effects = item.effects_may_have_occurred, let recovery = item.native_recovery_required
    else { return .unavailable }
    return .found(id, phase, cancelled, effects, recovery)
  }

  private enum Method: String { case request, status, cancel, `continue` }

  // 只向本进程发送固定操作。每次调用前后核对身份，不能把其他宿主当作当前窗口。
  private static func exchange(_ method: Method, _ params: [String: Any], scope: Scope) -> Data? {
    guard scope.isCurrent() else { return nil }
    let file = scope.directory.appendingPathComponent("command-server.json")
    let fd = dc_local_connect(file.path, "dunlin.command.local.v1", 1000, nil)
    guard fd >= 0 else { return nil }
    defer { Darwin.close(fd) }
    var pid: pid_t = 0
    var size = socklen_t(MemoryLayout<pid_t>.size)
    guard getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &size) == 0, pid == getpid(),
          scope.isCurrent() else { return nil }
    let body: [String: Any] = ["jsonrpc":"2.0", "id":1, "method":"dunlin/command/\(method.rawValue)", "params":params]
    guard let data = try? JSONSerialization.data(withJSONObject:body),
          let wire = String(data:data, encoding:.utf8),
          let raw = dc_local_request(fd, wire, data.count, 2000, nil) else { return nil }
    defer { dc_free(raw) }
    guard scope.isCurrent() else { return nil }
    return Data(bytes: raw, count: strlen(raw))
  }

  static func read(_ value: String, scope: Scope) -> Self {
    guard valid(value), let data = exchange(.request, ["request_id":value], scope: scope) else { return .unavailable }
    return decode(data)
  }

  var pending: Bool {
    guard case let .found(_, phase, _, _, _) = self else { return false }
    return phase == .queued || phase == .running || phase == .waiting_credential
  }

  var canCancel: Bool {
    guard case let .found(_, phase, false, _, _) = self else { return false }
    return pending || phase == .waiting_approval || phase == .waiting_budget
  }

  var canContinue: Bool {
    if case .found(_, .waiting_budget, false, _, false) = self { return true }
    return false
  }

  var terminal: Bool {
    guard case let .found(_, phase, _, _, _) = self else { return false }
    return !pending && phase != .waiting_approval && phase != .waiting_budget
  }

  enum Change: Sendable, Equatable {
    case cancel
    case resume(String)
  }

  func change(_ action: Change, request: String, scope: Scope) -> Self {
    // 不能把任意任务号当作操作权限。确认后再按原请求核实来源、任务及可执行状态。
    guard case let .found(id, _, _, _, _) = self, Self.read(request, scope: scope) == self else {
      return .unavailable
    }
    let data: Data?
    switch action {
    case .cancel:
      guard canCancel else { return .unavailable }
      data = Self.exchange(.cancel, ["task_id":id], scope: scope)
    case .resume(let key):
      guard canContinue, Self.valid(key), key != request else { return .unavailable }
      data = Self.exchange(.continue, ["task_id":id, "request_id":key], scope: scope)
    }
    guard let data else { return .unavailable }
    let updated = Self.decode(data)
    guard case let .found(returned, _, _, _, _) = updated, returned == id else { return .unavailable }
    return updated
  }

  func status(scope: Scope) -> Self {
    guard case let .found(id, _, _, _, _) = self,
          let data = Self.exchange(.status, ["task_id":id, "limit":4], scope: scope) else { return .unavailable }
    let updated = Self.decode(data)
    guard case let .found(returned, _, _, _, _) = updated, returned == id else { return .unavailable }
    return updated
  }

  enum WaitEnd { case stopped, timeout, settled }

  // 与 Command wait 相同，等待凭据时继续查询，审批或预算暂停交还用户处理。
  // 面板停止等待只使本地轮询失效，绝不发送取消或续跑。
  @MainActor func wait(scope: Scope, timeout: Duration = .seconds(30),
                       active: () -> Bool, update: (Self) -> Void) async -> WaitEnd {
    guard pending else { return .settled }
    let deadline = ContinuousClock.now + timeout
    while !Task.isCancelled && active() {
      guard ContinuousClock.now < deadline else { return .timeout }
      let next = await Task.detached { status(scope: scope) }.value
      guard !Task.isCancelled, active() else { return .stopped }
      guard ContinuousClock.now < deadline else { return .timeout }
      update(next)
      if !next.pending { return .settled }
      do { try await Task.sleep(until: min(deadline, ContinuousClock.now + .milliseconds(750)),
                                clock: .continuous) }
      catch { return .stopped }
    }
    return .stopped
  }

  struct Page: Sendable {
    let text: String
    let next, total: Int
    let truncated, redacted: Bool
  }

  private struct PageReply: Decodable {
    let result: Payload
    struct Payload: Decodable { let data: Slice }
    struct Slice: Decodable {
      let text: String
      let next_offset, result_bytes: Int
      let has_more, result_truncated, credential_redacted: Bool
    }
  }

  func page(at offset: Int, scope: Scope) -> Page? {
    guard terminal, case let .found(id, _, _, _, _) = self, (0...262144).contains(offset),
          let data = Self.exchange(.status, ["task_id":id, "offset":offset, "limit":4096], scope: scope),
          Self.decode(data) == self,
          let row = try? JSONDecoder().decode(PageReply.self, from: data).result.data,
          (offset...262144).contains(row.result_bytes), row.text.utf8.count <= 4096,
          row.next_offset == offset + row.text.utf8.count, row.next_offset <= row.result_bytes,
          row.has_more == (row.next_offset < row.result_bytes),
          !row.has_more || row.next_offset > offset else { return nil }
    return Page(text: row.text, next: row.next_offset, total: row.result_bytes,
                truncated: row.result_truncated, redacted: row.credential_redacted)
  }
}
