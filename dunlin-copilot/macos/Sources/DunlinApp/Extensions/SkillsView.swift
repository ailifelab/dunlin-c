import AppKit
import CDesktop
import SwiftUI

struct PrivateSkillDraft: Decodable, Identifiable {
  struct Source: Decodable {
    let chat: String
    let start: Int
    let end: Int
    let toolCalls: Int
  }

  let id: String
  let revision: Int64
  let approved: Bool
  let source: Source
  let title: String
  let applicability: String
  let steps: [String]
  let checks: [String]
  let redactions: [String]
  let version: String?
  let installed: Bool?
}

struct SkillDraftFields: Decodable {
  let title: String
  let applicability: String
  let steps: [String]
  let checks: [String]
  let redactions: [String]
}

struct SkillDraftSummary: Decodable, Identifiable {
  let id: String
  let revision: Int64
  let source: PrivateSkillDraft.Source
  let title: String
  let approved: Bool
  let chatAvailable: Bool
}

struct SkillDraftPage: Decodable {
  let items: [SkillDraftSummary]
  let nextBefore: Int64?
}

struct SkillDraftSuggestion: Decodable, Equatable {
  let chat: String
  let sequence: Int
  let sourceHash: String
  var turnHash: String? = nil

  func matches(_ source: SkillDraftSuggestion) -> Bool {
    chat == source.chat && sequence == source.sequence && sourceHash == source.sourceHash
  }
}

extension WorkspaceStore {
  func uninstallLearnedSkill(_ skill: SkillRow, completion: @escaping (WorkspaceReply<NoData>) -> Void) {
    guard let version = skill.selected else {
      completion(WorkspaceReply(ok: false, error: "skill_uninstall_changed", data: nil))
      return
    }
    workspaceRequest(["op": "skills.uninstallLearned", "scope": "global", "scopeID": "",
                      "source": skill.source, "package": skill.package,
                      "version": version.version, "digest": version.digest],
                     as: NoData.self, completion: completion)
  }

  func findSkillDraftSuggestion(chat: String, completion: @escaping (SkillDraftSuggestion?) -> Void) {
    workspaceRequest(["op": "skills.drafts.suggest", "chat": chat], as: SkillDraftSuggestion.self) {
      completion($0.ok ? $0.data : nil)
    }
  }

  func openSkillDraft(chat: String, sequence: Int, hash: String, suggestionTurnHash: String? = nil,
                      completion: @escaping (PrivateSkillDraft) -> Void) {
    let op = suggestionTurnHash != nil ? "skills.drafts.acceptSuggestion" : "skills.drafts.create"
    var request: [String: Any] = ["op": op, "chat": chat, "sequence": sequence, "sourceHash": hash]
    if let suggestionTurnHash { request["turnHash"] = suggestionTurnHash }
    workspaceRequest(request,
                     as: PrivateSkillDraft.self) { result in
      if let draft = result.data, result.ok { completion(draft) }
      else { self.error = self.skillDraftError(result.error) }
    }
  }

  func saveSkillDraft(_ draft: PrivateSkillDraft, fields: SkillDraftFields,
                      completion: @escaping (WorkspaceReply<PrivateSkillDraft>) -> Void) {
    workspaceRequest([
      "op": "skills.drafts.update", "id": draft.id, "revision": draft.revision,
      "title": fields.title, "applicability": fields.applicability, "steps": fields.steps,
      "checks": fields.checks, "redactions": fields.redactions
    ], as: PrivateSkillDraft.self, completion: completion)
  }

  func approveSkillDraft(_ draft: PrivateSkillDraft,
                         completion: @escaping (WorkspaceReply<SkillInstall>) -> Void) {
    workspaceRequest(["op": "skills.drafts.approve", "id": draft.id, "revision": draft.revision],
                     as: SkillInstall.self, completion: completion)
  }

  func proposeSkillDraft(_ draft: PrivateSkillDraft, modelID: String, revision: Int64,
                         cancellation: Callbacks, completion: @escaping (WorkspaceReply<SkillDraftFields>) -> Void) {
    guard let owner = handle, pendingIdentitySwitch == nil, !terminating, configurationReady,
          !configSaving, revision == configRevision, let profile = profiles.first(where: { $0.id == modelID }) else {
      completion(WorkspaceReply(ok: false, error: "skill_draft_model_changed", data: nil))
      return
    }
    let epoch = identityEpoch
    let credentialDirectory = directory
    @Sendable func finish(_ reply: WorkspaceReply<SkillDraftFields>) {
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        if cancellation.isCancelled() {
          completion(WorkspaceReply(ok: false, error: "skill_draft_proposal_cancelled", data: nil))
        } else if self.configRevision != revision {
          completion(WorkspaceReply(ok: false, error: "skill_draft_model_changed", data: nil))
        } else { completion(reply) }
      }
    }
    queue.async {
      guard let raw = dc_open_agent_worker(owner.raw) else {
        finish(WorkspaceReply(ok: false, error: "skill_draft_proposal_storage_unavailable", data: nil))
        return
      }
      let worker = NativeStoreReference(raw: raw)
      DispatchQueue.global(qos: .userInitiated).async {
        guard !cancellation.isCancelled(),
              case .success(let secret) = modelCredential(profile, directory: credentialDirectory, allowInteraction: true) else {
          finish(WorkspaceReply(ok: false, error: "skill_draft_model_credential_unavailable", data: nil))
          return
        }
        var hooks = dc_hooks(user: Unmanaged.passUnretained(cancellation).toOpaque(),
                             event: nil, approve: nil, cancelled: { raw in
          guard let raw else { return 1 }
          return Unmanaged<Callbacks>.fromOpaque(raw).takeUnretainedValue().isCancelled() ? 1 : 0
        })
        let reply = self.decode(dc_skill_draft_propose(worker.raw, draft.id, draft.revision, modelID,
                                                       revision, secret, &hooks), as: WorkspaceReply<SkillDraftFields>.self)
        finish(reply ?? WorkspaceReply(ok: false, error: "skill_draft_proposal_provider_failed", data: nil))
      }
    }
  }

  func skillDraftError(_ code: String?) -> String {
    switch code {
    case "skill_draft_source_unavailable": return "请选择来源仍可读取的已完成回合的最终回复。"
    case "skill_draft_uninstalled": return "此技能已卸载，原审核记录仍可查看。"
    case "skill_draft_changed": return "草稿已更新，请从原回复重新打开。"
    case "skill_draft_not_found": return "草稿已丢弃或不可用，请刷新列表。"
    case "skill_draft_list_unavailable": return "暂时无法读取私有草稿。"
    case "skill_draft_review_incomplete": return "请填写名称、适用条件、执行步骤和验证方式。"
    case "invalid_skill_draft_content": return "草稿格式无效或内容超过大小限制。"
    case "skill_draft_model_changed": return "模型配置已变化，请重新选择。"
    case "skill_draft_model_credential_unavailable": return "当前模型的凭据不可用。"
    case "skill_draft_proposal_text_unavailable", "skill_draft_proposal_budget_exceeded":
      return "所选回合的纯文本不可用或超出模型预算。"
    case "skill_draft_proposal_cancelled": return "已取消拟稿。"
    case "skill_draft_proposal_timeout": return "模型拟稿超时。"
    case "invalid_skill_draft_proposal_reply": return "模型返回的草稿格式无效。"
    case "skill_draft_proposal_private_value": return "模型草稿包含原对话中的私人值，原草稿仍可手动编辑。"
    case "skill_draft_proposal_source_evidence": return "模型草稿没有准确保留原对话中的验证条件，原草稿仍可手动编辑。"
    case "skill_draft_proposal_provider_failed": return "模型未返回草稿。"
    default: return "Skill 草稿操作失败。"
    }
  }
}

struct SkillDraftEditor: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var draft: PrivateSkillDraft
  @State private var title: String
  @State private var applicability: String
  @State private var steps: String
  @State private var checks: String
  @State private var redactions: String
  @State private var savedVersion: String?
  @State private var saving = false
  @State private var proposalModel = ""
  @State private var proposalReview: ModelProfile?
  @State private var proposalRevision: Int64 = 0
  @State private var proposalCancellation: Callbacks?
  @State private var status = ""
  @State private var sharing = false

  init(draft: PrivateSkillDraft) {
    _draft = State(initialValue: draft)
    _title = State(initialValue: draft.title)
    _applicability = State(initialValue: draft.applicability)
    _steps = State(initialValue: draft.steps.joined(separator: "\n"))
    _checks = State(initialValue: draft.checks.joined(separator: "\n"))
    _redactions = State(initialValue: draft.redactions.joined(separator: "\n"))
    _savedVersion = State(initialValue: draft.version)
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("Skill 草稿").font(.title2.weight(.semibold))
      HStack {
        Text("来源消息：\(draft.source.start)–\(draft.source.end)").foregroundStyle(.secondary)
        Button("查看来源") {
          if store.openChat(draft.source.chat, sequence: draft.source.end) { dismiss() }
          else { status = "来源聊天已不可用。" }
        }.disabled(saving)
      }
      if savedVersion == nil {
        HStack {
          Picker("拟稿模型", selection: $proposalModel) {
            Text("选择模型").tag("")
            ForEach(store.profiles) { Text($0.name).tag($0.id) }
          }
          Button("生成拟稿…") {
            proposalReview = store.profiles.first { $0.id == proposalModel }
            proposalRevision = store.configRevision
          }.disabled(proposalModel.isEmpty)
        }.disabled(saving || proposalCancellation != nil)
      }
      Form {
        TextField("名称", text: $title)
        TextField("适用条件", text: $applicability, axis: .vertical)
        multiline("执行步骤（每行一项）", text: $steps)
        multiline("验证方式（每行一项）", text: $checks)
        multiline("私有脱敏备注（每行一项）", text: $redactions)
      }.disabled(saving || savedVersion != nil || proposalCancellation != nil)
      if let savedVersion {
        if draft.installed == false {
          Text("版本 \(savedVersion) 已卸载。此处保留审核记录。")
        } else {
          Text("已保存版本 \(savedVersion)。可在 Skills 中选择启用范围。")
        }
      } else if !status.isEmpty {
        Text(status).foregroundStyle(.secondary)
      }
      HStack {
        SheetDismissButton("关闭", dismiss: dismiss).disabled(saving)
        Spacer()
        if let proposalCancellation {
          ProgressView().controlSize(.small)
          Button("取消拟稿") { proposalCancellation.cancel() }
        } else if savedVersion == nil {
          Button("保存草稿") { save(install: false) }
          Button("审核并保存为 Skill") { save(install: true) }.buttonStyle(.borderedProminent)
        } else {
          Button("分享副本…") { sharing = true }.accessibilityIdentifier("skills.share")
        }
      }.disabled(saving)
    }.padding(24).frame(width: 600)
      .onDisappear { proposalCancellation?.cancel() }
      .onChange(of: store.identityEpoch) { _, _ in proposalCancellation?.cancel(); dismiss() }
      .sheet(isPresented: $sharing) { SkillShareEditor(draft: draft) }
      .alert("发送所选回合的文字？", isPresented: Binding(get: { proposalReview != nil },
        set: { if !$0 { proposalReview = nil } }), presenting: proposalReview) { model in
        Button("发送并拟稿") { generate(model) }
        Button("取消", role: .cancel) { proposalReview = nil }
      } message: { model in
        Text("将原提问和最终回复发送给 \(model.name)（\(model.endpoint)）。拟稿会替换编辑器内的文字，保存前可以修改。")
      }
  }

  private func generate(_ model: ModelProfile) {
    let cancellation = Callbacks()
    proposalCancellation = cancellation
    proposalReview = nil
    status = ""
    store.proposeSkillDraft(draft, modelID: model.id, revision: proposalRevision, cancellation: cancellation) { result in
      proposalCancellation = nil
      guard result.ok, let fields = result.data else {
        status = store.skillDraftError(result.error)
        return
      }
      title = fields.title
      applicability = fields.applicability
      steps = fields.steps.joined(separator: "\n")
      checks = fields.checks.joined(separator: "\n")
      redactions = fields.redactions.joined(separator: "\n")
      status = "拟稿已填入。请检查内容后保存。"
    }
  }

  private func multiline(_ label: String, text: Binding<String>) -> some View {
    VStack(alignment: .leading) {
      Text(label)
      TextEditor(text: text).frame(minHeight: 54)
    }
  }

  private func lines(_ text: String) -> [String] {
    text.components(separatedBy: .newlines).map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
  }

  private func save(install: Bool) {
    saving = true
    status = ""
    let fields = SkillDraftFields(title: title, applicability: applicability, steps: lines(steps),
                                  checks: lines(checks), redactions: lines(redactions))
    store.saveSkillDraft(draft, fields: fields) { response in
      guard response.ok, let current = response.data else {
        saving = false
        status = store.skillDraftError(response.error)
        return
      }
      draft = current
      guard install else { saving = false; status = "草稿已保存。"; return }
      store.approveSkillDraft(current) { result in
        saving = false
        if result.ok, let installation = result.data { savedVersion = installation.version }
        else { status = store.skillDraftError(result.error) }
      }
    }
  }
}

private struct SkillDraftBrowser: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var items: [SkillDraftSummary] = []
  @State private var cursor: Int64?
  @State private var editor: PrivateSkillDraft?
  @State private var selectedDiscard: SkillDraftSummary?
  @State private var status = ""
  @State private var busy = false

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      Text("私有 Skill 草稿").font(.title2)
      if items.isEmpty && !busy && status.isEmpty {
        ContentUnavailableView("暂无私有草稿", systemImage: "doc.text")
      }
      ScrollView {
        VStack(alignment: .leading, spacing: 10) {
          ForEach(items) { item in
            HStack(alignment: .top) {
              VStack(alignment: .leading, spacing: 4) {
                Text(item.title.isEmpty ? "未命名草稿" : item.title).font(.headline)
                let name = store.chats.first { $0.id == item.source.chat }?.title ?? "来源聊天"
                Text("\(name) · 消息 \(item.source.start)–\(item.source.end)")
                  .font(.caption).foregroundStyle(.secondary)
                Text(item.approved ? "已保存为 Skill" : item.chatAvailable ? "未审核" : "来源聊天不可用")
                  .font(.caption).foregroundStyle(.secondary)
              }
              Spacer()
              Button(item.approved ? "查看" : "打开") { open(item) }.disabled(busy)
              if !item.approved {
                Button("丢弃…") { selectedDiscard = item }.disabled(busy)
              }
            }
            Divider()
          }
          if let cursor {
            Button("加载更多") { load(before: cursor) }.disabled(busy)
          }
        }
      }
      if busy { ProgressView() }
      if !status.isEmpty { Text(status).foregroundStyle(.secondary) }
      HStack { Spacer(); SheetDismissButton("完成", dismiss: dismiss).disabled(busy) }
    }.padding(24).frame(width: 620, height: 460)
      .onAppear { load() }
      .onChange(of: store.identityEpoch) { _, _ in dismiss() }
      .sheet(item: $editor, onDismiss: { load() }) { SkillDraftEditor(draft: $0) }
      .alert("丢弃草稿？", isPresented: Binding(get: { selectedDiscard != nil },
        set: { if !$0 { selectedDiscard = nil } }), presenting: selectedDiscard) { item in
        Button("丢弃", role: .destructive) { discard(item) }
        Button("取消", role: .cancel) { selectedDiscard = nil }
      } message: { item in
        Text(item.title.isEmpty ? "未命名草稿" : item.title)
      }
  }
  private func load(before: Int64? = nil) {
    busy = true
    var request: [String: Any] = ["op": "skills.drafts.list"]
    if let before { request["before"] = before }
    store.workspaceRequest(request, as: SkillDraftPage.self) { result in
      busy = false
      if let page = result.data, result.ok {
        items = before == nil ? page.items : items + page.items
        cursor = page.nextBefore
      } else { status = store.skillDraftError(result.error) }
    }
  }
  private func open(_ item: SkillDraftSummary) {
    busy = true
    store.workspaceRequest(["op": "skills.drafts.get", "id": item.id], as: PrivateSkillDraft.self) { result in
      busy = false
      if let draft = result.data, result.ok { editor = draft }
      else { status = store.skillDraftError(result.error) }
    }
  }
  private func discard(_ item: SkillDraftSummary) {
    selectedDiscard = nil
    busy = true
    store.workspaceRequest(["op": "skills.drafts.discard", "id": item.id, "revision": item.revision],
                           as: Bool.self) { result in
      status = result.ok ? "" : store.skillDraftError(result.error)
      load()
    }
  }
}

struct SkillsView: View {
  @EnvironmentObject var store: WorkspaceStore
  let scope: String
  let scopeID: String
  @State private var rows: [SkillRow] = []
  @State private var error = ""
  @State private var detail: SkillVersion?
  @State private var shop=false
  @State private var library=false
  @State private var libraryQuery=""
  @State private var librarySelection = Set<String>()
  @State private var applyingSelection=false
  @State private var versionList: SkillRow?
  @State private var draftBrowser = false
  @State private var sharedPackage: SharedSkillPackage?
  @State private var importingShared = false
  @State private var versionReview: VersionReview?
  @State private var uninstallReview: UninstallReview?
  @State private var uninstallingLearned = false
  private struct UninstallReview {
    let skill: SkillRow
    let epoch: Int64
  }
  private struct VersionReview {
    let skill: SkillRow
    let version: String
    let epoch: Int64
  }
  private var scopeLocked: Bool {
    if scope != "chat" { return store.busy }
    return store.selected != scopeID || store.selectedChatBusy || store.workspaceTransitioning
      || store.pendingIdentitySwitch != nil || store.terminating
  }
  private var configured: [SkillRow] {
    scope == "global" ? rows : rows.filter { $0.origin != "none" || $0.scopeMode != "inherit" }
  }
  var scopeLabel: String { scope == "global" ? "全局" : scope == "project" ? "本项目":"本对话" }
  private var scopeName: String {
    switch scope {
    case "global": return (store.currentIdentity?.name ?? "当前身份") + " · 全局"
    case "project": return store.projects.first(where: { $0.id == scopeID })?.name ?? scopeLabel
    default: return store.chats.first(where: { $0.id == scopeID })?.title ?? scopeLabel
    }
  }
  var body: some View {
    VStack(alignment:.leading,spacing:20) {
      HStack {
        VStack(alignment:.leading,spacing:7) {
          Text(scope == "global" ? "已下载  \(configured.count)" : scope == "project" ? "在这个项目中使用" : "这段聊天的 Skills").font(.headline)
          Text(scope == "global" ? "当前身份已下载的本地 Skills，下载后需单独启用。":"继承上层配置，可为\(scopeLabel)单独关闭、启用或锁定版本。")
            .font(.callout).foregroundStyle(.secondary)
        }
        Spacer()
        if scope == "global" {
          Button("私有草稿…") { draftBrowser = true }.accessibilityIdentifier("skills.privateDrafts")
          Button("导入本地 Skills…",action:importLocal).accessibilityIdentifier("skills.import")
          Button("导入分享副本…", action: reviewShared).disabled(importingShared)
            .accessibilityIdentifier("skills.importShared")
        } else {
          Button("从本地仓库选择") { librarySelection=[];libraryQuery="";library=true }.accessibilityIdentifier("skills.library")
        }
        Button("浏览商店") { shop=true }.disabled(store.busy).accessibilityIdentifier("skills.shop")
      }
      if configured.isEmpty {
        ContentUnavailableView(scope == "global" ? "本地库还没有 Skills" : "尚未配置 Skills",systemImage:"square.stack.3d.up",description:Text(scope == "global" ? "导入本地目录或浏览商店，下载后可在右侧单独启用。" : "从本地仓库选择已下载的 Skills，或浏览商店。全局项会在这里继承。"))
      }
      ForEach(configured) { skill in
        GroupBox {
          VStack(alignment:.leading,spacing:12) {
            HStack(spacing:14) {
              Image(systemName:"square.stack.3d.up").font(.title2).foregroundStyle(.secondary)
              VStack(alignment:.leading,spacing:6) {
                Text(skill.selected?.name ?? skill.package).font(.headline)
                Text(skill.selected?.description ?? "").font(.caption).foregroundStyle(.secondary).lineLimit(2)
              }
              Spacer()
              Toggle("启用",isOn:Binding(get:{skill.requestedHere},set:{bind(skill,mode:$0 ? "enable":"disable",version:skill.version)}))
                .labelsHidden().toggleStyle(.switch).disabled(skill.blocked).accessibilityIdentifier("skill.toggle.\(skill.package)")
            }
            HStack {
              if scope != "global" {
                Text(skill.scopeMode == "inherit" ? "继承\(origin(skill.origin))" : (skill.requestedHere ? "\(scopeLabel)专用" : "\(scopeLabel)关闭"))
                  .foregroundStyle(.secondary)
                Button("恢复继承") { bind(skill,mode:"inherit",version:skill.version) }
                  .disabled(skill.scopeMode == "inherit").accessibilityIdentifier("skill.inherit.\(skill.package)")
              }
              Button("版本 · " + skill.version) { versionList = skill }
                .accessibilityIdentifier("skill.version.\(skill.package)")
              Spacer()
              Button("更新") { update(skill) }.disabled(store.busy).accessibilityIdentifier("skill.update.\(skill.package)")
              Button("详情") { detail=skill.selected }
              if scope == "global", skill.source.hasPrefix("learned:"), skill.selected != nil {
                Button("卸载…") { uninstallReview = UninstallReview(skill: skill, epoch: store.identityEpoch) }
                  .accessibilityIdentifier("skill.uninstall.\(skill.package)")
              }
            }.font(.caption)
            HStack {
              if let dependency = skill.dependencyIssue {
                Text("未满足依赖 \(dependency.package) \(dependency.version)").foregroundStyle(.orange)
              } else {
                Text(skill.blocked ? "此版本已隔离，不能启用":"生效来源：\(origin(skill.origin))")
                  .foregroundStyle(skill.blocked ? Color.orange:.secondary)
              }
              Spacer()
              Text(skill.source.hasPrefix("catalog:") ? "商店下载" : "本地导入").foregroundStyle(.secondary)
            }.font(.caption)
          }.padding(12)
        }
      }
      if !error.isEmpty {Text(error).foregroundStyle(.red).textSelection(.enabled)}
      Text("Skills 提供操作说明，不增加文件、命令或网络权限。运行中的回合使用启动时冻结的版本。").font(.caption).foregroundStyle(.secondary)
    }.disabled(scopeLocked || uninstallingLearned).onAppear(perform:reload).onChange(of:store.identityEpoch) {_,_ in
      uninstallReview = nil
      uninstallingLearned = false
      rows=[];error="";detail=nil;versionReview=nil;versionList=nil;library=false;librarySelection=[];applyingSelection=false;shop=false;sharedPackage=nil;importingShared=false;reload()
    }
      .sheet(item: $versionList) { skill in
        VStack(alignment: .leading, spacing: 18) {
          Text((skill.selected?.name ?? skill.package) + " · 版本").font(.title2.weight(.semibold))
          Text("当前范围：" + scopeName).foregroundStyle(.secondary)
          ScrollView {
            ForEach(skill.versions, id: \.version) { candidate in
              HStack {
                VStack(alignment: .leading, spacing: 4) {
                  Text(candidate.version).font(.headline)
                  Text(candidate.quarantined ? "已隔离" : "已下载").foregroundStyle(.secondary)
                }
                Spacer()
                if candidate.version == skill.version { Text("当前版本").foregroundStyle(.secondary) }
                else {
                  Button("使用此版本") {
                    versionList = nil
                    confirmVersion(skill, version: candidate.version)
                  }.disabled(candidate.quarantined).accessibilityIdentifier("skill.use." + candidate.version)
                }
              }.padding(.vertical,12)
              Divider()
            }
          }
          Text(scope == "global" ? "全局更新在下一回合生效。已锁定版本的项目和聊天继续使用各自的版本。" : "版本覆盖只对" + scopeLabel + "生效，下回合开始使用。")
            .font(.callout).foregroundStyle(.secondary)
          HStack {
            Button("检查更新") { versionList = nil; update(skill) }
            Spacer()
            Button("完成") { versionList = nil }
          }
        }.padding(28).frame(width:620,height:420)
      }
      .alert("卸载此 Skill？", isPresented: Binding(get: { uninstallReview != nil },
        set: { if !$0 { uninstallReview = nil } }), presenting: uninstallReview) { review in
        Button("卸载", role: .destructive) { uninstall(review) }
        Button("取消", role: .cancel) { uninstallReview = nil }
      } message: { review in
        Text("将从当前身份移除「\(review.skill.package)」版本 \(review.skill.version) 及全局、项目和聊天绑定。审核记录仍可查看。")
      }
      .alert("切换 Skills 版本？",isPresented:Binding(get:{versionReview != nil},set:{if !$0 {versionReview=nil}}),presenting:versionReview) { review in
        Button("应用版本") {
          guard review.epoch == store.identityEpoch else { return }
          // Admission can temporarily hide a requested Skill while its dependencies are disabled.
          let keepEnabled = review.skill.enabled || review.skill.dependencyIssue != nil ||
            review.skill.scopeMode == "enable"
          bind(review.skill,mode:keepEnabled ? "enable":"disable",version:review.version)
          versionReview=nil
        }
        Button("取消",role:.cancel) { versionReview=nil }
      } message: { review in
        Text("将 \(review.skill.package) 切换到 \(review.version)。" + (scope == "global" ? "仍继承此全局配置的项目和聊天将在下回合使用；显式锁定的范围保留原版本。" : "只更改\(scopeLabel)的绑定，下回合生效，其他范围保留原版本。"))
      }
      .sheet(isPresented:Binding(get:{detail != nil},set:{if !$0 {detail=nil}})) {
        if let detail {
          VStack(alignment:.leading,spacing:18) {
            HStack {Text(detail.name + " · " + detail.version).font(.headline);Spacer();Button("完成"){self.detail=nil}}
            ScrollView {Text(detail.body).font(.system(.body, design: .monospaced)).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)}
            Text("内容摘要 · \(detail.digest)").font(.caption2.monospaced()).textSelection(.enabled)
          }.padding(24).frame(width:780,height:600)
        }
      }
      .sheet(isPresented:$draftBrowser,onDismiss:reload){ SkillDraftBrowser().settingsSheetSurface(store) }
      .sheet(item: $sharedPackage) { package in
        VStack(alignment: .leading, spacing: 14) {
          Text("审核分享的 Skill").font(.title2)
          Text("请确认文件内容和来源。导入后默认关闭。").foregroundStyle(.secondary)
          SharedSkillPreview(package: package)
          if !error.isEmpty { Text(error).foregroundStyle(.red) }
          HStack {
            Button("取消") { sharedPackage = nil }
            Spacer()
            Button("确认导入") { importShared(package) }.buttonStyle(.borderedProminent)
          }.disabled(importingShared)
        }.padding(24).frame(width: 600, height: 440)
      }
      .sheet(isPresented:$shop,onDismiss:reload){
        VStack {HStack{Text("商店与来源").font(.title2.weight(.semibold));Spacer();Button("完成"){shop=false}};ScrollView{CatalogView(scope:scope,scopeID:scopeID,closeMarketplace:{shop=false})}}.padding(26).frame(width:950,height:680)
      }
      .sheet(isPresented:$library,onDismiss:reload) {
        VStack(alignment:.leading,spacing:20) {
          Text("从本地仓库添加").font(.title2.weight(.semibold))
          Text("添加到「" + scopeName + "」，其他范围保留原有配置。").foregroundStyle(.secondary)
          HStack {
            TextField("搜索名称、描述或来源",text:$libraryQuery).textFieldStyle(.roundedBorder)
            Button("导入本地目录…",action:importLocal)
          }
          ScrollView {
            LazyVStack(alignment:.leading,spacing:14) {
              ForEach(filteredLibrary) { skill in
                Toggle(isOn:Binding(get:{librarySelection.contains(skill.id)},set:{enabled in
                  if enabled {librarySelection.insert(skill.id)} else {librarySelection.remove(skill.id)}
                })) {
                  VStack(alignment:.leading,spacing:6) {
                    Text(skill.selected?.name ?? skill.package).font(.headline)
                    Text(skill.selected?.description ?? "").font(.caption).foregroundStyle(.secondary)
                    Text(skill.version + " · " + (skill.blocked ? "已隔离" : skill.enabled ? "已启用 · " + origin(skill.origin) : "已下载"))
                      .font(.caption).foregroundStyle(.secondary)
                  }.frame(maxWidth:.infinity,alignment:.leading)
                }.toggleStyle(.checkbox).disabled(skill.blocked || applyingSelection)
                  .accessibilityIdentifier("skill.library.add."+skill.package)
                  .padding(12).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
              }
              if filteredLibrary.isEmpty {
                ContentUnavailableView(rows.isEmpty ? "本地库还没有 Skills":"没有匹配的 Skills",systemImage:"square.stack.3d.up")
              }
            }
          }
          HStack {
            Text("已选 \(librarySelection.count) 项").foregroundStyle(.secondary)
            Spacer()
            Button("取消"){library=false}.keyboardShortcut(.cancelAction)
            Button(scope == "project" ? "添加到项目":"添加到聊天", action:applySelection)
              .buttonStyle(.borderedProminent).disabled(librarySelection.isEmpty || applyingSelection)
              .accessibilityIdentifier("skills.library.apply")
          }
          if !error.isEmpty {Text(error).foregroundStyle(.red)}
        }.padding(28).frame(width:760,height:560).interactiveDismissDisabled(applyingSelection).disabled(applyingSelection)
      }
  }
  private var filteredLibrary:[SkillRow] {
    let query=libraryQuery.trimmingCharacters(in:.whitespacesAndNewlines)
    return rows.filter { row in
      query.isEmpty || [row.package,row.selected?.name ?? "",row.selected?.description ?? "",row.source,
        row.source.hasPrefix("catalog:") ? "商店下载":"本地导入"].contains { $0.localizedCaseInsensitiveContains(query) }
    }
  }
  private func applySelection(){
    let items=rows.filter{librarySelection.contains($0.id)}.map{["source":$0.source,"package":$0.package,"version":$0.version]}
    guard !scopeLocked,!applyingSelection,!items.isEmpty,items.count == librarySelection.count else{return}
    applyingSelection=true
    store.workspaceRequest(["op":"skills.enableSelection","scope":scope,"scopeID":scopeID,"items":items],as:NoData.self){result in
      applyingSelection=false
      if result.ok {library=false} else {error=message(result.error)}
    }
  }
  private func origin(_ source:String)->String {
    switch source {case "global":return "全局";case "project":return "项目";case "chat":return "对话";default:return "未启用"}
  }
  private func reload() {
    store.workspaceRequest(["op":"skills.list","scope":scope,"scopeID":scopeID],as:[SkillRow].self) { result in
      if result.ok {rows=result.data ?? [];error=""} else {error=message(result.error)}
    }
  }
  private func message(_ code:String?)->String {
    switch code {
    case "immutable_version_conflict": return "来源的相同版本内容已改变。请在 SKILL.md 中升级版本号，再重新导入；已有版本保留。"
    case "unsafe_or_oversized_skill_snapshot":return "无法导入：请检查 SKILL.md、链接、资源文件大小或目录层级。单文件最多 1 MiB，总量最多 8 MiB。"
    case "skill_uninstall_changed": return "该 Skill 版本已变化或已卸载，请重新打开 Skills。"
    case "invalid_skill_uninstall": return "当前版本不能从此入口卸载。"
    case "version_missing_or_quarantined":return "目标版本不存在或已隔离，原配置保留。"
    case "source_unavailable":return "原始本地目录不可用，已安装版本仍可使用。"
    default:return code ?? "Skills 操作失败"
    }
  }
  private func importLocal() {
    let panel=NSOpenPanel();panel.canChooseDirectories=true;panel.canChooseFiles=false;panel.allowsMultipleSelection=false;panel.prompt="导入 Skills"
    guard panel.runModal() == .OK, let url=panel.url else{return}
    let path=url.hasDirectoryPath ? url.path:url.deletingLastPathComponent().path
    store.workspaceRequest(["op":"skills.import","path":path],as:SkillInstall.self) { result in
      if result.ok {reload()} else {error=message(result.error)}
    }
  }
  private func reviewShared() {
    let epoch = store.identityEpoch
    let panel = NSOpenPanel()
    panel.allowedContentTypes = [.json]
    panel.canChooseDirectories = false
    panel.allowsMultipleSelection = false
    importingShared = true
    panel.begin { response in
      guard store.identityEpoch == epoch else { return }
      guard response == .OK, let url = panel.url else { importingShared = false; return }
      previewShared(at: url)
    }
  }
  private func previewShared(at url: URL) {
    do {
      let package = try SharedSkillPackage.read(url)
      store.workspaceRequest(["op": "skills.shared.preview", "package": package], as: SharedSkillPackage.self) { result in
        importingShared = false
        sharedPackage = result.data
        error = result.ok ? "" : "分享文件格式无效或内容摘要不匹配。"
      }
    } catch {
      importingShared = false
      self.error = "无法读取分享文件。请选择不超过 64 KiB 的 JSON 文件。"
    }
  }
  private func importShared(_ package: SharedSkillPackage) {
    importingShared = true
    store.workspaceRequest(["op": "skills.shared.import", "package": package.request,
                            "reviewDigest": package.digest], as: SkillInstall.self) { result in
      importingShared = false
      if result.ok { sharedPackage = nil; reload() }
      else { error = "导入失败，请检查分享文件或已安装版本。" }
    }
  }
  private func uninstall(_ review: UninstallReview) {
    uninstallReview = nil
    guard review.epoch == store.identityEpoch, !uninstallingLearned else { return }
    uninstallingLearned = true
    store.uninstallLearnedSkill(review.skill) { result in
      uninstallingLearned = false
      if result.ok {
        rows.removeAll { $0.id == review.skill.id }
        reload()
      } else {
        error = message(result.error)
      }
    }
  }

  private func bind(_ skill:SkillRow,mode:String,version:String,completion:(()->Void)?=nil) {
    guard !scopeLocked else { return }
    store.workspaceRequest(["op":"skills.bind","scope":scope,"scopeID":scopeID,"source":skill.source,"package":skill.package,"mode":mode,"version":version],as:NoData.self) { result in
      if result.ok {reload();completion?()} else {error=message(result.error)}
    }
  }
  private func confirmVersion(_ skill:SkillRow,version:String) {
    guard version != skill.version else{return}
    versionReview=VersionReview(skill:skill,version:version,epoch:store.identityEpoch)
  }
  private func update(_ skill:SkillRow) {
    store.workspaceRequest(["op":"skills.update","scope":scope,"scopeID":scopeID,"source":skill.source,"package":skill.package],as:SkillInstall.self) { result in
      guard result.ok,let installed=result.data else{error=message(result.error);return}
      if installed.version != skill.version {confirmVersion(skill,version:installed.version)}
      reload()
    }
  }
}
struct SkillsSheet: View {
  @Environment(\.dismiss) private var dismiss
  let target: SkillScope
  var body: some View {
    VStack {
      HStack {Spacer();SheetDismissButton("完成", dismiss: dismiss)}
      ScrollView {SkillsView(scope:target.scope,scopeID:target.scopeID)}
    }.padding(24).frame(width:850,height:620)
  }
}
