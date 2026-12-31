#!/usr/bin/env python3
"""离屏运行实际面板与回查方法。窗口只计数，通知和主队列使用进程内 Foundation。"""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("output", type=Path, help="独立且尚未创建的测试目录")
out = parser.parse_args().output.resolve()
os.umask(0o077)
out.mkdir(parents=True)
for name in ("home", "tmp", "modules"):
    (out / name).mkdir()
env = dict(os.environ, HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(out / "modules"))
app = Path(__file__).resolve().parents[1] / "dunlin-copilot/macos/Sources/DunlinApp"


def read(path):
    data = path.read_bytes()
    print(hashlib.sha256(data).hexdigest(), path.name, flush=True)
    return data.decode()


def section(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


panel = read(app / "Agent/ToolApprovalPanel.swift")
store = read(app / "Workspace/WorkspaceStore.swift")
source = r"""
import Foundation

final class NSApplication {
  enum ModalResponse { case abort, alertSecondButtonReturn }
  static let shared = NSApplication()
  static let didBecomeActiveNotification = Notification.Name("test.active")
  var windows = [NSWindow]()
  var isActive = true, activations = 0
  func activate() { activations += 1 }
}
let NSApp = NSApplication.shared
enum CATransaction { static func flush() {} }
final class Content {
  var needsDisplay = false
  func layoutSubtreeIfNeeded() {}
}
class NSWindow {
  static let didBecomeKeyNotification = Notification.Name("test.key")
  var isVisible = true
  var identifier: NSStringIdentifier?
  struct NSStringIdentifier { let rawValue: String }
  var fronts = 0, orders = 0, hidden = 0
  var contentView: Content?
  weak var sheetParent: NSWindow?
  var sheetCompletion: ((NSApplication.ModalResponse) -> Void)?
  func center() {}
  func display() {}
  func setAccessibilityIdentifier(_ name: String) { identifier = .init(rawValue: name) }
  func makeKeyAndOrderFront(_ sender: Any?) { fronts += 1 }
  func orderFrontRegardless() { orders += 1 }
  func orderOut(_ sender: Any?) { hidden += 1 }
  func beginSheet(_ sheet: NSWindow, completion: @escaping (NSApplication.ModalResponse) -> Void) {
    sheet.sheetParent = self
    sheetCompletion = completion
  }
  func endSheet(_ sheet: NSWindow, returnCode: NSApplication.ModalResponse) {
    sheet.sheetParent = nil
    let done = sheetCompletion
    sheetCompletion = nil
    done?(returnCode)
  }
}
class NSPanel: NSWindow {}
final class ApprovalWindow: NSPanel {}
@MainActor final class ToolApprovalPanel {
  let window = ApprovalWindow()
  var informativeText = ""
  func prepareContent() { window.contentView = Content() }
""" + section(panel, "  let presentationID", "  let window:") + section(
    panel, "  var closeResponse:", "  private(set) var buttons:") + section(
    panel, "  private var completion:", "  override init()") + section(
    panel, "  func windowShouldClose(", "  func prepareContent()") + r"""
}
final class ChatRun {
  let chat: String
  var title: String { chat }
  var remoteTask: String?
  var foreground = true, cancelled = false
  var epoch: Int64 = 1
  var approval: ToolApprovalPanel?
  var callbacks: ChatRun { self }
  func isCancelled() -> Bool { cancelled }
  init(_ name: String) { chat = name }
}
@MainActor final class Store {
  var selected: String? = "A", route = "chat", conversationPage = "chat"
  var identityEpoch: Int64 = 1, pendingIdentitySwitch: String?, terminating = false
  let chatRuns = ["A": ChatRun("A"), "B": ChatRun("B")]
  var objectWillChange: Store { self }
  func send() {}
  var responses = [NSApplication.ModalResponse]()
  func present(_ id: String) -> ToolApprovalPanel {
    let panel = ToolApprovalPanel()
    presentChatReview(panel, run: chatRuns[id]!) { [weak self] in self?.responses.append($0) }
    return panel
  }
""" + section(store, "  func pendingReviewID(", "  var currentRunCheckpoint:") + section(
    store, "  private func presentChatReview(", "  private func reviewPlan(") + r"""
}
@main struct Focus {
  @MainActor static func post(_ name: Notification.Name, _ object: AnyObject) async {
    NotificationCenter.default.post(name: name, object: object)
    // 等待已经排入主队列的前置回调，避免依赖定时休眠。
    await withCheckedContinuation { ready in DispatchQueue.main.async { ready.resume() } }
  }
  @MainActor static func main() async {
    let store = Store(), workspace = NSWindow()
    NSApp.windows = [workspace]
    let a = store.present("A"), b = store.present("B")
    let first = store.selectedReviewID!
    precondition(first == a.presentationID && first != b.presentationID)
    precondition(a.window.fronts == 1 && b.window.fronts == 1)
    precondition(a.window.orders == 1 && b.window.orders == 1)
    store.selected = "B"
    store.showPendingRequest(first)
    precondition(a.window.fronts == 1 && b.window.fronts == 1)
    store.showPendingRequest(store.selectedReviewID!)
    precondition(a.window.fronts == 1 && b.window.fronts == 2)
    print("PASS initial A=1 B=1, stale A ignored, manual lookup B once")
    var failed = false
    func check(_ label: String) {
      let extra = [a.window.fronts - 1, b.window.fronts - 2]
      print(label, "extra key A/B", extra, "responses", store.responses.count)
      if extra != [0, 0] || NSApp.activations != 3 || a.window.orders != 1 || b.window.orders != 1 {
        failed = true
      }
      precondition(store.responses.isEmpty)
    }
    await post(NSWindow.didBecomeKeyNotification, b.window)
    check("panel")
    for n in 1...2 {
      await post(NSWindow.didBecomeKeyNotification, workspace)
      check("workspace \(n)")
    }
    NSApp.isActive = false
    await post(NSWindow.didBecomeKeyNotification, workspace)
    check("inactive")
    NSApp.isActive = true
    await post(NSApplication.didBecomeActiveNotification, NSApp)
    check("reactivate")
    for _ in 0..<12 {
      await post(NSWindow.didBecomeKeyNotification, NSWindow())
      await post(NSApplication.didBecomeActiveNotification, NSApp)
    }
    check("repeat")
    let id = b.presentationID, count = b.window.fronts
    let run = store.chatRuns["B"]!
    run.cancelled = true
    store.showPendingRequest(id)
    run.cancelled = false
    store.identityEpoch += 1
    store.showPendingRequest(id)
    store.identityEpoch -= 1
    store.pendingIdentitySwitch = "other"
    store.showPendingRequest(id)
    store.pendingIdentitySwitch = nil
    store.route = "settings"
    store.showPendingRequest(id)
    store.route = "chat"
    precondition(b.window.fronts == count && store.responses.isEmpty)
    b.cancel()
    b.cancel()
    b.showPendingRequest()
    precondition(b.window.fronts == count && b.window.hidden == 1 && store.selectedReviewID == nil)
    precondition(store.pendingReviewID(for: "A") == first && store.responses == [.abort])
    let next = store.present("B")
    store.showPendingRequest(id)
    precondition(store.selectedReviewID == next.presentationID && next.window.fronts == 1)
    let oldCount = a.window.fronts
    store.showPendingRequest(next.presentationID)
    precondition(next.window.fronts == 2 && a.window.fronts == oldCount)
    precondition(!next.windowShouldClose(next.window))
    next.cancel()
    a.cancel()
    precondition(store.responses == [.abort, .alertSecondButtonReturn, .abort])
    print("PASS identity, route, cancellation, replacement, close and separate requests")
    run.foreground = false
    let sheet = store.present("B")
    precondition(sheet.window.sheetParent === workspace && sheet.window.orders == 1)
    let start = sheet.window.fronts
    await post(NSWindow.didBecomeKeyNotification, workspace)
    await post(NSApplication.didBecomeActiveNotification, NSApp)
    print("sheet extra key", sheet.window.fronts - start)
    if sheet.window.fronts != start || workspace.fronts != 0 { failed = true }
    let prior = sheet.window.fronts
    store.showPendingRequest(sheet.presentationID)
    precondition(workspace.fronts == 1 && sheet.window.fronts == prior + 1)
    sheet.cancel()
    sheet.cancel()
    await post(NSWindow.didBecomeKeyNotification, workspace)
    precondition(store.responses == [.abort, .alertSecondButtonReturn, .abort, .abort])
    precondition(sheet.window.hidden == 1 && sheet.window.fronts == prior + 1 && a.window.fronts == oldCount)
    print("PASS parent retrieval, reentrant sheet dismissal, no positive decision")
    if failed { print("FAIL unsolicited focus"); exit(1) }
    print("PASS no unsolicited focus")
  }
}
"""
probe, binary = out / "focus.swift", out / "focus"
probe.write_text(source)
read(Path(__file__))
read(probe)
cmd = [os.environ.get("SWIFTC", "swiftc"), "-swift-version", "5", "-parse-as-library",
       "-module-cache-path", str(out / "modules"), str(probe), "-o", str(binary)]
subprocess.run(cmd, env=env, cwd=out, check=True, timeout=120)
print(hashlib.sha256(binary.read_bytes()).hexdigest(), binary.name, flush=True)
raise SystemExit(subprocess.run([str(binary)], cwd=out, env=env, timeout=30).returncode)
