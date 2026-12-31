import Foundation
import CDesktop

// 测试进程仅接收回环模型和独立的临时目录，不读取用户配置或钥匙串。
@main struct GuestHostTest {
  @MainActor static func main() async throws {
    let args = CommandLine.arguments
    precondition(args.count == 6 && args[1] == "--data-dir" && args[3].hasPrefix("http://127.0.0.1:"))
    let path = args[2]
    let store = WorkspaceStore()
    precondition(store.guestLocked && store.handle == nil)
    let catalog = NativeIdentityReference(raw: dc_identity_open(path)!)
    let owner = NativeStoreReference(raw: dc_open(path)!)
    precondition(dc_bind_identity(owner.raw, "local") != 0)
    let rows = store.decode(dc_identity_request(catalog.raw, "{\"op\":\"list\"}"),
                            as: WorkspaceReply<[DesktopIdentity]>.self)!.data!
    store.identityCatalog = catalog
    store.identities = rows
    store.handle = owner
    let url = args[3]
    if store.loadConfiguration(owner)!.models.isEmpty {
      let cfg = """
        {"op":"config.save","revision":0,"models":[{"id":"fake","name":"Test","model":"fake",
        "endpoint":"\(url)","authentication":"none","protocolName":"chat","maxOutput":1024,
        "providerID":"loopback","systemPrompt":"OWNER_PRIVATE_PROMPT"}],"providers":[{"id":"loopback",
        "name":"Loopback","endpoint":"\(url)","authentication":"none","protocolName":"chat"}]}
        """
      let raw = dc_workspace_request(owner.raw, cfg)!
      defer { dc_free(raw) }
      precondition(String(cString: raw).contains("\"ok\":true"))
    }
    store.acceptConfiguration(store.loadConfiguration(owner)!)
    store.profileID = "fake"
    // 仅在隔离夹具中装配模拟管理员交接前的状态。
    store.guestLocked = false
    store.switchIdentity(rows.first { $0.id == args[4] }!)
    precondition(store.guestLocked && store.handle == nil)
    while store.guestPending { try await Task.sleep(for: .milliseconds(30)) }
    precondition(store.guestLines.isEmpty && store.guestError.isEmpty)
    store.switchIdentity(rows.first { $0.id == "person" }!)
    precondition(store.guestLocked && store.guestTarget?.id == args[4])
    store.guestRequest(args[5])
    while store.guestPending { try await Task.sleep(for: .milliseconds(30)) }
    precondition(store.guestError.isEmpty && store.guestLines.count == 2)
    precondition(store.guestLines[0].content == args[5] && store.guestLines[1].content.hasPrefix("reply-"))
    print("PASS WorkspaceStore.switchIdentity → guestRequest → host config → guest transcript")
  }
}
