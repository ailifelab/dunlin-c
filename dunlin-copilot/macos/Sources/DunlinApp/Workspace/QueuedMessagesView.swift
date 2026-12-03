import SwiftUI

struct QueuedMessagesView: View {
  @EnvironmentObject private var store: WorkspaceStore

  var body: some View {
    if let chat = store.selected, store.needsFollowupAcknowledgment(chat) {
      Button("核对上次排队") { store.resolveFollowupAcknowledgment(chat) }
        .disabled(store.followupSubmission(for: chat) != nil)
        .font(.caption).accessibilityIdentifier("chat.followups.resolve")
    }
    if let chat = store.selected, let queue = store.selectedFollowupQueue, queue.count > 0 {
      VStack(alignment: .leading, spacing: 4) {
        HStack {
          Text(queue.items.allSatisfy { $0.attachmentCount == 0 }
            ? "已排队 \(queue.count) 条文字消息" : "已排队 \(queue.count) 条消息")
          if !store.selectedChatBusy && !store.selectedFollowupsChecking {
            Button("继续发送队列", action: store.continueQueuedFollowups)
              .disabled(!store.canContinueFollowups)
              .accessibilityIdentifier("chat.followups.continue")
          }
        }
        if !store.selectedChatBusy && store.followupsAwaitRecovery {
          Text("前一轮等待恢复，队列已保留。").accessibilityIdentifier("chat.followups.awaitRecovery")
        }
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 4) {
            ForEach(queue.items) { item in
              HStack {
                Text(item.preview).lineLimit(2)
                if item.attachmentCount > 0 {
                  Label("\(item.attachmentCount)", systemImage: "paperclip")
                    .accessibilityLabel("\(item.attachmentCount) 个附件")
                }
                Spacer()
                Button("撤回") { store.withdrawFollowup(item, chat: chat) }
                  .accessibilityIdentifier("chat.followups.withdraw.\(item.id)")
              }
            }
          }
        }.frame(maxHeight: 100)
      }.font(.caption).accessibilityIdentifier("chat.followups.pending")
    } else if !store.selectedChatBusy && !store.selectedFollowupsChecking,
              store.selectedFollowupQueue == nil, let chat = store.selected {
      Button("重新读取发送队列") { store.readFollowups(chat) }
        .font(.caption).accessibilityIdentifier("chat.followups.reload")
    }
  }
}
