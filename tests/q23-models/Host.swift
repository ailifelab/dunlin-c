import SwiftUI
import CDesktop

// 只给无认证的本机回环提供空凭据。任何真实账号或钥匙串请求均使测试立即失败。
struct MediaPreferences: Codable {}
struct ChatAttachment: Equatable {}
final class Callbacks {
  var stop = false
  func isCancelled() -> Bool { stop }
  func cancel() { stop = true }
  func setNativeCancellation(_ f: (() -> Void)?) { fatalError() }
}
enum FixtureAccountAccess { case readOnly, renew }
func openPlanAccount(_ url: URL, kind: String, access: FixtureAccountAccess) -> OpaquePointer? { fatalError() }
func openDeepSeekAccount(_ url: URL, access: FixtureAccountAccess) -> OpaquePointer? { fatalError() }
func modelCredential(_ p: ModelProfile, directory: URL, allowInteraction: Bool, allowAccountRefresh: Bool = false) -> Result<String,NSError> {
  precondition(p.authentication == "none" && p.endpoint.hasPrefix("http://127.0.0.1:"))
  return .success("")
}
func configDiagnosticMessage(_ d: ConfigDiagnostic) -> String { d.code }
// 此宿主不暂存新密钥，不应接到轮换清理请求。
func retireCommandCredential(_ id: String) -> Bool { fatalError("意外的轮换清理") }
func deleteProviderCredential(_ id: String, allowInteraction: Bool) -> Bool {
  precondition(!allowInteraction && id == "scratch")
  print("E02 合成清理",id)
  return true
}
final class NativeStoreReference: @unchecked Sendable {
  let raw: OpaquePointer
  init(_ root: URL,_ principal:String) { raw = dc_open(root.path)!; precondition(dc_bind_identity(raw,principal) != 0) }
}
@MainActor final class WorkspaceStore: ObservableObject {
  let directory: URL, identityEpoch: Int64 = 1
  var handle: NativeStoreReference?, configurationWorker: NativeStoreReference?
  let queue = DispatchQueue(label:"test.q23"), configurationQueue = DispatchQueue(label:"test.q23.config")
  struct Principal { let id:String }
  var currentIdentity: Principal? = Principal(id:"local")
  var profiles = [ModelProfile](), providers = [ProviderProfile](), connectionTests = [ProviderConnectionTest](), modelIssues = [ModelConfigIssue]()
  var configRevision: Int64 = 0, configurationReady = true, busy = false, hasChatRuns = false, creatingChat = false
  var switchingModel = false, checkingConnection = false, configSaving = false, terminating = false, workspaceTransitioning = false
  var configurationWaitingForAdmission = false, runningModelIDs = Set<String>(), runningCredentialReferences = Set<String>()
  var configImportIssue = "", connectionStatus = "", error = "", modelSwitchError = ""
  var configImportRequest: UUID?, deploymentConfirmationRequest: UUID?, modelSwitchRequestID = UUID()
  var configImportReview: ConfigImportPlan?, configImportPlan: ConfigImportPlan?, modelSwitchPlan: ModelSwitchReview?
  var profileID = "", defaultProfileID = "", theme = "system", showReasoning = false, settingsSection = "模型"
  var generalPreferences = GeneralPreferences(), knowledgePreferences = KnowledgePreferences(), contextPreferences = ContextPreferences()
  var mediaPreferences: MediaPreferences?
  var selected: String?, pendingIdentitySwitch: String?, selectedChatBusy = false, attachmentInteraction = false
  var chats = [Chat](), projects = [ProjectRecord](), draft = "", selectedProjectReferences = [String:String]()
  var selectedChat: Chat? { chats.first { $0.id == selected } }
  var reincludeSelections = [String:(record:Int64,digests:[String])](), draftRevisions = [String:UUID]()
  var projectContentEpoch = UUID(), messageRequestID = UUID(), messages = [(id:String,sourceHash:String?)]()
  var queuedAttachments = [ChatAttachment](), pendingAttachment: ChatAttachment?, attachmentQueueRevision: String?
  var attachmentBusy = false, attachmentsLoaded = true, attachmentSelection: String?, screenshotCapture: String?, mediaStarting = false, mediaCallID: String?
  let themeSurface = Color.gray, themeTint = Color.blue
  var confirmFixtureRemoval = false
  func modelInUse(_ id:String) -> Bool { runningModelIDs.contains(id) }
  func resetImportReview() { configImportPlan = nil }
  func isDeferredModelReview(_ r:ModelSwitchReview) -> Bool { false }
  func markDeferredModelReview(_ r:ModelSwitchReview) { fatalError() }
  func finishDeferredModelReview(_ r:ModelSwitchReview) {}
  func clearCredentialFailure(chat:String,model:String) {}
  func reload() {}
  func showSettings(_ s:String,using:OpenSettingsAction) { fatalError() }
  func workspaceRequest<T:Decodable>(_ body:[String:Any], as type:T.Type, completion:(WorkspaceReply<T>)->Void) {
    let payload = String(decoding:try! JSONSerialization.data(withJSONObject:body),as:UTF8.self)
    completion(decode(dc_workspace_request(handle!.raw,payload),as:WorkspaceReply<T>.self)!)
  }
  init(_ root:URL,_ principal:String = "local") {
    currentIdentity=Principal(id:principal)
    directory=root
    handle=NativeStoreReference(root,principal)
    acceptConfiguration(loadConfiguration(handle!)!)
  }
  @MainActor func draw<V:View>(_ content:V,_ label:String) {
    let view=content.environmentObject(self).environmentObject(SettingsModelCatalog()).frame(width:780)
    let host=NSHostingView(rootView:view)
    host.setFrameSize(host.fittingSize)
    host.layoutSubtreeIfNeeded()
    let bitmap=host.bitmapImageRepForCachingDisplay(in:host.bounds)!
    host.cacheDisplay(in:host.bounds,to:bitmap)
    precondition(bitmap.pixelsWide >= 500 && bitmap.pixelsHigh > 40)
    print("DRAW",label,bitmap.pixelsWide,bitmap.pixelsHigh)
  }
}

// 仅替换 URLSession 实际发送这一行。回调记录进入传输层次数，连模拟域名也不解析。
enum PricePeer {
  static var count = 0
  static var offline = false
  static func send(_ request:URLRequest) throws -> (AsyncStream<UInt8>,URLResponse) {
    count += 1
    precondition(request.url?.absoluteString=="https://models.dev/api.json" && request.httpMethod=="GET" &&
                 request.value(forHTTPHeaderField:"Authorization")==nil && request.httpBody==nil)
    if offline { throw URLError(.notConnectedToInternet) }
    let body=try Data(contentsOf:URL(fileURLWithPath:"price.json"))
    return (AsyncStream { stream in for byte in body { stream.yield(byte) }; stream.finish() },
       HTTPURLResponse(url:request.url!,statusCode:200,httpVersion:nil,headerFields:nil)!)
  }
}

extension WorkspaceStore {
  // 仅递归自身离屏视图，不能查询或驱动其他窗口。只触发合成界面的取消。
  @MainActor func pressCancel(_ review:ModelSwitchReview) async -> Bool {
    let v=NSHostingView(rootView:ModelSwitchView(review:review).environmentObject(self))
    let w=NSWindow(contentRect:NSRect(x:-5000,y:-5000,width:760,height:720),styleMask:.borderless,backing:.buffered,defer:false)
    w.isReleasedWhenClosed=false
    w.contentView=v
    v.layoutSubtreeIfNeeded()
    defer { w.contentView=nil; w.close() }
    precondition(!w.isVisible)
    try? await Task.sleep(nanoseconds:200_000_000)
    v.layoutSubtreeIfNeeded()
    v.displayIfNeeded()
    func cancelButton(_ view:NSView) -> NSButton? {
      if let button=view as? NSButton {
        print("E03 local button",button.title,button.identifier?.rawValue ?? "")
        if button.title=="取消" || button.accessibilityIdentifier()=="model.switch.cancel" {return button}
      }
      for subview in view.subviews { if let result=cancelButton(subview) {return result} }
      return nil
    }
    if let button=cancelButton(v) {
      precondition(!w.isVisible)
      button.performClick(nil)
      print("E03 NSButton.performClick hidden",!w.isVisible,button.title)
      return true
    }
    var found=[String]()
    func visit(_ node:NSObject,_ depth:Int) -> Bool {
      guard depth<24 else {return false}
      if node.responds(to:NSSelectorFromString("accessibilityIdentifier")),
         let id=node.value(forKey:"accessibilityIdentifier") as? String {
        found.append(id)
        if id=="model.switch.cancel", let button=node as? NSAccessibilityProtocol {
          return button.accessibilityPerformPress()
        }
      }
      if node.responds(to:NSSelectorFromString("accessibilityChildren")),
         let children=node.value(forKey:"accessibilityChildren") as? [NSObject] {
        for child in children where visit(child,depth+1) {return true}
      }
      return false
    }
    let pressed=visit(v,0)
    print("E03 AX hidden",!w.isVisible,"cancel",pressed,"ids",found.prefix(14))
    return pressed
  }
}
