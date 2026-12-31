import AppKit
import SwiftUI
import Foundation
import CDesktop
import CryptoKit
@testable import Dunlin_Copilot

struct ProbeFailure: Error, CustomStringConvertible {
  let description: String
  init(_ reason: String) { description = reason }
}

func check(_ condition: Bool, _ note: String) throws {
  if !condition { throw ProbeFailure(note) }
}

func emit(_ event: String, _ fields: [String: Any] = [:]) {
  var value = fields
  value["event"] = event
  if let data = try? JSONSerialization.data(withJSONObject: value, options: [.sortedKeys, .withoutEscapingSlashes]) {
    print(String(decoding: data, as: UTF8.self))
    fflush(stdout)
  }
}

struct Preview23: Decodable {
  let messages, memories, preservable: Int
  let exclusiveBytes: Int64
}
struct Mode23: Decodable { let mode: String }

@MainActor final class Study {
  let root: URL
  let s: WorkspaceStore
  let render: Bool
  init(_ path: String, render: Bool) throws {
    self.root = URL(fileURLWithPath: path, isDirectory: true)
    self.render = render
    let env = ProcessInfo.processInfo.environment
    let base = root.deletingLastPathComponent().path
    try check(base.contains("/reports/q23/identity/.work/") && root.lastPathComponent == "identity" &&
              root.resolvingSymlinksInPath().path == path && env["HOME"] == base + "/HOME" &&
              env["CFFIXED_USER_HOME"] == env["HOME"] && env["TMPDIR"] == base + "/TMPDIR/" &&
              FileManager.default.currentDirectoryPath == base &&
              FileManager.default.fileExists(atPath: base + "/synthetic23"), "禁止访问非测试身份")
    if render {
      let app = NSApplication.shared
      _ = app.setActivationPolicy(.prohibited)
      try check(!app.isActive && app.activationPolicy() == .prohibited, "宿主不得激活")
    }
    s = WorkspaceStore()
    try check(s.rootDirectory.path == path, "读取了错误的根")
  }

  func pump(_ seconds: Double = 0.02) { RunLoop.main.run(until: Date(timeIntervalSinceNow: seconds)) }
  func waitFor(_ label: String, _ test: () -> Bool) throws {
    let until = Date(timeIntervalSinceNow: 8)
    while !test() {
      if Date() > until { throw ProbeFailure(label + " 超时 " + (s.workspaceStartupError ?? s.error)) }
      pump()
    }
  }

  func start() throws {
    try waitFor("打开本地身份") { s.workspaceStartupError != nil || s.chatCatalogLoaded }
    s.stopInboundMCP()
    try check(s.handle != nil && s.configurationReady && !s.guestLocked, s.workspaceStartupError ?? s.error)
    try catalog("opened")
  }
  func catalog(_ event: String) throws {
    let selected = s.identities.filter(\.selected)
    try check(selected.count == 1 && selected[0].epoch == s.identityEpoch &&
              selected[0].directory == s.directory.path && !selected[0].hidden, "当事人或目录错配")
    let rows: [[String:Any]] = s.identities.map {
      ["id":$0.id,"name":$0.name,"kind":$0.kind,"hidden":$0.hidden,"selected":$0.selected,"members":$0.members]
    }
    emit(event,["current":selected[0].id,"epoch":s.identityEpoch,"rows":rows,
                "chats":s.chats.map(\.id),"mode":s.generalPreferences.defaultPermissionMode,
                "theme":s.theme,"error":s.error])
  }
  func person(_ id: String) throws -> DesktopIdentity {
    guard let row = s.identities.first(where: { $0.id == id }) else { throw ProbeFailure("缺少身份 " + id) }
    return row
  }
  func chat(_ id: String) throws -> Chat {
    guard let row = s.chats.first(where: { $0.id == id }) else { throw ProbeFailure("缺少聊天 " + id) }
    return row
  }

  // 只遍历私有视图自己的无障碍子树，不使用全局辅助功能、键鼠或前台窗口。
  func show<V: View>(_ view: V, _ label: String, press: String? = nil) throws -> Bool {
    guard render else { return false }
    let window = NSWindow(contentRect: NSRect(x:-18000,y:-18000,width:1100,height:860),
      styleMask:.borderless,backing:.buffered,defer:true)
    window.isReleasedWhenClosed = false
    let content = NSHostingView(rootView:view.environmentObject(s))
    window.contentView = content
    defer { window.contentView = nil; window.close() }
    content.layoutSubtreeIfNeeded()
    pump(0.12)
    content.layoutSubtreeIfNeeded()
    guard let bitmap = content.bitmapImageRepForCachingDisplay(in:content.bounds) else { throw ProbeFailure("无像素") }
    content.cacheDisplay(in:content.bounds,to:bitmap)
    guard let pixels = bitmap.bitmapData else { throw ProbeFailure("空像素") }
    let bytes = bitmap.bytesPerRow * bitmap.pixelsHigh
    let levels = Set(stride(from:0,to:bytes,by:137).map { pixels[$0] }).count
    let digest = SHA256.hash(data:Data(bytes:pixels,count:bytes)).map { String(format:"%02x",$0) }.joined()
    if ["screen","button","guestbound","stopped","batchreview"].contains(CommandLine.arguments[3]) {
      let frames = content.subviews.map { NSStringFromRect($0.frame) }
      emit("layout",["label":label,"frames":frames,"bounds":NSStringFromRect(content.bounds),
                      "scale":window.backingScaleFactor,"flipped":content.isFlipped])
      let suffix = CommandLine.arguments[3] == "guestbound" ? "-"+String(s.identityEpoch) : ""
      let file = root.deletingLastPathComponent().appendingPathComponent(label+suffix+".png")
      guard let image = bitmap.representation(using:.png,properties:[:]) else { throw ProbeFailure("位图编码失败") }
      try image.write(to:file,options:.withoutOverwriting)
    }
    var visited = Set<ObjectIdentifier>()
    var buttons: [String: NSAccessibilityProtocol] = [:]
    func walk(_ obj: Any, _ depth: Int) {
      guard depth < 32, visited.count < 1500, let node = obj as? NSAccessibilityProtocol,
            visited.insert(ObjectIdentifier(node)).inserted else { return }
      if let name = node.accessibilityIdentifier(), !name.isEmpty { buttons[name] = node }
      for child in node.accessibilityChildren() ?? [] { walk(child,depth+1) }
      if let view = node as? NSView { for child in view.subviews { walk(child,depth+1) } }
    }
    walk(content,0)
    let found = buttons.keys.sorted()
    func flattened(_ v: NSView) -> [NSView] { [v]+v.subviews.flatMap(flattened) }
    let controls = flattened(content).compactMap { $0 as? NSButton }
    let views = flattened(content).map { String(describing:type(of:$0)) }
    emit("controlInventory",["view":label,"views":views,"buttons":controls.map { $0.title }])
    var result = false
    if let name = press, name.hasPrefix("identity.switch.") || name == "archive.selectAll" || name == "chat.cleanup.confirm" {
      result = buttons[name]?.accessibilityPerformPress() == true
    }
    // 只允许在自己的隔离数据上点选同名且唯一的非管理员控件。
    if !result, let name = press {
      let titles = ["archive.selectAll":"全选","chat.cleanup.confirm":"删除并清理"]
      if let title = titles[name] {
        let items = controls.filter { $0.title == title && $0.isEnabled && !$0.isHidden }
        if items.count == 1 {
          items[0].performClick(nil)
          emit("performClick",["title":title,"id":name])
          result = true
        }
      }
    }
    pump(0.08)
    let size = content.fittingSize
    emit("offscreen",["view":label,"imageSHA256":digest,"levels":levels,"identifiers":found,"nodes":visited.count,"width":size.width,
          "height":size.height,"press":press ?? "","pressed":result,"visible":window.isVisible,"active":NSApp.isActive])
    try check(!window.isVisible && !window.isKeyWindow && !NSApp.isActive && levels > 4 && size.width > 0 && size.height > 0, "离屏措施或布局错误")
    return result
  }

  func switchTo(_ id: String) throws {
    let row = try person(id)
    let epoch = s.identityEpoch
    try check(!s.busy && s.canRequestIdentitySwitch && !row.selected && !row.hidden && row.kind != "guest", "不可切换")
    let pressed = try show(IdentitiesSettings(),"IdentitiesSettings",press:"identity.switch."+id)
    if !pressed { s.switchIdentity(row) }
    try waitFor("切换到 " + id) { !s.busy && s.currentIdentity?.id == id }
    s.stopInboundMCP()
    var done: Bool?
    s.reload { done = $0 }
    try waitFor("切换后重载") { done != nil }
    try check(s.identityEpoch == epoch+1 && done == true, "切换未产生下一代身份")
    try catalog("switched")
  }

  func identity() throws {
    try check(s.currentIdentity?.id == "local" && s.identityEpoch == 1, "初始身份")
    _ = try person("cli")
    func add(_ name: String, members: [String] = [], ok: Bool) throws {
      var result: Bool?
      s.createIdentity(name:name,shared:!members.isEmpty,members:members) { result = $0 }
      try waitFor("创建身份") { result != nil }
      emit("create",["name":name,"members":members,"saved":result == true,"feedback":s.error])
      try check(result == ok, "新增结果不符")
    }
    try add("   ",ok:false)
    try add("  Swift乙  ",ok:true)
    try add("Swift乙",ok:false)
    guard let p = s.identities.first(where: { $0.name == "Swift乙" }) else { throw ProbeFailure("姓名处理") }
    try add("预留共享",members:["local",p.id],ok:true)
    guard let g = s.identities.first(where: { $0.name == "预留共享" }) else { throw ProbeFailure("缺少共享") }
    try check(g.kind == "shared" && g.members == ["local",p.id], "成员顺序")
    func request(_ op: String, _ row: DesktopIdentity, _ ok: Bool, _ name: String? = nil) throws {
      var payload = ["op":op, "id":row.id]
      if let name { payload["confirmName"] = name }
      var result: Bool?
      s.error = ""
      s.identityRequest(payload) { result = $0 }
      try waitFor("身份变更 " + op) { result != nil }
      emit("identityChange",["request":payload,"saved":result == true,"feedback":s.error])
      try check(result == ok, "变更结果不符 " + op)
      if ok && op != "purge" { try check(try person(row.id).hidden == (op == "remove"),"隐藏状态") }
    }
    try request("remove",p,false)
    try request("remove",g,true)
    try request("remove",p,true)
    s.switchIdentity(try person(p.id))
    try check(!s.busy && s.identityEpoch == 1, "隐藏身份可误选")
    try request("restore",g,false)
    try request("restore",p,true)
    try request("restore",g,true)
    try request("remove",g,true)
    try request("purge",g,false,"错误姓名")
    try check(FileManager.default.fileExists(atPath:g.directory), "误删目录")
    try request("purge",g,true,g.name)
    try check(!FileManager.default.fileExists(atPath:g.directory) && !s.identities.contains(where: { $0.id == g.id }), "残留身份")
    guard let local = s.currentIdentity else { throw ProbeFailure("未选中") }
    s.enterGuest(local)
    try check(!s.guestLocked && !FileManager.default.fileExists(atPath:s.guestLock.path),"普通身份被当访客")
    var rejected: Bool?
    s.manageGuest("create",target:nil,name:"坏\0名") { rejected = !$0 }
    try check(rejected == true && !s.busy,"非法访客名未在认证前拒绝")
    emit("guestRejected",["locked":s.guestLocked,"nul":true,"ordinary":local.id])
    s.error = ""
    try switchTo(p.id)
    try check(s.chats.isEmpty, "继承本机聊天")
    let new = try create("")
    try switchTo("local")
    try check(!s.chats.contains(where: { $0.id == new }) && s.chats.contains(where: { $0.id == "same" }), "身份数据串用")
    try switchTo(p.id)
    try check(s.chats.map(\.id) == [new], "切换后丢失聊天")
    try switchTo("local")
    try catalog("identityFinal")
  }

  func locked() throws {
    try check(s.guestLocked && s.handle == nil && s.identityCatalog == nil && s.currentIdentity == nil, "锁定时打开身份")
    _ = try show(GuestConversation(),"GuestConversation")
    s.guestRequest(nil)
    s.retryWorkspaceLoad()
    var result: Bool?
    s.createIdentity(name:"不可建",shared:false,members:[]) { result = $0 }
    pump()
    try check(result == false && !s.guestPending && s.guestLines.isEmpty && s.handle == nil &&
              s.guestLocked && !s.canRequestIdentitySwitch, "锁屏边界")
    emit("locked",["owner":s.handle != nil,"lines":s.guestLines.count,"created":result == true,"pending":s.guestPending])
  }

  func preferences(_ mode: String, title: String, theme: String = "system") throws {
    let current = try chat("same")
    try check(current.title == title && s.generalPreferences.defaultPermissionMode == mode &&
              s.theme == theme && !s.showReasoning, "旧偏好或聊天串用 " + title)
    var actual: String?
    s.workspaceRequest(["op":"permissions.get","chat":"same"],as: Mode23.self) { actual = $0.data?.mode }
    try waitFor("聊天权限") { actual != nil }
    try check(actual == mode, "默认审批模式未保留 " + (actual ?? "空"))
    emit("preferences",["identity":s.currentIdentity?.id ?? "","chat":current.title,"default":mode,
                         "resolved":actual ?? "","theme":s.theme,"showReasoning":s.showReasoning])
  }

  func legacy() throws {
    try preferences("agent",title:"甲记录")
    try switchTo("cli")
    try preferences("full-access",title:"乙记录")
    try switchTo("third")
    try preferences("request",title:"丙记录")
    try switchTo("local")
    try preferences("agent",title:"甲记录")
    s.theme = "dark"
    s.saveSettings()
    try check(!s.error.contains("设置"), "旧设置无法保存")
  }
  func corrupt() throws {
    let file = root.appendingPathComponent("settings.json")
    let initial = try Data(contentsOf:file)
    s.theme = "light"
    s.saveSettings()
    try check(s.error.contains("原文件已保留") && s.generalPreferences.defaultPermissionMode == "request" &&
              (try Data(contentsOf:file)) == initial, "异常偏好未拒绝")
    emit("refused",["error":s.error,"unchanged":true,"mode":s.generalPreferences.defaultPermissionMode])
  }

  func create(_ workspace: String) throws -> String {
    var returned = false
    var made: String?
    s.newChat(workspace:workspace) { made = $0; returned = true }
    try waitFor("新聊天") { returned }
    guard let id = made else { throw ProbeFailure("新聊天失败 " + s.error) }
    try waitFor("目录更新") { s.chats.contains(where: { $0.id == id }) }
    let row = try chat(id)
    try check(!row.active && row.workspace == workspace && row.project == (workspace.isEmpty ? "" : "proj"),
              "新聊天项目绑定错")
    emit("createdChat",["chat":id,"title":row.title,"project":row.project,"active":row.active,"model":row.model])
    return id
  }
  func open(_ id: String, sequence: Int? = nil) throws {
    // 对应 WorkspaceView.onChange(initial: true)，冷启动自动选中的首聊也要读元数据。
    if s.selected == id && s.drafts[id] == nil {
      s.selectChat(from:nil,to:id)
      try waitFor("初始聊天元数据") { s.drafts[id] != nil }
    }
    try check(s.openChat(id,sequence:sequence), "选中失败 " + id)
    try waitFor("读取消息和草稿") { !s.messagesLoading && s.drafts[id] != nil }
    try check(s.messageReadError == nil && s.selected == id && s.jumpToMessage == sequence, "消息未定位")
    emit("chat",["id":id,"roles":s.messages.map(\.role),"texts":s.messages.map(\.content),
                 "sequence":s.messages.compactMap(\.sequence),"draft":s.draft,"jump":sequence ?? -1])
  }
  func editMetadata() throws {
    let input = try chat("cli-chat")
    try check(input.archived && input.pinned && input.title == "命令端标题", "未读到命令变更")
    _ = try show(ArchivedChatsView(),"ArchivedChatsView",press:"archive.selectAll")
    func update(_ field: String, _ value: Bool) throws {
      s.updateChat(try chat("cli-chat"),field:field,value:value)
      try waitFor(field) {
        guard let row = try? chat("cli-chat") else { return false }
        return (field == "pinned" ? row.pinned : row.archived) == value
      }
      emit("metadata",["field":field,"value":value,"route":s.route])
    }
    try update("archived",false)
    try update("pinned",false)
    try open("cli-chat")
    s.rename23(try chat("cli-chat"),title:"Swift 改名 雨燕")
    try waitFor("改名") { (try? chat("cli-chat").title) == "Swift 改名 雨燕" }
    try update("pinned",true)
    try update("archived",true)
    try check(s.route == "archive" && s.selected == nil,"归档后仍选中")
    try update("archived",false)
    try update("pinned",false)
    _ = try create("")
    try waitFor("项目可见") { s.projects.contains(where: { $0.id == "proj" }) }
    _ = try create(root.deletingLastPathComponent().appendingPathComponent("project").path)
  }

  func lookup() throws {
    try check(s.chats.count >= 106 && s.chats.contains(where: { $0.id == "far" }), "目录截断")
    try check(!s.openChat("missing"), "允许选择不存在的目标")
    for project in ["","proj","none"] {
      s.search = "snowfalcon"
      s.searchProject = project
      s.searchDays = project == "proj" ? 7 : 0
      s.invalidateHistorySearch()
      s.find()
      try waitFor("检索") { s.searchedQuery == "snowfalcon" }
      let expected: Set<String> = project == "" ? ["origin","other"] : project == "proj" ? ["origin"] : []
      let rows: [[String:Any]] = s.hits.map { ["chat":$0.chat,"sequence":$0.sequence,"role":$0.role,
                                                "snippet":$0.matchSnippet,"text":$0.text] }
      emit("search",["project":project,"days":s.searchDays,"hits":rows,"error":s.searchFailure ?? ""])
      try check(s.searchFailure == nil && Set(s.hits.map(\.chat)) == expected &&
                s.hits.allSatisfy { $0.role == "user" && $0.sequence == 0 && $0.text.contains("snowfalcon") },
                "筛选结果不符")
      if project == "proj", let hit = s.hits.first {
        struct SourceLine: Decodable { let sequence: Int; let text, role: String }
        var excerpt: [SourceLine]?
        var input: [String: Any] = ["op":"index.source","chat":hit.chat,"sequence":hit.sequence,
                                     "text":hit.text,"role":hit.role,"project":project]
        if let time = hit.time { input["time"] = time }
        s.workspaceRequest(input,as:[SourceLine].self) { excerpt = $0.data }
        try waitFor("命中上下文") { excerpt != nil }
        try check(excerpt?.map(\.sequence) == [0,1,2] && excerpt?.first?.text == hit.text,"原文预览错位")
        emit("excerpt",["input":input,"roles":excerpt?.map(\.role) ?? [],"lines":excerpt?.map(\.text) ?? []])
        try open(hit.chat,sequence:hit.sequence)
        try check(s.messages.count == 4 && s.messages[0].content == hit.text,"跳转原文不符")
      }
    }
    try open("far")
    try check(s.messages.isEmpty && (try chat("far").archived), "末页归档读取")
  }

  func draft(_ clear: Bool) throws {
    try open("origin")
    let previous = clear ? "由 Swift 保存\n\n第二行🪶\r\n" : "命令草稿\r\n尾行\n"
    try check(s.draft == previous,"冷读草稿不符")
    let next = clear ? "" : "由 Swift 保存\n\n第二行🪶\r\n"
    s.editDraft(next)
    pump(0.55)
    s.draftQueue.sync {}
    pump()
    try check(s.draft == next && s.drafts["origin"] == next && !s.error.contains("草稿未保存"),"草稿写入错误")
    emit("draft",["before":previous,"after":next,"bytes":next.utf8.count,"messages":s.messages.count])
  }

  func branch() throws {
    try open("origin")
    let ids = Set(s.chats.map(\.id))
    try check(s.messages.count == 4 && !s.canEditLatestMessage(s.messages[0]) &&
              !s.canEditLatestMessage(s.messages[3]) && s.canEditLatestMessage(s.messages[2]),"编辑资格错误")
    s.editLatestMessage(s.messages[0])
    try check(!s.creatingChat && ids == Set(s.chats.map(\.id)), "非末次用户问题被受理")
    let latest = s.messages[2]
    s.editLatestMessage(latest)
    try waitFor("分叉") { !s.creatingChat }
    let fresh = Set(s.chats.map(\.id)).subtracting(ids)
    guard fresh.count == 1, let child = fresh.first else { throw ProbeFailure("分叉数量错误 " + s.error) }
    try waitFor("分叉消息读回") { s.selected == child && !s.messagesLoading }
    let row = try chat(child)
    try check(!row.active && row.project == "proj" && s.messages.count == 2 && s.draft == latest.content &&
              !s.hasChatRuns && s.drafts["origin"] == "原稿", "分叉有意外副作用")
    emit("branch",["child":child,"through":s.messages.last?.sequence ?? -1,
                    "sourceSequence":latest.sequence ?? -1,"sourceHash":latest.sourceHash ?? "",
                    "draft":s.draft,"project":row.project,"hasRuns":s.hasChatRuns])
    try open("origin")
    try check(s.messages.count == 4 && s.messages[2].sourceHash == latest.sourceHash,"分叉改写原文")
  }

  func archive() throws {
    _ = try show(DataSettingsView(),"DataSettingsView")
    guard let identity = s.currentIdentity else { throw ProbeFailure("无身份") }
    let source = try chat("source")
    let base = root.deletingLastPathComponent()
    let u = base.appendingPathComponent("cli.json")
    let before = Set(s.chats.map(\.id))
    for name in ["link.json","invalid.json","nul.json","large.json","cli.md","project"] {
      let r = ArchiveReview23(base.appendingPathComponent(name),identity,s.identityEpoch)
      try check(r == nil,"未拒绝 " + name)
      emit("importRefused",["source":name])
    }
    guard let review = ArchiveReview23(u,identity,s.identityEpoch),
          let stale = ArchiveReview23(u,identity,s.identityEpoch-1) else { throw ProbeFailure("合法归档被拒绝") }
    try check(review.count == 2 && review.title == source.title,"预览条数或标题不符")
    var outcome: String?
    stale.apply(s) { outcome = $0 }
    try check(outcome?.contains("重新预览") == true && Set(s.chats.map(\.id)) == before, "旧预览被接受")
    emit("review",["title":review.title,"messages":review.count,"stale":outcome ?? ""])
    try Data("{}".utf8).write(to:u,options:.atomic)
    outcome = nil
    review.apply(s) { outcome = $0 }
    try waitFor("恢复回调") { outcome != nil }
    try check(outcome?.contains("新的普通聊天") == true, outcome ?? "无结果")
    try waitFor("恢复目录") { s.chats.count == before.count+1 }
    guard let new = s.chats.first(where: { !before.contains($0.id) }) else { throw ProbeFailure("未新建") }
    try check(!new.active && new.project.isEmpty && new.workspace == root.appendingPathComponent("Chat Workspace").path, "恢复继承配置")
    try open(new.id)
    try check(s.messages.map(\.role) == ["user","assistant"] && s.draft.isEmpty && !s.hasChatRuns, "正文之外发生恢复")
    emit("import",["id":new.id,"reply":outcome ?? "","frozen":true,"hasRuns":s.hasChatRuns])
    for format: TranscriptFormat in [.json,.markdown] {
      let file = base.appendingPathComponent("swift."+format.suffix)
      s.export23(source,format:format,at:file)
      try waitFor("导出 " + format.suffix) { FileManager.default.fileExists(atPath:file.path) }
      emit("export",["file":file.lastPathComponent,"bytes":try Data(contentsOf:file).count])
    }
  }

  func migration() throws {
    var result: WorkspaceMigration?
    var done = false
    s.readLocalView(["op":"chats.workspace.migration"],as:WorkspaceMigration.self) {
      result = $0.data; done = true
    }
    try waitFor("读取迁移元数据") { done }
    guard let m = result else { throw ProbeFailure("迁移元数据不可读") }
    emit("migration",["version":m.version,"kind":m.kind,"backup":m.backup,"backupBytes":m.backupBytes,
                       "backupExists":m.backupExists,"created":m.created])
  }

  func cleanup(_ ids: [Chat], keep: Bool, single: Bool, expected: Int) throws {
    for row in ids {
      var result: Preview23?
      var done = false
      s.workspaceRequest(["op":"chats.cleanup.preview","id":row.id],as:Preview23.self) { reply in
        result = reply.data; done = true
      }
      try waitFor("删除预览") { done }
      guard let p = result else { throw ProbeFailure("删除预览不可读 " + row.id) }
      emit("cleanupPreview",["id":row.id,"archived":row.archived,"messages":p.messages,"memories":p.memories,
                             "preservable":p.preservable,"exclusiveBytes":p.exclusiveBytes])
      if single {
        try check(p.messages == 4 && p.memories == 1 && p.preservable == 1 && p.exclusiveBytes > 0, "记忆预览不符")
        s.removeChat(row)
        try waitFor("单聊清理窗口目标") { s.cleanupChat?.id == row.id }
        if try show(ChatCleanupView(chat:row),"ChatCleanupView",press:keep ? nil : "chat.cleanup.confirm") {
          try waitFor("确认删除单聊") { !s.deletingChats && !s.chats.contains(where: { $0.id == row.id }) }
          emit("deleted",["via":"offscreenButton","count":1,"keep":keep,"left":s.chats.map(\.id)])
          return
        }
      }
    }
    var count: Int?
    s.deleteReviewedChats(ids,preserveMemories:keep) { count = $0 }
    try waitFor("删除") { count != nil }
    emit("deleted",["via":"deleteReviewedChats","count":count ?? -1,"keep":keep,"left":s.chats.map(\.id)])
    try check(count == expected, "清理数不符")
  }

  func review(_ ids: [Chat]) throws -> [ReviewedChat] {
    var reviewed: [ReviewedChat]?
    s.reviewChatDeletions(ids) { reviewed = $0 }
    try waitFor("清理预览") { reviewed != nil }
    guard let reviewed else { throw ProbeFailure("缺清单") }
    emit("batchPreview",["selected":ids.map(\.id),"eligible":reviewed.map(\.id),
                         "stamps":reviewed.map(\.stamp),"bytes":reviewed.map(\.exclusiveBytes)])
    return reviewed
  }

  func reviewedSubset() throws {
    _ = try show(ArchivedChatsView(),"ArchivedSubset")
    let selection = s.chats.filter(\.archived)
    let approved = try review(selection)
    try check(Set(selection.map(\.id)) == ["free","pending","changed"] &&
              Set(approved.map(\.id)) == ["free","changed"], "归档预览包含受保护项或越界")
    var draftOK: Bool?
    s.workspaceRequest(["op":"chats.update","id":"changed","field":"draft","value":"乙乙"],as:NoData.self) {
      draftOK = $0.ok
    }
    try waitFor("修改同长草稿") { draftOK != nil }
    try check(draftOK == true, "无法改变预览中的草稿")
    var count: Int?
    s.deleteReviewedChats(approved) { count = $0 }
    try waitFor("归档子集确认") { count != nil }
    let kept = Set(s.chats.map(\.id))
    emit("batchCommit",["count":count ?? -1,"kept":kept.sorted()])
    try check(count == 1 && kept == ["pending","changed","outside"], "误删草稿更新、未决或未选聊天")
  }

  func stopped(changeOnly: Bool = false) throws {
    let row = try chat("tick")
    try check(row.active && !s.isChatRunning(row.id), "存档和运行状态不符")
    let batch = try review([row])
    try check(batch.isEmpty, "单项批量确认不应继承单聊清理例外")
    s.removeChat(row)
    try waitFor("显式单聊入口") { s.cleanupChat?.id == row.id }
    _ = try show(ChatCleanupView(chat:row),"StoppedSchedule")
    func snapshot() throws -> String {
      var view: ChatCleanupPreview?
      s.workspaceRequest(["op":"chats.cleanup.preview","id":row.id,"review":true],
                         as:ChatCleanupPreview.self) { view = $0.data }
      try waitFor("单聊调度预览") { view != nil }
      guard let view, view.stoppedSchedule == true, view.canDelete == false,
            let stamp = view.review else { throw ProbeFailure("回执与已停存档未匹配") }
      emit("stoppedPreview",["review":stamp,"messages":view.messages,"exclusiveBytes":view.exclusiveBytes])
      return stamp
    }
    func confirm(_ stamp: String, _ stopped: Bool, _ expected: Int) throws {
      var count: Int?
      s.deleteReviewedChats([row],preserveMemories:false,reviews:[row.id:stamp],
                            stoppedSchedule:stopped) { count = $0 }
      try waitFor("确认清理调度存档") { count != nil }
      emit("stoppedCommit",["review":stamp,"explicit":stopped,"count":count ?? -1,"left":s.chats.map(\.id)])
      try check(count == expected, "确认结果不符")
    }
    let saved = try snapshot()
    if changeOnly {
      // 另一端正等待第二次确认，真实客户端只改置顶，不能代替终端提交。
      try check(!row.pinned,"竞态夹具需未置顶")
      s.updateChat(row,field:"pinned",value:true)
      try waitFor("跨端修改") { (try? chat("tick").pinned) == true }
      let changed = try snapshot()
      try check(changed != saved,"跨端修改未进入服务预览")
      emit("changedWhileReviewing",["id":row.id,"pinned":true,"deleted":false])
      return
    }
    try confirm(saved,false,0)
    s.updateChat(row,field:"pinned",value:true)
    try waitFor("改变预览状态") { (try? chat("tick").pinned) == true }
    try confirm(saved,true,0)
    let fresh = try snapshot()
    try check(saved != fresh, "预览未变化")
    try confirm(fresh,true,1)
    try check(!s.chats.contains(where: { $0.id == row.id }),"回执和列表不一致")
  }

  func archiveWhileOpen() throws {
    // 等写者已就位才插入合成记录，使启动时的恢复与实际归档请求可区分。
    let base = root.deletingLastPathComponent()
    try Data().write(to:base.appendingPathComponent("writer-open"),options:.withoutOverwriting)
    try waitFor("合成待决记录") {
      FileManager.default.fileExists(atPath:base.appendingPathComponent("fixture-ready").path)
    }
    for id in ["grant","issued","lease","revoking","free"] {
      let row = try chat(id)
      try check(!row.archived && !s.isChatRunning(id),"受测聊天初始状态错误")
      s.error = ""
      s.updateChat(row,field:"archived",value:true)
      try waitFor("归档回执") { (try? chat(id).archived) == true || !s.error.isEmpty }
      let saved = try chat(id).archived
      emit("liveArchive",["id":id,"archived":saved,"feedback":s.error])
      try check(saved == (id == "free") && s.error.isEmpty == saved,"归档选择范围错误")
    }
  }

  func guestBound() throws {
    guard let person = s.identities.first(where: { $0.name == "离线身份" && $0.kind == "person" }),
          let guest = s.identities.first(where: { $0.kind == "guest" && $0.name == "同名访客" }) else {
      throw ProbeFailure("未找到离线身份")
    }
    try switchTo(person.id)
    try open("guest-chat")
    let contents = s.messages.map(\.content)
    try check(contents.contains("甲访客") && !contents.contains("乙访客"), "转正后历史串用")
    try switchTo("local")
    let updated = try self.person(guest.id)
    try check(updated.guestRevision != nil && !s.busy && s.canRequestIdentitySwitch,"访客切换不可用")
    s.switchIdentity(updated)
    try waitFor("访客历史") { s.guestLocked && !s.guestPending }
    try check(s.guestTarget == updated && s.handle == nil && !s.canRequestIdentitySwitch &&
              s.guestError.isEmpty && FileManager.default.fileExists(atPath:s.guestLock.path), "访客未锁定")
    _ = try show(GuestConversation(),"GuestHistory")
    let expected = ["乙访客","乙访客答复"]
    try check(s.guestLines.map(\.content) == expected && s.guestLines.map(\.role) == ["user","assistant"], "访客越权读取")
    s.guestRequest(nil)
    try waitFor("访客重读") { !s.guestPending }
    try check(s.guestLines.map(\.content) == expected && s.guestError.isEmpty,"重读错误")
    emit("guestHistoryRead",["id":updated.id,"locked":s.guestLocked,"ordinary":s.handle != nil,
                         "lines":s.guestLines.map(\.content),"authentication":false])
  }

  func run(_ mode: String) throws {
    if mode == "locked" { try locked(); return }
    try start()
    switch mode {
    case "stopped": try stopped()
    case "pinreview": try stopped(changeOnly:true)
    case "livearchive": try archiveWhileOpen()
    case "batchreview": try reviewedSubset()
    case "guestbound": try guestBound()
    case "screen":
      _ = try show(IdentitiesSettings(),"IdentitiesSettings")
      _ = try show(ArchivedChatsView(),"ArchivedChatsView")
      _ = try show(ChatCleanupView(chat:chat("other")),"ChatCleanupView")
      _ = try show(DataSettingsView(),"DataSettingsView")
    case "active":
      let row = try chat("ordinary")
      try check(row.active && !row.archived, "非活动夹具")
      s.error = ""
      s.updateChat(row,field:"archived",value:true)
      try waitFor("归档判定") { (try? chat("ordinary").archived) == true || !s.error.isEmpty }
      let after = try chat("ordinary")
      emit("archiveResult",["active":after.active,"archived":after.archived,"feedback":s.error])
    case "protected","protectedone","protectedarchive":
      let selected = mode == "protectedone" ? [try chat("first")] :
        (mode == "protectedarchive" ? s.chats.filter(\.archived) : s.chats)
      for row in selected {
        emit("reviewTarget",["id":row.id,"active":row.active,"archived":row.archived,"running":s.isChatRunning(row.id)])
      }
      var done: Int?
      s.deleteReviewedChats(selected) { done = $0 }
      try waitFor("清理回执") { done != nil }
      emit("committed",["target":selected.map(\.id),"deleted":done ?? -1,"left":s.chats.map(\.id)])
    case "reference":
      s.search = "snowfalcon"
      s.invalidateHistorySearch()
      s.find()
      try waitFor("引用检索") { s.searchedQuery == "snowfalcon" }
      let hits: [[String:Any]] = s.hits.map { ["chat":$0.chat,"sequence":$0.sequence,"role":$0.role,
                                             "text":$0.text] }
      emit("referenceSearch",["hits":hits,"error":s.searchFailure ?? ""])
      try open("other")
    case "indexfault":
      s.search = "snowfalcon"
      s.invalidateHistorySearch()
      s.find()
      try waitFor("索引不可用") { s.searchedQuery == "snowfalcon" }
      emit("indexfault",["error":s.searchFailure ?? "","hits":s.hits.count])
      try check(s.searchFailure != nil && s.hits.isEmpty,"错误被当成无命中")
      try open("origin")
      try check(s.messages.count == 4, "原文不可读")
    case "rich":
      try open("origin")
      guard let latest = s.messages.last(where:{ $0.role == "user" }) else { throw ProbeFailure("最新问题不存在") }
      let source = s.messages
      try check(latest.sequence == 4 && latest.committedAttachments.count == 1 &&
                source.contains(where: { $0.role == "tool" }) && s.canEditLatestMessage(latest), "附件或工具记录丢失")
      let ids = Set(s.chats.map(\.id))
      s.editLatestMessage(latest)
      try waitFor("带附件分叉") { !s.creatingChat }
      let fresh = Set(s.chats.map(\.id)).subtracting(ids)
      guard fresh.count == 1, let child = fresh.first else { throw ProbeFailure("含附件分叉失败 " + s.error) }
      try waitFor("含附件分叉冷读") { s.selected == child && !s.messagesLoading }
      try check(s.messages.map(\.content) == source.filter { ($0.sequence ?? 99) < 4 }.map(\.content) &&
                s.draft == latest.content && s.pendingAttachment == nil && s.queuedAttachments.isEmpty &&
                !s.hasChatRuns, "分叉误重放或带入附件")
      emit("rich",["child":child,"through":s.messages.last?.sequence ?? -1,"draft":s.draft,
           "sourceAttachments":latest.committedAttachments.count,"roles":s.messages.map(\.role),"hasRuns":s.hasChatRuns])
    case "identity": try identity()
    case "legacy": try legacy()
    case "reopen": try preferences("agent",title:"甲记录",theme:"dark")
    case "corrupt": try corrupt()
    case "metadata": try editMetadata()
    case "lookup": try lookup()
    case "draft","clear": try draft(mode == "clear")
    case "branch": try branch()
    case "archive": try archive()
    case "migration": try migration()
    case "single":
      try cleanup([chat("origin")],keep:true,single:true,expected:1)
      try cleanup([chat("other")],keep:false,single:true,expected:1)
    case "partial","finish":
      try cleanup(s.chats,keep:false,single:false,expected:mode == "partial" ? 1 : 4)
    case "read": try catalog("read")
    default: throw ProbeFailure("未知参数")
    }
    s.draftQueue.sync {}
    s.queue.sync {}
    try check(!s.hasChatRuns && (!render || !NSApp.isActive),"产生了未授权动作或前台窗口")
  }
}

@main struct Entry23 {
  @MainActor static func main() {
    do {
      let args = CommandLine.arguments
      try check(args.count == 5 && args[1] == "--data-dir" && ["offscreen","logic"].contains(args[4]),"参数错误")
      let study = try Study(args[2],render:args[4] == "offscreen")
      try study.run(args[3])
      emit("complete",["mode":args[3],"host":args[4]])
      exit(0)
    } catch {
      emit("failure",["cause":String(describing:error)])
      exit(1)
    }
  }
}
