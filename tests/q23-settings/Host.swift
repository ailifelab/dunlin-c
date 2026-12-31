import Foundation
import CDesktop
// TYPES

struct Native: @unchecked Sendable {
  let raw: OpaquePointer
}
struct Principal { let id: String }
// 宿主仅提供状态、队列和无界面回调。读写、身份检查和服务回执使用产品方法。
@MainActor final class WorkspaceStore {
  let directory: URL
  var handle: Native?
  let queue = DispatchQueue(label: "q23.settings.owner")
  var agentMailQueue: DispatchQueue { queue }
  var currentIdentity: Principal? = Principal(id:"local")
  var identityEpoch: Int64 = 1
  var busy=false, creatingChat=false, switchingModel=false, workspacePlanning=false, workspaceSaving=false
  var workspaceTransitioning=false, attachmentInteraction=false, configurationReady=true
  var deletingChats=false, projectSaving=false, projectContentEpoch=UUID(), projectReferenceRequestID=UUID()
  var projectEditorError="", error="", workspaceReviewError="", route="", fileDirectory="", query=""
  var workspaceReview:ChatWorkspaceReview?, selectedProject:String?, editingProject:ProjectRecord?
  var projects:[ProjectRecord]=[], projectFiles:[ProjectFile]=[], projectReferences:[ProjectReferenceState]=[]
  var selectedProjectReferences:[String:String]=[:], referencePreviews:[String:ProjectDocument]=[:]
  var openedDocument:ProjectDocument?, selectedChat:Chat?, selected:String?, messages:[String]=[]
  var currentProject:ProjectRecord? { projects.first { $0.id==selectedProject } }
  var profileID="", defaultProfileID="", theme="system", settingsSection="通用", showReasoning=false
  var generalPreferences=GeneralPreferences(), knowledgePreferences=KnowledgePreferences()
  var contextPreferences=ContextPreferences(), mediaPreferences=MediaPreferences()
  var drafts:[String:String]=[:], draft="", selectedChatBusy=false
  var profiles=[Principal(id:"m0"),Principal(id:"m2")]
  var reloads=0
  func reload() {
    reloads += 1
    if let h=handle { selectedChat=queue.sync { decode(dc_chats(h.raw),as:[Chat].self) }?.first{$0.id==selected} }
  }
  func refreshHistorySearchAfterMove() {}
  init(_ directory:URL, _ h:OpaquePointer) { self.directory=directory; handle=Native(raw:h) }
  var installedThemes:[InstalledTheme]=[]
  func refreshPresentations() {}
  func refreshPluginPages() {}
  func extensionRequest<T:Decodable>(_ body:[String:Any],as:T.Type,completion:(WorkspaceReply<T>)->Void){
    let raw=String(decoding:try! JSONSerialization.data(withJSONObject:body),as:UTF8.self)
    let result=queue.sync { decode(dc_extensions_call(handle!.raw,raw,nil),as:WorkspaceReply<T>.self)! }
    completion(result)
  }
  // STORE
  var deleted:[String]=[]
  func confirmedRemoval(_ current:ProjectRecord) {
    // DELETE
        self.deleted=removed.deletedChats
      }
  }
  func wait(_ label:String,_ ok:()->Bool) async {
    for _ in 0..<500 {
      if ok() { return }
      try! await Task.sleep(nanoseconds:10_000_000)
    }
    fatalError("等待超时 \(label) \(error) \(workspaceReviewError) \(projectEditorError)")
  }
  func project(_ id:String)->ProjectRecord { projects.first{$0.id==id}! }
  func run(_ phase:String) async {
    let parent=directory.deletingLastPathComponent()
    let lab=parent.appendingPathComponent("lab").path
    let other=parent.appendingPathComponent("independent").path
    reloadProjects()
    await wait("加载项目"){ !projects.isEmpty }
    selected="first"; reload()
    switch phase {
    case "keep","archive":
      precondition(!projects.contains{$0.id=="proj"})
      precondition(selectedChat?.project=="" && selectedChat?.workspaceAvailable==true)
      precondition(selectedChat?.archived==(phase=="archive"))
      selected="origin"; reload()
      precondition(selectedChat?.workspace==parent.appendingPathComponent("owned-work").path)
      route="chat"
      restoreChatMetadata("origin")
      await wait("读取草稿"){ drafts["origin"]=="private-draft" }
      print("A14 Swift 重开 CLI",phase,"原工作区、草稿保留，项目为空，归档",selectedChat!.archived)
    case "theme":
      restoreDesktopSettings()
      refreshThemes()
      precondition(installedThemes.count==1 && installedThemes[0].id==theme && installedThemes[0].scheme=="dark")
      precondition(generalPreferences.defaultPermissionMode=="agent")
      print("E12 Swift 读已安装的命令主题和默认权限",theme)
      theme="system"; generalPreferences.defaultPermissionMode="request"; saveSettings()
    case "select":
      selected="probe"; reload(); route="chat"; selectedProject="proj"
      let p=project("proj")
      readProjectDocument(p,path:"source.txt")
      await wait("只预览"){ openedDocument != nil }
      precondition(selectedProjectReferences.isEmpty)
      selectProjectReference(p,path:"source.txt",enabled:true)
      await wait("选择引用"){ selectedProjectReferences["source.txt"] != nil }
      let restart:String?=nil, remote:String?=nil, goal:String?=nil, scheduled:String?=nil, followup:String?=nil
      let isProject=selectedChat?.project=="proj"
      // REFERENCE
      precondition(explicitReferences.count==1)
      try! JSONEncoder().encode(explicitReferences).write(to:parent.appendingPathComponent("selection.json"))
      selectProjectReference(p,path:"source.txt",enabled:false)
      precondition(selectedProjectReferences.isEmpty)
      print("A13 仅预览无选择，手动选择后交给请求的引用",explicitReferences,"取消后为空")
    case "write":
      query="readOnly"
      precondition(project("proj").policy==query)
      print("A12 项目策略 readOnly，Swift 名称路径搜索命中",matches(project("proj")))
      query="命令"; precondition(matches(project("cmd")))
      query=parent.path; precondition(matches(project("cmd")))
      query="absent"; precondition(!matches(project("cmd")))
      var p=ProjectRecord(id:"lab",name:"图形项目",path:lab)
      saveProject(p)
      await wait("新建"){ !projectSaving && currentProject?.revision==1 }
      setExpanded(currentProject!,false)
      await wait("展开"){ !project("lab").expanded }
      await barrier()
      p=project("lab"); p.name="图形改名"; p.expanded=false
      saveProject(p)
      await wait("改名"){ !projectSaving && currentProject?.revision==2 }
      saveProject(p)
      await wait("拒绝旧修订"){ !projectSaving && !projectEditorError.isEmpty }
      precondition(project("lab").revision==2)
      print("A12 Swift 搜索 CLI 名称和路径、创建 lab、折叠、改名、拒绝旧修订",projectEditorError)
      p=project("lab"); p.instructions="合成项目说明"; p.model="m2"; p.policy="noTools"
      saveProject(p)
      await wait("保存策略"){ !projectSaving && currentProject?.revision==3 }
      pinContext(project("lab"),path:"note.txt")
      await wait("固定"){ currentProject?.revision==4 && projectReferences.first?.state=="current" }
      print("A13 Swift 保存 m2/noTools，固定 note.txt",projectReferences[0].currentSHA!)
      previewChatWorkspace(chat:"first",path:other)
      await wait("预览"){ !workspacePlanning }
      precondition(workspaceReview?.canApply==true)
      cancelChatWorkspaceReview()
      precondition(workspaceReview==nil && selectedChat!.workspace != other)
      previewChatWorkspace(chat:"first",path:other)
      await wait("再预览"){ !workspacePlanning }
      applyChatWorkspace(workspaceReview!)
      await wait("绑定"){ !workspaceSaving && selectedChat?.workspace==other }
      print("A15 Swift 预览取消无修改，确认独立绑定保留项目", selectedChat!.project)
      let r=Remote(store:self)
      await r.create()
      restoreDesktopSettings()
      precondition(theme=="dark" && generalPreferences.sendKey == .commandReturn && contextPreferences.summaryOutput==384)
      generalPreferences.turnTimeout = .tenMinutes
      generalPreferences.textSize = .large
      generalPreferences.sendKey = .returnKey
      generalPreferences.projectInboxAutoTurn=true
      generalPreferences.projectPTCOnly=true
      generalPreferences.notifyOnCompletion=true
      generalPreferences.suggestSkillDrafts=true
      theme="light"; showReasoning=true
      contextPreferences.threshold=0.63; contextPreferences.automatic=false; contextPreferences.strategy="recent"
      contextPreferences.summaryOutput=512; contextPreferences.retainTurns=5
      contextPreferences.shortenToolOutput=true; contextPreferences.omitHistoryImages=true
      knowledgePreferences.memory=true; knowledgePreferences.rag=true
      saveSettings()
      precondition(PreferenceSnapshot.general(generalPreferences,theme,showReasoning).read(in:directory)==[])
      precondition(PreferenceSnapshot.context(contextPreferences).read(in:directory)==[])
      print("E12 Swift restoreDesktopSettings 读取 CLI 暗色、⌘ Return、384，再 saveSettings 与两页核对一致")
      let web=Web(store:self)
      await web.change(enable:true)
    case "read":
      let p=project("lab")
      precondition(p.name=="CLI改名" && p.expanded && p.policy=="readOnly" && p.model=="m0")
      selectedProject="lab"
      reloadProjectReferences(p)
      await wait("文件变更"){ projectReferences.first?.state=="changed" }
      acknowledgeProjectReference(p,path:"note.txt")
      precondition(error.contains("预览"))
      error=""
      readProjectDocument(p,path:"note.txt")
      await wait("预览新版本"){ openedDocument?.text=="version two" }
      acknowledgeProjectReference(p,path:"note.txt")
      await wait("确认版本"){ currentProject?.revision==p.revision+1 && projectReferences.first?.state=="current" }
      print("A12/A13 Swift 重开 CLI 改名、展开、readOnly、m0，拒绝未预览更新，重新预览后确认",projectReferences[0].baselineSHA!)
      precondition(selectedChat?.project=="" && selectedChat?.workspace==other)
      clearChatWorkspace()
      await wait("清空预览"){ !workspacePlanning }
      applyChatWorkspace(workspaceReview!)
      await wait("清空完成"){ !workspaceSaving && selectedChat?.workspace=="" }
      print("A15 Swift 读 CLI 解绑项目仍保留目录，预览确认清空")
      let r=Remote(store:self)
      await r.reopen()
      restoreDesktopSettings()
      precondition(theme=="system" && generalPreferences.sendKey == .commandReturn && generalPreferences.turnTimeoutSeconds==nil && !showReasoning)
      print("E12 Swift 重开 CLI 系统主题、⌘ Return、不限时、关闭推理显示")
      let web=Web(store:self)
      await web.change(enable:false)
    case "move":
      precondition(selectedChat?.project=="lab")
      let n=reloads
      updateChat(selectedChat!,field:"project",value:"")
      await wait("解绑项目"){ reloads>n && selectedChat?.project=="" }
      precondition(selectedChat?.workspace==lab)
      updateChat(selectedChat!,field:"project",value:"lab")
      await wait("迁入"){ selectedChat?.project=="lab" }
      print("A15 Swift 读 CLI 迁入，解绑保留工作区后重新迁入")
      let p=project("lab")
      let moved=parent.appendingPathComponent("moved").path
      try! FileManager.default.moveItem(atPath:lab,toPath:moved)
      var next=p; next.path=moved
      saveProject(next,relink:true)
      await wait("物理重绑"){ !projectSaving && currentProject?.path==moved }
      precondition(selectedChat?.workspace==moved)
      print("A14 Swift 重绑物理移动目录，聊天同步迁移",currentProject!.revision)
    case "delete":
      let p=project("lab")
      route="chat"; selectedProject="lab"; selected="archived-lab"; reload()
      defaultProfileID="m2"; profileID=""
      restoreChatMetadata("archived-lab")
      await wait("采用项目模型"){ profileID=="m0" }
      print("A13 合成配置清单中默认 m2，CLI 设项目 m0，新聊天恢复模型",profileID)
      selected="first"; reload()
      precondition(p.path==lab && p.available && selectedChat?.workspace==lab)
      confirmedRemoval(p)
      await wait("删除"){ !deletingChats }
      precondition(Set(deleted)==["first","archived-lab"])
      print("A14 Swift 读取 CLI 重绑，产品确认后删除请求移除正常和归档聊天",deleted.sorted())
    default: fatalError()
    }
    await barrier()
    precondition(error.isEmpty)
  }
  func barrier() async {
    await withCheckedContinuation { done in queue.async { DispatchQueue.main.async { done.resume() } } }
  }
}
// 只替换视图状态容器，保留生产保存、移除和回读方法。
@propertyWrapper final class Cell<T> {
  var wrappedValue:T
  init(wrappedValue:T){ self.wrappedValue=wrappedValue }
}
@MainActor private struct Remote {
  let store:WorkspaceStore
  @Cell var working=false
  @Cell var issue=""
  @Cell var catalog=RemoteHostCatalog()
  @Cell var loadedEpoch:Int64?=nil
  @Cell var draft=RemoteHostDraft(epoch:1)
  @Cell var result:RegisteredRemoteHost?=nil
  func saved(_ v:RegisteredRemoteHost){ result=v; load(focus:v.name) }
  // REMOTE
  func create() async {
    draft.name="q23"; draft.host="127.0.0.1"; draft.user="fixture"
    draft.identity="/nonexistent/fixture/key"; draft.knownHosts="/nonexistent/fixture/known"
    precondition(draft.port=="22" && draft.saveRequest(for:2)==nil)
    draft.port="65536"; save()
    precondition(!issue.isEmpty && !working)
    draft.port="2222"; save()
    await store.wait("远程登记"){ !working && catalog.hosts.count==1 }
    precondition(catalog.hosts[0].port==2222)
    print("A16 Swift 拒绝旧身份和越界端口，保存回读 q23:2222",catalog.hosts[0].revision)
  }
  func reopen() async {
    load()
    await store.wait("重开登记"){ !working && catalog.hosts.count==1 }
    catalog.query="Q23"
    let v=catalog.visible.first!
    precondition(v.port==3333 && v.identity=="/nonexistent/fixture/key")
    var stale=v; stale.revision -= 1
    remove(stale)
    await store.wait("旧登记拒绝"){ !working }
    precondition(!issue.isEmpty && catalog.hosts.count==1)
    print("A16 旧版本删除被拒绝",issue)
    remove(v)
    await store.wait("移除登记"){ !working && catalog.hosts.isEmpty }
    print("A16 Swift 重开筛选 CLI 改为 3333 的登记，路径保留，按版本移除后为空")
  }
}
@MainActor private struct Web {
  let store:WorkspaceStore
  @Cell var working=false
  @Cell var settings:dc_web_search_settings?=nil
  @Cell var message=""
  @Cell var key=""
  @Cell var pendingUpdate:WebSearchUpdate?=nil
  @Cell var readID=UUID()
  // WEB
  func change(enable:Bool) async {
    refresh()
    await store.wait("网页搜索读取"){ settings != nil }
    precondition((settings!.enabled==0)==enable)
    let rev=settings!.revision
    update("bad\0key")
    precondition(message.contains("无效") && settings?.revision==rev)
    update(enable ? "SYNTHETIC-EXA-ONE" : nil)
    await store.wait("网页搜索保存"){ !working && settings?.revision==rev+1 }
    precondition((settings!.enabled != 0)==enable && settings!.pending_cleanup==0)
    print("E13 Swift 读取、拒绝 NUL、更新、回读",settings!.revision,settings!.enabled)
  }
}
@main struct Harness {
  @MainActor static func main() async {
    let root=CommandLine.arguments[1], phase=CommandLine.arguments[2]
    let cat=dc_identity_open(root)!
    let raw=dc_open(root)!
    precondition(dc_bind_identity(raw,"local") != 0)
    let s=WorkspaceStore(URL(fileURLWithPath:root),raw)
    // 仅接受确定的测试值或撤销，独立测试宿主不接触钥匙串。
    var vault=dc_web_search_vault(user:nil,load:nil,save:{ _,_,ref,secret in
      guard let ref, let path=ProcessInfo.processInfo.environment["Q23_SLOTS"] else { return 0 }
      let key=String(cString:ref)
      guard key.hasPrefix("exa:"), !key.contains("/") else { return 0 }
      let slot=URL(fileURLWithPath:path).appendingPathComponent(key)
      do {
        if let secret {
          guard String(cString:secret)=="SYNTHETIC-EXA-ONE" else { return 0 }
          try Data([49]).write(to:slot,options:.atomic)
        } else if FileManager.default.fileExists(atPath:slot.path) {
          try FileManager.default.removeItem(at:slot)
        }
        return 1
      } catch { return 0 }
    })
    s.queue.sync { dc_web_search_set_vault(raw,&vault) }
    await s.run(phase)
    s.queue.sync { dc_close(raw) }
    dc_identity_close(cat)
    print("PASS",phase)
  }
}
