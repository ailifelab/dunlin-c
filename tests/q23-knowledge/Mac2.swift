import AppKit
import SwiftUI
import CDesktop
@testable import Dunlin_Copilot

struct Search:Decodable { let semantic:String?;let rows:[KnowledgeNode] }
@main @MainActor struct Mac2 {
  static func wait(_ ready:()->Bool) async {
    let end=Date().addingTimeInterval(10)
    while !ready() { precondition(Date()<end);try! await Task.sleep(for:.milliseconds(20)) }
  }
  static func main() async {
    setbuf(stdout,nil)
    let args=CommandLine.arguments, cwd=FileManager.default.currentDirectoryPath
    precondition(cwd.contains("/reports/q23/knowledge/mac2-native.") && NSHomeDirectory()==cwd+"/home")
    precondition(args[1]=="--data-dir" && args[2]==cwd+"/data")
    let app=NSApplication.shared
    if app.activationPolicy() != .prohibited { _=app.setActivationPolicy(.prohibited) }
    precondition(app.activationPolicy() == .prohibited)
    let s=WorkspaceStore()
    defer { s.inboundMCP?.close() }
    await wait { s.configurationReady && s.chatCatalogLoaded && !s.creatingChat }
    precondition(s.rootDirectory.path==args[2] && s.currentIdentity?.id=="local")
    let win=NSWindow(contentRect:NSRect(x:0,y:0,width:980,height:720),styleMask:.borderless,backing:.buffered,defer:false)
    s.knowledgePage = .documents
    let host=NSHostingView(rootView:KnowledgeView().environmentObject(s))
    win.contentView=host
    host.layoutSubtreeIfNeeded()
    precondition(!win.isVisible && !win.isKeyWindow)
    print("PASS private KnowledgeView",host.bounds)
    func graph(_ q:KnowledgeGraphQuery) async -> KnowledgeGraphQuery.Snapshot? {
      await withCheckedContinuation { c in q.read(s){ c.resume(returning:$0) } }
    }
    var previous:KnowledgeGraphQuery.Snapshot?
    for incoming in [false,true] {
      let q=KnowledgeGraphQuery(root:"doc",edge:"peer",incoming:incoming,limit:33)
      let snap=await graph(q)!
      precondition(snap.capped && snap.rows.map(\.id)==(0..<100).map{String(format:"n%03d",$0)})
      precondition(snap.rows.allSatisfy{!$0.summary.contains("PRIVATE")})
      let sizes=[0,33,66,99].map{snap.page($0).count}
      precondition(sizes==[33,33,33,1] && snap.canContinue(from:snap,at:99))
      for i in [-33,1,100,132] { precondition(!snap.canContinue(from:snap,at:i)) }
      precondition(!snap.canContinue(from:previous,at:33))
      previous=snap
      print("PASS native graph incoming",incoming,sizes,"owner, cap, summary, invalid continuation")
    }
    for id in ["hidden","missing"] {
      let r=await graph(.init(root:id,edge:"peer",incoming:true))
      precondition(r==nil)
    }
    let unknown=await graph(.init(root:"doc",edge:"unknown",incoming:true))
    precondition(unknown?.rows.isEmpty==true)
    print("PASS native hidden and missing rejected, unknown edge empty")
    win.contentView=nil
    await wait { !s.localIndexUpdating && !s.busy }
    let settings:[String:Any]=["op":"local.configure","enabled":true,"wireModel":"fixture","version":"r1",
       "port":Int(args[3])!,"dimensions":2,"ipv6":false,"requiresBearer":true]
    for _ in 0..<2 {
      s.changeLocalIndex(settings)
      await wait { !s.localIndexUpdating }
      precondition(s.localIndexSettings?.requiresBearer==true)
    }
    // 凭据读取仅从合成回调取得，后台索引不接入应用的自动轮询。
    let worker=LocalIndexWorker(store:s.handle!,queue:s.queue,settings:s.localIndexSettings,directory:s.directory,credentialReader:{_ in .success("fixture")})
    precondition(worker.run(bearer:nil).0 != DC_INDEX_PUBLISHED)
    precondition(worker.run(bearer:"fixture").0 == DC_INDEX_PUBLISHED)
    let page=#"{"op":"knowledge.search.page","scope":"global","scopeID":"","query":"orchid","kind":"chunk","related":true}"#
    let result=s.decode(worker.query(page),as:WorkspaceReply<Search>.self)
    precondition(result?.data?.semantic=="used" && result?.data?.rows.first?.id=="doc:chunk:0")
    print("PASS native protected configuration twice, withheld, published, hybrid orchid")
    func change(_ body:[String:Any]) async -> Bool {
      await withCheckedContinuation { c in s.knowledgeRequest(body,as:KnowledgeNode.self){ c.resume(returning:$0.ok) } }
    }
    let doc:[String:Any]=["op":"knowledge.add","id":"newdoc","scope":"global","scopeID":"","text":"beacon","name":"book"]
    let edit:[String:Any]=["op":"memory.update","id":"m","revision":1,"status":"proposed","text":"海港\nbeacon"]
    for request in [doc,edit] {
      let first=await change(request), second=await change(request)
      precondition(first && !second)
    }
    precondition(!win.isVisible && !win.isKeyWindow && app.activationPolicy() == .prohibited)
    print("PASS native document add and memory update, duplicate and stale refused, no foreground")
  }
}
