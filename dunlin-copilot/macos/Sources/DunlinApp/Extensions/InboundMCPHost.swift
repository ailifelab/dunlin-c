import AppKit
import CDesktop
import Foundation

// The GUI remains the sole store owner. Worker callbacks only touch this locked
// service reference; they never enter SwiftUI, read settings or resolve a key.
final class NativeMCPService: @unchecked Sendable {
  private let lock = NSLock()
  private var raw: OpaquePointer?
  // 本机消息入口借用宿主，只在服务线程全部退出后释放最后一份引用。
  private var inboxOwner: NativeStoreReference?
  init?(_ directory: URL, owner: NativeStoreReference) {
    raw = dc_native_service_open_modes(directory.path, ProcessInfo.processInfo.arguments.contains("--mcp-server") ? 1 : 0, 1)
    guard let raw else { return nil }
    guard dc_native_service_set_inbox(raw, owner.raw, dc_desktop_command_inbox) != 0 else {
      close()
      return nil
    }
    inboxOwner = owner
  }
  deinit { close() }
  func close() {
    lock.lock()
    if let raw { dc_native_service_close(raw) }
    raw = nil
    inboxOwner = nil
    lock.unlock()
  }
  func takeControl() -> Data? {
    lock.lock(); defer { lock.unlock() }
    guard let raw, let text = dc_owner_take_helper(raw) else { return nil }
    defer { dc_free(text) }
    return Data(String(cString: text).utf8)
  }
  func take() -> [String:String]? {
    lock.lock(); defer { lock.unlock() }
    guard let raw, let text = dc_native_service_take(raw) else { return nil }
    defer { dc_free(text) }
    return try? JSONDecoder().decode([String:String].self, from: Data(String(cString:text).utf8))
  }
  func catalog(_ value: [String:Any]?, ready: Bool) -> Bool {
    let data = value.flatMap { try? JSONSerialization.data(withJSONObject:$0) }
    let text = data.flatMap { String(data:$0,encoding:.utf8) }
    lock.lock(); defer { lock.unlock() }
    guard let raw else { return false }
    // 编码失败也要通知服务撤销旧目录，不能只暂停本端取任务。
    guard let text else { _ = dc_native_service_catalog(raw,nil,0); return false }
    return dc_native_service_catalog(raw,text,ready ? 1:0) != 0
  }
  func bind(_ task:String, chat:String, model:String, project:String) -> Bool {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return false }
    return dc_native_service_bind(raw,task,chat,model,project) != 0
  }
  @discardableResult
  func phase(_ task:String, _ phase:String) -> Bool {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return false }
    return dc_native_service_progress(raw,task,phase) != 0
  }
  func cancelled(_ task:String) -> Bool {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return true }
    return dc_native_service_cancelled(raw,task) != 0
  }
  func beginReview(_ task:String, tool:String, arguments:String) -> Bool {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return false }
    return dc_native_service_review_begin(raw,task,tool,arguments,120_000) != 0
  }
  func pollReview(_ task:String, cancelled:Bool) -> Int32 {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return 0 }
    return dc_native_service_review_poll(raw,task,cancelled ? 1 : 0)
  }
  func finish(_ task:String, state:String, text:String = "", redacted:Bool = false, diagnostic:String? = nil) {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return }
    text.withCString {
      _ = dc_native_service_finish_with_diagnostic(raw,task,state,$0,text.utf8.count,redacted ? 1:0,diagnostic)
    }
  }
}
struct NativeMCPRun: Sendable {
  let service: NativeMCPService
  let task: String
  let tools: String
  var followupBasis: String? = nil
  var delivery: String? = nil
  var turnInput: String? = nil
  var commandInput = false
  var terminalReview = false
  var reviewExceptionsInTerminal = false
  var ptcOnly = false
  var persistentShell = false
  func finish(_ result:[String:String], secret:String) {
    let status = result["status"] ?? "unknown"
    let state = status == "round_paused" ? "waiting_budget" : ["completed","cancelled","unknown"].contains(status) ? status : "failed"
    // 仅由共享 C 宿主核实的清单和传输中断报告可返回给原命令。
    let text: String
    switch (status, result["text"]) {
    case ("denied", "Local project command helper failed code signature validation"):
      text = "Local command helper signature validation failed. The command did not run."
    case ("completed", let response):
      text = response ?? ""
    case ("failed", _) where result["turnInputError"] != nil:
      text = "Turn selection unavailable. Preview project files again and check original text and model context."
    case ("failed", let report?) where commandInput && ["blocked", "transport"].contains(result["taskReport"] ?? ""):
      text = report
    default:
      text = "Native turn status: \(status)"
    }
    let safe = secret.isEmpty ? text : text.replacingOccurrences(of:secret,with:"[credential redacted]")
    service.finish(task,state:state,text:safe,redacted:safe != text,diagnostic:result["turnDiagnostic"])
  }
}
@MainActor final class NativeMCPHost {
  private struct PublicProject: Equatable {
    let id, name: String
    let available: Bool
  }
  weak var store: WorkspaceStore?
  let service: NativeMCPService
  private let epoch: Int64
  private let directory: URL
  private struct Publication: Equatable {
    let revision: Int64
    let projects: [PublicProject]
    let ready: Bool
  }
  private var published: Publication?
  private var rejected: (key: Publication, retryAt: TimeInterval)?
  private var timer: Timer?
  private var pending: (work:[String:String], chat:String?, since:Date, revision:Int64, projectRevision:Int?)?
  private var active: String?

  private struct NarrowRequest: Decodable, Equatable {
    let id, identity, chat, action: String
    let epoch: Int64
  }
  // 单次交接只在当前宿主内有效。弱引用不延长工作线程控制对象的生命周期。
  private struct Offer {
    let request: NarrowRequest
    let task: String?
    weak var control: NativeLivePermissions?
    let current: @MainActor (WorkspaceStore) -> NativeLivePermissions?
    let deadline: ContinuousClock.Instant
  }
  private var offer: Offer?

  private func permissionOwner(_ store: WorkspaceStore) -> String? {
    guard store.inboundMCP === self, store.directory == directory, store.identityEpoch == epoch,
          let identity = store.currentIdentity, identity.epoch == epoch, identity.directory == directory.path,
          !identity.hidden, !store.guestLocked, store.handle != nil, store.pendingIdentitySwitch == nil,
          !store.terminating, !store.workspaceTransitioning else { return nil }
    return identity.id
  }

  // 两个入口检查同一宿主的排队和占用状态。接收控制请求不代表已执行或已取消。
  func submitHelperControl(_ request: NativeHelperControl) -> Bool {
    guard let store, request.epoch == epoch, request.identity == permissionOwner(store),
          request.action == "cancel" || (request.action == "run" && active == nil && pending == nil)
    else { return false }
    store.handleHelperControl(request, allowRun: active == nil && pending == nil)
    return true
  }

  func copyNarrowCommand(chat: String, task: String?, control: NativeLivePermissions,
                         current: @escaping @MainActor (WorkspaceStore) -> NativeLivePermissions?) {
    guard let store, let identity = permissionOwner(store), current(store) === control,
          let binary = Bundle.main.executableURL?.deletingLastPathComponent().appendingPathComponent("dunlin"),
          [identity, chat].allSatisfy({ !$0.isEmpty && $0.utf8.count <= 64 &&
            $0.utf8.allSatisfy { (48...57).contains($0) || (65...90).contains($0) ||
              (97...122).contains($0) || $0 == 45 || $0 == 95 } }) else { return }
    let id = UUID().uuidString.lowercased().replacingOccurrences(of: "-", with: "")
    let request = NarrowRequest(id: id, identity: identity, chat: chat, action: "narrow", epoch: epoch)
    offer = nil
    let board = NSPasteboard.general
    board.clearContents()
    func quote(_ path: String) -> String { "'" + path.replacingOccurrences(of: "'", with: "'\\''") + "'" }
    let prefix = "\(quote(binary.path)) --desktop-data \(quote(store.rootDirectory.path))"
    if board.setString("\(prefix) --identity \(identity) permissions \(chat) request@\(id)", forType: .string) {
      offer = Offer(request: request, task: task, control: control, current: current, deadline: .now + .seconds(60))
    }
  }

  private func review(_ request: NarrowRequest, store: WorkspaceStore) {
    guard let ticket = offer, ticket.request == request else { return }
    offer = nil
    func valid() -> NativeLivePermissions? {
      guard permissionOwner(store) == request.identity, ContinuousClock.now < ticket.deadline,
            let control = ticket.control, ticket.current(store) === control,
            let mode = dc_live_permissions_get(control.raw), String(cString: mode) != "request" else { return nil }
      return control
    }
    guard valid() != nil, let window = NSApp.mainWindow, window.attachedSheet == nil else { return }
    let alert = NSAlert()
    alert.messageText = appText("inbound_mcphost.operation_only_read_0ec2911e1")
    let scope = ticket.task.map { appText("inbound_mcphost.collaborative_missions_87293dd67", "\($0)") } ?? appText("agent_collaboration.normal_chat_3a7d27ba0")
    alert.informativeText = appText("inbound_mcphost.chat_effective_e8d7eec43", "\(request.identity)", "\(request.chat)", "\(scope)")
    alert.addButton(withTitle: appText("common.cancel"))
    alert.addButton(withTitle: appText("inbound_mcphost.bind_permissions_1010706e8"))
    NSApp.activate()
    alert.beginSheetModal(for: window) { response in
      guard response == .alertSecondButtonReturn, let control = valid(),
            dc_live_permissions_set(control.raw, "request") != 0 else { return }
      store.objectWillChange.send()
    }
  }
  init?(_ store:WorkspaceStore) {
    guard let owner = store.handle, let service = NativeMCPService(store.directory, owner: owner) else { return nil }
    self.store = store; self.service = service
    epoch = store.identityEpoch; directory = store.directory
    let timer = Timer(timeInterval:0.15,repeats:true) { [weak self] _ in
      MainActor.assumeIsolated { self?.tick() }
    }
    self.timer = timer; RunLoop.main.add(timer,forMode:.common)
  }
  func close() {
    offer = nil
    timer?.invalidate(); timer = nil
    if let task = pending?.work["id"] {
      service.finish(task,state:service.cancelled(task) ? "cancelled":"failed")
    }
    pending = nil; published = nil; rejected = nil; service.close()
  }
  private func publish(_ store:WorkspaceStore, ready:Bool) -> Bool {
    guard store.identityEpoch == epoch, store.directory == directory, store.configurationReady, store.handle != nil else {
      if published != nil { _ = service.catalog(nil,ready:false); published = nil }
      rejected = nil
      return false
    }
    // 供应商和模型由同一配置版本提交。项目可独立变更，只缓存公开字段。
    let projects = store.projects.map { PublicProject(id:$0.id,name:$0.name,available:$0.available) }
    let key = Publication(revision: store.configRevision, projects: projects, ready: ready)
    if published == key { return ready }
    // 一次失败在下次轮询立刻重试。连续失败时避免每 150 毫秒重编码全部模型。
    // 配置、项目和就绪状态变化不等待旧计时，等待中仍处理取消和终态。
    let now = ProcessInfo.processInfo.systemUptime
    let retrying = rejected?.key == key
    if retrying, let rejected, now < rejected.retryAt { return false }
    let models = store.profiles.map { model -> [String:String] in
      var row = ["id":model.id,"name":model.name,"model":model.model]
      if let provider = model.providerID, !provider.isEmpty { row["providerID"] = provider }
      return row
    }
    let providers = store.providers.map { provider -> [String:String] in
      var row = ["id":provider.id,"name":provider.name]
      if let route = provider.routeID { row["routeID"] = route }
      return row
    }
    let rows = projects.map { ["id":$0.id,"name":$0.name,"available":$0.available] as [String:Any] }
    guard service.catalog(["providers":providers,"models":models,"projects":rows],ready:ready) else {
      published = nil
      rejected = (key, retrying ? now + 2 : now)
      return false
    }
    rejected = nil
    published = key
    return ready
  }
  private func tick() {
    guard let store else { close(); return }
    let ready = publish(store,ready:!store.workspaceTransitioning && !store.terminating &&
      store.pendingIdentitySwitch == nil && !store.configSaving && !store.switchingModel && !store.projectSaving)
    if ready, store.identityEpoch == epoch, let data = service.takeControl() {
      if let request = try? JSONDecoder().decode(QuotaPauseRequest.self, from: data) {
        if permissionOwner(store) == request.identity { store.pauseQuotaFromCommand(request) }
      } else if let request = try? JSONDecoder().decode(NarrowRequest.self, from: data) {
        review(request, store: store)
      } else if let request = try? JSONDecoder().decode(NativeHelperControl.self, from: data) {
        _ = submitHelperControl(request)
      }
    }
    if let active {
      if service.cancelled(active) && store.busy && store.runMCPTaskID == active { store.stop() }
      if !store.busy { self.active = nil }
      return
    }
    if let pending {
      let work = pending.work, task = work["id"] ?? ""
      if service.cancelled(task) { service.finish(task,state:"cancelled"); self.pending = nil; return }
      // 已取出的任务不能在另一个模型版本下继续绑定。取消和终态不受目录失败阻断。
      guard ready, pending.revision == store.configRevision else {
        service.finish(task,state:"failed",text:"Native selection or configuration changed; review in GUI")
        self.pending = nil; return
      }
      guard Date().timeIntervalSince(pending.since) < 15 else { service.finish(task,state:"failed",text:"Native chat could not become ready"); self.pending = nil; return }
      guard let chat = pending.chat, store.chats.contains(where:{$0.id == chat}), !store.messagesLoading, !store.creatingChat else { return }
      guard store.selected == chat, !store.busy, store.messageReadError == nil,
        store.profileID == work["resolved_model"], store.selectedChat?.unsupportedCheckpoint != true,
        let profile = store.profiles.first(where:{$0.id == store.profileID}),
        !profile.hasContextBudgetConflict
      else { service.finish(task,state:"failed",text:"Native selection or configuration changed; review in GUI"); self.pending = nil; return }
      let project = work["resolved_project"] ?? ""
      guard project.isEmpty || (store.currentProject?.id == project && store.currentProject?.available == true &&
        store.currentProject?.revision == pending.projectRevision &&
        (work["tools"] != "ask" || store.currentProject?.policy != "noTools")),
        service.bind(task,chat:chat,model:store.profileID,project:project) else {
        service.finish(task,state:"failed",text:"Native project or durable binding unavailable"); self.pending = nil; return
      }
      self.pending = nil
      store.run(input:work["operation"] == "continue" ? nil : work["prompt"],
                remote:NativeMCPRun(service:service,task:task,tools:work["tools"] ?? "none",
                                   followupBasis:work["followup_basis"],delivery:work["delivery"],
                                   turnInput:work["turn_input"],
                                   commandInput:work["origin"] == "command",
                                   terminalReview:work["approval"] == "terminal",
                                   reviewExceptionsInTerminal:work["approval"] == "saved",
                                   ptcOnly:work["ptc_only"] == "true",
                                   persistentShell:work["persistent_shell"] == "true"))
      if store.busy { active = task } else { service.finish(task,state:"failed",text:"Native run was not admitted") }
      return
    }
    guard ready, let work = service.take(), let task = work["id"] else { return }
    guard !store.busy, !store.creatingChat, !store.switchingModel, !store.checkingConnection, !store.configSaving,
      !store.attachmentInteraction, store.mediaCallID == nil, !store.agentQueueRunning else {
      service.finish(task,state:"failed",text:"Native GUI is busy; submit a new request after review"); return
    }
    var command = work
    let continuing = work["operation"] == "continue"
    let followup = work["operation"] == "followup"
    let existingChat = followup ? work["target_chat_id"] : continuing ? work["chat_id"] : nil
    var model = continuing ? work["bound_model_id"] ?? "" : (work["model_id"].flatMap { $0.isEmpty ? nil:$0 } ?? store.defaultProfileID)
    var project = continuing ? work["bound_project_id"] ?? "" : work["project_id"] ?? ""
    if followup {
      guard let existingChat, let binding = followupBinding(store,chat:existingChat),
            let selectedModel = binding["model"], let selectedProject = binding["project"],
            let basis = binding["basis"] else {
        service.finish(task,state:"failed",text:"Native chat is unavailable or needs review"); return
      }
      model = selectedModel; project = selectedProject; command["followup_basis"] = basis
    }
    guard store.profiles.contains(where:{$0.id == model}), work["ptc_only"] != "true" || !project.isEmpty,
      project.isEmpty || store.projects.contains(where:{$0.id == project && $0.available}),
      work["tools"] != "ask" || (work["origin"] == "command" && project.isEmpty) || store.projects.contains(where:{$0.id == project && $0.available && $0.policy != "noTools"}) else {
      service.finish(task,state:"failed",text:"Registered model or project unavailable"); return
    }
    command["resolved_model"] = model; command["resolved_project"] = project
    pending = (command,nil,Date(),store.configRevision,store.projects.first(where:{$0.id == project})?.revision)
    if continuing || followup {
      guard let chat = existingChat, store.chats.contains(where:{$0.id == chat && $0.active == continuing}) else { service.finish(task,state:"failed",text:"Bound native chat unavailable"); pending = nil; return }
      store.selected = chat; store.selectChat(from:nil,to:chat); store.profileID = model
      pending?.chat = chat
    } else {
      let path = store.projects.first(where:{$0.id == project})?.path ?? ""
      store.newChat(workspace:path,modelOverride:model,fromExternalTask:true) { [weak self] chat in
        guard let self, self.pending?.work["id"] == task else { return }
        if let chat { self.pending?.chat = chat } else { self.service.finish(task,state:"failed",text:"Native chat creation failed"); self.pending = nil }
      }
    }
  }
  private func followupBinding(_ store: WorkspaceStore, chat: String) -> [String:String]? {
    let request = ["op":"native.followup.basis","chat":chat]
    guard let data = try? JSONEncoder().encode(request), let body = String(data:data,encoding:.utf8),
          let raw = dc_read_view(store.directory.path,body) else { return nil }
    defer { dc_free(raw) }
    let reply = try? JSONDecoder().decode(WorkspaceReply<[String:String]>.self, from:Data(String(cString:raw).utf8))
    return reply?.ok == true ? reply?.data : nil
  }
}
extension WorkspaceStore {
  func startInboundMCP() {
    guard handle != nil, inboundMCP == nil else { return }
    inboundMCP = NativeMCPHost(self)
    if inboundMCP == nil { error = appText("inbound_mcphost.couldnt_start_local_command_service_1c48f325d") }
  }
  func stopInboundMCP() { inboundMCP?.close(); inboundMCP = nil }
}
