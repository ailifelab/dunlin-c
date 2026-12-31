"""只编译生产视口与展示刷新逻辑。使用无激活原生窗口检查连续布局、跳转及视图回收。"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / "dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceView.swift"
scratch = Path(sys.argv[1]).resolve(strict=True)
assert __debug__ and sys.platform == "darwin" and (root / "build").resolve() in scratch.parents
text = source.read_text()


def span(first, last):
    start = text.index(first)
    return text[start:text.index(last, start)]


program = span("import AppKit", "// 旧消息高度") + r"""
private struct Entry {
  let id: String
}

@MainActor private final class Store: ObservableObject {
  @Published var conversationPage = "chat"
  @Published var number = 0
  @Published var selected: String? = "A"
  @Published var jumpToMessage: Int?
  let identityEpoch: Int64 = 1
  let terminating = false
  var deliveries = [Int]()
  var messages: [Entry] { (0..<(28 + number / 6)).map { Entry(id: "m:\($0)") } }
  func scrollTarget(_ n: Int) -> String { "m:\(n)" }
}

private struct Probe: View {
  @ObservedObject var store: Store
  @State private var chatScroll = ChatScrollCoordinator()
  @State private var chatRows = ChatRowRegistry()
  private var history: Store { store }
""" + span("  private func scrollAction(", "  private var conversation:") + r"""
  var body: some View {
    let key = store.number
""" + span("    let target = ChatScrollTarget(", "      ScrollView {") + r"""
      ScrollView {
        VStack(spacing: 16) {
          ForEach(store.messages, id: \.id) { entry in
            Text(entry.id).frame(height: 70).id(entry.id)
          }
          Color.clear.frame(height: CGFloat(30 + (key % 8) * 63))
          Color.clear.frame(height: 1).id("end")
        }.padding(.vertical, 16)
""" + span("          .background { ChatViewport(scroll:", "\n      }") + r"""
      }
""" + span('        .frame(minHeight: 100, maxHeight: .infinity)\n        .accessibilityIdentifier("chat.transcript")',
           "        .overlay(alignment: .bottomTrailing)") + r"""
        .workspaceSnapshot(key) {
          precondition(key == store.number, "过期快照不能更新展示")
          store.deliveries.append(key)
        }
    }
  }
}

@main private enum Test {
  @MainActor static func monitor(in view: NSView) -> ChatViewport.Monitor? {
    if let value = view as? ChatViewport.Monitor { return value }
    for child in view.subviews {
      if let value = monitor(in: child) { return value }
    }
    return nil
  }

  @MainActor static func main() {
    let app = NSApplication.shared
    _ = app.setActivationPolicy(.prohibited)
    precondition(app.activationPolicy() == .prohibited)
    Task { @MainActor in
      do {
        try await exercise()
        exit(0)
      } catch {
        print("窗口验证中断", error)
        exit(1)
      }
    }
    app.run()
  }

  @MainActor static func exercise() async throws {
    let store = Store()
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 620, height: 480),
                          styleMask: .borderless, backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    weak var watched: ChatViewport.Monitor?
    do {
      let host = NSHostingView(rootView: Probe(store: store))
      window.contentView = host
      host.layoutSubtreeIfNeeded()
      try await Task.sleep(for: .milliseconds(180))
      watched = monitor(in: host)
      guard let view = watched?.enclosingScrollView else { fatalError("未绑定当前文档") }

      @MainActor func check(_ name: String, atEnd: Bool) {
        host.layoutSubtreeIfNeeded()
        let rect = view.documentVisibleRect
        let doc = view.documentView!
        let gap = doc.isFlipped ? doc.bounds.maxY - rect.maxY : rect.minY - doc.bounds.minY
        precondition(doc.bounds.height > rect.height && rect.height > 0)
        precondition(atEnd ? abs(gap) <= 24 : gap > 1100, name)
        print("PASS", name, Int(gap))
      }

      check("初次显示", atEnd: true)
      precondition(store.deliveries == [0])
      // 每批在同一主线程调用内强制八次布局，未完成的旧状态不能漏给父控件。
      for group in 1...24 {
        for index in 1...8 {
          let step = 8 * (group - 1) + index
          store.number = step
          if step % 19 == 0 { store.selected = store.selected == "A" ? "B" : "A" }
          if step % 17 == 0 { window.setContentSize(NSSize(width: 620, height: step % 34 == 0 ? 480 : 410)) }
          host.layoutSubtreeIfNeeded()
        }
        try await Task.sleep(for: .milliseconds(80))
        precondition(store.deliveries == (0...group).map { 8 * $0 })
        if group % 4 == 0 { check("更新 \(group * 8)", atEnd: true) }
      }
      print("PASS 192 次布局只提交 24 个最新快照")
      store.jumpToMessage = 3
      try await Task.sleep(for: .milliseconds(180))
      check("定位历史消息", atEnd: false)
      store.jumpToMessage = nil
      store.number += 1
      try await Task.sleep(for: .milliseconds(180))
      check("恢复跟随", atEnd: true)
      precondition(store.deliveries.count == 26 && store.deliveries.last == 193)
      window.contentView = nil
    }
    window.close()
    try await Task.sleep(for: .milliseconds(250))
    precondition(watched == nil, "滚动观察视图未回收")
    print("PASS 窗口销毁时回收观察视图")
  }
}
"""
with tempfile.TemporaryDirectory(dir=scratch) as folder:
    path = Path(folder)
    env = dict(HOME=folder, CFFIXED_USER_HOME=folder, TMPDIR=folder + "/",
               PATH="/usr/bin:/bin:/usr/sbin:/sbin", LANG="en_US.UTF-8")
    if "DEVELOPER_DIR" in os.environ:
        env["DEVELOPER_DIR"] = os.environ["DEVELOPER_DIR"]
    src, exe = path / "Viewport.swift", path / "viewport"
    src.write_text(program)
    subprocess.run(["xcrun", "swiftc", "-parse-as-library", "-warnings-as-errors",
                    "-module-cache-path", path / "cache", src, "-o", exe], env=env, check=True)
    run = subprocess.run([exe], cwd=path, env=env, text=True, capture_output=True, timeout=35)
    print(run.stdout, end="")
    print(run.stderr, end="", file=sys.stderr)
    run.check_returncode()
    assert run.stdout.count("PASS ") == 11
    assert "tried to update multiple times per frame" not in run.stderr
