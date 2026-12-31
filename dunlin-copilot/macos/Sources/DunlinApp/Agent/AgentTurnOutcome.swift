import CDesktop
import Foundation

// Host rendering of the shared C read-only projection, never model messages.
struct AgentTurnOutcome: Decodable, Identifiable, Equatable {
  let id: String
  let message: Int
  let through: Int
  let status: Int
  let text: String
  // 只在显示时解析由共享 C 层生成的固定诊断。重试、限流和去重继续核对原始回执。
  var displayText: String {
    guard !text.utf8.contains(0),
          let rendered = dc_language_feedback_block(AppLanguage.shared.index, text) else { return text }
    defer { free(rendered) }
    return String(cString: rendered)
  }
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
  static func limitReason(_ detail: String?) -> dc_agent_limit_reason {
    guard let detail else { return DC_AGENT_NO_RATE_LIMIT }
    return detail.withCString { dc_agent_rate_limit($0, detail.utf8.count) }
  }
  var isRateLimit: Bool { Self.limitReason(detail) != DC_AGENT_NO_RATE_LIMIT }
  func changedModel(_ current: String) -> Bool {
    originalProfileID.map { !$0.isEmpty && $0 != current } == true
  }

  var isOutputLimit: Bool { budgetKind == "model_output" }
  var isFileConflict: Bool { continuationKind == "file_version_conflict" }
  var needsReceiptCheck: Bool { retryBlocked == "tool_receipts" }

  var needsReview: Bool { dc_agent_needs_review(needsReceiptCheck, requiresRecovery == true) }
  func limitView(_ profile: String) -> dc_agent_limit_view {
    dc_agent_limit_for_model(isRateLimit, retryRun != nil, changedModel(profile), needsReview)
  }

  // 技术详情可能回填了同一段提示。保留原字段供限流判断，只合并显示。
  var visibleDetail: String? {
    guard let detail else { return nil }
    let summary = text.trimmingCharacters(in: .whitespacesAndNewlines)
    var diagnostic = detail.trimmingCharacters(in: .whitespacesAndNewlines)
    // 仅移除按完整行回填的本卡正文，不跨回合合并，也不吞掉真正的错误原因。
    if !summary.isEmpty, diagnostic.hasPrefix(summary + "\n") {
      diagnostic = String(diagnostic.dropFirst(summary.count)).trimmingCharacters(in: .whitespacesAndNewlines)
    }
    return diagnostic.isEmpty || diagnostic == summary ? nil : diagnostic
  }

  // A committed prefix can end at a hidden tool-call message. Anchor its
  // outcome to the last visible message, not just an exact sequence match.
  static func placements(_ outcomes: [Self], visibleSequences: [Int]) -> [Int: [Self]] {
    var result: [Int: [Self]] = [:]
    // 仅跳过同一投影的完整副本，不能按中文正文合并不同回合或不同回执。
    var seen: [String: Self] = [:]
    for outcome in outcomes {
      if seen.updateValue(outcome, forKey: outcome.id) == outcome { continue }
      let anchor = visibleSequences.last(where: { $0 <= outcome.through }) ?? -1
      result[anchor, default: []].append(outcome)
    }
    return result
  }
}
