import SwiftUI

// A patch contains only explicitly selected fields. Connection, credentials,
// visibility, history and unselected model parameters are never copied from peers.
struct ModelParameterPatch {
  var maxOutput: Int?
  var contextBudget: Int?
  var reasoningEffort: String?
  func applying(to model: ModelProfile) throws -> ModelProfile {
    var next = model
    if let value = maxOutput {
      next.maxOutput = value
      guard next.hasValidOutputLimit else { throw PatchError.invalid(model.name + "：最大输出超出模型或协议允许的范围。") }
    }
    if let value = contextBudget {
      guard let range = next.editorContextRange(choice: value), Int(range.selected) == value else {
        throw PatchError.invalid(model.name + "：预算不在有效范围内，或上下文上限尚未确认。")
      }
      next.contextBudget = value
    }
    if let effort = reasoningEffort {
      guard next.availableEfforts.contains(effort) else { throw PatchError.invalid(model.name + "：不支持所选思考强度。") }
      next.setThinkingControl(effort)
    }
    if next.hasContextBudgetConflict || (next.contextBudget != nil && next.contextRange == nil) {
      throw PatchError.invalid(model.name + "：输出和预算组合无效。")
    }
    return next
  }
  enum PatchError: LocalizedError {
    case invalid(String)
    var errorDescription: String? { if case .invalid(let message) = self { return message }; return nil }
  }
}

struct ProviderConfigurationView: View {
  @EnvironmentObject var store: WorkspaceStore
  let edit: (ModelProfile, String) -> Void
  @State private var deletionIssue = ""
  @State private var providerID = ""
  private struct BatchSelection: Identifiable { let id = UUID(); let provider: ProviderProfile; let models: Set<String> }
  @State private var batch: BatchSelection?
  private var provider: ProviderProfile? { store.providers.first { $0.id == providerID } }
  private var models: [ModelProfile] { store.profiles.filter { providerID == "legacy" ? ($0.providerID ?? "").isEmpty : $0.providerID == providerID } }
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      HStack {
        Text("已配置模型").font(.headline)
        Spacer()
        Button("添加或编辑服务商…") { store.settingsSection = "服务商" }
      }
      ForEach(store.profiles) { model in
        HStack(spacing: 16) {
          VStack(alignment: .leading, spacing: 5) {
            Text(model.name).fontWeight(.medium)
            Text(model.model).font(.caption).foregroundStyle(.secondary)
            Text(store.providers.first(where: { $0.id == model.providerID })?.name ?? "独立连接")
              .font(.caption).foregroundStyle(.secondary)
            Text(model.isChatVisible ? "聊天可见" : "聊天隐藏").font(.caption)
          }
          Spacer()
          Text(model.contextRange.map { "上下文预算 \($0.selected)" } ?? "上下文待配置").font(.caption)
          if let inputLimit = model.knownInputLimit { Text("输入上限 \(inputLimit)").font(.caption) }
          Button("编辑") { edit(model, "connection") }
            .accessibilityIdentifier("model.list.edit." + model.id)
          Button("删除…", role: .destructive) {
            store.deleteConfiguration(model: model) { _, message in deletionIssue = message }
          }.disabled(store.modelInUse(model.id)).accessibilityIdentifier("model.list.delete." + model.id)
        }.padding(14).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      }
      if store.profiles.isEmpty { Text("尚未配置模型，请选择服务商添加。").foregroundStyle(.secondary) }
      if !deletionIssue.isEmpty { Text(deletionIssue).foregroundStyle(.orange) }
      Divider()
      Text("从服务商添加模型").font(.headline)
      Picker("服务商连接", selection: $providerID) {
        Text("请选择服务商").tag("")
        ForEach(store.providers) { Text($0.name).tag($0.id) }
        if store.profiles.contains(where: { ($0.providerID ?? "").isEmpty }) { Text("独立连接（旧配置）").tag("legacy") }
      }.accessibilityIdentifier("configuration.provider")
      if let provider {
        VStack(alignment: .leading, spacing: 5) {
          Text(provider.endpoint).textSelection(.enabled)
          Text(provider.authentication == "deepseek-account" ? "DeepSeek / DSH 账号接入 · DeepSeek Messages 兼容格式，非 Anthropic 服务" : "协议：" + provider.protocolName)
            .font(.caption).foregroundStyle(.secondary)
        }
        ProviderModelSelection(provider: provider, edit: edit, batch: { batch = BatchSelection(provider: provider, models: $0) }).id(provider.id)
        Button("在此服务商下手动添加模型…") {
          var model = provider.applying(to: ModelProfile()); model.name = "新模型"; model.model = ""
          edit(model, "connection")
        }.accessibilityIdentifier("configuration.manual-model")
      }
      HStack {
        Text("新聊天默认模型")
        Picker("新聊天默认模型", selection: $store.defaultProfileID) {
          Text("尚未选择").tag(""); ForEach(store.profiles.filter(\.isChatVisible)) { Text($0.name).tag($0.id) }
        }.labelsHidden()
      }
      Text("批量设置仅修改本服务商下选中的模型；未勾选的字段、连接与凭据保持原值。运行中的回合不会切换配置。")
        .font(.caption).foregroundStyle(.secondary)
    }
    .onAppear { providerID = store.profiles.first(where: { $0.id == store.profileID })?.providerID ?? store.providers.first?.id ?? (store.profiles.isEmpty ? "" : "legacy") }
    .onChange(of: store.defaultProfileID) { _, _ in store.saveSettings() }
    .sheet(item: $batch) { selection in ModelBatchEditor(provider: selection.provider, selected: selection.models) }
  }
}

struct ModelBatchEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let provider: ProviderProfile
  let selected: Set<String>
  @State private var outputEnabled = false
  @State private var budgetEnabled = false
  @State private var effortEnabled = false
  @State private var output = 4096
  @State private var budget = 32768
  @State private var effort = "default"
  @State private var issue = ""
  private var targets: [ModelProfile] { store.profiles.filter { $0.providerID == provider.id && selected.contains($0.id) } }
  private var patch: ModelParameterPatch { ModelParameterPatch(maxOutput: outputEnabled ? output : nil, contextBudget: budgetEnabled ? budget : nil, reasoningEffort: effortEnabled ? effort : nil) }
  private var commonEfforts: [String] {
    let candidates = targets.first?.availableEfforts ?? ["default"]
    return candidates.filter { effort in targets.allSatisfy { $0.availableEfforts.contains(effort) } }
  }
  private var invalid: String? {
    for model in targets { do { _ = try patch.applying(to: model) } catch { return error.localizedDescription } }
    return nil
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text("批量设置 · " + provider.name).font(.title2)
      Text("仅应用到 \(targets.count) 个已选模型。未勾选的参数保持各模型原值。")
      Toggle("修改最大输出 tokens", isOn: $outputEnabled)
      if outputEnabled { TextField("最大输出", value: $output, format: .number).accessibilityIdentifier("batch.max-output") }
      Toggle("修改上下文预算 tokens", isOn: $budgetEnabled)
      if budgetEnabled { TextField("上下文预算", value: $budget, format: .number).accessibilityIdentifier("batch.context-budget") }
      Toggle("修改思考强度", isOn: $effortEnabled)
      if effortEnabled { Picker("思考强度", selection: $effort) { ForEach(commonEfforts, id: \.self) { Text(effortLabel($0)).tag($0) } } }
      ForEach(targets) { model in Text(model.name).font(.caption) }
      if let invalid { Text(invalid).foregroundStyle(.orange) }
      if !issue.isEmpty { Text(issue).foregroundStyle(.orange) }
      HStack {
        SheetDismissButton("取消", dismiss: dismiss); Spacer()
        Button("保存所选模型") {
          do {
            let models = try store.profiles.map { model in model.providerID == provider.id && selected.contains(model.id) ? try patch.applying(to: model) : model }
            store.saveConfiguration(models: models, providers: store.providers) { ok, message in if ok { dismiss() } else { issue = message } }
          } catch { issue = error.localizedDescription }
        }.disabled(targets.count != selected.count || targets.isEmpty || invalid != nil || !(outputEnabled || budgetEnabled || effortEnabled) || !store.managingConfigurationAvailable || store.configurationWaitingForAdmission)
          .accessibilityIdentifier("batch.save")
      }
    }.padding(24).frame(width: 540)
  }
}
