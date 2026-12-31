// 真实窗口回归专用：通过 AXShowMenu 打开项目标题菜单并点击指定菜单项。
import AppKit
import ApplicationServices
import Foundation

let args = CommandLine.arguments
guard args.count >= 5, let pid = pid_t(args[1]) else { exit(64) }
let app = AXUIElementCreateApplication(pid)
let target = args[3]
let itemTitle = args[4]

func attribute(_ node: AXUIElement, _ key: String) -> Any? {
  var value: CFTypeRef?
  guard AXUIElementCopyAttributeValue(node, key as CFString, &value) == .success else { return nil }
  return value
}
func text(_ node: AXUIElement, _ key: String) -> String { attribute(node, key) as? String ?? "" }

var nodes: [AXUIElement] = []
func visit(_ node: AXUIElement, _ depth: Int) {
  guard depth < 40, nodes.count < 4000 else { return }
  nodes.append(node)
  for child in attribute(node, kAXChildrenAttribute) as? [AXUIElement] ?? [] { visit(child, depth + 1) }
}
let windows = attribute(app, kAXWindowsAttribute) as? [AXUIElement] ?? []
let scanRoot: AXUIElement = (attribute(app, kAXMainWindowAttribute).map { $0 as! AXUIElement }) ??
  (attribute(app, kAXFocusedWindowAttribute).map { $0 as! AXUIElement }) ?? windows.first!
visit(scanRoot, 0)
guard let hit = nodes.first(where: {
  let id = text($0, kAXIdentifierAttribute), desc = text($0, kAXDescriptionAttribute)
  let title = text($0, kAXTitleAttribute)
  return id == target || desc == target || title == target
}) else { print("target-miss"); exit(3) }
// 通过项目标题按钮的真实右键事件打开其 NSMenu；AXShowMenu 对自定义按钮不稳定。
if let position = attribute(hit, kAXPositionAttribute), let size = attribute(hit, kAXSizeAttribute),
   CFGetTypeID(position as CFTypeRef) == AXValueGetTypeID(),
   CFGetTypeID(size as CFTypeRef) == AXValueGetTypeID() {
  var origin = CGPoint.zero, dimensions = CGSize.zero
  guard AXValueGetValue(position as! AXValue, .cgPoint, &origin),
        AXValueGetValue(size as! AXValue, .cgSize, &dimensions),
        dimensions.width > 0, dimensions.height > 0 else { print("frame-miss"); exit(4) }
  let point = CGPoint(x: origin.x + dimensions.width / 2, y: origin.y + dimensions.height / 2)
  NSRunningApplication(processIdentifier: pid)?.activate(options: [.activateIgnoringOtherApps])
  usleep(100_000)
  _ = CGWarpMouseCursorPosition(point)
  for type in [CGEventType.rightMouseDown, .rightMouseUp] {
    CGEvent(mouseEventSource: nil, mouseType: type, mouseCursorPosition: point,
            mouseButton: .right)?.post(tap: .cghidEventTap)
    usleep(30_000)
  }
  usleep(250_000)
} else { print("frame-miss"); exit(4) }

var menuNodes: [AXUIElement] = []
func visitMenu(_ node: AXUIElement, _ depth: Int) {
  guard depth < 12, menuNodes.count < 2000 else { return }
  menuNodes.append(node)
  for child in attribute(node, kAXChildrenAttribute) as? [AXUIElement] ?? [] {
    visitMenu(child, depth + 1)
  }
}
if let shown = attribute(hit, "AXShownMenuUIElement"),
   CFGetTypeID(shown as CFTypeRef) == AXUIElementGetTypeID() {
  visitMenu(shown as! AXUIElement, 0)
}
if menuNodes.isEmpty {
  for window in attribute(app, kAXWindowsAttribute) as? [AXUIElement] ?? [] { visitMenu(window, 0) }
}
guard let item = menuNodes.first(where: {
  text($0, kAXRoleAttribute) == kAXMenuItemRole && text($0, kAXTitleAttribute) == itemTitle
}) else {
  for node in menuNodes where text(node, kAXRoleAttribute) == kAXMenuItemRole {
    print("ITEM \(text(node, kAXTitleAttribute)) enabled=\(attribute(node, kAXEnabledAttribute) as? Bool ?? false)")
  }
  print("item-miss"); exit(5)
}
let enabled = attribute(item, kAXEnabledAttribute) as? Bool ?? true
print("item enabled=\(enabled)")
guard enabled else { exit(6) }
let pressed = AXUIElementPerformAction(item, kAXPressAction as CFString)
print("press \(pressed.rawValue)")
exit(pressed == .success ? 0 : 7)
