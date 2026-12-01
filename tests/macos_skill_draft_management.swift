import AppKit
import Foundation

@main struct NativeSkillDraftManagementCheck {
    @MainActor static func main() async {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        for _ in 0..<240 {
            if store.configurationReady && !store.creatingChat { break }
            try? await Task.sleep(for: .milliseconds(60))
        }
        precondition(store.configurationReady && store.handle != nil)

        func request<T: Decodable>(_ body: [String: Any], as type: T.Type) async -> WorkspaceReply<T> {
            await withCheckedContinuation { continuation in
                store.workspaceRequest(body, as: type) { continuation.resume(returning: $0) }
            }
        }
        let first = await request(["op": "skills.drafts.list", "limit": 1], as: SkillDraftPage.self)
        guard let item = first.data?.items.first, let cursor = first.data?.nextBefore else {
            fatalError("Expected an editable draft and a second page")
        }
        precondition(item.title == "Owned draft to resume" && item.chatAvailable && !item.approved)
        let second = await request(["op": "skills.drafts.list", "before": cursor], as: SkillDraftPage.self)
        precondition(second.data?.items.map(\.title) == ["Owned removed chat", "Owned approved"])
        precondition(second.data?.items.first?.chatAvailable == false)
        precondition(second.data?.items.last?.approved == true)
        let resumed = await request(["op": "skills.drafts.get", "id": item.id], as: PrivateSkillDraft.self)
        precondition(resumed.data?.title == item.title && resumed.data?.steps == ["Owned step"])
        let stale = await request(["op": "skills.drafts.discard", "id": item.id, "revision": item.revision - 1],
                                  as: Bool.self)
        precondition(!stale.ok && stale.error == "skill_draft_changed")
        let discarded = await request(["op": "skills.drafts.discard", "id": item.id, "revision": item.revision],
                                      as: Bool.self)
        precondition(discarded.ok && discarded.data == true)
        let refreshed = await request(["op": "skills.drafts.list"], as: SkillDraftPage.self)
        precondition(refreshed.data?.items.map(\.id) == second.data?.items.map(\.id))
        print("PASS macOS WorkspaceStore paged private Skill drafts, editor DTO and exact discard")
    }
}
