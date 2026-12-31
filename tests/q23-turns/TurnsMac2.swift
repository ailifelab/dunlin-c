import AppKit
import CDesktop
import Foundation

@main struct Turns {
  @MainActor static func main() async {
    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    app.finishLaunching()
    let dir = URL(fileURLWithPath:CommandLine.arguments[2])
    let s = WorkspaceStore()
    func wait(_ name:String,_ condition:()->Bool) async {
      for _ in 0..<400 {
        if condition(){return}
        try? await Task.sleep(for:.milliseconds(50))
      }
      print("timeout",name,s.error,s.agentError,s.profileID,s.selected as Any)
      fflush(stdout); exit(3)
    }
    await wait("startup"){s.configurationReady && !s.creatingChat && s.chats.contains{$0.id=="direct"}}
    s.startInboundMCP()
    let input=dir.appendingPathComponent("input")
    func reply(_ text:String){
      print(text);fflush(stdout)
      try! Data(text.utf8).write(to:dir.appendingPathComponent("output"),options:.atomic)
    }
    reply("ready")
    while true {
      guard let data=try? Data(contentsOf:input) else {try? await Task.sleep(for:.milliseconds(50));continue}
      try! FileManager.default.removeItem(at:input)
      let args=try! JSONDecoder().decode([String].self,from:data)
      if args[0]=="exit"{s.stopInboundMCP();exit(0)}
      if args[0]=="lookup" {
        let scope=CommandRequestRead.Scope(root:dir,directory:s.directory,identity:"local",epoch:Int64(args[2])!)
        let old=CommandRequestRead.Scope(root:dir,directory:s.directory,identity:"local",epoch:scope.epoch+1)
        precondition(CommandRequestRead.read(args[1],scope:old) == .unavailable)
        var row=CommandRequestRead.read(args[1],scope:scope)
        let original=row
        if args.count>3 {
          precondition(row.change(.cancel,request:"unrelated",scope:scope) == .unavailable)
          if args[3]=="cancel"{row=row.change(.cancel,request:args[1],scope:scope)}
          if args[3]=="resume"{row=row.change(.resume(args[4]),request:args[1],scope:scope)}
          if args[3]=="stop"{
            let end=await row.wait(scope:scope,active:{false},update:{_ in fatalError()})
            precondition(end == .stopped)
          } else {
            _=await row.wait(scope:scope,active:{true},update:{row=$0})
          }
        }
        var text="",count=0
        while let page=row.page(at:text.utf8.count,scope:scope){
          count+=1;text+=page.text;if page.next==page.total{break}
        }
        reply("lookup \(original) -> \(row) pages=\(count) bytes=\(text.utf8.count) suffix=\(text.suffix(12))")
        continue
      }
      let chat=args[1], prompt=args[2]
      if s.selected != chat {
        let old=s.selected
        precondition(s.openChat(chat))
        s.selectChat(from:old,to:chat)
      }
      await wait("model"){s.profileID=="fixture" && s.attachmentsLoaded && !s.messagesLoading && !s.busy}
      if args[0]=="pin" || args[0]=="stale" {
        s.selectProjectReference(s.currentProject!,path:"reference.txt",enabled:true)
        await wait("reference"){s.selectedProjectReferences["reference.txt"] != nil}
        if args[0]=="stale"{try! "changed".write(to:dir.deletingLastPathComponent().appendingPathComponent("work/reference.txt"),atomically:true,encoding:.utf8)}
      }
      if args[0]=="source"{s.reincludeSelections[chat]=ContextSourceSelection(record:Int64(args[3])!,digests:Array(args.dropFirst(4)))}
      s.generalPreferences.projectInboxAutoTurn = args[0]=="inbox"
      if args[0]=="retry"{s.retryFailedTurn()}else{s.run(input:prompt)}
      try? await Task.sleep(for:.milliseconds(350))
      await wait("settle"){!s.busy}
      // 运行结束与主线程更新消息可能分两次回调，必须等待选中聊天的用户可见结果。
      let expected = args[0]=="retry" ? "R-failonce" : "R-"+prompt
      let initial = String(s.messages.last?.content.suffix(24) ?? "")
      let since = Date()
      await wait("visible "+prompt){
        guard !s.busy && !s.messagesLoading && s.selected==chat else {return false}
        if args[0]=="stale"{return !s.error.isEmpty && s.selectedProjectReferences["reference.txt"] != nil}
        if prompt=="failonce"{return s.failedTurn?.chat==chat}
        if args[0]=="inbox"{return s.messages.last?.content=="R-"}
        return s.messages.last?.content==expected
      }
      print("visible",prompt,"prior",initial,"wait_ms",Int(Date().timeIntervalSince(since)*1000))
      reply("run \(prompt) messages=\(s.messages.count) reply=\(s.messages.last?.content.suffix(30) ?? "") refs=\(s.selectedProjectReferences.count) source=\(s.reincludeSelections[chat] != nil) error=\(s.error)")
    }
  }
}
