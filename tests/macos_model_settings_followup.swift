// 只暂停持久化回调，并在发送前截取产品编码出的预览请求。没有真实工作区。
final class ChatStore {
  struct Chat { let id, model: String }
  var selected: String? = "A", profileID = "alpha", identityEpoch: Int64 = 1
  var chats = [Chat(id: "A", model: "alpha"), Chat(id: "B", model: "beta")]
  var selectedChat: Chat? { chats.first { $0.id == selected } }
  var profiles = ["alpha", "beta"].map { ModelProfile(id: $0, reasoningCapabilities: ["levels"]) }
  let providers: [ProviderProfile] = []
  let selectedChatBusy = false, terminating = false, workspaceTransitioning = false, creatingChat = false
  let checkingConnection = false, configurationReady = true, attachmentInteraction = false
  let pendingIdentitySwitch: String? = nil, handle: Int? = 1, configRevision = 7
  var modelSwitchRequestID = UUID(), modelSwitchError = "", error = ""
  var configSaving = false, switchingModel = false, settingsWrites = 0
  var previews: [[String: String]] = []
  var finish: ((Bool) -> Void)?
  func saveSettings() { settingsWrites += 1 }
  func saveConfiguration(models: [ModelProfile], providers: [ProviderProfile],
                         completion: @escaping (Bool, String) -> Void) {
    precondition(!configSaving)
    let epoch = identityEpoch
    configSaving = true
    finish = { [self] ok in
      finish = nil
      configSaving = false
      guard epoch == identityEpoch else { completion(false, "身份已变化"); return }
      if ok { profiles = models }
      completion(ok, ok ? "" : "合成保存失败")
    }
  }
  // 选择回调
  // 预览请求
    _ = (h, epoch)
    let object = try! JSONSerialization.jsonObject(with: Data(raw.utf8)) as! [String: Any]
    previews.append(object.compactMapValues { $0 as? String })
  }
}

// 目录使用纯内存回执，保留真实的任务调度、去重、淘汰及提示按钮动作。
final class Callbacks {
  private var cancelled = false
  func cancel() { cancelled = true }
  func isCancelled() -> Bool { cancelled }
}
let success = ProviderModelInventory(ok: true, models: [ProviderModelChoice(id: "m", name: "甲")], error: nil)
// 每个窗口的请求边界单独计数。主线程读数，目录任务在后台递增。
final class DirectoryProbe {
  private let lock = NSLock()
  private var count = 0
  var starts: Int { lock.withLock { count } }
  func record() { lock.withLock { count += 1 } }
}
func fetchNativeModelInventory(profile: ModelProfile, directory: DirectoryProbe, secret: String?, cancellation: Callbacks,
                               allowAccountRefresh: Bool) -> ProviderModelInventory? {
  precondition(!allowAccountRefresh && secret == nil && profile.authentication == "none")
  directory.record()
  return success
}
@MainActor final class DirectoryStore {
  var identityEpoch: Int64 = 2
  var busy = false, hasChatRuns = false, managingConfigurationAvailable = true
  var providers = (0..<10).map { ProviderProfile(id: "p\($0)", authentication: "none") }
  var profiles: [ModelProfile] = []
  let directory = DirectoryProbe()
  var starts: Int { directory.starts }
}
@MainActor struct SavedConnectionView {
  let store: DirectoryStore, catalog: SettingsModelCatalog
  // 提示状态
  func display() -> (text: String, canRetry: Bool) {
    // 提示取值
    let text = // 提示文本
    let disabled = // 重试禁用
    // 重试条件
    { return (text, !disabled) }
    return (text, false)
  }
}
// 视图值可以被按钮闭包复制，状态由同一窗口的所有副本共享。
@propertyWrapper final class Stored<Value> {
  var wrappedValue: Value
  init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}
@MainActor struct Window {
  let store = DirectoryStore(), modelCatalog = SettingsModelCatalog()
  @Stored var savedConnection: SavedConnection? = nil
  @Stored var scheduledCheck: (id: UUID, key: SettingsModelCatalog.Key)? = nil
  @Stored var requestedCatalog: SettingsModelCatalog.Key? = nil
  @Stored var currentSection = "模型"
  func applyNavigation(_ section: String, provider: ProviderProfile?) { currentSection = section }
  // 窗口调度
  var banner: SavedConnectionView? {
    guard let saved = savedConnection, let key = savedKey else { return nil }
    return // 构造提示
  }
  func saveFirst() {
    savedConnection = SavedConnection(target: .provider(store.providers[0]), epoch: store.identityEpoch)
  }
  func refresh(_ number: Int) {
    let key = SettingsModelCatalog.Key(store.providers[number], epoch: store.identityEpoch)
    modelCatalog.finish(modelCatalog.begin(key, refresh: true)!, success)
  }
  func run() async { await checkSavedDirectory() }
  func reconcile() { reconcileCatalog() }
}

@main enum Followup {
  static var failures = 0
  static func check(_ ok: Bool, _ note: String) {
    if !ok { failures += 1 }
    print(ok ? "PASS" : "FAIL", note)
  }
  static func chatChecks() {
    for action in ["留在 A", "切到 B", "取消选中", "A 已换模型", "换身份", "A 保存失败", "切到 B 后失败",
                   "切到同模型的 B 后失败", "仅聊天模型变更", "仅当前选择变更"] {
      let s = ChatStore()
      s.chooseChatModel(s.profiles[0], effort: "high")
      precondition(s.configSaving && s.previews.isEmpty)
      switch action {
      case "切到 B", "切到 B 后失败": s.selected = "B"; s.profileID = "beta"
      case "切到同模型的 B 后失败": s.chats[1] = .init(id: "B", model: "alpha"); s.selected = "B"
      case "仅聊天模型变更": s.chats[0] = .init(id: "A", model: "beta")
      case "仅当前选择变更": s.profileID = "beta"
      case "取消选中": s.selected = nil; s.profileID = "beta"
      case "A 已换模型": s.chats[0] = .init(id: "A", model: "beta"); s.profileID = "beta"
      case "换身份": s.identityEpoch += 1
      default: break
      }
      let expected = s.profileID, ok = !action.hasSuffix("失败")
      s.finish!(ok)
      if let body = s.previews.first { print("请求", body["op"]!, body["chat"]!, body["target"]!) }
      check(!s.switchingModel && s.previews.isEmpty && s.settingsWrites == 0 && expected == s.profileID
            && s.error == (action == "A 保存失败" ? "合成保存失败" : "")
            && s.profiles[0].reasoningEffort == (ok && action != "换身份" ? "high" : nil),
            action + "，只处理发起方的强度保存结果")
    }
    for action in ["未选择聊天", "期间打开 A", "期间改选其他模型"] {
      let s = ChatStore()
      s.selected = nil
      s.chooseChatModel(s.profiles[1], effort: "high")
      if action == "期间打开 A" { s.selected = "A" }
      if action == "期间改选其他模型" { s.profileID = "" }
      let original = s.profileID, stable = action == "未选择聊天"
      s.finish!(true)
      check(s.profileID == (stable ? "beta" : original) && s.previews.isEmpty
            && s.settingsWrites == (stable ? 1 : 0), action + "，只在选择未变化时应用")
    }
    for effort in ["high", "default"] {
      let s = ChatStore()
      s.chooseChatModel(s.profiles[1], effort: effort)
      let request = s.previews.first
      check(!s.configSaving && s.switchingModel && s.previews.count == 1
            && request?["op"] == "chats.model.preview" && request?["chat"] == "A"
            && request?["target"] == "beta" && request?["thinkingControl"] == (effort == "default" ? nil : effort),
            "主动换模型仍只为 A 预览一次 " + effort)
    }
    let unchanged = ChatStore()
    unchanged.selected = nil
    unchanged.chooseChatModel(unchanged.profiles[0], effort: "high")
    unchanged.finish!(true)
    check(unchanged.settingsWrites == 0 && unchanged.profileID == "alpha" && unchanged.previews.isEmpty,
          "没有聊天且只改当前模型强度，无需二次写偏好")
  }
  @MainActor static func main() async {
    chatChecks()
    let w = Window()
    w.store.busy = true
    w.saveFirst()
    await w.run()
    check(w.store.starts == 0 && w.banner!.display().text.contains("空闲后"), "未调度的任务仍可等待空闲")
    w.store.busy = false
    await w.run()
    let first = w.banner!.key
    for n in 1...7 { w.refresh(n) }
    check(w.banner!.display().text.contains("目录已连接") && w.store.starts == 1, "八个连接以内仍有保存结果")
    w.refresh(8)
    let evicted = w.banner!.display()
    print("第九个连接", evicted.text, "可重试", evicted.canRetry, "自动请求", w.store.starts)
    check(w.modelCatalog.state(first) == nil && evicted.canRetry && !evicted.text.contains("正在检测"),
          "淘汰后结束进度，保留已保存状态和重新检测入口")
    for busy in [true, false, true, false] {
      w.store.busy = busy
      await w.run()
      check(w.banner!.display().canRetry == !busy && w.store.starts == 1, "忙闲变化不自动重读，忙碌时禁用重试")
    }
    w.banner!.retry()
    await w.run()
    await w.run()
    check(w.store.starts == 2 && w.banner!.display().text.contains("已连接"), "手动重试只发一次，恢复成功结果")
    let ticket = w.modelCatalog.begin(first, refresh: true)!
    check(!w.banner!.display().canRetry && w.banner!.display().text.contains("正在检测"), "真实加载中不提供并发重试")
    w.modelCatalog.cancel(ticket)
    w.modelCatalog.finish(ticket, success)
    await w.run()
    check(w.store.starts == 2 && w.banner!.display().canRetry && w.modelCatalog.choices(first).isEmpty,
          "取消后保留重试，迟到成功不复活目录")
    let oldRetry = w.banner!.retry
    let manual = w.modelCatalog.begin(first, refresh: true)!
    oldRetry()
    check(w.modelCatalog.loading(first), "旧重试动作不能打断已开始的手动刷新")
    w.modelCatalog.finish(manual, success)
    check(w.banner!.display().text.contains("已连接"), "列表手动刷新可直接恢复页头结果")
    w.store.identityEpoch += 1
    w.reconcile()
    await w.run()
    check(w.banner == nil && w.store.starts == 2, "换身份后不再呈现或调度旧提示")
    let busy = Window()
    busy.saveFirst()
    let active = busy.modelCatalog.begin(busy.banner!.key)!
    await busy.run()
    check(busy.store.starts == 0 && busy.banner!.display().text.contains("正在检测"), "复用进行中的同连接手动请求")
    for n in 1...8 { busy.refresh(n) }
    busy.modelCatalog.finish(active, success)
    await busy.run()
    check(busy.store.starts == 0 && busy.banner!.display().canRetry && busy.modelCatalog.choices(active.key).isEmpty,
          "加载中被淘汰也能退出检测，迟到回执不覆盖新状态")
    let retry = busy.banner!.retry
    retry()
    await busy.run()
    retry()
    await busy.run()
    check(busy.store.starts == 1 && busy.banner!.display().text.contains("已连接"), "旧的重试按钮不能丢弃较新回执")
    busy.saveFirst()
    await busy.run()
    check(busy.store.starts == 1 && busy.banner!.display().text.contains("已连接"), "再次保存同一连接复用成功结果")
    busy.store.providers[0].endpoint = "https://changed.invalid/v1"
    busy.reconcile()
    await busy.run()
    check(busy.banner == nil && busy.store.starts == 1, "更改端点后撤下旧结果，不擅自重试")
    print("failures", failures)
    if failures > 0 { exit(1) }
  }
}
