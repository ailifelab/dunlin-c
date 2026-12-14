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
  var name = "新服务商"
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
    case "passed": return "测试通过 · 已收到模型文本回复\(http)"
    case "cancelled": return "测试已取消\(http)"
    case "interrupted": return "上次测试中断，请重新发送测试请求。"
    case "running": return "测试尚未结算。"
    default:
      let reason: String
      switch error {
      case "test_http_error": reason = "服务返回错误，请检查地址、认证与模型 ID。"
      case "test_rate_limit": reason = "服务正在限流，请稍后重试。"
      case "test_timeout": reason = "等待模型回复已满 2 分钟。模型列表可访问并不代表推理已就绪，请检查模型加载状态后重试。"
      case "test_protocol_error": reason = "返回格式与所选协议不一致。"
      case "test_transport_error": reason = "连接失败，请检查服务与网络。"
      case "test_output_token_limit": reason = "服务已响应，但测试的输出 token 预算耗尽，尚未确认完整文本回复。"
      case "test_response_limit": reason = "返回内容超过测试上限。"
      case "test_no_text": reason = "模型未返回可显示的文本。"
      case "test_unexpected_tool_call": reason = "模型返回工具调用；测试没有执行它。"
      default: reason = "模型测试未通过，请核对连接与模型 ID。"
      }
      return reason + http
    }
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
      completion(false, "配置暂不可用，请稍后重试。")
      return
    }
    let epoch = identityEpoch
    let revision = configRevision
    let removed = profiles.filter { provider != nil ? $0.providerID == provider?.id : $0.id == model?.id }
    let removedIDs = Set(removed.map(\.id))
    guard !removedIDs.contains(where: modelInUse) else {
      completion(false, "此配置关联正在运行或待恢复的回合，暂时无法删除。")
      return
    }
    let alert = NSAlert()
    alert.messageText = provider.map { "删除服务商“" + $0.name + "”？" }
      ?? ("删除模型“" + (model?.name ?? "") + "”？")
    alert.informativeText = (provider == nil ? "" : "同时删除 \(removed.count) 个关联模型配置。\n")
      + removed.map(\.name).joined(separator: "、") + "\n已有聊天保留，使用已删除模型的聊天需要重新选择模型。"
    alert.addButton(withTitle: "删除")
    alert.addButton(withTitle: "取消")
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    guard alert.runModal() == .alertFirstButtonReturn else { return }
    guard epoch == identityEpoch, revision == configRevision else {
      completion(false, "配置或身份已变化，请重新确认删除。")
      return
    }
    guard !removedIDs.contains(where: modelInUse) else {
      completion(false, "此配置关联正在运行或待恢复的回合，暂时无法删除。")
      return
    }
    let remainingModels = profiles.filter { !removedIDs.contains($0.id) }
    let remainingProviders = providers.filter { $0.id != provider?.id }
    guard let worker = configurationWorker ?? handle, let principal = currentIdentity?.id else {
      completion(false, "身份配置尚未就绪。")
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
          case .some(false): return !deleteProviderCredential(reference)
          case .none: return true
          }
        }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else { return }
          self.configSaving = false
          completion(true, failed.isEmpty ? "" : "配置已删除，钥匙串中仍有凭据未能清理，请在钥匙串访问中核对。")
        }
      }
    }
  }
  func applyModelCapabilities(
    _ id: String, contextLimit: Int, inputLimit: Int?, outputLimit: Int, source: String,
    completion: @escaping (Bool, String) -> Void
  ) {
    guard configurationReady, !busy, !configSaving, !checkingConnection else {
      completion(false, "配置正在使用，请稍后重试。")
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
    _ provider: ProviderProfile, reportCommittedOnOwnerChange: Bool = false,
    completion: @escaping (Bool, String) -> Void
  ) {
    var providers = self.providers
    if let index = providers.firstIndex(where: { $0.id == provider.id }) { providers[index] = provider }
    else { providers.append(provider) }
    let models = profiles.map { $0.providerID == provider.id ? provider.applying(to: $0) : $0 }
    saveConfiguration(
      models: models, providers: providers, reportCommittedOnOwnerChange: reportCommittedOnOwnerChange,
      completion: completion)
  }
  func saveConfiguration(
    models: [ModelProfile], providers: [ProviderProfile], reportCommittedOnOwnerChange: Bool = false,
    contextAdviceApplication: ContextAdviceApplication? = nil,
    completion: @escaping (Bool, String) -> Void
  ) {
    guard managingConfigurationAvailable, !configurationWaitingForAdmission,
      let h = configurationWorker ?? handle
    else {
      completion(false, "配置正在使用或尚未就绪，请稍后重试。")
      return
    }
    guard runningModelIDs.allSatisfy({ id in
      let before = profiles.first { $0.id == id }
      return models.contains { $0.id == id && $0.providerID == before?.providerID }
    }) else {
      completion(false, configurationError("configuration_active_route"))
      return
    }
    do {
      let m = try JSONSerialization.jsonObject(with: JSONEncoder().encode(models))
      let p = try JSONSerialization.jsonObject(with: JSONEncoder().encode(providers))
      var payload: [String: Any] = [
        "op": "config.save", "revision": configRevision, "models": m, "providers": p,
      ]
      if let contextAdviceApplication {
        payload["contextAdviceApplication"] = try JSONSerialization.jsonObject(
          with: JSONEncoder().encode(contextAdviceApplication))
      }
      let bytes = try JSONSerialization.data(withJSONObject: payload, options: .sortedKeys)
      guard let raw = String(data: bytes, encoding: .utf8) else {
        completion(false, "配置编码失败。")
        return
      }
      configSaving = true
      let epoch = identityEpoch
      let principal = currentIdentity?.id
      let workQueue = configurationWorker == nil ? queue : configurationQueue
      workQueue.async {
        let reply: WorkspaceReply<ConfigRegistry>?
        if let principal, let error = dc_identity_access_error(h.raw, principal) {
          reply = WorkspaceReply(ok: false, error: String(cString: error), data: nil)
        } else {
          reply = self.decode(dc_workspace_request(h.raw, raw), as: WorkspaceReply<ConfigRegistry>.self)
        }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch else {
            // A successful reply already refers to a durable commit in the old identity.
            completion(reportCommittedOnOwnerChange && reply?.ok == true,
                       "身份已变化，配置未应用到当前身份。")
            return
          }
          self.configSaving = false
          guard reply?.ok == true, let value = reply?.data else {
            completion(false, self.configurationError(reply?.error))
            return
          }
          let firstManualModel = self.profiles.isEmpty ? value.models.first(where:{$0.isChatVisible})?.id : nil
          self.acceptConfiguration(value)
          if let firstManualModel {
            self.defaultProfileID = firstManualModel
            self.profileID = firstManualModel
          }
          self.saveSettings()
          completion(true, "")
        }
      }
    } catch { completion(false, error.localizedDescription) }
  }
  func testProvider(
    _ provider: ProviderProfile, secret: String?, cancel: Callbacks,
    completion: @escaping (ProviderConnectionTest?, String?) -> Void
  ) {
    guard managingConfigurationAvailable, let h = configurationWorker ?? handle,
      (secret ?? "").utf8.count <= 16384, !(secret ?? "").contains("\r"), !(secret ?? "").contains("\n"),
      !(secret ?? "").utf8.contains(0),
      let bytes = try? JSONEncoder().encode(provider),
      let raw = String(data: bytes, encoding: .utf8)
    else {
      completion(nil, "配置正在使用或测试参数无效，请稍后重试。")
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
        switch modelCredential(provider.applying(to: ModelProfile()), directory: credentialDirectory, allowInteraction: true) {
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
              ? "请求已经结束，但测试结果未能保存。请重新测试。"
              : result?.error == "test_configuration_invalid"
                ? "测试参数无效，请检查服务地址、协议和模型 ID。"
                : "测试未能开始或本地记录不可用，请稍后重试。")
        }
      }
    }
  }
  func configurationError(_ value: String?, diagnostic: ConfigDiagnostic? = nil) -> String {
    if let diagnostic { return configDiagnosticMessage(diagnostic) }
    switch value {
    case "configuration_active_route": return "这项更改会影响正在运行或待恢复的回合。请先结束相关回合，再删除配置或修改关联服务商。"
    case "configuration_invalid": return "配置包含无效或不支持的模型参数，请核对协议、能力与预算。"
    case "configuration_turn_changed": return "原回合已变化。请刷新聊天后再继续。"
    case "configuration_model_missing": return "模型配置已移除，请重新选择模型。"
    case "configuration_model_options_unsupported": return "这个模型含有与协议不兼容的旧参数，请在模型设置中修复后保存。"
    case "configuration_capability_conflict": return "服务窗口无法容纳当前协议余量，请核对部署能力与预留后重新检查。"
    case "configuration_capabilities_readonly": return "服务观察是只读记录。请重新检查服务；手动限制请填写部署能力，不能改写服务报告。"
    case "configuration_advice_invalid", "configuration_advice_stale", "configuration_advice_unavailable":
      return "费用建议的来源、价格或配置快照已失效，尚未保存。请刷新草稿与公开价格，核对后重新应用建议。"
    case "reference_price_invalid": return "公开价格数据格式或精度不受支持，未更新价格。"
    case "reference_price_route_unavailable": return "当前模型线路尚未建立这份公开价格的适用关系，未更新价格。"
    case "configuration_busy": return "本地配置正在使用，公开价格未更新，请稍后刷新。"
    case "configuration_revision_conflict", "configuration_revision_or_storage_error":
      return "配置版本已变化或保存失败，请关闭后重新打开此页面。"
    case "configuration_unsupported_or_invalid":
      return "配置含不支持或无效的字段。仅支持静态 JSON／YAML；动态标签、脚本和 includes 不会执行。"
    case "configuration_source_invalid": return "配置文件无效，请选择有效的 UTF-8 静态 JSON／YAML。"
    case "configuration_plan_stale_or_storage_error": return "导入预览已过期、已使用或当前配置发生变化，请重新选择文件预览。"
    default: return "配置未应用：\(value ?? "本地服务暂时不可用")"
    }
  }
  func previewConfiguration(_ source: String, reviewFirst: Bool = false) {
    guard !busy, !configSaving, configurationReady else {
      configImportIssue = "配置服务尚未就绪。"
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
      completion("配置正在使用，请稍后重试。")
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
        self.connectionStatus = "已导入 \(plan.models.count) 个新模型；凭据需单独填写，连接尚未测试。"
        completion(nil)
      } else {
        completion(self.configurationError(result.error))
      }
    }
  }
}
