import Foundation
import CDesktop
import Darwin
MainActor.assumeIsolated {
let root = URL(fileURLWithPath: CommandLine.arguments[1],isDirectory:true)
defer { _ = rmdir("/tmp/q22chat-\(getpid())-\(geteuid())") }
let catalog = dc_identity_open(root.path)!
defer { dc_identity_close(catalog) }
let store = WorkspaceStore(root)
let owner = store.handle!.raw
precondition(dc_bind_identity(owner,"local") != 0)
for chat in ["a","b"] { precondition(dc_add_chat(owner,chat,chat,"") != 0) }
let fd = open(root.path,O_DIRECTORY | O_RDONLY)
defer { close(fd) }
func inbox(_ request:[String:String]) -> [String:Any]? {
  let wire = String(decoding:try! JSONSerialization.data(withJSONObject:request),as:UTF8.self)
  let raw = dc_desktop_command_inbox(owner,fd,wire)!
  defer { dc_free(raw) }
  let reply = try! JSONSerialization.jsonObject(with:Data(bytes:raw,count:strlen(raw))) as! [String:Any]
  return reply["ok"] as? Bool == true ? reply["data"] as? [String:Any] : nil
}
@MainActor func settle() {
  for _ in 0..<3 {
    store.draftQueue.sync {}
    RunLoop.main.run(until: Date().addingTimeInterval(0.02))
  }
}
let uuid = UUID().uuidString.lowercased()
let post = ["op":"queue.post","id":uuid,"chat":"a","text":"before"]
let receipt = inbox(post)!["receipt"] as! String
precondition(inbox(post)?["receipt"] as? String == receipt)
store.readFollowups("a"); settle()
let first = store.selectedFollowupQueue!.items[0]
precondition(store.selectedFollowupQueue!.count == 1 && first.text == "before")
let edit = ["op":"queue.edit","chat":"a","id":uuid,"receipt":receipt,"version":first.version!,"text":"after"]
precondition(inbox(edit) != nil)
store.withdrawFollowup(first,chat:"a"); settle()
store.readFollowups("a"); settle()
guard store.selectedFollowupQueue?.items.first?.text == "after" else {
  print("FAIL stale Mac withdrawal removed Command revision, pending =",store.selectedFollowupQueue?.count ?? -1)
  exit(1)
}
print("PASS duplicate UUID once, Mac stale withdrawal keeps revised message")
let revised = store.selectedFollowupQueue!.items[0]
store.selected = "b"
store.withdrawFollowup(revised,chat:"a")
store.enqueueFollowup("a")
store.readFollowups("b"); settle()
precondition(store.selectedFollowupQueue?.count == 0 && store.followupQueue(for:"a")?.count == 1)
store.selected = "a"
store.error = ""
store.withdrawFollowup(revised,chat:"a"); settle()
precondition(store.selectedFollowupQueue?.count == 0 && store.error.isEmpty)
store.draft = "one"
store.enqueueFollowup("a")
store.enqueueFollowup("a")
store.selected = "b"; store.draft = "b-draft"
settle()
precondition(store.followupQueue(for:"a")?.count == 1 && store.draft == "b-draft")
store.selected = "a"
store.followupQueues = [:]
store.readFollowups("a"); settle()
precondition(store.selectedFollowupQueue?.items.first?.text == "one")
print("PASS exact withdrawal, double submission, switch during enqueue, restored queue")
typealias Read = CommandRequestRead
let rawIdentity = dc_identity_snapshot(root.path)!
let selected = (try! JSONSerialization.jsonObject(with:Data(bytes:rawIdentity,count:strlen(rawIdentity))) as! [String:Any])["data"] as! [[String:Any]]
dc_free(rawIdentity)
let scope = Read.Scope(root:root,directory:root,identity:"local",epoch:selected[0]["epoch"] as! Int64)
precondition(scope.isCurrent())
func startHost() -> OpaquePointer {
  let s = ("q22chat-" + String(getpid())).withCString { ns in
    "Tasks".withCString { journal in
      var opt = dc_native_service_options_v1(journal_name:journal,runtime_namespace:ns,enable_mcp:0,enable_command:1)
      return dc_native_service_open_with_options(root.path,&opt)!
    }
  }
  precondition(dc_native_service_set_inbox(s,owner,dc_desktop_command_inbox) != 0)
  precondition(dc_native_service_catalog(s,#"{"providers":[{"id":"p","routeID":"r","name":"p"}],"models":[{"id":"m","name":"m","providerID":"p","model":"wire"}],"projects":[]}"#,1) != 0)
  return s
}
var service = startHost()
func command(_ arguments:[String], body:String? = nil, code:Int32 = 0) -> [String:Any] {
  let child = Process(), output = Pipe(), input = Pipe()
  child.executableURL = URL(fileURLWithPath:CommandLine.arguments[2])
  child.arguments = ["--desktop-data",root.path,"--json","--identity","local"] + arguments
  child.standardOutput = output
  child.standardInput = input
  try! child.run()
  if let body { input.fileHandleForWriting.write(Data(body.utf8)) }
  input.fileHandleForWriting.closeFile()
  let bytes = output.fileHandleForReading.readDataToEndOfFile()
  child.waitUntilExit()
  precondition(child.terminationStatus == code)
  return try! JSONSerialization.jsonObject(with:bytes) as! [String:Any]
}
let run = String(repeating:"a",count:64)
fixture_input(owner,run)
precondition(command(["queue-live","b"])["run"] as? String == run)
let lineID = UUID().uuidString.lowercased()
let insert = ["--stdin","queue-insert","b",lineID]
_ = command(insert + [String(repeating:"0",count:64)],body:"wrong",code:1)
let ticket = command(insert + [run],body:"online")
precondition(ticket["insertRequested"] as? Bool == true)
precondition(command(insert + [run],body:"online")["receipt"] as? String == ticket["receipt"] as? String)
fixture_input(owner,nil)
_ = command(["--stdin","queue-insert","b",UUID().uuidString.lowercased(),run],body:"late",code:1)
store.readFollowups("b"); settle()
precondition(store.followupQueue(for:"b")?.count == 1 && store.followupQueue(for:"b")?.head?.text == "online")
precondition(store.selectedFollowupQueue?.head?.text == "one")
print("PASS CLI live insertion, stale and retired run refused, exact retry, Mac sees one pending row in B")
func start(_ key:String,_ prompt:String) -> Read {
  let sock = dc_local_connect(root.appendingPathComponent("command-server.json").path,"dunlin.command.local.v1",1000,nil)
  precondition(sock >= 0)
  defer { close(sock) }
  let body:[String:Any] = ["jsonrpc":"2.0","id":1,"method":"dunlin/command/start",
    "params":["request_id":key,"provider":"r","model":"wire","tools":"none","prompt":prompt]]
  let wire = try! JSONSerialization.data(withJSONObject:body)
  let raw = dc_local_request(sock,String(decoding:wire,as:UTF8.self),wire.count,2000,nil)!
  defer { dc_free(raw) }
  return Read.decode(Data(bytes:raw,count:strlen(raw)))
}
func take(_ operation:String,_ id:String) {
  let work = dc_native_service_take(service)!
  defer { dc_free(work) }
  let obj = try! JSONSerialization.jsonObject(with:Data(bytes:work,count:strlen(work))) as! [String:Any]
  precondition(obj["operation"] as? String == operation && obj["id"] as? String == id)
  precondition(dc_native_service_take(service) == nil)
  precondition(dc_native_service_bind(service,id,"a","m","") != 0)
}
@MainActor func checkWait(_ start:Read, active:Bool, timeout:Duration, expected:Read.WaitEnd) {
  var outcome:Read.WaitEnd?
  var latest:Read?
  Task { @MainActor in
    outcome = await start.wait(scope:scope,timeout:timeout,active:{active}) { latest = $0 }
  }
  let limit = Date().addingTimeInterval(5)
  while outcome == nil && Date() < limit { RunLoop.main.run(until:Date().addingTimeInterval(0.02)) }
  precondition(outcome == expected)
  if expected == .stopped { precondition(latest == nil) }
  if expected == .settled { precondition(latest != nil && latest?.pending == false) }
}
let cliStarted = command(["start","r","wire","first","private"])["data"] as! [String:Any]
let initial = start("first","private")
guard case let .found(task,.queued,_,_,_) = initial else { fatalError("start") }
precondition(cliStarted["id"] as? String == task)
precondition(initial.pending && start("first","private") == initial && start("first","other") == .unavailable)
precondition(Read.read("first",scope:scope) == initial)
checkWait(initial,active:false,timeout:.seconds(1),expected:.stopped)
checkWait(initial,active:true,timeout:.milliseconds(200),expected:.timeout)
precondition(Read.read("first",scope:scope) == initial)
take("start",task)
precondition(initial.change(.cancel,request:"first",scope:scope) == .unavailable)
precondition(dc_native_service_progress(service,task,"waiting_credential") != 0)
precondition(initial.status(scope:scope).pending)
precondition(dc_native_service_progress(service,task,"waiting_approval") != 0)
checkWait(initial,active:true,timeout:.seconds(4),expected:.settled)
print("PASS stop waiting, timeout without cancellation, approval stops polling")
let approval = initial.status(scope:scope)
precondition(!approval.pending && !approval.canContinue && approval.canCancel)
precondition(dc_native_service_finish(service,task,"waiting_budget","",0,0) != 0)
let cliPause = command(["wait",task,"2"])["data"] as! [String:Any]
precondition(cliPause["state"] as? String == "waiting_budget")
let paused = initial.status(scope:scope)
precondition(paused.canContinue && !paused.pending && paused.page(at:0,scope:scope) == nil)
dc_native_service_close(service)
precondition(Read.read("first",scope:scope) == .unavailable)
service = startHost()
precondition(Read.read("first",scope:scope) == paused)
precondition(paused.change(.resume("bad"),request:"other",scope:scope) == .unavailable)
let resumed = paused.change(.resume("segment_2"),request:"first",scope:scope)
precondition(resumed.pending && Read.read("segment_2",scope:scope) == resumed)
precondition(paused.change(.resume("segment_3"),request:"first",scope:scope) == .unavailable)
precondition(Read.read("segment_3",scope:scope) == .missing)
let alias = command(["request","segment_2"])["data"] as! [String:Any]
precondition(alias["id"] as? String == task)
let duplicate = command(["continue",task,"segment_2"])["data"] as! [String:Any]
precondition(duplicate["id"] as? String == task)
take("continue",task)
let body = String(repeating:"a",count:4095) + "🪶" + String(repeating:"文",count:6000)
precondition(dc_native_service_finish(service,task,"completed",body,body.utf8.count,1) != 0)
let finished = Read.read("first",scope:scope)
precondition(finished.terminal && !finished.canCancel && !finished.canContinue)
precondition(finished.page(at:4096,scope:scope) == nil)
var text = "", pages = 0
while text.utf8.count < body.utf8.count {
  let slice = finished.page(at:text.utf8.count,scope:scope)!
  precondition(slice.total == body.utf8.count && slice.redacted && !slice.truncated)
  text += slice.text; pages += 1
  precondition(slice.next == text.utf8.count)
}
let cliPage = command(["status",task,"4095","4"])["data"] as! [String:Any]
precondition(cliPage["text"] as? String == "🪶" && cliPage["next_offset"] as? Int == 4099)
precondition(text == body && pages > 4 && dc_native_service_take(service) == nil)
print("PASS real Command socket, duplicate/conflict, credential/approval, budget restart and explicit continuation once, UTF8 pages",pages)
let queued = start("withdraw","stop")
let stopped = queued.change(.cancel,request:"withdraw",scope:scope)
guard case .found(_, .cancelled,true,false,false) = stopped else { fatalError("cancel") }
precondition(dc_native_service_take(service) == nil)
let cliCancel = command(["request","withdraw"])["data"] as! [String:Any]
precondition(cliCancel["state"] as? String == "cancelled")
let running = start("live","stop")
guard case let .found(live,_,_,_,_) = running else { fatalError("live") }
take("start",live)
let current = running.status(scope:scope)
let other = Read.Scope(root:root,directory:root,identity:"local",epoch:scope.epoch+1)
precondition(current.change(.cancel,request:"live",scope:other) == .unavailable)
precondition(dc_native_service_cancelled(service,live) == 0)
let requested = current.change(.cancel,request:"live",scope:scope)
precondition(requested.pending && !requested.canCancel && dc_native_service_cancelled(service,live) != 0)
precondition(dc_native_service_finish(service,live,"cancelled","",0,0) != 0)
let cancelled = requested.status(scope:scope)
guard case .found(_, .cancelled,true,_,true) = cancelled else { fatalError("recovery") }
precondition(!cancelled.canContinue)
let interrupted = start("interrupted","stop")
guard case let .found(broken,_,_,_,_) = interrupted else { fatalError("interrupted") }
take("start",broken)
dc_native_service_close(service)
service = startHost()
let recovered = Read.read("interrupted",scope:scope)
guard case .found(_, .interrupted,_,_,true) = recovered else { fatalError("interrupted recovery") }
precondition(!recovered.canContinue && !recovered.canCancel)
precondition(recovered.change(.resume("never"),request:"interrupted",scope:scope) == .unavailable)
precondition(dc_native_service_take(service) == nil && Read.read("never",scope:scope) == .missing)
let lock = root.appendingPathComponent("guest.locked")
try! Data().write(to:lock)
precondition(finished.page(at:0,scope:scope) == nil && recovered.status(scope:scope) == .unavailable)
try! FileManager.default.removeItem(at:lock)
dc_native_service_close(service)
store.handle = nil
store.handle = Handle(root.path)
store.followupQueues = [:]
store.readFollowups("a"); store.readFollowups("b"); settle()
precondition(store.selectedFollowupQueue?.head?.text == "one" && store.followupQueue(for:"b")?.head?.text == "online")
print("PASS interrupted task never replayed, guest blocks page/status, queue restored after store reopen")
print("PASS queued and live cancel, wrong epoch denied, recovery never resumes")
print("PASS CLI start / wait / request / duplicate continue / status cross-checked with Mac")
}
