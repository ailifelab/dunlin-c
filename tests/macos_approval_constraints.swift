import AppKit

@main struct ApprovalConstraintsChecks {
  @MainActor static func main() {
    let app=NSApplication.shared
    app.setActivationPolicy(.regular)
    Task { @MainActor in
      let identifiers=["approval.allowOnce","approval.deny","approval.allowTurnClass"]
      let responses:[NSApplication.ModalResponse]=[.alertFirstButtonReturn,.alertSecondButtonReturn,.alertThirdButtonReturn]
      for choice in 0..<3 {
        let panel=ToolApprovalPanel()
        panel.messageText="自有测试：审批面板约束验证（不执行命令）"
        panel.informativeText=String(repeating:"核对生产面板的布局、按钮与可访问性。",count:15)
        panel.accessoryView=ApprovalArgumentsView(tool:"host_exec",arguments:"{\"program\":\"/usr/local/bin/docker\",\"argv\":[\"compose\",\"up\"]}",width:535,height:180)
        for (i,title) in ["仅允许这一次","拒绝","本回合内允许同类"].enumerated() {
          panel.addButton(withTitle:title);panel.buttons[i].setAccessibilityIdentifier(identifiers[i])
        }
        var decision:NSApplication.ModalResponse?
        panel.present(for:nil) { decision=$0 }
        try? await Task.sleep(nanoseconds:250_000_000)
        precondition(panel.window.isVisible)
        for size in [NSSize(width:640,height:420),NSSize(width:700,height:640),NSSize(width:940,height:780)] {
          panel.window.setContentSize(size);panel.window.contentView!.layoutSubtreeIfNeeded();panel.window.display()
          let view=panel.window.contentView!
          for (i,button) in panel.buttons.enumerated() {
            let rect=button.convert(button.bounds,to:view)
            precondition(rect.height>=34 && rect.width>=30 && view.bounds.insetBy(dx:-1,dy:-1).contains(rect))
            precondition(button.accessibilityIdentifier()==identifiers[i])
            print("visible-panel choice=\(choice) size=\(size) id=\(identifiers[i]) button=\(rect)")
          }
          precondition(panel.window.defaultButtonCell==nil && panel.buttons[0].keyEquivalent.isEmpty)
        }
        precondition(panel.buttons[choice].isEnabled)
        panel.buttons[choice].performClick(nil)
        precondition(decision==responses[choice] && !panel.window.isVisible)
        print("PASS native NSButton action \(identifiers[choice]) response=\(decision!.rawValue)")
      }
      fflush(stdout)
      app.stop(nil)
      exit(0)
    }
    app.run()
  }
}
