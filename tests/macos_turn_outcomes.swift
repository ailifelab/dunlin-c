import Foundation
import CDesktop

@main struct TurnOutcomeChecks {
  static func main() throws {
    let raw = #"[{"id":"run:failed","message":0,"through":2,"status":6,"text":"已保留读取结果；请检查连接后继续。","detail":"connection failed","canContinue":true},{"id":"run:unknown","message":3,"through":4,"status":5,"text":"工具效果未知，请勿重复执行。","detail":null,"canContinue":false}]"#
    let rows = try JSONDecoder().decode([AgentTurnOutcome].self, from: Data(raw.utf8))
    // Sequence 2 is an assistant tool-call row filtered from the transcript.
    let visible = AgentTurnOutcome.placements(rows, visibleSequences: [0, 1, 3])
    precondition(visible[1] == [rows[0]] && visible[3] == [rows[1]] && visible[2] == nil)
    precondition(rows[0].canContinue && !rows[1].canContinue && rows[1].detail == nil)
    let hidden = AgentTurnOutcome.placements(rows, visibleSequences: [])
    precondition(hidden[-1] == rows)
    let prefix = AgentTurnOutcome.placements([rows[0]], visibleSequences: [0, 1, 3, 5])
    precondition(prefix[1] == [rows[0]] && prefix[3] == nil && prefix[5] == nil)
    precondition(AgentTurnOutcome.placements([], visibleSequences: [0]).isEmpty)
    precondition(agentActivityLabel(for: "exec.result", payload: "private") == "命令已返回，正在核对执行结果…")
    precondition(agentActivityLabel(for: "tool.outcome_unknown", payload: "private") == "工具效果尚未确认，请勿重复执行。")
    precondition(agentActivityLabel(for: "untrusted.event", payload: "private") == nil)
    precondition(AgentTurnOutcome.limitReason("model HTTP 429 (quota exhausted)") == DC_AGENT_QUOTA_EXHAUSTED)
    precondition(AgentTurnOutcome.limitReason("model HTTP 429 (rate limited)") == DC_AGENT_RATE_LIMITED)
    precondition(AgentTurnOutcome.limitReason("model HTTP 429 (rate limited)\0extra") == DC_AGENT_NO_RATE_LIMIT)
    print("PASS C outcome DTO decoding, nullable technical detail, unknown-effect flag and stable ordering across hidden rows/prefix/empty transcripts")
  }
}
