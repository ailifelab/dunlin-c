import CDesktop
import AppKit
import SwiftUI

extension View {
  func settingsSheetSurface(_ store: WorkspaceStore) -> some View {
    font(.body)
      .foregroundStyle(store.themeText)
      .tint(store.themeTint)
      .background(store.themeBackground.ignoresSafeArea())
  }
}

struct SettingsValueStyle: LabeledContentStyle {
  func makeBody(configuration: Configuration) -> some View {
    HStack(spacing: 16) {
      configuration.label
      Spacer(minLength: 8)
      configuration.content
    }.frame(minHeight: 26)
  }
}

// A single scrolling column owns the settings page. Embedded groups size to
// their content so they follow the theme without nesting a system Form.
struct SettingsPanel<Content: View>: View {
  @EnvironmentObject private var store: WorkspaceStore
  let title: String
  let content: Content

  init(_ title: String, @ViewBuilder content: () -> Content) {
    self.title = title
    self.content = content()
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text(title).font(.headline).accessibilityAddTraits(.isHeader)
      content
    }
    .frame(maxWidth: .infinity, alignment: .leading)
    .padding(18)
    .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12, style: .continuous))
  }
}

struct SettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  private struct Editor: Identifiable {
    enum Target {
      case model(ModelProfile, String)
      case provider(ProviderProfile)
    }
    let id = UUID()
    let target: Target
    let isNew: Bool
  }
  @State private var editor: Editor?
  @State private var savedConnection: SavedConnection?
  @StateObject private var modelCatalog = SettingsModelCatalog()
  @State private var requestedCatalog: SettingsModelCatalog.Key?
  @State private var scheduledCheck: (id: UUID, key: SettingsModelCatalog.Key)?
  @State private var contextStrategies = false
  @State private var catalogTitle: CatalogHeading?
  @State private var selectedModel: String?
  @State private var focusedRow: String?
  @State private var shownSection = ""
  @State private var editorDirty = false
  @State private var confirmLeaving = false
  @State private var pendingSection: String?
  @State private var pendingProvider: ProviderProfile?
  private var currentSection: String { shownSection.isEmpty ? store.settingsSection : shownSection }
  private var canEditDuringRun: Bool { ["模型", "服务商", "授权记录", "身份与家庭"].contains(currentSection) }
  // 用同一判定控制整页禁用和提示。工作区核对可能需要用户回到主窗口处理。
  private var editingBlockReason: String? {
    if store.workspaceTransitioning {
      if store.deletingChats { return appText("settings.deletes_chats_continue_1b5a71443") }
      if store.workspaceSaving { return appText("settings.saves_working_area_a2b655e0a") }
      if store.workspacePlanning { return appText("settings.checking_workspace_wait_2f3a25794") }
      if store.workspaceReview?.canApply == false {
        return appText("settings.changes_workspace_70952cc89")
      }
      return appText("settings.workspace_changes_pending_426ee2370")
    }
    if store.creatingChat { return appText("settings.creates_chat_after_which_9f7edc68a") }
    if store.switchingModel { return appText("settings.switches_model_22bfcbce8") }
    if store.busy && !canEditDuringRun {
      return store.hasChatRuns ? appText("settings.chat_missions_progress_06a5fd6fa") : appText("settings.application_processing_other_o_2de260a4a")
    }
    return nil
  }
  // 以下页面还会根据配置状态自行禁用控件，不扩大整页的禁用范围。
  private var configurationNotice: String? {
    let isModelPage = currentSection == "模型" || currentSection == "服务商"
    if isModelPage && store.configSaving { return appText("settings.saves_configuration_aec3b4fd5") }
    if (isModelPage || currentSection == "远程主机" || currentSection == "MCP 工具") && !store.configurationReady {
      return appText("settings.local_configuration_ready_47f825923")
    }
    return nil
  }
  private let sidebarInset: CGFloat = 10
  private let sidebarRowInset: CGFloat = 10
  private let builtInSections = [
    "通用", "身份与家庭", "命令执行环境", "远程主机", "服务商",
    "模型", "上下文压缩", "导入配置", "Skills", "插件",
    "DSH 兼容环境", "MCP 工具", "商店与来源", "网页搜索", "外观",
    "授权记录", "权限与数据", "语音与视频", "记忆与知识库", "聊天检索",
    "运行轨迹",
  ]

  private var sidebarSections: [(id: String, title: String)] {
    builtInSections.map { ($0, appLabel($0)) } + store.pluginPages.filter { $0.contribution.kind == "settings" }.map {
      ("plugin:" + $0.id, $0.contribution.title ?? $0.package)
    }
  }

  var body: some View {
    let blockReason = editingBlockReason
    HStack(spacing: 0) {
      VStack(alignment: .leading, spacing: 20) {
        Text(appText("settings.title")).font(.title2.weight(.semibold)).padding(.horizontal, sidebarInset + sidebarRowInset).padding(
          .top, 24)
        ScrollViewReader { proxy in
          ScrollView {
            VStack(spacing:2) {
              ForEach(sidebarSections, id: \.id) { section in
                settingsSidebarButton(section.title, id: section.id)
              }
            }.padding(.horizontal, sidebarInset)
          }.scrollIndicators(.hidden)
            .onChange(of:currentSection) {_,value in proxy.scrollTo(value)}
            .onMoveCommand {direction in
              let sections = sidebarSections
              guard let index = sections.firstIndex(where: { $0.id == currentSection }) else { return }
              if direction == .down,index+1<sections.count {requestNavigation(sections[index+1].id)}
              if direction == .up,index>0 {requestNavigation(sections[index-1].id)}
            }
        }
        Text("Dunlin Copilot").font(.caption).foregroundStyle(.secondary)
          .padding(.horizontal, sidebarInset + sidebarRowInset).padding(.bottom, 20)
      }.frame(width: 224).background {SidebarBackdrop().ignoresSafeArea()}
      ScrollViewReader { proxy in
        ScrollView {
          VStack(alignment: .leading, spacing: 20) {
            sectionHeader
            content.id(store.identityEpoch).disabled(blockReason != nil)
          }
          .frame(maxWidth: 920, alignment: .leading)
          .padding(24)
          .frame(maxWidth: .infinity)
          .id("settings.top")
        }
        .onChange(of: currentSection) { _, _ in proxy.scrollTo("settings.top", anchor: .top) }
        .onChange(of: contentTitle) { _, _ in proxy.scrollTo("settings.top", anchor: .top) }
        .onChange(of: focusedRow) { _, id in
          guard let id else { return }
          proxy.scrollTo(id, anchor: id == "settings.catalog" ? .top : .center)
          focusedRow = nil
        }
        .onChange(of: savedConnection?.id) { _, value in
          if value != nil { proxy.scrollTo("settings.top", anchor: .top) }
        }
      }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .safeAreaInset(edge: .top, spacing: 0) {
          if let reason = blockReason ?? configurationNotice {
            Label(reason, systemImage: "info.circle")
              .font(.callout).fixedSize(horizontal: false, vertical: true)
              .frame(maxWidth: .infinity, alignment: .leading)
              .padding(.horizontal, 24).padding(.vertical, 10)
              .background(store.themeSurface)
              .accessibilityIdentifier("settings.editing-unavailable")
          }
        }
        .background { PluginAppearanceBackdrop(conversation: false) }
    }.frame(minWidth: 940, idealWidth: 1360, minHeight: 620, idealHeight: 830)
    .preferredColorScheme(
      store.themeScheme
    )
    .font(.body)
    .foregroundStyle(store.themeText)
    .tint(store.themeTint)
    .environment(\.chatHTMLPalette,store.themeHTMLPalette)
    .environmentObject(modelCatalog)
    .onAppear { migrateCommandEnvironmentSection(); shownSection = store.settingsSection }
    .task(id: store.effortEditorRequest?.model) {
      guard let request = store.effortEditorRequest else { return }
      store.effortEditorRequest = nil
      // 已打开的编辑器保留自己的未保存内容，不能由聊天快捷入口直接覆盖。
      guard request.epoch == store.identityEpoch, store.settingsSection == "模型", editor == nil,
            editingBlockReason == nil, store.configurationReady, !store.configSaving,
            let profile = store.profiles.first(where: { $0.id == request.model }) else { return }
      if currentSection != "模型" { applyNavigation("模型", provider: nil) }
      editor = Editor(target: .model(profile, "reasoning"), isNew: false)
    }
    .task(id: automaticCheckID) { await checkSavedDirectory() }
    .onChange(of: store.providers) { _, _ in reconcileCatalog() }
    .onChange(of: store.profiles) { _, _ in reconcileCatalog() }
    .onDisappear {
      requestedCatalog = nil
      scheduledCheck = nil
      savedConnection = nil
      modelCatalog.clear()
    }
    .onChange(of: store.settingsSection) { _, value in
      if value != currentSection { requestNavigation(value) }
    }
    .sheet(item: $editor) { item in
      editorContent(item)
        .environmentObject(modelCatalog)
        .padding(22)
        .frame(minWidth: 670, idealWidth: 760, minHeight: 500, idealHeight: 620)
        .settingsSheetSurface(store)
        .interactiveDismissDisabled(editorDirty || store.configSaving)
        .confirmationDialog(appText("settings.giving_up_unsaved_changes_aea9d6b5b"), isPresented: $confirmLeaving) {
          Button(appText("settings.discard_changes_ef804eda9"), role: .destructive) {
            if let section = pendingSection { applyNavigation(section, provider: pendingProvider) }
          }
          Button(appText("settings.continue_editing_fd4b9e3b6"), role: .cancel) {
            pendingSection = nil
            pendingProvider = nil
            store.settingsSection = currentSection
          }
        }
    }
    .onChange(of: store.theme) { _, _ in store.saveSettings() }
    .onChange(of: store.showReasoning) { _, _ in store.saveSettings() }
    .onChange(of: store.generalPreferences) { _, _ in store.saveSettings() }
    .onChange(of: store.identityEpoch) { _, _ in
      editor = nil
      selectedModel = nil
      focusedRow = nil
      requestedCatalog = nil
      scheduledCheck = nil
      modelCatalog.clear()
      savedConnection = nil
      editorDirty = false
      pendingSection = nil
      pendingProvider = nil
      confirmLeaving = false
      shownSection = store.settingsSection
    }
    .onChange(of: store.knowledgePreferences) { _, _ in store.saveSettings() }
    .onChange(of: store.contextPreferences) { _, _ in store.saveSettings() }
  }
  @ViewBuilder private func editorContent(_ item: Editor) -> some View {
    switch item.target {
    case .model(let profile, let page):
      ModelEditor(profile: profile, page: page, isNew: item.isNew,
        onEditProvider: { requestNavigation("服务商", provider: $0) },
        onDirtyChange: { if editor?.id == item.id { editorDirty = $0 } },
        onSaved: { saved in
          guard editor?.id == item.id else { return }
          selectedModel = saved.id
          savedConnection = SavedConnection(target: .model(saved), epoch: store.identityEpoch)
          closeEditor(item)
        }, onClose: { closeEditor(item) })
    case .provider(let provider):
      if provider.isAccountConnection {
        ProviderAccountDetails(provider: provider, onSaved: { value in
          guard editor?.id == item.id else { return }
          providerSaved(value)
          closeEditor(item)
        }, onClose: { closeEditor(item) })
      } else {
        ProviderEditor(provider: provider, isNew: item.isNew,
          onDirtyChange: { if editor?.id == item.id { editorDirty = $0 } },
          onSaved: { if editor?.id == item.id { providerSaved($0) } },
          onClose: { closeEditor(item) })
      }
    }
  }
  private func closeEditor(_ item: Editor) {
    guard editor?.id == item.id else { return }
    editorDirty = false
    pendingSection = nil
    pendingProvider = nil
    confirmLeaving = false
    editor = nil
  }
  private func providerSaved(_ provider: ProviderProfile) {
    savedConnection = SavedConnection(target: .provider(provider), epoch: store.identityEpoch)
  }
  private func requestNavigation(_ section: String, provider: ProviderProfile? = nil) {
    if editor != nil && editorDirty {
      pendingSection = section
      pendingProvider = provider
      confirmLeaving = true
    } else { applyNavigation(section, provider: provider) }
  }
  private func applyNavigation(_ section: String, provider: ProviderProfile?) {
    editor = provider.map { Editor(target: .provider($0), isNew: false) }
    if section != "模型" { requestedCatalog = nil }
    selectedModel = nil
    focusedRow = nil
    editorDirty = false
    pendingSection = nil
    pendingProvider = nil
    shownSection = section
    store.settingsSection = section
    contextStrategies = false
    if section != "记忆与知识库" { store.knowledgePage = .overview }
    if section != "插件" { store.pluginSettingsPage = .inventory }
    store.saveSettings()
  }
  private func settingsSidebarButton(_ title:String,id:String)->some View {
    Button {requestNavigation(id)} label: {
      Text(title).font(.body.weight(currentSection==id ? .semibold:.regular))
        .foregroundStyle(store.themeText).frame(maxWidth:.infinity,alignment:.leading)
        .padding(.horizontal, sidebarRowInset).padding(.vertical, 4).frame(minHeight: 28)
        .background(currentSection==id ? store.themeTint.opacity(0.16):Color.clear,in:RoundedRectangle(cornerRadius:8))
        .contentShape(Rectangle())
    }.buttonStyle(.plain).id(id).accessibilityAddTraits(currentSection==id ? .isSelected:[])
  }
  @ViewBuilder private var sectionHeader: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text(contentTitle).font(.title.weight(.semibold)).accessibilityAddTraits(.isHeader)
      Text(subtitle).font(.callout).foregroundStyle(store.themeSecondary).fixedSize(horizontal: false, vertical: true)
      if currentSection == "通用" || currentSection == "权限与数据" {
        Text(appText("settings.change_permissions_chat_b2564df7f"))
          .font(.callout).fixedSize(horizontal: false, vertical: true)
          .help(appText("settings.opens_permission_menu_next_95bc44a29"))
          .accessibilityIdentifier("settings.permission-guidance")
      }
    }
    Divider()
    if let saved = savedConnection, let key = savedKey, currentSection == "模型" || currentSection == "服务商" {
      SavedConnectionView(saved: saved, key: key,
        wasScheduled: scheduledCheck?.id == saved.id && scheduledCheck?.key == key, choose: {
        guard savedConnection?.id == saved.id, savedKey == key, modelCatalog.canOpenDirectory(key) else { return }
        if currentSection != "模型" { applyNavigation("模型", provider: nil) }
        requestedCatalog = key
      }, retry: {
        guard savedConnection?.id == saved.id, savedKey == key, !modelCatalog.loading(key) else { return }
        modelCatalog.discard(key)
        savedConnection = SavedConnection(target: saved.target, epoch: saved.epoch)
      }, dismiss: { savedConnection = nil })
    }
  }

  private var savedKey: SettingsModelCatalog.Key? {
    guard let saved = savedConnection, saved.epoch == store.identityEpoch,
      saved.target.matches(store.profiles, store.providers) else { return nil }
    return SettingsModelCatalog.Key(saved.profile, epoch: saved.epoch, providers: store.providers)
  }
  private var automaticCheckID: UUID? {
    guard let saved = savedConnection, let key = savedKey else { return nil }
    // 同一连接的回执可以交给更新的表单。忙闲切换不能重试已经失败的检查。
    if let previous = scheduledCheck, previous.key == key,
      previous.id == saved.id || modelCatalog.loading(key) { return previous.id }
    return !store.busy && !store.hasChatRuns && store.managingConfigurationAvailable ? saved.id : nil
  }
  private func reconcileCatalog() {
    modelCatalog.reconcile(epoch: store.identityEpoch, providers: store.providers, models: store.profiles)
    if savedKey == nil { savedConnection = nil }
  }

  // 任务属于设置窗口。切换栏目或展开目录不打断请求，保存已选模型也不重新读取凭据。
  @MainActor private func checkSavedDirectory() async {
    guard !Task.isCancelled, let saved = savedConnection, automaticCheckID == saved.id,
      scheduledCheck?.id != saved.id, let key = savedKey else { return }
    scheduledCheck = (saved.id, key)
    guard let request = modelCatalog.begin(key) else { return }
    let callback = Callbacks(), directory = store.directory, profile = saved.profile
    let reply = await withTaskCancellationHandler {
      await Task.detached(priority: .utility) {
        fetchNativeModelInventory(profile: profile, directory: directory,
          secret: nil, cancellation: callback, allowAccountRefresh: false)
      }.value
    } onCancel: { callback.cancel() }
    guard !Task.isCancelled, !callback.isCancelled(), let latest = savedConnection, savedKey == key else {
      modelCatalog.cancel(request)
      return
    }
    scheduledCheck = (latest.id, key)
    modelCatalog.finish(request, reply)
  }

  private var contentTitle: String {
    if currentSection == "导入配置", store.configImportPlan != nil { return appText("skills.confirm_import_4a8d6841b") }
    if currentSection == "上下文压缩",contextStrategies {return appText("settings.compression_policy_97d3608c7")}
    if currentSection == "插件",store.pluginSettingsPage != .inventory {return appText("extensions.error_log_7918957c1")}
    if currentSection.hasPrefix("plugin:"),let page=store.pluginPages.first(where:{"plugin:"+$0.id == currentSection}) {return page.contribution.title ?? page.package}
    if currentSection == "记忆与知识库" {return store.knowledgePage.title}
    if currentSection == "商店与来源",let catalogTitle{return catalogTitle.title}
    if currentSection == "外观" { return appText("settings.appearance_skin_e2b393d2b") }
    return appLabel(currentSection)
  }
  private var subtitle: String {
    switch currentSection {
    case "插件": return store.pluginSettingsPage == .inventory ? appText("settings.manage_downloaded_plugins_stan_1eac9c46d"):appText("settings.plugin_failure_source_processi_7de25e52e")
    case "模型":
      return appText("settings.adds_edits_chat_model_9a6bd4c70")
    case "DSH 兼容环境": return appText("settings.start_demand_detect_208e6ca5d")
    case "语音与视频": return appText("settings.select_device_ai_service_779911a6a")
    case "授权记录": return (store.currentIdentity?.interfaceName ?? appText("skills.identity_febfae60a")) + appText("settings.only_permissions_confirmed_dunlin_chats_b4f040676")
    case "通用": return appText("settings.sets_default_behaviour_2fd7ba406")
    case "服务商": return appText("settings.manage_service_address_protoco_8e078c052")
    case "外观": return appText("settings.select_overall_appearance_thir_6eb74950e")
    case "远程主机": return appText("settings.registers_ssh_target_f2e6e2e86")
    case "命令执行环境": return appText("settings.view_component_status_3fa07bebe")
    case "身份与家庭": return appText("settings.each_identity_independent_604a93c13")
    case "上下文压缩": return contextStrategies ? appText("settings.select_strategy_appropriate_984a8fb79") : appText("settings.controls_how_history_organized_05aab1922")
    case "导入配置":
      if store.configImportPlan != nil {
        return store.configImportFilename + appText("settings.connection_61492287d")
      }
      return appText("settings.generates_draft_dunlin_configu_ca234c517")
    case "聊天检索": return appText("settings.create_local_indexes_95ce875b4")
    case "Skills": return appText("settings.manage_downloaded_skills_defau_e105212ec")
    case "商店与来源":
      switch catalogTitle {
      case .store: return appText("settings.skills_tool_plugins_skin_c6c1803a1")
      case .plugins: return appText("settings.select_tool_see_b2d7398f0")
      case .sources: return appText("settings.manages_directory_addresses_718054968")
      case .themes: return appText("settings.browses_desktop_appearance_pro_3eb0840a1")
      default: return appText("settings.version_source_operational_req_1cf6b8b0e")
      }
    case "记忆与知识库": return store.knowledgePage == .documents ? appText("settings.add_searchable_information_85be3c011") : (store.currentIdentity?.interfaceName ?? appText("skills.identity_febfae60a")) + appText("settings.personal_information_ab0fd56ce")
    case "MCP 工具": return appText("settings.manage_how_tool_server_e9d4bb8c3")
    case "网页搜索": return appText("settings.manages_exa_search_connection_565032d88")
    case "权限与数据": return appText("settings.manage_local_files_chat_archiv_566c308bb")
    case "运行轨迹": return appText("settings.sets_how_keep_8cbfb6542")
    default: return appText("settings.manages_settings_3cd71c2c5")
    }
  }
  private var commandEnvironmentSettings: some View {
    SettingsCommandEnvironment()
  }
  private func migrateCommandEnvironmentSection() {
    if store.settingsSection == "命令运行环境" { store.settingsSection = "命令执行环境" }
  }

  @ViewBuilder private var content: some View {
    if currentSection.hasPrefix("plugin:") {
      PluginPageView(pageID:String(currentSection.dropFirst(7)), showsTitle:false)
    } else { switch currentSection {
    case "远程主机": RemoteHostsSettingsView()
    case "命令执行环境": commandEnvironmentSettings
    case "语音与视频": MediaSettingsView()
    case "身份与家庭": IdentitiesSettings()
    case "插件":
      switch store.pluginSettingsPage {
      case .inventory:
        ExtensionsView(onLogs: { store.pluginSettingsPage = .faultLog(nil) })
      case let .faultLog(faultID):
        PluginFaultLogView(onBack: { store.pluginSettingsPage = .inventory }, initialFaultID: faultID)
          .id(faultID)
      }
    case "DSH 兼容环境": CompatibilityView()
    case "MCP 工具": MCPSettingsView()
    case "网页搜索": WebSearchSettingsView()
    case "Skills": SkillsView(scope: "global", scopeID: "")
    case "上下文压缩":
      if contextStrategies {ContextStrategiesView(goBack:{contextStrategies=false})}
      else {ContextSettingsView(openStrategies:{contextStrategies=true})}
    case "运行轨迹": TrajectorySettingsView()
    case "商店与来源":
      CatalogView(onTitleChange:{catalogTitle=$0})
    case "模型":
      ProviderConfigurationView(reveal: $selectedModel, focus: $focusedRow, requestedCatalog: $requestedCatalog,
        preferredProvider: savedKey?.providerID, edit: { model, page, isNew in
        editor = Editor(target: .model(model, page), isNew: isNew)
      }, providerSaved: providerSaved)
        .disabled(!store.configurationReady || store.configSaving)
    case "服务商":
      ProviderSettingsView(saved: savedConnection, focus: $focusedRow, edit: { value, isNew in
        editor = Editor(target: .provider(value), isNew: isNew)
      }, onSaved: providerSaved)
    case "通用":
      GeneralSettingsView()
    case "外观":
      AppearanceSettingsView()
    case "导入配置":
      if let plan = store.configImportPlan {
        ConfigImportView(plan: plan).id(plan.id)
      } else {
        VStack(alignment:.leading,spacing:24) {
          HStack(spacing:14) {
            Image(systemName:"doc.text").font(.title2)
            VStack(alignment:.leading,spacing:5){
              Text(store.configImportFilename.isEmpty ? appText("settings.select_static_profile_fdef2fd1d") : store.configImportFilename).font(.headline)
              Text(appText("settings.json_yaml_preview_local_config_79b60ae55")).foregroundStyle(.secondary)
            }
            Spacer()
            Button(store.configImportFilename.isEmpty ? appText("settings.select_profile_447cdaed7") : appText("settings.change_file_c28bbbfa5"),action:store.importModel)
              .accessibilityIdentifier("config.import")
          }.padding(20).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
          if let review=store.configImportReview {
            Text(appText("settings.import_time_c79ed3dcd")).font(.headline)
            VStack(alignment:.leading,spacing:14) {
              LabeledContent(appText("settings.providers"),value:appText("settings.text_a767bf883", "\(review.providers.count)")+review.providers.map(\.name).joined(separator: appText("common.list_separator")))
              Divider()
              LabeledContent(appText("settings.models"),value:appText("settings.text_a767bf883", "\(review.models.count)")+review.models.map(\.name).joined(separator: appText("common.list_separator")))
              Divider()
              LabeledContent(appText("settings.default_model_1e2933c6b"),value:appText("settings.keep_selection_9b97f7d36"))
            }.padding(20).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
            if !review.warnings.isEmpty {
              VStack(alignment:.leading,spacing:8) {
                Label(appText("config_import.import_description_4cb2c8c43"),systemImage:"info.circle").font(.headline)
                ForEach(Array(review.warnings.enumerated()),id:\.offset){_,warning in Text(configImportWarning(warning))}
              }.padding(18).frame(maxWidth:.infinity,alignment:.leading).background(Color.orange.opacity(0.09),in:RoundedRectangle(cornerRadius:10))
            }
            HStack {Spacer();Button(appText("common.cancel"),action:store.resetImportReview)
              Button(appText("settings.check_field_map_e1159d6a3")){store.configImportPlan=review}.buttonStyle(.borderedProminent).accessibilityIdentifier("config.import.review")
            }
          }
          if !store.configImportIssue.isEmpty {
            VStack(alignment:.leading,spacing:8) {
              Label(appText("settings.configuration_needs_processed_23f14b972"),systemImage:"exclamationmark.triangle").font(.headline)
              Text(store.configImportIssue).textSelection(.enabled)
            }.padding(18).frame(maxWidth:.infinity,alignment:.leading).background(Color.orange.opacity(0.12),in:RoundedRectangle(cornerRadius:10))
          } else if store.configImportReview==nil {
            Text(store.importedModelCount.map { appText("config_registry.new_models_imported_7a66fe48b", "\($0)") } ?? appText("settings.select_file_check_6f2b66844")).foregroundStyle(.secondary)
          }
        }
      }
    case "授权记录": GrantSettings()
    case "权限与数据": DataSettingsView()
    case "聊天检索": IndexSettingsView()
    case "记忆与知识库": KnowledgeView()
    default:
      Form {
        Section(appText("settings.dsh")) {
          LabeledContent(appText("settings_command_environment.status_82b7cf40b"), value: appText("extensions.unopened_3cffa9757"))
          Text(appText("settings.select_settings_item_d83f93dc6")).foregroundStyle(.secondary)
        }
      }.formStyle(.grouped)
    }
  }
  }
}
private struct ModelEffortEditor: View {
  @Binding var model: ModelProfile
  private let standard = ["low", "medium", "high"]
  var body: some View {
    let choices = model.availableEfforts
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text(appText("settings.strength_supported_3c6737dd9")).font(.headline)
        Spacer()
        Button(appText("settings.select_low_medium_high_eb8011b0e")) {
          model.declareEfforts(standard, enabled: true)
        }
        .disabled(standard.allSatisfy(choices.contains))
        .accessibilityIdentifier("model.effort.standard")
      }
      Text(appText("settings.hand_filling_model_indicates_b80802a57"))
        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      // 档位最多八个。使用普通网格，弹出菜单和表单滚动时避免辅助功能节点被回收。
      let levels = model.declarableEfforts
      Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 10) {
        ForEach(0..<((levels.count + 3) / 4), id: \.self) { row in
          GridRow {
            ForEach(Array(levels.dropFirst(row * 4).prefix(4)), id: \.self) { value in
              Toggle(isOn: Binding(get: { model.availableEfforts.contains(value) },
                                   set: { model.declareEfforts([value], enabled: $0) })) {
                HStack(spacing: 5) {
                  Text(effortLabel(value))
                  Text(value).font(.caption.monospaced()).foregroundStyle(.secondary)
                }
              }
              .toggleStyle(.checkbox)
              .frame(maxWidth: .infinity, alignment: .leading)
              .accessibilityIdentifier("model.effort." + value)
            }
          }
        }
      }
      if model.protocolName == "chat" {
        Toggle(appText("settings.support_independent_thinking_s_319270ccc"), isOn: Binding(
          get: { model.thinkingToggleSupported == true },
          set: { value in
            model.thinkingToggleSupported = value
            if !value { model.enableThinking = nil }
          }))
          .accessibilityIdentifier("model.effort.toggle")
      }
    }.padding(.vertical, 4)
    Picker(appText("common.reasoning_effort"), selection: Binding(
      get: { model.selectedThinkingControl }, set: { model.setThinkingControl($0) })) {
      ForEach(choices, id: \.self) { Text(effortLabel($0)).tag($0) }
    }
    .disabled(choices.count <= 1)
    .accessibilityIdentifier("model.reasoningEffort")
    .help(appText("settings.save_then_switch_310b0c509"))
  }
}

struct ModelEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  let page: String
  let isNew: Bool
  let onSaved: (ModelProfile) -> Void
  let onClose: () -> Void
  let onEditProvider: (ProviderProfile) -> Void
  let onDirtyChange: (Bool) -> Void
  @State private var draft: ModelProfile
  @State private var beforeModelIDChange: ModelProfile?
  @State private var nameWasEdited = false
  @State private var secret = ""
  @State private var secretTarget: EditorCredentialTarget?
  @State private var originalSecret: String?
  @State private var confirmedDestination: String?
  @State private var requestedCapabilities = false
  @State private var credentialLoaded = false
  @State private var credentialRead: UUID?
  @State private var credentialReadIssue: ModelCredentialError?
  @State private var credentialSave: UUID?
  @State private var credentialMigration: UUID?
  @State private var credentialDeletion: UUID?
  @State private var credentialDeleted = false
  private var isMaintainingCredential: Bool { credentialMigration != nil || credentialDeletion != nil }
  @State private var editorInstance = UUID()
  @State private var original: ModelProfile
  @State private var error = ""
  @State private var ownerEpoch: Int64?
  @State private var warning = ""
  @State private var deploymentVisible = false
  @State private var manualCapabilityOverride: Bool
  @State private var capabilityDetailsVisible = false
  @State private var deploymentReview: ModelDeploymentReview?
  @State private var deploymentConfirmationWorking = false
  @State private var deploymentConfirmationStatus = ""
  @State private var budgetNotice = ""
  @State private var budgetInput: String?
  @State private var planningInput: String?
  private var invalidBudgetInput: Bool {
    (budgetInput.map { Int($0) == nil } ?? false)
      || (planningInput.map { value in
        guard let number = Int(value) else { return true }
        return !(0...Int(Int32.max)).contains(number)
      } ?? false)
  }
  @State private var chatBudgetEnabled = true
  @State private var budgetPreview: ChatBudgetPreview?
  @State private var budgetPreviewResultKey: ChatBudgetPreviewKey?
  @State private var budgetPreviewRequest = UUID()
  @State private var budgetPreviewWork: DispatchWorkItem?
  @State private var budgetPreviewLoading = false
  @State private var budgetPreviewIssue = ""
  @State private var budgetPreviewVisible = false
  @State private var budgetPreviewRawRequest: String?
  @State private var budgetPreviewPlanningInput: Int?
  @State private var referencePrice: ModelReferencePrice?
  @State private var referencePriceTask: Task<Void, Never>?
  @State private var referencePriceRequest = UUID()
  @State private var referencePriceLoading = false
  @State private var referencePriceIssue = ""
  @State private var referenceApplyWorking = false
  @State private var referenceApplyRequest = UUID()
  @State private var appliedReferenceAdvice: ContextAdviceApplication?
  @State private var appliedReferenceKey: ChatBudgetPreviewKey?
  @State private var appliedReferencePlanningInput: Int?
  @State private var usedReferenceAdvice = false
  @State private var referenceApplicationNeedsRefresh = false
  init(profile: ModelProfile, page: String, isNew: Bool,
    onEditProvider: @escaping (ProviderProfile) -> Void = { _ in },
    onDirtyChange: @escaping (Bool) -> Void = { _ in }, onSaved: @escaping (ModelProfile) -> Void,
    onClose: @escaping () -> Void) {
    _original = State(initialValue: profile)
    _manualCapabilityOverride = State(initialValue: profile.deploymentLimit != nil || profile.outputLimit != nil)
    self.onEditProvider = onEditProvider
    self.onDirtyChange = onDirtyChange
    self.page = page
    self.isNew = isNew
    self.onSaved = onSaved
    self.onClose = onClose
    _draft = State(initialValue: profile)
  }
  private var secretChanged: Bool {
    draft.providerID == nil && draft.authentication != "none" && credentialLoaded && !credentialConflict
      && SettingsValidation.replacesSecret(secret, original: originalSecret)
  }
  private var credentialTarget: EditorCredentialTarget? {
    .init(draft, epoch: store.identityEpoch)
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
    ownerEpoch == store.identityEpoch && destinationAllowed && inventoryRouteCurrent
      && input == (secretChanged ? secret : nil)
  }
  private var needsDestinationConfirmation: Bool {
    draft.providerID == nil && draft.authentication != "none" && !secretChanged && !credentialConflict
      && SettingsValidation.endpoint(draft.endpoint)
      && SettingsValidation.changesOrigin(from: original.endpoint, to: draft.endpoint)
  }
  private var destinationAllowed: Bool {
    !credentialConflict && (!needsDestinationConfirmation || confirmedDestination == draft.endpoint)
  }

  private var hasUnsavedChanges: Bool {
    draft != original || secretChanged || credentialConflict || invalidBudgetInput
  }
  private var inventoryRouteCurrent: Bool {
    guard isNew || store.profiles.contains(original) else { return false }
    return draft.providerID == nil || store.providers.contains { SettingsValidation.belongs(draft, to: $0) }
  }
  private var hasConfigurationLock: Bool { store.modelInUse(draft.id) }
  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      ScrollViewReader { editorScroll in
        HStack {
          Text(isNew ? appText("settings.add_model_168e845a8") : appText("settings.edit_models_1c28fbe36") + original.name)
            .font(.title2.weight(.semibold)).lineLimit(1).accessibilityAddTraits(.isHeader)
            .accessibilityIdentifier("model.editor.title")
          Spacer()
          Button(appText("settings.connection_a5574109f")) { editorScroll.scrollTo("connection", anchor: .top) }.help(appText("settings.go_name_server_14881b791"))
          Button(appText("settings.capacity_budget_0452c3642")) { editorScroll.scrollTo("budget", anchor: .top) }.help(appText("settings.go_context_deployment_0c5fc8bab"))
          Button(appText("settings.intensity_reasoning_tools_d178ba8f1")) { editorScroll.scrollTo("reasoning", anchor: .top) }
            .accessibilityIdentifier("model.jump.reasoning").help(appText("settings.jump_reasoning_strength_b16c5efb9"))
        }
        Form {
          Section(appText("settings.connect_identity_359d3167e")) {
            TextField(isNew ? appText("settings.name_staffing_model_id_8b779fc2a") : appText("chat_schedule.name_d44e9b3d3"), text: Binding(get: { draft.name }, set: editName))
              .accessibilityIdentifier("model.name").id("connection")
              .help(isNew ? appText("settings.enter_name_automatically_3123b413f") : appText("settings.shows_name_097441f25"))
            if isNew {
              Picker(appText("settings.providers"), selection: Binding(
                get: { draft.providerID ?? "" }, set: changeProvider
              )) {
                ForEach(store.providers) { Text($0.name + " · " + ($0.routeID ?? $0.id)).tag($0.id) }
              }.accessibilityIdentifier("model.provider")
                .help(appText("settings.replacement_service_provider_r_dd93b00b4"))
            } else {
              LabeledContent(appText("settings.providers"), value: store.providers.first { $0.id == draft.providerID }?.name ?? appText("deployment_confirmation.independent_connection_18e145c4a"))
                .accessibilityIdentifier("model.provider")
                .help(appText("settings.keep_historical_chat_e5bfe2f33"))
            }
            if draft.providerID == nil {
              TextField(appText("deployment_confirmation.chile_02739d1ba"), text: connectionField(\.endpoint)).accessibilityIdentifier("model.endpoint")
                .help(appText("settings.fill_out_full_service_0b24a4ce8"))
              if draft.authentication == "deepseek-account" {
                Text(appText("settings.deepseek_dsh_special_purpose_a_c3c48c4c8"))
                  .font(.caption).foregroundStyle(.secondary)
              }
            } else {
              LabeledContent(appText("deployment_confirmation.chile_02739d1ba"), value: draft.endpoint).accessibilityIdentifier("model.endpoint")
              LabeledContent(appText("deployment_confirmation.agreements_ab2f31f30"), value: draft.protocolName).accessibilityIdentifier("model.protocol")
              LabeledContent(appText("deployment_confirmation.method_authentication_d1ff8f98b"), value: draft.authentication ?? "auto")
              LabeledContent(appText("settings.evidence_2dfe17d75"), value: draft.authentication == "none" ? appText("provider_settings.authentication_required_41dda397a") : appText("settings.managed_service_providers_3401e7c26"))
                .accessibilityIdentifier("model.key")
              Button(appText("settings.change_service_page_03df9864c")) {
                if let provider = store.providers.first(where: { $0.id == draft.providerID }) { onEditProvider(provider) }
              }.help(appText("settings.edits_address_protocol_2aff58a55"))
            }
            if needsDestinationConfirmation {
              CredentialDestinationConfirmation(address: draft.endpoint, confirmed: $confirmedDestination)
            }
            if credentialConflict { CredentialInputNotice(discard: loadSecret) }
            ModelInventoryField(profile: Binding(get: { draft }, set: chooseInventoryModel),
              secret: secretChanged ? secret : nil, autofillName: autofillName, requestAllowed: inventoryRequestAllowed)
              .disabled(!destinationAllowed || credentialRead != nil || credentialSave != nil || !inventoryRouteCurrent)
            TextField(appText("settings.model_id_manually_available_519bb1687"), text: connectionField(\.model)).accessibilityIdentifier("model.id")
              .help(isNew ? appText("settings.fills_model_id_accepted_478a93a61")
                : appText("settings.case_sensitive_manual_changes__7ee8e0477"))
            if draft.providerID == nil {
              Picker(appText("deployment_confirmation.agreements_ab2f31f30"), selection: connectionField(\.protocolName)) {
                Text("Chat Completions").tag("chat")
                Text("Responses").tag("responses")
                Text(draft.authentication == "deepseek-account" ? "DeepSeek / DSH Messages" : "Anthropic Messages").tag("anthropic")
                Text("Ollama").tag("ollama")
                Text("Gemini").tag("gemini")
              }.accessibilityIdentifier("model.protocol")
                .help(appText("settings.select_interface_format_f632d20fa"))
              SecureField(appText("common.model_api_key"), text: Binding(get: { credentialConflict ? "" : secret }, set: editSecret))
                .accessibilityIdentifier("model.key").disabled(
                  !credentialLoaded || credentialTarget == nil || credentialConflict || credentialRead != nil)
                .help(appText("settings.save_existing_keys_enter_b9b29a1c4"))
              Text(appText("provider_settings.empty_empty_spaces_35bb6652f"))
                .font(.caption).foregroundStyle(.secondary)
              if draft.authentication != "none" {
                Button(appText("provider_settings.read_existing_key_170310dab")) { readExistingSecret(allowInteraction: false) }
                  .disabled(credentialRead != nil || credentialSave != nil || isMaintainingCredential
                    || credentialDeleted || credentialConflict || secretChanged)
                  .accessibilityIdentifier("model.key.read")
                if !isNew && original.providerID == nil && store.profiles.contains(original) {
                  SavedCredentialActions(original: original, ownerEpoch: ownerEpoch, editorInstance: $editorInstance,
                    credentialMigration: $credentialMigration, credentialDeletion: $credentialDeletion,
                    credentialDeleted: $credentialDeleted, error: $error,
                    ready: {
                      store.profiles.contains(original) && credentialSave == nil && credentialRead == nil
                        && !credentialConflict && !secretChanged && draft.hasSameDeploymentRoute(as: original)
                    }, onMigrated: { credentialReadIssue = nil }, onDeleted: { loadSecret() })
                }
                if credentialDeleted {
                  Text(appText("provider_settings.local_certificate_255f66f18")).font(.caption)
                    .accessibilityIdentifier("model.key.deleted")
                }
                if credentialRead != nil {
                  ProgressView(appText("provider_settings.reading_key_7b833c5df")).controlSize(.small)
                }
                if let issue = credentialReadIssue {
                  Text(issue.title).font(.callout).foregroundStyle(.orange)
                }
              }
              if let reference = draft.keyEnvironment, !reference.isEmpty {
                Text(appText("settings.old_configuration_key_referenc_d2dd27243", "\(reference)")).font(.caption).foregroundStyle(
                  .secondary)
              }
              Picker(
                appText("deployment_confirmation.method_authentication_d1ff8f98b"),
                selection: Binding(
                  get: { draft.authentication ?? "auto" }, set: { draft.authentication = $0 })
              ) {
                Text(appText("provider_settings.select_agreement_959b88383")).tag("auto")
                Text(appText("mcpsettings.bearer_token_5359e77b7")).tag("bearer")
                Text(appText("provider_settings.authentication_required_41dda397a")).tag("none")
              }.help(appText("settings.free_local_service_ef35f7732"))
            }

          }
          Section(appText("settings.capacity_budget_0452c3642")) {
            Text(appText("settings.enter_capability_statement_af8e094fc")).font(.headline).id("budget")
            Picker(
              appText("settings.supported_inputs_072bcf48b"),
              selection: Binding(
                get: {
                  draft.inputModalities == nil
                    ? "unknown"
                    : draft.inputModalities?.contains("image") == true ? "image" : "text"
                },
                set: {
                  draft.inputModalities =
                    $0 == "unknown" ? nil : $0 == "image" ? ["text", "image"] : ["text"]
                }
              )
            ) {
              Text(appText("settings.confirmed_10e9fccc0")).tag("unknown")
              Text(appText("settings.text_only_934552786")).tag("text")
              if ["chat", "responses", "anthropic", "gemini"].contains(draft.protocolName) {
                Text(appText("settings.text_pictures_c10ae34e6")).tag("image")
              } else if draft.inputModalities?.contains("image") == true {
                Text(appText("settings.text_pictures_supported_838eeb66d")).tag("image")
              }
            }.disabled(draft.capabilitiesRecord != nil)
              .accessibilityIdentifier("model.input-modalities")
              .help(appText("settings.fill_picture_4410c8dc6"))
            Text(draft.capabilitiesRecord == nil
              ? appText("settings.fill_type_18b945d38")
              : appText("settings.input_capability_derived_220637905"))
              .font(.caption).foregroundStyle(.secondary)
            Divider()
            Text(appText("settings.chat_draft_ad00c0d0f")).font(.headline)
            chatBudgetPreviewSection
            Divider()
            Text(appText("settings.global_modelling_capacity_budg_e44371fb1")).font(.headline)
            if capabilityConnectionMatchesSaved, let record = draft.capabilitiesRecord {
              Text(record.sourceDescription).font(.callout).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("model.capabilities.source")
              DisclosureGroup(appText("settings.source_version_capacity_99aceb956"), isExpanded: $capabilityDetailsVisible) {
                LabeledContent(appText("settings.observation_time_ba39316da"), value: Date(timeIntervalSince1970: Double(record.source.observedAt)).formatted())
                LabeledContent(appText("settings.record_version_12b67e380"), value: "\(draft.capabilitiesRevision?.prefix(8) ?? "")…")
                LabeledContent(appText("local_index_controls.model_version_b5a747629"), value: record.modelRevision ?? appText("deployment_confirmation.services_reported_380d972f8"))
                LabeledContent(appText("settings.tokenizer_version_635e2abde"), value: record.tokenizerRevision ?? appText("settings.services_reported_fbceb2cb2"))
                LabeledContent(appText("deployment_confirmation.protocol_projection_version_1b7fbba22"), value: record.binding.protocolRevision)
                Text(appText("settings.old_observations_continue_f6984ed8e"))
                  .font(.caption).foregroundStyle(.secondary)
              }.accessibilityIdentifier("model.capabilities.details")
                .accessibilityAction { capabilityDetailsVisible.toggle() }
            } else if draft.contextLimit != nil || draft.inputLimit != nil || draft.deploymentLimit != nil {
              Text(appText("settings.these_values_configuration_sta_16bcb26bc"))
                .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("model.capabilities.unverified")
            }
            if draft.capabilityIssue != nil {
              Text(appText("settings.old_service_capacity_record_71f855674"))
                .foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("model.capabilities.stale")
            }
            if let capability = draft.contextLimit {
              let estimated = appSourceKey(draft.contextSource) == "settings.service_returns_input_6f1cdee84"
                || draft.contextSource == "provider-input-limit-conservative"
              LabeledContent(estimated ? appText("settings.conservative_master_window_est_4ccbabb55") : appText("settings.model_master_window_ceiling_62605fb5c"), value: "\(capability) tokens")
            }
            if let inputLimit = draft.knownInputLimit {
              LabeledContent(appText("settings.model_input_limit_87b4b409c"), value: "\(inputLimit) tokens")
                .accessibilityIdentifier("model.inputLimit")
            }
            if draft.contextLimit != nil || draft.knownInputLimit != nil {
              let source = draft.contextSource.map { code in
                switch code {
                case "provider-model-inventory": return appText("settings.service_model_catalogue_statem_a9af5b9ec")
                case "provider-input-limit-conservative": return appText("settings.service_returns_input_6f1cdee84")
                default: return appLabel(code)
                }
              }
              Text(source ?? appText("settings.service_capacity_information_2ced0456d")).font(.caption).foregroundStyle(.secondary)
            }
            DisclosureGroup(appText("settings.deployment_capacity_agreed_res_660b996a0"), isExpanded: $deploymentVisible) {
              Toggle(appText("settings.manual_overwrite_0b7dbd065"), isOn: $manualCapabilityOverride)
                .help(appText("settings.only_additional_restrictions_i_c1089846a"))
                .onChange(of: manualCapabilityOverride) { _, enabled in
                  if !enabled {
                    draft.deploymentLimit = nil
                    draft.outputLimit = nil
                    draft.contextBudget = nil
                  }
                }
              if manualCapabilityOverride {
              TextField(
                appText("settings.deployment_window_ceiling_indi_0e6ae5a0e"),
                value: Binding(
                  get: { draft.deploymentLimit ?? 0 },
                  set: {
                    draft.deploymentLimit = $0 > 0 ? $0 : nil
                    draft.contextBudget = nil
                  }), format: .number
              )
              .accessibilityIdentifier("model.contextLimit")
              TextField(
                appText("settings.deployment_maximum_output_mean_1a575abfa"),
                value: Binding(
                  get: { draft.outputLimit ?? 0 }, set: { draft.outputLimit = $0 > 0 ? $0 : nil }),
                format: .number)
              Text(appText("settings.manual_values_serve_only_71e76c83d")).font(.caption).foregroundStyle(.secondary)
              } else {
                LabeledContent(appText("settings.inventory_window_ceiling_227f70571"), value: draft.contextLimit.map { "\($0) tokens" } ?? appText("common.unknown"))
                LabeledContent(appText("settings.inventory_output_limit_db3d1060f"), value: draft.advertisedOutputLimit.map { "\($0) tokens" } ?? appText("common.unknown"))
                Text(appText("settings.read_model_inventory_70c1b0c74")).font(.caption).foregroundStyle(.secondary)
              }
              TextField(
                appText("settings.protocol_tool_surplus_241e4a7d6"),
                value: Binding(
                  get: { draft.contextReserve ?? 512 },
                  set: {
                    draft.contextReserve = max(0, $0)
                    draft.contextBudget = nil
                  }), format: .number)
              .help(appText("settings.number_tokens_set_7001a42b7"))
              Text(appText("settings.manually_completed_statement_4197f9401")).font(.caption).foregroundStyle(.secondary)
            }
            deploymentConfirmationSection
            Text(chatBudgetEnabled && matchingBudgetPreview != nil
              ? appText("settings.lower_budget_uses_d9fdea6cc")
              : appText("settings.below_only_validation_327528884"))
              .font(.caption).foregroundStyle(.secondary)
            if chatBudgetRangeConflict {
              Text(appText("settings.chat_draft_does_4abf14d50"))
                .foregroundStyle(.orange).textSelection(.enabled)
                .accessibilityIdentifier("model.chatBudget.conflict")
            } else if let range = draft.editorContextRange(
              choice: draft.contextBudget == 0 ? nil : draft.contextBudget, protectedInput: currentProtectedInput) {
              LabeledContent(currentProtectedInput == nil ? appText("settings.global_context_budget_6d65f08b3") : appText("settings.chat_draft_budget_0d2db3b3a"), value: "\(range.selected) tokens")
              if range.maximum > range.minimum {
                Slider(
                  value: Binding(
                    get: { Double(range.selected) },
                    set: { setBudget(Int($0.rounded())) }),
                  in: Double(range.minimum)...Double(range.maximum), step: 1
                )
                .accessibilityIdentifier("model.contextBudget")
              }
              HStack {
                Text("\(range.minimum)")
                Spacer()
                Button(appText("settings.maximum_capacity_use_1e7d703aa", "\(range.maximum)")) {
                  clearReferenceApplication(manualEdit: true)
                  draft.contextBudget = nil
                  budgetInput = nil
                  budgetNotice = ""
                }
                Spacer()
                Text("\(range.maximum)")
              }.font(.caption)
              TextField(
                appText("settings.accurate_budget_value_b261b273a"),
                text: Binding(
                  get: { budgetInput ?? String(range.selected) },
                  set: { value in
                    if let number = Int(value) { setBudget(number) }
                    budgetInput = value
                  }))
                .accessibilityIdentifier("model.contextBudget.precise")
              if budgetInput.map({ Int($0) == nil }) == true {
                Text(appText("settings.enter_valid_integer_planned_903f65561", "\(Int32.max)"))
                  .font(.caption).foregroundStyle(.red)
                  .accessibilityIdentifier("model.contextBudget.invalidInput")
              }
              // 重新估算会清空临时提示，已应用但未保存的状态应与建议回执保持一致。
              if appliedReferenceAdvice != nil {
                Text(appText("settings.cost_proposal_90e6a47c6"))
                  .font(.caption).foregroundStyle(.secondary)
                  .accessibilityIdentifier("model.referenceAdvice.pending")
              } else if !budgetNotice.isEmpty {
                Text(budgetNotice).font(.caption).foregroundStyle(.secondary)
              }
              contextRecommendationSection
              Text(
                appText("settings.output_protocol_ff70a99e9", "\(range.output)", "\(draft.contextReserve ?? 512)")
              ).font(.caption).foregroundStyle(.secondary)
              LabeledContent(
                appText("settings.budget_allocation_12418479a"),
                value:
                  appText("settings.enter_output_residual_99134858b", "\(range.input_budget)", "\(range.output)", "\(draft.contextReserve ?? 512)")
              )
            } else {
              Text(
                draft.hasContextBudgetConflict
                  ? appText("settings.output_agreement_surplus_a4b877097") : appText("settings.overall_window_ceiling_c22e541f8")
              )
              .font(.caption).foregroundStyle(.secondary)
              HStack {
                Button(appText("settings.fill_deployment_capability_1f89c6f95")) { deploymentVisible = true }
              }
            }
            if store.profiles.contains(where: { $0.id == draft.id }) {
              Button(appText("settings.re_inspection_service_capacity_e40ae800e")) {
                requestedCapabilities = true
                store.testConnection(profile: draft.id)
              }
                .disabled(!capabilityConnectionMatchesSaved || store.checkingConnection || store.busy
                  || secretChanged || credentialRead != nil || credentialSave != nil || !inventoryRouteCurrent)
                .help(appText("settings.reads_ability_save_00c189533"))
                .accessibilityIdentifier("model.capabilities.refresh")
              if requestedCapabilities && capabilityConnectionMatchesSaved && !store.connectionStatus.isEmpty {
                Text(store.connectionStatus).font(.callout).textSelection(.enabled)
                  .accessibilityIdentifier("model.capabilities.status")
              }
            }
            TextField(appText("settings.maximum_output_tokens_550b094e4"), value: $draft.maxOutput, format: .number)
              .accessibilityIdentifier("model.outputBudget").id("output-budget")
              .help(appText("settings.maximum_tokens_b406b0a5f", "\(draft.effectiveOutputLimit)"))
            if let issue = draft.outputLimitIssue {
              Text(issue).font(.callout).foregroundStyle(.orange)
                .accessibilityIdentifier("model.outputBudget.issue")
            }
            Text(draft.protocolName == "anthropic"
                 ? appText("settings.anthropic_requests_fill_2a444739a")
                 : appText("settings.fill_service_241ba3465"))
              .font(.caption).foregroundStyle(.secondary)
            Picker(
              appText("settings.compression_policy_97d3608c7"),
              selection: Binding(
                get: { draft.compactionStrategy ?? "global" },
                set: { draft.compactionStrategy = $0 == "global" ? nil : $0 })
            ) {
              Text(appText("settings.follow_unified_configuration_0b271ea7a")).tag("global")
              Text(appText("context_settings.semantic_summary_recent_origin_b19425722")).tag("semantic")
              Text(appText("settings.keep_only_most_recent_4e82a0922")).tag("recent")
            }.help(appText("settings.how_organize_old_messages_330fbc0fb"))
          }
          Section(appText("settings.intensity_reasoning_tools_d178ba8f1")) {
            Toggle(appText("settings.show_chat_shortcut_selection_c887df238"),isOn:Binding(get:{draft.isChatVisible},set:{draft.chatVisible=$0}))
              .id("reasoning").accessibilityIdentifier("model.chatVisible").help(appText("settings.keep_configuration_existing_ch_493de1855"))
            ModelEffortEditor(model: $draft)
            LabeledContent(appText("settings.maximum_output_tokens_550b094e4")) {
              Text("\(draft.maxOutput)").monospacedDigit().accessibilityIdentifier("model.output")
              Button(appText("settings.capability_budget_modification_88d5eb556")) { editorScroll.scrollTo("output-budget", anchor: .center) }
            }
          }
          Section(appText("settings.advanced_d6e61888b")) {
            Toggle(
              appText("settings.custom_temperature_d5733e420"),
              isOn: Binding(
                get: { draft.temperature != nil }, set: { draft.temperature = $0 ? 1 : nil })
            ).disabled(draft.protocolName == "anthropic")
            if draft.temperature != nil {
              TextField(
                appText("settings.temperature_89ea360e6"),
                value: Binding(get: { draft.temperature ?? 1 }, set: { draft.temperature = $0 }),
                format: .number
              )
              .accessibilityIdentifier("model.temperature")
              .help(appText("settings.lower_value_usually_stabilizes_420926d8b"))
            }
            Toggle(
              appText("settings.close_model_thinking_compatibl_0417ef9cb"),
              isOn: Binding(
                get: { draft.enableThinking == false },
                set: { draft.enableThinking = $0 ? false : nil })
            ).disabled(draft.protocolName != "chat")
            LabeledContent(appText("settings.compression"), value: draft.compactionStrategy == "recent" ? appText("settings.keep_only_most_recent_4e82a0922")
              : draft.compactionStrategy == "semantic" ? appText("context_settings.semantic_summary_recent_origin_b19425722") : appText("settings.follow_unified_configuration_0b271ea7a"))
            Text(appText("settings.unsupported_parameters_ec843909d")).font(.caption).foregroundStyle(.secondary)
          }
        }.formStyle(.grouped).scrollContentBackground(.hidden)
          .task {
            if page == "budget" || page == "reasoning" {
              await Task.yield()
              if !Task.isCancelled { editorScroll.scrollTo(page, anchor: .top) }
            }
          }
      }
      if !warning.isEmpty { Text(warning).font(.callout).foregroundStyle(.orange) }
      if !error.isEmpty { Text(error).foregroundStyle(.red).accessibilityIdentifier("model.error") }
      HStack {
        if store.profiles.contains(where: { $0.id == draft.id }) {
          Button(appText("settings.remove_model_f0a5bc906"), role: .destructive) { remove() }.disabled(hasConfigurationLock || credentialSave != nil)
        }
        Spacer()
        Button(appText("common.cancel"), action: onClose).keyboardShortcut(.cancelAction).disabled(credentialSave != nil)
          .accessibilityIdentifier("model.cancel").help(appText("settings.discard_editor_do_19174b03b"))
        Button(appText("common.save")) { save(allowInteraction: false) }.buttonStyle(.borderedProminent).accessibilityIdentifier(
          "model.save"
        ).disabled(credentialRead != nil || credentialSave != nil || store.checkingConnection
          || !draft.hasValidOutputLimit || draft.hasContextBudgetConflict || referenceApplyWorking || referencePriceLoading
          || store.configurationWaitingForAdmission || credentialConflict)
          .keyboardShortcut(.defaultAction).help(appText("settings.only_check_model_directory_7493d1891"))
        if credentialSave != nil {
          ProgressView(appText("provider_settings.saving_key_80ac3aace")).controlSize(.small)
        } else if isMaintainingCredential {
          ProgressView(credentialMigration == nil ? appText("provider_settings.deleting_evidence_cd47db5a4") : appText("provider_settings.moving_key_6cbad0651")).controlSize(.small)
        }
      }
    }.frame(maxWidth: .infinity, maxHeight: .infinity).disabled(store.configSaving).onAppear(
      perform: {
        if ownerEpoch == nil {
          ownerEpoch = store.identityEpoch
          loadSecret()
        }
        budgetPreviewVisible = true
        loadSavedReferencePrice()
        scheduleBudgetPreview()
        normalizeBudget()
        if draft.protocolName != "chat", draft.enableThinking != nil || draft.chatTemplate != nil {
          draft.enableThinking = nil
          draft.chatTemplate = nil
          warning = appText("settings.old_configuration_contains_com_80e539569")
        }
        if draft.chatTemplate?.isEmpty == true { draft.chatTemplate = nil }
      }
    )
    .onChange(of: store.identityEpoch) { _, _ in
      credentialRead = nil
      credentialSave = nil
      credentialMigration = nil
      credentialDeletion = nil
      onClose()
    }
    .onDisappear {
      referencePriceTask?.cancel()
      referencePriceRequest = UUID()
      budgetPreviewVisible = false
      invalidateBudgetPreview()
      credentialRead = nil
      credentialSave = nil
      credentialMigration = nil
      credentialDeletion = nil
      editorInstance = UUID()
    }
    .onChange(of: draft) { before, after in
      if !after.hasSameDeploymentRoute(as: before) {
        referencePriceTask?.cancel()
        referencePriceRequest = UUID()
        referencePriceLoading = false
        referencePrice = nil
        clearReferenceApplication()
        // 恢复原 ID 时，输入绑定已核对原配置，不能在下一次渲染又抹掉恢复的回执。
        guard !after.hasSameDeploymentRoute(as: original) else { return }
        draft.capabilitiesRecord = nil
        draft.capabilitiesRevision = nil
        draft.capabilityIssue = nil
        draft.deploymentCapabilitiesRecord = nil
        draft.deploymentCapabilitiesRevision = nil
        draft.deploymentCapabilityIssue = nil
        draft.contextPlanningInputLimit = nil
        planningInput = nil
      }
    }
    .onChange(of: hasUnsavedChanges, initial: true) { _, dirty in onDirtyChange(dirty) }
    .onChange(of: credentialTarget) { _, _ in credentialTargetChanged() }
    .onChange(of: draft.authentication) { _, _ in beforeModelIDChange = nil }
    .onChange(of: draft.endpoint) { _, _ in confirmedDestination = nil }
    .onChange(of: budgetPreviewKey) { _, key in
      if let appliedReferenceKey, !appliedReferenceKey.hasSameAdviceSource(as: key) {
        clearReferenceApplication()
      }
      scheduleBudgetPreview()
    }
    .onChange(of: draft.contextPlanningInputLimit) { _, _ in
      clearReferenceApplication()
      // Planning metadata never invalidates the already measured draft floor;
      // only reference advice is recomputed with its separate input ceiling.
      scheduleBudgetPreview(keepMeasurement: true)
    }
    .onChange(of: chatBudgetEnabled) { _, _ in normalizeBudget() }
    .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
      scheduleBudgetPreview(immediate: true)
    }
    .onReceive(NotificationCenter.default.publisher(for: NSApplication.willResignActiveNotification)) { _ in
      invalidateBudgetPreview()
    }
    .onChange(of: [draft.contextLimit ?? 0, draft.inputLimit ?? 0, draft.deploymentLimit ?? 0, draft.outputLimit ?? 0,
      draft.advertisedOutputLimit ?? 0, draft.maxOutput, draft.contextReserve ?? 512]) { _, _ in normalizeBudget() }
    .onChange(of: store.profiles) { old, models in
      guard let before = old.first(where: { $0.id == draft.id }),
        let after = models.first(where: { $0.id == draft.id }),
        draft.endpoint == before.endpoint, draft.model == before.model,
        draft.protocolName == before.protocolName, draft.providerID == before.providerID,
        draft.authentication == before.authentication, draft.credentialID == before.credentialID,
        draft.credentialRevision == before.credentialRevision, draft.keyEnvironment == before.keyEnvironment,
        draft.hasSameDeploymentRoute(as: after)
      else { return }
      let wasClean = draft == before && !secretChanged && !invalidBudgetInput
      if wasClean {
        original = after
        draft = after
        onDirtyChange(false)
        return
      }
      // 刷新能力只更新相关字段。若同时改动了其他配置，保存时仍应报告版本冲突。
      guard before == original, before.capabilitiesRevision != after.capabilitiesRevision
        || before.capabilitiesRecord != after.capabilitiesRecord || before.capabilityIssue != after.capabilityIssue
        || before.deploymentCapabilitiesRevision != after.deploymentCapabilitiesRevision
        || before.deploymentCapabilitiesRecord != after.deploymentCapabilitiesRecord
        || before.deploymentCapabilityIssue != after.deploymentCapabilityIssue else { return }
      func refreshed(_ input: ModelProfile) -> ModelProfile {
        var draft = input
        // 服务能力回执约束手动输入，避免保存时声明与只读回执冲突。
        let observed = after.capabilitiesRecord != nil
        if observed || draft.contextLimit == before.contextLimit { draft.contextLimit = after.contextLimit }
        if observed || draft.inputLimit == before.inputLimit { draft.inputLimit = after.inputLimit }
        if observed || draft.inputModalities == before.inputModalities { draft.inputModalities = after.inputModalities }
        if draft.contextSource == before.contextSource { draft.contextSource = after.contextSource }
        if draft.capabilitiesRecord == before.capabilitiesRecord { draft.capabilitiesRecord = after.capabilitiesRecord }
        if draft.capabilitiesRevision == before.capabilitiesRevision { draft.capabilitiesRevision = after.capabilitiesRevision }
        if draft.capabilityIssue == before.capabilityIssue { draft.capabilityIssue = after.capabilityIssue }
        if observed || draft.advertisedOutputLimit == before.advertisedOutputLimit {
          draft.advertisedOutputLimit = after.advertisedOutputLimit
        }
        if draft.maxOutput == before.maxOutput { draft.maxOutput = after.maxOutput }
        if draft.contextBudget == before.contextBudget { draft.contextBudget = after.contextBudget }
        if draft.deploymentLimit == before.deploymentLimit { draft.deploymentLimit = after.deploymentLimit }
        if draft.outputLimit == before.outputLimit { draft.outputLimit = after.outputLimit }
        // 部署回执始终跟随已保存的投影，尚未保存的部署上限仍由用户决定。
        draft.deploymentCapabilitiesRecord = after.deploymentCapabilitiesRecord
        draft.deploymentCapabilitiesRevision = after.deploymentCapabilitiesRevision
        draft.deploymentCapabilityIssue = after.deploymentCapabilityIssue
        return draft
      }
      guard refreshed(before) == after else { return }
      draft = refreshed(draft)
      original = after
    }
  }
  private var savedDeploymentProfile: ModelProfile? {
    store.profiles.first(where: { $0.id == draft.id })
  }
  private var deploymentDraftIssue: String? {
    guard ownerEpoch == store.identityEpoch, let saved = savedDeploymentProfile else {
      return appText("settings.use_bottom_saving_button_cba9092d6")
    }
    guard credentialRead == nil, credentialSave == nil,
      !secretChanged, draft == saved else {
      return appText("settings.unsaved_editing_28d2279a7")
    }
    return nil
  }
  private func deploymentReviewIssue(_ review: ModelDeploymentReview) -> String? {
    if let issue = deploymentDraftIssue { return issue }
    guard draft == review.profile else { return appText("settings.saved_version_46491bf9b") }
    return store.deploymentConfirmationIssue(review)
  }
  @ViewBuilder private var deploymentConfirmationSection: some View {
    VStack(alignment: .leading, spacing: 10) {
      Text(appText("settings.user_confirmation_deployment_d_0982fca19")).font(.headline)
      if capabilityConnectionMatchesSaved, let record = draft.confirmedDeploymentRecord {
        Text(appText("settings.recorded_user_confirmation_ef0f5fc1b", "\(Date(timeIntervalSince1970: Double(record.source.observedAt)).formatted())"))
          .accessibilityIdentifier("model.deployment.confirmed")
        Text(appText("settings.user_confirms_independent_stor_c5cf76595"))
          .font(.caption).foregroundStyle(.secondary)
        Text(appText("settings.confirm_log_version_668ec7bac") + (draft.deploymentCapabilitiesRevision ?? ""))
          .font(.caption).textSelection(.enabled)
      } else if draft.deploymentCapabilityIssue != nil {
        Text(appText("settings.old_deployment_confirmation_0fbb7b13a"))
          .foregroundStyle(.orange).accessibilityIdentifier("model.deployment.stale")
      } else {
        Text(appText("settings.deployment_value_c493f3d75"))
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.deployment.unconfirmed")
      }
      if let issue = deploymentDraftIssue { Text(issue).font(.caption).foregroundStyle(.secondary) }
      HStack {
        Button(appText("settings.verifying_stored_deployment_st_8e8a83482")) {
          guard deploymentDraftIssue == nil, let saved = savedDeploymentProfile else { return }
          let review = ModelDeploymentReview(epoch: store.identityEpoch,
            revision: store.configRevision, profile: saved)
          if let issue = store.deploymentConfirmationIssue(review) {
            deploymentConfirmationStatus = issue
          } else {
            deploymentConfirmationStatus = ""
            deploymentReview = review
          }
        }.accessibilityIdentifier("model.deployment.review")
          .disabled(deploymentDraftIssue != nil || !store.configurationReady || store.busy
            || store.hasChatRuns || store.configSaving || store.checkingConnection || hasConfigurationLock)
        Button(appText("settings.reread_save_configuration_f8f048ca3")) {
          let epoch = store.identityEpoch, instance = editorInstance
          store.reloadDeploymentConfiguration { ok, message in
            guard epoch == store.identityEpoch, instance == editorInstance else { return }
            if ok, let saved = savedDeploymentProfile, draft.hasSameDeploymentRoute(as: saved) {
              draft.capabilitiesRecord = saved.capabilitiesRecord
              draft.capabilitiesRevision = saved.capabilitiesRevision
              draft.capabilityIssue = saved.capabilityIssue
              if saved.capabilitiesRecord != nil {
                draft.contextLimit = saved.contextLimit
                draft.inputLimit = saved.inputLimit
                draft.inputModalities = saved.inputModalities
                draft.advertisedOutputLimit = saved.advertisedOutputLimit
                draft.contextSource = saved.contextSource
              }
              draft.deploymentCapabilitiesRecord = saved.deploymentCapabilitiesRecord
              draft.deploymentCapabilitiesRevision = saved.deploymentCapabilitiesRevision
              draft.deploymentCapabilityIssue = saved.deploymentCapabilityIssue
            }
            deploymentConfirmationStatus = message
          }
        }.accessibilityIdentifier("model.deployment.reload")
          .disabled(store.busy || store.hasChatRuns || store.configSaving || store.checkingConnection)
      }
      if let review = deploymentReview {
        DeploymentConfirmationView(review: review,
          issue: deploymentReviewIssue(review), working: deploymentConfirmationWorking,
          cancel: { deploymentReview = nil }, confirm: { confirmDeployment(review) })
      }
      if !deploymentConfirmationStatus.isEmpty {
        Text(deploymentConfirmationStatus).font(.callout).textSelection(.enabled)
          .accessibilityIdentifier("model.deployment.status")
      }
    }.fixedSize(horizontal: false, vertical: true)
  }
  private func confirmDeployment(_ review: ModelDeploymentReview) {
    guard !deploymentConfirmationWorking, deploymentReview?.id == review.id else { return }
    if let issue = deploymentReviewIssue(review) { deploymentConfirmationStatus = issue; return }
    let instance = editorInstance
    deploymentConfirmationWorking = true
    store.confirmModelDeployment(review) { _, message in
      guard instance == editorInstance, ownerEpoch == store.identityEpoch,
        deploymentReview?.id == review.id else { return }
      deploymentConfirmationWorking = false
      deploymentReview = nil
      deploymentConfirmationStatus = message
    }
  }
  private var capabilityConnectionMatchesSaved: Bool {
    guard let saved = store.profiles.first(where: { $0.id == draft.id }) else { return false }
    return draft.hasSameDeploymentRoute(as: saved)
  }
  private var budgetPreviewKey: ChatBudgetPreviewKey {
    let preview = draft.budgetPreviewProfile(matching: original)
    return store.chatBudgetPreviewKey(edited: preview,
      unsavedCredential: secretChanged
        || !ChatBudgetPreview.matchesPersistedConnection(preview, original))
  }
  private var matchingBudgetPreview: ChatBudgetPreview? {
    guard budgetPreviewVisible, budgetPreviewResultKey == budgetPreviewKey,
      budgetPreviewKey.unavailableReason == nil,
      let budgetPreview, budgetPreview.hasMeasurement else { return nil }
    return budgetPreview
  }
  private var currentProtectedInput: UInt64? {
    chatBudgetEnabled ? matchingBudgetPreview?.protectedInput : nil
  }
  private var chatBudgetRangeConflict: Bool {
    guard chatBudgetEnabled, let preview = matchingBudgetPreview,
      let minimum = preview.minimumWindow, let maximum = preview.maximumWindow else { return false }
    return minimum > maximum || draft.editorContextRange(choice: nil,
      protectedInput: preview.protectedInput) == nil
  }
  @ViewBuilder private var chatBudgetPreviewSection: some View {
    if let chat = store.selectedChat {
      LabeledContent(appText("common.chat"), value: chat.title.isEmpty ? chat.id : chat.title)
    }
    Text(appText("settings.use_draft_input_6f737013f"))
      .font(.caption).foregroundStyle(.secondary)
    Toggle(appText("settings.apply_chat_draft_25e4a9005"), isOn: $chatBudgetEnabled)
      .accessibilityIdentifier("model.chatBudget.enabled")
    HStack {
      Button(appText("settings.refresh_file_source_15f9c60ce")) { scheduleBudgetPreview(immediate: true) }
        .accessibilityIdentifier("model.chatBudget.refresh")
      if budgetPreviewLoading { ProgressView(appText("settings.preparing_draft_snapshots_64fabe459")).controlSize(.small) }
    }
    if let reason = budgetPreviewKey.unavailableReason {
      Text(reason).foregroundStyle(.secondary).textSelection(.enabled)
        .accessibilityIdentifier("model.chatBudget.unavailable")
    } else if let preview = matchingBudgetPreview {
      LabeledContent(appText("settings.estimating_protection_input_cdc5e55af"), value: "\(preview.protectedInput!) tokens")
        .accessibilityIdentifier("model.chatBudget.protectedInput")
      LabeledContent(appText("settings.estimating_full_input_1168025ef"), value: "\(preview.fullInput!) tokens")
      LabeledContent(appText("settings.minimum_window_required_6ac338e83"), value: "\(preview.minimumWindow!) tokens")
        .accessibilityIdentifier("model.chatBudget.minimum")
      LabeledContent(appText("settings.maximum_available_window_11bdbf2d4"), value: "\(preview.maximumWindow!) tokens")
      LabeledContent(appText("settings.output_protocol_surplus_number_20835d354"),
        value: "\(preview.outputReserve!) / \(preview.protocolReserve!) / \(preview.toolCount!)")
      if preview.requiresSummary == true {
        Text(appText("settings.semantic_summary_still_require_242ad0bdb"))
          .font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
      }
      if preview.canFit == false {
        Text(appText("settings.window_does_0e513fc9b"))
          .foregroundStyle(.orange).textSelection(.enabled)
      }
      if let reason = preview.reason, !reason.isEmpty {
        Text(appLabel(reason)).font(.callout).textSelection(.enabled)
      }
      Text(appText("settings.inspired_token_estimate_may_ab458a5b5"))
        .font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
    } else if !budgetPreviewIssue.isEmpty {
      Text(budgetPreviewIssue).foregroundStyle(.secondary).textSelection(.enabled)
        .accessibilityIdentifier("model.chatBudget.unavailable")
    } else if !budgetPreviewLoading {
      Text(appText("settings.valid_preview_fc0ffc9eb"))
        .font(.caption).foregroundStyle(.secondary)
    }
  }
  private func invalidateBudgetPreview(keepMeasurement: Bool = false) {
    referenceApplyRequest = UUID()
    referenceApplyWorking = false
    if appliedReferenceAdvice == nil { budgetNotice = "" }
    budgetPreviewRequest = UUID()
    budgetPreviewWork?.cancel()
    budgetPreviewWork = nil
    if !keepMeasurement {
      budgetPreview = nil
      budgetPreviewResultKey = nil
    }
    budgetPreviewRawRequest = nil
    budgetPreviewPlanningInput = nil
    budgetPreviewLoading = false
    budgetPreviewIssue = ""
  }
  private func scheduleBudgetPreview(immediate: Bool = false, keepMeasurement: Bool = false) {
    invalidateBudgetPreview(keepMeasurement: keepMeasurement)
    guard budgetPreviewVisible else { return }
    let key = budgetPreviewKey
    guard key.unavailableReason == nil else { return }
    let request = budgetPreviewRequest
    let price = referencePrice?.isFresh == true ? referencePrice?.id : nil
    let planning = draft.contextPlanningInputLimit
    budgetPreviewLoading = true
    let work = DispatchWorkItem {
      guard budgetPreviewVisible, budgetPreviewRequest == request,
        store.identityEpoch == key.epoch, budgetPreviewKey == key else { return }
      store.previewChatBudget(key, referencePrice: price, referencePlanningInput: planning) { reply, raw in
        guard budgetPreviewVisible, budgetPreviewRequest == request,
          store.identityEpoch == key.epoch, budgetPreviewKey == key else { return }
        budgetPreviewWork = nil
        budgetPreviewLoading = false
        guard reply.ok, let preview = reply.data else {
          budgetPreviewIssue = appText("settings.draft_preview_f17aa0174")
          return
        }
        guard preview.available else {
          budgetPreviewIssue = preview.reason.map(appLabel) ?? appText("settings.snapshot_sources_f07abd9db")
          return
        }
        guard preview.hasMeasurement else {
          budgetPreviewIssue = appText("settings.preview_does_return_4d95b755d")
          return
        }
        budgetPreview = preview
        budgetPreviewResultKey = key
        budgetPreviewRawRequest = raw
        budgetPreviewPlanningInput = planning
        normalizeBudget()
      }
    }
    budgetPreviewWork = work
    DispatchQueue.main.asyncAfter(deadline: .now() + (immediate ? 0 : 0.35), execute: work)
  }
  private var contextRecommendationSection: some View {
    VStack(alignment: .leading, spacing: 8) {
      referenceCostRecommendationSection
      Divider()
      TextField(appText("settings.single_input_plan_ceiling_f40e95160"), text: Binding(
        get: { planningInput ?? String(draft.contextPlanningInputLimit ?? 0) },
        set: { text in
          planningInput = text
          guard let value = Int(text), (0...Int(Int32.max)).contains(value) else { return }
          draft.contextPlanningInputLimit = value == 0 ? nil : value
          budgetNotice = ""
        }))
        .accessibilityIdentifier("model.contextBudget.planningInput")
      if let value = planningInput, Int(value).map({ !(0...Int(Int32.max)).contains($0) }) ?? true {
        Text(appText("settings.enter_integer_number_between_f4e8d7cca", "\(Int32.max)")).font(.caption).foregroundStyle(.red)
          .accessibilityIdentifier("model.contextBudget.saveBlocked")
      }
      Text(appText("settings.done_61b6d192a"))
        .font(.caption).foregroundStyle(.secondary)
      if draft.contextPlanningInputLimit != nil {
        if !capabilityConnectionMatchesSaved {
          Text(appText("settings.first_save_connection_e87d328f8"))
        } else if chatBudgetEnabled && currentProtectedInput == nil {
          Text(appText("settings.update_protection_floor_9c93cc649"))
        } else {
          let (status, range) = draft.contextRecommendation(protectedInput: currentProtectedInput ?? 0)
          if status == DC_CONTEXT_VALID {
            Button(appText("settings.application_recommendation_tok_898e54a36", "\(range.recommended)")) {
              setBudget(Int(range.recommended))
            }.accessibilityIdentifier("model.contextBudget.applyRecommendation")
          } else if status == DC_CONTEXT_UNKNOWN {
            Text(appText("settings.service_report_user_confirmed_3f21008f0"))
          } else {
            Text(appText("settings.input_planning_cap_76f745bec"))
          }
        }
      }
    }
  }
  private var currentReferenceAdvice: ModelReferenceAdvice? {
    guard let quote = referencePrice, quote.isFresh,
      budgetPreviewPlanningInput == draft.contextPlanningInputLimit,
      budgetPreviewRawRequest != nil, let advice = matchingBudgetPreview?.referenceAdvice,
      advice.usable, advice.quote?.id == quote.id else { return nil }
    return advice
  }
  private var referenceRouteSupported: Bool {
    draft.providerID == "deepseek-account" && ReferencePriceRoute(endpoint: draft.endpoint,
      model: draft.model, protocolName: draft.protocolName, authentication: draft.authentication).supportsRefresh
  }
  private var referencePriceCanRefresh: Bool {
    referenceRouteSupported && capabilityConnectionMatchesSaved && !hasConfigurationLock && !store.hasChatRuns
      && !store.busy && !store.configSaving && !store.checkingConnection
      && credentialRead == nil && credentialSave == nil && !referencePriceLoading
  }
  private var referenceCostRecommendationSection: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text(appText("settings.cost_proposals_6dd41d5ed")).font(.headline)
      HStack {
        Button(appText("settings.refresh_open_prices_8d60ca3b0")) { refreshReferencePrice() }
          .accessibilityIdentifier("model.referencePrice.refresh")
          .disabled(!referencePriceCanRefresh || referenceApplyWorking)
        if referencePriceLoading { ProgressView(appText("settings.read_open_model_directory_a63d9ded6")).controlSize(.small) }
      }
      if !referenceRouteSupported {
        Text(ReferencePricingError.unsupportedRoute.localizedDescription).font(.callout)
      }
      if let quote = referencePrice {
        LabeledContent(appText("settings.table_contents_shows_input_387a91171"), value: appText("settings.million_tokens_efa7268e4", "\(quote.inputRate)", "\(quote.currency)"))
          .accessibilityIdentifier("model.referencePrice.rate")
        Text("\(quote.provider) · \(quote.model) · \(Date(timeIntervalSince1970: Double(quote.observedAt)).formatted())")
          .font(.caption).textSelection(.enabled)
        if let url = URL(string: quote.sourceURL) { Link(appText("settings.view_open_price_sources_8a84bf3a6"), destination: url).font(.caption) }
        if !quote.isFresh {
          Text(appText("settings.update_reference_record_443ab3707"))
            .foregroundStyle(.secondary)
        }
      } else {
        Text(appText("settings.once_price_9a001b1ce"))
          .font(.caption).foregroundStyle(.secondary)
      }
      if let advice = currentReferenceAdvice {
        referenceAdviceDetails(advice)
      } else if let reason = matchingBudgetPreview?.referenceAdvice?.reasonDescription {
        Text(reason).font(.callout).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.referenceAdvice.unavailable")
      }
      if !referencePriceIssue.isEmpty {
        Text(referencePriceIssue).font(.callout).textSelection(.enabled)
          .accessibilityIdentifier("model.referencePrice.status")
      }
      if referenceApplicationNeedsRefresh {
        Text(appText("settings.snapshot_suggested_d3695a0c4"))
          .font(.callout).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.referenceAdvice.stale")
      }
      Text(appText("settings.comparison_made_between_caf67f65a"))
        .font(.caption).foregroundStyle(.secondary)
      if let applied = draft.contextAdviceReceipt {
        Text(appText("settings.recommendation_cost_last_6155cc349", "\(applied.selectedWindow)", "\(Date(timeIntervalSince1970: Double(applied.appliedAt)).formatted())"))
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.referenceAdvice.saved")
      }
    }.fixedSize(horizontal: false, vertical: true)
  }
  private func referenceAdviceDetails(_ advice: ModelReferenceAdvice) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      LabeledContent(appText("settings.suggested_window_b89a0d0f6"), value: "\(advice.selectedWindow ?? 0) tokens")
        .accessibilityIdentifier("model.referenceAdvice.window")
      if let small = advice.minimumCharge?.presentation, let large = advice.maximumCharge?.presentation {
        Text(appText("settings.window_meets_26c616030", "\(advice.minimumCandidate ?? 0)", "\(small)", "\(advice.maximumCandidate ?? 0)", "\(large)"))
          .font(.caption).textSelection(.enabled)
      }
      Text(advice.equalCharge == true
        ? appText("settings.reference_costs_f189d641d")
        : appText("settings.suggested_under_7e0c12203"))
        .font(.caption).foregroundStyle(.secondary)
      if let receipt = advice.receipt, receipt.measurementQuality == "estimate" {
        Text(appText("settings.quantity_requested_estimated_c817207c3", "\(receipt.marginTokens)"))
          .font(.caption).foregroundStyle(.secondary)
      }
      HStack {
        Button(appText("settings.recommendation_application_cos_30918542b")) { applyReferenceAdvice() }
          .accessibilityIdentifier("model.referenceAdvice.apply")
        Button(appText("settings.restore_recommended_value_22c931ed7")) { applyReferenceAdvice() }
          .accessibilityIdentifier("model.referenceAdvice.restore")
          .disabled(!usedReferenceAdvice)
        if referenceApplyWorking { ProgressView(appText("settings.check_source_e70bbfd6f")).controlSize(.small) }
      }.disabled(referenceApplyWorking || referencePriceLoading || invalidBudgetInput)
    }
  }
  private func clearReferenceApplication(manualEdit: Bool = false) {
    if manualEdit { referenceApplicationNeedsRefresh = false }
    else if appliedReferenceAdvice != nil { referenceApplicationNeedsRefresh = true }
    appliedReferenceAdvice = nil
    appliedReferenceKey = nil
    appliedReferencePlanningInput = nil
  }
  private func loadSavedReferencePrice() {
    guard budgetPreviewVisible, referencePriceCanRefresh,
      referencePrice?.isFresh != true else { return }
    let request = UUID(), instance = editorInstance, id = draft.id
    referencePriceRequest = request
    store.readReferencePrice(model: id, revision: store.configRevision) { quote in
      guard referencePriceRequest == request, editorInstance == instance, draft.id == id,
        budgetPreviewVisible, capabilityConnectionMatchesSaved,
        let quote else { return }
      referencePrice = quote
      referencePriceIssue = appText("settings.public_reference_price_a8796ee07")
      scheduleBudgetPreview(immediate: true, keepMeasurement: true)
    }
  }
  private func refreshReferencePrice() {
    guard referenceRouteSupported else {
      referencePriceIssue = ReferencePricingError.unsupportedRoute.localizedDescription
      return
    }
    guard referencePriceCanRefresh else { return }
    let profile = draft
    let request = UUID(), instance = editorInstance, epoch = store.identityEpoch
    let revision = store.configRevision, id = draft.id
    let route = ReferencePriceRoute(endpoint: draft.endpoint, model: draft.model,
      protocolName: draft.protocolName, authentication: draft.authentication)
    referencePriceTask?.cancel()
    referencePriceRequest = request
    referencePriceLoading = true
    referencePriceIssue = ""
    clearReferenceApplication()
    referencePriceTask = Task { @MainActor in
      do {
        let current = await store.referencePriceRouteIsCurrent(profile, revision: revision)
        try Task.checkCancellation()
        guard referencePriceRequest == request, editorInstance == instance,
          store.identityEpoch == epoch else { return }
        guard current, draft.hasSameDeploymentRoute(as: profile), !hasConfigurationLock,
          credentialRead == nil, credentialSave == nil else {
          referencePriceLoading = false
          referencePriceTask = nil
          referencePriceIssue = appText("settings.unable_check_currently_52ca878ef")
          return
        }
        let observation = try await PublicModelPricing.fetch(route: route)
        try Task.checkCancellation()
        guard referencePriceRequest == request, editorInstance == instance,
          store.identityEpoch == epoch, store.configRevision == revision,
          draft.id == id, ReferencePriceRoute(endpoint: draft.endpoint, model: draft.model,
            protocolName: draft.protocolName, authentication: draft.authentication) == route else {
          if referencePriceRequest == request, editorInstance == instance, store.identityEpoch == epoch {
            referencePriceLoading = false
            referencePriceTask = nil
            referencePriceIssue = appText("settings.configuration_changed_ae27a3fa8")
          }
          return
        }
        store.observeReferencePrice(observation, model: id, revision: revision) { quote, issue in
          guard referencePriceRequest == request, editorInstance == instance,
            store.identityEpoch == epoch else { return }
          referencePriceLoading = false
          referencePriceTask = nil
          if let quote {
            referencePrice = quote
            referencePriceIssue = appText("settings.public_reference_record_1952e9d95")
            scheduleBudgetPreview(immediate: true, keepMeasurement: true)
          } else { referencePriceIssue = issue }
        }
      } catch {
        guard referencePriceRequest == request, editorInstance == instance,
          store.identityEpoch == epoch else { return }
        referencePriceLoading = false
        referencePriceTask = nil
        referencePriceIssue = error is CancellationError ? "" : error.localizedDescription
      }
    }
  }
  private func applyReferenceAdvice() {
    guard budgetPreviewVisible else { return }
    guard let price = referencePrice, price.isFresh else {
      referencePriceIssue = appText("settings.public_reference_record_400c73ffa")
      clearReferenceApplication()
      invalidateBudgetPreview(keepMeasurement: true)
      return
    }
    guard !referenceApplyWorking, !invalidBudgetInput, let advice = currentReferenceAdvice,
      let fingerprint = advice.fingerprint else { return }
    let key = budgetPreviewKey, instance = editorInstance, planning = draft.contextPlanningInputLimit
    let request = UUID()
    referenceApplyRequest = request
    referenceApplyWorking = true
    referencePriceIssue = ""
    store.previewChatBudget(key, referencePrice: price.id, referencePlanningInput: planning) { reply, raw in
      guard editorInstance == instance, referenceApplyRequest == request else { return }
      referenceApplyWorking = false
      guard budgetPreviewVisible,
        budgetPreviewKey == key, referencePrice?.id == price.id,
        draft.contextPlanningInputLimit == planning else {
        referencePriceIssue = appText("settings.drafts_prices_configurations_0953b3af3")
        return
      }
      guard reply.ok, let refreshed = reply.data, refreshed.hasMeasurement, let raw,
        let next = refreshed.referenceAdvice, next.usable, let nextFingerprint = next.fingerprint,
        let selected = next.selectedWindow, next.quote?.id == price.id else {
        referencePriceIssue = reply.data?.referenceAdvice?.reasonDescription ?? appText("settings.valid_new_cost_proposals_53e92f27a")
        return
      }
      budgetPreview = refreshed
      budgetPreviewResultKey = key
      budgetPreviewRawRequest = raw
      budgetPreviewPlanningInput = planning
      guard fingerprint == nextFingerprint else {
        referencePriceIssue = appText("settings.source_changed_recommendation__0268bfe88")
        return
      }
      setBudget(Int(selected), usingReferenceAdvice: true)
      guard draft.contextBudget == Int(selected) else {
        referencePriceIssue = appText("settings.recommendation_applied_f07381c7d")
        return
      }
      appliedReferenceAdvice = ContextAdviceApplication(model: draft.id, previewRequest: raw,
        expectedFingerprint: nextFingerprint, selectedWindow: selected)
      appliedReferenceKey = key
      appliedReferencePlanningInput = planning
      referenceApplicationNeedsRefresh = false
      usedReferenceAdvice = true
    }
  }
  private func setBudget(_ value: Int, usingReferenceAdvice: Bool = false, manualEdit: Bool = true) {
    guard !chatBudgetRangeConflict,
      let range = draft.editorContextRange(choice: value, protectedInput: currentProtectedInput),
      draft.setEditorContextBudget(value, protectedInput: currentProtectedInput) else { return }
    if !usingReferenceAdvice { clearReferenceApplication(manualEdit: manualEdit) }
    budgetInput = nil
    budgetNotice = draft.contextBudget == value ? "" : appText("settings.budget_adjusted_778eff42a", "\(range.minimum)", "\(range.maximum)")
  }
  private func normalizeBudget() {
    budgetNotice = ""
    guard !chatBudgetRangeConflict, let choice = draft.contextBudget, choice != 0,
      let range = draft.editorContextRange(choice: choice, protectedInput: currentProtectedInput),
      Int(range.selected) != choice else { return }
    setBudget(choice, manualEdit: false)
  }
  // 只有直接编辑名称才停止自动回填。目录写入草稿时不改变这个标记。
  private var autofillName: Bool { isNew && !nameWasEdited }
  private func editName(_ value: String) {
    nameWasEdited = !value.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    draft.name = value
  }
  private func changeProvider(_ id: String) {
    guard isNew, id != draft.providerID, let provider = store.providers.first(where: { $0.id == id }) else { return }
    beforeModelIDChange = nil
    var next = provider.applying(to: ModelProfile())
    next.id = draft.id
    next.name = autofillName ? "" : draft.name
    next.model = ""
    draft = next
    budgetInput = nil
    planningInput = nil
    error = ""
    credentialTargetChanged()
  }
  private func connectionField(_ field: WritableKeyPath<ModelProfile, String>) -> Binding<String> {
    Binding(get: { draft[keyPath: field] }, set: { value in
      guard draft[keyPath: field] != value else { return }
      var next = draft
      next[keyPath: field] = value
      if field == \.model {
        if autofillName { next.name = "" }
        if restoreOriginalModel(next) { return }
      } else {
        beforeModelIDChange = nil
      }
      next.resetConnectionCapabilities()
      draft = next
    })
  }
  private func chooseInventoryModel(_ value: ModelProfile) {
    if restoreOriginalModel(value) { return }
    draft = value
  }
  private func restoreOriginalModel(_ value: ModelProfile) -> Bool {
    guard !isNew, ownerEpoch == store.identityEpoch else { return false }
    // 手填和目录选择可交替发生。只暂存离开原模型前的编辑值，不保存中间候选的参数。
    if value.model != draft.model && draft.hasSameDeploymentRoute(as: original) {
      beforeModelIDChange = draft
    }
    guard let previous = beforeModelIDChange else { return false }
    var next = value
    next.model = next.model.trimmingCharacters(in: .whitespacesAndNewlines)
    guard next.hasSameDeploymentRoute(as: previous), inventoryRouteCurrent else { return false }
    // 目录候选可能已收紧最大输出，不能把它的上限带回原模型。
    next.maxOutput = previous.maxOutput
    next.setConnectionCapabilities(from: previous)
    beforeModelIDChange = nil
    draft = next
    return true
  }
  private func loadSecret() {
    credentialRead = nil
    secretTarget = nil
    credentialReadIssue = nil
    secret = ""; originalSecret = nil; credentialLoaded = true
  }
  private func readExistingSecret(allowInteraction: Bool) {
    guard credentialRead == nil, credentialSave == nil, ownerEpoch == store.identityEpoch,
      !isMaintainingCredential, !credentialDeleted, !credentialConflict, !secretChanged,
      draft.providerID == nil, draft.authentication != "none",
      !allowInteraction else { return }
    guard !isNew, store.profiles.contains(original) else {
      error = appText("settings.model_changed_read_key_656e8c0db")
      return
    }
    let attempt = UUID()
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let submittedDraft = draft
    let submittedSecret = secret
    credentialRead = attempt
    readEditorCredential(submittedDraft.keychainID, allowInteraction: allowInteraction) { [self] result in
      guard credentialRead == attempt else { return }
      credentialRead = nil
      guard store.identityEpoch == epoch, store.configRevision == revision,
        draft == submittedDraft, secret == submittedSecret else { return }
      switch result {
      case .success(let saved):
        credentialReadIssue = nil
        originalSecret = saved
        secret = saved ?? ""
        credentialLoaded = true
        error = ""
      case .failure(let failure):
        credentialReadIssue = failure
      }
    }
  }
  private func remove() {
    guard credentialSave == nil, ownerEpoch == store.identityEpoch else { return }
    guard !isNew, store.profiles.contains(original) else {
      error = appText("settings.model_changed_d76f82d2f")
      return
    }
    store.deleteConfiguration(model: original) { ok, message in
      if ok && message.isEmpty { onClose() }
      else { error = message }
    }
  }
  private func save(allowInteraction: Bool) {
    guard !invalidBudgetInput else {
      error = appText("settings.amend_invalid_integer_ee6fcec32")
      return
    }
    budgetInput = nil
    planningInput = nil
    guard credentialSave == nil, !isMaintainingCredential, !allowInteraction else { return }
    guard credentialRead == nil, ownerEpoch == store.identityEpoch, store.managingConfigurationAvailable else {
      error = appText("provider_settings.identity_changed_settings_are_use_4e7d55399")
      return
    }
    guard !store.checkingConnection else {
      error = appText("settings.checking_model_connection_8e31ece36")
      return
    }
    draft.model = draft.model.trimmingCharacters(in: .whitespacesAndNewlines)
    draft.name = draft.name.trimmingCharacters(in: .whitespacesAndNewlines)
    if isNew && draft.name.isEmpty { draft.name = draft.model }
    if let issue = SettingsValidation.modelIssue(draft, original: original, isNew: isNew,
      models: store.profiles, providers: store.providers) {
      error = issue
      return
    }
    guard ["chat", "responses", "anthropic", "ollama", "gemini"].contains(draft.protocolName),
      !draft.name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
      !draft.model.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
      SettingsValidation.endpoint(draft.endpoint), draft.hasValidOutputLimit
    else {
      error = appText("settings.check_model_name_service_dd2596720")
      return
    }
    if draft.hasContextBudgetConflict {
      error = appText("settings.context_budget_invalid_output__efbebd419")
      return
    }
    if let issue = referenceApplicationSaveIssue(for: draft) {
      error = issue
      return
    }
    guard !credentialConflict else { return }
    guard destinationAllowed else {
      error = appText("provider_settings.check_new_address_7ac815dba")
      return
    }
    guard secretChanged else {
      commit(draft, credentialID: nil)
      return
    }
    guard (draft.credentialRevision ?? 0) < Int.max else {
      error = appText("provider_settings.documented_version_available_643ca4860")
      return
    }
    let attempt = UUID()
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let submittedDraft = draft
    let token = secret
    let id = UUID().uuidString
    credentialSave = attempt
    error = ""
    DispatchQueue.global(qos: .userInitiated).async { [self] in
      let result = writeCredential(id, token, allowInteraction: allowInteraction)
      DispatchQueue.main.async { [self] in
        guard credentialSave == attempt, store.identityEpoch == epoch else {
          if case .success = result { discardStagedCredential(id, instance: nil) }
          return
        }
        credentialSave = nil
        guard store.configRevision == revision, draft == submittedDraft, secret == token else {
          error = appText("settings.configuration_chat_status_48914942c")
          if case .success = result { discardStagedCredential(id, instance: editorInstance) }
          return
        }
        if case .failure(let issue) = result {
          error = issue.requiresAuthorization
            ? appText("provider_settings.key_string_22e353663")
            : appText("provider.key_unsaved", issue.title)
          return
        }
        var update = submittedDraft
        update.credentialID = id
        update.credentialRevision = (update.credentialRevision ?? 0) + 1
        commit(update, credentialID: id)
      }
    }
  }
  private func referenceApplicationSaveIssue(for profile: ModelProfile) -> String? {
    if referenceApplicationNeedsRefresh {
      return appText("settings.snapshot_cost_proposal_6a446f70f")
    }
    if let application = appliedReferenceAdvice {
      guard let key = appliedReferenceKey, key.hasSameAdviceSource(as: budgetPreviewKey),
        appliedReferencePlanningInput == draft.contextPlanningInputLimit,
        referencePrice?.isFresh == true, profile.contextBudget == Int(application.selectedWindow) else {
        return appText("settings.snapshot_cost_proposal_2f9f3a073")
      }
    }
    return nil
  }
  private func commit(_ profile: ModelProfile, credentialID: String?) {
    if let issue = SettingsValidation.modelIssue(profile, original: original, isNew: isNew,
      models: store.profiles, providers: store.providers) ?? referenceApplicationSaveIssue(for: profile) {
      error = issue
      if let credentialID { discardStagedCredential(credentialID, instance: editorInstance) }
      return
    }
    let epoch = store.identityEpoch
    let instance = editorInstance
    var models = store.profiles
    if let i = models.firstIndex(where: { $0.id == profile.id }) {
      models[i] = profile
    } else {
      models.append(profile)
    }
    store.saveConfiguration(models: models, providers: store.providers,
      credentialRotation: credentialID.map { ["section": "models", "id": profile.id, "replacement": $0] },
      contextAdviceApplication: appliedReferenceAdvice) { [self] ok, message in
      let current = store.identityEpoch == epoch && editorInstance == instance
      if !ok, let credentialID { discardStagedCredential(credentialID, instance: current ? instance : nil) }
      guard current else { return }
      if ok {
        store.connectionStatus = ""
        if let saved = store.profiles.first(where: { $0.id == profile.id }) {
          original = saved
          draft = saved
          secret = ""
          originalSecret = nil
          onDirtyChange(false)
          deploymentReview = nil
          error = ""
          onSaved(saved)
        } else {
          error = appText("settings.saved_without_finding_model_re_ee6880625")
        }
      } else {
        error = message
      }
    }
  }
  private func discardStagedCredential(_ id: String, instance: UUID?) {
    let epoch = store.identityEpoch
    DispatchQueue.global(qos: .utility).async { [self] in
      let removed = saveCredential(id, "", allowInteraction: false)
      guard !removed, let instance else { return }
      DispatchQueue.main.async { [self] in
        guard store.identityEpoch == epoch, editorInstance == instance else { return }
        error += appText("provider_settings.temporary_certificates_could_5f1ffb504")
      }
    }
  }
}
