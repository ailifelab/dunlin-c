// 测试宿主保留注册表、凭据解析、配置提交和账号队列，仅补足视图的状态容器。
func readCredential(_ id: String, allowInteraction: Bool = false) -> Result<String?, ModelCredentialError> {
  var raw: UnsafeMutablePointer<CChar>?
  guard q23_read(id, &raw) != 0 else { return .failure(.unavailable(errSecDatabaseLocked)) }
  defer { dc_free(raw) }
  return .success(raw.map { String(cString: $0) })
}
func saveCredential(_ id: String, _ value: String, allowInteraction: Bool = true) -> Bool {
  q23_write(id, value.isEmpty ? nil : value) != 0
}
func writeCredential(_ id: String, _ value: String, allowInteraction: Bool) -> Result<Void, ModelCredentialError> {
  saveCredential(id, value, allowInteraction: allowInteraction) ? .success(()) : .failure(.denied)
}
func canMigrateModelCredential() -> Bool { true }
func deleteProviderCredential(_ reference: String) -> Bool { q23_remove(reference) != 0 }
func migrateModelCredential(_ reference: String) -> OSStatus {
  q23_migrate(reference) != 0 ? errSecSuccess : errSecAuthFailed
}
final class Callbacks: @unchecked Sendable {
  var cancelled = false
  func isCancelled() -> Bool { cancelled }
  func setNativeCancellation(_ closure: (() -> Void)?) { if cancelled { closure?() } }
}
struct NativeStoreReference { let raw: OpaquePointer }
struct TestIdentity { let id: String }
final class WorkspaceStore: ObservableObject {
  let directory: URL
  let lease: OpaquePointer
  let handle: NativeStoreReference?
  let configurationWorker: NativeStoreReference? = nil
  var currentIdentity: TestIdentity? = TestIdentity(id: "local")
  var identityEpoch: Int64 = 1
  var configRevision: Int64 = 0
  var profiles: [ModelProfile] = []
  var providers: [ProviderProfile] = []
  var modelIssues: [ModelConfigIssue] = []
  var connectionTests: [ProviderConnectionTest] = []
  var runningModelIDs: [String] = []
  var configSaving = false, checkingConnection = false
  var configurationWaitingForAdmission = false, managingConfigurationAvailable = true, configurationReady = false
  var profileID = "", defaultProfileID = ""
  let queue = DispatchQueue(label: "q23.vault")
  let configurationQueue = DispatchQueue(label: "q23.config")
  func saveSettings() {}
  func configurationError(_ value: String?) -> String { value ?? "storage" }
  func decode<T: Decodable>(_ raw: UnsafeMutablePointer<CChar>?, as: T.Type) -> T? {
    guard let raw else { return nil }
    defer { dc_free(raw) }
    return try? JSONDecoder().decode(T.self, from: Data(String(cString: raw).utf8))
  }
  init(_ url: URL) {
    directory = url
    precondition(url.path.hasPrefix(ProcessInfo.processInfo.environment["VWORK"]! + "/tmp/dl-accounts-"))
    lease = dc_identity_open(url.path)!
    handle = NativeStoreReference(raw: dc_open(url.path)!)
    precondition(dc_bind_identity(handle!.raw, "local") != 0)
    acceptConfiguration(loadConfiguration(handle!)!)
  }
  func close() {
    precondition(!configSaving && !checkingConnection)
    dc_close(handle!.raw)
    dc_identity_close(lease)
  }
}
final class Feedback {
  var issue = "", configurationIssue = ""
  var callbacks = 0
}
protocol Panel { var feedback: Feedback { get } }
extension Panel {
  var issue: String { get { feedback.issue } nonmutating set { feedback.issue = newValue } }
  var configurationIssue: String { get { feedback.configurationIssue } nonmutating set { feedback.configurationIssue = newValue } }
  func onSaved(_ value: ProviderProfile) { feedback.callbacks += 1 }
}
struct PlanPanel: Panel {
  let store: WorkspaceStore
  let account: PlanAccountStore
  let feedback = Feedback()
  var kind: String { account.kind }
  var providerID: String { kind + "-account" }
  func submit() { save() }
}
struct DeepPanel: Panel {
  let store: WorkspaceStore
  let account: DeepSeekAccountStore
  let feedback = Feedback()
  func submit() { installModel() }
}
struct SelectionPanel: Panel {
  let store: WorkspaceStore
  let provider: ProviderProfile
  let feedback = Feedback()
  let catalog = SettingsModelCatalog()
  var key: SettingsModelCatalog.Key { .init(provider, epoch: store.identityEpoch) }
  var loading: Bool { catalog.loading(key) }
  var choices: [ProviderModelChoice] { catalog.choices(key) }
  var existing: [ModelProfile] { store.profiles.filter { $0.providerID == provider.id } }
  var selectedKeys = Set<SettingsModelCatalog.ModelKey>()
  func submit() { save() }
}
