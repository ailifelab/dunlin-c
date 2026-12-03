import SwiftUI

struct QueuedMessagesView: View {
  @EnvironmentObject private var store: WorkspaceStore
  @State private var showsOverflow = false
  private let previewLimit = 3

  var body: some View {
    if let chat = store.selected, store.needsFollowupAcknowledgment(chat) {
      Button("核对上次排队") { store.resolveFollowupAcknowledgment(chat) }
        .disabled(store.followupSubmission(for: chat) != nil)
        .buttonStyle(.borderless).font(.caption).accessibilityIdentifier("chat.followups.resolve")
    }
    if let chat = store.selected, let queue = store.selectedFollowupQueue, queue.count > 0 {
      VStack(alignment: .leading, spacing: 5) {
        HStack(spacing: 6) {
          Label("已排队 \(queue.count) 条", systemImage: "list.bullet")
            .fontWeight(.medium).foregroundStyle(.secondary)
          Spacer(minLength: 0)
          if !store.selectedChatBusy && !store.selectedFollowupsChecking {
            Button("继续发送队列", action: store.continueQueuedFollowups)
              .disabled(!store.canContinueFollowups)
              .buttonStyle(.borderless)
              .accessibilityIdentifier("chat.followups.continue")
          }
        }
        if !store.selectedChatBusy && store.followupsAwaitRecovery {
          Text("前一轮等待恢复，队列已保留。").foregroundStyle(.secondary)
            .accessibilityIdentifier("chat.followups.awaitRecovery")
        }
        ForEach(queue.items.prefix(previewLimit)) { item in
          preview(item, chat: chat)
        }
        if queue.items.count > previewLimit {
          DisclosureGroup("其余 \(queue.items.count - previewLimit) 条", isExpanded: $showsOverflow) {
            ScrollView {
              LazyVStack(spacing: 4) {
                ForEach(queue.items.dropFirst(previewLimit)) { item in
                  preview(item, chat: chat)
                }
              }
            }
            .frame(height: min(96, CGFloat(queue.items.count - previewLimit) * 27))
            .padding(.top, 4)
          }
          .foregroundStyle(.secondary)
        }
      }
      .onChange(of: queue.items.count) { _, count in
        if count <= previewLimit { showsOverflow = false }
      }
      .font(.caption)
      .padding(8)
      .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 8))
      .accessibilityElement(children: .contain)
      .accessibilityIdentifier("chat.followups.pending")
    } else if !store.selectedChatBusy && !store.selectedFollowupsChecking,
              store.selectedFollowupQueue == nil, let chat = store.selected {
      Button("重新读取发送队列") { store.readFollowups(chat) }
        .buttonStyle(.borderless).font(.caption).accessibilityIdentifier("chat.followups.reload")
    }
  }

  private func preview(_ item: QueuedMessage, chat: String) -> some View {
    HStack(spacing: 8) {
      Text(item.preview)
        .lineLimit(1)
        .frame(maxWidth: .infinity, alignment: .leading)
        .help(item.preview)
      if item.attachmentCount > 0 {
        Label("\(item.attachmentCount)", systemImage: "paperclip")
          .foregroundStyle(.secondary)
          .accessibilityLabel("\(item.attachmentCount) 个附件")
      }
      Button("撤回") { store.withdrawFollowup(item, chat: chat) }
        .buttonStyle(.borderless)
        .foregroundStyle(.secondary)
        .fixedSize()
        .accessibilityIdentifier("chat.followups.withdraw.\(item.id)")
    }
    .padding(.horizontal, 8)
    .frame(minHeight: 24)
    .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 5))
  }
}
