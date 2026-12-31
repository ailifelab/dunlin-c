// 只在此测试宿主实现 Swift 的密钥库和传输边界。目录调用和 C 账号解析使用产品代码。
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool
  let error: String?
  let data: T?
}
struct ModelProfile {
  let authentication: String?
  let keychainID: String
}
final class Callbacks {
  func isCancelled() -> Bool { false }
  func setNativeCancellation(_ cancel: (() -> Void)?) {}
}
var initial = ""
var onSecondRead = ""
var reads = 0
var writes = 0
var requests = 0
var statusCode = 200
func readSlot(_ context: UnsafeMutableRawPointer?, _ name: UnsafePointer<CChar>?,
              _ target: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> Int32 {
  reads += 1
  target?.pointee = strdup(reads == 1 ? initial : onSecondRead)
  return 1
}
func catalog(_ context: UnsafeMutableRawPointer?, _ method: UnsafePointer<CChar>?,
             _ url: UnsafePointer<CChar>?, _ token: UnsafePointer<CChar>?,
             _ body: UnsafePointer<CChar>?, _ status: UnsafeMutablePointer<Int>?) -> Int32 {
  requests += 1
  status?.pointee = statusCode
  precondition(String(cString: method!) == "GET" && String(cString: url!).hasSuffix("/models"))
  precondition(String(cString: token!) == "test-token")
  return 1
}
enum FixtureAccountAccess { case readOnly, renew }
func openPlanAccount(_ root: URL, kind: String, access: FixtureAccountAccess) -> OpaquePointer? {
  precondition(access == .readOnly)
  var vault = dc_plan_vault(user: nil, load: readSlot, save: { _,_,_ in writes += 1; return 0 })
  var transport = dc_plan_http(user: nil, request: { user, method, url, token, body, status in
    _ = catalog(user, method, url, token, body, status)
    return strdup(#"{"data":[{"id":"fixture"}],"models":[{"slug":"fixture","visibility":"list"}]}"#)
  })
  return dc_plan_account_open(root.path, kind, &vault, &transport)
}
func openDeepSeekAccount(_ root: URL, access: FixtureAccountAccess) -> OpaquePointer? {
  precondition(access == .readOnly)
  var vault = dc_deepseek_vault(user: nil, load: readSlot, save: { _,_,_ in writes += 1; return 0 })
  var transport = dc_deepseek_http(user: nil, request: { user, method, url, token, body, status in
    _ = catalog(user, method, url, token, body, status)
    return strdup(#"{"data":[{"id":"deepseek-flash"}]}"#)
  })
  return dc_deepseek_account_open(root.path, &vault, &transport)
}
@main struct Run {
  static func main() {
    let root = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
    for kind in ["kimi", "chatgpt", "deepseek"] {
      let deep = kind == "deepseek"
      initial = deep ? "test-token" :
        #"{"generation":"first-generation","access_token":"test-token","refresh_token":"test-refresh","client_id":"local","scope":"chatgpt.tokens.use.direct","expires_at":4102444800}"#
      reads = 0
      let id: String
      if deep {
        let account = openDeepSeekAccount(root, access: .readOnly)!
        let raw = dc_deepseek_account_request(account, #"{"op":"status"}"#)!
        id = try! JSONDecoder().decode(WorkspaceReply<DeepSeekAccountState>.self, from: Data(String(cString: raw).utf8)).data!.credentialID
        dc_free(raw)
        dc_deepseek_account_close(account)
      } else {
        let account = openPlanAccount(root, kind: kind, access: .readOnly)!
        let raw = dc_plan_account_request(account, #"{"op":"state"}"#)!
        id = try! JSONDecoder().decode(WorkspaceReply<PlanAccountState>.self, from: Data(String(cString: raw).utf8)).data!.credentialID!
        dc_free(raw)
        dc_plan_account_close(account)
      }
      func fetch(_ next: String, _ status: Int = 200) -> ProviderModelInventory {
        reads = 0
        writes = 0
        requests = 0
        statusCode = status
        onSecondRead = next
        let result = fetchNativeModelInventory(profile: ModelProfile(authentication: kind + "-account", keychainID: id),
          directory: root, secret: nil, cancellation: Callbacks(), allowAccountRefresh: false)!
        precondition(reads == 2 && writes == 0)
        return result
      }
      let other = deep ? "other-token" : initial.replacingOccurrences(of: "first-generation", with: "other-generation")
      precondition(fetch(other).error == "account_selection_changed" && requests == 0)
      if !deep {
        let expired = initial.replacingOccurrences(of: "4102444800", with: "1")
        precondition(fetch(expired).error == "plan_renewal_required" && requests == 0)
      }
      for status in [401, 403, 429, 503] {
        let result = fetch(initial, status)
        precondition(!result.ok && result.httpStatus == status && requests == 1)
      }
      let success = fetch(initial)
      precondition(success.ok && success.models?.count == 1 && requests == 1)
      print("PASS Swift/C", kind, "generation race, noninteractive catalog, HTTP errors, recovery")
    }
  }
}
