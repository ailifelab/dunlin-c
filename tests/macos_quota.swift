import Foundation
@main struct QuotaCheck {
  static func main() throws {
    for (amount, expected) in [("12.34567890","12.35"),("0","0.00"),("9.995","10.00"),("-0.001","0.00"),("-0.015","-0.02"),("10000000000000000000.019","10000000000000000000.02")] {
      let row = ProviderUsageSnapshot.Balance(currency:"CNY",amount:amount,kind:"available")
      guard row.displayText=="可用余额 CNY "+expected else { print("FAIL",row.displayText ?? "nil");exit(1) }
    }
    let input = #"{"windows":[{"window":"5h","remainingPercent":30.5,"remaining":61,"limit":200,"resetAt":"2026-12-13T08:00:00.123456789Z"},{"window":"monthCode","remainingPercent":0},{"window":"timed","minutes":10080,"remainingPercent":36}]}"#
    let view = try JSONDecoder().decode(ProviderUsageSnapshot.self, from: Data(input.utf8))
    precondition(view.windows?.first?.resetDate != nil)
    precondition(view.displayRows[0].contains("61 / 200") && view.displayRows[1].contains("本月") && view.displayRows[2].contains("7 天"))
    let now = Date(timeIntervalSince1970: 1800000000)
    let wait = ModelRateWait(payload: #"{"attempt":2,"rateLimited":true,"delay_ms":30000}"#,now: now)!
    precondition(wait.label(at: now).contains("30 秒") && wait.label(at: now.addingTimeInterval(25)).contains("5 秒"))
    precondition(ModelRateWait(payload: #"{"attempt":2,"delay_ms":30000}"#) == nil)
    print("PASS concurrent window labels, reset dates, counts, rate-specific countdown")
    print("PASS decimal rounding and padding without floating point drift")
  }
}
