import CryptoKit
import Foundation

// A restart hint never authorizes an operation. The owner still checks the
// checkpoint, credential generation, workspace lease and receipts on admission.
struct ChatRestart: Codable, Equatable {
  let identity: String
  let chat: String
  let profile: String
  let credentialRevision: Int?
  let workspaceRevision: Int64?
  let run: String
  let exiting: Bool
  var quota: QuotaRecovery? = nil

  static func url(_ directory: URL, chat: String) -> URL {
    let key = SHA256.hash(data: Data(chat.utf8)).map { String(format: "%02x", $0) }.joined()
    return directory.appendingPathComponent("restart-" + key + ".json")
  }

  func save(in directory: URL) throws {
    try JSONEncoder().encode(self).write(to: Self.url(directory, chat: chat), options: .atomic)
  }

  static func pending(in directory: URL) -> [Self] {
    let names = (try? FileManager.default.contentsOfDirectory(atPath: directory.path)) ?? []
    return names.sorted().compactMap { name in
      guard name.hasPrefix("restart-"), name.hasSuffix(".json"),
            let data = try? Data(contentsOf: directory.appendingPathComponent(name)),
            let ticket = try? JSONDecoder().decode(Self.self, from: data),
            !ticket.run.isEmpty, url(directory, chat: ticket.chat).lastPathComponent == name else { return nil }
      return ticket
    }
  }

  static func read(in directory: URL, chat: String) -> Self? {
    guard let data = try? Data(contentsOf: url(directory, chat: chat)),
          let ticket = try? JSONDecoder().decode(Self.self, from: data),
          ticket.chat == chat, !ticket.run.isEmpty else { return nil }
    return ticket
  }

  static func clear(in directory: URL, chat: String) throws {
    do { try FileManager.default.removeItem(at: url(directory, chat: chat)) }
    catch CocoaError.fileNoSuchFile { }
  }

  func permits(_ outcome: AgentTurnOutcome, active: Bool) -> Bool {
    guard !outcome.needsReceiptCheck, outcome.requiresRecovery != true else { return false }
    if quota != nil {
      return !active && outcome.isRateLimit && outcome.canContinue && outcome.retryRun == run &&
        !outcome.changedModel(profile)
    }
    if active { return outcome.resumeRun == run }
    return exiting && outcome.status == 2 && outcome.canContinue && outcome.retryRun == run
  }
}
