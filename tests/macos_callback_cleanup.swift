import Foundation
import AppKit
import Combine
import CDesktop

// 由同名 Python 入口注入生产片段。只替代外部事件源、窗口和无关的数据展示。
// 注入公共类型

private let mode = CommandLine.arguments[1]
private func finish(_ ok: Bool) -> Never {
  print(ok ? "PASS" : "FAIL", mode)
  exit(ok ? 0 : 1)
}

struct WorkspaceReply<T: Decodable>: Decodable { let ok: Bool; let error: String?; let data: T? }
typealias ExtensionRow = String
struct ExtensionFault: Decodable { let id: Int64 }
func extensionReason(_ code: String) -> String { code }

// 只产生同步进度事件。退出仍由真实桌面库在同一串行队列处理。
func dc_extensions_call(_ owner: OpaquePointer, _ raw: String,
                        _ hooks: UnsafePointer<dc_hooks>) -> UnsafeMutablePointer<CChar>? {
  if raw.contains("compat.enable") {
    let h = hooks.pointee
    h.event!(h.user, "compat.progress", #"{"received":1,"total":2}"#)
    return strdup(h.cancelled!(h.user) != 0 ? #"{"ok":false,"error":"cancelled"}"# : #"{"ok":true}"#)
  }
  precondition(raw.contains("extensions.quiesce") || raw.contains("extensions.list") || raw.contains("extensions.faults"))
  return CDesktop.dc_extensions_call(owner, raw, hooks)
}

@MainActor private final class DownloadStore {
  let identityEpoch: Int64 = 1
  var busy = false
  var extensionHealthTimer: Timer?
  var extensionHealthRequest: UUID?
  var extensionHealthEpoch: Int64?
  var extensionLastFault: Int64?
  var configurationWorker: NativeStoreReference?
  var handle: NativeStoreReference? = NativeStoreReference(raw: dc_open(CommandLine.arguments[2])!)
  let configurationQueue = DispatchQueue(label: "test.configuration")
  let queue = DispatchQueue(label: "test.owner")
  var localIndexWorker: Callbacks?
  func cancelLocalQuery() {}
  // 注入退出状态
  // 注入扩展请求

  var downloadPaused = false
  var cancel: Callbacks? = Callbacks()
  func togglePause() {
    let store = self
    // 注入暂停按钮
  }
  weak var weakBox: Callbacks?
  weak var weakGrant: NativeGrantCancellation?
  var completed = false, marker = false, intervened = false

  func begin() {
    weakBox = cancel
    weakGrant = cancel!.grantCancellation
    let shouldCancel = mode == "paused" || mode == "chat-quit"
    if mode != "normal" { togglePause() }
    if mode == "resumed" { togglePause() }
    precondition(downloadPaused == shouldCancel)
    extensionRequest(["op":"compat.enable"], as: JSONValue.self, cancel: cancel, event: { _ in
      self.queue.async { DispatchQueue.main.async { self.marker = true } }
      if mode == "chat-quit" {
        self.quittingChats = true
        if self.cancel?.isCancelled() != true { self.intervened = true }
      }
      self.preparePluginTermination { error in
        precondition(error == nil && self.completed && self.marker)
        self.queue.async { DispatchQueue.main.async { self.inspect() } }
      }
      // 旧实现不会唤醒等待者。仅为回收失败样本补发取消，并把干预计入失败。
      if shouldCancel && self.cancel?.isCancelled() != true {
        self.intervened = true
        self.cancel?.cancel()
      }
    }) { result in
      precondition(!self.completed && (shouldCancel ? result.error == "cancelled" : result.ok))
      self.completed = true
      self.cancel = nil
    }
  }

  func inspect() {
    print("quit replied after settlement", completed, "queue marker", marker,
          "needed intervention", intervened, "alive", weakBox != nil, weakGrant != nil)
    handle = nil
    finish(!intervened && weakBox == nil && weakGrant == nil)
  }
}

struct ModelProfile { let id = "p", keychainID = "unused"; var credentialRevision: Int? }
struct Chat { var workspace: String?, title: String?, workspaceRevision: Int64? }
struct ModelRateWait {}
struct ProviderUsageSnapshot {}
struct ActiveToolSummary {}
struct ImageChecklistGrant {}
struct ToolGrantOrigin {}
struct ToolGrantExecution {}
class NativeLivePermissions {}
class DockerImageQuestion { enum Answer { case cancel }; func answer(_ answer: Answer) { preconditionFailure() } }
struct LocalDockerImage {
  static func requested(_ tool: String, _ args: String) -> String? { nil }
  static func inventory(_ raw: String) -> [Self] { preconditionFailure() }
}
final class Flag: @unchecked Sendable {
  private let lock = NSLock()
  private var stopped = false
  func request() { lock.lock(); stopped = true; lock.unlock() }
  func cancelled(_ id: String) -> Bool { lock.lock(); defer {lock.unlock()}; return stopped }
  func phase(_ id: String,_ value: String) {}
  func beginReview(_ id: String, tool: String, arguments: String) -> Bool { preconditionFailure() }
  func pollReview(_ id: String, cancelled: Bool) -> Int32 { preconditionFailure() }
}
struct RunInput { let service: Flag; let task = "synthetic"; let terminalReview = false }
struct Change { func send() {} }
struct Identity { var id: String; var name: String }
class NSWindow {
  var identifier: NSUserInterfaceItemIdentifier?
  var isVisible = false
  var sheetParent: NSWindow?
  func setAccessibilityIdentifier(_ value: String) {}
  func orderOut(_ x: Any?) {}
  func endSheet(_ x: NSWindow, returnCode: NSApplication.ModalResponse) { preconditionFailure() }
}
class NSPanel: NSWindow {}
struct NoApplication { var windows: [NSWindow] { [] } }
@MainActor final class ToolApprovalPanel {
  let window = NSPanel()
  var informativeText = ""
  // 注入面板收尾
  }
}

@MainActor private final class RemoteStore {
  let NSApp = NoApplication()
  let objectWillChange = Change()
  let identityEpoch: Int64 = 1
  var selected: String? = "a"
  var stopping = false, busy = true
  var currentIdentity: Identity?
  var grants: [GrantRecord] = []
  var chatRuns = [String: ChatRun]()
  var active: String? = "synthetic"
  let service = Flag()
  let worker = DispatchQueue(label:"test.approval")
  weak var weakRun: ChatRun?
  weak var weakPanel: ToolApprovalPanel?
  weak var weakBox: Callbacks?
  weak var weakGrant: NativeGrantCancellation?
  var agentWorkers = [String: Callbacks](), helperWorkers = [String: Callbacks]()
  var agentQueueRunning = false, clearedOtherGoals = false
  var mediaCallID: String?
  func endMediaCall() { preconditionFailure() }
  func forgetRun(_ id: String) {}
  func cancelGoalWake() { clearedOtherGoals = true }
  func refreshAfterRetry(_ model: ModelProfile, chat: String) { preconditionFailure() }
  func publishRun() {}
  // 注入回合收尾

  func tick() {
    let store = self
    // 注入外部轮询
  }

  func reviewTool(_ tool: String, _ arguments: String, inventory: [LocalDockerImage], risk: String?, review: String?,
                  run: ChatRun, willPresent: () -> Void, completion: @escaping (Int32) -> Void) {
    let scopedClass: (TurnToolClass, String)? = nil
    let alert = ToolApprovalPanel()
    weakPanel = alert
    // 先安装审批完成闭包，再产生外部取消。主动交错主队列轮询与工作线程结算。
    DispatchQueue.main.async {
      precondition(self.weakRun?.approval != nil)
      self.service.request()
      if mode == "tick-first" { self.tick() }
    }
    // 注入工具审批完成
  }

  func begin() {
    let id = "a"
    let remote: RunInput? = RunInput(service: service)
    let run = ChatRun(chat:id, profile:ModelProfile(), row:nil, remoteTask:remote!.task, foreground:false,
                      scheduled:false, epoch:identityEpoch, livePermissions:nil, after:0)
    chatRuns[id] = run
    let runEpoch = identityEpoch, uiRun = run.id
    weakRun = run
    weakBox = run.callbacks
    weakGrant = run.callbacks.grantCancellation
    // 注入工具等待
    worker.async {
      let result = box.approve("synthetic_review", "{}")
      precondition(result == 0)
      DispatchQueue.main.async {
        precondition(self.chatRuns[id]?.id == uiRun)
        self.endChatRun(id)
        self.tick()
        self.worker.async { DispatchQueue.main.async { self.inspect() } }
      }
    }
  }

  func inspect() {
    let alive = [weakRun != nil, weakPanel != nil, weakBox != nil, weakGrant != nil]
    print("after settlement [run, panel, callbacks, grant]", alive, "cleared other goals", clearedOtherGoals)
    precondition(!busy && chatRuns.isEmpty && active == nil && mcpReviewAlert == nil)
    // 同一聊天新回合和迟到的旧任务轮询不得互相影响。
    let next = ChatRun(chat:"a", profile:ModelProfile(), row:nil, remoteTask:"next", foreground:false,
                       scheduled:false, epoch:identityEpoch, livePermissions:nil, after:0)
    chatRuns[next.chat] = next
    busy = true
    active = "synthetic"
    tick()
    weakPanel?.cancel()
    precondition(!next.callbacks.isCancelled() && grants.allSatisfy { !$0.allowed })
    finish(!alive.contains(true) && !clearedOtherGoals && grants.count == 1)
  }
}

struct AgentJob { let id: String; let chat = "b", task = "test"; let native = false }
struct AgentJobOrigin { let chat = "", task = "" }
struct Origin { func take() -> AgentJobOrigin? { nil } }
struct Target { let worker: Callbacks }

@MainActor private final class PendingStore {
  let workerQueue = DispatchQueue(label:"probe.wait")
  var agentWorkers = ["first":Callbacks()]
  var agentApprovalRequests = [AgentApprovalRequest]()
  var agentActiveApproval: (request: AgentApprovalRequest,cancel:()->Void)?
  var agentApprovalPresenting = true
  var manualAgentPermissions: Target?
  var agentWorkflowActivity = [String:String](), agentLiveText = [String:String](), agentWorkerProjects = [String:String]()
  var agentSourceRevision = [String:Int]()
  var agentLiveTruncated = Set<String>(), agentRunningIDs = Set<String>(), nativeAgentFailures = Set<String>()
  var helperWorkers = [String:Callbacks]()
  var pendingIdentitySwitch: String?
  var busy = true, stopping = false, agentQueueRunning = true
  var agentError = ""
  func workflowStopNotice(requested: Bool,status:String,detail:String) -> String? { preconditionFailure() }
  func publishWorkflowStop(_ notice: String,chat:String) { preconditionFailure() }
  func reloadAgentJobs() {}
  func reload() { preconditionFailure() }
  func loadMessages() { preconditionFailure() }
  func prepareIndex() { preconditionFailure() }
  func reloadGrants() { preconditionFailure() }
  func reloadReceipts() { preconditionFailure() }
  func startNativePluginJobs() { preconditionFailure() }
  weak var second: Callbacks?
  weak var request: AgentApprovalRequest?
  weak var grant: NativeGrantCancellation?
  weak var replacement: Callbacks?
  func begin() {
    let first = agentWorkers["first"]!
    agentActiveApproval = (AgentApprovalRequest(worker: first,job:AgentJob(id:"first"),tool:"fixture",arguments:"{}",origin:nil)!,
                           { preconditionFailure() })
    let job = AgentJob(id:"second")
    let box = Callbacks(), approvalOrigin = Origin()
    second = box
    grant = box.grantCancellation
    agentWorkers[job.id] = box
    // 注入协作等待
    workerQueue.async {
      let result = box.approve("synthetic","{}")
      precondition(result == 0)
      let status = "cancelled", detail = ""
      // 注入协作返回
      self.workerQueue.async { DispatchQueue.main.async { self.inspect() } }
    }
    whenQueued()
  }

  func whenQueued() {
    if agentApprovalRequests.isEmpty {
      DispatchQueue.main.asyncAfter(deadline:.now() + .milliseconds(1)) { self.whenQueued() }
      return
    }
    request = agentApprovalRequests.first
    precondition(request?.worker === second)
    agentWorkers["second"]!.cancel()
    if mode == "replacement" {
      // 同一个任务标识已交给新执行器，旧执行器的结算稍后才回到主队列。
      let next = Callbacks()
      replacement = next
      agentWorkers["second"] = next
      agentApprovalRequests.append(AgentApprovalRequest(worker:next, job:AgentJob(id:"second"),
                                                      tool:"synthetic", arguments:"{}", origin:nil)!)
    }
  }
  // 注入协作收尾
  // 注入取出待审项
      preconditionFailure()
    }
  }
  func inspect() {
    let held = [request != nil, second != nil, grant != nil]
    print("cancelled second, pending approvals",agentApprovalRequests.count,"alive [request, callbacks, grant]",held)
    precondition(agentWorkers["first"]?.isCancelled() == false)
    precondition(agentApprovalPresenting && agentActiveApproval?.request.worker === agentWorkers["first"])
    if mode == "replacement" {
      let preserved = replacement != nil && agentWorkers["second"] === replacement &&
        agentApprovalRequests.count == 1 && agentApprovalRequests.first?.worker === replacement &&
        replacement?.isCancelled() == false && agentQueueRunning && agentError.isEmpty
      print("replacement preserved", preserved)
      replacement?.cancel()
      finish(preserved && !held.contains(true))
    }
    precondition(agentWorkers.count == 1)
    let released = !held.contains(true) && agentApprovalRequests.isEmpty
    agentActiveApproval?.request.finish(0)
    agentActiveApproval = nil
    agentApprovalPresenting = false
    presentAgentApproval()
    precondition(agentApprovalRequests.isEmpty)
    finish(released)
  }
}

@main struct Main {
  static func main() {
    DispatchQueue.main.async {
      switch mode {
      case "tick-first", "worker-first": RemoteStore().begin()
      case "pending", "replacement": PendingStore().begin()
      default: DownloadStore().begin()
      }
    }
    dispatchMain()
  }
}
