@testable import Dunlin_Copilot
import AppKit
import SwiftUI
import ObjectiveC

// 仅测试进程禁止激活。父窗口不进入用户桌面，所有面板在显示前透明。
@MainActor final class PrivateApplication: NSApplication {
  var parent: NSWindow?
  override var mainWindow: NSWindow? { parent }
  override var keyWindow: NSWindow? { parent }
  override func activate() {}
  override func activate(ignoringOtherApps flag: Bool) {}
}

@MainActor final class PrivateBoard: NSObject {
  static let board = NSPasteboard.withUniqueName()
  @objc class func isolated() -> NSPasteboard { board }
}

extension NSWindow {
  @objc dynamic func privateFront(_ sender:Any?) { alphaValue=0; privateFront(sender) }
  @objc dynamic func privateRegardless() { alphaValue=0; privateRegardless() }
  @objc dynamic func privateOrder(_ ordering:NSWindow.OrderingMode,relativeTo number:Int) { alphaValue=0; privateOrder(ordering,relativeTo:number) }
}
@main struct Test {
  @MainActor static func main() async throws {
    setbuf(stdout,nil)
    let app = PrivateApplication.shared as! PrivateApplication
    print("activation policy",app.activationPolicy().rawValue)
    if app.activationPolicy() != .prohibited { precondition(app.setActivationPolicy(.accessory)) }
    precondition(!app.isActive)
    let root = URL(fileURLWithPath: CommandLine.arguments[1])
    let name = CommandLine.arguments[2]
    let manual = name == "manual"
    func file(_ path:String) -> URL { root.appendingPathComponent(path) }
    func exists(_ path:String) -> Bool { FileManager.default.fileExists(atPath:file(path).path) }
    func mark(_ path:String,_ text:String="") throws { try Data(text.utf8).write(to:file(path),options:.atomic) }
    // 原业务使用 general。测试内改为独立剪贴板，不能读写系统通用剪贴板。
    let original = class_getClassMethod(NSPasteboard.self,#selector(getter:NSPasteboard.general))!
    let isolated = class_getClassMethod(PrivateBoard.self,#selector(PrivateBoard.isolated))!
    method_exchangeImplementations(original,isolated)
    precondition(NSPasteboard.general === PrivateBoard.board)
    defer { PrivateBoard.board.releaseGlobally() }
    let window = NSWindow(contentRect:NSRect(x:-40000,y:-40000,width:800,height:600), styleMask:[.titled],backing:.buffered,defer:false)
    window.alphaValue=0
    app.parent=window
    // 生产审批面板会主动前置，在本宿主内先隐藏所有窗口。
    for (selector,replacement) in [(#selector(NSWindow.makeKeyAndOrderFront(_:)),#selector(NSWindow.privateFront(_:))),
                                   (#selector(NSWindow.orderFrontRegardless),#selector(NSWindow.privateRegardless)),
                                   (#selector(NSWindow.order(_:relativeTo:)),#selector(NSWindow.privateOrder(_:relativeTo:)))] {
      method_exchangeImplementations(class_getInstanceMethod(NSWindow.self,selector)!,class_getInstanceMethod(NSWindow.self,replacement)!)
    }
    let store=WorkspaceStore()
    func wait(_ label:String,_ condition:()->Bool) async throws {
      for _ in 0..<(label=="expiry" ? 2100 : 600) {
        precondition(!app.isActive)
        if condition(){return}
        try await Task.sleep(for:.milliseconds(40))
      }
      print("TIMEOUT",label,store.error,store.agentError,store.workspaceStartupError as Any,store.selected as Any,store.busy)
      throw NSError(domain:label,code:1)
    }
    func views(_ v:NSView?) -> [NSView] {
      guard let v else {return []}
      return [v]+v.subviews.flatMap{views($0)}
    }
    try await wait("ready"){store.configurationReady && !store.busy && store.inboundMCP != nil && store.chats.contains{$0.id=="alpha"}}
    let host=store.inboundMCP!
    print("ready",name,store.currentIdentity!.id,store.identityEpoch)
    var job: AgentJob?
    if manual {
      store.reloadAgentJobs()
      try await wait("jobs"){store.agentJobs.contains{$0.id=="manual"}}
      job=store.agentJobs.first{$0.id=="manual"}
      window.contentView=NSHostingView(rootView:AgentTaskMonitor(job:job!).environmentObject(store))
      store.runAgent(job!,explicit:true)
    } else {
      let previous=store.selected
      precondition(store.openChat("alpha"))
      store.selectChat(from:previous,to:"alpha")
      try await wait("select"){store.selected=="alpha" && store.profileID=="profile" && store.attachmentsLoaded}
      window.contentView=NSHostingView(rootView:PermissionModePicker().environmentObject(store))
      store.run(input:name)
    }
    func mode()->String? {
      if let job {return store.agentPermissionSelection(for:job)?.1}
      return store.livePermissionSelection?.mode
    }
    // 确认按钮只在本进程的收窄面板中查找，模型审批面板绝不点击。
    func clickNarrow(_ sheet:NSWindow) {
      precondition(window.attachedSheet === sheet)
      let items=views(sheet.contentView)
      let message=items.compactMap{($0 as? NSTextField)?.stringValue}.joined()
      print("sheet",message)
      precondition(message.contains("仅本次运行") && message.contains("身份 local") && message.contains(manual ? "协作任务 manual":"普通聊天"))
      let button=items.compactMap{$0 as? NSButton}.first{$0.title=="收窄权限"}!
      precondition(mode()=="agent" && !app.isActive)
      button.performClick(nil)
    }
    func rejectAfterPresentation(_ sheet:NSWindow) async throws {
      clickNarrow(sheet)
      try await wait("old panel closed"){window.attachedSheet==nil}
      try await Task.sleep(for:.milliseconds(350))
      precondition(mode()=="agent" && !exists("work/next.txt"))
      print("PASS stale open sheet confirmation refused",name,mode()!)
    }
    if name=="retired" || name=="presented" {
      try await wait("old registration"){exists("oldheld") && store.livePermissionSelection != nil}
      let stale=store.livePermissionSelection!
      host.copyNarrowCommand(chat:stale.chat,task:nil,control:store.currentPermissionControl(stale)!){$0.currentPermissionControl(stale)}
      try mark("previous",PrivateBoard.board.string(forType:.string)!)
      var oldPanel:NSWindow?
      if name=="presented" {
        try await wait("present while alive"){window.attachedSheet != nil}
        oldPanel=window.attachedSheet
      }
      store.stop()
      try await wait("previous retired"){!store.busy && store.livePermissionSelection==nil}
      try mark("next")
      store.run(input:"new")
      try await wait("new registration"){exists("held") && store.livePermissionSelection != nil}
      precondition(store.livePermissionSelection!.run != stale.run && store.currentPermissionControl(stale)==nil)
      if let oldPanel {
        try await rejectAfterPresentation(oldPanel)
      } else {
        try mark("new")
        try await wait("old sent"){exists("stale.sent")}
        precondition(window.attachedSheet==nil && mode()=="agent")
        print("PASS same chat replacement UUID, old unconsumed ticket refused")
      }
    }
    try await wait("barrier"){(exists("held") || (name=="partial" && store.pendingReviewID(for:"alpha") != nil)) && mode() != nil}
    print("before",mode()!, "active",app.isActive)
    print("GUI default",store.generalPreferences.defaultPermissionMode)
    if name=="partial" {
      let current=mode()!
      let pending=store.pendingReviewID(for:"alpha") != nil
      try mark("observed","\(store.generalPreferences.defaultPermissionMode) \(current) \(pending)")
      store.stop()
      try await wait("stopped without narrow"){!store.busy}
      store.stopInboundMCP()
      print("CONTROL stopped before copy")
      return
    }
    precondition(mode()=="agent" && store.generalPreferences.defaultPermissionMode=="agent")
    let target=store.livePermissionSelection
    let task=job.flatMap{store.agentPermissionSelection(for:$0)?.0}
    func copy(_ label:String) throws {
      if let job,let task {
        host.copyNarrowCommand(chat:task.origin.chat,task:job.id,control:task.control){ $0.agentPermissionSelection(for:job)?.0.control }
      } else if let target {
        host.copyNarrowCommand(chat:target.chat,task:nil,control:store.currentPermissionControl(target)!){$0.currentPermissionControl(target)}
      } else { fatalError() }
      try mark(label,PrivateBoard.board.string(forType:.string)!)
    }
    if name=="late" {
      try copy("late")
      try await wait("live panel"){window.attachedSheet != nil}
      let original=window.attachedSheet!
      try mark("shown")
      try await wait("expiry"){exists("elapsed")}
      try await rejectAfterPresentation(original)
    }
    if name=="expiry" {
      try copy("expired")
      try await wait("expiry"){exists("expired.sent")}
      print("expiry control",mode() as Any,"sheet",window.attachedSheet != nil,store.error)
      precondition(window.attachedSheet==nil && mode()=="agent")
      print("PASS expired token rejected")
    }
    try copy("old")
    try copy("fresh")
    try await wait("negative"){exists("negative")}
    precondition(window.attachedSheet==nil && mode()=="agent")
    try mark("ready")
    try await wait("sheet"){window.attachedSheet != nil}
    let sheet=window.attachedSheet!
    clickNarrow(sheet)
    try await wait("changed"){mode()=="request" && window.attachedSheet==nil}
    print("PASS native narrow button and mode readback",mode()!)
    try mark("changed")
    try await wait("replay"){exists("replayed")}
    precondition(window.attachedSheet==nil && mode()=="request")
    try mark("release")
    func pending()->Bool { manual ? store.agentActiveApproval != nil : store.pendingReviewID(for:"alpha") != nil }
    try await wait("review"){pending()}
    try await Task.sleep(for:.milliseconds(500))
    precondition(pending() && mode()=="request" && !exists("work/next.txt"))
    print("PASS model approval pending, no click, cancel via store.stop")
    store.stop()
    try await wait("settled"){!store.busy && mode()==nil}
    if let target {precondition(store.currentPermissionControl(target)==nil)}
    if let job {precondition(store.agentPermissionSelection(for:job)==nil)}
    precondition(!app.isActive && !exists("work/next.txt"))
    store.stopInboundMCP()
    print("PASS retired",name)
  }
}
