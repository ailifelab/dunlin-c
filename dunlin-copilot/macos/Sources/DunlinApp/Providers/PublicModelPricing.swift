import CryptoKit
import Foundation

// Public reference facts only. This route deliberately contains no credential
// identifiers, headers, prompt, chat or local data-root information.
struct ReferencePriceRoute: Equatable, Sendable {
  let endpoint, model, protocolName: String
  let authentication: String?

  // 与报价存储及命令的适用范围一致。目录里的同名模型不能证明转发线路的价格。
  var supportsRefresh: Bool {
    guard authentication == "deepseek-account", protocolName == "anthropic",
      model == "deepseek-flash" else { return false }
    switch endpoint {
    case "https://api.deepseek.com/anthropic", "https://api.deepseek.com/anthropic/",
         "https://api.deepseek.com:443/anthropic", "https://api.deepseek.com:443/anthropic/":
      return true
    default: return false
    }
  }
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
    case "reference_request_invalid": return appText("public_model_pricing.draft_price_parameters_33d712bd4")
    case "target_measurement_incomplete": return appText("public_model_pricing.measurement_currently_requeste_bedd827b1")
    case "reference_strategy_unsupported": return appText("public_model_pricing.strategy_does_827ef0e9a")
    case "reference_storage_error": return appText("public_model_pricing.reference_records_which_b5d3bff71")
    case "capabilities_unconfirmed_or_changed": return appText("public_model_pricing.re_check_capability_8f86baaf5")
    case "reference_quote_missing_or_changed", "reference_quote_expired_or_changed":
      return appText("public_model_pricing.publicly_available_price_recor_045ef2949")
    case "reference_charge_unrepresentable": return appText("public_model_pricing.reference_costs_outside_0406f79bd")
    case "confirmed_capacity_insufficient_for_strategy": return appText("public_model_pricing.confirmed_capacity_planned_3183cd249")
    case "reference_cancelled": return appText("public_model_pricing.cost_proposal_c44d28bc1")
    default: return appText("public_model_pricing.cost_proposals_currently_acf5f41c1")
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
    case .unavailable: return appText("public_model_pricing.public_directory_does_1dc743c68")
    case .ambiguous: return appText("public_model_pricing.public_catalogues_multiple_sam_e42548592")
    case .unsupportedRoute: return appText("public_model_pricing.line_yet_6cb8c1a7c")
    case .oversized: return appText("public_model_pricing.public_price_catalogue_exceede_b8931a77d")
    case .invalidResponse: return appText("public_model_pricing.public_price_directory_does_00a48bc8b")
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
    guard route.supportsRefresh else { throw ReferencePricingError.unsupportedRoute }
    try Task.checkCancellation()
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
