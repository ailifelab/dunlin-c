import CDesktop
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
      guard next.hasValidOutputLimit else { throw PatchError.invalid(appText("model.invalid_output", model.name)) }
    }
    if let value = contextBudget {
      guard let range = next.editorContextRange(choice: value), Int(range.selected) == value else {
        throw PatchError.invalid(appText("model.invalid_budget", model.name))
      }
      next.contextBudget = value
    }
    if let effort = reasoningEffort {
      guard next.availableEfforts.contains(effort) else { throw PatchError.invalid(appText("model.invalid_effort", model.name)) }
      next.setThinkingControl(effort)
    }
    if next.hasContextBudgetConflict || (next.contextBudget != nil && next.contextRange == nil) {
      throw PatchError.invalid(appText("model.invalid_combination", model.name))
    }
    return next
  }
  enum PatchError: LocalizedError {
    case invalid(String)
    var errorDescription: String? { if case .invalid(let message) = self { return message }; return nil }
  }
}

// 列表和目录共用同一页边界。筛选后再分页，删除末页最后一项时回到有效页。
struct ModelListPage<Row> {
  let items: ArraySlice<Row>
  let page: Int
  let count: Int
  let total: Int

  static var size: Int { 8 }
  init(_ rows: [Row], page requested: Int) {
    let size = Self.size
    total = rows.count
    count = rows.isEmpty ? 1 : 1 + (rows.count - 1) / size
    page = max(0, min(requested, count - 1))
    items = rows.dropFirst(page * size).prefix(size)
  }
}

extension ModelListPage where Row == ModelProfile {
  static func matches(_ models: [ModelProfile], providers: [ProviderProfile], query: String) -> [ModelProfile] {
    let query = query.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !query.isEmpty else { return models }
    let providerIDs = Set(providers.filter {
      $0.name.localizedCaseInsensitiveContains(query)
        || ($0.routeID ?? $0.id).localizedCaseInsensitiveContains(query)
    }.map(\.id))
    return models.filter {
      $0.name.localizedCaseInsensitiveContains(query) || $0.model.localizedCaseInsensitiveContains(query)
        || ($0.providerID.map(providerIDs.contains) ?? false)
    }
  }
}

extension ModelListPage where Row: Identifiable, Row.ID == String {
  static func locate(_ id: String, in rows: [Row]) -> Int? {
    rows.firstIndex { $0.id == id }.map { $0 / size }
  }
}

extension ModelListPage where Row == ProviderProfile {
  static func matches(_ providers: [ProviderProfile], query: String) -> [ProviderProfile] {
    let query = query.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !query.isEmpty else { return providers }
    return providers.filter {
      $0.name.localizedCaseInsensitiveContains(query) || $0.endpoint.localizedCaseInsensitiveContains(query)
        || ($0.routeID ?? $0.id).localizedCaseInsensitiveContains(query)
    }
  }
}

// 编辑只能替换打开时的那条记录。原记录被移除或连接换代后，不能把旧草稿当作新增项。
enum SettingsValidation {
  static func endpoint(_ address: String) -> Bool {
    !address.utf8.contains(0) && address.withCString { dunlin_model_url_valid($0) != 0 }
  }

  // 读取后清空输入也表示保留。只有明确输入了新值，才允许轮换凭据。
  static func replacesSecret(_ input: String, original: String?) -> Bool {
    !input.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && input != original
  }

  // 对同一服务的路径编辑保持静默。跨主机、协议或端口发送已保存的凭据，需要明确确认新目标。
  static func changesOrigin(from source: String, to destination: String) -> Bool {
    guard source != destination, let old = URL(string: source), let next = URL(string: destination) else {
      return source != destination
    }
    func port(_ url: URL) -> Int { url.port ?? (url.scheme?.lowercased() == "https" ? 443 : 80) }
    return old.scheme?.lowercased() != next.scheme?.lowercased()
      || old.host?.lowercased() != next.host?.lowercased() || port(old) != port(next)
  }

  static func accountIssue(expected: String, current: String?, expires: Int64?,
                           now: Int64, automatic: Bool) -> String? {
    guard !expected.isEmpty, current == expected else { return "account_selection_changed" }
    if automatic {
      guard let expires, expires > 60, expires - 60 > now else { return "plan_renewal_required" }
    }
    return nil
  }

  static func belongs(_ model: ModelProfile, to owner: ProviderProfile) -> Bool {
    model.providerID == owner.id && model.endpoint == owner.endpoint && model.protocolName == owner.protocolName
      && (model.authentication ?? "auto") == (owner.authentication ?? "auto")
      && model.credentialID == owner.credentialID && (model.credentialRevision ?? 0) == (owner.credentialRevision ?? 0)
  }

  static func providerIssue(_ draft: ProviderProfile, original: ProviderProfile, isNew: Bool,
                            providers: [ProviderProfile]) -> String? {
    guard draft.id == original.id,
      providers.first(where: { $0.id == draft.id }) == (isNew ? nil : original)
    else { return appText("provider_configuration.server_configuration_bfef174b0") }
    let route = draft.routeID ?? draft.id
    guard !route.isEmpty, route.utf8.count <= 64, route.utf8.allSatisfy({
      (65...90).contains($0) || (97...122).contains($0) || (48...57).contains($0) || $0 == 45 || $0 == 95
    }) else { return appText("provider_configuration.route_id_only_2020dede2") }
    if providers.contains(where: {
      $0.id != draft.id && ($0.id == route || $0.routeID == route || $0.routeID == draft.id)
    }) { return appText("provider_configuration.route_id_used_1f7fd232b") }
    if !endpoint(draft.endpoint) { return appText("provider_configuration.fill_full_a99189060") }
    if draft.name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return appText("provider_configuration.complete_name_7a1f7e5d6") }
    if draft.name.utf8.count > 256 { return appText("provider_configuration.name_service_5ae29581c") }
    if isNew || draft.name != original.name || draft.endpoint != original.endpoint || draft.protocolName != original.protocolName {
      let duplicate = providers.contains { other in
        other.id != draft.id && other.name.localizedCaseInsensitiveCompare(draft.name) == .orderedSame
          && other.protocolName == draft.protocolName && other.endpoint == draft.endpoint
          && (other.authentication ?? "auto") == (draft.authentication ?? "auto")
      }
      if duplicate { return appText("provider_configuration.there_server_c80f9cd87") }
    }
    if let id = draft.testModel, id.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || id.utf8.count > 512 {
      return appText("provider_configuration.test_model_id_invalid_73dbef9be")
    }
    if isNew && providers.count >= 256 { return appText("provider_configuration.service_providers_configured_cc1a66842") }
    return nil
  }

  static func modelIssue(_ draft: ModelProfile, original: ModelProfile, isNew: Bool,
                         models: [ModelProfile], providers: [ProviderProfile]) -> String? {
    guard draft.id == original.id,
      models.first(where: { $0.id == draft.id }) == (isNew ? nil : original)
    else { return appText("provider_configuration.model_configuration_4b2dc9a9a") }
    guard isNew || draft.providerID == original.providerID else {
      return appText("provider_configuration.service_provider_592628da8")
    }
    if let id = draft.providerID, !id.isEmpty {
      guard let owner = providers.first(where: { $0.id == id }), belongs(draft, to: owner)
      else { return appText("provider_configuration.service_provider_connection_7b6a569a3") }
    } else if isNew {
      return appText("provider_configuration.select_service_provider_4f201787b")
    }
    if isNew && models.count >= 1000 { return appText("provider_configuration.models_configured_3ddb339ce") }
    if draft.model.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return appText("provider_configuration.select_model_fill_c8ef3d4a1") }
    if draft.name.utf8.count > 256 || draft.model.utf8.count > 512 {
      return appText("provider_configuration.name_model_id_7f0b293d7")
    }
    if (isNew || draft.model != original.model || draft.endpoint != original.endpoint),
       let existing = models.first(where: {
         $0.id != draft.id && $0.providerID == draft.providerID
           && ($0.providerID != nil || ($0.endpoint == draft.endpoint && $0.protocolName == draft.protocolName))
           && $0.model.trimmingCharacters(in: .whitespacesAndNewlines) == draft.model.trimmingCharacters(in: .whitespacesAndNewlines)
       }) { return appText("model.duplicate", existing.name) }
    return nil
  }
}

// 编辑器只记录本次输入的归属，不将密钥写入目录。实际请求头相同时才合并自动与 Bearer。
struct EditorCredentialTarget: Equatable {
  private let connection: SettingsModelCatalog.Key
  private let standaloneModel: String?
  private let forwardingEndpoint: String?

  private static func mode(_ auth: String?, protocolName: String, forward: Bool) -> String? {
    switch auth ?? "auto" {
    case "auto":
      guard !forward else { return nil }
      return ["chat", "responses", "ollama"].contains(protocolName) ? "bearer" : "auto"
    case "bearer": return "bearer"
    default: return nil
    }
  }

  init?(_ provider: ProviderProfile, epoch: Int64, forwardingEndpoint: String?) {
    guard let mode = Self.mode(provider.authentication, protocolName: provider.protocolName, forward: forwardingEndpoint != nil)
    else { return nil }
    var target = provider
    target.authentication = mode
    connection = .init(target, epoch: epoch)
    standaloneModel = nil
    self.forwardingEndpoint = forwardingEndpoint
  }

  init?(_ model: ModelProfile, epoch: Int64) {
    guard model.providerID == nil,
      let mode = Self.mode(model.authentication, protocolName: model.protocolName, forward: false)
    else { return nil }
    var target = model
    target.authentication = mode
    guard let key = SettingsModelCatalog.Key(target, epoch: epoch, providers: []) else { return nil }
    connection = key
    standaloneModel = model.model
    forwardingEndpoint = nil
  }
}

struct CredentialDestinationConfirmation: View {
  let address: String
  @Binding var confirmed: String?
  var body: some View {
    Toggle(appText("provider.approve_endpoint", address), isOn: Binding(
      get: { confirmed == address }, set: { confirmed = $0 ? address : nil }
    )).foregroundStyle(.orange)
      .help(appText("provider_configuration.service_address_crossed_3d0c4d593"))
      .accessibilityIdentifier("settings.credential.destination")
  }
}

struct CredentialInputNotice: View {
  let discard: () -> Void
  var body: some View {
    HStack {
      Text(appText("provider_configuration.connection_changed_7e6931cf4"))
        .font(.callout).foregroundStyle(.orange)
      Button(appText("provider_configuration.discard_input_5ce102cc2"), action: discard)
        .help(appText("provider_configuration.only_empty_input_boxes_do_a66e6c974"))
        .accessibilityIdentifier("settings.credential.discardInput")
    }
  }
}

struct ModelPageControls<Row>: View {
  let rows: ModelListPage<Row>
  @Binding var page: Int
  let label: String

  var body: some View {
    if rows.count > 1 {
      HStack(spacing: 10) {
        Button { page = rows.page - 1 } label: { Image(systemName: "chevron.left") }
          .disabled(rows.page == 0)
          .accessibilityLabel(appText("common.previous")).help(appText("provider_configuration.show_previous_page_14f39466a"))
          .accessibilityIdentifier(label + ".previous")
        Text(appText("provider_configuration.page_67025e71d", "\(rows.page + 1)", "\(rows.count)")).monospacedDigit()
          .accessibilityIdentifier(label + ".page")
        Button { page = rows.page + 1 } label: { Image(systemName: "chevron.right") }
          .disabled(rows.page + 1 == rows.count)
          .accessibilityLabel(appText("common.next")).help(appText("provider_configuration.show_next_page_fca92b83f"))
          .accessibilityIdentifier(label + ".next")
      }.fixedSize()
    }
  }
}

struct ModelListSearch: View {
  let prompt: String
  @Binding var query: String
  let label: String
  var body: some View {
    HStack(spacing: 6) {
      Image(systemName: "magnifyingglass").foregroundStyle(.secondary).accessibilityHidden(true)
      TextField(prompt, text: $query).textFieldStyle(.plain).accessibilityIdentifier(label + ".search")
      if !query.isEmpty {
        Button { query = "" } label: { Image(systemName: "xmark.circle.fill") }
          .buttonStyle(.plain).foregroundStyle(.secondary)
          .help(appText("provider_configuration.empty_search_b6f00afa6")).accessibilityLabel(appText("provider_configuration.empty_search_b6f00afa6")).accessibilityIdentifier(label + ".clear")
      }
    }
    .padding(.horizontal, 8).padding(.vertical, 6)
    .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 7))
    .help(appText("provider_configuration.search_matches_all_f7b2d33c3"))
  }
}

private struct DefaultModelSelector: View {
  @EnvironmentObject var store: WorkspaceStore
  @Binding var selection: String
  let ownerName: (ModelProfile) -> String
  @State private var open = false
  @State private var query = ""
  @State private var page = 0

  private var choices: [ModelProfile] { store.profiles.filter(\.isChatVisible) }
  private func title(_ model: ModelProfile) -> String { model.name + " · " + ownerName(model) }
  var body: some View {
    Button {
      query = ""
      page = ModelListPage.locate(selection, in: choices) ?? 0
      open = true
    } label: {
      HStack {
        Text(choices.first { $0.id == selection }.map(title) ?? appText("provider_configuration.selected_c5768ca97")).lineLimit(1)
        Image(systemName: "chevron.up.chevron.down").font(.caption)
      }
    }.help(appText("provider_configuration.only_affects_newly_created_3ead1d658"))
      .accessibilityLabel(appText("provider_configuration.new_chat_default_model_ec1707a3c"))
      .accessibilityValue(choices.first { $0.id == selection }.map(title) ?? appText("provider_configuration.selected_c5768ca97"))
      .accessibilityIdentifier("model.default")
      .workspacePopover(isPresented: $open) { menu }
  }

  private var menu: some View {
    let matches = ModelListPage.matches(choices, providers: store.providers, query: query)
    let rows = ModelListPage(matches, page: page)
    return VStack(alignment: .leading, spacing: 12) {
      HStack {
        ModelListSearch(prompt: appText("provider_configuration.search_models_use_8f6b64e97"), query: $query, label: "model.default")
        ModelPageControls(rows: rows, page: $page, label: "model.default")
      }
      if rows.items.isEmpty {
        Text(choices.isEmpty ? appText("provider_configuration.set_model_63fe9cd93") : appText("provider_configuration.there_matching_visible_8fec3e048")).foregroundStyle(.secondary)
      }
      ForEach(rows.items) { model in
        Button {
          guard choices.contains(model) else { return }
          selection = model.id
          open = false
        } label: {
          HStack {
            Text(title(model)).lineLimit(1)
            Text(model.model).lineLimit(1).font(.caption).foregroundStyle(.secondary)
            Spacer()
            if selection == model.id { Image(systemName: "checkmark") }
          }.contentShape(Rectangle())
        }.buttonStyle(.plain).help(title(model) + " · " + model.model)
          .accessibilityAddTraits(selection == model.id ? .isSelected : [])
          .accessibilityIdentifier("model.default.choice." + model.id)
      }
      Divider()
      Button(appText("provider_configuration.do_specify_default_e5c03353a")) { selection = ""; open = false }
        .accessibilityIdentifier("model.default.unset")
    }.padding(16).frame(width: 490)
      .onChange(of: query) { _, _ in page = 0 }
  }
}

struct ProviderConfigurationView: View {
  @EnvironmentObject var store: WorkspaceStore
  @EnvironmentObject var catalog: SettingsModelCatalog
  @Binding var reveal: String?
  @Binding var focus: String?
  @Binding var requestedCatalog: SettingsModelCatalog.Key?
  let preferredProvider: String?
  let edit: (ModelProfile, String, Bool) -> Void
  let providerSaved: (ProviderProfile) -> Void
  @State private var deletionIssue = ""
  @State private var providerID = ""
  @State private var search = ""
  @State private var page = 0
  @State private var highlighted: String?
  @State private var pickingModels = false
  private struct BatchSelection: Identifiable { let id = UUID(); let provider: ProviderProfile; let models: Set<String> }
  @State private var batch: BatchSelection?
  private var provider: ProviderProfile? {
    let active = current?.providerID
    return store.providers.first { $0.id == providerID }
      ?? store.providers.first { $0.id == active }
      ?? store.providers.first
  }
  private var current: ModelProfile? { store.profiles.first { $0.id == store.profileID } }
  private var matches: [ModelProfile] {
    ModelListPage.matches(store.profiles, providers: store.providers, query: search)
  }
  var body: some View {
    let rows = ModelListPage(matches, page: page)
    VStack(alignment: .leading, spacing: 16) {
      HStack {
        Text(appText("provider_configuration.configured_model_18e4b2337", "\(store.profiles.count)")).font(.headline)
        Spacer()
        Button(appText("provider_configuration.manager_service_provider_eec7bc736")) { store.settingsSection = "服务商" }
          .help(appText("provider_configuration.add_edit_service_addresses_3ba097fcb"))
        if let provider {
          Button { add(provider) } label: { Label(appText("provider_configuration.add_model_820559f6b"), systemImage: "plus") }
            .buttonStyle(.borderedProminent)
            .help(appText("provider_configuration.opens_new_model_properties_win_caf864297"))
            .accessibilityIdentifier("configuration.manual-model")
        }
      }
      if store.profiles.isEmpty {
        ContentUnavailableView(
          store.providers.isEmpty ? appText("provider_configuration.add_service_provider_first_cb2fea27a") : appText("provider_configuration.model_yet_5067e57c6"), systemImage: "cpu",
          description: Text(store.providers.isEmpty
            ? appText("provider_configuration.opens_manager_configuration_ad_e3596bb4d")
            : appText("provider_configuration.point_add_model_model_a5563d118")))
          .frame(maxWidth: .infinity, minHeight: 180)
      } else {
        HStack {
          ModelListSearch(prompt: appText("provider_configuration.search_name_model_id_56f2a5dc9"), query: Binding(
            get: { search }, set: { search = $0; page = 0; highlighted = nil }
          ), label: "model.list")
          if let current {
            Button(appText("provider_configuration.position_model_3243896ed")) { locate(current.id); focus = "settings.model." + current.id }
              .help(appText("model.clear_filter_show", current.name))
              .accessibilityIdentifier("model.list.locate")
          }
          ModelPageControls(rows: rows, page: $page, label: "model.list")
        }
        if !search.isEmpty { Text(appText("provider_configuration.models_found_64a3dbc22", "\(rows.total)")).font(.caption).foregroundStyle(.secondary) }
        if rows.items.isEmpty {
          ContentUnavailableView(appText("provider_configuration.matching_model_4b5e0ae12"), systemImage: "magnifyingglass",
            description: Text(appText("provider_configuration.change_keyword_ef5ba4601")))
          .frame(maxWidth: .infinity, minHeight: 180)
        }
        VStack(spacing: 10) {
          ForEach(rows.items) { model in modelRow(model).id("settings.model." + model.id) }
        }
        HStack {
          Text(appText("provider_configuration.new_chat_default_model_ec1707a3c"))
          DefaultModelSelector(selection: Binding(
            get: { store.defaultProfileID },
            set: { value in
              guard value != store.defaultProfileID else { return }
              store.defaultProfileID = value
              store.saveSettings()
            }
          ), ownerName: ownerName)
        }
      }
      if !deletionIssue.isEmpty { Text(deletionIssue).foregroundStyle(.orange) }
      if let provider {
        Divider()
        DisclosureGroup(appText("provider_configuration.directory_service_providers_4c54eab91"), isExpanded: $pickingModels) {
          VStack(alignment: .leading, spacing: 14) {
            Picker(appText("provider_configuration.service_provider_connection_3aa753499"), selection: Binding(get: { provider.id }, set: { providerID = $0 })) {
              ForEach(store.providers) { Text($0.name + " · " + ($0.routeID ?? $0.id)).tag($0.id) }
            }.accessibilityIdentifier("configuration.provider")
              .help(appText("provider_configuration.select_directory_7ed1eb7cc"))
            Text(provider.endpoint + " · " + provider.protocolName)
              .textSelection(.enabled).font(.caption).foregroundStyle(.secondary)
            ProviderModelSelection(provider: provider,
              edit: { model, section in edit(model, section, false) },
              batch: { batch = BatchSelection(provider: provider, models: $0) },
              add: { add(provider) }, onSaved: providerSaved
            // 首次批量保存会补齐测试模型，不能因此重建列表并丢失保存反馈。
            // 使用与目录一致的连接标识，换身份、地址或凭据版本时仍重置交互状态。
            ).id(SettingsModelCatalog.Key(provider, epoch: store.identityEpoch))
          }.padding(.top, 12)
        }.id("settings.catalog").help(appText("provider_configuration.get_available_models_service_af09259e6"))
      }
    }
    .onAppear {
      if providerID.isEmpty { providerID = preferredProvider ?? current?.providerID ?? "" }
    }
    .onChange(of: requestedCatalog, initial: true) { _, _ in openRequestedCatalog() }
    .onChange(of: reveal) { _, id in
      if let id { locate(id); reveal = nil }
    }
    .onChange(of: rows.page) { _, valid in page = valid }
    .onChange(of: store.providers) { _, _ in if providerID != provider?.id { providerID = provider?.id ?? "" } }
    .sheet(item: $batch) { selection in
      ModelBatchEditor(provider: selection.provider, selected: selection.models, onSaved: providerSaved)
    }
  }

  private func openRequestedCatalog() {
    guard let key = requestedCatalog else { return }
    requestedCatalog = nil
    guard let id = key.providerID, catalog.canOpenDirectory(key),
      key.isCurrent(epoch: store.identityEpoch, providers: store.providers, models: store.profiles) else { return }
    providerID = id
    pickingModels = true
    focus = "settings.catalog"
  }
  private func ownerName(_ model: ModelProfile) -> String {
    store.providers.first(where: { $0.id == model.providerID })?.name ?? appText("deployment_confirmation.independent_connection_18e145c4a")
  }
  private func add(_ provider: ProviderProfile) {
    var model = provider.applying(to: ModelProfile())
    model.name = ""
    model.model = ""
    edit(model, "connection", true)
  }
  private func locate(_ id: String) {
    guard let index = ModelListPage<ModelProfile>.locate(id, in: store.profiles) else { return }
    search = ""
    highlighted = id
    page = index
  }
  private func modelRow(_ model: ModelProfile) -> some View {
    let owner = ownerName(model)
    return HStack(spacing: 12) {
      VStack(alignment: .leading, spacing: 5) {
        HStack {
          Text(model.name).fontWeight(.medium).lineLimit(1).truncationMode(.middle)
          if model.id == store.profileID {
            Text(appText("provider_configuration.text_cb62ebd68")).font(.caption.weight(.medium)).foregroundStyle(store.themeTint)
          }
        }
        Text(model.model).font(.caption).lineLimit(1).truncationMode(.middle)
          .help(model.model).textSelection(.enabled)
        Text(owner + (model.isChatVisible ? appText("provider_configuration.visibility_conversation_04ac6ec49") : appText("provider_configuration.conversation_hides_92fbb40d4")))
          .font(.caption).foregroundStyle(.secondary).lineLimit(1)
      }
      Spacer(minLength: 4)
      VStack(alignment: .trailing) {
        Text(model.contextRange.map { appText("provider_configuration.context_budget_001560fc8", "\($0.selected)") } ?? appText("provider_configuration.context_configure_e89376b2e"))
        if let inputLimit = model.knownInputLimit { Text(appText("provider_configuration.enter_limit_921e3ef7e", "\(inputLimit)")) }
      }.font(.caption).foregroundStyle(.secondary)
        .help(appText("provider_configuration.budget_includes_input_preset_o_c52c71789"))
      Button(appText("agent_collaboration.edit_051836569")) { edit(model, "connection", false) }
        .accessibilityIdentifier("model.list.edit." + model.id)
        .accessibilityLabel(appText("model.edit_owned", owner, model.name))
        .help(appText("provider_configuration.open_connection_budget_f0f557227"))
      Button(appText("knowledge.delete_0552e329c"), role: .destructive) {
        store.deleteConfiguration(model: model) { _, message in deletionIssue = message }
      }.disabled(store.modelInUse(model.id)).accessibilityIdentifier("model.list.delete." + model.id)
        .accessibilityLabel(appText("model.delete_owned", owner, model.name))
        .help(store.modelInUse(model.id) ? appText("provider_configuration.model_still_23bdb460c") : appText("provider_configuration.delete_model_configuration_kee_438ce5c67"))
    }.padding(14).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      .overlay(RoundedRectangle(cornerRadius: 10).stroke(
        model.id == highlighted ? store.themeTint : Color.clear, lineWidth: 1.5))
  }
}

struct ModelBatchEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let provider: ProviderProfile
  let selected: Set<String>
  let onSaved: (ProviderProfile) -> Void
  @State private var page = 0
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
      Text(appText("provider_configuration.batch_settings_1e8bb470e") + provider.name).font(.title2)
      Text(appText("provider_configuration.only_selected_models_applied_f977d0fff", "\(targets.count)"))
      Toggle(appText("provider_configuration.modify_max_output_tokens_8300bbe0c"), isOn: $outputEnabled)
      if outputEnabled { TextField(appText("provider_configuration.maximum_output_d66010376"), value: $output, format: .number).accessibilityIdentifier("batch.max-output") }
      Toggle(appText("provider_configuration.modify_context_budget_tokens_c0ffaac22"), isOn: $budgetEnabled)
      if budgetEnabled { TextField(appText("provider_configuration.context_budget_195298428"), value: $budget, format: .number).accessibilityIdentifier("batch.context-budget") }
      Toggle(appText("provider_configuration.modifying_intensity_reasoning_8b8f6134a"), isOn: $effortEnabled)
      if effortEnabled { Picker(appText("common.reasoning_effort"), selection: $effort) { ForEach(commonEfforts, id: \.self) { Text(effortLabel($0)).tag($0) } } }
      let rows = ModelListPage(targets, page: page)
      ModelPageControls(rows: rows, page: $page, label: "batch.targets")
      ScrollView {
        VStack(alignment: .leading, spacing: 5) {
          ForEach(rows.items) { model in
            Text(model.name + " · " + model.model).lineLimit(1).font(.caption).help(model.model)
          }
        }.frame(maxWidth: .infinity, alignment: .leading)
      }.frame(maxHeight: 150)
      if let invalid { Text(invalid).foregroundStyle(.orange) }
      if !issue.isEmpty { Text(issue).foregroundStyle(.orange) }
      HStack {
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss); Spacer()
        Button(appText("provider_configuration.save_selected_model_3f31b4d57")) {
          guard store.providers.contains(provider), targets.count == selected.count,
            targets.allSatisfy({ SettingsValidation.belongs($0, to: provider) }) else {
            issue = appText("provider_configuration.re_select_model_da85818b1")
            return
          }
          do {
            let models = try store.profiles.map { model in model.providerID == provider.id && selected.contains(model.id) ? try patch.applying(to: model) : model }
            let epoch = store.identityEpoch
            store.saveConfiguration(models: models, providers: store.providers) { ok, message in
              guard epoch == store.identityEpoch else { return }
              guard ok else { issue = message; return }
              if let saved = store.providers.first(where: { $0.id == provider.id }) { onSaved(saved) }
              dismiss()
            }
          } catch { issue = error.localizedDescription }
        }.disabled(targets.count != selected.count || targets.isEmpty || invalid != nil || !(outputEnabled || budgetEnabled || effortEnabled) || !store.managingConfigurationAvailable || store.configurationWaitingForAdmission)
          .accessibilityIdentifier("batch.save")
          .help(appText("provider_configuration.only_check_server_directory_daecd51a1"))
      }
    }.padding(24).frame(width: 540)
  }
}
