import AppKit
import CDesktop
import Security
import SwiftUI

struct OurFreeModelConnection {
  let endpoint: String
  let key: String

  static func read(_ file: URL, address: String?) -> (dc_ofm_result, OurFreeModelConnection?) {
    var endpoint: UnsafeMutablePointer<CChar>?
    var key: UnsafeMutablePointer<CChar>?
    let result = dc_ofm_read_settings(file.path, address, &endpoint, &key)
    defer { dc_free(endpoint); dc_ofm_free_key(key) }
    guard result == DC_OFM_OK, let endpoint, let key else { return (result, nil) }
    return (result, OurFreeModelConnection(endpoint: String(cString: endpoint), key: String(cString: key)))
  }
}

extension ProviderProfile {
  var isAccountConnection: Bool {
    ["deepseek-account", "kimi-account", "chatgpt-account"].contains(authentication ?? "")
  }
}

struct ProviderAccountDetails: View {
  @EnvironmentObject var store: WorkspaceStore
  let provider: ProviderProfile
  let onSaved: (ProviderProfile) -> Void
  let onClose: () -> Void
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text(appText("provider_settings.management_account_17eced03f") + provider.name).font(.title2.weight(.semibold)).accessibilityAddTraits(.isHeader)
        .accessibilityIdentifier("provider.account.title")
      ScrollView {
        VStack(alignment: .leading, spacing: 16) {
          LabeledContent(appText("deployment_confirmation.chile_02739d1ba"), value: provider.endpoint)
          LabeledContent(appText("deployment_confirmation.agreements_ab2f31f30"), value: provider.protocolName)
          if provider.id != provider.authentication || !store.providers.contains(provider) {
            Text(appText("provider_settings.connection_does_match_fd8109396")).foregroundStyle(.orange)
          } else {
            switch provider.authentication {
            case "deepseek-account": DeepSeekAccountPanel(account: store.authorizationSessions().deepSeek, onSaved: onSaved)
            case "kimi-account": PlanAccountPanel(account: store.authorizationSessions().kimi, onSaved: onSaved)
            case "chatgpt-account": PlanAccountPanel(account: store.authorizationSessions().chatGPT, onSaved: onSaved)
            default: EmptyView()
            }
          }
        }.padding(2)
      }
      HStack {
        Spacer()
        Button(appText("common.done"), action: onClose).keyboardShortcut(.cancelAction)
          .disabled(store.configSaving).accessibilityIdentifier("provider.account.close")
      }
    }
  }
}

struct ProviderSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  let saved: SavedConnection?
  @Binding var focus: String?
  @State private var search = ""
  @State private var page = 0
  @State private var highlighted: String?
  let edit: (ProviderProfile, Bool) -> Void
  let onSaved: (ProviderProfile) -> Void
  @State private var deletionIssue = ""
  @State private var accountManagement = false

  private var current: ProviderProfile? {
    guard let id = store.profiles.first(where: { $0.id == store.profileID })?.providerID else { return nil }
    return store.providers.first { $0.id == id }
  }
  private func locate(_ id: String) {
    guard let index = ModelListPage.locate(id, in: store.providers) else { return }
    search = ""
    page = index
    highlighted = id
  }
  var body: some View {
    let matches = ModelListPage.matches(store.providers, query: search)
    let rows = ModelListPage(matches, page: page)
    let modelCounts = store.profiles.reduce(into: [String: Int]()) { counts, model in
      if let provider = model.providerID { counts[provider, default: 0] += 1 }
    }
    VStack(alignment: .leading, spacing: 20) {
      HStack {
        Text(appText("provider_settings.service_provider_configured_de9dbd4f1", "\(store.providers.count)")).font(.headline)
        Spacer()
        Button {
          var provider = ProviderProfile()
          provider.routeID = "provider-" + provider.id.prefix(8).lowercased()
          edit(provider, true)
        } label: {
          Label(appText("provider_settings.add_service_8eb3dc0be"), systemImage: "plus")
        }
        .buttonStyle(.borderedProminent).accessibilityIdentifier("provider.add")
        .help(appText("provider_settings.open_new_connection_window_fil_3c49d3b28"))
      }

      if store.providers.isEmpty {
        ContentUnavailableView(
          appText("provider_settings.add_servicer_21042140c"), systemImage: "network",
          description: Text(appText("provider_settings.there_independent_models_ff52c15e8")))
      } else {
        HStack {
          ModelListSearch(prompt: appText("provider_settings.search_name_route_ea3e3fcbf"), query: Binding(
            get: { search }, set: { search = $0; page = 0; highlighted = nil }
          ), label: "provider.list")
          if let current {
            Button(appText("provider_settings.position_service_provider_7ebd4ee7c")) {
              locate(current.id)
              focus = "settings.provider." + current.id
            }.accessibilityIdentifier("provider.list.locate")
              .help(appText("provider.clear_filter_show", current.name))
          }
          ModelPageControls(rows: rows, page: $page, label: "provider.list")
        }
        if !search.isEmpty { Text(appText("provider_settings.service_providers_found_a60eda819", "\(rows.total)")).font(.caption).foregroundStyle(.secondary) }
        if rows.items.isEmpty {
          ContentUnavailableView(appText("provider_settings.matching_service_provider_7036ab160"), systemImage: "magnifyingglass",
            description: Text(appText("provider_settings.change_keyword_b6c0d6a3e")))
        }
        VStack(spacing: 16) {
          ForEach(rows.items) { provider in
            HStack(spacing: 14) {
              Image(systemName: "network").font(.title2).foregroundStyle(.secondary)
              VStack(alignment: .leading, spacing: 5) {
                Text(provider.name).fontWeight(.medium)
                Text(provider.endpoint).font(.caption).foregroundStyle(.secondary)
                Text(provider.authentication == "deepseek-account" ? appText("provider_settings.deepseek_dsh_account_access_me_800a8a2b5") : appText("provider_settings.route_4e7da19ac", "\(provider.routeID ?? provider.id)", "\(provider.protocolName)")).font(
                  .caption2
                ).foregroundStyle(.tertiary)
                if ProviderUsageView.supports(provider) {
                  ProviderUsageView(provider: provider, sessions: store.authorizationSessions())
                } else if OpenAIBillingLink.supports(provider.authentication, provider.endpoint) {
                  OpenAIBillingLink()
                }
                if let test = store.connectionTests.first(where: {
                  $0.providerID == provider.id
                }) {
                  Label(
                    test.message,
                    systemImage: test.status == "passed"
                      ? "checkmark.circle" : "exclamationmark.circle"
                  )
                  .font(.caption).foregroundStyle(
                    test.status == "passed" ? Color.green : Color.secondary)
                } else {
                  Text(appText("provider_settings.test_messages_sent_yet_c6e2ea255")).font(.caption).foregroundStyle(.secondary)
                }
              }
              Spacer()
              Text(appText("provider_settings.models_d1df956a2", "\(modelCounts[provider.id, default: 0])")).font(
                .callout
              ).foregroundStyle(.secondary)
              Button(appText("agent_collaboration.edit_051836569")) { edit(provider, false) }
                .accessibilityIdentifier("provider.edit." + provider.id)
                .accessibilityLabel(appText("provider.edit_named", provider.name))
                .help(provider.isAccountConnection ? appText("provider_settings.only_open_account_settings_1b92f0f42") : appText("provider_settings.edit_connection_certificates_t_d6c74599b"))
              Button(appText("knowledge.delete_0552e329c"), role: .destructive) {
                store.deleteConfiguration(provider: provider) { _, message in deletionIssue = message }
              }.disabled(store.providerInUse(provider.id)).accessibilityIdentifier("provider.delete." + provider.id)
                .accessibilityLabel(appText("provider.delete_named", provider.name))
                .help(appText("provider_settings.delete_service_provider_associ_34c908363"))
            }.padding(16).contentShape(Rectangle())
              .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12))
              .overlay(RoundedRectangle(cornerRadius: 12).stroke(
                provider.id == highlighted ? store.themeTint : Color.clear, lineWidth: 1.5))
              .id("settings.provider." + provider.id)
          }
        }
      }
      if !deletionIssue.isEmpty { Text(deletionIssue).foregroundStyle(.orange) }
      DisclosureGroup(appText("provider_settings.bind_manage_accounts_7007397e6"), isExpanded: $accountManagement) {
        DeepSeekAccountPanel(account: store.authorizationSessions().deepSeek, onSaved: onSaved).id(store.directory.path)
        PlanAccountPanel(account: store.authorizationSessions().kimi, onSaved: onSaved).id(store.directory.path + ":kimi")
        PlanAccountPanel(account: store.authorizationSessions().chatGPT, onSaved: onSaved).id(store.directory.path + ":chatgpt")
      }
      Text(appText("provider_settings.saves_connection_settings_c1f84ec80")).font(.caption).foregroundStyle(.secondary)
      HStack {
        Button(appText("provider_settings.import_configuration_69933d5e2"), action: store.importModel).help(appText("provider_settings.read_service_provider_connecti_a8c6711d6"))
        Button(appText("provider_settings.manage_models_df31805bd")) { store.settingsSection = "模型" }.help(appText("provider_settings.add_model_choose_chat_visibili_073c5a47b"))
      }
    }.disabled(!store.configurationReady || store.configSaving)
      .onChange(of: rows.page) { _, valid in page = valid }
      .onChange(of: saved?.id) { _, _ in
        if case .provider(let value) = saved?.target { locate(value.id) }
      }
  }
}

struct ProviderEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @EnvironmentObject var catalog: SettingsModelCatalog
  let onClose: () -> Void
  let isNew: Bool
  let onSaved: (ProviderProfile) -> Void
  let onDirtyChange: (Bool) -> Void
  @State private var draft: ProviderProfile
  private let original: ProviderProfile
  @State private var secret = ""
  @State private var secretTarget: EditorCredentialTarget?
  @State private var credentialIssue: ModelCredentialError?
  @State private var originalSecret: String?
  @State private var confirmedDestination: String?
  @State private var loaded = false
  @State private var credentialDeleted = false
  @State private var error = ""
  @State private var ownerEpoch: Int64?
  @State private var testing = false
  @State private var credentialSave: UUID?
  @State private var credentialRead: UUID?
  @State private var credentialMigration: UUID?
  @State private var credentialDeletion: UUID?
  @State private var editorInstance = UUID()
  @State private var cancellation: Callbacks?
  @State private var testResult: ProviderConnectionTest?
  @State private var testedIdentity: ProviderTestIdentity?
  @State private var plannedCredentialID: String?
  @State private var ofmFile: URL?
  @State private var ofmEndpoint: String?
  @State private var ofmAddress = ""
  @State private var showingOFMAddress = false
  @State private var dependentPage = 0
  init(provider: ProviderProfile, isNew: Bool, onDirtyChange: @escaping (Bool) -> Void,
       onSaved: @escaping (ProviderProfile) -> Void, onClose: @escaping () -> Void) {
    self.isNew = isNew
    original = provider
    self.onClose = onClose
    self.onSaved = onSaved
    self.onDirtyChange = onDirtyChange
    _draft = State(initialValue: provider)
  }
  private var dependents: [ModelProfile] { store.profiles.filter { $0.providerID == draft.id } }
  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(isNew ? appText("provider_settings.add_servicer_7f7703a1b") : appText("provider_settings.editorial_service_provider_3b3e70027") + original.name)
        .font(.title2.weight(.semibold)).lineLimit(1).accessibilityAddTraits(.isHeader)
        .accessibilityIdentifier("provider.editor.title")
      ScrollView {
        connectionForm
      }
      Text(appText("provider_settings.automatically_read_model_direc_caa649b4e"))
        .font(.caption).foregroundStyle(.secondary)
      if !error.isEmpty {
        Text(error).font(.callout).foregroundStyle(.red).accessibilityIdentifier("provider.error")
      }
      HStack {
        if store.providers.contains(where: { $0.id == draft.id }) {
          Button(appText("provider_settings.delete_servicer_8040bd75d"), role: .destructive, action: remove)
            .disabled(isMaintainingCredential || store.providerInUse(original.id))
        }
        Spacer()
        Button(appText("common.cancel")) {
          cancellation?.cancel()
          onClose()
        }.keyboardShortcut(.cancelAction).accessibilityIdentifier("provider.cancel")
          .help(appText("provider_settings.discard_editor_do_7eabad634")).disabled(credentialSave != nil || isMaintainingCredential)
        Button(appText("common.save")) { save(allowInteraction: false) }.buttonStyle(.borderedProminent).accessibilityIdentifier(
          "provider.save").disabled(credentialSave != nil || credentialRead != nil || isMaintainingCredential
            || store.configurationWaitingForAdmission || credentialConflict)
          .keyboardShortcut(.defaultAction).help(appText("provider_settings.save_connections_check_model_cb0ed09c1"))
        if credentialSave != nil {
          ProgressView(appText("provider_settings.saving_key_80ac3aace")).controlSize(.small)
            .accessibilityIdentifier("provider.credentialSaving")
        }
        if credentialMigration != nil {
          ProgressView(appText("provider_settings.moving_key_6cbad0651")).controlSize(.small)
            .accessibilityIdentifier("provider.credentialMigrating")
        }
        if credentialDeletion != nil {
          ProgressView(appText("provider_settings.deleting_evidence_cd47db5a4")).controlSize(.small)
            .accessibilityIdentifier("provider.credentialDeleting")
        }
      }.disabled(testing)
    }.disabled(store.configSaving).onAppear(
      perform: {
        if ownerEpoch == nil {
          ownerEpoch = store.identityEpoch
          loadSecret()
        }
      })
      .onChange(of: store.identityEpoch) { _, _ in
        credentialSave = nil
        credentialRead = nil
        credentialMigration = nil
        credentialDeletion = nil
        cancellation?.cancel()
        onClose()
      }
      .onChange(of: draft.endpoint) { _, _ in confirmedDestination = nil }
      .onChange(of: credentialTarget) { _, _ in credentialTargetChanged() }
      .onChange(of: draft) { _, _ in
        onDirtyChange(draft != original || secretChanged || credentialConflict)
      }
      .onChange(of: secret) { _, _ in
        onDirtyChange(draft != original || secretChanged || credentialConflict)
        testResult = nil
        testedIdentity = nil
        plannedCredentialID = nil
      }
      .onDisappear {
        credentialSave = nil
        credentialRead = nil
        credentialMigration = nil
        credentialDeletion = nil
        editorInstance = UUID()
        cancellation?.cancel()
      }
      .alert(appText("provider_settings.actual_listening_address_2a8460e8c"), isPresented: $showingOFMAddress) {
        TextField("http://127.0.0.1:18900/v1", text: $ofmAddress)
        Button(appText("discovery.import_576d81bb0")) { readOFM(address: ofmAddress) }
        Button(appText("common.cancel"), role: .cancel) {}
      } message: {
        Text(appText("provider_settings.use_plugin_forward_b45344794"))
      }
  }

  private var connectionForm: some View {
    VStack(alignment: .leading, spacing: 16) {
      VStack(alignment: .leading, spacing: 16) {
        HStack(alignment: .top, spacing: 24) {
          field(appText("provider_settings.show_name_a98585871")) {
            TextField(appText("provider_settings.name_service_provider_c1efbb865"), text: $draft.name).accessibilityIdentifier("provider.name")
              .help(appText("provider_settings.distinguishing_connections_eas_d6d0678b6"))
          }
          field(appText("provider_settings.route_id_5d3ec1aa5")) {
            TextField(
              "local",
              text: Binding(get: { draft.routeID ?? draft.id }, set: { draft.routeID = $0 })
            ).accessibilityIdentifier("provider.routeID")
              .accessibilityLabel(appText("provider_settings.route_id_5d3ec1aa5")).help(appText("provider_settings.command_line_other_clients_f86dad268"))
          }
        }
        HStack(alignment: .top, spacing: 24) {
          field(appText("deployment_confirmation.agreements_ab2f31f30")) {
            Picker(appText("deployment_confirmation.agreements_ab2f31f30"), selection: $draft.protocolName) {
              Text("Chat Completions").tag("chat")
              Text("Responses").tag("responses")
              Text("Anthropic Messages").tag("anthropic")
              Text("Ollama").tag("ollama")
              Text("Gemini").tag("gemini")
            }.labelsHidden().accessibilityIdentifier("provider.protocol")
              .help(appText("provider_settings.select_requested_format_cf0596f4e"))
          }
          field(appText("provider.base_url")) {
            TextField(appText("provider_settings.api_root_address_8e4c7176b"), text: $draft.endpoint).accessibilityIdentifier("provider.endpoint")
              .help(appText("provider_settings.fill_full_service_906fa1393"))
          }
        }
        Picker(appText("provider_settings.model_request_retry_84861210c"), selection: Binding(
          get: { draft.retryPolicy?.mode ?? "automatic" },
          set: { mode in
            guard mode != draft.retryPolicy?.mode else { return }
            switch mode {
            case "always": draft.retryPolicy = .configured(.init(mode: "always"))
            case "normal": draft.retryPolicy = .preset("normal")
            case "off": draft.retryPolicy = .preset("off")
            default: draft.retryPolicy = nil
            }
          }
        )) {
          Text(appText("provider_settings.default_flow_retry_only_e96d690b4")).tag("automatic")
          Text(appText("common.close")).tag("off")
          Text(appText("provider_settings.limited_retry_a4dd1a814")).tag("normal")
          Text(appText("provider_settings.retry_round_duration_8d4d265d0")).tag("always")
        }.accessibilityIdentifier("provider.retryPolicy")
          .help(appText("provider_settings.controls_mode_retesting_ea300476b"))
        field(appText("deployment_confirmation.method_authentication_d1ff8f98b")) {
          Picker(
            appText("deployment_confirmation.method_authentication_d1ff8f98b"),
            selection: Binding(
              get: { draft.authentication ?? "auto" }, set: { draft.authentication = $0 })
          ) {
            Text(appText("provider_settings.select_agreement_959b88383")).tag("auto")
            Text(appText("mcpsettings.bearer_token_5359e77b7")).tag("bearer")
            Text(appText("provider_settings.authentication_required_41dda397a")).tag("none")
          }.labelsHidden().accessibilityIdentifier("provider.authentication")
            .help(appText("provider_settings.usually_choose_according_f369647ca"))
        }
        HStack {
          Button(appText("provider_settings.import_our_free_model_1c06c6d36"), action: chooseOFMSettings)
            .accessibilityIdentifier("provider.ofm.import")
          if ofmFile != nil {
            Button(appText("provider_settings.use_actual_listening_address_efa9d6adb")) { ofmAddress = ofmEndpoint ?? ""; showingOFMAddress = true }
          }
          if let ofmEndpoint { Text(appText("provider_settings.local_forwarding_fb7b8757f") + ofmEndpoint).font(.caption).foregroundStyle(.secondary) }
        }.disabled(testing || !store.managingConfigurationAvailable || credentialDeletion != nil
          || credentialConflict || (secretChanged && ofmEndpoint == nil))
          .help(appText("provider_settings.imports_replace_connections_ke_91159e2c4"))
        if credentialConflict {
          CredentialInputNotice(discard: loadSecret)
        }
        if draft.authentication != "none" {
          field(appText("common.model_api_key")) {
            SecureField(appText("common.model_api_key"), text: Binding(get: { credentialConflict ? "" : secret }, set: editSecret))
              .disabled(!loaded || credentialRead != nil || isMaintainingCredential || credentialConflict
                || credentialTarget == nil).accessibilityIdentifier(
              "provider.key").help(appText("provider_settings.leave_empty_original_key_dd2ed8b5f"))
            Text(appText("provider_settings.empty_empty_spaces_35bb6652f")).font(.caption).foregroundStyle(.secondary)
            if needsDestinationConfirmation {
              CredentialDestinationConfirmation(address: draft.endpoint, confirmed: $confirmedDestination)
            }
            if !isNew {
              Button(appText("provider_settings.read_existing_key_170310dab")) { readExistingSecret(allowInteraction: false) }
                .disabled(credentialRead != nil || credentialSave != nil || isMaintainingCredential
                  || credentialDeleted || credentialConflict || secretChanged)
                .accessibilityIdentifier("provider.key.read")
            }
            if credentialRead != nil {
              ProgressView(appText("provider_settings.reading_key_7b833c5df")).controlSize(.small)
            }
            if !isNew && store.providers.contains(original) {
              SavedCredentialActions(original: original, ownerEpoch: ownerEpoch, editorInstance: $editorInstance,
                credentialMigration: $credentialMigration, credentialDeletion: $credentialDeletion,
                credentialDeleted: $credentialDeleted, error: $error,
                ready: {
                  store.providers.contains(original) && credentialSave == nil && credentialRead == nil
                    && !testing && !credentialConflict && !secretChanged && draft == original
                }, onMigrated: { credentialIssue = nil }, onDeleted: {
                  loadSecret()
                  plannedCredentialID = nil
                  testResult = nil
                  testedIdentity = nil
                  catalog.credentialRemoved(.init(original, epoch: store.identityEpoch))
                })
            }
            if credentialDeleted {
              Text(appText("provider_settings.local_certificate_255f66f18")).font(.caption)
            }
          }
          if let issue = credentialIssue {
            HStack(spacing: 14) {
              VStack(alignment: .leading, spacing: 5) {
                Label(issue.title, systemImage: "lock.trianglebadge.exclamationmark").font(.headline)
                  .accessibilityIdentifier("provider.key.issue")
                Text(issue.localizedDescription).font(.callout)
              }
              Spacer()
            }
            .padding(16).background(Color.orange.opacity(0.10), in: RoundedRectangle(cornerRadius: 10))
          }
        }
      }.textFieldStyle(.roundedBorder).controlSize(.large).disabled(testing)
      Text(
        draft.protocolName == "ollama"
          ? appText("provider_settings.ollama_native_api_root_address_4a46f961d") : appText("provider_settings.using_api_key_only_477f327cc")
      )
      .font(.caption).foregroundStyle(.secondary)
      if secretChanged {
        HStack(spacing:14) {
          VStack(alignment:.leading,spacing:5) {
            Label(appText("provider_settings.changed_certificate_ef18144c5"),systemImage:"key").font(.headline)
            Text(appText("provider_settings.after_saving_new_documents_f7e5d57a4")).font(.callout)
          }
          Spacer()
          Button(appText("provider_settings.undo_changes_07b9604eb")){secret=originalSecret ?? ""}.disabled(credentialDeletion != nil)
        }.padding(16).background(Color.orange.opacity(0.10),in:RoundedRectangle(cornerRadius:10))
      }
      if let reference = draft.keyEnvironment {
        Text(appText("provider_settings.imported_document_references_f_120a4eeda", "\(reference)")).font(.caption).foregroundStyle(.secondary)
      }
      GroupBox {
        VStack(alignment: .leading, spacing: 16) {
          Text(appText("provider_settings.send_test_message_optional_3a61e8bb8")).font(.headline)
          ModelInventoryField(profile: Binding(get: {
            var model = draft.applying(to: ModelProfile())
            model.model = draft.testModel ?? ""
            return model
          }, set: { draft.testModel = $0.model }), secret: secretChanged ? secret : nil,
            useSavedDirectory: !isNew && !credentialDeleted && draft.routeID == original.routeID,
            requestAllowed: inventoryRequestAllowed)
            .disabled(!destinationAllowed || testing || credentialRead != nil || credentialSave != nil
              || (!isNew && !store.providers.contains(original)) || (ofmEndpoint != nil && ofmEndpoint != draft.endpoint))
          HStack(spacing: 16) {
            Text(appText("provider_settings.test_model_id_741890354")).foregroundStyle(.secondary)
            TextField(
              appText("deployment_confirmation.model_id_8b84338de"),
              text: Binding(
                get: { draft.testModel ?? "" }, set: { draft.testModel = $0.isEmpty ? nil : $0 })
            )
            .textFieldStyle(.roundedBorder).disabled(testing).accessibilityIdentifier(
              "provider.testModel").help(appText("provider_settings.leave_empty_after_filling_f0a74443e"))
            if testing {
              ProgressView().controlSize(.small)
              Button(appText("provider_settings.cancel_test_49be72e60")) { cancellation?.cancel() }.accessibilityIdentifier(
                "provider.testCancel")
            } else {
              Button(appText("provider_settings.send_test_request_68d6c1f8c"), action: test)
                .disabled(
                  !loaded || credentialConflict || credentialRead != nil || credentialSave != nil || !store.managingConfigurationAvailable
                    || (draft.testModel ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
                      .isEmpty
                )
                .accessibilityIdentifier("provider.test")
            }
          }
        }.padding(12)
      }.disabled(isMaintainingCredential)
      VStack(alignment: .leading, spacing: 10) {
        if let result = visibleTest {
          Label(
            result.message,
            systemImage: result.status == "passed"
              ? "checkmark.circle.fill" : "exclamationmark.circle"
          )
          .foregroundStyle(result.status == "passed" ? Color.green : Color.secondary)
          .accessibilityIdentifier("provider.testResult")
          HStack(spacing: 18) {
            Text(Date(timeIntervalSince1970: Double(result.started)), style: .date)
            Text(Date(timeIntervalSince1970: Double(result.started)), style: .time)
            if let ms = result.durationMs { Text(appText("provider_settings.request_time_consuming_ms_2288c5df9", "\(ms)")) }
          }.font(.caption).foregroundStyle(.secondary)
        } else {
          Label(testing ? appText("provider_settings.waiting_model_response_65c137df0") : appText("provider_settings.yet_tested_675109292"), systemImage: "circle.fill").foregroundStyle(
            .secondary)
        }
        Text(appText("provider_settings.sends_minimum_test_message_bdeac1f25")).font(.caption).foregroundStyle(.secondary)
      }
      let linked = ModelListPage(dependents, page: dependentPage)
      if linked.total > 0 {
        DisclosureGroup(appText("provider_settings.association_model_3b2154c7d", "\(linked.total)")) {
          VStack(alignment: .leading) {
            ModelPageControls(rows: linked, page: $dependentPage, label: "provider.linked")
            ForEach(linked.items) { model in LabeledContent(model.name, value: model.model) }
          }
        }.help(appText("provider_settings.these_models_share_address_98e10577e"))
      }
    }.padding(.horizontal, 2).padding(.bottom, 4)
  }

  private func chooseOFMSettings() {
    let panel = NSOpenPanel()
    panel.title = appText("provider_settings.select_settings_json_20b9df2c6")
    panel.canChooseDirectories = false
    panel.allowsMultipleSelection = false
    let directory = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".our-free-model")
    if FileManager.default.fileExists(atPath: directory.path) { panel.directoryURL = directory }
    guard panel.runModal() == .OK, let url = panel.url else { return }
    ofmFile = url
    readOFM(address: nil)
  }

  private func readOFM(address: String?) {
    guard ownerEpoch == store.identityEpoch, let file = ofmFile else { return }
    let (result, connection) = OurFreeModelConnection.read(file, address: address)
    switch result {
    case DC_OFM_OK:
      guard let connection else { return }
      if ofmEndpoint == nil, draft.retryPolicy == nil,
        !store.providers.contains(where: { $0.id == original.id })
      {
        draft.retryPolicy = .configured(.init(
          mode: "normal", maxRetries: 1, retryableCodes: ["RATE_LIMIT"],
          backoff: .init(initialDelayMs: 1000, maxDelayMs: 60000, jitterRatio: 0)))
      }
      ofmEndpoint = connection.endpoint
      if !store.providers.contains(where: { $0.id == original.id }) { draft.name = "Our Free Model" }
      draft.endpoint = connection.endpoint
      draft.protocolName = "chat"
      draft.authentication = "bearer"
      originalSecret = nil
      secretTarget = credentialTarget
      secret = connection.key
      loaded = true
      credentialIssue = nil
      error = ""
    case DC_OFM_ADDRESS_NEEDED:
      ofmAddress = ""
      showingOFMAddress = true
    case DC_OFM_DISABLED: error = appText("provider_settings.enable_local_forwarding_our_free_7731a2403")
    case DC_OFM_NO_KEY: error = appText("provider_settings.valid_local_token_1152661b0")
    case DC_OFM_ADDRESS_INVALID: error = appText("provider_settings.select_visible_loop_address_ht_1f437551a")
    case DC_OFM_FILE: error = appText("provider_settings.couldnt_read_settings_json_choose_c59da3940")
    default: error = appText("provider_settings.file_supported_49ffc2b70")
    }
  }

  private func canSendCurrentCredential() -> Bool {
    guard !credentialConflict else { return false }
    guard destinationAllowed else {
      error = appText("provider_settings.check_new_address_7ac815dba")
      return false
    }
    guard secret.withCString({ dc_ofm_is_forward_key($0) }) != 0 else { return true }
    let local = draft.endpoint.withCString { dc_ofm_is_loopback_url($0) != 0 }
    guard draft.authentication == "bearer", local,
          ofmEndpoint == nil || ofmEndpoint == draft.endpoint else {
      error = appText("provider_settings.forwards_token_only_9be81dede")
      return false
    }
    return true
  }

  private func field<Content: View>(_ title: String, @ViewBuilder content: () -> Content)
    -> some View
  {
    VStack(alignment: .leading, spacing: 8) {
      Text(title).font(.callout).foregroundStyle(.secondary)
      content().frame(maxWidth: .infinity, alignment: .leading)
    }
    .frame(maxWidth: .infinity, alignment: .leading)
  }
  private var secretChanged: Bool {
    loaded && draft.authentication != "none" && !credentialConflict
      && SettingsValidation.replacesSecret(secret, original: originalSecret)
  }
  private var credentialTarget: EditorCredentialTarget? {
    .init(draft, epoch: store.identityEpoch, forwardingEndpoint: ofmEndpoint)
  }
  private var credentialConflict: Bool {
    SettingsValidation.replacesSecret(secret, original: originalSecret)
      && (secretTarget == nil || secretTarget != credentialTarget)
  }
  private func editSecret(_ value: String) {
    guard ownerEpoch == store.identityEpoch, !credentialConflict, let target = credentialTarget else { return }
    secretTarget = target
    secret = value
  }
  private func credentialTargetChanged() {
    credentialRead = nil
    confirmedDestination = nil
    if !SettingsValidation.replacesSecret(secret, original: originalSecret) { loadSecret() }
  }
  private func inventoryRequestAllowed(_ input: String?) -> Bool {
    ownerEpoch == store.identityEpoch && destinationAllowed
      && store.providers.first(where: { $0.id == draft.id }) == (isNew ? nil : original)
      && (ofmEndpoint == nil || ofmEndpoint == draft.endpoint)
      && input == (secretChanged ? secret : nil)
  }
  private var needsDestinationConfirmation: Bool {
    !isNew && draft.authentication != "none" && !secretChanged && !credentialConflict
      && SettingsValidation.endpoint(draft.endpoint)
      && SettingsValidation.changesOrigin(from: original.endpoint, to: draft.endpoint)
  }
  private var destinationAllowed: Bool {
    !credentialConflict && (!needsDestinationConfirmation || confirmedDestination == draft.endpoint)
  }
  private var candidate: ProviderProfile {
    var value = draft
    if secretChanged, let plannedCredentialID {
      value.credentialID = plannedCredentialID
      value.credentialRevision = (original.credentialRevision ?? 0) + 1
    }
    return value
  }
  private var visibleTest: ProviderConnectionTest? {
    if credentialDeleted { return nil }
    if let testResult, testedIdentity == candidate.testIdentity { return testResult }
    if !secretChanged && draft.testIdentity == original.testIdentity {
      return store.connectionTests.first { $0.providerID == original.id }
    }
    return nil
  }
  private func test() {
    guard credentialRead == nil, credentialSave == nil, !isMaintainingCredential,
      ownerEpoch == store.identityEpoch, store.managingConfigurationAvailable, !testing, loaded,
      (original.credentialRevision ?? 0) < Int.max else { return }
    if let issue = SettingsValidation.providerIssue(draft, original: original, isNew: isNew, providers: store.providers) {
      error = issue
      return
    }
    guard canSendCurrentCredential() else { return }
    let instance = editorInstance
    if secretChanged && plannedCredentialID == nil { plannedCredentialID = UUID().uuidString }
    let value = candidate
    let box = Callbacks()
    cancellation = box
    testing = true
    error = ""
    testResult = nil
    testedIdentity = nil
    store.testProvider(value, secret: value.authentication == "none" ? "" : (secretChanged ? secret : nil), cancel: box) {
      result, message in
      guard editorInstance == instance, ownerEpoch == store.identityEpoch else { return }
      testing = false
      cancellation = nil
      guard candidate.testIdentity == value.testIdentity, isNew || store.providers.contains(original) else {
        error = appText("provider_settings.configuration_changed_during_41e6dbf52")
        return
      }
      testResult = result
      testedIdentity = value.testIdentity
      error = message ?? ""
    }
  }
  private func loadSecret() {
    // Browsing/editing configuration must not unlock or read the Keychain.
    credentialRead = nil
    secretTarget = nil
    secret = ""; originalSecret = nil; credentialIssue = nil; loaded = true
  }
  private func readExistingSecret(allowInteraction: Bool) {
    guard credentialRead == nil, credentialSave == nil, !isMaintainingCredential, ownerEpoch == store.identityEpoch,
      !credentialDeleted, !credentialConflict, !secretChanged,
      draft.authentication != "none", !allowInteraction
    else { return }
    guard !isNew, store.providers.contains(original) else {
      error = appText("provider_settings.service_provider_changed_50e6a38aa")
      return
    }
    let attempt = UUID()
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let submittedDraft = draft
    let submittedSecret = secret
    let submittedTarget = secretTarget
    credentialRead = attempt
    readEditorCredential(submittedDraft.keychainID, allowInteraction: allowInteraction) { [self] result in
      guard credentialRead == attempt else { return }
      credentialRead = nil
      guard store.identityEpoch == epoch, store.configRevision == revision, draft == submittedDraft,
        secretTarget == submittedTarget, secret.utf8.elementsEqual(submittedSecret.utf8) else { return }
      switch result {
      case .success(let value):
        credentialIssue = nil
        originalSecret = value
        secret = value ?? ""
        loaded = true
        error = ""
      case .failure(let failure):
        // 仅清空本次读取仍持有的编辑器副本，保留持久凭据和重试提示。
        loadSecret()
        credentialIssue = failure
      }
    }
  }
  private func save(allowInteraction: Bool) {
    guard !allowInteraction, credentialSave == nil, credentialRead == nil, !isMaintainingCredential, !testing,
      ownerEpoch == store.identityEpoch, store.managingConfigurationAvailable
    else {
      error = appText("provider_settings.identity_changed_settings_are_use_4e7d55399")
      return
    }
    draft.name = draft.name.trimmingCharacters(in: .whitespacesAndNewlines)
    draft.endpoint = draft.endpoint.trimmingCharacters(in: .whitespacesAndNewlines)
    if let issue = SettingsValidation.providerIssue(draft, original: original, isNew: isNew, providers: store.providers) {
      error = issue
      return
    }
    guard canSendCurrentCredential() else { return }
    let changed = secretChanged
    guard changed else {
      commit(draft, credentialID: nil)
      return
    }
    guard (draft.credentialRevision ?? 0) < Int.max else {
      error = appText("provider_settings.documented_version_available_643ca4860")
      return
    }
    let attempt = UUID()
    let token = secret
    let id = plannedCredentialID ?? UUID().uuidString
    let revision = store.configRevision
    let epoch = store.identityEpoch
    let submittedDraft = draft
    var update = draft
    update.credentialID = id
    update.credentialRevision = (update.credentialRevision ?? 0) + 1
    let value = update
    plannedCredentialID = nil
    credentialSave = attempt
    error = ""
    DispatchQueue.global(qos: .userInitiated).async {
      let result = writeCredential(id, token, allowInteraction: allowInteraction)
      DispatchQueue.main.async {
        guard credentialSave == attempt, store.identityEpoch == epoch else {
          if case .success = result { discardStagedCredential(id) }
          return
        }
        credentialSave = nil
        guard store.configRevision == revision, draft == submittedDraft, secret == token else {
          error = appText("provider_settings.configuration_changed_090ab53ab")
          if case .success = result { discardStagedCredential(id) }
          return
        }
        if case .failure(let issue) = result {
          error = credentialSaveMessage(issue)
          return
        }
        commit(value, credentialID: id)
      }
    }
  }
  private func credentialSaveMessage(_ issue: ModelCredentialError) -> String {
    if issue.requiresAuthorization {
      return appText("provider_settings.key_string_22e353663")
    }
    switch issue {
    case .unavailable(let status) where status == errSecNoSuchKeychain || status == errSecNoDefaultKeychain:
      return appText("provider_settings.could_find_valid_login_0a2505235")
    case .unavailable(let status) where status == errSecDatabaseLocked:
      return appText("provider_settings.login_key_string_3213b9d85")
    case .cancelled:
      return appText("provider_settings.key_string_authorization_559617e5d")
    case .denied:
      return appText("provider_settings.key_string_authorized_9d6a3b1c6")
    case .invalid:
      return appText("provider_settings.key_format_incorrect_aad0902fb")
    default:
      return appText("provider_settings.key_saved_a28a2cf08")
    }
  }
  private func commit(_ provider: ProviderProfile, credentialID: String?) {
    if let issue = SettingsValidation.providerIssue(provider, original: original, isNew: isNew, providers: store.providers) {
      error = issue
      if let credentialID { discardStagedCredential(credentialID) }
      return
    }
    let epoch = store.identityEpoch
    let instance = editorInstance
    store.saveProviderConnection(provider, stagedCredential: credentialID) { ok, message in
      if !ok, let credentialID { discardStagedCredential(credentialID) }
      guard store.identityEpoch == epoch, editorInstance == instance else { return }
      if ok {
        guard let saved = store.providers.first(where: { $0.id == provider.id }) else {
          error = appText("provider_settings.provider_not_found_after_saving_060fbe252")
          return
        }
        onSaved(saved)
        onClose()
      } else {
        error = message
      }
    }
  }
  private func discardStagedCredential(_ id: String) {
    let epoch = store.identityEpoch
    let instance = editorInstance
    DispatchQueue.global(qos: .utility).async {
      let removed = saveCredential(id, "", allowInteraction: false)
      guard !removed else { return }
      DispatchQueue.main.async {
        guard store.identityEpoch == epoch, editorInstance == instance else { return }
        error += appText("provider_settings.temporary_certificates_could_5f1ffb504")
      }
    }
  }
  private func remove() {
    guard credentialSave == nil, !isMaintainingCredential, ownerEpoch == store.identityEpoch else { return }
    guard !isNew, store.providers.contains(original) else {
      error = appText("provider_settings.server_changed_75a912017")
      return
    }
    store.deleteConfiguration(provider: original) { ok, message in
      if ok && message.isEmpty { onClose() }
      else { error = message }
    }
  }
  private var isMaintainingCredential: Bool { credentialMigration != nil || credentialDeletion != nil }
}

// 两个编辑器只提供已保存的目标和界面状态，归属与待恢复回合由 C 层从当前配置复核。
protocol SavedCredentialTarget: Equatable {
  var id: String { get }
  var name: String { get }
  var keychainID: String { get }
  var authentication: String? { get }
  var credentialRevision: Int? { get }
  static var credentialSection: String { get }
}

extension ProviderProfile: SavedCredentialTarget { static var credentialSection: String { "providers" } }
extension ModelProfile: SavedCredentialTarget { static var credentialSection: String { "models" } }

struct SavedCredentialActions<Target: SavedCredentialTarget>: View {
  @EnvironmentObject private var store: WorkspaceStore
  let original: Target
  let ownerEpoch: Int64?
  @Binding var editorInstance: UUID
  @Binding var credentialMigration: UUID?
  @Binding var credentialDeletion: UUID?
  @Binding var credentialDeleted: Bool
  @Binding var error: String
  var ready: () -> Bool
  var onMigrated: () -> Void
  var onDeleted: () -> Void
  @State private var commandCredentialAuthorized = false

  private var isModel: Bool { Target.credentialSection == "models" }
  private var control: String { isModel ? "model.key." : "provider.key." }

  var body: some View {
    if original.authentication == "bearer" || ((original.authentication ?? "auto") == "auto" && (original.credentialRevision ?? 0) > 0) {
      if canMigrateCredentialForCommand() {
        Button(appText("provider_settings.move_key_shared_certificate_abee958f8")) { authorizeCredentialMigration(shared: true) }
          .disabled(!canManageSavedCredential)
          .accessibilityIdentifier(control + "authorizeCommand")
      } else if canMigrateModelCredential() {
        Button(appText("provider_settings.migration_key_application_repo_9df623e7a")) { authorizeCredentialMigration(shared: false) }
          .disabled(!canManageSavedCredential)
          .accessibilityIdentifier(control + "migratePrivate")
      } else {
        Text(appText("provider_settings.application_does_af2811995"))
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier(control + "commandSharingUnavailable")
      }
      if commandCredentialAuthorized {
        Text(canMigrateCredentialForCommand() ? appText("provider_settings.moved_shared_evidence_reposito_970511743") : appText("provider_settings.moved_application_certificate__67778888a")).font(.caption)
          .accessibilityIdentifier(control + "commandAuthorized")
      }
      Button(appText("provider_settings.delete_saved_document_5ce318d21"), role: .destructive, action: deleteCredential)
        .disabled(!canManageSavedCredential)
        .accessibilityIdentifier(control + "delete")
    }
  }

  private var credentialMaintenancePending: Bool {
    credentialMigration != nil || credentialDeletion != nil
  }
  private var canManageSavedCredential: Bool {
    !credentialMaintenancePending && !credentialDeleted && ownerEpoch == store.identityEpoch
      && store.managingConfigurationAvailable && !store.busy && ready() && !hasActiveCredentialDependents
  }
  private func authorizeCredentialMigration(shared: Bool) {
    guard canManageSavedCredential, shared ? canMigrateCredentialForCommand() : canMigrateModelCredential()
    else { return }
    let instance = editorInstance
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let target = original
    let alert = NSAlert()
    alert.messageText = shared ? appText("provider.migrate_shared", original.name) : appText("provider.migrate_private", original.name)
    alert.informativeText = shared
      ? appText("provider_settings.migration_copy_714846f8b")
      : appText("provider_settings.migration_copy_25225475c")
    alert.informativeText += appText("provider_settings.only_time_reading_62f91d6eb")
    alert.addButton(withTitle: appText("provider_settings.migration_key_407dda71a"))
    alert.addButton(withTitle: appText("common.cancel"))
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    // 确认只适用于展示时的这一项，等待过程中编辑器或配置变化需重新发起。
    guard alert.runModal() == .alertFirstButtonReturn, canManageSavedCredential,
      editorInstance == instance, store.identityEpoch == epoch, store.configRevision == revision,
      original == target else { return }
    let attempt = UUID()
    credentialMigration = attempt
    commandCredentialAuthorized = false
    error = ""
    performCredentialMaintenance({ reference in
      shared ? migrateCredentialForCommand(reference) : migrateModelCredential(reference)
    }) { [self] status in
      guard credentialMigration == attempt, editorInstance == instance else { return }
      credentialMigration = nil
      guard store.identityEpoch == epoch, store.configRevision == revision, ready(), let status else { return }
      commandCredentialAuthorized = status == errSecSuccess
      switch status {
      case errSecSuccess: error = ""; onMigrated()
      case errSecUserCanceled: error = appText("provider_settings.keychain_authorization_canceled_f84aaffa9")
      case errSecItemNotFound: error = appText("provider_settings.save_api_key_a86d298a0")
      case errSecDuplicateItem: error = appText("provider_settings.there_different_keys_e1f9e19aa")
      case errSecMissingEntitlement: error = appText("provider_settings.application_authorized_dc7b5da54")
      case errSecNoSuchKeychain, errSecNoDefaultKeychain: error = appText("provider_settings.find_available_login_key_3348450ba")
      case errSecDatabaseLocked: error = appText("provider_settings.login_key_string_0d60cf1a4")
      default: error = appText("provider_settings.key_migration_failed_old_f37cfc0dd", "\(status)")
      }
    }
  }
  private var hasActiveCredentialDependents: Bool {
    isModel ? store.modelInUse(original.id) : store.providerInUse(original.id)
  }

  private func deleteCredential() {
    guard canManageSavedCredential else { return }
    let instance = editorInstance
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let target = original
    let alert = NSAlert()
    alert.messageText = appText("provider.remove_key", original.name)
    alert.informativeText = isModel ? appText("provider.remove_model_key_effect") : appText("provider.remove_key_effect")
    alert.addButton(withTitle: appText("provider_settings.delete_certificate_e8adf5e14"))
    alert.addButton(withTitle: appText("common.cancel"))
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    guard alert.runModal() == .alertFirstButtonReturn, canManageSavedCredential,
      editorInstance == instance, store.identityEpoch == epoch, store.configRevision == revision,
      original == target else { return }
    let attempt = UUID()
    credentialDeletion = attempt
    commandCredentialAuthorized = false
    error = ""
    performCredentialMaintenance({ reference in
      deleteProviderCredential(reference) ? errSecSuccess : errSecNotAvailable
    }) { [self] status in
      guard credentialDeletion == attempt, editorInstance == instance else { return }
      credentialDeletion = nil
      guard store.identityEpoch == epoch, store.configRevision == revision, ready(), let status else { return }
      guard status == errSecSuccess else {
        error = appText("provider_settings.possible_9b23ba409")
        return
      }
      credentialDeleted = true
      onDeleted()
    }
  }

  private func performCredentialMaintenance(
    _ action: @escaping (String) -> OSStatus, completion: @escaping (OSStatus?) -> Void
  ) {
    let reference = original.keychainID
    let epoch = store.identityEpoch
    let revision = store.configRevision
    guard let worker = store.configurationWorker ?? store.handle, let principal = store.currentIdentity?.id,
      let request = try? JSONSerialization.data(withJSONObject: [
        "op": "config.credentialMaintenance", "principal": principal, "section": Target.credentialSection,
        "id": original.id, "reference": reference, "revision": revision
      ]) else {
      error = appText("provider_settings.couldnt_verify_current_identity_connect_9ef00401b")
      completion(nil)
      return
    }
    // 确认之后进入配置队列，不能在核对与操作之间允许第二个编辑器保存。
    let workQueue = store.configurationWorker == nil ? store.queue : store.configurationQueue
    store.configSaving = true
    workQueue.async { [self] in
      let reply = store.decode(dc_workspace_request(worker.raw, String(decoding: request, as: UTF8.self)),
                               as: WorkspaceReply<NoData>.self)
      let status = reply?.ok == true ? action(reference) : nil
      DispatchQueue.main.async { [self] in
        if store.identityEpoch == epoch {
          store.configSaving = false
          if store.configRevision == revision && status == nil {
            error = reply?.error == "credential_retained_or_unavailable"
              ? appText("provider_settings.certificate_still_being_945e566a0")
              : appText("provider_settings.check_identity_connection_9f8887a39")
          }
        }
        completion(status)
      }
    }
  }
}
