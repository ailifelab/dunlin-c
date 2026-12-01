import AppKit
import Foundation

@main struct NativeSkillDraftProposalCheck {
    @MainActor static func main() async {
        let args = ProcessInfo.processInfo.arguments
        guard let index = args.firstIndex(of: "--draft"), index+1 < args.count else {
            fatalError("Expected seeded private draft")
        }
        let id = args[index+1]
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        for _ in 0..<240 {
            if store.configurationReady && !store.creatingChat { break }
            try? await Task.sleep(for: .milliseconds(60))
        }
        precondition(store.configurationReady && store.handle != nil)
        func load() async -> PrivateSkillDraft {
            let reply: WorkspaceReply<PrivateSkillDraft> = await withCheckedContinuation { continuation in
                store.workspaceRequest(["op": "skills.drafts.get", "id": id], as: PrivateSkillDraft.self) {
                    continuation.resume(returning: $0)
                }
            }
            guard reply.ok, let current = reply.data else { fatalError("Draft unavailable") }
            return current
        }
        func propose(_ draft: PrivateSkillDraft, revision: Int64) async -> WorkspaceReply<SkillDraftFields> {
            await withCheckedContinuation { continuation in
                store.proposeSkillDraft(draft, modelID: "owned-proposal", revision: revision,
                                        cancellation: Callbacks()) { continuation.resume(returning: $0) }
            }
        }
        let base = await load()
        let stale = await propose(base, revision: store.configRevision+1)
        precondition(!stale.ok && stale.error == "skill_draft_model_changed")
        let first = await propose(base, revision: store.configRevision)
        precondition(first.ok && first.data?.title == "Owned model draft")
        let unchanged = await load()
        precondition(unchanged.title.isEmpty && unchanged.revision == base.revision)
        let second = await propose(unchanged, revision: store.configRevision)
        guard second.ok, let fields = second.data else { fatalError("Proposal unavailable") }
        precondition(fields.checks == ["Compare the known result"])
        let saved: WorkspaceReply<PrivateSkillDraft> = await withCheckedContinuation { continuation in
            store.saveSkillDraft(unchanged, fields: fields) { continuation.resume(returning: $0) }
        }
        precondition(saved.ok && saved.data?.title == fields.title && saved.data?.approved == false)
        print("PASS macOS WorkspaceStore selects exact model, leaves proposed fields private and saves only on request")
    }
}
