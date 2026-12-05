import CryptoKit
import Foundation

// Public reference facts only. This route deliberately contains no credential
// identifiers, headers, prompt, chat or local data-root information.
struct ReferencePriceRoute: Equatable, Sendable {
  let endpoint, model, protocolName: String
  let authentication: String?
}

struct ModelReferencePrice: Codable, Hashable, Sendable {
  let id, provider, model, sourceURL, scenario, currency, inputRate: String
  let observedAt, validUntil: Int64
  let sourceHash, catalogAPI: String

  var isFresh: Bool {
    let now = Int64(Date().timeIntervalSince1970)
    return observedAt <= now && now < validUntil
  }
}

struct ReferencePriceObservation: Encodable, Sendable {
  let schemaVersion = 1
  let sourceURL = "https://models.dev/api.json"
  let provider, api, model, inputRate, catalogSHA256: String
}

struct ReferenceCapacityCharge: Decodable, Sendable {
  let numerator, denominator: String
  var presentation: String? {
    guard let n = UInt64(numerator), let d = UInt64(denominator), d > 0 else { return nil }
    let value = Decimal(n) / Decimal(d)
    let formatter = NumberFormatter()
    formatter.locale = Locale(identifier: "en_US_POSIX")
    formatter.numberStyle = .decimal
    formatter.usesGroupingSeparator = false
    formatter.maximumFractionDigits = 8
    guard let text = formatter.string(from: NSDecimalNumber(decimal: value)) else { return nil }
    return n > 0 && text == "0" ? "< 0.00000001" : "≈ " + text
  }
}

struct ReferenceAdviceReceipt: Decodable, Sendable {
  let quoteID, fingerprint, measurementQuality: String
  let selectedWindow, marginTokens: UInt64
}

struct ModelReferenceAdvice: Decodable, Sendable {
  let available: Bool
  let reason: String?
  let selectedWindow, minimumCandidate, maximumCandidate, minimumInput, maximumInput: UInt64?
  let minimumCharge, maximumCharge: ReferenceCapacityCharge?
  let equalCharge: Bool?
  let quote: ModelReferencePrice?
  let fingerprint: String?
  let receipt: ReferenceAdviceReceipt?

  var reasonDescription: String? {
    guard let reason else { return nil }
    switch reason {
    case "reference_request_invalid": return "草稿或价格参数已变化，请刷新预览。"
    case "target_measurement_incomplete": return "当前请求的计量尚不完整，暂不能给出费用建议。"
    case "reference_strategy_unsupported": return "当前策略尚不能生成无需执行的完整费用建议。"
    case "reference_storage_error": return "参考记录暂不可读取，请稍后刷新。"
    case "capabilities_unconfirmed_or_changed": return "需要匹配当前连接的服务能力记录或部署确认，请重新检查能力。"
    case "reference_quote_missing_or_changed", "reference_quote_expired_or_changed":
      return "公开价格记录已变化或过期，请刷新后重新应用。"
    case "reference_charge_unrepresentable": return "参考费用超出本次精确计算范围，暂不提供建议。"
    case "confirmed_capacity_insufficient_for_strategy": return "已确认的容量与规划上限无法满足当前完整请求和策略。"
    case "reference_cancelled": return "费用建议已取消，请刷新。"
    default: return "当前没有可用的费用建议，请刷新或手动设置窗口。"
    }
  }

  var usable: Bool {
    guard available, let selectedWindow, let minimumCandidate, let maximumCandidate,
      let minimumInput, let maximumInput, let fingerprint, let receipt, let quote,
      quote.isFresh, selectedWindow > 0, maximumCandidate <= 4_194_304,
      minimumCandidate <= selectedWindow, selectedWindow <= maximumCandidate,
      minimumInput <= maximumInput,
      minimumCharge?.presentation != nil, maximumCharge?.presentation != nil,
      fingerprint.count == 64, fingerprint.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }),
      receipt.fingerprint == fingerprint, receipt.quoteID == quote.id,
      receipt.selectedWindow == selectedWindow else { return false }
    return true
  }
}

struct ContextAdviceApplication: Encodable, Sendable {
  let model, previewRequest, expectedFingerprint: String
  let selectedWindow: UInt64
}

// Read-only C registry projection. Native configuration cannot create origin by
// echoing this object; the backend validates and stores the complete receipt.
struct ModelAppliedContextAdvice: Codable, Hashable, Sendable {
  let selectedWindow: UInt64
  let fingerprint: String
  let quote: ModelReferencePrice
  let appliedAt, appliedRegistryRevision: Int64
}

enum ReferencePricingError: LocalizedError {
  case unavailable, ambiguous, unsupportedRoute, oversized, invalidResponse
  var errorDescription: String? {
    switch self {
    case .unavailable: return "公开目录没有此线路与模型的有效输入价格；缺失价格不会按零元计算。"
    case .ambiguous: return "公开目录存在多个相同线路与模型，暂不选择其中一个价格。"
    case .unsupportedRoute: return "此线路尚未建立公开 API 价格的适用关系，暂不提供费用建议。"
    case .oversized: return "公开价格目录超过本次读取限制，未更新价格。"
    case .invalidResponse: return "公开价格目录未返回有效数据，请稍后刷新。"
    }
  }
}

private final class ReferencePricingRedirects: NSObject, URLSessionTaskDelegate {
  func urlSession(_ session: URLSession, task: URLSessionTask,
    willPerformHTTPRedirection response: HTTPURLResponse, newRequest request: URLRequest,
    completionHandler: @escaping (URLRequest?) -> Void) {
    completionHandler(nil)
  }
}

enum PublicModelPricing {
  static let maximumBytes = 16 * 1024 * 1024
  private struct Model: Decodable { let id: String? }
  private struct Provider: Decodable {
    let id: String?
    let api: String?
    let models: [String: Model]?
  }

  private static func origin(_ u: URL) -> String? {
    guard u.scheme?.lowercased() == "https", let host = u.host?.lowercased(),
      u.user == nil, u.password == nil, u.query == nil, u.fragment == nil else { return nil }
    return "https://\(host):\(u.port ?? 443)"
  }
  private static func matches(api: String, endpoint: URL) -> Bool {
    guard let base = URL(string: api), let a = origin(base), let b = origin(endpoint), a == b else {
      return false
    }
    let path = base.path.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    let actual = endpoint.path.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
    return path.isEmpty || actual == path || actual.hasPrefix(path + "/")
  }

  // Shared by the actual fetch and independent parser hosts. Exact key lookup
  // retains provider identity; models with the same ID are never flattened.
  static func observation(data: Data, route: ReferencePriceRoute) throws -> ReferencePriceObservation {
    guard data.count <= maximumBytes else { throw ReferencePricingError.oversized }
    guard let endpoint = URL(string: route.endpoint), origin(endpoint) != nil,
      !route.model.isEmpty, route.model.utf8.count <= 1024 else {
      throw ReferencePricingError.unsupportedRoute
    }
    let auth = route.authentication ?? "auto"
    if auth.hasSuffix("-account") && auth != "deepseek-account" {
      throw ReferencePricingError.unsupportedRoute
    }
    let catalog = try JSONDecoder().decode([String: Provider].self, from: data)
    var candidates: [(String, String)] = []
    for (key, provider) in catalog {
      guard provider.id == key, let api = provider.api, matches(api: api, endpoint: endpoint),
        let model = provider.models?[route.model], model.id == route.model else { continue }
      if auth == "deepseek-account" && (key != "deepseek" || endpoint.host != "api.deepseek.com"
          || route.protocolName != "anthropic" || endpoint.path != "/anthropic") { continue }
      candidates.append((key, api))
    }
    guard !candidates.isEmpty else { throw ReferencePricingError.unavailable }
    guard candidates.count == 1 else { throw ReferencePricingError.ambiguous }
    let (provider, api) = candidates[0]
    let rate = try ReferencePriceNumber.input(data: data,
      path: [provider, "models", route.model, "cost", "input"])
    return ReferencePriceObservation(provider: provider, api: api, model: route.model,
      inputRate: rate, catalogSHA256: SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined())
  }

  // Called only by the explicit price Refresh action. A dedicated ephemeral
  // session has no account credentials, cookies, cache, redirects or user URLs.
  static func fetch(route: ReferencePriceRoute) async throws -> ReferencePriceObservation {
    let configuration = URLSessionConfiguration.ephemeral
    configuration.urlCredentialStorage = nil
    configuration.httpCookieStorage = nil
    configuration.httpShouldSetCookies = false
    configuration.urlCache = nil
    configuration.timeoutIntervalForRequest = 30
    configuration.timeoutIntervalForResource = 45
    let session = URLSession(configuration: configuration,
      delegate: ReferencePricingRedirects(), delegateQueue: nil)
    defer { session.invalidateAndCancel() }
    var request = URLRequest(url: URL(string: "https://models.dev/api.json")!)
    request.cachePolicy = .reloadIgnoringLocalCacheData
    request.setValue("application/json", forHTTPHeaderField: "Accept")
    let (bytes, response) = try await session.bytes(for: request)
    guard let http = response as? HTTPURLResponse, http.statusCode == 200,
      http.url?.absoluteString == request.url?.absoluteString else {
      throw ReferencePricingError.invalidResponse
    }
    guard response.expectedContentLength <= Int64(maximumBytes) else {
      throw ReferencePricingError.oversized
    }
    var data = Data()
    for try await byte in bytes {
      guard data.count < maximumBytes else { throw ReferencePricingError.oversized }
      data.append(byte)
      if (data.count & 65535) == 0 { try Task.checkCancellation() }
    }
    try Task.checkCancellation()
    return try observation(data: data, route: route)
  }
}
