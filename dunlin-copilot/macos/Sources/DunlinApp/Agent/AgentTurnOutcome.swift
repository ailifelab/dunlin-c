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
  let expandContext: Bool?

  var isOutputLimit: Bool { budgetKind == "model_output" }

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
