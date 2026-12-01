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
      case "bonus": label = "赠送余额"
      default: return nil
      }
      return "\(label) \(currency) \(amount)"
    }
  }

  struct Window: Decodable, Sendable {
    let window: String
    let remainingPercent: Double

    var displayText: String? {
      guard (0...100).contains(remainingPercent) else { return nil }
      let label: String
      switch window {
      case "5h": label = "5 小时"
      case "7d": label = "7 天"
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
  @ObservedObject private var kimi: PlanAccountStore
  @State private var receipt: Receipt?
  @State private var refresh = 0
  private let provider: ProviderProfile
  private let profile: ModelProfile

  private struct Query: Equatable, Sendable {
    let providerID: String
    let endpoint: String
    let authentication: String
    let credential: String
    let credentialRevision: Int?
    let directory: URL
    let epoch: Int64
    let signedIn: Bool?
    let currentAccountCredential: String?
    let refresh: Int
  }

  private struct Receipt {
    let query: Query
    let rows: [String]
  }

  static func supports(_ provider: ProviderProfile) -> Bool {
    dc_provider_usage_supported(provider.authentication ?? "auto", provider.endpoint) != 0
  }

  init(provider: ProviderProfile, sessions: AccountAuthorizationSessions) {
    self.provider = provider
    profile = provider.applying(to: ModelProfile())
    deepSeek = sessions.deepSeek
    kimi = sessions.kimi
  }

  private var query: Query {
    let signedIn: Bool?
    let accountCredential: String?
    switch provider.authentication {
    case "deepseek-account":
      signedIn = deepSeek.state.signedIn
      accountCredential = deepSeek.state.credentialID
    case "kimi-account":
      signedIn = kimi.state.signedIn
      accountCredential = kimi.state.credentialID
    default:
      signedIn = nil
      accountCredential = nil
    }
    return Query(
      providerID: provider.id, endpoint: provider.endpoint,
      authentication: provider.authentication ?? "auto", credential: provider.keychainID,
      credentialRevision: provider.credentialRevision, directory: store.directory,
      epoch: store.identityEpoch, signedIn: signedIn, currentAccountCredential: accountCredential,
      refresh: refresh)
  }

  var body: some View {
    let request = query
    Group {
      if let receipt, receipt.query == request {
        HStack(alignment: .top, spacing: 6) {
          VStack(alignment: .leading, spacing: 2) {
            if receipt.rows.isEmpty {
              Text("额度暂不可用")
            } else {
              ForEach(Array(receipt.rows.enumerated()), id: \.offset) { _, row in
                Text(verbatim: row)
              }
            }
          }.accessibilityIdentifier("provider.usage." + provider.id)
          Button {
            guard receipt.query == query else { return }
            refresh += 1
          } label: {
            Image(systemName: "arrow.clockwise")
          }
          .buttonStyle(.plain)
          .accessibilityLabel("刷新服务商额度")
          .accessibilityIdentifier("provider.usage.refresh." + provider.id)
          .help("刷新服务商额度")
        }
      } else {
        ProgressView("正在读取额度…").controlSize(.small)
      }
    }
    .font(.caption).foregroundStyle(.secondary)
    .task(id: request) {
      let model = profile
      let rows = await Task.detached(priority: .utility) {
        Self.fetch(model, request: request)?.displayRows ?? []
      }.value
      guard !Task.isCancelled, query == request,
        store.providers.contains(where: {
          $0.id == request.providerID && $0.endpoint == request.endpoint
            && ($0.authentication ?? "auto") == request.authentication
            && $0.keychainID == request.credential && $0.credentialRevision == request.credentialRevision
        })
      else { return }
      receipt = Receipt(query: request, rows: rows)
    }
  }

  private nonisolated static func fetch(_ profile: ModelProfile, request: Query) -> ProviderUsageSnapshot? {
    if let current = request.currentAccountCredential, !current.isEmpty, current != request.credential {
      return nil
    }
    guard dc_provider_usage_supported(request.authentication, request.endpoint) != 0,
      case .success(let credential) = modelCredential(
        profile, directory: request.directory, allowInteraction: false, allowAccountRefresh: false),
      !credential.isEmpty,
      let raw = dc_provider_usage_query(request.authentication, request.endpoint, credential)
    else { return nil }
    defer { dc_free(raw) }
    let reply = try? JSONDecoder().decode(
      WorkspaceReply<ProviderUsageSnapshot>.self, from: Data(String(cString: raw).utf8))
    return reply?.ok == true ? reply?.data : nil
  }
}
