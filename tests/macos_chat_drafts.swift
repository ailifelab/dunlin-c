import Foundation
import CDesktop
// 限额票据字段
// 恢复组合
struct Commit { let run: String }
struct WorkspaceReply<T: Decodable>: Decodable { let ok: Bool; let error: String?; let data: T? }
struct NoData: Decodable {}
struct ChatMetadata: Decodable { let draft: String; let model: String }
struct Message: Decodable { let sequence: Int?; let content: String }
struct Handle { let raw: OpaquePointer }
struct Chat { let id: String; var model = "profile", active = false }
struct ProjectRecord { let id: String; var model = "profile", available = false }
struct Submission { let text: String; let draftRevision: UUID? }
final class Callbacks {
  var cancelled = false
  func isCancelled() -> Bool { cancelled }
}
final class ChatRun {
  var childSummary: String?
  let chat: String, profile = "profile", credentialRevision: Int? = nil, workspaceRevision: Int64? = nil
  let callbacks = Callbacks(), id: UUID
  var cursor = ChatStreamCursor()
  var allowsChatNavigation = true, restartable = true, restartOnQuit = false, checkpointRun: String? = "synthetic"
  var live = "A 的实时回答", reasoning = "A 的思考", reasoningKind = "reasoning", model: String? = "profile"
  var activity = ["A 的进度"], runningTools = ["A 的工具"], compacting = true, rateWait: Int?
  init(_ key: String) { chat = key; id = cursor.start(after: -1) }
  func cancel() { callbacks.cancelled = true }
}
final class Store {
  var identityEpoch: Int64 = 1, selected: String?, preparedSelection: (epoch: Int64, chat: String?)?
  var route = "chat", conversationPage = "chat", profileID = "", defaultProfileID = "profile"
  var pendingIdentitySwitch: Int?, jumpToMessage: Int?
  var guestLocked = false, projectSaving = false
  var projects = [ProjectRecord(id: "proj")]
  var terminating = false, creatingChat = false, switchingModel = false, attachmentInteraction = false
  var draft = "", drafts = [String:String](), draftRevisions = [String:UUID](), draftSave: DispatchWorkItem?
  let draftQueue = DispatchQueue(label: "synthetic.drafts")
  var handle: Handle?, directory: URL, chats = ["a","b","c"].map { Chat(id:$0) }
  var currentIdentity: Chat? = Chat(id:"fixture"), currentProject: ProjectRecord?, profiles = [Chat(id:"profile")]
  var selectedChat: Chat? { chats.first { $0.id == selected } }
  var chatRuns: [String:ChatRun] = [:], busy = false, workspaceTransitioning = false
  var currentChildren: String?
  var messages = [Message](), messagesLoading = false, messageReadError: String?, error = ""
  var messageRequestID = UUID(), turnOutcomesRequest = UUID(), receiptRequestID = UUID(), grantRequestID = UUID()
  var toolFocusSequence: Int?, trajectoryRunFocus: String?, trajectoryCallFocus: String?, turnOutcomesError: String?
  var turnOutcomes = [String](), receiptRows = [String](), receiptMore = false, receiptError = "", selectedReceipt: String?
  var grantsLoading = false, grantOlderCursor: String?, selectedProject: String?, projectPage = ""
  var fileDirectory = "", projectFiles = [String](), openedDocument: String?
  var live = "", liveReasoning = "", liveReasoningKind = "", liveModelName: String?, rateWait: Int?
  var activity = [String](), activeToolSummary: String?, compactingChat: String?
  var launchRestarts = [ChatRestart](), quitRestarts = Set<String>(), quittingChats = false
  var agentWorkers = [String](), helperWorkers = [String](), mediaCallID: String?
  var goalChecks = [String:UUID](), goalWakes = [String:UUID](), followupChecks = [String:UUID]()
  var metadata = [() -> Void](), reads = [([Message]) -> Void]()
  init(_ dir: URL) { directory = dir; handle = Handle(raw:dc_open(dir.path)!) }
  func close() { draftSave?.cancel(); draftQueue.sync {}; dc_close(handle!.raw); handle = nil }
  func readLocalView(_ query: [String:String], as: [Message].Type, completion: @escaping (WorkspaceReply<[Message]>) -> Void) {
    reads.append { rows in completion(WorkspaceReply(ok:true,error:nil,data:rows)) }
  }
  func workspaceRequest(_ query:[String:String], as:ChatMetadata.Type, completion:@escaping (WorkspaceReply<ChatMetadata>)->Void) {
    let data = try! JSONSerialization.data(withJSONObject: query)
    let reply = decode(dc_workspace_request(handle!.raw,String(decoding:data,as:UTF8.self)),as:WorkspaceReply<ChatMetadata>.self)!
    precondition(reply.ok)
    let epoch = identityEpoch
    metadata.append { if self.identityEpoch == epoch { completion(reply) } }
  }
  func select(_ id: String) {
    let old = selected
    precondition(openChat(id))
    selectChat(from:old,to:id)
  }
  func delayed(_ run: ChatRun, commit: Commit) {
    // 迟到的提交
  }
  func flush() { let store = self
    // 退出前落盘
    draftQueue.sync {}
  }
  func remoteFinish(_ id:String) {
    // Command 追加经 remote.followupBasis 传入，不经过本地排队的 followup 参数。
    let restart: Int? = nil, scheduled: Int? = nil, followup: Int? = nil, goal: Int? = nil
    // 结算时落盘
  }
  func saveSettings() {}
  func cancelGoalWake(chat:String) {}
  func stop() { fatalError("非预期全局取消") }
  func resetAttachments() {}
  func invalidateProjectContent() {}
  func reloadPendingAttachment() {}
  func reloadReceipts() {}
  func reloadGrants(chat:String) {}
  func readFollowups(_ id:String) {}
  func reloadProjectReferences(_ project:ProjectRecord) {}
  func reloadProjects() {}
  func listProjectFiles(_ id:String) {}
  func publishRunIssue() {}
  func loadTaskProgress(chat:String) {}
  func loadTurnOutcomes(chat:String) {}
  func followupSubmission(for id:String)->Submission? { nil }
  func workspaceError(_ code:String?) -> String { code ?? "fixture" }
  func checkpoint(_ run:ChatRun) { rememberRun(run,token:run.checkpointRun!,exiting:false) }
  func returnDraft(_ input:String, chat:String) { restoreUnsentDraft(input,chat:chat) }
  // 生产方法
}
@main struct Lifecycle {
  static func main() {
    let mode = CommandLine.arguments[1], root = URL(fileURLWithPath:CommandLine.arguments[2])
    var store = Store(root)
    func fresh() { store.close(); store = Store(root) }
    func show(_ id:String) { store.select(id); store.metadata.removeFirst()() }
    if mode == "prepare" {
      try! RestartPolicyChecks.main()
      for id in ["a","b","c"] { precondition(dc_add_chat(store.handle!.raw,id,"新聊天","") != 0) }
      let request = #"{"op":"chats.update","id":"c","field":"model","value":"profile"}"#
      precondition(store.decode(dc_workspace_request(store.handle!.raw,request),as:WorkspaceReply<NoData>.self)?.ok == true)
      show("a")
      store.editDraft("A-私有")
      let oldA = store.reads.removeFirst()
      let a = ChatRun("a")
      store.chatRuns["a"] = a; store.busy = true
      show("b")
      precondition(store.draft.isEmpty && store.live.isEmpty && store.activeToolSummary == nil)
      store.editDraft("B-私有")
      let oldB = store.reads.removeFirst()
      show("a")
      precondition(store.draft == "A-私有" && store.live == a.live && store.activity == a.activity)
      let newA = store.reads.removeFirst()
      newA([Message(sequence:7,content:"A 已提交")])
      oldB([Message(sequence:99,content:"B 迟到")])
      oldA([Message(sequence:100,content:"旧 A 迟到")])
      precondition(store.messages.map(\.content) == ["A 已提交"])
      store.loadMessages()
      store.reads.removeFirst()([Message(sequence:6,content:"较短 A")])
      precondition(store.messages.first?.sequence == 7)
      show("c")
      store.returnDraft("未送达",chat:"a")
      precondition(store.draft.isEmpty && store.drafts["a"] == "A-私有")
      store.editDraft("C-私有")
      print("PASS A running, A/B/A/C switches, late A and B rejected, shorter snapshot rejected, no foreign live text")
      let b = ChatRun("b")
      store.chatRuns["b"] = b
      store.checkpoint(a); store.checkpoint(b)
      show("a")
      store.stopSelectedChat()
      store.delayed(a,commit:Commit(run:"late-after-cancel"))
      precondition(a.callbacks.isCancelled() && !b.callbacks.isCancelled())
      precondition(ChatRestart.pending(in:root).map(\.chat) == ["b"])
      precondition(store.pauseChatsForQuit() && b.callbacks.isCancelled())
      precondition(!a.restartOnQuit && b.restartOnQuit)
      store.flush()
      print("PASS stop selected A, ordinary quit B, only B left a restart ticket")
    } else if mode == "resume" {
      let tickets = ChatRestart.pending(in:root)
      precondition(tickets.map(\.chat) == ["b"] && tickets.first!.exiting)
      for id in ["c","b","a"] {
        show(id)
        precondition(store.draft == id.uppercased()+"-私有",id+" 草稿未恢复")
      }
      store.flush()
      print("PASS cold second process, C/B/A restored separate drafts, cancelled A not a restart candidate")
    } else if mode == "empty" {
      store.select("a")
      store.reads.removeFirst()([])
      precondition(原始禁用条件)
      store.metadata.removeFirst()()
      precondition(store.draft.isEmpty && !(原始禁用条件))
      store.editDraft(原始建议)
      store.flush(); fresh(); show("a")
      precondition(store.draft == 原始建议)
      print("PASS blank draft permits a suggestion only after loading")
    } else if mode == "welcome" {
      let expected = "C-新内容"
      show("c")
      precondition(store.draft == expected)
      fresh()
      store.select("c")
      store.reads.removeFirst()([])
      precondition(!store.messagesLoading && store.messages.isEmpty && !store.selectedChatBusy)
      let disabled = 原始禁用条件
      if !disabled { store.editDraft(原始建议) }
      store.metadata.removeFirst()()
      store.flush(); fresh(); show("c")
      print(store.draft == expected ? "PASS" : "FAIL", "welcome suggestion before metadata | expected", expected, "after reopen", store.draft.debugDescription)
    } else if mode == "changed" {
      store.select("c")
      store.editDraft("C-新内容")
      store.metadata.removeFirst()()
      precondition(store.draft == "C-新内容")
      store.flush(); fresh(); show("c")
      precondition(store.draft == "C-新内容")
      store.select("a")
      store.editDraft("A-改写"); store.editDraft("")
      store.metadata.removeFirst()()
      precondition(store.draft == "")
      store.flush(); fresh(); show("a")
      precondition(store.draft == "")
      print("PASS metadata read cannot overwrite new input or intentional deletion, both persisted")
    } else {
      let id = mode == "quit" ? "b" : mode == "remote" ? "c" : "a"
      show(id)
      precondition(store.draft == id.uppercased()+"-私有")
      fresh()
      store.select(id)
      precondition(store.draft.isEmpty && store.drafts[id] == nil)
      if mode == "project" {
        // 失效行和保存中的项目不能切走聊天，避免草稿验收因导航根本没有发生而误过。
        store.openProject(ProjectRecord(id:"removed"))
        precondition(store.route == "chat" && store.selectedProject == nil)
        store.projectSaving = true
        store.openProject(ProjectRecord(id:"proj"))
        precondition(store.route == "chat" && store.selectedProject == nil)
        store.projectSaving = false
        store.openProject(ProjectRecord(id:"proj"))
        precondition(store.route == "project" && store.selectedProject == "proj")
        store.metadata.removeFirst()()
      } else if mode == "remote" {
        let query = #"{"op":"native.followup.basis","chat":"c"}"#
        let binding = store.decode(dc_read_view(root.path,query),as:WorkspaceReply<[String:String]>.self)
        precondition(binding?.ok == true && binding?.data?["model"] == "profile")
        store.reads.removeFirst()([])
        precondition(!store.messagesLoading && store.profileID == "profile")
        let run = ChatRun(id)
        run.allowsChatNavigation = false
        store.busy = true; store.chatRuns[id] = run
        store.metadata.removeFirst()()
        precondition(store.draft == id.uppercased()+"-私有")
        store.chatRuns[id] = nil; store.busy = false
        store.remoteFinish(id)
      } else { store.flush() }
      fresh(); show(id)
      let expected = id.uppercased()+"-私有"
      print(store.draft == expected ? "PASS" : "FAIL", mode, "before metadata | expected",expected,"after reopen",store.draft.debugDescription)
    }
    store.close()
  }
}
