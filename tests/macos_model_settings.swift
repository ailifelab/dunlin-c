import Foundation
import CDesktop

// 把异步提交边界固定在一个线程内，提交条件、引用换代和错误处理保留产品实现。
struct DispatchQueue {
  enum Quality { case userInitiated }
  static func global(qos: Quality) -> Self { Self() }
  static let main = Self()
  func async(_ body: () -> Void) { body() }
}
struct CredentialIssue: Error {
  let requiresAuthorization = false
  let title = "模拟写入失败"
}
var staged: [String] = []
var afterStaging: (() -> Void)?
func writeCredential(_ id: String, _ value: String, allowInteraction: Bool) -> Result<Void, CredentialIssue> {
  precondition(!allowInteraction)
  staged.append(id)
  afterStaging?()
  return .success(())
}
final class Callbacks {}
struct ProviderConnectionTest {}

final class Boundary {
  var profiles: [ModelProfile] = []
  var providers: [ProviderProfile] = []
  var identityEpoch: Int64 = 1
  var connectionStatus = ""
  var configRevision = 1
  var managingConfigurationAvailable = true, checkingConnection = false
  var tests: [ProviderProfile] = []
  var probeSecrets: [String?] = []
  func testProvider(_ provider: ProviderProfile, secret: String?, cancel: Callbacks,
    completion: (ProviderConnectionTest?, String?) -> Void) {
    tests.append(provider)
    probeSecrets.append(secret)
    completion(nil, nil)
  }
  var writes = 0
  var reject = false
  var changeOwner = false
  func saveConfiguration(models: [ModelProfile], providers: [ProviderProfile],
    credentialRotation: [String: String]?, contextAdviceApplication: ContextAdviceApplication?,
    completion: (Bool, String) -> Void) {
    writes += 1
    if !reject { profiles = models }
    if changeOwner { identityEpoch += 1 }
    completion(!reject, reject ? "失败" : "")
  }
  func saveProviderConnection(_ provider: ProviderProfile, stagedCredential: String?,
    completion: (Bool, String) -> Void) {
    writes += 1
    if !reject { providers = providers.filter { $0.id != provider.id } + [provider] }
    if changeOwner { identityEpoch += 1 }
    completion(!reject, reject ? "失败" : "")
  }
}

// 只保留弹窗的状态。取消和已保存的回调直接从设置入口编译，不启动窗口系统。
final class SheetBoundary {
  // EDITOR_TYPE
  private let store = Boundary()
  private var editor: Editor?
  private var selectedModel: String?, savedConnection: SavedConnection?
  private var editorDirty = false, confirmLeaving = false
  private var pendingSection: String?, pendingProvider: ProviderProfile?
  // EDITOR_CLOSE
  private func receive(_ saved: ModelProfile, from item: Editor) {
    // EDITOR_SAVED
  }
  func exercise(_ model: ModelProfile, owner: ProviderProfile) -> (Bool, Bool, Bool, Bool) {
    let old = Editor(target: .model(model, "budget"), isNew: false)
    editor = old
    editorDirty = true
    closeEditor(old)
    let cancelledModel = !editorDirty && editor == nil && savedConnection == nil && store.writes == 0
    let provider = Editor(target: .provider(owner), isNew: true)
    editor = provider
    editorDirty = true
    receive(model, from: old)
    let ignored = editor?.id == provider.id && editorDirty && savedConnection == nil
    closeEditor(provider)
    let cancelledProvider = !editorDirty && editor == nil && savedConnection == nil && store.writes == 0
    let active = Editor(target: .model(model, "connection"), isNew: true)
    editor = active
    receive(model, from: active)
    let result = savedConnection?.id
    receive(model, from: active)
    let saved = editor == nil && selectedModel == model.id && savedConnection?.profile == model
      && savedConnection?.epoch == store.identityEpoch && result != nil && result == savedConnection?.id
    return (cancelledModel, cancelledProvider, ignored, saved)
  }
}

final class ModelBoundary {
  let store = Boundary(), editorInstance = UUID()
  var original: ModelProfile, draft: ModelProfile, isNew: Bool
  var ownerEpoch: Int64 = 1
  var credentialLoaded = true, isMaintainingCredential = false, credentialDeleted = false, invalidBudgetInput = false, saveRequiresAuthorization = false
  var credentialSave: UUID?, credentialRead: UUID?
  var confirmedDestination: String?, budgetInput: String?, planningInput: String?
  var dirty: Bool { hasUnsavedChanges }
  func simulateSave() { save(allowInteraction: false) }
  func receive(_ old: [ModelProfile], _ models: [ModelProfile]) {
    store.profiles = models
    // MODEL_RECEIVE
  }
  var credentialReadIssue: CredentialIssue?
  var secretTarget: EditorCredentialTarget?
  func typeSecret(_ value: String) { editSecret(value) }
  func allowsInventory(_ value: String?) -> Bool { inventoryRequestAllowed(value) }
  var blocked: Bool { credentialConflict }
  func discardInput() { loadSecret() }
  func authenticate(_ value: String) {
    let old = credentialTarget
    draft.authentication = value
    guard old != credentialTarget else { return }
    // MODEL_AUTH_CHANGE
  }
  // MODEL_LOAD
  // MODEL_SECRET
  // MODEL_SAVE
  var error = "", warning = "", secret = "", originalSecret: String?
  var deploymentReview: ModelDeploymentReview?, appliedReferenceAdvice: ContextAdviceApplication?
  var saved: [ModelProfile] = [], discarded: [String] = []
  init(_ value: ModelProfile, isNew: Bool = false) {
    original = value
    draft = value
    self.isNew = isNew
    store.profiles = isNew ? [] : [value]
  }
  func submit() { commit(draft, credentialID: nil) }
  func onDirtyChange(_ value: Bool) {}
  func onSaved(_ value: ModelProfile) { saved.append(value) }
  func onClose() {}
  func referenceApplicationSaveIssue(for profile: ModelProfile) -> String? { nil }
  func discardStagedCredential(_ id: String, instance: UUID?) { discarded.append(id) }
  // MODEL_COMMIT
}

final class ProviderBoundary {
  let store = Boundary(), editorInstance = UUID()
  let original: ProviderProfile, isNew: Bool
  var draft: ProviderProfile
  var ownerEpoch: Int64 = 1
  var secret = "", originalSecret: String?, ofmEndpoint: String?, confirmedDestination: String?
  var loaded = true, isMaintainingCredential = false, credentialDeleted = false, testing = false, saveRequiresAuthorization = false
  var credentialSave: UUID?, credentialRead: UUID?, plannedCredentialID: String?
  var cancellation: Callbacks?, testResult: ProviderConnectionTest?, testedIdentity: ProviderTestIdentity?
  var dirty: Bool { secretChanged }
  func credentialSaveMessage(_ issue: CredentialIssue) -> String { issue.title }
  func simulateSave() { save(allowInteraction: false) }
  func simulateTest() { test() }
  var credentialIssue: CredentialIssue?
  var secretTarget: EditorCredentialTarget?
  func typeSecret(_ value: String) { editSecret(value) }
  func allowsInventory(_ value: String?) -> Bool { inventoryRequestAllowed(value) }
  var blocked: Bool { credentialConflict }
  func discardInput() { loadSecret() }
  func authenticate(_ value: String) {
    let old = credentialTarget
    draft.authentication = value
    guard old != credentialTarget else { return }
    // PROVIDER_AUTH_CHANGE
  }
  // PROVIDER_LOAD
  // PROVIDER_SECRET
  // PROVIDER_GUARD
  // PROVIDER_TEST
  // PROVIDER_SAVE
  var error = ""
  var saved: [ProviderProfile] = [], discarded: [String] = []
  init(_ value: ProviderProfile, isNew: Bool = false) {
    draft = value
    original = value
    self.isNew = isNew
    store.providers = isNew ? [] : [value]
  }
  func submit(_ value: ProviderProfile) { commit(value, credentialID: nil) }
  func onSaved(_ value: ProviderProfile) { saved.append(value) }
  func onClose() {}
  func discardStagedCredential(_ id: String) { discarded.append(id) }
  // PROVIDER_COMMIT
}

@main struct ModelSettingsChecks {
  static func main() {
    var failures = 0
    func require(_ ok: Bool, _ name: String) {
      if !ok { failures += 1 }
      print((ok ? "PASS " : "FAIL ") + name)
    }
    let a = ProviderProfile(id: "a", name: "甲", authentication: "none", routeID: "one")
    let b = ProviderProfile(id: "b", name: "乙", authentication: "none", routeID: "two")
    var model = a.applying(to: ModelProfile())
    model.id = "first"
    model.model = "alpha"
    var output = model
    output.protocolName = "chat"
    output.contextLimit = 65536
    output.contextReserve = 512
    output.maxOutput = 0
    require(output.hasValidOutputLimit && output.contextEditorRange?.input_budget == 64000 &&
            output.contextRange?.output == 1024 && output.maxOutput == 0,
            "允许服务商默认输出的协议只预留规划空间，不改写实际请求")
    output.protocolName = "anthropic"
    require(!output.hasValidOutputLimit && output.contextEditorRange == nil && output.contextRange == nil &&
            output.hasContextBudgetConflict, "必须指定输出的协议不显示虚假的自动预算")
    output.protocolName = "chat"
    output.maxOutput = -1
    require(!output.hasValidOutputLimit && output.contextEditorRange == nil && output.contextRange == nil,
            "负输出不能被截成服务商默认值")
    output.maxOutput = 1024
    require(output.contextEditorRange?.input_budget == 64000 && output.contextRange?.input_budget == 64000,
            "输入修正后编辑器与实际预算一致")
    var another = model
    another.id = "second"
    let duplicate = ModelBoundary(another, isNew: true)
    duplicate.store.providers = [a, b]
    duplicate.store.profiles = [model]
    duplicate.submit()
    require(duplicate.store.writes == 0 && !duplicate.error.isEmpty, "同服务商不重复保存模型")
    let permitted = ModelBoundary(b.applying(to: another), isNew: true)
    permitted.store.providers = [a, b]
    permitted.store.profiles = [model]
    permitted.submit()
    require(permitted.store.profiles == [model, b.applying(to: another)], "跨服务商允许同名模型，原记录不变")
    require(permitted.saved == [b.applying(to: another)], "只通知一次已提交的模型以检测连接")
    let removed = ModelBoundary(model)
    removed.store.providers = [a]
    removed.store.profiles = []
    removed.submit()
    require(removed.store.writes == 0 && !removed.error.isEmpty, "编辑中删除的模型不得重新创建")
    let moved = ModelBoundary(model)
    moved.store.providers = [a,b]
    moved.draft = b.applying(to: model)
    moved.submit()
    require(moved.store.writes == 0 && !moved.error.isEmpty, "已有模型不得误改服务商")
    let changed = ModelBoundary(model)
    changed.store.providers = [a]
    changed.store.providers[0].endpoint = "https://example.invalid/v1"
    changed.submit()
    require(changed.store.writes == 0 && !changed.error.isEmpty, "服务商地址过期时拦截提交")
    let failed = ModelBoundary(model)
    failed.store.providers = [a]
    failed.store.reject = true
    failed.submit()
    require(failed.store.writes == 1 && failed.error == "失败" && failed.saved.isEmpty, "保存失败保留错误且不启动检测")
    let changedIdentity = ModelBoundary(model)
    changedIdentity.store.providers = [a]
    changedIdentity.store.changeOwner = true
    changedIdentity.submit()
    require(changedIdentity.store.writes == 1 && changedIdentity.saved.isEmpty, "迟到回执不能触发新身份下的检测")
    let adding = ProviderBoundary(a, isNew: true)
    adding.submit(a)
    require(adding.saved == [a], "只通知一次已提交的服务商以检测连接")
    let stale = ProviderBoundary(a)
    stale.store.providers = []
    stale.submit(a)
    require(stale.store.writes == 0 && !stale.error.isEmpty, "编辑中删除的服务商不得重新创建")
    let collision = ProviderBoundary(b, isNew: true)
    collision.store.providers = [a]
    var candidate = b
    candidate.routeID = a.id
    collision.submit(candidate)
    require(collision.store.writes == 0 && !collision.error.isEmpty, "服务商路由不能指向其他服务商 ID")
    let owner = ProviderProfile(id: "keyed", name: "独立测试连接", authentication: "bearer",
      credentialRevision: 7, credentialID: "owned-reference", testModel: "owned-model")
    var standalone = ModelProfile()
    standalone.credentialID = "owned-reference"
    standalone.credentialRevision = 7
    standalone.authentication = "bearer"

    for (name, input, previous, change) in [
      ("untouched", "", nil as String?, false),
      ("read-clear", "", "fixture", false),
      ("spaces", "   ", nil, false),
      ("read-clear-spaces", "  ", "fixture", false),
      ("replacement", "fixture2", "fixture", true),
      ("unchanged", "fixture", "fixture", false),
      ("blank unicode", "\u{3000}\t\r\n", "fixture", false)
    ] {
      staged = []
      let edit = ProviderBoundary(owner)
      edit.originalSecret = previous
      edit.typeSecret(input)
      require(edit.dirty == change, "provider \(name) 修改状态")
      edit.simulateTest()
      require(edit.store.probeSecrets == [change ? input : nil]
        && edit.store.tests.first?.credentialRevision == (change ? 8 : 7), "provider \(name) 探测参数")
      edit.simulateSave()
      require(edit.saved.count == 1 && edit.saved.first == edit.store.tests.first
        && staged.count == (change ? 1 : 0) && edit.saved.first?.keychainID == (change ? staged.first : owner.keychainID),
        "provider \(name) 版本和引用")
      staged = []
      let legacy = ModelBoundary(standalone)
      legacy.originalSecret = previous
      legacy.typeSecret(input)
      require(legacy.dirty == change, "standalone \(name) 修改状态")
      legacy.simulateSave()
      require(legacy.saved.count == 1 && legacy.saved.first?.credentialRevision == (change ? 8 : 7)
        && staged.count == (change ? 1 : 0) && legacy.saved.first?.keychainID == (change ? staged.first : standalone.keychainID),
        "standalone \(name) 版本和引用")
    }
    staged = []
    for proto in ["chat", "responses", "ollama"] {
      var connection = owner
      connection.protocolName = proto
      connection.authentication = "auto"
      let form = ProviderBoundary(connection)
      form.typeSecret("fixture-input")
      form.authenticate("bearer")
      require(form.dirty && form.secret == "fixture-input", "同一连接按协议和 Bearer 切换保留服务商输入 " + proto)
      form.simulateTest()
      require(form.store.probeSecrets == ["fixture-input"], "只向原连接测试输入 " + proto)
      staged = []
      form.simulateSave()
      require(form.saved.first?.credentialRevision == 8 && staged.count == 1, "切换后显式保存只轮换一次 " + proto)
    }
    var legacyRoute = standalone
    legacyRoute.authentication = "bearer"
    let legacyEdit = ModelBoundary(legacyRoute)
    legacyEdit.typeSecret("fixture-legacy")
    legacyEdit.authenticate("auto")
    staged = []
    legacyEdit.simulateSave()
    require(legacyEdit.saved.first?.credentialRevision == 8 && staged.count == 1, "同一独立连接切自动认证保留输入")
    let freshConnection = ProviderBoundary(ProviderProfile(id: "new", name: "新连接"), isNew: true)
    freshConnection.typeSecret("typed-new")
    freshConnection.authenticate("bearer")
    staged = []
    require(freshConnection.allowsInventory("typed-new") && !freshConnection.allowsInventory(nil)
      && freshConnection.store.writes == 0 && freshConnection.store.tests.isEmpty,
      "新连接从默认认证切 Bearer 不自动保存，允许原输入手动读取目录")
    freshConnection.simulateSave()
    require(freshConnection.saved.first?.credentialRevision == 1 && staged.count == 1,
      "新连接第一次显式保存使用刚填写的值")
    for variant in ["host", "path", "route", "protocol", "environment", "revision", "reference",
                    "none", "native", "gemini", "account", "provider", "epoch"] {
      var connection = owner
      if variant == "native" { connection.protocolName = "anthropic" }
      if variant == "gemini" { connection.protocolName = "gemini" }
      let form = ProviderBoundary(connection)
      form.typeSecret("fixture-input")
      switch variant {
      case "host": form.draft.endpoint = "https://different.invalid/v1"
      case "path": form.draft.endpoint += "/other"
      case "route": form.draft.routeID = "other"
      case "protocol": form.draft.protocolName = "responses"
      case "environment": form.draft.keyEnvironment = "OTHER"
      case "revision": form.draft.credentialRevision = 9
      case "reference": form.draft.credentialID = "other"
      case "none": form.authenticate("none")
      case "account": form.authenticate("kimi-account")
      case "provider": form.draft.id = "different"
      case "epoch": form.store.identityEpoch += 1
      default: form.authenticate("auto")
      }
      staged = []
      require(form.blocked && !form.allowsInventory("fixture-input") && !form.allowsInventory(nil),
        "输入归属冲突同时拒绝旧加载回调与隐式读取 " + variant)
      form.typeSecret("late-input")
      form.simulateTest()
      form.simulateSave()
      require(form.store.tests.isEmpty && form.store.writes == 0 && staged.isEmpty,
        "不同目标不测试、不提交也不写入密钥 " + variant)
      if variant != "epoch" {
        form.draft = connection
        require(!form.blocked && form.allowsInventory("fixture-input") && form.secret == "fixture-input"
          && form.store.writes == 0 && form.store.tests.isEmpty && staged.isEmpty,
          "恢复同一目标仅恢复输入，不自动确认或提交 " + variant)
      }
    }
    let discarded = ProviderBoundary(owner)
    discarded.typeSecret("only-original")
    discarded.draft.endpoint = "https://changed.invalid/v1"
    discarded.discardInput()
    discarded.simulateTest()
    discarded.simulateSave()
    require(!discarded.blocked && discarded.secret.isEmpty && discarded.store.writes == 0
      && discarded.store.tests.isEmpty && !discarded.allowsInventory(nil) && staged.isEmpty,
      "放弃输入不会授权将已有密钥发给新主机")
    discarded.typeSecret("only-new")
    require(discarded.allowsInventory("only-new") && !discarded.allowsInventory("only-original"),
      "明确重新填写只允许新输入")
    discarded.simulateTest()
    require(discarded.store.probeSecrets == ["only-new"], "新目标只测试新输入")
    let forward = ProviderBoundary(owner)
    forward.ofmEndpoint = owner.endpoint
    forward.typeSecret("forward-placeholder")
    forward.ofmEndpoint = nil
    require(forward.blocked && !forward.allowsInventory("forward-placeholder"),
      "即使连接地址相同，本地转发输入也不能用于普通配置")
    forward.ofmEndpoint = owner.endpoint
    forward.authenticate("auto")
    require(forward.blocked && !forward.allowsInventory("forward-placeholder"),
      "本地转发不能按普通连接在 Bearer 和自动间复用输入")
    let rotation = ProviderBoundary(owner)
    rotation.typeSecret("for-revision-7")
    rotation.store.providers[0].credentialRevision = 8
    rotation.simulateTest()
    rotation.simulateSave()
    require(!rotation.allowsInventory("for-revision-7") && rotation.store.tests.isEmpty &&
      rotation.store.writes == 0 && staged.isEmpty, "外部换代后旧编辑器不可加载、测试或保存")
    let changedPath = ModelBoundary(standalone)
    changedPath.typeSecret("fixture-input")
    changedPath.draft.endpoint += "/other"
    staged = []
    changedPath.simulateSave()
    require(changedPath.store.writes == 0 && staged.isEmpty, "独立模型路径变化不能带上刚输入的值")
    for variant in ["endpoint", "protocol", "account", "provider", "model", "id", "reference", "epoch"] {
      let form = ModelBoundary(standalone)
      form.typeSecret("standalone-input")
      switch variant {
      case "endpoint": form.draft.endpoint += "/other"
      case "protocol": form.draft.protocolName = "gemini"
      case "account": form.authenticate("deepseek-account")
      case "provider": form.draft.providerID = "different"
      case "model": form.draft.model = "another"
      case "id": form.draft.id = "different"
      case "reference": form.draft.credentialID = "other"
      default: form.store.identityEpoch += 1
      }
      form.simulateSave()
      require(form.blocked && !form.allowsInventory("standalone-input") && !form.allowsInventory(nil)
        && form.store.writes == 0 && staged.isEmpty, "独立模型换目标不带入新输入 " + variant)
    }
    staged = []
    let newHost = ProviderBoundary(owner)
    newHost.draft.endpoint = "https://other.invalid/v1"
    newHost.simulateTest()
    newHost.simulateSave()
    require(newHost.store.tests.isEmpty && newHost.store.writes == 0 && staged.isEmpty, "更改主机不自动转发原密钥")
    newHost.confirmedDestination = newHost.draft.endpoint
    newHost.draft.endpoint = "https://third.invalid/v1"
    newHost.simulateTest()
    newHost.simulateSave()
    require(newHost.store.tests.isEmpty && newHost.store.writes == 0, "地址变化后旧确认不再生效")
    let alternate = ModelBoundary(standalone)
    alternate.draft.endpoint = "https://other.invalid/v1"
    alternate.simulateSave()
    require(alternate.store.writes == 0 && staged.isEmpty, "独立模型跨主机时拦截旧密钥")
    let sameHost = ProviderBoundary(owner)
    sameHost.draft.endpoint = owner.endpoint + "/updated"
    sameHost.simulateSave()
    require(sameHost.store.writes == 1 && staged.isEmpty, "同主机修改路径不轮换或要求重填")
    let race = ProviderBoundary(owner)
    race.typeSecret("replacement")
    afterStaging = { race.store.configRevision += 1 }
    race.simulateSave()
    afterStaging = nil
    require(race.store.writes == 0 && race.saved.isEmpty && race.discarded == staged
      && staged.count == 1, "凭据暂存期间配置变化时清理新引用")
    let sameNamed = ProviderBoundary(b, isNew: true)
    sameNamed.store.providers = [a]
    sameNamed.draft.name = a.name
    sameNamed.simulateSave()
    require(sameNamed.store.writes == 0, "同名同地址连接不可重复创建")
    let blockedTest = ProviderBoundary(owner)
    blockedTest.store.providers = []
    blockedTest.simulateTest()
    require(blockedTest.store.tests.isEmpty && !blockedTest.error.isEmpty, "已移除连接不能用旧凭据手动探测")
    let reading = ProviderBoundary(owner)
    reading.credentialRead = UUID()
    reading.simulateTest()
    reading.simulateSave()
    require(reading.store.tests.isEmpty && reading.store.writes == 0, "读取凭据期间不能重复测试或保存")
    let auto = ProviderProfile(id: "legacy", name: "旧连接", authentication: "auto")
    let fallback = ProviderBoundary(auto)
    fallback.draft.endpoint = "https://other.invalid/v1"
    fallback.simulateTest()
    fallback.simulateSave()
    require(fallback.store.tests.isEmpty && fallback.store.writes == 0, "自动认证旧配置跨域时也须确认")
    let noKey = ProviderBoundary(owner)
    noKey.draft.authentication = "none"
    noKey.typeSecret("input-ignored")
    noKey.simulateTest()
    require(noKey.store.probeSecrets == [""] && !noKey.dirty, "不认证时不把输入传给探测")
    staged = []
    let rollback = ModelBoundary(standalone)
    rollback.typeSecret("new-secret")
    rollback.store.reject = true
    rollback.simulateSave()
    require(rollback.store.writes == 1 && rollback.saved.isEmpty && staged.count == 1
      && rollback.discarded == staged && rollback.store.profiles == [standalone], "独立模型提交失败只清理新引用")
    let pending = ModelBoundary(standalone)
    pending.credentialRead = UUID()
    pending.simulateSave()
    require(pending.store.writes == 0, "独立模型读取凭据时不能保存")
    let manual = ModelBoundary(model, isNew: true)
    manual.draft.name = ""
    manual.draft.model = " alpha-2 "
    manual.store.providers = [a]
    manual.simulateSave()
    require(manual.saved.first?.name == "alpha-2" && manual.saved.first?.model == "alpha-2",
      "手动添加模型时清理 ID 并以其作为缺省名称")
    let thousand = (0..<1000).map { index -> ModelProfile in
      var next = (index % 2 == 0 ? a : b).applying(to: model)
      next.name = "条目-\(index)"
      next.model = "API-\(index / 2)"
      next.id = "fixture-\(index)"
      return next
    }
    typealias Page = ModelListPage<ModelProfile>
    let end = Page(thousand, page: Int.max)
    require(end.page == 124 && end.count == 125 && end.items.count == 8 && end.total == 1000,
      "千条模型按八条一页分页，极大页号回到末页")
    let allIDs = (0..<end.count).flatMap { Page(thousand, page: $0).items.map(\.id) }
    require(allIDs == thousand.map(\.id), "千条模型逐页无遗漏无重复")
    require(Page([], page: -5).items.isEmpty && Page([], page: -5).page == 0, "空列表与负页号")
    require(Page(Array(thousand.prefix(9)), page: 1).items.map(\.id) == ["fixture-8"]
      && Page(Array(thousand.prefix(8)), page: 1).page == 0, "末页只剩一项时删除自动回上一页")
    require(Page.locate("fixture-999", in: thousand) == 124 && Page.locate("unknown", in: thousand) == nil,
      "定位使用本地记录 ID，缺失时无目标")
    func search(_ q: String) -> [ModelProfile] { Page.matches(thousand, providers: [a, b], query: q) }
    require(search(" 条目-999 ").map(\.id) == ["fixture-999"]
      && search(" api-499 ").map(\.id) == ["fixture-998", "fixture-999"], "跨页按名称和模型 ID 搜索并保留不同服务商")
    require(search("乙").count == 500 && search("TWO").map(\.id) == search("乙").map(\.id)
      && search("未配置").isEmpty && search("  ").count == 1000, "按服务商名称与路由查找、无结果与空白清空")
    let capped = ModelBoundary(model, isNew: true)
    capped.store.profiles = thousand
    capped.store.providers = [a, b]
    capped.simulateSave()
    require(capped.store.writes == 0 && capped.error.contains("1000"), "配置容量已满不能继续写入")
    var rotated = a
    rotated.credentialRevision = 99
    let target = SavedConnection.Target.model(model)
    require(target.matches([model], [a]) && !target.matches([model], [rotated])
      && !target.matches([another], [a]) && !target.matches([model], []), "绑定模型检测回执核对记录、所有者和凭据代次")
    let firstChoice = ProviderModelChoice(id: "alpha", name: "甲")
    let duplicateChoice = ProviderModelChoice(id: "alpha", name: "乙")
    let choices = ProviderModelInventory(ok: true, models: [firstChoice, duplicateChoice], error: nil)
    require(choices.uniqueModels == [firstChoice], "目录重复 ID 只保留第一条")
    let timeout = ProviderModelInventory(ok: false, models: nil, error: "model_inventory_timeout", httpStatus: 401)
    require(timeout.failureMessage(authentication: "bearer").contains("超时")
      && !timeout.failureMessage(authentication: "bearer").contains("密钥"), "目录中断不把残留 401 视为密钥失效")
    func issue(_ expiry: Int64?, _ credential: String? = "owned", _ automatic: Bool = true) -> String? {
      SettingsValidation.accountIssue(expected: "owned", current: credential, expires: expiry, now: 100, automatic: automatic)
    }
    require(issue(161) == nil && issue(160) == "plan_renewal_required"
      && issue(nil) == "plan_renewal_required" && issue(99, "owned", false) == nil,
      "自动检查避开套餐续期窗口，手动刷新可续期")
    require(issue(200, "other") == "account_selection_changed" && issue(200, nil, false) == "account_selection_changed",
      "账号切换和丢失时不探测错误账号")
    require(SettingsValidation.endpoint("https://example.invalid/v1")
      && !SettingsValidation.endpoint("https://a:b@example.invalid/v1")
      && !SettingsValidation.endpoint("https://example.invalid/v1?query")
      && !SettingsValidation.endpoint("https://example.invalid/v1#fragment")
      && !SettingsValidation.endpoint("http://localhost/\0v1"), "根地址拒绝内嵌凭据、查询、片段和截断")
    require(!SettingsValidation.changesOrigin(from: "https://ONE.invalid:443", to: "https://one.invalid/v1")
      && SettingsValidation.changesOrigin(from: "https://one.invalid", to: "http://one.invalid")
      && SettingsValidation.changesOrigin(from: "https://one.invalid", to: "https://one.invalid:4433"),
      "协议、主机和端口共同决定密钥目标")
    let observed = ModelBoundary(model)
    observed.store.providers = [a]
    observed.draft.name = "新名称"
    var snapshot = model
    snapshot.capabilitiesRevision = "fixture-observation"
    snapshot.contextLimit = 32768
    observed.receive([model], [snapshot])
    observed.simulateSave()
    require(observed.saved.first?.name == "新名称" && observed.saved.first?.contextLimit == 32768
      && observed.saved.first?.capabilitiesRevision == "fixture-observation", "手动检查能力后保留未保存名称并可提交")
    let conflict = ModelBoundary(model)
    conflict.store.providers = [a]
    conflict.draft.name = "待提交"
    snapshot.temperature = 0.3
    conflict.receive([model], [snapshot])
    conflict.simulateSave()
    require(conflict.store.writes == 0 && conflict.saved.isEmpty, "能力回执同时含其他参数变化时拒绝覆盖")
    let deleted = ModelBoundary(model)
    deleted.store.providers = [a]
    deleted.draft.name = "旧草稿"
    deleted.receive([model], [])
    deleted.receive([], [snapshot])
    deleted.simulateSave()
    require(deleted.store.writes == 0, "同 ID 删除后再新增时旧草稿不能覆盖新值")
    let sheet = SheetBoundary().exercise(model, owner: a)
    require(sheet.0, "取消模型编辑清空草稿，不写入或启动检测")
    require(sheet.1, "取消服务商新增清空草稿，不写入或启动检测")
    require(sheet.2, "旧模型弹窗回执不能关闭新服务商弹窗")
    require(sheet.3, "同一模型保存回执只定位一次并创建一次检测")
    let connections = (0..<256).map { i in
      ProviderProfile(id: "binding-\(i)", name: "账号-\(i)", endpoint: "https://site-\(i).invalid/v1",
        authentication: "none", routeID: "route-\(i)")
    }
    typealias ProviderPage = ModelListPage<ProviderProfile>
    let last = ProviderPage(connections, page: Int.max)
    require(last.count == 32 && last.page == 31 && last.items.count == 8
      && ProviderPage.locate("binding-255", in: connections) == 31, "服务商按八条分页，末页按连接 ID 定位")
    require((0..<last.count).flatMap { ProviderPage(connections, page: $0).items.map(\.id) } == connections.map(\.id),
      "256 个服务商逐页无遗漏无重复")
    require([" 账号-255 ", "SITE-255", "route-255"].allSatisfy {
      ProviderPage.matches(connections, query: $0).map(\.id) == ["binding-255"]
    } && ProviderPage.matches(connections, query: "空结果").isEmpty, "按名称、路由或地址跨页筛选服务商")
    let limit = ProviderBoundary(owner, isNew: true)
    limit.store.providers = connections
    limit.simulateSave()
    require(limit.store.writes == 0 && limit.error.contains("256"), "服务商配置已满时阻止提交")
    let cache = SettingsModelCatalog()
    typealias CatalogKey = SettingsModelCatalog.Key
    let key = CatalogKey(owner, epoch: 7)
    let firstRequest = cache.begin(key)!
    require(cache.begin(key) == nil && cache.begin(key, refresh: true) == nil, "同一目录在请求中不重复读取凭据")
    cache.finish(firstRequest, choices)
    require(cache.choices(key) == [firstChoice] && cache.begin(key) == nil, "保存成功只保留去重后的模型元数据")
    let alternateWindow = SettingsModelCatalog()
    require(alternateWindow.choices(key).isEmpty, "两个设置窗口不共享目录")
    var same = owner
    same.name = "仅更改名称"
    same.testModel = "alpha"
    require(cache.choices(CatalogKey(same, epoch: 7)) == [firstChoice], "名称或测试模型变化不重复请求目录")
    require(cache.choices(CatalogKey(owner, epoch: 8)).isEmpty, "相同配置在新身份下不能复用")
    for (field, mutate) in [
      ("服务商", { (p: inout ProviderProfile) in p.id = "other" }),
      ("端点", { (p: inout ProviderProfile) in p.endpoint += "/other" }),
      ("路由", { (p: inout ProviderProfile) in p.routeID = "alternate" }),
      ("协议", { (p: inout ProviderProfile) in p.protocolName = "responses" }),
      ("认证", { (p: inout ProviderProfile) in p.authentication = "none" }),
      ("凭据代次", { (p: inout ProviderProfile) in p.credentialRevision = 8 }),
      ("凭据引用", { (p: inout ProviderProfile) in p.credentialID = "rotated" }),
      ("导入引用", { (p: inout ProviderProfile) in p.keyEnvironment = "TEST_KEY" })
    ] {
      var modified = owner
      mutate(&modified)
      let changedKey = CatalogKey(modified, epoch: 7)
      require(cache.choices(changedKey).isEmpty && !key.isCurrent(epoch: 7, providers: [modified], models: []),
        field + "变化后已获取目录失效")
    }
    let staleRefresh = cache.begin(key, refresh: true)!
    require(cache.choices(key).isEmpty, "强制刷新立即撤下历史目录")
    cache.finish(staleRefresh, ProviderModelInventory(ok: false, models: [firstChoice], error: "model_inventory_http", httpStatus: 403))
    cache.finish(staleRefresh, choices)
    require(cache.choices(key).isEmpty, "含旧模型的失败回执与迟到成功都不能恢复已失效目录")
    let emptyRefresh = cache.begin(key)!
    cache.finish(emptyRefresh, ProviderModelInventory(ok: true, models: [], error: nil))
    require(cache.choices(key).isEmpty, "空目录不使用旧成功结果")
    let cancelledRefresh = cache.begin(key)!
    cache.cancel(cancelledRefresh)
    let nextRefresh = cache.begin(key)!
    cache.finish(cancelledRefresh, choices)
    require(cache.choices(key).isEmpty && cache.loading(key), "取消后的旧回执不能填充新请求")
    cache.finish(nextRefresh, choices)
    cache.credentialRemoved(key)
    require(cache.choices(key).isEmpty, "删除凭据后立即撤销目录")
    let removedRequest = cache.begin(key)!
    cache.reconcile(epoch: 7, providers: [], models: [])
    cache.reconcile(epoch: 7, providers: [owner], models: [])
    cache.finish(removedRequest, choices)
    require(cache.choices(key).isEmpty, "删除后恢复相同连接也不接受旧回执")
    let currentRequest = cache.begin(key)!
    cache.clear()
    cache.finish(currentRequest, choices)
    require(cache.choices(key).isEmpty, "关闭窗口后不接收迟到回执")
    let independent = CatalogKey(standalone, epoch: 7, providers: [])!
    require(independent != key && independent.isCurrent(epoch: 7, providers: [], models: [standalone]),
      "独立模型与服务商即使共享密钥引用也不共用目录")
    var account = owner
    account.authentication = "kimi-account"
    let planKey = CatalogKey(account, epoch: 7)
    cache.finish(cache.begin(planKey)!, choices)
    cache.accountChanged("kimi-account", current: account.credentialID, epoch: 7)
    require(cache.choices(planKey) == [firstChoice], "读回相同账号状态不撤销有效目录")
    cache.accountChanged("kimi-account", current: nil, epoch: 7)
    require(cache.choices(planKey).isEmpty, "退出账号后不依赖注册表变更即可撤销目录")
    cache.finish(cache.begin(independent)!, choices)
    cache.credentialRemoved(key)
    require(cache.choices(independent).isEmpty, "移除共用凭据时独立模型也须重新检测")
    print("failures \(failures)")
    if failures > 0 { exit(1) }
  }
}
