import Foundation
import Security
final class LAContext {var interactionNotAllowed=false}
// VAULT
enum SettingsValidation {
// SECRET
}
struct Provider:Equatable {
  let id="one",keychainID="ref-one",authentication="bearer"
}
@MainActor final class State {
  var providers=[Provider()]
  var identityEpoch=1,configRevision=4
}
@MainActor final class Editor {
  let store=State(),draft=Provider(),original=Provider()
  let isNew=false,ownerEpoch=1,credentialMaintenancePending=false
  var credentialRead:UUID?,credentialSave:UUID?,secretTarget:Int?,credentialTarget:Int?=1
  var secret="",originalSecret:String?,credentialIssue:ModelCredentialError?,loaded=false,error=""
// EDITOR
  func read(_ interaction:Bool) async {
    readExistingSecret(allowInteraction:interaction)
    for _ in 0..<200 where credentialRead != nil {try! await Task.sleep(nanoseconds:5_000_000)}
    precondition(credentialRead==nil)
  }
  func test() async {
    let id=draft.keychainID
    items[id]="synthetic-only"
    let saved=items
    loadSecret()
    precondition(secret.isEmpty && originalSecret==nil && reads.isEmpty)
    readStatus=errSecAuthFailed
    await read(false)
    precondition(credentialIssue?.requiresAuthorization==true && interactive.isEmpty)
    let callsBeforeRetry=reads.count
    await read(true)
    precondition(reads.count==callsBeforeRetry && interactive.isEmpty)
    await read(false)
    guard case .unavailable(errSecInteractionNotAllowed)?=credentialIssue else {fatalError()}
    precondition(secret.isEmpty && originalSecret==nil && interactive.isEmpty)
    print("PASS first denied read has no secret or originalSecret")
    readStatus=errSecSuccess
    await read(false)
    precondition(secret==items[id] && originalSecret==items[id] && !secretChanged && !credentialConflict)
    readStatus=errSecAuthFailed
    await read(false)
    precondition(credentialIssue?.requiresAuthorization==true)
    await read(false)
    guard case .unavailable(errSecInteractionNotAllowed)?=credentialIssue else {fatalError()}
    precondition(items==saved && writes.isEmpty && interactive.isEmpty && reads.count==5 && store.configRevision==4)
    let retained = !secret.isEmpty || originalSecret != nil
    print(retained ? "FAIL" : "PASS","post-success silent denial: secretPresent",!secret.isEmpty,"originalPresent",originalSecret != nil,"writes",writes.count)
    loadSecret()
    precondition(secret.isEmpty && originalSecret==nil)
    print("PASS explicit editor reset clears both values")
    if retained { exit(1) }
  }
}
@main struct Test {
  @MainActor static func main() async {await Editor().test()}
}
