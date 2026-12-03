import AppKit
import ApplicationServices

let arguments = CommandLine.arguments
guard arguments.count >= 3, let pid = pid_t(arguments[1]),
      let fixture = NSRunningApplication(processIdentifier: pid),
      let bundle = fixture.bundleURL?.lastPathComponent,
      (bundle == "GoalFixture.app" && fixture.bundleIdentifier == "org.dunlin.desktop") ||
      (bundle == "Dunlin Schedule Catalog Fixture.app" &&
        fixture.bundleIdentifier == "org.dunlin.desktop.schedule-catalog-fixture") else {
  fatalError("Expected an owned schedule fixture")
}

func attribute(_ node: AXUIElement, _ key: String) -> Any? {
  var value: CFTypeRef?
  guard AXUIElementCopyAttributeValue(node, key as CFString, &value) == .success else { return nil }
  return value
}

func text(_ node: AXUIElement, _ key: String) -> String { attribute(node, key) as? String ?? "" }
let clue = arguments[2]
let action = arguments.count > 3 ? arguments[3] : ""
let menuItems = ["指定时刻", "固定间隔", "每天", "每周", "Cron"]
var nodes: [AXUIElement] = []
func scan(_ node: AXUIElement, depth: Int) {
  guard depth < 24, nodes.count < 500 else { return }
  nodes.append(node)
  for child in attribute(node, kAXChildrenAttribute) as? [AXUIElement] ?? [] { scan(child, depth: depth + 1) }
}
let app = AXUIElementCreateApplication(pid)
for window in attribute(app, kAXWindowsAttribute) as? [AXUIElement] ?? [] { scan(window, depth: 0) }
if action == "choose" && menuItems.contains(clue) {
  for popup in nodes.filter({ text($0, kAXIdentifierAttribute) == "schedule.kind" }) {
    if let value = attribute(popup, kAXShownMenuUIElementAttribute) {
      let raw = value as CFTypeRef
      if CFGetTypeID(raw) == AXUIElementGetTypeID() {
        scan(unsafeBitCast(raw, to: AXUIElement.self), depth: 0)
      }
    }
  }
  guard let item = nodes.first(where: {
    text($0, kAXRoleAttribute) == kAXMenuItemRole && text($0, kAXTitleAttribute) == clue
  }) else { exit(2) }
  exit(AXUIElementPerformAction(item, kAXPressAction as CFString) == .success ? 0 : 3)
}
let controls = nodes.filter { text($0, kAXIdentifierAttribute) == clue }
let matching = controls + nodes.filter { node in
  ["取消定时任务", "新建定时任务", "此聊天暂无定时任务。", "Fixture reminder", "Updated fixture reminder",
    "时间规则无效。请检查时间、时区或间隔。", "Owned competing title",
    "Owned pagination first page", "Owned pagination later row", "Owned pagination edited row"].contains(clue)
    && [kAXTitleAttribute, kAXDescriptionAttribute, kAXValueAttribute].contains { text(node, $0) == clue }
}
if action == "dump" {
  print("Fixture AX trust:", AXIsProcessTrusted())
  for node in nodes {
    let id = text(node, kAXIdentifierAttribute)
    let role = text(node, kAXRoleAttribute)
    if id.hasPrefix("schedule.") || [kAXTextAreaRole, kAXSheetRole, kAXTextFieldRole, kAXButtonRole].contains(role) {
      print(role, id, text(node, kAXTitleAttribute), text(node, kAXDescriptionAttribute))
    }
  }
  exit(0)
}
guard let target = matching.first else { exit(2) }
if action == "exists" { exit(0) }
if action == "value", clue == "schedule.kind", arguments.count == 5 {
  exit([kAXTitleAttribute, kAXValueAttribute].contains { text(target, $0) == arguments[4] } ? 0 : 2)
}
if action == "press" {
  guard ["schedule.open", "schedule.new", "schedule.edit", "schedule.save", "schedule.cancel", "schedule.kind",
    "schedule.confirmCancel", "schedule.close", "schedule.back", "取消定时任务", "chat.row.catalog",
    "schedule.nextPage", "schedule.previousPage"].contains(clue) else { exit(4) }
  let result = AXUIElementPerformAction(target, kAXPressAction as CFString)
  exit(result == .success ? 0 : 3)
}
if action == "set", arguments.count == 5,
   ["schedule.title", "schedule.prompt", "schedule.seconds", "schedule.time", "schedule.zone"].contains(clue) {
  let field = clue == "schedule.prompt" && text(target, kAXRoleAttribute) != kAXTextAreaRole
    ? nodes.first { text($0, kAXRoleAttribute) == kAXTextAreaRole } ?? target : target
  _ = AXUIElementSetAttributeValue(field, kAXFocusedAttribute as CFString, kCFBooleanTrue)
  let result = AXUIElementSetAttributeValue(field, kAXValueAttribute as CFString, arguments[4] as CFString)
  exit(result == .success ? 0 : 3)
}
exit(4)
