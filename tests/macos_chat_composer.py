"""独立执行输入框的原始协调器和刷新函数，不创建窗口、不调用输入法或剪贴板。"""
import argparse
import os
from pathlib import Path
import subprocess
from macos_language_support import SIMPLIFIED, language_bridge

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("stage", type=Path)
stage = parser.parse_args().stage.resolve()
stage.mkdir(mode=0o700, parents=True, exist_ok=False)
for part in ("home", "tmp", "modules"):
    (stage / part).mkdir(mode=0o700)
env = dict(os.environ, HOME=str(stage / "home"), CFFIXED_USER_HOME=str(stage / "home"),
           TMPDIR=str(stage / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(stage / "modules"))
src = Path(__file__).resolve().parents[1] / "dunlin-copilot/macos/Sources/DunlinApp"
source = (src / "Chat/Composer/ComposerTextView.swift").read_text()
coordinator = source[source.index("  final class Coordinator:"):source.index("  func makeCoordinator()")]
update = source[source.index("  private func update(_ editor:"):]
test = stage / "Composer.swift"
test.write_text(r"""
import Foundation

@MainActor protocol NSTextViewDelegate: AnyObject {
  func undoManager(for view: NSTextView) -> UndoManager?
}
extension NSTextViewDelegate {
  func undoManager(for view: NSTextView) -> UndoManager? { nil }
}
@MainActor final class NSTextView: NSObject {
  struct Style {
    static func systemFont(ofSize: Double) -> Self { Self() }
    static let labelColor = Self()
  }
  var font: Style?, textColor: Style?
  var string = "", marked = false, needsDisplay = false
  var selection = NSRange(location: 0, length: 0)
  var sendKey: ChatSendKey = .returnKey
  var canSubmit = false, isEditable = false, isSelectable = false
  var submit: () -> Void = {}
  var pastePNG: (Data) -> Void = { _ in }
  var unsupportedImage: () -> Void = {}
  var dropFiles: ([String]) -> Bool = { _ in false }
  weak var delegate: NSTextViewDelegate?
  let sharedHistory = UndoManager()
  var undoManager: UndoManager? { delegate?.undoManager(for: self) ?? sharedHistory }
  var inputContext: NSTextView? { self }
  func unmarkText() { marked = false }
  func discardMarkedText() { marked = false }
  func hasMarkedText() -> Bool { marked }
  func selectedRange() -> NSRange { selection }
  func setSelectedRange(_ range: NSRange) { selection = range }
  var toolTip: String?
  func setAccessibilityHelp(_ text: String?) {}
}
typealias ChatInputTextView = NSTextView
@MainActor final class WorkspaceStore {
  var identityEpoch: Int64 = 0
  var selected: String? = "a"
  var fileDropGeneration = UUID()
  var draft = "原草稿", events = [String]()
}
@MainActor struct ComposerTextView {
  struct Context { let coordinator: Coordinator }
  var store: WorkspaceStore
  var enabled = true, canSubmit = true, textSize = 16.0
  var text: String { get { store.draft } nonmutating set { store.draft = newValue } }
  var sendKey: ChatSendKey = .returnKey
  func submit() { store.events.append("发") }
  func pastePNG(_ data: Data) { store.events.append("图") }
  func unsupportedImage() { store.events.append("错误") }
  func dropFiles(_ urls: [String]) -> Bool { store.events.append("拖"); return true }
  func render(_ editor: NSTextView, _ delegate: Coordinator) {
    update(editor, context: Context(coordinator: delegate))
  }
""" + coordinator + update + r"""
@main struct Main {
  @MainActor static func main() {
    var failures = 0
    func check(_ value: Bool, _ label: String) {
      print(value ? "PASS" : "FAIL", label)
      if !value { failures += 1 }
    }
    let store = WorkspaceStore()
    let parent = ComposerTextView(store: store)
    let editor = NSTextView()
    let delegate = ComposerTextView.Coordinator(parent)
    editor.delegate = delegate
    parent.render(editor, delegate)
    let changed = Notification(name: .init("textDidChange"), object: editor)
    editor.string = "拼写中"
    editor.marked = true
    parent.render(editor, delegate)
    check(editor.marked && editor.string == "拼写中", "同一会话刷新时保留输入法组合")
    delegate.textDidChange(changed)
    check(store.draft == "拼写中", "当前会话接收输入")
    let history = editor.undoManager!
    let oldSubmit = editor.submit
    history.registerUndo(withTarget: editor) { _ in }
    check(history !== editor.sharedHistory, "输入框不清空窗口内其他编辑器的撤销记录")
    store.selected = "b"
    store.draft = "另一草稿🐦"
    delegate.textDidChange(changed)
    check(store.draft == "另一草稿🐦", "切换后视图刷新前旧输入回调不得改写目标会话")
    editor.submit()
    editor.pastePNG(Data())
    editor.unsupportedImage()
    let dropped = editor.dropFiles(["路径"])
    check(!dropped && store.events.isEmpty, "旧输入框不能向新会话提交、粘贴或拖放")
    store.events = []
    store.draft = "另一草稿🐦"
    parent.render(editor, delegate)
    check(!editor.marked && editor.string == store.draft && !history.canUndo &&
          editor.selection.location == store.draft.utf16.count, "切换时结束旧组合、隔离撤销并定位新草稿末尾")
    oldSubmit()
    check(store.events.isEmpty, "刷新后旧回调也不能提交新会话的内容")
    editor.submit()
    editor.pastePNG(Data())
    editor.unsupportedImage()
    check(editor.dropFiles(["路径"]) && store.events == ["发", "图", "错误", "拖"], "当前输入框每项动作只执行一次")
    editor.undoManager!.registerUndo(withTarget: editor) { _ in }
    store.selected = "c"
    parent.render(editor, delegate)
    check(!editor.undoManager!.canUndo, "即使草稿文字相同也不能撤销到别的会话")
    store.fileDropGeneration = UUID()
    store.draft = "切走又切回"
    delegate.textDidChange(changed)
    check(store.draft == "切走又切回", "快速切换再返回后拒绝上一次的编辑")
    parent.render(editor, delegate)
    store.identityEpoch += 1
    store.draft = "新身份"
    delegate.textDidChange(changed)
    check(store.draft == "新身份", "同名会话切换身份时拒绝迟到输入")
    if failures != 0 { print("FAILURES", failures); exit(1) }
  }
}
""")
binary = stage / "composer-check"
cmd = ["xcrun", "swiftc", *language_bridge(stage, env), "-parse-as-library", "-swift-version", "5", "-j", "1",
       "-target", "arm64-apple-macos26.0", "-module-cache-path", str(stage / "modules"),
       str(src / "Settings/GeneralPreferences.swift"), str(test), "-o", str(binary)]
print("+", *cmd, flush=True)
subprocess.run(cmd, env=env, check=True)
raise SystemExit(subprocess.run([str(binary), *SIMPLIFIED], env=env, timeout=30).returncode)
