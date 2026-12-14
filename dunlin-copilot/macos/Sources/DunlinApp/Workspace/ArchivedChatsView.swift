import SwiftUI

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
      Text("已归档").font(.title.weight(.semibold))
      Text("归档保留完整聊天记录。可以恢复，也可以选择多个聊天永久删除并清理缓存。")
        .foregroundStyle(.secondary)
      HStack(spacing: 12) {
        Button("全选") { selectedIDs = Set(archivedChats.map(\.id)) }
          .keyboardShortcut("a", modifiers: .command)
          .disabled(archivedChats.isEmpty || selectedIDs.count == archivedChats.count)
          .accessibilityIdentifier("archive.selectAll")
        Button("取消选择") { selectedIDs.removeAll() }
          .disabled(selectedIDs.isEmpty)
          .accessibilityIdentifier("archive.clearSelection")
        Text("已选择 \(selectedIDs.count) / \(archivedChats.count)")
          .foregroundStyle(.secondary)
          .accessibilityIdentifier("archive.selectionCount")
        Spacer()
        Button("删除所选（\(selectedChats.count)）…", role: .destructive) {
          deletion = DeletionReview(epoch: store.identityEpoch,
            identity: store.currentIdentity?.name ?? "当前身份", chats: selectedChats)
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
          )) { Text("选择聊天：" + chat.title) }
            .toggleStyle(.checkbox).labelsHidden()
            .accessibilityLabel("选择聊天：" + chat.title)
            .accessibilityIdentifier("archive.select." + chat.id)
          Text(chat.title).lineLimit(2).help(chat.title)
          Spacer()
          Button("恢复") { store.updateChat(chat, field: "archived", value: false) }
          Button("永久删除…", role: .destructive) { store.removeChat(chat) }
        }.padding(.vertical, 10)
      }
      .disabled(store.busy || store.workspaceTransitioning)
      .overlay {
        if archivedChats.isEmpty {
          ContentUnavailableView("没有已归档聊天", systemImage: "archivebox")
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
      ArchivedChatDeletionView(chats: plan.chats, identity: plan.identity,
        ownerEpoch: plan.epoch) { count in
        guard store.identityEpoch == plan.epoch else { return }
        selectedIDs.formIntersection(archivedChats.map(\.id))
        feedback = count == plan.chats.count
          ? "已删除 \(count) 个归档聊天。"
          : "已删除 \(count) 个聊天，\(plan.chats.count - count) 个未删除并已保留。请检查其运行或未决状态后重试。"
        deletion = nil
      }
    }
  }
}

private struct ArchivedChatDeletionView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chats: [Chat]
  let identity: String
  let ownerEpoch: Int64
  let completion: (Int) -> Void
  @State private var keepMemories = false

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text("永久删除所选 \(chats.count) 个归档聊天？").font(.title2.bold())
      Text("当前身份：\(identity)").foregroundStyle(.secondary)
      ScrollView {
        VStack(alignment: .leading, spacing: 8) {
          ForEach(chats) { chat in
            Text(chat.title).frame(maxWidth: .infinity, alignment: .leading)
          }
        }.padding(12)
      }
      .frame(height: min(CGFloat(chats.count) * 32 + 24, 180))
      .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      Text("此操作无法撤销。将清理以上聊天的消息、搜索索引、草稿、专属附件、文件快照和来源记忆。项目文件及已执行命令的效果会保留，其他聊天引用的内容也会保留。")
        .font(.callout)
      Toggle("保留原作用域中的全局或项目记忆", isOn: $keepMemories)
        .toggleStyle(.checkbox)
        .accessibilityIdentifier("archive.delete.keepMemories")
      Text("仍在运行的聊天会保留，删除后会显示实际结果。")
        .font(.callout).foregroundStyle(.secondary)
      HStack {
        SheetDismissButton("取消", dismiss: dismiss).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("archive.delete.cancel")
        Spacer()
        if store.deletingChats { ProgressView().controlSize(.small) }
        Button("永久删除 \(chats.count) 个聊天", role: .destructive) {
          guard store.identityEpoch == ownerEpoch else { return }
          store.deleteReviewedChats(chats, preserveMemories: keepMemories, completion: completion)
        }
        .disabled(store.busy || store.identityEpoch != ownerEpoch || store.workspaceTransitioning
          || store.creatingChat || store.attachmentInteraction || !store.chatCatalogLoaded)
        .accessibilityIdentifier("archive.delete.confirm")
      }.disabled(store.deletingChats)
    }
    .padding(28).frame(width: 590)
    .interactiveDismissDisabled(store.deletingChats)
  }
}
