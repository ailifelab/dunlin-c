import SwiftUI
import Combine
import AppKit
import CDesktop

struct AgentJob: Decodable, Identifiable {
  let id, project, chat, parent, model, state, task, outcome: String
  let generation, sequence: Int64
  let workspace, policy:String?
  let failureReason, effectFailure: String?
  let native:Bool?
  let forkSource:String?
  let forkThrough:Int64?
  let reportPending:Bool?
  let interruptPending:Bool?
  let ordinary:Bool?
  let hasChildren:Bool?
  var canInterrupt: Bool { generation>0 && interruptPending != true && ["running","waiting"].contains(state) }
  var canContinue: Bool { state == "succeeded" && native != true && (ordinary == true || !project.isEmpty) }
  func stopMessage(status: String, detail: String) -> String {
    // 并行委派的未知结果可能附带完整的分支回执，只在原任务中核对这些内容。
    let message = status == "unknown"
      ? appText("agent_collaboration.results_yet_53dd4245a")
      : (detail.isEmpty ? status : detail)
    return appText("agent_collaboration.task_c69e0ed2f", "\(task)", "\(message)")
  }
  var statusLabel: String {
    if interruptPending == true { return appText("agent_collaboration.breaking_wheel_dc39ed508") }
    let pending = reportPending == true ? appText("agent_collaboration.payback_delivered_937235a38") : ""
    switch state {
    case "queued": return appText("agent_collaboration.waiting_execution_4f021f591")
    case "running": return appText("agent_collaboration.under_implementation_8f38fd93b")
    case "waiting": return appText("agent_collaboration.waiting_collaboration_6417fc2ad")
    case "cancel_requested": return appText("agent_collaboration.stopping_af48159f3")
    case "succeeded":
      // 推理已返回，未解决的动作失败仍要显示在任务列表，避免把冲突当作写入成功。
      guard let effectFailure else { return appText("agent_collaboration.completed_f28461bb4") + pending }
      let reasons = ["file_version_conflict":appText("agent_collaboration.version_conflict_written_58ae9b147"), "not_executed":appText("agent_collaboration.operation_executed_7d72335e2"),
                     "execution_failed":appText("agent_collaboration.operation_failed_see_reply_9d12d4d6b"), "effect_unknown":appText("agent_collaboration.results_verified_7c65b7754")]
      return (reasons[effectFailure] ?? appText("agent_collaboration.operation_completed_see_reply_f9db7960d")) + pending
    case "cancelled": return appText("agent_collaboration.canceled_a37778f17") + pending
    case "interrupted": return appText("agent_collaboration.interrupted_execution_check_ae93acc32")
    default:
      let reasons = ["denied":appText("agent_collaboration.operation_authorized_ee6f74c90"), "effect_unknown":appText("agent_collaboration.effect_verified_do_ce43273d3"),
        "timeout":appText("agent_collaboration.request_timeout_8b7f52f0d"), "budget":appText("agent_collaboration.implemented_budget_3f68d222e"), "busy":appText("agent_collaboration.occupancy_mission_work_566d275e5"),
        "tool_unavailable":appText("agent_collaboration.tools_available_965d56766"), "invalid_arguments":appText("agent_collaboration.invalid_tool_parameter_94c872f75"),
        "model_http":appText("agent_collaboration.model_service_returns_http_err_279e5c6bb"), "model_connection":appText("agent_collaboration.model_connection_failed_299bb78c5"),
        "model_response":appText("agent_collaboration.model_response_abnormal_5046475bd"), "structured_output":appText("agent_collaboration.lack_structured_results_ffb4616ab"),
        "checkpoint":appText("agent_collaboration.checkpoint_saving_failed_22238384a"), "execution_failed":appText("agent_collaboration.execution_failed_see_round_log_3ae2a0ddb")]
      return (reasons[failureReason ?? outcome] ?? (outcome == "unknown" ? appText("agent_collaboration.results_verified_79989e841") : appText("agent_collaboration.completed_6707de42c"))) + pending
    }
  }
}
struct AgentLimits: Decodable, Hashable {
  var concurrency, maxChildren, timeoutSeconds: Int
}

private struct AgentLimitsEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var draft: AgentLimits
  @State private var saving = false

  init(_ limits: AgentLimits) {
    _draft = State(initialValue: limits)
  }

  var body: some View {
    DisclosureGroup {
      VStack(alignment: .leading, spacing: 12) {
        Stepper(appText("agent_collaboration.reissued_technical_reasons_d33860eac", "\(draft.concurrency)"), value: $draft.concurrency, in: 1...draft.maxChildren)
          .accessibilityIdentifier("agents.limit.concurrency")
        Stepper(appText("agent_collaboration.maximum_assignments_per_assign_7226097f0", "\(draft.maxChildren)"), value: $draft.maxChildren, in: draft.concurrency...8)
          .accessibilityIdentifier("agents.limit.children")
        Stepper(appText("agent_collaboration.share_time_limit_seconds_d6ceeba12", "\(draft.timeoutSeconds)"), value: $draft.timeoutSeconds, in: 1...300)
          .accessibilityIdentifier("agents.limit.seconds")
        HStack {
          Button(appText("agent_collaboration.save_collaboration_settings_5b30c48d8")) {
            saving = true
            store.workspaceRequest(["op":"agents.setLimits", "concurrency":draft.concurrency,
              "maxChildren":draft.maxChildren, "timeoutSeconds":draft.timeoutSeconds], as:AgentLimits.self) { reply in
              saving = false
              if reply.ok, let limits = reply.data {
                store.agentLimits = limits
                store.agentError = ""
              } else {
                store.agentError = appText("agent_collaboration.collaboration_settings_saved_f9a60b6f0")
              }
            }
          }
          .disabled(saving || draft == store.agentLimits)
          .accessibilityIdentifier("agents.limit.save")
          Button(appText("agent_collaboration.revert_ddde08946")) { if let limits = store.agentLimits { draft = limits } }.disabled(saving)
        }
      }.padding(.top, 8).frame(maxWidth: 400, alignment: .leading)
        .disabled(store.busy || store.hasChatRuns || store.pendingIdentitySwitch != nil)
    } label: {
      if let current = store.agentLimits {
        // 标识只属于展开标题。放在整个 DisclosureGroup 会覆盖三个步进器和保存按钮。
        Text(appText("agent_collaboration.times_seconds_a4817ad06", "\(current.concurrency)", "\(current.maxChildren)", "\(current.timeoutSeconds)"))
          .accessibilityIdentifier("agents.limits")
      }
    }
  }
}

extension WorkspaceStore {
  func loadAgentLimits() {
    agentLimits = nil
    readLocalView(["op":"agents.limits"], as:AgentLimits.self) { reply in
      if reply.ok { self.agentLimits = reply.data }
      else { self.agentError = appText("agent_collaboration.collaboration_settings_are_temporarily_145d32e5d") }
    }
  }

  func reloadAgentJobs(startNext: Bool = false,before:Int64 = 0) {
    let token = UUID();agentRequestID = token
    readLocalView(["op":"agents.list","before":before], as:[AgentJob].self) { result in
      guard self.agentRequestID == token else {return}
      guard result.ok, let rows=result.data else {
        self.agentError=result.error ?? appText("agent_collaboration.could_read_collaboration_task_7f1d5a22b"); self.agentQueueRunning=false; return
      }
      if before == 0 {self.agentJobs=rows} else {let known=Set(self.agentJobs.map(\.id));self.agentJobs.append(contentsOf:rows.filter{!known.contains($0.id)})}
      self.agentHasOlderJobs = rows.count == 100
      if !self.agentWorkers.isEmpty || (self.agentQueueRunning && self.busy) {self.refreshAgentQueue();return}
      if startNext && self.agentQueueRunning && !self.busy {
        self.readLocalView(["op":"agents.next","project":self.agentQueueProject],as:[AgentJob].self) { next in
          guard self.agentQueueRunning, !self.busy else { return }
          guard next.ok, let task=next.data?.first else { self.agentQueueRunning=false;return }
          self.runAgent(task)
        }
      }
    }
  }
  func createAgent(project:String, model:String, task:String, parent:String="", chat:String="",
                   forkChat:String?=nil, liveFork:Bool=false, completion:@escaping (Bool) -> Void) {
    guard (!busy || liveFork), !agentLoading, configurationReady else {
      agentError=appText("agent_collaboration.couldnt_create_collaborative_task_check_c923de60f")
      completion(false)
      return
    }
    agentLoading=true; agentError=""
    let revision=configRevision
    var request:[String:Any]=["op":liveFork ? "agents.forkActive" : "agents.create", "id":UUID().uuidString,
      "project":project,"model":model,"task":task,"parent":parent,"chat":chat,"revision":revision]
    if let forkChat {request["forkChat"]=forkChat}
    workspaceRequest(request,as:[AgentJob].self,mailbox:liveFork) { result in
        if result.error=="agent_model_configuration_changed" {
          self.readLocalView(["op":"config.list"],as:ConfigRegistry.self) { registry in
            if registry.ok, let latest=registry.data, self.configRevision==revision, !self.configSaving {
              self.acceptConfiguration(latest)
            }
            self.agentLoading=false
            self.agentError=registry.ok ? appText("agent_collaboration.model_configuration_50de1a941") : appText("agent_collaboration.refresh_model_configuration_032453016")
            completion(false)
          }
          return
        }
        self.agentLoading=false
        if result.ok, let rows=result.data {
          self.agentJobs=rows
          if !liveFork { self.reload() }
          completion(true)
        } else {
          self.agentError=result.error=="agent_fork_source_not_live" ?
            appText("agent_collaboration.source_chat_waiting_14d1af14e") : result.error ?? appText("agent_collaboration.unable_create_collaborative_ta_614126ec3")
          completion(false)
        }
      }
  }
  func runAgent(_ job:AgentJob, explicit: Bool = false) {
    guard !busy, job.state=="queued", profiles.contains(where:{$0.id==job.model}) else {
      agentQueueRunning=false; agentError=appText("agent_collaboration.task_model_a22fd8753"); return
    }
    guard configurationReady,!switchingModel,!configSaving,!checkingConnection,
      let workspace=agentWorkspace(job) else{return}
    agentQueueRunning=false;agentQueueProject=job.project;busy=true;stopping=false;agentError=""
    nativeAgentFailures.remove(job.id)
    launchAgentWorker(job,resource:workspace.resource,policy:workspace.policy,explicit:explicit)
  }
  func continueAgent(_ job:AgentJob, task:String, onQueued:((AgentJob)->Void)?=nil) {
    guard !busy, !agentLoading, configurationReady, job.canContinue else { return }
    agentLoading=true
    agentError=""
    let continuationID=UUID().uuidString
    var request:[String:Any]=["op":"agents.continue","id":continuationID,
                              "sourceJob":job.id,"task":task,"revision":configRevision]
    if job.ordinary != true { request["project"]=job.project }
    workspaceRequest(request, as:[AgentJob].self) { result in
      self.agentLoading=false
      if result.ok {
        self.reloadAgentJobs()
        if let queued=result.data?.first(where:{$0.id==continuationID}) {onQueued?(queued)}
      }
      else { self.agentError=result.error ?? appText("agent_collaboration.could_continue_collaborative_9ef995c12") }
    }
  }
  func cancelAgent(_ job:AgentJob) {
    if let worker=agentWorkers[job.id] {worker.cancel();return}
    if activeAgentID==job.id { stop(); return }
    guard !busy else { return }
    workspaceRequest(["op":"agents.cancel","id":job.id],as:[AgentJob].self) { result in
      if result.ok, let rows=result.data { self.agentJobs=rows }
      else { self.agentError=result.error ?? appText("agent_collaboration.failed_cancel_task_2bb7ec1ac") }
    }
  }
  func interruptAgent(_ job:AgentJob) {
    guard job.canInterrupt else{return}
    struct Receipt: Decodable { let accepted:Bool }
    workspaceRequest(["op":"agents.interruptRun","id":job.id,"project":job.project,"generation":job.generation],
                     as:Receipt.self,mailbox:true) { result in
      if !result.ok || result.data?.accepted != true {
        self.agentError = result.error == "agent_interrupt_stale" ? appText("agent_collaboration.task_changed_see_2c637d769") : appText("agent_collaboration.request_interruption_16e04eae9")
      }
      self.reloadAgentJobs()
    }
  }
}

// 查看待派发任务只读共享队列。手工投递与 Command 的 team-flush 共用回执和去重规则。
private struct AgentDispatchPanel: View {
  private struct Delivery: Decodable { let delivered: Int }
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let project: String
  let epoch: Int64
  @State private var currentProjectOnly = false
  @State private var jobs: [AgentJob]?
  @State private var reading = false
  @State private var request = UUID()
  @State private var confirming = false
  @State private var sending = false
  @State private var result = ""

  private var canSend: Bool {
    !sending && !reading && store.identityEpoch == epoch && store.pendingIdentitySwitch == nil
      && !store.terminating && !store.busy && !store.hasChatRuns
  }

  private func load() {
    let token = UUID()
    request = token
    reading = true
    jobs = nil
    store.readLocalView(["op": "agents.nativePending", "project": currentProjectOnly ? project : ""],
                        as: [AgentJob].self) { reply in
      guard token == request, store.identityEpoch == epoch else { return }
      reading = false
      jobs = reply.ok ? reply.data : nil
    }
  }

  private func send() {
    guard canSend else { return }
    sending = true
    confirming = false
    result = ""
    store.workspaceRequest(["op": "agents.flushReports", "includeOpening": true], as: Delivery.self) { reply in
      guard store.identityEpoch == epoch else { return }
      sending = false
      if reply.ok, let receipt = reply.data {
        result = appText("agent_collaboration.returns_delivered_including_re_54d69f109", "\(receipt.delivered)")
        store.reloadAgentJobs()
      } else {
        result = appText("agent_collaboration.possible_6a2ab5f65")
      }
      load()
    }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      HStack {
        Text(appText("agent_collaboration.tasks_sent_automatically_e8d5c43a4")).font(.title3.weight(.semibold))
        Spacer()
        Button(appText("common.refresh"), action: load).disabled(reading || sending)
          .accessibilityIdentifier("agents.dispatch.refresh")
        SheetDismissButton(appText("common.close"), dismiss: dismiss).keyboardShortcut(.cancelAction)
          .disabled(sending).accessibilityIdentifier("agents.dispatch.close")
      }
      if !project.isEmpty {
        Toggle(appText("agent_collaboration.view_only_tasks_fd68430e2"), isOn: $currentProjectOnly)
          .onChange(of: currentProjectOnly) { _, _ in load() }
          .accessibilityIdentifier("agents.dispatch.project")
      }
      if reading {
        ProgressView(appText("agent_collaboration.read_tasks_264143cbf"))
      } else if let jobs {
        Text(jobs.isEmpty ? appText("agent_collaboration.there_automatic_assignments_568aecb86") : appText("agent_collaboration.list_items_maximum_680bb8824", "\(jobs.count)"))
          .accessibilityIdentifier("agents.dispatch.count")
        List(jobs) { job in
          VStack(alignment: .leading, spacing: 4) {
            Text(verbatim: job.task)
            Text("\(job.statusLabel) · \(job.project.isEmpty ? appText("agent_collaboration.normal_chat_3a7d27ba0") : job.project) · \(job.id)")
              .font(.caption).foregroundStyle(.secondary)
          }.textSelection(.enabled)
        }
      } else {
        Text(appText("agent_collaboration.couldnt_load_pending_tasks_refresh_ccea1badf")).foregroundStyle(.red)
      }
      Spacer(minLength: 0)
      Divider()
      Text(appText("agent_collaboration.mission_return_0fa391daf")).font(.headline)
      Text(appText("agent_collaboration.selection_task_c69bd6626"))
        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      if !result.isEmpty { Text(result).accessibilityIdentifier("agents.dispatch.result") }
      if confirming {
        HStack {
          Button(appText("common.cancel")) { confirming = false }.accessibilityIdentifier("agents.dispatch.cancel")
          Button(appText("agent_collaboration.confirm_all_pending_returns_1c2417b65"), action: send).disabled(!canSend)
            .accessibilityIdentifier("agents.dispatch.confirm")
        }
      } else {
        Button(sending ? appText("agent_collaboration.open_message_482b826f2") : appText("agent_collaboration.delivery_pending_return_68cc5c1a7")) { confirming = true; result = "" }
          .disabled(!canSend).accessibilityIdentifier("agents.dispatch.review")
      }
    }
    .padding(20).frame(minWidth: 520, minHeight: 420)
    .interactiveDismissDisabled(sending)
    .onAppear(perform: load)
    .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }
}

struct AgentCollaborationView:View {
  private struct TaskForm:Identifiable {
    let id=UUID()
    let project:String
    let parent:String
    let liveFork:Bool
    let forkSource:String?
  }

  @EnvironmentObject var store:WorkspaceStore
  @State private var project=""
  @State private var model=""
  @State private var taskModel=""
  @State private var creationError=""
  @State private var task=""
  @State private var sender=""
  @State private var receiver=""
  @State private var message=""
  @State private var mailTarget="next-step"
  @State private var mailSending=false
  @State private var deliveryStatus=""
  @State private var showingDispatch = false
  @State private var showingHelpers = false
  @State private var followupChat=""
  @State private var forkHistory=false
  @State private var taskForm:TaskForm?
  @State private var sharedMessages:[AgentSharedMessage]=[]
  @State private var olderMessageCursor:Int64?
  @State private var messageRequestID:UUID?
  @State private var members:[AgentMember]=[]
  @State private var inviting=false
  @State private var invitedChat=""
  @State private var inspecting:AgentJob?
  @State private var continuingTask:AgentJob?
  @State private var showingTree=false
  @State private var showingProgress=false
  @State private var editingMessage:AgentSharedMessage?
  @State private var revisedMessage=""
  private func showTaskForm(model initialModel:String,parent:String="",liveFork:Bool=false,forkSource:String?=nil) {
    taskModel=initialModel
    creationError=""
    taskForm=TaskForm(project:project,parent:parent,liveFork:liveFork,forkSource:forkSource)
  }
  @ViewBuilder private func closedForkButton(_ job:AgentJob)->some View {
    if job.state=="succeeded" {
      Button(appText("agent_collaboration.branch_task_5996517f6")) {
        task=""
        showTaskForm(model:job.model,parent:job.id,forkSource:job.chat)
      }.disabled(store.busy).accessibilityIdentifier("agents.fork."+job.id)
    }
  }
  private func reloadMembers() {
    guard !project.isEmpty else {members=[];return}
    let requested=project
    store.readLocalView(["op":"agents.members","project":project],as:[AgentMember].self) { result in
      guard project==requested else{return}
      if result.ok,let values=result.data {members=values}
      else {deliveryStatus=result.error ?? appText("agent_collaboration.could_read_collaborating_membe_c9fde8e74")}
    }
  }
  private func reloadMessages(before:Int64=0) {
    guard !project.isEmpty else {
      sharedMessages=[]
      olderMessageCursor=nil
      messageRequestID=nil
      return
    }
    if before != 0 {
      guard messageRequestID==nil, olderMessageCursor==before else{return}
    }
    let requested=project
    let requestID=UUID()
    messageRequestID=requestID
    store.readLocalView(["op":"agents.messages","project":project,"before":before],as:[AgentSharedMessage].self) { result in
      guard project==requested, messageRequestID==requestID else{return}
      messageRequestID=nil
      if result.ok,let messages=result.data {
        if before==0 {sharedMessages=messages}else{sharedMessages.append(contentsOf:messages)}
        // The Desktop reader returns up to 100 rows and has no next-page flag.
        olderMessageCursor=messages.count==100 ? messages.last?.id : nil
      } else {deliveryStatus=result.error ?? appText("agent_collaboration.couldnt_read_collaboration_messages_a4b806721")}
    }
  }
  private func controlMessage(_ item:AgentSharedMessage, replacement:String?) {
    let requested=project
    var request:[String:Any]=[
      "op":replacement==nil ? "agents.cancelMessage" : "agents.editMessage",
      "project":requested,"sender":item.sender,"receiver":item.receiver,
      "id":item.id,"payloadSha256":item.payloadSha256
    ]
    if let replacement {request["text"]=replacement}
    store.workspaceRequest(request,as:AgentMessageReceipt.self,mailbox:true) { result in
      guard project==requested else{return}
      if result.ok {
        deliveryStatus=replacement==nil ? appText("agent_collaboration.get_message_2c099e483") : appText("agent_collaboration.updated_receive_message_8b8d89fa1")
      } else if result.error=="agent_message_changed" {
        deliveryStatus=appText("agent_collaboration.messages_changed_4f0be56d9")
      } else {
        deliveryStatus=appText("agent_collaboration.couldnt_update_collaboration_message_ce9e8eedb")
      }
      reloadMessages()
    }
  }
  private var rows:[AgentJob] { store.agentJobs.filter{$0.project==project} }
  private var sources:[Chat] { store.chats.filter{$0.project==project && !$0.archived} }
  private var liveSource:Chat? {
    guard store.busy, project.isEmpty else { return nil }
    return sources.first{$0.id==store.selected}
  }
  private var participants:[Chat] {
    let ids=Set(members.map(\.id)+rows.map(\.chat))
    return store.chats.filter{ids.contains($0.id) && $0.project==project && !$0.archived}
  }
  var body:some View {
    ScrollView {
      VStack(alignment:.leading,spacing:22) {
        HStack {
          VStack(alignment:.leading,spacing:6) {
            Text(appText("agent_collaboration.agent_collaboration_45385d778")).font(.title.weight(.semibold))
            if !project.isEmpty {
              Text(appText("agent_collaboration.chat_sessions_sharing_tasks_2645d15bc", "\(participants.count)")).foregroundStyle(.secondary)
            }
          }
          Spacer()
          Button(appText("agent_collaboration.invite_chats_project_17806083e")){inviting=true}.disabled(store.busy || project.isEmpty)
          if !project.isEmpty {
            Button(appText("agent_collaboration.task_tree_a5c9bb3f0")){showingTree=true}
            Button(appText("agent_collaboration.project_progress_9c60abbee")){showingProgress=true}.accessibilityIdentifier("agents.projectProgress")
          }
          Button(appText("common.refresh")){store.reloadAgentJobs();reloadMessages();reloadMembers()}
          Button(liveSource != nil ? appText("agent_collaboration.chat_branch_running_28af91f70") : project.isEmpty ? appText("agent_collaboration.chat_branch_bea09b773") : appText("agent_collaboration.add_task_bf9503e29")){
            followupChat=liveSource?.id ?? "";showTaskForm(model:model,liveFork:liveSource != nil)
          }.disabled((store.busy && liveSource==nil) || (project.isEmpty && sources.isEmpty))
          if store.busy { Button(appText("agent_collaboration.stop_task_1dfc15393"),role:.destructive){store.stop()} }
          else if !project.isEmpty { Button(appText("agent_collaboration.run_queue_35ae434e6")){store.startAgentQueue(project:project)}
            .buttonStyle(.borderedProminent).disabled(!rows.contains{$0.state=="queued"}) }
        }
        HStack {
          Picker(appText("common.project"),selection:$project) {
            Text(appText("agent_collaboration.normal_chat_3a7d27ba0")).tag("")
            ForEach(store.projects){Text($0.name).tag($0.id)}
          }
          Picker(appText("settings.models"),selection:$model) {
            Text(appText("common.select_model")).tag("")
            ForEach(store.profiles){Text($0.name).tag($0.id)}
          }
        }.disabled(store.busy)
        if let limits = store.agentLimits {
          AgentLimitsEditor(limits).id(limits)
        } else {
          Button(appText("agent_collaboration.reread_collaboration_settings_674f0b61c")) { store.loadAgentLimits() }
        }
        HStack {
          Text(appText("agent_collaboration.directly_request_sub_64c510a02"))
            .font(.caption).foregroundStyle(.secondary)
          Spacer()
          VStack(alignment: .trailing, spacing: 5) {
            Button(appText("agent_collaboration.tasks_sent_dc25660f9")) { showingDispatch = true }
              .accessibilityIdentifier("agents.dispatch.open")
            Button(appText("agent_collaboration.model_support_request_1c6299e65")) { showingHelpers = true }
              .accessibilityIdentifier("agents.helpers.open")
          }
        }
        if !store.agentError.isEmpty { Text(store.agentError).foregroundStyle(.red).textSelection(.enabled) }
        if rows.isEmpty && members.isEmpty {
          ContentUnavailableView(appText("agent_collaboration.collaborative_mission_yet_54c2a087f"),systemImage:"person.3",
            description:Text(project.isEmpty ? appText("agent_collaboration.creates_branch_chat_0725beabf") : appText("agent_collaboration.select_model_add_c8dd961db")))
        }
        LazyVGrid(columns:[GridItem(.adaptive(minimum:360),spacing:24)],spacing:24) {
          ForEach(AgentGridCard.ordered(jobs: rows, members: members, selected: store.selected)) { card in
            GroupBox {
              switch card {
              case .member(let member):
                VStack(alignment:.leading,spacing:12) {
                  Text(member.title).font(.headline)
                  Text(appText("agent_collaboration.only_active_messages_10584541e")).foregroundStyle(.secondary)
                  HStack {
                    Button(appText("agent_collaboration.view_chat_e239bf99f")){_ = store.openChat(member.id)}.disabled(store.busy)
                    Button(appText("agent_collaboration.organization_tasks_e8ec08580")){followupChat=member.id;task="";showTaskForm(model:model)}.disabled(store.busy)
                      .accessibilityIdentifier("agents.assign."+member.id)
                  }
                }.padding(20).frame(maxWidth:.infinity,alignment:.leading)
              case .job(let job):
                VStack(alignment:.leading,spacing:10) {
                  if let summary = store.workerChildren[job.chat] { Text(summary).font(.caption.monospacedDigit()) }
                  HStack {
                    Label(job.statusLabel,systemImage:job.effectFailure != nil ? "exclamationmark.triangle" :
                          job.state=="succeeded" ? "checkmark.circle":"person.crop.circle")
                    Spacer()
                    Text(store.profiles.first{$0.id==job.model}?.name ?? appText("agent_collaboration.model_available_e1035ed3a")).foregroundStyle(.secondary)
                  }
                  Text(job.task).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)
                  if let source=job.forkSource,!source.isEmpty {
                    Text(appText("agent_collaboration.source_branch_191ebef07", "\(store.chats.first{$0.id==source}?.title ?? source)")).font(.caption).foregroundStyle(.secondary)
                  }
                  if job.ordinary != true {
                    HStack {
                      closedForkButton(job)
                      if ["queued","running","waiting"].contains(job.state) {
                        Button(appText("agent_collaboration.add_subtask_71eaeec2b")){followupChat="";task="";showTaskForm(model:job.model,parent:job.id)}.disabled(store.busy)
                          .accessibilityIdentifier("agents.child."+job.id)
                      }
                    }.fixedSize(horizontal:false,vertical:true)
                  }
                  if job.canContinue {
                    Button(appText("agent_collaboration.continue_mission_f00c443e1")) { continuingTask=job }
                      .disabled(store.busy || store.agentLoading)
                      .accessibilityIdentifier("agents.continue."+job.id)
                  }
                  HStack {
                    Button(appText("agent_collaboration.view_chats_records_5e5524167")){if store.busy {inspecting=job}else{_ = store.openChat(job.chat)}}
                      .accessibilityIdentifier("agents.inspect."+job.id)
                    Spacer(minLength:8)
                    if job.state=="queued" {
                      Button(appText("agent_collaboration.implementation_32c8d373a")){store.runAgent(job, explicit: true)}.disabled(store.busy)
                        .accessibilityIdentifier("agents.run."+job.id)
                    }
                    if job.canInterrupt {
                      Button(appText("agent_collaboration.interrupt_round_e5c752109")){store.interruptAgent(job)}.accessibilityIdentifier("agents.interrupt."+job.id)
                    }
                    if ["queued","running","waiting","cancel_requested"].contains(job.state) {
                      Button(appText("common.cancel"),role:.destructive){store.cancelAgent(job)}.disabled(store.busy && store.activeAgentID != job.id && !store.agentRunningIDs.contains(job.id))
                        .accessibilityIdentifier("agents.cancel."+job.id)
                    }
                  }
                }.padding(12)
              }
            }
          }
        }
        if store.agentHasOlderJobs,let cursor=store.agentJobs.last?.sequence {Button(appText("agent_collaboration.load_earlier_tasks_57e56c47d")) {store.reloadAgentJobs(before:cursor)}}
        if !project.isEmpty {
        Text(appText("agent_collaboration.agent_loaded_items_c393d64cf", "\(rows.filter { !$0.parent.isEmpty }.count)")).font(.title2.weight(.semibold))
        if rows.allSatisfy({$0.parent.isEmpty}) { Text(appText("agent_collaboration.sub_task_created_yet_84fdde9fa")).foregroundStyle(.secondary) }
        ForEach(rows.filter{!$0.parent.isEmpty}) { job in
          HStack(spacing:20) {
            VStack(alignment:.leading,spacing:6) {
              Text(job.task).font(.body.weight(.medium)).lineLimit(2)
              Text(appText("agent_collaboration.father_mission_67e490628", "\(job.parent.prefix(8))")).font(.caption).foregroundStyle(.secondary)
              if let source=job.forkSource,!source.isEmpty {
                Text(appText("agent_collaboration.source_branch_191ebef07", "\(store.chats.first{$0.id==source}?.title ?? source)")).font(.caption).foregroundStyle(.secondary)
              }
            }
            Spacer()
            Text(job.statusLabel).font(.caption).padding(.horizontal,12).padding(.vertical,6).background(Color.accentColor.opacity(0.1),in:Capsule())
            closedForkButton(job)
            Button(appText("agent_collaboration.view_messages_740af411d")){if store.busy {inspecting=job}else{_ = store.openChat(job.chat)}}
              .accessibilityIdentifier("agents.inspect."+job.id)
            if job.state=="queued" { Button(appText("agent_collaboration.implementation_32c8d373a")){store.runAgent(job, explicit: true)}.disabled(store.busy) }
            if job.canInterrupt {
              Button(appText("agent_collaboration.interrupt_round_e5c752109")){store.interruptAgent(job)}.accessibilityIdentifier("agents.interrupt."+job.id)
            }
            if ["queued","running","waiting"].contains(job.state) { Button(appText("common.cancel"),role:.destructive){store.cancelAgent(job)}.disabled(store.busy && store.activeAgentID != job.id && !store.agentRunningIDs.contains(job.id)).accessibilityIdentifier("agents.cancel."+job.id) }
          }.padding(20).background(Color.secondary.opacity(0.05),in:RoundedRectangle(cornerRadius:9))
        }
        GroupBox(appText("agent_collaboration.collaborative_chat_d3a0acba6")) {
          VStack(alignment:.leading,spacing:12) {
            ForEach(sharedMessages) { item in
              VStack(alignment:.leading,spacing:6) {
                HStack {
                  Text(store.chats.first{$0.id==item.sender}?.title ?? item.sender).fontWeight(.medium)
                  Image(systemName:"arrow.right")
                  Text(store.chats.first{$0.id==item.receiver}?.title ?? item.receiver)
                  Spacer()
                  Text(item.statusLabel).foregroundStyle(.secondary)
                  Text(item.target=="next-turn" ? appText("agent_collaboration.next_round_b45645250") : appText("agent_collaboration.next_security_step_151dcbcc1")).foregroundStyle(.secondary)
                  if item.state=="pending" {
                    Button(appText("agent_collaboration.edit_051836569")) {revisedMessage=item.text;editingMessage=item}
                    Button(appText("agent_collaboration.cancel_delivery_27de5a50e"),role:.destructive) {controlMessage(item,replacement:nil)}
                  }
                }.font(.caption)
                Text(item.text).textSelection(.enabled)
              }.frame(maxWidth:.infinity,alignment:.leading).padding(.vertical,8)
              Divider()
            }
            if let cursor=olderMessageCursor {
              Button(appText("agent_collaboration.early_information_about_collab_49b383620")){reloadMessages(before:cursor)}
                .disabled(messageRequestID != nil)
            }
            HStack {
              Picker(appText("agent_collaboration.text_9b6a4a82e"),selection:$sender){Text(appText("agent_collaboration.select_task_8ca62b571")).tag("");ForEach(participants){Text($0.title).tag($0.id)}}
                .accessibilityIdentifier("agents.message.sender")
              Picker(appText("agent_collaboration.send_5cf7607a0"),selection:$receiver){Text(appText("agent_collaboration.select_task_8ca62b571")).tag("");ForEach(participants){Text($0.title).tag($0.id)}}
                .accessibilityIdentifier("agents.message.receiver")
            }
            Picker(appText("agent_collaboration.time_delivery_4a0bb891c"),selection:$mailTarget) {
              Text(appText("agent_collaboration.next_security_step_151dcbcc1")).tag("next-step")
              Text(appText("agent_collaboration.next_round_b45645250")).tag("next-turn")
            }.accessibilityIdentifier("agents.message.target")
            TextField(appText("agent_collaboration.collaboration_messages_34ea9b240"),text:$message).textFieldStyle(.roundedBorder)
              .accessibilityIdentifier("agents.message.body")
            HStack {
              Text(deliveryStatus).font(.caption).foregroundStyle(.secondary)
              Spacer()
              Button(appText("agent_collaboration.open_message_f979ee1f4")) {
                let requested=project,sent=message
                mailSending=true
                store.workspaceRequest(["op":"agents.sendParticipant","project":requested,"sender":sender,"receiver":receiver,"id":UUID().uuidString,"text":sent,"target":mailTarget],as:AgentMessageReceipt.self,mailbox:true){r in
                  mailSending=false
                  guard project==requested else{return}
                  deliveryStatus=r.ok ? appText("agent_collaboration.inboxed_51ef40732") : (r.error=="agent_message_scope_invalid" ? appText("agent_collaboration.re_select_collaborating_e2bd8bc4c") : r.error ?? appText("agent_collaboration.sending_failed_ac77953a1"))
                  if r.ok { if message==sent {message=""};reloadMessages() }
                }
              }.disabled(mailSending || project.isEmpty || sender==receiver || message.isEmpty ||
                         !participants.contains(where:{$0.id==sender}) || !participants.contains(where:{$0.id==receiver}))
            }
          }.padding(10)
        }
        }
      }.padding(48)
    }.sheet(item:$taskForm,onDismiss:{forkHistory=false}) { form in
      let project=form.project
      let liveFork=form.liveFork
      let fixedFork=form.forkSource != nil
      let source=form.forkSource ?? followupChat
      VStack(alignment:.leading,spacing:20) {
        HStack {Text(project.isEmpty ? appText("agent_collaboration.normal_chat_branch_465cdf331") : form.parent.isEmpty ? appText("agent_collaboration.organization_tasks_e8ec08580") : appText("agent_collaboration.add_subagent_69a356a6f")).font(.title2.bold());Spacer();Button(appText("common.cancel")){taskForm=nil}}
        Picker(appText("settings.models"),selection:$taskModel){Text(appText("common.select_model")).tag("");ForEach(store.profiles){Text($0.name).tag($0.id)}}
        if liveFork || fixedFork {
          LabeledContent(appText("agent_collaboration.source_chat_f03c42e84"), value:sources.first{$0.id==source}?.title ?? source)
        } else {
          Picker(appText("agent_collaboration.source_chat_f03c42e84"),selection:$followupChat) {
            Text(project.isEmpty ? appText("agent_collaboration.choose_chat_completed_turn_13726a179") : appText("common.new_chat")).tag("")
            ForEach(sources) {Text($0.title).tag($0.id)}
          }.accessibilityIdentifier("agents.source")
        }
        if !fixedFork && !project.isEmpty && !source.isEmpty {Toggle(appText("agent_collaboration.close_history_branch_independe_6cc7a0885"),isOn:$forkHistory)}
        GroupBox(project.isEmpty || fixedFork ? appText("agent_collaboration.branch_tasks_6e63ad733") : source.isEmpty ? appText("agent_collaboration.new_task_2aea9b9c0") : appText("agent_collaboration.continue_mission_f00c443e1")) {
          VStack(alignment:.leading,spacing:12) {
            TextEditor(text:$task).font(.body).frame(minHeight:80,maxHeight:120)
              .accessibilityIdentifier("agents.task")
            HStack {
              Text(liveFork ? appText("agent_collaboration.branch_only_uses_previously_3d589c2db") : project.isEmpty ? appText("agent_collaboration.branch_may_use_e837af90e") : appText("agent_collaboration.each_mission_independent_0c2b3e90d")).font(.caption).foregroundStyle(.secondary)
              Spacer()
              if !fixedFork && !project.isEmpty && !source.isEmpty { Button(appText("agent_collaboration.start_as_new_task_462a8c604")){followupChat=""} }
              Button(appText("agent_collaboration.add_task_bf9503e29")) {
                let fork=(fixedFork || project.isEmpty || forkHistory) && !source.isEmpty
                creationError=""
                store.createAgent(project:project,model:taskModel,task:task,parent:form.parent,
                    chat:fork ? "" : source,forkChat:fork ? source : nil,liveFork:liveFork) { created in
                  guard taskForm?.id==form.id else{return}
                  if created {
                    if form.parent.isEmpty {model=taskModel}
                    taskForm=nil
                  } else {
                    creationError=store.agentError
                  }
                }
              }.disabled((store.busy && !liveFork) || store.agentLoading || !store.configurationReady ||
                (project.isEmpty && source.isEmpty) || !store.profiles.contains(where:{$0.id==taskModel}) ||
                task.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                .accessibilityIdentifier("agents.create")
            }
            if !creationError.isEmpty {Text(creationError).foregroundStyle(.red).textSelection(.enabled)}
          }.padding(10)
        }
      }.padding(24).frame(width:620)
        .disabled(store.agentLoading)
        .interactiveDismissDisabled(store.agentLoading)
    }.sheet(item:$continuingTask) { job in
      AgentContinuation(job:job).environmentObject(store)
    }.sheet(isPresented:$inviting) {
      VStack(alignment:.leading,spacing:20) {
        Text(appText("agent_collaboration.invite_chats_project_17806083e")).font(.title2.bold())
        Text(appText("agent_collaboration.send_collaborative_messages_b3a23dc14")).foregroundStyle(.secondary)
        if !deliveryStatus.isEmpty {Text(deliveryStatus).foregroundStyle(.secondary)}
        Picker(appText("common.chat"),selection:$invitedChat) {
          Text(appText("agent_collaboration.select_chat_d66a56bd1")).tag("")
          ForEach(store.chats.filter{$0.project==project && !$0.archived}) {Text($0.title).tag($0.id)}
        }.accessibilityIdentifier("agents.invite.chat")
        HStack {Spacer();Button(appText("common.cancel")){inviting=false};Button(appText("agent_collaboration.join_collaboration_16db768d0")) {
          store.workspaceRequest(["op":"agents.join","project":project,"chat":invitedChat],as:[String:String].self) { result in
            if result.ok {inviting=false;reloadMembers()}
            else {deliveryStatus=result.error ?? appText("agent_collaboration.joining_collaboration_failed_d1b3537a9")}
          }
        }.disabled(invitedChat.isEmpty || store.busy)}
      }.padding(24).frame(width:520)
    }.sheet(item:$editingMessage) {item in
      VStack(alignment:.leading,spacing:16) {
        Text(appText("agent_collaboration.edit_message_receive_e565865f9")).font(.title2.bold())
        TextEditor(text:$revisedMessage).frame(minHeight:120).accessibilityLabel(appText("agent_collaboration.collaboration_messages_34ea9b240"))
          .accessibilityIdentifier("agents.message.revision")
        HStack {
          Spacer()
          Button(appText("common.back")) {editingMessage=nil}
          Button(appText("common.save")) {controlMessage(item,replacement:revisedMessage);editingMessage=nil}
            .disabled(revisedMessage.isEmpty || revisedMessage.utf8.count>16_384)
        }
      }.padding(24).frame(width:500)
    }.sheet(isPresented:$showingTree) {AgentProjectTree(project:project)}
    .sheet(isPresented:$showingProgress) {ProjectAgentProgressSheet(project:project)}
    .sheet(isPresented: $showingDispatch) {
      AgentDispatchPanel(project: project, epoch: store.identityEpoch)
    }
    .sheet(isPresented: $showingHelpers) {
      ModelHelperHistoryView(epoch: store.identityEpoch)
    }
    .sheet(item:$inspecting) {job in AgentTaskMonitor(job:job)}.onAppear{
      store.reloadAgentJobs()
      // 从聊天打开时沿用聊天归属。完成的一瞬间不能跳回普通聊天，导致已结算的任务消失。
      if store.busy || project.isEmpty {
        project = store.selectedChat?.project ?? store.selectedProject ?? ""
      }
      if model.isEmpty {model=store.profileID}
      reloadMessages();reloadMembers()
    }
      .onChange(of:project){_,_ in sender="";receiver="";deliveryStatus="";sharedMessages=[];olderMessageCursor=nil;members=[];invitedChat="";reloadMessages();reloadMembers();if !store.chats.contains(where:{$0.id==followupChat && $0.project==project}) {followupChat=""}}
  }
}

private struct AgentContinuation:View {
  @EnvironmentObject private var store:WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var task=""
  let job:AgentJob
  var onQueued:((AgentJob)->Void)?=nil

  var body:some View {
    VStack(alignment:.leading,spacing:14) {
      Text(appText("agent_collaboration.continue_mission_f00c443e1")).font(.title2.bold())
      Text(store.chats.first{$0.id==job.chat}?.title ?? job.chat)
      Text(job.ordinary == true ? appText("agent_collaboration.follow_original_chat_b5f09fca7") : appText("agent_collaboration.follow_original_chat_a5c437ab4"))
        .font(.caption).foregroundStyle(.secondary)
      TextEditor(text:$task).frame(minHeight:80,maxHeight:140)
        .accessibilityLabel(appText("agent_collaboration.continuation_4de67cb8f"))
      HStack {
        Spacer()
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss)
        Button(appText("agent_collaboration.add_task_bf9503e29")) {
          store.continueAgent(job,task:task,onQueued:onQueued)
          dismiss()
        }.disabled(store.busy || store.agentLoading || task.utf8.count>16384 ||
                   task.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
      }
    }.padding(22).frame(width:500)
  }
}

private struct AgentProjectTree:View {
  let project:String
  @Environment(\.dismiss) private var dismiss
  @EnvironmentObject private var store:WorkspaceStore
  @State private var revision=UUID()
  @State private var inspecting:AgentJob?
  @State private var continuing:AgentJob?
  @State private var queuedContinuation:AgentJob?

  var body:some View {
    VStack(alignment:.leading,spacing:16) {
      HStack {
        Text(store.projects.first{$0.id==project}?.name ?? appText("agent_collaboration.task_tree_a5c9bb3f0")).font(.title2.bold())
        Spacer()
        Button(appText("common.refresh")){revision=UUID()}
        SheetDismissButton(appText("common.close"), dismiss: dismiss)
      }
      ScrollView {
        AgentTreeLevel(project:project,parent:"",queuedContinuation:queuedContinuation,
          inspect:{inspecting=$0},continueJob:{continuing=$0})
          .id(revision).padding(.vertical,4)
      }
    }.padding(22).frame(minWidth:640,minHeight:440)
      .sheet(item:$inspecting){AgentTaskMonitor(job:$0)}
      .sheet(item:$continuing){AgentContinuation(job:$0,onQueued:{queuedContinuation=$0})}
  }
}

struct AgentTreePage:Decodable {
  let rows:[AgentJob]
  let next:Int64?
}

private struct AgentTreeLevel:View {
  let project,parent:String
  let queuedContinuation:AgentJob?
  let inspect,continueJob:(AgentJob)->Void
  @Environment(\.dismiss) private var dismiss
  @EnvironmentObject private var store:WorkspaceStore
  @State private var rows:[AgentJob]=[]
  @State private var before:Int64?
  @State private var expanded:Set<String>=[]
  @State private var loading=false
  @State private var loaded=false
  @State private var issue=""

  private func read(before cursor:Int64=0) {
    guard !loading else{return}
    loading=true
    issue=""
    store.readLocalView(["op":"agents.tree","project":project,"parent":parent,
                         "before":cursor,"limit":30],as:AgentTreePage.self) { result in
      loading=false
      guard result.ok,let page=result.data else{issue=appText("agent_collaboration.couldnt_load_tasks_level_2c4e04722");return}
      if cursor==0 {rows=page.rows}
      else{
        let known=Set(rows.map(\.id))
        rows.append(contentsOf:page.rows.filter{!known.contains($0.id)})
      }
      before=page.next
      loaded=true
    }
  }

  var body:some View {
    VStack(alignment:.leading,spacing:10) {
      ForEach(rows) { row in
        let job=store.agentJobs.first{$0.id==row.id} ?? row
        HStack(alignment:.top,spacing:10) {
          if row.hasChildren == true {
            Button {
              if expanded.contains(row.id){expanded.remove(row.id)}
              else{expanded.insert(row.id)}
            } label:{Image(systemName:expanded.contains(row.id) ? "chevron.down" : "chevron.right")}
            .buttonStyle(.borderless).accessibilityLabel(expanded.contains(row.id) ? appText("agent_collaboration.put_child_back_a8543e709") : appText("agent_collaboration.expand_subtask_a643b4556"))
            .accessibilityIdentifier("agents.tree.expand."+row.id)
          } else {
            Color.clear.frame(width:12,height:1).accessibilityHidden(true)
          }
          VStack(alignment:.leading,spacing:4) {
            Text(job.task).lineLimit(2)
            if let source=job.forkSource,!source.isEmpty {
              Button(appText("agent_collaboration.source_branch_191ebef07", "\(store.chats.first{$0.id==source}?.title ?? source)")) {
                if store.openChat(source){dismiss()}
              }.font(.caption).buttonStyle(.link).disabled(store.busy)
            }
          }
          Spacer(minLength:8)
          Text(job.statusLabel).foregroundStyle(.secondary)
          Button(appText("agent_collaboration.view_db8db0530")){inspect(job)}
          if job.state=="queued" {
            Button(appText("agent_collaboration.implementation_32c8d373a")){store.runAgent(job, explicit: true)}.disabled(store.busy)
              .accessibilityIdentifier("agents.tree.run."+job.id)
          }
          if job.canContinue {
            Button(appText("agent_collaboration.continue_mission_f00c443e1")){continueJob(job)}
              .disabled(store.busy || store.agentLoading)
              .accessibilityIdentifier("agents.tree.continue."+job.id)
          }
          if job.canInterrupt {Button(appText("agent_collaboration.interrupt_round_e5c752109")){store.interruptAgent(job)}}
          if ["queued","running","waiting"].contains(job.state) {
            Button(appText("common.cancel"),role:.destructive){store.cancelAgent(job)}
              .disabled(store.busy && store.activeAgentID != job.id && !store.agentRunningIDs.contains(job.id))
          }
        }
        if expanded.contains(row.id) {
          AgentTreeLevel(project:project,parent:row.id,queuedContinuation:queuedContinuation,
            inspect:inspect,continueJob:continueJob).padding(.leading,18)
        }
      }
      if loading {ProgressView().controlSize(.small)}
      if !issue.isEmpty {Text(issue).foregroundStyle(.red);Button(appText("common.retry")){read(before:before ?? 0)}}
      if let before,!loading,issue.isEmpty {Button(appText("agent_collaboration.load_more_tasks_ffdc1ff2c")){read(before:before)}}
      if loaded && rows.isEmpty {Text(appText("agent_collaboration.there_task_c5fa998e5")).foregroundStyle(.secondary)}
    }.onAppear{if !loaded{read()}}
      .onChange(of:queuedContinuation?.id) {
        guard let job=queuedContinuation,job.project==project,job.parent==parent,
              !rows.contains(where:{$0.id==job.id}) else{return}
        rows.insert(job,at:0)
      }
  }
}

private struct AgentMessageReceipt:Decodable {let sequence:Int64;let state:String}
private struct AgentSharedMessage:Decodable,Identifiable {
  let id:Int64
  let sender,receiver,text,state,payloadSha256,target:String
  var statusLabel:String {
    switch state {
    case "claimed": return appText("agent_collaboration.receiving_5f8b6cd36")
    case "consumed": return appText("agent_collaboration.add_original_chat_1ab6388ec")
    case "discarded": return appText("agent_collaboration.open_message_18a591a6b")
    default: return appText("agent_collaboration.waiting_reception_f65045221")
    }
  }
}
private struct AgentMember:Decodable,Identifiable {let id,title:String}

// 只调整当前项目已加载的卡片。任务页游标和调度顺序仍以共享服务中的序号为准。
private enum AgentGridCard: Identifiable {
  case job(AgentJob)
  case member(AgentMember)

  var id: String {
    switch self {
    case .job(let job): return "job:" + job.id
    case .member(let member): return "member:" + member.id
    }
  }

  static func ordered(jobs: [AgentJob], members: [AgentMember], selected: String?) -> [Self] {
    let assigned = Set(jobs.map(\.chat))
    var active: [Self] = []
    var focused: [Self] = []
    var history: [Self] = []
    for job in jobs where job.parent.isEmpty {
      if job.state == "running" || job.state == "waiting" || job.state == "cancel_requested" {
        active.append(.job(job))
      } else if let selected, !selected.isEmpty, job.chat == selected || job.forkSource == selected {
        // 分支刚刚被取消或完成时，用户仍需从原会话查看结果。
        focused.append(.job(job))
      } else {
        history.append(.job(job))
      }
    }
    let available = members.compactMap { assigned.contains($0.id) ? nil : Self.member($0) }
    return active + focused + available + history
  }
}

struct AgentJobOrigin: Decodable, Equatable {
  let job, chat, project, task: String
  let generation: Int64

  func matches(_ offer: AgentJob) -> Bool {
    job == offer.id && chat == offer.chat && project == offer.project
  }
}

struct ManualAgentPermissions {
  let origin: AgentJobOrigin
  let worker: Callbacks
  let owner: NativeStoreReference
  let epoch: Int64
  let offeredGeneration, sequence: Int64
  let control: NativeLivePermissions
}

// The callback consumes only the origin of the current approval.
final class AgentApprovalOrigin: @unchecked Sendable {
  private let lock = NSLock()
  private var current: AgentJobOrigin?

  func update(_ raw: String) {
    lock.lock(); defer { lock.unlock() }
    current = try? JSONDecoder().decode(AgentJobOrigin.self, from: Data(raw.utf8))
  }

  func take() -> AgentJobOrigin? {
    lock.lock(); defer { lock.unlock() }
    let origin = current
    current = nil
    return origin
  }
}

@MainActor private final class AgentPermissionPopup: NSPopUpButton {
  let changeMode: (String) -> Bool
  private var mode: String

  init(mode: String, changeMode: @escaping (String) -> Bool) {
    self.mode = mode
    self.changeMode = changeMode
    super.init(frame: .zero, pullsDown: false)
    for (value, title) in permissionModeChoices {
      addItem(withTitle: title)
      lastItem?.representedObject = value
      lastItem?.keyEquivalent = ""
    }
    selectItem(at: permissionModeChoices.firstIndex { $0.0 == mode } ?? 0)
    target = self
    action = #selector(change(_:))
    setAccessibilityIdentifier("agents.approval.permissions.mode")
    setAccessibilityLabel(appText("agent_collaboration.terms_reference_e4ae52417"))
  }

  required init?(coder: NSCoder) { fatalError("init(coder:) is unavailable") }

  @objc private func change(_ sender: NSPopUpButton) {
    guard let value = sender.selectedItem?.representedObject as? String, changeMode(value) else {
      selectItem(at: permissionModeChoices.firstIndex { $0.0 == mode } ?? 0)
      return
    }
    mode = value
  }
}

// One request per worker; the main thread presents sheets in FIFO order.
final class AgentApprovalRequest: @unchecked Sendable {
  let review = dc_current_command_review().map { String(cString: $0) }
  let worker:Callbacks,job:AgentJob,tool:String,arguments:String
  let origin: AgentJobOrigin?
  var sourceChat: String { origin?.chat ?? job.chat }
  var sourceTask: String { origin?.task ?? job.task }
  private let decision: NativeApproval
  init?(worker:Callbacks,job:AgentJob,tool:String,arguments:String,origin:AgentJobOrigin?) {
    guard let decision = NativeApproval() else { return nil }
    self.decision = decision
    self.worker=worker;self.job=job;self.tool=tool;self.arguments=arguments;self.origin=origin
  }
  func finish(_ value:Int32) { decision.finish(value) }
  func wait()->Int32 { decision.wait(worker) }
}
extension WorkspaceStore {
  private func isCurrent(_ target: ManualAgentPermissions) -> Bool {
    guard let current = manualAgentPermissions else { return false }
    return current.origin == target.origin && current.control === target.control &&
      target.epoch == identityEpoch && target.owner === handle && !terminating &&
      !stopping && pendingIdentitySwitch == nil && !target.worker.isCancelled() &&
      agentWorkers[target.origin.job] === target.worker
  }

  func agentPermissionSelection(for job: AgentJob) -> (ManualAgentPermissions, String)? {
    guard let target = manualAgentPermissions, target.origin.matches(job), isCurrent(target),
          job.sequence == target.sequence,
          job.generation == target.offeredGeneration || job.generation == target.origin.generation,
          let mode = dc_live_permissions_get(target.control.raw) else { return nil }
    return (target, String(cString: mode))
  }

  @discardableResult
  func switchAgentPermissions(_ mode: String, for target: ManualAgentPermissions) -> Bool {
    guard isCurrent(target), dc_live_permissions_set(target.control.raw, mode) != 0 else { return false }
    objectWillChange.send()
    return true
  }

  private func agentWorkspace(_ job:AgentJob)->(resource:String,policy:String)? {
    if let project=projects.first(where:{$0.id==job.project}) {return (project.path,project.policy)}
    if job.ordinary == true, job.workspace == "" {
      // Unbound branches share no directory. Serialize only workers for the same chat.
      return ("chat:" + job.chat, "noTools")
    }
    guard job.native == true || job.ordinary == true,let path=job.workspace,path.hasPrefix("/") else{return nil}
    return (path,job.policy ?? "ask")
  }
  // Automatic admissions come from approved messages, settlement reports and
  // published extension followups. The manual queue has its own entry point.
  func startNativePluginJobs() {
    startNativeModelHelpers()
    if nativeAgentEpoch != identityEpoch {nativeAgentEpoch=identityEpoch;nativeAgentReading=false;nativeAgentFailures.removeAll()}
    guard pendingIdentitySwitch == nil,!terminating,!nativeAgentReading,configurationReady,!switchingModel,!configSaving,!checkingConnection,
      !agentQueueRunning,(!busy || !agentWorkers.isEmpty),handle != nil else{return}
    nativeAgentReading=true
    workspaceRequest(["op":"agents.dispatchPending"],as:[AgentJob].self) {result in
      self.nativeAgentReading=false
      guard self.pendingIdentitySwitch == nil,result.ok,let jobs=result.data,!self.agentQueueRunning,self.configurationReady,
        !self.switchingModel,!self.configSaving,!self.checkingConnection,
        !self.busy || !self.agentWorkers.isEmpty else{return}
      for job in jobs where self.agentWorkers[job.id]==nil && !self.nativeAgentFailures.contains(job.id) {
        if self.agentWorkers.count+self.helperWorkers.count >= (self.agentLimits?.concurrency ?? 0) {break}
        guard let workspace=self.agentWorkspace(job),!self.agentWorkerProjects.values.contains(workspace.resource),
          self.profiles.contains(where:{$0.id==job.model}) else{continue}
        self.busy=true;self.stopping=false
        self.launchAgentWorker(job,resource:workspace.resource,policy:workspace.policy)
      }
    }
  }
  func startAgentQueue(project:String) {
    guard !busy,configurationReady,!switchingModel,!configSaving,!checkingConnection else{return}
    agentQueueProject=project;agentQueueRunning=true;busy=true;stopping=false;agentError=""
    refreshAgentQueue()
  }
  func refreshAgentQueue() {
    let token=UUID();agentQueueReadToken=token
    readLocalView(["op":"agents.pending","project":agentQueueProject],as:[AgentJob].self) {result in
      guard self.agentQueueReadToken==token else{return}
      guard result.ok,let jobs=result.data else{self.agentQueueRunning=false;self.agentError=appText("agent_collaboration.accessible_b38d4eb3d");self.fillAgentWorkers([]);return}
      self.fillAgentWorkers(jobs)
    }
  }
  func fillAgentWorkers(_ pending:[AgentJob]) {
    if agentQueueRunning && !hasChatRuns {
      for job in pending where job.state=="queued" && (agentQueueProject.isEmpty || job.project==agentQueueProject) && agentWorkers[job.id]==nil {
        if agentWorkers.count+helperWorkers.count >= (agentLimits?.concurrency ?? 0) {break}
        guard let workspace=agentWorkspace(job) else{continue}
        if agentWorkerProjects.values.contains(workspace.resource) {continue}
        launchAgentWorker(job,resource:workspace.resource,policy:workspace.policy)
      }
    }
    if agentWorkers.isEmpty {
      agentQueueRunning=false;busy = hasChatRuns || !helperWorkers.isEmpty;if !busy {stopping=false}
      reload();loadMessages();prepareIndex();reloadGrants();reloadReceipts()
    }
  }
  private func launchAgentWorker(_ job:AgentJob,resource:String,policy:String,explicit:Bool=false) {
    guard let owner=handle,let profile=profiles.first(where:{$0.id==job.model}) else {
      agentQueueRunning=false;agentError=appText("agent_collaboration.task_model_35e253670");return
    }
    let box=Callbacks(),epoch=identityEpoch,revision=configRevision
    let approvalOrigin = AgentApprovalOrigin()
    let control = explicit && job.ordinary != true && job.native != true &&
      !job.project.isEmpty ? NativeLivePermissions() : nil
    let contextPolicy=contextPreferences,knowledgePolicy=knowledgePreferences
    let credentialDirectory=directory
    agentWorkers[job.id]=box;agentWorkerProjects[job.id]=resource;agentRunningIDs.insert(job.id)
    box.event = {name,text in
      if name=="agent.approval" {approvalOrigin.update(text);return}
      if name == "permissions.live" {
        guard let control,
              let origin = try? JSONDecoder().decode(AgentJobOrigin.self, from: Data(text.utf8)),
              origin.matches(job), origin.generation > job.generation else { return }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch, self.handle === owner,
                self.agentWorkers[job.id] === box else { return }
          if dc_live_permissions_get(control.raw) != nil {
            self.manualAgentPermissions = ManualAgentPermissions(
              origin: origin, worker: box, owner: owner, epoch: epoch,
              offeredGeneration: job.generation, sequence: job.sequence, control: control)
          } else if self.manualAgentPermissions?.control === control {
            self.manualAgentPermissions = nil
          }
        }
        return
      }
      if name == "agent.children" || name == "agent.children.states" {
        guard let summary = childAgentSummary(text) else { return }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch, self.agentWorkers[job.id] === box else { return }
          self.workerChildren[job.chat] = summary
          if name == "agent.children.states", self.route == "agents" { self.reloadAgentJobs() }
        }
        return
      }
      if name == "agent.workflow.progress" {
        guard let label = agentActivityLabel(for: name, payload: text) else { return }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch, self.agentWorkers[job.id] === box else { return }
          self.agentWorkflowActivity[job.chat] = label
        }
      }
      if ["model.request","delta","chat.commit"].contains(name) {
        DispatchQueue.main.async {
          guard self.identityEpoch==epoch,self.agentWorkers[job.id] === box else{return}
          if name=="model.request" {
            let firstRequest = self.agentLiveText[job.id] == nil
            self.agentLiveText[job.id]=""
            self.agentLiveTruncated.remove(job.id)
            if firstRequest { self.reloadAgentJobs() }
          }
          else if name=="delta",!self.agentLiveTruncated.contains(job.id) {
            let current=self.agentLiveText[job.id] ?? ""
            if current.utf8.count+text.utf8.count<=131072 {self.agentLiveText[job.id]=current+text}
            else {self.agentLiveTruncated.insert(job.id)}
          }
          else if let data=text.data(using:.utf8),let commit=try? JSONDecoder().decode(ChatCommit.self,from:data),commit.chat==job.chat {
            self.agentSourceRevision[job.id,default:0]+=1
            if commit.settlesModel {self.agentLiveText[job.id]=""}
          }
        }
      }
      if ["chat.commit","agent.child.progress","tool.start","tool.result"].contains(name) {
        DispatchQueue.main.async {
          guard self.identityEpoch==epoch else{return}
          if Date().timeIntervalSince(self.agentProgressReadAt)>0.3 {self.agentProgressReadAt=Date();self.reloadAgentJobs()}
        }
      }
    }
    box.approve = {tool,args in
      guard let request=AgentApprovalRequest(worker:box,job:job,tool:tool,arguments:args,origin:approvalOrigin.take()) else { return 0 }
      DispatchQueue.main.async {
        guard self.agentWorkers[job.id] === box, !box.isCancelled() else { request.finish(0); return }
        self.agentApprovalRequests.append(request)
        self.presentAgentApproval()
      }
      return request.wait()
    }
    let ptcOnly = generalPreferences.projectPTCOnly && !job.project.isEmpty && policy != "noTools"
    queue.async {
      let mapped=self.coreModelSettings(owner,id:profile.id,revision:revision)
      guard var settings=mapped.data,let rawWorker=dc_open_agent_worker(owner.raw) else {
        DispatchQueue.main.async {self.finishAgentWorker(job,worker:box,status:"failed",detail:appText("agent_collaboration.could_create_stand_alone_4577991e5"))};return
      }
      let worker=NativeStoreReference(raw:rawWorker)
      guard let cancellation = box.grantCancellation.raw,
            dc_set_grant_cancellation(worker.raw, cancellation) != 0 else {
        DispatchQueue.main.async { self.finishAgentWorker(job,worker:box,status:"failed",detail:appText("agent_collaboration.unable_create_cancellation_con_3eb78dce9")) }
        return
      }
      // 服务线程只唤醒匹配的执行根，解除绑定后才释放回调。
      let ownerRoot = dc_owner_root_attach(worker.raw, { context in
        guard let context else { return }
        Unmanaged<Callbacks>.fromOpaque(context).takeUnretainedValue().cancel()
      }, Unmanaged.passUnretained(box).toOpaque())
      defer { withExtendedLifetime((box, worker)) { dc_owner_root_detach(ownerRoot) } }
      settings["stream"]=true;settings["show_reasoning"]=true;settings["desktop_tools"]=policy
      if ptcOnly { settings["desktop_ptc_only"] = true }
      // A scheduled task has no interactive file selection for this turn.
      settings["desktop_project_context"] = [[String: String]]()
      if knowledgePolicy.memory || knowledgePolicy.rag {settings["desktop_knowledge"]=["memory":knowledgePolicy.memory,"rag":knowledgePolicy.rag]}
      let budget = profile.contextRange
      if budget != nil || profile.knownInputLimit != nil || (contextPolicy.automatic && !profile.hasKnownContextWindow) {
        if profile.maxOutput > 0, let budget { settings["max_tokens"] = Int(budget.output) }
        settings["desktop_context"]=contextPolicy.request(for:profile, budget:budget)
      } else if !contextPolicy.automatic {
        settings["desktop_context_recovery"] = false
      }
      let raw=String(data:(try? JSONSerialization.data(withJSONObject:settings)) ?? Data(),encoding:.utf8) ?? "{}"
      DispatchQueue.global(qos:.userInitiated).async {
        let secret: String
        switch modelCredential(profile,directory:credentialDirectory,allowInteraction:false) {
        case .success(let value): secret = value
        case .failure(let error):
          DispatchQueue.main.async {self.finishAgentWorker(job,worker:box,status:"failed",detail:error.localizedDescription)};return
        }
        var hooks=dc_hooks(user:Unmanaged.passUnretained(box).toOpaque(),event:{ctx,name,data in
          guard let ctx,let name,let data else{return};Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().event(String(cString:name),String(cString:data))
        },approve:{ctx,name,args in
          guard let ctx,let name,let args else{return 0};let owner=Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue();return owner.isCancelled() ? 0:owner.approve(String(cString:name),String(cString:args))
        },cancelled:{ctx in guard let ctx else{return 1};return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() ? 1:0})
        var status="failed",detail=appText("agent_collaboration.mission_did_return_e491f0542")
        if let reply=withAgentModelVault({ vault in
          withLocalEmbeddingVault(directory: credentialDirectory) { embeddingVault in
            if let control {
              return dc_agent_execute_manual_with_live_permissions(worker.raw, job.id, job.chat, job.project,
                job.sequence, job.generation, raw, secret, &hooks, &vault, &embeddingVault, control.raw)
            }
            return dc_agent_execute_with_knowledge(worker.raw,job.id,raw,secret,&hooks,&vault,&embeddingVault)
          }
        }) {
          defer{dc_free(reply)}
          if let value=try? JSONDecoder().decode([String:String].self,from:Data(String(cString:reply).utf8)) {status=value["status"] ?? "failed";detail=value["text"] ?? "";if value["error"] == "account_token_expired" {rejectDeepSeekCredential(profile,directory:credentialDirectory,secret:secret)}}
        }
        let outcome=status,message=detail
        DispatchQueue.main.async {self.finishAgentWorker(job,worker:box,status:outcome,detail:message)}
      }
    }
  }
  private func finishAgentWorker(_ job:AgentJob,worker:Callbacks,status:String,detail:String) {
    // 同步执行已返回。按执行器收回闭包和排队审批，不能等另一个任务的面板关闭。
    worker.approve = { _, _ in 0 }
    worker.event = { _, _ in }
    agentApprovalRequests.removeAll { request in
      guard request.worker === worker else { return false }
      request.finish(0)
      return true
    }
    if let approval = agentActiveApproval, approval.request.worker === worker, worker.isCancelled() {
      approval.cancel()
    }
    if let target = manualAgentPermissions, target.worker === worker {
      manualAgentPermissions = nil
    }
    guard agentWorkers[job.id] === worker else { return }
    workerChildren.removeValue(forKey: job.chat)
    if agentWorkflowActivity.removeValue(forKey: job.chat) != nil,
       let notice = workflowStopNotice(
         requested: worker.isCancelled(), status: status, detail: detail
       ) {
      publishWorkflowStop(notice, chat: job.chat)
    }
    agentLiveTruncated.remove(job.id);agentLiveText.removeValue(forKey:job.id);agentSourceRevision[job.id,default:0]+=1
    agentWorkers.removeValue(forKey:job.id);agentWorkerProjects.removeValue(forKey:job.id);agentRunningIDs.remove(job.id)
    if status == "unknown" { pendingIdentitySwitch = nil }
    if status != "completed" {
      if job.native == true { nativeAgentFailures.insert(job.id) }
      agentQueueRunning = false
      agentError = job.stopMessage(status: status, detail: detail)
    }
    // Refresh before admission: completed jobs must not be scheduled twice.
    if agentWorkers.isEmpty && helperWorkers.isEmpty && !agentQueueRunning {busy=false;stopping=false;reload();loadMessages();prepareIndex();reloadGrants();reloadReceipts()}
    reloadAgentJobs()
    if status == "completed" {startNativePluginJobs()}
  }
  private func agentApprovalArguments(_ request: AgentApprovalRequest, width: CGFloat) -> NSView {
    ApprovalArgumentsView(tool: request.tool, arguments: request.arguments, width: width, review: request.review)
  }

  private func presentAgentApproval() {
    guard !agentApprovalPresenting else{return}
    while !agentApprovalRequests.isEmpty {
      let request=agentApprovalRequests.removeFirst()
      guard agentWorkers[request.job.id] === request.worker, !request.worker.isCancelled() else {
        request.finish(0)
        continue
      }
      guard let window=NSApp.keyWindow ?? NSApp.mainWindow ?? NSApp.windows.first(where:{$0.isVisible && $0.canBecomeMain}) else{request.finish(0);continue}
      agentApprovalPresenting=true
      let title = appText("agent_collaboration.allow_collaborative_missions_c_dba27b322")
      let description = appText("agent_collaboration.task_source_chat_tool_permission_b7b844d3e", "\(request.sourceTask)", "\(request.sourceChat)", "\(request.tool)")
      let complete: (NSApplication.ModalResponse) -> Void = { response in
        request.finish(response == .alertFirstButtonReturn ? 1 : 0)
        self.agentActiveApproval = nil
        self.agentApprovalPresenting = false
        self.presentAgentApproval()
      }
      if let target = manualAgentPermissions, request.origin == target.origin,
         request.worker === target.worker, isCurrent(target),
         let current = dc_live_permissions_get(target.control.raw) {
        let panel = ToolApprovalPanel()
        panel.messageText = title
        panel.informativeText = description
        let scroll = agentApprovalArguments(request, width: 520)
        let accessory = NSStackView(views: [scroll])
        accessory.orientation = .vertical
        accessory.alignment = .leading
        accessory.spacing = 8
        scroll.widthAnchor.constraint(equalToConstant: 520).isActive = true
        scroll.heightAnchor.constraint(equalToConstant: 220).isActive = true
        accessory.addArrangedSubview(NSTextField(labelWithString: appText("agent_collaboration.approval_policy_rest_task_call_b70e23391")))
        let popup = AgentPermissionPopup(mode: String(cString: current)) { [weak self, weak request] mode in
          guard let self, let request, self.agentActiveApproval?.request === request else { return false }
          return self.switchAgentPermissions(mode, for: target)
        }
        accessory.addArrangedSubview(popup)
        panel.accessoryView = accessory
        panel.addButton(withTitle: appText("common.allow_once"))
        panel.addButton(withTitle: appText("common.deny"))
        panel.buttons[0].setAccessibilityIdentifier("agents.approval.allow")
        panel.buttons[1].setAccessibilityIdentifier("agents.approval.deny")
        agentActiveApproval = (request, panel.window, panel.cancel)
        panel.present(for: window, completion: complete)
      } else {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = description
        alert.accessoryView = agentApprovalArguments(request, width: 600)
        alert.addButton(withTitle: appText("common.allow_once"))
        alert.addButton(withTitle: appText("common.deny"))
        alert.buttons[0].keyEquivalent = ""
        alert.window.defaultButtonCell = nil
        agentActiveApproval = (request, alert.window, {
          alert.window.sheetParent?.endSheet(alert.window, returnCode: .alertSecondButtonReturn)
        })
        alert.beginSheetModal(for: window, completionHandler: complete)
      }
      return
    }
  }
}

struct AgentTaskMonitor:View {
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let job:AgentJob
  @State private var tab="chat"
  @State private var sourceSequence:Int?
  @State private var messages:[Message]=[]
  @State private var error=""
  @State private var alive=false
  @State private var loading=false
  private let tick=Timer.publish(every:1,on:.main,in:.common).autoconnect()
  var body:some View {
    VStack(alignment:.leading,spacing:16) {
      HStack {
        Text(appText("agent_collaboration.task_details_56b390970")).font(.title2.bold())
        Spacer()
        Text(store.agentJobs.first { $0.id == job.id }?.statusLabel ?? job.statusLabel)
          .foregroundStyle(.secondary)
        if let (target, mode) = store.agentPermissionSelection(for: job) {
          Menu {
            ForEach(permissionModeChoices, id: \.0) { value, title in
              Button {
                store.switchAgentPermissions(value, for: target)
              } label: {
                if value == mode { Label(title, systemImage: "checkmark") } else { Text(title) }
              }.accessibilityIdentifier("agents.permissions.mode.\(job.id).\(value)")
            }
            if mode != "request", let host = store.inboundMCP {
              Button(appText("agent_collaboration.copy_task_narrow_permission_0d6085806")) {
                host.copyNarrowCommand(chat: target.origin.chat, task: job.id, control: target.control) {
                  $0.agentPermissionSelection(for: job)?.0.control
                }
              }
            }
            Text(appText("agent_collaboration.only_affect_acb114581"))
          } label: {
            Text(permissionModeChoices.first { $0.0 == mode }?.1 ?? mode)
          }
          .accessibilityIdentifier("agents.permissions.mode."+job.id)
        }
        SheetDismissButton(appText("common.close"), dismiss: dismiss)
      }
      Text(job.task).textSelection(.enabled)
      Picker(appText("agent_collaboration.task_view_22e0b9507"),selection:$tab) {Text(appText("common.chat")).tag("chat");Text(appText("agent_collaboration.tool_recording_b2c89324c")).tag("tools");Text(appText("settings.activity")).tag("trace")}.pickerStyle(.segmented)
      if tab=="tools" {ToolRecordsView(initialChat:job.chat,onChat:{sequence in sourceSequence=sequence;tab="chat"},onTrace:{run,call in store.trajectoryRunFocus=run;store.trajectoryCallFocus=call;tab="trace"})}
      else if tab=="trace" {TrajectoryView(initialChat:job.chat,embedded:true)}
      else {
        ScrollViewReader { proxy in
        ScrollView {
          LazyVStack(alignment:.leading,spacing:18) {
            ForEach(messages.filter{["user","assistant"].contains($0.role) && !$0.content.isEmpty}) {message in
              VStack(alignment:.leading,spacing:8) {
                Text(message.role=="user" ? appText("agent_collaboration.text_a0c771666"):"Dunlin Copilot").font(.caption).foregroundStyle(.secondary)
                if message.role=="assistant" {ChatHTMLContent(source:message.content)}else{Text(message.content).textSelection(.enabled)}
              }.padding(16).frame(maxWidth:.infinity,alignment:.leading).background(Color.primary.opacity(0.035),in:RoundedRectangle(cornerRadius:12)).id(message.sequence)
            }
            if let live=store.agentLiveText[job.id],!live.isEmpty {VStack(alignment:.leading,spacing:8){ChatHTMLContent(source:live,allowsAnimation:false);Text(store.agentLiveTruncated.contains(job.id) ? appText("agent_collaboration.preview_reached_919beb56a"):appText("agent_collaboration.generating_complete_response_k_8a17a283e")).font(.caption).foregroundStyle(.secondary)}.padding(16)}
            if let summary = store.workerChildren[job.chat] { Text(summary).font(.caption.monospacedDigit()) }
            if let label = store.agentWorkflowActivity[job.chat] {
              Text(label).font(.caption).foregroundStyle(.secondary)
            }
            if !error.isEmpty {Text(error).foregroundStyle(.orange)}
          }
        }.onAppear { if let sourceSequence { proxy.scrollTo(sourceSequence,anchor:.center) } }
        }
      }
    }.padding(24).frame(width:960,height:700)
      .onAppear{alive=true;reload()}.onDisappear{alive=false}
      .onReceive(tick){_ in if store.busy && tab=="chat" {reload()}}
      .onChange(of:store.agentSourceRevision[job.id]){_,_ in reload()}
  }
  private func reload() {
    guard alive,!loading else{return};loading=true
    store.readLocalView(["op":"chat.messages","chat":job.chat],as:[Message].self) {result in
      guard alive else{return};loading=false
      if result.ok,let rows=result.data {messages=rows;error=""}else{error=appText("agent_collaboration.record_mission_70f42cac5")}
    }
  }
}
