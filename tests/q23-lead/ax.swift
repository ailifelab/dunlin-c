// 仅控制本轮从 Xcode 产物启动且显式指定临时数据目录的子进程。事件只投递给它。
import AppKit
import ApplicationServices
import Foundation

let a = CommandLine.arguments
guard a.count >= 5, let pid = pid_t(a[1]), a[3].hasPrefix("/private/tmp/dl-bridge-"),
      a[3].hasSuffix("/profiles"), let running = NSRunningApplication(processIdentifier: pid),
      running.bundleIdentifier == "org.dunlin.desktop", running.bundleURL?.path == a[2] else { exit(64) }
let ps = Process(), out = Pipe()
ps.executableURL = URL(fileURLWithPath: "/bin/ps")
ps.arguments = ["-p", a[1], "-o", "command="]
ps.standardOutput = out
try ps.run()
let command = String(decoding: out.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
ps.waitUntilExit()
guard ps.terminationStatus == 0, command.hasPrefix(a[2]+"/Contents/MacOS/Dunlin Copilot --data-dir "+a[3]+" "),
      AXIsProcessTrusted() else { exit(69) }
let app = AXUIElementCreateApplication(pid)
let op = a[4]
func get(_ element: AXUIElement, _ key: String) -> Any? {
    var result: CFTypeRef?
    guard AXUIElementCopyAttributeValue(element, key as CFString, &result) == .success else { return nil }
    return result
}
func string(_ element: AXUIElement, _ key: String) -> String { get(element,key) as? String ?? "" }
func finish(_ err: AXError) -> Never { if err != .success { print("AX",err.rawValue); exit(2) }; exit(0) }
if op == "front" {
    finish(AXUIElementSetAttributeValue(app,kAXFrontmostAttribute as CFString,kCFBooleanTrue))
}
if op == "access" {
    print("active",running.isActive,"targetedEventAccess",CGPreflightPostEventAccess())
    exit(0)
}
if op == "key" || op == "text" {
    guard let focused = get(app, kAXFocusedUIElementAttribute), !running.isTerminated else { exit(3) }
    let focus = focused as! AXUIElement
    var receiver: pid_t = 0
    guard AXUIElementGetPid(focus, &receiver) == .success, receiver == pid,
          !string(focus,kAXSubroleAttribute).contains("Secure") else { exit(3) }
    let keys: [String: (CGKeyCode,CGEventFlags)] = ["settings":(43,.maskCommand), "return":(36,[]),
        "commandReturn":(36,.maskCommand), "shiftReturn":(36,.maskShift), "esc":(53,[]), "all":(0,.maskCommand),
        "tab":(48,[]),"next":(125,[]), "close":(13,.maskCommand), "ignore":(0,[])]
    guard let k = keys[op == "text" ? "ignore" : a[5]] else { exit(64) }
    if op == "text" { guard ["AXTextArea","AXTextField","AXComboBox"].contains(string(focus,kAXRoleAttribute)), a[5].utf16.count < 63 else { exit(3) } }
    for down in [true,false] {
        guard let event = CGEvent(keyboardEventSource: nil, virtualKey: k.0, keyDown: down) else { exit(3) }
        event.flags = k.1
        if op == "text" {
            let chars = Array(a[5].utf16)
            chars.withUnsafeBufferPointer { event.keyboardSetUnicodeString(stringLength: chars.count, unicodeString: $0.baseAddress!) }
        }
        event.postToPid(pid)
    }
    exit(0)
}
var nodes = [AXUIElement]()
func visit(_ node: AXUIElement, _ level: Int) {
    guard level < 36, nodes.count < 1300 else { return }
    nodes.append(node)
    for child in get(node, kAXChildrenAttribute) as? [AXUIElement] ?? [] { visit(child,level+1) }
}
for window in get(app, kAXWindowsAttribute) as? [AXUIElement] ?? [] { visit(window,0) }
func details(_ e: AXUIElement, _ index: Int) -> [String: Any] {
    var d: [String:Any] = ["i": index]
    for (name,key) in [("r",kAXRoleAttribute),("id",kAXIdentifierAttribute),("label",kAXDescriptionAttribute),("title",kAXTitleAttribute),("hint",kAXHelpAttribute),("ph",kAXPlaceholderValueAttribute)] {
        let s = string(e,key)
        if !s.isEmpty { d[name] = String(s.prefix(260)) }
    }
    if !string(e,kAXSubroleAttribute).contains("Secure"),let value = get(e,kAXValueAttribute) as? String, !value.isEmpty { d["v"] = String(value.prefix(390)) }
    if get(e,kAXFocusedAttribute) as? Bool == true { d["focus"] = true }
    if get(e,kAXEnabledAttribute) as? Bool == false { d["disabled"] = true }
    if let xy = get(e,kAXPositionAttribute), let size = get(e,kAXSizeAttribute) {
        var p=CGPoint.zero, s=CGSize.zero
        if AXValueGetValue(xy as! AXValue,.cgPoint,&p),AXValueGetValue(size as! AXValue,.cgSize,&s) { d["xywh"]=[p.x,p.y,s.width,s.height] }
    }
    return d
}
if op == "list" {
    let data = try JSONSerialization.data(withJSONObject:nodes.enumerated().map {details($0.element,$0.offset)}, options: [.sortedKeys])
    print(String(decoding:data,as: UTF8.self));exit(0)
}
// SwiftUI 可随状态变化插入不可见元素。不能沿用上一次快照的下标进行点击。
let matches = nodes.filter { element in
    if a[5]=="chat.input" && string(element,kAXRoleAttribute) != "AXTextArea" { return false }
    return [kAXIdentifierAttribute, kAXDescriptionAttribute, kAXTitleAttribute, kAXValueAttribute, kAXPlaceholderValueAttribute].contains { key in
        string(element, key) == a[5]
    }
}
guard matches.count == 1 else { print("matches",matches.count);exit(64) }
let e = matches[0]
guard !string(e,kAXSubroleAttribute).contains("Secure") else { exit(64) }
switch op {
case "closeSettings":
    guard a[5]=="com_apple_SwiftUI_Settings_window", string(e,kAXRoleAttribute)=="AXWindow",
          let close = get(e,kAXCloseButtonAttribute) else {exit(64)}
    finish(AXUIElementPerformAction(close as! AXUIElement,kAXPressAction as CFString))
case "focus": finish(AXUIElementSetAttributeValue(e,kAXFocusedAttribute as CFString,kCFBooleanTrue))
case "press":
    guard !a[5].contains(".delete."), !a[5].contains("approve"), !a[5].contains("allow"),
          !a[5].contains("批准"), !a[5].contains("删除"), !a[5].contains("同意") else { exit(64) }
    finish(AXUIElementPerformAction(e,kAXPressAction as CFString))
case "fill":
    guard string(e,kAXRoleAttribute)=="AXTextField" || string(e,kAXRoleAttribute)=="AXTextArea" else { exit(64) }
    guard AXUIElementSetAttributeValue(e,kAXFocusedAttribute as CFString,kCFBooleanTrue) == .success else {exit(3)}
    RunLoop.current.run(until: Date().addingTimeInterval(0.1))
    var range = CFRange(location:0,length:string(e,kAXValueAttribute).utf16.count)
    let value = AXValueCreate(.cfRange,&range)!
    guard AXUIElementSetAttributeValue(e,kAXSelectedTextRangeAttribute as CFString,value) == .success else {exit(4)}
    finish(AXUIElementSetAttributeValue(e,kAXSelectedTextAttribute as CFString,a[6] as CFString))
case "set": finish(AXUIElementSetAttributeValue(e,kAXValueAttribute as CFString,a[6] as CFString))
case "show": finish(AXUIElementPerformAction(e,"AXScrollToVisible" as CFString))
default: exit(64)
}
