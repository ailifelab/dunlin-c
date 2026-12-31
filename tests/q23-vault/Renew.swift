// 独立 Kimi 身份与内存账号；传输只接收续期，任何浏览器、用量或生成分支均不在测试路径内。
func quiet(_ interval: Double = 0.2) {
  RunLoop.main.run(until: Date().addingTimeInterval(interval))
}
func readState(_ account: PlanAccountStore) {
  account.refreshLocalStatus()
  until { !account.working }
}
func saveKimi(_ store: WorkspaceStore, _ ref: String) {
  var p = ProviderProfile()
  p.id = "kimi-account"; p.name = "Kimi"; p.authentication = p.id
  p.endpoint = "https://api.kimi.com/coding/v1"; p.protocolName = "chat"
  p.credentialID = ref; p.credentialRevision = 1
  var ok = false
  store.saveProviderConnection(p) { saved, _ in ok = saved }
  until { !store.configSaving }
  check(ok && store.configRevision == 1 && store.providers.first?.credentialID == ref,
        "registered generation in real identity store")
}
func selectSecond(_ store: WorkspaceStore) -> URL {
  func request(_ args: [String: Any]) -> Any {
    let str = String(decoding: try! JSONSerialization.data(withJSONObject: args), as: UTF8.self)
    let raw = dc_identity_request(store.lease, str)!
    defer { dc_free(raw) }
    let reply = try! JSONSerialization.jsonObject(with: Data(String(cString: raw).utf8)) as! [String: Any]
    precondition(reply["ok"] as? Bool == true)
    return reply["data"] ?? NSNull()
  }
  let rows = request(["op":"create","id":"second","name":"Second","kind":"person","members":[]]) as! [[String: Any]]
  let other = rows.first { $0["id"] as? String == "second" }!
  let path = other["directory"] as! String
  precondition(path.hasPrefix(ProcessInfo.processInfo.environment["VWORK"]!))
  let db = dc_open(path)!
  defer { dc_close(db) }
  precondition(dc_bind_identity(db, "second") != 0)
  _ = request(["op":"select","id":"second","epoch":other["epoch"]!])
  check(dc_identity_access_error(db, "second") == nil && dc_identity_access_error(db, "local") != nil,
        "catalog selected distinct principal with independent bound store")
  return URL(fileURLWithPath: path)
}
func count(_ event: Int32, _ identity: Int32 = 0) -> Int32 { renewal_count(identity, event) }
func stats(_ label: String) {
  print(label, "reads", count(0), "refresh", count(1), "save attempts", count(2),
        "saved", count(3), "returned", count(4), "old bundle unchanged", renewal_unchanged(0))
}
@main struct Kimi {
  @MainActor static func main() {
    let mode = CommandLine.arguments[1]
    let url = URL(fileURLWithPath: FileManager.default.currentDirectoryPath).appendingPathComponent("profiles")
    let store = WorkspaceStore(url)
    defer { store.close() }
    renewal_seed(0, url.path, mode == "current" ? 0 : 1, 0)
    let account = PlanAccountStore(directory: url, kind: "kimi")
    readState(account)
    let first = account.state.credentialID!
    check(account.state.signedIn && account.state.planEnabled && count(1) == 0 && count(2) == 0,
          "passive state makes zero requests or writes")
    if mode != "unsaved" { saveKimi(store, first) }
    if mode == "rotated" {
      renewal_seed(0, url.path, 1, 2)
      readState(account)
      check(account.state.credentialID != first && store.providers.first?.credentialID == first,
            "new login differs from saved connection")
    }
    let reference = account.state.credentialID
    let before = account.state.credentialExpiresAt
    let revision = store.configRevision
    let providers = store.providers
    let usage = account.usageRevision
    if mode == "current" {
      let reads = count(0)
      check(account.state.canSaveConnection && !account.state.canRenew, "current login has no renew action")
      account.renewSession()
      quiet()
      check(!account.working && count(0) == reads && count(1) == 0 && count(3) == 0 &&
            account.usageRevision == usage && account.issue.isEmpty, "direct call while current is a complete no-op")
      return
    }
    check(account.state.canRenew && !account.state.canSaveConnection, "expired login allows explicit renewal only")
    let faults: [String: Int32] = ["network":1, "locked":2, "unlock":2, "write":3, "switch":4, "rejected":5, "stale":6]
    renewal_mode(faults[mode] ?? 0)
    account.renewSession()
    check(account.working, "first call entered renewal")
    account.renewSession()
    if mode == "switch" || mode == "stale" {
      until { count(1) == 1 }
      let second = selectSecond(store)
      renewal_seed(1, second.path, 0, 1)
      let other = PlanAccountStore(directory: second, kind: "kimi")
      readState(other)
      let otherReference = other.state.credentialID
      check(otherReference != reference && other.state.canSaveConnection, "second identity is independent and current")
      if mode == "stale" {
        account.cancel()
        until { !account.working }
        account.issue = "new-local-state"
      }
      renewal_release()
      until { count(4) == 1 && !account.working }
      quiet(0.35)
      stats(mode)
      check(other.state.credentialID == otherReference && other.issue.isEmpty && other.usageRevision == 0 &&
            count(1,1) == 0 && count(2,1) == 0 && renewal_unchanged(1) != 0,
            "late result never mutates new identity or its login")
      if mode == "stale" {
        check(account.issue == "new-local-state" && count(2) == 0 && renewal_unchanged(0) != 0,
              "cancelled generation ignores late failure and keeps prior login")
      } else {
        check(count(3) == 1 && account.state.credentialID == reference && account.state.credentialCurrent,
              "earlier success updates only its original identity")
      }
    } else {
      until { !account.working }
      stats(mode)
      if mode == "unlock" {
        check(account.state.error == "plan_storage_unavailable" && !account.issue.isEmpty &&
              !account.state.canSaveConnection && !account.state.canRenew &&
              count(1) == 0 && count(2) == 0 && renewal_unchanged(0) != 0,
              "locked store blocks access, no silent refresh, old bundle intact")
        renewal_mode(0)
        account.perform("state")
        until { !account.working }
        check(account.state.credentialID == reference && account.state.canRenew && count(1) == 0,
              "explicitly authorized state read restores renewal with original generation")
        account.renewSession()
        until { !account.working }
        stats("after unlock")
      }
      if ["network","rejected","locked","write"].contains(mode) {
        check(!account.issue.isEmpty && !account.issue.contains("private-memory-error") && !account.state.canSaveConnection &&
              account.state.credentialID == reference && account.state.credentialExpiresAt == before && account.state.canRenew &&
              count(1) == (mode == "locked" ? 0 : 1) && count(2) == (mode == "write" ? 1 : 0) &&
              count(3) == 0 && renewal_unchanged(0) != 0, "failure preserves login, issue and retry availability")
        renewal_mode(0)
        account.renewSession()
        until { !account.working }
        stats("retry")
      }
      if account.issue.contains("identity_credential_denied") {
        print("OBSERVED identity_credential_denied before HTTP, canRenew", account.state.canRenew,
              "canSave", account.state.canSaveConnection, "registry revision", revision)
      }
      check(account.issue.isEmpty && account.state.canSaveConnection && !account.state.canRenew &&
            account.state.credentialCurrent && account.state.credentialID == reference &&
            count(3) == 1 && count(1) == (["network","rejected","write"].contains(mode) ? 2 : 1),
            "one effective refresh restores save with same generation")
    }
    let after = store.loadConfiguration(store.handle!)!
    check(after.providers == providers && after.revision == revision && after.models.isEmpty &&
          account.usageRevision == usage, "no configuration, model or usage revision changed")
  }
}
