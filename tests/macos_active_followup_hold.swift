import AppKit
import Foundation

@main struct ActiveFollowupHoldFixture {
  @MainActor static func main() async throws {
    NSApplication.shared.setActivationPolicy(.prohibited)
    let store = WorkspaceStore()
    let args = CommandLine.arguments
    let root = URL(fileURLWithPath: args[1], isDirectory: true)
    let scenario = args[2]
    func wait(_ label: String, _ predicate: () -> Bool) async throws {
      for _ in 0..<250 {
        if predicate() { return }
        try await Task.sleep(for: .milliseconds(40))
      }
      print("FAIL \(label): \(store.error)")
      exit(1)
    }
    try await wait("open isolated chat") { store.configurationReady && store.chats.contains { $0.id == "running" } }
    let previous = store.selected
    precondition(store.openChat("running"))
    store.selectChat(from: previous, to: "running")
    try await wait("read owned queue") { store.selectedFollowupQueue != nil && store.attachmentsLoaded }
    if scenario == "cross-chat" {
      store.editDraft("First turn.")
      try await wait("initial send") { store.canSendMessage }
      store.send()
      try await wait("held first request") {
        FileManager.default.fileExists(atPath: root.appendingPathComponent("held").path)
      }
      store.editDraft("Queued text.")
      store.send()
      try await wait("queue retained") { store.selectedFollowupQueue?.count == 1 && store.draft.isEmpty }
      precondition(store.openChat("other"))
      try await wait("other draft loaded") { store.draft == "Earlier draft." }
      store.editDraft("Other chat unsent draft.")
      store.jumpToMessage = 123
      try Data().write(to: root.appendingPathComponent("release"))
      try await wait("automatic follow-up with another chat selected") {
        FileManager.default.fileExists(atPath: root.appendingPathComponent("held-followup").path)
      }
      precondition(store.selected == "other" && store.jumpToMessage == 123)
      try await Task.sleep(for: .milliseconds(500))
      precondition(store.draft == "Other chat unsent draft.")
      try Data().write(to: root.appendingPathComponent("release-followup"))
      try await wait("follow-up ended") { !store.isChatRunning("running") }
      print("PASS automatic drain preserved another chat's draft and scroll target")
      return
    }
    if scenario == "cold" {
      precondition(store.selectedFollowupQueue?.count == 1)
      precondition(store.queuedAttachments.map(\.name) == ["unsent.txt"])
      try await Task.sleep(for: .milliseconds(350))
      precondition(!store.selectedChatBusy && store.canContinueFollowups)
      store.continueQueuedFollowups()
    } else {
      store.editDraft("First turn.")
      try await wait("initial send") { store.canSendMessage }
      store.send()
      precondition(store.selectedChatBusy && store.livePermissionSelection == nil)
      store.stageFuturePermission("full-access", chat: "running", epoch: store.identityEpoch)
      try await wait("first request held") {
        store.livePermissionSelection != nil
          && FileManager.default.fileExists(atPath: root.appendingPathComponent("held").path)
      }
      precondition(store.livePermissionSelection?.mode == "request")
      store.editDraft("/goal keep this command")
      precondition(!store.canSendMessage)
      store.editDraft("Queued text.")
      precondition(store.canSendMessage)
      store.send()
      try await wait("durable send") { store.selectedFollowupQueue?.count == 1 && store.draft.isEmpty }
      store.editDraft("New unsent draft.")
      if scenario == "stop" { store.stopSelectedChat() }
      try Data().write(to: root.appendingPathComponent("release"))
      if scenario == "stop" {
        try await wait("held queue after Stop") {
          !store.selectedChatBusy && !store.selectedFollowupsChecking && store.canContinueFollowups
        }
        try await Task.sleep(for: .milliseconds(350))
        precondition(store.selectedFollowupQueue?.count == 1 && store.draft == "New unsent draft.")
        print("PASS stop held retained text and preserved a newer draft")
        return
      }
      // The admitted first turn fails with a known 401 and has no open
      // tool effects. The queue must advance without clicking Continue.
      try await wait("staged setting applied to next fresh turn") { store.livePermissionSelection?.mode == "full-access" }
      try Data().write(to: root.appendingPathComponent("release-followup"))
    }
    try await wait("follow-up completed") {
      !store.selectedChatBusy && !store.selectedFollowupsChecking && store.selectedFollowupQueue?.count == 0
    }
    precondition(store.draft == "New unsent draft.")
    if scenario == "cold" {
      precondition(store.queuedAttachments.map(\.name) == ["unsent.txt"])
    }
    print("PASS \(scenario) kept exact queued text and preserved the newer draft, newer draft preserved")
  }
}
