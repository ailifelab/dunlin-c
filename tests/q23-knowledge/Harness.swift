import Foundation
import CDesktop

/*TYPES*/
/*GRAPH*/
struct NoData: Decodable {}
final class WorkspaceStore: @unchecked Sendable {
  let queue = DispatchQueue(label:"q23.store")
  let directory = URL(fileURLWithPath:FileManager.default.currentDirectoryPath).appendingPathComponent("data")
  lazy var handle:NativeStoreReference? = NativeStoreReference(raw:dc_open(directory.path)!)
  var localQueryWorker:LocalIndexWorker?, localIndexWorker:LocalIndexWorker?
  var selected:String?="chat", pendingIdentitySwitch:String?
  var localIndexSettings:LocalIndexSettings?, localIndexQueue:LocalIndexQueueStatus?
  var localIndexMessage="", localIndexNextTick=DispatchTime.now()
  var busy=false, terminating=false, localIndexUpdating=false, identityEpoch=0
  struct Person { let id:String; var name="Reader", kind="person", hidden=false }
  var currentIdentity:Person?=Person(id:"local")
  let identities=[Person(id:"reader")]
  /*DECODE*/
}
/*CALL*/
/*INDEX*/
/*MAINT*/

// 只以引用容器承载离屏视图状态。实际请求、来源复核和回执处理从生产文件抽取。
@propertyWrapper final class Box<T> {
  var wrappedValue:T
  init(wrappedValue:T) { self.wrappedValue=wrappedValue }
}
private struct Screen {
  let store=WorkspaceStore()
  var node:KnowledgeNode!
  var selection:MemorySelection?
  var text="", name="Book", id="", kind="fact", subject="local", scope="global", scopeID="", project=""
  var independent=false, expires=false, date=Date(timeIntervalSince1970:1)
  @Box var wireModel="fixture"
  @Box var version="r1"
  @Box var port=""
  @Box var dimensions="2"
  @Box var ipv6=false
  @Box var token=""
  @Box var authenticationChoice:Bool?=nil
  var query="", mode="", scopeChoice=""
  var isMemory:Bool { mode=="memory" }
  @Box var error=""
  @Box var sourceError=""
  @Box var source:KnowledgeSourceLocation?=nil
  @Box var document:KnowledgeNode?=nil
  @Box var related:[KnowledgeNode]=[]
  @Box var subjects:[MemorySubject]=[]
  @Box var hits:[KnowledgeNode]=[]
  @Box var rows:[KnowledgeNode]=[]
  @Box var next:Int64=0
  @Box var hasMore=false
  @Box var learningEnabled:Bool?=nil
  @Box var learningSaving=false
  @Box var saving=false
  @Box var busy=false
  @Box var done=false
  @Box var openingDocument=false
  @Box var refreshed:String?=nil
  @Box var searchRequest:UUID?=nil
  @Box var searchCursor:String?=nil
  @Box var showingSearch=false
  @Box var hybridSearch=false
  @Box var hybridPartial=false
  @Box var laterSearchPage=false
  func clearSearch(){ done=true }
  func dismiss(){ done=true }
  func didMove(){}
  /*LOAD*/
  /*SUBJECTS*/
  /*ENABLE*/
  /*MEMORY*/
  /*POLICY*/
  /*SEARCH*/
  /*READ*/
  /*CHANGE*/
  func add(){ /*ADD*/ }
  func move(){ /*MOVE*/ }
  func reindex(_ item:KnowledgeNode){ /*REINDEX*/ }
  func remove(_ item:KnowledgeNode){ /*REMOVE*/ }
  func edges(_ node:KnowledgeNode){ /*EDGES*/ }

  func drain(){
    // 串行队列和主队列交替排空，覆盖来源复核的连续三次异步调用。
    for _ in 0..<5 {
      store.queue.sync {}
      RunLoop.main.run(until:Date(timeIntervalSinceNow:0.004))
    }
  }
  @MainActor func run(_ cmd:String,_ arg:String) -> [String:Any] {
    let h=store.handle!
    precondition(dc_bind_identity(h.raw,"local")==1)
    var result:[String:Any]=[:]
    switch cmd {
    case "add":
      if /*BLOCKED*/ { return ["blocked":true] }
      add()
    case "remove": remove(node)
    case "move": move()
    case "list": load()
    case "reindex": reindex(node)
    case "register": store.registerMemorySubjects(); loadSubjects()
    case "save": save()
    case "status": change(node,status:arg)
    case "policy": if arg.isEmpty { readSourcePolicy() } else { setSourcePolicy(arg=="on") }
    case "search":
      searchPage(arg.isEmpty ? nil:arg)
      while searchRequest != nil { drain() }
    case "read":
      if node.kind=="chunk" {
        resolveSource { loc in
          if let loc { readDocument(loc) } else { invalidateSource() }
        }
      } else { readDocument() }
    case "edges": edges(node)
    case "graph":
      let request=KnowledgeGraphQuery(root:id,edge:query,incoming:arg=="in",limit:Int(dimensions)!)
      func fetch()->KnowledgeGraphQuery.Snapshot? {
        var finished=false
        var page:KnowledgeGraphQuery.Snapshot?
        request.read(store) { page=$0; finished=true }
        while !finished { drain() }
        return page
      }
      guard let first=fetch() else { return ["error":"invalid"] }
      var pages=[[String]]()
      var labels=[first.root.summary]
      for offset in stride(from:0,to:first.rows.count,by:request.limit) {
        guard let next=fetch(), next==first, next.canContinue(from:first,at:offset) else { return ["error":"changed"] }
        let page=next.page(offset)
        pages.append(page.map{$0.id})
        labels += page.map{$0.summary}
      }
      result["pages"]=pages; result["labels"]=labels; result["capped"]=first.capped
      if text=="remove" {
        let body=#"{"op":"memory.remove","id":"m1","revision":1}"#
        let r=store.decode(dc_identity_knowledge_call(h.raw,"local",body),as:WorkspaceReply<NoData>.self)
        precondition(r?.ok==true)
        let after=fetch()
        result["staleRejected"]=after != first && after?.canContinue(from:first,at:0)==false
      }
    case "resave":
      store.reloadLocalIndex(); drain()
      result["previousBearer"]=store.localIndexSettings?.requiresBearer
      fill(store.localIndexSettings)
      if !arg.isEmpty { authenticationChoice=arg=="bearer" }
      result["valid"]=valid
      enable()
    case "enable": result["valid"]=valid; enable()
    case "disable": store.changeLocalIndex(["op":"local.configure","enabled":false])
    case "pause": store.changeLocalIndex(pause:arg=="on")
    case "settings": store.reloadLocalIndex()
    case "poll":
      store.reloadLocalIndex(); drain()
      store.pollLocalIndex()
      while store.localIndexWorker != nil { drain() }
      result["pending"]=store.localIndexQueue?.pending
    case "tick":
      store.reloadLocalIndex(); drain()
      let step=LocalIndexWorker(store:h,queue:store.queue,settings:store.localIndexSettings)
        .run(bearer:ProcessInfo.processInfo.environment["Q23_FAKE"])
      result["published"]=step.0==DC_INDEX_PUBLISHED
      result["step"]=step.0.rawValue
      result["transport"]=step.1.rawValue
    case "quota","sweep","rebuild","usage":
      var job:VectorMaintenance = .refresh
      if cmd=="quota" {
        guard let n=VectorMaintenance.bytes(arg) else { return ["invalid":true] }
        job = .quota(n)
      } else if cmd=="sweep" { job = .sweep }
      else if cmd=="rebuild" { job = .rebuild }
      let (u,q,m)=job.run(h.raw)
      result["quota"]=u?.quota; result["bytes"]=u?.bytes; result["over"]=u?.overQuota
      result["pending"]=q?.pending; result["message"]=m
    default: fatalError()
    }
    drain()
    result["error"]=error+sourceError+store.localIndexMessage
    result["done"]=done
    result["rows"]=rows.map{$0.id}
    result["texts"]=rows.compactMap{$0.body.text}
    result["subjects"]=subjects.map{$0.id}
    result["hits"]=hits.map{$0.id}
    result["hybrid"]=hybridSearch
    result["cursor"]=searchCursor
    result["document"]=document?.body.text
    result["edges"]=related.map{$0.id}
    result["learning"]=learningEnabled
    result["enabled"]=store.localIndexSettings?.enabled
    result["paused"]=store.localIndexQueue?.paused
    result["port"]=store.localIndexSettings?.port
    return result
  }
}

@main struct Main {
  static func main() throws {
    let d=try JSONSerialization.jsonObject(with:FileHandle.standardInput.readDataToEndOfFile()) as! [String:String]
    var v=Screen()
    if let value=d["node"] { v.node=try JSONDecoder().decode(KnowledgeNode.self,from:Data(value.utf8)) }
    if let sha=d["sha"] { v.selection=MemorySelection(chat:"chat",sequence:0,sourceHash:sha) }
    v.text=d["text"] ?? ""; v.id=d["id"] ?? ""; v.query=d["query"] ?? ""
    v.mode=d["mode"] ?? ""; v.project=d["project"] ?? ""; v.scopeID=v.project
    if !v.project.isEmpty { v.scope="project" }
    v.independent=d["keep"]=="yes"; v.expires=d["expire"]=="yes"; v.subject=d["subject"] ?? "local"
    v.port=d["port"] ?? ""; v.dimensions=d["dimensions"] ?? "2"
    let r=v.run(d["cmd"]!,d["arg"] ?? "")
    print(String(decoding:try JSONSerialization.data(withJSONObject:r,options:.sortedKeys),as:UTF8.self))
  }
}
