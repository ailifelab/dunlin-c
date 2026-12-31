@testable import Dunlin_Copilot
import AppKit
import CDesktop

@_silgen_name("setup_paths") func setup(_ owner:OpaquePointer,_ dir:UnsafePointer<CChar>)
@_silgen_name("read_paths") func readPaths(_ dir:UnsafePointer<CChar>,_ phase:Int32)
@_silgen_name("end_paths") func endPaths()
@main struct Paths {
  @MainActor static func main() async throws {
    setbuf(stdout,nil)
    let app=NSApplication.shared
    precondition(app.activationPolicy() == .prohibited)
    let root=URL(fileURLWithPath:CommandLine.arguments[1])
    let dir=root.appendingPathComponent("owned").path
    let store=WorkspaceStore()
    func wait(_ label:String,_ ready:()->Bool) async throws {
      for _ in 0..<750 {
        precondition(!app.isActive)
        if ready(){return}
        try await Task.sleep(for:.milliseconds(40))
      }
      throw NSError(domain:label,code:1)
    }
    func marker(_ name:String)->URL { root.appendingPathComponent(name) }
    func sent(_ name:String)->Bool { FileManager.default.fileExists(atPath:marker(name).path) }
    try await wait("owner"){store.configurationReady && store.inboundMCP != nil && !store.busy && store.chats.contains{$0.id=="beta"}}
    let old=store.selected
    precondition(store.openChat("beta"))
    store.selectChat(from:old,to:"beta")
    try await wait("selected"){store.selected=="beta"}
    setup(store.handle!.raw,dir)
    readPaths(dir,0)
    try Data().write(to:marker("seeded"))
    try await wait("cli"){sent("cli") || sent("done")}
    if !sent("cli") {store.stopInboundMCP();return}
    readPaths(dir,1)
    store.revokeTemporaryPaths()
    // 排在生产撤销回调之后，确保读回顺序。
    await withCheckedContinuation { continuation in store.queue.async { continuation.resume() } }
    readPaths(dir,2)
    try Data().write(to:marker("gui"))
    try await wait("inspect"){sent("inspect") || sent("done")}
    endPaths()
    try Data().write(to:marker("closed"))
    try await wait("done"){sent("done")}
    store.stopInboundMCP()
    print("PASS WorkspaceStore revoke and actual read scope")
  }
}
