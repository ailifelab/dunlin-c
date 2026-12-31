import AppKit
import CDesktop
import SwiftUI

private let silentPlanVault = NSObject()
private let renewingPlanVault = NSObject()
enum PlanVaultAccess { case account, readOnly, renew }
func openPlanAccount(_ directory: URL, kind: String, access: PlanVaultAccess = .account) -> OpaquePointer? {
  // 登录管理、只读查询和续期的区别是写权限，三者都禁止系统交互。
  let mode: UnsafeMutableRawPointer?
  switch access {
  case .account: mode = nil
  case .readOnly: mode = Unmanaged.passUnretained(silentPlanVault).toOpaque()
  case .renew: mode = Unmanaged.passUnretained(renewingPlanVault).toOpaque()
  }
  var vault = dc_plan_vault(user: mode, load: { _, key, out in
    guard let key, let out else { return 0 }; out.pointee = nil
    switch readCredential(String(cString: key), allowInteraction: false) {
    case .success(let value): if let value { out.pointee = strdup(value) }; return 1
    case .failure: return 0
    }
  }, save: { mode, key, value in
    guard let key else { return 0 }
    if let mode {
      // 静默读始终只读。显式续期只能保存新值，不能弹窗或清除已有登录。
      guard mode == Unmanaged.passUnretained(renewingPlanVault).toOpaque(),
        let value, value.pointee != 0 else { return 0 }
      return saveCredential(String(cString: key), String(cString: value), allowInteraction: false) ? 1 : 0
    }
    return saveCredential(String(cString: key), value.map { String(cString: $0) } ?? "", allowInteraction: false) ? 1 : 0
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
  // 重新登录期间仍能读到旧授权，不能把它当成本次浏览器操作的结果保存。
  var canSaveConnection: Bool {
    signedIn && planEnabled && credentialCurrent && credentialID?.isEmpty == false && phase != "waiting-browser"
  }
  var canRenew: Bool {
    signedIn && planEnabled && !credentialCurrent && credentialID?.isEmpty == false && phase != "waiting-browser"
  }
  var credentialCurrent: Bool {
    guard let credentialExpiresAt else { return false }
    return Double(credentialExpiresAt) > Date().timeIntervalSince1970
  }
}
final class PlanAccountStore: ObservableObject {
  @Published var state = PlanAccountState()
  @Published private(set) var usageRevision = 0
  private func refreshUsage() { usageRevision &+= 1 }

  // 打开设置或切换身份仅查本地状态。实际使用或显式点击续期才允许联系服务商。
  func renewSession() {
    guard !working, state.canRenew, let reference = state.credentialID else { return }
    activeOperation = "renew-session"
    issue = ""
    let stamp = generation
    // 首次保存之前，注册表还没有可用于模型请求的引用。由账号模块验证代次，
    // 不能先把未确认的连接写入注册表，也不能绕过模型请求的身份核对。
    Task { @MainActor [directory,kind] in
      let failure: String? = await Task.detached(priority: .utility) {
        guard let raw = try? JSONSerialization.data(withJSONObject: ["op":"renew","credentialID":reference]),
              let account = openPlanAccount(directory, kind: kind, access: .renew)
        else { return "plan_status_unavailable" }
        defer { dc_plan_account_close(account) }
        guard let response = dc_plan_account_request(account, String(decoding: raw, as: UTF8.self))
        else { return "plan_status_unavailable" }
        defer { dc_free(response) }
        let reply = try? JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self,
          from: Data(String(cString: response).utf8))
        guard reply?.ok == true, let value = reply?.data else { return reply?.error ?? "plan_status_unavailable" }
        if let error = value.error { return error }
        guard value.credentialID == reference else { return "account_selection_changed" }
        return value.credentialCurrent ? nil : "plan_refresh_failed"
      }.value
      guard generation == stamp else { return }
      activeOperation = nil
      refreshLocalStatus()
      if let failure { issue = Self.message(failure) }
    }
  }
  func refreshUsage(for profile: ModelProfile) {
    let auth = kind == "kimi" ? "kimi-account" : "chatgpt-account"
    guard !working, state.phase != "waiting-browser", profile.authentication == auth,
      dc_provider_usage_supported(auth, profile.endpoint) != 0,
      state.credentialID == nil || state.credentialID == profile.keychainID else { return }
    activeOperation = "refresh-usage"
    issue = ""
    let stamp = generation
    let root = directory
    Task { @MainActor in
      let failure: String? = await Task.detached(priority: .utility) {
        switch modelCredential(profile, directory: root, allowInteraction: false, allowAccountRefresh: true) {
        case .success(let token): return token.isEmpty ? appText("plan_account.valid_authorization_obtained_3f4f2c68c") : nil
        case .failure(let error): return error.localizedDescription
        }
      }.value
      guard generation == stamp else { return }
      activeOperation = nil
      if failure == nil { refreshUsage() }
      refreshLocalStatus()
      if let failure { issue = failure }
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
  func perform(_ op: String, force: Bool = false) {
    guard !working || force else { return }
    guard handle != nil || op == "state" else { issue = appText("deep_seek_account.couldnt_open_account_service_identity_2ce9dfbd4"); return }
    activeOperation = op; issue = ""; let stamp = generation
    queue.async { [weak self, directory, kind, handle] in
      let request = "{\"op\":\"\(op)\"}"
      let raw: UnsafeMutablePointer<CChar>?
      if op == "state" {
        let reader = openPlanAccount(directory, kind: kind, access: .readOnly)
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
          self.issue = appText("plan_account.account_services_available_59d315e9b")
          return
        }
        if op == "models" {
          let reply = try? JSONDecoder().decode(ProviderModelInventory.self, from: data)
          if reply?.ok == true { self.models = reply?.models ?? [] } else { self.issue = appText("plan_account.model_list_failed_2ba770e3f") }
          return
        }
        let reply = try? JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self, from: data)
        guard reply?.ok == true, let state = reply?.data else {
          if op == "state" { self.state = PlanAccountState(error: "plan_status_unavailable") }
          self.issue = reply?.error.map(Self.message) ?? appText("plan_account.account_operation_didnt_finish_try_393b962cc")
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
        else if state.phase == "cancelled" { self.issue = Self.message("plan_login_cancelled") }
        if !state.signedIn { self.models = []; self.listed = false }
        if state.phase == "waiting-browser" {
          if op == "begin", let value = state.browserURL, let url = URL(string: value), url.scheme == "https" {
            if !NSWorkspace.shared.open(url) { self.issue = appText("plan_account.system_browser_0afd37d24") }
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
    case "plan_storage_unavailable": return appText("plan_account.could_read_save_b913ed0b0")
    case "plan_authorization_transport_failed": return appText("plan_account.could_connect_731a7d3d2")
    case "plan_authorization_rejected": return appText("plan_account.kimi_device_authorization_inte_704339681")
    case "plan_authorization_response_invalid": return appText("plan_account.kimi_equipment_response_format_70b22c148")
    case "plan_login_expired": return appText("plan_account.login_expired_7855414bf")
    case "plan_authorization_denied": return appText("plan_account.service_provider_rejects_db27181e9")
    case "plan_login_cancelled": return appText("plan_account.authorization_cancelled_fd3144a2b")
    case "plan_account_busy": return appText("plan_account.additional_requests_being_proc_b914cc182")
    case "account_selection_changed": return appText("plan_account.login_number_4ed67dbac")
    case "plan_token_validation_failed", "plan_callback_invalid": return appText("plan_account.account_number_authorized_cce1ffd27")
    case "plan_refresh_failed": return appText("plan_account.meal_extension_failed_60e937a61")
    case "plan_sign_in_required": return appText("plan_account.package_authorization_needs_2abf1893f")
    default: return appText("plan_account.account_operation_ea6f0a214")
    }
  }
}
struct PlanAccountPanel: View {
  @EnvironmentObject var store: WorkspaceStore
  @EnvironmentObject var catalog: SettingsModelCatalog
  @ObservedObject private var account: PlanAccountStore
  @State private var issue = ""
  let kind: String
  private let onSaved: (ProviderProfile) -> Void
  init(account: PlanAccountStore, onSaved: @escaping (ProviderProfile) -> Void) {
    self.kind = account.kind
    self.account = account
    self.onSaved = onSaved
  }
  private var providerID: String { kind == "kimi" ? "kimi-account" : "chatgpt-account" }
  private var statusLabel: String {
    let state = account.state
    if ["plan_storage_unavailable", "plan_status_unavailable"].contains(state.error ?? "") {
      return appText("deep_seek_account.login_status_available_5533a74ed")
    }
    if !state.signedIn { return appText("deep_seek_account.login_c1f658373") }
    if !state.planEnabled { return appText("plan_account.logged_authorized_96ed35193") }
    return state.credentialCurrent ? appText("plan_account.connected_package_145312d7b") : appText("plan_account.login_automatic_renewal_909fc9629")
  }
  var body: some View {
    GroupBox {
      VStack(alignment: .leading, spacing: 12) {
        Text(kind == "kimi" ? appText("plan_account.kimi_code_member_accounts_fb7c35f93") : appText("plan_account.chatgpt_codex_860bb8fad")).font(.headline)
        Text(kind == "kimi" ? appText("plan_account.equipment_authorization_comple_46762281b") : appText("plan_account.using_official_sign_06756c0e2"))
          .font(.callout).foregroundStyle(.secondary)
        HStack {
          if account.checkingStatus {
            ProgressView(appText("deep_seek_account.reading_login_state_f05584d63")).controlSize(.small)
          } else {
            Label(statusLabel, systemImage: account.state.canSaveConnection ? "checkmark.shield" : "person.crop.circle")
            Spacer()
            if account.startingAuthorization {
              ProgressView(appText("deep_seek_account.fetching_authorized_links_69cce21c2"))
                .controlSize(.small).accessibilityIdentifier("plan.signin.preparing." + kind)
            } else if account.state.phase == "waiting-browser" {
              ProgressView().controlSize(.small); Text(appText("plan_account.waiting_official_website_autho_517e6cbd9")); Button(appText("deep_seek_account.cancel_login_531c764f9"), action: account.cancel)
            } else {
              Button(kind == "kimi" ? appText("plan_account.web_access_kimi_code_b64d72396") : appText("provider.continue_chatgpt")) { account.perform("begin") }
                .accessibilityIdentifier("plan.signin." + kind)
                .help(appText("plan_account.open_officially_authorized_pag_f17dbdb61"))
              if account.state.error == "plan_storage_unavailable" {
                Button(appText("deep_seek_account.reread_account_numbers_9e3e84b94")) { account.perform("state") }
                  .accessibilityIdentifier("plan.account.retryStored." + kind)
              }
              if account.state.signedIn {
                Button(appText("plan_account.remove_local_document_16a4c7fd0"), role: .destructive) {
                  catalog.accountChanged(providerID, current: nil, epoch: store.identityEpoch)
                  account.perform("logout")
                }.accessibilityIdentifier("plan.signout." + kind)
                  .help(appText("plan_account.only_remove_local_certificates_32405a791"))
              }
            }
          }
        }
        if let code = account.state.userCode { Text(appText("plan_account.device_authentication_code_2bbf0dbe9") + code).textSelection(.enabled) }
        if account.state.canRenew && !account.checkingStatus {
          Button(appText("plan_account.immediate_extension_7b4e46e20")) { issue = ""; account.renewSession() }
            .disabled(account.working)
            .accessibilityIdentifier("plan.connection.renew." + kind)
            .help(appText("plan_account.resumes_saved_login_informatio_284bfc295"))
        }
        if account.state.canSaveConnection && !account.checkingStatus {
          Button(appText("deep_seek_account.save_account_connection_13c3b7564"), action: save).disabled(account.working)
            .accessibilityIdentifier("plan.connection.save." + kind)
            .help(appText("deep_seek_account.save_account_connection_16d05bc05"))
          Text(appText("deep_seek_account.check_model_directory_automati_aa1ba689a")).font(.caption).foregroundStyle(.secondary)
        }
        if !account.issue.isEmpty { Text(account.issue).foregroundStyle(.orange) }
        if !issue.isEmpty { Text(issue).foregroundStyle(.orange) }
        Text(appText("plan_account.amount_insufficient_0d4feb586"))
          .font(.caption).foregroundStyle(.secondary)
      }
    }.disabled((account.working && account.state.phase != "waiting-browser") || store.busy || store.configSaving)
      .onAppear { account.refreshLocalStatus() }
      .onChange(of: account.state.credentialID) { _, reference in
        issue = ""
        catalog.accountChanged(providerID, current: reference, epoch: store.identityEpoch)
      }
  }
  private func save() {
    guard !account.working, account.state.signedIn, account.state.planEnabled else { return }
    guard account.state.credentialCurrent else {
      issue = appText("plan_account.login_information_needs_3c68814ea")
      account.refreshLocalStatus()
      return
    }
    guard account.state.canSaveConnection, let reference = account.state.credentialID else { return }
    let prior = store.providers.first { $0.id == providerID }
    guard prior == nil || prior?.authentication == providerID else { issue = appText("plan_account.same_name_configuration_belong_6879a8e71"); return }
    var provider = ProviderProfile(); provider.id = providerID; provider.routeID = providerID
    provider.name = kind == "kimi" ? appText("plan_account.kimi_code_members_3d51273f7") : appText("plan_account.chatgpt_package_c90d49acb")
    provider.endpoint = kind == "kimi" ? "https://api.kimi.com/coding/v1" : "https://api.openai.com/v1"
    provider.protocolName = kind == "kimi" ? "chat" : "responses"
    provider.authentication = providerID; provider.credentialID = reference
    let revision = prior?.credentialRevision ?? 0
    guard prior?.credentialID == reference || revision < Int.max else { issue = appText("plan_account.supporting_version_reached_f0f809944"); return }
    provider.credentialRevision = prior?.credentialID == reference ? max(1, revision) : revision + 1
    if let prior {
      provider.name = prior.name
      provider.routeID = prior.routeID
      provider.testModel = prior.testModel
      provider.retryPolicy = prior.retryPolicy
    }
    if let message = SettingsValidation.providerIssue(provider, original: prior ?? provider,
      isNew: prior == nil, providers: store.providers) {
      issue = message
      return
    }
    let epoch = store.identityEpoch
    store.saveProviderConnection(provider) { ok, message in
      guard epoch == store.identityEpoch else { return }
      issue = ok ? appText("deep_seek_account.account_connection_saved_go_3d8d75a3a") : message
      if ok, let saved = store.providers.first(where: { $0.id == provider.id }) { onSaved(saved) }
    }
  }
}
