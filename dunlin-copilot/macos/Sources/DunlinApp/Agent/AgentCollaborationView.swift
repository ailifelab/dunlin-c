import SwiftUI
import Combine
import AppKit
import CDesktop

struct AgentJob: Decodable, Identifiable {
  let id, project, chat, parent, model, state, task, outcome: String
  let generation, sequence: Int64
  let workspace, policy:String?
  let native:Bool?
  let forkSource:String?
  let forkThrough:Int64?
  let reportPending:Bool?
  let interruptPending:Bool?
  let ordinary:Bool?
  let hasChildren:Bool?
  var canInterrupt: Bool { generation>0 && interruptPending != true && ["running","waiting"].contains(state) }
  var canContinue: Bool { state == "succeeded" && native != true && (ordinary == true || !project.isEmpty) }
  var statusLabel: String {
    if interruptPending == true { return "正在中断此轮" }
    let pending = reportPending == true ? " · 回报待送达" : ""
    switch state {
    case "queued": return "等待执行"
    case "running": return "正在执行"
    case "waiting": return "等待协作"
    case "cancel_requested": return "正在停止"
    case "succeeded": return "已完成" + pending
    case "cancelled": return "已取消" + pending
    case "interrupted": return "执行中断 · 请核对记录"
    default: return (outcome == "unknown" ? "结果待核对" : "未完成") + pending
    }
  }
}
extension WorkspaceStore {
  func reloadAgentJobs(startNext: Bool = false,before:Int64 = 0) {
    let token = UUID();agentRequestID = token
    readLocalView(["op":"agents.list","before":before], as:[AgentJob].self) { result in
      guard self.agentRequestID == token else {return}
      guard result.ok, let rows=result.data else {
        self.agentError=result.error ?? "无法读取协作任务"; self.agentQueueRunning=false; return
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
      agentError="当前无法创建协作任务，请确认本地配置和运行状态后重试。"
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
            self.agentError=registry.ok ? "模型配置已更新，请核对所选模型后重试。" : "无法刷新模型配置，请稍后重试。"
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
            "来源聊天没有正在等待模型回复的回合。" : result.error ?? "无法创建协作任务"
          completion(false)
        }
      }
  }
  func runAgent(_ job:AgentJob, explicit: Bool = false) {
    guard !busy, job.state=="queued", profiles.contains(where:{$0.id==job.model}) else {
      agentQueueRunning=false; agentError="任务模型不可用，或当前仍有执行中的任务。"; return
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
      else { self.agentError=result.error ?? "无法继续协作任务" }
    }
  }
  func cancelAgent(_ job:AgentJob) {
    if let worker=agentWorkers[job.id] {worker.cancel();return}
    if activeAgentID==job.id { stop(); return }
    guard !busy else { return }
    workspaceRequest(["op":"agents.cancel","id":job.id],as:[AgentJob].self) { result in
      if result.ok, let rows=result.data { self.agentJobs=rows }
      else { self.agentError=result.error ?? "取消任务失败" }
    }
  }
  func interruptAgent(_ job:AgentJob) {
    guard job.canInterrupt else{return}
    struct Receipt: Decodable { let accepted:Bool }
    workspaceRequest(["op":"agents.interruptRun","id":job.id,"project":job.project,"generation":job.generation],
                     as:Receipt.self,mailbox:true) { result in
      if !result.ok || result.data?.accepted != true {
        self.agentError = result.error == "agent_interrupt_stale" ? "任务已变化，请查看当前状态。" : "中断请求未提交。"
      }
      self.reloadAgentJobs()
    }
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
      Button("从此任务分支") {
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
      else {deliveryStatus=result.error ?? "无法读取协作成员"}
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
      } else {deliveryStatus=result.error ?? "无法读取协作消息"}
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
        deliveryStatus=replacement==nil ? "已取消协作消息。" : "已更新待接收消息。"
      } else if result.error=="agent_message_changed" {
        deliveryStatus="消息已变化或已被接收，请查看刷新后的状态。"
      } else {
        deliveryStatus="无法更新协作消息。"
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
            Text("Agent 协作").font(.title.weight(.semibold))
            if !project.isEmpty {
              Text("\(participants.count) 段聊天协作中 · 共享任务与明确发送的消息").foregroundStyle(.secondary)
            }
          }
          Spacer()
          Button("邀请项目内聊天"){inviting=true}.disabled(store.busy || project.isEmpty)
          if !project.isEmpty {
            Button("任务树"){showingTree=true}
            Button("项目进度"){showingProgress=true}.accessibilityIdentifier("agents.projectProgress")
          }
          Button("刷新"){store.reloadAgentJobs();reloadMessages();reloadMembers()}
          Button(liveSource != nil ? "从运行中聊天分支" : project.isEmpty ? "从聊天分支" : "添加任务"){
            followupChat=liveSource?.id ?? "";showTaskForm(model:model,liveFork:liveSource != nil)
          }.disabled((store.busy && liveSource==nil) || (project.isEmpty && sources.isEmpty))
          if store.busy { Button("停止当前任务",role:.destructive){store.stop()} }
          else if !project.isEmpty { Button("运行队列"){store.startAgentQueue(project:project)}
            .buttonStyle(.borderedProminent).disabled(!rows.contains{$0.state=="queued"}) }
        }
        HStack {
          Picker("项目",selection:$project) {
            Text("普通聊天").tag("")
            ForEach(store.projects){Text($0.name).tag($0.id)}
          }
          Picker("模型",selection:$model) {
            Text("选择模型").tag("")
            ForEach(store.profiles){Text($0.name).tag($0.id)}
          }
        }.disabled(store.busy)
        if !project.isEmpty {
          Text("最多同时运行 2 个任务；同一工作目录的写入任务依次执行，工具操作逐次授权。").font(.caption).foregroundStyle(.secondary)
        }
        if !store.agentError.isEmpty { Text(store.agentError).foregroundStyle(.red).textSelection(.enabled) }
        if rows.isEmpty && members.isEmpty {
          ContentUnavailableView("还没有协作任务",systemImage:"person.3",
            description:Text(project.isEmpty ? "从已完成一轮对话的聊天创建分支。" : "选择模型并添加第一项任务。"))
        }
        LazyVGrid(columns:[GridItem(.adaptive(minimum:360),spacing:24)],spacing:24) {
        ForEach(members.filter{member in !rows.contains{$0.chat==member.id}}) { member in
          GroupBox {
            VStack(alignment:.leading,spacing:12) {
              Text(member.title).font(.headline)
              Text("协作会话 · 只共享主动发送的消息").foregroundStyle(.secondary)
              HStack {
                Button("查看聊天"){_ = store.openChat(member.id)}.disabled(store.busy)
                Button("安排任务"){followupChat=member.id;task="";showTaskForm(model:model)}.disabled(store.busy)
              }
            }.padding(20).frame(maxWidth:.infinity,alignment:.leading)
          }
        }
        ForEach(rows.filter{$0.parent.isEmpty}) { job in
          GroupBox {
            VStack(alignment:.leading,spacing:10) {
              HStack {
                Label(job.statusLabel,systemImage:job.state=="succeeded" ? "checkmark.circle":"person.crop.circle")
                Spacer()
                Text(store.profiles.first{$0.id==job.model}?.name ?? "模型不可用").foregroundStyle(.secondary)
              }
              Text(job.task).textSelection(.enabled).frame(maxWidth:.infinity,alignment:.leading)
              if let source=job.forkSource,!source.isEmpty {
                Text("分支来源 · \(store.chats.first{$0.id==source}?.title ?? source)").font(.caption).foregroundStyle(.secondary)
              }
              if job.ordinary != true {
                HStack {
                  closedForkButton(job)
                  if ["queued","running","waiting"].contains(job.state) {
                    Button("添加子任务"){followupChat="";task="";showTaskForm(model:job.model,parent:job.id)}.disabled(store.busy)
                  }
                }.fixedSize(horizontal:false,vertical:true)
              }
              if job.canContinue {
                Button("继续任务") { continuingTask=job }
                  .disabled(store.busy || store.agentLoading)
                  .accessibilityIdentifier("agents.continue."+job.id)
              }
              HStack {
                Button("查看聊天与记录"){if store.busy {inspecting=job}else{_ = store.openChat(job.chat)}}
                  .accessibilityIdentifier("agents.inspect."+job.id)
                Spacer(minLength:8)
                if job.state=="queued" {
                  Button("执行"){store.runAgent(job, explicit: true)}.disabled(store.busy)
                    .accessibilityIdentifier("agents.run."+job.id)
                }
                if job.canInterrupt {
                  Button("中断此轮"){store.interruptAgent(job)}.accessibilityIdentifier("agents.interrupt."+job.id)
                }
                if ["queued","running","waiting","cancel_requested"].contains(job.state) {
                  Button("取消",role:.destructive){store.cancelAgent(job)}.disabled(store.busy && store.activeAgentID != job.id && !store.agentRunningIDs.contains(job.id))
                }
              }
            }.padding(12)
          }
        }
        }
        if store.agentHasOlderJobs,let cursor=store.agentJobs.last?.sequence {Button("加载更早的任务") {store.reloadAgentJobs(before:cursor)}}
        if !project.isEmpty {
        Text("子 Agent").font(.title2.weight(.semibold))
        if rows.allSatisfy({$0.parent.isEmpty}) { Text("尚未创建子任务").foregroundStyle(.secondary) }
        ForEach(rows.filter{!$0.parent.isEmpty}) { job in
          HStack(spacing:20) {
            VStack(alignment:.leading,spacing:6) {
              Text(job.task).font(.body.weight(.medium)).lineLimit(2)
              Text("父任务 · \(job.parent.prefix(8))").font(.caption).foregroundStyle(.secondary)
              if let source=job.forkSource,!source.isEmpty {
                Text("分支来源 · \(store.chats.first{$0.id==source}?.title ?? source)").font(.caption).foregroundStyle(.secondary)
              }
            }
            Spacer()
            Text(job.statusLabel).font(.caption).padding(.horizontal,12).padding(.vertical,6).background(Color.accentColor.opacity(0.1),in:Capsule())
            closedForkButton(job)
            Button("查看消息"){if store.busy {inspecting=job}else{_ = store.openChat(job.chat)}}
              .accessibilityIdentifier("agents.inspect."+job.id)
            if job.state=="queued" { Button("执行"){store.runAgent(job, explicit: true)}.disabled(store.busy) }
            if job.canInterrupt {
              Button("中断此轮"){store.interruptAgent(job)}.accessibilityIdentifier("agents.interrupt."+job.id)
            }
            if ["queued","running","waiting"].contains(job.state) { Button("取消",role:.destructive){store.cancelAgent(job)}.disabled(store.busy && store.activeAgentID != job.id && !store.agentRunningIDs.contains(job.id)) }
          }.padding(20).background(Color.secondary.opacity(0.05),in:RoundedRectangle(cornerRadius:9))
        }
        GroupBox("来自协作会话") {
          VStack(alignment:.leading,spacing:12) {
            ForEach(sharedMessages) { item in
              VStack(alignment:.leading,spacing:6) {
                HStack {
                  Text(store.chats.first{$0.id==item.sender}?.title ?? item.sender).fontWeight(.medium)
                  Image(systemName:"arrow.right")
                  Text(store.chats.first{$0.id==item.receiver}?.title ?? item.receiver)
                  Spacer()
                  Text(item.statusLabel).foregroundStyle(.secondary)
                  Text(item.target=="next-turn" ? "下一回合" : "下一安全步骤").foregroundStyle(.secondary)
                  if item.state=="pending" {
                    Button("编辑") {revisedMessage=item.text;editingMessage=item}
                    Button("取消投递",role:.destructive) {controlMessage(item,replacement:nil)}
                  }
                }.font(.caption)
                Text(item.text).textSelection(.enabled)
              }.frame(maxWidth:.infinity,alignment:.leading).padding(.vertical,8)
              Divider()
            }
            if let cursor=olderMessageCursor {
              Button("更早的协作消息"){reloadMessages(before:cursor)}
                .disabled(messageRequestID != nil)
            }
            HStack {
              Picker("来自",selection:$sender){Text("选择任务").tag("");ForEach(participants){Text($0.title).tag($0.id)}}
              Picker("发送给",selection:$receiver){Text("选择任务").tag("");ForEach(participants){Text($0.title).tag($0.id)}}
            }
            Picker("投递时机",selection:$mailTarget) {
              Text("下一安全步骤").tag("next-step")
              Text("下一回合").tag("next-turn")
            }
            TextField("协作消息",text:$message).textFieldStyle(.roundedBorder)
            HStack {
              Text(deliveryStatus).font(.caption).foregroundStyle(.secondary)
              Spacer()
              Button("发送协作消息") {
                let requested=project,sent=message
                mailSending=true
                store.workspaceRequest(["op":"agents.send","project":requested,"sender":sender,"receiver":receiver,"id":UUID().uuidString,"text":sent,"target":mailTarget],as:AgentMessageReceipt.self,mailbox:true){r in
                  mailSending=false
                  guard project==requested else{return}
                  deliveryStatus=r.ok ? "已放入收件箱。" : r.error ?? "发送失败"
                  if r.ok { if message==sent {message=""};reloadMessages() }
                }
              }.disabled(mailSending || project.isEmpty || sender.isEmpty || receiver.isEmpty || sender==receiver || message.isEmpty)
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
        HStack {Text(project.isEmpty ? "从普通聊天分支" : form.parent.isEmpty ? "安排任务" : "添加子 Agent").font(.title2.bold());Spacer();Button("取消"){taskForm=nil}}
        Picker("模型",selection:$taskModel){Text("选择模型").tag("");ForEach(store.profiles){Text($0.name).tag($0.id)}}
        if liveFork || fixedFork {
          LabeledContent("来源聊天", value:sources.first{$0.id==source}?.title ?? source)
        } else {
          Picker("来源聊天",selection:$followupChat) {
            Text(project.isEmpty ? "选择已完成一轮对话的聊天" : "新聊天").tag("")
            ForEach(sources) {Text($0.title).tag($0.id)}
          }
        }
        if !fixedFork && !project.isEmpty && !source.isEmpty {Toggle("将闭合历史分支到独立聊天",isOn:$forkHistory)}
        GroupBox(project.isEmpty || fixedFork ? "分支任务" : source.isEmpty ? "新任务" : "继续任务") {
          VStack(alignment:.leading,spacing:12) {
            TextEditor(text:$task).font(.body).frame(minHeight:80,maxHeight:120)
              .accessibilityIdentifier("agents.task")
            HStack {
              Text(liveFork ? "分支只使用此前完成的回合，添加后等待执行。" : project.isEmpty ? "分支可使用已提交的对话，执行时关闭工具。" : "每个任务拥有独立聊天；文件和命令仍逐次请求授权。").font(.caption).foregroundStyle(.secondary)
              Spacer()
              if !fixedFork && !project.isEmpty && !source.isEmpty { Button("改为新任务"){followupChat=""} }
              Button("添加任务") {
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
        Text("邀请项目内聊天").font(.title2.bold())
        Text("加入后可主动发送协作消息，其他聊天不会自动读取完整历史。").foregroundStyle(.secondary)
        if !deliveryStatus.isEmpty {Text(deliveryStatus).foregroundStyle(.secondary)}
        Picker("聊天",selection:$invitedChat) {
          Text("选择聊天").tag("")
          ForEach(store.chats.filter{$0.project==project && !$0.archived}) {Text($0.title).tag($0.id)}
        }
        HStack {Spacer();Button("取消"){inviting=false};Button("加入协作") {
          store.workspaceRequest(["op":"agents.join","project":project,"chat":invitedChat],as:[String:String].self) { result in
            if result.ok {inviting=false;reloadMembers()}
            else {deliveryStatus=result.error ?? "加入协作失败"}
          }
        }.disabled(invitedChat.isEmpty || store.busy)}
      }.padding(24).frame(width:520)
    }.sheet(item:$editingMessage) {item in
      VStack(alignment:.leading,spacing:16) {
        Text("编辑待接收消息").font(.title2.bold())
        TextEditor(text:$revisedMessage).frame(minHeight:120).accessibilityLabel("协作消息")
        HStack {
          Spacer()
          Button("返回") {editingMessage=nil}
          Button("保存") {controlMessage(item,replacement:revisedMessage);editingMessage=nil}
            .disabled(revisedMessage.isEmpty || revisedMessage.utf8.count>16_384)
        }
      }.padding(24).frame(width:500)
    }.sheet(isPresented:$showingTree) {AgentProjectTree(project:project)}
    .sheet(isPresented:$showingProgress) {ProjectAgentProgressSheet(project:project)}
    .sheet(item:$inspecting) {job in AgentTaskMonitor(job:job)}.onAppear{
      store.reloadAgentJobs()
      if store.busy {project=store.selectedChat?.project ?? ""}
      else if project.isEmpty {project=store.selectedProject ?? ""}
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
      Text("继续任务").font(.title2.bold())
      Text(store.chats.first{$0.id==job.chat}?.title ?? job.chat)
      Text(job.ordinary == true ? "沿用原聊天和模型，关闭工具。" : "沿用原聊天和模型，工具按当前项目权限执行。")
        .font(.caption).foregroundStyle(.secondary)
      TextEditor(text:$task).frame(minHeight:80,maxHeight:140)
        .accessibilityLabel("续办内容")
      HStack {
        Spacer()
        SheetDismissButton("取消", dismiss: dismiss)
        Button("添加任务") {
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
        Text(store.projects.first{$0.id==project}?.name ?? "任务树").font(.title2.bold())
        Spacer()
        Button("刷新"){revision=UUID()}
        SheetDismissButton("关闭", dismiss: dismiss)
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
      guard result.ok,let page=result.data else{issue="无法读取这一层任务。";return}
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
            .buttonStyle(.borderless).accessibilityLabel(expanded.contains(row.id) ? "收起子任务" : "展开子任务")
            .accessibilityIdentifier("agents.tree.expand."+row.id)
          } else {
            Color.clear.frame(width:12,height:1).accessibilityHidden(true)
          }
          VStack(alignment:.leading,spacing:4) {
            Text(job.task).lineLimit(2)
            if let source=job.forkSource,!source.isEmpty {
              Button("分支来源 · \(store.chats.first{$0.id==source}?.title ?? source)") {
                if store.openChat(source){dismiss()}
              }.font(.caption).buttonStyle(.link).disabled(store.busy)
            }
          }
          Spacer(minLength:8)
          Text(job.statusLabel).foregroundStyle(.secondary)
          Button("查看"){inspect(job)}
          if job.state=="queued" {
            Button("执行"){store.runAgent(job, explicit: true)}.disabled(store.busy)
              .accessibilityIdentifier("agents.tree.run."+job.id)
          }
          if job.canContinue {
            Button("继续任务"){continueJob(job)}
              .disabled(store.busy || store.agentLoading)
              .accessibilityIdentifier("agents.tree.continue."+job.id)
          }
          if job.canInterrupt {Button("中断此轮"){store.interruptAgent(job)}}
          if ["queued","running","waiting"].contains(job.state) {
            Button("取消",role:.destructive){store.cancelAgent(job)}
              .disabled(store.busy && store.activeAgentID != job.id && !store.agentRunningIDs.contains(job.id))
          }
        }
        if expanded.contains(row.id) {
          AgentTreeLevel(project:project,parent:row.id,queuedContinuation:queuedContinuation,
            inspect:inspect,continueJob:continueJob).padding(.leading,18)
        }
      }
      if loading {ProgressView().controlSize(.small)}
      if !issue.isEmpty {Text(issue).foregroundStyle(.red);Button("重试"){read(before:before ?? 0)}}
      if let before,!loading,issue.isEmpty {Button("加载更多任务"){read(before:before)}}
      if loaded && rows.isEmpty {Text("这一层没有任务。").foregroundStyle(.secondary)}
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
    case "claimed": return "正在接收"
    case "consumed": return "已加入原始聊天"
    case "discarded": return "已取消投递"
    default: return "等待接收"
    }
  }
}
private struct AgentMember:Decodable,Identifiable {let id,title:String}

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
    setAccessibilityLabel("本任务后续审批的权限")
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
  let signal=DispatchSemaphore(value:0)
  private let lock=NSLock()
  private var result:Int32=0
  init(worker:Callbacks,job:AgentJob,tool:String,arguments:String,origin:AgentJobOrigin?) {self.worker=worker;self.job=job;self.tool=tool;self.arguments=arguments;self.origin=origin}
  func finish(_ value:Int32) {lock.lock();result=value;lock.unlock();signal.signal()}
  func wait()->Int32 {
    while signal.wait(timeout:.now()+0.1) == .timedOut {if worker.isCancelled(){return 0}}
    lock.lock();defer{lock.unlock()};return worker.isCancelled() ? 0:result
  }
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
        if self.agentWorkers.count+self.helperWorkers.count>=2 {break}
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
      guard result.ok,let jobs=result.data else{self.agentQueueRunning=false;self.agentError="无法读取待执行任务。";self.fillAgentWorkers([]);return}
      self.fillAgentWorkers(jobs)
    }
  }
  func fillAgentWorkers(_ pending:[AgentJob]) {
    if agentQueueRunning && !hasChatRuns {
      for job in pending where job.state=="queued" && (agentQueueProject.isEmpty || job.project==agentQueueProject) && agentWorkers[job.id]==nil {
        if agentWorkers.count+helperWorkers.count>=2 {break}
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
      agentQueueRunning=false;agentError="任务模型不可用，请在模型设置中检查。";return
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
      if name == "agent.workflow.progress" {
        guard let label = agentActivityLabel(for: name, payload: text) else { return }
        DispatchQueue.main.async {
          guard self.identityEpoch == epoch, self.agentWorkers[job.id] === box else { return }
          self.agentWorkflowActivity[job.chat] = label
        }
      }
      if ["model.request","delta","chat.commit"].contains(name) {
        DispatchQueue.main.async {
          guard self.identityEpoch==epoch,self.agentWorkers[job.id] != nil else{return}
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
      let request=AgentApprovalRequest(worker:box,job:job,tool:tool,arguments:args,origin:approvalOrigin.take())
      DispatchQueue.main.async {self.agentApprovalRequests.append(request);self.presentAgentApproval()}
      return request.wait()
    }
    let ptcOnly = generalPreferences.projectPTCOnly && !job.project.isEmpty && policy != "noTools"
    queue.async {
      let mapped=self.coreModelSettings(owner,id:profile.id,revision:revision)
      guard var settings=mapped.data,let rawWorker=dc_open_agent_worker(owner.raw) else {
        DispatchQueue.main.async {self.finishAgentWorker(job,status:"failed",detail:"无法建立独立执行器或读取模型配置。")};return
      }
      let worker=NativeStoreReference(raw:rawWorker)
      guard let cancellation = box.grantCancellation.raw,
            dc_set_grant_cancellation(worker.raw, cancellation) != 0 else {
        DispatchQueue.main.async { self.finishAgentWorker(job,status:"failed",detail:"无法建立本次工具调用的取消控制，尚未执行操作。") }
        return
      }
      settings["stream"]=true;settings["show_reasoning"]=true;settings["desktop_tools"]=policy
      if ptcOnly { settings["desktop_ptc_only"] = true }
      // A scheduled task has no interactive file selection for this turn.
      settings["desktop_project_context"] = [[String: String]]()
      if knowledgePolicy.memory || knowledgePolicy.rag {settings["desktop_knowledge"]=["memory":knowledgePolicy.memory,"rag":knowledgePolicy.rag]}
      let budget = profile.contextRange
      if budget != nil || profile.knownInputLimit != nil {
        if profile.maxOutput > 0, let budget { settings["max_tokens"] = Int(budget.output) }
        settings["desktop_context"]=contextPolicy.request(for:profile, budget:budget)
      }
      let raw=String(data:(try? JSONSerialization.data(withJSONObject:settings)) ?? Data(),encoding:.utf8) ?? "{}"
      DispatchQueue.global(qos:.userInitiated).async {
        let secret: String
        switch modelCredential(profile,directory:credentialDirectory,allowInteraction:false) {
        case .success(let value): secret = value
        case .failure(let error):
          DispatchQueue.main.async {self.finishAgentWorker(job,status:"failed",detail:error.localizedDescription)};return
        }
        var hooks=dc_hooks(user:Unmanaged.passUnretained(box).toOpaque(),event:{ctx,name,data in
          guard let ctx,let name,let data else{return};Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().event(String(cString:name),String(cString:data))
        },approve:{ctx,name,args in
          guard let ctx,let name,let args else{return 0};let owner=Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue();return owner.isCancelled() ? 0:owner.approve(String(cString:name),String(cString:args))
        },cancelled:{ctx in guard let ctx else{return 1};return Unmanaged<Callbacks>.fromOpaque(ctx).takeUnretainedValue().isCancelled() ? 1:0})
        var status="failed",detail="任务没有返回结果。"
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
        DispatchQueue.main.async {self.finishAgentWorker(job,status:outcome,detail:message)}
      }
    }
  }
  private func finishAgentWorker(_ job:AgentJob,status:String,detail:String) {
    if let approval = agentActiveApproval, approval.request.worker === agentWorkers[job.id],
       approval.request.worker.isCancelled() { approval.cancel() }
    if let target = manualAgentPermissions, target.worker === agentWorkers[job.id] {
      manualAgentPermissions = nil
    }
    if agentWorkflowActivity.removeValue(forKey: job.chat) != nil,
       let notice = workflowStopNotice(
         requested: agentWorkers[job.id]?.isCancelled() == true, status: status, detail: detail
       ) {
      publishWorkflowStop(notice, chat: job.chat)
    }
    if let callbacks=agentWorkers[job.id] {callbacks.approve={_,_ in 0};callbacks.event={_,_ in}}
    agentLiveTruncated.remove(job.id);agentLiveText.removeValue(forKey:job.id);agentSourceRevision[job.id,default:0]+=1
    agentWorkers.removeValue(forKey:job.id);agentWorkerProjects.removeValue(forKey:job.id);agentRunningIDs.remove(job.id)
    if status == "unknown" { pendingIdentitySwitch = nil }
    if status != "completed" {if job.native == true {nativeAgentFailures.insert(job.id)};agentQueueRunning=false;agentError="任务 \(job.task)：\(detail.isEmpty ? status:detail)"}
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
      if request.worker.isCancelled(){request.finish(0);continue}
      guard let window=NSApp.keyWindow ?? NSApp.mainWindow ?? NSApp.windows.first(where:{$0.isVisible && $0.canBecomeMain}) else{request.finish(0);continue}
      agentApprovalPresenting=true
      let title = "允许协作任务调用工具？"
      let description = "任务：\(request.sourceTask)\n来源聊天：\(request.sourceChat)\n工具：\(request.tool)\n本次授权不会传递给其他任务。"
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
        accessory.addArrangedSubview(NSTextField(labelWithString: "本任务后续审批的权限 · 当前调用仍需决定"))
        let popup = AgentPermissionPopup(mode: String(cString: current)) { [weak self, weak request] mode in
          guard let self, let request, self.agentActiveApproval?.request === request else { return false }
          return self.switchAgentPermissions(mode, for: target)
        }
        accessory.addArrangedSubview(popup)
        panel.accessoryView = accessory
        panel.addButton(withTitle: "仅允许这一次")
        panel.addButton(withTitle: "拒绝")
        panel.buttons[0].setAccessibilityIdentifier("agents.approval.allow")
        panel.buttons[1].setAccessibilityIdentifier("agents.approval.deny")
        agentActiveApproval = (request, panel.window, panel.cancel)
        panel.present(for: window, completion: complete)
      } else {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = description
        alert.accessoryView = agentApprovalArguments(request, width: 600)
        alert.addButton(withTitle: "仅允许这一次")
        alert.addButton(withTitle: "拒绝")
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
        Text("任务详情").font(.title2.bold())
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
            Text("仅影响此任务接下来判断的审批。")
          } label: {
            Text(permissionModeChoices.first { $0.0 == mode }?.1 ?? mode)
          }
          .accessibilityIdentifier("agents.permissions.mode."+job.id)
        }
        SheetDismissButton("关闭", dismiss: dismiss)
      }
      Text(job.task).textSelection(.enabled)
      Picker("任务视图",selection:$tab) {Text("聊天").tag("chat");Text("工具记录").tag("tools");Text("运行轨迹").tag("trace")}.pickerStyle(.segmented)
      if tab=="tools" {ToolRecordsView(initialChat:job.chat,onChat:{sequence in sourceSequence=sequence;tab="chat"},onTrace:{run,call in store.trajectoryRunFocus=run;store.trajectoryCallFocus=call;tab="trace"})}
      else if tab=="trace" {TrajectoryView(initialChat:job.chat,embedded:true)}
      else {
        ScrollViewReader { proxy in
        ScrollView {
          LazyVStack(alignment:.leading,spacing:18) {
            ForEach(messages.filter{["user","assistant"].contains($0.role) && !$0.content.isEmpty}) {message in
              VStack(alignment:.leading,spacing:8) {
                Text(message.role=="user" ? "你":"Dunlin Copilot").font(.caption).foregroundStyle(.secondary)
                if message.role=="assistant" {ChatHTMLContent(source:message.content)}else{Text(message.content).textSelection(.enabled)}
              }.padding(16).frame(maxWidth:.infinity,alignment:.leading).background(Color.primary.opacity(0.035),in:RoundedRectangle(cornerRadius:12)).id(message.sequence)
            }
            if let live=store.agentLiveText[job.id],!live.isEmpty {VStack(alignment:.leading,spacing:8){ChatHTMLContent(source:live,allowsAnimation:false);Text(store.agentLiveTruncated.contains(job.id) ? "预览已达上限 · 完整回复以保存后的记录为准":"正在生成 · 完整回复以保存后的记录为准").font(.caption).foregroundStyle(.secondary)}.padding(16)}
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
      if result.ok,let rows=result.data {messages=rows;error=""}else{error="任务记录暂不可读取，请稍后重试。"}
    }
  }
}
