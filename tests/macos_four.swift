
// Compiled in the store's file for private run-state injection only.
@main struct FourStagesFixture { @MainActor static func main() async { await WorkspaceStore.exercise() } }
extension WorkspaceStore {
  @MainActor static func exercise() async {
    guard CommandLine.arguments.contains("--data-dir") else { exit(2) }
    func pending(_ status: String, _ active: Bool, _ items: [String]) -> Int {
      AgentTaskProgress(todos: items.map { .init(content: "check", status: $0) },
        counts: .init(pending: items.filter { $0 == "pending" }.count,
                      inProgress: items.filter { $0 == "in_progress" }.count,
                      completed: items.filter { $0 == "completed" }.count),
        sourceSequence: 1, active: active, runStatus: status, hasHistory: true).unfinishedAfterReply
    }
    precondition(pending("completed",false,["pending","in_progress","completed"]) == 2)
    precondition(pending("completed",false,["completed"]) == 0)
    precondition(pending("cancelled",false,["pending"]) == 0)
    precondition(pending("running",true,["pending"]) == 0)
    print("PASS partial reply count, settled list, cancellation and active run")
    let store = WorkspaceStore()
    for _ in 0..<200 where store.handle == nil { try? await Task.sleep(for: .milliseconds(20)) }
    guard let owner = store.handle else { fatalError("isolated store unavailable") }
    store.queue.sync {
      for id in ["a","b"] { precondition(dc_add_chat(owner.raw,id,id,"") != 0) }
    }
    store.chats = ["a","b"].map { id in
      let json = #"{"id":"\#(id)","title":"test","workspace":"","project":"","archived":false,"pinned":false,"active":false,"model":"\#(id)"}"#
      return try! JSONDecoder().decode(Chat.self, from: Data(json.utf8))
    }
    store.configurationReady = true
    store.profiles = ["a","b"].map { id in var p = ModelProfile(); p.id = id; return p }
    store.profileID = "b"
    store.selected = "b"
    store.preparedSelection = (store.identityEpoch, "b")
    store.followupQueues["b"] = (store.identityEpoch, ChatFollowupQueue(count: 0,head: nil,items: []))
    store.attachmentsLoaded = true
    store.chatRuns["a"] = ChatRun(chat: "a", profile: ModelProfile(), row: nil, remoteTask: nil,
      foreground: true, scheduled: false, epoch: store.identityEpoch, livePermissions: nil, after: -1)
    store.busy = true
    print("B selected, A streaming, B attachment available:", store.canOrganizeDraftAttachments)
    guard store.canOrganizeDraftAttachments else { exit(1) }
    store.editDraft("/goal 保留未提交内容")
    precondition(store.canSendMessage)
    store.send()
    let first = store.goalComposerRequest!
    store.goalComposerRequest = nil
    precondition(store.draft == "/goal 保留未提交内容")
    store.editDraft("new text")
    store.consumeGoalDraft(first)
    precondition(store.draft == "new text")
    store.editDraft("/goal second")
    store.send()
    let second = store.goalComposerRequest!
    store.draftQueue.sync {}
    store.queue.sync {
      let json = #"{"op":"goal.create","chat":"b","objective":"second","maxGoalRounds":2}"#
      let response = store.decode(dc_workspace_request(owner.raw,json), as: WorkspaceReply<ChatGoal>.self)
      precondition(response?.ok == true)
      var rev: Int64 = 0
      precondition(dc_goal_next(owner.raw,"b",&rev) == nil)
    }
    store.consumeGoalDraft(second)
    store.draftQueue.sync {}
    store.queue.sync {
      var rev: Int64 = 0
      let worker = dc_open_chat_worker(owner.raw,"b")!
      defer { dc_close(worker) }
      guard let next = dc_goal_next(worker,"b",&rev) else { fatalError("missing worker activation") }
      dc_free(next)
      precondition(rev > 0 && dc_chat_worker_handoff_goal(owner.raw,worker) != 0)
      print("PASS real SQLite draft gate and chat worker activation handoff")
    }
    precondition(store.draft.isEmpty && store.drafts["b"] == "")
    print("PASS goal cancel, stale revision and consumption")
    let file = store.rootDirectory.deletingLastPathComponent().appendingPathComponent("attachment.txt")
    try! Data("isolated attachment".utf8).write(to: file)
    store.addAttachmentFiles([file])
    for _ in 0..<200 where store.queuedAttachments.isEmpty { try? await Task.sleep(for: .milliseconds(20)) }
    precondition(store.queuedAttachments.count == 1, "attachment missing: \(store.attachmentError)")
    store.removeAttachment(store.queuedAttachments[0])
    for _ in 0..<200 where !store.queuedAttachments.isEmpty { try? await Task.sleep(for: .milliseconds(20)) }
    precondition(store.queuedAttachments.isEmpty && store.attachmentError.isEmpty)
    store.search = "peer-search"
    store.find()
    for _ in 0..<200 where store.searchedQuery == nil { try? await Task.sleep(for: .milliseconds(20)) }
    precondition(store.searchedQuery == "peer-search" && store.searchFailure == nil)
    print("PASS production peer file add/remove and history search against isolated store")
    store.selected = "a"
    precondition(!store.canEditAttachment)
    store.endChatRun("a")
    print("PASS peer isolation")
    let goal = GoalContinuation(id: "fixture", revision: 1)
    let epoch = store.identityEpoch
    store.scheduleGoal(goal, chat: "a", epoch: epoch)
    store.scheduleGoal(goal, chat: "b", epoch: epoch)
    precondition(store.goalWakes.count == 2)
    store.cancelGoalWake(chat: "a")
    precondition(store.goalWakes.count == 1 && store.goalWakes["b"] != nil)
    store.drafts["b"] = "hold"
    try? await Task.sleep(for: .milliseconds(300))
    precondition(store.goalWakes.isEmpty && !store.isChatRunning("b"))
    store.drafts["b"] = ""
    store.profileID = "a"
    // Hold the owner before model configuration. No network or tool is admitted.
    let gate = DispatchSemaphore(value: 0)
    store.queue.async { _ = gate.wait(timeout: .now() + 3) }
    store.scheduleGoal(goal, chat: "b", epoch: epoch)
    try? await Task.sleep(for: .milliseconds(300))
    precondition(store.selected == "a" && store.chatRuns["b"]?.profile == "b")
    store.stopChatRun("b")
    precondition(store.chatRuns["b"]!.callbacks.isCancelled())
    gate.signal()
    store.scheduleGoal(goal, chat: "a", epoch: epoch)
    store.identityEpoch += 1
    precondition(store.goalWakes.isEmpty)
    print("PASS simultaneous wakes, scoped cancel, draft yield, background model binding, stop, epoch invalidation")
  }
}
