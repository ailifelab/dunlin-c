// 直接观察新版受限请求和过时状态；不打印引用、钥匙串内容或错误体。
func renewReply(_ handle: OpaquePointer, _ fields: [String: Any]) -> [String: Any] {
  let data = try! JSONSerialization.data(withJSONObject: fields)
  let raw = dc_plan_account_request(handle, String(decoding: data, as: UTF8.self))!
  defer { dc_free(raw) }
  let text = String(cString: raw)
  precondition(!text.contains("access_token") && !text.contains("refresh_token") &&
               !text.contains("memory-") && !text.contains("private-memory-error"))
  return try! JSONSerialization.jsonObject(with: Data(text.utf8)) as! [String: Any]
}
func modelAccess(_ root: URL, _ reference: String) -> Bool {
  let raw = dc_identity_credential_check(root.path, reference)!
  defer { dc_free(raw) }
  let value = try! JSONSerialization.jsonObject(with: Data(String(cString: raw).utf8)) as! [String: Any]
  return value["ok"] as? Bool == true
}
@MainActor func extraCase(_ mode: String) {
  let url = URL(fileURLWithPath: FileManager.default.currentDirectoryPath).appendingPathComponent("profiles")
  let store = WorkspaceStore(url)
  defer { store.close() }
  renewal_seed(0, url.path, 1, 0)
  let account = PlanAccountStore(directory: url, kind: "kimi")
  readState(account)
  let ref = account.state.credentialID!
  let handle = openPlanAccount(url, kind:"kimi", access:.renew)!
  defer { dc_plan_account_close(handle) }
  let request = ["op":"renew", "credentialID":ref]
  check(!modelAccess(url,ref) && account.state.canRenew, "unregistered login still denied as model reference")
  switch mode {
  case "extra-register","extra-rebind":
    let replacing = mode == "extra-rebind"
    if replacing {
      saveKimi(store,ref)
      renewal_seed(0,url.path,1,2)
      readState(account)
    }
    let current = account.state.credentialID!
    let previous = store.providers
    check(!modelAccess(url,current), "new login not an existing model reference")
    account.renewSession()
    until { !account.working }
    check(account.state.canSaveConnection && account.state.credentialID == current &&
          count(1)==1 && count(3)==1 && store.loadConfiguration(store.handle!)!.providers == previous &&
          !modelAccess(url,current), "successful account renewal has no implicit model privileges or configuration")
    let panel = PlanPanel(store:store, account:account)
    panel.submit()
    until { !store.configSaving }
    let saved = store.loadConfiguration(store.handle!)!
    check(panel.feedback.callbacks == 1 && saved.revision == (replacing ? 2 : 1) &&
          saved.providers.first?.credentialID == current && saved.providers.first?.credentialRevision == (replacing ? 2 : 1) &&
          saved.models.isEmpty && modelAccess(url,current) && (!replacing || !modelAccess(url,ref)),
          "explicit production panel save registers exactly the new generation and no model")
  case "extra-stale":
    renewal_seed(0,url.path,1,2)
    account.renewSession()
    until { !account.working }
    check(count(1)==0 && count(3)==0 && renewal_unchanged(0) != 0 && !account.issue.isEmpty &&
          account.state.credentialID != ref && account.state.canRenew,
          "stale view rejected before refresh, replacement login preserved")
    let old = renewReply(handle,request)
    check(old["error"] as? String == "account_selection_changed" && count(1)==0,
          "old C reference denied without transport")
  case "extra-revoke":
    saveKimi(store,ref)
    let stale = PlanAccountStore(directory:url,kind:"kimi")
    readState(stale)
    fix_invalidate(0)
    account.perform("logout")
    until { !account.working }
    check(!account.state.signedIn && fix_deletes()==1 && fix_is_absent()==1, "explicit logout removed only synthetic login")
    stale.renewSession()
    until { !stale.working }
    check(!stale.state.signedIn && !stale.state.canRenew && !stale.issue.isEmpty && count(1)==0 && count(2)==0 &&
          fix_deletes()==1 && store.loadConfiguration(store.handle!)!.providers == store.providers,
          "revoked login cannot be renewed by stale window; model configuration retained")
  case "extra-change","extra-remove","extra-token":
    renewal_mode(4)
    account.renewSession()
    until { count(1)==1 }
    check(renewReply(handle,request)["error"] as? String == "plan_account_busy" && count(1)==1,
          "concurrent renewal refused by account lock")
    if mode == "extra-change" { renewal_seed(0,url.path,1,2) }
    else { fix_invalidate(mode == "extra-remove" ? 1 : 2) }
    renewal_release()
    until { !account.working }
    check(count(1)==1 && count(4)==1 && count(2)==0 && count(3)==0 && !account.issue.isEmpty,
          "late success cannot overwrite removed, replaced or concurrently renewed session")
    if mode == "extra-remove" { check(!account.state.signedIn && fix_is_absent()==1, "removal is permanent") }
    if mode == "extra-change" { check(account.state.credentialID != ref && renewal_unchanged(0)==1, "replacement preserved") }
    if mode == "extra-token" { check(account.state.credentialID == ref && renewal_unchanged(0)==0, "newer token preserved") }
  case "extra-invalid":
    let invalid: [[String:Any]] = [
      ["op":"renew"], ["op":"renew","credentialID":""], ["op":"renew","credentialID":NSNull()],
      ["op":"renew","credentialID":3], ["op":"renew","credentialID":ref+"\0"],
      ["op":"renew","credentialID":String(repeating:"x",count:257)],
      ["op":"renew","credentialID":ref,"allowRefresh":true], ["op":"renew","credentialID":ref,"model":"wire"]
    ]
    let reads = count(0)
    for args in invalid {
      let result = renewReply(handle,args)
      check(result["error"] as? String == "invalid_plan_request" && result["data"] == nil,
            "malformed renewal rejected before vault")
    }
    check(count(0)==reads && count(1)==0 && count(2)==0,"invalid requests have no effect")
    let denied = renewReply(handle,["op":"logout"])
    check((denied["data"] as? [String:Any])?["error"] as? String == "plan_storage_unavailable" &&
          fix_deletes()==0 && renewal_unchanged(0)==1, "silent renewal vault refuses deletion")
  case "extra-foreign":
    let other = selectSecond(store)
    renewal_seed(1,other.path,1,1)
    let peer = openPlanAccount(other,kind:"kimi",access:.renew)!
    defer { dc_plan_account_close(peer) }
    let foreign = renewReply(peer,request)
    check(foreign["error"] as? String == "account_selection_changed" &&
          count(1)==0 && count(1,1)==0 && count(2,1)==0 && count(2)==0 &&
          renewal_unchanged(1)==1 && renewal_unchanged(0)==1, "foreign identity reference cannot refresh either login")
  default: preconditionFailure()
  }
  stats(mode)
  check(store.profiles.isEmpty && store.connectionTests.isEmpty, "no model or connection test")
}
