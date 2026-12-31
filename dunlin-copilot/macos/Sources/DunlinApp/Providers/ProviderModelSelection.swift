import AppKit
import CDesktop
import SwiftUI

struct ProviderModelChoice: Decodable, Identifiable, Hashable, Sendable {
  let id: String
  let name: String
  var contextLimit: Int?
  var inputLimit: Int?
  var outputLimit: Int?
  var reasoningCapabilities: [String]?
  var thinkingToggleSupported: Bool?
  var inputModalities: [String]?
}
struct ProviderModelInventory: Decodable, Sendable {
  let ok: Bool
  let models: [ProviderModelChoice]?
  let error: String?
  var httpStatus: Int?

  var uniqueModels: [ProviderModelChoice] {
    var seen = Set<String>()
    return (models ?? []).filter { !$0.id.isEmpty && seen.insert($0.id).inserted }
  }
  func failureMessage(authentication: String?) -> String {
    switch error {
    case "account_selection_changed": return appText("provider_model_selection.account_number_does_55ad63dfa")
    case "plan_renewal_required": return appText("provider_model_selection.package_authorization_needs_d9e6bed93")
    case "plan_refresh_failed": return appText("provider_model_selection.meal_extension_failed_check_b6f719f21")
    case "plan_account_busy": return appText("plan_account.additional_requests_being_proc_b914cc182")
    case "plan_storage_unavailable", "account_storage_unavailable": return appText("provider_model_selection.could_read_account_b9b2a77e3")
    case "plan_not_enabled": return appText("provider_model_selection.account_number_f6fcb387b")
    case "plan_models_unavailable": return appText("provider_model_selection.unable_69e2f3c16")
    case "account_models_response_invalid": return appText("provider_model_selection.couldnt_recognize_accounts_model_catalo_c0b86e768")
    case "account_models_cancelled": return appText("provider_model_selection.account_catalog_check_canceled_f95e8242d")
    default: return ModelConnectionFeedback.inventory(
      httpStatus: httpStatus, error: error, authentication: authentication)
    }
  }
}
struct ChatModelGroup: Identifiable {
  let id: String
  let name: String
  var models: [ModelProfile]
}
extension ModelProfile {
  var selectedThinkingControl: String {
    if let effort = reasoningEffort, effort != "default" { return effort }
    if thinkingToggleSupported == true && protocolName == "chat", let enabled = enableThinking { return enabled ? "thinking-on":"thinking-off" }
    return "default"
  }
  mutating func setThinkingControl(_ value: String) {
    if value == "thinking-on" || value == "thinking-off" {
      reasoningEffort = nil; enableThinking = value == "thinking-on"
    } else {
      reasoningEffort = value == "default" ? nil : value
      if thinkingToggleSupported == true && protocolName == "chat" { enableThinking = value == "default" ? nil : true }
    }
  }
  // 名称仅用于展示与存储，能否发送由 C 注册表和协议插件共同判定。
  static let effortNames = ["none", "minimal", "low", "medium", "high", "xhigh", "max", "ultra"]
  private func permittedEfforts(_ capabilities: [String]) -> [String] {
    let mask = capabilities.reduce(UInt32(0)) { $0 | dunlin_reasoning_capability($1) }
    return Self.effortNames.filter { dc_model_effort_available(protocolName, $0, mask) != 0 }
  }
  var declarableEfforts: [String] { permittedEfforts(Self.effortNames) }
  var availableEfforts: [String] {
    var result = ["default"]
    if thinkingToggleSupported == true && protocolName == "chat" { result += ["thinking-on","thinking-off"] }
    return result + permittedEfforts(reasoningCapabilities ?? [])
  }
  mutating func declareEfforts(_ names: [String], enabled: Bool) {
    var values = Set(reasoningCapabilities ?? [])
    // 旧目录用一个 levels 表示三档，按档编辑时保留未修改的两档。
    if values.remove("levels") != nil { values.formUnion(["low", "medium", "high"]) }
    if enabled { values.formUnion(names.filter(declarableEfforts.contains)) }
    else { values.subtract(names) }
    reasoningCapabilities = values.isEmpty ? nil : Self.effortNames.filter(values.contains)
    if !availableEfforts.contains(selectedThinkingControl) { setThinkingControl("default") }
  }
}
func effortLabel(_ value: String) -> String {
  ["default":appText("common.default"),"thinking-on":appText("provider_model_selection.start_thinking_12936984d"),"thinking-off":appText("provider_model_selection.close_thinking_92618f81a"),"none":appText("common.close"),"low":appText("provider_model_selection.text_aa9e366f6"),"medium":appText("provider_model_selection.text_a567bdaa1"),"high":appText("provider_model_selection.text_b1c27820f"),"xhigh":appText("provider_model_selection.very_high_392d0dceb"),"max":appText("provider_model_selection.max_9730c15f3"),"minimal":appText("provider_model_selection.min_d80c21a20"),"ultra":appText("provider_model_selection.super_tall_8696c49ac")][value] ?? appText("common.default")
}
extension WorkspaceStore {
  var chatModelGroups: [ChatModelGroup] {
    // 索引只用于查找。重复服务商仍取第一条，组和组内模型按可见模型首次出现的顺序追加。
    var owners = [String: (key: String, name: String)](minimumCapacity: providers.count)
    for provider in providers {
      let id = provider.id
      if owners[id] == nil { owners[id] = ("provider:" + id, provider.name) }
    }
    var positions = [String: Int](minimumCapacity: owners.count)
    var groups: [ChatModelGroup] = []
    for model in profiles where model.isChatVisible {
      let owner = model.providerID.flatMap { owners[$0] }
      let key = owner?.key ?? "connection:" + model.protocolName + ":" + model.endpoint
      if let index = positions[key] {
        groups[index].models.append(model)
      } else {
        positions[key] = groups.count
        groups.append(ChatModelGroup(id: key, name: owner?.name ?? model.endpoint, models: [model]))
      }
    }
    return groups
  }
  func chooseChatModel(_ model: ModelProfile, effort: String) {
    guard model.isChatVisible, model.availableEfforts.contains(effort) else { return }
    if model.selectedThinkingControl == effort { previewModelSwitch(to:model.id); return }
    if selected != nil, selectedChat?.model != model.id {
      previewModelSwitch(to: model.id, thinkingControl: effort)
      return
    }
    var models = profiles
    guard let i = models.firstIndex(where:{$0.id == model.id}) else { return }
    models[i].setThinkingControl(effort)
    let epoch = identityEpoch, chat = selected, originalProfile = profileID, target = model.id
    saveConfiguration(models: models, providers: providers) { ok, message in
      // 保存期间允许切换聊天。强度已随模型配置保存，不能把旧操作带到新的聊天或身份。
      guard self.identityEpoch == epoch, self.selected == chat, self.profileID == originalProfile,
        chat == nil || self.selectedChat?.model == target else { return }
      guard ok else { self.error = message; return }
      // 已有聊天换模型走上方预览。只有未选中聊天时才需要在保存后应用新的选择。
      if chat == nil && originalProfile != target { self.previewModelSwitch(to: target) }
    }
  }
  func saveProviderModels(_ provider: ProviderProfile, choices: [ProviderModelChoice],
                          selected: Set<SettingsModelCatalog.ModelKey>, completion:@escaping (Bool,String)->Void) {
    var models = profiles
    var known = Set<String>()
    // 已有模型只从相同连接的目录补齐缺失预算，保留用户参数和凭据引用。
    for i in models.indices where models[i].providerID == provider.id {
      known.insert(models[i].model)
      let visible = selected.contains(.init(model: models[i].model, profileID: models[i].id))
      if visible, SettingsValidation.belongs(models[i], to: provider),
        let choice = choices.first(where: { $0.id == models[i].model }) {
        models[i].fillMissingContext(choice)
      }
      if models[i].isChatVisible != visible { models[i].chatVisible = visible }
    }
    for choice in choices where selected.contains(.init(model: choice.id)) && known.insert(choice.id).inserted {
      var model = provider.applying(to:ModelProfile())
      model.name = choice.name; model.model = choice.id; model.chatVisible = true
      model.applyInventoryChoice(choice)
      models.append(model)
    }
    var chosenProvider=provider
    if chosenProvider.testModel == nil {
      let wireIDs = Set(selected.map(\.model))
      chosenProvider.testModel = choices.first(where: { wireIDs.contains($0.id) })?.id
    }
    var nextProviders = providers
    if let i = nextProviders.firstIndex(where:{$0.id == provider.id}) { nextProviders[i] = chosenProvider } else { nextProviders.append(chosenProvider) }
    // 首次配置和隐藏旧默认模型由注册表统一处理，保留用户的“不指定默认模型”。
    saveConfiguration(models: models, providers: nextProviders, completion: completion)
  }
}
struct ProviderModelSelection: View {
  @EnvironmentObject var store: WorkspaceStore
  @EnvironmentObject var catalog: SettingsModelCatalog
  let provider: ProviderProfile
  let edit: (ModelProfile, String) -> Void
  let batch: (Set<String>) -> Void
  let add: () -> Void
  let onSaved: (ProviderProfile) -> Void
  @State private var request: SettingsModelCatalog.Request?
  @State private var issue = ""
  @State private var search = ""
  @State private var page = 0
  @State private var cancellation: Callbacks?
  private var key: SettingsModelCatalog.Key { .init(provider, epoch: store.identityEpoch) }
  private var choices: [ProviderModelChoice] { catalog.choices(key) }
  private var loading: Bool { catalog.loading(key) }
  private var existing: [ModelProfile] { store.profiles.filter { $0.providerID == provider.id } }
  private var selectedKeys: Set<SettingsModelCatalog.ModelKey> { catalog.selection(key, models: existing) }
  private var rows: [SettingsModelCatalog.Row] {
    let models = existing
    let byModel = Dictionary(grouping: models, by: \.model)
    var result: [SettingsModelCatalog.Row] = []
    var listed = Set<String>()
    // 目录中的同名远端项仅展开一次，每份本地参数独立呈现。目录外的配置仍可查找、编辑。
    for choice in choices where listed.insert(choice.id).inserted {
      if let group = byModel[choice.id] {
        for model in group {
          result.append(.init(id: choice.id, name: model.name, profile: model, duplicate: group.count > 1))
        }
      } else {
        result.append(.init(id: choice.id, name: choice.name, profile: nil, duplicate: false))
      }
    }
    for model in models where !listed.contains(model.model) {
      result.append(.init(id: model.model, name: model.name, profile: model, duplicate: (byModel[model.model]?.count ?? 0) > 1))
    }
    let query = search.trimmingCharacters(in: .whitespacesAndNewlines)
    return result.filter { query.isEmpty || $0.name.localizedCaseInsensitiveContains(query) || $0.id.localizedCaseInsensitiveContains(query) }
  }
  var body: some View {
    let filtered = ModelListPage(rows, page: page)
    let models = existing
    let selected = catalog.selection(key, models: models)
    let selectedProfiles = Set(selected.compactMap(\.profileID))
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Text(appText("provider_model_selection.chat_visible_selected_3f67005ff", "\(selected.count)")).font(.headline)
        Spacer()
        if loading {
          ProgressView().controlSize(.small)
          if let cancellation { Button(appText("model_inventory_field.unload_474023809")) { cancellation.cancel() } }
          else { Text(appText("model_inventory_field.checking_directory_f95dfb072")).font(.caption).foregroundStyle(.secondary) }
        } else {
          Button(appText("model_inventory_field.refresh_model_list_1c8218d8e"), action: load).accessibilityIdentifier("provider.models.refresh." + provider.id)
            .disabled(!store.managingConfigurationAvailable)
            .help(provider.authentication == "kimi-account" || provider.authentication == "chatgpt-account"
              ? appText("provider_model_selection.read_directories_using_cc1839026")
              : appText("provider_model_selection.reconnect_service_providers_ge_077233ee4"))
        }
      }
      HStack {
        ModelListSearch(prompt: appText("provider_model_selection.search_model_name_7ed5307e8"), query: $search, label: "provider.models")
        ModelPageControls(rows: filtered, page: $page, label: "provider.models")
      }
      if filtered.items.isEmpty && !loading {
        Text(!search.isEmpty ? appText("provider_model_selection.there_matching_model_change_ad65dfbb9") : appText("provider_model_selection.refreshs_list_see_8094e15ce"))
          .foregroundStyle(.secondary)
      }
      ForEach(filtered.items, id: \.key) { row in
        HStack {
          Toggle(isOn: Binding(get: { selected.contains(row.key) }, set: { enabled in
            var next = selectedKeys
            if enabled { next.insert(row.key) } else { next.remove(row.key) }
            catalog.setSelection(next, for: key, models: existing)
            issue = ""
          })) {
            VStack(alignment: .leading, spacing: 3) {
              Text(row.name).lineLimit(1)
              if row.name != row.id { Text(row.id).font(.caption).foregroundStyle(.secondary).lineLimit(1) }
              if row.duplicate, let profile = row.profile {
                Text(appText("provider_model_selection.configure_id_8ff43ba83") + profile.id).font(.caption).foregroundStyle(.secondary).lineLimit(1)
              }
            }
          }.toggleStyle(.checkbox)
            .accessibilityIdentifier(row.duplicate ? "provider.profile." + (row.profile?.id ?? "") : "provider.model." + row.id)
            .disabled(store.configSaving)
            .help(appText("provider_model_selection.after_saving_selection_a27f00270"))
          Spacer()
          if let model = row.profile {
            Button(appText("provider_model_selection.parameters_1f67f37d2")) { edit(model, "budget") }.accessibilityIdentifier("model.edit." + model.id)
              .accessibilityLabel(appText("model.edit_limits", model.name))
              .help(appText("provider_model_selection.ability_budget_c05f7e21c"))
          } else { Text(appText("provider_model_selection.saved_set_parameters_45643cd7d")).font(.caption).foregroundStyle(.secondary) }
        }
      }
      if case .failed(let message) = catalog.state(key) {
        Text(message).font(.caption).foregroundStyle(.orange)
      } else if !choices.isEmpty {
        Text(appText("provider_model_selection.models_loaded_checking_fcd9ce5cd", "\(choices.count)"))
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("provider.models.loaded")
      } else if !loading {
        Text(appText("provider_model_selection.read_certificate_connect_e9790df4d")).font(.caption).foregroundStyle(.secondary)
      }
      if !issue.isEmpty { Text(issue).font(.caption).foregroundStyle(.secondary) }
      if catalog.hasEdits(key) {
        HStack {
          Text(appText("provider_model_selection.tick_saved_toggle_f22c27afc")).font(.caption)
          Button(appText("provider_model_selection.revert_selection_513ef99a3")) { catalog.resetSelection(key); issue = "" }
            .disabled(store.configSaving)
            .help(appText("provider_model_selection.only_cancel_unsaved_tick_8e500c22a"))
            .accessibilityIdentifier("provider.models.reset." + provider.id)
        }
      }
      Text(appText("provider_model_selection.save_selection_applies_all_e72e270f8"))
        .font(.caption).foregroundStyle(.secondary)
      HStack {
        Button(appText("provider_model_selection.manually_add_models_1686f4c6f"), action: add).help(appText("provider_model_selection.open_stand_alone_form_b7de25750"))
        Spacer()
        Button(appText("provider_model_selection.batch_settings_checked_model_38c9254db")) {
          batch(selectedProfiles)
        }.disabled(loading || selected.isEmpty || selectedProfiles.count != selected.count)
          .help(appText("provider_model_selection.modify_saved_ticked_model_f17688c91"))
          .accessibilityIdentifier("configuration.batch")
        Button(appText("provider_model_selection.save_selection_36e0911f0")) { save() }
          .disabled(loading || !store.managingConfigurationAvailable || store.configurationWaitingForAdmission
            || (choices.isEmpty && models.isEmpty))
          .accessibilityIdentifier("provider.models.save." + provider.id)
          .help(appText("provider_model_selection.saves_checkout_results_73ece28cd"))
      }
    }.onAppear { if catalog.readyID(key) != nil { reconcileSelection() } }
    .onChange(of: catalog.readyID(key)) { _, id in
      if let id, id == catalog.readyID(key) { reconcileSelection() }
    }
    .onChange(of: search) { _, _ in page = 0 }
    .onChange(of: filtered.page) { _, valid in page = valid }
    .onDisappear {
      cancellation?.cancel()
      if let request { catalog.cancel(request) }
      request = nil
      cancellation = nil
    }
  }
  // 页头重试与列表刷新共用成功回执。失败或取消时目录暂时为空，不能据此删除草稿。
  private func reconcileSelection() {
    let selected = selectedKeys
    let previous = selected.count
    let offered = Set(choices.map(\.id))
    let remaining = selected.filter { $0.profileID != nil || offered.contains($0.model) }
    catalog.setSelection(remaining, for: key, models: existing)
    let removed = previous - remaining.count
    issue = removed > 0 ? appText("provider_model_selection.directory_updated_ce8d9cc36", "\(removed)") : ""
    page = 0
  }
  private func save() {
    guard store.providers.contains(provider), !loading else { issue = appText("provider_model_selection.connection_changed_32474e6a3"); return }
    let selected = selectedKeys
    let additions = Set(selected.filter { $0.profileID == nil }.map(\.model))
    guard existing.allSatisfy({ SettingsValidation.belongs($0, to: provider) }) else {
      issue = appText("provider_model_selection.service_provider_130b1bb03")
      return
    }
    guard additions.count + store.profiles.count <= 1000 else {
      issue = appText("provider_model_selection.save_more_143b181af")
      return
    }
    guard additions.isSubset(of: Set(choices.map(\.id))) else {
      issue = appText("provider_model_selection.model_directory_changed_a61f1fc7c")
      return
    }
    let epoch = store.identityEpoch
    store.saveProviderModels(provider, choices: choices, selected: selected) { ok, message in
      guard epoch == store.identityEpoch else { return }
      guard ok, let saved = store.providers.first(where: { $0.id == provider.id }) else {
        issue = message
        return
      }
      issue = appText("provider_model_selection.saved_selection_0197e7b59")
      catalog.resetSelection(key)
      onSaved(saved)
    }
  }
  private func load() {
    guard store.managingConfigurationAvailable, store.providers.contains(provider),
      let ticket = catalog.begin(key, refresh: true) else { return }
    request = ticket
    issue = ""
    let directory = store.directory
    let callback = Callbacks()
    cancellation = callback
    let profile = provider.applying(to: ModelProfile())
    DispatchQueue.global(qos: .utility).async {
      let result = fetchNativeModelInventory(profile: profile, directory: directory, secret: nil, cancellation: callback)
      DispatchQueue.main.async {
        guard request == ticket else { return }
        request = nil
        cancellation = nil
        guard ticket.key == key, store.providers.contains(provider), !callback.isCancelled() else {
          catalog.cancel(ticket)
          issue = appText("provider_model_selection.read_cancelled_c9204c544")
          return
        }
        catalog.finish(ticket, result)
      }
    }
  }
}

struct ChatModelPicker: View {
  @EnvironmentObject var store: WorkspaceStore
  var deferred = false
  @State private var showing=false
  var body:some View {
    Button { showing=true } label: {
      HStack(spacing: 6) {
        Image(systemName: "cpu").font(.body)
        Text(store.requiresModelSelection ? appText("common.select_model") : store.profiles.first(where: { $0.id == store.profileID })?.name ?? appText("common.select_model"))
          .font(.body).lineLimit(2).truncationMode(.middle)
          .layoutPriority(1)
        Image(systemName: "chevron.down").font(.caption2)
      }.frame(maxWidth: 230, alignment: .leading).fixedSize(horizontal: false, vertical: true)
        .contentShape(Rectangle())
    }.buttonStyle(.plain).accessibilityIdentifier("model.switch")
      .help(deferred ? appText("provider_model_selection.view_amount_select_1c31a1422") : appText("provider_model_selection.view_amount_switch_2dadc2fb7"))
      .workspacePopover(isPresented:$showing,arrowEdge:.top) { ChatModelPickerPanel(showing:$showing, deferred:deferred) }
      .onChange(of: store.selected) { showing=false }
      .onChange(of: store.identityEpoch) { showing=false }
  }
}
private struct ChatModelPickerPanel:View {
  @Environment(\.openSettings) private var openSettings
  @EnvironmentObject var store:WorkspaceStore
  @Binding var showing:Bool
  let deferred: Bool
  @State private var groupID=""
  @State private var modelID=""
  @State private var effort="default"
  var body:some View {
    // 仅本次渲染共享分组。可见性、身份或配置变化后，由下一次渲染读取新数据。
    let groups = store.chatModelGroups
    let group = groups.first { $0.id == groupID }
    let model = group?.models.first { $0.id == modelID }
    let efforts = model?.availableEfforts ?? []
        VStack(alignment:.leading,spacing:16) {
          HStack(alignment:.top,spacing:16) {
            column(appText("settings.providers")) {
              ForEach(groups) { item in
                choice(item.name, selected: item.id == groupID) {
                  groupID = item.id
                  selectModel(item.models.first)
                }
              }
            }
            Divider()
            column(appText("settings.models")) {
              ForEach(group?.models ?? []) { item in
                choice(item.name, selected: item.id == modelID) { selectModel(item) }
              }
            }
            Divider()
            VStack(alignment:.leading,spacing:12) {
              Text(appText("common.reasoning_effort")).font(.headline)
              ScrollView {
                VStack(alignment: .leading, spacing: 4) {
                  ForEach(efforts, id: \.self) { value in
                    choice(effortLabel(value), selected: effort == value) { effort = value }
                  }
                }
              }.accessibilityIdentifier("model.quick.effort")
              if deferred {
                if model == nil && store.selectedChatChanges?.model != nil {
                  Text(appText("provider_model_selection.pending_model_strength_8710a9c2c"))
                    .font(.caption).foregroundStyle(.orange).accessibilityIdentifier("model.quick.reselect")
                } else {
                  Text(appText("provider_model_selection.only_next_round_36595cb8d")).font(.caption).foregroundStyle(.secondary)
                }
              } else if model != nil && efforts.count == 1 {
                Text(appText("provider_model_selection.other_slots_285120719"))
                  .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
              } else if let model, effort != model.selectedThinkingControl {
                Text(appText("provider_model_selection.saves_updates_899c67978")).font(.caption).foregroundStyle(.secondary)
              }
            }.frame(width:150,alignment:.leading)
          }.frame(height:224)
          if let model {
            if let receipt = store.usageReceipt(for: model) {
              Divider()
              Text(appText("provider_model_selection.latest_request_1b6c8f333", "\(receipt.observed.formatted(date: .abbreviated, time: .shortened))"))
                .font(.caption).foregroundStyle(.secondary)
              UsageSummary(snapshot: receipt.snapshot)
            } else if let provider = store.providers.first(where: { $0.id == model.providerID }),
               ProviderUsageView.supports(provider) {
              Divider()
              ProviderUsageView(provider: provider, sessions: store.authorizationSessions())
            } else if (model.providerID ?? "").isEmpty,
                      dc_provider_usage_supported(model.authentication ?? "auto", model.endpoint) != 0 {
              Divider()
              ProviderUsageView(model: model, sessions: store.authorizationSessions())
            } else if OpenAIBillingLink.supports(model.authentication, model.endpoint) {
              OpenAIBillingLink()
            } else if model.authentication == "chatgpt-account" {
              Text(appText("provider_model_selection.connection_does_b276caf56")).font(.caption).foregroundStyle(.secondary)
            }
          }
          Divider()
          HStack {
            SettingsLink { Text(appText("provider_model_selection.manage_models_e76e6172f")) }
              .simultaneousGesture(TapGesture().onEnded { store.settingsSection = "模型"; showing = false })
            if let model, !deferred {
              Button(appText("provider_model_selection.set_reasoning_strength_3ff9ab8d1")) {
                guard store.profiles.contains(model) else { return }
                showing = false
                store.effortEditorRequest = (model.id, store.identityEpoch)
                store.showSettings("模型", using: openSettings)
              }
              .accessibilityIdentifier("model.quick.configureEffort")
              .disabled(store.configSaving || !store.configurationReady)
            }
            Spacer()
            Button(appText("common.cancel")) { showing=false }.keyboardShortcut(.cancelAction)
            Button(deferred ? appText("provider_model_selection.set_next_wheel_b26ddad02") : appText("provider_model_selection.use_models_bde2e70ec")) {
              // 点击时确认所见配置仍然有效，避免对已隐藏或刚替换的模型提交旧选择。
              guard let model, model.id == modelID, store.profiles.contains(model),
                model.availableEfforts.contains(effort) else { return }
              if deferred { store.deferChatModel(model, effort: effort) }
              else { store.chooseChatModel(model, effort: effort) }
              showing=false
            }.buttonStyle(.borderedProminent).disabled(!efforts.contains(effort))
              .accessibilityIdentifier("model.quick.apply")
          }
        }.padding(20).frame(width:650)
    .onAppear {
      let pending = deferred ? store.selectedChatChanges?.model : nil
      let selected = pending?.id ?? store.profileID
      let current = groups.first { $0.models.contains(where: { $0.id == selected }) } ?? groups.first
      groupID = current?.id ?? ""
      let match = current?.models.first { $0.id == selected }
      if let pending {
        // 待核对的强度只属于原目标。目标或档位失效后必须显式重选。
        guard let match, pending.effort.map({ match.availableEfforts.contains($0) }) ?? true else {
          selectModel(nil)
          return
        }
        selectModel(match, pendingEffort: pending.effort)
      } else {
        selectModel(match ?? current?.models.first)
      }
    }
  }

  private func selectModel(_ model: ModelProfile?, pendingEffort: String? = nil) {
    modelID = model?.id ?? ""
    let preferred = model?.selectedThinkingControl ?? "default"
    effort = pendingEffort ?? (model?.availableEfforts.contains(preferred) == true ? preferred : "default")
  }

  private func column<Content:View>(_ title:String,@ViewBuilder content:()->Content)->some View {
    VStack(alignment: .leading, spacing: 12) {
      Text(title).font(.headline)
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 4, content: content)
          .frame(maxWidth: .infinity, alignment: .leading)
      }
    }.frame(width: 190)
  }
  private func choice(_ title:String,selected:Bool,action:@escaping ()->Void)->some View {
    Button(action:action) { HStack { Text(title).fixedSize(horizontal:false,vertical:true); Spacer(minLength:4); if selected { Image(systemName:"checkmark") } }.padding(8).frame(maxWidth:.infinity,alignment:.leading).contentShape(Rectangle()) }
      .buttonStyle(.plain).background(selected ? store.themeTint.opacity(0.16) : Color.clear,in:RoundedRectangle(cornerRadius:6))
      .accessibilityAddTraits(selected ? .isSelected : [])
  }
}
