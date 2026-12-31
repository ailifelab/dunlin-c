import AppKit
import SwiftUI
@testable import Dunlin_Copilot

@main @MainActor struct Reverse {
  static func main() async throws {
    setbuf(stdout,nil)
    let args=CommandLine.arguments
    let root=URL(fileURLWithPath:args[2],isDirectory:true)
    let home=root.deletingLastPathComponent()
    precondition(args[1]=="--data-dir" && root.path.hasPrefix(NSHomeDirectory()+"/") && root.lastPathComponent=="profiles")
    let app=NSApplication.shared
    if app.activationPolicy() != .prohibited { _=app.setActivationPolicy(.prohibited) }
    precondition(app.activationPolicy() == .prohibited)
    let s=WorkspaceStore()
    defer {s.inboundMCP?.close()}
    func wait(_ label:String,_ test:()->Bool) async throws {
      let end=Date().addingTimeInterval(23)
      while !test() {
        if Date()>end {
          print("TIMEOUT",label,s.error,s.messages.map(\.content),s.selectedFollowupQueue?.items.compactMap(\.text) ?? [])
          exit(1)
        }
        try await Task.sleep(for:.milliseconds(50))
      }
    }
    try await wait("startup"){s.configurationReady && s.chatCatalogLoaded && !s.creatingChat}
    precondition(s.rootDirectory.path==root.path && s.currentIdentity?.id=="local")
    s.selected="a";s.selectChat(from:nil,to:"a")
    try await wait("ready"){!s.messagesLoading && s.attachmentsLoaded && s.selectedFollowupQueue != nil && s.profileID=="fixture"}
    let window=NSWindow(contentRect:NSRect(x:0,y:0,width:700,height:400),styleMask:[.borderless],backing:.buffered,defer:false)
    window.contentView=NSHostingView(rootView:QueuedMessagesView().environmentObject(s))
    window.contentView?.layoutSubtreeIfNeeded()
    defer {window.contentView=nil}
    func users()->[String] { s.messages.filter{$0.role=="user"}.map(\.content) }
    struct Mode: Decodable {let active, wanted:Bool; let revision:Int64}
    func mode(_ active:Bool) async {
      let reply: WorkspaceReply<Mode> = await withCheckedContinuation { c in
        s.readLocalView(["op":"plan.status","chat":"a"],as:Mode.self){c.resume(returning:$0)}
      }
      precondition(reply.ok && reply.data?.revision==1 && reply.data?.wanted==true && reply.data?.active==active)
      print("PASS Mac plan status active",active,"wanted true revision 1")
    }
    let expected=["START","INSERT","LATER"]
    if args[3]=="reopen" {
      try await wait("persist"){users()==expected && s.selectedFollowupQueue?.count==0}
      s.selected="b";s.selectChat(from:"a",to:"b")
      try await wait("clean b"){!s.messagesLoading && users().isEmpty && s.selectedFollowupQueue?.count==0}
      s.selected="a";s.selectChat(from:"b",to:"a")
      try await wait("return a"){!s.messagesLoading && users()==expected && s.selectedFollowupQueue?.count==0}
      print("PASS reopened and switched a b a",users())
    } else {
      precondition(users().isEmpty)
      s.draft="START"
      try await wait("send"){s.canSendMessage}
      s.send()
      try await wait("queued"){
        FileManager.default.fileExists(atPath:home.appendingPathComponent("held").path)
          && s.selectedFollowupQueue?.items.compactMap(\.text)==["LATER","INSERT"]
      }
      await mode(false)
      print("HELD",s.selectedFollowupQueue!.items.compactMap(\.text))
      try Data().write(to:home.appendingPathComponent("release"))
      try await wait("delivery"){!s.busy && !s.messagesLoading && users()==expected && s.selectedFollowupQueue?.count==0}
      print("PASS delivered",users())
    }
    await mode(true)
    precondition(!window.isVisible && app.activationPolicy() == .prohibited)
    try Data().write(to:home.appendingPathComponent("settled"))
    try await wait("CLI checked"){FileManager.default.fileExists(atPath:home.appendingPathComponent("checked").path)}
  }
}
