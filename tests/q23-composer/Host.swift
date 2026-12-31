import AppKit
import SwiftUI
import WebKit
import CDesktop
@testable import Dunlin_Copilot

struct Failure:Error { let message:String }
@MainActor func check(_ value:Bool,_ name:String) throws {
  if !value { throw Failure(message:name) }
  print("OK",name)
}
@MainActor func wait(_ name:String,_ condition:()->Bool) async throws {
  let until=Date().addingTimeInterval(10)
  while !condition() {
    if Date()>until { throw Failure(message:"timeout "+name) }
    try await Task.sleep(for:.milliseconds(30))
  }
}
@MainActor func find<T:NSView>(_ view:NSView,_ type:T.Type)->T? {
  if let item=view as? T { return item }
  for v in view.subviews { if let hit=find(v,type) { return hit } }
  return nil
}
@MainActor final class StateBox:ObservableObject {
  @Published var key:ChatSendKey = .returnKey
  @Published var enabled=true
  @Published var ready=true
  @Published var width:CGFloat=460
  var submitted:[String]=[]
}
struct Input:View {
  @ObservedObject var state:StateBox
  @EnvironmentObject var store:WorkspaceStore
  var body:some View {
    VStack(spacing:0) {
      ComposerTextView(text:Binding(get:{store.draft},set:{store.editDraft($0)}),
        sendKey:state.key,textSize:16,enabled:state.enabled,canSubmit:state.ready,
        submit:{state.submitted.append(store.draft)},
        dropFiles:{store.receiveFileDrop($0,asPaths:true)})
        .frame(width:state.width)
      Spacer(minLength:0)
    }
  }
}

@main @MainActor struct Host {
  static func main() async {
    setbuf(stdout,nil)
    do {
      let args=CommandLine.arguments
      let home=URL(fileURLWithPath:NSHomeDirectory(),isDirectory:true)
      let root=home.appendingPathComponent("profiles")
      guard args[1]=="--data-dir",args[2]==root.path,home.path.hasPrefix(FileManager.default.currentDirectoryPath+"/"),
        home.path.contains("/reports/q23/composer/run.") else { throw Failure(message:"isolation") }
      let app=NSApplication.shared
      if app.activationPolicy() != .prohibited { _=app.setActivationPolicy(.prohibited) }
      let win=NSWindow(contentRect:NSRect(x:0,y:0,width:760,height:640),styleMask:[.borderless],backing:.buffered,defer:false)
      try check(!win.isVisible && app.activationPolicy() == .prohibited,"private hidden window")
      defer { print("WINDOW visible",win.isVisible,"key",win.isKeyWindow,"prohibited",app.activationPolicy() == .prohibited) }
      if args[3]=="rich" { try await rich(win) }
      else if args[3]=="stress" { try await stress(win) }
      else {
        try FileManager.default.createDirectory(at:root,withIntermediateDirectories:false,attributes:[.posixPermissions:0o700])
        try seed(root,home)
        let store=WorkspaceStore()
        defer { store.inboundMCP?.close() }
        try await wait("startup"){store.configurationReady && store.chatCatalogLoaded && !store.creatingChat}
        try check(store.currentIdentity?.id=="local" && store.rootDirectory.path==root.path,"private store")
        store.selected="a"; store.selectChat(from:nil,to:"a")
        try await wait("selected"){store.attachmentsLoaded && !store.messagesLoading && store.canOrganizeDraftAttachments}
        let state=StateBox()
        let host=NSHostingView(rootView:Input(state:state).environmentObject(store))
        win.contentView=host
        host.layoutSubtreeIfNeeded()
        try await wait("editor"){find(host,NSTextView.self) != nil}
        let view=find(host,NSTextView.self)!
        print("CLASS",NSStringFromClass(type(of:view)),view.frame)
        try check(NSStringFromClass(type(of:view)).contains("ChatInputTextView") && !view.isRichText,"production NSTextView")
        try check(win.makeFirstResponder(view) && !win.isVisible,"private first responder")
        if args[3]=="drop" { try await drop(store,state,view,home) }
        else { try await editor(store,state,view) }
      }
      try check(!win.isVisible && !win.isKeyWindow && app.activationPolicy() == .prohibited,"no foreground")
      win.contentView=nil
      print("PASS",args[3])
    } catch { print("FAIL",error); exit(1) }
  }
  static func seed(_ root:URL,_ home:URL) throws {
    guard let cat=dc_identity_open(root.path),let db=dc_open(root.path) else { throw Failure(message:"open") }
    defer { dc_close(db); dc_identity_close(cat) }
    try check(dc_bind_identity(db,"local")==1,"bind")
    for id in ["a","b"] { try check(dc_add_chat(db,id,id,home.path)==1,"seed "+id) }
  }
}
