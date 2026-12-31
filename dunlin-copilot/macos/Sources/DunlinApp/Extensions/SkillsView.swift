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
              case .success(let secret) = modelCredential(profile, directory: credentialDirectory, allowInteraction: false) else {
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
    case "skill_draft_source_unavailable": return appText("skills.select_final_answer_cb4573d45")
    case "skill_draft_uninstalled": return appText("skills.skill_unloaded_6368944ef")
    case "skill_draft_changed": return appText("skills.draft_updated_17a61b785")
    case "skill_draft_not_found": return appText("skills.draft_discarded_unavailable_refresh_lis_7421264ba")
    case "skill_draft_list_unavailable": return appText("skills.time_being_e768669cf")
    case "skill_draft_review_incomplete": return appText("skills.complete_name_conditions_3beaef688")
    case "invalid_skill_draft_content": return appText("skills.draft_format_invalid_31f84e069")
    case "skill_draft_model_changed": return appText("skills.model_configuration_changed_4051e6ae6")
    case "skill_draft_model_credential_unavailable": return appText("skills.evidence_1de3785e4")
    case "skill_draft_proposal_text_unavailable", "skill_draft_proposal_budget_exceeded":
      return appText("skills.pure_text_3ffcfa8b5")
    case "skill_draft_proposal_cancelled": return appText("skills.draft_cancelled_7e606f844")
    case "skill_draft_proposal_timeout": return appText("skills.model_preparation_timed_out_905351b41")
    case "invalid_skill_draft_proposal_reply": return appText("skills.model_returned_invalid_draft_format_a02c389e5")
    case "skill_draft_proposal_private_value": return appText("skills.draft_model_contains_private_fbbe7651c")
    case "skill_draft_proposal_source_evidence": return appText("skills.draft_model_did_130fea1bb")
    case "skill_draft_proposal_provider_failed": return appText("skills.model_does_return_31d6f7e73")
    default: return appText("skills.skill_operation_failed_dc1fb3560")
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
      Text(appText("skills.skill_draft_6f38c3818")).font(.title2.weight(.semibold))
      HStack {
        Text(appText("skills.source_f2de20dbc", "\(draft.source.start)", "\(draft.source.end)")).foregroundStyle(.secondary)
        Button(appText("skills.view_source_209d14597")) {
          if store.openChat(draft.source.chat, sequence: draft.source.end) { dismiss() }
          else { status = appText("skills.source_chat_longer_233635bd1") }
        }.disabled(saving)
      }
      if savedVersion == nil {
        HStack {
          Picker(appText("skills.draft_model_c0c2733ff"), selection: $proposalModel) {
            Text(appText("common.select_model")).tag("")
            ForEach(store.profiles) { Text($0.name).tag($0.id) }
          }
          Button(appText("skills.generate_drafts_1bb67cc8b")) {
            proposalReview = store.profiles.first { $0.id == proposalModel }
            proposalRevision = store.configRevision
          }.disabled(proposalModel.isEmpty)
        }.disabled(saving || proposalCancellation != nil)
      }
      Form {
        TextField(appText("chat_schedule.name_d44e9b3d3"), text: $title)
        TextField(appText("skills.conditions_application_dc5659054"), text: $applicability, axis: .vertical)
        multiline(appText("skills.implementation_steps_one_per_l_750aa1be2"), text: $steps)
        multiline(appText("skills.validation_method_one_item_per_e80fd473f"), text: $checks)
        multiline(appText("skills.private_desensitization_notes__437a63b21"), text: $redactions)
      }.disabled(saving || savedVersion != nil || proposalCancellation != nil)
      if let savedVersion {
        if draft.installed == false {
          Text(appText("skills.version_unmounted_audit_34089c7f4", "\(savedVersion)"))
        } else {
          Text(appText("skills.version_saved_enabled_skills_445fea0ce", "\(savedVersion)"))
        }
      } else if !status.isEmpty {
        Text(status).foregroundStyle(.secondary)
      }
      HStack {
        SheetDismissButton(appText("common.close"), dismiss: dismiss).disabled(saving)
        Spacer()
        if let proposalCancellation {
          ProgressView().controlSize(.small)
          Button(appText("skills.cancel_draft_7185c0c6d")) { proposalCancellation.cancel() }
        } else if savedVersion == nil {
          Button(appText("permission_mode_picker.save_draft_5329e3f0e")) { save(install: false) }
          Button(appText("skills.verify_save_skill_cdc8727a2")) { save(install: true) }.buttonStyle(.borderedProminent)
        } else {
          Button(appText("skills.share_copy_8b36eca5c")) { sharing = true }.accessibilityIdentifier("skills.share")
        }
      }.disabled(saving)
    }.padding(24).frame(width: 600)
      .onDisappear { proposalCancellation?.cancel() }
      .onChange(of: store.identityEpoch) { _, _ in proposalCancellation?.cancel(); dismiss() }
      .sheet(isPresented: $sharing) { SkillShareEditor(draft: draft) }
      .alert(appText("skills.send_text_selected_ff424a728"), isPresented: Binding(get: { proposalReview != nil },
        set: { if !$0 { proposalReview = nil } }), presenting: proposalReview) { model in
        Button(appText("skills.send_draft_85b214557")) { generate(model) }
        Button(appText("common.cancel"), role: .cancel) { proposalReview = nil }
      } message: { model in
        Text(appText("skills.sends_original_question_d046203fb", "\(model.name)", "\(model.endpoint)"))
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
      status = appText("skills.draft_filled_0c60a5c8d")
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
      guard install else { saving = false; status = appText("skills.draft_saved_aabde8571"); return }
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
      Text(appText("skills.private_skill_draft_45b367118")).font(.title2)
      if items.isEmpty && !busy && status.isEmpty {
        ContentUnavailableView(appText("skills.private_drafts_available_e54ca24ee"), systemImage: "doc.text")
      }
      ScrollView {
        VStack(alignment: .leading, spacing: 10) {
          ForEach(items) { item in
            HStack(alignment: .top) {
              VStack(alignment: .leading, spacing: 4) {
                Text(item.title.isEmpty ? appText("skills.unnamed_draft_865f0a03a") : item.title).font(.headline)
                let name = store.chats.first { $0.id == item.source.chat }?.title ?? appText("agent_collaboration.source_chat_f03c42e84")
                Text(appText("skills.message_11927959c", "\(name)", "\(item.source.start)", "\(item.source.end)"))
                  .font(.caption).foregroundStyle(.secondary)
                Text(item.approved ? appText("skills.saved_skill_4e22d2592") : item.chatAvailable ? appText("skills.reviewed_82a8fe462") : appText("skills.source_chat_available_da78e7e25"))
                  .font(.caption).foregroundStyle(.secondary)
              }
              Spacer()
              Button(item.approved ? appText("agent_collaboration.view_db8db0530") : appText("skills.open_c771248e5")) { open(item) }.disabled(busy)
              if !item.approved {
                Button(appText("skills.discard_a2de9a653")) { selectedDiscard = item }.disabled(busy)
              }
            }
            Divider()
          }
          if let cursor {
            Button(appText("agent_task_progress.load_more_af90a08fe")) { load(before: cursor) }.disabled(busy)
          }
        }
      }
      if busy { ProgressView() }
      if !status.isEmpty { Text(status).foregroundStyle(.secondary) }
      HStack { Spacer(); SheetDismissButton(appText("common.done"), dismiss: dismiss).disabled(busy) }
    }.padding(24).frame(width: 620, height: 460)
      .onAppear { load() }
      .onChange(of: store.identityEpoch) { _, _ in dismiss() }
      .sheet(item: $editor, onDismiss: { load() }) { SkillDraftEditor(draft: $0) }
      .alert(appText("skills.discarding_drafts_753a7a792"), isPresented: Binding(get: { selectedDiscard != nil },
        set: { if !$0 { selectedDiscard = nil } }), presenting: selectedDiscard) { item in
        Button(appText("skills.discard_b16f71b55"), role: .destructive) { discard(item) }
        Button(appText("common.cancel"), role: .cancel) { selectedDiscard = nil }
      } message: { item in
        Text(item.title.isEmpty ? appText("skills.unnamed_draft_865f0a03a") : item.title)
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
  var scopeLabel: String { scope == "global" ? appText("skills.global_63d6b4711") : scope == "project" ? appText("skills.item_0ffc08b4b"):appText("skills.dialogue_b183d3269") }
  private var scopeName: String {
    switch scope {
    case "global": return (store.currentIdentity?.interfaceName ?? appText("skills.identity_febfae60a")) + appText("skills.global_ae18f6573")
    case "project": return store.projects.first(where: { $0.id == scopeID })?.name ?? scopeLabel
    default: return store.chats.first(where: { $0.id == scopeID })?.title ?? scopeLabel
    }
  }
  var body: some View {
    VStack(alignment:.leading,spacing:20) {
      VStack(alignment:.leading,spacing:7) {
        Text(scope == "global" ? appText("skills.downloaded_c4bc76175", "\(configured.count)") : scope == "project" ? appText("skills.use_project_359ffa76c") : appText("skills.chat_skills_6063a3298")).font(.headline)
        Text(scope == "global" ? appText("skills.local_skills_which_currently_06ed3b6da"):appText("skills.inherites_top_level_configurat_1c62e26f6", "\(scopeLabel)"))
          .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      }
      // 操作与说明分行。按按钮的实际宽度换行，避免把“本地导入”和“导入共享副本”截成相同前缀。
      ComposerControlsLayout(columnSpacing: 8) {
        if scope == "global" {
          Button(appText("skills.private_draft_dcf5900d5")) { draftBrowser = true }.accessibilityIdentifier("skills.privateDrafts")
          Button(appText("skills.import_local_skills_2c2257947"),action:importLocal).accessibilityIdentifier("skills.import")
          Button(appText("skills.import_shared_copy_c8c287d93"), action: reviewShared).disabled(importingShared)
            .accessibilityIdentifier("skills.importShared")
        } else {
          Button(appText("skills.select_local_repository_24ee583a7")) { librarySelection=[];libraryQuery="";library=true }.accessibilityIdentifier("skills.library")
        }
        Button(appText("skills.browse_store_5445f86e9")) { shop=true }.disabled(store.busy).accessibilityIdentifier("skills.shop")
      }
      if configured.isEmpty {
        ContentUnavailableView(scope == "global" ? appText("skills.there_local_library_yet_31faee649") : appText("skills.configured_skills_034845c78"),systemImage:"square.stack.3d.up",description:Text(scope == "global" ? appText("skills.imports_local_directory_browsi_819249d38") : appText("skills.select_downloaded_skills_84e0ccbc4")))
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
              Toggle(appText("extensions.enable_f4f0ead11"),isOn:Binding(get:{skill.requestedHere},set:{bind(skill,mode:$0 ? "enable":"disable",version:skill.version)}))
                .labelsHidden().toggleStyle(.switch).disabled(skill.blocked).accessibilityIdentifier("skill.toggle.\(skill.package)")
            }
            HStack {
              if scope != "global" {
                Text(skill.scopeMode == "inherit" ? appText("skills.succession_bc4b3c082", "\(origin(skill.origin))") : (skill.requestedHere ? appText("skills.specialized_5a73d6617", "\(scopeLabel)") : appText("skills.closed_b8502ee0a", "\(scopeLabel)")))
                  .foregroundStyle(.secondary)
                Button(appText("skills.restoration_succession_5bd845d9a")) { bind(skill,mode:"inherit",version:skill.version) }
                  .disabled(skill.scopeMode == "inherit").accessibilityIdentifier("skill.inherit.\(skill.package)")
              }
              Button(appText("extensions.version_d7fd00eb7") + skill.version) { versionList = skill }
                .accessibilityIdentifier("skill.version.\(skill.package)")
              Spacer()
              Button(appText("skills.update_3055a035f")) { update(skill) }.disabled(store.busy).accessibilityIdentifier("skill.update.\(skill.package)")
              Button(appText("tool_records.details_979a33295")) { detail=skill.selected }
              if scope == "global", skill.source.hasPrefix("learned:"), skill.selected != nil {
                Button(appText("extensions.unmount_c8ccd78b5")) { uninstallReview = UninstallReview(skill: skill, epoch: store.identityEpoch) }
                  .accessibilityIdentifier("skill.uninstall.\(skill.package)")
              }
            }.font(.caption)
            HStack {
              if let dependency = skill.dependencyIssue {
                Text(appText("skills.unsatisfactory_dependency_415cd6cea", "\(dependency.package)", "\(dependency.version)")).foregroundStyle(.orange)
              } else {
                Text(skill.blocked ? appText("skills.version_isolated_974cb1a36"):appText("skills.entry_into_force_46d0d737c", "\(origin(skill.origin))"))
                  .foregroundStyle(skill.blocked ? Color.orange:.secondary)
              }
              Spacer()
              Text(skill.source.hasPrefix("catalog:") ? appText("skills.shop_downloads_b1854e851") : appText("skills.local_import_a74010990")).foregroundStyle(.secondary)
            }.font(.caption)
          }.padding(12)
        }
      }
      if !error.isEmpty {Text(error).foregroundStyle(.red).textSelection(.enabled)}
      Text(appText("skills.skills_provides_operational_de_db2dc2e32")).font(.caption).foregroundStyle(.secondary)
    }.disabled(scopeLocked || uninstallingLearned).onAppear(perform:reload).onChange(of:store.identityEpoch) {_,_ in
      uninstallReview = nil
      uninstallingLearned = false
      rows=[];error="";detail=nil;versionReview=nil;versionList=nil;library=false;librarySelection=[];applyingSelection=false;shop=false;sharedPackage=nil;importingShared=false;reload()
    }
      .sheet(item: $versionList) { skill in
        VStack(alignment: .leading, spacing: 18) {
          Text((skill.selected?.name ?? skill.package) + appText("extensions.version_33ba2aacc")).font(.title2.weight(.semibold))
          Text(appText("extensions.scope_66c6d5aa0") + scopeName).foregroundStyle(.secondary)
          ScrollView {
            ForEach(skill.versions, id: \.version) { candidate in
              HStack {
                VStack(alignment: .leading, spacing: 4) {
                  Text(candidate.version).font(.headline)
                  Text(candidate.quarantined ? appText("plugin_fault_log.isolated_0603e9908") : appText("extensions.downloaded_e2f12da7f")).foregroundStyle(.secondary)
                }
                Spacer()
                if candidate.version == skill.version { Text(appText("extensions.version_837bc9576")).foregroundStyle(.secondary) }
                else {
                  Button(appText("extensions.use_version_df507c1dd")) {
                    versionList = nil
                    confirmVersion(skill, version: candidate.version)
                  }.disabled(candidate.quarantined).accessibilityIdentifier("skill.use." + candidate.version)
                }
              }.padding(.vertical,12)
              Divider()
            }
          }
          Text(scope == "global" ? appText("skills.global_update_takes_effect_d21de3560") : appText("plugin.next_turn", scopeLabel))
            .font(.callout).foregroundStyle(.secondary)
          HStack {
            Button(appText("skills.check_updates_7f68ebad1")) { versionList = nil; update(skill) }
            Spacer()
            Button(appText("common.done")) { versionList = nil }
          }
        }.padding(28).frame(width:620,height:420)
      }
      .alert(appText("skills.skill_b99ea655c"), isPresented: Binding(get: { uninstallReview != nil },
        set: { if !$0 { uninstallReview = nil } }), presenting: uninstallReview) { review in
        Button(appText("extensions.unmount_06bc14b60"), role: .destructive) { uninstall(review) }
        Button(appText("common.cancel"), role: .cancel) { uninstallReview = nil }
      } message: { review in
        Text(appText("skills.version_removed_d1a221c04", "\(review.skill.package)", "\(review.skill.version)"))
      }
      .alert(appText("skills.switch_skills_version_875ce8559"),isPresented:Binding(get:{versionReview != nil},set:{if !$0 {versionReview=nil}}),presenting:versionReview) { review in
        Button(appText("skills.apply_version_17defbc16")) {
          guard review.epoch == store.identityEpoch else { return }
          // Admission can temporarily hide a requested Skill while its dependencies are disabled.
          let keepEnabled = review.skill.enabled || review.skill.dependencyIssue != nil ||
            review.skill.scopeMode == "enable"
          bind(review.skill,mode:keepEnabled ? "enable":"disable",version:review.version)
          versionReview=nil
        }
        Button(appText("common.cancel"),role:.cancel) { versionReview=nil }
      } message: { review in
        Text(appText("skills.switch_09979a9fe", "\(review.skill.package)", "\(review.version)") + (scope == "global" ? appText("skills.still_inherits_global_configur_b73194bd6") : appText("skills.change_only_binding_5f3667bd2", "\(scopeLabel)")))
      }
      .sheet(isPresented:Binding(get:{detail != nil},set:{if !$0 {detail=nil}})) {
        if let detail {
          VStack(alignment:.leading,spacing:18) {
            HStack {Text(detail.name + " · " + detail.version).font(.headline);Spacer();Button(appText("common.done")){self.detail=nil}}
            ScrollView {Text(detail.body).font(.system(.body, design: .monospaced)).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)}
            Text(appText("skill_sharing.executive_summary_03d1af703", "\(detail.digest)")).font(.caption2.monospaced()).textSelection(.enabled)
          }.padding(24).frame(width:780,height:600)
        }
      }
      .sheet(isPresented:$draftBrowser,onDismiss:reload){ SkillDraftBrowser().settingsSheetSurface(store) }
      .sheet(item: $sharedPackage) { package in
        VStack(alignment: .leading, spacing: 14) {
          Text(appText("skills.audit_shared_skill_b68751461")).font(.title2)
          Text(appText("skills.confirm_file_content_e0bf8aef4")).foregroundStyle(.secondary)
          SharedSkillPreview(package: package)
          if !error.isEmpty { Text(error).foregroundStyle(.red) }
          HStack {
            Button(appText("common.cancel")) { sharedPackage = nil }
            Spacer()
            Button(appText("skills.confirm_import_4a8d6841b")) { importShared(package) }.buttonStyle(.borderedProminent)
          }.disabled(importingShared)
        }.padding(24).frame(width: 600, height: 440)
      }
      .sheet(isPresented:$shop,onDismiss:reload){
        VStack {HStack{Text(appText("settings.marketplace")).font(.title2.weight(.semibold));Spacer();Button(appText("common.done")){shop=false}};ScrollView{CatalogView(scope:scope,scopeID:scopeID,closeMarketplace:{shop=false})}}.padding(26).frame(width:950,height:680)
      }
      .sheet(isPresented:$library,onDismiss:reload) {
        VStack(alignment:.leading,spacing:20) {
          Text(appText("skills.add_local_repository_59a09797b")).font(.title2.weight(.semibold))
          Text(appText("plugin.add_scope", scopeName)).foregroundStyle(.secondary)
          HStack {
            TextField(appText("skills.search_name_description_839323ede"),text:$libraryQuery).textFieldStyle(.roundedBorder)
            Button(appText("skills.import_local_directory_84ab51a45"),action:importLocal)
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
                    Text(skill.version + " · " + (skill.blocked ? appText("plugin_fault_log.isolated_0603e9908") : skill.enabled ? appText("skills.enabled_b51ef770a") + origin(skill.origin) : appText("extensions.downloaded_e2f12da7f")))
                      .font(.caption).foregroundStyle(.secondary)
                  }.frame(maxWidth:.infinity,alignment:.leading)
                }.toggleStyle(.checkbox).disabled(skill.blocked || applyingSelection)
                  .accessibilityIdentifier("skill.library.add."+skill.package)
                  .padding(12).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
              }
              if filteredLibrary.isEmpty {
                ContentUnavailableView(rows.isEmpty ? appText("skills.there_local_library_yet_31faee649"):appText("skills.match_skills_fb9ecdfb2"),systemImage:"square.stack.3d.up")
              }
            }
          }
          HStack {
            Text(appText("skills.items_selected_95d30bca3", "\(librarySelection.count)")).foregroundStyle(.secondary)
            Spacer()
            Button(appText("common.cancel")){library=false}.keyboardShortcut(.cancelAction)
            Button(scope == "project" ? appText("skills.add_item_a4e92fcf5"):appText("skills.add_chat_9b8096660"), action:applySelection)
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
        row.source.hasPrefix("catalog:") ? appText("skills.shop_downloads_b1854e851"):appText("skills.local_import_a74010990")].contains { $0.localizedCaseInsensitiveContains(query) }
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
    switch source {case "global":return appText("skills.global_63d6b4711");case "project":return appText("common.project");case "chat":return appText("skills.dialogue_6bf6d3f3d");default:return appText("extensions.enabled_f95ea7f4c")}
  }
  private func reload() {
    store.workspaceRequest(["op":"skills.list","scope":scope,"scopeID":scopeID],as:[SkillRow].self) { result in
      if result.ok {rows=result.data ?? [];error=""} else {error=message(result.error)}
    }
  }
  private func message(_ code:String?)->String {
    switch code {
    case "immutable_version_conflict": return appText("skills.same_version_8d1472547")
    case "unsafe_or_oversized_skill_snapshot":return appText("skills.import_check_skill_md_bf0a5d06b")
    case "skill_uninstall_changed": return appText("skills.skill_version_c5f2165f0")
    case "invalid_skill_uninstall": return appText("skills.version_303b78e62")
    case "version_missing_or_quarantined":return appText("skills.target_version_does_exist_8243ac88b")
    case "source_unavailable":return appText("skills.original_local_directory_6e17b1616")
    default:return code ?? appText("skills.skills_operation_failed_8ffec2782")
    }
  }
  private func importLocal() {
    let panel=NSOpenPanel();panel.canChooseDirectories=true;panel.canChooseFiles=false;panel.allowsMultipleSelection=false;panel.prompt=appText("skills.import_skills_266630d68")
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
        error = result.ok ? "" : appText("skills.share_file_format_90599eef8")
      }
    } catch {
      importingShared = false
      self.error = appText("skills.couldnt_read_shared_file_choose_65c9230f0")
    }
  }
  private func importShared(_ package: SharedSkillPackage) {
    importingShared = true
    store.workspaceRequest(["op": "skills.shared.import", "package": package.request,
                            "reviewDigest": package.digest], as: SkillInstall.self) { result in
      importingShared = false
      if result.ok { sharedPackage = nil; reload() }
      else { error = appText("skills.import_failed_check_shared_file_a98356683") }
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
      HStack {Spacer();SheetDismissButton(appText("common.done"), dismiss: dismiss)}
      ScrollView {SkillsView(scope:target.scope,scopeID:target.scopeID)}
    }.padding(24).frame(width:850,height:620)
  }
}
