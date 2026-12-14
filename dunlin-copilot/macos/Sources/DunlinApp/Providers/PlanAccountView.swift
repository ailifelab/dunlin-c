import AppKit
import CDesktop
import SwiftUI

private let silentPlanVault = NSObject()
func openPlanAccount(_ directory: URL, kind: String, allowInteraction: Bool = true) -> OpaquePointer? {
  let mode = allowInteraction ? nil : Unmanaged.passUnretained(silentPlanVault).toOpaque()
  var vault = dc_plan_vault(user: mode, load: { mode, key, out in
    guard let key, let out else { return 0 }; out.pointee = nil
    switch readCredential(String(cString: key), allowInteraction: mode == nil) {
    case .success(let value): if let value { out.pointee = strdup(value) }; return 1
    case .failure: return 0
    }
  }, save: { mode, key, value in
    guard mode == nil, let key else { return 0 }
    return saveCredential(String(cString: key), value.map { String(cString: $0) } ?? "") ? 1 : 0
  })
  return dc_plan_account_open(directory.path, kind, &vault, nil)
}
struct PlanAccountState: Decodable {
  var signedIn = false
  var planEnabled = false
  var credentialExpiresAt: Int64?
  var phase = "idle"
  var credentialID: String?
  var browserURL: String?
  var userCode: String?
  var error: String?
  var credentialCurrent: Bool {
    guard let credentialExpiresAt else { return false }
    return Double(credentialExpiresAt) > Date().timeIntervalSince1970
  }
}
final class PlanAccountStore: ObservableObject {
  @Published var state = PlanAccountState()
  @Published private(set) var usageRevision = 0
  private func refreshUsage() { usageRevision &+= 1 }

  // A view appearing or changing identity must never renew credentials.
  func refreshUsage(for profile: ModelProfile) {
    let auth = kind == "kimi" ? "kimi-account" : "chatgpt-account"
    guard !working, state.phase != "waiting-browser", profile.authentication == auth,
      dc_provider_usage_supported(auth, profile.endpoint) != 0,
      state.credentialID == nil || state.credentialID == profile.keychainID else { return }
    activeOperation = "refresh-usage"
    let stamp = generation
    let root = directory
    Task { @MainActor in
      let resolved = await Task.detached(priority: .utility) {
        if case .success(let token) = modelCredential(profile, directory: root,
          allowInteraction: false, allowAccountRefresh: true) { return !token.isEmpty }
        return false
      }.value
      guard generation == stamp else { return }
      activeOperation = nil
      refreshUsage()
      refreshLocalStatus()
      if !resolved { issue = "无法续期，请检查网络或重新登录。" }
    }
  }
  @Published var models: [ProviderModelChoice] = []
  @Published private var activeOperation: String?
  @Published var issue = ""
  var working: Bool { activeOperation != nil }
  var startingAuthorization: Bool { activeOperation == "begin" }
  var checkingStatus: Bool { activeOperation == "state" }
  let kind: String
  private let directory: URL
  private let handle: OpaquePointer?
  private let queue = DispatchQueue(label: "org.dunlin.plan-account")
  private var timer: Timer?
  private var generation = 0
  private var listed = false
  init(directory: URL, kind: String) {
    self.directory = directory
    self.kind = kind
    handle = openPlanAccount(directory, kind: kind)
  }
  deinit {
    timer?.invalidate()
    if let handle { dc_plan_account_cancel(handle); queue.async { dc_plan_account_close(handle) } }
  }
  func cancel() {
    if let handle { dc_plan_account_cancel(handle) }; generation += 1; timer?.invalidate(); timer = nil
    perform("cancel", force: true)
  }
  func refreshLocalStatus() {
    guard !working, state.phase != "waiting-browser" else { return }
    perform("state")
  }
  func perform(_ op: String, force: Bool = false, authorizeStoredAccount: Bool = false) {
    guard !working || force else { return }
    guard handle != nil || op == "state" else { issue = "无法打开当前身份的账号服务。"; return }
    activeOperation = op; issue = ""; let stamp = generation
    queue.async { [weak self, directory, kind, handle] in
      let request = "{\"op\":\"\(op)\"}"
      let raw: UnsafeMutablePointer<CChar>?
      if op == "state" {
        let reader = openPlanAccount(directory, kind: kind, allowInteraction: authorizeStoredAccount)
        raw = reader.flatMap { dc_plan_account_request($0, request) }
        if let reader { dc_plan_account_close(reader) }
      } else if let handle {
        raw = dc_plan_account_request(handle, request)
      } else {
        raw = nil
      }
      let data = raw.map { Data(String(cString: $0).utf8) }; if let raw { dc_free(raw) }
      DispatchQueue.main.async { [weak self] in
        guard let self, self.generation == stamp else { return }; self.activeOperation = nil
        guard let data else {
          if op == "state" { self.state = PlanAccountState(error: "plan_status_unavailable") }
          self.issue = "账号服务暂不可用。"
          return
        }
        if op == "models" {
          let reply = try? JSONDecoder().decode(ProviderModelInventory.self, from: data)
          if reply?.ok == true { self.models = reply?.models ?? [] } else { self.issue = "模型列表读取失败，请重试；不会改用付费 API。" }
          return
        }
        let reply = try? JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self, from: data)
        guard reply?.ok == true, let state = reply?.data else {
          if op == "state" { self.state = PlanAccountState(error: "plan_status_unavailable") }
          self.issue = "账号操作未完成，请稍后重试。"
          return
        }
        if op == "state" {
          var updated = self.state
          updated.signedIn = state.signedIn
          updated.planEnabled = state.planEnabled
          updated.credentialID = state.credentialID
          updated.credentialExpiresAt = state.credentialExpiresAt
          updated.error = state.error
          self.state = updated
          if let code = state.error { self.issue = Self.message(code) }
          if !state.signedIn { self.models = []; self.listed = false }
          return
        }
        self.state = state
        if op == "logout" || (op == "poll" && state.credentialCurrent && state.phase != "waiting-browser") {
          self.refreshUsage()
        }
        if let code = state.error { self.issue = Self.message(code) }
        if !state.signedIn { self.models = []; self.listed = false }
        if state.phase == "waiting-browser" {
          if op == "begin", let value = state.browserURL, let url = URL(string: value), url.scheme == "https" {
            if !NSWorkspace.shared.open(url) { self.issue = "系统浏览器未打开，请取消后重试。" }
          }
          if self.timer == nil { self.timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.perform("poll") } }
        } else {
          self.timer?.invalidate(); self.timer = nil

        }
      }
    }
  }
  static func message(_ code: String) -> String {
    switch code {
    case "plan_storage_unavailable": return "无法读取或保存系统钥匙串，请解锁后重试。"
    case "plan_authorization_transport_failed": return "无法连接 Kimi 设备授权接口，尚未取得登录链接。请检查 auth.kimi.com 的连接和代理路径后重试。"
    case "plan_authorization_rejected": return "Kimi 设备授权接口拒绝了请求，尚未取得登录链接。请稍后重试。"
    case "plan_authorization_response_invalid": return "Kimi 设备授权响应格式不兼容，尚未取得可用登录链接。"
    case "plan_login_expired": return "本次登录已过期，请重新登录。"
    case "plan_authorization_denied", "plan_login_cancelled": return "已取消本次授权，原连接保留。"
    case "plan_token_validation_failed", "plan_callback_invalid": return "账号授权校验未通过，请重新登录。原连接保留。"
    case "plan_refresh_failed", "plan_sign_in_required": return "套餐授权需要重新登录；不会改用 API 计费。"
    default: return "账号操作未完成，请检查网络和套餐资格后重试。"
    }
  }
}
struct PlanAccountPanel: View {
  @EnvironmentObject var store: WorkspaceStore
  @ObservedObject private var account: PlanAccountStore
  @State private var issue = ""
  let kind: String
  init(account: PlanAccountStore) { self.kind = account.kind; self.account = account }
  private var providerID: String { kind == "kimi" ? "kimi-account" : "chatgpt-account" }
  private var statusLabel: String {
    let state = account.state
    if ["plan_storage_unavailable", "plan_status_unavailable"].contains(state.error ?? "") {
      return "登录状态暂不可用"
    }
    if !state.signedIn { return "未登录" }
    if !state.planEnabled { return "已登录，尚未授权套餐使用" }
    return state.credentialCurrent ? "已连接套餐" : "访问令牌已过期"
  }
  var body: some View {
    GroupBox {
      VStack(alignment: .leading, spacing: 12) {
        Text(kind == "kimi" ? "Kimi Code 会员账号" : "ChatGPT / Codex 套餐账号").font(.headline)
        Text(kind == "kimi" ? "在 Kimi 官方网页完成设备授权，使用会员包含的 Kimi Code 编程额度；不使用 Moonshot 开放平台 API 余额。" : "使用官方 Sign in with ChatGPT，授权 Dunlin 使用符合条件的 ChatGPT 套餐额度；与 API 密钥计费分开。")
          .font(.callout).foregroundStyle(.secondary)
        HStack {
          if account.checkingStatus {
            ProgressView("正在读取登录状态…").controlSize(.small)
          } else {
            Label(statusLabel, systemImage: account.state.signedIn && account.state.credentialCurrent ? "checkmark.shield" : "person.crop.circle")
            Spacer()
            if account.startingAuthorization {
              ProgressView("正在获取授权链接…")
                .controlSize(.small).accessibilityIdentifier("plan.signin.preparing." + kind)
            } else if account.state.phase == "waiting-browser" {
              ProgressView().controlSize(.small); Text("等待官方网页授权"); Button("取消登录", action: account.cancel)
            } else {
              Button(kind == "kimi" ? "网页登录 Kimi Code…" : "Continue with ChatGPT") { account.perform("begin") }
                .accessibilityIdentifier("plan.signin." + kind)
              if account.state.error == "plan_storage_unavailable" {
                Button("授权读取已登录账号") { account.perform("state", authorizeStoredAccount: true) }
                  .accessibilityIdentifier("plan.account.authorizeStored." + kind)
              }
              if account.state.signedIn {
                Button("删除本机凭据", role: .destructive) { account.perform("logout") }
                  .accessibilityIdentifier("plan.signout." + kind)
              }
            }
          }
        }
        if let code = account.state.userCode { Text("设备验证码：" + code).textSelection(.enabled) }
        if account.state.signedIn && account.state.planEnabled && account.state.credentialCurrent && !account.checkingStatus {
          Button("保存账号连接", action: save).disabled(account.working)
            .accessibilityIdentifier("plan.connection.save." + kind)
          Text("模型列表、聊天可见性和参数统一在“模型”中管理。").font(.caption).foregroundStyle(.secondary)
        }
        if !account.issue.isEmpty { Text(account.issue).foregroundStyle(.orange) }
        if !issue.isEmpty { Text(issue).foregroundStyle(.orange) }
        Text("额度不足、套餐不符合条件或授权失效时会停止并提示，不自动切换到 API 密钥。退出只移除本应用的本地凭据；远端应用授权请在服务商账号页面管理。")
          .font(.caption).foregroundStyle(.secondary)
      }
    }.disabled((account.working && account.state.phase != "waiting-browser") || store.busy || store.configSaving)
      .onAppear { account.refreshLocalStatus() }
  }
  private func save() {
    guard let reference = account.state.credentialID, account.state.planEnabled else { return }
    guard account.state.credentialCurrent else {
      issue = "访问令牌已过期，请重新授权后保存。"
      account.refreshLocalStatus()
      return
    }
    let prior = store.providers.first { $0.id == providerID }
    guard prior?.credentialID == nil || prior?.authentication == providerID else { issue = "同名配置属于其他连接，请先核对。"; return }
    var provider = ProviderProfile(); provider.id = providerID; provider.routeID = providerID
    provider.name = kind == "kimi" ? "Kimi Code 会员" : "ChatGPT 套餐"
    provider.endpoint = kind == "kimi" ? "https://api.kimi.com/coding/v1" : "https://api.openai.com/v1"
    provider.protocolName = kind == "kimi" ? "chat" : "responses"
    provider.authentication = providerID; provider.credentialID = reference
    let revision = prior?.credentialRevision ?? 0
    guard revision < Int.max else { issue = "凭据版本已达上限。"; return }
    provider.credentialRevision = prior?.credentialID == reference ? max(1, revision) : revision + 1
    store.saveProviderConnection(provider) { ok, message in issue = ok ? "账号连接已保存，请到模型页加载并选择模型。" : message }
  }
}
