import AppKit
import ApplicationServices

let args = CommandLine.arguments
guard args.count == 3 || args.count == 4, let pid = pid_t(args[1]),
      let fixture = NSRunningApplication(processIdentifier: pid),
      fixture.bundleIdentifier == "org.dunlin.desktop",
      let bundle = fixture.bundleURL,
      bundle.path.contains("/build/desktop/collab-message-pages."),
      bundle.path.hasSuffix("/xcode/Build/Products/Debug/Dunlin Copilot.app"),
      AXIsProcessTrusted() else { exit(2) }

func attribute(_ node: AXUIElement, _ key: String) -> CFTypeRef? {
  var value: CFTypeRef?
  guard AXUIElementCopyAttributeValue(node, key as CFString, &value) == .success else { return nil }
  return value
}

let keys = [kAXIdentifierAttribute, kAXTitleAttribute, kAXDescriptionAttribute, kAXValueAttribute]
func labels(_ node: AXUIElement) -> [String] {
  keys.compactMap { attribute(node, $0) as? String }
}

func role(_ node: AXUIElement) -> String { attribute(node, kAXRoleAttribute) as? String ?? "" }
func children(_ node: AXUIElement) -> [AXUIElement] {
  attribute(node, kAXChildrenAttribute) as? [AXUIElement] ?? []
}

var nodes: [AXUIElement] = []
func scan(_ node: AXUIElement, depth: Int = 0) {
  guard depth < 24, nodes.count < 5000 else { return }
  nodes.append(node)
  for child in children(node) {
    scan(child, depth: depth + 1)
  }
}

let app = AXUIElementCreateApplication(pid)
scan(app)
let mode = args[2]
if mode == "dump" {
  for node in nodes {
    let values = Set(labels(node).filter { !$0.isEmpty }).sorted()
    let kind = role(node)
    if kind == kAXStaticTextRole && children(node).contains(where: {
      role($0) == kind && Set(labels($0).filter { !$0.isEmpty }) == Set(values)
    }) { continue }
    if !values.isEmpty { print(kind, values.joined(separator: " | ")) }
  }
  exit(0)
}

guard args.count == 4 else { exit(2) }
let label = args[3]
let projectLabels = ["普通聊天", "Owned Partial", "Owned Exact"]
let target: AXUIElement?
switch mode {
case "press" where ["agents.open", "更早的协作消息", "刷新"].contains(label):
  target = nodes.first { role($0) == kAXButtonRole && labels($0).contains(label) }
case "project" where projectLabels.contains(label):
  target = nodes.first { role($0) == kAXPopUpButtonRole && labels($0).contains(label) }
case "choose" where projectLabels.contains(label):
  let menus = nodes.filter { role($0) == kAXPopUpButtonRole }.compactMap {
    attribute($0, kAXShownMenuUIElementAttribute)
  }
  for menu in menus where CFGetTypeID(menu) == AXUIElementGetTypeID() {
    scan(unsafeBitCast(menu, to: AXUIElement.self))
  }
  target = nodes.first { role($0) == kAXMenuItemRole && labels($0).contains(label) }
default:
  exit(2)
}
guard let target else { exit(3) }
let result = AXUIElementPerformAction(target, kAXPressAction as CFString)
print(result.rawValue)
exit(result == .success ? 0 : 4)
