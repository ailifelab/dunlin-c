import SwiftUI

// Host-established status only. The query must not launch commands or authorize
// effects. A successful check never replaces execution-time revalidation.
struct CommandEnvironmentStatus: Decodable {
  enum Backend: String, Decodable { case local, unavailable }
  struct Local: Decodable {
    let available: Bool
    let reason: String?
  }
  let backend: Backend
  let local: Local

  var isConsistent: Bool {
    switch backend {
    case .local: return local.available
    case .unavailable: return !local.available
    }
  }
}

struct SettingsCommandEnvironment: View {
  @EnvironmentObject private var store: WorkspaceStore
  @State private var status: CommandEnvironmentStatus?
  @State private var checking = false
  @State private var issue = ""
  @State private var requestID = UUID()

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      SettingsPanel(appText("settings_command_environment.status_82b7cf40b")) {
        if checking {
          ProgressView(appText("settings_command_environment.checking_command_execution_env_65addbbfc"))
            .accessibilityIdentifier("command-environment.checking")
        } else if let status {
          LabeledContent(appText("settings_command_environment.executor_2dc150151"), value: backendName(status.backend))
            .accessibilityIdentifier("command-environment.status")
          Text(appText("settings_command_environment.local_command_executioner_72d9ec7f4") + (status.local.available ? appText("settings_command_environment.available_4d99c976b") : appText("extensions.available_460b3574e")))
            .accessibilityIdentifier("command-environment.local-status")
          if !status.local.available {
            Text(localIssue(status.local.reason)).foregroundStyle(.secondary)
              .accessibilityIdentifier("command-environment.local-issue")
          }
          if status.backend == .local {
            Text(appText("settings_command_environment.local_command_components_provi_f2bfecdda"))
          } else {
            Text(appText("settings_command_environment.there_currently_command_59ebd7b3e"))
          }
        } else if !issue.isEmpty {
          Text(issue).foregroundStyle(.orange)
            .accessibilityIdentifier("command-environment.status-error")
        }
        Button(appText("model_switch.recheck_c25fb86b1"), action: refresh)
          .disabled(checking || store.handle == nil)
          .accessibilityIdentifier("command-environment.refresh")
        Text(appText("settings_command_environment.checking_state_7e6f3578d"))
          .font(.callout).foregroundStyle(.secondary)
      }
      SettingsPanel(appText("settings_command_environment.query_comand_jobs_request_f885389ff")) {
        if let identity = store.currentIdentity, let host = store.inboundMCP,
           let owner = store.handle, identity.epoch == store.identityEpoch,
           identity.directory == store.directory.path, !store.guestLocked, !identity.hidden,
           !store.terminating, store.pendingIdentitySwitch == nil {
          let scope = CommandRequestRead.Scope(root: store.rootDirectory, directory: store.directory,
                                               identity: identity.id, epoch: identity.epoch)
          CommandLookupPanel(scope: scope) { [weak host, weak owner] in
            guard let host, let owner else { return false }
            return !store.guestLocked && !store.terminating && store.pendingIdentitySwitch == nil &&
              store.currentIdentity?.id == scope.identity && store.identityEpoch == scope.epoch &&
              store.directory == scope.directory && store.handle === owner && store.inboundMCP === host
          }
          .id(ObjectIdentifier(host))
          .id(scope)
        } else {
          Text(appText("settings_command_environment.task_queries_4f2a4639d")).foregroundStyle(.secondary)
        }
      }
      SettingsPanel(appText("settings_command_environment.component_inspection_a79ba1581")) {
        Text(appText("settings_command_environment.local_components_automatically_f84048fcf"))
      }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
    .task(id: store.identityEpoch) { refresh() }
    .onDisappear { requestID = UUID(); checking = false; status = nil }
  }

  private func refresh() {
    let attempt = UUID()
    requestID = attempt
    status = nil
    issue = ""
    guard let handle = store.handle else {
      checking = false
      issue = appText("settings_command_environment.local_service_7a277e956")
      return
    }
    let epoch = store.identityEpoch
    checking = true
    store.workspaceRequest(["op": "command.environment.status"], as: CommandEnvironmentStatus.self) { reply in
      guard requestID == attempt, store.identityEpoch == epoch, store.handle === handle else { return }
      checking = false
      guard reply.ok, let result = reply.data, result.isConsistent else {
        issue = appText("settings_command_environment.couldnt_verify_execution_environment_us_20541156c")
        return
      }
      status = result
    }
  }

  private func backendName(_ backend: CommandEnvironmentStatus.Backend) -> String {
    switch backend {
    case .local: return appText("settings_command_environment.local_project_command_bd73e1310")
    case .unavailable: return appText("extensions.available_460b3574e")
    }
  }

  private func localIssue(_ reason: String?) -> String {
    switch reason {
    case "unsupported_host": return appText("settings_command_environment.currently_host_does_0df006c2a")
    case "signature_invalid": return appText("settings_command_environment.local_command_component_signat_078f2d385")
    case "helper_unavailable": return appText("settings_command_environment.local_command_component_missin_3a20a101f")
    default: return appText("settings_command_environment.local_command_components_dca2fe1aa")
    }
  }
}

// 外层只在当前身份和服务均可核对时创建面板，切换时销毁输入和结果。
private struct CommandLookupPanel: View {
  let scope: CommandRequestRead.Scope
  let stillCurrent: @MainActor () -> Bool
  @State private var input = ""
  @State private var result: CommandRequestRead?
  @State private var attempt: UUID?
  @State private var waiting = false
  @State private var confirmation: CommandRequestRead.Change?
  @State private var page: CommandRequestRead.Page?
  @State private var offsets = [Int]()
  @State private var notice = ""
  @State private var continuationID: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text(appText("settings_command_environment.querying_waiting_2acf00b70"))
        .foregroundStyle(.secondary)
      HStack {
        TextField(appText("settings_command_environment.request_number_e3f2068f7"), text: $input)
          .accessibilityIdentifier("command.request.input")
          .autocorrectionDisabled()
          .disabled(attempt != nil && !waiting)
          .onSubmit { lookup() }
        Button(appText("knowledge.question_bcd6771e0"), action: lookup)
          .disabled(attempt != nil || !CommandRequestRead.valid(input))
          .accessibilityIdentifier("command.request.lookup")
        if attempt != nil { ProgressView().controlSize(.small) }
      }
      if !input.isEmpty && !CommandRequestRead.valid(input) {
        Text(appText("settings_command_environment.enter_bits_letters_93a9e9250")).foregroundStyle(.secondary)
      }
      if let result, stillCurrent() {
        switch result {
        case .unavailable: Text(appText("settings_command_environment.couldnt_verify_task_status_check_9edc7b1b9")).accessibilityIdentifier("command.request.unavailable")
        case .missing: Text(appText("settings_command_environment.request_found_177de8b62")).accessibilityIdentifier("command.request.missing")
        case let .found(id, phase, cancelled, effects, recovery):
          LabeledContent(appText("settings_command_environment.task_number_3b130b834")) { Text(verbatim: id).textSelection(.enabled) }
          LabeledContent(appText("tool_records.status_6320b4a87"), value: phase.label).accessibilityIdentifier("command.request.state")
          if cancelled { Text(appText("settings_command_environment.canceled_requested_904a5b8b5")) }
          if effects { Text(appText("settings_command_environment.operation_may_effective_c4510eaad")) }
          if recovery { Text(appText("settings_command_environment.check_recovery_9ed25993e")) }
          controls(result)
          if let page { pageView(page) }
        }
      }
      if let continuationID {
        LabeledContent(appText("settings_command_environment.re_run_request_31a90c254")) { Text(verbatim: continuationID).textSelection(.enabled) }
      }
      if !notice.isEmpty { Text(notice).foregroundStyle(.secondary) }
    }
    .confirmationDialog(confirmation == .cancel ? appText("settings_command_environment.delete_folder_019e0d00e") :
      appText("settings_command_environment.continue_budget_pause_f6c284b28"),
      isPresented: Binding(get: { confirmation != nil }, set: { if !$0 { confirmation = nil } }),
      titleVisibility: .visible, presenting: confirmation) { action in
        Button(action == .cancel ? appText("settings_command_environment.confirm_abort_870be13e0") : appText("settings_command_environment.confirm_continuation_b9ce222cc"), role: action == .cancel ? .destructive : nil) {
          perform(action)
        }
        Button(appText("common.back"), role: .cancel) {}
      }
    .onChange(of: input) { _, _ in invalidate() }
    .onDisappear { invalidate(); input = "" }
  }

  @ViewBuilder private func controls(_ value: CommandRequestRead) -> some View {
    HStack {
      if waiting {
        Button(appText("settings_command_environment.stop_waiting_4622e3526")) { attempt = nil; waiting = false; notice = appText("settings_command_environment.waiting_stopped_1f0e187e7") }
          .accessibilityIdentifier("command.request.stopWaiting")
      } else {
        if value.pending {
          Button(appText("settings_command_environment.wait_seconds_c52d20c0b")) { waitForChange(value) }
            .accessibilityIdentifier("command.request.wait")
        }
        if value.canCancel {
          Button(appText("settings_command_environment.cancel_task_537d17f1c"), role: .destructive) { confirmation = .cancel }
            .accessibilityIdentifier("command.request.cancel")
        }
        if value.canContinue {
          Button(appText("agent_collaboration.continue_mission_f00c443e1")) { confirmation = .resume(UUID().uuidString.lowercased()) }
            .accessibilityIdentifier("command.request.continue")
        }
        if value.terminal {
          Button(page == nil ? appText("grant.view_results_d06bc6efd") : appText("settings_command_environment.hide_results_164ddf53b")) {
            if page == nil { loadPage([0]) } else { page = nil; offsets = [] }
          }.accessibilityIdentifier("command.request.page")
        }
      }
    }.disabled(attempt != nil && !waiting)
  }

  private func pageView(_ slice: CommandRequestRead.Page) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      HStack {
        Button(appText("common.previous")) { loadPage(Array(offsets.dropLast())) }
          .disabled(offsets.count < 2)
        Text(appText("settings_command_environment.bytes_503d835cb", "\(offsets.count)", "\(slice.next)", "\(slice.total)"))
        Button(appText("common.next")) { loadPage(offsets + [slice.next]) }
          .disabled(slice.next >= slice.total)
      }.disabled(attempt != nil)
      if slice.truncated { Text(appText("settings_command_environment.original_service_retained_only_2ffadd865")) }
      if slice.redacted { Text(appText("settings_command_environment.evidence_hidden_b267131e8")) }
      ScrollView {
        Text(verbatim: slice.total == 0 ? appText("settings_command_environment.result_text_d7f660d34") : slice.text)
          .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
      }.frame(maxHeight: 220).id(slice.next)
    }
  }

  private func invalidate() {
    attempt = nil; result = nil; confirmation = nil; waiting = false
    offsets = []; page = nil; notice = ""; continuationID = nil
  }

  private func loadPage(_ history: [Int]) {
    guard let offset = history.last, let result, attempt == nil, stillCurrent() else { return }
    let id = UUID(), target = scope
    attempt = id
    Task { @MainActor in
      let slice = await Task.detached { result.page(at: offset, scope: target) }.value
      guard attempt == id else { return }
      attempt = nil
      guard stillCurrent() else { invalidate(); return }
      guard let slice, page == nil || page?.total == slice.total else {
        page = nil; offsets = []; notice = appText("settings_command_environment.couldnt_verify_results_page_run_2190e3327")
        return
      }
      notice = ""; page = slice; offsets = history
    }
  }

  private func waitForChange(_ start: CommandRequestRead) {
    guard attempt == nil, start.pending, stillCurrent() else { return }
    let id = UUID(), target = scope
    attempt = id; waiting = true; notice = ""
    Task { @MainActor in
      let end = await start.wait(scope: target, active: { attempt == id && stillCurrent() }) {
        result = $0
      }
      guard attempt == id else { return }
      attempt = nil; waiting = false
      guard stillCurrent() else { invalidate(); return }
      if end == .timeout { notice = appText("settings_command_environment.waiting_overtime_cancellation_10e1d7bd6") }
    }
  }

  private func lookup() { perform(nil) }

  private func perform(_ action: CommandRequestRead.Change?) {
    guard attempt == nil, CommandRequestRead.valid(input), stillCurrent() else { return }
    let id = UUID(), key = input, target = scope, previous = result
    invalidate()
    attempt = id
    if case .resume(let token) = action { continuationID = token }
    Task { @MainActor in
      guard attempt == id else { return }
      guard stillCurrent() else { invalidate(); return }
      let response = await Task.detached(priority: .userInitiated) {
        if let action { return previous?.change(action, request: key, scope: target) ?? .unavailable }
        return CommandRequestRead.read(key, scope: target)
      }.value
      guard attempt == id else { return }
      attempt = nil
      guard stillCurrent(), input == key else { return }
      result = response
      if action != nil && response == .unavailable {
        notice = appText("settings_command_environment.results_confirmed_fa3615ca7")
      }
    }
  }
}

private extension CommandRequestRead.Phase {
  var label: String {
    switch self {
    case .queued: appText("model_helper_history.line_up_d6f766f2a")
    case .running: appText("agent_activity.running_1f0eb99b7")
    case .waiting_credential: appText("settings_command_environment.waiting_proof_16dba9bcf")
    case .waiting_approval: appText("grant.pending_approval_150fec929")
    case .waiting_budget: appText("settings_command_environment.achieved_budget_29ab546da")
    case .completed: appText("settings_command_environment.round_completed_01a5f7482")
    case .failed: appText("common.failed")
    case .cancelled: appText("agent_collaboration.canceled_a37778f17")
    case .unknown: appText("grant.result_unknown_fb7e71452")
    case .interrupted: appText("permission_mode_picker.interrupted_88cf2dc00")
    }
  }
}
