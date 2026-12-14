import AppKit
import CDesktop
import Foundation

@main struct SettingsPreferencesFixture {
  struct Mode: Decodable { let mode: String }
  @MainActor static func main() async throws {
    NSApplication.shared.setActivationPolicy(.prohibited)
    let store = WorkspaceStore()
    func wait(_ label: String, _ ready: () -> Bool) async throws {
      for _ in 0..<300 {
        if ready() { return }
        try await Task.sleep(for: .milliseconds(40))
      }
      fatalError("Timed out \(label): \(store.error)")
    }
    func newChat() async -> String {
      await withCheckedContinuation { result in store.newChat { result.resume(returning: $0!) } }
    }
    func permission(_ chat: String) async -> String {
      let response: WorkspaceReply<Mode> = await withCheckedContinuation { result in
        store.workspaceRequest(["op":"permissions.get", "chat":chat], as: Mode.self) { result.resume(returning:$0) }
      }
      precondition(response.ok); return response.data!.mode
    }
    try await wait("ready") { store.configurationReady && !store.busy }
    if CommandLine.arguments.contains("cold-reopen") {
      precondition(store.generalPreferences.defaultPermissionMode == "agent")
      let chat = await newChat()
      let mode = await permission(chat); precondition(mode == "agent")
      print("PASS cold production Store reload retains agent default and new-chat inheritance")
      return
    }
    precondition(store.generalPreferences.defaultPermissionMode == "request")
    let alpha = store.currentIdentity!, profiles = store.profiles, providers = store.providers
    let explicit = await newChat()
    store.stageFuturePermission("agent", chat: explicit, epoch: store.identityEpoch)
    precondition(store.generalPreferences.defaultPermissionMode == "agent")
    let inherited = await newChat()
    var value = await permission(inherited); precondition(value == "agent")
    let reply: WorkspaceReply<Mode> = await withCheckedContinuation { result in
      store.workspaceRequest(["op":"permissions.set", "chat":explicit, "mode":"request"], as: Mode.self) { result.resume(returning:$0) }
    }
    precondition(reply.ok)
    value = await permission(explicit); precondition(value == "request")
    store.rememberDefaultPermission("full-access")
    value = await permission(explicit); precondition(value == "request")
    store.rememberDefaultPermission("request")
    let reset = await newChat(); value = await permission(reset); precondition(value == "request")
    store.rememberDefaultPermission("agent")
    let created = await withCheckedContinuation { result in
      store.createIdentity(name:"Owned preference B", shared:false, members:[]) { result.resume(returning:$0) }
    }
    precondition(created)
    let beta = store.identities.first { $0.id != alpha.id }!
    store.switchIdentity(beta)
    try await wait("B identity") { store.currentIdentity?.id == beta.id && !store.busy }
    precondition(store.generalPreferences.defaultPermissionMode == "request")
    let saved = await withCheckedContinuation { result in
      store.saveConfiguration(models: profiles, providers: providers) { ok, _ in result.resume(returning:ok) }
    }; precondition(saved)
    store.rememberDefaultPermission("full-access")
    let bchat = await newChat(); value = await permission(bchat); precondition(value == "full-access")
    store.switchIdentity(store.identities.first { $0.id == alpha.id }!)
    try await wait("A identity") { store.currentIdentity?.id == alpha.id && !store.busy }
    precondition(store.generalPreferences.defaultPermissionMode == "agent")
    value = await permission(explicit); precondition(value == "request")
    print("PASS production Store: future chat choice remembers default; new chat inherits; explicit request wins; reset; A/B/A isolated preferences")
  }
}
