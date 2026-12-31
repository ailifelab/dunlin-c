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
  @State private var refreshing: UUID?
  @State private var editor: FollowupEditorSelection?
  private let previewLimit = 3

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      if let chat = store.selected, store.needsFollowupAcknowledgment(chat) {
        Button(appText("queued_messages.check_last_queue_1ff1b990b")) { store.resolveFollowupAcknowledgment(chat) }
          .disabled(store.followupSubmission(for: chat) != nil)
          .buttonStyle(.borderless).font(.caption).accessibilityIdentifier("chat.followups.resolve")
      }
      if let chat = store.selected, let queue = store.selectedFollowupQueue, queue.count > 0 {
        VStack(alignment: .leading, spacing: 8) {
          HStack(spacing: 8) {
            Label(appText("queued_messages.sent_464f71df4", "\(queue.count)"), systemImage: "list.bullet")
              .fontWeight(.medium)
            Spacer(minLength: 0)
            Button(appText("common.refresh")) { store.readFollowups(chat) }
              .disabled(store.isEditingFollowup(in: chat))
              .accessibilityIdentifier("chat.followups.refresh")
            if !store.selectedChatBusy && !store.selectedFollowupsChecking {
              Button(appText("queued_messages.continue_queue_8739619a8"), action: store.continueQueuedFollowups)
                .disabled(!store.canContinueFollowups || store.isEditingFollowup(in: chat))
                .accessibilityIdentifier("chat.followups.continue")
            }
          }.buttonStyle(.borderless)
          if !store.selectedChatBusy && (!store.selectedProjectReferences.isEmpty || store.reincludeSelections[chat] != nil) {
            Text(appText("queued_messages.continuing_manually_selected_5f9a20c09"))
              .foregroundStyle(.secondary).accessibilityIdentifier("chat.followups.references")
          }
          if let reason = store.followupPauseReason {
            Text(reason).foregroundStyle(.secondary)
              .accessibilityIdentifier("chat.followups.awaitRecovery")
          } else if store.selectedChatBusy {
            Text(appText("queued_messages.send_them_sequentially_after_703326566"))
              .foregroundStyle(.secondary)
          }
          ForEach(queue.items.prefix(previewLimit)) { item in
            preview(item, chat: chat)
          }
          if queue.items.count > previewLimit {
            DisclosureGroup(appText("queued_messages.remaining_2863523a7", "\(queue.items.count - previewLimit)"), isExpanded: $showsOverflow) {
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
        Button(appText("queued_messages.reread_send_queue_91e100903")) { store.readFollowups(chat) }
          .buttonStyle(.borderless).font(.caption).accessibilityIdentifier("chat.followups.reload")
      }
    }
    // Command 可在空队列上直接插入。只在显示聊天时核对，不主动派发或自动续跑。
    .task(id: store.identityEpoch) {
      guard let chat = store.selected else { return }
      let epoch = store.identityEpoch
      refreshing = nil
      while !Task.isCancelled && store.selected == chat && store.identityEpoch == epoch {
        if refreshing == nil && !store.guestLocked && !store.terminating && store.pendingIdentitySwitch == nil
          && !store.selectedFollowupsChecking && !store.isEditingFollowup(in: chat)
          && store.followupSubmission(for: chat) == nil && store.handle != nil {
          let id = UUID()
          refreshing = id
          store.readFollowups(chat) { _ in
            if refreshing == id { refreshing = nil }
          }
        }
        do { try await Task.sleep(for: .seconds(2)) } catch { return }
      }
    }
    .sheet(item: $editor) { target in
      QueuedMessageEditor(item: target.item, chat: target.chat, epoch: target.epoch)
        .environmentObject(store)
    }
    .onChange(of: store.selected) { _, _ in editor = nil }
    .onChange(of: store.identityEpoch) { _, _ in editor = nil; showsOverflow = false }
    .onChange(of: store.handle.map(ObjectIdentifier.init)) { _, _ in refreshing = nil; editor = nil }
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
          .accessibilityLabel(appText("queued_messages.annexes_93629dda0", "\(item.attachmentCount)"))
      }
      Button(appText("agent_collaboration.edit_051836569")) {
        guard item.text != nil, item.version != nil else { return }
        editor = FollowupEditorSelection(chat: chat, epoch: store.identityEpoch, item: item)
      }
      .disabled(item.text == nil || item.version == nil || store.isEditingFollowup(in: chat))
      .help(appText("queued_messages.edit_full_text_08f2a4adf"))
      .accessibilityIdentifier("chat.followups.edit.\(item.id)")
      Button(appText("queued_messages.withdrawn_6b5819895")) { store.withdrawFollowup(item, chat: chat) }
        .disabled(item.version == nil || store.isEditingFollowup(in: chat))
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
      Text(appText("queued_messages.edit_pending_messages_2b39ba873")).font(.headline)
      Text(appText("queued_messages.change_text_only_bed29e9b8"))
        .font(.callout).foregroundStyle(.secondary)
      TextEditor(text: $text)
        .font(.system(size: store.generalPreferences.textSize.points))
        .frame(minHeight: 180, idealHeight: 260, maxHeight: 380)
        .disabled(saving)
        .accessibilityIdentifier("chat.followups.editor.text")
      HStack {
        Text(appText("queued_messages.bytes_f668d509d", "\(text.utf8.count)")).font(.caption).foregroundStyle(.secondary)
        Spacer()
        if item.attachmentCount > 0 { Label(appText("queued_messages.attachments_retained_c076aec78", "\(item.attachmentCount)"), systemImage: "paperclip") }
      }
      if let error { Text(error).foregroundStyle(.red).font(.callout) }
      HStack {
        Spacer()
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss).keyboardShortcut(.cancelAction).disabled(saving)
        Button(saving ? appText("remote_hosts_settings.saving_6bdb44350") : appText("queued_messages.save_edit_9244075bb")) {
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
