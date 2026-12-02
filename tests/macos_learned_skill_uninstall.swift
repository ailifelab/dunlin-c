import AppKit
import Foundation

@main struct NativeLearnedSkillUninstallCheck {
  @MainActor static func main() async {
    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    app.finishLaunching()
    let store = WorkspaceStore()
    for _ in 0..<240 {
      if store.configurationReady && !store.creatingChat { break }
      try? await Task.sleep(for: .milliseconds(60))
    }
    precondition(store.configurationReady && store.handle != nil)

    func rows() async -> [SkillRow] {
      let reply: WorkspaceReply<[SkillRow]> = await withCheckedContinuation { continuation in
        store.workspaceRequest(["op": "skills.list", "scope": "global", "scopeID": ""],
                               as: [SkillRow].self) { continuation.resume(returning: $0) }
      }
      precondition(reply.ok)
      return reply.data ?? []
    }
    let before = await rows()
    guard let learned = before.first(where: { $0.source.hasPrefix("learned:") }),
          let unrelated = before.first(where: { !$0.source.hasPrefix("learned:") }) else {
      fatalError("Missing the owned fixture Skills")
    }
    precondition(learned.enabled && unrelated.enabled)
    let reply: WorkspaceReply<NoData> = await withCheckedContinuation { continuation in
      store.uninstallLearnedSkill(learned) { continuation.resume(returning: $0) }
    }
    precondition(reply.ok, reply.error ?? "Failed to uninstall")
    let after = await rows()
    precondition(after.map(\.id) == [unrelated.id] && after.first?.enabled == true)
    print("PASS non-frontmost macOS WorkspaceStore confirmed action unloads only the reviewed Skill")
  }
}
