// Native acceptance utility; use only for the owned Dunlin C application.
// Allow actions require per-proposal operator review and task authorization.
// Never invoke allow automatically from a model/event callback.
import AppKit
import ApplicationServices
import Foundation

let args = CommandLine.arguments
guard let pid = pid_t(args[1]),
  NSRunningApplication(processIdentifier: pid)?.bundleIdentifier == "org.dunlin.desktop"
else { fatalError("Only owned Dunlin C application targets are supported") }
let app = AXUIElementCreateApplication(pid)
func attr(_ e: AXUIElement, _ key: String) -> Any? {
  var v: CFTypeRef?
  guard AXUIElementCopyAttributeValue(e, key as CFString, &v) == .success else { return nil }
  return v
}
func text(_ e: AXUIElement, _ key: String) -> String { attr(e, key) as? String ?? "" }
var nodes: [AXUIElement] = []
let windowsOnly = ProcessInfo.processInfo.environment["DUNLIN_AX_WINDOWS"] == "1"
let mode = args.count > 2 ? args[2] : "dump"
if mode == "quit" {
  // 正常退出不依赖窗口树。锁屏或关闭浮窗时尤其不能先去枚举失效的窗口引用。
  guard windowsOnly, let owned = NSRunningApplication(processIdentifier: pid),
        owned.terminate() else { exit(4) }
  print(0)
  exit(0)
}
// 长侧栏会排在输入框前。验收窗口允许更多节点，但不能把截断当作按钮不存在。
let nodeLimit = windowsOnly ? 4200 : 800
var truncated = false
func scan(_ e: AXUIElement, _ depth: Int) {
  guard depth < 18 else { return }
  guard nodes.count < nodeLimit else { truncated = true; return }
  nodes.append(e)
  for c in attr(e, kAXChildrenAttribute) as? [AXUIElement] ?? [] { scan(c, depth + 1) }
}
// 专用验收只扫描目标进程的窗口，避免把系统菜单或最近使用的项目写入日志。
let reviewing = windowsOnly && mode == "press" && args.count > 3 && args[3].hasPrefix("approval.")
if reviewing || (windowsOnly && mode == "dump" && ProcessInfo.processInfo.environment["REVIEW_FOCUS"] == "1") {
  _ = AXUIElementSetAttributeValue(app, kAXFrontmostAttribute as CFString, kCFBooleanTrue)
  Thread.sleep(forTimeInterval: 0.12)
}
if !windowsOnly { scan(app, 0) }
for window in attr(app, kAXWindowsAttribute) as? [AXUIElement] ?? [] {
  // 锁屏期间系统可能返回应用对象。拒绝把菜单当作测试窗口继续扫描。
  if windowsOnly && (CFEqual(window, app) || text(window, kAXRoleAttribute) == kAXApplicationRole) { exit(6) }
  // 审批仅定位目标进程的可见审批面板，不能命中聊天正文里的同名项。
  if reviewing && !text(window,kAXIdentifierAttribute).hasPrefix("chat.approval.") { continue }
  if !nodes.contains(where: { CFEqual($0, window) }) { scan(window, 1) }
}
if windowsOnly && truncated && mode != "front" {
  FileHandle.standardError.write(Data("验收窗口超过节点上限 \(nodeLimit)\n".utf8))
  exit(5)
}
if mode == "dump" || mode == "dump-frames" {
  for (i, e) in nodes.enumerated() {
    let role = text(e, kAXRoleAttribute)
    let sub = text(e, kAXSubroleAttribute)
    let value =
      sub.contains("Secure")
      ? "<redacted>" : String(describing: attr(e, kAXValueAttribute) ?? "").prefix(windowsOnly ? 4096 : 180)
    var frame = ""
    if mode == "dump-frames", let position = attr(e, kAXPositionAttribute), let size = attr(e, kAXSizeAttribute),
       CFGetTypeID(position as CFTypeRef) == AXValueGetTypeID(),
       CFGetTypeID(size as CFTypeRef) == AXValueGetTypeID() {
      var origin = CGPoint.zero
      var dimensions = CGSize.zero
      if AXValueGetValue(position as! AXValue, .cgPoint, &origin),
         AXValueGetValue(size as! AXValue, .cgSize, &dimensions) {
        frame = " [ax-frame \(origin.x) \(origin.y) \(dimensions.width) \(dimensions.height)]"
      }
    }
    print(
      i, role, text(e, kAXIdentifierAttribute), text(e, kAXTitleAttribute),
      text(e, kAXDescriptionAttribute), String(value) + frame)
  }
} else if mode == "front" {
  print(
    AXUIElementSetAttributeValue(app, kAXFrontmostAttribute as CFString, kCFBooleanTrue).rawValue)
} else {
  let name = args[3]
  guard
    var e =
      (name.hasPrefix("#")
        ? Int(name.dropFirst()).flatMap { nodes.indices.contains($0) ? nodes[$0] : nil } : nil)
      ?? nodes.first(where: {
        text($0, kAXIdentifierAttribute) == name || text($0, kAXTitleAttribute) == name
          || text($0, kAXDescriptionAttribute) == name || text($0, kAXValueAttribute) == name
      })
  else {
    print("not found", name)
    exit(2)
  }
  if mode == "enabled" {
    // 未取得属性不能视作禁用，也不能凭控件可见推断可操作。
    guard windowsOnly, let enabled = attr(e, kAXEnabledAttribute) as? Bool else { exit(5) }
    print(enabled ? 1 : 0)
    exit(0)
  }
  if mode == "frame" || mode == "hover" || mode == "scroll" {
    guard let position = attr(e, kAXPositionAttribute), let size = attr(e, kAXSizeAttribute),
      CFGetTypeID(position as CFTypeRef) == AXValueGetTypeID(),
      CFGetTypeID(size as CFTypeRef) == AXValueGetTypeID()
    else { exit(3) }
    var origin = CGPoint.zero
    var dimensions = CGSize.zero
    guard AXValueGetValue(position as! AXValue, .cgPoint, &origin),
      AXValueGetValue(size as! AXValue, .cgSize, &dimensions), dimensions.width > 0, dimensions.height > 0
    else { exit(3) }
    if mode == "frame" {
      print(origin.x, origin.y, dimensions.width, dimensions.height)
    } else if mode == "scroll" {
      // 只向已核对的前台测试窗口发送手势，不能移动光标或把滚动投递到其他应用。
      guard windowsOnly, name == "chat.transcript", text(e, kAXRoleAttribute) == kAXScrollAreaRole,
            args.count == 5, let distance = Int32(args[4]), (-2000...2000).contains(distance)
      else { exit(3) }
      let center = CGPoint(x: origin.x + dimensions.width / 2, y: origin.y + dimensions.height / 2)
      // Core Graphics 的移动和结束分别是 2、4。AppKit 的同名阶段是 4、8，
      // 混用会让带距离的事件变成结束手势。
      for (phase, delta) in [(CGScrollPhase.began, Int32(0)), (.changed, distance), (.ended, 0)] {
        var target: AXUIElement?
        var owner: pid_t = 0
        guard NSWorkspace.shared.frontmostApplication?.processIdentifier == pid,
              AXUIElementCopyElementAtPosition(AXUIElementCreateSystemWide(), Float(center.x), Float(center.y),
                                               &target) == .success,
              let target, AXUIElementGetPid(target, &owner) == .success, owner == pid,
              let wheel = CGEvent(scrollWheelEvent2Source: nil, units: .pixel, wheelCount: 1,
                                  wheel1: delta, wheel2: 0, wheel3: 0)
        else { exit(6) }
        wheel.location = center
        wheel.setIntegerValueField(.scrollWheelEventScrollPhase, value: Int64(phase.rawValue))
        // 直接发往进程不会经过窗口的滚轮路由。每一阶段均在上方核对前台与命中点。
        wheel.setIntegerValueField(.eventTargetUnixProcessID, value: Int64(pid))
        wheel.post(tap: .cgSessionEventTap)
        Thread.sleep(forTimeInterval: 0.04)
      }
      print(0)
    } else {
      let center = CGPoint(x: origin.x + dimensions.width / 2, y: origin.y + dimensions.height / 2)
      var target: AXUIElement?
      var targetPID: pid_t = 0
      guard AXUIElementCopyElementAtPosition(AXUIElementCreateSystemWide(), Float(center.x),
                                             Float(center.y), &target) == .success,
        let target, AXUIElementGetPid(target, &targetPID) == .success, targetPID == pid,
        CGWarpMouseCursorPosition(center) == .success,
        let event = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved,
                                mouseCursorPosition: center, mouseButton: .left)
      else { exit(3) }
      event.post(tap: .cghidEventTap)
    }
    exit(0)
  }
  if mode == "type" {
    _ = AXUIElementSetAttributeValue(app, kAXFrontmostAttribute as CFString, kCFBooleanTrue)
    _ = AXUIElementSetAttributeValue(e, kAXFocusedAttribute as CFString, kCFBooleanTrue)
    RunLoop.current.run(until: Date().addingTimeInterval(0.1))
    if let pv = attr(e, kAXPositionAttribute), let sv = attr(e, kAXSizeAttribute) {
      var point = CGPoint.zero
      var size = CGSize.zero
      AXValueGetValue(pv as! AXValue, .cgPoint, &point)
      AXValueGetValue(sv as! AXValue, .cgSize, &size)
      point.x += size.width / 2
      point.y += size.height / 2
      for type in [CGEventType.leftMouseDown, .leftMouseUp] {
        CGEvent(
          mouseEventSource: nil, mouseType: type, mouseCursorPosition: point, mouseButton: .left)?
          .post(tap: .cghidEventTap)
      }
    }
    RunLoop.current.run(until: Date().addingTimeInterval(0.1))
    for down in [true, false] {
      let ev = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: down)!
      ev.flags = .maskCommand
      ev.post(tap: .cghidEventTap)
    }
    let chars = Array(args[4].utf16)
    for down in [true, false] {
      let ev = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: down)!
      chars.withUnsafeBufferPointer {
        ev.keyboardSetUnicodeString(stringLength: chars.count, unicodeString: $0.baseAddress!)
      }
      ev.post(tap: .cghidEventTap)
    }
  }
  if mode == "nonempty" {
    let value = text(e, kAXValueAttribute)
    print("nonempty", !value.isEmpty)
    exit(value.isEmpty ? 3 : 0)
  }
  if mode == "select" {
    for _ in 0..<8 {
      if text(e, kAXRoleAttribute) == "AXRow" { break }
      guard let parent = attr(e, kAXParentAttribute) else { break }
      e = parent as! AXUIElement
    }
    print(
      AXUIElementSetAttributeValue(e, kAXSelectedAttribute as CFString, kCFBooleanTrue).rawValue)
  }
  if mode == "close" {
    if let button = attr(e, kAXCloseButtonAttribute) {
      print(AXUIElementPerformAction(button as! AXUIElement, kAXPressAction as CFString).rawValue)
    }
  }
  if mode == "press" {
    let result = AXUIElementPerformAction(e, kAXPressAction as CFString)
    print(result.rawValue)
    exit(result == .success ? 0 : 3)
  }
  if mode == "increase" || mode == "decrease" {
    // 只操作本应用的协作或上下文偏好，禁止对任意弹窗发送增减事件。
    guard windowsOnly, name.hasPrefix("agents.limit.") || name == "context.retention" else { exit(4) }
    let action = mode == "increase" ? kAXIncrementAction : kAXDecrementAction
    let result = AXUIElementPerformAction(e, action as CFString)
    print(result.rawValue)
    exit(result == .success ? 0 : 3)
  }
  if mode == "set" {
    let result = AXUIElementSetAttributeValue(e, kAXValueAttribute as CFString, args[4] as CFString)
    print(result.rawValue)
    exit(result == .success ? 0 : 3)
  }
  if mode == "focus" {
    let result = AXUIElementSetAttributeValue(e, kAXFocusedAttribute as CFString, kCFBooleanTrue)
    print(result.rawValue)
  }
}
