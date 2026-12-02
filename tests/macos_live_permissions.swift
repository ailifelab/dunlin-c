@testable import Dunlin_Copilot
import Foundation

@main struct LivePermissionsFixture {
  @MainActor static func main() async throws {
    let store = WorkspaceStore()
    let root = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)

    func wait(_ label: String, _ ready: () -> Bool) async {
      for _ in 0..<240 {
        if ready() { return }
        try? await Task.sleep(for: .milliseconds(50))
      }
      fatalError("Timed out waiting for \(label): \(store.error)")
    }

    func select(_ chat: String) async {
      let previous = store.selected
      precondition(store.openChat(chat))
      store.selectChat(from: previous, to: chat)
      await wait("selected model for \(chat)") {
        store.selected == chat && store.profileID == "owned-model" && store.attachmentsLoaded
      }
    }

    func start(_ prompt: String) async -> LivePermissionSelection {
      store.run(input: prompt)
      await wait("held request \(prompt)") {
        store.livePermissionSelection != nil &&
          FileManager.default.fileExists(atPath: root.appendingPathComponent(prompt + ".held").path)
      }
      let target = store.livePermissionSelection!
      precondition(target.mode == "request")
      return target
    }

    func release(_ prompt: String) throws {
      try Data().write(to: root.appendingPathComponent(prompt + ".release"))
    }

    await wait("owned chats and model") {
      store.configurationReady && !store.busy && store.chats.contains { $0.id == "alpha" }
    }
    await select("alpha")
    let alpha = await start("alpha")
    store.switchLivePermissions("agent", for: alpha)
    precondition(store.livePermissionSelection?.mode == "agent")

    await select("beta")
    let beta = await start("beta")
    store.switchLivePermissions("full-access", for: alpha)
    let wrongIdentity = LivePermissionSelection(chat: beta.chat, epoch: beta.epoch - 1,
                                                run: beta.run, mode: beta.mode)
    store.switchLivePermissions("full-access", for: wrongIdentity)
    precondition(store.livePermissionSelection?.mode == "request")
    store.switchLivePermissions("full-access", for: beta)
    precondition(store.livePermissionSelection?.mode == "full-access")

    try release("alpha")
    try release("beta")
    await wait("both runs returned") { !store.busy }
    precondition(store.livePermissionSelection == nil)

    await select("alpha")
    let again = await start("again")
    precondition(again.run != alpha.run)
    store.switchLivePermissions("full-access", for: alpha)
    precondition(store.livePermissionSelection?.mode == "request")
    store.switchLivePermissions("agent", for: again)
    try release("again")
    await wait("fresh run returned") { !store.busy }
    precondition(store.livePermissionSelection == nil)
    print("PASS production native store rejects cross-chat, wrong-identity and stale run controls")
  }
}
