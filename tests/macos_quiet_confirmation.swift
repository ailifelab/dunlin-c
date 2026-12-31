import Foundation
import Security

// 替代模态窗口并模拟等待确认期间收到的主线程事件。绝不显示窗口或接入真实凭据。
enum Reply { case alertFirstButtonReturn, cancel }
final class FakeButton { var keyEquivalent = "\r" }
final class FakeWindow { var defaultButtonCell: Int? = 1 }
final class NSAlert {
  static var onShow: () -> Reply = { .cancel }
  static var shown = 0
  var messageText = "", informativeText = ""
  var buttons = [FakeButton]()
  let window = FakeWindow()
  func addButton(withTitle title: String) { buttons.append(FakeButton()) }
  func runModal() -> Reply {
    precondition(buttons.count == 2 && buttons[0].keyEquivalent.isEmpty && window.defaultButtonCell == nil)
    precondition(informativeText.contains("macOS") && informativeText.contains("钥匙串"))
    Self.shown += 1
    return Self.onShow()
  }
}
func canMigrateCredentialForCommand() -> Bool { true }
func canMigrateModelCredential() -> Bool { true }
var imports = [String]()
func migrateCredentialForCommand(_ id: String) -> OSStatus { imports.append("shared/" + id); return errSecSuccess }
func migrateModelCredential(_ id: String) -> OSStatus { imports.append("local/" + id); return errSecSuccess }
struct Provider: Equatable { let id = "one", name = "合成服务", keychainID = "key1" }
final class Account {
  var working = false, signedIn = false
  var state: Account { self }
  var phase = "idle"
  func perform(_ op: String, migrateStoredAccount: Bool) {
    precondition(op == "status" && migrateStoredAccount)
    if !working && !signedIn { imports.append("login") }
  }
}
final class Store {
  var deepSeek = Account()
  var providers = [Provider()]
  var identityEpoch = 1, configRevision = 4, managingConfigurationAvailable = true, busy = false
  func authorizationSessions() -> Store { self }
}
final class Panel {
  let store = Store(), original = Provider()
  var account: Account
  init() { account = store.deepSeek }
  var editorInstance = UUID(), ownerEpoch = 1, commandCredentialAuthorized = false, error = ""
  var credentialSave: UUID?, credentialRead: UUID?, credentialMigration: UUID?, credentialDeletion: UUID?
  var testing = false, credentialDeleted = false
  var hasActiveCredentialDependents = false
  func ready() -> Bool {
    credentialRead == nil && credentialSave == nil && !testing && store.providers.contains(original)
  }
  func onMigrated() {}
  // 隔离模态确认期间的变更，归属检查与存储在独立的窗口验收中覆盖。
  func performCredentialMaintenance(_ action: @escaping (String) -> OSStatus, completion: @escaping (OSStatus?) -> Void) {
    let key = original.keychainID
    DispatchQueue.main.async { completion(action(key)) }
  }
  // PROVIDER
  func click(_ name: String) {
    if name != "login" { authorizeCredentialMigration(shared: name == "shared"); return }
    // LOGIN
  }
  @MainActor func waitForFinish() async {
    for _ in 0..<250 where credentialMigration != nil { try! await Task.sleep(nanoseconds: 2_000_000) }
    precondition(credentialMigration == nil)
  }
}
@main struct Confirm {
  @MainActor static func main() async {
    var failures = 0
    for name in ["login", "local", "shared"] {
      for event in ["cancel", "identity", "replace", "revision", "confirm"] {
        let panel = Panel()
        let before = NSAlert.shown
        imports = []
        NSAlert.onShow = {
          switch event {
          case "cancel": return .cancel
          case "identity": panel.store.identityEpoch += 1
          case "replace":
            panel.store.deepSeek = Account()
            panel.editorInstance = UUID()
          case "revision":
            panel.store.configRevision += 1
            panel.account.signedIn = true
          default: break
          }
          return .alertFirstButtonReturn
        }
        panel.click(name)
        await panel.waitForFinish()
        let expected = event == "confirm" ? [name == "login" ? "login" : name + "/key1"] : []
        let ok = NSAlert.shown == before + 1 && imports == expected
        print(ok ? "PASS" : "FAIL", "confirmation", name, event)
        if !ok { failures += 1 }
      }
    }
    if failures != 0 { exit(1) }
  }
}
