import AppKit
import SwiftUI

@main struct MacGoalContinuationCheck: App {
  @StateObject private var store = WorkspaceStore()

  var body: some Scene {
    Window("Dunlin Goal Test Fixture", id: "goal-fixture") {
      ChatGoalButton().environmentObject(store)
        .padding(30)
        .frame(width: 360, height: 130)
        .task {
          await Self.exercise(store)
          // This fixture has no app shutdown delegate or pending user work.
          // Ending the process also avoids waiting on AppKit's sheet animation.
          exit(EXIT_SUCCESS)
        }
    }
  }

  private struct GoalTombstone: Decodable { let id: String; let revision: Int64 }
  private static func log(_ message: String) {
    FileHandle.standardError.write(Data((message + "\n").utf8))
  }
  private static func accessibility(_ helper: String, _ arguments: [String]) async -> (Int32, String) {
    await Task.detached {
      let process = Process()
      process.executableURL = URL(fileURLWithPath: helper)
      process.arguments = [String(getpid())] + arguments
      let pipe = Pipe()
      process.standardOutput = pipe
      process.standardError = pipe
      do { try process.run() } catch { return (-1, error.localizedDescription) }
      let output = pipe.fileHandleForReading.readDataToEndOfFile()
      process.waitUntilExit()
      return (process.terminationStatus, String(decoding: output, as: UTF8.self))
    }.value
  }

  @MainActor static func exercise(_ store: WorkspaceStore) async {
    let chat = "goal-fixture"
    let helper = ProcessInfo.processInfo.environment["DUNLIN_TEST_GOAL_AX"]
    if helper != nil {
      precondition(Bundle.main.bundleIdentifier == "org.dunlin.desktop")
    }

    func expectAX(_ required: [String], absent: [String] = []) async {
      guard let helper else { return }
      var last = ""
      for _ in 0..<80 {
        let (status, output) = await accessibility(helper, ["dump"])
        last = output
        if status == 0 && required.allSatisfy({ output.contains($0) }) &&
           absent.allSatisfy({ !output.contains($0) }) { return }
        try? await Task.sleep(for: .milliseconds(60))
      }
      fatalError("Goal window lacked required accessibility state \(required): \(last)")
    }
    func press(_ identifier: String) async {
      guard let helper else { return }
      await expectAX([identifier])
      let (status, output) = await accessibility(helper, ["press", identifier])
      precondition(status == 0, "AX press of \(identifier) failed: \(output)")
      log("AXPress \(identifier) accepted")
    }

    func request(_ body: [String: Any]) async -> WorkspaceReply<ChatGoal> {
      await withCheckedContinuation { callback in
        store.workspaceRequest(body, as: ChatGoal.self) { callback.resume(returning: $0) }
      }
    }
    func waitFor(_ label: String, _ test: () -> Bool) async {
      for _ in 0..<300 {
        if test() { return }
        try? await Task.sleep(for: .milliseconds(35))
      }
      fatalError("Timed out at \(label): \(store.error)")
    }
    func phase(_ value: String) async -> ChatGoal {
      for _ in 0..<300 {
        if !store.busy,
           let goal = await request(["op":"goal.get","chat":chat]).data,
           goal.phase == value { return goal }
        try? await Task.sleep(for: .milliseconds(35))
      }
      fatalError("Goal did not reach \(value): \(store.error)")
    }
    func send(_ text: String) async {
      store.draft = text
      await waitFor("compose") { store.canSendMessage }
      store.send()
    }
    await waitFor("startup") { store.configurationReady && !store.creatingChat && store.chats.contains { $0.id == chat } }
    let previous = store.selected
    precondition(store.openChat(chat))
    store.selectChat(from: previous, to: chat)
    await waitFor("model") { store.profileID == "profile" && store.attachmentsLoaded && !store.busy }
    await send("owned-goal-automatic")
    let finished = await phase("blocked")
    precondition(finished.objective == "Owned automatic objective" && finished.roundsStarted == 2)
    precondition(finished.blockedReason?.message.contains("2 rounds") == true)
    if helper != nil {
      await press("goal.open")
      await expectAX(["聊天目标", "Owned automatic objective", "已用 2 / 2 轮",
                      "Goal reached its configured limit of 2 rounds.", "第 2 轮 · 轮次预算用尽"])
      await press("goal.close")
      await expectAX(["goal.open"], absent: ["Owned automatic objective"])
      log("PASS actual SwiftUI Goal panel shows objective, blocked reason, budget and latest round")
    }
    let removed: WorkspaceReply<GoalTombstone> = await withCheckedContinuation { callback in
      store.workspaceRequest(["op":"goal.clear","chat":chat,"id":finished.id,"revision":finished.revision],
                             as: GoalTombstone.self) { callback.resume(returning:$0) }
    }
    precondition(removed.ok && removed.data?.revision == finished.revision + 1)

    let created = await request(["op":"goal.create","chat":chat,"objective":"Owned priority objective","maxGoalRounds":1])
    guard let goal = created.data else { fatalError("Could not prepare owned resume") }
    if helper != nil {
      await press("goal.open")
      await expectAX(["Owned priority objective","goal.pause"], absent:["第 2 轮 · 轮次预算用尽"])
      await press("goal.pause")
      await expectAX(["已暂停","goal.resume"])
    } else {
      let paused: WorkspaceReply<ChatGoal> = await withCheckedContinuation { callback in
        store.changeGoal(goal, chat: chat, resume: false) { callback.resume(returning:$0) }
      }
      precondition(paused.data?.phase == "paused")
    }
    let paused = await phase("paused")
    store.draft = "owned-priority"
    if helper != nil {
      await press("goal.resume")
      await expectAX(["goal.open"], absent: ["Owned priority objective"])
    } else {
      let resumed: WorkspaceReply<ChatGoal> = await withCheckedContinuation { callback in
        store.changeGoal(paused, chat: chat, resume: true) { callback.resume(returning:$0) }
      }
      precondition(resumed.data?.phase == "active")
    }
    try? await Task.sleep(for: .milliseconds(450))
    let before = await phase("active")
    precondition(before.roundsStarted == 0 && store.draft == "owned-priority")
    await send("owned-priority")
    let end = await phase("blocked")
    precondition(end.roundsStarted == 1)
    let cleared: WorkspaceReply<GoalTombstone> = await withCheckedContinuation { callback in
      store.workspaceRequest(["op":"goal.clear","chat":chat,"id":end.id,"revision":end.revision],
                             as: GoalTombstone.self) { callback.resume(returning:$0) }
    }
    precondition(cleared.ok)
    let stopGoal = await request(["op":"goal.create","chat":chat,"objective":"Owned stop objective","maxGoalRounds":3])
    let armed = stopGoal.data!
    store.scheduleGoal(GoalContinuation(id:armed.id, revision:armed.revision),chat:chat,epoch:store.identityEpoch)
    await waitFor("running goal") { store.busy }
    try? await Task.sleep(for: .milliseconds(320))
    store.stop()
    let stopped = await phase("paused")
    precondition(stopped.roundsStarted == 1 && stopped.activation == "disarmed")
    if helper != nil {
      await press("goal.open")
      await expectAX(["Owned stop objective","已暂停","已用 1 / 3 轮","第 1 轮 · 已停止"])
      await press("goal.close")
      await expectAX(["goal.open"], absent: ["Owned stop objective"])
      log("PASS actual SwiftUI Goal open, rendered state, pause, resume, close and stopped history")
    }
    log("PASS production macOS WorkspaceStore automatic goal rounds and shared pause/resume flow yield to drafts")
    log("PASS production macOS WorkspaceStore Stop cancels the admitted goal round")
  }
}
