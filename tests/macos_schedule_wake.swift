import AppKit
import SwiftUI

@main struct ScheduleWakeFixture: App {
  @StateObject private var store = WorkspaceStore()

  var body: some Scene {
    Window("Dunlin Schedule Fixture", id: "schedule-fixture") {
      Text("Schedule fixture")
        .task {
          await Self.exercise(store)
          exit(EXIT_SUCCESS)
        }
    }
  }

  @MainActor private static func exercise(_ store: WorkspaceStore) async {
    func wait(_ name: String, _ test: () -> Bool) async {
      for _ in 0..<300 {
        if test() { return }
        try? await Task.sleep(for: .milliseconds(50))
      }
      fatalError("Schedule fixture timed out at \(name): \(store.error)")
    }
    await wait("catalog") { store.chatCatalogLoaded && store.configurationReady && !store.busy }
    let previous = store.selected
    precondition(store.openChat("visible"))
    store.selectChat(from: previous, to: "visible")
    await wait("draft") { store.draft == "Keep this draft" && store.profileID == "visible-profile" }
    let stopFile = ProcessInfo.processInfo.environment["DUNLIN_WAKE_TEST_STOP_FILE"]
    if let stopFile {
      await wait("provider started") {
        store.ordinaryRunningChat == "cold" && FileManager.default.fileExists(atPath: stopFile)
      }
      store.stop()
    }
    let outcome = stopFile == nil ? "completed" : "cancelled"
    await wait("cold receipt") {
      !store.busy && store.chats.contains { $0.id == "cold" && $0.lastStatus == outcome }
    }
    precondition(store.selected == "visible" && store.draft == "Keep this draft")
    precondition(store.profileID == "visible-profile" && store.messages.isEmpty)
    // Keep the real owner timer live long enough to observe a duplicate attempt.
    try? await Task.sleep(for: .seconds(2))
    precondition(!store.busy && store.selected == "visible" && store.draft == "Keep this draft")
    FileHandle.standardError.write(Data("PASS macOS timer wakes original cold chat and preserves visible draft and model\n".utf8))
    if stopFile != nil {
      FileHandle.standardError.write(Data("PASS macOS Stop cancels the scheduled running chat\n".utf8))
    }
  }
}
