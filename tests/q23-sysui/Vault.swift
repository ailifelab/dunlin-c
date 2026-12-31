import Foundation
import Security
final class LAContext { var interactionNotAllowed=false }
// 删除仅计数，拒绝时不能更改内存中的原项目。
var deletes=0
func dc_macos_vault_delete_migrated(_ options:inout dc_macos_vault,_ group:String?,_ id:String)->Int {
  verify(options,group!)
  deletes+=1
  options.status=Int(errSecAuthFailed)
  return 0
}
// VAULT
@main struct VaultTest {
  static func main() throws {
    let dir=CommandLine.arguments[1]
    let db=dc_open(dir)!
    precondition(dc_bind_identity(db,"local") != 0)
    func call(_ db:OpaquePointer,_ json:String)->NSDictionary {
      let p=dc_workspace_request(db,json)!
      defer {dc_free(p)}
      let result=try! JSONSerialization.jsonObject(with:Data(bytes:p,count:strlen(p))) as! NSDictionary
      precondition(result["ok"] as? Bool == true)
      return result
    }
    let list=#"{"op":"config.list"}"#
    _=call(db,#"{"op":"config.save","revision":0,"providers":[{"id":"one","name":"Fixture","endpoint":"https://fixture.invalid/v1","protocolName":"chat","authentication":"bearer","credentialRevision":4,"credentialID":"ref-one"}],"models":[]}"#)
    let before=call(db,list)
    let id="ref-one"
    items=[id:"synthetic-only"]
    let prior=items
    precondition((try? readCredential(id).get())==items[id])
    readStatus=errSecAuthFailed
    guard case .failure(.unavailable(errSecInteractionNotAllowed))=readCredential(id) else {fatalError()}
    precondition(interactive.isEmpty && reads.count==2)
    guard case .failure(.unavailable(errSecInteractionNotAllowed))=readCredential(id,allowInteraction:true) else {fatalError()}
    precondition(reads.count==2 && interactive.isEmpty)
    for _ in 0..<3 {
      guard case .failure(.unavailable(errSecInteractionNotAllowed))=readCredential(id) else {fatalError()}
    }
    precondition(interactive.isEmpty && reads.count==5 && writes.isEmpty)
    print("PASS prior success not cached, interactive retry blocked, repeated read silent")
    readStatus=errSecUserCanceled
    guard case .failure(.cancelled)=readCredential(id,allowInteraction:false) else {fatalError()}
    writeStatus=errSecAuthFailed
    guard case .failure(.unavailable(errSecInteractionNotAllowed))=writeCredential(id,"synthetic-new",allowInteraction:false) else {fatalError()}
    writeStatus=errSecUserCanceled
    guard case .failure(.cancelled)=writeCredential("stage","synthetic-new",allowInteraction:false) else {fatalError()}
    precondition(!deleteProviderCredential(id) && deletes==1 && interactive.isEmpty && writes==[id,"stage"] && items==prior)
    entitled=false
    let count=reads.count
    guard case .failure(.unavailable(errSecMissingEntitlement))=readCredential(id) else {fatalError()}
    precondition(reads.count==count && call(db,list)==before)
    dc_close(db)
    let reopened=dc_open(dir)!
    precondition(call(reopened,list)==before)
    dc_close(reopened)
    print("PASS cancelled read, rejected replacement, cancelled staged write, rejected delete, missing entitlement, unchanged config after reopen")
  }
}
