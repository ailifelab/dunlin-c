import AppKit
import SwiftUI

@main struct GoalKnowledgeFixture: App {
  @StateObject private var store = WorkspaceStore()

  var body: some Scene {
    Window("Goal Knowledge Fixture", id: "goal-knowledge") {
      Text("Goal knowledge fixture")
        .task { await exercise() }
    }
  }

  @MainActor private func exercise() async {
    let chat = "goal-fixture"
    store.knowledgePreferences.rag = ProcessInfo.processInfo.environment["DUNLIN_GOAL_KNOWLEDGE_RAG"] == "1"
    await waitFor { store.configurationReady && !store.creatingChat && store.chats.contains { $0.id == chat } }
    let previous = store.selected
    precondition(store.openChat(chat))
    store.selectChat(from: previous, to: chat)
    await waitFor { store.profileID == "profile" && store.attachmentsLoaded && !store.busy }

    let paused: WorkspaceReply<ChatGoal> = await withCheckedContinuation { callback in
      store.workspaceRequest(["op": "goal.get", "chat": chat], as: ChatGoal.self) {
        callback.resume(returning: $0)
      }
    }
    guard let goal = paused.data, goal.phase == "paused" else { fatalError("Missing paused fixture goal") }
    let resumed: WorkspaceReply<ChatGoal> = await withCheckedContinuation { callback in
      store.changeGoal(goal, chat: chat, resume: true) { callback.resume(returning: $0) }
    }
    precondition(resumed.data?.phase == "active")
    for _ in 0..<300 {
      if !store.busy {
        let reply: WorkspaceReply<ChatGoal> = await withCheckedContinuation { callback in
          store.workspaceRequest(["op": "goal.get", "chat": chat], as: ChatGoal.self) {
            callback.resume(returning: $0)
          }
        }
        if reply.data?.phase == "blocked" && reply.data?.roundsStarted == 1 {
          print("PASS production WorkspaceStore resumed and settled exactly one eligible round")
          exit(EXIT_SUCCESS)
        }
      }
      try? await Task.sleep(for: .milliseconds(50))
    }
    fatalError("Goal did not settle: \(store.error)")
  }

  @MainActor private func waitFor(_ condition: () -> Bool) async {
    for _ in 0..<200 {
      if condition() { return }
      try? await Task.sleep(for: .milliseconds(40))
    }
    fatalError("WorkspaceStore goal fixture did not initialize: \(store.error)")
  }
}
