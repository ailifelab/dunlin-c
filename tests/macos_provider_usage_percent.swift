import Foundation

@main
struct ProviderUsagePercentCheck {
  static func main() throws {
    let example = """
      {"windows":[
        {"window":"5h","remainingPercent":0},
        {"window":"5h","remainingPercent":0.004},
        {"window":"5h","remainingPercent":0.009},
        {"window":"5h","remainingPercent":0.01},
        {"window":"5h","remainingPercent":\((1 - 0.9999) * 100)},
        {"window":"5h","remainingPercent":37.25},
        {"window":"5h","remainingPercent":99.99},
        {"window":"5h","remainingPercent":\((1 - 0.0001) * 100)},
        {"window":"5h","remainingPercent":99.992},
        {"window":"5h","remainingPercent":99.996},
        {"window":"5h","remainingPercent":100},
        {"window":"5h","remainingPercent":-0.004},
        {"window":"5h","remainingPercent":100.004}
      ]}
      """
    let actual = try JSONDecoder().decode(
      ProviderUsageSnapshot.self, from: Data(example.utf8)
    ).displayRows
    func percent(_ ratio: Double) -> String {
      ratio.formatted(.percent.precision(.fractionLength(0...2)))
    }
    let expected = [
      percent(0), "<" + percent(0.0001), "<" + percent(0.0001), percent(0.0001), percent(0.0001),
      percent(0.3725), percent(0.9999), percent(0.9999), ">" + percent(0.9999), ">" + percent(0.9999),
      percent(1),
    ].map { "5 小时剩余 " + $0 }
    guard actual == expected else {
      FileHandle.standardError.write(Data("Expected: \(expected)\nReceived: \(actual)\n".utf8))
      exit(1)
    }
    print("PASS localized endpoint bounds, exact endpoints, normal precision and invalid inputs")
  }
}
