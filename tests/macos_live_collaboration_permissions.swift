import AppKit
import Foundation
import SwiftUI

@main struct LiveCollaborationPermissionsFixture {
  @MainActor static func main() async throws {
    let root = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
    let app = NSApplication.shared
    // The owned window hosts the production monitor and native approval panel.
    app.setActivationPolicy(.accessory)
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 760, height: 540),
                          styleMask: [.titled, .closable], backing: .buffered, defer: false)
    let store = WorkspaceStore()

    func wait(_ label: String, until ready: () -> Bool) async {
      for _ in 0..<250 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(40))
      }
      fatalError("Timed out waiting for \(label): \(store.agentError)")
    }

    func find<T>(_ type: T.Type, in view: NSView?, matching predicate: (T) -> Bool) -> T? {
      guard let view else { return nil }
      if let item = view as? T, predicate(item) { return item }
      for child in view.subviews {
        if let item = find(type, in: child, matching: predicate) { return item }
      }
      return nil
    }

    await wait("configuration") { store.configurationReady && !store.busy }
    store.reloadAgentJobs()
    await wait("owned queued job") { store.agentJobs.contains { $0.id == "manual" } }
    let job = store.agentJobs.first { $0.id == "manual" }!
    let other = store.agentJobs.first { $0.id == "queued" }!
    window.contentView = NSHostingView(rootView: AgentTaskMonitor(job: job).environmentObject(store))
    window.makeKeyAndOrderFront(nil)
    store.runAgent(job, explicit: true)
    await wait("model barrier and exact monitor selection") {
      FileManager.default.fileExists(atPath: root.appendingPathComponent("held").path) &&
        store.agentPermissionSelection(for: job) != nil
    }
    guard let (target, mode) = store.agentPermissionSelection(for: job) else { fatalError("No live job") }
    precondition(mode == "request" && target.origin.generation > job.generation)
    precondition(store.agentPermissionSelection(for: other) == nil)
    let old = ManualAgentPermissions(origin: AgentJobOrigin(job: job.id, chat: job.chat,
      project: job.project, task: job.task, generation: job.generation), worker: target.worker,
      owner: target.owner, epoch: target.epoch, offeredGeneration: job.generation,
      sequence: job.sequence, control: target.control)
    precondition(!store.switchAgentPermissions("full-access", for: old))
    precondition(store.switchAgentPermissions("full-access", for: target))
    precondition(store.switchAgentPermissions("request", for: target))
    try Data().write(to: root.appendingPathComponent("release"))

    await wait("native per-effect approval") { store.agentActiveApproval?.window.sheetParent != nil }
    guard let approval = store.agentActiveApproval,
          let popup = find(NSPopUpButton.self, in: approval.window.contentView, matching: {
            $0.accessibilityIdentifier() == "agents.approval.permissions.mode"
          }),
          let allow = find(NSButton.self, in: approval.window.contentView, matching: {
            $0.accessibilityIdentifier() == "agents.approval.allow"
          }) else { fatalError("Missing native modal controls") }

    precondition(approval.request.origin == target.origin)
    precondition(popup.itemTitles == ["请求批准", "帮我批准", "完全访问"])
    popup.selectItem(withTitle: "帮我批准")
    precondition(popup.sendAction(popup.action, to: popup.target))
    precondition(store.agentPermissionSelection(for: job)?.1 == "agent")
    try await Task.sleep(for: .milliseconds(250))
    precondition(store.agentActiveApproval?.request === approval.request)
    precondition(!FileManager.default.fileExists(atPath: root.appendingPathComponent("work/first.txt").path))
    precondition(!FileManager.default.fileExists(atPath: root.appendingPathComponent("work/second.txt").path))
    allow.performClick(nil)
    await wait("settlement") { !store.busy }
    precondition(store.agentActiveApproval == nil && store.agentPermissionSelection(for: job) == nil)
    precondition(!store.switchAgentPermissions("full-access", for: target))
    let denied = store.agentJobs.first { $0.id == "deny" }!
    store.runAgent(denied, explicit: true)
    await wait("new job approval") { store.agentActiveApproval?.window.sheetParent != nil }
    guard let second = store.agentActiveApproval,
          let nextPopup = find(NSPopUpButton.self, in: second.window.contentView, matching: {
            $0.accessibilityIdentifier() == "agents.approval.permissions.mode"
          }),
          let deny = find(NSButton.self, in: second.window.contentView, matching: {
            $0.accessibilityIdentifier() == "agents.approval.deny"
          }) else { fatalError("Missing next native modal controls") }
    precondition(second.request.origin?.job == denied.id && nextPopup.titleOfSelectedItem == "请求批准")
    nextPopup.selectItem(withTitle: "完全访问")
    precondition(nextPopup.sendAction(nextPopup.action, to: nextPopup.target))
    deny.performClick(nil)
    await wait("explicit refusal") { !store.busy }
    precondition(store.agentActiveApproval == nil)
    print("PASS production macOS monitor state rejected other job and stale generation, native sheet changed future mode while exact pending approval waited, and the closed control rejected writes")
  }
}
