import AppKit
import Foundation
import CDesktop

// 仅给独立宿主装入回调。避免调用会激活应用、置前窗口的 present。
extension ToolApprovalPanel {
  func hidden(_ reply: @escaping (NSApplication.ModalResponse) -> Void) {
    precondition(completion == nil && !window.isVisible)
    completion = reply
    prepareContent()
    window.contentView!.layoutSubtreeIfNeeded()
    precondition(!window.isVisible && window.defaultButtonCell == nil)
  }
}

struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool
  let error: String?
  let data: T?
}

private func encoded(_ data: [String: Any]) -> String {
  String(decoding: try! JSONSerialization.data(withJSONObject: data, options: [.sortedKeys]), as: UTF8.self)
}

// 只保留合成授权在当前进程内。不会加载生产钥匙串文件或执行任何系统授权。
private var fixtureVault: [String: String] = [:]
private var removed: [String] = []
// 此文件仅供回环桩在响应前替换一条合成记录。永不连接系统钥匙串。
private var rotationFile: String?
private var reads: [String: [Bool]] = [:]
private var writes: [String: [Bool]] = [:]
private var silentReadFails = false
private var rollbackVariant = ""
func readCredential(_ key: String, allowInteraction: Bool) -> Result<String, NSError> {
  precondition(key.hasPrefix("oauth/local/"))
  precondition(!allowInteraction)
  reads[key, default: []].append(allowInteraction)
  // 远端撤销成功后再模拟锁定，回滚用例从第一次核对就锁定。
  if silentReadFails && (rollbackVariant == "locked" || reads[key]?.count != 1) {
    return .failure(NSError(domain: "Q23.locked", code: 2))
  }
  if let path = rotationFile, let value = try? String(contentsOfFile: path, encoding: .utf8) {
    return .success(value)
  }
  if let value = fixtureVault[key] { return .success(value) }
  return .failure(NSError(domain: "Q23", code: 1))
}
func saveCredential(_ key: String, _ value: String, allowInteraction: Bool = false) -> Bool {
  precondition(key.hasPrefix("oauth/local/") && !allowInteraction)
  writes[key, default: []].append(allowInteraction)
  if rollbackVariant == "save-failed" && !value.isEmpty { return false }
  if let path = rotationFile { try! value.write(toFile: path, atomically: true, encoding: .utf8) }
  if value.isEmpty {
    removed.append(key)
    fixtureVault.removeValue(forKey: key)
  } else {
    fixtureVault[key] = value
    if rollbackVariant == "rotate" { fixtureVault[key] = "replacement" }
    if rollbackVariant == "unicode" {
      // Swift 的规范等价文本不一定有相同的 UTF-8 字节。回滚必须保留被替换的原文。
      let different = value.decomposedStringWithCanonicalMapping
      precondition(value == different && !value.utf8.elementsEqual(different.utf8))
      fixtureVault[key] = different
    }
  }
  return true
}

struct Session { var active = false; var project = "proj" }
struct Preferences { let projectPTCOnly: Bool }
struct Person { let id = "local"; let name = "Synthetic" }
struct UnusedService {
  func beginReview(_ task: String, tool: String, arguments: String) -> Bool { fatalError() }
  func pollReview(_ task: String, cancelled: Bool) -> Int32 { fatalError() }
  func phase(_ task: String, _ state: String) { fatalError() }
}
struct Remote {
  let ptcOnly = false, terminalReview = false, reviewExceptionsInTerminal = false
  let service = UnusedService(), task = ""
}

@MainActor final class ChatRun {
  let callbacks = Callbacks()
  let id = UUID()
  let chat: String, workspace: String, epoch: Int64
  let remoteTask: String? = nil
  let foreground = true
  var approval: ToolApprovalPanel?
  var restartOnQuit = false
  var imageGrant = ImageChecklistGrant()
  struct Question {
    enum Answer { case cancel }
    func answer(_ value: Answer) { fatalError() }
  }
  var imageQuestion: Question?
  init(_ chat: String, _ work: String, _ epoch: Int64) {
    self.chat = chat
    self.workspace = work
    self.epoch = epoch
  }
  // 提取聊天取消
}

@MainActor final class WorkspaceStore {
  let root: String, work: String
  let queue = DispatchQueue(label: "q23.permissions")
  let catalog: NativeIdentityReference
  var handle: NativeStoreReference?
  var selected: String? = "request"
  var identityEpoch: Int64 = 1
  let currentIdentity: Person? = Person()
  var agentWorkers: [String: Callbacks] = [:], chatRuns: [String: ChatRun] = [:]
  var grantRequestID = UUID(), grantsLoading = false
  var grants: [GrantRecord] = []
  var currentGrants: [GrantRecord] { grants }
  var grantOlderCursor: Int64?
  var busy: Bool { !chatRuns.isEmpty }
  var error: String?
  let selectedChat: Session? = Session()
  let selectedChatBusy = false, needsUnknownEffectReview = false, selectedFollowupsChecking = false
  let workspaceTransitioning = false, creatingChat = false, switchingModel = false, configSaving = false
  let selectedChatChanges: Int? = nil, pendingIdentitySwitch: Int? = nil
  let terminating = false, configurationReady = true
  var persistentBashPreference: PersistentBashPreference?
  var persistentBashScope: (chat: String, epoch: Int64)?
  var persistentBashRequest = UUID()
  var persistentBashLoading = false, persistentBashSaving = false
  var persistentBashError: String?
  var accesses: [String] = []
  var panels: [UUID] = []
  var testAction = "deny"
  var syntheticOnly = false
  var stopped: Int64?
  var secretProjection = false
  var answer: Int32?

  init(_ root: String, _ work: String) {
    self.root = root
    self.work = work
    catalog = NativeIdentityReference(raw: dc_identity_open(root)!)
    handle = NativeStoreReference(raw: dc_open(root)!)
    precondition(dc_bind_identity(handle!.raw, "local") != 0)
  }

  nonisolated func decode<T: Decodable>(_ raw: UnsafeMutablePointer<CChar>?, as: T.Type) -> T? {
    guard let raw else { return nil }
    defer { dc_free(raw) }
    let data = Data(String(cString: raw).utf8)
    do { return try JSONDecoder().decode(T.self, from: data) }
    catch { print("DECODE", T.self, error); return nil }
  }
  func workspaceRequest<T: Decodable>(_ query: [String: Any], as: T.Type,
                                     completion: (WorkspaceReply<T>) -> Void) {
    let op = query["op"] as! String
    accesses.append(op)
    let reply = decode(dc_workspace_request(handle!.raw, encoded(query)), as: WorkspaceReply<T>.self)!
    print("WORKSPACE", encoded(query), reply.ok, reply.error ?? "-")
    completion(reply)
  }
  func readLocalView<T: Decodable>(_ query: [String: Any], as: T.Type,
                                  completion: (WorkspaceReply<T>) -> Void) {
    let result = decode(dc_read_identity_view(root, "local", encoded(query)), as: WorkspaceReply<T>.self)!
    print("VIEW", encoded(query), result.ok, result.error ?? "-")
    completion(result)
  }
  func workspaceError(_ error: String?) -> String { error ?? "failed" }
  func cancelGoalWake(chat: String) {}
  func forgetRun(_ chat: String) {}
  func publishRun() {}
  func reviewPlan(_ args: String, run: ChatRun, willPresent: () -> Void,
                  completion: @escaping (Int32) -> Void) { fatalError() }
  func reviewImages(_ current: LocalDockerImage, inventory: [LocalDockerImage], arguments: String,
                    run: ChatRun, willPresent: () -> Void, completion: @escaping (Int32) -> Void) { fatalError() }

  // 提取执行器
  // 提取审批逻辑
  // 提取审批界面
  // 提取持久终端

  private func presentChatReview(_ alert: ToolApprovalPanel, run: ChatRun,
                                 completion: @escaping (NSApplication.ModalResponse) -> Void) {
    precondition(chatRuns[run.chat] === run && !panels.contains(alert.presentationID))
    panels.append(alert.presentationID)
    run.approval = alert
    var replies = 0
    alert.hidden { response in
      replies += 1
      if run.approval === alert { run.approval = nil }
      completion(response)
    }
    func flatten(_ view: NSView) -> [NSView] { [view] + view.subviews.flatMap(flatten) }
    let views = flatten(alert.window.contentView!)
    let arguments = views.compactMap { ($0 as? NSTextView)?.string }.joined(separator: " ")
    let ids = alert.buttons.map { $0.accessibilityIdentifier() }
    print("HIDDEN PANEL", alert.presentationID, run.chat, alert.messageText, ids, arguments)
    precondition(ids.starts(with: ["approval.allowOnce", "approval.deny"]))
    precondition(alert.buttons[0].keyEquivalent.isEmpty && alert.buttons[1].keyEquivalent == "\u{1b}")
    precondition(!alert.window.isVisible && alert.window.defaultButtonCell == nil)
    if secretProjection {
      precondition(arguments.contains("******") && !arguments.contains("Q23-HIDDEN"))
    }
    switch testAction {
    case "once":
      // 仅限无执行器、无模型的固定事件。任何真实的 C 回调只允许拒绝或撤销。
      precondition(syntheticOnly && arguments.contains("one.txt"))
      alert.buttons[0].performClick(nil)
      alert.buttons[1].performClick(nil)
    case "revoke":
      precondition(!syntheticOnly && arguments.contains("gui-stop.txt"))
      reloadGrants(chat: run.chat)
      let row = currentGrants.first { grantIsActive($0.status) }!
      precondition(row.status == "awaiting" && row.tool == "write_file")
      revokeGrant(row) { result in
        print("REQUEST STOP", result.id, result.message)
        precondition(result.message.contains("效果保留") && result.id == row.recordID)
        self.stopped = result.id
      }
      precondition(stopped == row.recordID && run.callbacks.isCancelled())
    case "deny":
      alert.buttons[1].performClick(nil)
    default:
      fatalError()
    }
    precondition(replies == 1 && run.approval == nil && !alert.window.isVisible)
  }

  func buttons() {
    precondition(chatRuns.isEmpty)
    syntheticOnly = true
    let run = ChatRun("request", work, identityEpoch)
    chatRuns[run.chat] = run
    let first = #"{"path":"one.txt","text":"synthetic","expected_sha256":"new"}"#
    let second = #"{"path":"two.txt","text":"synthetic","expected_sha256":"new"}"#
    func click(_ action: String, _ args: String, tool: String = "write_file") -> Int32 {
      let count = panels.count
      testAction = action
      answer = nil
      reviewTool(tool, args, inventory: [], risk: "workspace-write", review: nil, run: run,
                 willPresent: {}, completion: { self.answer = $0 })
      precondition(panels.count == count + 1)
      return answer!
    }
    precondition(click("once", first) == 1)
    var raw: UnsafeMutablePointer<CChar>?
    precondition(run.callbacks.takeApprovalAudit(tool: "write_file", arguments: first, output: &raw) == 1)
    let audit = decode(raw, as: ToolApprovalAudit.self)!
    precondition(audit.via == "manual" && audit.approvedBy.contains("local"))
    raw = nil
    precondition(run.callbacks.takeApprovalAudit(tool: "write_file", arguments: first, output: &raw) == 1 && raw == nil)
    precondition(click("deny", second) == 0)
    precondition(click("deny", first) == 0)
    secretProjection = true
    precondition(click("deny", #"{"token":"Q23-HIDDEN","note":"Q23-HIDDEN"}"#, tool: "ext_q23") == 0)
    secretProjection = false
    precondition(grants.map(\.allowed) == [true, false, false, false])
    chatRuns.removeAll()
    syntheticOnly = false
    precondition(!FileManager.default.fileExists(atPath: work + "/one.txt"))
    print("PASS B07 real NSButton.performClick, isolated first decision once, second and repeated call denied, secret redacted")
  }

  func run(_ id: String, _ text: String, port: Int, ptc: Bool, action: String) async -> String {
    precondition(chatRuns.isEmpty && !syntheticOnly && ["deny", "revoke"].contains(action))
    let run = ChatRun(id, work, identityEpoch)
    selected = id
    testAction = action
    chatRuns[id] = run
    let runEpoch = identityEpoch, uiRun = run.id, box = run.callbacks
    let remote: Remote? = nil, scheduled: String? = nil
    let runRow: Session? = Session()
    let generalPreferences = Preferences(projectPTCOnly: ptc)
    let selfRunTools = "ask"
    // 提取审批回调
    // 提取项目判断
    var settings: [String: Any] = ["base_url": "http://127.0.0.1:\(port)/v1",
                                    "model": "wire", "protocol": "chat", "stream": true,
                                    "desktop_auth": "none", "max_rounds": 8]
    // 提取工具选项
    let json = encoded(settings)
    print("RUN", id, text, json)
    let owner = handle!
    let root = self.root
    let raw: String = await withCheckedContinuation { result in
      queue.async {
        let h = NativeStoreReference(raw: dc_open_chat_worker(owner.raw, id)!)
        let control = dc_live_permissions_open_for_chat(root, id)!
        defer { dc_live_permissions_close(control) }
        // 提取授权审计
        precondition(dc_set_grant_cancellation(h.raw, box.grantCancellation.raw) == 1)
        precondition(dc_set_approval_audit_provider(h.raw, &auditProvider) == 1)
        var observer = nativeHooks.value
        var committed: Int32 = 0
        let reply = dc_run_message_with_live_permissions(h.raw, id, json, text, &observer, "", nil,
                                                         &committed, nil, nil, nil, control)!
        let value = String(cString: reply)
        dc_free(reply)
        precondition(dc_set_approval_audit_provider(h.raw, nil) == 1)
        print("RUN RETURN", text, committed, value.prefix(480))
        precondition(committed == 1)
        result.resume(returning: value)
      }
    }
    chatRuns.removeValue(forKey: id)
    let decoded = try! JSONSerialization.jsonObject(with: Data(raw.utf8)) as! [String: Any]
    return decoded["status"] as! String
  }

  func unsupportedShell() {
    selected = "agent"
    refreshPersistentBashPreference()
    let row = selectedPersistentBashPreference!
    precondition(!row.supported && !row.enabled && !canChangePersistentBashPreference)
    let n = accesses.count
    setPersistentBashPreference(true, chat: "agent", epoch: identityEpoch)
    precondition(n == accesses.count && !persistentBashSaving && !persistentBashLoading)
    workspaceRequest(["op": "permissions.shell.set", "chat": "agent", "enabled": true],
                     as: PersistentBashPreference.self) { result in
      precondition(!result.ok && result.error == "persistent_shell_unavailable")
    }
    selected = "request"
    precondition(selectedPersistentBashPreference == nil)
    refreshPersistentBashPreference()
    precondition(selectedPersistentBashPreference?.supported == false)
    print("PASS B09 supported=false enabled=false, write disabled, C refused set, stale selection cleared")
  }

  func supportedShell(_ initial: Bool, save: Bool) {
    selected = "agent"
    refreshPersistentBashPreference()
    let row = selectedPersistentBashPreference!
    print("SHELL WRITER", row.supported, row.enabled, canChangePersistentBashPreference)
    precondition(row.supported && row.enabled == initial && canChangePersistentBashPreference)
    let n = accesses.count
    setPersistentBashPreference(!initial, chat: "request", epoch: identityEpoch)
    setPersistentBashPreference(!initial, chat: "agent", epoch: identityEpoch - 1)
    precondition(accesses.count == n && selectedPersistentBashPreference?.enabled == initial)
    if save {
      setPersistentBashPreference(!initial, chat: "agent", epoch: identityEpoch)
      precondition(accesses.count == n + 1 && accesses.last == "permissions.shell.set")
      precondition(!persistentBashLoading && !persistentBashSaving && persistentBashError == nil)
      refreshPersistentBashPreference()
      precondition(selectedPersistentBashPreference?.enabled == !initial)
    }
    print("SHELL SAVED", selectedPersistentBashPreference!.enabled)
    selected = "request"
    precondition(selectedPersistentBashPreference == nil)
    refreshPersistentBashPreference()
    precondition(selectedPersistentBashPreference?.supported == true && selectedPersistentBashPreference?.enabled == false)
    print("PASS B09 actual Swift preference read, stale epoch and other-chat guard, independent chat unchanged")
  }

  func tasks(port: Int) async {
    for (chat, text, status, count) in [
      ("agent", "write_file gui-write.txt", "completed", 0),
      ("full-access", "write_file gui-full.txt", "completed", 0),
      ("request", "read_file source.txt", "completed", 0),
      ("request", "write_file gui-deny.txt", "denied", 1),
      ("request", "write_file gui-stop.txt", "cancelled", 1),
    ] {
      let before = panels.count
      let result = await run(chat, text, port: port, ptc: false, action: text.contains("stop") ? "revoke" : "deny")
      print("RESULT", text, result, panels.count - before)
      precondition(result == status && panels.count - before == count)
    }
    reloadGrants(chat: "request")
    let stoppedGrant = currentGrants.first { $0.recordID == stopped! }!
    print("SETTLED", stoppedGrant.status, stoppedGrant.execution?.status ?? "-")
    precondition(stoppedGrant.status == "interrupted" && stoppedGrant.execution?.status == "not_executed")
    for _ in 0..<2 {
      var received = false
      revokeGrant(stoppedGrant) { receipt in
        print("REPEAT", receipt.id, receipt.message)
        precondition(receipt.message.contains("已失效") && receipt.message.contains("效果保留"))
        received = true
      }
      precondition(received)
    }
    print("PASS B07 B10 saved worker modes, hidden refusal, exact cancellation, repeat")
  }

  func code(port: Int, assets: String, projection: Bool) async {
    let setup = decode(dc_extensions_call(handle!.raw, encoded(["op":"extensions.assets", "path":assets]), nil),
                       as: WorkspaceReply<Empty>.self)
    precondition(setup?.ok == true)
    struct Engine: Decodable {
      let enabled: Bool
      let node: String
      let healthy: Bool
    }
    let config = decode(dc_extensions_call(handle!.raw, encoded(["op":"compat.status"]), nil),
                        as: WorkspaceReply<Engine>.self)!.data!
    precondition(config.enabled && config.node.hasPrefix("/opt/homebrew/"))
    let enabled = decode(dc_extensions_call(handle!.raw, encoded(["op":"compat.enable","node":config.node]), nil),
                         as: WorkspaceReply<Engine>.self)!.data!
    precondition(enabled.healthy)
    print("COMPAT READY", enabled.node, enabled.healthy)
    let count = panels.count
    if projection {
      let reply = await run("request", "code-projection", port: port, ptc: true, action: "deny")
      precondition(reply == "completed" && panels.count == count)
      print("PASS B09 Swift and native C tool selection")
      return
    }
    let read = await run("request", "code-read", port: port, ptc: true, action: "deny")
    precondition(read == "completed" && panels.count == count)
    let denied = await run("request", "code-deny", port: port, ptc: true, action: "deny")
    precondition(denied == "completed" && panels.count == count + 1)
    print("PASS B09 only run_code, read returned, nested write declined")
  }
}

struct Empty: Decodable {}

@main struct Probe {
  @MainActor static func main() async {
    setbuf(stdout, nil)
    let args = CommandLine.arguments
    precondition(args.count == 6)
    let root = URL(fileURLWithPath: args[2]).standardizedFileURL
    precondition(root.path.contains("/.tmp/q23-permissions/tmp/") && root.lastPathComponent == "profiles")
    _ = NSApplication.shared
    let changed = NSApp.setActivationPolicy(.prohibited)
    print("ACTIVATION", changed, NSApp.activationPolicy().rawValue, NSApp.isActive)
    precondition(NSApp.activationPolicy() == .prohibited && !NSApp.isActive)
    let host = WorkspaceStore(root.path, root.deletingLastPathComponent().appendingPathComponent("work").path)
    let port = Int(args[3])!
    switch args[1] {
    case "buttons": host.buttons()
    case "tasks": await host.tasks(port: port)
    case "code", "surface": await host.code(port: port, assets: args[4], projection: args[1] == "surface")
    case "shell": host.unsupportedShell()
    case "on": host.supportedShell(false, save: true)
    case "off": host.supportedShell(true, save: true)
    case "enabled": host.supportedShell(true, save: false)
    case "disabled": host.supportedShell(false, save: false)
    case "shell-deny":
      host.supportedShell(true, save: false)
      let state = await host.run("agent", "shell-deny", port: port, ptc: false, action: "deny")
      print("SHELL DENIAL", state, host.panels.count)
      precondition(state == "denied" && host.panels.count == 1)
    case "no-helper":
      host.unsupportedShell()
      let state = await host.run("agent", "shell-deny", port: port, ptc: false, action: "deny")
      print("SHELL NO BUNDLE", state, host.panels.count)
      precondition(state == "completed" && host.panels.isEmpty)
    case "close-request", "close-agent":
      // 固定的空会话 ID 没有对应进程，关闭请求不会启动会话或运行命令。
      let manual = args[1] == "close-request"
      let state = await host.run(manual ? "request" : "agent", "close-absent", port: port, ptc: false, action: "deny")
      print("CLOSE ABSENT", args[1], state, host.panels.count)
      precondition(manual ? state == "denied" && host.panels.count == 1 : state == "failed" && host.panels.isEmpty)
    case "accounts", "batch", "rotation", "speech", "locked", "rollback":
      await host.accounts(port: port, flag: args[5])
    default: fatalError()
    }
    precondition(NSApp.windows.allSatisfy { !$0.isVisible })
    print("PASS HIDDEN", args[1], "visible windows 0")
    host.handle = nil
  }
}

extension WorkspaceStore {
  private func accountRows() -> [PlatformGrant] {
    var rows: [PlatformGrant]?
    readLocalView(["op": "grants.platform.page", "limit": 200], as: PlatformGrantPage.self) {
      precondition($0.ok && $0.data?.nextCursor == nil)
      rows = $0.data?.items
    }
    return rows!
  }

  private func attempts(_ id: String) -> [RevocationAttempt] {
    var rows: [RevocationAttempt]?
    readLocalView(["op": "grants.platform.attempts", "id": id], as: [RevocationAttempt].self) {
      precondition($0.ok)
      rows = $0.data
    }
    return rows!
  }

  private func submitRevoke(_ row: PlatformGrant) async -> Bool {
    await withCheckedContinuation { result in
      revokePlatformGrant(row) { result.resume(returning: $0.ok) }
    }
  }

  func accounts(port: Int, flag: String) async {
    let mode = CommandLine.arguments[1]
    if mode == "speech" {
      // 只有本测试的语音条目可进入此分支，生产适配器明确返回手动处理，不触发系统重置。
      let rows = accountRows()
      precondition(rows.count == 1 && rows[0].id == "q23-synthetic-speech" && rows[0].chat == "a")
      let row = rows[0]
      precondition(row.protocolName == "macos-tcc" && row.state == "needs_user" && row.generation == 0)
      let sent = await submitRevoke(row)
      let stale = await submitRevoke(row)
      let latest = accountRows()[0]
      precondition(sent && !stale && latest.generation == 1 && latest.state == "needs_user")
      precondition(attempts(row.id).map(\.state) == ["needs_user"] && fixtureVault.isEmpty && removed.isEmpty)
      print("PASS B11 synthetic speech, manual handling, generation rejection, no system operation")
      return
    }
    precondition(accountRows().isEmpty && fixtureVault.isEmpty && removed.isEmpty)
    if mode == "rollback" {
      for variant in ["same", "rotate", "locked", "unicode", "save-failed"] {
        rollbackVariant = variant
        silentReadFails = variant == "locked"
        let previous = Set(writes.keys)
        let ok: Bool = await withCheckedContinuation { result in
          // 合成库中不存在此聊天，写入凭据后的登记必然失败。
          recordAccount(chat: "absent", name: "Fixture", endpoint: "https://127.0.0.1:\(port)/ok",
                        token: "t\u{00E9}st") { result.resume(returning: $0) }
        }
        let keys = Set(writes.keys).subtracting(previous)
        precondition(!ok && keys.count == 1 && accountRows().isEmpty)
        let key = keys.first!, shouldClear = variant == "same"
        let flags = reads[key] ?? []
        precondition(flags == (variant == "save-failed" ? [] : [false]))
        precondition(writes[key] == (shouldClear ? [false, false] : [false]))
        precondition(removed.filter { $0 == key }.count == (shouldClear ? 1 : 0))
        precondition((fixtureVault[key] == nil) == (shouldClear || variant == "save-failed"))
        if variant == "rotate" { precondition(fixtureVault[key] == "replacement") }
        print("PASS ROLLBACK", variant, "reads", flags, "writes", writes[key]!, "cleared", shouldClear)
      }
      precondition(removed.count == 1 && fixtureVault.count == 3)
      return
    }
    if mode == "rotation" {
      precondition(flag == URL(fileURLWithPath: root).deletingLastPathComponent().appendingPathComponent("signal").path)
      rotationFile = flag
    }
    func add(_ route: String, _ chat: String) async -> PlatformGrant {
      let old = Set(accountRows().map(\.id))
      let ok: Bool = await withCheckedContinuation { result in
        recordAccount(chat: chat, name: "Fixture \(old.count)", endpoint: "https://127.0.0.1:\(port)/\(route)",
                      token: "test-only") { result.resume(returning: $0) }
      }
      let rows = accountRows().filter { !old.contains($0.id) }
      precondition(ok && rows.count == 1)
      let row = rows[0]
      precondition(row.chat == chat && row.state == "active" && row.generation == 0)
      precondition(row.protocolName == "oauth-revocation" && attempts(row.id).isEmpty)
      return row
    }
    if mode == "batch" {
      for chat in ["a","b","a"] { _ = await add("batch", chat) }
      let batch = makeApplicationGrantBatch()
      batch.prepare()
      precondition(batch.phase == .review && batch.targets.count == 3)
      precondition(Set(batch.targets.map(\.chat)) == ["a", "b"])
      precondition(accountRows().allSatisfy { attempts($0.id).isEmpty })
      batch.confirm()
      precondition(batch.phase == .running && batch.current != nil)
      batch.stopRemaining()
      for _ in 0..<400 where batch.phase == .running { try? await Task.sleep(nanoseconds: 25_000_000) }
      print("BATCH", batch.summary, batch.issue)
      precondition(batch.phase == .done && batch.stopped && batch.results.count == 3)
      precondition(batch.results[0].disposition == .needsReview && batch.results[0].retryable)
      precondition(batch.results.dropFirst().allSatisfy { $0.disposition == .skipped })
      let recovery = batch.recovery(for: batch.results[0].target)
      precondition(recovery.phase == .review && recovery.scopedRecovery && recovery.targets.count == 1)
      precondition(recovery.targets[0].id == batch.results[0].target.id)
      precondition(accountRows().flatMap { attempts($0.id) }.map(\.state) == ["retry"])
      precondition(fixtureVault.count == 3 && removed.isEmpty)
      print("PASS B11 batch stopped, only the first account contacted, scoped retry preview read only")
      return
    }
    let routes = mode == "rotation" ? ["rotate"] : mode == "locked" ? ["locked"] : ["retry", "manual", "ok", "missing"]
    for route in routes {
      let original = await add(route, route == "manual" ? "b" : "a")
      let key = accountKey(original.id)
      if route == "missing" { fixtureVault.removeValue(forKey: key) }
      silentReadFails = route == "locked"
      let before = fixtureVault[key]
      let sent = await submitRevoke(original)
      let current = accountRows().first { $0.id == original.id }!
      let audit = attempts(original.id)
      print("REVOKE", route, sent, current.state, current.generation ?? -1, audit.map(\.state), removed.count)
      let expected = ["retry":"retry", "missing":"needs_user", "manual":"needs_user"][route] ?? "revoked"
      precondition(sent && current.state == expected && current.generation == 1)
      precondition(audit.map(\.state) == [expected] && audit.map(\.generation) == [1])
      let expectedReads = expected == "revoked" ? [false, false] : [false]
      precondition(reads[key] == expectedReads)
      precondition(writes[key] == (route == "ok" ? [false, false] : [false]))
      let clears = removed.filter { $0 == key }.count
      precondition(clears == (route == "ok" ? 1 : 0))
      print("CLEANUP", route, "reads", reads[key]!, "writes", writes[key]!, "clears", clears)
      if route == "rotate" {
        let updated = try! String(contentsOfFile: flag, encoding: .utf8)
        let preserved = updated.contains("replacement")
        print("ROTATION preserved", preserved, "cleared", removed.contains(key))
        precondition(preserved && !removed.contains(key))
      } else {
        precondition(removed.contains(key) == (route == "ok"))
        if route == "locked" { precondition(before != nil && fixtureVault[key] == before) }
        else { precondition((fixtureVault[key] != nil) == ["retry","manual"].contains(route)) }
      }
      let stale = await submitRevoke(original)
      precondition(!stale && attempts(original.id).count == 1)
      precondition(reads[key] == expectedReads + [false] && removed.filter { $0 == key }.count == clears)
      print("PASS B11 generation rejected", route)
    }
  }
}
