import CDesktop
import AppKit
import SwiftUI

struct SettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var editing: ModelProfile?
  @State private var contextStrategies = false
  @State private var catalogTitle:String?
  @State private var selectedModel: String?
  @State private var modelPage = "budget"
  @State private var editingProvider: ProviderProfile?
  private let sidebarInset: CGFloat = 16
  private let sidebarRowInset: CGFloat = 14
  private let sections: [(String, String)] = [
    ("通用", "gearshape"), ("身份与家庭", "person.2"), ("命令执行环境", "terminal"), ("服务商", "network"), ("模型", "cpu"),
    ("上下文压缩", "text.alignleft"), ("导入配置", "square.and.arrow.down"),
    ("Skills", "square.stack.3d.up"), ("插件", "puzzlepiece.extension"),
    ("DSH 兼容环境", "puzzlepiece.extension"), ("MCP 工具", "wrench.and.screwdriver"), ("商店与来源", "storefront"),
    ("网页搜索", "globe"),
    ("外观", "paintpalette"), ("授权记录", "lock.shield"), ("权限与数据", "externaldrive"),
    ("语音与视频", "phone"), ("记忆与知识库", "brain.head.profile"), ("聊天检索", "magnifyingglass"),
    ("运行轨迹", "point.3.connected.trianglepath.dotted"),
  ]
  var body: some View {
    HStack(spacing: 0) {
      VStack(alignment: .leading, spacing: 20) {
        Text("设置").font(.title.weight(.semibold)).padding(.horizontal, sidebarInset + sidebarRowInset).padding(
          .top, 24)
        ScrollViewReader { proxy in
          ScrollView {
            VStack(spacing:4) {
              ForEach(sections,id:\.0) {title,_ in settingsSidebarButton(title,id:title)}
              ForEach(store.pluginPages.filter {$0.contribution.kind == "settings"}) {page in
                settingsSidebarButton(page.contribution.title ?? page.package,id:"plugin:"+page.id)
              }
            }.padding(.horizontal, sidebarInset)
          }.scrollIndicators(.hidden)
            .onChange(of:store.settingsSection) {_,value in proxy.scrollTo(value)}
            .onMoveCommand {direction in
              guard let index=sections.firstIndex(where:{$0.0==store.settingsSection}) else{return}
              if direction == .down,index+1<sections.count {store.settingsSection=sections[index+1].0}
              if direction == .up,index>0 {store.settingsSection=sections[index-1].0}
            }
        }
        Text("Dunlin Copilot").font(.caption).foregroundStyle(.secondary)
          .padding(.horizontal, sidebarInset + sidebarRowInset).padding(.bottom, 20)
      }.frame(width: 260).background {SidebarBackdrop().ignoresSafeArea()}
      ScrollView {
        VStack(alignment: .leading, spacing: 20) {
          VStack(alignment:.leading,spacing:8) {
            Text(contentTitle).font(.title.weight(.semibold))
            Text(subtitle).foregroundStyle(.secondary).font(.body)
          }
          Divider()
          if store.busy && (store.settingsSection == "模型" || store.settingsSection == "服务商") {
            runningModelInventory.padding(.top, 4)
          } else {
            content.id(store.identityEpoch).padding(.top,4).disabled(
              (store.busy && store.settingsSection != "授权记录" && store.settingsSection != "身份与家庭")
                || store.creatingChat || store.switchingModel || store.workspaceTransitioning
            )
          }
          Spacer(minLength: 20)
        }.padding(.horizontal,32).padding(.top,24).padding(.bottom,36).frame(maxWidth: .infinity, alignment: .topLeading)
      }.frame(maxWidth: .infinity, maxHeight: .infinity).background {PluginAppearanceBackdrop(conversation:false)}.foregroundStyle(store.themeText)
    }.frame(minWidth: 940, idealWidth: 1360, minHeight: 620, idealHeight: 830)
    .preferredColorScheme(
      store.themeScheme
    )
    .tint(store.themeTint)
    .environment(\.chatHTMLPalette,store.themeHTMLPalette)
    .onAppear { migrateCommandEnvironmentSection() }
    .onChange(of: store.settingsSection) { _,value in migrateCommandEnvironmentSection();contextStrategies=false;if value != "记忆与知识库" {store.knowledgePage = .overview};if value != "插件" {store.pluginSettingsPage = .inventory};store.saveSettings() }
    .onChange(of: store.theme) { _, _ in store.saveSettings() }
    .onChange(of: store.showReasoning) { _, _ in store.saveSettings() }
    .onChange(of: store.generalPreferences) { _, _ in store.saveSettings() }
    .onChange(of: store.identityEpoch) { _, _ in
      editing = nil
      selectedModel = nil
      editingProvider = nil
    }
    .onChange(of: store.profiles) { _, models in
      if let editing, let saved = models.first(where: { $0.id == editing.id }) {
        self.editing = saved
      }
    }
    .onChange(of: store.knowledgePreferences) { _, _ in store.saveSettings() }
    .onChange(of: store.contextPreferences) { _, _ in store.saveSettings() }
  }
  private func settingsSidebarButton(_ title:String,id:String)->some View {
    Button {store.settingsSection=id} label: {
      Text(title).font(.body.weight(store.settingsSection==id ? .semibold:.regular))
        .foregroundStyle(store.themeText).frame(maxWidth:.infinity,alignment:.leading)
        .padding(.horizontal, sidebarRowInset).padding(.vertical, 5).frame(minHeight: 30)
        .background(store.settingsSection==id ? store.themeTint.opacity(0.16):Color.clear,in:RoundedRectangle(cornerRadius:8))
        .contentShape(Rectangle())
    }.buttonStyle(.plain).id(id).accessibilityAddTraits(store.settingsSection==id ? .isSelected:[])
  }
  private var contentTitle: String {
    if store.settingsSection == "导入配置", store.configImportPlan != nil { return "确认导入" }
    if store.settingsSection == "上下文压缩",contextStrategies {return "压缩策略"}
    if store.settingsSection == "插件",store.pluginSettingsPage != .inventory {return "错误日志"}
    if store.settingsSection == "模型", let editing {
      return modelPage == "advanced" ? "模型高级设置" : editing.name
    }
    if store.settingsSection == "服务商", let editingProvider {
      return store.providers.contains(where: { $0.id == editingProvider.id }) ? "编辑服务商" : "添加服务商"
    }
    if store.settingsSection.hasPrefix("plugin:"),let page=store.pluginPages.first(where:{"plugin:"+$0.id == store.settingsSection}) {return page.contribution.title ?? page.package}
    if store.settingsSection == "记忆与知识库" {return store.knowledgePage.title}
    if store.settingsSection == "商店与来源",let catalogTitle{return catalogTitle}
    if store.settingsSection == "外观" { return "外观与皮肤" }
    return store.settingsSection
  }
  private var subtitle: String {
    switch store.settingsSection {
    case "插件": return store.pluginSettingsPage == .inventory ? "管理已下载的插件与独立扩展环境。":"插件故障 · 来源与处理结果"
    case "模型":
      if let editing {
        return modelPage == "budget"
          ? "模型配置 · 上下文与输出"
          : modelPage == "advanced" ? "\(editing.name) · 修改默认请求参数" : "模型名称与 ID · 连接由服务商统一管理"
      }
      return "按服务商加载并勾选聊天模型，在同一处管理模型参数。"
    case "DSH 兼容环境": return "按需开启，检测并准备独立的插件运行环境。"
    case "语音与视频": return "选择设备、AI 服务与通话记录方式。"
    case "授权记录": return (store.currentIdentity?.name ?? "当前身份") + " · 只显示你在 Dunlin C 对话中确认的授权。"
    case "通用": return "为日常聊天设置默认行为。"
    case "服务商": return editingProvider == nil ? "仅管理服务地址、协议与账号认证；模型在“模型”页管理。" : "连接信息与模型参数分开管理。"
    case "外观": return "选择整体外观；第三方主题可以先预览，再决定应用。"
    case "命令执行环境": return "查看命令执行器的实际状态与启用方式；工作区访问和聊天权限分别管理。"
    case "身份与家庭": return "每个身份有独立聊天、偏好与授权。"
    case "上下文压缩": return contextStrategies ? "选择适合当前平台的策略，查看依赖与信息损失。" : "控制达到请求预算时如何整理历史。"
    case "导入配置":
      if store.configImportPlan != nil {
        return store.configImportFilename + " · 已通过静态检查，尚未保存或测试连接。"
      }
      return "从 DSH 的静态 JSON / YAML 配置生成 Dunlin C 配置草案。"
    case "聊天检索": return "为当前身份建立本地索引，方便查找旧对话。"
    case "Skills": return "为当前身份管理已下载的 Skills 与默认版本。"
    case "商店与来源":
      switch catalogTitle {
      case "商店": return "发现 Skills、工具插件和皮肤，安装前查看来源与权限。"
      case "插件商城": return "选择工具并查看兼容条件。"
      case "商店来源": return "管理 Skills、插件和皮肤的目录地址与信任信息。"
      case "皮肤": return "浏览当前来源提供的桌面外观。"
      default: return "版本、来源与运行要求。"
      }
    case "记忆与知识库": return store.knowledgePage == .documents ? "为当前身份添加可检索资料，保持来源范围与版本清晰。" : (store.currentIdentity?.name ?? "当前身份") + " · 可查看、纠正或忘记使用过的个人信息。"
    case "权限与数据": return "每一份上下文都知道来自哪里。"
    case "运行轨迹": return "设置模型运行记录的保留方式。"
    default: return "管理当前客户端的设置。"
    }
  }
  private var commandEnvironmentSettings: some View {
    SettingsCommandEnvironment()
  }
  private func migrateCommandEnvironmentSection() {
    if store.settingsSection == "命令运行环境" { store.settingsSection = "命令执行环境" }
  }

  private var runningModelInventory: some View {
    VStack(alignment: .leading, spacing: 10) {
      Text("回合运行中。可在聊天工具栏选择下一轮模型。")
        .font(.callout).foregroundStyle(.secondary)
      if store.settingsSection == "模型" {
        ForEach(store.profiles) { model in
          LabeledContent(model.name, value: model.model)
        }
      } else {
        ForEach(store.providers) { provider in
          LabeledContent(provider.name, value: provider.protocolName)
        }
      }
    }.accessibilityIdentifier("settings.runningModelInventory")
  }

  @ViewBuilder private var content: some View {
    if store.settingsSection.hasPrefix("plugin:") {
      PluginPageView(pageID:String(store.settingsSection.dropFirst(7)))
    } else { switch store.settingsSection {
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
      if let editing {
        ModelEditor(profile: editing, page: $modelPage) { self.editing = nil }.id(editing.id)
      } else {
        models.disabled(!store.configurationReady || store.configSaving)
      }
    case "服务商": ProviderSettingsView(editing: $editingProvider)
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
              Text(store.configImportFilename.isEmpty ? "选择静态配置文件" : store.configImportFilename).font(.headline)
              Text("JSON / YAML · 仅预览本地配置").foregroundStyle(.secondary)
            }
            Spacer()
            Button(store.configImportFilename.isEmpty ? "选择配置文件…" : "更换文件…",action:store.importModel)
              .accessibilityIdentifier("config.import")
          }.padding(20).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
          if let review=store.configImportReview {
            Text("本次将导入").font(.headline)
            VStack(alignment:.leading,spacing:14) {
              LabeledContent("服务商",value:"\(review.providers.count) 个 · "+review.providers.map(\.name).joined(separator:"、"))
              Divider()
              LabeledContent("模型",value:"\(review.models.count) 个 · "+review.models.map(\.name).joined(separator:"、"))
              Divider()
              LabeledContent("默认模型",value:"保持当前选择")
            }.padding(20).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
            if !review.warnings.isEmpty {
              VStack(alignment:.leading,spacing:8) {
                Label("导入说明",systemImage:"info.circle").font(.headline)
                ForEach(Array(review.warnings.enumerated()),id:\.offset){_,warning in Text(configImportWarning(warning))}
              }.padding(18).frame(maxWidth:.infinity,alignment:.leading).background(Color.orange.opacity(0.09),in:RoundedRectangle(cornerRadius:10))
            }
            HStack {Spacer();Button("取消",action:store.resetImportReview)
              Button("检查字段映射"){store.configImportPlan=review}.buttonStyle(.borderedProminent).accessibilityIdentifier("config.import.review")
            }
          }
          if !store.configImportIssue.isEmpty {
            VStack(alignment:.leading,spacing:8) {
              Label("需要处理配置",systemImage:"exclamationmark.triangle").font(.headline)
              Text(store.configImportIssue).textSelection(.enabled)
            }.padding(18).frame(maxWidth:.infinity,alignment:.leading).background(Color.orange.opacity(0.12),in:RoundedRectangle(cornerRadius:10))
          } else if store.configImportReview==nil {
            Text(store.connectionStatus.hasPrefix("已导入") ? store.connectionStatus : "选择文件后可以核对新增的服务商、模型与字段映射。密钥需要在钥匙串中单独配置。").foregroundStyle(.secondary)
          }
        }
      }
    case "授权记录": GrantSettings()
    case "权限与数据": DataSettingsView()
    case "聊天检索": IndexSettingsView()
    case "记忆与知识库": KnowledgeView()
    default:
      Form {
        Section("DSH 兼容环境") {
          LabeledContent("当前状态", value: "未开启")
          Text("请从左侧选择一个设置项目。").foregroundStyle(.secondary)
        }
      }.formStyle(.grouped)
    }
  }
  }
  private var models: some View {
    ProviderConfigurationView { model, page in selectedModel = model.id; modelPage = page; editing = model }
  }
  private func protocolLabel(_ id: String) -> String {
    switch id {
    case "chat": return "Chat"
    case "responses": return "Responses"
    case "anthropic": return "Messages"
    case "ollama": return "Ollama"
    default: return id
    }
  }
}
struct ModelEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @Binding var page: String
  let onClose: () -> Void
  @State private var draft: ModelProfile
  @State private var secret = ""
  @State private var originalSecret: String?
  @State private var credentialLoaded = false
  @State private var credentialRead: UUID?
  @State private var credentialReadIssue: ModelCredentialError?
  @State private var credentialSave: UUID?
  @State private var saveRequiresAuthorization = false
  @State private var editorInstance = UUID()
  private let original: ModelProfile
  @State private var error = ""
  @State private var ownerEpoch: Int64?
  @State private var warning = ""
  @State private var deploymentVisible = false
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
  init(profile: ModelProfile, page: Binding<String>, onClose: @escaping () -> Void) {
    original = profile
    _page = page
    self.onClose = onClose
    _draft = State(initialValue: profile)
  }
  private var hasActiveChat: Bool { store.chats.contains { $0.active && $0.model == draft.id } }
  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      HStack(spacing: 18) {
        Button("‹ 模型列表", action: onClose).buttonStyle(.plain)
        Spacer()
        Button("模型名称与 ID") { page = "connection" }.disabled(page == "connection")
        Button("高级设置") { page = "advanced" }.disabled(page == "advanced")
        Button("上下文预算") { page = "budget" }.disabled(page == "budget")
      }.font(.callout)
      Form {
        if page == "connection" {
          Section("模型") {
            TextField("名称", text: $draft.name).accessibilityIdentifier("model.name")
            Picker(
              "服务商",
              selection: Binding(
                get: { draft.providerID ?? "" },
                set: { id in
                  if let provider = store.providers.first(where: { $0.id == id }) {
                    draft = provider.applying(to: draft)
                  } else {
                    draft.providerID = nil
                    draft.credentialID = nil
                    draft.credentialRevision = nil
                  }
                  credentialLoaded = false
                  originalSecret = nil
                  secret = ""
                  loadSecret()
                })
            ) {
              if original.providerID == nil { Text("独立连接（旧配置）").tag("") }
              ForEach(store.providers) { Text($0.name).tag($0.id) }
            }.accessibilityIdentifier("model.provider")
            if draft.providerID == nil {
            TextField("服务地址", text: connectionField(\.endpoint)).accessibilityIdentifier("model.endpoint")
              .disabled(draft.providerID != nil)
            if draft.authentication == "deepseek-account" {
              Text("DeepSeek / DSH 专用账号认证；api.deepseek.com 是服务域名，/anthropic 是 DeepSeek 的 Messages 兼容路径，不是 Anthropic 服务。")
                .font(.caption).foregroundStyle(.secondary)
            }
            } else { Text("服务地址、协议与凭据在服务商设置中统一管理。").font(.caption).foregroundStyle(.secondary) }
            ModelInventoryField(profile: $draft, secret: draft.providerID == nil && secret != (originalSecret ?? "") ? secret : nil)
            TextField("模型 ID（可手动填写）", text: connectionField(\.model)).accessibilityIdentifier("model.id")
            if draft.providerID == nil {
            Picker("协议", selection: connectionField(\.protocolName)) {
              Text("Chat Completions").tag("chat")
              Text("Responses").tag("responses")
              Text(draft.authentication == "deepseek-account" ? "DeepSeek / DSH Messages" : "Anthropic Messages").tag("anthropic")
              Text("Ollama").tag("ollama")
              Text("Gemini").tag("gemini")
            }.accessibilityIdentifier("model.protocol").disabled(draft.providerID != nil)
            if draft.providerID == nil {
              SecureField("API 密钥", text: $secret).accessibilityIdentifier("model.key").disabled(
                !credentialLoaded || draft.authentication == "none" || credentialRead != nil)
              Text("留空保留已有密钥；填写新值才会替换。").font(.caption).foregroundStyle(.secondary)
              if draft.authentication != "none" {
                Button("读取已有密钥") { readExistingSecret(allowInteraction: false) }
                  .disabled(credentialRead != nil || credentialSave != nil)
                  .accessibilityIdentifier("model.key.read")
                if credentialReadIssue?.requiresAuthorization == true {
                  Button("授权并读取") { readExistingSecret(allowInteraction: true) }
                    .disabled(credentialRead != nil || credentialSave != nil)
                    .accessibilityIdentifier("model.key.retry")
                }
                if credentialRead != nil {
                  ProgressView("正在读取密钥…").controlSize(.small)
                }
                if let issue = credentialReadIssue {
                  Text(issue.title).font(.callout).foregroundStyle(.orange)
                }
              }
            } else {
              Text("连接和凭据由所选服务商管理。").font(.caption).foregroundStyle(.secondary)
            }
            if let reference = draft.keyEnvironment, !reference.isEmpty {
              Text("旧配置密钥引用：\(reference)。本应用不会读取这个环境变量，请单独填写密钥。").font(.caption).foregroundStyle(
                .secondary)
            }
            Picker(
              "认证方式",
              selection: Binding(
                get: { draft.authentication ?? "auto" }, set: { draft.authentication = $0 })
            ) {
              Text("按协议选择").tag("auto")
              Text("Bearer Token").tag("bearer")
              Text("无需认证").tag("none")
            }.disabled(draft.providerID != nil)
            }

          }
        }
        if page == "advanced" {
          Section("输入能力声明") {
            Picker(
              "支持的输入",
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
              Text("尚未确认").tag("unknown")
              Text("仅文本").tag("text")
              if ["chat", "responses", "anthropic", "gemini"].contains(draft.protocolName) {
                Text("文本与图片").tag("image")
              } else if draft.inputModalities?.contains("image") == true {
                Text("文本与图片（当前协议不支持）").tag("image")
              }
            }.disabled(draft.capabilitiesRecord != nil)
              .accessibilityIdentifier("model.input-modalities")
            Text(draft.capabilitiesRecord == nil
              ? "按服务实际支持的输入填写。含图片的聊天不会静默丢弃图片后切换到文本模型。"
              : "输入能力来自当前连接的服务观察。重新检查服务可刷新；手动声明不会覆盖这份观察。")
              .font(.caption).foregroundStyle(.secondary)
          }
          Section("请求选项") {
            Toggle("在聊天快捷选择中显示",isOn:Binding(get:{draft.isChatVisible},set:{draft.chatVisible=$0})).accessibilityIdentifier("model.chatVisible")
            Button {
              page = "budget"
            } label: {
              LabeledContent(
                "上下文预算",
                value: draft.contextRange.map { "\($0.selected) / 最大 \($0.maximum)  ›" }
                  ?? "能力待确认  ›")
            }.buttonStyle(.plain)
            TextField("最大输出 tokens", value: $draft.maxOutput, format: .number)
              .accessibilityIdentifier("model.output")
            Text("请按服务部署能力设置输出限制；当前不将未知窗口显示为已确认能力。").font(.caption).foregroundStyle(.secondary)
            Toggle(
              "自定义温度",
              isOn: Binding(
                get: { draft.temperature != nil }, set: { draft.temperature = $0 ? 1 : nil })
            ).disabled(draft.protocolName == "anthropic")
            if draft.temperature != nil {
              TextField(
                "温度（0–2）",
                value: Binding(get: { draft.temperature ?? 1 }, set: { draft.temperature = $0 }),
                format: .number
              )
              .accessibilityIdentifier("model.temperature")
            }
            Picker(
              "推理强度",
              selection: Binding(
                get: { draft.selectedThinkingControl },
                set: { draft.setThinkingControl($0) })
            ) {
              ForEach(draft.availableEfforts,id: \.self) { Text(effortLabel($0)).tag($0) }
            }.disabled(draft.availableEfforts.count <= 1).accessibilityIdentifier("model.reasoningEffort")
            DisclosureGroup("推理能力声明") {
              Toggle("支持独立思考开关（Chat）",isOn:Binding(get:{draft.thinkingToggleSupported == true},set:{draft.thinkingToggleSupported=$0})).disabled(draft.protocolName != "chat")
              capability("允许关闭推理", id: "none")
              capability("支持低／中／高强度", id: "levels")
              capability("支持 xhigh（Chat／Responses）", id: "xhigh").disabled(
                !["chat", "responses"].contains(draft.protocolName))
              ForEach(["minimal","low","medium","high","max","ultra"],id: \.self) { value in capability("支持" + effortLabel(value),id:value) }
              Text("按实际服务能力填写；能力声明不代表已完成真实模型验证。").font(.caption).foregroundStyle(.secondary)
            }
            Toggle(
              "关闭模型思考（兼容服务选项）",
              isOn: Binding(
                get: { draft.enableThinking == false },
                set: { draft.enableThinking = $0 ? false : nil })
            ).disabled(draft.protocolName != "chat")
            LabeledContent("上下文压缩", value: draft.compactionStrategy ?? "跟随全局策略")
            Text("不支持的参数不会发送。保存后从下一回合生效。").font(.caption).foregroundStyle(.secondary)
          }
        }
        if page == "budget" {
          Section("当前聊天草稿") {
            chatBudgetPreviewSection
          }
          Section("全局模型能力与预算") {
            if capabilityConnectionMatchesSaved, let record = draft.capabilitiesRecord {
              Text(record.sourceDescription).font(.callout).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("model.capabilities.source")
              DisclosureGroup("能力来源与版本", isExpanded: $capabilityDetailsVisible) {
                LabeledContent("观察时间", value: Date(timeIntervalSince1970: Double(record.source.observedAt)).formatted())
                LabeledContent("记录版本", value: "\(draft.capabilitiesRevision?.prefix(8) ?? "")…")
                LabeledContent("模型版本", value: record.modelRevision ?? "服务未报告")
                LabeledContent("Tokenizer 版本", value: record.tokenizerRevision ?? "服务未报告，不能声称精确计量")
                LabeledContent("协议投影版本", value: record.binding.protocolRevision)
                Text("连接、模型或凭据引用变化后，旧观察不能继续用于当前连接。")
                  .font(.caption).foregroundStyle(.secondary)
              }.accessibilityIdentifier("model.capabilities.details")
                .accessibilityAction { capabilityDetailsVisible.toggle() }
            } else if draft.contextLimit != nil || draft.inputLimit != nil || draft.deploymentLimit != nil {
              Text("这些数值是未经绑定核验的配置声明；手填和导入不会变成已核验的服务能力。可保存连接后重新检查服务。")
                .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("model.capabilities.unverified")
            }
            if draft.capabilityIssue != nil {
              Text("旧服务能力记录与当前连接不匹配或暂不可用。请重新检查服务；原始记录保留。")
                .foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("model.capabilities.stale")
            }
            if let capability = draft.contextLimit {
              let estimated = draft.contextSource == "服务返回输入上限，作为保守总窗口使用"
                || draft.contextSource == "provider-input-limit-conservative"
              LabeledContent(estimated ? "保守总窗口估算" : "模型总窗口上限", value: "\(capability) tokens")
            }
            if let inputLimit = draft.knownInputLimit {
              LabeledContent("模型输入上限", value: "\(inputLimit) tokens")
                .accessibilityIdentifier("model.inputLimit")
            }
            if draft.contextLimit != nil || draft.knownInputLimit != nil {
              let source = draft.contextSource == "provider-model-inventory" ? "服务模型目录声明" : draft.contextSource
              Text(source ?? "服务能力信息").font(.caption).foregroundStyle(.secondary)
            }
            DisclosureGroup("部署能力与协议余量", isExpanded: $deploymentVisible) {
              TextField(
                "部署窗口上限（0 表示未知）",
                value: Binding(
                  get: { draft.deploymentLimit ?? 0 },
                  set: {
                    draft.deploymentLimit = $0 > 0 ? $0 : nil
                    draft.contextBudget = nil
                  }), format: .number
              )
              .accessibilityIdentifier("model.contextLimit")
              TextField(
                "部署最大输出（0 表示未知）",
                value: Binding(
                  get: { draft.outputLimit ?? 0 }, set: { draft.outputLimit = $0 > 0 ? $0 : nil }),
                format: .number)
              TextField(
                "协议与工具余量",
                value: Binding(
                  get: { draft.contextReserve ?? 512 },
                  set: {
                    draft.contextReserve = max(0, $0)
                    draft.contextBudget = nil
                  }), format: .number)
              Text("手动填写的是部署声明，不会标记为已实测的服务能力。").font(.caption).foregroundStyle(.secondary)
            }
            deploymentConfirmationSection
            Text(chatBudgetEnabled && matchingBudgetPreview != nil
              ? "下方预算使用当前聊天草稿的估算保护下限；保存仍会更新此全局模型配置。"
              : "下方仅校验全局模型能力，不代表当前聊天草稿能放入窗口。")
              .font(.caption).foregroundStyle(.secondary)
            if chatBudgetRangeConflict {
              Text("当前聊天草稿没有有效预算范围。请缩短草稿、减少来源，或确认更大的部署窗口后刷新。也可关闭聊天下限，仅编辑全局能力预算。")
                .foregroundStyle(.orange).textSelection(.enabled)
                .accessibilityIdentifier("model.chatBudget.conflict")
            } else if let range = draft.editorContextRange(
              choice: draft.contextBudget == 0 ? nil : draft.contextBudget, protectedInput: currentProtectedInput) {
              LabeledContent(currentProtectedInput == nil ? "全局上下文预算" : "当前聊天草稿预算", value: "\(range.selected) tokens")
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
                Button("使用能力上限 \(range.maximum)") {
                  clearReferenceApplication(manualEdit: true)
                  draft.contextBudget = nil
                  budgetInput = nil
                  budgetNotice = ""
                }
                Spacer()
                Text("\(range.maximum)")
              }.font(.caption)
              TextField(
                "精确预算值",
                text: Binding(
                  get: { budgetInput ?? String(range.selected) },
                  set: { value in
                    if let number = Int(value) { setBudget(number) }
                    budgetInput = value
                  }))
                .accessibilityIdentifier("model.contextBudget.precise")
              if invalidBudgetInput {
                Text("请输入有效的整数；规划上限须在 0 到 \(Int32.max) 之间。保存前请修正无效输入。")
                  .font(.caption).foregroundStyle(.red)
                  .accessibilityIdentifier("model.contextBudget.invalidInput")
              }
              if !budgetNotice.isEmpty { Text(budgetNotice).font(.caption).foregroundStyle(.secondary) }
              contextRecommendationSection
              Text(
                "已预留 \(range.output) 输出与 \(draft.contextReserve ?? 512) 协议余量。能力上限取模型、部署和客户端限制的交集。聊天下限仅在匹配的当前草稿预览有效时应用，发送前仍会重新检查请求。"
              ).font(.caption).foregroundStyle(.secondary)
              LabeledContent(
                "预算分配",
                value:
                  "输入 \(range.input_budget) · 输出 \(range.output) · 余量 \(draft.contextReserve ?? 512)"
              )
            } else {
              Text(
                draft.maxOutput <= 0 ? "最大输出必须大于 0，请先填写有效的输出限制。" :
                draft.hasContextBudgetConflict
                  ? "输出或协议余量与可用窗口、输入上限不匹配，请调整预算参数。" : "总窗口上限未知。确认模型总窗口或部署窗口后，可调整总预算。"
              )
              .font(.caption).foregroundStyle(.secondary)
              HStack {
                Button("填写部署能力…") { deploymentVisible = true }
              }
            }
            if store.profiles.contains(where: { $0.id == draft.id }) {
              Button("重新检查服务能力") { store.testConnection(profile: draft.id) }
                .disabled(!capabilityConnectionMatchesSaved || store.checkingConnection)
                .accessibilityIdentifier("model.capabilities.refresh")
              if !store.connectionStatus.isEmpty {
                Text(store.connectionStatus).font(.callout).textSelection(.enabled)
                  .accessibilityIdentifier("model.capabilities.status")
              }
            }
            TextField("最大输出 tokens", value: $draft.maxOutput, format: .number)
              .accessibilityIdentifier("model.outputBudget")
            Picker(
              "压缩策略",
              selection: Binding(
                get: { draft.compactionStrategy ?? "global" },
                set: { draft.compactionStrategy = $0 == "global" ? nil : $0 })
            ) {
              Text("跟随统一配置").tag("global")
              Text("语义摘要 + 近期原文").tag("semantic")
              Text("仅保留近期原文").tag("recent")
            }
          }
        }
      }.formStyle(.grouped)
      if !warning.isEmpty { Text(warning).font(.callout).foregroundStyle(.orange) }
      if !error.isEmpty { Text(error).foregroundStyle(.red) }
      if invalidBudgetInput {
        Text("上下文预算有无效整数。请返回「上下文预算」修正输入后保存。")
          .font(.caption).foregroundStyle(.red)
          .accessibilityIdentifier("model.contextBudget.saveBlocked")
      }
      HStack {
        if store.profiles.contains(where: { $0.id == draft.id }) {
          Button("删除模型…", role: .destructive) { remove() }.disabled(hasActiveChat || credentialSave != nil)
        }
        Spacer()
        Button("取消", action: onClose)
        if saveRequiresAuthorization {
          Button("授权并保存") { save(allowInteraction: true) }
            .accessibilityIdentifier("model.authorizeSave")
            .disabled(credentialSave != nil || credentialRead != nil || invalidBudgetInput || referenceApplyWorking || referencePriceLoading)
        }
        Button("保存") { save(allowInteraction: false) }.buttonStyle(.borderedProminent).accessibilityIdentifier(
          "model.save"
        ).disabled(credentialRead != nil || credentialSave != nil || store.checkingConnection
          || draft.maxOutput <= 0 || draft.hasContextBudgetConflict || invalidBudgetInput || referenceApplyWorking || referencePriceLoading)
        if credentialSave != nil {
          ProgressView("正在保存密钥…").controlSize(.small)
        }
      }
    }.frame(maxWidth: .infinity, minHeight: 530).disabled(store.configSaving).onAppear(
      perform: {
        ownerEpoch = store.identityEpoch
        budgetPreviewVisible = true
        loadSavedReferencePrice()
        scheduleBudgetPreview()
        normalizeBudget()
        if draft.protocolName != "chat", draft.enableThinking != nil || draft.chatTemplate != nil {
          draft.enableThinking = nil
          draft.chatTemplate = nil
          warning = "旧配置包含当前协议不支持的兼容选项。保存后将移除这些选项；尚未发送测试或聊天请求。"
        }
        if draft.chatTemplate?.isEmpty == true { draft.chatTemplate = nil }
        if page == "connection" { loadSecret() }
      }
    )
    .onChange(of: store.identityEpoch) { _, _ in
      credentialRead = nil
      credentialSave = nil
      onClose()
    }
    .onDisappear {
      referencePriceTask?.cancel()
      referencePriceRequest = UUID()
      budgetPreviewVisible = false
      invalidateBudgetPreview()
      credentialRead = nil
      credentialSave = nil
      editorInstance = UUID()
    }
    .onChange(of: draft) { before, after in
      saveRequiresAuthorization = false
      if !after.hasSameDeploymentRoute(as: before) {
        referencePriceTask?.cancel()
        referencePriceRequest = UUID()
        referencePriceLoading = false
        referencePrice = nil
        clearReferenceApplication()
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
    .onChange(of: secret) { _, _ in saveRequiresAuthorization = false }
    .onChange(of: draft.authentication) { _, _ in loadSecret() }
    .onChange(of: page) { _, next in
      if next == "connection" && !credentialLoaded { loadSecret() }
      if next == "budget" { loadSavedReferencePrice() }
      scheduleBudgetPreview()
    }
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
      // A fresh bound observation owns these fields. Keeping a dirty manual
      // modality beside its read-only receipt would make the editor unsavable.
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
      // Keep authoritative projections separate from editable declarations.
      // Dirty W/O remain dirty; confirmedDeploymentRecord rejects their old receipt.
      draft.deploymentCapabilitiesRecord = after.deploymentCapabilitiesRecord
      draft.deploymentCapabilitiesRevision = after.deploymentCapabilitiesRevision
      draft.deploymentCapabilityIssue = after.deploymentCapabilityIssue
    }
    .sheet(item: $deploymentReview) { review in
      DeploymentConfirmationView(review: review,
        issue: deploymentReviewIssue(review), working: deploymentConfirmationWorking,
        cancel: { deploymentReview = nil }, confirm: { confirmDeployment(review) })
    }
  }
  private var savedDeploymentProfile: ModelProfile? {
    store.profiles.first(where: { $0.id == draft.id })
  }
  private var deploymentDraftIssue: String? {
    guard ownerEpoch == store.identityEpoch, let saved = savedDeploymentProfile else {
      return "请先保存模型配置，再审核其部署声明。"
    }
    guard credentialRead == nil, credentialSave == nil,
      secret == (originalSecret ?? ""), draft == saved else {
      return "本页有未保存的编辑或凭据变化，请先保存，再审核保存版本。"
    }
    return nil
  }
  private func deploymentReviewIssue(_ review: ModelDeploymentReview) -> String? {
    if let issue = deploymentDraftIssue { return issue }
    guard draft == review.profile else { return "审核中的保存版本已变化，请取消后重新审核。" }
    return store.deploymentConfirmationIssue(review)
  }
  @ViewBuilder private var deploymentConfirmationSection: some View {
    VStack(alignment: .leading, spacing: 10) {
      Text("部署声明的用户确认").font(.headline)
      if capabilityConnectionMatchesSaved, let record = draft.confirmedDeploymentRecord {
        Text("已记录用户确认 · \(Date(timeIntervalSince1970: Double(record.source.observedAt)).formatted())")
          .accessibilityIdentifier("model.deployment.confirmed")
        Text("用户确认与上方服务观察独立保存；这不是实测容量或精确 token 计量。")
          .font(.caption).foregroundStyle(.secondary)
        Text("确认记录版本：" + (draft.deploymentCapabilitiesRevision ?? ""))
          .font(.caption).textSelection(.enabled)
      } else if draft.deploymentCapabilityIssue != nil {
        Text("旧部署确认已失效或与当前保存配置不匹配；原声明仍保留，需要重新审核。")
          .foregroundStyle(.orange).accessibilityIdentifier("model.deployment.stale")
      } else {
        Text("当前部署数值仅是配置声明，尚无匹配本页设置的用户确认记录。")
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.deployment.unconfirmed")
      }
      if let issue = deploymentDraftIssue { Text(issue).font(.caption).foregroundStyle(.secondary) }
      HStack {
        Button("审核已保存部署声明…") {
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
            || store.hasChatRuns || store.configSaving || store.checkingConnection || hasActiveChat)
        Button("重新读取保存配置") {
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
      unsavedCredential: secret != (originalSecret ?? "")
        || !ChatBudgetPreview.matchesPersistedConnection(preview, original))
  }
  private var matchingBudgetPreview: ChatBudgetPreview? {
    guard budgetPreviewVisible, page == "budget", budgetPreviewResultKey == budgetPreviewKey,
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
      LabeledContent("聊天", value: chat.title.isEmpty ? chat.id : chat.title)
    }
    Text("使用当前输入框草稿与已选来源；不发送模型请求，也不保存设置。")
      .font(.caption).foregroundStyle(.secondary)
    Toggle("应用当前聊天草稿下限", isOn: $chatBudgetEnabled)
      .accessibilityIdentifier("model.chatBudget.enabled")
    HStack {
      Button("刷新文件与来源") { scheduleBudgetPreview(immediate: true) }
        .accessibilityIdentifier("model.chatBudget.refresh")
      if budgetPreviewLoading { ProgressView("正在准备草稿快照…").controlSize(.small) }
    }
    if let reason = budgetPreviewKey.unavailableReason {
      Text(reason).foregroundStyle(.secondary).textSelection(.enabled)
        .accessibilityIdentifier("model.chatBudget.unavailable")
    } else if let preview = matchingBudgetPreview {
      LabeledContent("估算保护输入", value: "\(preview.protectedInput!) tokens")
        .accessibilityIdentifier("model.chatBudget.protectedInput")
      LabeledContent("估算完整输入", value: "\(preview.fullInput!) tokens")
      LabeledContent("草稿所需最小窗口", value: "\(preview.minimumWindow!) tokens")
        .accessibilityIdentifier("model.chatBudget.minimum")
      LabeledContent("可用窗口上限", value: "\(preview.maximumWindow!) tokens")
      LabeledContent("输出 / 协议余量 / 工具数",
        value: "\(preview.outputReserve!) / \(preview.protocolReserve!) / \(preview.toolCount!)")
      if preview.requiresSummary == true {
        Text("仍需语义摘要。此处仅检查必要保护下限，尚未执行摘要，也未证明完整请求可用。")
          .font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
      }
      if preview.canFit == false {
        Text("当前窗口未通过这份草稿的估算保护下限检查。请调整预算或输入后重新预览；压缩结果尚未预测。")
          .foregroundStyle(.orange).textSelection(.enabled)
      }
      if let reason = preview.reason, !reason.isEmpty {
        Text(reason).font(.callout).textSelection(.enabled)
      }
      Text("启发式 token 估算，可能低估实际用量，不是真实 tokenizer 保证。文件变更后请刷新；发送时会重新准备与校验。")
        .font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
    } else if !budgetPreviewIssue.isEmpty {
      Text(budgetPreviewIssue).foregroundStyle(.secondary).textSelection(.enabled)
        .accessibilityIdentifier("model.chatBudget.unavailable")
    } else if !budgetPreviewLoading {
      Text("尚无当前草稿的有效预览，请刷新。下方保留全局能力配置语义。")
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
    guard budgetPreviewVisible, page == "budget" else { return }
    let key = budgetPreviewKey
    guard key.unavailableReason == nil else { return }
    let request = budgetPreviewRequest
    let price = referencePrice?.isFresh == true ? referencePrice?.id : nil
    let planning = draft.contextPlanningInputLimit
    budgetPreviewLoading = true
    let work = DispatchWorkItem {
      guard budgetPreviewVisible, page == "budget", budgetPreviewRequest == request,
        store.identityEpoch == key.epoch, budgetPreviewKey == key else { return }
      store.previewChatBudget(key, referencePrice: price, referencePlanningInput: planning) { reply, raw in
        guard budgetPreviewVisible, page == "budget", budgetPreviewRequest == request,
          store.identityEpoch == key.epoch, budgetPreviewKey == key else { return }
        budgetPreviewWork = nil
        budgetPreviewLoading = false
        guard reply.ok, let preview = reply.data else {
          budgetPreviewIssue = "当前草稿预览不可用，请稍后刷新。"
          return
        }
        guard preview.available else {
          budgetPreviewIssue = preview.reason ?? "当前来源快照暂不可估算。"
          return
        }
        guard preview.hasMeasurement else {
          budgetPreviewIssue = "预览未返回完整的估算快照，暂不应用聊天下限。"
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
      TextField("单次输入规划上限（0 为未设置）", text: Binding(
        get: { planningInput ?? String(draft.contextPlanningInputLimit ?? 0) },
        set: { text in
          planningInput = text
          guard let value = Int(text), (0...Int(Int32.max)).contains(value) else { return }
          draft.contextPlanningInputLimit = value == 0 ? nil : value
          budgetNotice = ""
        }))
        .accessibilityIdentifier("model.contextBudget.planningInput")
      Text("可按部署容量或单次费用计划填写，单位为输入 token，包含协议余量。")
        .font(.caption).foregroundStyle(.secondary)
      if draft.contextPlanningInputLimit != nil {
        if !capabilityConnectionMatchesSaved {
          Text("请先保存连接并重新检查能力。")
        } else if chatBudgetEnabled && currentProtectedInput == nil {
          Text("请刷新当前草稿的保护下限，或关闭聊天下限以预览全局建议。")
        } else {
          let (status, range) = draft.contextRecommendation(protectedInput: currentProtectedInput ?? 0)
          if status == DC_CONTEXT_VALID {
            Button("应用建议 \(range.recommended) tokens") {
              setBudget(Int(range.recommended))
            }.accessibilityIdentifier("model.contextBudget.applyRecommendation")
          } else if status == DC_CONTEXT_UNKNOWN {
            Text("需要服务报告或用户确认的总窗口才能给出建议。")
          } else {
            Text("当前输入规划上限无法容纳保护内容与预留。")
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
  private var referencePriceCanRefresh: Bool {
    capabilityConnectionMatchesSaved && !hasActiveChat && !store.hasChatRuns
      && !store.busy && !store.configSaving && !store.checkingConnection
      && credentialRead == nil && credentialSave == nil && !referencePriceLoading
  }
  private var referenceCostRecommendationSection: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text("当前草稿的费用建议").font(.headline)
      HStack {
        Button("刷新公开价格") { refreshReferencePrice() }
          .accessibilityIdentifier("model.referencePrice.refresh")
          .disabled(!referencePriceCanRefresh || referenceApplyWorking)
        if referencePriceLoading { ProgressView("读取公开模型目录…").controlSize(.small) }
      }
      if let quote = referencePrice {
        LabeledContent("目录列示输入参考价", value: "\(quote.inputRate) \(quote.currency) / 百万 tokens")
          .accessibilityIdentifier("model.referencePrice.rate")
        Text("\(quote.provider) · \(quote.model) · \(Date(timeIntervalSince1970: Double(quote.observedAt)).formatted())")
          .font(.caption).textSelection(.enabled)
        if let url = URL(string: quote.sourceURL) { Link("查看公开价格来源", destination: url).font(.caption) }
        if !quote.isFresh {
          Text("这份参考记录已超过本应用的六小时更新周期，请刷新。")
            .foregroundStyle(.secondary)
        }
      } else {
        Text("刷新公开价格后，结合当前完整请求、策略与已确认能力计算建议。")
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
        Text("建议快照已变化。请重新应用费用建议，或手动调整窗口后保存。")
          .font(.callout).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.referenceAdvice.stale")
      }
      Text("比较的是输入容量填满时的公开目录参考费用；未使用的容量不会计费。这不是当前草稿账单或当前分时价，也不含输出、缓存、折扣和其他费用。")
        .font(.caption).foregroundStyle(.secondary)
      if let applied = draft.contextAdviceReceipt {
        Text("上次保存的费用建议：\(applied.selectedWindow) tokens · \(Date(timeIntervalSince1970: Double(applied.appliedAt)).formatted())")
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("model.referenceAdvice.saved")
      }
    }.fixedSize(horizontal: false, vertical: true)
  }
  private func referenceAdviceDetails(_ advice: ModelReferenceAdvice) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      LabeledContent("建议窗口", value: "\(advice.selectedWindow ?? 0) tokens")
        .accessibilityIdentifier("model.referenceAdvice.window")
      if let small = advice.minimumCharge?.presentation, let large = advice.maximumCharge?.presentation {
        Text("满足当前策略的窗口 \(advice.minimumCandidate ?? 0)：\(small) USD；可用最大窗口 \(advice.maximumCandidate ?? 0)：\(large) USD。")
          .font(.caption).textSelection(.enabled)
      }
      Text(advice.equalCharge == true
        ? "参考费用相同，建议保留较大的有效窗口。"
        : "在当前完整请求满足策略的条件下，建议参考输入费用较低的窗口。")
        .font(.caption).foregroundStyle(.secondary)
      if let receipt = advice.receipt, receipt.measurementQuality == "estimate" {
        Text("请求用量为条件估算，另保留 \(receipt.marginTokens) tokens 协议余量；建议不代表精确 token 或容量保证。")
          .font(.caption).foregroundStyle(.secondary)
      }
      HStack {
        Button("应用费用建议") { applyReferenceAdvice() }
          .accessibilityIdentifier("model.referenceAdvice.apply")
        Button("恢复建议值") { applyReferenceAdvice() }
          .accessibilityIdentifier("model.referenceAdvice.restore")
          .disabled(!usedReferenceAdvice)
        if referenceApplyWorking { ProgressView("核对来源…").controlSize(.small) }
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
    guard budgetPreviewVisible, page == "budget", referencePriceCanRefresh,
      referencePrice?.isFresh != true else { return }
    let request = UUID(), instance = editorInstance, id = draft.id
    referencePriceRequest = request
    store.readReferencePrice(model: id, revision: store.configRevision) { quote in
      guard referencePriceRequest == request, editorInstance == instance, draft.id == id,
        budgetPreviewVisible, page == "budget", capabilityConnectionMatchesSaved,
        let quote else { return }
      referencePrice = quote
      referencePriceIssue = "已读取有效期内的公开参考价格。"
      scheduleBudgetPreview(immediate: true, keepMeasurement: true)
    }
  }
  private func refreshReferencePrice() {
    guard referencePriceCanRefresh else { return }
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
        let observation = try await PublicModelPricing.fetch(route: route)
        try Task.checkCancellation()
        guard referencePriceRequest == request, editorInstance == instance,
          store.identityEpoch == epoch, store.configRevision == revision,
          draft.id == id, ReferencePriceRoute(endpoint: draft.endpoint, model: draft.model,
            protocolName: draft.protocolName, authentication: draft.authentication) == route else {
          if referencePriceRequest == request, editorInstance == instance, store.identityEpoch == epoch {
            referencePriceLoading = false
            referencePriceTask = nil
            referencePriceIssue = "配置已变化，公开价格未应用；请重新刷新。"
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
            referencePriceIssue = "已更新公开参考记录，尚未修改或保存窗口。"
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
    guard budgetPreviewVisible, page == "budget" else { return }
    guard let price = referencePrice, price.isFresh else {
      referencePriceIssue = "公开参考记录已过期或不可用，请刷新公开价格。"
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
      guard budgetPreviewVisible, page == "budget",
        budgetPreviewKey == key, referencePrice?.id == price.id,
        draft.contextPlanningInputLimit == planning else {
        referencePriceIssue = "草稿、价格或配置已变化，请核对新预览后应用。"
        return
      }
      guard reply.ok, let refreshed = reply.data, refreshed.hasMeasurement, let raw,
        let next = refreshed.referenceAdvice, next.usable, let nextFingerprint = next.fingerprint,
        let selected = next.selectedWindow, next.quote?.id == price.id else {
        referencePriceIssue = reply.data?.referenceAdvice?.reasonDescription ?? "未取得有效的新费用建议，请刷新。"
        return
      }
      budgetPreview = refreshed
      budgetPreviewResultKey = key
      budgetPreviewRawRequest = raw
      budgetPreviewPlanningInput = planning
      guard fingerprint == nextFingerprint else {
        referencePriceIssue = "来源已变化，建议已更新；请核对后再次应用。"
        return
      }
      setBudget(Int(selected), usingReferenceAdvice: true)
      guard draft.contextBudget == Int(selected) else {
        referencePriceIssue = "当前编辑范围不能应用这份建议，请刷新能力与草稿。"
        return
      }
      appliedReferenceAdvice = ContextAdviceApplication(model: draft.id, previewRequest: raw,
        expectedFingerprint: nextFingerprint, selectedWindow: selected)
      appliedReferenceKey = key
      appliedReferencePlanningInput = planning
      referenceApplicationNeedsRefresh = false
      usedReferenceAdvice = true
      budgetNotice = "已应用费用建议，尚未保存；保存时会再次核对来源。"
    }
  }
  private func setBudget(_ value: Int, usingReferenceAdvice: Bool = false, manualEdit: Bool = true) {
    guard !chatBudgetRangeConflict,
      let range = draft.editorContextRange(choice: value, protectedInput: currentProtectedInput),
      draft.setEditorContextBudget(value, protectedInput: currentProtectedInput) else { return }
    if !usingReferenceAdvice { clearReferenceApplication(manualEdit: manualEdit) }
    budgetInput = nil
    budgetNotice = draft.contextBudget == value ? "" : "预算已调整到有效范围 \(range.minimum)…\(range.maximum) 内；尚未保存。"
  }
  private func normalizeBudget() {
    budgetNotice = ""
    guard !chatBudgetRangeConflict, let choice = draft.contextBudget, choice != 0,
      let range = draft.editorContextRange(choice: choice, protectedInput: currentProtectedInput),
      Int(range.selected) != choice else { return }
    setBudget(choice, manualEdit: false)
  }
  private func capability(_ title: String, id: String) -> some View {
    Toggle(
      title,
      isOn: Binding(
        get: { draft.reasoningCapabilities?.contains(id) == true },
        set: { enabled in
          var values = Set(draft.reasoningCapabilities ?? [])
          if enabled {
            values.insert(id)
          } else {
            values.remove(id)
            draft.reasoningEffort = nil
          }
          draft.reasoningCapabilities =
            values.isEmpty ? nil : ["none", "levels", "xhigh", "minimal", "low", "medium", "high", "max", "ultra"].filter { values.contains($0) }
        }))
  }
  private func connectionField(_ field: WritableKeyPath<ModelProfile, String>) -> Binding<String> {
    Binding(get: { draft[keyPath: field] }, set: { value in
      guard draft[keyPath: field] != value else { return }
      var next = draft
      next[keyPath: field] = value
      next.resetConnectionCapabilities()
      draft = next
    })
  }
  private func loadSecret() {
    credentialRead = nil
    credentialReadIssue = nil
    secret = ""; originalSecret = nil; credentialLoaded = true
  }
  private func readExistingSecret(allowInteraction: Bool) {
    guard credentialRead == nil, credentialSave == nil, ownerEpoch == store.identityEpoch,
      draft.providerID == nil, draft.authentication != "none",
      !allowInteraction || credentialReadIssue?.requiresAuthorization == true else { return }
    let attempt = UUID()
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let submittedDraft = draft
    let submittedSecret = secret
    credentialRead = attempt
    readEditorCredential(submittedDraft.keychainID, allowInteraction: allowInteraction) { [self] result in
      guard credentialRead == attempt else { return }
      credentialRead = nil
      guard store.identityEpoch == epoch, store.configRevision == revision, page == "connection",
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
    store.deleteConfiguration(model: draft) { ok, message in
      if ok && message.isEmpty { onClose() }
      else { error = message }
    }
  }
  private func save(allowInteraction: Bool) {
    guard !invalidBudgetInput else {
      error = "请先修正上下文预算中的无效整数。"
      return
    }
    budgetInput = nil
    planningInput = nil
    guard credentialSave == nil, !allowInteraction || saveRequiresAuthorization else { return }
    guard credentialRead == nil, ownerEpoch == store.identityEpoch, !store.busy, !store.configSaving else {
      error = "身份已变化或配置正在使用，请重新打开后操作。"
      return
    }
    guard !store.checkingConnection else {
      error = "正在检查模型连接，请等待完成后保存。"
      return
    }
    guard ["chat", "responses", "anthropic", "ollama", "gemini"].contains(draft.protocolName),
      !draft.name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
      !draft.model.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
      let u = URL(string: draft.endpoint), ["http", "https"].contains(u.scheme ?? ""),
      u.host != nil, u.user == nil, u.password == nil, u.query == nil, draft.maxOutput > 0,
      draft.maxOutput <= min(draft.effectiveOutputLimit, 65536)
    else {
      error = "请检查模型名称、服务地址、模型 ID 与输出限制。"
      return
    }
    if draft.hasContextBudgetConflict {
      error = "上下文预算无效：输出预留和协议余量必须符合总窗口及输入上限。"
      return
    }
    if let issue = referenceApplicationSaveIssue(for: draft) {
      error = issue
      return
    }
    let keyChanged = draft.providerID == nil && credentialLoaded && secret != (originalSecret ?? "")
    var comparable = draft
    comparable.name = original.name
    if hasActiveChat && (comparable != original || keyChanged) {
      error = "这个模型仍有未完成的回合。可更改显示名称；连接、预算与凭据需要在回合结束后修改。"
      return
    }
    guard keyChanged else {
      commit(draft, credentialID: nil)
      return
    }
    guard (draft.credentialRevision ?? 0) < Int.max else {
      error = "凭据版本不可用。"
      return
    }
    let attempt = UUID()
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let submittedDraft = draft
    let token = secret
    let id = UUID().uuidString
    credentialSave = attempt
    saveRequiresAuthorization = false
    error = ""
    DispatchQueue.global(qos: .userInitiated).async { [self] in
      let result = writeCredential(id, token, allowInteraction: allowInteraction)
      DispatchQueue.main.async { [self] in
        guard credentialSave == attempt, store.identityEpoch == epoch else {
          if case .success = result { discardStagedCredential(id, instance: nil) }
          return
        }
        credentialSave = nil
        guard store.configRevision == revision, draft == submittedDraft, secret == token, !hasActiveChat else {
          error = "配置或会话状态已变化，密钥未应用。请核对后重试。"
          if case .success = result { discardStagedCredential(id, instance: editorInstance) }
          return
        }
        if case .failure(let issue) = result {
          saveRequiresAuthorization = issue.requiresAuthorization
          error = issue.requiresAuthorization
            ? "选择「授权并保存」以访问钥匙串。"
            : issue.title + "，密钥未保存。"
          return
        }
        var update = submittedDraft
        update.credentialID = id
        update.credentialRevision = (update.credentialRevision ?? 0) + 1
        if token.isEmpty { update.keyEnvironment = nil }
        commit(update, credentialID: id)
      }
    }
  }
  private func referenceApplicationSaveIssue(for profile: ModelProfile) -> String? {
    if referenceApplicationNeedsRefresh {
      return "费用建议的快照已变化。请重新应用建议，或手动编辑窗口后保存。"
    }
    if let application = appliedReferenceAdvice {
      guard let key = appliedReferenceKey, key.hasSameAdviceSource(as: budgetPreviewKey),
        appliedReferencePlanningInput == draft.contextPlanningInputLimit,
        referencePrice?.isFresh == true, profile.contextBudget == Int(application.selectedWindow) else {
        return "费用建议的快照已变化。请刷新并重新应用，或手动调整预算后保存。"
      }
    }
    return nil
  }
  private func commit(_ profile: ModelProfile, credentialID: String?) {
    if let issue = referenceApplicationSaveIssue(for: profile) {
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
      reportCommittedOnOwnerChange: credentialID != nil,
      contextAdviceApplication: appliedReferenceAdvice) { [self] ok, message in
      let current = store.identityEpoch == epoch && editorInstance == instance
      if !ok, let credentialID { discardStagedCredential(credentialID, instance: current ? instance : nil) }
      guard current else { return }
      if ok {
        store.connectionStatus = ""
        onClose()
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
        error += " 暂存凭据未能清理，请在钥匙串中核对。"
      }
    }
  }
}
