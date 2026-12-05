import Foundation

@main struct PricingHost {
  static func catalog(_ price: String?, duplicate: Bool = false) -> Data {
    let cost = price.map { "\"input\":\($0)" } ?? ""
    let provider = "{\"id\":\"deepseek\",\"api\":\"https://api.deepseek.com\",\"models\":{\"deepseek-flash\":{\"id\":\"deepseek-flash\",\"cost\":{\(cost)}}}}"
    let other = duplicate ? ",\"other\":" + provider.replacingOccurrences(of: "\"id\":\"deepseek\"", with: "\"id\":\"other\"") : ""
    return Data(("{\"deepseek\":" + provider + other + "}").utf8)
  }
  static func main() async throws {
    let route = ReferencePriceRoute(endpoint: "https://api.deepseek.com/anthropic",
      model: "deepseek-flash", protocolName: "anthropic", authentication: "deepseek-account")
    let standard = try PublicModelPricing.observation(data: catalog("0.15"), route: route)
    precondition(standard.provider == "deepseek" && standard.inputRate == "0.15")
    precondition(standard.catalogSHA256.count == 64)
    let zero = try PublicModelPricing.observation(data: catalog("0"), route: route)
    precondition(zero.inputRate == "0")
    let precise = try PublicModelPricing.observation(data: catalog("0.123456789012345678"), route: route)
    precondition(precise.inputRate == "0.123456789012345678")
    for number in ["1.5e-1", "15E-2", "0.15000"] {
      let scientific = try PublicModelPricing.observation(data: catalog(number), route: route)
      precondition(scientific.inputRate == "0.15")
    }
    for invalid in [catalog(nil), catalog("-1"), catalog("{}"), catalog("0.123456789012345678901"),
      catalog("0.15000000000000000000000000000000000000000000000000000000000000001"),
      catalog("1.00000000000000000000000000000000000000000000000000000000000000001"),
      catalog("1e-30"), catalog("null"), catalog("\"0.15\"") ] {
      do { _ = try PublicModelPricing.observation(data: invalid, route: route); preconditionFailure("invalid price admitted") }
      catch { }
    }
    let duplicate = Data(String(decoding: catalog("0.15"), as: UTF8.self)
      .replacingOccurrences(of: "\"input\":0.15", with: "\"input\":0.15,\"input\":0.3").utf8)
    do { _ = try PublicModelPricing.observation(data: duplicate, route: route); preconditionFailure("duplicate price admitted") }
    catch { }
    let relay = ReferencePriceRoute(endpoint: "https://relay.example/anthropic", model: route.model,
      protocolName: "anthropic", authentication: "auto")
    do { _ = try PublicModelPricing.observation(data: catalog("0.15"), route: relay); preconditionFailure("relay admitted") }
    catch { }
    let subscription = ReferencePriceRoute(endpoint: route.endpoint, model: route.model,
      protocolName: route.protocolName, authentication: "chatgpt-account")
    do { _ = try PublicModelPricing.observation(data: catalog("0.15"), route: subscription); preconditionFailure("subscription admitted") }
    catch { }
    let api = ReferencePriceRoute(endpoint: route.endpoint, model: route.model,
      protocolName: route.protocolName, authentication: "auto")
    do { _ = try PublicModelPricing.observation(data: catalog("0.15", duplicate: true), route: api); preconditionFailure("ambiguous provider admitted") }
    catch { }
    let unknown = ReferencePriceRoute(endpoint: route.endpoint, model: "unknown",
      protocolName: route.protocolName, authentication: route.authentication)
    do { _ = try PublicModelPricing.observation(data: catalog("0.15"), route: unknown); preconditionFailure("unknown model admitted") }
    catch { }
    let encoded = try JSONSerialization.jsonObject(with: JSONEncoder().encode(standard)) as! [String: Any]
    precondition(encoded["inputRate"] as? String == "0.15" && encoded["schemaVersion"] as? Int == 1)
    precondition(encoded["sourceURL"] as? String == "https://models.dev/api.json")
    print("PASS unchanged native public pricing parser: exact decimals, zero/missing, provider ambiguity, model/official route, subscription exclusion; no App/default state")
    if CommandLine.arguments.contains("--live-public-catalog") {
      let observed = try await PublicModelPricing.fetch(route: route)
      let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
      print(String(decoding: try encoder.encode(observed), as: UTF8.self))
    }
  }
}
