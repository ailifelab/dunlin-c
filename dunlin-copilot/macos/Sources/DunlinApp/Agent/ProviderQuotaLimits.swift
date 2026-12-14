import CryptoKit
import Foundation

// Advisory state belongs to the connection, independent of chat retry tickets.
// The identity directory scopes account data. Store no credentials or messages.
struct ProviderQuotaLimits: Codable, Equatable {
  private var records: [String: QuotaRecovery] = [:]

  static func key(_ model: ModelProfile) -> String {
    let provider = model.providerID.flatMap { $0.isEmpty ? nil : $0 }
    let fields = [provider.map { "provider:" + $0 } ?? "model:" + model.id,
                  model.endpoint, model.authentication ?? "auto", model.keychainID,
                  String(model.credentialRevision ?? 0)]
    let bytes = fields.map { "\($0.utf8.count):\($0)" }.joined().utf8
    return SHA256.hash(data: Data(bytes)).map { String(format: "%02x", $0) }.joined()
  }

  static func load(_ directory: URL) -> Self {
    guard let data = try? Data(contentsOf: directory.appendingPathComponent("quota-limits.json")),
          let limits = try? JSONDecoder().decode(Self.self, from: data) else { return Self() }
    return limits
  }

  func save(_ directory: URL) throws {
    try JSONEncoder().encode(self).write(to: directory.appendingPathComponent("quota-limits.json"), options: .atomic)
  }

  func limit(_ model: ModelProfile) -> QuotaRecovery? { records[Self.key(model)] }

  mutating func set(_ wait: QuotaRecovery?, for model: ModelProfile) {
    records[Self.key(model)] = wait
  }

  mutating func expire(at now: Date) {
    for (key, var wait) in records {
      for (window, deadline) in wait.resetDates ?? [:] where deadline <= now {
        wait.blocked.remove(window)
        wait.resetDates?.removeValue(forKey: window)
      }
      if let after = wait.retryAfter, after <= now { wait.retryAfter = nil }
      if wait.blocked.isEmpty && wait.retryAfter == nil {
        records.removeValue(forKey: key)
      } else if wait != records[key] {
        records[key] = wait
      }
    }
  }
}
