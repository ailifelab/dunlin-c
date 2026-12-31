// 只替代 SwiftUI 持有的本地编辑状态；草稿校验、钥匙串暂存和提交函数取自生产文件。
@propertyWrapper final class Cell<T> {
  var wrappedValue: T
  init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}
struct Editor {
  let store: WorkspaceStore
  let original: ProviderProfile
  let isNew: Bool
  let editorInstance = UUID()
  let ownerEpoch: Int64
  let credentialMaintenancePending = false, testing = false
  @Cell var draft: ProviderProfile
  @Cell var ofmFile: URL? = nil
  @Cell var ofmEndpoint: String? = nil
  @Cell var ofmAddress = ""
  @Cell var showingOFMAddress = false
  @Cell var plannedCredentialID: String? = nil
  @Cell var credentialSave: UUID? = nil
  @Cell var credentialRead: UUID? = nil
  @Cell var credentialIssue: ModelCredentialError? = nil
  @Cell var secretTarget: EditorCredentialTarget? = nil
  @Cell var secret = ""
  @Cell var originalSecret: String? = nil
  @Cell var error = ""
  @Cell var confirmedDestination: String? = nil
  @Cell var loaded = true
  @Cell var saveRequiresAuthorization = false
  @Cell var saved = false
  @Cell var closed = false
  init(_ store: WorkspaceStore, _ value: ProviderProfile) {
    self.store = store
    original = value
    isNew = !store.providers.contains { $0.id == value.id }
    ownerEpoch = store.identityEpoch
    draft = value
  }
  func onSaved(_ value: ProviderProfile) { precondition(value.id == original.id); saved = true }
  func onClose() { closed = true }
  func prepare(_ value: String) { editSecret(value) }
  func loadOFM(_ file: URL, _ address: String?) { ofmFile = file; readOFM(address: address) }
  func submit() {
    save(allowInteraction: false)
    until { credentialSave == nil && !store.configSaving }
  }
}

extension ProviderUsageView {
  static func exercise(_ profile: ModelProfile, _ directory: URL, _ kind: String, _ mode: String, _ status: Int) {
    let request = Query(providerID: profile.providerID ?? profile.id, standalone: profile.providerID == nil,
      endpoint: profile.endpoint, authentication: profile.authentication ?? "auto", credential: profile.keychainID,
      credentialRevision: profile.credentialRevision, directory: directory, epoch: 1, checkingPlan: false,
      signedIn: nil, expires: nil, currentAccountCredential: mode == "mismatch" ? "changed" : nil, refresh: 0)
    let receipt = fetch(profile, request: request)
    if mode != "usage" || status != 200 {
      check(receipt.snapshot == nil && !receipt.issue.isEmpty && !receipt.issue.contains("fixture-private-"),
            "usage refusal or failure without snapshot or raw error")
      if mode == "mismatch" { check(receipt.issue.contains("已更改"), "account changed before query") }
      else if status == 401 || status == 403 { check(receipt.issue.contains("未获授权"), "denied") }
      else if status == 429 { check(receipt.issue.contains("限流"), "limited") }
      else if status == 0 { check(receipt.issue.contains("未收到"), "transport") }
      return
    }
    let response = receipt.snapshot
    check(receipt.issue.isEmpty && response?.displayRows.count == 1, "one public usage row")
    if kind == "chatgpt" || kind == "kimi" {
      check(response?.windows?.first?.remainingPercent == 75, "remaining 75 percent")
    } else {
      let expected = ["deepseek": "39", "api": "37", "solo": "38"][kind]
      check(response?.balances?.first?.amount == expected && response?.balances?.first?.currency == "CNY",
            "correct official balance and currency")
    }
  }
}

func probes(_ store: WorkspaceStore, _ kind: String, _ mode: String, _ status: Int) {
  let shortcut = kind == "solo"
  let provider = store.providers.first
  let model = shortcut ? store.profiles.first! : provider!.applying(to: ModelProfile())
  let revision = store.configRevision
  switch mode {
  case "check", "blocked":
    let result = modelCredential(model, directory: store.directory, allowInteraction: false, allowAccountRefresh: false)
    switch result {
    case .success(let value):
      check(mode == "check" && value.isEmpty == (kind == "none"), "local check resolves exact credential class")
    case .failure(let issue):
      check(mode == "blocked" && !issue.localizedDescription.isEmpty, "missing, locked or stale credential refused")
    }
  case "usage", "mismatch", "deny-usage":
    ProviderUsageView.exercise(model, store.directory, kind, mode, status)
  case "history":
    let row = store.connectionTests.first
    check(row?.model == provider?.testModel && row?.providerID == provider?.id && row?.httpStatus == status &&
          row?.status == (status == 200 ? "passed" : "failed"), "CLI test result read by Swift after restart")
  case "test", "deny-test":
    let old = store.connectionTests.map(\.id)
    var done = false
    store.testProvider(provider!, secret: nil, cancel: Callbacks()) { reply, message in
      if mode == "deny-test" {
        check(reply == nil && message?.isEmpty == false && store.connectionTests.map(\.id) == old,
              "refused before generation and history write")
      } else {
        check(message == nil && reply?.httpStatus == status && reply?.status == (status == 200 ? "passed" : "failed") &&
              reply?.model == provider?.testModel && store.connectionTests.first?.id == reply?.id &&
              store.connectionTests.map(\.id) != old && reply?.message.contains("fixture-private-") == false,
              "test request, projected result and new history")
      }
      done = true
    }
    until { done }
  default: preconditionFailure()
  }
  check(store.loadConfiguration(store.handle!)!.revision == revision, "probe unchanged revision")
}

func credentials(_ store: WorkspaceStore, _ mode: String, _ target: String, _ number: Int) {
  let revision = store.configRevision
  let file = store.directory.deletingLastPathComponent().appendingPathComponent("settings.json")
  let api = ProviderProfile(id: target, name: target, endpoint: "http://127.0.0.1:39721/v1", protocolName: "chat",
                            authentication: "bearer")
  let provider = store.providers.first { $0.id == target }
  let model = store.profiles.first { $0.id == target } ?? provider?.applying(to: ModelProfile())
  let editor = Editor(store, provider ?? api)
  let value = number == 4 ? "ofm-" + String(repeating: "a", count: 32) : "synthetic-private-\(number)"
  switch mode {
  case "save", "fail-save", "retarget":
    editor.prepare(value)
    if mode == "retarget" { editor.draft.endpoint = "http://127.0.0.1:39722/v1" }
    editor.submit()
    if mode == "save" {
      check(editor.saved && editor.closed && editor.error.isEmpty && store.configRevision == revision+1 &&
            store.providers.first { $0.id == target }?.credentialRevision == (provider?.credentialRevision ?? 0)+1,
            "editor staged new item and committed one revision")
    } else {
      check(!editor.saved && !editor.closed && store.configRevision == revision && (mode == "retarget" || !editor.error.isEmpty),
            "editor discarded conflicting draft or failed write")
    }
  case "ofm", "refuse-file", "refuse-address":
    editor.loadOFM(file, mode == "refuse-address" ? "https://example.invalid/v1" : nil)
    if mode != "ofm" {
      check(!editor.error.isEmpty && editor.secret.isEmpty && store.configRevision == revision, "OFM file or address refused")
    } else {
      check(editor.secret == value && editor.draft.endpoint == api.endpoint && editor.draft.retryPolicy?.mode == "normal",
            "OFM local route, token and policy")
      editor.submit()
      check(editor.saved && store.configRevision == revision+1, "OFM saved by editor")
    }
  case "load", "absent":
    let got = modelCredential(model!, directory: store.directory, allowInteraction: false, allowAccountRefresh: false)
    if case .success(let resolved) = got {
      check(mode == "load" && resolved == value, "Swift resolves exact saved value")
    } else {
      check(mode == "absent", "Swift refuses deleted or inaccessible key")
    }
  case "remove":
    check(deleteProviderCredential(model!.keychainID), "Swift deletes legacy and shared slots")
  case "migrate", "deny-migration":
    let result = migrateCredentialForCommand(model!.keychainID)
    check(result == (mode == "migrate" ? errSecSuccess : errSecUserCanceled), "Swift migration result")
  default: preconditionFailure()
  }
}
@main struct Native {
  static func main() {
    let args = CommandLine.arguments
    let env = ProcessInfo.processInfo.environment
    let root = URL(fileURLWithPath: env["Q21_ACCOUNTS_ROOT"]!).appendingPathComponent("profiles")
    let store = WorkspaceStore(root)
    defer { store.close() }
    if args.count == 4 { credentials(store, args[1], args[2], Int(args[3])!) }
    else { probes(store, env["Q23_KIND"]!, args[1], Int(env["Q23_HTTP"]!)!) }
  }
}
