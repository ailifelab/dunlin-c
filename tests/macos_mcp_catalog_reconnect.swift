import AppKit
import Foundation

@main struct NativeMCPCatalogReconnectCheck {
    @MainActor static func main() async {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        let endpoint = CommandLine.arguments[1]
        let catalog = CommandLine.arguments[2]
        precondition(["list", "templates"].contains(catalog))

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
        let tools = await request(["op": "mcp.probe"], as: [NativeMCPTool].self)
        precondition(tools.count == 3 && tools.allSatisfy { $0.serverName == "owned" })

        let old = store.selected
        precondition(store.openChat("resource-chat"))
        store.selectChat(from: old, to: "resource-chat")
        await waitFor("resource chat") { store.profileID == "owned-native-model" && store.attachmentsLoaded && !store.busy }
        func approval(for name: String) async -> ToolApprovalPanel {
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
            return panel
        }
        let base = URL(string: endpoint)!.deletingLastPathComponent()
        var firstPanel: ToolApprovalPanel?
        for (stage, input, answer) in [
            ("first", "List the owned MCP catalog", "NATIVE_MCP_CATALOG_DISCONNECTED"),
            ("retry", "Retry the owned MCP catalog", "NATIVE_MCP_CATALOG_RECONNECTED"),
        ] {
            store.run(input: input)
            let panel = await approval(for: catalog)
            precondition(panel !== firstPanel)
            if stage == "first" { firstPanel = panel }
            // The fixture checks the wire prefix while the real approval panel is pending.
            let url = base.appendingPathComponent("catalog-review").appendingPathComponent(stage)
            let (_, reply) = try! await URLSession.shared.data(from: url)
            precondition((reply as? HTTPURLResponse)?.statusCode == 204)
            precondition(store.mcpReviewAlert === panel && panel.window.isVisible)
            panel.buttons[0].performClick(nil)
            await waitFor("settled native \(catalog) \(stage)") {
                !store.busy && store.messages.contains { $0.content == answer }
            }
            precondition(store.mcpReviewAlert == nil)
        }
        print("PASS distinct AppKit one-time approvals for native \(catalog) reconnect")
    }
}
