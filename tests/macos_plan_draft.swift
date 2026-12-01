import AppKit
import Foundation

@main struct NativePlanDraftCheck {
    private struct Mode: Decodable { let active: Bool; let revision: Int64 }

    @MainActor static func main() async {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        for _ in 0..<240 {
            if store.configurationReady && !store.creatingChat { break }
            try? await Task.sleep(for: .milliseconds(50))
        }
        precondition(store.configurationReady && store.handle != nil)
        let chat: String = await withCheckedContinuation { continuation in
            store.newChat { id in
                guard let id else { fatalError("Isolated chat creation failed: \(store.error)") }
                continuation.resume(returning:id)
            }
        }

        func request<T: Decodable>(_ op: String, _ fields: [String: Any] = [:], as type: T.Type) async -> T {
            let body = fields.merging(["op":op,"chat":chat]) { _, value in value }
            return await withCheckedContinuation { continuation in
                store.workspaceRequest(body, as: type) { response in
                    guard response.ok, let value = response.data else { fatalError(response.error ?? op) }
                    continuation.resume(returning:value)
                }
            }
        }

        let mode = await request("plan.set",["revision":0,"enabled":true],as:Mode.self)
        precondition(mode.active && mode.revision == 1)
        let plan = "# Native plan\nKeep 中文 and the exact newline."
        let draft = await request("plan.draft.save",["draftRevision":0,"plan":plan],as:PlanDraft.self)
        let review = await request("plan.draft.submit",["draftRevision":draft.draftRevision],as:DraftReview.self)
        precondition(review.state == "submitted" && review.label == "待审核" && review.plan == plan)
        let feedback = "请缩小测试输入。"
        let returned = await request("plan.draft.decide",["draftRevision":draft.draftRevision,"review":review.id,
            "sha256":review.sha256,"decision":"returned","feedback":feedback],as:DraftReview.self)
        precondition(returned.label == "已退回" && returned.feedback == feedback)
        let history: PlanDraftHistory = await withCheckedContinuation { continuation in
            store.readLocalView(["op":"plan.reviews","chat":chat],as:PlanDraftHistory.self) { result in
                guard let history = result.data, result.ok else { fatalError("Read-only history failed") }
                continuation.resume(returning: history)
            }
        }
        precondition(history.items.count == 1 && history.items[0].plan == plan && history.items[0].feedback == feedback)
        print("PASS macOS WorkspaceStore and production draft editor DTOs for exact submit, return and read-only history")
    }
}
