import AppKit
import SwiftUI
import WebKit
@testable import Dunlin_Copilot
extension Host {
  static func localKey(_ v:NSTextView,_ key:UInt16,_ flags:NSEvent.ModifierFlags) {
    let c=key==76 ? "\u{3}":"\r"
    let event=NSEvent.keyEvent(with:.keyDown,location:.zero,modifierFlags:flags,timestamp:ProcessInfo.processInfo.systemUptime,
      windowNumber:v.window!.windowNumber,context:nil,characters:c,charactersIgnoringModifiers:c,isARepeat:false,keyCode:key)!
    v.keyDown(with:event)
  }
}

extension Host {
  static func settle(_ view:NSView) async throws {
    try await Task.sleep(for:.milliseconds(120))
    view.window?.contentView?.layoutSubtreeIfNeeded()
  }
  static func png(_ bitmap:NSBitmapImageRep,_ name:String) throws {
    guard let bytes=bitmap.representation(using:.png,properties:[:]) else { throw Failure(message:"bitmap") }
    try bytes.write(to:URL(fileURLWithPath:name+".png"))
    var colors=Set<Int>()
    for y in stride(from:0,to:bitmap.pixelsHigh,by:3) {
      for x in stride(from:0,to:bitmap.pixelsWide,by:3) {
        if let c=bitmap.colorAt(x:x,y:y)?.usingColorSpace(.sRGB) {
          colors.insert(Int((c.redComponent+c.greenComponent+c.blueComponent+c.alphaComponent)*255))
        }
      }
    }
    print("RENDER",name,bitmap.pixelsWide,bitmap.pixelsHigh,"colors",colors.count)
    try check(colors.count>8,"nonblank "+name)
  }
  static func editor(_ s:WorkspaceStore,_ state:StateBox,_ view:NSTextView) async throws {
    guard let scroll=view.enclosingScrollView else { throw Failure(message:"scroll") }
    try await settle(view)
    let short=scroll.frame.height
    print("AX",view.accessibilityLabel() ?? "",view.accessibilityHelp() ?? "",view.accessibilityIdentifier())
    try check(view.accessibilityLabel()=="输入消息" && view.accessibilityIdentifier()=="chat.input","AX composer")
    for policy in [ChatSendKey.returnKey,.commandReturn] {
      state.key=policy
      s.editDraft("开始")
      try await wait("policy"){view.toolTip?.contains(policy.hint)==true && view.string=="开始"}
      for code:UInt16 in [36,76] {
        let start=state.submitted.count
        let flags:NSEvent.ModifierFlags=policy == .commandReturn ? [.command]:[]
        view.setSelectedRange(NSRange(location:view.string.utf16.count,length:0))
        view.setMarkedText("ni",selectedRange:NSRange(location:2,length:0),replacementRange:NSRange(location:NSNotFound,length:0))
        try check(view.hasMarkedText() && view.markedRange().length==2,"marked "+policy.rawValue+" key=\(code)")
        localKey(view,code,flags)
        try check(state.submitted.count==start,"composition no submit")
        if view.hasMarkedText() { view.unmarkText() }
        view.insertText("你",replacementRange:NSRange(location:0,length:view.string.utf16.count))
        try await wait("commit"){view.string=="你" && s.draft=="你" && !view.hasMarkedText()}
        localKey(view,code,flags)
        try check(state.submitted.count==start+1 && state.submitted.last=="你","committed exactly once")
      }
      let begin=state.submitted.count
      localKey(view,36,policy == .returnKey ? [.shift]:[])
      print("NEWLINE",policy.rawValue,view.string.debugDescription)
      try check(state.submitted.count==begin && view.string.contains("\n"),"alternate newline")
      for flags:NSEvent.ModifierFlags in [[.shift,.command],[.control],[.option]] { localKey(view,36,flags) }
      try check(state.submitted.count==begin,"modified Return no submit")
      state.ready=false
      try await settle(view)
      localKey(view,36,policy == .returnKey ? []:[.command])
      try check(state.submitted.count==begin,"canSubmit=false")
      state.ready=true
    }
    let board=NSPasteboard.withUniqueName()
    defer { board.releaseGlobally() }
    let block="第一行\n\n第三行🙂\n"
    view.setSelectedRange(NSRange(location:0,length:view.string.utf16.count))
    try check(board.setString(block,forType:.string) && view.readSelection(from:board,type:.string),"private pasteboard readSelection")
    try await wait("paste binding"){s.draft==block && view.string==block}
    try await settle(view)
    let trailing=scroll.frame.height
    let long=String(repeating:"这是一段可折行的长消息 · 窗口宽度测试 0123456789 abcdefg 🙂\n",count:32)+"末行"
    s.editDraft(long)
    try await wait("long"){view.string==long}
    try await settle(view)
    guard let font=view.font,let layout=view.layoutManager,let text=view.textContainer else { throw Failure(message:"text layout") }
    let line=ceil(font.ascender-font.descender+font.leading)
    let cap=6*line+2*view.textContainerInset.height
    var heights=[CGFloat]()
    for w:CGFloat in [640,280] {
      state.width=w
      try await settle(view)
      layout.ensureLayout(for:text)
      let used=layout.usedRect(for:text)
      heights.append(used.height)
      // 六行是外框上限，字体行距和完整行数共同决定实际占用高度。
      let available=w-2*(view.textContainerInset.width+text.lineFragmentPadding)
      let fit=(long as NSString).boundingRect(with:NSSize(width:available,height:6*line),
        options:[.usesLineFragmentOrigin,.usesFontLeading],attributes:[.font:font])
      let bound=2*view.textContainerInset.height+min(6*line,ceil(fit.height))
      print("MEASURE",fit,"expected",bound,"cap",cap)
      try check(scroll.frame.height<=cap && scroll.frame.height>trailing,"long within capped height")
      print("LAYOUT",w,"short",short,"trailing",trailing,"expected",bound,"scroll",scroll.frame,"text",view.frame,"used",used)
      try check(short>0 && trailing>short && abs(scroll.frame.width-w)<2 && abs(scroll.frame.height-bound)<2,"six-line cap")
      try check(used.height>scroll.frame.height && view.frame.height>=used.height-1,"long editor scrollable")
      view.scrollRangeToVisible(NSRange(location:view.string.utf16.count,length:0))
      try await settle(view)
      try check(view.visibleRect.maxY>=used.maxY-2,"last line visible")
      let r=scroll.bounds
      guard let rep=scroll.bitmapImageRepForCachingDisplay(in:r) else { throw Failure(message:"bitmap") }
      scroll.cacheDisplay(in:r,to:rep)
      try png(rep,"editor-\(Int(w))")
    }
    try check(heights[1]>heights[0] && s.draft==long && state.submitted.count==4,"reflow and exact draft")
    view.setMarkedText("old",selectedRange:NSRange(location:3,length:0),replacementRange:NSRange(location:NSNotFound,length:0))
    try check(view.hasMarkedText(),"composition before switching")
    s.selected="b"; s.selectChat(from:"a",to:"b")
    try await wait("switch"){s.attachmentsLoaded && !view.hasMarkedText() && view.string.isEmpty && s.draft.isEmpty}
    try check(state.submitted.count==4,"no composition or submit carried to chat b")
  }
}
