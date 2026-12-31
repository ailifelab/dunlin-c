struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool, error: String?, data: T?
}
struct ModelProfile {
  let authentication: String?
  let keychainID: String
}
final class Callbacks {
  func isCancelled() -> Bool { false }
  func setNativeCancellation(_ action: (() -> Void)?) {}
}
var bundle = ""
var requests = [String]()
var rejected = true
var locked = false
var writes = 0
enum FixtureAccountAccess { case readOnly, renew }
func openPlanAccount(_ directory: URL, kind: String, access: FixtureAccountAccess) -> OpaquePointer? {
  var vault = dc_plan_vault(user: nil, load: { _, _, output in
    if locked { output?.pointee = nil; return 0 }
    output?.pointee = strdup(bundle)
    return 1
  }, save: { _, _, value in
    writes += 1
    bundle = String(cString: value!)
    return 1
  })
  var peer = dc_plan_http(user: nil, request: { _, method, url, token, _, status in
    let verb = String(cString: method!), path = String(cString: url!)
    requests.append(verb)
    if verb == "POST" {
      precondition(path.hasSuffix("/oauth/token"))
      status?.pointee = rejected ? 403 : 200
      return strdup(rejected ? #"{"error":"access_denied"}"# : #"{"access_token":"renewed","expires_in":3600}"#)
    }
    precondition(verb == "GET" && path.hasSuffix("/models") && String(cString: token!) == "renewed")
    status?.pointee = 200
    return strdup(#"{"data":[{"id":"kimi"}],"models":[{"slug":"chatgpt","visibility":"list"}]}"#)
  })
  return dc_plan_account_open(directory.path, kind, &vault, &peer)
}
@main struct Checks {
  @MainActor static func main() {
    var failures = 0
    func check(_ ok: Bool, _ name: String) {
      print(ok ? "PASS" : "FAIL", name)
      if !ok { failures += 1 }
    }
    var plan = PlanAccountState(signedIn: true, planEnabled: true, credentialExpiresAt: Int64.max,
                                phase: "waiting-browser", credentialID: "prior")
    var deep = DeepSeekAccountState(signedIn: true, phase: "waiting-browser", credentialID: "prior")
    check(!plan.canSaveConnection && !deep.canSaveConnection, "等待浏览器时不允许保存旧账号")
    plan.phase = "succeeded"; deep.phase = "succeeded"
    check(plan.canSaveConnection && deep.canSaveConnection, "授权完成后允许保存账号")
    plan.credentialExpiresAt = 0; deep.credentialID = ""
    check(!plan.canSaveConnection && !deep.canSaveConnection, "过期或空凭据不可保存")
    let denied = PlanAccountStore.message("plan_authorization_denied")
    check(denied.contains("拒绝") && !denied.contains("取消") &&
      PlanAccountStore.message("plan_login_cancelled").contains("取消"), "拒绝与主动取消可区分")
    func issue(_ error: String, _ status: Int? = nil) -> String {
      ProviderModelInventory(ok: false, models: nil, error: error, httpStatus: status).failureMessage(authentication: "kimi-account")
    }
    check(issue("account_models_response_invalid", 200).contains("格式"), "目录格式错误不能显示 HTTP 200 服务错误")
    check(issue("account_models_cancelled").contains("取消"), "取消不误报网络异常")
    check(issue("plan_account_busy").contains("稍后"), "账号占用可重试")
    check(issue("plan_models_unavailable").contains("套餐"), "无 HTTP 状态不推断网络错误")
    check(issue("plan_renewal_required").contains("服务商目录与批量设置"), "临期给出手动续期路径")
    let root = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
    for kind in ["kimi", "chatgpt"] {
      bundle = #"{"access_token":"old","refresh_token":"test","generation":"test-generation","client_id":"local","scope":"chatgpt.tokens.use.direct","expires_at":10}"#
      let original = bundle
      rejected = true; requests = []; writes = 0
      let handle = openPlanAccount(root, kind: kind, access: .readOnly)!
      let raw = dc_plan_account_request(handle, #"{"op":"state"}"#)!
      let data = Data(String(cString: raw).utf8)
      dc_free(raw); dc_plan_account_close(handle)
      let ref = try! JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self, from: data).data!.credentialID!
      func list(_ manual: Bool, _ id: String? = nil) -> ProviderModelInventory? {
        fetchNativeModelInventory(profile: ModelProfile(authentication: kind + "-account", keychainID: id ?? ref),
          directory: root, secret: nil, cancellation: Callbacks(), allowAccountRefresh: manual)
      }
      locked = true
      check(list(false)?.error == "plan_storage_unavailable", kind + " 保留钥匙串不可用状态")
      locked = false
      check(list(false)?.error == "plan_renewal_required" && list(true, "other")?.error == "account_selection_changed"
        && requests.isEmpty && writes == 0, kind + " 自动检查与错误代次零传输零写入")
      let failed = list(true)
      check(failed?.error == "plan_refresh_failed" && requests == ["POST"] && writes == 0 && original == bundle,
            kind + " 手动续期失败保留原凭据且不请求目录")
      check(failed?.failureMessage(authentication: kind + "-account").contains("续期") == true, kind + " 续期失败说明")
      rejected = false
      check(list(true)?.models?.first?.id == kind && requests == ["POST","POST","GET"] && writes == 1,
            kind + " 显式重试成功后使用新授权")
      check(list(false)?.models?.first?.id == kind && requests.last == "GET" && requests.count == 4 && writes == 1,
            kind + " 重开保留代次且不再次续期")
    }
    let rows = ModelListPage(Array(0..<23), page: 5)
    let image = ImageRenderer(content: ModelPageControls(rows: rows, page: .constant(2), label: "test")).cgImage
    check(rows.page == 2 && rows.items.first == 16 && (image?.width ?? 0) > 30, "SwiftUI 离屏渲染分页及末页回退")
    exit(failures == 0 ? 0 : 1)
  }
}
