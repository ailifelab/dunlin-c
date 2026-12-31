// 仅保留本地窗口，不激活应用，不把私有窗口加入桌面。
extension WorkspaceStore {
  var busy: Bool { false }
}
@main struct PanelChecks {
  @MainActor static func main() {
    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    let kind = CommandLine.arguments[1]
    precondition(kind == "kimi" || kind == "deepseek")
    let root = URL(fileURLWithPath: ProcessInfo.processInfo.environment["Q21_ACCOUNTS_ROOT"]!).appendingPathComponent("profiles")
    let store = WorkspaceStore(root)
    defer { store.close() }
    let catalog = SettingsModelCatalog()
    let plan = kind == "kimi" ? PlanAccountStore(directory: root, kind: "kimi") : nil
    let deep = kind == "deepseek" ? DeepSeekAccountStore(directory: root) : nil
    var busy: Bool { plan?.working ?? deep!.working }
    var signed: Bool { plan?.state.signedIn ?? deep!.state.signedIn }
    var connected = 0
    func accepted(_ p: ProviderProfile) {
      precondition(p.authentication == kind+"-account" && p.credentialRevision == 1)
      connected += 1
    }
    let content: AnyView
    if let plan { content = AnyView(PlanAccountPanel(account: plan, onSaved: accepted)) }
    else { content = AnyView(DeepSeekAccountPanel(account: deep!, onSaved: accepted)) }
    let view = NSHostingView(rootView: content.environmentObject(store).environmentObject(catalog)
      .environment(\.colorScheme, .light).frame(width: 760, height: 360))
    let window = NSWindow(contentRect: NSRect(x: -20000, y: -20000, width: 760, height: 360),
                          styleMask: [.borderless], backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    window.contentView = view
    defer { window.contentView = nil; window.close() }
    func render(_ label: String) {
      view.layoutSubtreeIfNeeded()
      let bounds = view.bounds
      guard let rep = view.bitmapImageRepForCachingDisplay(in: bounds) else { fatalError() }
      view.cacheDisplay(in: bounds, to: rep)
      check(rep.pixelsWide >= 760 && rep.pixelsHigh >= 360 && !window.isVisible &&
            app.activationPolicy() == .prohibited, kind+" private view rendered "+label)
    }
    let ref = Unmanaged.passUnretained(view).toOpaque()
    func press(_ element: String) {
      let untilTime = Date().addingTimeInterval(3)
      while q23_control(ref, element, 0) == 0 && Date() < untilTime {
        _ = RunLoop.current.run(mode: .default, before: Date().addingTimeInterval(0.025))
        view.layoutSubtreeIfNeeded()
      }
      check(q23_control(ref, element, 0) == 1, "control present "+element)
      check(q23_control(ref, element, 1) == 1, "in-process accessibility press "+element)
    }
    render("initial")
    until { signed && !busy }
    render("signed")
    press(kind == "kimi" ? "plan.connection.save.kimi" : "deepseek.connection.save")
    until { connected == 1 && !store.configSaving }
    check(store.configRevision == 1 && store.providers.count == 1 && store.profiles.isEmpty,
          kind+" save committed without adding a model")
    render("committed")
    press(kind == "kimi" ? "plan.signout.kimi" : "deepseek.signout")
    until { !signed && !busy }
    render("signed out")
    check(store.loadConfiguration(store.handle!)!.providers == store.providers,
          kind+" signed out with registration intact")
  }
}
