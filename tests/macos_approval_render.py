#!/usr/bin/env python3
"""Build an owned pixel/keyboard probe from exact production approval code.

The probe has no model, tools, credentials or user data. Showing its modal and
observing screenshots is a separate native UI acceptance step.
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
text = workspace.read_text()
function = text[text.index('  func toolReviewAlert('):text.index('  func renameChat(')]
code = panel.read_text() + '\n@MainActor final class Probe { var runWorkspace="/isolated-owned-workspace"\n' + function + '}\n'
code += r'''
let app=NSApplication.shared
app.setActivationPolicy(.regular)
DispatchQueue.global().async {
 Thread.sleep(forTimeInterval:0.3)
 // Match the production worker -> asynchronous main-thread presentation route.
 DispatchQueue.main.async {
  let arguments=CommandLine.arguments.dropFirst().first ?? "{}"
  let alert=Probe().toolReviewAlert("mcp__owned__binary_session",arguments)
  alert.informativeText += "\n来源：本机 MCP 任务 owned-pixel-fixture"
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
subprocess.run(['swiftc', '-swift-version', '5', '-framework', 'AppKit', str(source), '-o', str(exe)], check=True)
app = out / 'Approval Render Probe.app'
(app / 'Contents/MacOS').mkdir(parents=True, exist_ok=True)
shutil.copy2(exe, app / 'Contents/MacOS/ApprovalProbe')
(app / 'Contents/Info.plist').write_bytes(plistlib.dumps(dict(
    CFBundleIdentifier='org.dunlin.desktop.approval-render-probe',
    CFBundleName='Approval Render Probe', CFBundleExecutable='ApprovalProbe', CFBundlePackageType='APPL')))
subprocess.run(['codesign', '--force', '--sign', '-', str(app)], check=True)
(out / 'inputs.json').write_text(json.dumps([
    dict(path=str(f.relative_to(root)), sha256=hashlib.sha256(f.read_bytes()).hexdigest())
    for f in [workspace, panel, pathlib.Path(__file__)]] , indent=2) + '\n')
print('PASS built exact production approval presentation probe; pixel acceptance is separate')
