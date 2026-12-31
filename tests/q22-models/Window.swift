import SwiftUI
import CDesktop

// 只替换宿主边界。离屏渲染不得提交配置、启动登录或访问系统钥匙串。
enum FixtureError: Error { case unavailable }
func readCredential(_ id: String, allowInteraction: Bool) -> Result<String?, FixtureError> {
  precondition(!allowInteraction)
  return .success(nil)
}
func modelCredential(_ model: ModelProfile, directory: URL, allowInteraction: Bool,
                     allowAccountRefresh: Bool) -> Result<String, FixtureError> { fatalError() }
func saveCredential(_ key: String, _ value: String, allowInteraction: Bool = true) -> Bool { fatalError() }
func canMigrateModelCredential() -> Bool { false }
func migrateModelCredential(_ key: String) -> OSStatus { fatalError() }
func deleteProviderCredential(_ key: String) -> Bool { fatalError() }
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool, error: String?, data: T?
}
final class WorkspaceStore: ObservableObject {
  var busy = false, hasChatRuns = false, configSaving = false, managingConfigurationAvailable = true
  let themeSurface = Color.gray
  var identityEpoch: Int64 = 1
  var providers: [ProviderProfile] = []
  var profiles: [ModelProfile] = []
  func saveProviderConnection(_ provider: ProviderProfile, completion: (Bool,String) -> Void) { fatalError() }
}

@MainActor final class Window {
  let store = WorkspaceStore(), modelCatalog = SettingsModelCatalog()
  var catalog: SettingsModelCatalog { modelCatalog }
  var savedConnection: SavedConnection?
  var requestedCatalog: SettingsModelCatalog.Key?
  var currentSection = "服务商"
  var providerID = "", pickingModels = false, focus: String?
  func applyNavigation(_ section: String, provider: ProviderProfile?) { currentSection = section }
  // 保存键
  // 打开目录
  func click(_ saved: SavedConnection, _ key: SettingsModelCatalog.Key) {
    // 跳转按钮
  }
  func render<V: View>(_ view: V, _ label: String) {
    let body = view.environmentObject(store).environmentObject(catalog).frame(width: 680)
    // 原生分组框依赖 AppKit，由离屏宿主按实际布局尺寸绘制，不打开可见窗口。
    let host = NSHostingView(rootView: body.fixedSize(horizontal: false, vertical: true))
    host.setFrameSize(host.fittingSize)
    host.layoutSubtreeIfNeeded()
    let rect = host.bounds
    guard rect.width == 680, rect.height > 25,
          let image = host.bitmapImageRepForCachingDisplay(in: rect) else {
      print("FAIL", label, rect)
      exit(1)
    }
    host.cacheDisplay(in: rect, to: image)
    precondition(image.pixelsWide >= 680 && image.pixelsHigh > 25)
    print("PASS", label, image.pixelsWide, image.pixelsHigh)
  }
  func run() throws {
    NSApplication.shared.setActivationPolicy(.prohibited)
    let provider = ProviderProfile(id: "kimi-account", name: "会员", authentication: "kimi-account",
                                   credentialRevision: 7, credentialID: "stored-ref")
    store.providers = [provider]
    let reopened = try JSONDecoder().decode(ProviderProfile.self, from: JSONEncoder().encode(provider))
    let model = reopened.applying(to: ModelProfile())
    precondition(model.keychainID == "stored-ref" && model.credentialRevision == 7)
    print("PASS 配置编码解码后仍引用原凭据与代次")
    let saved = SavedConnection(target: .provider(reopened), epoch: 1)
    savedConnection = saved
    let key = savedKey!
    let pending = catalog.begin(key)!
    click(saved, key)
    precondition(requestedCatalog == nil)
    catalog.finish(pending, ProviderModelInventory(ok: false, models: nil, error: "plan_renewal_required"))
    precondition(catalog.choices(key).isEmpty && catalog.needsRenewal(key))
    render(SavedConnectionView(saved: saved, key: key, wasScheduled: true, choose: {}, retry: {}, dismiss: {}), "临期保存提示")
    click(saved, key)
    openRequestedCatalog()
    precondition(currentSection == "模型" && pickingModels && providerID == provider.id && focus == "settings.catalog")
    precondition(!catalog.loading(key) && catalog.needsRenewal(key))
    print("PASS 临期入口仅定位对应目录，不发出续期请求")
    click(saved, key)
    catalog.accountChanged("kimi-account", current: nil, epoch: 1)
    pickingModels = false
    openRequestedCatalog()
    precondition(!pickingModels && !catalog.needsRenewal(key))
    print("PASS 退出后撤销待处理跳转")
    catalog.finish(catalog.begin(key)!, ProviderModelInventory(ok: false, models: nil, error: "plan_refresh_failed"))
    store.identityEpoch += 1
    click(saved, key)
    precondition(requestedCatalog == nil)
    print("PASS 身份切换后旧按钮失效")
    let sessions = AccountAuthorizationSessions(directory: URL(fileURLWithPath: FileManager.default.currentDirectoryPath))
    for account in [sessions.kimi, sessions.chatGPT] {
      account.state = PlanAccountState(signedIn: true, planEnabled: true, credentialExpiresAt: Int64.max,
                                       phase: "failed", credentialID: "prior", error: "plan_authorization_denied")
      account.issue = PlanAccountStore.message("plan_authorization_denied")
      render(PlanAccountPanel(account: account, onSaved: { _ in fatalError() }), account.kind + " 拒绝状态")
    }
    sessions.deepSeek.state = DeepSeekAccountState(signedIn: true, phase: "waiting-browser", credentialID: "prior")
    render(DeepSeekAccountPanel(account: sessions.deepSeek, onSaved: { _ in fatalError() }), "DeepSeek 等待授权")
  }
}
@main struct WindowChecks {
  @MainActor static func main() throws { try Window().run() }
}
