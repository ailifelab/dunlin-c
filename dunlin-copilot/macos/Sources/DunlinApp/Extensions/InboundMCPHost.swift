import AppKit
import CDesktop
import Foundation

// The GUI remains the sole store owner. Worker callbacks only touch this locked
// service reference; they never enter SwiftUI, read settings or resolve a key.
final class NativeMCPService: @unchecked Sendable {
  private let lock = NSLock()
  private var raw: OpaquePointer?
  init?(_ directory: URL) {
    raw = dc_native_service_open_modes(directory.path, ProcessInfo.processInfo.arguments.contains("--mcp-server") ? 1 : 0, 1)
    if raw == nil { return nil }
  }
  deinit { close() }
  func close() { lock.lock(); defer { lock.unlock() }; if let raw { dc_native_service_close(raw) }; raw = nil }
  func take() -> [String:String]? {
    lock.lock(); defer { lock.unlock() }
    guard let raw, let text = dc_native_service_take(raw) else { return nil }
    defer { dc_free(text) }
    return try? JSONDecoder().decode([String:String].self, from: Data(String(cString:text).utf8))
  }
  func catalog(_ value: [String:Any], ready: Bool) {
    guard let data = try? JSONSerialization.data(withJSONObject:value), let text = String(data:data,encoding:.utf8) else { return }
    lock.lock(); defer { lock.unlock() }; if let raw { _ = dc_native_service_catalog(raw,text,ready ? 1:0) }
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
  func finish(_ task:String, state:String, text:String = "", redacted:Bool = false) {
    lock.lock(); defer { lock.unlock() }; guard let raw else { return }
    text.withCString { _ = dc_native_service_finish(raw,task,state,$0,text.utf8.count,redacted ? 1:0) }
  }
}
struct NativeMCPRun: Sendable {
  let service: NativeMCPService
  let task: String
  let tools: String
  var followupBasis: String? = nil
  var terminalReview = false
  var ptcOnly = false
  func finish(_ result:[String:String], secret:String) {
    let status = result["status"] ?? "unknown"
    let state = status == "round_paused" ? "waiting_budget" : ["completed","cancelled","unknown"].contains(status) ? status : "failed"
    // Publish only a fixed message for the exact native pre-execution refusal.
    // Other failure details can contain credentials and stay in native audit.
    let text: String
    switch (status, result["text"]) {
    case ("denied", "Local project command helper failed code signature validation"):
      text = "Local command helper signature validation failed. The command did not run."
    case ("completed", let response):
      text = response ?? ""
    default:
      text = "Native turn status: \(status)"
    }
    let safe = secret.isEmpty ? text : text.replacingOccurrences(of:secret,with:"[credential redacted]")
    service.finish(task,state:state,text:safe,redacted:safe != text)
  }
}
@MainActor final class NativeMCPHost {
  weak var store: WorkspaceStore?
  let service: NativeMCPService
  private var timer: Timer?
  private var pending: (work:[String:String], chat:String?, since:Date)?
  private var active: String?
  init?(_ store:WorkspaceStore) {
    guard let service = NativeMCPService(store.directory) else { return nil }
    self.store = store; self.service = service
    let timer = Timer(timeInterval:0.15,repeats:true) { [weak self] _ in
      MainActor.assumeIsolated { self?.tick() }
    }
    self.timer = timer; RunLoop.main.add(timer,forMode:.common)
  }
  func close() { timer?.invalidate(); timer = nil; service.close() }
  private func tick() {
    guard let store else { close(); return }
    let ready = store.handle != nil && store.configurationReady && !store.workspaceTransitioning && !store.terminating
    let models = store.profiles.map { model -> [String:String] in
      var row = ["id":model.id,"name":model.name,"model":model.model]
      if let provider = model.providerID { row["providerID"] = provider }
      return row
    }
    let providers = store.providers.map { provider -> [String:String] in
      var row = ["id":provider.id,"name":provider.name]
      if let route = provider.routeID { row["routeID"] = route }
      return row
    }
    service.catalog(["providers":providers,"models":models,
                     "projects":store.projects.map { ["id":$0.id,"name":$0.name,"available":$0.available] as [String:Any] }],ready:ready)
    if let active {
      if service.cancelled(active) && store.busy && store.runMCPTaskID == active { store.stop(); store.mcpReviewAlert?.cancel() }
      if !store.busy { self.active = nil }
      return
    }
    if let pending {
      let work = pending.work, task = work["id"] ?? ""
      if service.cancelled(task) { service.finish(task,state:"cancelled"); self.pending = nil; return }
      guard Date().timeIntervalSince(pending.since) < 15 else { service.finish(task,state:"failed",text:"Native chat could not become ready"); self.pending = nil; return }
      guard let chat = pending.chat, store.chats.contains(where:{$0.id == chat}), !store.messagesLoading, !store.creatingChat else { return }
      guard store.selected == chat, !store.busy, ready, store.messageReadError == nil,
        store.profileID == work["resolved_model"], store.selectedChat?.unsupportedCheckpoint != true,
        let profile = store.profiles.first(where:{$0.id == store.profileID}),
        !profile.hasContextBudgetConflict
      else { service.finish(task,state:"failed",text:"Native selection or configuration changed; review in GUI"); self.pending = nil; return }
      let project = work["resolved_project"] ?? ""
      guard project.isEmpty || (store.currentProject?.id == project && store.currentProject?.available == true),
        service.bind(task,chat:chat,model:store.profileID,project:project) else {
        service.finish(task,state:"failed",text:"Native project or durable binding unavailable"); self.pending = nil; return
      }
      self.pending = nil
      store.run(input:work["operation"] == "continue" ? nil : work["prompt"],
                remote:NativeMCPRun(service:service,task:task,tools:work["tools"] ?? "none",
                                   followupBasis:work["followup_basis"],terminalReview:work["approval"] == "terminal",
                                   ptcOnly:work["ptc_only"] == "true"))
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
    pending = (command,nil,Date())
    if continuing || followup {
      guard let chat = existingChat, store.chats.contains(where:{$0.id == chat && $0.active == continuing}) else { service.finish(task,state:"failed",text:"Bound native chat unavailable"); pending = nil; return }
      store.selected = chat; store.selectChat(from:nil,to:chat); store.profileID = model
      pending?.chat = chat
    } else {
      let path = store.projects.first(where:{$0.id == project})?.path ?? ""
      store.newChat(workspace:path,modelOverride:model) { [weak self] chat in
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
    if inboundMCP == nil { error = "无法启动本机 Command 服务：请检查身份目录权限和服务占用。" }
  }
  func stopInboundMCP() { inboundMCP?.close(); inboundMCP = nil }
}
