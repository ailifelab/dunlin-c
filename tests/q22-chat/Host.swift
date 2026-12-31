import Foundation
import CDesktop

// 只替代窗口和未使用的附件控制，真实队列方法、串行工作线程和原生存储均参与检查。
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool
  let error: String?
  let data: T?
}
final class Handle: @unchecked Sendable {
  let raw: OpaquePointer
  init(_ path: String) { raw = dc_open(path)! }
  deinit { dc_close(raw) }
}
@MainActor final class WorkspaceStore {
  let directory: URL
  var handle: Handle?
  var selected: String? = "a"
  var identityEpoch: Int64 = 1
  var pendingIdentitySwitch: String?
  var terminating = false, guestLocked = false
  var followupChecks = [String:UUID]()
  var followupQueues = [String:(epoch:Int64,queue:ChatFollowupQueue)]()
  var followupSubmissions = [String:ChatFollowupSubmission]()
  var followupRetrySubmissions = [String:ChatFollowupSubmission]()
  var futureChatPermissions = [String:FutureChatPermission]()
  var followupEdits = [String:(epoch:Int64,token:UUID)]()
  var draft = "", error = ""
  var draftRevisions = [String:UUID](), drafts = [String:String]()
  let draftQueue = DispatchQueue(label:"q22.chat")
  var draftSave: DispatchWorkItem?
  var attachmentQueueRevision: String?
  struct Attachment { let id: String }
  var pendingAttachment: Attachment?
  var queuedAttachments = [Attachment]()
  init(_ root: URL) { directory = root; handle = Handle(root.path) }
  func rememberDefaultPermission(_ mode:String) { fatalError() }
  func reloadPendingAttachment() { fatalError() }
  func persistDraft(_ chat:String,text:String? = nil) { fatalError() }
  nonisolated func decode<T:Decodable>(_ raw:UnsafeMutablePointer<CChar>?,as:T.Type) -> T? {
    guard let raw else { return nil }
    defer { dc_free(raw) }
    return try? JSONDecoder().decode(T.self,from:Data(bytes:raw,count:strlen(raw)))
  }
}
