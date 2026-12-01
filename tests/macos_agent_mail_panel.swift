import AppKit
import ApplicationServices
import SwiftUI

@main struct AgentMailPanelFixture {
  @MainActor static func main() {
    if CommandLine.arguments.dropFirst().first == "--ax" {
      exit(accessibility(Array(CommandLine.arguments.dropFirst(2))))
    }
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    app.finishLaunching()
    let store = WorkspaceStore()
    Task {
      for _ in 0..<240 {
        if store.configurationReady, !store.creatingChat,
           let project = store.projects.first(where: { $0.id == "owned-mail" }) {
          store.openProject(project)
          let view = AgentCollaborationView().environmentObject(store).frame(width: 980, height: 840)
          let window = NSWindow(contentViewController: NSHostingController(rootView: view))
          window.title = "Owned Agent Mail Fixture"
          window.center()
          window.makeKeyAndOrderFront(nil)
          await exercise(store)
          withExtendedLifetime(window) { exit(0) }
        }
        try? await Task.sleep(for: .milliseconds(50))
      }
      fatalError("The owned project was not loaded")
    }
    app.run()
  }

  private struct Message: Decodable {
    let id: Int64
    let text: String
    let state: String
  }

  @MainActor private static func exercise(_ store: WorkspaceStore) async {
    func current() async -> Message? {
      await withCheckedContinuation { result in
        store.readLocalView(["op": "agents.messages", "project": "owned-mail"], as: [Message].self) {
          result.resume(returning: $0.data?.first)
        }
      }
    }
    guard let original = await current(), original.state == "pending" else {
      fatalError("Missing pending fixture message")
    }
    await action("edit")
    await action("replace")
    await action("save")
    for _ in 0..<60 {
      if let row = await current(), row.id == original.id, row.state == "pending",
         row.text == "Edited through SwiftUI" {
        print("PASS SwiftUI edits the original pending message sequence")
        await action("discard")
        for _ in 0..<60 {
          if let final = await current(), final.id == original.id, final.state == "discarded",
             final.text == row.text {
            print("PASS SwiftUI cancels the revised pending message")
            return
          }
          try? await Task.sleep(for: .milliseconds(70))
        }
        fatalError("SwiftUI cancel did not commit")
      }
      try? await Task.sleep(for: .milliseconds(70))
    }
    fatalError("SwiftUI edit did not commit")
  }

  private static func action(_ operation: String) async {
    let executable = CommandLine.arguments[0]
    for _ in 0..<55 {
      let status = await Task.detached {
        let child = Process()
        child.executableURL = URL(fileURLWithPath: executable)
        child.arguments = ["--ax", String(getpid()), operation]
        do { try child.run() } catch { return Int32(5) }
        child.waitUntilExit()
        return child.terminationStatus
      }.value
      if status == 0 { return }
      if status == 5 { fatalError("Owned Accessibility subprocess unavailable") }
      try? await Task.sleep(for: .milliseconds(90))
    }
    fatalError("Could not drive owned SwiftUI control: \(operation), AX trust: \(AXIsProcessTrusted())")
  }

  private static func accessibility(_ args: [String]) -> Int32 {
    guard args.count == 2, let pid = pid_t(args[0]), pid == getppid(),
          NSRunningApplication(processIdentifier: pid)?.bundleURL == Bundle.main.bundleURL else { return 5 }
    let app = AXUIElementCreateApplication(pid)
    AXUIElementSetMessagingTimeout(app, 1)
    func value(_ node: AXUIElement, _ key: String) -> Any? {
      var result: CFTypeRef?
      return AXUIElementCopyAttributeValue(node, key as CFString, &result) == .success ? result : nil
    }
    var nodes: [AXUIElement] = []
    func scan(_ node: AXUIElement, depth: Int) {
      guard depth < 25, nodes.count < 600 else { return }
      nodes.append(node)
      for child in value(node, kAXChildrenAttribute) as? [AXUIElement] ?? [] {
        scan(child, depth: depth + 1)
      }
    }
    for window in value(app, kAXWindowsAttribute) as? [AXUIElement] ?? [] { scan(window, depth: 0) }
    if args[1] == "replace" {
      guard let field = nodes.first(where: { value($0, kAXRoleAttribute) as? String == kAXTextAreaRole }) else { return 2 }
      AXUIElementSetAttributeValue(field, kAXFocusedAttribute as CFString, kCFBooleanTrue)
      return AXUIElementSetAttributeValue(field, kAXValueAttribute as CFString,
                                          "Edited through SwiftUI" as CFString) == .success ? 0 : 3
    }
    guard let title = ["edit": "编辑", "save": "保存", "discard": "取消投递"][args[1]],
          let button = nodes.first(where: { node in
            value(node, kAXRoleAttribute) as? String == kAXButtonRole &&
            [kAXTitleAttribute, kAXDescriptionAttribute].contains { value(node, $0) as? String == title }
          }) else { return 2 }
    return AXUIElementPerformAction(button, kAXPressAction as CFString) == .success ? 0 : 3
  }
}
