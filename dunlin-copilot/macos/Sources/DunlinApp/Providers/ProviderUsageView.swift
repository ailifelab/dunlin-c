import CDesktop
import SwiftUI

struct ProviderUsageSnapshot: Decodable, Sendable {
  struct Balance: Decodable, Sendable {
    let currency: String
    let amount: String
    let kind: String

    func credit(_ output: UnsafeMutableBufferPointer<CChar>? = nil) -> Int32 {
      guard currency.utf8.count == 3, currency.utf8.allSatisfy({ (65...90).contains($0) })
      else { return -1 }
      return amount.withCString {
        dc_agent_balance_amount($0, amount.utf8.count, output?.baseAddress, output?.count ?? 0)
      }
    }

    var displayText: String? {
      let label: String
      switch kind {
      case "available": label = appText("quota_recovery.available_balance_ffcbda29a")
      case "recharge": label = appText("provider_usage.residual_balance_19dd57394")
      case "cash": label = appText("provider_usage.cash_balance_46a87496a")
      case "voucher": label = appText("provider_usage.balance_vouchers_f8bb2f6b5")
      case "bonus": label = appText("provider_usage.balance_gifts_f782c45ad")
      default: return nil
      }
      return withUnsafeTemporaryAllocation(of: CChar.self, capacity: 68) { buffer in
        guard credit(buffer) >= 0, let value = buffer.baseAddress else { return nil }
        return "\(label) \(currency) \(String(cString: value))"
      }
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

    var assessment: dc_agent_window {
      window.withCString {
        dc_agent_quota_window($0, window.utf8.count, remainingPercent, minutes ?? 0, remaining == 0)
      }
    }

    var resetDate: Date? {
      if let resetEpoch, resetEpoch > 0 { return Date(timeIntervalSince1970: Double(resetEpoch)) }
      guard let resetAt else { return nil }
      return (try? Date(resetAt, strategy: .iso8601)) ??
        (try? Date(resetAt, strategy: .iso8601.time(includingFractionalSeconds: true)))
    }

    var displayText: String? {
      guard assessment.valid else { return nil }
      let label: String
      switch window {
      case "5h": label = appText("quota_recovery.hours_78d5c1060")
      case "7d": label = appText("quota_recovery.days_38eefacbb")
      case "1h": label = appText("quota_recovery.hour_5482d1abc")
      case "1d": label = appText("quota_recovery.hours_924835674")
      case "30d": label = appText("quota_recovery.days_84ad2952a")
      case "month": label = appText("provider_usage.monthly_68b21af94")
      case "plan": label = appText("quota_recovery.packages_c1cfa1340")
      case "timed":
        guard let minutes else { return nil }
        if minutes % 1440 == 0 { label = appText("media_views.days_84b058156", "\(minutes / 1440)") }
        else if minutes % 60 == 0 { label = appText("provider_usage.hours_2a1d9519d", "\(minutes / 60)") }
        else { label = appText("quota_recovery.minutes_c65627ead", "\(minutes)") }
      case "monthTotal": label = appText("quota_recovery.membership_month_3ef5057bb")
      case "monthCode": label = appText("quota_recovery.month_ad37fcea7")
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
        return appText("provider_usage.remaining_c17952fcc", "\(label)", "\(value)", "\(remaining.formatted())", "\(limit.formatted())")
      }
      return appText("provider_usage.remaining_4b7f3daa7", "\(label)", "\(value)")
    }
  }

  let balances: [Balance]?
  let windows: [Window]?
  let remainingTokens: UInt64?

  var displayRows: [String] {
    var rows = (windows ?? []).compactMap(\.displayText)
    if let remainingTokens {
      rows.append(appText("provider_usage.remaining_token_600da0d10", "\(remainingTokens.formatted())"))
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
                  Link(appText("provider_usage.view_chatgpt_sets_meals_eb9ecc322"), destination: URL(string: "https://chatgpt.com/settings/usage")!)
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
          .accessibilityLabel(appText("provider_usage.update_service_provider_level_507b78168"))
          .accessibilityIdentifier("provider.usage.refresh." + provider.id)
          .disabled(isPlan && (plan.working || plan.state.phase == "waiting-browser"))
          .help(isPlan ? appText("provider_usage.update_package_level_184256322") : appText("provider_usage.update_service_provider_level_507b78168"))
        }
      } else {
        ProgressView(appText("provider_usage.reading_amount_77fb457aa")).controlSize(.small)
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
      return failure(appText("provider_usage.login_number_7377db879"))
    }
    guard dc_provider_usage_supported(request.authentication, request.endpoint) != 0,
      case .success(let credential) = modelCredential(
        profile, directory: request.directory, allowInteraction: false, allowAccountRefresh: refreshAccount),
      !credential.isEmpty else {
      if request.authentication == "kimi-account" || request.authentication == "chatgpt-account" {
        return failure(appText("provider_usage.login_documents_available_5838981ec"))
      }
      return failure(request.authentication.hasSuffix("-account")
        ? appText("provider_usage.could_read_valid_login_cfabbadc6") : appText("provider_usage.couldnt_read_key_check_provider_a428aa341"))
    }
    guard let raw = dc_provider_usage_query(request.authentication, request.endpoint, credential)
    else { return failure(appText("provider_usage.amount_available_78b583daf")) }
    defer { dc_free(raw) }
    let reply = try? JSONDecoder().decode(
      WorkspaceReply<ProviderUsageSnapshot>.self, from: Data(String(cString: raw).utf8))
    if reply?.ok == true, let data = reply?.data, !data.displayRows.isEmpty {
      return Receipt(query: request, snapshot: data, issue: "")
    }
    switch reply?.error {
    case "provider_usage_no_windows": return failure(appText("provider_usage.chatgpt_unreturned_cycle_balan_3a2482dc2"))
    case "provider_usage_transport": return failure(appText("provider_usage.response_received_check_bac62f330"))
    case "provider_usage_unauthorized": return failure(appText("provider_usage.amount_search_da540d845"))
    case "provider_usage_limited": return failure(appText("provider_usage.level_check_restricted_379bab9fd"))
    default: return failure(appText("provider_usage.amount_available_a04bc1509"))
    }
  }
}

struct OpenAIBillingLink: View {
  var body: some View {
    Link(appText("provider_usage.api_balance_should_viewed_f0e4d7704"), destination: URL(string: "https://platform.openai.com/settings/organization/billing/overview")!)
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
                Text(appText("provider_usage.reset_b0d55d695", "\(date.formatted(.dateTime.month().day().hour().minute()))"))
              }
            }.fixedSize(horizontal: false, vertical: true)
            ProgressView(value: window.remainingPercent, total: 100)
              .tint(window.remainingPercent <= 10 ? Color.orange : store.themeTint)
              .accessibilityLabel(label)
          }
        }
      }
      if let tokens = snapshot.remainingTokens { Text(appText("provider_usage.remaining_token_600da0d10", "\(tokens.formatted())")) }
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
    return seconds > 0 ? appText("provider_usage.service_limit_retry_521a5611c", "\(seconds)", "\(attempt)") : appText("provider_usage.preparing_retests_d849b1e4a", "\(attempt)")
  }
}
