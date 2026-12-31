import AppKit
import Foundation
import CDesktop
@testable import Dunlin_Copilot

struct Problem: Error, CustomStringConvertible {
  let description: String
  init(_ text:String) { description = text }
}
func verify(_ condition:Bool, _ why:String) throws {
  if !condition { throw Problem(why) }
}
func emit(_ kind:String, _ fields:[String:Any] = [:]) {
  var row = fields
  row["event"] = kind
  let data = try! JSONSerialization.data(withJSONObject:row, options:[.sortedKeys,.withoutEscapingSlashes])
  print(String(decoding:data,as:UTF8.self))
  fflush(stdout)
}

@main struct GuestRun {
  @MainActor static func wait(_ label:String, _ test:() -> Bool) throws {
    let deadline = Date(timeIntervalSinceNow:20)
    while !test() {
      if Date() > deadline { throw Problem(label + "超时") }
      RunLoop.main.run(until:Date(timeIntervalSinceNow:0.02))
    }
  }
  @MainActor static func run() throws {
    let args = CommandLine.arguments
    let env = ProcessInfo.processInfo.environment
    let base = FileManager.default.currentDirectoryPath
    try verify(args.count == 7 && args[1] == "--data-dir" &&
      base.contains("/reports/q23/identity/a04/.work/") &&
      args[2] == base+"/profile" && env["HOME"] == base+"/HOME" &&
      env["CFFIXED_USER_HOME"] == env["HOME"] && env["TMPDIR"] == base+"/TMPDIR/" &&
      URL(fileURLWithPath:args[2]).resolvingSymlinksInPath().path == args[2] &&
      FileManager.default.fileExists(atPath:base+"/isolated"),"仅允许私有合成夹具")
    let mode = args[3], id = args[4], url = args[5], token = args[6]
    guard let endpoint = URL(string:url), let port = endpoint.port, port > 1024 && port < 65536,
      url == "http://127.0.0.1:\(port)/v1", ["enter","missing","cold"].contains(mode),
      ["TEST_A","TEST_B","NO_MODEL"].contains(token) else { throw Problem("禁止外部传输") }
    let app = NSApplication.shared
    _ = app.setActivationPolicy(.prohibited)
    try verify(!app.isActive && app.activationPolicy() == .prohibited,"禁止激活")
    let s = WorkspaceStore()
    try verify(s.rootDirectory.path == args[2],"目录不符")
    if mode == "cold" {
      try verify(s.guestLocked && s.guestTarget == nil && s.handle == nil && s.guestOwner == nil &&
        s.inboundMCP == nil && s.identityCatalog == nil && s.guestLines.isEmpty,"重开未锁定")
      s.guestRequest("MUST_NOT_SEND")
      try verify(!s.guestPending && s.guestLocked && s.guestLines.isEmpty,"重开不得代选访客")
      emit("cold",["locked":s.guestLocked,"owner":s.handle != nil,"bound":s.guestTarget != nil,
                   "inbound":s.inboundMCP != nil,"pending":s.guestPending])
      return
    }
    try wait("常规目录") { s.workspaceStartupError != nil || (s.chatCatalogLoaded && s.canRequestIdentitySwitch) }
    guard s.workspaceStartupError == nil, s.handle != nil, !s.guestLocked, s.configurationReady,
          s.currentIdentity?.id == "local", s.identityEpoch == 1,
          let row = s.identities.first(where: { $0.id == id }),
          let other = s.identities.first(where: { $0.kind == "guest" && !$0.hidden && $0.id != id }),
          row.kind == "guest", !row.hidden, row.name == other.name && row.guestRevision != nil
          else { throw Problem(s.workspaceStartupError ?? "初始目录或身份无效 "+s.error) }
    try verify(s.inboundMCP != nil,"普通服务未启动 "+s.error)
    if mode == "enter" {
      guard s.profiles.count == 1, let model = s.profiles.first,
            model.id == "loop", model.authentication == "none", model.model == "synthetic",
            model.endpoint == url, model.protocolName == "chat", model.providerID == "offline",
            model.systemPrompt == "HOST_PRIVATE", model.credentialID == nil, model.keyEnvironment == nil
            else { throw Problem("没有唯一无凭据回环配置") }
      // 只选已提交配置中的无凭据本地档案；不替换配置解析、授权或绑定结果。
      s.profileID = model.id
    } else {
      try verify(s.profiles.isEmpty,"缺少配置的反例不能含其他档案")
    }
    emit("before",["epoch":s.identityEpoch,"current":s.currentIdentity!.id,"profiles":s.profiles.count,
      "eligible":id,"inbound":s.inboundMCP != nil,"locked":s.guestLocked,"owner":s.handle != nil])
    s.switchIdentity(row)
    try wait("绑定与读取") { !s.guestPending }
    try verify(s.guestTarget == row && s.guestLocked && s.handle == nil && s.guestOwner != nil &&
      s.inboundMCP == nil && s.guestLines.isEmpty && s.guestError.isEmpty &&
      FileManager.default.fileExists(atPath:s.guestLock.path),"实际交接失败 "+s.guestError)
    s.switchIdentity(other)
    try verify(s.guestTarget == row && !s.canRequestIdentitySwitch,"锁内切换成功")
    emit("locked",["epoch":s.identityEpoch,"id":row.id,"revision":row.guestRevision!,
      "inbound":s.inboundMCP != nil,"owner":s.handle != nil,"history":s.guestLines.count])
    // 让另一进程先观察在用目录，再提交首个纯文本回合。
    try Data().write(to:URL(fileURLWithPath:base+"/entered"),options:.withoutOverwriting)
    try wait("等待常规命令拒绝") { FileManager.default.fileExists(atPath:base+"/continue") }
    s.guestRequest(token)
    try verify(s.guestPending,"未派发")
    s.guestRequest("DUPLICATE_MUST_NOT_SEND")
    try wait("真实访客请求") { !s.guestPending }
    emit("reply",["roles":s.guestLines.map(\.role),"texts":s.guestLines.map(\.content),"error":s.guestError])
    if mode == "enter" {
      try verify(s.guestError.isEmpty && s.guestLines.map(\.role) == ["user","assistant"] &&
                 s.guestLines.map(\.content) == [token,"ANSWER_"+token],"访客未完成 "+s.guestError)
    } else {
      try verify(!s.guestError.isEmpty && s.guestLines.isEmpty,"缺配置未拒绝")
    }
    let before = s.guestLines.map(\.content)
    s.guestRequest(nil)
    try wait("重读") { !s.guestPending }
    try verify(s.guestLines.map(\.content) == before && s.guestError.isEmpty &&
      s.guestLocked && s.guestTarget == row && s.handle == nil && s.inboundMCP == nil &&
      s.currentIdentity?.id == "local" && s.identityEpoch == 1 &&
      !s.hasChatRuns && !app.isActive && app.windows.allSatisfy({ !$0.isVisible }),"锁定复核失败")
    emit("history",["current":"local","epoch":s.identityEpoch,"texts":before,"visible":false])
  }
  @MainActor static func main() {
    do { try run(); emit("complete"); exit(0) }
    catch { emit("failed",["why":String(describing:error)]); exit(1) }
  }
}
