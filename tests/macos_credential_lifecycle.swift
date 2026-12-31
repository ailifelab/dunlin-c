
// 桥接头不导入系统凭据适配器。测试进程不调用真实的钥匙串 API。
struct dc_macos_vault {
  let service: UnsafePointer<CChar>
  var status: Int
  let allow_interaction: Int
  let authentication_context: UnsafeRawPointer?
}

let fixtureGroup = "ABCDE12345.org.dunlin.desktop.vault"
var entitled = true
var locked = Set<String>()
var readStatus = errSecSuccess
var writeStatus = errSecSuccess
var items = [String: String]()
var reads = [String]()
var interactive = [String]()
var writes = [String]()
var failures = 0

func check(_ condition: Bool, _ label: String) {
  print(condition ? "PASS" : "FAIL", label)
  if !condition { failures += 1 }
}
func dc_macos_vault_copy_access_group(_ suffix: String) -> UnsafeMutablePointer<CChar>? {
  precondition(suffix == "org.dunlin.desktop.vault")
  return entitled ? strdup(fixtureGroup) : nil
}
func dc_macos_vault_copy_application_group(_ bundle: String) -> UnsafeMutablePointer<CChar>? { nil }

func verify(_ options: dc_macos_vault, _ group: String) {
  precondition(String(cString: options.service) == "org.dunlin.desktop.models" && group == fixtureGroup)
  if options.allow_interaction == 0 {
    let value = Unmanaged<LAContext>.fromOpaque(options.authentication_context!).takeUnretainedValue()
    precondition(value.interactionNotAllowed)
  } else {
    precondition(options.authentication_context == nil)
  }
}
func dc_macos_data_vault_load(
  _ options: inout dc_macos_vault, _ group: String, _ reference: String,
  _ out: inout UnsafeMutablePointer<CChar>?
) -> Int {
  verify(options, group)
  out = nil
  reads.append(reference)
  if options.allow_interaction == 1 { interactive.append(reference) }
  if readStatus != errSecSuccess {
    options.status = Int(readStatus)
    return 0
  }
  if locked.contains(reference) && options.allow_interaction == 0 {
    options.status = Int(errSecInteractionNotAllowed)
    return 0
  }
  if let item = items[reference] {
    out = strdup(item)
    return out == nil ? 0 : 1
  }
  options.status = Int(errSecItemNotFound)
  return 1
}
func dc_macos_data_vault_save(
  _ options: inout dc_macos_vault, _ group: String, _ reference: String, _ value: String
) -> Int {
  verify(options, group)
  writes.append(reference)
  if options.allow_interaction == 1 { interactive.append(reference) }
  options.status = Int(writeStatus)
  guard writeStatus == errSecSuccess else { return 0 }
  items[reference] = value.isEmpty ? nil : value
  return 1
}

let directory = URL(fileURLWithPath: CommandLine.arguments[1])
let reopening = CommandLine.arguments[2] == "reopen"
let endpoint = "https://fixture.invalid/v1"

func request(_ handle: OpaquePointer, _ payload: [String: Any]) throws -> [String: Any] {
  let bytes = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
  let raw = dc_workspace_request(handle, String(decoding: bytes, as: UTF8.self))!
  defer { dc_free(raw) }
  let text = String(cString: raw)
  precondition(!text.contains("fixture-value-"))
  let reply = try JSONSerialization.jsonObject(with: Data(text.utf8)) as! [String: Any]
  precondition(reply["ok"] as? Bool == true, reply["error"] as? String ?? "registry")
  return reply["data"] as! [String: Any]
}

let providers = [
  ["id": "one", "name": "One", "endpoint": endpoint, "protocolName": "chat",
   "authentication": "bearer", "credentialRevision": 4, "credentialID": "ref-one"] as [String: Any],
  ["id": "two", "name": "Two", "endpoint": endpoint, "protocolName": "chat",
   "authentication": "auto", "credentialRevision": 3, "credentialID": "ref-two"],
  ["id": "public", "name": "Public", "endpoint": endpoint, "protocolName": "chat",
   "authentication": "none"]
]
let models: [[String: Any]] = providers.map { provider in
  var model = provider
  model["providerID"] = provider["id"]
  model["id"] = "model-" + (provider["id"] as! String)
  model["model"] = "fixture"
  model["maxOutput"] = 256
  return model
}
let db = dc_open(directory.path)!
precondition(dc_bind_identity(db, "principal") != 0)
if !reopening {
  _ = try request(db, ["op": "config.save", "revision": 0, "providers": providers, "models": models])
  var renamed = providers
  renamed[0]["name"] = "New display name"
  _ = try request(db, ["op": "config.save", "revision": 1, "providers": renamed, "models": models])
}
let saved = try request(db, ["op": "config.list"])
let registry = try JSONDecoder().decode([ModelProfile].self,
  from: JSONSerialization.data(withJSONObject: saved["models"]!))
let one = registry.first { $0.providerID == "one" }!
let two = registry.first { $0.providerID == "two" }!
let anonymous = registry.first { $0.providerID == "public" }!
check(one.keychainID == "ref-one" && one.credentialRevision == 4 &&
      two.keychainID == "ref-two" && two.credentialRevision == 3, "registry keeps reference and revision")
items = ["ref-one":"fixture-value-1", "ref-two":"fixture-value-2"]
func resolve(_ model: ModelProfile, interact: Bool = false) -> Result<String, ModelCredentialError> {
  modelCredential(model, directory: directory, allowInteraction: interact)
}
func failure(_ result: Result<String, ModelCredentialError>) -> ModelCredentialError? {
  if case .failure(let failure) = result { return failure }
  return nil
}
let order = [one, two, one, two, one]
check(order.allSatisfy { (try? resolve($0).get()) == items[$0.keychainID] } &&
      reads == order.map(\.keychainID) && interactive.isEmpty && writes.isEmpty,
      reopening ? "cold process reuses saved provider references" : "switch A/B/A without prompt or mutation")
if reopening {
  dc_close(db)
  exit(failures == 0 ? 0 : 1)
}
let priorReads = reads
check((try? resolve(anonymous).get()) == "" && reads == priorReads, "no-auth never loads vault")
var other = one
other.credentialID = "foreign-reference"
if case .identityDenied? = failure(resolve(other, interact: true)) {
  check(reads == priorReads, "foreign reference denied before vault access")
} else { check(false, "foreign reference was not explicitly denied") }
other.credentialID = "ref-one\u{0}suffix"
check(failure(resolve(other)) != nil && reads == priorReads, "embedded NUL rejected before C bridge")
let beforeUnavailable = reads
let unavailable = failure(modelCredential(one, directory: directory.appendingPathComponent("absent")))
check(unavailable != nil && unavailable?.localizedDescription.contains("identity_credential_denied") == false &&
      reads == beforeUnavailable, "unavailable registry is distinct from identity denial")

entitled = false
let beforeSigning = reads
if case .unavailable(errSecMissingEntitlement)? = failure(resolve(one)) {
  check(reads == beforeSigning, "missing signed group fails before vault access")
} else { check(false, "missing signed group was not diagnosed") }
entitled = true
for profile in [one, two] {
  let key = profile.keychainID
  locked.insert(key)
  interactive.removeAll()
  check(failure(resolve(profile))?.requiresAuthorization == true && interactive.isEmpty,
        "passive locked read is silent")
  let count = reads.count
  check(failure(resolve(profile, interact: true))?.requiresAuthorization == true
        && interactive.isEmpty && reads.count == count && writes.isEmpty,
        "old interactive retry cannot request access or read a locked credential")
  locked.remove(key)
  check((try? resolve(profile).get()) == items[key] && reads.count == count+1
        && reads.last == key && interactive.isEmpty,
        "retry after unlock recovers exact " + (profile.authentication ?? "auto") + " reference silently")
  interactive.removeAll()
  readStatus = errSecUserCanceled
  if case .cancelled? = failure(resolve(profile)) {
    check(writes.isEmpty && interactive.isEmpty, "cancel does not delete, prompt or rotate")
  } else { check(false, "cancel was not distinguished") }
  readStatus = errSecDatabaseLocked
  if case .unavailable(errSecDatabaseLocked)? = failure(resolve(profile)) {
    check(writes.isEmpty, "locked database is not a missing key")
  } else { check(false, "lock was not distinguished") }
  readStatus = errSecAuthFailed
  let deniedCount = reads.count
  if case .unavailable(errSecInteractionNotAllowed)? = failure(resolve(profile)) {
    check(interactive.isEmpty && reads.count == deniedCount+1 && writes.isEmpty,
          "failed silent authorization is not repeated")
  } else { check(false, "silent denial was not distinguished") }
  interactive.removeAll()
  readStatus = errSecNotAvailable
  if case .unavailable(errSecNotAvailable)? = failure(resolve(profile)) {
    check(writes.isEmpty, "transient vault failure preserves configuration")
  } else { check(false, "temporary error was not distinguished") }
  readStatus = errSecSuccess
  check((try? resolve(profile).get()) == items[key], "same credential works after transient failure")
  let item = items.removeValue(forKey: key)!
  if case .missing? = failure(resolve(profile)) {
    check(writes.isEmpty, "known missing key cannot fall back to anonymous or another provider")
  } else { check(false, "required key was not reported missing") }
  items[key] = item
}
let actual = items
for raw in ["value\r\nother", "value\u{0}other", "value\nother", String(repeating: "x", count: 16385)] {
  if case .failure(.invalid) = writeCredential("staged", raw, allowInteraction: false) {
    check(items == actual && writes.isEmpty, "invalid staged value rejected before vault access")
  } else {
    check(false, "invalid staged value reached the vault")
    items = actual
    writes.removeAll()
  }
}
for blank in ["", "   ", " \t", "\u{3000}"] {
  if case .failure = writeCredential("staged", blank, allowInteraction: false) {
    check(items == actual && writes.isEmpty, "empty replacement is never a successful staged key")
  } else { check(false, "empty replacement committed") }
}
writeStatus = errSecDatabaseLocked
if case .failure(.unavailable(errSecDatabaseLocked)) = writeCredential("ref-one", "fixture-value-new", allowInteraction: false) {
  check(items["ref-one"] == actual["ref-one"], "failed rotation preserves prior item")
} else { check(false, "failed rotation unexpectedly succeeded") }
writeStatus = errSecSuccess
try writeCredential("staged", "fixture-value-new", allowInteraction: false).get()
check(items["staged"] == "fixture-value-new" && saveCredential("staged", "", allowInteraction: false)
      && items == actual, "nonblank staging and explicit rollback remain available")
let route = TurnCredentialRoute(endpoint: endpoint, model: "fixture", protocolName: "chat",
  providerID: "one", authentication: "bearer", credentialID: "ref-one", credentialRevision: 4)
check((try? modelCredential(two, directory: directory, admittedTurn: route).get()) == items["ref-one"],
      "admitted turn keeps original reference")
let old = items.removeValue(forKey: "ref-one")
if case .missing? = failure(modelCredential(two, directory: directory, admittedTurn: route)) {
  check(reads.last == "ref-one", "original item missing never uses current profile")
} else { check(false, "missing admitted credential fell back") }
items["ref-one"] = old
// 账号查询与后台续期共用进程锁。锁忙时没有证据证明用户已经退出。
var plan = one
plan.authentication = "chatgpt-account"
plan.providerID = "plan"
plan.credentialID = "fixture-plan-ref"
let lock = open(directory.appendingPathComponent(".dunlin-plan-chatgpt.lock").path,
                O_CREAT | O_RDWR, 0o600)
precondition(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0)
let planRoute = TurnCredentialRoute(endpoint: "https://api.openai.com/v1", model: "fixture",
  protocolName: "responses", providerID: "plan", authentication: "chatgpt-account",
  credentialID: plan.credentialID, credentialRevision: 1)
let beforeLock = reads
let blocked = failure(modelCredential(plan, directory: directory, allowAccountRefresh: false, admittedTurn: planRoute))
check(blocked != nil && blocked?.localizedDescription.contains("重新登录") == false && beforeLock == reads,
      "account lock contention does not mean sign-in expired")
precondition(flock(lock, LOCK_UN) == 0)
close(lock)
let missing = failure(modelCredential(plan, directory: directory, allowAccountRefresh: false, admittedTurn: planRoute))
if case .accountSignInRequired? = missing {
  check(reads.count == beforeLock.count + 1, "absent login remains distinguishable from contention")
} else { check(false, "absent login not identified") }
let planKey = reads.last!
precondition(planKey.hasPrefix("plan-chatgpt-"))
plan.credentialID = planKey + "-0123456789abcdef"
let savedRoute = TurnCredentialRoute(endpoint: planRoute.endpoint, model: planRoute.model,
  protocolName: planRoute.protocolName, providerID: "plan", authentication: "chatgpt-account",
  credentialID: plan.credentialID, credentialRevision: 1)
func bundle(_ expiry: Int) -> String {
  #"{"access_token":"fixture-value-plan","scope":"chatgpt.tokens.use.direct","generation":"0123456789abcdef","expires_at":\#(expiry)}"#
}
items[planKey] = bundle(0)
let beforeExpiry = writes
let expired = failure(modelCredential(plan, directory: directory, allowAccountRefresh: false, admittedTurn: savedRoute))
check(expired != nil && expired?.localizedDescription.contains("重新登录") == false &&
      items[planKey] == bundle(0) && beforeExpiry == writes,
      "read-only expired access token does not force sign-in or mutate bundle")
check(expired?.localizedDescription.contains("已过期") == true, "known local expiry is identified explicitly")
items[planKey] = bundle(Int(Date().timeIntervalSince1970) + 600)
let valid = try? modelCredential(plan, directory: directory, allowAccountRefresh: false, admittedTurn: savedRoute).get()
check(valid == "fixture-value-plan" && writes == beforeExpiry, "renewed access token works on same generation")
let changed = failure(modelCredential(plan, directory: directory, allowAccountRefresh: false, admittedTurn: planRoute))
check(changed?.localizedDescription.contains("已变化") == true && writes == beforeExpiry,
      "changed account generation cannot replace the old admitted reference")
dc_close(db)
exit(failures == 0 ? 0 : 1)
