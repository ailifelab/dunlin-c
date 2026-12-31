// 记录各阶段实际所在的队列。正常路径全部转发给 Foundation，故障只注入最终编码。
enum Trace {
  static let key = DispatchSpecificKey<String>()
  static var steps: [String] = []
  static var throwOnWrite = false
  static func mark(_ name: String) {
    let queue = Thread.isMainThread ? "main" : (DispatchQueue.getSpecific(key: key) ?? "other")
    steps.append(queue + "." + name)
  }
}
struct JSONEncoder {
  func encode<T: Encodable>(_ value: T) throws -> Data {
    Trace.mark("encode")
    return try Foundation.JSONEncoder().encode(value)
  }
}
enum JSONSerialization {
  static func jsonObject(with data: Data) throws -> Any {
    Trace.mark("parse")
    return try Foundation.JSONSerialization.jsonObject(with: data)
  }
  static func data(withJSONObject object: Any, options: Foundation.JSONSerialization.WritingOptions) throws -> Data {
    Trace.mark("write")
    if Trace.throwOnWrite { throw CocoaError(.coderInvalidValue) }
    return try Foundation.JSONSerialization.data(withJSONObject: object, options: options)
  }
}

// 只在原生请求、身份回执和偏好落盘处提供内存边界。队列与主线程之间按提交、回执顺序交接。
struct ConfigDiagnostic {}
func configDiagnosticMessage(_ x: ConfigDiagnostic) -> String { fatalError("未注入诊断") }
struct WorkspaceReply<T> {
  let ok: Bool, error: String?, data: T?
}
// 与原生句柄一样只交给一条串行队列。主线程在放行前写入样本、收到完成回调后才检查结果。
final class Channel: @unchecked Sendable {
  let serial: DispatchQueue
  var raw: Channel { self }
  var request = "", principal = "", denied = false
  var reply: WorkspaceReply<ConfigRegistry>?
  init(_ label: String) {
    serial = DispatchQueue(label: label, qos: .utility)
    serial.setSpecific(key: Trace.key, value: label)
  }
}
func dc_identity_access_error(_ h: Channel, _ principal: String) -> [CChar]? {
  Trace.mark("access")
  h.principal = principal
  return h.denied ? Array("identity_denied".utf8CString) : nil
}
func dc_workspace_request(_ h: Channel, _ raw: String) -> WorkspaceReply<ConfigRegistry>? {
  Trace.mark("request")
  precondition(h.request.isEmpty)
  h.request = raw
  return h.reply
}
// 此宿主只验证配置请求编码，合成回执没有待清理条目；进入凭据清理即失败。
func retireCommandCredential(_ reference: String) -> Bool { fatalError("不应清理凭据") }
@MainActor final class WorkspaceStore {
  var error = ""
  nonisolated func credentialRetained(_ h: Channel, principal: String, reference: String) -> Bool? {
    fatalError("不应查询凭据引用")
  }
  struct Owner { let id: String }
  var identityEpoch: Int64 = 2, configRevision: Int64 = 7
  var currentIdentity: Owner? = Owner(id: "A")
  var handle: Channel? = Channel("runtime"), configurationWorker: Channel? = Channel("worker")
  var queue: DispatchQueue { handle!.serial }
  var configurationQueue: DispatchQueue { configurationWorker!.serial }
  var profiles = [ModelProfile](), providers = [ProviderProfile]()
  var connectionTests = [ProviderConnectionTest](), modelIssues = [ModelConfigIssue]()
  var profileID = "", defaultProfileID = ""
  var configurationReady = true, busy = false, hasChatRuns = false, creatingChat = false
  var switchingModel = false, workspaceTransitioning = false, terminating = false, checkingConnection = false
  var configurationWaitingForAdmission = false, runningModelIDs = Set<String>()
  var configSaving = false
  var generalPreferences = GeneralPreferences(), savedPreferences: GeneralPreferences?
  var savedDefault: String?
  func saveSettings() {
    precondition(!configSaving && configRevision == 8)
    Trace.mark("settings")
    savedPreferences = generalPreferences
    savedDefault = defaultProfileID
  }
  nonisolated func decode<T>(_ reply: T?, as: T.Type) -> T? { reply }
}

@main enum SaveChecks {
  static var failures = 0
  static func check(_ ok: Bool, _ name: String) {
    if !ok { failures += 1 }
    print(ok ? "PASS" : "FAIL", name)
  }
  @MainActor static func early(_ name: String) {
    let s = WorkspaceStore()
    var p = ProviderProfile(id: "owner")
    var m = p.applying(to: ModelProfile(id: "m"))
    switch name {
    case "模型温度": m.temperature = .nan
    case "退避抖动": p.retryPolicy = .configured(.init(mode: "normal", backoff: .init(jitterRatio: .infinity)))
    case "模型仍在运行": s.profiles = [m]; s.runningModelIDs = [m.id]; m.providerID = "other"
    case "等候准入": s.configurationWaitingForAdmission = true
    case "无存储句柄": s.handle = nil; s.configurationWorker = nil
    default: s.busy = true
    }
    var outcome: [Bool] = []
    s.saveConfiguration(models: [m], providers: [p]) { ok, message in
      outcome.append(!ok && !message.isEmpty && Thread.isMainThread)
    }
    check(outcome == [true] && !s.configSaving && s.savedDefault == nil && s.configRevision == 7,
          name + "同步拒绝，无保存副作用")
  }

  @MainActor static func exercise(_ name: String) async throws {
    Trace.steps = []
    Trace.throwOnWrite = name.hasSuffix("编码故障")
    let s = WorkspaceStore()
    let fallback = name == "备用队列"
    if fallback { s.configurationWorker = nil }
    let h = s.configurationWorker ?? s.handle!
    let owner = ProviderProfile(id: "p", name: "合成连接", authentication: "bearer",
      credentialRevision: 6, credentialID: "fixture-ref",
      retryPolicy: .configured(.init(mode: "normal", backoff: .init(jitterRatio: 0.25))))
    let first = owner.applying(to: ModelProfile(id: "old", name: "原配置", model: "first", chatVisible: false))
    let added = owner.applying(to: ModelProfile(id: "new", name: "中文 / 模型", model: "second", temperature: 0.75))
    if !fallback {
      s.profiles = [first]; s.providers = [owner]; s.profileID = first.id
    }
    let advice = ContextAdviceApplication(model: added.id, previewRequest: #"{"selection":"abc"}"#,
      expectedFingerprint: String(repeating: "a", count: 64), selectedWindow: 32768)
    let changed = name.hasPrefix("切身份")
    let report = name != "切身份不报告"
    let rotation = changed && report ? ["replacement": "fixture-ref"] : nil
    let rejected = name == "版本冲突" || name == "切身份失败" || Trace.throwOnWrite
    h.denied = name == "身份拒绝"
    h.reply = rejected ? .init(ok: false, error: "configuration_revision_conflict", data: nil)
      : .init(ok: true, error: nil, data: ConfigRegistry(revision: 8, models: [first, added],
        providers: [owner], connectionTests: nil, modelIssues: nil))
    if name == "没有回执" { h.reply = nil }
    // 队列尚未放行时修改界面状态，确认输入按发起时取值，偏好按提交后取值。
    h.serial.suspend()
    var models = [first, added], providers = [owner]
    let outcome: (Bool, String) = await withCheckedContinuation { done in
      s.saveConfiguration(models: models, providers: providers, credentialRotation: rotation,
                          contextAdviceApplication: fallback ? nil : advice) { ok, message in
        Trace.mark("completion")
        done.resume(returning: (ok, message))
      }
      if !Trace.throwOnWrite {
        var blocked = false
        s.saveConfiguration(models: [], providers: []) { ok, _ in blocked = !ok }
        precondition(s.configSaving && blocked)
      }
      models[0].name = "后来输入"
      providers[0].credentialRevision = 99
      s.generalPreferences.sendKey = .commandReturn
      if changed {
        s.identityEpoch += 1
        s.currentIdentity = .init(id: "B")
        s.configRevision = 100
        s.configSaving = true
      }
      h.serial.resume()
    }
    let q = fallback ? "runtime." : "worker."
    if name == "正常保存" || fallback { print("顺序", Trace.steps.joined(separator: " ")) }
    let encoding = Trace.steps.filter { $0.hasSuffix(".encode") || $0.hasSuffix(".parse") || $0.hasSuffix(".write") }
    check(encoding == (fallback ? ["encode", "parse", "encode", "parse", "write"]
                                : ["encode", "parse", "encode", "parse", "encode", "parse", "write"]).map { q + $0 },
          name + "编码、解析和排序都在原串行队列")
    check(Trace.steps.last == "main.completion" && Trace.steps.filter { $0.hasSuffix(".completion") }.count == 1,
          name + "主线程恰好回调一次")
    if !Trace.throwOnWrite && !h.denied {
      let payload = try Foundation.JSONSerialization.jsonObject(with: Data(h.request.utf8)) as! [String: Any]
      let m = (payload["models"] as! [[String: Any]])[0]
      let p = (payload["providers"] as! [[String: Any]])[0]
      let a = payload["contextAdviceApplication"] as? [String: Any]
      check(payload["credentialRotation"] as? [String:String] == rotation, name + "凭据轮换标记随原请求保存")
      let sorted = try Foundation.JSONSerialization.data(withJSONObject: payload, options: .sortedKeys)
      check(h.principal == "A" && payload["op"] as? String == "config.save" && payload["revision"] as? Int == 7
            && m["name"] as? String == first.name && p["credentialRevision"] as? Int == 6
            && m["credentialID"] as? String == "fixture-ref" && p["credentialID"] as? String == "fixture-ref"
            && (fallback ? a == nil : a?["previewRequest"] as? String == advice.previewRequest)
            && sorted == Data(h.request.utf8) && Trace.steps.contains(q + "request"),
            name + "提交版本、原始快照、排序、凭据引用和可选费用建议")
    } else {
      check(h.request.isEmpty && h.principal == (h.denied ? "A" : ""), name + "不触发原生保存")
    }
    if changed {
      check(outcome.0 == (report && !rejected) && outcome.1.contains("身份已变化") && s.configRevision == 100
            && s.profiles == [first] && s.configSaving && s.savedDefault == nil,
            name + "不覆盖新身份，不丢失旧提交回执")
    } else if name == "正常保存" || fallback {
      check(outcome.0 && outcome.1.isEmpty && s.profiles == [first, added] && !s.configSaving
            && s.savedPreferences?.sendKey == .commandReturn && s.savedDefault == (fallback ? "new" : "")
            && s.profileID == (fallback ? "new" : "old") && Trace.steps.suffix(2) == ["main.settings", "main.completion"],
            name + "先应用配置，再保存最新偏好，最后回调")
    } else {
      check(!outcome.0 && !outcome.1.isEmpty && !s.configSaving && s.configRevision == 7
            && s.profiles == [first] && s.savedDefault == nil, name + "解除忙碌，不写偏好或替换原配置")
    }
  }
  @MainActor static func main() async throws {
    for name in ["模型温度", "退避抖动", "模型仍在运行", "等候准入", "无存储句柄", "忙碌"] { early(name) }
    for name in ["正常保存", "备用队列", "身份拒绝", "版本冲突", "没有回执", "编码故障",
                 "切身份已提交", "切身份不报告", "切身份失败", "切身份编码故障"] { try await exercise(name) }
    print("failures", failures)
    if failures > 0 { exit(1) }
  }
}
