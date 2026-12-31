import Foundation

@main struct ReviewOutcomeChecks {
  static func main() throws {
    let summary = "模型请求失败。\n本轮没有执行工具。"
    let error = "Responses snapshot changed opaque reasoning state"
    func outcome(_ detail: String, id: String = "turn") throws -> AgentTurnOutcome {
      let row: [String: Any] = ["id": id, "message": 0, "through": 0, "status": 6,
        "text": summary, "detail": detail, "canContinue": true]
      return try JSONDecoder().decode(AgentTurnOutcome.self, from: JSONSerialization.data(withJSONObject: row))
    }
    let repeated = try outcome(summary + "\n" + error)
    let same = try outcome(summary)
    let other = try outcome(error, id: "another")
    let prefix = try outcome(summary + "但尚有记录")
    precondition(repeated.visibleDetail == error && same.visibleDetail == nil)
    precondition(other.visibleDetail == error && prefix.visibleDetail == prefix.detail)
    let placed = AgentTurnOutcome.placements([repeated, repeated, other], visibleSequences: [0])
    precondition(placed[0] == [repeated, other])
    print("PASS one summary plus distinct diagnostic, preserving separate runs")
  }
}
