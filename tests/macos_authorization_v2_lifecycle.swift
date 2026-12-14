import AppKit
import SwiftUI
import CDesktop

// Runs the unchanged native production store, panel and identity switch handlers.
// All model responses, workspaces and identities are owned by the Python fixture.
@main struct AuthorizationReviewLifecycle {
  @MainActor static func main() async {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    app.finishLaunching()
    let store = WorkspaceStore()
    let args = ProcessInfo.processInfo.arguments
    let root = URL(fileURLWithPath: args[args.firstIndex(of: "--fixture-root")! + 1])
    let window = NSWindow(contentRect: NSRect(x: 80, y: 80, width: 1100, height: 780),
                          styleMask: [.titled, .closable, .resizable], backing: .buffered, defer: false)
    window.title = "Dunlin · Owned Authorization Lifecycle"
    window.contentView = NSHostingView(rootView: MainView().environmentObject(store))
    window.makeKeyAndOrderFront(nil)
    app.activate()
    func log(_ event: String) { print(event); fflush(stdout) }
    func mark(_ name: String) { try! Data("owned\n".utf8).write(to: root.appendingPathComponent(name)) }
    func exists(_ name: String) -> Bool { FileManager.default.fileExists(atPath: root.appendingPathComponent(name).path) }
    func wait(_ label: String, _ ready: () -> Bool) async {
      for _ in 0..<500 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(20))
      }
      fatalError("Timed out: \(label), native error=\(store.error)")
    }
    func effect() -> String? { try? String(contentsOf: root.appendingPathComponent("work/effect.txt"), encoding: .utf8) }
    func openOwned() async {
      await wait("owned chat loaded") { store.configurationReady && !store.busy && !store.creatingChat && store.chats.contains { $0.id == "owned-chat" } }
      let before = store.selected
      precondition(store.openChat("owned-chat"))
      store.selectChat(from: before, to: "owned-chat")
      await wait("owned model selected") { store.profileID == "owned-model" && store.attachmentsLoaded && !store.busy }
    }
    func completed(_ phase: String) async {
      store.run(input: "native " + phase)
      await wait("completed " + phase) { !store.busy && store.followupChecks["owned-chat"] == nil && store.messages.contains { $0.content == "DONE " + phase } }
      precondition(effect() == "UNTRUSTED_BODY_NATIVE_" + phase)
      precondition(store.mcpReviewAlert == nil)
      log("PASS completed fresh review " + phase)
    }
    func held(_ phase: String) async {
      store.run(input: "native " + phase)
      await wait("auxiliary review held " + phase) { exists("review-started-" + phase) && store.busy }
      precondition(store.mcpReviewAlert == nil, "eligible auxiliary review must not open a manual panel")
    }
    func stopped(_ phase: String, _ action: () -> Void) async {
      let prior = effect(), start = Date()
      action()
      await wait("native cancellation settled " + phase) { !store.busy }
      precondition(Date().timeIntervalSince(start) < 4.8, "cancellation must settle before the 5-second review timeout")
      precondition(effect() == prior)
      mark("release-" + phase)
      await wait("late review response " + phase) { exists("review-ended-" + phase) }
      precondition(effect() == prior)
      log("PASS " + phase + " cancelled before review deadline; late allow caused no effect")
    }
    await openOwned()
    let identityA = store.currentIdentity!
    await completed("baseline")
    await held("stop-review")
    await stopped("stop-review") { store.stopSelectedChat() }
    await completed("after-stop")

    await held("grant-cancel")
    let raw = dc_read_view(store.directory.path, "{\"op\":\"grants.list\",\"chat\":\"owned-chat\"}")!
    let reply = try! JSONSerialization.jsonObject(with: Data(String(cString: raw).utf8)) as! [String: Any]
    dc_free(raw)
    let rows = reply["data"] as! [[String: Any]]
    let awaiting = rows.first { $0["status"] as? String == "awaiting" }!
    let grant = (awaiting["id"] as! NSNumber).int64Value
    let owners = store.chatGrantCancellationOwners()
    precondition(owners.count == 1)
    await stopped("grant-cancel") { precondition(owners[0].request(grant)) }
    precondition(!owners[0].request(grant), "cancelled grant cannot remain active")
    await completed("after-grant-cancel")

    let prior = effect()
    store.run(input: "native panel-cancel")
    await wait("actual native manual approval panel") { store.busy && store.mcpReviewAlert?.window.isVisible == true }
    let panel = store.mcpReviewAlert!
    mark("native-panel-ready")
    if args.contains("--observe-panel") {
      // This barrier is for screenshot collection, not a product timeout.
      for _ in 0..<6000 {
        if exists("native-panel-observed") { break }
        try? await Task.sleep(for: .milliseconds(20))
      }
      precondition(exists("native-panel-observed"))
    }
    panel.cancel()
    await wait("native panel cancellation settled") { !store.busy }
    precondition(!panel.window.isVisible && store.mcpReviewAlert == nil && effect() == prior)
    log("PASS native ToolApprovalPanel.cancel dismissed panel and prevented write")
    await completed("after-panel-cancel")

    await held("identity-switch")
    let originalEpoch = store.identityEpoch, beforeSwitch = effect()
    let identityB = store.identities.first { $0.id == "owned-b" }!
    store.switchIdentity(identityB)
    await wait("production identity transition sheet") { window.attachedSheet != nil }
    window.endSheet(window.attachedSheet!, returnCode: .OK)
    await wait("production identity switch completed") { store.currentIdentity?.id == identityB.id && !store.busy && store.configurationReady }
    precondition(store.identityEpoch != originalEpoch && !store.hasChatRuns && effect() == beforeSwitch)
    mark("release-identity-switch")
    await wait("stale identity review released") { exists("review-ended-identity-switch") }
    precondition(effect() == beforeSwitch)
    log("PASS pending native identity switch stopped original review before selecting B")
    await openOwned()
    await completed("identity-b")
    store.switchIdentity(store.identities.first { $0.id == identityA.id }!)
    await wait("return identity A") { store.currentIdentity?.id == identityA.id && !store.busy && store.configurationReady }
    await openOwned()
    await completed("identity-a-again")
    precondition(store.mcpReviewAlert == nil)
    log("PASS A->B->A reused same chat/target without reusing any review decision")
    mark("native-finished")
    window.orderOut(nil)
  }
}
