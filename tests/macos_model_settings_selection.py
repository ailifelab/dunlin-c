"""从工作树抽取本轮设置逻辑。无 UI、网络和钥匙串，保存只记录发送给 Store 的值。"""
import os
import sys
from pathlib import Path
import subprocess

from macos_language_support import SIMPLIFIED, language_bridge

root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
p = app / "Providers"
s = app / "Settings"
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
for name in ["home", "modules", "tmp"]:
    (out / name).mkdir(exist_ok=True)
env = dict(os.environ, HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"),
           TMPDIR=str(out / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(out / "modules"))
dev = Path(env.get("DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"))
env["SDKROOT"] = str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk")
env["PATH"] = str(dev / "Toolchains/XcodeDefault.xctoolchain/usr/bin") + ":" + env["PATH"]
sel = (p/"ProviderModelSelection.swift").read_text()
inv = (p/"ModelInventoryField.swift").read_text()
reg = (s/"ConfigRegistryStore.swift").read_text()
view = (s/"SettingsView.swift").read_text()
cfg = (p/"ProviderConfigurationView.swift").read_text()


def take(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


# 只代替 SwiftUI 的事件分发和状态容器。两处请求的回执都进入同一份生产回调。
hook = take(sel, ".onChange(of: catalog.readyID(key))", "\n    }").split(" in\n", 1)[1]
assert "catalog.finish(ticket, result)" in sel and "modelCatalog.finish(request, reply)" in view
assert "selected.formIntersection" not in take(sel, "  private func load() {", "\n}\n\nstruct ChatModelPicker")
assert "set: editName" in view and "autofillName: autofillName" in view
assert "saved.testTargetWarning(in: catalog.choices(key))" in inv
assert all(f'"settings.connection.{label}"' in inv for label in ("saved", "result", "test-target", "retry"))
# 连接标识还需要随身份代次切换。绑定到具体的列表，其他视图上的 id 不能替代。
binding = take(cfg, "ProviderModelSelection(provider: provider,", '}.id("settings.catalog")')
if ").id(SettingsModelCatalog.Key(" in binding:
    assert ").id(SettingsModelCatalog.Key(provider, epoch: store.identityEpoch))" in binding
else:
    assert ").id(provider)" in cfg
    assert ").id(provider)" in binding and ".id(store.identityEpoch)" in binding

code = r'''
import Foundation
import Combine
import CDesktop
DECLS
class Store {
  var profiles: [ModelProfile] = [], providers: [ProviderProfile] = []
  var defaultProfileID = "", profileID = ""
  var identityEpoch: Int64 = 1
  var writes = 0, succeeds = true
  var defaults: [String] = []
  func saveSettings() { defaults.append(defaultProfileID) }
  func saveConfiguration(models: [ModelProfile], providers: [ProviderProfile], completion: (Bool, String) -> Void) {
    writes += 1
    guard succeeds else { completion(false, "提交失败"); return }
    self.profiles = models
    self.providers = providers
    completion(true, "")
  }
  SAVE_MODELS
}
// 使用真实的提交后处理，另核对注册表如何区分首次配置、空默认值和隐藏原默认值。
final class RegistryStore: Store {
  struct ConfigRegistry {
    let models: [ModelProfile], providers: [ProviderProfile]
    let revision: Int64 = 1
    let connectionTests: [String]? = nil, modelIssues: [String]? = nil
  }
  var connectionTests: [String] = [], modelIssues: [String] = []
  var configRevision: Int64 = 0, configurationReady = false
  // 该宿主只提交模型列表，没有替换凭据。保留生产回调读取的清理状态。
  let cleanupIssue = false
  var error = ""
  struct Saved { let profileID: String; let defaultProfileID: String? }
  var configSaving = false, conversationPage = "", modelSwitchRequestID = UUID()
  var toolFocusSequence: Int?, trajectoryRunFocus: String?, trajectoryCallFocus: String?
  var modelSwitchPlan: String?, modelSwitchError = ""
  func restore(_ models: [ModelProfile], current: String, selected: String?) {
    let saved: Saved? = Saved(profileID: current, defaultProfileID: selected)
    let registry = ConfigRegistry(models: models, providers: [])
    RESTORE
  }
  ACCEPT
  override func saveConfiguration(models: [ModelProfile], providers: [ProviderProfile], completion: (Bool, String) -> Void) {
    let value = ConfigRegistry(models: models, providers: providers)
    COMMITTED
    completion(true, "")
  }
}
@propertyWrapper final class State<V> {
  var wrappedValue: V
  init(wrappedValue: V) { self.wrappedValue = wrappedValue }
}
struct Picker {
  let store: Store, provider: ProviderProfile, catalog: SettingsModelCatalog
  init(store: Store, provider: ProviderProfile, catalog: SettingsModelCatalog, selected: Set<String>? = nil) {
    self.store = store
    self.provider = provider
    self.catalog = catalog
    if let selected { self.selected = selected }
  }
  // 原有场景的上游 ID 均唯一，按当前行模拟勾选。重号场景直接核验每一份配置。
  var selected: Set<String> {
    get { Set(selectedKeys.map(\.model)) }
    nonmutating set {
      let active = Set(newValue.map { name in
        rows.first(where: { $0.id == name })?.key ?? .init(model: name)
      })
      catalog.setSelection(active, for: key, models: existing)
    }
  }
  var selection: Set<SettingsModelCatalog.ModelKey> { selectedKeys }
  var entries: [SettingsModelCatalog.Row] { rows }
  @State var issue = ""
  @State var page = 0
  var search = ""
  var onSaved: (ProviderProfile) -> Void = { _ in }
  ROWS
  SAVE
  REFRESH
  func delivered() { delivered(catalog.readyID(key)) }
  func delivered(_ id: UUID?) {
    HOOK
  }
  func submit() { save() }
  func ids(_ page: Int = 0) -> [String] { ModelListPage(rows, page: page).items.map(\.id) }
}
final class Field {
  var profile: ModelProfile
  var choices: [ProviderModelChoice]
  var autofillName = true
  init(_ m: ModelProfile, _ rows: [ProviderModelChoice]) { profile=m; choices=rows }
  CHOOSE
  func pick(_ id: String) { choose(id) }
}
struct Binding<Value> {
  let get: () -> Value
  let set: (Value) -> Void
}
struct Editor {
  let store: Store, isNew: Bool
  let original: ModelProfile
  let ownerEpoch: Int64
  @State var beforeModelIDChange: ModelProfile? = nil
  @State var saveRequiresAuthorization = false
  @State var referencePriceRequest = UUID()
  @State var referencePriceTask: Task<Void, Never>? = nil
  @State var referencePriceLoading = false
  @State var referencePrice: ModelReferencePrice? = nil
  @State var draft: ModelProfile
  @State var nameWasEdited = false
  @State var budgetInput: String? = nil
  @State var planningInput: String? = nil
  @State var error = ""
  init(store: Store, isNew: Bool, draft: ModelProfile) {
    self.store = store; self.isNew = isNew; self.draft = draft
    original = draft; ownerEpoch = store.identityEpoch
  }
  func credentialTargetChanged() {}
  func clearReferenceApplication() {}
  func changed(_ before: ModelProfile) {
    let after = draft
    ROUTE_CHANGED
  }
  CURRENT_ROUTE
  NAME
  func type(_ name: String) { editName(name) }
  func change(_ id: String) { changeProvider(id) }
  func typeID(_ id: String) {
    let before = draft
    connectionField(\.model).set(id)
    changed(before)
  }
  func typeEndpoint(_ value: String) {
    let before = draft
    connectionField(\.endpoint).set(value)
    changed(before)
  }
  func pick(_ id: String, _ rows: [ProviderModelChoice]) {
    let before = draft
    let field = Field(draft, rows)
    field.autofillName = autofillName
    field.pick(id)
    chooseInventoryModel(field.profile)
    changed(before)
  }
}
@main enum SelectionChecks {
  static func main() {
    var failures = 0
    func check(_ ok: Bool, _ description: String) {
      print(ok ? "PASS" : "FAIL", description)
      if !ok { failures += 1 }
    }
    let p = ProviderProfile(id: "p", name: "P", authentication: "none")
    let key = SettingsModelCatalog.Key(p, epoch: 1)
    var renamed = p
    renamed.name = "改名"; renamed.testModel = "first"
    check(key == SettingsModelCatalog.Key(renamed, epoch: 1), "补测模型或改名不清空目录勾选")
    check(key != SettingsModelCatalog.Key(p, epoch: 2), "身份代次切换必须重新定位目录")
    var moved = p
    moved.endpoint += "/other"
    check(key != SettingsModelCatalog.Key(moved, epoch: 1), "服务地址变化不得重用目录")
    moved = p; moved.credentialRevision = 9
    check(key != SettingsModelCatalog.Key(moved, epoch: 1), "凭据修订变化不得重用目录")
    moved = p; moved.id = "other"
    check(key != SettingsModelCatalog.Key(moved, epoch: 1), "相同地址不得跨服务商串用勾选")
    let s = Store(), catalog = SettingsModelCatalog()
    var a = p.applying(to: ModelProfile())
    a.id = "original"; a.model = "A"; a.name = "Alpha"; a.maxOutput = 4096
    a.chatVisible = true; a.inputModalities = ["text"]
    a.reasoningCapabilities = ["high"]; a.reasoningEffort = "high"
    var peer = a; peer.id = "peer"; peer.providerID = "other"
    s.providers = [p]; s.profiles = [a,peer]; s.profileID = a.id
    let rowA = ProviderModelChoice(id:"A", name:"Alpha", contextLimit:8192, outputLimit:1024,
      reasoningCapabilities:["low"], inputModalities:["text","image"])
    let rowB = ProviderModelChoice(id:"B", name:"Beta", outputLimit:2048)
    let rowC = ProviderModelChoice(id:"C", name:"Gamma")
    let rows = [rowA] + (1...15).map { ProviderModelChoice(id:"mid-\($0)", name:"mid-\($0)") } + [rowB]
    func reply(_ data:[ProviderModelChoice]?, _ refresh:Bool = false) {
      let ticket = catalog.begin(key, refresh:refresh)!
      catalog.finish(ticket, ProviderModelInventory(ok:data != nil, models:data, error:data == nil ? "model_inventory_timeout" : nil))
    }
    reply(rows)
    let picker = Picker(store:s,provider:p,catalog:catalog,selected:["A","B"])
    check(picker.ids().count == 8 && picker.ids(1).count == 8 && picker.ids(2) == ["B"] && s.writes == 0,
          "F1 翻页 8/8/1 不提交")
    picker.submit()
    check(s.writes == 1 && s.profiles.count == 3 && s.profiles[0] == a, "F1 勾选 B 不改原 A 的完整参数")
    check(s.profiles[1] == peer && s.profiles.last?.maxOutput == 2048, "F1 只初始化新模型，保留其他服务商同名模型")
    check(s.profileID == a.id && s.defaultProfileID.isEmpty && s.defaults.isEmpty, "F2 保留显式空默认值与当前聊天")
    let fresh = RegistryStore()
    fresh.providers = [p]
    Picker(store:fresh,provider:p,catalog:catalog,selected:["A"]).submit()
    check(!fresh.profileID.isEmpty && fresh.defaultProfileID == fresh.profileID && fresh.defaults == [fresh.profileID],
          "F2 首次配置保持注册表现有默认逻辑")
    let registry = RegistryStore()
    var implicit = a
    implicit.chatVisible = nil
    implicit.keyEnvironment = "SYNTHETIC_REFERENCE_ONLY"
    registry.providers = [p]; registry.profiles = [implicit]; registry.profileID = a.id
    Picker(store:registry,provider:p,catalog:catalog,selected:["A","B"]).submit()
    check(registry.profiles.first == implicit, "F1 未显式设置的可见性与原模型引用不发生变化")
    check(registry.defaults == [""] && registry.defaultProfileID.isEmpty && registry.profileID == a.id,
          "F2 注册表一次保存空默认值，不二次写偏好")
    registry.defaultProfileID = a.id
    Picker(store:registry,provider:registry.providers[0],catalog:catalog,selected:["B"]).submit()
    check(registry.profileID == a.id && registry.defaultProfileID == registry.profiles.last?.id
          && registry.defaults.count == 2, "F2 隐藏原默认模型只回退新聊天默认值")
    Picker(store:registry,provider:registry.providers[0],catalog:catalog,selected:["A","B"]).submit()
    implicit.chatVisible = true
    check(registry.profiles.first == implicit, "F1 重新显示原模型时不重置任何参数")
    let saved = s.providers[0]
    check(saved.testModel == "A", "F3 沿用首个测试目标的已有契约")
    let updated = ProviderModelInventory(ok:true,models:[rowB],error:nil,httpStatus:200)
    let result = SavedConnection(target:.provider(saved),epoch:1).result(updated)
    check(result.success && result.message.contains("目录已连接") && !result.message.contains("未找到"),
          "F3 仅测试目标缺失时目录仍成功")
    let receipt = SavedConnection(target:.provider(saved),epoch:1)
    check(receipt.testTargetWarning(in:[rowB])?.contains("测试模型“A”") == true
      && receipt.testTargetWarning(in:[rowA,rowB]) == nil && receipt.testTargetWarning(in:[]) == nil,
      "F3 只在成功目录确实缺少测试模型时单独提示目标")
    check(SavedConnection(target:.provider(p),epoch:1).testTargetWarning(in:[rowB]) == nil
      && SavedConnection(target:.model(a),epoch:1).testTargetWarning(in:[rowB]) == nil
      && !receipt.result(nil).success && !receipt.result(ProviderModelInventory(ok:true,models:[],error:nil)).success,
      "F3 未设测试目标、模型保存和无效回执不会误报")
    let missing = SavedConnection(target:.model(a),epoch:1).result(updated)
    check(!missing.success && missing.message.contains("未找到"), "F3 保存模型本身仍核验目录是否包含其 ID")
    let t = Store()
    t.providers=[p]; t.profiles=[a]; t.profileID=a.id; t.defaultProfileID=a.id
    var pending = Picker(store:t,provider:p,catalog:catalog,selected:["A","B"])
    reply(nil,true)
    pending.delivered()
    check(pending.selected == ["A","B"] && pending.ids() == ["A"], "F4 刷新失败保留草稿，撤下旧目录")
    pending.submit()
    check(t.writes == 0, "F4 不提交无法核对的目录项")
    catalog.discard(key)
    reply([rowA,rowC])
    pending.page = 2
    pending.delivered()
    check(pending.page == 0 && pending.issue.contains("已移除 1 个"), "F4 提示移除过时草稿并回到第一页")
    pending.submit()
    check(t.writes == 1 && pending.selected == ["A"], "F4 页头重试成功移除已消失的 B，允许立即保存")
    check(t.profileID == a.id && t.defaultProfileID == a.id, "F2 有效默认值和当前聊天不变")
    // 首次提交补全了测试目标。界面以整个服务商为标识，旧视图必须拒绝再写。
    pending.submit()
    check(t.writes == 1 && pending.issue.contains("连接已更改"), "F4 拒绝从旧服务商对象再次提交")
    pending = Picker(store:t,provider:t.providers[0],catalog:catalog,selected:["A"])
    pending.selected = ["A","B"]
    let previous = catalog.readyID(key)
    reply([rowA,rowC],true)
    pending.delivered()
    check(previous != nil && previous != catalog.readyID(key), "F4 即使目录内容相同也能收到新一轮成功回执")
    check(pending.selected == ["A"], "F4 列表刷新与页头重试一致")
    pending.selected = ["B"]
    let stale = catalog.readyID(key)
    let cancelled = catalog.begin(key, refresh:true)!
    pending.delivered(stale)
    check(pending.selected == ["B"] && catalog.readyID(key) == nil, "F4 新请求期间旧回执不能删草稿")
    pending.delivered()
    catalog.cancel(cancelled)
    pending.delivered()
    catalog.finish(cancelled,updated)
    pending.delivered()
    check(pending.selected == ["B"] && catalog.choices(key).isEmpty, "F4 取消和迟到成功保留未提交的勾选与取消勾选")
    reply([],true)
    pending.delivered()
    check(pending.selected == ["B"], "F4 空目录不清空勾选")
    reply([rowB],true)
    pending.delivered()
    check(pending.selected == ["B"], "F4 重新出现的 B 保留，已取消勾选的原有 A 不会被重新选中")
    t.succeeds = false
    pending.submit()
    check(t.profiles == [a] && pending.selected == ["B"] && pending.issue == "提交失败",
          "F4 持久化失败保留原配置和勾选，可继续重试")
    t.succeeds = true
    pending.submit()
    var hidden = a
    hidden.chatVisible = false
    check(t.profiles.first == hidden && t.profiles.last?.model == "B" && t.profileID == a.id,
          "F1 重试仅隐藏旧模型，不删除或切换当前聊天")
    var named = p; named.testModel = "指定目标"
    let other = Store()
    other.providers = [named]
    other.profiles = [a]
    let existing = Picker(store:other,provider:named,catalog:catalog,selected:["A","B"])
    existing.delivered()
    existing.submit()
    check(existing.selected == ["A","B"] && other.providers.first?.testModel == "指定目标",
          "F3 保留已配置的目录外模型和明确指定的测试目标")
    let duplicates = Store(), window = SettingsModelCatalog()
    var hiddenFirst = a
    hiddenFirst.chatVisible = false
    var visibleSecond = a
    visibleSecond.id = "other-settings"; visibleSecond.name = "第二套参数"
    visibleSecond.chatVisible = true; visibleSecond.temperature = 0.5
    var another = p; another.id = "other"
    duplicates.profiles = [hiddenFirst, visibleSecond, peer]
    duplicates.providers = [p, another]
    let ticket = window.begin(key)!
    window.finish(ticket, ProviderModelInventory(ok:true,models:[rowA,rowB],error:nil))
    let separate = Picker(store:duplicates,provider:p,catalog:window)
    let firstID = SettingsModelCatalog.ModelKey(model:"A",profileID:hiddenFirst.id)
    let secondID = SettingsModelCatalog.ModelKey(model:"A",profileID:visibleSecond.id)
    let remoteID = SettingsModelCatalog.ModelKey(model:"B")
    check(separate.entries.map(\.key) == [firstID,secondID,remoteID] &&
      separate.entries[1].profile == visibleSecond && separate.selection == [secondID],
      "同一上游 ID 的本地配置分别编辑和勾选，批量范围仅含可见项")
    separate.submit()
    check(duplicates.profiles == [hiddenFirst,visibleSecond,peer] && !window.hasEdits(key),
      "直接保存不改变重号配置的可见性、参数或其他服务商")
    let currentProvider = duplicates.providers[0]
    window.setSelection([firstID,remoteID], for:key, models:[hiddenFirst,visibleSecond])
    let away = Picker(store:duplicates,provider:another,catalog:window)
    check(away.selection == [.init(model:peer.model,profileID:peer.id)] && duplicates.writes == 1,
      "切服务商不提交，不复用其他连接的选项")
    let returning = Picker(store:duplicates,provider:currentProvider,catalog:window)
    check(returning.selection == [firstID,remoteID] && window.hasEdits(key),
      "重建目录恢复跨页勾选、取消勾选和未保存的远端项")
    returning.submit()
    hiddenFirst.chatVisible = true; visibleSecond.chatVisible = false
    check(duplicates.profiles.count == 4 && duplicates.profiles[0] == hiddenFirst &&
      duplicates.profiles[1] == visibleSecond && duplicates.profiles[2] == peer &&
      duplicates.profiles[3].model == "B" && !window.hasEdits(key), "按配置 ID 保存，新增项只写入一次")
    window.setSelection([], for:key, models:[hiddenFirst,visibleSecond])
    window.credentialRemoved(key)
    check(!window.hasEdits(key), "删除连接凭据后不沿用旧勾选")
    window.setSelection([secondID], for:key, models:[hiddenFirst,visibleSecond])
    var changedWire = hiddenFirst
    changedWire.model = "changed"
    window.reconcile(epoch:1,providers:[p],models:[changedWire,visibleSecond])
    window.reconcile(epoch:1,providers:[p],models:[hiddenFirst,visibleSecond])
    check(window.selection(key,models:[hiddenFirst,visibleSecond]) == [firstID,secondID],
      "曾经改绑的本地配置不恢复旧勾选，同连接其他配置保留选择")
    window.setSelection([remoteID], for:key, models:[])
    window.reconcile(epoch:1,providers:[p],models:[duplicates.profiles[3]])
    window.reconcile(epoch:1,providers:[p],models:[])
    check(!window.hasEdits(key), "手动保存过的远端项在删除后不会因历史勾选被重建")
    window.setSelection([remoteID], for:key, models:[])
    window.reconcile(epoch:2,providers:[p],models:[])
    check(!window.hasEdits(key), "身份变化清除目录草稿")
    window.setSelection([remoteID], for:key, models:[])
    window.clear()
    check(!window.hasEdits(key), "关闭设置时清除目录草稿")
    var m = p.applying(to: ModelProfile()); m.name = ""; m.model = ""
    let field = Field(m,rows)
    field.pick("A"); field.pick("B")
    check(field.profile.name == "Beta" && field.profile.model == "B", "F5 连续改选名称跟随最新 ID")
    field.autofillName = false; field.profile.name = "自定"
    field.pick("A")
    check(field.profile.name == "自定", "F5 手填名称保持不变")
    var compatible = a
    compatible.fillMissingContext(.init(id:"A", name:"Alpha", contextLimit:32768, inputLimit:24000,
      outputLimit:8192, reasoningCapabilities:["levels"]))
    check(compatible.contextLimit == 32768 && compatible.inputLimit == 24000 &&
      compatible.reasoningEffort == "high" && compatible.maxOutput == a.maxOutput, "同一模型兼容的提示仍可补齐缺失窗口")
    var conflict = a
    conflict.fillMissingContext(.init(id:"A", name:"Alpha", contextLimit:32768, outputLimit:1024))
    check(conflict == a, "输出上限单独冲突时不补写半份目录信息")
    conflict.fillMissingContext(.init(id:"A", name:"Alpha", inputLimit:24000, reasoningCapabilities:["low"]))
    check(conflict == a, "当前强度与目录冲突时不改变已有设置")
    let editing = Field(a,rows)
    editing.autofillName = false
    editing.pick("A")
    check(editing.profile == a, "F1 已有模型在编辑器重复选择相同 ID 不应静默降低预算")
    editing.pick("B")
    check(editing.profile.name == a.name && editing.profile.model == "B", "F5 编辑已有模型保持原名称")
    check(editing.profile.advertisedOutputLimit == 2048 && editing.profile.maxOutput == 2048,
          "F1 显式更换模型 ID 时仍载入对应模型的上限")
    let owners = Store()
    owners.providers = [p, ProviderProfile(id:"other", name:"Other", authentication:"none")]
    let editor = Editor(store:owners,isNew:true,draft:m)
    editor.pick("A",rows); editor.pick("B",rows)
    check(editor.draft.name == "Beta", "F5 自动回填不会被标成手填")
    editor.typeID("manual-id")
    check(editor.draft.name.isEmpty, "F5 改为手填 ID 时不沿用目录中的旧名称")
    editor.pick("A",rows); editor.type("Alpha"); editor.pick("B",rows)
    check(editor.draft.name == "Alpha" && editor.draft.model == "B", "F5 手填与目录相同的名称也保留")
    editor.type("我的模型"); editor.change("other")
    check(editor.draft.name == "我的模型" && editor.draft.model.isEmpty && editor.draft.providerID == "other",
          "F5 切换服务商仅保留手填名称")
    editor.type("  "); editor.pick("B",rows)
    check(editor.draft.name == "Beta", "F5 清空后恢复自动填名")
    editor.change("p")
    check(editor.draft.name.isEmpty && editor.draft.model.isEmpty, "F5 换服务商不会保留旧目录自动名称")
    let savedEditor = Editor(store:owners,isNew:false,draft:a)
    savedEditor.pick("B",rows)
    check(savedEditor.draft.name == a.name, "F5 编辑已有模型不会开启自动填名")
    var prior = a
    prior.model = "alpha"; prior.temperature = 0.4; prior.contextLimit = 16384
    prior.contextBudget = 8192; prior.contextPlanningInputLimit = 1024
    prior.inputModalities = ["text","image"]; prior.inputLimit = 12000
    prior.deploymentLimit = 15000; prior.outputLimit = 6000; prior.advertisedOutputLimit = 6200
    prior.capabilitiesRevision = "sample-revision"; prior.contextSource = "provider-model-inventory"
    owners.profiles = [prior]
    let undo = Editor(store:owners,isNew:false,draft:prior)
    undo.draft.temperature = 0.7
    var expected = undo.draft
    undo.typeID("alph"); undo.typeID("other")
    check(undo.draft.temperature == nil && undo.draft.capabilitiesRevision == nil &&
      undo.draft.contextBudget == nil, "不同模型不能继承原能力或预算")
    undo.type("改名"); expected.name = "改名"
    undo.typeID("alpha")
    check(undo.draft == expected, "手动改回原 ID 保留本次已编辑参数、名称、预算和能力")
    undo.typeID("")
    undo.pick("alpha", [ProviderModelChoice(id:"alpha",name:"同一模型",outputLimit:64)])
    check(undo.draft == expected, "手动改错后从目录选回同一模型也不覆盖参数")
    undo.typeID("alph"); undo.typeID(" alpha ")
    check(undo.draft == expected, "保存会去掉的首尾空格也不会重置原参数")
    let routes = [rowB, ProviderModelChoice(id:"alpha",name:"原模型",outputLimit:64)]
    undo.pick("B", routes)
    check(undo.draft.maxOutput == 2048 && undo.draft.temperature == nil,
      "真正换到目录 B 时使用 B 的上限")
    undo.pick("alpha", routes)
    check(undo.draft == expected, "目录 A 到 B 再回 A 恢复原输出上限和能力")
    let mixed = Editor(store:owners,isNew:false,draft:prior)
    mixed.pick("B", routes)
    mixed.typeID("alpha")
    check(mixed.draft == prior, "从目录选 B 后手动改回 A 也恢复原参数")
    let different = Editor(store:owners,isNew:false,draft:prior)
    different.typeID("alph")
    different.typeEndpoint("https://changed.invalid/v1")
    different.typeID("alpha")
    check(different.draft.capabilitiesRevision == nil && different.draft.contextBudget == nil,
      "即使远端 ID 相同，另一端点不能恢复原参数")
    let changedCredential = Editor(store:owners,isNew:false,draft:prior)
    changedCredential.typeID("alph")
    owners.providers[0].credentialRevision = 12
    changedCredential.typeID("alpha")
    check(changedCredential.draft.contextPlanningInputLimit == nil && changedCredential.draft.temperature == nil,
      "原服务商凭据版本已变，不能恢复旧能力")
    owners.providers[0] = p
    var limit = prior
    limit.maxOutput = 6001
    check(limit.outputLimitIssue?.contains("0–6000") == true && limit.outputLimitIssue?.contains("超出 1") == true,
      "最大输出按部署与服务商更低的上限提示可填范围和超出量")
    limit.maxOutput = 6000
    check(limit.outputLimitIssue == nil, "上限本身可以保存且不提示错误")
    limit.protocolName = "anthropic"; limit.maxOutput = 0
    check(limit.outputLimitIssue?.contains("1–6000") == true, "Anthropic 的下限从 1 开始")
    let staleID = Editor(store:owners,isNew:false,draft:prior)
    staleID.typeID("alph")
    owners.identityEpoch += 1
    staleID.typeID("alpha")
    check(staleID.draft.capabilitiesRevision == nil && staleID.draft.temperature == nil,
      "身份换代后不恢复旧参数")
    let identities = RegistryStore()
    var hiddenDefault = prior; hiddenDefault.chatVisible = false
    var visible = peer; visible.id = "shown"; visible.chatVisible = true
    let both = [hiddenDefault, visible]
    identities.restore(both, current:hiddenDefault.id, selected:hiddenDefault.id)
    check(identities.defaultProfileID == visible.id && identities.profileID == hiddenDefault.id,
      "切换身份后隐藏默认回退到可见项，当前聊天不变")
    identities.restore(both, current:hiddenDefault.id, selected:"")
    check(identities.defaultProfileID.isEmpty && identities.profileID == hiddenDefault.id,
      "身份切换保留显式空默认值")
    identities.restore(both, current:hiddenDefault.id, selected:nil)
    check(identities.defaultProfileID == visible.id && identities.profileID == hiddenDefault.id,
      "旧偏好缺失默认值时不能沿用已隐藏的当前模型")
    identities.restore([hiddenDefault], current:hiddenDefault.id, selected:"removed")
    check(identities.defaultProfileID.isEmpty && identities.profileID == hiddenDefault.id,
      "无可见模型时不能用隐藏模型填充默认值")
    identities.restore(both, current:hiddenDefault.id, selected:visible.id)
    check(identities.defaultProfileID == visible.id && identities.profileID == hiddenDefault.id,
      "身份切换保留仍然可用的默认模型")
    print("failures",failures)
    if failures != 0 { exit(1) }
  }
}
'''
decls = [
    take((p/"Models.swift").read_text(),"struct ModelProfile:", "struct ContextPreferences:"),
    take(reg,"enum ProviderRetryPolicy:", "struct TurnCredentialRoute:"),
    take(reg,"struct ProviderTestIdentity:", "struct ProviderConnectionTest:"),
    take(reg,"enum ModelConnectionFeedback", "struct ConfigImportSource:"),
    take(sel,"struct ProviderModelChoice:", "extension WorkspaceStore"),
    take(inv,"extension ModelProfile {", "struct SavedConnectionView:"),
    take(cfg,"struct ModelParameterPatch", "struct CredentialDestinationConfirmation"),
]
for token, part in [
    ("DECLS", "\n".join(decls)),
    ("SAVE_MODELS",take(sel,"  func saveProviderModels(", "\n}\nstruct ProviderModelSelection:")),
    ("RESTORE",take((app/"Platform/IdentityStore.swift").read_text(),
                     "        self.configSaving = false\n", "        self.theme = saved?.theme")),
    ("ACCEPT",take(reg,"  func acceptConfiguration(", "\n  }") + "\n  }"),
    ("COMMITTED",take(reg,"          let firstManualModel =", '          completion(true, "")')),
    ("ROWS",take(sel,"  private var key: SettingsModelCatalog.Key", "  var body: some View")),
    ("SAVE",take(sel,"  private func save() {", "  private func load() {")),
    ("REFRESH",take(sel, "  private func reconcileSelection()", "  private func save() {")),
    ("HOOK", hook),
    ("NAME",take(view, "  private var autofillName:", "  private func loadSecret() {")),
    ("CURRENT_ROUTE",take(view, "  private var inventoryRouteCurrent:", "  private var hasConfigurationLock:")),
    ("ROUTE_CHANGED",take(view, "    .onChange(of: draft) { before, after in", "\n    }").split("\n", 1)[1]),
    ("CHOOSE",take(inv,"  private func choose(", "  private func load() {"))]:
    assert code.count("  "+token+"\n" if token!="DECLS" else token+"\n")==1
    code=code.replace(token+"\n",part+"\n")
(out/"Selection.swift").write_text(code)
objects = []
prefix = Path(env.get("HOMEBREW_PREFIX", "/opt/homebrew"))
sanitize = env.get("QA20_ASAN") == "1"
for f in ["modules/context/budget.c","modules/providers/registry.c","dunlin-compact/plugins/model/model.c", "dunlin-compact/plugins/model/protocol.c"]:
    obj = out/(Path(f).stem+".o")
    subprocess.run(["clang","-std=c11","-D_DARWIN_C_SOURCE","-Os",*(["-fsanitize=address"] if sanitize else []),
                    "-ffunction-sections","-Iinclude","-I",prefix/"opt/json-c/include","-c",f,"-o",obj],
                   env=env,cwd=root,check=True)
    objects.append(obj)
sources = [p/(f+".swift") for f in ("ModelDeploymentConfirmation","ModelCapabilityRecord","ModelContextBudget",
                                    "PublicModelPricing","ReferencePriceNumber")]
subprocess.run(["swiftc", *language_bridge(out), *(["-sanitize=address"] if sanitize else []),"-parse-as-library","-warnings-as-errors",
                "-swift-version","5","-I",app.parent/"CDesktop","-Iinclude",
                "-module-cache-path",out/"modules","-Xlinker","-dead_strip",out/"Selection.swift",
                *sources,*objects,"-o",out/"selection"],env=env,cwd=root,check=True)
subprocess.run([out/"selection", *SIMPLIFIED],env=env,cwd=root,check=True)
