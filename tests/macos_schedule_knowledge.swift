import AppKit
import SwiftUI

@main struct ScheduleKnowledgeFixture: App {
  @StateObject private var store = WorkspaceStore()

  var body: some Scene {
    Window("Schedule Knowledge Fixture", id: "schedule-knowledge") {
      Text("Schedule knowledge fixture")
        .task {
          let enabled = ProcessInfo.processInfo.environment["DUNLIN_SCHEDULE_KNOWLEDGE_RAG"] == "1"
          store.knowledgePreferences.rag = enabled
          for _ in 0..<400 {
            if !store.busy && store.chats.contains(where: { $0.id == "cold" && $0.lastStatus == "completed" }) {
              print("PASS macOS production schedule timer completed original chat")
              exit(EXIT_SUCCESS)
            }
            try? await Task.sleep(for: .milliseconds(50))
          }
          fatalError("Schedule did not complete: \(store.error)")
        }
    }
  }
}
