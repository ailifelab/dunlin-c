import AppKit
import CDesktop
import SwiftUI

func fetchNativeModelInventory(profile: ModelProfile, directory: URL, secret: String?, cancellation: Callbacks) -> ProviderModelInventory? {
  if profile.authentication == "kimi-account" || profile.authentication == "chatgpt-account" {
    guard let handle = openPlanAccount(directory, kind: profile.authentication == "kimi-account" ? "kimi" : "chatgpt") else { return nil }
    cancellation.setNativeCancellation { dc_plan_account_cancel(handle) }
    defer { cancellation.setNativeCancellation(nil); dc_plan_account_close(handle) }
    guard let raw = dc_plan_account_request(handle, "{\"op\":\"models\"}") else { return nil }
    defer { dc_free(raw) }
    return try? JSONDecoder().decode(ProviderModelInventory.self, from: Data(String(cString: raw).utf8))
  }
  if profile.authentication == "deepseek-account" {
    guard let handle = openDeepSeekAccount(directory) else { return nil }
    cancellation.setNativeCancellation { dc_deepseek_account_cancel(handle) }
    defer { cancellation.setNativeCancellation(nil); dc_deepseek_account_close(handle) }
    guard let raw = dc_deepseek_account_request(handle, "{\"op\":\"models\"}") else { return nil }
    defer { dc_free(raw) }
    let result = try? JSONDecoder().decode(WorkspaceReply<[DeepSeekAccountModel]>.self, from: Data(String(cString: raw).utf8))
    let models = result?.data?.filter { $0.compatible != false }.map { model in
      ProviderModelChoice(id: model.id, name: model.name, contextLimit: model.contextLimit,
                          inputLimit: model.inputLimit, outputLimit: model.outputLimit,
                          reasoningCapabilities: model.reasoningCapabilities)
    }
    return ProviderModelInventory(ok: result?.ok == true, models: models, error: result?.error)
  }
  let token: String
  if let secret { token = secret }
  else {
    guard case .success(let saved) = modelCredential(profile, directory: directory, allowInteraction: true) else { return nil }
    token = saved
  }
  let config = ["base_url": profile.endpoint, "protocol": profile.protocolName, "desktop_auth": profile.authentication ?? "auto"]
  guard let data = try? JSONSerialization.data(withJSONObject: config), let text = String(data: data, encoding: .utf8) else { return nil }
  var hooks = dc_hooks(user: Unmanaged.passUnretained(cancellation).toOpaque(), event: nil, approve: nil, cancelled: { p in
    guard let p else { return 1 }; return Unmanaged<Callbacks>.fromOpaque(p).takeUnretainedValue().isCancelled() ? 1 : 0
  })
  guard let raw = dc_list_models(text, token, &hooks) else { return nil }
  defer { dc_free(raw) }
  return try? JSONDecoder().decode(ProviderModelInventory.self, from: Data(String(cString: raw).utf8))
}

extension ModelProfile {
  // Both inventory entry points use this projection. A bound service receipt
  // remains authoritative; catalog hints cannot overwrite its observed fields.
  mutating func applyInventoryChoice(_ choice: ProviderModelChoice) {
    guard capabilitiesRecord == nil else { return }
    if let limit = choice.contextLimit, limit > 0 {
      self.contextLimit = limit
      self.contextSource = "provider-model-inventory"
    }
    if let limit = choice.inputLimit, limit > 0 {
      self.inputLimit = limit
      if self.contextSource == nil { self.contextSource = "provider-model-inventory" }
    }
    if let output = choice.outputLimit {
      self.advertisedOutputLimit = output
      self.maxOutput = min(self.maxOutput, output)
    }
    if let caps = choice.reasoningCapabilities {
      self.reasoningCapabilities = caps
      if !availableEfforts.contains(selectedThinkingControl) { reasoningEffort = nil }
    }
    if let toggle = choice.thinkingToggleSupported { thinkingToggleSupported = toggle }
    if let inputs = choice.inputModalities { inputModalities = inputs }
    if let limit = contextLimit, limit > (contextReserve ?? 512) {
      maxOutput = min(maxOutput, limit - (contextReserve ?? 512))
    }
    maxOutput = min(maxOutput, effectiveOutputLimit)
  }
}

struct ModelInventoryField: View {
  @EnvironmentObject var store: WorkspaceStore
  @Binding var profile: ModelProfile
  let secret: String?
  @State private var choices: [ProviderModelChoice] = []
  @State private var loading = false
  @State private var issue = ""
  @State private var generation = UUID()
  @State private var cancellation: Callbacks?
  private var route: String { [profile.providerID ?? "", profile.endpoint, profile.protocolName, profile.authentication ?? "auto", profile.credentialID ?? "", String(profile.credentialRevision ?? 0)].joined(separator: "\n") }
  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
    HStack {
      Picker("从服务商加载模型", selection: Binding(get: { profile.model }, set: choose)) {
        Text("选择模型…").tag("")
        ForEach(choices) { Text($0.name + " · " + $0.id).tag($0.id) }
        if !profile.model.isEmpty && !choices.contains(where: { $0.id == profile.model }) { Text(profile.model + "（当前/手动）").tag(profile.model) }
      }.accessibilityIdentifier("model.inventory")
      if loading { ProgressView().controlSize(.small); Button("取消加载") { cancellation?.cancel() } }
      else { Button("加载模型列表", action: load).accessibilityIdentifier("model.inventory.refresh") }
    }
    if !issue.isEmpty { Text(issue).font(.caption).foregroundStyle(.secondary) }
    }
    .task(id: route) { choices = []; cancellation?.cancel(); generation = UUID(); loading = false; issue = "点击加载模型列表时才会读取连接凭据。" }
    .onDisappear { cancellation?.cancel(); generation = UUID() }
  }
  private func choose(_ id: String) {
    guard let choice = choices.first(where: { $0.id == id }) else { return }
    var next = profile
    if next.model != id {
      next.model = id
      next.resetConnectionCapabilities()
    }
    next.applyInventoryChoice(choice)
    profile = next
  }
  private func load() {
    guard !loading, !profile.endpoint.isEmpty, !store.busy else { return }
    loading = true; issue = ""
    let stamp = UUID(); generation = stamp; let epoch = store.identityEpoch
    let captured = profile; let directory = store.directory; let savedSecret = secret
    let callback = Callbacks(); cancellation = callback
    DispatchQueue.global(qos: .utility).async {
      let answer = fetchNativeModelInventory(profile: captured, directory: directory, secret: savedSecret, cancellation: callback)
      DispatchQueue.main.async {
        guard generation == stamp, store.identityEpoch == epoch else { return }
        loading = false; cancellation = nil
        if answer?.ok == true { choices = answer?.models ?? []; issue = choices.isEmpty ? "服务商未返回模型，可以手动填写模型 ID。" : "已加载 \(choices.count) 个模型，也可手动填写。" }
        else { issue = callback.isCancelled() ? "已取消加载。" : "无法读取模型列表，请检查连接或凭据后重试；仍可手动填写模型 ID。" }
      }
    }
  }
}
