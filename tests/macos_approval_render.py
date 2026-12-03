#!/usr/bin/env python3
"""Build an owned pixel/keyboard probe from exact production approval code.

The probe has no model, tools, credentials or user data. Showing its modal and
observing screenshots is a separate native UI acceptance step.
Run the generated executable with --headless to check the production panel's
buttons and semantic JSON without displaying a window.
"""
import argparse
import hashlib
import json
import pathlib
import plistlib
import shutil
import subprocess

p = argparse.ArgumentParser()
p.add_argument('output', type=pathlib.Path)
a = p.parse_args()
root = pathlib.Path(__file__).resolve().parents[1]
out = a.output.resolve()
assert out.is_relative_to(root / 'build')
out.mkdir(parents=True, exist_ok=True)
workspace = root / 'dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceStore.swift'
panel = root / 'dunlin-copilot/macos/Sources/DunlinApp/Agent/ToolApprovalPanel.swift'
renderer = panel.with_name('ApprovalArgumentsView.swift')
text = workspace.read_text()
function = text[text.index('  private func toolReviewAlert('):text.index('  func renameChat(')]
function = function.replace('  private func toolReviewAlert(', '  func toolReviewAlert(', 1)
code = panel.read_text() + '\n@MainActor final class Probe {\n' + function + '}\n'
code += r'''
@MainActor func labels(_ view:NSView)->[String] {
 var result:[String]=[]
 if let field=view as? NSTextField { result.append(field.stringValue) }
 if let text=view as? NSTextView { result.append(text.string) }
 for child in view.subviews { result+=labels(child) };return result
}
let app=NSApplication.shared
if CommandLine.arguments.dropFirst().first == "--headless" {
 MainActor.assumeIsolated {
 for arguments in ["{}", #"{"command":"echo fixture","nested":{"enabled":true,"values":[1,null,"中文\\n\"quoted\""]}}"#] {
  let tool="mcp__owned__binary_session"
  let alert=Probe().toolReviewAlert(tool,arguments,workspace:"/isolated-owned-workspace")
  let text=labels(alert.accessoryView!)
  precondition(alert.messageText=="允许调用这个外部工具？")
  precondition(text.contains(tool) && text.contains("调用参数") && !text.contains("命令"))
  let expected=try! JSONSerialization.data(withJSONObject:JSONSerialization.jsonObject(with:Data(arguments.utf8)),options:[.sortedKeys])
  let displayed=text.compactMap { value -> Data? in
   guard let object=(try? JSONSerialization.jsonObject(with:Data(value.utf8))) as? [String:Any] else {return nil}
   return try? JSONSerialization.data(withJSONObject:object,options:[.sortedKeys])
  }
  precondition(displayed.contains(expected))
  precondition(text.contains("无参数（空 JSON 对象）") == (arguments=="{}"))
  precondition(alert.buttons.count==2 && alert.window.defaultButtonCell==nil)
  precondition(alert.buttons[0].title=="仅允许这一次" && alert.buttons[1].title=="拒绝")
  precondition(alert.buttons[0].keyEquivalent.isEmpty && alert.buttons[1].keyEquivalent=="\u{1b}")
  precondition(!alert.window.isVisible)
 }
 print("PASS headless exact production approval panel: semantic JSON, empty label, per-call buttons, no default allow, no visible windows")
 }
 exit(0)
}
app.setActivationPolicy(.regular)
DispatchQueue.global().async {
 Thread.sleep(forTimeInterval:0.3)
 // Match the production worker -> asynchronous main-thread presentation route.
 DispatchQueue.main.async {
  let arguments=CommandLine.arguments.dropFirst().first ?? "{}"
  let alert=Probe().toolReviewAlert("mcp__owned__binary_session",arguments,workspace:"/isolated-owned-workspace")
  alert.informativeText += "\n来源：本机 MCP 任务 owned-pixel-fixture"
  precondition(alert.buttons.count == 2)
  precondition(alert.buttons[0].title == "仅允许这一次" && alert.buttons[1].title == "拒绝")
  precondition(alert.buttons[0].keyEquivalent.isEmpty)
  precondition(alert.buttons[1].keyEquivalent == "\u{1b}")
  precondition(alert.window.defaultButtonCell == nil)
  alert.present(for:nil) { result in
   precondition(result != .alertFirstButtonReturn, "Owned visual acceptance must deny")
   print("PASS owned modal denied/closed, result=\(result.rawValue); no executable tools exist")
   NSApp.terminate(nil)
  }
  // Native WorkspaceStore retains the panel until its completion callback.
  objc_setAssociatedObject(app,"owned-probe-panel",alert,.OBJC_ASSOCIATION_RETAIN_NONATOMIC)
 }
}
app.run()
'''
source = out / 'main.swift'
source.write_text(code)
exe = out / 'ApprovalProbe'
subprocess.run(['swiftc', '-swift-version', '5', '-framework', 'AppKit', str(source), str(renderer), '-o', str(exe)], check=True)
app = out / 'Approval Render Probe.app'
(app / 'Contents/MacOS').mkdir(parents=True, exist_ok=True)
shutil.copy2(exe, app / 'Contents/MacOS/ApprovalProbe')
(app / 'Contents/Info.plist').write_bytes(plistlib.dumps(dict(
    CFBundleIdentifier='org.dunlin.desktop.approval-render-probe',
    CFBundleName='Approval Render Probe', CFBundleExecutable='ApprovalProbe', CFBundlePackageType='APPL')))
subprocess.run(['codesign', '--force', '--sign', '-', str(app)], check=True)
(out / 'inputs.json').write_text(json.dumps([
    dict(path=str(f.relative_to(root)), sha256=hashlib.sha256(f.read_bytes()).hexdigest())
    for f in [workspace, panel, renderer, pathlib.Path(__file__)]] , indent=2) + '\n')
print('PASS built exact production approval presentation probe; pixel acceptance is separate')
