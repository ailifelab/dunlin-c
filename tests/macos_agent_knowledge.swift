import AppKit
import Foundation

@main struct AgentKnowledgeTest {
  @MainActor static func main() async {
    let app = NSApplication.shared
    app.setActivationPolicy(.accessory)
    app.finishLaunching()
    let store = WorkspaceStore()
    let markers = URL(fileURLWithPath: CommandLine.arguments[1])
    func wait(_ label: String, _ ready: () -> Bool) async {
      for _ in 0..<240 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(50))
      }
      fatalError("Timed out waiting for \(label): \(store.error)")
    }
    await wait("prepared chat") { store.configurationReady && store.chats.contains { $0.id == "owned" } }
    let previous = store.selected
    precondition(store.openChat("owned"))
    store.selectChat(from: previous, to: "owned")
    await wait("model and attachment state") { store.profileID == "fixture" && store.attachmentsLoaded }
    store.knowledgePreferences.rag = true
    store.run(input: "beacon initial")
    await wait("model reply") { !store.busy && store.messages.contains { $0.content == "NATIVE_MODEL_DONE" } }
    store.run(input: "beacon cancel")
    await wait("held embedding") {
      FileManager.default.fileExists(atPath: markers.appendingPathComponent("embedding-held").path)
    }
    precondition(store.busy)
    store.stop()
    await wait("cancelled before held embedding returns") { !store.busy }
    precondition(!store.messages.contains { $0.content == "beacon cancel" })
    store.knowledgePreferences.rag = false
    store.run(input: "beacon permission off")
    await wait("permission-off reply") {
      !store.busy && store.messages.filter { $0.content == "NATIVE_MODEL_DONE" }.count == 2
    }
    store.knowledgePreferences.rag = true
    store.run(input: "beacon identity")
    await wait("held embedding before switching") {
      FileManager.default.fileExists(atPath: markers.appendingPathComponent("identity-held").path)
    }
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 380, height: 240),
                          styleMask: [.titled, .closable], backing: .buffered, defer: false)
    window.makeKeyAndOrderFront(nil)
    await wait("identity transition ready") {
      store.canRequestIdentitySwitch && store.identities.contains { $0.id == "another" }
    }
    store.switchIdentity(store.identities.first { $0.id == "another" }!)
    await wait("owned switch confirmation") { window.attachedSheet != nil }
    window.endSheet(window.attachedSheet!, returnCode: .OK)
    await wait("identity switched before the response") { store.currentIdentity?.id == "another" && !store.busy }
    window.orderOut(nil)
    print("PASS macOS WorkspaceStore completed a hybrid turn, honored RAG opt-out, and cancelled lookup on stop and identity switch")
    exit(0)
  }
}
