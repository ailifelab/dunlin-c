import Foundation

// This executable links the production WorkspaceStore and does not open a window.
@main struct LiveGoalPermissionsFixture {
  @MainActor static func main() async throws {
    let store = WorkspaceStore()
    let root = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
    let chat = "goal-fixture"

    func wait(_ label: String, until ready: () -> Bool) async {
      for _ in 0..<240 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(40))
      }
      fatalError("Timed out waiting for \(label): \(store.error)")
    }

    func marker(_ round: Int, _ suffix: String) -> URL {
      root.appendingPathComponent("\(round).\(suffix)")
    }

    func selection(_ round: Int) async -> LivePermissionSelection {
      await wait("model request for round \(round)") {
        FileManager.default.fileExists(atPath: marker(round, "held").path)
      }
      guard let target = store.livePermissionSelection else {
        fatalError("Visible Goal round did not expose a live control")
      }
      precondition(target.chat == chat && target.mode == "request")
      return target
    }

    await wait("owned chat") { store.configurationReady && !store.busy && store.chats.contains { $0.id == chat } }
    let previous = store.selected
    precondition(store.openChat(chat))
    store.selectChat(from: previous, to: chat)
    store.draft = "/goal Owned native live Goal"
    await wait("composer") { store.canSendMessage }
    store.send()
    guard let compose = store.goalComposerRequest else { fatalError("Missing /goal composer request") }
    precondition(compose.chat == chat && compose.epoch == store.identityEpoch)
    precondition(store.draft == "/goal Owned native live Goal")
    store.goalComposerRequest = nil
    let reply: WorkspaceReply<ChatGoal> = await withCheckedContinuation { callback in
      store.workspaceRequest(["op": "goal.create", "chat": chat, "objective": compose.objective, "maxGoalRounds": 2],
        as: ChatGoal.self) { callback.resume(returning: $0) }
    }
    guard reply.ok, let goal = reply.data else { fatalError("Goal create failed") }
    store.consumeGoalDraft(compose)
    precondition(store.draft.isEmpty)
    store.scheduleGoal(GoalContinuation(id: goal.id, revision: goal.revision), chat: chat, epoch: compose.epoch)

    let first = await selection(1)
    store.route = "agents"
    precondition(store.livePermissionSelection == nil)
    store.switchLivePermissions("full-access", for: first)
    store.route = "chat"
    precondition(store.livePermissionSelection?.mode == "request")
    store.switchLivePermissions("agent", for: first)
    precondition(store.livePermissionSelection?.mode == "agent")
    try Data().write(to: marker(1, "release"))

    let second = await selection(2)
    precondition(first.run != second.run)
    store.switchLivePermissions("full-access", for: first)
    let wrongIdentity = LivePermissionSelection(chat: second.chat, epoch: second.epoch - 1,
                                                run: second.run, mode: second.mode)
    store.switchLivePermissions("full-access", for: wrongIdentity)
    precondition(store.livePermissionSelection?.mode == "request")
    try Data().write(to: marker(2, "release"))
    await wait("settlement") { !store.busy }
    precondition(store.livePermissionSelection == nil)
    print("PASS native /goal store uses the selected visible run, rejects hidden, stale and wrong-identity targets, and resets mode next round")
  }
}
