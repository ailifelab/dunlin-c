import AppKit
import CDesktop
import SwiftUI

enum ProviderRetryPolicy: Codable, Hashable {
  struct Options: Codable, Hashable {
    struct Backoff: Codable, Hashable {
      var initialDelayMs: Int?
      var maxDelayMs: Int?
      var jitterRatio: Double?
    }
    var mode: String
    var maxRetries: Int?
    var retryableCodes: [String]?
    var backoff: Backoff?
  }
  case preset(String)
  case configured(Options)

  var mode: String {
    switch self {
    case .preset(let mode): mode
    case .configured(let options): options.mode
    }
  }

  init(from decoder: Decoder) throws {
    let value = try decoder.singleValueContainer()
    if let mode = try? value.decode(String.self) {
      self = .preset(mode)
    } else {
      self = .configured(try value.decode(Options.self))
    }
  }

  func encode(to encoder: Encoder) throws {
    var value = encoder.singleValueContainer()
    switch self {
    case .preset(let mode): try value.encode(mode)
    case .configured(let options): try value.encode(options)
    }
  }
}

struct ProviderProfile: Codable, Identifiable, Hashable {
  var id = UUID().uuidString
  var name = appText("config_registry.new_service_provider_ba3a56fe6")
  var endpoint = "http://127.0.0.1:8080/v1"
  var protocolName = "chat"
  var authentication: String?
  var credentialRevision: Int?
  var credentialID: String?
  var routeID: String?
  var keyEnvironment: String?
  var testModel: String?
  var retryPolicy: ProviderRetryPolicy?
  var keychainID: String { credentialID ?? id }
  var testIdentity: ProviderTestIdentity {
    ProviderTestIdentity(
      id: id, endpoint: endpoint, protocolName: protocolName,
      model: testModel ?? "", authentication: authentication ?? "auto",
      credentialID: authentication == "none" ? "" : keychainID,
      credentialRevision: authentication == "none" ? 0 : (credentialRevision ?? 0))
  }
  func applying(to model: ModelProfile) -> ModelProfile {
    var value = model
    if value.endpoint != endpoint || value.protocolName != protocolName {
      value.resetConnectionCapabilities()
      value.enableThinking = nil
      value.chatTemplate = nil
    }
    value.providerID = id
    value.endpoint = endpoint
    value.protocolName = protocolName
    value.authentication = authentication
    value.credentialRevision = credentialRevision
    value.credentialID = credentialID
    value.keyEnvironment = nil
    return value
  }
}
// This route is issued by the bound C store for the exact checkpoint or retry.
struct TurnCredentialRoute: Decodable {
  let endpoint: String
  let model: String
  let protocolName: String
  let providerID: String?
  let authentication: String
  let credentialID: String?
  let credentialRevision: Int

  enum CodingKeys: String, CodingKey {
    case endpoint = "base_url", model, protocolName = "protocol"
    case providerID = "desktop_provider_id", authentication = "desktop_auth"
    case credentialID = "desktop_credential_id", credentialRevision = "desktop_credential_revision"
  }

  func apply(to settings: inout [String: Any]) {
    settings["base_url"] = endpoint
    settings["model"] = model
    settings["protocol"] = protocolName
    settings["desktop_provider_id"] = providerID
    settings["desktop_auth"] = authentication
    settings["desktop_credential_id"] = credentialID
    settings["desktop_credential_revision"] = credentialRevision
  }
}
struct ConfigRegistry: Decodable {
  let revision: Int64
  let models: [ModelProfile]
  let providers: [ProviderProfile]
  let connectionTests: [ProviderConnectionTest]?
  let modelIssues: [ModelConfigIssue]?
  // 仅出现在这次轮换的保存回执，不写入偏好或下次查询。
  var retiredCredential: String?
}
struct ModelConfigIssue: Decodable, Identifiable {
  let id: String
  let error: String
}
struct ProviderTestIdentity: Equatable {
  let id: String, endpoint: String, protocolName: String, model: String, authentication: String
  let credentialID: String
  let credentialRevision: Int
}
struct ProviderConnectionTest: Decodable, Identifiable {
  let id: String, providerID: String, fingerprint: String, model: String, status: String
  let started: Int64
  let finished: Int64?
  let httpStatus: Int?
  let modelStatus: Int?
  let durationMs: Int64?
  let error: String?
  var message: String {
    let http = httpStatus.map { " · HTTP \($0)" } ?? ""
    switch status {
    case "passed": return appText("config_registry.testing_passed_response_receiv_aa0a18eab", "\(http)")
    case "cancelled": return appText("config_registry.test_cancelled_29fb73ce3", "\(http)")
    case "interrupted": return appText("config_registry.last_test_interrupted_8b7610bb1")
    case "running": return appText("config_registry.test_yet_settled_5a93c5b7c")
    default:
      let reason: String
      switch error {
      case "test_http_error": return ModelConnectionFeedback.http(httpStatus)
      case "test_rate_limit": reason = appText("config_registry.service_being_restricted_d86692951")
      case "test_timeout": reason = appText("config_registry.waiting_model_3b947f874")
      case "test_protocol_error": reason = appText("config_registry.return_format_d1b01ff50")
      case "test_transport_error": reason = appText("config_registry.connection_failed_check_service_network_57034ec31")
      case "test_output_token_limit": reason = appText("config_registry.service_responded_but_ba56cc81e")
      case "test_response_limit": reason = appText("config_registry.returns_content_above_test_6be3bcd4b")
      case "test_no_text": reason = appText("config_registry.model_does_return_5cb1da703")
      case "test_unexpected_tool_call": reason = appText("config_registry.model_returns_tool_call_e20219d6c")
      default: reason = appText("config_registry.model_test_2a1b4cbae")
      }
      return reason + http
    }
  }
}
enum ModelConnectionFeedback {
  static func http(_ status: Int?, authentication: String? = nil, inventory: Bool = false) -> String {
    guard let status, status > 0 else { return appText("config_registry.service_a92472d9b") }
    let reason: String
    switch status {
    case 300...399: reason = appText("config_registry.service_requires_redirection_a5d3cef5c")
    case 401:
      switch authentication {
      case "chatgpt-account", "kimi-account", "deepseek-account":
        reason = appText("config_registry.account_authentication_f0e1281fc")
      case "none": reason = appText("config_registry.service_requires_authenticatio_d3a353e94")
      case "bearer": reason = appText("config_registry.authentication_failed_check_api_key_9c1fc7075")
      default: reason = appText("config_registry.authentication_failed_check_api_key_7741a0954")
      }
    case 402: reason = appText("config_registry.service_provider_requests_fee_7cc53fd4f")
    case 403: reason = inventory
      ? appText("config_registry.service_providers_refuse_acces_7c493d724")
      : appText("config_registry.service_provider_refuses_f6ed6c3ec")
    case 404: reason = inventory
      ? appText("config_registry.model_directory_found_check_647b3d917")
      : appText("config_registry.interface_model_9d6c202cc")
    case 408, 504: reason = appText("config_registry.try_again_later_cbcc51596")
    case 429: reason = appText("config_registry.service_being_restricted_d86692951")
    case 500...599: reason = appText("config_registry.service_provider_temporarily_7c02c1835")
    default: reason = appText("config_registry.service_returns_error_ff9120446")
    }
    return reason + " · HTTP \(status)"
  }

  static func inventory(httpStatus: Int?, error: String?, authentication: String? = nil) -> String {
    // 收到状态行后仍可能断流。传输未完成时，不能从残留的状态码推断凭据失效。
    switch error {
    case "cancelled": return appText("config_registry.catalog_check_canceled_509e96b63")
    case "model_inventory_timeout", "account_models_timeout": return appText("config_registry.read_directory_timed_out_558ed2838")
    case "model_inventory_transport_failed": return appText("config_registry.connection_broken_8f8924a3a")
    case "model_inventory_exceeds_limit": return appText("config_registry.directory_goes_beyond_readable_82b5afae6")
    case "model_inventory_invalid", "model_inventory_invalid_pagination":
      return appText("config_registry.possible_776f1c0b3")
    case "configuration_revision_conflict": return appText("config_registry.configure_changed_retest_027880e39")
    case "configuration_storage_error": return appText("config_registry.could_read_local_configuration_35b7e4d9c")
    case "configuration_invalid": return appText("config_registry.connection_configuration_inval_0f14ae4b1")
    case "credential_unavailable": return appText("config_registry.possible_fe744ea83")
    case "account_listing_unauthorized", "account_sign_in_required", "plan_sign_in_required":
      return appText("config_registry.account_number_authorization_1025a5d1d")
    default: return http(httpStatus, authentication: authentication, inventory: true)
    }
  }

  static func chat(_ result: [String: String], authentication: String?) -> String? {
    guard result["status"] == "failed" else { return nil }
    switch result["error"] {
    case "account_token_expired": return appText("config_registry.service_provider_does_7ee9146c1")
    case "kimi_account_rejected": return appText("config_registry.kimi_does_accept_ec5925c8b")
    default: break
    }
    // 仅识别两条协议内置的固定错误，保留其他错误的具体原因。
    guard let text = result["text"], text.hasPrefix("model HTTP "),
      let code = Int(text.dropFirst("model HTTP ".count).prefix(3)), (300...599).contains(code),
      text == "model HTTP \(code) (check endpoint, credentials and tool support)" ||
      text == "model HTTP \(code) (check protocol, credentials and model capabilities)"
    else { return nil }
    return http(code, authentication: authentication)
  }
}
struct ConfigImportSource: Decodable {
  let path: String
  let api: String
}
struct ConfigImportPlan: Decodable, Identifiable {
  var id: String { plan }
  let plan: String
  let sourceProviders: [String: ConfigImportSource]?
  let revision: Int64
  let models: [ModelProfile]
  let providers: [ProviderProfile]
  let warnings: [String]
  let lifetimeSeconds: Int
}
extension WorkspaceStore {
  var managingConfigurationAvailable: Bool {
    configurationReady && (!busy || hasChatRuns) && !creatingChat && !switchingModel
      && !workspaceTransitioning && !terminating && !configSaving && !checkingConnection
  }

  func providerInUse(_ id: String) -> Bool {
    profiles.contains { $0.providerID == id && modelInUse($0.id) }
  }

  func deleteConfiguration(provider: ProviderProfile? = nil, model: ModelProfile? = nil,
                           completion: @escaping (Bool, String) -> Void) {
    guard managingConfigurationAvailable, !configurationWaitingForAdmission else {
      completion(false, appText("config_registry.configuration_available_7af7ced40"))
      return
    }
    let epoch = identityEpoch
    let revision = configRevision
    let removed = profiles.filter { provider != nil ? $0.providerID == provider?.id : $0.id == model?.id }
    let removedIDs = Set(removed.map(\.id))
    guard !removedIDs.contains(where: modelInUse) else {
      completion(false, appText("config_registry.configuration_link_running_c76ec4c2e"))
      return
    }
    let alert = NSAlert()
    alert.messageText = provider.map { appText("provider.confirm_delete", $0.name) }
      ?? appText("model.confirm_delete", model?.name ?? "")
    alert.informativeText = (provider == nil ? "" : appText("config_registry.also_delete_associated_model_c_bdb434dd9", "\(removed.count)"))
      + removed.map(\.name).joined(separator: appText("common.list_separator")) + appText("config_registry.chats_reserved_44be34a1f")
    alert.addButton(withTitle: appText("common.delete"))
    alert.addButton(withTitle: appText("common.cancel"))
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    guard alert.runModal() == .alertFirstButtonReturn else { return }
    guard epoch == identityEpoch, revision == configRevision else {
      completion(false, appText("config_registry.delete_folder_09b6e1cb0"))
      return
    }
    guard !removedIDs.contains(where: modelInUse) else {
      completion(false, appText("config_registry.configuration_link_running_c76ec4c2e"))
      return
    }
    let remainingModels = profiles.filter { !removedIDs.contains($0.id) }
    let remainingProviders = providers.filter { $0.id != provider?.id }
    guard let worker = configurationWorker ?? handle, let principal = currentIdentity?.id else {
      completion(false, appText("config_registry.identification_ready_4c6b8c2fc"))
      return
    }
    let workQueue = configurationWorker == nil ? queue : configurationQueue
    let references = Set(removed.filter { ($0.providerID ?? "").isEmpty }.map(\.keychainID)
      + (provider.map { [$0.keychainID] } ?? []))
      .subtracting(remainingModels.map(\.keychainID))
      .subtracting(remainingProviders.map(\.keychainID))
      .subtracting(runningCredentialReferences)
    saveConfiguration(models: remainingModels, providers: remainingProviders) { ok, message in
      guard ok else { completion(false, message); return }
      self.configSaving = true
      workQueue.async {
        let failed = references.filter { reference in
          switch self.credentialRetained(worker, principal: principal, reference: reference) {
          case .some(true): return false
          // 用户已确认删除配置。清理孤立凭据不再弹窗，系统拒绝时保留失败提示。
          case .some(false): return !deleteProviderCredential(reference, allowInteraction: false)
          case .none: return true
          }
        }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else { return }
          self.configSaving = false
          completion(true, failed.isEmpty ? "" : appText("config_registry.configuration_deleted_1bf1fcb16"))
        }
      }
    }
  }
  func applyModelCapabilities(
    _ id: String, contextLimit: Int, inputLimit: Int?, outputLimit: Int, source: String,
    completion: @escaping (Bool, String) -> Void
  ) {
    guard configurationReady, !busy, !configSaving, !checkingConnection else {
      completion(false, appText("config_registry.configuration_use_5dcf6f5ff"))
      return
    }
    configSaving = true
    var request: [String: Any] = [
      "op": "config.capabilities", "id": id, "revision": configRevision,
      "contextLimit": contextLimit, "outputLimit": outputLimit, "source": source,
    ]
    if let inputLimit, inputLimit > 0 { request["inputLimit"] = inputLimit }
    workspaceRequest(request, as: ConfigRegistry.self) { reply in
      self.configSaving = false
      guard reply.ok, let value = reply.data else {
        completion(false, self.configurationError(reply.error))
        return
      }
      self.acceptConfiguration(value)
      self.saveSettings()
      completion(true, "")
    }
  }
  nonisolated func coreModelSettings(_ h: NativeStoreReference, id: String, revision: Int64)
    -> (data: [String: Any]?, error: String?)
  {
    guard
      let bytes = try? JSONSerialization.data(withJSONObject: [
        "op": "config.model", "id": id, "revision": revision,
      ]),
      let request = String(data: bytes, encoding: .utf8),
      let pointer = dc_workspace_request(h.raw, request)
    else { return (nil, "configuration_storage_error") }
    defer { dc_free(pointer) }
    guard
      let reply = (try? JSONSerialization.jsonObject(with: Data(String(cString: pointer).utf8)))
        as? [String: Any],
      reply["ok"] as? Bool == true, let data = reply["data"] as? [String: Any]
    else {
      let reply =
        (try? JSONSerialization.jsonObject(with: Data(String(cString: pointer).utf8)))
        as? [String: Any]
      return (nil, reply?["error"] as? String ?? "configuration_storage_error")
    }
    return (data, nil)
  }
  nonisolated func credentialRetained(_ h: NativeStoreReference, principal: String, reference: String) -> Bool? {
    let request = ["op": "config.credentialRetained", "principal": principal, "reference": reference]
    guard let encoded = try? JSONEncoder().encode(request),
      let result = decode(dc_workspace_request(h.raw, String(decoding: encoded, as: UTF8.self)),
                          as: WorkspaceReply<Bool>.self), result.ok else { return nil }
    return result.data
  }

  nonisolated func turnCredential(
    _ h: NativeStoreReference, principal: String, chat: String, profile: String, retry: String?
  ) -> WorkspaceReply<TurnCredentialRoute>? {
    var request = ["op": "config.turnCredential", "principal": principal, "chat": chat, "profile": profile]
    request["retry"] = retry
    guard let encoded = try? JSONEncoder().encode(request) else { return nil }
    return decode(dc_workspace_request(h.raw, String(decoding: encoded, as: UTF8.self)),
                  as: WorkspaceReply<TurnCredentialRoute>.self)
  }
  nonisolated func loadConfiguration(_ h:NativeStoreReference)->ConfigRegistry? {
    let reply=decode(dc_workspace_request(h.raw,"{\"op\":\"config.list\"}"),as:WorkspaceReply<ConfigRegistry>.self)
    return reply?.ok == true ? reply?.data:nil
  }
  func acceptConfiguration(_ value: ConfigRegistry) {
    profiles = value.models
    providers = value.providers
    connectionTests = value.connectionTests ?? []
    modelIssues = value.modelIssues ?? []
    configRevision = value.revision
    configurationReady = true
    if !profileID.isEmpty && !profiles.contains(where: { $0.id == profileID }) { profileID = profiles.first?.id ?? "" }
    if !defaultProfileID.isEmpty && !profiles.contains(where: { $0.id == defaultProfileID && $0.isChatVisible }) {
      defaultProfileID = profiles.first(where:{$0.isChatVisible})?.id ?? ""
    }
  }
  // Connection updates preserve model selection and parameters. The C registry
  // still validates active routes and commits providers/models atomically.
  func saveProviderConnection(
    _ provider: ProviderProfile, stagedCredential: String? = nil,
    completion: @escaping (Bool, String) -> Void
  ) {
    var providers = self.providers
    if let index = providers.firstIndex(where: { $0.id == provider.id }) { providers[index] = provider }
    else { providers.append(provider) }
    let models = profiles.map { $0.providerID == provider.id ? provider.applying(to: $0) : $0 }
    saveConfiguration(
      models: models, providers: providers, credentialRotation: stagedCredential.map {
        ["section": "providers", "id": provider.id, "replacement": $0]
      },
      completion: completion)
  }
  func saveConfiguration(
    models: [ModelProfile], providers: [ProviderProfile], credentialRotation: [String: String]? = nil,
    contextAdviceApplication: ContextAdviceApplication? = nil,
    completion: @escaping (Bool, String) -> Void
  ) {
    guard managingConfigurationAvailable, !configurationWaitingForAdmission,
      let h = configurationWorker ?? handle
    else {
      completion(false, appText("config_registry.configuration_use_14fe74d51"))
      return
    }
    guard runningModelIDs.allSatisfy({ id in
      let before = profiles.first { $0.id == id }
      return models.contains { $0.id == id && $0.providerID == before?.providerID }
    }) else {
      completion(false, configurationError("configuration_active_route"))
      return
    }
    // JSONEncoder 会拒绝这两个浮点字段的非有限值。仍同步返回，避免阻塞紧接着的合法提交。
    guard !models.contains(where: { $0.temperature?.isFinite == false }),
      !providers.contains(where: { provider in
        guard case .configured(let options) = provider.retryPolicy else { return false }
        return options.backoff?.jitterRatio?.isFinite == false
      })
    else {
      completion(false, appText("config_registry.configuration_code_failed_chec_ce1791c3f"))
      return
    }
    // 只编码发起时的值。后台不能重读当前身份、版本或编辑中的配置。
    let revision = configRevision
    @Sendable func encodeRequest() throws -> String? {
      let m = try JSONSerialization.jsonObject(with: JSONEncoder().encode(models))
      let p = try JSONSerialization.jsonObject(with: JSONEncoder().encode(providers))
      var payload: [String: Any] = [
        "op": "config.save", "revision": revision, "models": m, "providers": p,
      ]
      if let credentialRotation { payload["credentialRotation"] = credentialRotation }
      if let contextAdviceApplication {
        payload["contextAdviceApplication"] = try JSONSerialization.jsonObject(
          with: JSONEncoder().encode(contextAdviceApplication))
      }
      let bytes = try JSONSerialization.data(withJSONObject: payload, options: .sortedKeys)
      return String(data: bytes, encoding: .utf8)
    }
    let epoch = identityEpoch
    let principal = currentIdentity?.id
    let workQueue = configurationWorker == nil ? queue : configurationQueue
    configSaving = true
    workQueue.async {
      // 大目录的 Foundation 临时对象随本次提交释放，不延长到下次队列任务。
      autoreleasepool {
        let reply: WorkspaceReply<ConfigRegistry>?
        let encodingError: String?
        do {
          if let raw = try encodeRequest() {
            encodingError = nil
            if let principal, let error = dc_identity_access_error(h.raw, principal) {
              reply = WorkspaceReply(ok: false, error: String(cString: error), data: nil)
            } else {
              reply = self.decode(dc_workspace_request(h.raw, raw), as: WorkspaceReply<ConfigRegistry>.self)
            }
          } else {
            reply = nil
            encodingError = appText("config_registry.couldnt_encode_settings_81c7b80f0")
          }
        } catch {
          reply = nil
          encodingError = error.localizedDescription
        }
        // 与配置提交共用同一条队列。占用、身份或回执不明确时不能删除，更不能回滚已提交的新引用。
        let cleanupIssue: Bool
        if let principal, let credentialRotation, reply?.ok == true,
          let previous = reply?.data?.retiredCredential, previous != credentialRotation["replacement"] {
          switch self.credentialRetained(h, principal: principal, reference: previous) {
          case .some(false): cleanupIssue = !retireCommandCredential(previous)
          case .some(true): cleanupIssue = false
          case .none: cleanupIssue = true
          }
        } else { cleanupIssue = false }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else {
            // 身份切换不改变原身份中已经完成的提交，不能误清理新凭据。
            completion(credentialRotation != nil && reply?.ok == true,
                       appText("config_registry.identity_changed_configuration_1d11f10d6"))
            return
          }
          self.configSaving = false
          guard reply?.ok == true, let value = reply?.data else {
            completion(false, encodingError ?? self.configurationError(reply?.error))
            return
          }
          let firstManualModel = self.profiles.isEmpty ? value.models.first(where:{$0.isChatVisible})?.id : nil
          self.acceptConfiguration(value)
          if cleanupIssue { self.error = appText("config_registry.new_key_saved_e834dfc59") }
          if let firstManualModel {
            self.defaultProfileID = firstManualModel
            self.profileID = firstManualModel
          }
          self.saveSettings()
          completion(true, "")
        }
      }
    }
  }
  func testProvider(
    _ provider: ProviderProfile, secret: String?, cancel: Callbacks,
    completion: @escaping (ProviderConnectionTest?, String?) -> Void
  ) {
    if let secret, secret.utf8.count > 16384 || secret.utf8.contains(where: { $0 == 0 || $0 == 10 || $0 == 13 }) {
      completion(nil, ModelCredentialError.invalid.localizedDescription)
      return
    }
    guard managingConfigurationAvailable, let h = configurationWorker ?? handle,
      let bytes = try? JSONEncoder().encode(provider),
      let raw = String(data: bytes, encoding: .utf8)
    else {
      completion(nil, appText("config_registry.configure_use_ee7fcc415"))
      return
    }
    let epoch = identityEpoch
    checkingConnection = true
    let credentialDirectory = directory
    let workQueue = configurationWorker == nil ? queue : configurationQueue
    workQueue.async {
      let token: String
      if let secret { token = secret }
      else {
        switch modelCredential(provider.applying(to: ModelProfile()), directory: credentialDirectory, allowInteraction: false) {
        case .success(let value): token = value
        case .failure(let failure):
          DispatchQueue.main.async {
            guard self.identityEpoch == epoch else { return }
            self.checkingConnection = false; completion(nil, failure.localizedDescription)
          }
          return
        }
      }
      var hooks = dc_hooks(
        user: Unmanaged.passUnretained(cancel).toOpaque(), event: nil, approve: nil,
        cancelled: { context in
          guard let context else { return 1 }
          return Unmanaged<Callbacks>.fromOpaque(context).takeUnretainedValue().isCancelled()
            ? 1 : 0
        })
      let result = self.decode(
        dc_test_connection(h.raw, raw, token, &hooks),
        as: WorkspaceReply<ProviderConnectionTest>.self)
      let registry = self.decode(
        dc_workspace_request(h.raw, "{\"op\":\"config.list\"}"),
        as: WorkspaceReply<ConfigRegistry>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        self.checkingConnection = false
        if registry?.ok == true { self.connectionTests = registry?.data?.connectionTests ?? [] }
        if result?.ok == true, let data = result?.data {
          completion(data, nil)
        } else {
          completion(
            nil,
            result?.error == "test_result_storage_error"
              ? appText("config_registry.request_closed_but_8c68630fc")
              : result?.error == "test_configuration_invalid"
                ? appText("config_registry.test_parameters_invalid_check_4a87a3104")
                : appText("config_registry.test_couldnt_start_local_records_22a457e93"))
        }
      }
    }
  }
  func configurationError(_ value: String?, diagnostic: ConfigDiagnostic? = nil) -> String {
    if let diagnostic { return configDiagnosticMessage(diagnostic) }
    switch value {
    case "configuration_active_route": return appText("config_registry.change_affects_running_9c4ad5de1")
    case "configuration_invalid": return appText("config_registry.configuration_contains_invalid_0d32d4130")
    case "configuration_turn_changed": return appText("config_registry.original_round_changed_e358a9247")
    case "configuration_model_missing": return appText("config_registry.model_configuration_8449fc5a4")
    case "configuration_model_options_unsupported": return appText("config_registry.model_contains_old_parameters_2d1cee2ee")
    case "configuration_capability_conflict": return appText("config_registry.service_window_accommodate_8df748b4b")
    case "configuration_capabilities_readonly": return appText("config_registry.service_observation_read_only_56968a9c1")
    case "configuration_advice_invalid", "configuration_advice_stale", "configuration_advice_unavailable":
      return appText("config_registry.source_price_configuration_9ab8417df")
    case "reference_price_invalid": return appText("config_registry.open_price_data_formats_cc768b23e")
    case "reference_price_route_unavailable": return appText("config_registry.model_line_e88c1686e")
    case "configuration_busy": return appText("config_registry.local_configurations_use_233c3992d")
    case "configuration_revision_conflict", "configuration_revision_or_storage_error":
      return appText("config_registry.initialise_evolution_mail_comp_ec565d2a9")
    case "configuration_unsupported_or_invalid":
      return appText("config_registry.configure_fields_do_0beb5dd8b")
    case "configuration_source_invalid": return appText("config_registry.profile_invalid_select_67a22c8ab")
    case "configuration_plan_stale_or_storage_error": return appText("config_registry.import_previews_expired_used_8cb4b2ae1")
    default: return appText("config_registry.configure_applied_ef5d8b644", "\(value ?? appText("config_registry.local_services_temporarily_una_6130ce44c"))")
    }
  }
  func previewConfiguration(_ source: String, reviewFirst: Bool = false) {
    guard !busy, !configSaving, configurationReady else {
      configImportIssue = appText("config_registry.configuration_service_4fc75069b")
      return
    }
    let request=UUID()
    configImportRequest=request
    workspaceRequest(["op": "config.preview", "source": source], as: ConfigImportPlan.self) {
      result in
      guard self.configImportRequest == request else { return }
      if result.ok, let plan = result.data {
        self.configImportIssue = ""
        if reviewFirst { self.configImportReview=plan } else { self.configImportPlan=plan }
      } else {
        self.connectionStatus = self.configurationError(result.error, diagnostic: result.diagnostic)
        self.configImportIssue = self.connectionStatus
      }
    }
  }
  func applyConfiguration(_ plan: ConfigImportPlan, completion: @escaping (String?) -> Void) {
    guard !busy, !configSaving, configurationReady else {
      completion(appText("config_registry.configuration_use_5dcf6f5ff"))
      return
    }
    configSaving = true
    workspaceRequest(
      ["op": "config.apply", "plan": plan.plan, "confirmed": true], as: ConfigRegistry.self
    ) { result in
      self.configSaving = false
      if result.ok, let value = result.data {
        self.acceptConfiguration(value)
        self.saveSettings()
        self.resetImportReview()
        self.connectionStatus = appText("config_registry.new_models_imported_7a66fe48b", "\(plan.models.count)")
        self.importedModelCount = plan.models.count
        completion(nil)
      } else {
        completion(self.configurationError(result.error))
      }
    }
  }
}
