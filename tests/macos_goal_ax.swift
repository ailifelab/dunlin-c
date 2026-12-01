// Inspect or press controls in the dedicated, isolated GoalFixture app.
import AppKit
import ApplicationServices

let arguments = CommandLine.arguments
guard arguments.count >= 3, let pid = pid_t(arguments[1]),
      let fixture = NSRunningApplication(processIdentifier: pid),
      fixture.bundleIdentifier == "org.dunlin.desktop",
      fixture.bundleURL?.lastPathComponent == "GoalFixture.app" else {
  fatalError("GoalFixture is the only supported target")
}

func attribute(_ node: AXUIElement, _ key: String) -> Any? {
  var value: CFTypeRef?
  guard AXUIElementCopyAttributeValue(node, key as CFString, &value) == .success else { return nil }
  return value
}

func text(_ node: AXUIElement, _ key: String) -> String { attribute(node, key) as? String ?? "" }
var nodes: [AXUIElement] = []
func scan(_ element: AXUIElement, depth: Int) {
  guard depth < 18, nodes.count < 240 else { return }
  nodes.append(element)
  for child in attribute(element, kAXChildrenAttribute) as? [AXUIElement] ?? [] {
    scan(child, depth: depth + 1)
  }
}

let app = AXUIElementCreateApplication(pid)
for window in attribute(app, kAXWindowsAttribute) as? [AXUIElement] ?? [] {
  scan(window, depth: 0)
}
if arguments[2] == "dump" {
  for node in nodes {
    print(text(node, kAXRoleAttribute), text(node, kAXIdentifierAttribute),
          text(node, kAXTitleAttribute), text(node, kAXDescriptionAttribute),
          text(node, kAXValueAttribute))
  }
} else {
  guard arguments.count == 4, arguments[2] == "press",
        ["goal.open", "goal.pause", "goal.resume", "goal.close"].contains(arguments[3]),
        let element = nodes.first(where: { text($0, kAXIdentifierAttribute) == arguments[3] }) else { exit(2) }
  let result = AXUIElementPerformAction(element, kAXPressAction as CFString)
  print(result.rawValue)
  exit(result == .success ? 0 : 3)
}
