import AppKit
import Foundation

@main struct NativeCompatibilityEngineCheck {
    @MainActor static func main() async {
        let args = ProcessInfo.processInfo.arguments
        func argument(_ flag: String) -> String {
            guard let index = args.firstIndex(of: flag), index+1 < args.count else { fatalError(flag) }
            return args[index+1]
        }
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        for _ in 0..<280 {
            if store.configurationReady && !store.creatingChat { break }
            try? await Task.sleep(for: .milliseconds(60))
        }
        precondition(store.configurationReady && store.handle != nil)
        func request<T: Decodable>(_ body: [String: Any], as type: T.Type) async -> WorkspaceReply<T> {
            await withCheckedContinuation { continuation in
                store.extensionRequest(body, as: type) { continuation.resume(returning: $0) }
            }
        }
        let assets = await request(["op": "extensions.assets", "path": argument("--assets")], as: CompatibilityStatus.self)
        precondition(assets.ok)
        let restored = await request(["op": "extensions.restore"], as: ExtensionRestoreReport.self)
        precondition(restored.ok && restored.data?.failed == 0)
        var search: [String: Any] = ["op": "compat.plan", "node": argument("--candidate")]
        if args.contains("--asset-digest") {
            search["assetDigest"] = argument("--asset-digest")
        }
        let first = await request(search, as: CompatibilityEnginePlan.self)
        guard let plan = first.data, first.ok else { fatalError(first.error ?? "Cannot review") }
        precondition(plan.affected.map(\.package) == ["engine-owned"])
        precondition(plan.current.sha256.count == 64 && plan.target.assetSha256.count == 64)
        if let expected = search["assetDigest"] as? String {
            precondition(plan.current.path == plan.target.path && plan.current.assets != plan.target.assets)
            precondition(plan.confirmation["assetDigest"] as? String == expected)
        }
        let empty = await request(["op": "compat.transitions"], as: [CompatibilityEngineReceipt].self)
        precondition(empty.data?.isEmpty == true)
        let switched = await request(plan.confirmation, as: CompatibilityStatus.self)
        precondition(switched.ok && switched.data?.node == plan.target.path)
        let history = await request(["op": "compat.transitions"], as: [CompatibilityEngineReceipt].self)
        guard let receipt = history.data?.first, receipt.oldStopped, receipt.rollbackAvailable else {
            fatalError("Missing rollback receipt")
        }
        let rollback = await request(["op": "compat.plan", "rollback": receipt.id], as: CompatibilityEnginePlan.self)
        guard let rollbackPlan = rollback.data, rollbackPlan.rollback == receipt.id else { fatalError("Missing rollback") }
        let restoredEngine = await request(rollbackPlan.confirmation, as: CompatibilityStatus.self)
        precondition(restoredEngine.ok && restoredEngine.data?.node == plan.current.path)
        print("PASS macOS compatibility review DTO, durable transition and separately reviewed rollback")
    }
}
