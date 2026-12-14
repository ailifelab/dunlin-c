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
  var availableEfforts: [String] {
    var result = ["default"]
    if thinkingToggleSupported == true && protocolName == "chat" { result += ["thinking-on","thinking-off"] }
    let caps = Set(reasoningCapabilities ?? [])
    for value in ["none","minimal","low","medium","high","xhigh","max","ultra"] {
      let legacy = ["low","medium","high"].contains(value) && caps.contains("levels")
      let protocolOK = !["minimal","xhigh","ultra"].contains(value) || ["chat","responses"].contains(protocolName)
      if protocolOK && (caps.contains(value) || legacy) { result.append(value) }
    }
    return result
  }
}
func effortLabel(_ value: String) -> String {
  ["default":"默认","thinking-on":"开启思考","thinking-off":"关闭思考","none":"关闭","low":"低","medium":"中","high":"高","xhigh":"极高","max":"最大","minimal":"最小","ultra":"超高"][value] ?? "默认"
}
extension WorkspaceStore {
  var chatModelGroups: [ChatModelGroup] {
    var groups: [ChatModelGroup] = []
    for model in profiles where model.isChatVisible {
      let provider = providers.first { $0.id == model.providerID }
      let key = provider.map { "provider:" + $0.id } ?? "connection:" + model.protocolName + ":" + model.endpoint
      let name = provider?.name ?? model.endpoint
      if let index = groups.firstIndex(where:{$0.id == key}) { groups[index].models.append(model) }
      else { groups.append(ChatModelGroup(id:key,name:name,models:[model])) }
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
    saveConfiguration(models:models,providers:providers) { ok,message in
      if ok { self.previewModelSwitch(to:model.id) } else { self.error = message }
    }
  }
  func saveProviderModels(_ provider: ProviderProfile, choices: [ProviderModelChoice], selected: Set<String>, completion:@escaping (Bool,String)->Void) {
    var models = profiles
    for i in models.indices where models[i].providerID == provider.id { models[i].chatVisible = selected.contains(models[i].model) }
    for choice in choices where selected.contains(choice.id) {
      if let i = models.firstIndex(where:{$0.providerID == provider.id && $0.model == choice.id}) { models[i].chatVisible = true
        models[i].applyInventoryChoice(choice)
        continue }
      var model = provider.applying(to:ModelProfile())
      model.name = choice.name; model.model = choice.id; model.chatVisible = true
      model.applyInventoryChoice(choice)
      models.append(model)
    }
    var chosenProvider=provider
    if chosenProvider.testModel == nil { chosenProvider.testModel=choices.first(where:{selected.contains($0.id)})?.id }
    var nextProviders = providers
    if let i = nextProviders.firstIndex(where:{$0.id == provider.id}) { nextProviders[i] = chosenProvider } else { nextProviders.append(chosenProvider) }
    // Re-login changes only the native credential reference, never exports its value.
    models = models.map { $0.providerID == provider.id ? provider.applying(to:$0) : $0 }
    saveConfiguration(models:models,providers:nextProviders) { ok,message in
      if ok && !self.profiles.contains(where:{$0.id == self.defaultProfileID && $0.isChatVisible}) {
        self.defaultProfileID = self.profiles.first(where:{$0.isChatVisible})?.id ?? ""; self.saveSettings()
      }
      completion(ok,message)
    }
  }
}
struct ProviderModelSelection: View {
  @EnvironmentObject var store: WorkspaceStore
  let provider: ProviderProfile
  var edit: ((ModelProfile, String) -> Void)? = nil
  var batch: ((Set<String>) -> Void)? = nil
  @State private var choices: [ProviderModelChoice] = []
  @State private var selected: Set<String> = []
  @State private var loading = false
  @State private var attempted = false
  @State private var issue = ""
  @State private var search = ""
  @State private var cancellation: Callbacks?
  @State private var generation = UUID()
  private var rows: [ProviderModelChoice] {
    var result = choices
    for m in store.profiles where m.providerID == provider.id && !result.contains(where:{$0.id == m.model}) { result.append(ProviderModelChoice(id:m.model,name:m.name)) }
    return result.filter { search.isEmpty || $0.name.localizedCaseInsensitiveContains(search) || $0.id.localizedCaseInsensitiveContains(search) }
  }
  var body: some View {
    VStack(alignment:.leading,spacing:12) {
      HStack {
        Text("在聊天中显示的模型").font(.headline)
        Spacer()
        if loading { ProgressView().controlSize(.small); Button("取消") { cancellation?.cancel() } }
        else { Button("刷新模型列表",action:load).accessibilityIdentifier("provider.models.refresh."+provider.id) }
      }
      TextField("搜索模型",text:$search).textFieldStyle(.roundedBorder)
      if !rows.isEmpty {
        ScrollView {
          LazyVStack(alignment:.leading,spacing:10) {
            ForEach(rows) { row in
              HStack {
              Toggle(isOn:Binding(get:{selected.contains(row.id)},set:{if $0 {selected.insert(row.id)} else {selected.remove(row.id)}})) {
                VStack(alignment:.leading,spacing:3) { Text(row.name); if row.name != row.id { Text(row.id).font(.caption).foregroundStyle(.secondary) } }
              }.toggleStyle(.checkbox).accessibilityIdentifier("provider.model."+row.id)
              Spacer()
              if let model = store.profiles.first(where: { $0.providerID == provider.id && $0.model == row.id }), let edit {
                Button("参数…") { edit(model, "budget") }.accessibilityIdentifier("model.edit." + model.id)
              } else { Text("保存后可设置参数").font(.caption).foregroundStyle(.secondary) }
              }
            }
          }.padding(4)
        }.frame(maxHeight:240)
      }
      if !issue.isEmpty { Text(issue).font(.caption).foregroundStyle(.orange) }
      HStack {
        Text("取消勾选只从快捷选择中隐藏，已有聊天和模型配置会保留。").font(.caption).foregroundStyle(.secondary)
        Spacer()
        if let batch {
          Button("批量设置已勾选模型…") {
            batch(Set(store.profiles.filter { $0.providerID == provider.id && selected.contains($0.model) }.map(\.id)))
          }.disabled(loading || selected.isEmpty || selected.contains(where: { id in !store.profiles.contains(where: { $0.providerID == provider.id && $0.model == id }) }))
          .accessibilityIdentifier("configuration.batch")
        }
        Button("保存选择") { store.saveProviderModels(provider,choices:choices,selected:selected) { ok,message in issue = ok ? "已保存" : message } }
          .disabled(loading || !store.managingConfigurationAvailable || store.configurationWaitingForAdmission).accessibilityIdentifier("provider.models.save."+provider.id)
      }
      if attempted && !loading && choices.isEmpty {
        Button("手动添加模型…") { store.settingsSection = "模型" }
        Text("未能读取可用列表，可重试或在模型设置中手动填写。").font(.caption).foregroundStyle(.secondary)
      }
    }.onAppear {
      selected = Set(store.profiles.filter {$0.providerID == provider.id && $0.isChatVisible}.map(\.model))
      if !attempted { issue = "显示已保存的模型；点击刷新时才会读取凭据并连接服务商。" }
    }.onDisappear { cancellation?.cancel(); generation = UUID() }
  }
  private func load() {
    guard !loading, store.managingConfigurationAvailable else { return }
    loading = true; attempted = true; issue = ""
    let stamp = UUID(); generation = stamp; let epoch = store.identityEpoch; let directory = store.directory
    let callback = Callbacks(); cancellation = callback
    let profile = provider.applying(to:ModelProfile())
    DispatchQueue.global(qos:.utility).async {
      let answer = fetchNativeModelInventory(profile:profile,directory:directory,secret:nil,cancellation:callback)
      let result=answer
      DispatchQueue.main.async {
        guard generation == stamp, store.identityEpoch == epoch else { return }
        loading = false; cancellation = nil
        if result?.ok == true { choices = result?.models ?? []; issue = choices.isEmpty ? "服务商没有返回可用模型。" : "" }
        else { issue = callback.isCancelled() ? "已取消读取，原选择保留。" : "无法读取模型列表，请检查连接或账号授权后重试；原选择保留。" }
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
        Text(store.requiresModelSelection ? "选择模型" : store.profiles.first(where: { $0.id == store.profileID })?.name ?? "选择模型")
          .font(.body).lineLimit(2).truncationMode(.middle)
          .layoutPriority(1)
        Image(systemName: "chevron.down").font(.caption2)
      }.frame(maxWidth: 230, alignment: .leading).fixedSize(horizontal: false, vertical: true)
        .contentShape(Rectangle())
    }.buttonStyle(.plain).accessibilityIdentifier("model.switch")
      .help(deferred ? "查看额度或选择下轮模型" : "查看额度、切换模型与思考强度")
      .popover(isPresented:$showing,arrowEdge:.top) { ChatModelPickerPanel(showing:$showing, deferred:deferred) }
      .onChange(of: store.selected) { showing=false }
      .onChange(of: store.identityEpoch) { showing=false }
  }
}
private struct ChatModelPickerPanel:View {
  @EnvironmentObject var store:WorkspaceStore
  @Binding var showing:Bool
  let deferred: Bool
  @State private var groupID=""
  @State private var modelID=""
  @State private var effort="default"
  private var group:ChatModelGroup? {store.chatModelGroups.first {$0.id == groupID}}
  private var model:ModelProfile? {group?.models.first {$0.id == modelID}}
  var body:some View {
        VStack(alignment:.leading,spacing:16) {
          HStack(alignment:.top,spacing:16) {
            column("服务商") { ForEach(store.chatModelGroups) { g in choice(g.name,selected:g.id == groupID) { groupID=g.id; modelID=g.models.first?.id ?? ""; effort=model.flatMap { $0.availableEfforts.contains($0.selectedThinkingControl) ? $0.selectedThinkingControl:nil } ?? "default" } } }
            Divider()
            column("模型") { ForEach(group?.models ?? []) { m in choice(m.name,selected:m.id == modelID) { modelID=m.id; effort=m.availableEfforts.contains(m.selectedThinkingControl) ? m.selectedThinkingControl : "default" } } }
            Divider()
            VStack(alignment:.leading,spacing:12) {
              Text("思考强度").font(.headline)
              ScrollView {
                VStack(alignment: .leading, spacing: 4) {
                  ForEach(model?.availableEfforts ?? [], id: \.self) { value in
                    choice(effortLabel(value), selected: effort == value) { effort = value }
                  }
                }
              }.accessibilityIdentifier("model.quick.effort")
              if deferred {
                Text("只调整下一轮，当前请求继续使用原模型。").font(.caption).foregroundStyle(.secondary)
              } else if let model, effort != model.selectedThinkingControl {
                Text("保存后会更新此模型的思考设置。").font(.caption).foregroundStyle(.secondary)
              }
            }.frame(width:150,alignment:.leading)
          }.frame(height:224)
          if let model {
            if let receipt = store.usageReceipt(for: model) {
              Divider()
              Text("最近一次请求 · \(receipt.observed.formatted(date: .abbreviated, time: .shortened))")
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
              Text("当前连接还没有返回额度信息。").font(.caption).foregroundStyle(.secondary)
            }
          }
          Divider()
          HStack {
            SettingsLink { Text("管理模型…") }.simultaneousGesture(TapGesture().onEnded { store.settingsSection="模型"; showing=false })
            Spacer()
            Button("取消") { showing=false }.keyboardShortcut(.cancelAction)
            Button(deferred ? "设为下轮模型" : "使用模型") {
              guard let model else { return }
              if deferred { store.deferChatModel(model, effort: effort) }
              else { store.chooseChatModel(model, effort: effort) }
              showing=false
            }.buttonStyle(.borderedProminent).disabled(model == nil || !(model?.availableEfforts.contains(effort) ?? false))
              .accessibilityIdentifier("model.quick.apply")
          }
        }.padding(20).frame(width:650)
    .onAppear {
      let pending = deferred ? store.selectedChatChanges?.model : nil
      let selected = pending?.id ?? store.profileID
      let current=store.chatModelGroups.first {$0.models.contains(where:{$0.id == selected})} ?? store.chatModelGroups.first
      groupID=current?.id ?? "";modelID=current?.models.first(where:{$0.id == selected})?.id ?? current?.models.first?.id ?? ""
      effort=pending?.effort ?? model.flatMap {$0.availableEfforts.contains($0.selectedThinkingControl) ? $0.selectedThinkingControl:nil} ?? "default"
    }
  }

  private func column<Content:View>(_ title:String,@ViewBuilder content:()->Content)->some View {
    VStack(alignment:.leading,spacing:12) { Text(title).font(.headline); ScrollView { VStack(alignment:.leading,spacing:4,content:content).frame(maxWidth:.infinity,alignment:.leading) } }.frame(width:190)
  }
  private func choice(_ title:String,selected:Bool,action:@escaping ()->Void)->some View {
    Button(action:action) { HStack { Text(title).fixedSize(horizontal:false,vertical:true); Spacer(minLength:4); if selected { Image(systemName:"checkmark") } }.padding(8).frame(maxWidth:.infinity,alignment:.leading).contentShape(Rectangle()) }
      .buttonStyle(.plain).background(selected ? store.themeTint.opacity(0.16) : Color.clear,in:RoundedRectangle(cornerRadius:6))
  }
}
