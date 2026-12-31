import Foundation
// 只用本进程的值类型和计数器，不导入系统授权框架。
struct LAError:Error {
  enum Code {case userCancel, userFallback, authenticationFailed, systemCancel}
  let code:Code
}
enum AuthPolicy {case deviceOwnerAuthenticationWithBiometrics}
enum Bio {case touchID}
final class LAContext {
  static var reply=LAError.Code.userCancel
  static var calls=0
  var localizedFallbackTitle:String?
  var biometryType=Bio.touchID
  func canEvaluatePolicy(_ p:AuthPolicy,error:Int?)->Bool {true}
  func evaluatePolicy(_ p:AuthPolicy,localizedReason:String,completion:(Bool,Error?)->Void){
    LAContext.calls+=1
    completion(false,LAError(code:LAContext.reply))
  }
}
func dc_macos_guest_admin_member()->Int32 {1}
typealias AuthorizationRef=Int
enum Flag {case destroyRights,interactionAllowed,extendRights}
struct AuthorizationItem {let name:UnsafePointer<CChar>;let valueLength:Int;let value:Int?;let flags:Int}
struct AuthorizationRights {let count:Int;let items:UnsafeMutablePointer<AuthorizationItem>}
let errAuthorizationSuccess=0
var issued=0,freed=0,requested=0
func AuthorizationCreate(_ a:Int?,_ b:Int?,_ c:[Flag],_ out:inout Int?)->Int {issued+=1;out=7;return 0}
func AuthorizationFree(_ auth:Int,_ flags:[Flag]){precondition(auth==7 && flags==[.destroyRights]);freed+=1}
func AuthorizationCopyRights(_ auth:Int,_ rights:inout AuthorizationRights,_ x:Int?,_ flags:[Flag],_ y:Int?)->Int{
  precondition(auth==7 && rights.count==1 && String(cString:rights.items.pointee.name)=="system.privilege.admin")
  requested+=1
  return -1
}
// ADMIN
// CENTER
@MainActor final class WorkspaceStore {
  let queue=DispatchQueue(label:"owned")
  var guestLocked=true,guestPending=false
  func finishLeavingGuest(){fatalError("拒绝后不能解锁")}
  var notificationPending=false,notificationRequestID=UUID(),notificationStatus="",identityEpoch=1
  struct Preferences {var notifyOnCompletion=false}
  var generalPreferences=Preferences(),saved:[Bool]=[]
  func saveSettings(){saved.append(generalPreferences.notifyOnCompletion)}
// LEAVE
// NOTIFY
}
@main struct SystemTest {
  @MainActor static func main() async {
    let path=CommandLine.arguments[1]
    precondition(verifyGuestAdmin(nil)==0 && LAContext.calls==0)
    let s=WorkspaceStore()
    func drain() async {try! await Task.sleep(nanoseconds:40_000_000)}
    let center=UNUserNotificationCenter.current()
    s.setCompletionNotifications(true)
    s.refreshNotificationStatus()
    precondition(center.queries.isEmpty && center.requests.count==1)
    center.requests.removeFirst()(false,nil)
    await drain()
    precondition(s.saved==[false] && !s.notificationPending && s.notificationStatus.contains("未允许"))
    s.setCompletionNotifications(true)
    center.requests.removeFirst()(true,LAError(code:.systemCancel))
    await drain()
    precondition(s.saved==[false,false] && s.notificationStatus.contains("无法请求"))
    s.setCompletionNotifications(true)
    s.setCompletionNotifications(false)
    center.requests.removeFirst()(true,nil)
    await drain()
    precondition(s.saved==[false,false,false] && !s.generalPreferences.notifyOnCompletion)
    s.setCompletionNotifications(true)
    s.identityEpoch+=1
    center.requests.removeFirst()(true,nil)
    await drain()
    precondition(s.saved.count==3 && !s.generalPreferences.notifyOnCompletion)
    print("PASS notification denied and error save false; late grant after disable or epoch change ignored")
    for value in [LAError.Code.userCancel,.systemCancel,.authenticationFailed,.userFallback] {
      LAContext.reply=value
      s.leaveGuest()
      s.leaveGuest()
      for _ in 0..<40 where s.guestPending {await drain()}
      precondition(!s.guestPending && s.guestLocked)
    }
    precondition(LAContext.calls==4 && issued==1 && requested==1 && freed==1)
    print("PASS guest remains locked, no fallback on cancel/failure, explicit password fallback denied, 1/1 rights destroyed")
    await withCheckedContinuation { (done:CheckedContinuation<Void,Never>) in
      s.queue.async {
        let cat=dc_identity_open(path)!
        defer{dc_identity_close(cat);done.resume()}
        func take(_ raw:UnsafeMutablePointer<CChar>?)->String{
          let raw=raw!
          defer{dc_free(raw)}
          return String(cString:raw)
        }
        func snapshot()->String {take(dc_identity_request(cat,#"{"op":"list"}"#))}
        let before=snapshot()
        precondition(before.contains("local"))
        for code in [LAError.Code.userCancel,.userFallback] {
          LAContext.reply=code
          let reply=take(dc_guest_manage(cat,"create","",0,"isolated",0,verifyGuestAdmin,nil))
          precondition(reply.contains("guest_change_denied") && before==snapshot())
          print("PASS debug dylib guest.create rejected",code,reply)
        }
        precondition(LAContext.calls==6 && requested==2 && issued==freed)
      }
    }
  }
}
