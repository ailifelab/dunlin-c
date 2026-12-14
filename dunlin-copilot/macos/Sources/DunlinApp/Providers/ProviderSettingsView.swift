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

struct ProviderSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Binding var editing: ProviderProfile?
  var onDirtyChange: (Bool) -> Void = { _ in }
  var onRequestClose: (() -> Void)?
  @State private var deletionIssue = ""
  @State private var accountManagement = false
  var body: some View {
    if let provider = editing {
      ProviderEditor(provider:provider,onDirtyChange:onDirtyChange,onSaved:{ onDirtyChange(false) }) {
        if let onRequestClose { onRequestClose() } else { editing = nil; onDirtyChange(false) }
      }.id(provider.id)
    } else {
      VStack(alignment: .leading, spacing: 20) {
        HStack {
          Text("已配置服务商").font(.headline)
          Spacer()
          Button {
            var provider = ProviderProfile()
            provider.routeID = "provider-" + provider.id.prefix(8).lowercased()
            editing = provider
          } label: {
            Label("添加服务商…", systemImage: "plus")
          }
          .buttonStyle(.borderedProminent).accessibilityIdentifier("provider.add")
        }

        if store.providers.isEmpty {
          ContentUnavailableView(
            "添加一个服务商", systemImage: "network",
            description: Text("统一管理连接地址与凭据，再为它配置多个模型。已有独立模型可以继续使用。"))
        } else {
          VStack(spacing: 16) {
            ForEach(store.providers) { provider in
                HStack(spacing: 14) {
                  Image(systemName: "network").font(.title2).foregroundStyle(.secondary)
                  VStack(alignment: .leading, spacing: 5) {
                    Text(provider.name).fontWeight(.medium)
                    Text(provider.endpoint).font(.caption).foregroundStyle(.secondary)
                    Text(provider.authentication == "deepseek-account" ? "DeepSeek / DSH 账号接入 · Messages 兼容格式" : "路由 \(provider.routeID ?? provider.id) · \(provider.protocolName)").font(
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
                      Text("尚未测试").font(.caption).foregroundStyle(.secondary)
                    }
                  }
                  Spacer()
                  Text("\(store.profiles.filter{$0.providerID==provider.id}.count) 个模型").font(
                    .callout
                  ).foregroundStyle(.secondary)
                  Button("编辑") {
                    if ["deepseek-account", "kimi-account", "chatgpt-account"].contains(provider.authentication ?? "") {
                      accountManagement = true
                    } else { editing = provider }
                  }.accessibilityIdentifier("provider.edit." + provider.id)
                  Button("删除…", role: .destructive) {
                    store.deleteConfiguration(provider: provider) { _, message in deletionIssue = message }
                  }.disabled(store.providerInUse(provider.id)).accessibilityIdentifier("provider.delete." + provider.id)
                }.padding(16).contentShape(Rectangle())
              .background(store.themeSurface,in:RoundedRectangle(cornerRadius:12))

            }
          }
        }
        if !deletionIssue.isEmpty { Text(deletionIssue).foregroundStyle(.orange) }
        DisclosureGroup("绑定或管理账号", isExpanded: $accountManagement) {
          DeepSeekAccountPanel(account: store.authorizationSessions().deepSeek).id(store.directory.path)
          PlanAccountPanel(account: store.authorizationSessions().kimi).id(store.directory.path + ":kimi")
          PlanAccountPanel(account: store.authorizationSessions().chatGPT).id(store.directory.path + ":chatgpt")
        }
        Text("保存的连接设置从下一回合生效。运行中或待恢复的回合保留原凭据。").font(.caption).foregroundStyle(.secondary)
        HStack {Button("导入配置…",action:store.importModel);Button("管理模型") { store.settingsSection = "模型" }}
      }.disabled(!store.configurationReady || store.configSaving)

    }
  }
}

struct ProviderEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  let onClose: () -> Void
  let onSaved: () -> Void
  let onDirtyChange: (Bool) -> Void
  @State private var draft: ProviderProfile
  private let original: ProviderProfile
  @State private var secret = ""
  @State private var credentialIssue: ModelCredentialError?
  @State private var originalSecret: String?
  @State private var loaded = false
  @State private var credentialDeleted = false
  @State private var error = ""
  @State private var ownerEpoch: Int64?
  @State private var testing = false
  @State private var credentialSave: UUID?
  @State private var credentialRead: UUID?
  @State private var credentialMigration: UUID?
  @State private var credentialDeletion: UUID?
  @State private var saveRequiresAuthorization = false
  @State private var editorInstance = UUID()
  @State private var cancellation: Callbacks?
  @State private var testResult: ProviderConnectionTest?
  @State private var testedIdentity: ProviderTestIdentity?
  @State private var plannedCredentialID: String?
  @State private var commandCredentialAuthorized = false
  @State private var ofmFile: URL?
  @State private var ofmEndpoint: String?
  @State private var ofmAddress = ""
  @State private var showingOFMAddress = false
  init(provider: ProviderProfile, onDirtyChange: @escaping (Bool) -> Void = { _ in }, onSaved:@escaping () -> Void,onClose: @escaping () -> Void) {
    original = provider
    self.onClose = onClose
    self.onSaved = onSaved
    self.onDirtyChange = onDirtyChange
    _draft = State(initialValue: provider)
  }
  private var dependents: [ModelProfile] { store.profiles.filter { $0.providerID == draft.id } }
  var body: some View {
    VStack(alignment: .leading, spacing: 20) {
      VStack(alignment: .leading, spacing: 24) {
        HStack(alignment: .top, spacing: 24) {
          field("显示名称") {
            TextField("服务商名称", text: $draft.name).accessibilityIdentifier("provider.name")
          }
          field("路由 ID") {
            TextField(
              "local",
              text: Binding(get: { draft.routeID ?? draft.id }, set: { draft.routeID = $0 })
            ).accessibilityIdentifier("provider.routeID")
          }
        }
        HStack(alignment: .top, spacing: 24) {
          field("协议") {
            Picker("协议", selection: $draft.protocolName) {
              Text("Chat Completions").tag("chat")
              Text("Responses").tag("responses")
              Text("Anthropic Messages").tag("anthropic")
              Text("Ollama").tag("ollama")
              Text("Gemini").tag("gemini")
            }.labelsHidden().accessibilityIdentifier("provider.protocol")
          }
          field("Base URL") {
            TextField("API 根地址", text: $draft.endpoint).accessibilityIdentifier("provider.endpoint")
          }
        }
        Picker("模型请求重试", selection: Binding(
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
          Text("默认（仅限流重试）").tag("automatic")
          Text("关闭").tag("off")
          Text("有限重试").tag("normal")
          Text("重试至回合期限").tag("always")
        }.accessibilityIdentifier("provider.retryPolicy")
        field("认证方式") {
          Picker(
            "认证方式",
            selection: Binding(
              get: { draft.authentication ?? "auto" }, set: { draft.authentication = $0 })
          ) {
            Text("按协议选择").tag("auto")
            Text("Bearer Token").tag("bearer")
            Text("无需认证").tag("none")
          }.labelsHidden().accessibilityIdentifier("provider.authentication")
        }
        HStack {
          Button("从 Our Free Model 导入…", action: chooseOFMSettings)
            .accessibilityIdentifier("provider.ofm.import")
          if ofmFile != nil {
            Button("使用实际监听地址…") { ofmAddress = ofmEndpoint ?? ""; showingOFMAddress = true }
          }
          if let ofmEndpoint { Text("本地转发 · " + ofmEndpoint).font(.caption).foregroundStyle(.secondary) }
        }.disabled(testing || !store.managingConfigurationAvailable || credentialDeletion != nil)
        if draft.authentication != "none" {
          field("API 密钥") {
            SecureField("API 密钥", text: $secret).disabled(!loaded || credentialRead != nil || credentialDeletion != nil).accessibilityIdentifier(
              "provider.key")
            Text("留空保留已有密钥；填写新值才会替换。读取已有密钥可能需要系统授权。").font(.caption).foregroundStyle(.secondary)
            Button("读取已有密钥") { readExistingSecret(allowInteraction: false) }
              .disabled(credentialRead != nil || credentialSave != nil || credentialMaintenancePending)
              .accessibilityIdentifier("provider.key.read")
            if credentialRead != nil {
              ProgressView("正在读取密钥…").controlSize(.small)
            }
            if store.providers.contains(where: { $0.id == original.id }) {
              if original.authentication == "bearer"
                || ((original.authentication ?? "auto") == "auto" && (original.credentialRevision ?? 0) > 0)
              {
                if canMigrateCredentialForCommand() {
                  Button("迁移密钥到共享凭据库…") { authorizeCredentialMigration(shared: true) }
                    .disabled(!canManageSavedCredential)
                    .accessibilityIdentifier("provider.key.authorizeCommand")
                } else if canMigrateModelCredential() {
                  Button("迁移密钥到应用凭据库…") { authorizeCredentialMigration(shared: false) }
                    .disabled(!canManageSavedCredential)
                    .accessibilityIdentifier("provider.key.migratePrivate")
                } else {
                  Text("当前应用尚未获得共享凭据库的签名授权。")
                    .font(.caption).foregroundStyle(.secondary)
                    .accessibilityIdentifier("provider.key.commandSharingUnavailable")
                }
              }
              if commandCredentialAuthorized {
                Text(canMigrateCredentialForCommand() ? "已迁移到共享凭据库。" : "已迁移到应用凭据库。").font(.caption)
                  .accessibilityIdentifier("provider.key.commandAuthorized")
              }
              Button("删除已保存凭据…", role: .destructive, action: deleteCredential)
                .disabled(!canManageSavedCredential || store.busy)
                .accessibilityIdentifier("provider.key.delete")
            }
            if credentialDeleted {
              Text("已删除本机凭据，请填写新密钥并保存。").font(.caption)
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
              if issue.requiresAuthorization {
                Button("授权并读取") { readExistingSecret(allowInteraction: true) }
                  .disabled(credentialRead != nil || credentialSave != nil || credentialMaintenancePending)
                  .accessibilityIdentifier("provider.key.retry")
              }
            }
            .padding(16).background(Color.orange.opacity(0.10), in: RoundedRectangle(cornerRadius: 10))
          }
        }
      }.textFieldStyle(.roundedBorder).controlSize(.large).disabled(testing)
      Text(
        draft.protocolName == "ollama"
          ? "Ollama 原生 API 根地址通常以 /api 结尾。" : "使用 API Key 时，明文仅存入 macOS 钥匙串；配置保留引用。"
      )
      .font(.caption).foregroundStyle(.secondary)
      if secretChanged {
        HStack(spacing:14) {
          VStack(alignment:.leading,spacing:5) {
            Label("凭据已更改",systemImage:"key").font(.headline)
            Text("保存后从下一次请求开始使用新凭据。").font(.callout)
          }
          Spacer()
          Button("撤销更改"){secret=originalSecret ?? ""}.disabled(credentialDeletion != nil)
        }.padding(16).background(Color.orange.opacity(0.10),in:RoundedRectangle(cornerRadius:10))
      }
      if let reference = draft.keyEnvironment {
        Text("导入的凭据引用：\(reference)。请单独填写密钥，不会读取环境变量。").font(.caption).foregroundStyle(.secondary)
      }
      GroupBox {
        VStack(alignment: .leading, spacing: 16) {
          Text("测试连接").font(.headline)
          ModelInventoryField(profile:Binding(get:{var model=draft.applying(to:ModelProfile());model.model=draft.testModel ?? "";return model},set:{draft.testModel=$0.model}),secret:secretChanged ? secret : nil)
          HStack(spacing: 16) {
            Text("测试模型 ID").foregroundStyle(.secondary)
            TextField(
              "模型 ID",
              text: Binding(
                get: { draft.testModel ?? "" }, set: { draft.testModel = $0.isEmpty ? nil : $0 })
            )
            .textFieldStyle(.roundedBorder).disabled(testing).accessibilityIdentifier(
              "provider.testModel")
            if testing {
              ProgressView().controlSize(.small)
              Button("取消测试") { cancellation?.cancel() }.accessibilityIdentifier(
                "provider.testCancel")
            } else {
              Button("发送测试请求", action: test)
                .disabled(
                  !loaded || !store.managingConfigurationAvailable
                    || (draft.testModel ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
                      .isEmpty
                )
                .accessibilityIdentifier("provider.test")
            }
          }
        }.padding(12)
      }.disabled(credentialMaintenancePending)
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
            if let ms = result.durationMs { Text("请求耗时 \(ms) ms") }
          }.font(.caption).foregroundStyle(.secondary)
        } else {
          Label(testing ? "正在等待模型回复…" : "尚未测试", systemImage: "circle.fill").foregroundStyle(
            .secondary)
        }
        Text("发送一条最小测试消息，最长等待 2 分钟，可取消。本地模型首次加载可能较慢；远程服务可能产生费用。结果仅覆盖所选协议与模型。").font(.caption).foregroundStyle(.secondary)
      }
      if !dependents.isEmpty {
        DisclosureGroup("关联模型（\(dependents.count)）") {
          if dependents.isEmpty { Text("尚未关联模型，可在模型设置中选择这个服务商。").foregroundStyle(.secondary) }
          ForEach(dependents) { model in LabeledContent(model.name, value: model.model) }
        }
      }
      if !error.isEmpty {
        Text(error).font(.callout).foregroundStyle(.red).accessibilityIdentifier("provider.error")
      }
      HStack {
        if store.providers.contains(where: { $0.id == draft.id }) {
          Button("删除服务商…", role: .destructive, action: remove)
            .disabled(credentialMaintenancePending || store.providerInUse(original.id))
        }
        Spacer()
        Button("取消") {
          cancellation?.cancel()
          onClose()
        }
        if saveRequiresAuthorization {
          Button("授权并保存") { save(allowInteraction: true) }
            .accessibilityIdentifier("provider.authorizeSave")
            .disabled(credentialSave != nil || credentialRead != nil || credentialMaintenancePending)
        }
        Button("保存") { save(allowInteraction: false) }.buttonStyle(.borderedProminent).accessibilityIdentifier(
          "provider.save").disabled(credentialSave != nil || credentialRead != nil || credentialMaintenancePending
            || store.configurationWaitingForAdmission)
        if credentialSave != nil {
          ProgressView("正在保存密钥…").controlSize(.small)
            .accessibilityIdentifier("provider.credentialSaving")
        }
        if credentialMigration != nil {
          ProgressView("正在迁移密钥…").controlSize(.small)
            .accessibilityIdentifier("provider.credentialMigrating")
        }
        if credentialDeletion != nil {
          ProgressView("正在删除凭据…").controlSize(.small)
            .accessibilityIdentifier("provider.credentialDeleting")
        }
      }.disabled(testing)
    }.disabled(store.configSaving).onAppear(
      perform: {
        ownerEpoch = store.identityEpoch
        loadSecret()
      })
      .onChange(of: store.identityEpoch) { _, _ in
        credentialSave = nil
        credentialRead = nil
        credentialMigration = nil
        credentialDeletion = nil
        cancellation?.cancel()
        onClose()
      }
      .onChange(of: draft.authentication) { _, value in
        if value != "bearer" || ofmEndpoint == nil { loadSecret() }
      }
      .onChange(of: draft) { _, _ in
        saveRequiresAuthorization = false
        onDirtyChange(draft != original || secret != (originalSecret ?? ""))
      }
      .onChange(of: secret) { _, _ in
        onDirtyChange(draft != original || secret != (originalSecret ?? ""))
        saveRequiresAuthorization = false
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
      .alert("Our Free Model 的实际监听地址", isPresented: $showingOFMAddress) {
        TextField("http://127.0.0.1:18900/v1", text: $ofmAddress)
        Button("导入") { readOFM(address: ofmAddress) }
        Button("取消", role: .cancel) {}
      } message: {
        Text("使用插件转发页显示的回环 Base URL。")
      }
  }

  private func chooseOFMSettings() {
    let panel = NSOpenPanel()
    panel.title = "选择 Our Free Model 的 settings.json"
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
      secret = connection.key
      originalSecret = nil
      loaded = true
      credentialIssue = nil
      error = ""
    case DC_OFM_ADDRESS_NEEDED:
      ofmAddress = ""
      showingOFMAddress = true
    case DC_OFM_DISABLED: error = "请先开启 Our Free Model 的本地转发。"
    case DC_OFM_NO_KEY: error = "未找到有效的本地转发令牌。"
    case DC_OFM_ADDRESS_INVALID: error = "请选择显式的回环地址，例如 http://127.0.0.1:18900/v1。"
    case DC_OFM_FILE: error = "无法读取 settings.json。请选择属于当前用户的私有普通文件。"
    default: error = "这个文件不是受支持的 Our Free Model 转发设置。"
    }
  }

  private func canSendCurrentCredential() -> Bool {
    guard secret.withCString({ dc_ofm_is_forward_key($0) }) != 0 else { return true }
    let local = draft.endpoint.withCString { dc_ofm_is_loopback_url($0) != 0 }
    guard draft.authentication == "bearer", local,
          ofmEndpoint == nil || ofmEndpoint == draft.endpoint else {
      error = "转发令牌只用于所导入的回环地址。请按实际监听地址重新导入。"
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
    loaded && draft.authentication != "none" && secret != (originalSecret ?? "")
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
    guard credentialSave == nil, !credentialMaintenancePending, ownerEpoch == store.identityEpoch,
      store.managingConfigurationAvailable, !testing, loaded, (original.credentialRevision ?? 0) < Int.max
    else { return }
    guard canSendCurrentCredential() else { return }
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
      testing = false
      cancellation = nil
      guard ownerEpoch == store.identityEpoch else { return }
      testResult = result
      testedIdentity = value.testIdentity
      error = message ?? ""
    }
  }
  private func loadSecret() {
    // Browsing/editing configuration must not unlock or read the Keychain.
    credentialRead = nil
    secret = ""; originalSecret = nil; credentialIssue = nil; loaded = true
  }
  private func readExistingSecret(allowInteraction: Bool) {
    guard credentialRead == nil, credentialSave == nil, !credentialMaintenancePending, ownerEpoch == store.identityEpoch,
      draft.authentication != "none", !allowInteraction || credentialIssue?.requiresAuthorization == true
    else { return }
    let attempt = UUID()
    let epoch = store.identityEpoch
    let revision = store.configRevision
    let submittedDraft = draft
    let submittedSecret = secret
    credentialRead = attempt
    readEditorCredential(submittedDraft.keychainID, allowInteraction: allowInteraction) { [self] result in
      guard credentialRead == attempt else { return }
      credentialRead = nil
      guard store.identityEpoch == epoch, store.configRevision == revision, draft == submittedDraft,
        secret == submittedSecret else { return }
      switch result {
      case .success(let value):
        credentialIssue = nil
        originalSecret = value
        secret = value ?? ""
        loaded = true
        error = ""
      case .failure(let failure):
        credentialIssue = failure
      }
    }
  }
  private func save(allowInteraction: Bool) {
    guard credentialSave == nil, credentialRead == nil, !credentialMaintenancePending,
      ownerEpoch == store.identityEpoch, store.managingConfigurationAvailable
    else {
      error = "身份已变化或配置正在使用，请重新打开后操作。"
      return
    }
    guard !draft.name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
      error = "请填写服务商名称。"
      return
    }
    guard canSendCurrentCredential() else { return }
    let changed = secretChanged
    guard changed else {
      commit(draft, credentialID: nil)
      return
    }
    guard (draft.credentialRevision ?? 0) < Int.max else {
      error = "凭据版本不可用。"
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
    saveRequiresAuthorization = false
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
          error = "配置已变化，密钥未应用。请核对后重试。"
          if case .success = result { discardStagedCredential(id) }
          return
        }
        if case .failure(let issue) = result {
          saveRequiresAuthorization = issue.requiresAuthorization
          error = credentialSaveMessage(issue)
          return
        }
        commit(value, credentialID: id)
      }
    }
  }
  private func credentialSaveMessage(_ issue: ModelCredentialError) -> String {
    if issue.requiresAuthorization {
      return "保存密钥需要访问钥匙串。可选择「授权并保存」，或稍后重试。"
    }
    switch issue {
    case .unavailable(let status) where status == errSecNoSuchKeychain || status == errSecNoDefaultKeychain:
      return "找不到可用的登录钥匙串，密钥未保存。请检查 macOS 钥匙串后重试。"
    case .unavailable(let status) where status == errSecDatabaseLocked:
      return "登录钥匙串已锁定，密钥未保存。解锁后可重试。"
    case .cancelled:
      return "已取消钥匙串授权，密钥未保存。"
    case .denied:
      return "钥匙串未授权，密钥未保存。"
    case .invalid:
      return "密钥格式不正确，密钥未保存。"
    default:
      return "暂时无法保存密钥到钥匙串，可稍后重试。"
    }
  }
  private func commit(_ provider: ProviderProfile, credentialID: String?) {
    let epoch = store.identityEpoch
    let instance = editorInstance
    store.saveProviderConnection(provider, reportCommittedOnOwnerChange: credentialID != nil) { ok, message in
      if !ok, let credentialID { discardStagedCredential(credentialID) }
      guard store.identityEpoch == epoch, editorInstance == instance else { return }
      if ok {
        onSaved()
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
        error += " 暂存凭据未能清理，请在钥匙串中核对。"
      }
    }
  }
  private func remove() {
    guard credentialSave == nil, !credentialMaintenancePending, ownerEpoch == store.identityEpoch else { return }
    store.deleteConfiguration(provider: original) { ok, message in
      if ok && message.isEmpty { onClose() }
      else { error = message }
    }
  }
  private var credentialMaintenancePending: Bool {
    credentialMigration != nil || credentialDeletion != nil
  }
  private var canManageSavedCredential: Bool {
    credentialSave == nil && credentialRead == nil && !credentialMaintenancePending
      && ownerEpoch == store.identityEpoch && store.managingConfigurationAvailable
      && !testing && !credentialDeleted
      && store.providers.first(where: { $0.id == original.id })?.keychainID == original.keychainID
  }
  private func authorizeCredentialMigration(shared: Bool) {
    guard canManageSavedCredential, shared ? canMigrateCredentialForCommand() : canMigrateModelCredential()
    else { return }
    let alert = NSAlert()
    alert.messageText = "将“" + original.name + "”的密钥迁移到" + (shared ? "共享凭据库？" : "应用凭据库？")
    alert.informativeText = shared
      ? "迁移会复制这一项密钥并保留旧条目。Command 需要签名授权到同一个访问组才能读取新条目。"
      : "迁移会复制这一项密钥并保留旧条目。Dunlin Copilot 使用自己的签名授权读取新条目。"
    alert.addButton(withTitle: "迁移密钥")
    alert.addButton(withTitle: "取消")
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    guard alert.runModal() == .alertFirstButtonReturn, canManageSavedCredential else { return }
    let attempt = UUID()
    let instance = editorInstance
    let epoch = store.identityEpoch
    let providerID = original.id
    let reference = original.keychainID
    credentialMigration = attempt
    commandCredentialAuthorized = false
    error = ""
    DispatchQueue.global(qos: .userInitiated).async { [self] in
      let status = shared ? migrateCredentialForCommand(reference) : migrateModelCredential(reference)
      DispatchQueue.main.async { [self] in
        guard credentialMigration == attempt, editorInstance == instance else { return }
        credentialMigration = nil
        guard store.identityEpoch == epoch,
          store.providers.first(where: { $0.id == providerID })?.keychainID == reference else { return }
        commandCredentialAuthorized = status == errSecSuccess
        switch status {
        case errSecSuccess: error = ""
        case errSecUserCanceled: error = "已取消钥匙串授权。"
        case errSecItemNotFound: error = "请先在服务商设置中保存 API 密钥。"
        case errSecDuplicateItem: error = "目标凭据库已有不同密钥，两个条目均已保留。"
        case errSecMissingEntitlement: error = "此应用未获目标凭据库的签名授权。旧条目已保留。"
        case errSecNoSuchKeychain, errSecNoDefaultKeychain: error = "找不到可用的登录钥匙串，未迁移密钥。"
        case errSecDatabaseLocked: error = "登录钥匙串已锁定，未迁移密钥。"
        default: error = "密钥迁移失败（\(status)）。旧条目已保留，请检查应用签名访问组后重试。"
        }
      }
    }
  }
  private var hasActiveCredentialDependents: Bool {
    store.providerInUse(original.id)
  }
  private func deleteCredential() {
    guard canManageSavedCredential, !store.busy else { return }
    guard !hasActiveCredentialDependents else {
      error = "关联模型还有未完成回合，请先恢复并结束。"
      return
    }
    let alert = NSAlert()
    alert.messageText = "删除“" + original.name + "”的本机凭据？"
    alert.informativeText = "此操作也会删除迁移前保留的旧条目。关联模型需要重新绑定凭据后才能发送消息。"
    alert.addButton(withTitle: "删除凭据")
    alert.addButton(withTitle: "取消")
    alert.buttons[0].keyEquivalent = ""
    alert.window.defaultButtonCell = nil
    guard alert.runModal() == .alertFirstButtonReturn, canManageSavedCredential,
      !store.busy, !hasActiveCredentialDependents,
      let worker = store.configurationWorker ?? store.handle, let principal = store.currentIdentity?.id else { return }
    let workQueue = store.configurationWorker == nil ? store.queue : store.configurationQueue
    let attempt = UUID()
    let instance = editorInstance
    let epoch = store.identityEpoch
    let providerID = original.id
    let reference = original.keychainID
    credentialDeletion = attempt
    commandCredentialAuthorized = false
    error = ""
    store.configSaving = true
    workQueue.async { [self] in
      let retained = store.credentialRetained(worker, principal: principal, reference: reference)
      let deleted = retained == false && deleteProviderCredential(reference)
      DispatchQueue.main.async { [self] in
        if store.identityEpoch == epoch { store.configSaving = false }
        guard credentialDeletion == attempt, editorInstance == instance else { return }
        credentialDeletion = nil
        guard store.identityEpoch == epoch,
          store.providers.first(where: { $0.id == providerID })?.keychainID == reference else { return }
        guard deleted else {
          error = retained == true ? "该凭据仍被待恢复的回合使用。"
            : "未能确认所有凭据均已删除。请检查钥匙串后重试。"
          return
        }
        secret = ""
        originalSecret = nil
        loaded = true
        credentialIssue = nil
        plannedCredentialID = nil
        testResult = nil
        testedIdentity = nil
        credentialDeleted = true
      }
    }
  }
}
