import SwiftUI

private struct FollowupEditorSelection: Identifiable {
  let id = UUID()
  let chat: String
  let epoch: Int64
  let item: QueuedMessage
}

struct QueuedMessagesView: View {
  @EnvironmentObject private var store: WorkspaceStore
  @State private var showsOverflow = false
  @State private var editor: FollowupEditorSelection?
  private let previewLimit = 3

  var body: some View {
    Group {
      if let chat = store.selected, store.needsFollowupAcknowledgment(chat) {
        Button("核对上次排队") { store.resolveFollowupAcknowledgment(chat) }
          .disabled(store.followupSubmission(for: chat) != nil)
          .buttonStyle(.borderless).font(.caption).accessibilityIdentifier("chat.followups.resolve")
      }
      if let chat = store.selected, let queue = store.selectedFollowupQueue, queue.count > 0 {
        VStack(alignment: .leading, spacing: 8) {
          HStack(spacing: 8) {
            Label("待发送 · \(queue.count) 条", systemImage: "list.bullet")
              .fontWeight(.medium)
            Spacer(minLength: 0)
            Button("刷新") { store.readFollowups(chat) }
              .disabled(store.isEditingFollowup(in: chat))
              .accessibilityIdentifier("chat.followups.refresh")
            if !store.selectedChatBusy && !store.selectedFollowupsChecking {
              Button("继续发送队列", action: store.continueQueuedFollowups)
                .disabled(!store.canContinueFollowups || store.isEditingFollowup(in: chat))
                .accessibilityIdentifier("chat.followups.continue")
            }
          }.buttonStyle(.borderless)
          if let reason = store.followupPauseReason {
            Text(reason).foregroundStyle(.secondary)
              .accessibilityIdentifier("chat.followups.awaitRecovery")
          } else if store.selectedChatBusy {
            Text("当前回合结算后按顺序发送；遇到未决失败、停止或预算暂停时保留。")
              .foregroundStyle(.secondary)
          }
          ForEach(queue.items.prefix(previewLimit)) { item in
            preview(item, chat: chat)
          }
          if queue.items.count > previewLimit {
            DisclosureGroup("其余 \(queue.items.count - previewLimit) 条", isExpanded: $showsOverflow) {
              LazyVStack(spacing: 6) {
                ForEach(queue.items.dropFirst(previewLimit)) { item in
                  preview(item, chat: chat)
                }
              }.padding(.top, 6)
            }.foregroundStyle(.secondary)
          }
        }
        .onChange(of: queue.items.count) { _, count in
          if count <= previewLimit { showsOverflow = false }
        }
        .font(.callout)
        .padding(12)
        .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 10))
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("chat.followups.pending")
      } else if !store.selectedChatBusy && !store.selectedFollowupsChecking,
                store.selectedFollowupQueue == nil, let chat = store.selected {
        Button("重新读取发送队列") { store.readFollowups(chat) }
          .buttonStyle(.borderless).font(.caption).accessibilityIdentifier("chat.followups.reload")
      }
    }
    .sheet(item: $editor) { target in
      QueuedMessageEditor(item: target.item, chat: target.chat, epoch: target.epoch)
        .environmentObject(store)
    }
    .onChange(of: store.selected) { _, _ in editor = nil }
    .onChange(of: store.identityEpoch) { _, _ in editor = nil }
  }

  private func preview(_ item: QueuedMessage, chat: String) -> some View {
    HStack(alignment: .top, spacing: 8) {
      Text(item.preview)
        .lineLimit(2)
        .frame(maxWidth: .infinity, alignment: .leading)
        .help(item.text ?? item.preview)
      if item.attachmentCount > 0 {
        Label("\(item.attachmentCount)", systemImage: "paperclip")
          .foregroundStyle(.secondary)
          .accessibilityLabel("\(item.attachmentCount) 个附件")
      }
      Button("编辑") {
        guard item.text != nil, item.version != nil else { return }
        editor = FollowupEditorSelection(chat: chat, epoch: store.identityEpoch, item: item)
      }
      .disabled(item.text == nil || item.version == nil || store.isEditingFollowup(in: chat))
      .help("编辑完整待发正文，保留队列位置、附件和原回合归属。")
      .accessibilityIdentifier("chat.followups.edit.\(item.id)")
      Button("撤回") { store.withdrawFollowup(item, chat: chat) }
        .disabled(store.isEditingFollowup(in: chat))
        .foregroundStyle(.secondary)
        .accessibilityIdentifier("chat.followups.withdraw.\(item.id)")
    }
    .buttonStyle(.borderless)
    .padding(8)
    .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 6))
  }
}

private struct QueuedMessageEditor: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let item: QueuedMessage
  let chat: String
  let epoch: Int64
  @State private var text: String
  @State private var saving = false
  @State private var error: String?

  init(item: QueuedMessage, chat: String, epoch: Int64) {
    self.item = item
    self.chat = chat
    self.epoch = epoch
    _text = State(initialValue: item.text ?? "")
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("编辑待发消息").font(.headline)
      Text("只修改正文，保留原队列位置和附件。消息如已送达，不会覆盖或重新发送。")
        .font(.callout).foregroundStyle(.secondary)
      TextEditor(text: $text)
        .font(.system(size: store.generalPreferences.textSize.points))
        .frame(minHeight: 180, idealHeight: 260, maxHeight: 380)
        .disabled(saving)
        .accessibilityIdentifier("chat.followups.editor.text")
      HStack {
        Text("\(text.utf8.count) / 65536 字节").font(.caption).foregroundStyle(.secondary)
        Spacer()
        if item.attachmentCount > 0 { Label("保留 \(item.attachmentCount) 个附件", systemImage: "paperclip") }
      }
      if let error { Text(error).foregroundStyle(.red).font(.callout) }
      HStack {
        Spacer()
        SheetDismissButton("取消", dismiss: dismiss).keyboardShortcut(.cancelAction).disabled(saving)
        Button(saving ? "正在保存…" : "保存编辑") {
          saving = true
          error = nil
          store.editFollowup(item, chat: chat, epoch: epoch, text: text) { issue in
            saving = false
            if let issue { error = issue } else { dismiss() }
          }
        }
        .buttonStyle(.borderedProminent)
        .disabled(saving || item.text == nil || item.version == nil || text == item.text
          || text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
          || text.utf8.count > 65536 || text.utf8.contains(0)
          || store.selected != chat || store.identityEpoch != epoch)
        .keyboardShortcut(.return, modifiers: .command)
        .accessibilityIdentifier("chat.followups.editor.save")
      }
    }
    .padding(20)
    .frame(minWidth: 460, idealWidth: 560, maxWidth: 680)
    .interactiveDismissDisabled(saving)
  }
}
