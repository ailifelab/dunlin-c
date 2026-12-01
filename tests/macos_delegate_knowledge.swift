import AppKit
import SwiftUI

@main struct DelegateKnowledgeFixture: App {
  @StateObject private var store = WorkspaceStore()

  var body: some Scene {
    Window("Project knowledge fixture", id: "delegate-knowledge") {
      Text("Project knowledge fixture")
        .task {
          for _ in 0..<300 {
            if store.configurationReady && store.chatCatalogLoaded && !store.busy { break }
            try? await Task.sleep(for: .milliseconds(50))
          }
          precondition(store.configurationReady && store.chatCatalogLoaded && !store.busy)
          store.knowledgePreferences.rag = true
          store.startAgentQueue(project: "owned")
          for _ in 0..<300 {
            if !store.busy && store.agentJobs.contains(where: { $0.id == "native-child" && $0.state == "succeeded" }) {
              print("PASS macOS project Agent worker completed the seeded task")
              exit(EXIT_SUCCESS)
            }
            try? await Task.sleep(for: .milliseconds(50))
          }
          fatalError("Project queue did not finish: \(store.agentError)")
        }
    }
  }
}
