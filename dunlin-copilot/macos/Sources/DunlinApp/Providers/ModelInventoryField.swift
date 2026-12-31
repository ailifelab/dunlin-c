import AppKit
import CDesktop
import SwiftUI

func fetchNativeModelInventory(profile: ModelProfile, directory: URL, secret: String?, cancellation: Callbacks,
                               allowAccountRefresh: Bool = true) -> ProviderModelInventory? {
  guard !cancellation.isCancelled() else { return nil }
  if profile.authentication == "kimi-account" || profile.authentication == "chatgpt-account" {
    guard let handle = openPlanAccount(directory, kind: profile.authentication == "kimi-account" ? "kimi" : "chatgpt", access: allowAccountRefresh ? .renew : .readOnly) else { return nil }
    cancellation.setNativeCancellation { dc_plan_account_cancel(handle) }
    defer { cancellation.setNativeCancellation(nil); dc_plan_account_close(handle) }
    // 套餐目录接口在到期前 60 秒进入续期。自动检查先核对账号代次和有效期，避免静默续期。
    guard let state = dc_plan_account_request(handle, "{\"op\":\"state\"}") else { return nil }
    defer { dc_free(state) }
    let reply = try? JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self, from: Data(String(cString: state).utf8))
    guard reply?.ok == true, let account = reply?.data else {
      return ProviderModelInventory(ok: false, models: nil, error: reply?.error ?? "credential_unavailable")
    }
    if let error = account.error { return ProviderModelInventory(ok: false, models: nil, error: error) }
    guard account.signedIn, account.planEnabled else {
      return ProviderModelInventory(ok: false, models: nil, error: account.signedIn ? "plan_not_enabled" : "plan_sign_in_required")
    }
    if let issue = SettingsValidation.accountIssue(expected: profile.keychainID, current: account.credentialID,
      expires: account.credentialExpiresAt, now: Int64(Date().timeIntervalSince1970), automatic: !allowAccountRefresh) {
      return ProviderModelInventory(ok: false, models: nil, error: issue)
    }
    // 状态读取后账号仍可能切换，由实际发请求的宿主再次核对。
    guard let query = try? JSONSerialization.data(withJSONObject: ["op": "models", "credentialID": profile.keychainID, "allowRefresh": allowAccountRefresh]),
      !cancellation.isCancelled(),
      let raw = dc_plan_account_request(handle, String(decoding: query, as: UTF8.self)) else { return nil }
    defer { dc_free(raw) }
    return try? JSONDecoder().decode(ProviderModelInventory.self, from: Data(String(cString: raw).utf8))
  }
  if profile.authentication == "deepseek-account" {
    guard let handle = openDeepSeekAccount(directory, access: .readOnly) else { return nil }
    cancellation.setNativeCancellation { dc_deepseek_account_cancel(handle) }
    defer { cancellation.setNativeCancellation(nil); dc_deepseek_account_close(handle) }
    guard let state = dc_deepseek_account_request(handle, "{\"op\":\"status\"}") else { return nil }
    defer { dc_free(state) }
    guard let reply = try? JSONDecoder().decode(WorkspaceReply<DeepSeekAccountState>.self, from: Data(String(cString: state).utf8)),
      reply.ok, let account = reply.data
    else { return ProviderModelInventory(ok: false, models: nil, error: "credential_unavailable") }
    guard account.signedIn else {
      return ProviderModelInventory(ok: false, models: nil, error: account.error ?? "account_sign_in_required")
    }
    guard account.credentialID == profile.keychainID else {
      return ProviderModelInventory(ok: false, models: nil, error: "account_selection_changed")
    }
    // 状态读取后账号仍可能切换，由实际发请求的宿主再次核对。
    guard let query = try? JSONSerialization.data(withJSONObject: ["op": "models", "credentialID": profile.keychainID]),
      !cancellation.isCancelled(),
      let raw = dc_deepseek_account_request(handle, String(decoding: query, as: UTF8.self)) else { return nil }
    defer { dc_free(raw) }
    // 通用 WorkspaceReply 不包含目录 HTTP 状态，权限和限流错误需要原状态才能准确说明。
    struct Listing: Decodable {
      let ok: Bool
      let data: [DeepSeekAccountModel]?
      let error: String?
      let httpStatus: Int?
    }
    let result = try? JSONDecoder().decode(Listing.self, from: Data(String(cString: raw).utf8))
    let models = result?.data?.filter { $0.compatible != false }.map { model in
      ProviderModelChoice(id: model.id, name: model.name, contextLimit: model.contextLimit,
                          inputLimit: model.inputLimit, outputLimit: model.outputLimit,
                          reasoningCapabilities: model.reasoningCapabilities)
    }
    return ProviderModelInventory(ok: result?.ok == true, models: models, error: result?.error, httpStatus: result?.httpStatus)
  }
  let token: String
  if profile.authentication == "none" { token = "" }
  else if let secret, SettingsValidation.replacesSecret(secret, original: nil) { token = secret }
  else {
    guard case .success(let saved) = modelCredential(profile, directory: directory,
      allowInteraction: false, allowAccountRefresh: allowAccountRefresh) else {
        return ProviderModelInventory(ok: false, models: nil, error: "credential_unavailable")
    }
    token = saved
  }
  // Swift 可能将 CRLF 视为同一字素，发送请求前按字节拒绝换行和截断。
  guard !cancellation.isCancelled(), token.utf8.count <= 16384,
    !token.utf8.contains(where: { $0 == 0 || $0 == 10 || $0 == 13 }) else { return nil }
  let config = ["base_url": profile.endpoint, "protocol": profile.protocolName, "desktop_auth": profile.authentication ?? "auto"]
  guard let data = try? JSONSerialization.data(withJSONObject: config), let text = String(data: data, encoding: .utf8) else { return nil }
  var hooks = dc_hooks(user: Unmanaged.passUnretained(cancellation).toOpaque(), event: nil, approve: nil, cancelled: { p in
    guard let p else { return 1 }; return Unmanaged<Callbacks>.fromOpaque(p).takeUnretainedValue().isCancelled() ? 1 : 0
  })
  guard let raw = dc_list_models(text, token, &hooks) else { return nil }
  defer { dc_free(raw) }
  return try? JSONDecoder().decode(ProviderModelInventory.self, from: Data(String(cString: raw).utf8))
}

extension ModelProfile {
  // Both inventory entry points use this projection. A bound service receipt
  // remains authoritative; catalog hints cannot overwrite its observed fields.
  mutating func fillMissingContext(_ choice: ProviderModelChoice) {
    guard model == choice.id, capabilitiesRecord == nil, capabilityIssue == nil,
      deploymentCapabilitiesRecord == nil, deploymentCapabilityIssue == nil else { return }
    // 同一目录项已经与手填输出上限或已选强度矛盾时，不能只合并其窗口提示。
    // 显式换到另一模型才按那条新记录初始化参数。
    if let output = choice.outputLimit, output > 0, maxOutput > output { return }
    if let declared = choice.reasoningCapabilities, let effort = reasoningEffort, effort != "default" {
      var offered = self
      offered.reasoningCapabilities = declared
      guard offered.availableEfforts.contains(effort) else { return }
    }
    var updated = self
    if contextLimit == nil, let limit = choice.contextLimit, (513...4_194_304).contains(limit) {
      updated.contextLimit = limit
    }
    if inputLimit == nil, let input = choice.inputLimit, (1...4_194_304).contains(input) {
      updated.inputLimit = input
    }
    // 不用目录提示覆盖显式预算、输出或来自其他来源的已核验能力。
    guard updated.contextLimit != contextLimit || updated.inputLimit != inputLimit,
          !updated.hasContextBudgetConflict else { return }
    if updated.contextSource == nil { updated.contextSource = "provider-model-inventory" }
    self = updated
  }

  mutating func applyInventoryChoice(_ choice: ProviderModelChoice) {
    guard capabilitiesRecord == nil else { return }
    if let limit = choice.contextLimit, limit > 0 {
      self.contextLimit = limit
      self.contextSource = "provider-model-inventory"
    }
    if let limit = choice.inputLimit, limit > 0 {
      self.inputLimit = limit
      if self.contextSource == nil { self.contextSource = "provider-model-inventory" }
    }
    if let output = choice.outputLimit {
      self.advertisedOutputLimit = output
      self.maxOutput = min(self.maxOutput, output)
    }
    if let caps = choice.reasoningCapabilities {
      self.reasoningCapabilities = caps
      if !availableEfforts.contains(selectedThinkingControl) { reasoningEffort = nil }
    }
    if let toggle = choice.thinkingToggleSupported { thinkingToggleSupported = toggle }
    if let inputs = choice.inputModalities { inputModalities = inputs }
    if let limit = contextLimit, limit > (contextReserve ?? 512) {
      maxOutput = min(maxOutput, limit - (contextReserve ?? 512))
    }
    maxOutput = min(maxOutput, effectiveOutputLimit)
  }
}

// 自动检测只读目录，不能发送计费消息、弹出钥匙串授权或把其他连接的结果当成当前结果。
struct SavedConnection: Identifiable {
  enum Target {
    case model(ModelProfile)
    case provider(ProviderProfile)

    var profile: ModelProfile {
      switch self {
      case .model(let model): return model
      case .provider(let provider):
        var profile = provider.applying(to: ModelProfile())
        profile.model = provider.testModel ?? ""
        profile.name = provider.name
        return profile
      }
    }

    func matches(_ models: [ModelProfile], _ providers: [ProviderProfile]) -> Bool {
      switch self {
      case .provider(let provider): return providers.contains(provider)
      case .model(let model):
        return models.contains { $0.hasSameDeploymentRoute(as: model) }
          && ((model.providerID ?? "").isEmpty || providers.contains { SettingsValidation.belongs(model, to: $0) })
      }
    }
  }

  let id = UUID()
  let target: Target
  let epoch: Int64
  var profile: ModelProfile { target.profile }

  func result(_ inventory: ProviderModelInventory?) -> (message: String, success: Bool) {
    guard let inventory else { return (appText("model_inventory_field.test_ce4b0bbd9"), false) }
    guard inventory.ok, inventory.models != nil else { return (inventory.failureMessage(authentication: profile.authentication), false) }
    let models = inventory.uniqueModels
    guard !models.isEmpty else { return (appText("model_inventory_field.directory_connected_c4eb16eff"), false) }
    guard case .model(let model) = target, !model.model.isEmpty else {
      return (appText("model_inventory_field.directory_connected_4b479ab42", "\(models.count)"), true)
    }
    guard models.contains(where: { $0.id == model.model }) else {
      return (appText("model.inventory_missing", model.model), false)
    }
    return (appText("model.inventory_found", model.model), true)
  }

  // 服务商的测试目标可能与本次勾选不同。目录中缺少它不代表保存或目录请求失败。
  func testTargetWarning(in models: [ProviderModelChoice]) -> String? {
    guard case .provider(let provider) = target, let id = provider.testModel,
      !id.isEmpty, !models.isEmpty, !models.contains(where: { $0.id == id }) else { return nil }
    return appText("model_inventory_field.test_model_dc6f7aebb", "\(id)")
  }
}

// 目录只属于当前设置窗口。只保存路由标识和模型元数据，不保存密钥、响应原文或请求闭包。
final class SettingsModelCatalog: ObservableObject {
  struct Key: Hashable {
    let epoch: Int64
    let providerID: String?
    private let owner: String
    private let route: String?
    private let endpoint: String
    private let protocolName: String
    let authentication: String
    private let credentialID: String?
    private let revision: Int?
    private let environment: String?

    init(_ provider: ProviderProfile, epoch: Int64) {
      self.epoch = epoch
      providerID = provider.id
      owner = provider.id
      route = provider.routeID
      endpoint = provider.endpoint
      protocolName = provider.protocolName
      authentication = provider.authentication ?? "auto"
      credentialID = provider.credentialID
      revision = provider.credentialRevision
      environment = provider.keyEnvironment
    }
    init?(_ model: ModelProfile, epoch: Int64, providers: [ProviderProfile]) {
      if let id = model.providerID {
        guard let provider = providers.first(where: { $0.id == id }),
          SettingsValidation.belongs(model, to: provider) else { return nil }
        self = Key(provider, epoch: epoch)
        return
      }
      self.epoch = epoch
      providerID = nil
      owner = model.id
      route = nil
      endpoint = model.endpoint
      protocolName = model.protocolName
      authentication = model.authentication ?? "auto"
      credentialID = model.credentialID
      revision = model.credentialRevision
      environment = model.keyEnvironment
    }

    fileprivate var reference: String { credentialID ?? owner }

    func isCurrent(epoch: Int64, providers: [ProviderProfile], models: [ModelProfile]) -> Bool {
      guard self.epoch == epoch else { return false }
      if let providerID {
        return providers.contains { $0.id == providerID && Key($0, epoch: epoch) == self }
      }
      return models.contains { $0.id == owner && $0.providerID == nil && Key($0, epoch: epoch, providers: []) == self }
    }
  }

  struct Request: Equatable {
    let key: Key
    let id = UUID()
  }
  // 同一上游模型可以有多个已保存配置。远端 ID 只标识尚未添加的选项。
  struct ModelKey: Hashable {
    let model: String
    var profileID: String?
  }
  struct Row {
    let id: String
    let name: String
    let profile: ModelProfile?
    let duplicate: Bool
    var key: ModelKey { ModelKey(model: id, profileID: profile?.id) }
  }
  enum State {
    case loading
    case ready([ProviderModelChoice])
    case failed(String)
  }
  private struct Entry {
    let request: Request
    let state: State
    var needsRenewal = false
  }
  // 续期必须由用户在服务商目录中明确触发。只开放定位，不把失败回执当作已加载目录。
  func needsRenewal(_ key: Key) -> Bool {
    entries.first { $0.request.key == key }?.needsRenewal == true
  }
  func canOpenDirectory(_ key: Key) -> Bool {
    key.providerID != nil && (!choices(key).isEmpty || needsRenewal(key))
  }
  @Published private var entries: [Entry] = []
  // 只暂存本次设置窗口中手动改变的勾选。重建视图后按身份、连接版本和本地 ID 重新合并。
  @Published private var edits: [Key: [ModelKey: Bool]] = [:]

  func selection(_ key: Key, models: [ModelProfile]) -> Set<ModelKey> {
    let changes = edits[key] ?? [:]
    var result = Set<ModelKey>()
    var known = Set<String>()
    for profile in models {
      known.insert(profile.model)
      let id = ModelKey(model: profile.model, profileID: profile.id)
      if changes[id] ?? profile.isChatVisible { result.insert(id) }
    }
    for (id, visible) in changes where visible && id.profileID == nil && !known.contains(id.model) {
      result.insert(id)
    }
    return result
  }
  func setSelection(_ selection: Set<ModelKey>, for key: Key, models: [ModelProfile]) {
    var changes: [ModelKey: Bool] = [:]
    for profile in models {
      let id = ModelKey(model: profile.model, profileID: profile.id)
      if selection.contains(id) != profile.isChatVisible { changes[id] = !profile.isChatVisible }
    }
    for id in selection where id.profileID == nil { changes[id] = true }
    let value = changes.isEmpty ? nil : changes
    if edits[key] != value { edits[key] = value }
  }
  func hasEdits(_ key: Key) -> Bool { edits[key] != nil }
  func resetSelection(_ key: Key) { edits[key] = nil }

  func state(_ key: Key) -> State? { entries.first { $0.request.key == key }?.state }
  func readyID(_ key: Key) -> UUID? {
    guard let entry = entries.first(where: { $0.request.key == key }), case .ready = entry.state else { return nil }
    return entry.request.id
  }
  func choices(_ key: Key) -> [ProviderModelChoice] {
    if case .ready(let rows) = state(key) { return rows }
    return []
  }
  func loading(_ key: Key) -> Bool {
    if case .loading = state(key) { return true }
    return false
  }

  // 所有入口先认领同一条请求。手动刷新立即撤销旧目录，失败或迟到的回执不能让旧内容复活。
  func begin(_ key: Key, refresh: Bool = false) -> Request? {
    guard !loading(key), refresh || choices(key).isEmpty else { return nil }
    let request = Request(key: key)
    var next = entries.filter { $0.request.key != key }
    // 窗口关闭即释放，至多保留最近八个连接的目录，避免大量服务商长期占用内存。
    if next.count >= 8 { next.removeFirst() }
    next.append(Entry(request: request, state: .loading))
    entries = next
    return request
  }
  func finish(_ request: Request, _ inventory: ProviderModelInventory?) {
    guard let index = entries.firstIndex(where: { $0.request == request }),
      case .loading = entries[index].state else { return }
    let result: State
    if let inventory, inventory.ok, inventory.models != nil {
      let rows = inventory.uniqueModels
      result = rows.isEmpty ? .failed(appText("model_inventory_field.directory_connected_c4eb16eff")) : .ready(rows)
    } else {
      result = .failed(inventory?.failureMessage(authentication: request.key.authentication) ?? appText("model_inventory_field.test_ce4b0bbd9"))
    }
    entries[index] = Entry(request: request, state: result,
      needsRenewal: inventory?.ok == false && (inventory?.error == "plan_renewal_required" || inventory?.error == "plan_refresh_failed"))
  }
  func cancel(_ request: Request) {
    finish(request, ProviderModelInventory(ok: false, models: nil, error: "cancelled"))
  }
  // 删除或退出账号时，注册表中的引用可能原样保留。所有共用该引用的旧目录都应立即失效。
  func credentialRemoved(_ key: Key) {
    invalidate(appText("model_inventory_field.certificate_deleted_4762c9a85")) {
      $0.epoch == key.epoch && $0.reference == key.reference
    }
  }
  func accountChanged(_ authentication: String, current: String?, epoch: Int64) {
    invalidate(appText("model_inventory_field.retake_directory_after_8c6b6f914")) {
      $0.epoch == epoch && $0.authentication == authentication && $0.reference != current
    }
  }
  private func invalidate(_ message: String, matching: (Key) -> Bool) {
    edits = edits.filter { !matching($0.key) }
    guard entries.contains(where: { matching($0.request.key) }) else { return }
    entries = entries.map { entry in
      let key = entry.request.key
      return matching(key) ? Entry(request: Request(key: key), state: .failed(message)) : entry
    }
  }
  func discard(_ key: Key) { entries.removeAll { $0.request.key == key } }
  func reconcile(epoch: Int64, providers: [ProviderProfile], models: [ModelProfile]) {
    entries = entries.filter { $0.request.key.isCurrent(epoch: epoch, providers: providers, models: models) }
    guard !edits.isEmpty else { return }
    // 表单可在目录收起时改绑、删除或手动新增模型。及时移除失效选择，
    // 避免用户再次改回旧 ID 后复活草稿，或下次保存时重新创建刚删掉的配置。
    let byProvider = Dictionary(grouping: models, by: \.providerID)
    var remaining: [Key: [ModelKey: Bool]] = [:]
    for (key, changes) in edits where key.isCurrent(epoch: epoch, providers: providers, models: models) {
      let saved = byProvider[key.providerID] ?? []
      let local = Set(saved.map { ModelKey(model: $0.model, profileID: $0.id) })
      let wires = Set(saved.map(\.model))
      let valid = changes.filter { item in
        item.key.profileID == nil ? !wires.contains(item.key.model) : local.contains(item.key)
      }
      if !valid.isEmpty { remaining[key] = valid }
    }
    if edits != remaining { edits = remaining }
  }
  func clear() { entries = []; edits = [:] }
}

struct SavedConnectionView: View {
  @EnvironmentObject var store: WorkspaceStore
  @EnvironmentObject var catalog: SettingsModelCatalog
  let saved: SavedConnection
  let key: SettingsModelCatalog.Key
  let wasScheduled: Bool
  let choose: () -> Void
  let retry: () -> Void
  let dismiss: () -> Void

  private var ready: Bool { !store.busy && !store.hasChatRuns && store.managingConfigurationAvailable }
  private var result: (message: String, success: Bool)? {
    switch catalog.state(key) {
    case .ready(let rows): return saved.result(ProviderModelInventory(ok: true, models: rows, error: nil))
    case .failed(let message): return (message, false)
    // 目录有容量上限。已调度的结果被淘汰后，只允许用户主动重试，不能显示为仍在加载。
    case nil where wasScheduled: return (appText("model_inventory_field.results_directory_d93448454"), false)
    default: return nil
    }
  }
  var body: some View {
    let result = result
    let warning = saved.testTargetWarning(in: catalog.choices(key))
    HStack(spacing: 10) {
      if let result {
        Image(systemName: result.success ? "checkmark.circle.fill" : "exclamationmark.circle")
          .foregroundStyle(result.success ? Color.green : Color.orange)
      } else if ready || catalog.loading(key) { ProgressView().controlSize(.small) }
      VStack(alignment: .leading, spacing: 4) {
        Text(appText("model_inventory_field.saved_92ce370a4") + saved.profile.name).fontWeight(.medium).lineLimit(1)
          .accessibilityIdentifier("settings.connection.saved")
        Text(result?.message ?? (ready || catalog.loading(key) ? appText("model_inventory_field.testing_model_directory_ae9e22a04") : appText("model_inventory_field.configuration_being_used_e56359b1d")))
          .font(.callout).fixedSize(horizontal: false, vertical: true)
          .accessibilityIdentifier("settings.connection.result")
        if let warning {
          Text(warning).font(.caption).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true)
            .accessibilityIdentifier("settings.connection.test-target")
        }
      }
      Spacer()
      if key.providerID != nil, !catalog.choices(key).isEmpty {
        Button(appText("common.select_model"), action: choose).buttonStyle(.borderedProminent)
          .accessibilityIdentifier("settings.connection.choose")
          .help(appText("model_inventory_field.opens_acquired_model_directory_ec77b4d76"))
      }
      if catalog.needsRenewal(key), key.providerID != nil {
        Button(appText("model_inventory_field.travel_renewal_39db9cd6f"), action: choose)
          .accessibilityIdentifier("settings.connection.renew")
          .help(appText("model_inventory_field.position_server_directory_3fd2ae731"))
      } else if let result, !result.success || warning != nil {
        Button(appText("model_inventory_field.retest_a13550662"), action: retry).disabled(!ready)
          .accessibilityIdentifier("settings.connection.retry")
          .help(appText("model_inventory_field.reread_directory_do_send_e7bae2cef"))
      }
      Button(action: dismiss) { Image(systemName: "xmark") }
        .buttonStyle(.plain).accessibilityLabel(result == nil ? appText("model_inventory_field.cancel_test_cd5587e18") : appText("model_inventory_field.turn_off_test_results_4c483c809"))
        .help(appText("model_inventory_field.close_hint_stop_2ec0809a8"))
    }
    .padding(14).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
    .help(appText("model_inventory_field.only_check_model_a6ca36f0a"))
  }
}

struct ModelInventoryField: View {
  @Environment(\.isEnabled) private var isEnabled
  @EnvironmentObject var store: WorkspaceStore
  @EnvironmentObject var catalog: SettingsModelCatalog
  @Binding var profile: ModelProfile
  let secret: String?
  var useSavedDirectory = true
  var autofillName = false
  // 点击时重新核对输入归属，不能把上一帧的密钥交给已经改变的连接绑定。
  let requestAllowed: (String?) -> Bool
  @State private var localChoices: [ProviderModelChoice] = []
  @State private var request: SettingsModelCatalog.Request?
  // 未保存的地址或密钥只能用于这个编辑器的一次手动检查，结果不能写入窗口目录。
  private var key: SettingsModelCatalog.Key? {
    guard secret == nil, useSavedDirectory,
      let key = SettingsModelCatalog.Key(profile, epoch: store.identityEpoch, providers: store.providers),
      key.isCurrent(epoch: store.identityEpoch, providers: store.providers, models: store.profiles)
    else { return nil }
    return key
  }
  private var choices: [ProviderModelChoice] {
    guard let key else { return localChoices }
    return catalog.choices(key)
  }
  private var loading: Bool { cancellation != nil || key.map(catalog.loading) == true }
  @State private var issue = ""
  @State private var generation = UUID()
  @State private var cancellation: Callbacks?
  @State private var open = false
  @State private var search = ""
  @State private var page = 0
  private var route: String { [profile.providerID ?? "", profile.endpoint, profile.protocolName, profile.authentication ?? "auto", profile.credentialID ?? "", String(profile.credentialRevision ?? 0)].joined(separator: "\n") }
  private var rows: ModelListPage<ProviderModelChoice> {
    let query = search.trimmingCharacters(in: .whitespacesAndNewlines)
    return ModelListPage(choices.filter {
      query.isEmpty || $0.name.localizedCaseInsensitiveContains(query) || $0.id.localizedCaseInsensitiveContains(query)
    }, page: page)
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack {
        Button(appText("model_inventory_field.select_model_13a1ec97c")) { search = ""; page = 0; open = true }
          .disabled(choices.isEmpty || loading)
          .accessibilityIdentifier("model.inventory")
          .help(appText("model_inventory_field.search_select_models_24085d987"))
          .workspacePopover(isPresented: $open) { inventory }
        if loading {
          ProgressView().controlSize(.small)
          if let cancellation { Button(appText("model_inventory_field.unload_474023809")) { cancellation.cancel() } }
          else { Text(appText("model_inventory_field.checking_directory_f95dfb072")).font(.caption).foregroundStyle(.secondary) }
        } else {
          Button(choices.isEmpty ? appText("model_inventory_field.load_model_list_a096c3527") : appText("model_inventory_field.refresh_model_list_1c8218d8e"), action: load)
            .accessibilityIdentifier("model.inventory.refresh")
            .disabled(store.busy || !SettingsValidation.endpoint(profile.endpoint))
            .help(profile.authentication == "kimi-account" || profile.authentication == "chatgpt-account"
              ? appText("model_inventory_field.read_package_model_directory_e8e83e0b9") : appText("model_inventory_field.read_only_service_provider_392d04e0a"))
        }
      }
      if !issue.isEmpty { Text(issue).font(.caption).foregroundStyle(.secondary) }
      else if let key, case .failed(let message) = catalog.state(key) {
        Text(message).font(.caption).foregroundStyle(.orange)
      } else if !choices.isEmpty {
        Text(appText("model_inventory_field.models_loaded_d883fdf8c", "\(choices.count)")).font(.caption).foregroundStyle(.secondary)
      }
    }
    .onChange(of: key) { _, _ in reset() }
    .onChange(of: route) { _, _ in reset() }
    .onChange(of: isEnabled) { _, enabled in if !enabled { reset() } }
    .onChange(of: secret) { _, _ in reset() }
    .onDisappear { reset() }
  }

  private var inventory: some View {
    let filtered = rows
    return VStack(alignment: .leading, spacing: 10) {
      HStack {
        ModelListSearch(prompt: appText("docker_image_checklist.search_name_id_5b46bc7ba"), query: $search, label: "model.inventory")
        ModelPageControls(rows: filtered, page: $page, label: "model.inventory")
      }
      if filtered.items.isEmpty { Text(appText("model_inventory_field.there_matching_model_b4f57abef")).foregroundStyle(.secondary) }
      ForEach(filtered.items) { choice in
        Button { choose(choice.id); open = false } label: {
          HStack {
            Text(choice.name).lineLimit(1)
            if choice.name != choice.id {
              Text(choice.id).font(.caption).foregroundStyle(.secondary).lineLimit(1)
            }
            Spacer()
            if profile.model == choice.id { Image(systemName: "checkmark") }
          }.contentShape(Rectangle())
        }.buttonStyle(.plain).help(choice.id)
          .accessibilityIdentifier("model.inventory.choice." + choice.id)
      }
    }.padding(16).frame(width: 460)
      .onChange(of: search) { _, _ in page = 0 }
  }
  private func reset() {
    cancellation?.cancel()
    cancellation = nil
    generation = UUID()
    if let request { catalog.cancel(request) }
    request = nil
    localChoices = []
    open = false
    issue = ""
  }
  private func choose(_ id: String) {
    guard let choice = choices.first(where: { $0.id == id }) else { return }
    var next = profile
    // 同一连接重选时只补缺失的窗口信息。
    if next.model != id {
      next.model = id
      next.resetConnectionCapabilities()
      next.applyInventoryChoice(choice)
    } else {
      next.fillMissingContext(choice)
    }
    if autofillName { next.name = choice.name }
    profile = next
  }
  private func load() {
    guard isEnabled, !loading, requestAllowed(secret), SettingsValidation.endpoint(profile.endpoint), !store.busy else { return }
    let binding = key
    let ticket = binding.flatMap { catalog.begin($0, refresh: true) }
    guard binding == nil || ticket != nil else { return }
    request = ticket
    localChoices = []
    issue = ""
    let stamp = UUID(); generation = stamp; let epoch = store.identityEpoch
    let captured = profile; let directory = store.directory; let savedSecret = secret
    let callback = Callbacks(); cancellation = callback
    DispatchQueue.global(qos: .utility).async {
      let answer = fetchNativeModelInventory(profile: captured, directory: directory, secret: savedSecret, cancellation: callback)
      DispatchQueue.main.async {
        guard generation == stamp else { return }
        cancellation = nil
        request = nil
        guard store.identityEpoch == epoch, binding == key, secret == savedSecret, !callback.isCancelled() else {
          if let ticket { catalog.cancel(ticket) }
          issue = appText("model_inventory_field.initialise_evolution_mail_comp_0e3d00408")
          return
        }
        if let ticket { catalog.finish(ticket, answer) }
        if answer?.ok == true {
          if binding == nil { localChoices = answer?.uniqueModels ?? [] }
          issue = choices.isEmpty ? appText("model_inventory_field.service_provider_does_2f2c6be01") : appText("model_inventory_field.models_loaded_d8f20fc60", "\(choices.count)")
          if !choices.isEmpty { search = ""; page = 0; open = true }
        } else { issue = (answer?.failureMessage(authentication: captured.authentication) ?? appText("model_inventory_field.get_folder_f8e133737")) + appText("model_inventory_field.also_manually_fill_9a28d3d1c") }
      }
    }
  }
}
