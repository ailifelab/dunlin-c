private final class Trial {
 let s:WorkspaceStore
 let panel:Panel
 var tree:Tree?
 var progress:Progress?
 var history:History?
 var prior:AgentSharedMessage?
 init(_ path:String,_ owner:OpaquePointer,_ epoch:Int64){
  borrowedOwner=owner
  s=WorkspaceStore(path,owner)
  s.identityEpoch=epoch
  panel=Panel(store:s)
 }
 func run(_ v:[String:String])->Bool{
  let op=v["op"]!, id=v["id"] ?? "", project=v["project"] ?? "project"
  func spin(_ seconds:Double){
    RunLoop.main.run(until:Date(timeIntervalSinceNow:seconds))
  }
  func wait(_ done:()->Bool)->Bool{
    let stop=Date(timeIntervalSinceNow:8)
    while !done() && Date()<stop {spin(0.01)}
    if !done(){print("超时",op,s.agentError,panel.deliveryStatus);return false}
    return true
  }
  func getJob()->AgentJob?{
    s.agentJobs=[]
    s.reloadAgentJobs()
    guard wait({!s.agentJobs.isEmpty}) else{return nil}
    return s.agentJobs.first{$0.id==id}
  }
  func refresh()->Bool {
    panel.project=project
    panel.sharedMessages=[]
    panel.refresh()
    return wait{panel.messageRequestID==nil}
  }
  s.agentError=""
  switch op {
  case "create":
    var ok:Bool?
    s.configRevision=Int64(v["revision"] ?? "1")!
    s.createAgent(project:project,model:"m",task:v["task"]!,parent:v["parent"] ?? "",chat:v["chat"] ?? "",forkChat:v["fork"],liveFork:v["live"]=="1"){ok=$0}
    guard wait({ok != nil}) else{return false}
    print("create",v["task"]!,ok!,s.agentError)
    s.configRevision=1
    return ok! == (v["reject"]==nil)
  case "continue":
    guard let job=getJob() else{return false}
    var queued:AgentJob?
    s.continueAgent(job,task:v["task"]!){queued=$0}
    if v["reject"] != nil {spin(0.12);return queued==nil && !s.agentLoading}
    return wait{queued != nil} && queued?.chat==job.chat && queued?.state=="queued"
  case "cancel":
    guard let job=getJob() else{return false}
    s.cancelAgent(job)
    return wait{s.agentJobs.contains{$0.id==id && $0.state=="cancelled"}}
  case "run":
    guard let job=getJob() else{return false}
    s.runAgent(job,explicit:true)
    if v["reject"] != nil {return !s.busy && !s.agentError.isEmpty}
    guard s.agentWorkers[id] != nil else{return false}
    if v["hold"] != nil {spin(0.15);return true}
    return wait{s.agentWorkers.isEmpty && !s.busy}
  case "queue":
    s.startAgentQueue(project:project)
    return wait{!s.busy && !s.agentQueueRunning && s.agentWorkers.isEmpty}
  case "interrupt":
    guard let job=getJob(),job.canInterrupt else{return false}
    s.interruptAgent(job)
    return wait{s.agentWorkers.isEmpty && !s.busy}
  case "dispatch":
    s.startNativePluginJobs()
    return wait{!s.nativeAgentReading && s.agentWorkers.isEmpty && !s.busy}
  case "list":
    s.agentJobs=[]
    s.reloadAgentJobs()
    guard wait({s.agentHasOlderJobs && s.agentJobs.count==100}) else{return false}
    s.reloadAgentJobs(before:s.agentJobs.last!.sequence)
    return wait{!s.agentHasOlderJobs} && Set(s.agentJobs.map{$0.id}).count==Int(v["count"]!)
  case "tree":
    let t=Tree(store:s,project:project,parent:v["parent"] ?? "")
    tree=t
    repeat {t.fetch();if !wait({!t.loading}) || !t.issue.isEmpty{return false}} while t.before != nil
    print("tree",project,t.rows.count)
    return t.loaded && t.rows.map{$0.id}.joined(separator:",")==v["ids"]
  case "join":
    panel.invitedChat=id;panel.deliveryStatus="";panel.inviting=true
    panel.join()
    if v["reject"] != nil{return wait{!panel.deliveryStatus.isEmpty} && panel.inviting}
    return wait{!panel.inviting && panel.members.contains{$0.id==id}}
  case "choices":
    guard let raw=s.handle?.raw,let chats=s.decode(dc_chats(raw),as:[Chat].self) else{return false}
    s.chats=chats
    panel.project=project
    panel.members=[]
    panel.refresh()
    spin(0.2)
    print("chats",chats.map{$0.id}.sorted(),"choices",panel.choices())
    return panel.choices().joined(separator:",")==v["ids"]
  case "members":
    panel.project=project;panel.members=[];panel.refresh()
    spin(0.2)
    return panel.members.map{$0.id}.sorted().joined(separator:",")==v["ids"]
  case "mail":
    guard refresh() else{return false}
    if let text=v["text"] {guard panel.sharedMessages.first?.text==text else{return false}}
    if let state=v["state"] {guard panel.sharedMessages.first?.state==state else{return false}}
    prior=panel.sharedMessages.first
    return panel.sharedMessages.count==Int(v["count"]!)
  case "older":
    guard panel.olderMessageCursor != nil else{return false}
    panel.more()
    return wait{panel.messageRequestID==nil} && panel.olderMessageCursor==nil &&
      panel.sharedMessages.map{String($0.id)}.joined(separator:",")==v["ids"]
  case "send":
    panel.project=project;panel.sender=v["sender"] ?? "sender";panel.receiver="receiver"
    panel.deliveryStatus="";panel.message=v["text"]!;panel.mailTarget=v["target"]!
    panel.send()
    guard wait({!panel.mailSending && panel.messageRequestID==nil}) else{return false}
    print("send",panel.mailTarget,panel.deliveryStatus)
    if v["reject"] != nil {return !panel.message.isEmpty && !panel.deliveryStatus.isEmpty}
    return panel.message.isEmpty && panel.sharedMessages.first?.text==v["text"] && panel.sharedMessages.first?.target==v["target"]
  case "edit":
    guard let item=v["old"] != nil ? prior : panel.sharedMessages.first else{return false}
    panel.deliveryStatus=""
    panel.change(item,v["text"])
    guard wait({!panel.deliveryStatus.isEmpty && panel.messageRequestID==nil}) else{return false}
    print("edit",panel.deliveryStatus)
    if v["reject"] != nil{return panel.deliveryStatus.contains("变化") || panel.deliveryStatus.contains("无法")}
    if let text=v["text"] {return panel.sharedMessages.first?.text==text}
    return panel.sharedMessages.first?.state=="discarded"
  case "progress":
    if v["more"]==nil {progress=Progress(store:s,project:project)}
    let sheet=progress!
    sheet.fetch()
    guard wait({!sheet.loading}) && !sheet.failed else{return false}
    print("progress",sheet.rows.count,sheet.snapshotThrough ?? 0)
    return sheet.rows.map{$0.chat}.joined(separator:",")==v["ids"]
  case "history":
    let h=History(store:s,chat:id)
    history=h;h.fetch()
    return wait{!h.loading} && !h.failed && h.rows.map{$0.kind}.joined(separator:",")==v["kinds"]
  case "helper":
    let msg=try! JSONDecoder().decode(NativeHelperControl.self,from:Data(v["json"]!.utf8))
    s.handleHelperControl(msg,allowRun:v["deny"]==nil)
    spin(0.16)
    if v["deny"] != nil || v["reject"] != nil{return s.helperWorkers.isEmpty}
    if v["hold"] != nil{return true}
    return wait{s.helperWorkers.isEmpty && !s.helperReading && !s.nativeAgentReading}
  case "drain":
    spin(0.1)
    return wait{s.helperWorkers.isEmpty && s.agentWorkers.isEmpty && !s.nativeAgentReading && !s.helperReading}
  default:return false
  }
 }
}
private var trial:Trial?
@_cdecl("q23team")
public func q23team(_ owner:OpaquePointer,_ path:UnsafePointer<CChar>,_ epoch:Int64,_ arg:UnsafePointer<CChar>)->Int32{
 precondition(Thread.isMainThread)
 let v=try! JSONDecoder().decode([String:String].self,from:Data(String(cString:arg).utf8))
 if trial==nil {trial=Trial(String(cString:path),owner,epoch)}
 let ok=trial!.run(v)
 if v["op"]=="drain" {trial=nil;borrowedOwner=nil}
 return ok ? 1:0
}
