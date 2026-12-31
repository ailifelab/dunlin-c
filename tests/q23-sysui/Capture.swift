import Foundation
protocol SCContentSharingPickerObserver {}
struct SCStream {}
struct SCContentFilter { var contentRect=(width:2000,height:1000);let pointPixelScale=1 }
enum Mode:Hashable {case singleWindow,singleDisplay}
struct SCContentSharingPickerConfiguration {var allowedPickerModes:Set<Mode>=[];var allowsChangingSelectedContent=true}
final class SCContentSharingPicker {
  static let shared=SCContentSharingPicker()
  var defaultConfiguration=SCContentSharingPickerConfiguration()
  weak var current:ScreenshotCapture?
  var isActive=false, added=0, removed=0
  func add(_ obj:ScreenshotCapture){precondition(current==nil);current=obj;added+=1}
  func remove(_ obj:ScreenshotCapture){precondition(current===obj);current=nil;removed+=1}
  func present(){precondition(isActive && !defaultConfiguration.allowsChangingSelectedContent)}
}
enum UTTypeReference {case png}
typealias UTType=UTTypeReference
final class SCScreenshotConfiguration {
  enum Range {case sdr}
  var width=0,height=0,showsCursor=true,ignoreShadows=false,dynamicRange=Range.sdr,contentType=UTType.png
}
enum SCScreenshotManager {
  static var pending:((Data?,Error?)->Void)?
  static var requests=0
  static func captureScreenshot(contentFilter:SCContentFilter,configuration:SCScreenshotConfiguration,reply:@escaping(Data?,Error?)->Void){
    precondition(configuration.width==1024 && configuration.height==512 && !configuration.showsCursor)
    requests+=1; pending=reply
  }
}
// CAPTURE
@MainActor final class WorkspaceStore {
  struct Chat {let active=false}
  var selectedChat:Chat?=Chat(),selected:String?="chat",identityEpoch=1
  var selectedChatBusy=false,creatingChat=false,switchingModel=false,workspaceTransitioning=false
  var attachmentBusy=false,attachmentsLoaded=true,attachmentSelection:Int?,screenshotCapture:ScreenshotCapture?
  var attachmentError="",attachmentRequestID=UUID(),fileDropGeneration=UUID()
  var pendingAttachment:String?="existing",queuedAttachments=["queued"],attachmentQueueRevision:String?="r1"
  func previewAttachmentBytes(_ bytes:Data,name:String,origin:String){fatalError("拒绝后不能进入预览")}
// ATTACH
}
@main struct CaptureTest {
  @MainActor static func main() async throws {
    let dir=CommandLine.arguments[1], db=dc_open(dir)!
    precondition(dc_bind_identity(db,"local") != 0 && dc_add_chat(db,"chat","fixture",dir) != 0)
    func request(_ db:OpaquePointer,_ op:String,_ fields:[String:Any]=[:])->Any {
      var body=fields;body["op"]=op
      if op != "chats.update" {body["chat"]="chat"}
      let json=try! JSONSerialization.data(withJSONObject:body)
      let ptr=dc_workspace_request(db,String(decoding:json,as:UTF8.self))!
      defer{dc_free(ptr)}
      let reply=try! JSONSerialization.jsonObject(with:Data(bytes:ptr,count:strlen(ptr))) as! NSDictionary
      precondition(reply["ok"] as? Bool==true,"操作失败 "+op)
      return reply["data"] ?? NSNull()
    }
    let file=URL(fileURLWithPath:dir).appendingPathComponent("existing.txt")
    try Data("fixture".utf8).write(to:file)
    _=request(db,"attachments.stageFile",["path":file.path,"format":"text"])
    _=request(db,"chats.update",["id":"chat","field":"draft","value":"untouched"])
    func snapshot(_ db:OpaquePointer)->NSArray{
      [request(db,"attachments.pendingList"),request(db,"permissions.get"),request(db,"chats.metadata",["id":"chat"])]
    }
    let before=snapshot(db)
    let s=WorkspaceStore(), picker=SCContentSharingPicker.shared
    let denied=NSError(domain:"fixture",code:1,userInfo:[NSLocalizedDescriptionKey:"拒绝"])
    func begin()->ScreenshotCapture {
      s.captureScreenshot()
      let c=s.screenshotCapture!
      s.captureScreenshot()
      precondition(c===s.screenshotCapture && !s.canEditAttachment)
      return c
    }
    func settled(_ desc:String){
      precondition(s.canEditAttachment && s.screenshotCapture==nil && !picker.isActive && picker.added==picker.removed)
      precondition(s.attachmentError==desc && s.pendingAttachment=="existing" && s.queuedAttachments==["queued"] && s.attachmentQueueRevision=="r1")
      precondition(snapshot(db)==before)
    }
    func drain() async {try! await Task.sleep(nanoseconds:30_000_000)}
    let a=begin()
    a.contentSharingPicker(picker,didCancelFor:nil)
    await drain()
    settled("")
    let b=begin()
    a.contentSharingPickerStartDidFailWithError(denied)
    a.contentSharingPicker(picker,didUpdateWith:SCContentFilter(),for:nil)
    await drain()
    precondition(s.screenshotCapture===b && SCScreenshotManager.requests==0)
    b.contentSharingPickerStartDidFailWithError(denied)
    await drain()
    settled("拒绝")
    print("PASS picker cancel, stale callbacks, startup denial, no preview or request")
    let c=begin()
    c.contentSharingPicker(picker,didUpdateWith:SCContentFilter(),for:nil)
    c.contentSharingPicker(picker,didUpdateWith:SCContentFilter(),for:nil)
    await drain()
    precondition(SCScreenshotManager.requests==1)
    SCScreenshotManager.pending!(nil,denied)
    await drain()
    settled("拒绝")
    let d=begin()
    d.contentSharingPicker(picker,didUpdateWith:SCContentFilter(),for:nil)
    await drain()
    d.cancel();d.cancel()
    SCScreenshotManager.pending!(nil,denied)
    await drain()
    settled("")
    let e=begin()
    s.identityEpoch+=1;s.selected="other";s.resetAttachments()
    e.contentSharingPickerStartDidFailWithError(denied)
    await drain()
    precondition(s.attachmentError.isEmpty && s.screenshotCapture==nil && picker.added==5 && picker.removed==5)
    dc_close(db)
    let reopened=dc_open(dir)!
    precondition(snapshot(reopened)==before)
    dc_close(reopened)
    print("PASS duplicate selection, capture denial, repeated cancel, late failure, identity reset, 5/5 observers removed, attachment/draft/permissions unchanged after reopen")
  }
}
