// 计时只使用原始存储类型。下面另编译同一段分组代码，用可计数的键检查访问次数。
struct Sample {
  var profiles: [ModelProfile]
  var providers: [ProviderProfile]
  // 实际分组
}
struct MeteredSample {
  struct Owner {
    let value: ProviderProfile
    var id: String { ownerReads += 1; return value.id }
    var name: String { value.name }
  }
  struct ChatModelGroup {
    let key: String
    let name: String
    var models: [ModelProfile]
    var id: String { groupReads += 1; return key }
    init(id: String, name: String, models: [ModelProfile]) {
      key = id
      self.name = name
      self.models = models
    }
  }
  let profiles: [ModelProfile]
  let providers: [Owner]
  // 实际分组
}
var ownerReads = 0, groupReads = 0, failures = 0
func check(_ ok: Bool, _ message: String) {
  print(ok ? "PASS" : "FAIL", message)
  if !ok { failures += 1 }
}

func sample(_ count: Int, _ owners: Int) -> Sample {
  let providers = (0..<owners).map { i in
    ProviderProfile(id: "p-\(i)", name: "供应商 \(i)", endpoint: "https://provider-\(i).invalid/v1", authentication: "none")
  }
  let models = (0..<count).map { i in
    var m = ModelProfile(id: "model-\(i)", name: "测试模型 \(i)", model: "model-\(i)", authentication: "none")
    if owners > 0 {
      let p = providers[min(owners - 1, i * owners / count)]
      m.providerID = p.id
      m.endpoint = p.endpoint
    } else {
      m.endpoint = "https://standalone-\(i).invalid/v1"
    }
    return m
  }
  return Sample(profiles: models, providers: providers)
}

// 只替换 SwiftUI 状态和提交边界。选择、档位重置、禁用和回调均取自面板原文。
final class PanelStore {
  struct Changes { let model: (id: String, effort: String?) }
  var selectedChatChanges: Changes?
  var profileID = ""
  var profiles: [ModelProfile]
  let providers: [ProviderProfile]
  var reads = 0
  var applied: [String] = []
  init(_ data: Sample) {
    profiles = data.profiles
    providers = data.providers
  }
  var chatModelGroups: [ChatModelGroup] {
    reads += 1
    return Sample(profiles: profiles, providers: providers).chatModelGroups
  }
  func deferChatModel(_ m: ModelProfile, effort: String) { applied.append("next/\(m.id)/\(effort)") }
  func chooseChatModel(_ m: ModelProfile, effort: String) { applied.append("now/\(m.id)/\(effort)") }
}
final class Panel {
  let store: PanelStore
  let deferred: Bool
  var groupID = "", modelID = "", effort = "default", showing = true
  init(_ store: PanelStore, deferred: Bool = false) {
    self.store = store
    self.deferred = deferred
  }
  func render() -> (groups: [ChatModelGroup], model: ModelProfile?, disabled: Bool) {
    // 渲染取值
    // 应用禁用条件
    return (groups, model, disabled)
  }
  func appear(_ groups: [ChatModelGroup]) {
    // 初次展示
  }
  func change(_ item: ChatModelGroup) {
    // 切换服务商
  }
  // 选择模型
  func pick(_ item: ModelProfile) { selectModel(item) }
  func apply(_ model: ModelProfile?) {
    // 点击应用
  }
  func cancel() {
    // 点击取消
  }
}

func checkPanel() {
  let store = PanelStore(sample(1000, 2))
  store.profileID = "model-999"
  store.profiles[999].reasoningCapabilities = ["levels"]
  store.profiles[999].reasoningEffort = "high"
  store.profiles[0].thinkingToggleSupported = true
  store.profiles[0].enableThinking = true
  store.profiles[1].reasoningEffort = "unsupported"
  store.selectedChatChanges = .init(model: ("model-999", "low"))
  let panel = Panel(store)
  let first = panel.render()
  panel.appear(first.groups)
  check(store.reads == 1 && panel.groupID == "provider:p-1" && panel.modelID == "model-999" && panel.effort == "high",
        "首次渲染与展示共享一次分组，恢复末项和当前强度")
  panel.change(first.groups[0])
  check(panel.modelID == "model-0" && panel.effort == "thinking-on" && store.reads == 1,
        "切服务商选中该组首项和对应档位，事件不重算分组")
  panel.pick(first.groups[0].models[1])
  check(panel.modelID == "model-1" && panel.effort == "default", "无效默认档回退到默认值")
  let ready = panel.render()
  check(store.reads == 2 && !ready.disabled && ready.model?.id == "model-1", "下次渲染按当前选择重新定位一次")
  panel.apply(ready.model)
  check(!panel.showing && store.applied == ["now/model-1/default"], "即时应用只调用即时选择入口一次")
  let pending = Panel(store, deferred: true)
  pending.appear(pending.render().groups)
  check(pending.modelID == "model-999" && pending.effort == "low", "下轮模式优先恢复待用档位")
  pending.effort = "unsupported"
  check(pending.render().disabled, "不支持的档位不可应用")
  pending.effort = "medium"
  pending.apply(pending.render().model)
  check(!pending.showing && store.applied == ["now/model-1/default", "next/model-999/medium"],
        "下轮模式只提交新档位到下轮入口")
  let changed = Panel(store)
  changed.appear(changed.render().groups)
  let stale = changed.render()
  store.profiles[999].chatVisible = false
  changed.apply(stale.model)
  check(changed.showing && changed.render().disabled && store.applied.count == 2,
        "打开后隐藏模型，旧回调不得提交，下一次渲染禁止应用")
  changed.cancel()
  check(!changed.showing && store.applied.count == 2, "取消只收起面板")
  changed.appear(changed.render().groups)
  check(changed.modelID == "model-0" && changed.effort == "thinking-on", "当前模型不可用时定位到首个可见模型")
  // 下轮目标已经不在可见范围时，不能把它的档位传给第一行。
  let orphan = Panel(store, deferred: true)
  store.profiles[0].reasoningCapabilities = ["levels"]
  store.profiles[0].reasoningEffort = "low"
  store.selectedChatChanges = .init(model: ("model-999", "high"))
  orphan.appear(orphan.render().groups)
  let missing = orphan.render()
  check(orphan.modelID.isEmpty && missing.model == nil && missing.disabled && orphan.effort != "high",
        "下轮目标已隐藏，提示重选且不预选其他模型或套用旧档位")
  orphan.apply(missing.model)
  check(orphan.showing && store.applied.count == 2, "未重新选择时不能暂存其他模型")
  orphan.pick(store.profiles[0])
  let reselected = orphan.render()
  check(!reselected.disabled && orphan.effort == "low", "显式重选后使用新模型自己的强度")
  orphan.apply(reselected.model)
  check(store.applied.last == "next/model-0/low" && store.applied.count == 3, "重选后只提交新模型自己的强度")
  store.selectedChatChanges = .init(model: ("model-0", "ultra"))
  let staleEffort = Panel(store, deferred: true)
  staleEffort.appear(staleEffort.render().groups)
  check(staleEffort.render().disabled && staleEffort.effort != "ultra", "已不支持的待选档位须重新选择")
  store.profiles = []
  changed.appear(changed.render().groups)
  check(changed.groupID.isEmpty && changed.modelID.isEmpty && changed.render().disabled, "无可用模型不允许提交")
}

// 分开测量每次重新取分组和一次取出后重复使用，输入构造及语义断言不计时。
@inline(never) func consume(_ groups: [ChatModelGroup], _ target: String) -> Int {
  groups.count + (groups.last?.models.last?.id == target ? groups.last!.models.count : 0)
}
@inline(never) func scan(_ data: Sample, _ target: String) -> Int {
  consume(data.chatModelGroups, target)
}
func measure(_ name: String, _ count: Int, expected: Int, _ action: () -> Int) {
  precondition(action() == expected && expected > 0)
  var wall = [Double](), cpu = [Double]()
  for _ in 0..<count {
    let t = DispatchTime.now().uptimeNanoseconds
    let start = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID)
    let result = action()
    let duration = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - start
    wall.append(Double(DispatchTime.now().uptimeNanoseconds - t) / 1e6)
    cpu.append(Double(duration) / 1e6)
    precondition(result == expected)
  }
  wall.sort()
  cpu.sort()
  func ms(_ value: Double) -> String { String(format: "%.6f", value) }
  print(name, "n", count, "median_ms", ms(wall[count / 2]), "cpu_ms", ms(cpu[count / 2]),
        "max_ms", ms(wall.last!), "cpu_max_ms", ms(cpu.last!), "check", expected)
}

precondition(Thread.isMainThread)
checkPanel()
check(sample(0, 0).chatModelGroups.isEmpty, "空目录不创建空分组")
var mixed = sample(7, 2)
mixed.profiles[0].chatVisible = false
mixed.profiles[1].providerID = "p-1"
mixed.profiles[2].providerID = "p-0"
mixed.profiles[3].providerID = "p-1"
mixed.profiles[4].providerID = "missing"
mixed.profiles[5].providerID = nil
mixed.profiles[6].providerID = nil
mixed.profiles[6].protocolName = "responses"
mixed.providers.append(ProviderProfile(id: "p-1", name: "重复记录"))
let endpoint = mixed.profiles[4].endpoint
let g = mixed.chatModelGroups
check(g.map(\.id) == ["provider:p-1", "provider:p-0", "connection:chat:" + endpoint, "connection:responses:" + endpoint],
      "首次出现顺序、未知服务商回退及同地址不同协议")
check(g.map(\.name) == ["供应商 1", "供应商 0", endpoint, endpoint], "同 ID 服务商沿用第一条记录")
check(g.flatMap(\.models) == [1, 3, 2, 4, 5, 6].map { mixed.profiles[$0] }, "组内保序且隐藏模型不参与")
mixed.providers[1].name = "新名称"
mixed.profiles[1].chatVisible = false
check(mixed.chatModelGroups[1].name == "新名称" && mixed.chatModelGroups[1].models == [mixed.profiles[3]],
      "下次计算及时响应连接改名与模型隐藏")
mixed.profiles.indices.forEach { mixed.profiles[$0].chatVisible = false }
check(mixed.chatModelGroups.isEmpty, "全部隐藏时不提供不可用模型")

for (count, owners) in [(1,1), (100,25), (1000,1), (1000,25), (1000,256), (1000,0)] {
  let data = sample(count, owners)
  let last = data.profiles.last!.id
  let groups = data.chatModelGroups
  let expected = groups.count + groups.last!.models.count
  print("models", count, "providers", owners)
  check(groups.count == (owners == 0 ? count : owners) && groups.flatMap(\.models) == data.profiles,
        "全量可见模型与分组顺序一致")
  ownerReads = 0
  groupReads = 0
  let probe = MeteredSample(profiles: data.profiles, providers: data.providers.map(MeteredSample.Owner.init))
  let metered = probe.chatModelGroups
  print("owner_id_reads", ownerReads, "group_id_reads", groupReads)
  check(metered.flatMap(\.models) == data.profiles && ownerReads + groupReads <= 4 * (count + owners),
        "键访问次数随模型和服务商数量线性增长")
  if CommandLine.arguments.contains("--timing") {
    measure("groups_once", 15, expected: expected) { scan(data, last) }
    measure("groups_six_reads", 9, expected: expected * 6) { (0..<6).reduce(0) { n,_ in n + scan(data, last) } }
    measure("groups_shared_six", 9, expected: expected * 6) {
      let snapshot = data.chatModelGroups
      return (0..<6).reduce(0) { n,_ in n + consume(snapshot, last) }
    }
  }
}
print("failures", failures)
if failures > 0 { exit(1) }
