// 处理生产账号队列及定时回调，不显示窗口，也不调度模型动作。
func check(_ condition: Bool, _ label: String, line: Int = #line) {
  if !condition { print("FAIL", label, "line", line); fflush(stdout); exit(1) }
  print("PASS", label)
  fflush(stdout)
}
func until(_ done: () -> Bool, line: Int = #line) {
  let end = Date().addingTimeInterval(12)
  while !done() && Date() < end {
    _ = RunLoop.current.run(mode: .default, before: Date().addingTimeInterval(0.02))
  }
  if !done() { print("FAIL queue timeout", line); fflush(stdout); exit(1) }
}
func fault(_ name: String) { precondition(setenv("Q21_ACCOUNTS_FAULT", name, 1) == 0) }
func catalog(_ store: WorkspaceStore, _ provider: ProviderProfile, _ interactive: Bool) -> ProviderModelInventory? {
  fetchNativeModelInventory(profile: provider.applying(to: ModelProfile()), directory: store.directory,
                            secret: nil, cancellation: Callbacks(), allowAccountRefresh: interactive)
}

func exerciseAccount(_ store: WorkspaceStore, kind: String, mode: String) {
  let id = kind + "-account"
  let wire = ["chatgpt": "gpt-catalog", "kimi": "k3.1-pro", "deepseek": "deepseek-flash"][kind]!
  let ds = kind == "deepseek"
  let plan = ds ? nil : PlanAccountStore(directory: store.directory, kind: kind)
  let deep = ds ? DeepSeekAccountStore(directory: store.directory) : nil
  var busy: Bool { plan?.working ?? deep!.working }
  var connected: Bool { plan?.state.signedIn ?? deep!.state.signedIn }
  var allowed: Bool { plan?.state.canSaveConnection ?? deep!.state.canSaveConnection }
  var phase: String { plan?.state.phase ?? deep!.state.phase }
  var reference: String? { ds ? deep!.state.credentialID : plan!.state.credentialID }
  var issue: String { plan?.issue ?? deep!.issue }
  func perform(_ op: String) {
    if let plan { plan.perform(op) } else { deep!.perform(op) }
    until { !busy }
  }
  func read() {
    if let plan { plan.refreshLocalStatus() } else { deep!.refreshLocalStatus() }
    until { !busy }
  }
  func save(_ expected: Bool) {
    let revision = store.configRevision
    let feedback: Feedback
    if let plan {
      let panel = PlanPanel(store: store, account: plan)
      feedback = panel.feedback
      panel.submit()
    } else {
      let panel = DeepPanel(store: store, account: deep!)
      feedback = panel.feedback
      panel.submit()
    }
    until { !store.configSaving }
    check(store.configRevision == revision + (expected ? 1 : 0) && feedback.callbacks == (expected ? 1 : 0),
          expected ? "account panel committed once" : "account panel blocked without save")
  }
  let before = store.configRevision
  read()
  if mode == "migrate" {
    check(ds && !connected, "no implicit legacy migration")
    deep!.perform("status", migrateStoredAccount: true)
    until { !busy }
    check(allowed && connected && store.configRevision == before, "explicit legacy migration, no configuration writes")
    return
  }
  if mode == "locked" || mode == "unsigned" {
    check(!connected && !allowed && (!issue.isEmpty == (mode == "locked")), "signed out or locked distinguished")
    save(false)
    return
  }
  if mode == "new" {
    check(!connected && !allowed && before == 0, "empty identity")
    fault("waiting")
    perform("begin")
    check(phase == "waiting-browser" && !allowed, "browser pending, cannot use prior account")
    save(false)
    if let plan { plan.cancel() } else { deep!.cancel() }
    until { !busy }
    check(!connected && !allowed && phase == "cancelled" && !issue.isEmpty, "cancelled login")
    fault("")
    perform("begin")
    until { !busy && phase != "waiting-browser" }
    check(connected && allowed && issue.isEmpty && store.configRevision == 0, "in-memory browser completed, explicit save still required")
    save(true)
    let provider = store.providers.first!
    check(provider.id == id && provider.authentication == id && provider.credentialID == reference &&
          provider.credentialRevision == 1 && store.profiles.isEmpty, "provider saved with generation, no unsolicited model")
    var panel = SelectionPanel(store: store, provider: provider)
    let key = panel.key
    let ticket = panel.catalog.begin(key)!
    if kind == "kimi" { fault("two-models") }
    let listing = catalog(store, provider, true)
    fault("")
    panel.catalog.finish(ticket, listing)
    check(panel.choices.map(\.id) == (kind == "kimi" ? [wire, "k3-256k"] : [wire]),
          "official directory filtered incompatible and hidden entries")
    panel.selectedKeys = Set(panel.choices.map { .init(model: $0.id) })
    panel.selectedKeys.insert(.init(model: "missing"))
    panel.submit()
    check(!store.configSaving && store.configRevision == 1 && store.profiles.isEmpty && panel.issue.contains("目录已经变化"),
          "one missing item rejects whole batch before storage")
    panel.selectedKeys.remove(.init(model: "missing"))
    panel.submit()
    until { !store.configSaving }
    check(panel.feedback.callbacks == 1 && store.configRevision == 2 && store.profiles.count == panel.choices.count &&
          store.profiles.allSatisfy { SettingsValidation.belongs($0, to: provider) && $0.chatVisible == true } &&
          store.profiles.first?.maxOutput == 512 && store.providers.first?.testModel == wire,
          "catalog selection committed once with linked profiles, max output and test model")
    let delayed = panel.catalog.begin(key, refresh: true)!
    panel.catalog.accountChanged(id, current: "changed", epoch: store.identityEpoch)
    panel.catalog.finish(delayed, listing)
    check(panel.choices.isEmpty && !panel.catalog.canOpenDirectory(key), "account change invalidates late directory")
    return
  }
  let provider = store.providers.first!
  check(provider.id == id && provider.authentication == id && store.profiles.allSatisfy {
    SettingsValidation.belongs($0, to: provider)
  }, "cold persisted route and model bindings")
  if mode == "expired" || mode == "no-plan" {
    check(!ds && connected && !allowed, "expired or missing plan is not eligible")
    save(false)
    until { !busy }
    let result = catalog(store, provider, false)
    check(result?.ok == false && result?.error == (mode == "expired" ? "plan_renewal_required" : "plan_not_enabled"),
          "passive listing refuses without renewal")
    if mode == "expired" {
      let fresh = catalog(store, provider, true)
      check(fresh?.ok == true && fresh?.models?.first?.id == wire && store.configRevision == before,
            "explicit renewal and directory refresh, same registration")
    }
    return
  }
  check(connected && allowed, "signed-in state")
  if mode == "changed" {
    check(reference != provider.credentialID && catalog(store, provider, false)?.error == "account_selection_changed",
          "new login cannot query old provider")
    let old = store.profiles
    save(true)
    check(store.providers.first?.credentialID == reference && store.providers.first?.credentialRevision == 2 &&
          store.profiles.map(\.id) == old.map(\.id) && store.profiles.map(\.maxOutput) == old.map(\.maxOutput) &&
          store.profiles.allSatisfy { SettingsValidation.belongs($0, to: store.providers.first!) },
          "explicit rebinding increments credential revision, keeps model IDs and custom limits")
    return
  }
  check(provider.credentialID == reference, "exact persisted generation matches current login")
  if mode == "logout" {
    perform("logout")
    check(!connected && !allowed && store.configRevision == before &&
          store.loadConfiguration(store.handle!)!.models == store.profiles, "logout retains profiles")
    return
  }
  check(mode == "read" && store.profiles.count == 1 && store.profiles.first?.model == wire &&
        store.profiles.first?.maxOutput == 256 && store.profiles.first?.advertisedOutputLimit == 512 &&
        store.profiles.first?.contextLimit == 8192, "CLI catalog limits decoded by Swift")
  for (failure, status) in [("catalog-down", 401), ("catalog-403", 403), ("catalog-429", 429), ("catalog-503", 503)] {
    fault(failure)
    let reply = catalog(store, provider, false)
    check(reply?.ok == false && reply?.httpStatus == status && reply?.models?.isEmpty != false,
          "catalog HTTP \(status) no fallback, no models")
  }
  fault("")
  check(catalog(store, provider, false)?.models?.first?.id == wire && store.configRevision == before,
        "same generation reusable after errors")
  fault("waiting")
  perform("begin")
  check(phase == "waiting-browser" && !allowed, "pending replacement cannot save previous credential")
  save(false)
  if let plan { plan.cancel() } else { deep!.cancel() }
  until { !busy }
  check(connected && reference == provider.credentialID, "cancel preserves old generation")
}
@main struct Checks {
  static func main() {
    let args = CommandLine.arguments
    let root = URL(fileURLWithPath: ProcessInfo.processInfo.environment["Q21_ACCOUNTS_ROOT"]!).appendingPathComponent("profiles")
    let store = WorkspaceStore(root)
    defer { store.close() }
    print("Swift", args[1], args[2])
    exerciseAccount(store, kind: args[1], mode: args[2])
  }
}
