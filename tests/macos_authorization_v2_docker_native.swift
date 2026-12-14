import AppKit
import SwiftUI

@main struct NativeDockerApprovalAcceptance {
  @MainActor static func main() {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular); app.finishLaunching()
    // AppKit must own the native event loop. async main's drain queue can
    // return through _swift_exit when an approval sheet closes, even while
    // the acceptance task and C effect worker are still awaiting completion.
    Task { @MainActor in
      await exercise(app)
      app.terminate(nil)
    }
    app.run()
  }
  @MainActor private static func exercise(_ app: NSApplication) async {
    let store = WorkspaceStore()
    let window = NSWindow(contentRect: NSRect(x: 90, y: 90, width: 1100, height: 760), styleMask: [.titled,.closable,.resizable], backing: .buffered, defer: false)
    window.contentView = NSHostingView(rootView: MainView().environmentObject(store))
    window.makeKeyAndOrderFront(nil); app.activate()
    var events: [String] = []
    func record(_ text: String, done: Bool = false) {
      events.append(text)
      let file = store.rootDirectory.deletingLastPathComponent().appendingPathComponent("native-progress.json")
      try! JSONSerialization.data(withJSONObject: ["events": events, "done": done], options: [.prettyPrinted]).write(to: file, options: .atomic)
      print(text);fflush(stdout)
    }
    func wait(_ label: String, _ ready: () -> Bool) async {
      for _ in 0..<6000 { if ready() { return }; try? await Task.sleep(for: .milliseconds(20)) }
      fatalError("Timed out " + label + " native=" + store.error)
    }
    await wait("configuration and fixture chat catalog") {
      store.configurationReady && !store.busy && !store.creatingChat &&
        ["owned-request", "owned-agent", "owned-full-access"].allSatisfy { id in store.chats.contains { $0.id == id } }
    }
    for mode in ["request", "agent", "full-access"] {
      let id = "owned-" + mode, previous = store.selected
      precondition(store.openChat(id));store.selectChat(from: previous, to: id)
      await wait("model/chat loaded") { store.selected == id && store.profileID == "owned-model" && !store.busy && store.attachmentsLoaded }
      store.run(input: "native docker " + mode)
      var panels: [ToolApprovalPanel] = []
      await wait("Docker mode " + mode) {
        if let panel = store.mcpReviewAlert, !panels.contains(where: { $0 === panel }) {
          panels.append(panel)
          record("PANEL mode=" + mode + " number=" + String(panels.count))
        }
        return !store.busy && store.followupChecks[id] == nil && store.messages.contains { $0.content == "DONE docker " + mode }
      }
      precondition(panels.count == (mode == "request" ? 4 : mode == "agent" ? 2 : 0))
      precondition(store.mcpReviewAlert == nil)
      record("PASS native Docker " + mode + " actual panel count=" + String(panels.count))
    }
    record("PASS native Docker all modes completed", done: true)
    window.orderOut(nil)
  }
}
