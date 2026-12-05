import AppKit
import SwiftUI

private struct ChatScrollGeometry: Equatable {
  let contentHeight: CGFloat
  let nearTail: Bool
}

struct MainView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  @State private var grantsVisible = false
  @State private var recoveryVisible = false
  @State private var fileHistoryVisible = false
  @State private var composerGoalRequest: UUID?
  @State private var composerScheduleRequest: UUID?
  @State private var composerPlanRequest: UUID?
  @State private var composerDraftRequest: UUID?
  @State private var composerCompanionRequest: UUID?
  @State private var composerPlanWanted: Bool?
  @State private var skillDraft: PrivateSkillDraft?
  @State private var suggestedSkill: SkillDraftSuggestion?
  @State private var followsChatTail = true
  @State private var chatTailVisible = true
  private var filePageVisible: Bool { fileHistoryVisible || store.selectedReceipt != nil }
  private let sidebarInset: CGFloat = 16
  var body: some View {
    NavigationSplitView {
      VStack(alignment: .leading, spacing: 0) {
        Text("Dunlin Copilot").font(.title2.weight(.semibold)).padding(.horizontal, sidebarInset)
          .padding(.top, 20).padding(.bottom, 14)
        List(selection: Binding(get: { sidebarSelection }, set: { queueSidebarSelection($0) })) {
          Section {
            Button {
              store.newChat()
            } label: {
              SidebarNavigationLabel("新聊天", symbol: "plus", emphasized: true)
            }.buttonStyle(.plain).foregroundStyle(.primary).accessibilityIdentifier("chat.new")
              .disabled(!store.canNavigateChats)
            Button {
              store.route = "search"
            } label: {
              SidebarNavigationLabel("搜索", symbol: "magnifyingglass")
            }.buttonStyle(.plain).foregroundStyle(.primary).accessibilityIdentifier("chat.search")
              .disabled(store.busy)
            Button(action: store.browseProjects) {
              SidebarNavigationLabel("项目", symbol: "folder")
            }
            .buttonStyle(.plain).foregroundStyle(.primary).accessibilityIdentifier("project.list")
            .disabled(store.busy)
            Button { store.route = "agents"; store.reloadAgentJobs() } label: {
              SidebarNavigationLabel("Agent 协作", symbol: "person.2")
            }.buttonStyle(.plain).accessibilityIdentifier("agents.open")
            Button(action: store.openToolRecords) {
              SidebarNavigationLabel("工具记录", symbol: "wrench.and.screwdriver")
            }.buttonStyle(.plain).accessibilityIdentifier("tools.sidebar")
              .disabled(store.busy)
          }
          if !store.pluginPages.filter({$0.contribution.kind == "sidebar"}).isEmpty {
            Section("插件") {ForEach(store.pluginPages.filter {$0.contribution.kind == "sidebar"}) {page in
              Button { openSidebarItem("plugin:" + page.id) } label: {
                SidebarNavigationLabel(page.contribution.title ?? page.package, symbol: "puzzlepiece.extension")
              }.tag("plugin:"+page.id).accessibilityIdentifier("plugin.page."+page.package)
            }}.disabled(store.busy)
          }
          if store.chats.contains(where: { $0.pinned && !$0.archived }) {
            Section("置顶") {
              ForEach(store.chats.filter { $0.pinned && !$0.archived }) { chatRow($0) }
            }
          }
          if store.configurationReady {
            Section {
              SidebarSectionHeader(title:"项目",manage:store.browseProjects,add:store.addProject)
                .frame(maxWidth:.infinity,minHeight:30).disabled(store.busy)
                .listRowInsets(EdgeInsets(top:8,leading:0,bottom:0,trailing:0))
                .accessibilityElement(children:.contain)
              ForEach(store.projects) { project in
                ProjectSidebarHeader(project: project,
                  expand: { store.setExpanded(project, !project.expanded) },
                  properties: { store.editProject(project) },
                  open: { store.openProject(project) }).disabled(store.busy)
                  .frame(height: 25).contextMenu {
                    Button("项目主页") { store.openProject(project) }
                    Button("项目属性…") { store.editProject(project) }
                    Button("在访达中显示") { NSWorkspace.shared.selectFile(nil, inFileViewerRootedAtPath: project.path) }
                    Button("移除项目…", role: .destructive) { store.removeProject(project) }
                  }
                if project.expanded {
                  Button { store.newChat(workspace: project.path) } label: {
                    Text("新聊天").frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
                  }.padding(.leading, 18).disabled(store.busy || !project.available)
                    .accessibilityIdentifier("project.new.\(project.id)")
                  ForEach(store.chats.filter { $0.project == project.id && !$0.archived }) { chat in
                    chatRow(chat).padding(.leading, 18)
                  }
                }
              }
            }
          }
          if store.chats.contains(where: { $0.project.isEmpty && !$0.archived && !$0.pinned }) {
            Section("最近聊天") {
              ForEach(store.chats.filter { $0.project.isEmpty && !$0.archived && !$0.pinned }) {
                chat in
                chatRow(chat)
              }
            }
          }
          if store.projects.isEmpty && !store.chats.contains(where: { !$0.archived }) {
            Text("项目和聊天会显示在这里").font(.caption).foregroundStyle(.secondary).padding(.top, 18)
          }
        }.listStyle(.sidebar).scrollContentBackground(.hidden).buttonStyle(.plain).font(
          .system(size: 13)
        ).disabled(!store.canNavigateChats || store.creatingChat || store.switchingModel || store.workspacePlanning || store.workspaceSaving || store.attachmentInteraction)
        VStack(spacing: 6) {
          Button {
            store.route = "archive"
          } label: {
            SidebarNavigationLabel("已归档", symbol: "archivebox")
          }
          .foregroundStyle(.secondary)
          .disabled(store.busy || store.creatingChat || store.switchingModel || store.workspacePlanning || store.workspaceSaving)
          .accessibilityIdentifier("chat.archive-list")
          SettingsLink {
            SidebarNavigationLabel("设置…", symbol: "gearshape")
          }.accessibilityIdentifier("settings.open")
        }.buttonStyle(.plain).padding(.horizontal, sidebarInset).padding(.top, 8).padding(.bottom, 16)
      }.background {SidebarBackdrop().ignoresSafeArea()}.navigationSplitViewColumnWidth(min: 220, ideal: 246, max: 300)
    } detail: {
      ZStack {
        HStack(spacing: 0) {
        VStack(spacing: 0) {
      if let notice = store.pluginFaultNotice {
        HStack {
          Label(notice.message,systemImage:"exclamationmark.triangle").font(.callout)
            .accessibilityIdentifier("plugin.fault.notice")
          Spacer()
          Button("查看日志") {
            store.settingsSection = "插件"
            store.pluginSettingsPage = .faultLog(notice.faultID)
            if store.pluginFaultNotice == notice { store.pluginFaultNotice = nil }
            openSettings()
          }.accessibilityIdentifier("plugin.fault.notice.log")
          Button {
            if store.pluginFaultNotice == notice { store.pluginFaultNotice = nil }
          } label: {
            Image(systemName: "xmark")
          }.accessibilityLabel("关闭插件提示").accessibilityIdentifier("plugin.fault.notice.dismiss")
        }.padding(12).background(.orange.opacity(0.1))
      }
          if store.route == "search" {
            HistorySearchView().id(store.identityEpoch).id(store.historySearchGeneration)
          } else if store.route == "plugin" {
            PluginPageView(pageID:store.pluginPageID)
          } else if store.route == "agents" {
            AgentCollaborationView()
          } else if store.route == "tools" {
            ToolRecordsView()
          } else if store.route == "projects" {
            ProjectsView()
          } else if store.route == "project", let project = store.currentProject {
            ProjectHomeView(project: project)
          } else if store.route == "projectSettings", let project = store.editingProject {
            ProjectEditor(project: project, embedded: true).id(project.id)
          } else if store.route == "archive" {
            ArchivedChatsView()
          } else {
            if let project = store.currentProject, !project.available {
              HStack {
                Label(project.availability, systemImage: "exclamationmark.triangle")
                Spacer()
                Button("重新关联此聊天…", action: store.chooseChatWorkspace)
                  .disabled(store.selectedChat?.active == true || store.workspacePlanning || store.workspaceSaving)
                Button("项目属性…") { store.editProject(project) }
              }.padding().background(.orange.opacity(0.08))
            }
            if store.selected != nil {
              HStack {
                Picker("会话视图", selection: conversationPageSelection) {
                  Text("聊天").tag("chat")
                  Text("运行轨迹").tag("trajectory")
                  Text("通话记录").tag("calls")
                }.pickerStyle(.segmented).labelsHidden().fixedSize(horizontal: true, vertical: false).accessibilityIdentifier(
                  "conversation.page")
                Spacer()
              }.chatContentColumn().padding(.vertical, 10).background(.bar)
            }
            if store.conversationPage == "calls", store.selected != nil {
              MediaHistoryView()
            } else if store.conversationPage == "tools", store.selected != nil {
              ToolRecordsView()
            } else if store.conversationPage == "trajectory", store.selected != nil {
              TrajectoryView(embedded: true)
            } else {
              if store.selected == nil && !store.chatCatalogLoaded {
                let loadError = store.workspaceStartupError ?? store.error
                if loadError.isEmpty {
                  ProgressView("正在读取本地工作空间…").frame(maxWidth: .infinity, maxHeight: .infinity)
                } else {
                  ContentUnavailableView {
                    Label("工作空间暂不可读", systemImage: "externaldrive.badge.exclamationmark")
                  } description: {
                    Text(loadError)
                  } actions: {
                    Button("重试", action: store.retryWorkspaceLoad)
                      .accessibilityIdentifier("workspace.retry")
                  }
                }
              } else if store.profiles.isEmpty && store.selected == nil {
                FirstLaunchView()
              } else {
                if store.messagesLoading && store.messages.isEmpty && !showsCompactionIssue {
                  ProgressView("正在读取聊天…").frame(maxWidth: .infinity, maxHeight: .infinity)
                } else if let error = store.messageReadError, store.messages.isEmpty, !showsCompactionIssue {
                  ContentUnavailableView {
                    Label("无法读取聊天记录", systemImage: "exclamationmark.bubble")
                  } description: {
                    Text(error)
                  } actions: {
                    Button("重试", action: store.loadMessages)
                  }
                } else if store.messages.isEmpty && !store.selectedChatBusy && !showsCompactionIssue {
                  NewConversationView()
                } else {
                  conversation
                }
                if let chat = store.selected, store.taskProgressChat == chat, let progress = store.taskProgress,
                   !progress.todos.isEmpty || progress.hasHistory == true {
                  AgentTaskProgressView(progress: progress, running: store.selectedChatBusy, chat: chat)
                    .id(store.selected).chatContentColumn().padding(.vertical, 4)
                }
                composer
              }
            }
          }
          if !store.error.isEmpty && !showsCompactionIssue && !showsFailedReply && !showsInlineRunIssue { errorBanner }
        }.frame(maxWidth: .infinity,maxHeight:.infinity)
          .onDrop(of: [FileDropReader.type], isTargeted: nil) { store.receiveFileDrop($0, asPaths: false) }
          .onChange(of: store.livePlanCheckpoint) { _, run in
            if run != nil { store.reloadPendingAttachment() }
          }
        if store.inspectorVisible && store.isProject && store.route == "chat"
          && store.conversationPage == "chat"
        {
          Divider()
          inspector.frame(width: 282)
        }
        }.opacity(filePageVisible ? 0 : 1).allowsHitTesting(!filePageVisible).accessibilityHidden(filePageVisible)
        if fileHistoryVisible {
          FileHistoryListView { fileHistoryVisible = false }
            .opacity(store.selectedReceipt == nil ? 1 : 0)
            .allowsHitTesting(store.selectedReceipt == nil).accessibilityHidden(store.selectedReceipt != nil)
        }
        if let selection = store.selectedReceipt {
          FileReceiptView(selection: selection) { store.selectedReceipt = nil }.id(selection.id)
        }
      }.background {PluginAppearanceBackdrop()}
        .navigationTitle(
          filePageVisible ? (store.selectedReceipt == nil ? "文件变更记录" : "文件变更") : store.route == "search" ? "搜索聊天" : store.route == "agents" ? "Agent 协作" : store.route == "tools" ? "工具执行记录" : store.route == "projects"
            ? "项目"
            : store.route == "archive"
              ? "已归档"
              : ["project", "projectSettings"].contains(store.route)
                ? (store.currentProject?.name ?? "项目") : (store.selectedChat?.title ?? "新聊天")
        )
        .toolbar {
          ToolbarItemGroup(placement: .primaryAction) {
            Menu {
              ForEach(store.identities.filter { !$0.hidden }) { identity in
                Button(identity.name + (identity.selected ? " ✓" : "")) {
                  store.switchIdentity(identity)
                }
                .disabled(identity.selected || !store.canRequestIdentitySwitch)
              }
              Divider()
              Button("管理身份…") {
                store.settingsSection = "身份与家庭"
                openSettings()
              }
            } label: {
              Label(store.currentIdentity?.name ?? "本机身份", systemImage: "person.crop.circle")
            }
            .disabled(!store.canRequestIdentitySwitch)
            .labelStyle(.titleAndIcon).fixedSize()
            .accessibilityLabel("当前身份：\(store.currentIdentity?.name ?? "本机身份")")
            .accessibilityIdentifier("identity.menu")
            Button {
              grantsVisible = true
            } label: {
              ToolbarNavigationLabel(title: "授权记录", symbol: "lock.shield")
            }.accessibilityIdentifier("grants.open")
            Button { store.route = "agents"; store.reloadAgentJobs() } label: {
              ToolbarNavigationLabel(title: "Agent 协作", symbol: "person.2")
            }
              .accessibilityIdentifier("agents.toolbar")
          }
          ToolbarSpacer(.fixed, placement: .primaryAction)
          if store.selected != nil, store.route == "chat", !filePageVisible {
            ToolbarItemGroup(placement: .primaryAction) {
              Button {
                store.conversationPage = "trajectory"
                store.trajectoryRunFocus = nil
                store.trajectoryCallFocus = nil
              } label: {
                ToolbarNavigationLabel(title: "运行轨迹", symbol: "point.3.connected.trianglepath.dotted")
              }.accessibilityIdentifier("trajectory.open")
              Button {
                store.openToolRecords()
              } label: {
                ToolbarNavigationLabel(title: "工具记录", symbol: "wrench.and.screwdriver")
              }.accessibilityIdentifier("tools.open")
            }
            ToolbarSpacer(.fixed, placement: .primaryAction)
          }
          ToolbarItemGroup(placement: .primaryAction) {
            Menu {
              if let chat = store.selectedChat, store.route == "chat" {
                Button("重命名聊天…") { store.renameChat(chat) }
                Button(chat.pinned ? "取消置顶" : "置顶聊天") {
                  store.updateChat(chat, field: "pinned", value: !chat.pinned)
                }
                Button("归档聊天") { store.updateChat(chat, field: "archived", value: true) }
                moveMenu(chat)
                Menu("导出聊天") {
                  ForEach(TranscriptFormat.allCases, id: \.self) { format in
                    Button(format.label) { store.exportTranscript(chat, format: format) }
                  }
                }.disabled(store.messagesLoading || store.messageReadError != nil)
                Button("恢复与未决结果…") { recoveryVisible = true }
                Button("文件变更记录…") { fileHistoryVisible = true }
                if !chat.project.isEmpty {
                  Button("重新关联聊天工作区…", action: store.chooseChatWorkspace)
                    .disabled(!store.canChooseChatWorkspace)
                }
                Button("删除聊天…", role: .destructive) { store.removeChat(chat) }
              }
            } label: {
              ToolbarNavigationLabel(title: "聊天操作", symbol: "ellipsis")
            }
            .disabled(store.busy || store.selected == nil || filePageVisible)
            .accessibilityLabel("聊天操作").accessibilityIdentifier("chat.more")
            if store.isProject && !filePageVisible {
              Button {
                store.inspectorVisible.toggle()
              } label: {
                ToolbarNavigationLabel(title: "检查器", symbol: "sidebar.right")
              }
            }
          }
        }
    }
    .onChange(of: store.profiles) { _, profiles in
      if !profiles.isEmpty, store.selected == nil, store.route == "chat", !store.busy {
        store.reload()
      }
    }
    .onChange(of: store.selected, initial: true) { old, new in
      if let old, old != new { closeFilePages() }
      store.selectChat(from: old, to: new)
      store.refreshPersistentBashPreference()
    }
    .onChange(of: store.route) { _, route in
      closeFilePages()
      if route == "chat", let id = store.selected { store.restoreChatMetadata(id) }
    }
    .onChange(of: store.configurationReady) { _, _ in
      store.refreshPersistentBashPreference()
    }
    .onChange(of: store.selectedChatBusy) { _, running in
      if !running { store.refreshPersistentBashPreference() }
    }
    .onChange(of: store.identityEpoch) { _, _ in
      store.refreshPersistentBashPreference()
      skillDraft = nil
      refreshSkillSuggestion(skillSuggestionSource)
      grantResultText = nil
      grantsVisible = false
      recoveryVisible = false
      fileHistoryVisible = false
    }
    .onChange(of: skillSuggestionSource, initial: true) { _, source in
      refreshSkillSuggestion(source)
    }
    .frame(minWidth: 1000, minHeight: 620)
    .font(.system(size:14))
    .environment(\.chatBodySize, CGFloat(store.generalPreferences.textSize.points))
    .environment(\.chatHTMLPalette,store.themeHTMLPalette).preferredColorScheme(store.themeScheme).tint(store.themeTint).background {PluginAppearanceBackdrop(conversation:false)}.foregroundStyle(store.themeText)
    .sheet(isPresented: $store.mediaVisible) { MediaCallSetup() }
    .sheet(isPresented: $recoveryVisible) { RecoveryView() }
    .sheet(item: $store.cleanupChat) { chat in ChatCleanupView(chat: chat) }
    .sheet(item: $store.remembering) { selection in MemoryEditor(selection: selection) }
    .sheet(item: $skillDraft) { draft in SkillDraftEditor(draft: draft) }
    .sheet(isPresented: $grantsVisible) { grantsPanel }
    .sheet(
      item: Binding(
        get: { store.editingProject?.revision == 0 ? store.editingProject : nil },
        set: { store.editingProject = $0 })
    ) { project in ProjectEditor(project: project) }
    .sheet(item: $store.openedDocument) { doc in ProjectDocumentView(document: doc) }
    .sheet(item: $store.skillScope) { SkillsSheet(target: $0) }
    .sheet(item: $store.modelSwitchPlan) { review in ModelSwitchView(review: review) }
    .sheet(item: $store.workspaceReview) { review in ChatWorkspaceView(review: review) }
    .sheet(item: $store.attachmentSelection) { selection in AttachmentPreviewView(selection: selection) }
  }
  private var activityLabel: String? {
    store.activity.last ?? store.selected.flatMap { store.agentWorkflowActivity[$0] }
  }
  private var visibleMessages: [Message] {
    store.messages.filter {
      ($0.role == "user" || $0.role == "assistant" || $0.role == "tool" || $0.role == "reference")
        && ($0.role == "tool" || !$0.content.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
          || (store.showReasoning
            && ($0.reasoning?.isEmpty == false || $0.reasoningUnavailable == true)))
    }
  }
  private var conversation: some View {
    let history = ChatToolHistory(visibleMessages)
    let outcomes = AgentTurnOutcome.placements(store.turnOutcomes, visibleSequences: history.messages.compactMap(\.sequence))
    let lastUser = history.messages.last { $0.role == "user" }
    let liveTool = store.activeToolSummary
    let liveToolAnchor = history.messages.last?.id ?? ""
    return ScrollViewReader { proxy in
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 22) {
          ForEach(outcomes[-1] ?? []) { outcome in
            AgentTurnOutcomeView(store: store, outcome: outcome) { recoveryVisible = true }
          }
          if history.details[""] != nil || (liveToolAnchor.isEmpty && liveTool != nil) {
            ChatToolHistorySection(anchor: "", messages: history.details[""] ?? [],
                                   focus: store.jumpToMessage, active: liveToolAnchor.isEmpty ? liveTool : nil)
          }
          ForEach(history.messages) { m in
            Group {
              if m.media?["kind"] == "start" {
                Label("通话已开始",systemImage:"phone").font(.caption).foregroundStyle(.secondary).frame(maxWidth:.infinity)
              } else if m.role == "reference" {
                VStack(alignment:.leading,spacing:8) {
                  Label("检查点恢复说明",systemImage:"arrow.uturn.backward").font(.caption).foregroundStyle(.secondary)
                  if ChatLongSource.needsPreview(m.content) {
                    ChatLongSource(source: m.content)
                  } else {
                    Text(m.content).textSelection(.enabled).font(.callout)
                  }
                }.frame(maxWidth:.infinity,alignment:.leading).padding(14).background(store.themeSurface,in:RoundedRectangle(cornerRadius:12))
              } else if m.role == "user" {
                HStack {
                  Spacer(minLength: 100)
                  VStack(alignment: .leading, spacing: 10) {
                    if let media=m.media {MediaSourceLabel(media:media)}
                    if ChatLongSource.needsPreview(m.content) {
                      ChatLongSource(source: m.content)
                    } else if !m.content.isEmpty {
                      Text(m.content).textSelection(.enabled).font(.system(size: store.generalPreferences.textSize.points))
                    }
                    if let chat = store.selected {
                      ForEach(m.committedAttachments) { attachment in
                        AttachmentCard(attachment: attachment, chat: chat)
                      }
                    }
                    if m.id == lastUser?.id && store.canEditLatestMessage(m) {
                      Button("编辑并重发…") { store.editLatestMessage(m) }
                        .buttonStyle(.plain).font(.caption).foregroundStyle(.secondary)
                        .help("从这条消息前创建分支，编辑后可发送。")
                        .accessibilityIdentifier("chat.message.editLatest")
                    }
                  }.padding(
                    .horizontal, 18
                  ).padding(.vertical, 14).background(
                    Color.primary.opacity(0.045), in: RoundedRectangle(cornerRadius: 14))
                }
              } else {
                VStack(alignment: .leading, spacing: 12) {
                  HStack(spacing: 8) {
                    ChatAssistantHeader(
                      showAvatar: !store.isProject, modelName: store.isProject ? nil : m.modelName)
                      .frame(maxWidth: .infinity, alignment: .leading)
                    skillDraftAction(for: m, inHeader: true)
                  }
                  VStack(alignment: .leading, spacing: 16) {
                    if let media=m.media {MediaSourceLabel(media:media)}
                    if store.showReasoning,
                      m.reasoning?.isEmpty == false || m.reasoningUnavailable == true
                    {
                      PublicReasoningView(
                        text: m.reasoning ?? "", kind: m.reasoningKind ?? "reasoning",
                        unavailable: m.reasoningUnavailable == true, sourceChat: store.selected, sequence: m.sequence)
                    }
                    if !m.content.isEmpty {
                      ChatHTMLContent(source: m.content, taskResult: history.details[m.id] != nil)
                    }
                  }.padding(18).frame(maxWidth: .infinity, alignment: .leading)
                    .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 14))
                    .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(Color.primary.opacity(0.09)))
                    .padding(.leading, store.isProject ? 0 : 42)
                }
              }
            }.id(m.id).padding(store.jumpToMessage == m.sequence ? 8 : 0).background(
              store.jumpToMessage == m.sequence ? Color.accentColor.opacity(0.07) : .clear,
              in: RoundedRectangle(cornerRadius: 12)
            )
            .contextMenu {
              if !m.content.isEmpty {
                Button("复制消息") {
                  NSPasteboard.general.clearContents()
                  NSPasteboard.general.setString(m.content, forType: .string)
                }
                Button("保存为记忆候选…") { store.remember(m) }
                skillDraftAction(for: m)
              }
            }
            ForEach(m.sequence.flatMap { outcomes[$0] } ?? []) { outcome in
              AgentTurnOutcomeView(store: store, outcome: outcome) { recoveryVisible = true }
            }
            let active = m.id == liveToolAnchor ? liveTool : nil
            if history.details[m.id] != nil || active != nil {
              ChatToolHistorySection(anchor: m.id, messages: history.details[m.id] ?? [],
                                     focus: store.jumpToMessage, active: active)
            }
          }
          if let error = store.turnOutcomesError {
            Label(error, systemImage: "exclamationmark.triangle").font(.callout).foregroundStyle(.secondary)
          }
          if !store.live.isEmpty || (store.showReasoning && !store.liveReasoning.isEmpty) {
            VStack(alignment: .leading, spacing: 12) {
              ChatAssistantHeader(
                showAvatar: !store.isProject, modelName: store.isProject ? nil : store.liveModelName
              )
              VStack(alignment: .leading, spacing: 16) {
                if store.showReasoning, !store.liveReasoning.isEmpty {
                  PublicReasoningView(text: store.liveReasoning, kind: store.liveReasoningKind)
                }
                if !store.live.isEmpty { ChatHTMLContent(source: store.live, allowsAnimation: false) }
              }.padding(18).frame(maxWidth: .infinity, alignment: .leading)
                .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 14))
                .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(Color.primary.opacity(0.09)))
                .padding(.leading, store.isProject ? 0 : 42)
            }
          }
          if let chat = store.selected, !latestFileReceipts.isEmpty {
            DisclosureGroup("文件变更记录") {
              ForEach(latestFileReceipts) { receipt in
                Button {
                  store.selectedReceipt = FileReceiptSelection(id: receipt.id, chat: chat)
                } label: {
                  HStack(spacing: 12) {
                    Image(systemName: "doc.text").font(.title3)
                    VStack(alignment: .leading, spacing: 5) {
                      Text(receipt.path).fontWeight(.medium)
                      Text(receipt.status).font(.caption).foregroundStyle(receipt.color)
                    }
                    Spacer()
                    Text("查看差异").font(.callout)
                  }
                }.buttonStyle(.plain).padding(16)
                  .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 12))
                  .accessibilityIdentifier("chat.receipt." + receipt.id)
              }
            }
          }
          if store.selectedChatBusy && (isCompacting || activityLabel != nil) {
            HStack(spacing: 10) {
              if isCompacting {
                ProgressView().controlSize(.small).accessibilityHidden(true)
                Text("正在压缩上下文…").font(.caption).foregroundStyle(.secondary)
                  .accessibilityIdentifier("chat.context.compacting")
              } else {
                if liveTool == nil {
                  ProgressView().controlSize(.small).accessibilityHidden(true)
                  Text(activityLabel ?? "正在处理…").font(.caption).foregroundStyle(.secondary)
                    .lineLimit(1)
                }
                Spacer()
                Button("查看执行记录") { store.openToolRecords() }.font(.caption)
              }
            }.padding(.vertical, 8)
          }
          if showsCompactionIssue {
            compactionIssue
          } else if showsFailedReply {
            failedReplyCard
          }
          QueuedMessagesView().id(store.selected)
          Color.clear.frame(height: 1).id("end")
        }.chatContentColumn().padding(.vertical, 24)
      }
        .accessibilityIdentifier("chat.transcript")
        .defaultScrollAnchor(.bottom, for: .initialOffset)
        .onScrollGeometryChange(for: ChatScrollGeometry.self) { geometry in
          ChatScrollGeometry(contentHeight: geometry.contentSize.height,
            nearTail: geometry.contentSize.height - geometry.visibleRect.maxY <= 24)
        } action: { old, updated in
          chatTailVisible = updated.nearTail
          // Markdown views can finish measuring after the messages were loaded.
          if followsChatTail && !updated.nearTail && old.contentHeight != updated.contentHeight {
            proxy.scrollTo("end", anchor: .bottom)
          }
        }
        .onScrollPhaseChange { _, phase in
          if phase == .interacting || phase == .decelerating { followsChatTail = false }
          if phase == .idle && chatTailVisible && store.jumpToMessage == nil { followsChatTail = true }
        }
        .onChange(of: store.selected, initial: true) { _, _ in
          if let sequence = store.jumpToMessage {
            followsChatTail = false
            proxy.scrollTo(history.scrollTarget(sequence), anchor: .center)
          } else {
            followsChatTail = true
            proxy.scrollTo("end", anchor: .bottom)
          }
        }
        .onChange(of: showsFailedReply || showsCompactionIssue) { _, visible in
          if visible && followsChatTail { proxy.scrollTo("end", anchor: .bottom) }
        }
        .onChange(of: isCompacting) { _, visible in
          if visible && followsChatTail { proxy.scrollTo("end", anchor: .bottom) }
        }
        .onChange(of: store.selectedFollowupQueue?.count) { _, _ in
          if followsChatTail { proxy.scrollTo("end", anchor: .bottom) }
        }
        .onChange(of: store.turnOutcomes) { _, _ in
          if followsChatTail { proxy.scrollTo("end", anchor: .bottom) }
        }
        .onChange(of: store.live) { _, _ in
          if followsChatTail { proxy.scrollTo("end", anchor: .bottom) }
        }
        .onChange(of: store.liveReasoning) { _, _ in
          if followsChatTail { proxy.scrollTo("end", anchor: .bottom) }
        }
        .onChange(
          of: store.messages.map(\.id)
        ) { _, _ in
          if let sequence = store.jumpToMessage {
            proxy.scrollTo(history.scrollTarget(sequence), anchor: .center)
          } else if followsChatTail {
            proxy.scrollTo("end", anchor: .bottom)
          }
        }
        .onChange(of: store.jumpToMessage) { _, sequence in
          if let sequence {
            followsChatTail = false
            proxy.scrollTo(history.scrollTarget(sequence), anchor: .center)
          }
        }
        .overlay(alignment: .bottomTrailing) {
          if !followsChatTail && !chatTailVisible {
            Button("回到最新", systemImage: "arrow.down") {
              store.jumpToMessage = nil
              followsChatTail = true
              proxy.scrollTo("end", anchor: .bottom)
            }.buttonStyle(.bordered).padding(12)
              .accessibilityIdentifier("chat.scroll.latest")
          }
        }
    }
  }
  private var composer: some View {
    VStack(alignment: .leading, spacing: 8) {
      if let chat = store.selectedChat, !chat.workspace.isEmpty, chat.workspaceAvailable == false {
        Label("已绑定的工作区不可用。可以继续文字聊天。", systemImage: "exclamationmark.triangle")
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("chat.workspace.unavailable")
      }
      if let chat=store.selectedChat, !store.pluginClients.isEmpty {PluginClientDock(chat:chat.id)}
      if let project = store.currentProject, !project.context.isEmpty {
        DisclosureGroup(
          "项目资料 · 本轮已选 \(store.selectedProjectReferences.count) / \(project.context.count)"
        ) {
          VStack(alignment: .leading, spacing: 8) {
            ForEach(project.context, id: \.self) { path in
              HStack {
                Toggle(
                  path,
                  isOn: Binding(
                    get: { store.selectedProjectReferences[path] != nil },
                    set: { store.selectProjectReference(project, path: path, enabled: $0) })
                )
                .toggleStyle(.checkbox).disabled(store.busy)
                Spacer()
                if let hash = store.selectedProjectReferences[path] {
                  Text(String(hash.prefix(8))).font(.caption.monospaced()).foregroundStyle(
                    .secondary)
                }
                Button("预览") { store.readProjectDocument(project, path: path) }.buttonStyle(.plain)
              }
            }
            Text("仅发送本轮勾选的当前版本；已发送的资料仍属于之前的聊天上下文。").font(.caption2).foregroundStyle(.secondary)
          }.padding(.top, 8)
        }.font(.caption).accessibilityIdentifier("chat.projectReferences")
      }
      composerAttachments
      composerTools
      ComposerTextView(
        text: Binding(get: { store.draft }, set: { store.editDraft($0) }),
        sendKey: store.generalPreferences.sendKey,
        textSize: store.generalPreferences.textSize.points,
        enabled: store.selected != nil && !store.creatingChat,
        canSubmit: store.canSendMessage && (store.selectedChatBusy || store.selectedChatChanges == nil),
        submit: store.send, pastePNG: store.pasteAttachment,
        unsupportedImage: { store.attachmentError = "此版本支持粘贴 PNG。请先保存为 PNG，或使用截图按钮。" },
        dropFiles: { store.receiveFileDrop($0, asPaths: true) }
      )
      .frame(minHeight: 96, maxHeight: 144).accessibilityIdentifier("chat.input")
      .onDrop(of: [FileDropReader.type], isTargeted: nil) { store.receiveFileDrop($0, asPaths: true) }
      Divider()
      composerFooter
      if store.selectedChatBusy {
        Text(store.canSendMessage
          ? "发送会加入队列；如需影响当前回合，请在「＋ 添加与工具」中选择引导。"
          : store.sendMessageHelp)
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("chat.send.queueHint")
      }
      if let chat = store.selected, let changes = store.selectedChatChanges {
        ComposerControlsLayout {
          if let model = changes.model {
            Text("待核对模型：\(store.profiles.first { $0.id == model.id }?.name ?? model.id)")
              .lineLimit(1).truncationMode(.middle).frame(maxWidth: 200, alignment: .leading)
          }
          if !changes.schedules.isEmpty { Text("待处理的定时变更 \(changes.schedules.count) 项") }
          if !store.selectedChatBusy {
            Button("处理待办变更") {
              let epoch = store.identityEpoch
              store.applyDeferredChatChanges(chat: chat, epoch: epoch) { ready in
                if ready { store.deferredChatChangesDidResolve?(chat, epoch) }
              }
            }
            .disabled(store.busy || changes.applying || changes.reviewID != nil || store.switchingModel)
            .accessibilityIdentifier("chat.deferred.apply")
          }
          Button("撤回变更") { store.discardDeferredChatChanges(chat) }
            .disabled(changes.applying || changes.reviewID != nil || store.switchingModel)
            .accessibilityIdentifier("chat.deferred.discard")
        }.font(.caption).buttonStyle(.borderless).accessibilityIdentifier("chat.deferred")
      }
    }
    .padding(14)
    .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
    .overlay {
      RoundedRectangle(cornerRadius: 10).strokeBorder(Color.primary.opacity(0.12))
        .allowsHitTesting(false)
    }
    .chatContentColumn()
    .padding(.bottom, 18).padding(.top, 6)
  }

  private var composerFeaturePresenters: some View {
    // Native menu items disappear on dismissal; keep their sheet owners alive.
    VStack {
      ChatGoalButton(openRequest: composerGoalRequest)
      ChatScheduleButton(openRequest: composerScheduleRequest)
      PlanModeButton(toggleRequest: composerPlanRequest, draftRequest: composerDraftRequest,
                     selectionChanged: { composerPlanWanted = $0 })
      if let chat = store.selected {
        ChatCompanions(chat: chat, openRequest: composerCompanionRequest)
      }
    }.hidden().frame(width: 1, height: 1).accessibilityHidden(true)
  }

  private var composerTools: some View {
    HStack(spacing: 12) {
      Menu {
        Button("添加文件…", systemImage: "paperclip", action: store.chooseAttachment)
          .disabled(!store.canOrganizeDraftAttachments || store.attachmentInteraction).accessibilityIdentifier("attachment.choose")
        Button("截图…", systemImage: "camera.viewfinder", action: store.captureScreenshot)
          .disabled(!store.canEditAttachment || store.attachmentInteraction).accessibilityIdentifier("attachment.screenshot")
        Button("选择 Skills…", systemImage: "sparkles") {
          if let id = store.selected { store.skillScope = SkillScope(scope: "chat", scopeID: id) }
        }.disabled(store.selected == nil || store.busy || store.attachmentInteraction)
        Divider()
        if store.selectedChatBusy {
          Button("引导当前回合（下一次安全请求）", systemImage: "arrow.turn.up.right") {
            store.steerMessage()
          }
          .disabled(!store.canSteerMessage)
          .accessibilityLabel("引导当前回合")
          .accessibilityIdentifier("chat.steer")
          .help("仅发送输入框中的文字，在当前回合下一次安全请求前尝试送达；未送达时保留在队列中。")
          Divider()
        }
        Button("聊天目标…", systemImage: "target") { composerGoalRequest = UUID() }
          .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
          .accessibilityIdentifier("goal.open")
        Button("定时任务…", systemImage: "clock") { composerScheduleRequest = UUID() }
          .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
          .accessibilityIdentifier("schedule.open")
        Button { composerPlanRequest = UUID() } label: {
          Label(composerPlanWanted == nil ? "计划模式（读取中…）"
                : composerPlanWanted == true ? "计划模式（已开启）" : "计划模式（已关闭）",
                systemImage: composerPlanWanted == true ? "checkmark.circle" : "list.clipboard")
        }
        .disabled(composerPlanWanted == nil || store.selected == nil || store.creatingChat
          || (store.busy && store.livePlanCheckpoint == nil))
        .accessibilityIdentifier("plan.mode")
        Button("计划草稿…", systemImage: "doc.text") { composerDraftRequest = UUID() }
          .disabled(store.selected == nil || store.creatingChat || store.pendingIdentitySwitch != nil)
          .accessibilityIdentifier("plan.draft.open")
        Divider()
        if let chat = store.selectedChat, chat.project.isEmpty {
          Button(chat.workspace.isEmpty ? "设置工作区…" : "更改工作区…", systemImage: "folder",
                 action: store.chooseChatWorkspace)
            .disabled(!store.canChooseChatWorkspace).accessibilityIdentifier("workspace.choose")
          if !chat.workspace.isEmpty {
            Button("清除工作区…", action: store.clearChatWorkspace)
              .disabled(!store.canChooseChatWorkspace).accessibilityIdentifier("workspace.clear")
          }
        }
        if store.selected != nil, store.pluginClients.contains(where: { ($0.slots?.contains("shell.overlay") ?? false)
            || ["dsh-pet-live2d", "dsh-pet", "dsh-pet-sayaka", "dsh-pet-dafeiyu"].contains($0.package) }) {
          Button("桌宠…", systemImage: "pawprint") { composerCompanionRequest = UUID() }
            .accessibilityIdentifier("chat.companions")
        }
        if let chat = store.selected {
          let epoch = store.identityEpoch
          Toggle(isOn: Binding(
            get: { store.selectedPersistentBashPreference?.enabled ?? false },
            set: { store.setPersistentBashPreference($0, chat: chat, epoch: epoch) }
          )) {
            Text(store.persistentBashLoading ? "持久 Bash（读取中…）"
              : store.selectedPersistentBashPreference?.supported == false
                ? "持久 Bash（本聊天，当前不可用）" : "持久 Bash（本聊天）")
          }
          .disabled(!store.canChangePersistentBashPreference)
          .help("显式开启后保留本聊天的 Bash 变量和工作目录，工具审批规则不变。关闭会结束该持久会话；运行中不可更改。")
          .accessibilityIdentifier("chat.shell.persistent")
          if store.persistentBashError != nil || store.selectedPersistentBashPreference == nil {
            Button("重新读取持久 Bash 设置") { store.refreshPersistentBashPreference() }
              .disabled(store.persistentBashLoading)
              .accessibilityIdentifier("chat.shell.reload")
          }
          Divider()
        }
        Button("查看工具授权…", systemImage: "lock.shield") { grantsVisible = true }
          .disabled(store.attachmentInteraction)
        Button("通话…", systemImage: "phone") { store.mediaVisible = true }
          .disabled(store.selected == nil || (store.busy && store.mediaCallID == nil))
          .accessibilityIdentifier("media.open")
      } label: {
        Label("添加与工具", systemImage: "plus")
      }
      .labelStyle(.titleAndIcon).menuStyle(.borderlessButton).fixedSize()
      .background { composerFeaturePresenters }
      .help("添加附件、截图、目标、定时任务和聊天工具")
      .accessibilityLabel("添加与工具").accessibilityIdentifier("composer.add")
      Spacer(minLength: 8)
      Text("正在处理…").font(.system(size: 13)).foregroundStyle(.secondary)
        .frame(width: 86, alignment: .trailing)
        .opacity(store.selectedChatBusy && !isCompacting ? 1 : 0)
        .accessibilityHidden(!store.selectedChatBusy || isCompacting)
    }
    .font(.system(size: 16)).controlSize(.regular).buttonStyle(.borderless)
    .transaction { $0.animation = nil }
  }

  @ViewBuilder private var composerAttachments: some View {
    if store.attachmentBusy { ProgressView("正在读取附件…").controlSize(.small).frame(maxWidth: .infinity, alignment: .leading) }
    if let chat = store.selected, store.pendingAttachment != nil || !store.queuedAttachments.isEmpty {
      ScrollView(.horizontal) {
        HStack(spacing: 6) {
          if let attachment = store.pendingAttachment {
            composerAttachment(attachment, chat: chat)
          }
          ForEach(store.queuedAttachments) { attachment in
            composerAttachment(attachment, chat: chat)
          }
        }
      }
      .frame(height: 40)
      .accessibilityIdentifier("attachment.pending.list")
    }
    if !store.attachmentError.isEmpty {
      HStack(alignment: .top) {
        Text(store.attachmentError).font(.caption).foregroundStyle(.orange).textSelection(.enabled)
        Spacer()
        if !store.attachmentsLoaded { Button("重新读取") { store.reloadPendingAttachment() }.font(.caption) }
      }
    }
  }

  private func composerAttachment(_ attachment: ChatAttachment, chat: String) -> some View {
    HStack(spacing: 6) {
      Button { store.viewAttachment(attachment, chat: chat) } label: {
        Label {
          Text(attachment.name).lineLimit(1).truncationMode(.middle).frame(maxWidth: 144)
        } icon: {
          Image(systemName: attachment.format == "png" ? "photo" : "doc.text")
            .foregroundStyle(.secondary)
        }
        .contentShape(Rectangle())
      }
      .disabled(store.attachmentBusy)
      .help("\(attachment.name) · \(attachment.detail)")
      .accessibilityIdentifier("attachment.pending.preview")
      Button { store.removeAttachment(attachment) } label: {
        Image(systemName: "xmark").foregroundStyle(.secondary)
      }
      .help("移除待发附件")
      .accessibilityLabel("移除待发附件 \(attachment.name)")
      .disabled(attachment.id == store.pendingAttachment?.id ? !store.canEditAttachment : !store.canOrganizeDraftAttachments)
      .accessibilityIdentifier("attachment.remove")
    }
    .buttonStyle(.borderless)
    .font(.caption)
    .padding(.horizontal, 8)
    .frame(minHeight: 26)
    .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 6))
  }

  private var composerFooter: some View {
    ComposerControlsLayout(alignLastTrailing: true) {
      if store.profiles.isEmpty {
        SettingsLink {
          Label { Text("配置模型") } icon: { NavigationSymbol(name: "cpu", slot: 16) }
        }.simultaneousGesture(
          TapGesture().onEnded { store.settingsSection = "模型" })
      } else {
        Group {
          if store.selectedChatBusy, let chat = store.selected, store.isChatRunning(chat) {
            DeferredChatModelPicker()
          } else {
            ChatModelPicker().disabled(
              store.busy || store.creatingChat || store.switchingModel || store.checkingConnection
                || store.configSaving || store.selectedChat?.active == true || store.selectedChatChanges != nil)
          }
        }.frame(minWidth: 170, idealWidth: store.selectedChatBusy ? 200 : 220,
                maxWidth: 260, minHeight: 44, alignment: .leading)
        if store.messages.contains(where: { $0.committedAttachments.contains { $0.format == "png" } }) || store.pendingAttachment?.format == "png" {
          Button("图片传递…") { store.previewModelSwitch(to: store.profileID, allowSame: true) }
            .buttonStyle(.plain).font(.caption).disabled(store.busy || store.switchingModel || store.attachmentInteraction)
            .accessibilityIdentifier("model.imagePolicy")
        }
      }
      PermissionModePicker().frame(minWidth: 124, idealWidth: 140, maxWidth: 190, minHeight: 44, alignment: .leading)
      if let chat = store.selectedChat, chat.workspace.isEmpty, chat.project.isEmpty {
        Button("撤销临时路径授权", action: store.revokeTemporaryPaths)
          .accessibilityIdentifier("permissions.paths.revoke")
      }
      HStack(spacing: 8) {
        if store.selectedChatBusy || store.selectedFollowupsChecking {
          Button(store.selectedChatStopping ? "正在停止…" : "停止", action: store.stopSelectedChat)
            .buttonStyle(.bordered)
            .disabled(store.selectedChatStopping)
            .accessibilityIdentifier("chat.stop")
        }
        Button(store.selectedChatBusy ? "排队发送" : "发送", action: store.send)
          .buttonStyle(.borderedProminent)
          .disabled(!store.canSendMessage || (!store.selectedChatBusy && store.selectedChatChanges != nil))
          .help(store.sendMessageHelp + "\n" + store.generalPreferences.sendKey.hint)
          .accessibilityIdentifier("chat.send")
      }.controlSize(.large).fixedSize(horizontal: true, vertical: true)
        .frame(minHeight: 44, alignment: .trailing)
    }
    .font(.system(size:16)).controlSize(.regular).buttonStyle(.borderless).menuStyle(.borderlessButton)
    .transaction { $0.animation=nil }
  }
  private var isCompacting: Bool {
    store.compactingChat != nil && store.compactingChat == store.selected
  }

  private var showsCompactionIssue: Bool {
    store.route == "chat" && store.conversationPage == "chat" && store.compactionIssueChat != nil
      && store.compactionIssueChat == store.selected && !store.error.isEmpty
  }

  private var compactionIssue: some View {
    VStack(alignment: .leading, spacing: 12) {
      Label(store.compactionCancelled ? "已取消上下文压缩" : "上下文压缩未完成",
            systemImage: "exclamationmark.circle").font(.headline)
        .accessibilityIdentifier("chat.context.issue")
      Text(store.error).font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
      HStack {
        if !store.compactionCancelled {
          if store.failedTurn?.chat == store.selected {
            Button(store.failedTurn?.expandContext == true ? "使用模型上限继续本轮" : "重试压缩",
                   action: store.retryFailedTurn).accessibilityIdentifier("context.retry")
          }
          Menu("换模型…") {
            ForEach(store.profiles.filter(\.isChatVisible)) { profile in
              Button(profile.name) { store.previewModelSwitch(to: profile.id) }
                .disabled(profile.id == store.profileID)
            }
          }.fixedSize().disabled(store.selectedChat?.active == true)
        }
        Button("压缩设置…") {
          store.settingsSection = "上下文压缩"
          openSettings()
        }
        Button("关闭提示", action: store.dismissRunIssue).accessibilityIdentifier("context.return")
      }
    }.padding(16).frame(maxWidth: .infinity, alignment: .leading)
      .background(Color.secondary.opacity(0.07), in: RoundedRectangle(cornerRadius: 12))
  }

  private var showsFailedReply:Bool {
    store.failedTurn?.chat == store.selected && store.failedTurn != nil &&
      store.route == "chat" && store.conversationPage == "chat" && !store.error.isEmpty &&
      !showsCompactionIssue && !showsInlineRunIssue && !store.needsUnknownEffectReview
  }
  private var showsInlineRunIssue: Bool {
    store.route == "chat" && store.conversationPage == "chat" &&
      !store.selectedChatBusy && !store.canRecoverCredential &&
      store.turnOutcomes.contains {
        ($0.retryRun == store.failedTurn?.run && $0.retryRun != nil) ||
          store.canResumeInterruptedTurn($0) ||
          ($0.requiresRecovery == true && store.selectedChat?.active == true)
      }
  }
  private var failedReplyCard:some View {
    VStack(alignment:.leading,spacing:12) {
      Label(store.failedTurn?.expandContext == true ? "本轮上下文达到已设上限" : "模型请求未完成",
            systemImage:"exclamationmark.circle").font(.headline)
      Text(store.error).font(.callout).textSelection(.enabled)
      Text(store.failedTurn?.expandContext == true
           ? "可以仅为本轮使用模型可用上限，接着处理已保存的工具结果。模型设置保持不变。"
           : "已提交的消息保留在本机，可以检查服务商连接后重试。").foregroundStyle(.secondary)
      HStack {
        if store.canRecoverCredential {
          Button("授权并重试", action: store.authorizeAndSend)
            .accessibilityIdentifier("chat.authorize-send")
        } else {
          Button(store.failedTurn?.expandContext == true ? "使用模型上限继续本轮" : "重试",
                 action:store.retryFailedTurn).accessibilityIdentifier("chat.failure.retry")
        }
        if store.failedTurn?.expandContext != true {
          Button("检查服务商"){store.settingsSection="服务商";openSettings()}
        }
      }.disabled(store.busy)
    }.padding(20).frame(maxWidth:.infinity,alignment:.leading)
      .background(Color.red.opacity(0.07),in:RoundedRectangle(cornerRadius:12))
  }
  private var errorBanner: some View {
    HStack(alignment: .top) {
      Image(systemName: "exclamationmark.triangle")
      Text(store.error).textSelection(.enabled).font(.callout)
      Spacer()
      if !store.selectedChatBusy {
        if store.error == WorkspaceStore.commandEnvironmentUnavailable
          || store.error == WorkspaceStore.commandEnvironmentSignatureUnavailable {
          Button("打开命令执行环境") { store.settingsSection = "命令执行环境"; openSettings() }
            .accessibilityIdentifier("chat.command-environment")
        }
        if store.canRecoverCredential {
          Button("授权并发送", action: store.authorizeAndSend)
            .accessibilityIdentifier("chat.authorize-send")
          Button("服务商设置") { store.settingsSection="服务商"; openSettings() }
        }
        if let failedTurn=store.failedTurn,failedTurn.chat==store.selected,!store.needsUnknownEffectReview {
          Button(failedTurn.expandContext ? "使用模型上限继续本轮" : "重试",action:store.retryFailedTurn)
          Button("检查服务商"){store.settingsSection="服务商";openSettings()}
        }
        if store.needsUnknownEffectReview {
          Button("核对未决结果") { recoveryVisible = true }
            .accessibilityIdentifier("chat.failure.recovery")
        } else if store.selectedChat?.active == true {
          Button("继续回合", action: store.resume)
        }
        Button(action: store.dismissRunIssue) {
          Image(systemName: "xmark")
        }.buttonStyle(.plain)
      }
    }.foregroundStyle(.secondary).padding(14).background(Color.orange.opacity(0.08)).padding(
      .horizontal, 32)
  }
  private var inspector: some View {
    VStack(alignment: .leading, spacing: 22) {
      HStack {
        Text("文件变更").fontWeight(.semibold)
        Spacer()
        Text("当前聊天").font(.caption).foregroundStyle(.secondary)
      }
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          ForEach(latestFileReceipts) { receipt in
            Button {
              if let chat = store.selected {
                store.selectedReceipt = FileReceiptSelection(id: receipt.id, chat: chat, origin: .inspector)
              }
            } label: {
              HStack(alignment: .top, spacing: 10) {
                Image(
                  systemName: receipt.operation == "restore_file"
                    ? "arrow.uturn.backward" : "doc.text"
                ).foregroundStyle(receipt.color)
                VStack(alignment: .leading, spacing: 5) {
                  Text(receipt.path).lineLimit(2)
                  Text(receipt.status).font(.caption).foregroundStyle(receipt.color)
                }
                Spacer(minLength: 0)
              }
            }.buttonStyle(.plain).accessibilityIdentifier("inspector.receipt.\(receipt.id)")
          }
          if store.receiptRows.isEmpty {
            Text("受控文件工具的前后快照与回退记录会保存在这里。").font(.callout).foregroundStyle(.secondary)
          }
          Button("全部文件记录…") { fileHistoryVisible = true }.accessibilityIdentifier(
            "inspector.fileHistory")
          if !store.receiptError.isEmpty {
            Text(store.receiptError).font(.caption).foregroundStyle(.orange)
          }
        }.frame(maxWidth: .infinity, alignment: .leading)
      }.frame(maxHeight: 280)
      Text("命令产生的额外文件变化需另行核对。").font(.caption).foregroundStyle(.secondary)
      Divider()
      Text("本次作业").fontWeight(.semibold)
      Text(store.busy ? "正在处理请求" : "等待下一步").font(.callout).foregroundStyle(.secondary)
      Spacer()
      Text("上下文").fontWeight(.semibold)
      Text("已保留 \(store.messages.count) 条记录").font(.callout).foregroundStyle(.secondary)
      Text("切换模型保留这段聊天").font(.caption).foregroundStyle(.secondary)
      Button("模型设置…") {
        store.settingsSection = "模型"
        openSettings()
      }
      .buttonStyle(.plain).foregroundStyle(.blue).accessibilityIdentifier(
        "inspector.modelSettings")
    }.padding(24).frame(maxHeight: .infinity, alignment: .top).onAppear { store.reloadReceipts() }
  }
  private var latestFileReceipts: [FileReceipt] {
    var seen = Set<String>()
    return Array(store.receiptRows.filter { seen.insert($0.path).inserted }.prefix(8))
  }
  @State private var grantResultText: ToolGrantReceipt?
  private var grantsPanel: some View {
    VStack(alignment: .leading, spacing: 20) {
      HStack {
        Text("本次会话授权").font(.title2.weight(.semibold))
        Spacer()
        Button("完成") { grantsVisible = false }
      }
      Text("授权仅对当次工具调用有效，调用结束即失效。").foregroundStyle(.secondary)
      if let chat = store.selected, store.isChatRunning(chat) {
        Button("停止当前调用", role: .destructive) { store.stopChatRun(chat) }
          .accessibilityIdentifier("grant.stop-current-chat")
      }
      ScrollView {
        VStack(alignment:.leading,spacing:14) {
          PlatformGrantList(chat:store.selected ?? "")
          if store.currentGrants.isEmpty && !store.grantsLoading {
            ContentUnavailableView("还没有工具授权记录",systemImage:"lock.shield",
              description:Text("本聊天中的工具授权会记录在这里。普通回复无需工具授权。")).frame(maxWidth:.infinity)
          }
          ForEach(store.currentGrants) { g in
            GroupBox {
              VStack(alignment:.leading,spacing:8) {
                HStack {Text(g.tool).fontWeight(.semibold);Spacer();Text(grantStatus(g)).foregroundStyle(.secondary)}
                ToolGrantObservationView(grant: g)
                Text(g.arguments).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                HStack {
                  Text(g.date,format:.dateTime)
                  Spacer()
                  if g.allowed,g.decided>0 {
                    if g.ended>0 {Text("授权持续 \(max(0,g.ended-g.decided)) 秒")}
                    else {Text(Date(timeIntervalSince1970:Double(g.decided)),style:.timer)}
                  }
                }.font(.caption).foregroundStyle(.secondary)
                HStack {
                  Text("确认等待 \(String(format:"%.1f",Double(g.waitMs)/1000)) 秒").font(.caption).foregroundStyle(.secondary)
                  Spacer()
                  Button(g.status == "issued_once" ? "撤销当前调用":"核对撤销状态") {store.revokeGrant(g) { grantResultText = $0 }}.disabled(g.recordID == nil)
                }
              }.padding(8)
            }
          }
          if let id = store.grantOlderCursor {
            Button("加载更早的记录") { store.reloadGrants(before: id) }
              .disabled(store.grantsLoading)
          }
        }
      }

    }.padding(24).frame(width: 760, height: 560).onAppear {
      store.reloadGrants()
    }.grantResult($grantResultText).onChange(of: store.busy) { _, _ in store.reloadGrants() }
  }
  private var skillSuggestionSource: SkillDraftSuggestion? {
    guard store.generalPreferences.suggestSkillDrafts, store.route == "chat", !store.busy,
          !store.messagesLoading, let chat = store.selected, let reply = store.messages.last,
          reply.role == "assistant", let sequence = reply.sequence, let hash = reply.sourceHash else { return nil }
    return SkillDraftSuggestion(chat: chat, sequence: sequence, sourceHash: hash)
  }

  private func refreshSkillSuggestion(_ source: SkillDraftSuggestion?) {
    suggestedSkill = nil
    guard let source else { return }
    store.findSkillDraftSuggestion(chat: source.chat) { suggestion in
      if skillSuggestionSource == source, suggestion?.matches(source) == true { suggestedSkill = suggestion }
    }
  }

  @ViewBuilder
  private func skillDraftAction(for message: Message, inHeader: Bool = false) -> some View {
    if message.role == "assistant", !message.content.isEmpty, !store.busy,
       let chat = store.selected, let sequence = message.sequence, let hash = message.sourceHash {
      let source = SkillDraftSuggestion(chat: chat, sequence: sequence, sourceHash: hash)
      let turnHash = suggestedSkill?.matches(source) == true && skillSuggestionSource == source
        ? suggestedSkill?.turnHash : nil
      let suggested = turnHash != nil
      let label = suggested ? "建议创建 Skill 草稿…" : "创建 Skill 草稿…"
      let action = Button {
        guard store.selected == chat, !store.busy, !suggested || skillSuggestionSource == source else { return }
        if suggested { suggestedSkill = nil }
        store.openSkillDraft(chat: chat, sequence: sequence, hash: hash, suggestionTurnHash: turnHash) { draft in
          if store.selected == chat {
            if suggestedSkill?.matches(source) == true { suggestedSkill = nil }
            skillDraft = draft
          }
        }
      } label: {
        Label(label, systemImage: "doc.badge.plus")
      }
      if inHeader && !suggested {
        action.labelStyle(.iconOnly).buttonStyle(.borderless)
          .help(label)
          .accessibilityIdentifier("chat.skillDraft.\(sequence)")
      } else {
        action.accessibilityIdentifier(suggested ? "chat.skillDraftSuggestion" : "chat.skillDraft.\(sequence)")
      }
    }
  }

  @MainActor
  private var conversationPageSelection: Binding<String> {
    let chat = store.selected
    let epoch = store.identityEpoch
    return Binding(
      get: { store.conversationPage },
      set: { page in
        guard page != store.conversationPage else { return }
        // The segmented picker can write its selection while SwiftUI is updating.
        DispatchQueue.main.async {
          guard store.identityEpoch == epoch, store.selected == chat, store.route == "chat",
                page != store.conversationPage else { return }
          store.conversationPage = page
        }
      })
  }

  private var sidebarSelection: String? {
    store.route == "plugin" ? "plugin:" + store.pluginPageID : store.selected
  }

  @MainActor
  private func queueSidebarSelection(_ value: String?) {
    guard let value, value != sidebarSelection else { return }
    let epoch = store.identityEpoch
    // List can call the binding while SwiftUI is updating its rows.
    DispatchQueue.main.async {
      guard store.identityEpoch == epoch, value != sidebarSelection else { return }
      openSidebarItem(value)
    }
  }

  @MainActor
  private func openSidebarItem(_ value: String) {
    if value.hasPrefix("plugin:") {
      let id = String(value.dropFirst("plugin:".count))
      guard !store.busy, store.pluginPages.contains(where: {
        $0.id == id && $0.contribution.kind == "sidebar"
      }) else { return }
      closeFilePages()
      if store.pluginPageID != id { store.pluginPageID = id }
      if store.route != "plugin" { store.route = "plugin" }
      return
    }
    guard let chat = store.chats.first(where: { $0.id == value }) else { return }
    if store.openChat(chat.id) {
      closeFilePages()
    }
  }

  private func closeFilePages() {
    if fileHistoryVisible { fileHistoryVisible = false }
    if store.selectedReceipt != nil { store.selectedReceipt = nil }
  }

  private func chatRow(_ chat: Chat) -> some View {
    Button {
      openSidebarItem(chat.id)
    } label: {
      SidebarChatLabel(
        chat: chat, project: store.projects.first(where: { $0.id == chat.project })?.name,
        running: chat.active || store.isChatRunning(chat.id))
    }.buttonStyle(.plain).tag(chat.id).accessibilityIdentifier("chat.row.\(chat.id)")
      .contextMenu {
        Button("重命名…") { store.renameChat(chat) }
        Button(chat.pinned ? "取消置顶" : "置顶") {
          store.updateChat(chat, field: "pinned", value: !chat.pinned)
        }
        Button("归档") { store.updateChat(chat, field: "archived", value: true) }
        moveMenu(chat)
        Button("删除聊天…", role: .destructive) { store.removeChat(chat) }
      }
  }
  private func moveMenu(_ chat: Chat) -> some View {
    Menu("移动到") {
      Button("普通聊天") { store.updateChat(chat, field: "project", value: "") }
      ForEach(store.projects) { project in
        Button(project.name) { store.updateChat(chat, field: "project", value: project.id) }
          .disabled(project.id == chat.project || !project.available)
      }
    }
  }
}

// Keep stateful menus and sheets mounted while their controls wrap.
private struct ComposerControlsLayout: Layout {
  var alignLastTrailing = false
  private let columnSpacing: CGFloat = 8
  private let rowSpacing: CGFloat = 10

  private struct Item {
    let index: Int
    let size: CGSize
  }

  private func items(_ subviews: Subviews, maxWidth: CGFloat = .infinity) -> [Item] {
    subviews.enumerated().map { index, subview in
      let ideal = subview.sizeThatFits(.unspecified)
      guard ideal.width > maxWidth else { return Item(index:index,size:CGSize(width:ideal.width,height:max(32,ideal.height))) }
      let fitted = subview.sizeThatFits(ProposedViewSize(width: maxWidth, height: nil))
      return Item(index:index,size:CGSize(width:maxWidth,height:max(32,fitted.height)))
    }
  }

  private func rows(width: CGFloat, items: [Item]) -> [[Item]] {
    var rows: [[Item]] = []
    var row: [Item] = []
    var occupied: CGFloat = 0
    for item in items {
      if !row.isEmpty && occupied + columnSpacing + item.size.width > width {
        rows.append(row)
        row = []
        occupied = 0
      }
      occupied += (row.isEmpty ? 0 : columnSpacing) + item.size.width
      row.append(item)
    }
    if !row.isEmpty { rows.append(row) }
    return rows
  }

  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    let offered = proposal.width ?? .infinity
    let measurements = items(subviews, maxWidth: offered)
    let width = offered.isFinite ? offered : measurements.reduce(CGFloat.zero) { $0 + $1.size.width }
      + CGFloat(max(0, measurements.count - 1)) * columnSpacing
    let rows = rows(width: width, items: measurements)
    let height = rows.reduce(CGFloat.zero) { $0 + ($1.map(\.size.height).max() ?? 0) }
    return CGSize(width: width, height: height + CGFloat(max(0, rows.count - 1)) * rowSpacing)
  }

  func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
    var y = bounds.minY
    for row in rows(width: bounds.width, items: items(subviews, maxWidth: bounds.width)) {
      let height = row.map(\.size.height).max() ?? 0
      var x = bounds.minX
      for item in row {
        if alignLastTrailing && item.index == subviews.count - 1 { x = bounds.maxX - item.size.width }
        subviews[item.index].place(at: CGPoint(x: x, y: y + (height - item.size.height) / 2),
                                   anchor: .topLeading, proposal: ProposedViewSize(item.size))
        x += item.size.width + columnSpacing
      }
      y += height + rowSpacing
    }
  }
}

struct NavigationSymbol: View {
  let name: String
  var slot: CGFloat = 20

  private var drawingWidth: CGFloat {
    switch name {
    case "folder", "person.2", "sidebar.right": 18
    default: 14
    }
  }

  var body: some View {
    Image(systemName: name)
      .resizable()
      .scaledToFit()
      .frame(maxWidth: min(drawingWidth, slot), maxHeight: name == "plus" ? 12 : 14)
      .frame(width: slot, height: slot)
  }
}

private struct ToolbarNavigationLabel: View {
  let title: String
  let symbol: String
  var slot: CGFloat = 20

  var body: some View {
    Label {
      Text(title)
    } icon: {
      NavigationSymbol(name: symbol, slot: slot)
    }
    .labelStyle(.iconOnly)
    .accessibilityLabel(title)
  }
}

private struct SidebarNavigationLabel: View {
  let title: String
  let symbol: String
  let emphasized: Bool

  init(_ title: String, symbol: String, emphasized: Bool = false) {
    self.title = title
    self.symbol = symbol
    self.emphasized = emphasized
  }

  var body: some View {
    HStack(spacing: 8) {
      NavigationSymbol(name: symbol).accessibilityHidden(true)
      Text(title).font(.system(size: 14, weight: emphasized ? .semibold : .regular))
        .lineLimit(1)
    }.frame(maxWidth: .infinity, minHeight: 26, alignment: .leading)
      .contentShape(Rectangle())
  }
}

private let workspaceContentInset: CGFloat = 24

extension View {
  func chatContentColumn() -> some View {
    frame(maxWidth: 800).padding(.horizontal, workspaceContentInset).frame(maxWidth: .infinity)
  }
}

private struct HistorySearchView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  @FocusState private var focused: Bool
  @State private var preview: SearchHit?
  @State private var excerpt: [SourceLine] = []
  @State private var previewError = ""
  @State private var loadingSource = false
  @State private var sourceRequest = UUID()

  private var previewChatAvailable: Bool {
    guard let preview else { return false }
    return store.chats.contains { $0.id == preview.chat }
  }

  private struct SourceLine: Decodable {
    let sequence: Int
    let role: String
    let text: String
    let time: Int64?
  }

  var body: some View {
    Group {
      if let hit = preview, previewChatAvailable { sourcePage(hit) } else { results }
    }
    .padding(.horizontal, workspaceContentInset).padding(.vertical, 24)
    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    .background(store.themeBackground)
    .onChange(of: previewChatAvailable) { _, available in
      if !available { closeSource() }
    }
  }

  private func closeSource() {
    sourceRequest = UUID()
    preview = nil
    excerpt = []
    previewError = ""
    loadingSource = false
  }

  private func scope(_ hit: SearchHit) -> String {
    let project = store.chats.first { $0.id == hit.chat }?.project
    return store.projects.first { $0.id == project }?.name ?? "普通聊天"
  }

  private func speaker(_ role: String) -> String {
    switch role {
    case "user": return store.currentIdentity?.name ?? "用户"
    case "assistant": return "助手"
    case "tool": return "工具"
    default: return role
    }
  }

  private func timestamp(_ time: Int64?) -> String? {
    guard let time else { return nil }
    return Date(timeIntervalSince1970: Double(time) / 1000).formatted(date: .abbreviated, time: .shortened)
  }

  private func readSource(_ hit: SearchHit, open: Bool = false) {
    let request = UUID()
    let generation = store.historySearchGeneration
    sourceRequest = request
    loadingSource = true
    previewError = ""
    var args: [String: Any] = ["op": "index.source", "chat": hit.chat, "sequence": hit.sequence,
                               "text": hit.text, "role": hit.role]
    if !store.searchProject.isEmpty { args["project"] = store.searchProject }
    if let time = hit.time { args["time"] = time }
    store.workspaceRequest(args, as: [SourceLine].self) { reply in
      guard store.historySearchGeneration == generation, preview?.id == hit.id,
        previewChatAvailable, sourceRequest == request else { return }
      loadingSource = false
      guard reply.ok, let lines = reply.data, lines.contains(where: { $0.sequence == hit.sequence }) else {
        excerpt = []
        previewError = reply.error == "source_changed" ? "原文已变化或已删除，请返回并重新搜索。" : "无法读取聊天原文，请返回重试。"
        return
      }
      excerpt = lines
      if open { _ = store.openChat(hit.chat, sequence: hit.sequence) }
    }
  }

  private func sourcePage(_ hit: SearchHit) -> some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 18) {
        Button(action: closeSource) { Label("返回搜索结果", systemImage: "chevron.left") }
          .buttonStyle(.borderless).accessibilityIdentifier("search.return")
        Text("命中的原话").font(.title2.bold())
        Text([store.chats.first { $0.id == hit.chat }?.title, scope(hit), store.currentIdentity?.name]
          .compactMap { $0 }.joined(separator: " · ")).foregroundStyle(.secondary)
        if !previewError.isEmpty {
          Label(previewError, systemImage: "exclamationmark.triangle").foregroundStyle(.secondary)
        } else if loadingSource && excerpt.isEmpty {
          ProgressView("正在读取原文…")
        }
        ForEach(excerpt, id: \.sequence) { line in
          VStack(alignment: .leading, spacing: 14) {
            Text([timestamp(line.time), speaker(line.role), line.sequence == hit.sequence ? "命中原文" : (line.sequence > hit.sequence ? "后续消息" : "前文")]
              .compactMap { $0 }.joined(separator: " · "))
              .font(.subheadline.weight(.semibold)).foregroundStyle(line.sequence == hit.sequence ? Color.accentColor : .secondary)
            Text(line.text).font(.body).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
          }.padding(20).frame(maxWidth: .infinity, minHeight: 100, alignment: .leading)
            .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12))
        }
        if !excerpt.isEmpty {
          Text("这里按原来的顺序展示命中消息和相邻原文。更早或更晚的补充可以在聊天中查看。")
            .padding(18).frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
        }
        Button("在聊天中打开") { readSource(hit, open: true) }.buttonStyle(.borderedProminent)
          .controlSize(.large).disabled(excerpt.isEmpty || loadingSource || store.busy || store.workspaceTransitioning)
          .accessibilityIdentifier("search.open-chat")
      }.frame(maxWidth: .infinity, alignment: .leading)
    }
  }

  private var results: some View {
    VStack(alignment: .leading, spacing: 16) {
      HStack(spacing: 12) {
        Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
        TextField("用一句话查找旧聊天", text: $store.search)
          .textFieldStyle(.plain).onSubmit(store.find).focused($focused)
          .accessibilityIdentifier("search.input")
        Button("搜索", action: store.find).buttonStyle(.borderedProminent).controlSize(.large)
          .disabled(store.busy || store.search.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
          .accessibilityIdentifier("search.submit")
      }.padding(.horizontal, 14).frame(minHeight: 46)
        .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      HStack(spacing: 12) {
        Label(store.currentIdentity?.name ?? "当前身份", systemImage: "person.crop.circle")
        Picker("项目", selection: $store.searchProject) {
          Text("所有项目").tag("")
          ForEach(store.projects) { Text($0.name).tag($0.id) }
        }.labelsHidden().fixedSize().accessibilityIdentifier("search.project")
        Picker("时间", selection: $store.searchDays) {
          Text("不限时间").tag(0); Text("最近七天").tag(7); Text("最近三十天").tag(30)
        }.labelsHidden().fixedSize().accessibilityIdentifier("search.time")
        Spacer()
        Button("检索设置…") { store.settingsSection = "聊天检索"; openSettings() }.buttonStyle(.borderless)
      }
      if let pending = store.indexStatus?.pending, pending > 0 {
        Text("\(pending) 段新内容正在整理，当前结果可能不完整。").padding(14)
          .frame(maxWidth: .infinity, alignment: .leading)
          .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 9))
      }
      HStack {
        Text("按词语与短语匹配").font(.headline)
        Spacer()
        Text("本地语义检索未开启").font(.caption).foregroundStyle(.secondary)
      }
      if let error = store.searchFailure {
        Label(error, systemImage: "exclamationmark.triangle")
      } else if store.searchedQuery != nil && store.hits.isEmpty {
        VStack(spacing: 14) {
          Label("没有找到相关聊天", systemImage: "magnifyingglass").font(.headline)
          Text("试试其他关键词，或移除项目和时间筛选。").foregroundStyle(.secondary)
          if !store.searchProject.isEmpty || store.searchDays != 0 {
            Button("清除筛选") { store.searchProject = ""; store.searchDays = 0 }
              .accessibilityIdentifier("search.clear-filters")
          } else {
            Button("修改关键词") { focused = true }
          }
        }.padding(24).frame(maxWidth: .infinity, minHeight: 170)
          .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 11))
        if let project = store.projects.first(where: { $0.id == store.searchProject }),
           !store.chats.contains(where: { $0.project == project.id && !$0.archived }) {
          VStack(alignment: .leading, spacing: 12) {
            Text(project.name).font(.headline)
            Text("这个项目还没有聊天。从一个问题开始，项目上下文会跟随新的对话。").foregroundStyle(.secondary)
            Button("开始聊天") { store.newChat(workspace: project.path) }.disabled(!project.available)
          }.padding(24).frame(maxWidth: .infinity, alignment: .leading)
            .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 11))
        }
      } else {
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 14) {
            ForEach(store.hits) { hit in
              VStack(alignment: .leading, spacing: 8) {
                Text(store.chats.first { $0.id == hit.chat }?.title ?? "聊天记录").font(.headline)
                Text([scope(hit), speaker(hit.role), timestamp(hit.time)].compactMap { $0 }.joined(separator: " · "))
                  .font(.subheadline).foregroundStyle(.secondary)
                Text(hit.text).lineLimit(4).textSelection(.enabled)
                HStack {
                  if !hit.matchedTerms.isEmpty {
                    Text("匹配：" + hit.matchedTerms.joined(separator: "、"))
                      .font(.caption).foregroundStyle(.secondary).lineLimit(2)
                  }
                  Spacer()
                  Button("查看原文…") {
                    preview = hit
                    excerpt = []
                    readSource(hit)
                  }.disabled(store.busy || store.creatingChat || store.switchingModel)
                    .accessibilityIdentifier("search.source.\(hit.id)")
                }
              }.padding(18).frame(maxWidth: .infinity, alignment: .leading)
                .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 11))
            }
          }
        }
      }
      Spacer(minLength: 0)
      Text("没有找到时，可以换一种说法或调整范围。").font(.caption).foregroundStyle(.secondary)
    }.onAppear { focused = true; store.reloadIndexStatus() }
      .onChange(of: store.searchProject) { _, _ in refreshFilter() }
      .onChange(of: store.searchDays) { _, _ in refreshFilter() }
  }

  private func refreshFilter() {
    store.hits = []
    store.searchedQuery = nil
    store.searchFailure = nil
    if !store.search.isEmpty { store.find() }
  }
}
