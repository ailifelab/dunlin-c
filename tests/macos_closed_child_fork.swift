import AppKit
import ApplicationServices
import SwiftUI

@main struct ClosedChildForkFixture {
  @MainActor static func main() {
    let args = CommandLine.arguments
    if args.count > 1, args[1] == "--ax" {
      guard args.count == 5, let pid = pid_t(args[2]), pid == getppid() else { exit(5) }
      exit(accessibility(pid: pid, operation: args[3], name: args[4]))
    }
    guard args.count == 4, args[2] == "--data-dir",
          ["baseline", "candidate", "cold"].contains(args[1]) else { exit(5) }
    let app = NSApplication.shared
    app.setActivationPolicy(.accessory)
    app.finishLaunching()
    let store = WorkspaceStore()
    Task {
      await waitFor("owned project") {
        store.configurationReady && store.projects.contains { $0.id == "owned-fork" }
      }
      guard let project = store.projects.first(where: { $0.id == "owned-fork" }) else { exit(5) }
      store.openProject(project)
      let view = AgentCollaborationView().environmentObject(store).frame(width: 1040, height: 870)
      let window = NSWindow(contentViewController: NSHostingController(rootView: view))
      window.title = "Owned Closed Fork Fixture"
      window.center()
      window.orderFront(nil)
      await exercise(store, mode: args[1])
      withExtendedLifetime(window) { exit(0) }
    }
    app.run()
  }

  @MainActor private static func exercise(_ store: WorkspaceStore, mode: String) async {
    await waitFor("completed root and child, plus queued sibling") {
      store.agentJobs.contains { $0.id == "owned-root" && $0.state == "succeeded" } &&
      store.agentJobs.contains { $0.id == "owned-child" && $0.state == "succeeded" } &&
      store.agentJobs.contains { $0.id == "owned-queued" && $0.state == "queued" }
    }
    await action("show", "Owned child task")
    if mode == "cold" {
      await action("show", "Owned nested branch")
      await waitFor("cold fork lineage") {
        store.agentJobs.contains {
          $0.task == "Owned nested branch" && $0.parent == "owned-child" &&
          $0.forkSource == "agent-owned-child" && $0.model == "picked" && $0.state == "queued"
        }
      }
      print("PASS new hosted window reopened the queued branch with child lineage and selected model")
      return
    }
    let count = await runAX("count", "从此任务分支")
    if mode == "baseline" {
      guard count == 11 else { fail("expected exactly the root fork action, got AX status \(count)") }
      await action("press", "从此任务分支")
    } else {
      guard count == 12 else { fail("expected exactly the root and completed child actions, got AX status \(count)") }
      await action("press", "agents.fork.owned-root")
    }
    await action("form.show", "添加子 Agent")
    await action("form.show", "Root model")
    await action("form.press", "取消")
    await action("gone", "agents.create")
    if mode == "baseline" {
      print("OBSERVED baseline: root opens the form, completed child is visible, exactly one fork action exists")
      return
    }
    await action("press", "agents.fork.owned-child")
    await action("form.show", "Child model")
    await action("form.show", "Child source")
    await action("form.menu", "Child model")
    await action("form.press", "Picked model")
    await action("form.show", "Picked model")
    await action("form.fill", "agents.task")
    await action("form.press", "agents.create")
    await waitFor("durable child fork response") {
      store.agentJobs.contains {
        $0.task == "Owned nested branch" && $0.parent == "owned-child" &&
        $0.forkSource == "agent-owned-child" && $0.model == "picked" && $0.state == "queued"
      }
    }
    await action("gone", "agents.create")
    print("PASS root form opens; only the completed child gets a fork action; exact child and chosen model queued")
  }

  @MainActor private static func waitFor(_ label: String, condition: () -> Bool) async {
    for _ in 0..<160 {
      if condition() { return }
      try? await Task.sleep(for: .milliseconds(75))
    }
    fail(label)
  }

  private static func action(_ operation: String, _ name: String) async {
    for _ in 0..<40 {
      if await runAX(operation, name) == 0 { return }
      try? await Task.sleep(for: .milliseconds(75))
    }
    _ = await runAX("dump", "")
    fail("AX \(operation) \(name)")
  }

  private static func fail(_ label: String) -> Never {
    FileHandle.standardError.write(Data("FAIL \(label)\n".utf8))
    exit(1)
  }

  private static func runAX(_ operation: String, _ name: String) async -> Int32 {
    await Task.detached {
      let child = Process()
      child.executableURL = URL(fileURLWithPath: CommandLine.arguments[0])
      child.arguments = ["--ax", String(getpid()), operation, name]
      do { try child.run() } catch { return 5 }
      child.waitUntilExit()
      return child.terminationStatus
    }.value
  }

  private static func accessibility(pid: pid_t, operation requested: String, name: String) -> Int32 {
    let formOnly = requested.hasPrefix("form.")
    let operation = formOnly ? String(requested.dropFirst("form.".count)) : requested
    let app = AXUIElementCreateApplication(pid)
    AXUIElementSetMessagingTimeout(app, 1)
    func value(_ node: AXUIElement, _ key: String) -> Any? {
      var result: CFTypeRef?
      return AXUIElementCopyAttributeValue(node, key as CFString, &result) == .success ? result : nil
    }
    func text(_ node: AXUIElement, _ key: String) -> String { value(node, key) as? String ?? "" }
    var nodes: [AXUIElement] = []
    func scan(_ node: AXUIElement, depth: Int = 0, insideSheet: Bool = false) {
      guard depth < 30, nodes.count < 800 else { return }
      let inSheet = insideSheet || text(node, kAXRoleAttribute) == kAXSheetRole
      if !formOnly || inSheet { nodes.append(node) }
      for child in value(node, kAXChildrenAttribute) as? [AXUIElement] ?? [] {
        scan(child, depth: depth + 1, insideSheet: inSheet)
      }
    }
    guard let windows = value(app, kAXWindowsAttribute) as? [AXUIElement], !windows.isEmpty else { return 5 }
    for window in windows { scan(window) }
    if operation == "dump" {
      for node in nodes {
        print([kAXRoleAttribute, kAXIdentifierAttribute, kAXTitleAttribute,
               kAXDescriptionAttribute, kAXValueAttribute].map { text(node, $0) }.joined(separator: " | "))
      }
      return 0
    }
    let hits = nodes.filter { node in
      [kAXIdentifierAttribute, kAXTitleAttribute, kAXDescriptionAttribute, kAXValueAttribute]
        .contains { text(node, $0) == name }
    }
    if operation == "count" {
      return 10 + Int32(hits.count { text($0, kAXRoleAttribute) == kAXButtonRole })
    }
    if operation == "gone" { return hits.isEmpty ? 0 : 2 }
    if operation == "show" { return hits.isEmpty ? 2 : 0 }
    let roles = operation == "menu" ? [kAXPopUpButtonRole] : [kAXButtonRole, kAXMenuItemRole]
    let node = operation == "fill"
      ? hits.first { text($0, kAXRoleAttribute) == kAXTextAreaRole }
      : hits.first { roles.contains(text($0, kAXRoleAttribute)) }
    guard let node else { return 2 }
    if operation == "fill" {
      return AXUIElementSetAttributeValue(node, kAXValueAttribute as CFString,
                                          "Owned nested branch" as CFString) == .success ? 0 : 3
    }
    return AXUIElementPerformAction(node, kAXPressAction as CFString) == .success ? 0 : 3
  }
}
