"""验证浮窗退出顺序与超时撤销。实窗中的闭合时机和调用栈另由 LLDB 验收。"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
scratch = Path(sys.argv[1]).resolve(strict=True)
assert __debug__ and sys.platform == "darwin" and (root / "build") in scratch.parents
app = root / "dunlin-copilot/macos/Sources/DunlinApp/App/App.swift"
source = app.read_text()
# 编译实际等待与单次答复逻辑。仅替代无关的工作区存储，不读取用户状态。
part = source[source.index("@MainActor private final class WorkspacePopoverOwner"):
              source.index("  func applicationShouldTerminate(")]
assert "NSPopover.didCloseNotification" in part and "replyIfReady" in part
probe = """import AppKit
import SwiftUI
@MainActor final class WorkspaceStore: ObservableObject {
  @Published var terminating = false
}
""" + part + """}

@main struct Test {
  @MainActor static func main() async {
    _ = NSApplication.shared
    let delegate = AppDelegate()
    delegate.checkWaiting()
    await Task.yield()
  }
}

extension AppDelegate {
  @MainActor fileprivate func checkWaiting() {
    var replies: [Bool] = []
    func waitFor(_ popovers: Set<NSPopover>) {
      closingPopovers = popovers
      finishQuit = { replies.append($0) }
      replyIfReady()
    }
    func closed(_ popover: NSPopover) {
      popoverClosed(Notification(name: NSPopover.didCloseNotification, object: popover))
      replyIfReady()
    }
    waitFor([])
    precondition(replies == [true])
    let first = NSPopover(), second = NSPopover(), foreign = NSPopover()
    waitFor([first, second])
    closed(foreign)
    closed(second)
    closed(second)
    precondition(replies == [true])
    closed(first)
    closed(first)
    precondition(replies == [true, true])
    waitFor([first])
    replyIfReady(expired: true)
    closed(first)
    precondition(replies == [true, true, false] && closingPopovers.isEmpty)
    waitFor([])
    precondition(replies == [true, true, false, true])
    print("PASS no popover, reverse order, duplicate, unrelated, timeout, stale callback and retry")
  }
}
"""
with tempfile.TemporaryDirectory(dir=scratch) as folder:
    temp = Path(folder)
    env = dict(os.environ, HOME=folder, CFFIXED_USER_HOME=folder, TMPDIR=folder + "/")
    # 复用应用构建所需的完整 Xcode，避免命令行工具缺少 SwiftUI 宏。
    dev = Path(env.get("DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"))
    env["DEVELOPER_DIR"] = str(dev)
    env["SDKROOT"] = str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk")
    path = temp / "Probe.swift"
    path.write_text(probe)
    binary = temp / "probe"
    subprocess.run(["xcrun", "swiftc", "-parse-as-library", "-module-cache-path",
                    scratch / "modules", path, "-o", binary], env=env, check=True)
    subprocess.run([binary], cwd=temp, env=env, check=True, timeout=15)
