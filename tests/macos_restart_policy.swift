import Foundation

// Exercise the actual ticket and decoded outcome without a Store or live account.
@main struct RestartPolicyChecks {
  static func main() throws {
    var accepted = 0
    for mask in 0..<4096 {
      func bit(_ n: Int) -> Bool { mask & (1 << n) != 0 }
      let quota = bit(0), active = bit(1), exiting = bit(2), paused = bit(3)
      let canContinue = bit(4), limited = bit(5), changed = bit(6)
      let blocked = bit(7), recovery = bit(8), retry = bit(9), resume = bit(10)
      let ticket = ChatRestart(identity: "owner", chat: "chat", profile: "profile",
        credentialRevision: nil, workspaceRevision: nil, run: "run", exiting: exiting,
        quota: quota ? QuotaRecovery(route: "fixture", checkAt: .distantPast) : nil)
      var row: [String: Any] = ["id": "id", "message": 0, "through": 1,
        "text": "", "status": paused ? 2 : 6, "canContinue": canContinue,
        "detail": limited ? "model HTTP 429 (quota exhausted)" : "connection failed"]
      if retry || bit(11) { row["retryRun"] = retry ? "run" : "other" }
      if resume || bit(11) { row["resumeRun"] = resume ? "run" : "other" }
      if blocked { row["retryBlocked"] = "tool_receipts" }
      if recovery { row["requiresRecovery"] = true }
      var outcome = try JSONDecoder().decode(AgentTurnOutcome.self,
        from: JSONSerialization.data(withJSONObject: row))
      outcome.originalProfileID = changed ? "other" : (bit(11) ? nil : "profile")
      let expected: Bool
      if blocked || recovery { expected = false }
      else if quota { expected = !active && limited && canContinue && retry && !changed }
      else if active { expected = resume }
      else { expected = exiting && paused && canContinue && retry }
      let view = outcome.limitView(ticket.profile)
      let current = limited && (retry || bit(11)) && !changed
      precondition(view.current == current)
      precondition(view.show_notice == (current && !blocked && !recovery))
      let actual = ticket.permits(outcome, active: active)
      precondition(actual == expected, "restart mismatch at \(mask)")
      if actual { accepted += 1 }
    }
    print("PASS 4096 restart combinations, accepted \(accepted)")
  }
}
