import AppKit

// 离屏创建真实面板，验证批准按钮没有默认快捷键。没有模型、聊天或批准动作。
@main struct HiddenPanelFixture {
  @MainActor static func main() {
    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    for tool in ["write_file", "write", "edit", "patch_file", "mkdir_workspace"] {
      let key = ["write", "edit"].contains(tool) ? "file_path" : "path"
      let args = try! JSONSerialization.data(withJSONObject: [key: "/fixture/普通目录/文件"])
      let kind = TurnToolClass.classify(tool, String(decoding: args, as: UTF8.self), workspace: "/fixture")!
      let panel = ToolApprovalPanel()
      panel.messageText = "操作授权"
      panel.informativeText = kind.explanation
      for title in ["仅允许这一次", "拒绝", "本回合内允许同类"] { panel.addButton(withTitle: title) }
      panel.prepareContent()
      guard let content = panel.window.contentView else { fatalError("审批内容缺失") }
      for size in [NSSize(width: 640, height: 420), NSSize(width: 900, height: 700)] {
        panel.window.setContentSize(size)
        content.layoutSubtreeIfNeeded()
        precondition(!panel.window.isVisible && panel.window.defaultButtonCell == nil)
        precondition(panel.buttons.map(\.keyEquivalent) == ["", "\u{1b}", ""])
        for button in panel.buttons {
          let rect = button.convert(button.bounds, to: content)
          precondition(rect.height >= 34 && rect.width >= 30 && content.bounds.insetBy(dx: -1, dy: -1).contains(rect))
        }
      }
      panel.cancel()
      print("PASS hidden NSPanel", tool, kind.target, "two sizes, no default acceptance")
    }
  }
}
