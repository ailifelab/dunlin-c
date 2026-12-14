import Foundation

// Host rendering of the shared C read-only projection, never model messages.
struct AgentTurnOutcome: Decodable, Identifiable, Equatable {
  let id: String
  let message: Int
  let through: Int
  let status: Int
  let text: String
  let detail: String?
  let canContinue: Bool
  let budgetKind: String?
  let hasToolResults: Bool?
  let retryRun: String?
  let retryBlocked: String?
  let resumeRun: String?
  let requiresRecovery: Bool?
  let expandContext: Bool?
  let continuationKind: String?
  let interruptionKind: String?
  let commandIssue: String?
  let canSkipBlockedCommand: Bool?

  var originalProfileID: String? = nil
  var isPaused: Bool { status == 2 && retryRun != nil }
  var isRateLimit: Bool {
    detail == "model HTTP 429 (quota exhausted)" || detail == "model HTTP 429 (rate limited)"
  }
  func changedModel(_ current: String) -> Bool {
    originalProfileID.map { !$0.isEmpty && $0 != current } == true
  }

  var isOutputLimit: Bool { budgetKind == "model_output" }
  var isFileConflict: Bool { continuationKind == "file_version_conflict" }
  var needsReceiptCheck: Bool { retryBlocked == "tool_receipts" }

  // A committed prefix can end at a hidden tool-call message. Anchor its
  // outcome to the last visible message, not just an exact sequence match.
  static func placements(_ outcomes: [Self], visibleSequences: [Int]) -> [Int: [Self]] {
    var result: [Int: [Self]] = [:]
    for outcome in outcomes {
      let anchor = visibleSequences.last(where: { $0 <= outcome.through }) ?? -1
      result[anchor, default: []].append(outcome)
    }
    return result
  }
}
