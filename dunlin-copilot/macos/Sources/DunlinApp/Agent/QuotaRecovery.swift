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
  var needsPlanEvidence: Bool?

  static func label(_ key: String) -> String {
    switch key {
    case "5h", "timed-300": return "5 小时"
    case "7d", "timed-10080": return "7 天"
    case "1d", "timed-1440": return "24 小时"
    case "1h", "timed-60": return "1 小时"
    case "30d", "timed-43200": return "30 天"
    case "month": return "月度"
    case "monthTotal": return "本月会员"
    case "monthCode": return "本月 Kimi Code"
    case "balance": return "可用余额"
    case "tokens": return "Token"
    default:
      if key.hasPrefix("timed-"), let minutes = Int(key.dropFirst(6)) { return "\(minutes) 分钟" }
      return "套餐"
    }
  }

  var limitTitle: String {
    guard !blocked.isEmpty else { return "服务商限流，任务已暂停" }
    return blocked.sorted().map(Self.label).joined(separator: "、") + "额度已用尽"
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
    let initial = attempts == 0
    attempts = min(6, attempts + 1)
    let exponent = min(5, max(0, attempts - 1 + retryDepth))
    checkAt = now.addingTimeInterval(min(900, 30 * pow(2, Double(exponent))))
    lookupUnavailable = true
    defer {
      if let retryAfter { checkAt = max(checkAt, retryAfter) }
    }
    guard let snapshot else { return false }
    var seen = Set<String>(), empty = Set<String>(), dates = resetDates ?? [:]
    for window in snapshot.windows ?? [] {
      guard window.displayText != nil else { return false }
      let key = window.window == "timed" ? "timed-\(window.minutes ?? 0)" : window.window
      seen.insert(key)
      if window.remainingPercent <= 0 || window.remaining == 0 {
        empty.insert(key)
        if let date = window.resetDate, date > now { dates[key] = max(date, dates[key] ?? date) }
      }
    }
    if let tokens = snapshot.remainingTokens {
      seen.insert("tokens")
      if tokens == 0 { empty.insert("tokens") }
    }
    // A Kimi booster wallet is optional and cannot override a plan window.
    let balances = snapshot.balances ?? []
    var available = balances.filter { $0.kind == "available" }
    if available.isEmpty && balances.allSatisfy({ $0.kind == "recharge" || $0.kind == "bonus" }) {
      available = balances  // DeepSeek account wallets
    }
    if !seen.isEmpty { available = [] }
    if !available.isEmpty {
      seen.insert("balance")
      guard available.allSatisfy({ $0.displayText != nil }) else { return false }
      if !available.contains(where: { (Decimal(string: $0.amount, locale: Locale(identifier: "en_US_POSIX")) ?? 0) > 0 }) {
        empty.insert("balance")
      }
    }
    // A stale positive reading cannot lift a limit before its published reset.
    for (key, date) in dates where date > now { empty.insert(key) }
    resetDates = dates.filter { empty.contains($0.key) || !seen.contains($0.key) }
    known.formUnion(seen)
    lookupUnavailable = seen.isEmpty || !known.isSubset(of: seen)
    blocked.subtract(seen)
    blocked.formUnion(empty)
    if let next = resetDates?.values.filter({ $0 > now }).min() { checkAt = next }
    // An isolated positive 5h reading does not establish weekly availability.
    if needsPlanEvidence == true && blocked.isEmpty {
      let longWindow = seen.contains { key in
        ["7d","month","monthCode","monthTotal","30d","plan"].contains(key) ||
          (key.hasPrefix("timed-") && (Int(key.dropFirst(6)) ?? 0) >= 10080)
      }
      if !longWindow { lookupUnavailable = true }
    }
    // HTTP 429 may coexist with a positive cached balance. Require another
    // check after a delay even when the first response reports spare credit.
    return !initial && !lookupUnavailable && blocked.isEmpty && (retryAfter ?? .distantPast) <= now
  }
}
