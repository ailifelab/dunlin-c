import SwiftUI

struct ReviewedChat: Identifiable {
  let chat: Chat
  let stamp: String
  let exclusiveBytes: Int64
  var id: String { chat.id }
}

extension WorkspaceStore {
  // 各批量入口共享只读预览。不可核对的行保持在原处，不因之后恢复空闲而加入本次确认。
  func reviewChatDeletions(_ candidates: [Chat], completion: @escaping ([ReviewedChat]) -> Void) {
    let epoch = identityEpoch
    var eligible: [ReviewedChat] = []
    func next(_ index: Int) {
      guard epoch == identityEpoch else { return }
      guard index < candidates.count else { completion(eligible); return }
      let row = candidates[index]
      workspaceRequest(["op": "chats.cleanup.preview", "id": row.id, "review": true],
                       as: ChatCleanupPreview.self) { reply in
        guard epoch == self.identityEpoch else { return }
        if reply.ok, let data = reply.data, data.canDelete == true, let stamp = data.review,
           !self.isChatRunning(row.id), self.chats.contains(row) {
          eligible.append(ReviewedChat(chat: row, stamp: stamp, exclusiveBytes: data.exclusiveBytes))
        }
        next(index + 1)
      }
    }
    next(0)
  }

  func deleteReviewedChats(_ reviewed: [ReviewedChat], preserveMemories: Bool = false,
                           completion: @escaping (Int) -> Void) {
    let stamps = Dictionary(reviewed.map { ($0.id, $0.stamp) }, uniquingKeysWith: { first, _ in first })
    deleteReviewedChats(reviewed.map(\.chat), preserveMemories: preserveMemories, reviews: stamps, completion: completion)
  }
}

struct ArchivedChatsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var selectedIDs: Set<String> = []
  @State private var deletion: DeletionReview?
  @State private var feedback = ""

  private struct DeletionReview: Identifiable {
    let id = UUID()
    let epoch: Int64
    let identity: String
    let chats: [Chat]
  }

  private var archivedChats: [Chat] { store.chats.filter(\.archived) }
  private var selectedChats: [Chat] { archivedChats.filter { selectedIDs.contains($0.id) } }

  var body: some View {
    VStack(alignment: .leading, spacing: 24) {
      Text(appText("archived_chats.archived_82395d423")).font(.title.weight(.semibold))
      Text(appText("archived_chats.archive_keep_full_chat_e442a9091"))
        .foregroundStyle(.secondary)
      HStack(spacing: 12) {
        Button(appText("archived_chats.select_all_3a5040b68")) { selectedIDs = Set(archivedChats.map(\.id)) }
          .keyboardShortcut("a", modifiers: .command)
          .disabled(archivedChats.isEmpty || selectedIDs.count == archivedChats.count)
          .accessibilityIdentifier("archive.selectAll")
        Button(appText("archived_chats.unselect_74966e20d")) { selectedIDs.removeAll() }
          .disabled(selectedIDs.isEmpty)
          .accessibilityIdentifier("archive.clearSelection")
        Text(appText("archived_chats.selected_2090a2c42", "\(selectedIDs.count)", "\(archivedChats.count)"))
          .foregroundStyle(.secondary)
          .accessibilityIdentifier("archive.selectionCount")
        Spacer()
        Button(appText("archived_chats.delete_selected_c0c5a08fb", "\(selectedChats.count)"), role: .destructive) {
          deletion = DeletionReview(epoch: store.identityEpoch,
            identity: store.currentIdentity?.name ?? appText("skills.identity_febfae60a"), chats: selectedChats)
        }
        .disabled(selectedChats.isEmpty)
        .accessibilityIdentifier("archive.deleteSelected")
      }.disabled(store.busy || store.workspaceTransitioning || !store.chatCatalogLoaded)
      if !feedback.isEmpty {
        Text(feedback).font(.callout).textSelection(.enabled)
          .accessibilityIdentifier("archive.deleteResult")
      }
      List(archivedChats) { chat in
        HStack {
          Toggle(isOn: Binding(
            get: { selectedIDs.contains(chat.id) },
            set: { if $0 { selectedIDs.insert(chat.id) } else { selectedIDs.remove(chat.id) } }
          )) { Text(appText("archived_chats.select_chat_d5ea924a1") + chat.title) }
            .toggleStyle(.checkbox).labelsHidden()
            .accessibilityLabel(appText("archived_chats.select_chat_d5ea924a1") + chat.title)
            .accessibilityIdentifier("archive.select." + chat.id)
          Text(chat.title).lineLimit(2).help(chat.title)
          Spacer()
          Button(appText("local_index_controls.restore_e0534b8a4")) { store.updateChat(chat, field: "archived", value: false) }
          Button(appText("identity.delete_permanently_0c6742d6c"), role: .destructive) { store.removeChat(chat) }
        }.padding(.vertical, 10)
      }
      .disabled(store.busy || store.workspaceTransitioning)
      .overlay {
        if archivedChats.isEmpty {
          ContentUnavailableView(appText("archived_chats.archived_chat_b6baa08df"), systemImage: "archivebox")
        }
      }
    }
    .padding(32)
    .onChange(of: archivedChats.map(\.id)) { _, ids in
      selectedIDs.formIntersection(ids)
    }
    .onChange(of: store.identityEpoch) { _, _ in
      selectedIDs.removeAll()
      deletion = nil
      feedback = ""
    }
    .sheet(item: $deletion) { plan in
      ArchivedChatDeletionView(selected: plan.chats, identity: plan.identity,
        ownerEpoch: plan.epoch) { count in
        guard store.identityEpoch == plan.epoch else { return }
        selectedIDs.formIntersection(archivedChats.map(\.id))
        feedback = count == plan.chats.count
          ? appText("archived_chats.deleted_archived_chats_d0aab9055", "\(count)")
          : appText("archived_chats.chats_deleted_9515235c5", "\(count)", "\(plan.chats.count - count)")
        deletion = nil
      }
    }
  }
}

private struct ArchivedChatDeletionView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let selected: [Chat]
  @State private var chats: [ReviewedChat] = []
  @State private var loaded = false
  let identity: String
  let ownerEpoch: Int64
  var archivedOnly = true
  let completion: (Int) -> Void
  @State private var keepMemories = false
  private var prefix: String { archivedOnly ? "archive.delete." : "batch.delete." }

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text(archivedOnly ? appText("archived_chats.permanently_delete_selected_archived_ch_f4958a045")
           : appText("chat_batch.confirm")).font(.title2.bold())
      Text(appText("archived_chats.status_1421f6bf1", "\(identity)")).foregroundStyle(.secondary)
      if !loaded { ProgressView(appText("archived_chats.checking_selected_chats_dd7da5b21")) }
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 8) {
          ForEach(chats) { chat in
            ChatBatchLabel(chat: chat.chat).accessibilityIdentifier(prefix + "row." + chat.id)
          }
        }.padding(12)
      }
      .frame(height: min(CGFloat(chats.count) * 58 + 24, 180))
      .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      Text(appText("archived_chats.operation_revoked_831c8e960"))
        .font(.callout)
      Toggle(appText("archived_chats.keep_global_project_memory_1d6fd77b3"), isOn: $keepMemories)
        .toggleStyle(.checkbox)
        .accessibilityIdentifier(prefix + "keepMemories")
      Text(loaded ? appText("chat_batch.review", "\(chats.count)", "\(selected.count - chats.count)")
           : appText("archived_chats.chats_still_running_259a6dd5a", "\(selected.count)"))
        .font(.callout).foregroundStyle(.secondary)
        .accessibilityIdentifier(prefix + "summary")
      HStack {
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier(prefix + "cancel")
        Spacer()
        if store.deletingChats { ProgressView().controlSize(.small) }
        Button(appText("archived_chats.delete_chats_permanently_e98f5cdea", "\(chats.count)"), role: .destructive) {
          guard store.identityEpoch == ownerEpoch else { return }
          store.deleteReviewedChats(chats, preserveMemories: keepMemories, completion: completion)
        }
        .disabled(!loaded || chats.isEmpty || store.busy || store.identityEpoch != ownerEpoch || store.workspaceTransitioning
          || store.creatingChat || store.attachmentInteraction || !store.chatCatalogLoaded)
        .accessibilityIdentifier(prefix + "confirm")
      }.disabled(store.deletingChats)
    }
    .padding(28).frame(width: 590)
    .interactiveDismissDisabled(store.deletingChats)
    .onAppear {
      guard store.identityEpoch == ownerEpoch else { return }
      store.reviewChatDeletions(selected) { chats = $0; loaded = true }
    }
  }
}

struct ChatBatchScope: Identifiable {
  let id = UUID()
  let epoch: Int64
  let project: String?
  let initial: Chat?
}

private struct ChatBatchLabel: View {
  @EnvironmentObject var store: WorkspaceStore
  let chat: Chat

  var body: some View {
    let project = chat.project.isEmpty ? appText("chat_batch.no_project")
      : store.projects.first(where: { $0.id == chat.project })?.name ?? chat.project
    VStack(alignment: .leading, spacing: 3) {
      HStack(spacing: 5) {
        if chat.pinned { Image(systemName: "pin.fill").foregroundStyle(.secondary) }
        Text(chat.title).lineLimit(2).help(chat.title)
      }
      HStack(spacing: 8) {
        Text(project).lineLimit(1).truncationMode(.middle).help(project)
        if let updated = chat.updated {
          Text(Date(timeIntervalSince1970: Double(updated)), format: .dateTime.year().month().day().hour().minute())
            .fixedSize()
        }
        Text(String(chat.id.suffix(8))).monospacedDigit().help(chat.id)
      }.font(.caption).foregroundStyle(.secondary)
    }
    .frame(maxWidth: .infinity, alignment: .leading)
  }
}

struct ChatBatchView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let scope: ChatBatchScope
  private struct Review: Identifiable {
    let id = UUID()
    let chats: [Chat]
  }
  @State private var review: Review?
  @State private var project: String
  @State private var search = ""
  @State private var selected: Set<Chat> = []
  @State private var feedback = ""

  init(scope: ChatBatchScope) {
    self.scope = scope
    _project = State(initialValue: scope.project ?? "*")
  }

  private func selectable(_ chat: Chat) -> Bool {
    !chat.active && !store.isChatRunning(chat.id)
  }

  private func reset() {
    selected.removeAll()
    feedback = ""
  }

  private var current: Bool {
    store.identityEpoch == scope.epoch && store.chatCatalogLoaded && !store.workspaceTransitioning
  }

  var body: some View {
    // 只为当前可见结果生成确认清单。切换筛选条件不夹带之前勾选的内容。
    let query = search.trimmingCharacters(in: .whitespacesAndNewlines)
    let rows = store.chats.filter {
      !$0.archived && (project == "*" || $0.project == project)
        && (query.isEmpty || $0.title.localizedStandardContains(query))
    }
    let eligible = rows.filter(selectable)
    let chosen = eligible.filter { selected.contains($0) }
    VStack(alignment: .leading, spacing: 14) {
      HStack {
        Text(appText("chat_batch.manage")).font(.title2.bold())
        Spacer()
        SheetDismissButton(appText("chat_batch.done"), dismiss: dismiss)
          .keyboardShortcut(.cancelAction).accessibilityIdentifier("batch.done")
      }
      HStack(spacing: 12) {
        Picker(appText("common.project"), selection: $project) {
          Text(appText("chat_batch.all")).tag("*")
          Text(appText("chat_batch.no_project")).tag("")
          ForEach(store.projects) { Text($0.name).tag($0.id) }
        }.labelsHidden().frame(maxWidth: 220).accessibilityIdentifier("batch.project")
        TextField(appText("chat_batch.search"), text: $search)
          .textFieldStyle(.roundedBorder).accessibilityIdentifier("batch.search")
      }
      HStack(spacing: 12) {
        Button(appText("chat_batch.select_visible")) { selected = Set(eligible) }
          .disabled(eligible.isEmpty || eligible.count == chosen.count)
          .accessibilityIdentifier("batch.selectAll")
        Button(appText("archived_chats.unselect_74966e20d")) { reset() }
          .disabled(chosen.isEmpty).accessibilityIdentifier("batch.clear")
        Spacer()
        Text(appText("archived_chats.selected_2090a2c42", "\(chosen.count)", "\(rows.count)"))
          .font(.callout).foregroundStyle(.secondary).accessibilityIdentifier("batch.count")
      }
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 0) {
          ForEach(rows) { chat in
            let enabled = selectable(chat)
            HStack(spacing: 12) {
              Toggle(isOn: Binding(get: { enabled && selected.contains(chat) }, set: { value in
                if value && selectable(chat) { selected.insert(chat) } else { selected.remove(chat) }
              })) { ChatBatchLabel(chat: chat).contentShape(Rectangle()) }
                .toggleStyle(.checkbox).disabled(!enabled)
                .accessibilityLabel(chat.title).accessibilityIdentifier("batch.select." + chat.id)
              if !enabled {
                Label(appText("chat_batch.protected"), systemImage: "lock")
                  .font(.caption).foregroundStyle(.secondary)
              }
            }.padding(.vertical, 10)
            Divider()
          }
        }.padding(.horizontal, 12)
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
      .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      .overlay {
        if rows.isEmpty { ContentUnavailableView(appText("chat_batch.empty"), systemImage: "bubble.left") }
      }
      HStack(spacing: 16) {
        Text(feedback.isEmpty ? appText("chat_batch.hint") : feedback)
          .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
          .accessibilityIdentifier("batch.result")
        Spacer()
        Button(appText("archived_chats.delete_selected_c0c5a08fb", "\(chosen.count)"), role: .destructive) {
          guard current, !chosen.isEmpty else { return }
          review = Review(chats: chosen)
        }
        .disabled(!current || chosen.isEmpty || store.creatingChat || store.attachmentInteraction)
        .accessibilityIdentifier("batch.deleteSelected")
      }
    }
    .padding(24).frame(width: 660, height: 530)
    .disabled(store.deletingChats).interactiveDismissDisabled(store.deletingChats)
    .onChange(of: search) { _, _ in reset() }
    .onChange(of: project) { _, _ in reset() }
    .onChange(of: store.identityEpoch) { _, _ in review = nil; dismiss() }
    .onAppear {
      if let chat = scope.initial, selectable(chat), rows.contains(chat) { selected.insert(chat) }
    }
    .sheet(item: $review) { request in
      ArchivedChatDeletionView(selected: request.chats,
        identity: store.currentIdentity?.name ?? appText("skills.identity_febfae60a"),
        ownerEpoch: scope.epoch, archivedOnly: false) { count in
          guard store.identityEpoch == scope.epoch else { return }
          selected.removeAll()
          feedback = appText("chat_batch.result", "\(count)", "\(request.chats.count - count)")
          review = nil
        }
    }
  }
}
