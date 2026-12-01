import AppKit
import Foundation

@main struct NativeMCPResourceCheck {
    @MainActor static func main() async {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        let endpoint = CommandLine.arguments[1]

        func waitFor(_ label: String, _ condition: () -> Bool) async {
            for _ in 0..<240 {
                if condition() { return }
                try? await Task.sleep(for: .milliseconds(60))
            }
            fatalError("Timed out: \(label) · \(store.error)")
        }
        func request<T: Decodable>(_ body: [String: Any], as type: T.Type) async -> T {
            await withCheckedContinuation { continuation in
                store.workspaceRequest(body, as: type) { reply in
                    guard reply.ok, let value = reply.data else {
                        fatalError("Workspace request failed: \(reply.error ?? "")")
                    }
                    continuation.resume(returning: value)
                }
            }
        }
        await waitFor("isolated workspace") {
            store.configurationReady && !store.creatingChat && store.chats.contains { $0.id == "resource-chat" }
        }
        let settings = await request(["op": "mcp.list"], as: NativeMCPSettings.self)
        precondition(settings.servers.isEmpty)
        let saved = await request(["op": "mcp.save", "revision": settings.revision, "servers": [
            ["serverName": "owned_docs", "enabled": true, "url": endpoint,
             "transport": "streamable-http", "toolCallTimeoutMs": 3000]
        ]], as: NativeMCPSettings.self)
        precondition(saved.servers.map(\.serverName) == ["owned_docs"])
        let tools = await request(["op": "mcp.probe"], as: [NativeMCPTool].self)
        precondition(tools.count == 3 && tools.allSatisfy { $0.serverName == "owned_docs" })

        let old = store.selected
        precondition(store.openChat("resource-chat"))
        store.selectChat(from: old, to: "resource-chat")
        await waitFor("resource chat") { store.profileID == "profile" && store.attachmentsLoaded && !store.busy }
        store.run(input: "Use the owned MCP resource fixture")
        for name in ["list", "templates", "read"] {
            await waitFor("native \(name) approval") { store.mcpReviewAlert?.window.isVisible == true }
            guard let panel = store.mcpReviewAlert, let button = panel.buttons.first else {
                fatalError("Missing native approval control")
            }
            precondition(button.title == "仅允许这一次" && panel.messageText == "允许调用这个外部工具？")
            func labels(_ view: NSView) -> [String] {
                (view as? NSTextField).map { [$0.stringValue] } ?? view.subviews.flatMap(labels)
            }
            let presented = labels(panel.accessoryView!)
            precondition(presented.contains { $0.hasPrefix("mcp__resource_\(name)_") }, String(describing: presented))
            button.performClick(nil)
        }
        await waitFor("completed native resource turn") {
            !store.busy && store.messages.contains { $0.content == "NATIVE_MCP_RESOURCE_COMPLETED" }
        }
        let answer = store.messages.first { $0.content == "NATIVE_MCP_RESOURCE_COMPLETED" }!
        let draft: PrivateSkillDraft = await withCheckedContinuation { continuation in
            store.openSkillDraft(chat: "resource-chat", sequence: answer.sequence!, hash: answer.sourceHash!) {
                continuation.resume(returning: $0)
            }
        }
        precondition(draft.source.end == answer.sequence && draft.source.start == 0 && draft.source.toolCalls == 3)
        precondition(draft.title.isEmpty && !draft.approved)
        let fields = SkillDraftFields(title: "Owned resource reading", applicability: "Owned resource fixtures",
                                      steps: ["Read the resource"], checks: ["Compare fixture data"], redactions: [])
        let updated: WorkspaceReply<PrivateSkillDraft> = await withCheckedContinuation { continuation in
            store.saveSkillDraft(draft, fields: fields) { continuation.resume(returning: $0) }
        }
        let reviewed = updated.data!
        precondition(updated.ok && reviewed.revision == draft.revision + 1 && !reviewed.approved)
        let installed: WorkspaceReply<SkillInstall> = await withCheckedContinuation { continuation in
            store.approveSkillDraft(reviewed) { continuation.resume(returning: $0) }
        }
        precondition(installed.ok && installed.data?.version.hasPrefix("1.0.0+") == true)
        let skills = await request(["op": "skills.list", "scope": "global", "scopeID": ""], as: [SkillRow].self)
        precondition(skills.count == 1 && skills[0].package == fields.title && !skills[0].enabled)
        print("PASS actual macOS WorkspaceStore config/probe and three AppKit resource approval buttons")
        print("PASS native WorkspaceStore exact Skill source after three paired tools, draft edit, and disabled install")
    }
}
