import AppKit
import SwiftUI

@MainActor private func require(_ ok:Bool,_ reason:String) {
  precondition(ok,reason)
}
@MainActor private func descendants(_ view:NSView)->[NSView] {
  [view]+view.subviews.flatMap{descendants($0)}
}
private struct ControlsProbe:View {
  let running:Bool
  var body:some View {
    ComposerControlsLayout(alignLastTrailing:true) {
      Text(running ? "选择下轮模型…" : "DeepSeek-V4.1-Flash")
        .frame(width:240,height:38,alignment:.leading)
      Text(running ? "请求批准 · 本次运行" : "请求批准")
        .frame(width:240,height:38,alignment:.leading)
      HStack {
        if running {Button("停止"){};Button("引导"){} }
        Button(running ? "排队发送":"发送"){}
      }.frame(width:260,height:38,alignment:.trailing)
    }.font(.system(size:14))
  }
}
@main private struct ChatUILayoutChecks {
  @MainActor static func main() throws {
    AppLanguage.shared.apply("zh-Hans")
    _=NSApplication.shared
    let panel=ToolApprovalPanel()
    panel.messageText=String(repeating:"请核对这次文件修改与参数。",count:8)
    panel.informativeText=String(repeating:"项目中的长路径与任务说明必须能够完整阅读。",count:180)
    let data=try JSONSerialization.data(withJSONObject:["path":"目录/验证.swift","old_text":"原始行\n第二行","new_text":"修改行\n第二行","expected_sha256":String(repeating:"a",count:64)])
    panel.accessoryView=ApprovalArgumentsView(tool:"patch_file",arguments:String(decoding:data,as:UTF8.self),width:535,height:230)
    panel.addButton(withTitle:"仅允许这一次");panel.addButton(withTitle:"拒绝")
    panel.prepareContent()
    require(panel.window.level.rawValue>NSWindow.Level.floating.rawValue,"approval must stay above other app panels")
    require(panel.window.hidesOnDeactivate,"approval must not cover unrelated apps")
    require(panel.window.styleMask.contains(.resizable),"approval must resize")
    require(panel.window.defaultButtonCell==nil && panel.buttons[0].keyEquivalent.isEmpty,"no default allow")
    require(panel.buttons[1].keyEquivalent=="\u{1b}","Escape still denies")
    for size in [NSSize(width:640,height:420),NSSize(width:700,height:640),NSSize(width:940,height:780)] {
      panel.window.setContentSize(size)
      let root=panel.window.contentView!
      root.needsLayout=true;root.layoutSubtreeIfNeeded();root.layoutSubtreeIfNeeded()
      for button in panel.buttons {
        let rect=button.convert(button.bounds,to:root)
        require(root.bounds.insetBy(dx:-1,dy:-1).contains(rect),"decision button clipped")
        require(rect.height>=32 && rect.width>30,"decision button unusable")
        require(button.font!.pointSize>=14,"approval button type too small")
      }
      let scroll=descendants(root).compactMap{$0 as? NSScrollView}.first{$0.accessibilityIdentifier()=="approval.content.scroll"}!
      FileHandle.standardOutput.write(Data("approval geometry window=\(size) document=\(scroll.documentView!.frame.size) viewport=\(scroll.contentSize)\n".utf8))
      require(scroll.hasVerticalScroller && scroll.documentView!.frame.height>scroll.contentSize.height,"long explanation must scroll")
      require(!scroll.frame.intersects(panel.buttons[0].convert(panel.buttons[0].bounds,to:root)),"text overlaps approval actions")
      for text in descendants(root).compactMap({$0 as? NSTextView}) {
        require(text.isSelectable && !text.isEditable,"parameter selection changed")
        require(text.font?.pointSize ?? 14 >= 14,"argument type too small")
      }
      require(!panel.window.isVisible,"layout test must not show windows")
    }
    print("PASS production AppKit approval long text scroll, all actions reachable at3sizes, app-only raised level, no default allow, selectable readable arguments")
    for (width,height): (CGFloat,CGFloat) in [(320,134),(500,86),(776,38)] {
      let host=NSHostingView(rootView:ControlsProbe(running:false).frame(width:width))
      let idle=host.fittingSize
      host.rootView=ControlsProbe(running:true).frame(width:width)
      let running=host.fittingSize
      require(abs(idle.height-running.height)<1,"live controls reflow at unchanged width")
      require(abs(running.height-height)<1,"composer row layout lost a control")
    }
    require(ChatTextSize.standard.points==16 && ChatTextSize.small.points==14 && ChatTextSize.large.points==20,"readable type contract")
    print("PASS production composer layout wraps at3widths, identical idle/live slot sizes, readable preference values")
  }
}
