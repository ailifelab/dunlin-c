import Foundation
import CDesktop

// 只给隔离回环服务提供合成数据。测试不允许访问真实账号、钥匙串或用户目录。
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool, error: String?, data: T?
}
// 使用原生模块的内存回调，任何写入、续期、真实网络或凭据交互都会使测试失败。
var planExpiry: Int64 = 0
var accountRequests = 0
var deepSeekStatus = 200
enum FixtureAccountAccess { case readOnly, renew }
func openPlanAccount(_ directory: URL, kind: String, access: FixtureAccountAccess) -> OpaquePointer? {
  precondition(access == .readOnly)
  var vault = dc_plan_vault(user: nil, load: { _, _, out in
    let value = """
      {"access_token":"synthetic-plan-token","refresh_token":"synthetic-refresh","generation":"0123456789abcdef","scope":"chatgpt.tokens.use.direct","expires_at":\(planExpiry)}
      """
    out?.pointee = strdup(value)
    return 1
  }, save: { _, _, _ in preconditionFailure("不得写入套餐凭据") })
  var peer = dc_plan_http(user: nil, request: { _, method, url, token, _, status in
    precondition(String(cString: method!) == "GET" && String(cString: url!).hasSuffix("/models"))
    precondition(String(cString: token!) == "synthetic-plan-token")
    accountRequests += 1
    status?.pointee = 200
    return strdup(#"{"data":[{"id":"kimi-for-coding"}],"models":[{"slug":"plan-a","visibility":"list"}]}"#)
  })
  return dc_plan_account_open(directory.path, kind, &vault, &peer)
}
func openDeepSeekAccount(_ directory: URL, access: FixtureAccountAccess) -> OpaquePointer? {
  precondition(access == .readOnly)
  var vault = dc_deepseek_vault(user: nil, load: { _, _, out in
    out?.pointee = strdup("synthetic-account-token")
    return 1
  }, save: { _, _, _ in preconditionFailure("不得写入账号凭据") })
  var peer = dc_deepseek_http(user: nil, request: { _, method, url, token, _, status in
    precondition(String(cString: method!) == "GET" && String(cString: url!).hasSuffix("/models"))
    precondition(String(cString: token!) == "synthetic-account-token")
    accountRequests += 1
    status?.pointee = deepSeekStatus
    return strdup(#"{"data":[{"id":"deepseek-flash"},{"id":"unknown"}]}"#)
  })
  return dc_deepseek_account_open(directory.path, &vault, &peer)
}

func accountReference(_ directory: URL, kind: String) -> String {
  if kind == "deepseek" {
    let handle = openDeepSeekAccount(directory, access: .readOnly)!
    let raw = dc_deepseek_account_request(handle, #"{"op":"status"}"#)!
    defer { dc_free(raw); dc_deepseek_account_close(handle) }
    let reply = try! JSONDecoder().decode(WorkspaceReply<DeepSeekAccountState>.self, from: Data(String(cString: raw).utf8))
    return reply.data!.credentialID
  }
  let handle = openPlanAccount(directory, kind: kind, access: .readOnly)!
  let raw = dc_plan_account_request(handle, #"{"op":"state"}"#)!
  defer { dc_free(raw); dc_plan_account_close(handle) }
  let reply = try! JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self, from: Data(String(cString: raw).utf8))
  return reply.data!.credentialID!
}
enum LocalIssue: Error { case unavailable }
var references: [String] = []
func modelCredential(_ profile: ModelProfile, directory: URL, allowInteraction: Bool,
                     allowAccountRefresh: Bool) -> Result<String, LocalIssue> {
  precondition(!allowInteraction && !allowAccountRefresh)
  precondition(profile.endpoint.hasPrefix("http://127.0.0.1:"))
  references.append(profile.keychainID)
  if profile.keychainID == "blocked" { return .failure(.unavailable) }
  precondition(profile.keychainID == "owned-reference" && profile.credentialRevision == 7)
  return .success("synthetic-inventory-value")
}
final class Callbacks {
  var stopped = false
  func isCancelled() -> Bool { stopped }
  func cancel() { stopped = true }
  var native: (() -> Void)?
  func setNativeCancellation(_ action: (() -> Void)?) { native = action }
}

// 下面的窗口、目录、表单只替代 SwiftUI 状态容器。请求、过滤和选择保存直接使用产品方法。
@MainActor final class CatalogStore {
  let directory: URL
  var identityEpoch: Int64 = 41
  var busy = false, hasChatRuns = false, managingConfigurationAvailable = true
  var providers: [ProviderProfile] = []
  var profiles: [ModelProfile] = []
  var defaultProfileID = ""
  init(_ directory: URL) { self.directory = directory }
  func saveSettings() {}
  func saveConfiguration(models: [ModelProfile], providers: [ProviderProfile], completion: (Bool, String) -> Void) {
    self.profiles = models
    self.providers = providers
    completion(true, "")
  }
  // SAVE_CHOICES
}
@MainActor final class CatalogWindow {
  let store: CatalogStore
  let modelCatalog = SettingsModelCatalog()
  var catalog: SettingsModelCatalog { modelCatalog }
  var savedConnection: SavedConnection?
  var scheduledCheck: (id: UUID, key: SettingsModelCatalog.Key)?
  var requestedCatalog: SettingsModelCatalog.Key?
  var providerID = "", pickingModels = false, focus: String?
  init(store: CatalogStore) { self.store = store }
  // WINDOW_CHECK
  // WINDOW_OPEN
  func exercise(_ provider: ProviderProfile) async {
    let prior = ProviderProfile(id: "already-configured", name: "之前的连接")
    store.providers = [prior, provider]
    providerID = prior.id
    savedConnection = SavedConnection(target: .provider(provider), epoch: store.identityEpoch)
    store.busy = true
    await checkSavedDirectory()
    precondition(references.isEmpty)
    store.busy = false
    await checkSavedDirectory()
    let key = savedKey!
    precondition(references == ["owned-reference"] && catalog.choices(key).count == 23)
    precondition(!String(reflecting: catalog.choices(key)).contains("synthetic-inventory-value"))
    print("PASS 保存服务商空闲后读取一次凭据、获取 23 个模型")
    requestedCatalog = key
    openRequestedCatalog()
    precondition(providerID == provider.id && pickingModels && focus == "settings.catalog" && requestedCatalog == nil)
    print("PASS 选择模型入口展开正确服务商并定位到目录")
    let picker = CatalogPicker(store: store, provider: provider, catalog: catalog)
    precondition(picker.listed(0).count == 8 && picker.listed(1).count == 8
      && picker.listed(2).count == 7 && picker.listed(2).last?.id == "model-23")
    picker.search = "model-23"
    precondition(picker.listed(0).map(\.id) == ["model-23"])
    print("PASS 模型页目录 8/8/7 分页，搜索命中末页，无需刷新")
    let previous = CatalogPicker(store: store, provider: prior, catalog: catalog)
    precondition(previous.listed(0).isEmpty)
    let sheet = CatalogField(store: store, profile: provider.applying(to: ModelProfile()), catalog: catalog)
    precondition(sheet.count == 23)
    sheet.secret = "synthetic-uncommitted"
    precondition(sheet.count == 0)
    sheet.secret = nil
    sheet.profile.credentialRevision = 8
    precondition(sheet.count == 0)
    print("PASS 手动添加可复用目录，改密钥、改版本或其他服务商不能复用")
    store.saveProviderModels(provider, choices: catalog.choices(key), selected: [.init(model: "model-23")]) { ok, _ in precondition(ok) }
    reconcileCatalog()
    let saved = store.providers.first { $0.id == provider.id }!
    precondition(saved.testModel == "model-23" && saved.keychainID == provider.keychainID
      && store.profiles.first?.model == "model-23" && store.profiles.first?.providerID == provider.id)
    savedConnection = SavedConnection(target: .provider(saved), epoch: store.identityEpoch)
    await checkSavedDirectory()
    savedConnection = SavedConnection(target: .model(store.profiles.first!), epoch: store.identityEpoch)
    await checkSavedDirectory()
    precondition(references == ["owned-reference"] && catalog.choices(key).count == 23)
    print("PASS 保存选择与同一服务商模型继续复用已取得目录，未重复读凭据")
    picker.search = ""
    sheet.profile = store.profiles.first!
    precondition(sheet.count == 23 && picker.listed(0).count == 8)
    let refresh = catalog.begin(key, refresh: true)!
    catalog.finish(refresh, ProviderModelInventory(ok: false, models: nil, error: "model_inventory_timeout"))
    store.hasChatRuns = true
    await checkSavedDirectory()
    store.hasChatRuns = false
    await checkSavedDirectory()
    precondition(references == ["owned-reference"] && picker.listed(0).map(\.id) == ["model-23"])
    precondition(catalog.choices(key).isEmpty && sheet.count == 0)
    print("PASS 刷新失败后仅显示已保存模型，忙闲切换不自动重试")
    store.identityEpoch += 1
    reconcileCatalog()
    requestedCatalog = key
    pickingModels = false
    openRequestedCatalog()
    precondition(!pickingModels && catalog.choices(key).isEmpty && savedKey == nil)
    print("PASS 换身份后清空目录，旧选择动作不会打开其他服务商")
  }
}
@MainActor final class CatalogPicker {
  let store: CatalogStore, provider: ProviderProfile, catalog: SettingsModelCatalog
  var search = ""
  init(store: CatalogStore, provider: ProviderProfile, catalog: SettingsModelCatalog) {
    self.store = store
    self.provider = provider
    self.catalog = catalog
  }
  // PICKER_ROWS
  func listed(_ page: Int) -> ArraySlice<SettingsModelCatalog.Row> { ModelListPage(rows, page: page).items }
}
@MainActor final class CatalogField {
  let store: CatalogStore, catalog: SettingsModelCatalog
  var profile: ModelProfile, secret: String?
  var useSavedDirectory = true
  let localChoices: [ProviderModelChoice] = []
  init(store: CatalogStore, profile: ModelProfile, catalog: SettingsModelCatalog) {
    self.store = store
    self.profile = profile
    self.catalog = catalog
  }
  // EDITOR_CHOICES
  var count: Int { choices.count }
}

@main struct InventoryChecks {
  @MainActor static func main() async {
    let flags = Callbacks()
    let directory = URL(fileURLWithPath: CommandLine.arguments[1]).appendingPathComponent("account-fixture")
    try! FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
    let base = "http://127.0.0.1:" + String(Int(CommandLine.arguments[2])!)
    let provider = ProviderProfile(id: "owner", name: "回环目录", endpoint: base + "/v1",
      authentication: "bearer", credentialRevision: 7, credentialID: "owned-reference")
    if CommandLine.arguments.contains("--reuse-only") {
      var configured = provider
      configured.endpoint = base + "/window"
      let window = CatalogWindow(store: CatalogStore(directory))
      await window.exercise(configured)
      return
    }
    var model = provider.applying(to: ModelProfile())
    model.model = "remote-b"
    func load(_ profile: ModelProfile, input: String? = nil) -> ProviderModelInventory? {
      fetchNativeModelInventory(profile: profile, directory: directory, secret: input,
        cancellation: flags, allowAccountRefresh: false)
    }
    for (kind, id) in [("kimi", "kimi-for-coding"), ("chatgpt", "plan-a"), ("deepseek", "deepseek-flash")] {
      var account = model
      account.authentication = kind + "-account"
      account.credentialID = "previous-account"
      account.model = id
      let before = accountRequests
      planExpiry = Int64(Date().timeIntervalSince1970) + 3600
      precondition(load(account)?.error == "account_selection_changed" && accountRequests == before)
      account.credentialID = accountReference(directory, kind: kind)
      let listing = load(account)
      precondition(listing?.models?.map(\.id) == [id] && accountRequests == before + 1)
      if kind != "deepseek" {
        planExpiry = Int64(Date().timeIntervalSince1970) + 30
        precondition(load(account)?.error == "plan_renewal_required" && accountRequests == before + 1)
        print("PASS", kind, "账号目录只读取匹配代次的可用授权，临期不续期")
      } else {
        deepSeekStatus = 403
        let denied = load(account)
        guard denied?.httpStatus == 403 && denied?.failureMessage(authentication: account.authentication).contains("权限") == true else {
          print("FAIL DeepSeek 403 缺少权限原因", denied?.httpStatus ?? -1, denied?.failureMessage(authentication: account.authentication) ?? "")
          exit(1)
        }
        print("PASS DeepSeek 只读取匹配账号和兼容模型，403 保留权限原因")
      }
    }
    precondition(flags.native == nil)
    if CommandLine.arguments.contains("--accounts-only") { return }
    let check = SavedConnection(target: .model(model), epoch: 1)
    let first = load(check.profile)
    precondition(check.result(first).success && first?.models?.map(\.id) == ["remote-a", "remote-b"])
    print("PASS 自动检测查找第二页模型，真实目录去重")
    let connection = SavedConnection(target: .provider(provider), epoch: 1)
    let second = load(connection.profile, input: " \t \n")
    precondition(connection.result(second).success && references == ["owned-reference", "owned-reference"])
    print("PASS 空白输入使用已绑定的引用，未请求凭据交互或续期")
    model.model = "absent"
    let missing = SavedConnection(target: .model(model), epoch: 1)
    precondition(!missing.result(first).success && missing.result(first).message.contains("未找到"))
    print("PASS 目录能访问但目标模型不存在时不报告成功")
    for (path, hint) in [("401", "认证"), ("402", "计费"), ("403", "权限"), ("404", "未找到"),
                         ("429", "限流"), ("503", "稍后"), ("504", "超时"), ("302", "重定向"), ("empty", "没有返回"), ("invalid", "格式")] {
      model.endpoint = base + "/" + path
      let result = SavedConnection(target: .model(model), epoch: 1).result(load(model))
      precondition(!result.success && result.message.contains(hint))
      if path != "401" { precondition(!result.message.contains("密钥")) }
      print("PASS", path, result.message)
    }
    var anonymous = model
    anonymous.authentication = "none"
    anonymous.endpoint = base + "/anonymous"
    anonymous.model = "no-auth"
    let original = references
    let test = SavedConnection(target: .model(anonymous), epoch: 1)
    precondition(test.result(load(anonymous, input: "not-to-be-sent")).success && references == original)
    print("PASS 免认证时不查凭据，也不发送密钥")
    var manual = model
    manual.endpoint = base + "/replace"
    manual.model = "replacement"
    let change = SavedConnection(target: .model(manual), epoch: 1)
    precondition(change.result(load(manual, input: "synthetic-replacement")).success && references == original)
    print("PASS 输入非空白新密钥后只使用新值进行目录探测")
    for invalid in ["bad\r\nvalue", "bad\nvalue", "bad\rvalue", "bad\0value"] {
      precondition(load(manual, input: invalid) == nil && references == original)
    }
    print("PASS 目录输入的 CRLF、单独换行和 NUL 均在调用 C 之前拒绝")
    model.credentialID = "blocked"
    let broken = load(model)
    precondition(broken?.ok == false && broken?.error == "credential_unavailable")
    flags.stopped = true
    let before = references
    precondition(load(model) == nil && references == before)
    print("PASS 读取凭据失败或已取消时不发请求")
  }
}
