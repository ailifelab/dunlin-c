import AppKit
import CDesktop
import Foundation

@main struct NativePlanReviewCheck {
    private static let feedback = "保留现有审批边界。\n  Revise the workspace step.\n"
    private final class LiveReview: @unchecked Sendable {
        let store: WorkspaceStore
        init(_ store: WorkspaceStore) { self.store = store }
        func answer(_ tool: String, _ details: String) -> Int32 {
            let done = DispatchSemaphore(value: 0)
            var decision: Int32 = -1
            DispatchQueue.main.async { [self] in
                store.reviewTool(tool, details) {
                    decision = $0
                    done.signal()
                }
                guard let panel = store.mcpReviewAlert,
                      let stack = panel.accessoryView as? NSStackView,
                      let editor = stack.arrangedSubviews.compactMap({ ($0 as? NSScrollView)?.documentView as? NSTextView })
                          .first(where: \.isEditable) else { fatalError("Missing live feedback editor") }
                editor.string = String(repeating: "界", count: 1366)
                panel.buttons[1].performClick(nil)
                precondition(store.mcpReviewAlert === panel)
                editor.string = NativePlanReviewCheck.feedback
                panel.buttons[1].performClick(nil)
                precondition(store.mcpReviewAlert == nil)
            }
            precondition(done.wait(timeout: .now() + 15) == .success)
            return decision
        }
    }

    private struct Mode: Decodable {
        let active: Bool
        let wanted: Bool
        let revision: Int64
    }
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
        let chat: String = await withCheckedContinuation { continuation in
            store.newChat { result in
                guard let result else { fatalError("Isolated chat could not be created: \(store.error)") }
                continuation.resume(returning: result)
            }
        }
        func request(_ body: [String: Any]) async -> WorkspaceReply<Mode> {
            await withCheckedContinuation { continuation in
                store.workspaceRequest(body, as: Mode.self) { continuation.resume(returning: $0) }
            }
        }
        let initial = await request(["op":"plan.status","chat":chat])
        precondition(initial.ok && initial.data?.active == false && initial.data?.revision == 0)
        let changed = await request(["op":"plan.set","chat":chat,"enabled":true,"revision":0])
        precondition(changed.ok && changed.data?.active == true && changed.data?.wanted == true)
        let stale = await request(["op":"plan.set","chat":chat,"enabled":false,"revision":0])
        precondition(!stale.ok && stale.error == "plan_revision_changed")

        let plan = "# Exact native plan\n\nLine two with 中文"
        let data = try! JSONSerialization.data(withJSONObject: ["plan":plan])
        let arguments = String(decoding:data,as:UTF8.self)
        for (index, expected) in [Int32(1),0,2].enumerated() {
            let decision: Int32 = await withCheckedContinuation { continuation in
                store.reviewTool("exit_plan_mode",arguments) { continuation.resume(returning: $0) }
                guard let panel = store.mcpReviewAlert,
                      let scroll = panel.accessoryView as? NSScrollView,
                      let text = scroll.documentView as? NSTextView else { fatalError("Missing actual review panel") }
                precondition(text.string == plan && !text.isEditable)
                precondition(panel.window.defaultButtonCell == nil)
                precondition(panel.buttons.map(\.title) == ["批准计划","继续规划","关闭并结束本轮"])
                panel.buttons[index].performClick(nil)
            }
            precondition(decision == expected && store.mcpReviewAlert == nil)
        }
        print("PASS native macOS store and AppKit plan dialog exact multiline text, Approve, Keep Planning and Dismiss")
        if let index = CommandLine.arguments.firstIndex(of: "--plan-fixture") {
            let config = CommandLine.arguments[index + 1]
            let review = LiveReview(store)
            guard let handle = store.handle else { fatalError("Missing current store") }
            let result: String = await withCheckedContinuation { continuation in
                DispatchQueue.global().async {
                    var hooks = dc_hooks()
                    hooks.user = Unmanaged.passUnretained(review).toOpaque()
                    hooks.approve = { context, name, value in
                        guard let context, let name, let value else { return -1 }
                        return Unmanaged<LiveReview>.fromOpaque(context).takeUnretainedValue()
                            .answer(String(cString: name), String(cString: value))
                    }
                    guard let response = dc_run(handle.raw, chat, config, "native-feedback", &hooks) else {
                        fatalError("Missing Desktop run result")
                    }
                    defer { dc_free(response) }
                    continuation.resume(returning: String(cString: response))
                }
            }
            let body = try! JSONSerialization.jsonObject(with: Data(result.utf8)) as! [String: Any]
            precondition(body["status"] as? String == "completed")
            print("PASS actual AppKit feedback editor retains oversized input and delivers accepted text")
        }
    }
}
