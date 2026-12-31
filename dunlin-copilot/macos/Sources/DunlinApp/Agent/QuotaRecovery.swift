import CDesktop
import CryptoKit
import Foundation

// Keep only timing and the names of the exhausted limits. A timer alone
// never grants permission to retry a paid request.
struct QuotaRecovery: Equatable, Codable {
  let route: String
  var checkAt: Date
  var blocked: Set<String> = []
  var attempts = 0
  var known: Set<String> = []
  var retryDepth = 0
  var lookupUnavailable = false
  // Optional for tickets written by earlier builds.
  var retryAfter: Date?
  var resetDates: [String: Date]?
  var automatic: Bool?
  // 只用于关联本机暂停回执，不携带重试授权。
  var pauseReceipt: String?
  var needsPlanEvidence: Bool?

  static func label(_ key: String) -> String {
    switch key {
    case "5h", "timed-300": return appText("quota_recovery.hours_78d5c1060")
    case "7d", "timed-10080": return appText("quota_recovery.days_38eefacbb")
    case "1d", "timed-1440": return appText("quota_recovery.hours_924835674")
    case "1h", "timed-60": return appText("quota_recovery.hour_5482d1abc")
    case "30d", "timed-43200": return appText("quota_recovery.days_84ad2952a")
    case "month": return appText("quota_recovery.month_2127bf0d1")
    case "monthTotal": return appText("quota_recovery.membership_month_3ef5057bb")
    case "monthCode": return appText("quota_recovery.month_ad37fcea7")
    case "balance": return appText("quota_recovery.available_balance_ffcbda29a")
    case "tokens": return "Token"
    default:
      if key.hasPrefix("timed-"), let minutes = Int(key.dropFirst(6)) { return appText("quota_recovery.minutes_c65627ead", "\(minutes)") }
      return appText("quota_recovery.packages_c1cfa1340")
    }
  }

  var limitTitle: String {
    guard !blocked.isEmpty else { return appText("quota_limit_banner.services_restricted_tasks_susp_bebbc2a2c") }
    return appText("quota.exhausted", blocked.sorted().map(Self.label).joined(separator: appText("common.list_separator")))
  }

  var resumeAfter: Date? {
    let latest = blocked.compactMap { resetDates?[$0] }.max()
    return [latest, retryAfter].compactMap { $0 }.max()
  }

  static func isPlan(_ model: ModelProfile) -> Bool {
    if model.authentication == "kimi-account" || model.authentication == "chatgpt-account" { return true }
    let endpoint = model.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    return endpoint == "https://api.kimi.com/coding/v1" || endpoint == "https://api.kimi.ai/coding/v1"
  }

  static func routeKey(_ model: ModelProfile) -> String {
    let fields = [model.endpoint, model.model, model.protocolName, model.authentication ?? "auto",
                  model.providerID ?? "", model.keychainID, String(model.credentialRevision ?? 0)]
    return SHA256.hash(data: Data(fields.map { "\($0.utf8.count):\($0)" }.joined().utf8))
      .map { String(format: "%02x", $0) }.joined()
  }

  // Missing or partial data must not turn a previously empty window into credit.
  mutating func observe(_ snapshot: ProviderUsageSnapshot?, now: Date) -> Bool {
    let time = now.timeIntervalSinceReferenceDate
    var sample = dc_agent_quota_sample(now: time, earliest_reset: time,
      retry_after: retryAfter?.timeIntervalSinceReferenceDate ?? time,
      attempts: attempts, retry_depth: retryDepth, complete: false, blocked: true,
      needs_plan: needsPlanEvidence == true, long_window: false)
    if let snapshot { collect(snapshot, now: now, into: &sample) }
    let decision = dc_agent_quota_recheck(sample)
    attempts = decision.attempts
    checkAt = Date(timeIntervalSinceReferenceDate: decision.check_at)
    lookupUnavailable = decision.unavailable
    return decision.ready
  }

  private mutating func collect(_ snapshot: ProviderUsageSnapshot, now: Date,
                                into sample: inout dc_agent_quota_sample) {
    var seen = Set<String>(), empty = Set<String>(), dates = resetDates ?? [:]
    for window in snapshot.windows ?? [] {
      let assessment = window.assessment
      guard assessment.valid else { return }
      if assessment.long_window { sample.long_window = true }
      let key = window.window == "timed" ? "timed-\(window.minutes ?? 0)" : window.window
      seen.insert(key)
      if assessment.empty {
        empty.insert(key)
        if let date = window.resetDate, date > now { dates[key] = max(date, dates[key] ?? date) }
      }
    }
    if let tokens = snapshot.remainingTokens {
      seen.insert("tokens")
      if tokens == 0 { empty.insert("tokens") }
    }
    // A Kimi booster wallet is optional and cannot override a plan window.
    if seen.isEmpty, let balances = snapshot.balances, !balances.isEmpty {
      let explicit = balances.contains { $0.kind == "available" }
      if explicit || balances.allSatisfy({ $0.kind == "recharge" || $0.kind == "bonus" }) {
        var positive = false
        for balance in balances where !explicit || balance.kind == "available" {
          let credit = balance.credit()
          guard credit >= 0 else { return }
          if credit > 0 { positive = true }
        }
        seen.insert("balance")
        if !positive { empty.insert("balance") }
      }
    }
    // A stale positive reading cannot lift a limit before its published reset.
    for (key, date) in dates where date > now { empty.insert(key) }
    resetDates = dates.filter { empty.contains($0.key) || !seen.contains($0.key) }
    known.formUnion(seen)
    blocked.subtract(seen)
    blocked.formUnion(empty)
    sample.complete = !seen.isEmpty && known.isSubset(of: seen)
    sample.blocked = !blocked.isEmpty
    if let next = resetDates?.values.lazy.filter({ $0 > now }).min() {
      sample.earliest_reset = next.timeIntervalSinceReferenceDate
    }
  }
}

// 主线程处理同用户控制请求。票据被刷新或已进入执行时拒绝旧请求。
struct QuotaPauseRequest: Decodable {
  let id, identity, chat, run, action, snapshot: String
  let epoch: Int64

  @MainActor func apply(to tickets: inout [ChatRestart], in directory: URL) throws {
    guard action == "quotaPause", let index = tickets.firstIndex(where: { $0.chat == chat }) else { return }
    let ticket = tickets[index]
    guard ticket.identity == identity, ticket.run == run,
          let paused = try ticket.pausingQuota(in: directory, receipt: id, snapshot: snapshot) else { return }
    tickets[index] = paused
  }
}

extension ChatRestart {
  // 两个入口都须核对磁盘上的完整票据。跨进程确认还绑定 Command 显示时的原始字节。
  @MainActor func pausingQuota(in directory: URL, receipt: String, snapshot: String? = nil) throws -> Self? {
    guard !exiting, quota?.automatic == true else { return nil }
    let url = Self.url(directory, chat: chat)
    let data = try Data(contentsOf: url)
    if let snapshot, SHA256.hash(data: data).map({ String(format: "%02x", $0) }).joined() != snapshot {
      return nil
    }
    guard try JSONDecoder().decode(Self.self, from: data) == self else { return nil }
    var ticket = self
    ticket.quota?.automatic = false
    ticket.quota?.pauseReceipt = receipt
    // 先原子替换磁盘票据。原票据失效使在途额度回调无法继续。
    try ticket.save(in: directory)
    return ticket
  }
}
