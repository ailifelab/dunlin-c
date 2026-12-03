import AppKit
import CDesktop
import Security
import SwiftUI

// Only native host callbacks touch credentials. C JSON contains safe state and
// generation-bound credential references; no token crosses a view/RPC boundary.
private let silentDeepSeekVault = NSObject()
private let migrationDeepSeekVault = NSObject()
func openDeepSeekAccount(_ directory: URL, allowInteraction: Bool = true,
                         migrateLegacy: Bool = false) -> OpaquePointer? {
  let mode = migrateLegacy ? Unmanaged.passUnretained(migrationDeepSeekVault).toOpaque()
    : allowInteraction ? nil : Unmanaged.passUnretained(silentDeepSeekVault).toOpaque()
  var vault = dc_deepseek_vault(user: mode, load: { mode, key, output in
    guard let key, let output else { return 0 }
    output.pointee = nil
    let reference = String(cString: key)
    var result = readCredential(reference, allowInteraction: mode == nil)
    if mode == Unmanaged.passUnretained(migrationDeepSeekVault).toOpaque(),
       case .success(nil) = result {
      guard migrateModelCredential(reference) == errSecSuccess else { return 0 }
      result = readCredential(reference)
    }
    switch result {
    case .success(let value):
      if let value { output.pointee = strdup(value) }
      return 1
    case .failure: return 0
    }
  }, save: { mode, key, value in
    guard let key else { return 0 }
    let reference = String(cString: key)
    if value == nil && mode == nil && canMigrateModelCredential() {
      return deleteProviderCredential(reference) ? 1 : 0
    }
    return saveCredential(reference, value.map { String(cString: $0) } ?? "",
                          allowInteraction: mode == nil) ? 1 : 0
  })
  return dc_deepseek_account_open(directory.path, &vault, nil)
}
func rejectDeepSeekCredential(_ profile: ModelProfile, directory: URL, secret: String) {
  guard profile.authentication == "deepseek-account",
        let account = openDeepSeekAccount(directory, allowInteraction: false) else { return }
  _ = dc_deepseek_account_reject(account, secret)
  dc_deepseek_account_close(account)
}
struct DeepSeekAccountState: Decodable {
  var signedIn = false
  var phase = "idle"
  var credentialID = ""
  var browserURL: String?
  var error: String?
}
struct DeepSeekAccountModel: Decodable, Identifiable {
  var compatible: Bool?
  var id: String
  var name: String
  var contextLimit: Int?
  var inputLimit: Int?
  var outputLimit: Int?
  var reasoningCapabilities: [String]?
}
final class DeepSeekAccountStore: ObservableObject {
  @Published var state = DeepSeekAccountState()
  @Published var models: [DeepSeekAccountModel] = []
  @Published private var activeOperation: String?
  @Published var issue = ""
  var working: Bool { activeOperation != nil }
  var startingAuthorization: Bool { activeOperation == "begin" }
  var checkingStatus: Bool { activeOperation == "status" }
  private let queue = DispatchQueue(label: "org.dunlin.deepseek-account")
  private let directory: URL
  private let handle: OpaquePointer?
  private var timer: Timer?
  private var generation = 0
  private var modelsAttempted = false
  init(directory: URL) {
    self.directory = directory
    handle = openDeepSeekAccount(directory)
  }
  deinit {
    timer?.invalidate()
    if let handle {
      dc_deepseek_account_cancel(handle)
      queue.async {
        dc_deepseek_account_close(handle)
      }
    }
  }
  func cancel() {
    if let handle { dc_deepseek_account_cancel(handle) }
    timer?.invalidate(); timer = nil
    generation += 1
    perform("cancel", force: true)
  }
  func refreshLocalStatus() {
    guard !working, state.phase != "waiting-browser" else { return }
    perform("status")
  }
  func perform(_ operation: String, theme: String = "light", force: Bool = false,
               authorizeStoredAccount: Bool = false, migrateStoredAccount: Bool = false) {
    guard handle != nil || operation == "status" else { issue = "无法打开当前身份的账号服务。"; return }
    guard !working || force else { return }
    activeOperation = operation; issue = ""
    let stamp = generation
    var body: [String: String] = ["op": operation, "locale": Locale.preferredLanguages.first ?? "en", "theme": theme]
    // Complete inside Dunlin instead of opening the official DSH app scheme.
    if operation == "begin" { body["browserCompletion"] = "local" }
    let request = String(data: (try? JSONSerialization.data(withJSONObject: body)) ?? Data(), encoding: .utf8) ?? "{}"
    queue.async { [weak self, directory, handle] in
      let raw: UnsafeMutablePointer<CChar>?
      if operation == "status" {
        let reader = openDeepSeekAccount(directory, allowInteraction: authorizeStoredAccount,
                                         migrateLegacy: migrateStoredAccount)
        raw = reader.flatMap { dc_deepseek_account_request($0, request) }
        if let reader { dc_deepseek_account_close(reader) }
      } else if let handle {
        raw = dc_deepseek_account_request(handle, request)
      } else {
        raw = nil
      }
      let data = raw.map { Data(String(cString: $0).utf8) }
      if let raw { dc_free(raw) }
      DispatchQueue.main.async { [weak self] in
        guard let self, self.generation == stamp else { return }
        self.activeOperation = nil
        guard let data else {
          if operation == "status" { self.state = DeepSeekAccountState(error: "account_status_unavailable") }
          self.issue = "账号服务暂时不可用。"
          return
        }
        if operation == "models" {
          let result = try? JSONDecoder().decode(WorkspaceReply<[DeepSeekAccountModel]>.self, from: data)
          if let result, result.ok, let models = result.data { self.models = models }
          else { self.issue = Self.message(result?.error ?? "account_models_unavailable") }
          return
        }
        guard let result = try? JSONDecoder().decode(WorkspaceReply<DeepSeekAccountState>.self, from: data), result.ok, let state = result.data else {
          if operation == "status" { self.state = DeepSeekAccountState(error: "account_status_unavailable") }
          self.issue = "账号操作未完成，请重试。"; return
        }
        if operation == "status" {
          var updated = self.state
          updated.signedIn = state.signedIn
          updated.credentialID = state.credentialID
          updated.error = state.error
          self.state = updated
          self.issue = state.error.map(Self.message) ?? ""
          if !state.signedIn { self.models = []; self.modelsAttempted = false }
          return
        }
        self.state = state
        self.issue = state.error.map(Self.message) ?? ""
        if !state.signedIn { self.models = []; self.modelsAttempted = false }
        if state.phase == "waiting-browser" {
          if operation == "begin", let value = state.browserURL, let url = URL(string: value), url.scheme == "https", url.host == "platform.deepseek.com" {
            if !NSWorkspace.shared.open(url) { self.issue = "浏览器未能打开，请取消后重试。" }
          }
          if self.timer == nil {
            self.timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.perform("poll") }
          }
        } else {
          self.timer?.invalidate(); self.timer = nil

        }
      }
    }
  }
  static func message(_ code: String) -> String {
    switch code {
    case "account_storage_unavailable": return "无法访问系统钥匙串，请解锁后重试。"
    case "account_token_expired", "account_listing_unauthorized": return "账号授权可能已失效，请重新登录。"
    case "account_sign_in_required": return "请先登录 DeepSeek 账号。"
    case "account_login_expired": return "本次登录已过期，请重新发起。"
    case "account_remote_logout_unconfirmed": return "本机已退出；远端退出尚未确认。"
    case "account_models_timeout": return "获取账号模型超时，请检查网络后刷新。"
    case "account_models_response_invalid": return "账号模型响应格式暂不兼容，请更新客户端或稍后重试。"
    case "account_models_unavailable": return "暂时无法获取账号模型，请检查连接后刷新。"
    default: return "登录未完成，请取消后重试。"
    }
  }
}
// The host owns these sessions so hiding a settings panel cannot close OAuth.
final class AccountAuthorizationSessions {
  let directory: URL
  let deepSeek: DeepSeekAccountStore
  let kimi: PlanAccountStore
  let chatGPT: PlanAccountStore
  init(directory: URL) {
    self.directory = directory
    deepSeek = DeepSeekAccountStore(directory: directory)
    kimi = PlanAccountStore(directory: directory, kind: "kimi")
    chatGPT = PlanAccountStore(directory: directory, kind: "chatgpt")
  }
}
struct DeepSeekAccountPanel: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.colorScheme) var colorScheme
  @ObservedObject private var account: DeepSeekAccountStore
  @State private var configurationIssue = ""
  init(account: DeepSeekAccountStore) { self.account = account }
  private var statusLabel: String {
    if account.state.signedIn { return "已登录" }
    if ["account_storage_unavailable", "account_status_unavailable"].contains(account.state.error ?? "") {
      return "登录状态暂不可用"
    }
    return "未登录"
  }
  var body: some View {
    GroupBox {
      VStack(alignment: .leading, spacing: 12) {
        Text("DeepSeek 账号").font(.headline)
        Text("通过系统浏览器授权，使用账号当前可用的模型与额度。令牌保存在此身份的系统钥匙串中，无需复制 API 密钥。")
          .font(.callout).foregroundStyle(.secondary)
        if account.checkingStatus {
          ProgressView("正在读取登录状态…").controlSize(.small)
        } else if account.startingAuthorization {
          ProgressView("正在获取授权链接…")
            .controlSize(.small).accessibilityIdentifier("deepseek.signin.preparing")
        } else if account.state.phase == "waiting-browser" || account.state.phase == "starting" || account.state.phase == "exchanging" {
          HStack { ProgressView().controlSize(.small); Text("等待浏览器授权，完成后请返回 Dunlin。"); Spacer(); Button("取消登录", action: account.cancel) }
        } else {
          HStack {
            Label(statusLabel, systemImage: account.state.signedIn ? "checkmark.shield" : "person.crop.circle")
            Spacer()
            Button(account.state.signedIn ? "重新登录…" : "网页登录 DeepSeek…") {
              account.perform("begin", theme: colorScheme == .dark ? "dark" : "light")
            }.accessibilityIdentifier("deepseek.signin")
            if !account.state.signedIn && canMigrateModelCredential() {
              Button("迁移已有登录…") {
                let alert = NSAlert()
                alert.messageText = "迁移当前身份的 DeepSeek 登录？"
                alert.informativeText = "允许后会将旧登录凭据复制到应用已获授权的钥匙串，旧条目会保留。"
                alert.addButton(withTitle: "迁移")
                alert.addButton(withTitle: "取消")
                alert.buttons[0].keyEquivalent = ""
                if alert.runModal() == .alertFirstButtonReturn {
                  account.perform("status", migrateStoredAccount: true)
                }
              }.accessibilityIdentifier("deepseek.account.migrateStored")
            } else if account.state.error == "account_storage_unavailable" {
              Button("授权读取已登录账号") { account.perform("status", authorizeStoredAccount: true) }
                .accessibilityIdentifier("deepseek.account.authorizeStored")
            }
            if account.state.signedIn {
              Button("删除凭据并退出账号", role: .destructive) { account.perform("logout") }.accessibilityIdentifier("deepseek.signout")
            }
          }.disabled(account.working || store.busy)
        }
        if account.state.signedIn && !account.checkingStatus {
          Button("保存账号连接",action:installModel).disabled(account.working || store.busy || store.configSaving).accessibilityIdentifier("deepseek.connection.save")
          Text("模型列表、聊天可见性和参数统一在“模型”中管理。").font(.caption).foregroundStyle(.secondary)
        }
        if !account.issue.isEmpty { Text(account.issue).font(.callout).foregroundStyle(.orange) }
        if !configurationIssue.isEmpty { Text(configurationIssue).font(.callout).foregroundStyle(.orange) }
      }.padding(8)
    }.onAppear { account.refreshLocalStatus() }
  }
  private func installModel() {
    guard account.state.signedIn else { return }
    var providers = store.providers
    let prior = providers.first(where: { $0.id == "deepseek-account" })
    if let prior, prior.authentication != "deepseek-account" { configurationIssue = "已有同名服务商，请先核对配置。"; return }
    if prior?.credentialID != account.state.credentialID && prior?.credentialRevision == Int.max { configurationIssue = "凭据版本已达到上限，请先移除旧账号模型。"; return }
    var provider = ProviderProfile()
    provider.id = "deepseek-account"; provider.name = "DeepSeek 账号"; provider.routeID = "deepseek-account"
    provider.endpoint = "https://api.deepseek.com/anthropic"; provider.protocolName = "anthropic"
    provider.authentication = "deepseek-account"; provider.credentialID = account.state.credentialID
    provider.credentialRevision = prior?.credentialID == provider.credentialID ? (prior?.credentialRevision ?? 1) : (prior?.credentialRevision ?? 0) + 1
    providers.removeAll { $0.id == provider.id }; providers.append(provider)
    store.saveProviderConnection(provider) { ok,message in
      configurationIssue = ok ? "账号连接已保存，请到模型页加载并选择模型。" : message
    }
  }
}
