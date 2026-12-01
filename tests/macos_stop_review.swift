import AppKit

@main struct StopReviewFixture {
  @MainActor static func main() async {
    let app = NSApplication.shared
    app.setActivationPolicy(.accessory)
    app.finishLaunching()
    let store = WorkspaceStore()

    func wait(_ label: String, _ ready: () -> Bool) async {
      for _ in 0..<160 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(40))
      }
      fatalError("Timed out: \(label) · \(store.error)")
    }
    await wait("owned chat") { store.configurationReady && !store.creatingChat &&
      store.chats.contains { $0.id == "owned-chat" } }
    let previous = store.selected
    precondition(store.openChat("owned-chat"))
    store.selectChat(from: previous, to: "owned-chat")
    await wait("chat model") { store.profileID == "owned-model" && store.attachmentsLoaded && !store.busy }

    store.run(input: "fixture baseline")
    await wait("committed reply") { !store.busy && store.messages.contains { $0.content == "KEPT_BEFORE_STOP" } }
    store.run(input: "fixture hold review")
    await wait("visible tool approval") { store.busy && store.mcpReviewAlert?.window.isVisible == true }
    guard let held = store.mcpReviewAlert else { fatalError("Missing live panel") }
    store.stop()
    if store.mcpReviewAlert != nil || held.window.isVisible {
      print("FAIL Stop left the native panel visible and the approval waiter pending")
      held.cancel()
      exit(1)
    }
    await wait("cancelled review returned") { !store.busy }
    precondition(store.messages.contains { $0.content == "KEPT_BEFORE_STOP" })
    print("PASS Stop dismisses pending review and the ordinary run settles")

    store.run(input: "fixture hold stream")
    await wait("temporary streamed text visible") { store.busy && store.live.contains("TEMPORARY_STOP_TEXT") }
    store.stop()
    await wait("cancelled stream returned") { !store.busy && store.live.isEmpty }
    precondition(store.messages.contains { $0.content == "KEPT_BEFORE_STOP" })
    precondition(!store.messages.contains { $0.content.contains("TEMPORARY_STOP_TEXT") })
    print("PASS Stop clears temporary text and keeps the committed reply")

    store.run(input: "fixture after stop")
    await wait("next turn works") { !store.busy && store.messages.contains { $0.content == "KEPT_AFTER_STOP" } }

    store.run(input: "fixture resume stream")
    await wait("disconnected turn available to resume") {
      !store.busy && store.selectedChat?.active == true && store.live.isEmpty
    }
    store.resume()
    await wait("resumed reply committed") {
      !store.busy && store.selectedChat?.active == false &&
        store.messages.contains { $0.content == "COMPLETED_AFTER_RESUME" }
    }
    print("PASS native WorkspaceStore resumes the original turn after a disconnected stream")
  }
}
