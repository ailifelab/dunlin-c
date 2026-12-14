import CDesktop
import SwiftUI

struct ProviderUsageSnapshot: Decodable, Sendable {
  struct Balance: Decodable, Sendable {
    let currency: String
    let amount: String
    let kind: String

    var displayText: String? {
      guard currency.utf8.count == 3, currency.utf8.allSatisfy({ (65...90).contains($0) }),
        !amount.isEmpty, amount.utf8.count <= 64
      else { return nil }
      let magnitude = amount.hasPrefix("-") ? amount.dropFirst() : amount[...]
      let components = magnitude.split(separator: ".", omittingEmptySubsequences: false)
      guard !magnitude.isEmpty, components.count <= 2,
        components.allSatisfy({ !$0.isEmpty && $0.utf8.allSatisfy { (48...57).contains($0) } })
      else { return nil }
      let label: String
      switch kind {
      case "available": label = "可用余额"
      case "recharge": label = "充值余额"
      case "cash": label = "现金余额"
      case "voucher": label = "代金券余额"
      case "bonus": label = "赠送余额"
      default: return nil
      }
      // Round the decimal spelling directly, including balances beyond Double precision.
      let fraction = components.count == 2 ? String(components[1]) : ""
      let padded = fraction + "000"
      var digits = Array((String(components[0]) + padded.prefix(2)).utf8)
      if padded.utf8.dropFirst(2).first! >= 53 {
        var carry = true
        for index in digits.indices.reversed() {
          if digits[index] < 57 { digits[index] += 1; carry = false; break }
          digits[index] = 48
        }
        if carry { digits.insert(49, at: 0) }
      }
      let sign = amount.hasPrefix("-") && digits.contains(where: { $0 != 48 }) ? "-" : ""
      digits.insert(46, at: digits.count - 2)
      return "\(label) \(currency) \(sign)\(String(decoding: digits, as: UTF8.self))"
    }
  }

  struct Window: Decodable, Sendable {
    let window: String
    let remainingPercent: Double
    var minutes: Int?
    var remaining: UInt64?
    var limit: UInt64?
    var resetAt: String?
    var resetEpoch: Int64?

    var resetDate: Date? {
      if let resetEpoch, resetEpoch > 0 { return Date(timeIntervalSince1970: Double(resetEpoch)) }
      guard let resetAt else { return nil }
      return (try? Date(resetAt, strategy: .iso8601)) ??
        (try? Date(resetAt, strategy: .iso8601.time(includingFractionalSeconds: true)))
    }

    var displayText: String? {
      guard (0...100).contains(remainingPercent) else { return nil }
      let label: String
      switch window {
      case "5h": label = "5 小时"
      case "7d": label = "7 天"
      case "1h": label = "1 小时"
      case "1d": label = "24 小时"
      case "30d": label = "30 天"
      case "month": label = "每月"
      case "plan": label = "套餐"
      case "timed":
        guard let minutes, (1...525600).contains(minutes) else { return nil }
        if minutes % 1440 == 0 { label = "\(minutes / 1440) 天" }
        else if minutes % 60 == 0 { label = "\(minutes / 60) 小时" }
        else { label = "\(minutes) 分钟" }
      case "monthTotal": label = "本月会员"
      case "monthCode": label = "本月 Kimi Code"
      default: return nil
      }
      let percentStyle = FloatingPointFormatStyle<Double>.Percent().precision(.fractionLength(0...2))
      // Account usage can be projected from a used ratio as (1 - ratio) * 100.
      // Allow one step of rounding at the interior cutoffs without rounding away either endpoint.
      let projectionRounding = (100.0).ulp
      let value: String
      switch remainingPercent {
      case let amount where amount > 0 && amount < 0.01 - projectionRounding:
        value = "<" + 0.0001.formatted(percentStyle)
      case let amount where amount > 99.99 + projectionRounding && amount < 100:
        value = ">" + 0.9999.formatted(percentStyle)
      default:
        value = (remainingPercent / 100).formatted(percentStyle)
      }
      if let remaining, let limit, limit > 0, remaining <= limit {
        return "\(label)剩余 \(value) · \(remaining.formatted()) / \(limit.formatted())"
      }
      return "\(label)剩余 \(value)"
    }
  }

  let balances: [Balance]?
  let windows: [Window]?
  let remainingTokens: UInt64?

  var displayRows: [String] {
    var rows = (windows ?? []).compactMap(\.displayText)
    if let remainingTokens {
      rows.append("剩余 \(remainingTokens.formatted()) Token")
    }
    rows.append(contentsOf: (balances ?? []).compactMap(\.displayText))
    return rows
  }
}

struct ProviderUsageView: View {
  @EnvironmentObject private var store: WorkspaceStore
  @ObservedObject private var deepSeek: DeepSeekAccountStore
  @ObservedObject private var plan: PlanAccountStore
  @State private var receipt: Receipt?
  @State private var refresh = 0
  private let provider: ProviderProfile
  private let profile: ModelProfile
  private let standalone: Bool

  private struct Query: Equatable, Sendable {
    let providerID: String
    let standalone: Bool
    let endpoint: String
    let authentication: String
    let credential: String
    let credentialRevision: Int?
    let directory: URL
    let epoch: Int64
    let checkingPlan: Bool
    let signedIn: Bool?
    let expires: Int64?
    let currentAccountCredential: String?
    let refresh: Int
  }

  private struct Receipt {
    let query: Query
    let snapshot: ProviderUsageSnapshot?
    let issue: String
  }

  static func supports(_ provider: ProviderProfile) -> Bool {
    dc_provider_usage_supported(provider.authentication ?? "auto", provider.endpoint) != 0
  }

  init(provider: ProviderProfile, sessions: AccountAuthorizationSessions) {
    standalone = false
    self.provider = provider
    profile = provider.applying(to: ModelProfile())
    deepSeek = sessions.deepSeek
    plan = provider.authentication == "chatgpt-account" ? sessions.chatGPT : sessions.kimi
  }

  init(model: ModelProfile, sessions: AccountAuthorizationSessions) {
    standalone = true
    profile = model
    var connection = ProviderProfile()
    connection.id = model.id
    connection.endpoint = model.endpoint
    connection.credentialID = model.keychainID
    connection.credentialRevision = model.credentialRevision
    connection.authentication = model.authentication
    provider = connection
    deepSeek = sessions.deepSeek
    plan = model.authentication == "chatgpt-account" ? sessions.chatGPT : sessions.kimi
  }

  private var isPlan: Bool {
    provider.authentication == "kimi-account" || provider.authentication == "chatgpt-account"
  }

  private var query: Query {
    let signedIn: Bool?
    let accountCredential: String?
    switch provider.authentication {
    case "deepseek-account":
      signedIn = deepSeek.state.signedIn
      accountCredential = deepSeek.state.credentialID
    case "kimi-account", "chatgpt-account":
      signedIn = plan.state.signedIn
      accountCredential = plan.state.credentialID
    default:
      signedIn = nil
      accountCredential = nil
    }
    return Query(
      providerID: provider.id, standalone: standalone, endpoint: provider.endpoint,
      authentication: provider.authentication ?? "auto", credential: provider.keychainID,
      credentialRevision: provider.credentialRevision, directory: store.directory,
      epoch: store.identityEpoch, checkingPlan: isPlan && plan.working, signedIn: signedIn, expires: isPlan ? plan.state.credentialExpiresAt : nil, currentAccountCredential: accountCredential,
      refresh: isPlan ? plan.usageRevision : refresh)
  }

  var body: some View {
    let request = query
    Group {
      if let receipt, receipt.query == request {
        HStack(alignment: .top, spacing: 6) {
          Group {
            if let snapshot = receipt.snapshot {
              UsageSummary(snapshot: snapshot)
            } else {
              VStack(alignment: .leading) {
                Text(receipt.issue).fixedSize(horizontal: false, vertical: true)
                if provider.authentication == "chatgpt-account" {
                  Link("查看 ChatGPT 套餐用量", destination: URL(string: "https://chatgpt.com/settings/usage")!)
                }
              }
            }
          }.accessibilityIdentifier("provider.usage." + provider.id)
          Button {
            guard receipt.query == query else { return }
            if isPlan { plan.refreshUsage(for: profile) } else { refresh += 1 }
          } label: {
            Image(systemName: "arrow.clockwise")
          }
          .buttonStyle(.plain)
          .accessibilityLabel("刷新服务商额度")
          .accessibilityIdentifier("provider.usage.refresh." + provider.id)
          .disabled(isPlan && (plan.working || plan.state.phase == "waiting-browser"))
          .help(isPlan ? "刷新套餐额度，必要时使用现有授权续期" : "刷新服务商额度")
        }
      } else {
        ProgressView("正在读取额度…").controlSize(.small)
      }
    }
    .font(.caption).foregroundStyle(.secondary)
    .task(id: request) {
      // Local status and renewal acquire the same nonblocking account lock.
      guard !request.checkingPlan else { return }
      let model = profile
      // Do not issue lookups for transient picker selections.
      try? await Task.sleep(for: .milliseconds(250))
      guard !Task.isCancelled else { return }
      let result = await Task.detached(priority: .utility) {
        Self.fetch(model, request: request)
      }.value
      guard !Task.isCancelled, query == request,
        standalone ? store.profiles.contains(model) : store.providers.contains(where: {
          $0.id == request.providerID && $0.endpoint == request.endpoint
            && ($0.authentication ?? "auto") == request.authentication
            && $0.keychainID == request.credential && $0.credentialRevision == request.credentialRevision
        })
      else { return }
      receipt = result
    }
  }

  nonisolated static func recoverySnapshot(_ model: ModelProfile, directory: URL) -> ProviderUsageSnapshot? {
    let request = Query(providerID: model.providerID ?? model.id, standalone: model.providerID == nil,
      endpoint: model.endpoint, authentication: model.authentication ?? "auto", credential: model.keychainID,
      credentialRevision: model.credentialRevision, directory: directory, epoch: 0, checkingPlan: false,
      signedIn: nil, expires: nil, currentAccountCredential: nil, refresh: 0)
    return fetch(model, request: request, refreshAccount: true).snapshot
  }

  private nonisolated static func fetch(_ profile: ModelProfile, request: Query, refreshAccount: Bool = false) -> Receipt {
    func failure(_ message: String) -> Receipt {
      Receipt(query: request, snapshot: nil, issue: message)
    }
    if let current = request.currentAccountCredential, !current.isEmpty, current != request.credential {
      return failure("登录账号已更改，请重新保存账号连接")
    }
    guard dc_provider_usage_supported(request.authentication, request.endpoint) != 0,
      case .success(let credential) = modelCredential(
        profile, directory: request.directory, allowInteraction: false, allowAccountRefresh: refreshAccount),
      !credential.isEmpty else {
      if request.authentication == "kimi-account" || request.authentication == "chatgpt-account" {
        return failure("登录凭据不可用，点击刷新尝试续期，失败后请重新登录")
      }
      return failure(request.authentication.hasSuffix("-account")
        ? "无法读取有效登录凭据，请检查账号授权" : "无法读取密钥，请检查服务商凭据")
    }
    guard let raw = dc_provider_usage_query(request.authentication, request.endpoint, credential)
    else { return failure("额度暂不可用") }
    defer { dc_free(raw) }
    let reply = try? JSONDecoder().decode(
      WorkspaceReply<ProviderUsageSnapshot>.self, from: Data(String(cString: raw).utf8))
    if reply?.ok == true, let data = reply?.data, !data.displayRows.isEmpty {
      return Receipt(query: request, snapshot: data, issue: "")
    }
    switch reply?.error {
    case "provider_usage_no_windows": return failure("ChatGPT 套餐未返回周期余量或重置时间")
    case "provider_usage_transport": return failure("未收到额度响应，请检查网络后刷新")
    case "provider_usage_unauthorized": return failure("额度查询未获授权，请核对账号或密钥")
    case "provider_usage_limited": return failure("额度查询已限流，请稍后刷新")
    default: return failure("暂未取得额度，请稍后刷新")
    }
  }
}

struct OpenAIBillingLink: View {
  var body: some View {
    Link("API 余额请在 OpenAI 账单中查看", destination: URL(string: "https://platform.openai.com/settings/organization/billing/overview")!)
      .font(.caption)
  }

  static func supports(_ authentication: String?, _ endpoint: String) -> Bool {
    ["auto", "bearer"].contains(authentication ?? "auto") &&
      dc_plan_account_target("chatgpt-account", endpoint, 1) != 0
  }
}

struct UsageSummary: View {
  @EnvironmentObject private var store: WorkspaceStore
  let snapshot: ProviderUsageSnapshot
  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      ForEach(Array((snapshot.windows ?? []).enumerated()), id: \.offset) { _, window in
        if let label = window.displayText {
          VStack(alignment: .leading, spacing: 3) {
            HStack {
              Text(verbatim: label).foregroundStyle(.primary).monospacedDigit()
              Spacer(minLength: 6)
              if let date = window.resetDate {
                Text("\(date.formatted(.dateTime.month().day().hour().minute())) 重置")
              }
            }.fixedSize(horizontal: false, vertical: true)
            ProgressView(value: window.remainingPercent, total: 100)
              .tint(window.remainingPercent <= 10 ? Color.orange : store.themeTint)
              .accessibilityLabel(label)
          }
        }
      }
      if let tokens = snapshot.remainingTokens { Text("剩余 \(tokens.formatted()) Token") }
      ForEach(Array((snapshot.balances ?? []).enumerated()), id: \.offset) { _, balance in
        if let text = balance.displayText { Text(verbatim: text).monospacedDigit() }
      }
    }.font(.caption)
  }
}

struct ReportedUsage {
  let endpoint: String
  let reference: String
  let revision: Int?
  let authentication: String?
  let observed = Date()
  let snapshot: ProviderUsageSnapshot

  init(model: ModelProfile, snapshot: ProviderUsageSnapshot) {
    endpoint = model.endpoint
    reference = model.keychainID
    revision = model.credentialRevision
    authentication = model.authentication
    self.snapshot = snapshot
  }

  func matches(_ model: ModelProfile) -> Bool {
    endpoint == model.endpoint && reference == model.keychainID &&
      revision == model.credentialRevision && authentication == model.authentication
  }
}

struct ModelRateWait {
  let attempt: Int
  let deadline: Date
  init?(payload: String, now: Date = .now) {
    struct Wait: Decodable { let attempt: Int; let delay_ms: Int32; let rateLimited: Bool? }
    guard let value = try? JSONDecoder().decode(Wait.self, from: Data(payload.utf8)),
          value.attempt > 0, value.delay_ms > 0, value.rateLimited == true else { return nil }
    attempt = value.attempt
    deadline = now.addingTimeInterval(Double(value.delay_ms) / 1000)
  }
  func label(at date: Date) -> String {
    let seconds = max(0, Int(ceil(deadline.timeIntervalSince(date))))
    return seconds > 0 ? "服务商限流 · \(seconds) 秒后进行第 \(attempt) 次重试" : "正在准备第 \(attempt) 次重试…"
  }
}
