import Foundation
import AppKit
@main struct QuotaHost {
  @MainActor static func main() async throws {
    if !["seed", "reopen"].contains(CommandLine.arguments[1]) {
      try await ChatRestartFixture.main()
      return
    }
    if CommandLine.arguments.contains("timing") { checkQuotaTiming(); return }
    precondition(CommandLine.arguments.contains("--data-dir"))
    let store = WorkspaceStore()
    let chat = "goal-fixture"
    let seed = CommandLine.arguments.contains("seed")
    var count = 0
    store.supportsQuotaRead = { _ in true }
    store.quotaReader = { _,_ in
      let reset = Int64(Date.now.timeIntervalSince1970) + 600
      print("quota read")
      return ProviderUsageSnapshot(balances:nil,windows:[
        .init(window:"5h",remainingPercent:0,resetEpoch:reset),
        .init(window:"7d",remainingPercent:45,resetEpoch:reset+600)],remainingTokens:nil)
    }
    func wait(_ label:String, _ ready:()->Bool) async {
      for _ in 0..<500 {
        if ready() { return }
        try? await Task.sleep(for:.milliseconds(40))
      }
      print("timeout",label,store.error)
      exit(2)
    }
    await wait("catalog"){ store.configurationReady && store.chats.contains { $0.id == chat } }
    let previous=store.selected
    if previous != chat { precondition(store.openChat(chat)) }
    store.selectChat(from:previous,to:chat)
    if seed {
      store.draft = "restart fixture"
      await wait("send"){ store.canSendMessage }
      store.send()
      await wait("wait"){
        guard let outcome=store.turnOutcomes.last,let ticket=store.quotaWait(for:outcome) else {return false}
        return ticket.blocked.contains("5h") && ticket.automatic == true && !store.busy
      }
    }
    let root=store.directory
    try! Data().write(to:root.appendingPathComponent("ready"))
    await wait("finish"){
      if let outcome=store.turnOutcomes.last, let ticket=store.quotaWait(for:outcome),
         ticket.automatic == false, ticket.pauseReceipt != nil, count == 0 {
        try! Data().write(to:root.appendingPathComponent("observed"))
        count += 1
      }
      if FileManager.default.fileExists(atPath:root.appendingPathComponent("guiPause").path),
         let outcome=store.turnOutcomes.last,store.quotaWait(for:outcome) != nil {
        store.pauseQuotaWait(outcome)
      }
      return FileManager.default.fileExists(atPath:root.appendingPathComponent("finish").path)
    }
    store.stopInboundMCP()
    print("done",count)
  }
}
