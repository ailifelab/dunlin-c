// 使用本进程 NSButton 样式触发 SwiftUI 提供的原始 action，不复制账号逻辑或替代状态判定。
struct RenewButtonStyle: PrimitiveButtonStyle {
  func makeBody(configuration: Configuration) -> some View {
    LocalRenewButton { configuration.trigger() }
  }
}
struct LocalRenewButton: NSViewRepresentable {
  @MainActor static weak var latest: NSButton?
  let action: () -> Void
  @MainActor final class Handler: NSObject {
    var action: () -> Void
    init(_ action: @escaping () -> Void) { self.action = action }
    @objc func press() { action() }
  }
  func makeCoordinator() -> Handler { Handler(action) }
  func makeNSView(context: Context) -> NSButton {
    let button = NSButton(title: "立即续期", target: context.coordinator, action: #selector(Handler.press))
    Self.latest = button
    return button
  }
  func updateNSView(_ button: NSButton, context: Context) {
    button.isEnabled = context.environment.isEnabled
    context.coordinator.action = action
    Self.latest = button
  }
}
extension WorkspaceStore {
  var busy: Bool { false }
}
@main struct RenewPanel {
  @MainActor static func main() {
    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    let root = URL(fileURLWithPath: FileManager.default.currentDirectoryPath).appendingPathComponent("profiles")
    let store = WorkspaceStore(root)
    defer { store.close() }
    renewal_seed(0, root.path, 1, 0)
    let account = PlanAccountStore(directory: root, kind: "kimi")
    readState(account)
    let reference = account.state.credentialID!
    saveKimi(store, reference)
    let panel = PlanAccountPanel(account: account, onSaved: { _ in preconditionFailure("续期不应触发配置保存") })
    let host = NSHostingView(rootView: panel.environmentObject(store).environmentObject(SettingsModelCatalog())
      .environment(\.colorScheme, .light).frame(width: 760, height: 360))
    let window = NSWindow(contentRect: NSRect(x:-20000,y:-20000,width:760,height:360),
                          styleMask:.borderless,backing:.buffered,defer:false)
    window.isReleasedWhenClosed = false
    window.isExcludedFromWindowsMenu = true
    window.alphaValue = 0
    window.contentView = host
    defer { window.contentView = nil; window.close() }
    func render(_ label: String) {
      quiet(0.4)
      host.layoutSubtreeIfNeeded()
      let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
      host.cacheDisplay(in: host.bounds, to: rep)
      check(rep.pixelsWide >= 760 && rep.pixelsHigh >= 360 && !window.isVisible && !window.isKeyWindow &&
            !window.isMainWindow && app.activationPolicy() == .prohibited, "Kimi hidden panel "+label)
    }
    func click() {
      guard let button = LocalRenewButton.latest, button.window === window, button.isEnabled,
            button.bounds.width > 0, button.bounds.height > 0 else { check(false, "renew control unavailable"); return }
      precondition(!window.isVisible && !window.isKeyWindow)
      print("private NSButton.performClick, SwiftUI configuration.trigger")
      button.performClick(nil)
      quiet(0.25)
      until { !account.working }
    }
    render("expired")
    check(account.state.canRenew && count(1)==0 && count(2)==0, "opening panel did not initiate renewal")
    renewal_mode(1)
    click()
    stats("first click")
    check(count(1)==1 && count(2)==0 && !account.issue.isEmpty && account.state.canRenew &&
          renewal_unchanged(0) != 0, "failed click preserves retry and original login")
    render("retry")
    renewal_mode(0)
    click()
    stats("second click")
    check(count(1)==2 && count(3)==1 && account.state.credentialID==reference &&
          account.state.canSaveConnection && !account.state.canRenew && account.issue.isEmpty,
          "second click restores same generation and enables save")
    render("current")
    check(LocalRenewButton.latest?.window == nil && store.configRevision==1 && account.usageRevision==0 &&
          store.loadConfiguration(store.handle!)!.providers==store.providers,
          "renew control gone, no configuration or usage write")
  }
}
