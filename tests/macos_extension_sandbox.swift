import AppKit
import Foundation

@main struct NativeExtensionSandboxCheck {
    @MainActor static func main() async {
        let args = ProcessInfo.processInfo.arguments
        func option(_ key: String) -> String {
            guard let index = args.firstIndex(of: key), index + 1 < args.count else {
                fatalError("Missing sandbox fixture path")
            }
            return args[index + 1]
        }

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
                store.extensionRequest(body, as: type) { continuation.resume(returning: $0) }
            }
        }

        let assets = await request(["op": "extensions.assets", "path": option("--assets")], as: NoData.self)
        precondition(assets.ok, assets.error ?? "")
        let configured = await request(["op": "python.configure", "executable": option("--python")], as: NoData.self)
        precondition(configured.ok, configured.error ?? "")
        let imported = await request(["op": "extensions.import", "path": option("--package")], as: [ExtensionRow].self)
        guard let row = imported.data?.first(where: { $0.package == "mac-sandbox-native" }),
              row.selected?.manifest.permissionModel == "sandboxed", !row.active else {
            fatalError("Native inventory did not decode the inactive sandboxed package")
        }
        let ref = ["source": row.source, "package": row.package, "version": row.version]
        var bind: [String: Any] = ref
        bind["op"] = "extensions.bind"
        bind["enabled"] = true
        let denied = await request(bind, as: [ExtensionRow].self)
        precondition(!denied.ok && denied.error == "host_permission_confirmation_required")
        bind["acceptHostPermissions"] = true
        let allowed = await request(bind, as: [ExtensionRow].self)
        precondition(allowed.ok && allowed.data?.first(where: { $0.id == row.id })?.active == true,
                     allowed.error ?? "")
        var command: [String: Any] = ref
        command["op"] = "extensions.command"
        command["command"] = "check"
        command["arguments"] = ["outside": option("--outside")]
        let reply = await request(command, as: JSONValue.self)
        guard reply.ok, case .object(let envelope)? = reply.data,
              case .bool(true)? = envelope["data"] else {
            fatalError("Native command did not observe denied outside data access")
        }
        let stopped = await request(["op": "extensions.quiesce"], as: NoData.self)
        precondition(stopped.ok, stopped.error ?? "")
        print("PASS macOS WorkspaceStore decodes sandbox grade, confirms enable, observes OS-denied outside access and closes")
    }
}
