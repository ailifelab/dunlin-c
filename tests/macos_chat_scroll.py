"""直接编译当前会话滚动控制器，验证同帧合并、滚动优先级和视图回收。"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / "dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceView.swift"
scratch = Path(sys.argv[1]).resolve()
assert __debug__ and (root / "build").resolve() in scratch.parents and scratch.is_dir()
text = source.read_text()
start = text.index("private struct ChatScrollTarget:")
end = text.index("\n}", text.index("private final class ChatScrollCoordinator", start)) + 2
swift = "import Foundation\nimport Observation\n" + text[start:end] + r"""

@main
private enum Test {
  @MainActor static func main() async throws {
    let scroll = ChatScrollCoordinator()
    var calls: [String] = []
    func target(_ n: Int, chat: String = "A", epoch: Int64 = 1, jump: Int? = nil) -> ChatScrollTarget {
      ChatScrollTarget(epoch: epoch, chat: chat, sequence: jump, anchor: jump.map { "m:\($0)" },
                       count: n, lastID: String(n))
    }
    func check(_ name: String, _ expected: [String], _ button: Bool) async throws {
      try await Task.sleep(for: .milliseconds(80))
      precondition(calls == expected && scroll.showsLatest == button, name + String(describing: calls))
      calls = []
      print("PASS", name)
    }
    for i in 1...200 {
      scroll.present(target(i)) { calls.append("outdated") }
      scroll.geometry(near: false, resized: true) { calls.append(String(i)) }
    }
    precondition(calls.isEmpty)
    try await check("布局回调不重入，合并两百次流式变化", ["200"], false)
    scroll.geometry(near: false, resized: true) { calls.append("cancelled") }
    scroll.beginInteraction()
    scroll.endInteraction()
    try await check("上翻优先于尚未执行的自动跟随", [], true)
    scroll.present(target(201)) { calls.append("interrupt") }
    scroll.geometry(near: false, resized: true) { calls.append("interrupt") }
    try await check("历史阅读位置不受新消息和布局影响", [], true)
    scroll.beginInteraction()
    scroll.endInteraction()
    scroll.geometry(near: true, resized: false) { calls.append("unused") }
    try await check("最后的几何回调晚于手势结束", [], false)
    scroll.geometry(near: false, resized: true) { calls.append("resume") }
    try await check("滚回底部后恢复跟随", ["resume"], false)
    scroll.present(target(202, jump: 7)) { calls.append("anchor") }
    scroll.geometry(near: false, resized: true) { calls.append("unexpected") }
    try await check("指定消息跳转不被末尾覆盖", ["anchor"], true)
    scroll.present(target(203, jump: 7)) { calls.append("loaded") }
    try await check("异步历史到达后重新定位", ["loaded"], true)
    scroll.beginInteraction()
    scroll.endInteraction()
    scroll.present(target(204, jump: 7)) { calls.append("unexpected") }
    try await check("上翻取消未完成的跳转", [], true)
    scroll.latest { calls.append("latest") }
    try await Task.sleep(for: .milliseconds(60))
    precondition(calls == ["latest"] && scroll.showsLatest)
    scroll.geometry(near: false, resized: false) { calls.append("duplicate") }
    try await Task.sleep(for: .milliseconds(45))
    precondition(calls == ["latest"] && scroll.showsLatest)
    scroll.geometry(near: true, resized: false) { calls.append("duplicate") }
    try await check("回到最新", ["latest"], false)
    // 惰性列表先给出暂时的末尾，随后一次富文本估高校正又将尾行推到视口外。
    scroll.geometry(near: false, resized: true) { calls.append("late-layout") }
    try await check("首次到底后富文本增高，校正期间仍有返回入口", ["late-layout"], true)
    scroll.geometry(near: true, resized: false) {}
    try await check("真实视口重新到底才结束返回", [], false)
    scroll.geometry(near: false, resized: true) { calls.append("late-cancelled") }
    scroll.beginInteraction()
    scroll.endInteraction()
    scroll.geometry(near: false, resized: true) { calls.append("stolen") }
    try await check("上翻取消延后的尾部跟随且不抢回视口", [], true)
    scroll.beginInteraction()
    scroll.geometry(near: false, resized: false) {}
    scroll.endInteraction()
    try await check("再次上翻显示按钮", [], true)
    scroll.latest { calls.append("superseded") }
    scroll.present(target(204)) { calls.append("release-anchor") }
    try await check("清空搜索定位仍须等待实际到底", ["release-anchor"], true)
    scroll.geometry(near: false, resized: true) { calls.append("reflow") }
    try await check("富文本重排后重新定位并保留按钮", ["reflow"], true)
    scroll.geometry(near: true, resized: false) {}
    scroll.geometry(near: false, resized: true) { calls.append("stale") }
    scroll.beginInteraction()
    scroll.endInteraction()
    try await check("手动滚动取消短暂到底后的校正", [], true)
    scroll.latest { calls.append("cancelled") }
    scroll.present(target(205, jump: 3)) { calls.append("search") }
    try await check("新搜索取消回到最新", ["search"], true)
    scroll.latest { calls.append("stale-chat") }
    scroll.present(target(1, chat: "B")) { calls.append("B") }
    scroll.present(target(1, chat: "C")) { calls.append("C") }
    scroll.present(target(1, chat: "C", epoch: 2)) { calls.append("C2") }
    try await check("快速切换项目、会话和身份只响应最后一个", ["C2"], false)
    scroll.present(target(4)) { calls.append("old proxy") }
    scroll.disappear()
    try await check("视图销毁时丢弃待执行代理", [], false)
    scroll.present(target(4)) { calls.append("new proxy") }
    try await check("再次显示使用新代理", ["new proxy"], false)
  }
}
"""
with tempfile.TemporaryDirectory(dir=scratch) as tmp:
    path = Path(tmp)
    env = dict(os.environ, HOME=tmp, CFFIXED_USER_HOME=tmp, TMPDIR=tmp + "/")
    src, binary = path / "Probe.swift", path / "Probe"
    src.write_text(swift)
    subprocess.run(["xcrun", "swiftc", "-parse-as-library", "-module-cache-path", path / "cache",
                    src, "-o", binary], env=env, check=True)
    subprocess.run([binary], cwd=path, env=env, check=True, timeout=15)
