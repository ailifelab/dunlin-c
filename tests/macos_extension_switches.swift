import AppKit
import Foundation

@main struct NativeExtensionSwitchCheck {
    @MainActor static func main() async {
        let args = ProcessInfo.processInfo.arguments
        guard let index = args.firstIndex(of: "--assets"), index+1 < args.count else {
            fatalError("No fixture assets")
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
        func request<T:Decodable>(_ body:[String:Any], as type:T.Type) async -> WorkspaceReply<T> {
            await withCheckedContinuation { continuation in
                store.extensionRequest(body,as:type){continuation.resume(returning:$0)}
            }
        }
        let assets=await request(["op":"extensions.assets","path":args[index+1]],as:NoData.self)
        precondition(assets.ok)
        let restored=await request(["op":"extensions.restore"],as:ExtensionRestoreReport.self)
        precondition(restored.ok && restored.data?.restored==0)
        let list=await request(["op":"extensions.list"],as:[ExtensionRow].self)
        guard let row=list.data?.first(where:{$0.package=="switch-native-owned"}), !row.enabled else {
            fatalError("Owned version should remain stopped after a failed switch")
        }
        let search=["op":"extensions.switches","source":row.source,"package":row.package]
        let history=await request(search,as:[ExtensionSwitchReceipt].self)
        guard let receipt=history.data?.first else {fatalError("Switch history missing")}
        precondition(receipt.previousVersion=="1.0.0" && receipt.targetVersion=="2.0.0")
        precondition(receipt.previousDigest.count==64 && receipt.targetDigest.count==64)
        precondition(receipt.previousDispose=="reported" && receipt.targetActivate=="reported_failure")
        var rollback:[String:Any]=search
        rollback["op"]="extensions.switchRollback"
        rollback["transition"]=receipt.id
        precondition(receipt.rollbackAvailable)
        let refusal=await request(rollback,as:[ExtensionRow].self)
        precondition(!refusal.ok && refusal.error=="host_permission_confirmation_required")
        rollback["acceptHostPermissions"]=true
        let approved=await request(rollback,as:[ExtensionRow].self)
        precondition(approved.ok && approved.data?.first?.active==true)
        let settled=await request(search,as:[ExtensionSwitchReceipt].self)
        precondition(settled.data?.first?.rollback=="reported" && settled.data?.first?.rollbackAvailable==false)
        print("PASS macOS WorkspaceStore decodes exact version transition and restores only after explicit approval")
    }
}
