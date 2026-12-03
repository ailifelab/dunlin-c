import AppKit
import CDesktop
import LocalAuthentication
import Security
import SwiftUI

// Event/approval handlers are configured before enqueue; only cancellation mutates across queues.
final class Callbacks: @unchecked Sendable {
  private let lock = NSCondition()
  private var stopped = false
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
    lock.lock()
    stopped = true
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
  case cancelled, denied, unavailable(OSStatus), invalid, missing, accountSignInRequired
  var requiresAuthorization: Bool {
    if case .unavailable(errSecInteractionNotAllowed) = self { return true }
    return false
  }
  var title: String {
    switch self {
    case .accountSignInRequired: return "请重新登录对应的账号"
    case .cancelled: return "已取消钥匙串授权"
    case .denied: return "钥匙串授权未通过"
    case .unavailable(let status) where status == errSecNoSuchKeychain || status == errSecNoDefaultKeychain:
      return "找不到默认钥匙串"
    case .unavailable(let status) where status == errSecDatabaseLocked: return "钥匙串已锁定"
    case .unavailable(let status) where status == errSecMissingEntitlement: return "应用签名缺少钥匙串授权"
    case .unavailable(let status) where status == errSecInteractionNotAllowed: return "需要授权访问钥匙串"
    case .unavailable: return "暂时无法读取钥匙串"
    case .invalid: return "凭据格式无效"
    case .missing: return "尚未保存 API 密钥"
    }
  }
  var errorDescription: String? {
    switch self {
    case .accountSignInRequired: return "账号已退出、授权失效或登录已更换。请在服务商设置重新登录并更新账号模型。"
    case .cancelled: return "已取消钥匙串授权，未向模型发送请求。"
    case .denied: return "钥匙串授权未通过，未向模型发送请求。"
    case .unavailable(let status) where status == errSecNoSuchKeychain || status == errSecNoDefaultKeychain:
      return "请检查 macOS 登录钥匙串是否可用。"
    case .unavailable(let status) where status == errSecDatabaseLocked: return "请解锁钥匙串后重新授权。"
    case .unavailable(let status) where status == errSecMissingEntitlement:
      return "请使用包含当前应用身份授权的 macOS 签名构建，再到服务商设置迁移凭据。"
    case .unavailable(let status) where status == errSecInteractionNotAllowed:
      return "请使用「授权并发送」，或在服务商设置中主动测试连接。旧钥匙串授权可在当前应用会话中复用。"
    case .unavailable: return "请检查钥匙串是否已解锁，并允许访问此凭据。"
    case .invalid: return "密钥格式无效，请检查长度和换行字符。"
    case .missing: return "请在服务商设置中保存新的 API 密钥后重试。"
    }
  }
}
private func withModelVault<T>(allowInteraction: Bool, _ call: (inout dc_macos_vault) -> T) -> T {
  let context = allowInteraction ? nil : LAContext()
  context?.interactionNotAllowed = true
  return "org.dunlin.desktop.models".withCString { service in
    withExtendedLifetime(context) {
      var options = dc_macos_vault(
        service: service, status: 0, allow_interaction: allowInteraction ? 1 : 0,
        authentication_context: context.map { Unmanaged.passUnretained($0).toOpaque() })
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
private func withDataModelVault<T>(allowInteraction: Bool,
                                   _ call: (inout dc_macos_vault, String?) -> T) -> T {
  withModelVault(allowInteraction: allowInteraction) { options in
    return call(&options, modelCredentialAccessGroup())
  }
}
private let legacyModelSession: LegacyModelVaultSession = {
  let session = LegacyModelVaultSession()
  let center = NSWorkspace.shared.notificationCenter
  for name in [NSWorkspace.sessionDidResignActiveNotification, NSWorkspace.willSleepNotification] {
    _ = center.addObserver(forName: name, object: nil, queue: nil) { _ in session.clear() }
  }
  return session
}()

func clearLegacyModelCredentials() { legacyModelSession.clear() }

private final class AuthorizedKimiVault {
  let key: String
  init(_ key: String) { self.key = key }
}

func withAgentModelVault<T>(
  authorizedKimiReference: String? = nil, _ call: (inout dc_model_vault) -> T
) -> T {
  let legacy = modelCredentialAccessGroup() == nil
  let context = authorizedKimiReference.flatMap { reference -> AuthorizedKimiVault? in
    guard legacy, reference.hasPrefix("plan-kimi-"), reference.utf8.count == 55,
          reference.dropLast(16).last == "-" else { return nil }
    return AuthorizedKimiVault(String(reference.dropLast(17)))
  }
  var vault = dc_model_vault(user: context.map { Unmanaged.passUnretained($0).toOpaque() }, load: { _, key, out in
    guard let key, let out else { return 0 }
    out.pointee = nil
    switch readCredential(String(cString: key), allowInteraction: false) {
    case .success(let value):
      if let value { out.pointee = strdup(value); return out.pointee == nil ? 0 : 1 }
      return 1
    case .failure: return 0
    }
  }, save: { raw, key, value in
    guard let key else { return 0 }
    let id = String(cString: key)
    if let raw {
      let context = Unmanaged<AuthorizedKimiVault>.fromOpaque(raw).takeUnretainedValue()
      guard id == context.key, value != nil else { return 0 }
    }
    return saveCredential(id, value.map { String(cString: $0) } ?? "",
                          allowInteraction: raw != nil) ? 1 : 0
  })
  if legacy && context == nil { vault.save = nil }
  return withExtendedLifetime(context) { call(&vault) }
}

private func readModelVaultItem(
  _ id: String, group: String?, allowInteraction: Bool
) -> Result<String?, ModelCredentialError> {
  var item: UnsafeMutablePointer<CChar>?
  let (ok, status) = withModelVault(allowInteraction: allowInteraction) { options in
    let ok = group.map { dc_macos_data_vault_load(&options, $0, id, &item) }
      ?? dc_macos_vault_load(&options, id, &item)
    return (ok != 0, OSStatus(options.status))
  }
  defer { if let item { dc_free(item) } }
  if ok { return .success(item.map { String(cString: $0) }) }
  if status == errSecUserCanceled { return .failure(.cancelled) }
  if status == errSecAuthFailed {
    return .failure(allowInteraction ? .denied : .unavailable(errSecInteractionNotAllowed))
  }
  if status == errSecDecode { return .failure(.invalid) }
  return .failure(.unavailable(status))
}

func readCredential(_ id: String, allowInteraction: Bool = false) -> Result<String?, ModelCredentialError> {
  guard !id.isEmpty, id.utf8.count <= 256, !id.utf8.contains(0) else { return .failure(.invalid) }
  if let group = modelCredentialAccessGroup() {
    return readModelVaultItem(id, group: group, allowInteraction: allowInteraction)
  }
  return legacyModelSession.read(id, allowInteraction: allowInteraction,
    unavailable: .unavailable(errSecInteractionNotAllowed)) {
      readModelVaultItem(id, group: nil, allowInteraction: true)
  }
}
// An explicit authorization retry can wait for macOS. Keep that wait off the UI thread.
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
  let allowInteraction: Bool
  var failure: ModelCredentialError?
  init(allowInteraction: Bool) { self.allowInteraction = allowInteraction }
}
func modelCredential(
  _ profile: ModelProfile, directory: URL? = nil, allowInteraction: Bool = false,
  allowAccountRefresh: Bool = true
) -> Result<String, ModelCredentialError> {
  let auth = profile.authentication ?? "auto"
  if auth == "auto", (profile.credentialRevision ?? 0) > 0 {
    // A saved credential may still need migration. Require it before the
    // resolver can interpret an empty vault result as anonymous access.
    return readCredential(profile.keychainID, allowInteraction: allowInteraction).flatMap { value in
      guard let value, !value.isEmpty else { return .failure(.missing) }
      return .success(value)
    }
  }
  let legacyPlan = modelCredentialAccessGroup() == nil && ["chatgpt-account", "kimi-account"].contains(auth)
  let refresh = allowAccountRefresh && (!legacyPlan || allowInteraction)
  let context = CredentialReadContext(allowInteraction: allowInteraction)
  var vault = dc_model_vault(user: Unmanaged.passUnretained(context).toOpaque(), load: { raw, key, out in
    guard let raw, let key, let out else { return 0 }
    let context = Unmanaged<CredentialReadContext>.fromOpaque(raw).takeUnretainedValue()
    out.pointee = nil
    switch readCredential(String(cString: key), allowInteraction: context.allowInteraction) {
    case .failure(let failure): context.failure = failure; return 0
    case .success(let value):
      if let value {
        guard value.utf8.count <= 16384, !value.utf8.contains(0), !value.contains("\r"), !value.contains("\n") else { context.failure = .invalid; return 0 }
        out.pointee = strdup(value)
        return out.pointee == nil ? 0 : 1
      }
      return 1
    }
  }, save: { raw, key, value in
    guard let raw, let key else { return 0 }
    let context = Unmanaged<CredentialReadContext>.fromOpaque(raw).takeUnretainedValue()
    return saveCredential(String(cString:key), value.map { String(cString:$0) } ?? "",
                          allowInteraction: context.allowInteraction) ? 1 : 0
  })
  if !refresh { vault.save = nil }
  let resolve = refresh ? dc_account_model_credential : dc_account_model_credential_current
  var code: Int32 = 0
  let token: UnsafeMutablePointer<CChar>?
  if let directory {
    token = directory.path.withCString { resolve($0, profile.authentication ?? "auto", profile.keychainID, &vault, &code) }
  } else {
    token = resolve(nil, profile.authentication ?? "auto", profile.keychainID, &vault, &code)
  }
  guard let token else {
    if let failure = context.failure { return .failure(failure) }
    switch Int(code) {
    case DC_CREDENTIAL_SIGN_IN:
      if legacyPlan && allowAccountRefresh && !allowInteraction {
        return .failure(.unavailable(errSecInteractionNotAllowed))
      }
      return .failure(.accountSignInRequired)
    case DC_CREDENTIAL_INVALID: return .failure(.invalid)
    case DC_CREDENTIAL_MISSING: return .failure(.missing)
    default: return .failure(.unavailable(errSecNotAvailable))
    }
  }
  defer { dc_free(token) }
  return .success(String(cString:token))
}

func writeCredential(_ id: String, _ value: String, allowInteraction: Bool) -> Result<Void, ModelCredentialError> {
  guard !id.isEmpty, id.utf8.count <= 256, !id.utf8.contains(0), value.utf8.count <= 16384,
        !value.contains("\n"), !value.contains("\r"), !value.utf8.contains(0) else { return .failure(.invalid) }
  let group = modelCredentialAccessGroup()
  func persist() -> Result<Void, ModelCredentialError> {
    let (saved, status) = withModelVault(allowInteraction: allowInteraction) { options in
      let ok = group.map { dc_macos_data_vault_save(&options, $0, id, value) }
        ?? dc_macos_vault_save(&options, id, value)
      return (ok != 0, OSStatus(options.status))
    }
    if saved { return .success(()) }
    if status == errSecUserCanceled { return .failure(.cancelled) }
    if status == errSecAuthFailed {
      return .failure(allowInteraction ? .denied : .unavailable(errSecInteractionNotAllowed))
    }
    if status == errSecParam || status == errSecDecode { return .failure(.invalid) }
    return .failure(.unavailable(status))
  }
  if group != nil {
    legacyModelSession.invalidate(id)
    return persist()
  }
  return legacyModelSession.change(id, value: value.isEmpty ? nil : value,
    allowInteraction: allowInteraction, unavailable: .unavailable(errSecInteractionNotAllowed), persist: persist)
}

func saveCredential(_ id: String, _ value: String, allowInteraction: Bool = true) -> Bool {
  if case .success = writeCredential(id, value, allowInteraction: allowInteraction) { return true }
  return false
}

func deleteProviderCredential(_ reference: String, allowInteraction: Bool = true) -> Bool {
  guard !reference.isEmpty, reference.utf8.count <= 256, !reference.utf8.contains(0)
  else { return false }
  let result = legacyModelSession.change(reference, value: nil, allowInteraction: allowInteraction,
    unavailable: ModelCredentialError.unavailable(errSecInteractionNotAllowed)) {
      let (ok, status) = withDataModelVault(allowInteraction: true) { options, group in
        (dc_macos_vault_delete_migrated(&options, group, reference) != 0, OSStatus(options.status))
      }
      return ok ? .success(()) : .failure(.unavailable(status))
  }
  if case .success = result { return true }
  return false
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
  return withModelVault(allowInteraction: true) { source in
    return withModelVault(allowInteraction: false) { destination in
      _ = group.withCString { accessGroup in
        dc_macos_data_vault_import(&source, &destination, accessGroup, reference)
      }
      return OSStatus(destination.status)
    }
  }
}

func configureMCPVault(_ store: OpaquePointer) {
  var vault = dc_mcp_vault(user: nil, load: { _, _, binding, output in
    let context = LAContext()
    context.interactionNotAllowed = true
    return "org.dunlin.desktop.mcp".withCString { service in
      withExtendedLifetime(context) {
        var options = dc_macos_vault(service: service, status: 0, allow_interaction: 0,
          authentication_context: Unmanaged.passUnretained(context).toOpaque())
        return dc_macos_vault_load(&options, binding, output)
      }
    }
  }, save: { _, _, binding, value in
    "org.dunlin.desktop.mcp".withCString { service in
      var options = dc_macos_vault(service: service, status: 0, allow_interaction: 1, authentication_context: nil)
      return dc_macos_vault_save(&options, binding, value)
    }
  })
  dc_mcp_set_vault(store, &vault)
}

func configureWebSearchVault(_ store: OpaquePointer) {
  var vault = dc_web_search_vault(user: nil, load: { _, _, reference, output in
    guard let group = modelVaultAccessGroup() else { return 0 }
    let context = LAContext()
    context.interactionNotAllowed = true
    return withExtendedLifetime(context) {
      "org.dunlin.desktop.web-search".withCString { service in
        var options = dc_macos_vault(service: service, status: 0, allow_interaction: 0,
          authentication_context: Unmanaged.passUnretained(context).toOpaque())
        return dc_macos_data_vault_load(&options, group, reference, output)
      }
    }
  }, save: { _, _, reference, value in
    guard let group = modelVaultAccessGroup() else { return 0 }
    return "org.dunlin.desktop.web-search".withCString { service in
      var options = dc_macos_vault(service: service, status: 0, allow_interaction: 1,
        authentication_context: nil)
      return dc_macos_data_vault_save(&options, group, reference, value)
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
