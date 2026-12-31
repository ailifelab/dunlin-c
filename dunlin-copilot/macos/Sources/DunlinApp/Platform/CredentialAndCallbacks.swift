import AppKit
import CDesktop
import LocalAuthentication
import Security
import SwiftUI

// One reference per immutable UI request. A late panel callback can only
// reach its own closed mailbox, even if the same chat starts another turn.
final class NativeApproval: @unchecked Sendable {
  private let raw: OpaquePointer

  init?() {
    guard let mailbox = dl_approval_open() else { return nil }
    raw = mailbox
  }
  deinit { dl_approval_free(raw) }
  func present() { _ = dl_approval_present(raw) }
  func finish(_ value: Int32) { _ = dl_approval_decide(raw, value) }
  func cancel() { dl_approval_cancel(raw) }

  func wait(_ owner: Callbacks) -> Int32 {
    guard owner.registerApproval(self) else { cancel(); return 0 }
    defer { owner.endApproval(self) }
    var value: Int32 = 0
    while !owner.isCancelled() {
      switch dl_approval_next(raw, &value) {
      case DL_APPROVAL_PRESENTED: dc_approval_waiting_for_user()
      case DL_APPROVAL_WAITING: continue
      case DL_APPROVAL_DECIDED: return owner.isCancelled() ? 0 : value
      default: return 0
      }
    }
    cancel()
    return 0
  }
}

// Event/approval handlers are configured before enqueue; only cancellation mutates across queues.
final class Callbacks: @unchecked Sendable {
  private let lock = NSCondition()
  private var stopped = false
  private var waiting: [ObjectIdentifier: NativeApproval] = [:]
  fileprivate func registerApproval(_ request: NativeApproval) -> Bool {
    lock.lock(); defer { lock.unlock() }
    guard !stopped else { return false }
    waiting[ObjectIdentifier(request)] = request
    return true
  }
  fileprivate func endApproval(_ request: NativeApproval) {
    lock.lock(); defer { lock.unlock() }
    waiting.removeValue(forKey: ObjectIdentifier(request))
  }
  let turnClasses = TurnClassAuthorizations()
  private var approvalAudit: (tool: String, arguments: String, json: String)?
  func recordApprovalAudit(_ audit: ToolApprovalAudit?, tool: String, arguments: String) -> Bool {
    let json = audit.flatMap { try? JSONEncoder().encode($0) }.flatMap { String(data: $0, encoding: .utf8) }
    lock.lock(); defer { lock.unlock() }
    guard !stopped, audit == nil || json != nil else { return false }
    approvalAudit = json.map { (tool, arguments, $0) }
    return true
  }
  func takeApprovalAudit(tool: String, arguments: String, output: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>) -> Int32 {
    lock.lock(); defer { lock.unlock() }
    output.pointee = nil
    defer { approvalAudit = nil }
    guard let audit = approvalAudit else { return 1 }
    guard !stopped else { return 0 }
    guard audit.tool == tool, audit.arguments == arguments else { return 0 }
    output.pointee = strdup(audit.json)
    return output.pointee == nil ? 0 : 1
  }
  let grantCancellation = NativeGrantCancellation()
  private var nativeCancellation: (() -> Void)?
  // The installed native action may only set an atomic cancellation flag.
  // Run under the lock so clearing it fences lifetime before native close().
  func setNativeCancellation(_ action: (() -> Void)?) {
    lock.lock(); nativeCancellation = action; if stopped { action?() }; lock.unlock()
  }
  private var downloadPaused = false
  func setDownloadPaused(_ value: Bool) {
    lock.lock()
    downloadPaused = value
    lock.broadcast()
    lock.unlock()
  }
  func waitForDownload() {
    lock.lock()
    while downloadPaused && !stopped { lock.wait() }
    lock.unlock()
  }
  var externalCancelled: () -> Bool = { false }
  var approve: (String, String) -> Int32 = { _, _ in 0 }
  var event: (String, String) -> Void = { _, _ in }
  func cancel() {
    turnClasses.invalidate()
    lock.lock()
    stopped = true
    for request in waiting.values { request.cancel() }
    nativeCancellation?()
    lock.broadcast()
    lock.unlock()
  }
  func isCancelled() -> Bool {
    lock.lock()
    let value = stopped
    lock.unlock()
    return value || externalCancelled()
  }
}
enum ModelCredentialError: Error, LocalizedError {
  case cancelled, denied, unavailable(OSStatus), invalid, missing, identityDenied, identityUnavailable
  case accountSignInRequired, accountUnavailable, accountExpired, accountChanged, previousKimiLogin, kimiUnavailable
  var requiresAuthorization: Bool {
    if case .unavailable(errSecInteractionNotAllowed) = self { return true }
    return false
  }
  var title: String {
    switch self {
    case .identityDenied: return appText("credential_and_callbacks.identity_mismatch_identity_cre_afa39e1cc")
    case .identityUnavailable: return appText("credential_and_callbacks.possible_cf44ad122")
    case .accountUnavailable: return appText("credential_and_callbacks.account_numbers_available_d3da7880d")
    case .accountExpired: return appText("credential_and_callbacks.package_visit_token_expired_3c240842c")
    case .accountChanged: return appText("credential_and_callbacks.account_connection_changed_0f374855a")
    case .previousKimiLogin: return appText("credential_and_callbacks.old_round_used_f61167c0e")
    case .kimiUnavailable: return appText("credential_and_callbacks.get_kimi_certificate_5c3ea8bdf")
    case .accountSignInRequired: return appText("credential_and_callbacks.re_enter_corresponding_810dac4db")
    case .cancelled: return appText("credential_and_callbacks.canceled_keystring_authorizati_7b5625084")
    case .denied: return appText("credential_and_callbacks.keyline_authorization_failed_d8e16bf13")
    case .unavailable(let status) where status == errSecNoSuchKeychain || status == errSecNoDefaultKeychain:
      return appText("credential_and_callbacks.default_key_string_found_47156f628")
    case .unavailable(let status) where status == errSecDatabaseLocked: return appText("credential_and_callbacks.key_string_locked_ecfabf4c7")
    case .unavailable(let status) where status == errSecMissingEntitlement: return appText("credential_and_callbacks.apply_signature_without_key_st_8b003ad7a")
    case .unavailable(let status) where status == errSecInteractionNotAllowed: return appText("credential_and_callbacks.key_string_d125057db")
    case .unavailable: return appText("credential_and_callbacks.unable_read_key_string_ef2bde6b0")
    case .invalid: return appText("credential_and_callbacks.certificate_format_invalid_0bc588cc9")
    case .missing: return appText("credential_and_callbacks.api_key_found_43c453596")
    }
  }
  var errorDescription: String? {
    switch self {
    case .identityDenied: return appText("credential_and_callbacks.identity_does_8b1ae0752")
    case .identityUnavailable: return appText("credential_and_callbacks.do_send_request_2850a55f4")
    case .accountUnavailable: return appText("credential_and_callbacks.account_documents_available_c9e768c76")
    case .accountExpired: return appText("credential_and_callbacks.set_visit_token_51a128c76")
    case .accountChanged: return appText("credential_and_callbacks.account_number_786700221")
    case .previousKimiLogin: return appText("credential_and_callbacks.original_round_tied_0c1146287")
    case .kimiUnavailable: return appText("credential_and_callbacks.possible_13faa221a")
    case .accountSignInRequired: return appText("credential_and_callbacks.account_number_df7dc3d45")
    case .cancelled: return appText("credential_and_callbacks.key_string_authorization_e72dc8079")
    case .denied: return appText("credential_and_callbacks.keyline_authorization_ba6c0a2b3")
    case .unavailable(let status) where status == errSecNoSuchKeychain || status == errSecNoDefaultKeychain:
      return appText("credential_and_callbacks.check_macos_login_e664f5716")
    case .unavailable(let status) where status == errSecDatabaseLocked: return appText("credential_and_callbacks.key_string_locked_unlock_b02622474")
    case .unavailable(let status) where status == errSecMissingEntitlement:
      return appText("credential_and_callbacks.currently_applied_signature_la_3433cc47f")
    case .unavailable(let status) where status == errSecInteractionNotAllowed:
      return appText("credential_and_callbacks.make_sure_key_string_fb3aee69a")
    case .unavailable: return appText("credential_and_callbacks.key_string_2aedd3097")
    case .invalid: return appText("credential_and_callbacks.key_format_invalid_check_9d4378776")
    case .missing: return appText("credential_and_callbacks.api_key_5260a6c58")
    }
  }
}
// 日常读写共用禁止交互的上下文。旧凭据迁移的源在确认入口单独构造。
private func withModelVault<T>(
  service: String = "org.dunlin.desktop.models", _ call: (inout dc_macos_vault) -> T
) -> T {
  let context = LAContext()
  context.interactionNotAllowed = true
  return service.withCString { name in
    withExtendedLifetime(context) {
      var options = dc_macos_vault(service: name, status: 0, allow_interaction: 0,
        authentication_context: Unmanaged.passUnretained(context).toOpaque())
      return call(&options)
    }
  }
}
private func modelVaultAccessGroup() -> String? {
  guard let group = dc_macos_vault_copy_access_group("org.dunlin.desktop.vault") else { return nil }
  defer { dc_free(group) }
  return String(cString: group)
}
func canMigrateCredentialForCommand() -> Bool {
  modelVaultAccessGroup() != nil
}
private func modelCredentialAccessGroup() -> String? {
  if let shared = modelVaultAccessGroup() { return shared }
  guard let bundle = Bundle.main.bundleIdentifier,
        let group = dc_macos_vault_copy_application_group(bundle) else { return nil }
  defer { dc_free(group) }
  return String(cString: group)
}
func canMigrateModelCredential() -> Bool { modelCredentialAccessGroup() != nil }
private func withDataModelVault<T>(_ call: (inout dc_macos_vault, String?) -> T) -> T {
  withModelVault { options in call(&options, modelCredentialAccessGroup()) }
}
// The identity-switch caller still invokes this hook. Model credentials are no longer cached.
func clearLegacyModelCredentials() {}

func withAgentModelVault<T>(
  _ call: (inout dc_model_vault) -> T
) -> T {
  var vault = dc_model_vault(user: nil, load: { _, key, out in
    guard let key, let out else { return 0 }
    out.pointee = nil
    switch readCredential(String(cString: key), allowInteraction: false) {
    case .success(let value):
      if let value { out.pointee = strdup(value); return out.pointee == nil ? 0 : 1 }
      return 1
    case .failure: return 0
    }
  }, save: { _, key, value in
    guard let key else { return 0 }
    let id = String(cString: key)
    return saveCredential(id, value.map { String(cString: $0) } ?? "",
                          allowInteraction: false) ? 1 : 0
  })
  if modelCredentialAccessGroup() == nil { vault.save = nil }
  return call(&vault)
}

private func readModelVaultItem(
  _ id: String, group: String
) -> Result<String?, ModelCredentialError> {
  var item: UnsafeMutablePointer<CChar>?
  let (ok, status) = withModelVault { options in
    let ok = dc_macos_data_vault_load(&options, group, id, &item)
    return (ok != 0, OSStatus(options.status))
  }
  defer { if let item { dc_free(item) } }
  if ok { return .success(item.map { String(cString: $0) }) }
  if status == errSecUserCanceled { return .failure(.cancelled) }
  if status == errSecAuthFailed {
    return .failure(.unavailable(errSecInteractionNotAllowed))
  }
  if status == errSecDecode { return .failure(.invalid) }
  return .failure(.unavailable(status))
}

func readCredential(_ id: String, allowInteraction: Bool = false) -> Result<String?, ModelCredentialError> {
  guard !id.isEmpty, id.utf8.count <= 256, !id.utf8.contains(0) else { return .failure(.invalid) }
  guard let group = modelCredentialAccessGroup() else { return .failure(.unavailable(errSecMissingEntitlement)) }
  guard !allowInteraction else { return .failure(.unavailable(errSecInteractionNotAllowed)) }
  return readModelVaultItem(id, group: group)
}
// 即使静默读取也可能阻塞，保持在编辑器主线程之外。
func readEditorCredential(
  _ id: String, allowInteraction: Bool,
  completion: @escaping @MainActor (Result<String?, ModelCredentialError>) -> Void
) {
  DispatchQueue.global(qos: .userInitiated).async {
    let result = readCredential(id, allowInteraction: allowInteraction)
    DispatchQueue.main.async { completion(result) }
  }
}
private final class CredentialReadContext {
  var failure: ModelCredentialError?
  var foundItem: Bool?
}
func modelCredential(
  _ profile: ModelProfile, directory: URL? = nil, allowInteraction: Bool = false,
  allowAccountRefresh: Bool = true, admittedTurn: TurnCredentialRoute? = nil
) -> Result<String, ModelCredentialError> {
  let auth = admittedTurn?.authentication ?? profile.authentication ?? "auto"
  let reference = admittedTurn.map { $0.credentialID ?? $0.providerID ?? profile.id } ?? profile.keychainID
  let revision = admittedTurn?.credentialRevision ?? profile.credentialRevision ?? 0
  guard !auth.utf8.contains(0), auth == "none" ||
    (!reference.isEmpty && reference.utf8.count <= 256 && !reference.utf8.contains(0))
  else { return .failure(.invalid) }
  if let directory, admittedTurn == nil, auth != "none" {
    guard let raw = dc_identity_credential_check(directory.path, reference) else { return .failure(.identityUnavailable) }
    defer { dc_free(raw) }
    guard let data = String(validatingCString: raw)?.data(using: .utf8),
      let check = try? JSONDecoder().decode(WorkspaceReply<NoData>.self, from: data)
    else { return .failure(.identityUnavailable) }
    guard check.ok else {
      return .failure(check.error == "identity_credential_denied" ? .identityDenied : .identityUnavailable)
    }
  }
  let context = CredentialReadContext()
  guard !allowInteraction || auth == "none" else { return .failure(.unavailable(errSecInteractionNotAllowed)) }
  defer { withExtendedLifetime(context) {} }
  var vault = dc_model_vault(user: Unmanaged.passUnretained(context).toOpaque(), load: { raw, key, out in
    guard let raw, let key, let out else { return 0 }
    let context = Unmanaged<CredentialReadContext>.fromOpaque(raw).takeUnretainedValue()
    out.pointee = nil
    switch readCredential(String(cString: key)) {
    case .failure(let failure): context.failure = failure; return 0
    case .success(let value):
      context.foundItem = value != nil
      if let value {
        guard value.utf8.count <= 16384, !value.utf8.contains(where: { $0 == 0 || $0 == 10 || $0 == 13 })
        else { context.failure = .invalid; return 0 }
        guard let copy = strdup(value) else { context.failure = .unavailable(errSecAllocate); return 0 }
        out.pointee = copy
      }
      return 1
    }
  }, save: { raw, key, value in
    // 解析期间只允许静默保存续期结果，写入失败不能解释为账号已退出。
    guard let raw, let key, let value else { return 0 }
    let context = Unmanaged<CredentialReadContext>.fromOpaque(raw).takeUnretainedValue()
    switch writeCredential(String(cString: key), String(cString: value), allowInteraction: false) {
    case .failure(let error): context.failure = error; return 0
    case .success: return 1
    }
  })
  if !allowAccountRefresh { vault.save = nil }
  let resolve = allowAccountRefresh ? dc_account_model_credential : dc_account_model_credential_current
  var code: Int32 = 0
  let token: UnsafeMutablePointer<CChar>?
  if let directory {
    token = directory.path.withCString { resolve($0, auth, reference, &vault, &code) }
  } else {
    token = resolve(nil, auth, reference, &vault, &code)
  }
  guard let token else {
    if let failure = context.failure { return .failure(failure) }
    switch Int(code) {
    case DC_CREDENTIAL_SIGN_IN:
      if auth == "kimi-account", admittedTurn != nil, profile.authentication == auth,
        reference != profile.keychainID { return .failure(.previousKimiLogin) }
      if context.foundItem == false { return .failure(.accountSignInRequired) }
      if context.foundItem == true {
        if auth == "deepseek-account" { return .failure(.accountChanged) }
        if let directory, auth == "chatgpt-account" || auth == "kimi-account" {
          let issue = planCredentialIssue(auth, reference: reference, directory: directory, vault: vault)
          return .failure(context.failure ?? issue)
        }
      }
      return .failure(auth == "kimi-account" ? .kimiUnavailable : .accountUnavailable)
    case DC_CREDENTIAL_INVALID: return .failure(.invalid)
    case DC_CREDENTIAL_MISSING: return .failure(.missing)
    default: return .failure(.unavailable(errSecNotAvailable))
    }
  }
  defer { dc_free(token) }
  // 自动认证一旦有已保存版本，缺失的条目不能变成匿名请求。
  if auth == "auto", revision > 0, token.pointee == 0 { return .failure(.missing) }
  return .success(String(cString:token))
}

private func planCredentialIssue(
  _ auth: String, reference: String, directory: URL, vault: dc_model_vault
) -> ModelCredentialError {
  // 只有解析失败且确有条目时才读本地状态。由原账号模块解释令牌，不刷新、不触发交互。
  let kimi = auth == "kimi-account"
  let unavailable: ModelCredentialError = kimi ? .kimiUnavailable : .accountUnavailable
  var reader = dc_plan_vault(user: vault.user, load: vault.load, save: { _, _, _ in 0 })
  guard let handle = dc_plan_account_open(directory.path, kimi ? "kimi" : "chatgpt", &reader, nil)
  else { return unavailable }
  defer { dc_plan_account_close(handle) }
  guard let raw = dc_plan_account_request(handle, #"{"op":"state"}"#) else { return unavailable }
  defer { dc_free(raw) }
  guard let reply = try? JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self,
          from: Data(String(cString: raw).utf8)), reply.ok, let state = reply.data,
        state.error == nil, state.signedIn, let current = state.credentialID else { return unavailable }
  guard current == reference else { return .accountChanged }
  return state.credentialExpiresAt != nil && !state.credentialCurrent ? .accountExpired : unavailable
}

func writeCredential(_ id: String, _ value: String, allowInteraction: Bool) -> Result<Void, ModelCredentialError> {
  // 编辑器暂存新版本时，空字符串会被钥匙串解释为删除，并让一个空引用看起来已保存。
  guard value.utf8.count <= 16384, !value.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
  else { return .failure(.invalid) }
  return persistCredential(id, value, allowInteraction: allowInteraction)
}

private func persistCredential(_ id: String, _ value: String, allowInteraction: Bool) -> Result<Void, ModelCredentialError> {
  // Swift 把 CRLF 视为一个字符，按 UTF-8 字节检查才能与 C 接口保持一致。
  guard !id.isEmpty, id.utf8.count <= 256, !id.utf8.contains(0), value.utf8.count <= 16384,
        !value.utf8.contains(where: { $0 == 0 || $0 == 10 || $0 == 13 }) else { return .failure(.invalid) }
  guard let group = modelCredentialAccessGroup() else { return .failure(.unavailable(errSecMissingEntitlement)) }
  guard !allowInteraction else { return .failure(.unavailable(errSecInteractionNotAllowed)) }
  let (saved, status) = withModelVault { options in
    let ok = dc_macos_data_vault_save(&options, group, id, value)
    return (ok != 0, OSStatus(options.status))
  }
  if saved { return .success(()) }
  if status == errSecUserCanceled { return .failure(.cancelled) }
  if status == errSecAuthFailed {
    return .failure(.unavailable(errSecInteractionNotAllowed))
  }
  if status == errSecParam || status == errSecDecode { return .failure(.invalid) }
  return .failure(.unavailable(status))
}

func saveCredential(_ id: String, _ value: String, allowInteraction: Bool = false) -> Bool {
  // 保持显式撤销和回滚暂存项的原语义。
  if case .success = persistCredential(id, value, allowInteraction: allowInteraction) { return true }
  return false
}

// 轮换后只能回收已经确认无引用的共享项。不能切换到应用私有库，也不能删除手动迁移保留的旧条目。
func retireCommandCredential(_ reference: String) -> Bool {
  guard let group = modelVaultAccessGroup(), !reference.isEmpty else { return false }
  let removed = withModelVault { options in
    dc_macos_data_vault_save(&options, group, reference, "") != 0
  }
  guard removed, case .success(nil) = readModelVaultItem(reference, group: group) else { return false }
  return true
}

func deleteProviderCredential(_ reference: String, allowInteraction: Bool = false) -> Bool {
  guard !reference.isEmpty, reference.utf8.count <= 256, !reference.utf8.contains(0)
  else { return false }
  guard !allowInteraction else { return false }
  return withDataModelVault { options, group in
    dc_macos_vault_delete_migrated(&options, group, reference) != 0
  }
}

func migrateCredentialForCommand(_ reference: String) -> OSStatus {
  migrateLegacyCredential(reference, accessGroup: modelVaultAccessGroup())
}
func migrateModelCredential(_ reference: String) -> OSStatus {
  migrateLegacyCredential(reference, accessGroup: modelCredentialAccessGroup())
}
private func migrateLegacyCredential(_ reference: String, accessGroup: String?) -> OSStatus {
  guard !reference.isEmpty, reference.utf8.count <= 256, !reference.utf8.contains(0)
  else { return errSecParam }
  guard let group = accessGroup else { return errSecMissingEntitlement }
  return withModelVault { destination in
    var source = dc_macos_vault(service: destination.service, status: 0,
      allow_interaction: 1, authentication_context: nil)
    _ = group.withCString { dc_macos_data_vault_import(&source, &destination, $0, reference) }
    return OSStatus(destination.status)
  }
}

func configureMCPVault(_ store: OpaquePointer) {
  var vault = dc_mcp_vault(user: nil, load: { _, _, binding, output in
    withModelVault(service: "org.dunlin.desktop.mcp") { dc_macos_vault_load(&$0, binding, output) }
  }, save: { _, _, binding, value in
    withModelVault(service: "org.dunlin.desktop.mcp") { dc_macos_vault_save(&$0, binding, value) }
  })
  dc_mcp_set_vault(store, &vault)
}

func configureWebSearchVault(_ store: OpaquePointer) {
  var vault = dc_web_search_vault(user: nil, load: { _, _, reference, output in
    guard let group = modelVaultAccessGroup() else { return 0 }
    return withModelVault(service: "org.dunlin.desktop.web-search") {
      dc_macos_data_vault_load(&$0, group, reference, output)
    }
  }, save: { _, _, reference, value in
    guard let group = modelVaultAccessGroup() else { return 0 }
    return withModelVault(service: "org.dunlin.desktop.web-search") {
      dc_macos_data_vault_save(&$0, group, reference, value)
    }
  })
  dc_web_search_set_vault(store, &vault)
}

// File previews must obey the file tool's no-symlink and bounded UTF-8 policy.
func readProjectText(_ url: URL) throws -> String {
  let fd = open(url.path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)
  guard fd >= 0 else { throw NSError(domain: NSPOSIXErrorDomain, code: Int(errno)) }
  let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
  var info = stat()
  guard fstat(fd, &info) == 0, (info.st_mode & S_IFMT) == S_IFREG, info.st_size <= 65536 else {
    throw NSError(domain: "Dunlin", code: 1)
  }
  let data = try handle.read(upToCount: 65537) ?? Data()
  guard data.count <= 65536, let text = String(data: data, encoding: .utf8) else {
    throw NSError(domain: "Dunlin", code: 2)
  }
  return text
}

// The C traversal rejects symlinks in every path component, including previews
// shown before a model tool has executed. No main-queue database access required.
func projectPreview(root: String, path: String) -> ProjectDocument? {
  guard let raw = dc_preview_file(root, path) else { return nil }
  defer { dc_free(raw) }
  return try? JSONDecoder().decode(ProjectDocument.self, from: Data(String(cString: raw).utf8))
}
