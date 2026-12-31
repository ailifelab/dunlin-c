import Foundation
// GOAL
// SCHEDULE
struct WorkspaceReply<T:Decodable>: Decodable {
  let ok: Bool
  let error: String?
  let data: T?
}
struct GoalContinuation { let id:String; let revision:Int64 }
final class WorkspaceStore {
  let selected:String?, identityEpoch:Int64 = 1, selectedChatBusy=false, followupsAwaitRecovery=false
  let pendingIdentitySwitch:String? = nil
  var wake: GoalContinuation?
  let db: OpaquePointer
  var last: Data?
  init(_ root:String,_ chat:String) {
    selected = chat
    db = dc_open(root)!
    precondition(dc_bind_identity(db,"local") != 0)
  }
  deinit { dc_close(db) }
  func isChatRunning(_ chat:String)->Bool { false }
  func cancelGoalWake(chat:String){ wake = nil }
  func scheduleGoal(_ g:GoalContinuation,chat:String,epoch:Int64){ wake = g }
  func call(_ body:[String:Any])->Data {
    let json = try! JSONSerialization.data(withJSONObject:body,options:.sortedKeys)
    let raw = dc_workspace_request(db,String(decoding:json,as:UTF8.self))!
    defer { dc_free(raw) }
    let data = Data(bytes:raw,count:strlen(raw))
    last = data
    return data
  }
  func workspaceRequest<T>(_ body:[String:Any],as:T.Type, completion:(WorkspaceReply<T>)->Void) {
    completion(try! JSONDecoder().decode(WorkspaceReply<T>.self, from:call(body)))
  }
}
private final class Panel {
  let store:WorkspaceStore, chat:String, epoch:Int64 = 1
  var loading=false, readFailed=false, reviewingConflict=false
  var goal:ChatGoal?, editing:ChatGoal?, message:String?, objective="", roundLimit=""
  init(_ s:WorkspaceStore){ store=s;chat=s.selected! }
  func dismiss(){}
  func finishEdit(){ editing=nil }
  func refresh(){}
  func didCreate(_ g:ChatGoal){goal=g}
// EDIT
// SAVE
  func apply(_ action:String,_ arg:[String:Any]) {
    if action=="create" || action=="edit" {
      objective=arg["objective"] as! String
      roundLimit=arg["limit"] as! String
      if action=="create" { create() } else { editing=goal;saveEdit() }
    } else if action=="pause" || action=="resume" {
      store.changeGoal(goal!,chat:chat,resume:action=="resume"){ precondition($0.ok) }
      precondition((store.wake != nil) == (action=="resume"))
    } else {
      let review=GoalReview(action:ManualGoalAction(rawValue:action)!,original:goal!,model:"fixture",configuration:1)
      precondition(review.matches(goal!))
      if let req=review.mutation(chat:chat,reason:arg["reason"] as? String ?? "") {
        store.workspaceRequest(req,as:GoalReview.Receipt.self){ reply in
          if reply.ok { precondition(review.accepted(reply.data!)) }
        }
      }
    }
  }
}
private final class Schedule {
  let store:WorkspaceStore,chat:String
  var cancellation:ChatSchedule?, error:String?, editing=false, draft=ScheduleDraft()
  init(_ s:WorkspaceStore){store=s;chat=s.selected!}
  func scheduleError(_ e:String)->String {e}
  func change(_ req:[String:Any]) { _=store.call(req) }
// CHANGE
  func apply(_ action:String,_ row:ChatSchedule?,_ arg:[String:Any]){
    if action=="delete" { cancel(row!);return }
    if action=="pause" || action=="enable" { toggle(row!,enable:action=="enable");return }
    beginEditing(row)
    draft.title=arg["title"] as! String
    draft.prompt="Owned original chat"
    draft.kind=ScheduleKind(rawValue:action)!
    draft.seconds=arg["seconds"] as? String ?? "60"
    draft.weekdayMask=65
    draft.timeZone=arg["zone"] as? String ?? "UTC"
    draft.date=arg["date"] as? String ?? "2035-11-04"
    draft.time=arg["time"] as? String ?? "01:30:00.125"
    save()
  }
}
@main struct Driver {
  static func main() throws {
    let args=CommandLine.arguments
    let root=args[1],chat=args[2],mode=args[3],action=args[4]
    let arg=try JSONSerialization.jsonObject(with:FileHandle.standardInput.readDataToEndOfFile()) as! [String:Any]
    let decoder=JSONDecoder()
    func decode<T:Decodable>(_ type:T.Type,_ item:Any?) throws -> T? {
      guard let item else {return nil}
      return try decoder.decode(type,from:JSONSerialization.data(withJSONObject:item))
    }
    if mode=="list" {
      let section=ScheduleSection(rawValue:action)!
      let req=section.request(chat:chat,cursor:try decode(ScheduleCursor.self,arg["next"]))
      let json=try JSONSerialization.data(withJSONObject:req)
      let raw=dc_read_identity_view(root,"local",String(decoding:json,as:UTF8.self))!
      defer {dc_free(raw)}
      let data=Data(bytes:raw,count:strlen(raw))
      if section == .history {
        let page=try decoder.decode(WorkspaceReply<SchedulePage<ScheduleReceipt>>.self,from:data)
        if let rows=page.data?.items { precondition(Set(rows.map(\.key)).count==rows.count) }
      } else { _=try decoder.decode(WorkspaceReply<SchedulePage<ChatSchedule>>.self,from:data) }
      FileHandle.standardOutput.write(data)
      return
    }
    let store=WorkspaceStore(root,chat)
    if mode=="goal" {
      let panel=Panel(store)
      panel.goal=try decode(ChatGoal.self,arg["row"])
      panel.apply(action,arg)
      if let port=arg["port"] as? Int,let wake=store.wake {
        let cfg:[String:Any]=["base_url":"http://127.0.0.1:\(port)/v1","model":"owned","protocol":"chat","stream":false,"desktop_tools":"ask"]
        let wire=String(decoding:try JSONSerialization.data(withJSONObject:cfg),as:UTF8.self)
        let worker=dc_open_chat_worker(store.db,chat)!
        defer { dc_close(worker) }
        let reply=dc_chat_worker_continue_goal_with_live_permissions(worker,chat,wire,wake.id,wake.revision,nil,"",nil,nil)!
        defer {dc_free(reply)}
        precondition(dc_chat_worker_handoff_goal(store.db,worker) != 0)
        FileHandle.standardOutput.write(Data(bytes:reply,count:strlen(reply)))
        return
      }
    } else {
      Schedule(store).apply(action,try decode(ChatSchedule.self,arg["row"]),arg)
    }
    FileHandle.standardOutput.write(store.last ?? Data(#"{"ok":false,"error":"no_submission"}"#.utf8))
  }
}
