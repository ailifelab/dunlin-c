// 只驱动本轮签名应用的目录选择器。禁止枚举或记录文件列表、最近访问位置和系统菜单。
import AppKit
import ApplicationServices
import Foundation

let args = CommandLine.arguments
func stop(_ label: String) -> Never {
  print("FAIL", label)
  exit(4)
}
guard args.count == 3, let pid = pid_t(args[1]),
      let owned = NSRunningApplication(processIdentifier: pid),
      owned.bundleIdentifier == "org.dunlin.desktop",
      let actual = owned.executableURL?.resolvingSymlinksInPath().path
else { stop("应用身份") }
let repo = URL(fileURLWithPath: FileManager.default.currentDirectoryPath, isDirectory: true)
let build = repo.appendingPathComponent("build", isDirectory: true).resolvingSymlinksInPath()
let catalog = build.appendingPathComponent("mac-dsh-live/published", isDirectory: true)
let directory = URL(fileURLWithPath: args[2], isDirectory: true).resolvingSymlinksInPath()
let pins = try JSONSerialization.jsonObject(
  with: Data(contentsOf: repo.appendingPathComponent("catalogs/dsh-test-pins.json"))) as! [[String:Any]]
let fixed = pins.map { ($0["name"] as! String) + "-" + ($0["version"] as! String) }
guard fixed.count == 6, fixed.contains(directory.lastPathComponent),
      directory.deletingLastPathComponent().path == catalog.path,
      actual.hasPrefix(build.path + "/"), actual.hasSuffix("/Dunlin Copilot.app/Contents/MacOS/Dunlin Copilot")
else { stop("只允许隔离构建与固定包路径") }
let app = AXUIElementCreateApplication(pid)
func value(_ e: AXUIElement, _ key: String) -> CFTypeRef? {
  var answer: CFTypeRef?
  guard AXUIElementCopyAttributeValue(e,key as CFString,&answer) == .success else { return nil }
  return answer
}
func text(_ e: AXUIElement, _ key: String) -> String { value(e,key) as? String ?? "" }
func focus() -> AXUIElement? {
  guard let field = value(app,kAXFocusedUIElementAttribute),
        CFGetTypeID(field) == AXUIElementGetTypeID() else { return nil }
  return (field as! AXUIElement)
}
func windows() -> [AXUIElement] { value(app,kAXWindowsAttribute) as? [AXUIElement] ?? [] }
func scan(_ node: AXUIElement, _ n: Int, _ test: (AXUIElement)->Bool) -> AXUIElement? {
  if test(node) { return node }
  if n < 1 { return nil }
  let role = text(node,kAXRoleAttribute)
  if ["AXOutline","AXTable","AXBrowser","AXGrid","AXMenuBar","AXWebArea","AXList"].contains(role) { return nil }
  for item in value(node,kAXChildrenAttribute) as? [AXUIElement] ?? [] {
    if let found = scan(item,n-1,test) { return found }
  }
  return nil
}
func find(_ test: (AXUIElement)->Bool) -> AXUIElement? {
  for w in windows() {
    if let found = scan(w,16,test) { return found }
  }
  return nil
}
func delay(_ seconds: TimeInterval = 0.14) {
  RunLoop.current.run(until: Date().addingTimeInterval(seconds))
}
func wait(_ seconds: TimeInterval = 6,_ condition: ()->Bool) -> Bool {
  let end = Date().addingTimeInterval(seconds)
  while Date() < end {
    if condition() { return true }
    delay()
  }
  return false
}
func key(_ code: CGKeyCode, _ flags: CGEventFlags = []) {
  // 只允许系统面板的定位快捷键和确认、取消。目录文本单独经面板字段设置。
  guard !owned.isTerminated, owned.isActive, [5,36,53].contains(code),
        NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { stop("本次应用不在前台") }
  var receiver = pid
  if let current = focus() {
    var fieldPID: pid_t = 0
    if AXUIElementGetPid(current,&fieldPID) == .success && fieldPID > 0 && fieldPID != pid {
      guard isPanel(), let panel = NSRunningApplication(processIdentifier: fieldPID),
            panel.bundleIdentifier == "com.apple.appkit.xpc.openAndSavePanelService"
      else { stop("非本次面板的焦点") }
      receiver = fieldPID
    }
  }
  print("KEY",code,"owned panel",receiver != pid)
  for down in [true, false] {
    guard let ev = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: down) else { stop("键盘事件") }
    ev.flags = flags
    guard NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { stop("目标窗口已切换") }
    if code != 53 {
      guard isPanel(), windows().first.map({ text($0,kAXIdentifierAttribute) == "open-panel" }) == true
        else { stop("目录选择器未处于活动状态") }
      ev.post(tap: .cghidEventTap)
    } else { ev.postToPid(receiver) }
  }
}
func press(_ e: AXUIElement) {
  AXUIElementSetMessagingTimeout(e,1)
  let rc = AXUIElementPerformAction(e,kAXPressAction as CFString)
  // 模态面板可能延迟返回。超时后只检查目标状态，绝不重发动作。
  if rc != .success && rc != .cannotComplete { stop("窗口操作 \(rc.rawValue)") }
}
func isPanel() -> Bool {
  find { item in
    let role = text(item,kAXRoleAttribute)
    return (role == "AXSheet" || role == "AXWindow" || role == "AXDialog")
      && (text(item,kAXIdentifierAttribute).contains("open-panel") ||
        text(item,kAXSubroleAttribute) == "AXDialog" || role == "AXSheet")
  } != nil
}
guard owned.isActive, !isPanel() else { stop("需要独立的插件设置窗口") }
guard let add = find({ e in
  ["AXMenuButton","AXButton","AXPopUpButton"].contains(text(e,kAXRoleAttribute)) &&
    [kAXDescriptionAttribute,kAXTitleAttribute,kAXValueAttribute].contains { text(e,$0) == "添加插件" }
}) else { stop("添加插件按钮不可见") }
press(add)
var local: AXUIElement?
guard wait(5,{
  local = find { e in
    text(e,kAXRoleAttribute) == "AXMenuItem" &&
      [kAXTitleAttribute,kAXDescriptionAttribute].contains { text(e,$0) == "从本地目录导入…" }
  }
  return local != nil
}) else { key(53); stop("本地导入项不可见") }
print("MENU local")
press(local!)
guard wait(6, isPanel) else {
  print("WINDOWS", windows().map { (text($0,kAXRoleAttribute),text($0,kAXSubroleAttribute),text($0,kAXIdentifierAttribute)) })
  key(53); stop("未出现文件面板")
}
delay(0.45)
key(5,[.maskCommand,.maskShift])
guard wait(5, {
  guard let field = focus() else { return false }
  return ["AXTextField","AXComboBox"].contains(text(field,kAXRoleAttribute)) &&
    !text(field,kAXSubroleAttribute).contains("Secure")
}), let field = focus() else {
  print("FOCUS", focus().map { text($0,kAXRoleAttribute) } ?? "-")
  print("PANEL",windows().map { (text($0,kAXRoleAttribute),text($0,kAXSubroleAttribute),text($0,kAXIdentifierAttribute)) })
  if let panel = windows().first {
    _ = scan(panel,10) { e in
      if ["AXSheet","AXTextField","AXComboBox","AXTextArea"].contains(text(e,kAXRoleAttribute)) {
        print("FIELD",text(e,kAXRoleAttribute),text(e,kAXSubroleAttribute),text(e,kAXIdentifierAttribute))
      }
      return false
    }
  }
  key(53); stop("未进入前往文件夹")
}
let path = directory.path + "/"
guard AXUIElementSetAttributeValue(field,kAXValueAttribute as CFString,path as CFString) == .success,
      text(field,kAXValueAttribute) == path else { key(53); stop("未能准确写入固定目录") }
delay(0.45)
guard text(field,kAXValueAttribute) == path else { key(53); stop("目录输入有变") }
key(36)
delay(0.6)
let folder = directory.lastPathComponent
guard wait(5,{
  find({ e in
    let role = text(e,kAXRoleAttribute)
    return ["AXPopUpButton","AXMenuButton","AXButton","AXStaticText"].contains(role)
      && [kAXValueAttribute,kAXTitleAttribute,kAXDescriptionAttribute].contains { text(e,$0) == folder }
  }) != nil
}) else { key(53); stop("未确认固定目录名") }
guard let choose = find({ e in
  text(e,kAXRoleAttribute) == "AXButton" && ["Open", "Choose", "打开", "选取", "选择"].contains(text(e,kAXTitleAttribute))
}) else { key(53); stop("未找到选取按钮") }
print("PICK", folder)
press(choose)
guard wait(10, { !isPanel() }) else { key(53); stop("目录选择器未关闭") }
print("SELECTED", folder)
