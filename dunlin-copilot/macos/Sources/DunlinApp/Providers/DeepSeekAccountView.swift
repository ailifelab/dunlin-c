import AppKit
import CDesktop
import Security
import SwiftUI

// Only native host callbacks touch credentials. C JSON contains safe state and
// generation-bound credential references; no token crosses a view/RPC boundary.
private let silentDeepSeekVault = NSObject()
private let rejectedDeepSeekVault = NSObject()
// 一次用户确认只允许导入一个登录条目。仅在当前状态查询的串行队列内使用，不保留密钥。
final class DeepSeekLoginImport {
  private(set) var status: OSStatus?
  func copyOnce(_ reference: String) -> Bool {
    guard status == nil else { return false }
    status = migrateModelCredential(reference)
    return status == errSecSuccess
  }
  var issue: String? {
    guard let status, status != errSecSuccess else { return nil }
    switch status {
    case errSecUserCanceled: return appText("deep_seek_account.migration_old_18ac6f97f")
    case errSecItemNotFound: return appText("deep_seek_account.old_login_989b572eb")
    case errSecDuplicateItem: return appText("deep_seek_account.there_different_logins_7e26ffe34")
    case errSecDatabaseLocked: return appText("deep_seek_account.login_key_string_4128913f3")
    case errSecMissingEntitlement: return appText("deep_seek_account.application_authorized_73ca9d288")
    default: return appText("deep_seek_account.possible_1bfe7eb53", "\(status)")
    }
  }
}
enum DeepSeekVaultAccess { case account, readOnly, discardRejected, confirmedImport(DeepSeekLoginImport) }
func openDeepSeekAccount(_ directory: URL, access: DeepSeekVaultAccess = .account) -> OpaquePointer? {
  let mode: UnsafeMutableRawPointer?
  switch access {
  case .account: mode = nil
  case .readOnly: mode = Unmanaged.passUnretained(silentDeepSeekVault).toOpaque()
  case .discardRejected: mode = Unmanaged.passUnretained(rejectedDeepSeekVault).toOpaque()
  case .confirmedImport(let attempt): mode = Unmanaged.passUnretained(attempt).toOpaque()
  }
  var vault = dc_deepseek_vault(user: mode, load: { mode, key, output in
    guard let key, let output else { return 0 }
    output.pointee = nil
    let reference = String(cString: key)
    if let mode, let attempt = Unmanaged<AnyObject>.fromOpaque(mode).takeUnretainedValue() as? DeepSeekLoginImport {
      guard attempt.copyOnce(reference) else { return 0 }
    }
    let result = readCredential(reference, allowInteraction: false)
    switch result {
    case .success(let value):
      if let value { output.pointee = strdup(value) }
      return 1
    case .failure: return 0
    }
  }, save: { mode, key, value in
    guard let key else { return 0 }
    let reference = String(cString: key)
    if let mode {
      // 服务端拒绝的令牌由 C 层比对后只清除当前项。查询和导入不获得通用写权限。
      guard mode == Unmanaged.passUnretained(rejectedDeepSeekVault).toOpaque(), value == nil else { return 0 }
      return saveCredential(reference, "", allowInteraction: false) ? 1 : 0
    }
    if value == nil && canMigrateModelCredential() {
      return deleteProviderCredential(reference) ? 1 : 0
    }
    return saveCredential(reference, value.map { String(cString: $0) } ?? "",
                          allowInteraction: false) ? 1 : 0
  })
  return dc_deepseek_account_open(directory.path, &vault, nil)
}
func rejectDeepSeekCredential(_ profile: ModelProfile, directory: URL, secret: String) {
  guard profile.authentication == "deepseek-account",
        let account = openDeepSeekAccount(directory, access: .discardRejected) else { return }
  _ = dc_deepseek_account_reject(account, secret)
  dc_deepseek_account_close(account)
}
struct DeepSeekAccountState: Decodable {
  var signedIn = false
  var phase = "idle"
  var credentialID = ""
  var canSaveConnection: Bool {
    signedIn && !credentialID.isEmpty && !["starting", "waiting-browser", "exchanging", "committing"].contains(phase)
  }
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
               migrateStoredAccount: Bool = false) {
    guard !migrateStoredAccount || (operation == "status" && !force && !state.signedIn) else { return }
    guard handle != nil || operation == "status" else { issue = appText("deep_seek_account.couldnt_open_account_service_identity_2ce9dfbd4"); return }
    guard !working || force else { return }
    activeOperation = operation; issue = ""
    let stamp = generation
    var body: [String: String] = ["op": operation, "locale": Locale.preferredLanguages.first ?? "en", "theme": theme]
    // Complete inside Dunlin instead of opening the official DSH app scheme.
    if operation == "begin" { body["browserCompletion"] = "local" }
    let request = String(data: (try? JSONSerialization.data(withJSONObject: body)) ?? Data(), encoding: .utf8) ?? "{}"
    queue.async { [weak self, directory, handle] in
      let raw: UnsafeMutablePointer<CChar>?
      let attempt = migrateStoredAccount ? DeepSeekLoginImport() : nil
      if operation == "status" {
        // C 回调只借用本次导入对象，必须到状态查询和句柄关闭之后才能释放。
        raw = withExtendedLifetime(attempt) {
          let access = attempt.map(DeepSeekVaultAccess.confirmedImport) ?? .readOnly
          guard let reader = openDeepSeekAccount(directory, access: access) else { return nil }
          defer { dc_deepseek_account_close(reader) }
          return dc_deepseek_account_request(reader, request)
        }
      } else if let handle {
        raw = dc_deepseek_account_request(handle, request)
      } else {
        raw = nil
      }
      let migrationIssue = attempt?.issue
      let data = raw.map { Data(String(cString: $0).utf8) }
      if let raw { dc_free(raw) }
      DispatchQueue.main.async { [weak self] in
        guard let self, self.generation == stamp else { return }
        self.activeOperation = nil
        if let migrationIssue {
          // 原先已确认未登录。不能把单次授权取消显示为凭据库被锁，或自动重试导入。
          self.issue = migrationIssue
          return
        }
        guard let data else {
          if operation == "status" { self.state = DeepSeekAccountState(error: "account_status_unavailable") }
          self.issue = appText("deep_seek_account.account_services_temporarily_u_96f4bdec8")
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
          self.issue = appText("deep_seek_account.account_operation_complete_709543d96"); return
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
        self.issue = state.error.map(Self.message) ?? (state.phase == "cancelled" ? appText("deep_seek_account.login_cancelled_45553b207") : "")
        if !state.signedIn { self.models = []; self.modelsAttempted = false }
        if state.phase == "waiting-browser" {
          if operation == "begin", let value = state.browserURL, let url = URL(string: value), url.scheme == "https", url.host == "platform.deepseek.com" {
            if !NSWorkspace.shared.open(url) { self.issue = appText("deep_seek_account.couldnt_open_browser_cancel_try_670e8e6e7") }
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
    case "account_storage_unavailable": return appText("deep_seek_account.account_number_61dd6b57d")
    case "account_token_expired", "account_listing_unauthorized": return appText("deep_seek_account.account_number_authorization_m_f89af2214")
    case "account_sign_in_required": return appText("deep_seek_account.log_account_535ad8a2d")
    case "account_authorization_failed": return appText("deep_seek_account.couldnt_get_deepseek_authorization_link_e47939738")
    case "account_callback_unavailable": return appText("deep_seek_account.couldnt_receive_sign_result_browser_0fcc57968")
    case "account_exchange_failed": return appText("deep_seek_account.deepseek_login_exchange_failed_2f4673e81")
    case "account_login_expired": return appText("deep_seek_account.login_expired_2edc3456b")
    case "account_remote_logout_unconfirmed": return appText("deep_seek_account.local_exit_remote_exit_dd2e6bbbc")
    case "account_models_timeout": return appText("deep_seek_account.check_network_aa478c8d0")
    case "account_models_response_invalid": return appText("deep_seek_account.account_model_response_format_60efb0fef")
    case "account_models_unavailable": return appText("deep_seek_account.account_model_57a76b04d")
    default: return appText("deep_seek_account.login_complete_6dd0babfc")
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
  @EnvironmentObject var catalog: SettingsModelCatalog
  @Environment(\.colorScheme) var colorScheme
  @ObservedObject private var account: DeepSeekAccountStore
  @State private var configurationIssue = ""
  private let onSaved: (ProviderProfile) -> Void
  init(account: DeepSeekAccountStore, onSaved: @escaping (ProviderProfile) -> Void) {
    self.account = account
    self.onSaved = onSaved
  }
  private var statusLabel: String {
    if account.state.signedIn { return appText("deep_seek_account.login_0a01eee1c") }
    if ["account_storage_unavailable", "account_status_unavailable"].contains(account.state.error ?? "") {
      return appText("deep_seek_account.login_status_available_5533a74ed")
    }
    return appText("deep_seek_account.login_c1f658373")
  }
  var body: some View {
    GroupBox {
      VStack(alignment: .leading, spacing: 12) {
        Text(appText("deep_seek_account.deepseek_account_number_8e06c8023")).font(.headline)
        Text(appText("deep_seek_account.system_browser_authorizes_use_1399a63e7"))
          .font(.callout).foregroundStyle(.secondary)
        if account.checkingStatus {
          ProgressView(appText("deep_seek_account.reading_login_state_f05584d63")).controlSize(.small)
        } else if account.startingAuthorization {
          ProgressView(appText("deep_seek_account.fetching_authorized_links_69cce21c2"))
            .controlSize(.small).accessibilityIdentifier("deepseek.signin.preparing")
        } else if account.state.phase == "waiting-browser" || account.state.phase == "starting" || account.state.phase == "exchanging" {
          HStack { ProgressView().controlSize(.small); Text(appText("deep_seek_account.waiting_browser_authorization_4d7d43089")); Spacer(); Button(appText("deep_seek_account.cancel_login_531c764f9"), action: account.cancel) }
        } else {
          HStack {
            Label(statusLabel, systemImage: account.state.signedIn ? "checkmark.shield" : "person.crop.circle")
            Spacer()
            Button(account.state.signedIn ? appText("deep_seek_account.re_entry_57e543034") : appText("deep_seek_account.web_access_deepseek_ecac8282c")) {
              account.perform("begin", theme: colorScheme == .dark ? "dark" : "light")
            }.accessibilityIdentifier("deepseek.signin")
              .help(appText("deep_seek_account.opens_officially_authorized_de_33428bf3e"))
            if account.state.error == "account_storage_unavailable" {
              Button(appText("deep_seek_account.reread_account_numbers_9e3e84b94")) { account.perform("status") }
                .accessibilityIdentifier("deepseek.account.retryStored")
            } else if !account.state.signedIn && canMigrateModelCredential() {
              Button(appText("deep_seek_account.move_already_login_9853696f3")) {
                // 模态确认期间仍会处理主线程事件，只接受原身份和原账号实例。
                let epoch = store.identityEpoch
                let owner = account
                guard store.authorizationSessions().deepSeek === owner, !owner.working, !store.busy else { return }
                let alert = NSAlert()
                alert.messageText = appText("deep_seek_account.move_identity_deepseek_login_f845ab3e2")
                alert.informativeText = appText("deep_seek_account.time_only_read_c5c79d531")
                alert.addButton(withTitle: appText("deep_seek_account.migration_c175e224c"))
                alert.addButton(withTitle: appText("common.cancel"))
                alert.buttons[0].keyEquivalent = ""
                alert.window.defaultButtonCell = nil
                guard alert.runModal() == .alertFirstButtonReturn, store.identityEpoch == epoch,
                  account === owner, store.authorizationSessions().deepSeek === owner,
                  !owner.working, !store.busy, !owner.state.signedIn,
                  owner.state.phase != "waiting-browser", canMigrateModelCredential() else { return }
                owner.perform("status", migrateStoredAccount: true)
              }.accessibilityIdentifier("deepseek.account.migrateStored")
            }
            if account.state.signedIn {
              Button(appText("deep_seek_account.remove_certificate_exit_accoun_2d64d600e"), role: .destructive) {
                catalog.accountChanged("deepseek-account", current: nil, epoch: store.identityEpoch)
                account.perform("logout")
              }.accessibilityIdentifier("deepseek.signout")
            }
          }.disabled(account.working || store.busy)
        }
        if account.state.canSaveConnection && !account.checkingStatus {
          Button(appText("deep_seek_account.save_account_connection_13c3b7564"),action:installModel).disabled(account.working || store.busy || store.configSaving).accessibilityIdentifier("deepseek.connection.save")
            .help(appText("deep_seek_account.save_account_connection_16d05bc05"))
          Text(appText("deep_seek_account.check_model_directory_automati_aa1ba689a")).font(.caption).foregroundStyle(.secondary)
        }
        if !account.issue.isEmpty { Text(account.issue).font(.callout).foregroundStyle(.orange) }
        if !configurationIssue.isEmpty { Text(configurationIssue).font(.callout).foregroundStyle(.orange) }
      }.padding(8)
    }.onAppear { account.refreshLocalStatus() }
      .onChange(of: account.state.credentialID) { _, reference in
        configurationIssue = ""
        catalog.accountChanged("deepseek-account", current: reference, epoch: store.identityEpoch)
      }
  }
  private func installModel() {
    guard !account.working, account.state.canSaveConnection else { return }
    let prior = store.providers.first(where: { $0.id == "deepseek-account" })
    if let prior, prior.authentication != "deepseek-account" { configurationIssue = appText("deep_seek_account.service_provider_0a2a7025e"); return }
    if prior?.credentialID != account.state.credentialID && prior?.credentialRevision == Int.max { configurationIssue = appText("deep_seek_account.supporting_version_reached_b10b70794"); return }
    var provider = ProviderProfile()
    provider.id = "deepseek-account"; provider.name = appText("deep_seek_account.deepseek_account_number_8e06c8023"); provider.routeID = "deepseek-account"
    provider.endpoint = "https://api.deepseek.com/anthropic"; provider.protocolName = "anthropic"
    provider.authentication = "deepseek-account"; provider.credentialID = account.state.credentialID
    provider.credentialRevision = prior?.credentialID == provider.credentialID ? (prior?.credentialRevision ?? 1) : (prior?.credentialRevision ?? 0) + 1
    if let prior {
      provider.name = prior.name
      provider.routeID = prior.routeID
      provider.testModel = prior.testModel
      provider.retryPolicy = prior.retryPolicy
    }
    if let message = SettingsValidation.providerIssue(provider, original: prior ?? provider,
      isNew: prior == nil, providers: store.providers) {
      configurationIssue = message
      return
    }
    let epoch = store.identityEpoch
    store.saveProviderConnection(provider) { ok, message in
      guard epoch == store.identityEpoch else { return }
      configurationIssue = ok ? appText("deep_seek_account.account_connection_saved_go_3d8d75a3a") : message
      if ok, let saved = store.providers.first(where: { $0.id == provider.id }) { onSaved(saved) }
    }
  }
}
