// 与原宿主放在同一临时文件内，只手动推进主线程 tick，不启动事件循环或 GUI。
struct WorkspaceReply<T:Decodable>: Decodable { let ok: Bool; let data: T? }
struct ModelProfile: Decodable {
  var id, name, model: String
  var providerID, systemPrompt, endpoint, credentialID: String?
  var hasContextBudgetConflict: Bool { false }
}
struct ProviderProfile: Decodable {
  var id, name: String
  var routeID, endpoint, credentialID: String?
}
struct ProjectRecord: Decodable {
  var id, name, path, policy, instructions: String
  var available: Bool
  var revision: Int
}
struct CatalogFixture: Decodable {
  let providers: [ProviderProfile]
  let models: [ModelProfile]
  let projects: [ProjectRecord]
}
struct ChatFixture { var id="created", active=false, unsupportedCheckpoint=false }
struct AlertFixture { func cancel() {} }
struct NativeStoreReference { let raw = OpaquePointer(bitPattern: 1)! }
@MainActor final class WorkspaceStore {
  var directory = URL(fileURLWithPath:FileManager.default.currentDirectoryPath)
  var identityEpoch: Int64 = 1, configRevision: Int64 = 1
  var handle: NativeStoreReference? = NativeStoreReference(), pendingIdentitySwitch: Int?
  var configurationReady=true, workspaceTransitioning=false, terminating=false
  var configSaving=false, switchingModel=false, projectSaving=false, busy=false
  var messagesLoading=false, creatingChat=false, checkingConnection=false
  var attachmentInteraction=false, agentQueueRunning=false
  var runMCPTaskID:String?, mcpReviewAlert: AlertFixture?, selected:String?, messageReadError:String?, mediaCallID:String?
  var selectedChat:ChatFixture?, currentProject:ProjectRecord?, error:String?, inboundMCP:NativeMCPHost?
  var chats = [ChatFixture()], profileID="m0", defaultProfileID="m0"
  var providers:[ProviderProfile], profiles:[ModelProfile], projects:[ProjectRecord]
  var runs=0, stopped=0, created=0
  var lastRun:NativeMCPRun?
  init(_ data:CatalogFixture) {
    providers=data.providers; profiles=data.models; projects=data.projects
  }
  func stop(){ stopped+=1 }
  func selectChat(from:String?,to:String){}
  func newChat(workspace:String,modelOverride:String,fromExternalTask:Bool,completion:(String?)->Void){
    precondition(modelOverride=="m0" && fromExternalTask)
    created+=1;selected="created";completion("created")
  }
  func run(input:String?,remote:NativeMCPRun){
    runs+=1;busy=true;runMCPTaskID=remote.task;lastRun=remote
  }
}
extension NativeMCPHost {
  static func exercise(_ mode:String,_ store:WorkspaceStore) throws {
    guard let host=NativeMCPHost(store) else { fatalError() }
    defer { host.close() }
    func text()->String { String(cString:probe_wire()) }
    precondition(probe.last_mcp == (CommandLine.arguments.contains("--mcp-server") ? 1 : 0))
    if mode=="rows" {
      host.tick()
      try Data(text().utf8).write(to:URL(fileURLWithPath:"swift.json"))
      let start=DispatchTime.now().uptimeNanoseconds
      for _ in 0..<50 { host.tick() }
      print("swift rows published=\(probe.published) takes=\(probe.takes) us50=\((DispatchTime.now().uptimeNanoseconds-start)/1000)")
      precondition(probe.ready==1 && probe.published==1 && probe.takes==51)
    } else if mode=="failure" {
      host.tick()
      let taken=probe.takes
      store.profiles[0].model="changed";store.configRevision+=1
      probe.fail=1;probe.queue=1;host.tick()
      print("swift reject takes=\(probe.takes-taken) created=\(store.created) pending=\(probe.queue)")
      precondition(probe.takes==taken && probe.queue==1 && store.created==0)
      probe.fail=0;host.tick();host.tick()
      precondition(probe.ready==1 && store.runs==1 && probe.binds==1 && text().contains("changed"))
      store.configRevision+=1;probe.fail=1;probe.cancel=1;host.tick()
      precondition(store.stopped==1 && store.runs==1)
      store.lastRun?.finish(["status":"cancelled"],secret:"")
      store.busy=false;host.tick()
      precondition(probe.cancelled==1 && probe.finishes==1)
    } else if mode=="repeated" {
      host.tick()
      let taken=probe.takes, writes=probe.published
      store.configRevision+=1
      probe.fail=1
      for _ in 0..<14 { host.tick() }
      print("swift failed catalog attempts=\(probe.published-writes) takes=\(probe.takes-taken)")
      guard probe.ready==0 && probe.takes==taken && probe.published-writes==2 else { return }
      // 退避期间更新配置立即复查，计时到期后即使版本没变也应再次尝试。
      store.profiles[0].name="new-version";store.configRevision+=1
      host.tick();host.tick();host.tick()
      precondition(probe.published-writes==4 && probe.takes==taken)
      probe.fail=0;host.tick()
      precondition(probe.ready==0 && probe.takes==taken)
      Thread.sleep(forTimeInterval:2.1);host.tick()
      precondition(probe.ready==1 && probe.takes==taken+1 && text().contains("new-version"))
    } else if mode=="refresh" {
      host.tick()
      let taken=probe.takes
      store.configurationReady=false;host.tick();precondition(probe.ready==0 && probe.takes==taken)
      store.configurationReady=true;host.tick();precondition(probe.ready==1 && probe.takes==taken+1)
      store.projects[0].available=false;host.tick();precondition(text().contains("\"available\":false"))
      store.projects[0].name="updated-project";host.tick();precondition(text().contains("updated-project"))
      store.switchingModel=true;let before=probe.takes;host.tick()
      precondition(probe.ready==0 && probe.takes==before)
      store.switchingModel=false;host.tick();precondition(probe.ready==1)
      host.close();store.identityEpoch+=1;store.profiles[0].name="next-owner"
      guard let next=NativeMCPHost(store) else { fatalError() }
      next.tick();precondition(text().contains("next-owner"));next.close()
    } else if mode=="pending" || mode=="cancel" || mode=="changed" {
      probe.queue=1;host.tick()
      precondition(store.created==1 && probe.binds==0)
      store.profiles[0].model="other";store.configRevision+=1
      probe.fail=mode=="changed" ? 0:1
      probe.cancel=mode=="cancel" ? 1:0
      host.tick()
      precondition(probe.binds==0 && store.runs==0)
      if mode=="cancel" { precondition(probe.cancelled==1) }
      probe.fail=0;host.tick();host.tick()
      precondition(probe.finishes==1 && probe.binds==0 && store.runs==0)
    } else { fatalError() }
    print("PASS swift \(mode)")
  }
}
@main struct TestCatalog {
  @MainActor static func main() throws {
    setbuf(stdout,nil)
    let bytes=try Data(contentsOf:URL(fileURLWithPath:CommandLine.arguments[1]))
    let data=try JSONDecoder().decode(CatalogFixture.self,from:bytes)
    let store=WorkspaceStore(data)
    try withExtendedLifetime(store) { try NativeMCPHost.exercise(CommandLine.arguments[2],store) }
  }
}
