import Foundation

// Native progress labels leave receipts and authorization to their own records.
func agentActivityLabel(for event: String, payload: String) -> String? {
  switch event {
  case "agent.workflow.progress":
    guard let body = try? JSONDecoder().decode(JSONValue.self, from: Data(payload.utf8)) else { return nil }
    return workflowActivityLabels(in: body).last
  case "tool.start": return appText("agent_activity.performing_tool_operations_badbed264")
  case "tool.result": return appText("agent_activity.we_ve_received_results_b80dda2a3")
  case "exec.result": return appText("agent_activity.command_returned_checking_exec_cff781671")
  case "turn.auto_continue":
    struct Continuation: Decodable { let segment: Int }
    guard let continuation = try? JSONDecoder().decode(Continuation.self, from: Data(payload.utf8)),
          continuation.segment > 1 else { return nil }
    return appText("agent_activity.paragraph_continues_7e4763957", "\(continuation.segment)")
  case "model.retry.scheduled", "model.retry.resumed", "model.retry.started":
    struct Retry: Decodable { let attempt: Int; let delay_ms: Int; let rateLimited: Bool? }
    guard let retry = try? JSONDecoder().decode(Retry.self, from: Data(payload.utf8)),
          retry.attempt > 0, retry.delay_ms > 0 else { return nil }
    if event == "model.retry.started" { return appText("agent_activity.retrying_model_request_846addd6a", "\(retry.attempt)") }
    let reason = retry.rateLimited == true ? appText("agent_activity.limited_flow_service_providers_7870b849d") : appText("agent_activity.model_request_temporarily_fail_a4df57f52")
    let seconds = (retry.delay_ms - 1) / 1000 + 1
    return appText("agent_activity.wait_seconds_th_3fda4abf4", "\(reason)", "\(seconds)", "\(retry.attempt)")
  case "model.progress":
    let field = "elapsed_ms="
    guard payload.hasPrefix(field), let milliseconds = UInt64(payload.dropFirst(field.count))
    else { return appText("agent_activity.waiting_model_response_de55155fe") }
    return appText("agent_activity.waiting_model_response_seconds_40805c75f", "\(milliseconds / 1000)")
  case "tool.outcome_unknown": return appText("agent_activity.effectiveness_tool_d43cbd5f9")
  case "context.trimmed": return appText("agent_activity.context_sorted_c4b70b178")
  case "context.compacting": return appText("agent_activity.compressing_context_57b37811e")
  case "context.compacted": return appText("agent_activity.context_compression_complete_c_364106481")
  case "context.compaction_skipped": return appText("agent_activity.continuing_task_e4e597731")
  case "knowledge.context": return appText("agent_activity.collating_authorized_reference_3a4c0f0b8")
  default: return nil
  }
}

// Child labels may contain prompt text. Only phase titles and explicit child
// lifecycle fields belong in the activity projection.
func workflowActivityLabels(in body: JSONValue) -> [String] {
  guard case .object(let fields) = body, case .array(let events) = fields["events"] else { return [] }
  return events.compactMap { event in
    guard case .object(let fields) = event, case .string(let type) = fields["type"] else { return nil }
    switch type {
    case "phase":
      guard case .string(let raw) = fields["title"] else { return nil }
      let title = raw.split(whereSeparator: \.isWhitespace).joined(separator: " ")
      guard !title.isEmpty else { return nil }
      let prefix = title.prefix(80)
      return appText("agent_activity.workstream_phase_aa403a16f", "\(prefix)", "\(prefix.count < title.count ? "…" : "")")
    case "agent-start", "agent-end":
      guard case .object(let info) = fields["info"],
            case .integer(let sequence) = info["seq"], sequence > 0 else { return nil }
      let child = appText("agent_activity.workstream_task_0366817ec", "\(sequence)")
      if type == "agent-start" { return appText("agent_activity.activated_a3e52ff98", "\(child)") }
      switch info["outcome"] {
      case .string("completed"): return appText("agent_activity.completed_24b9c688b", "\(child)")
      case .string("failed"): return appText("agent_activity.failure_742ce9fd9", "\(child)")
      default: return nil
      }
    default: return nil
    }
  }
}

func workflowStopNotice(requested: Bool, status: String?, detail: String?) -> String? {
  guard requested, status == "failed", detail == "cancelled" else { return nil }
  return appText("agent_activity.requested_stop_round_ended_2d44f5c3d")
}

func agentBusyMessage(_ detail: String?) -> String {
  guard let detail, !detail.isEmpty else {
    return appText("agent_activity.chat_currently_e642ca236")
  }
  switch detail {
  case "session locked":
    return appText("agent_activity.chats_still_occupied_39f3caa35")
  case "Permission mode changed during frozen turn":
    return appText("agent_activity.permissions_non_completion_b7b0f41bd")
  default:
    return appLabel(detail)
  }
}

// 每次覆盖完整快照，避免重复通知导致计数累加。只显示宿主定义的状态名。
func childAgentSummary(_ payload: String) -> String? {
  let states = [("running", appText("agent_activity.running_1f0eb99b7")), ("queued", appText("agent_activity.line_up_117c113c3")), ("waiting", appText("agent_activity.wait_251bc40e7")),
                ("succeeded", appText("common.done")), ("failed", appText("common.failed")), ("cancelled", appText("agent_collaboration.canceled_a37778f17")),
                ("interrupted", appText("agent_activity.interrupt_f9d19345a")), ("unknown", appText("agent_activity.verified_ccf920689"))]
  guard payload.utf8.count <= 512 else { return nil }
  if let rows = try? JSONDecoder().decode([String].self, from: Data(payload.utf8)) {
    guard (1...8).contains(rows.count) else { return nil }
    var lines = [appText("agent_activity.agent_total_22b9c14e6", "\(rows.count)")]
    let details = states + [("cancel_requested", appText("agent_activity.canceling_0b58e0113"))]
    for (i, state) in rows.enumerated() {
      guard let label = details.first(where: { $0.0 == state })?.1 else { return nil }
      lines.append("#\(i + 1) \(label)")
    }
    return lines.joined(separator: " · ")
  }
  guard
        let counts = try? JSONDecoder().decode([String: Int].self, from: Data(payload.utf8)),
        counts.count == states.count else { return nil }
  var parts = [String]()
  var total = 0
  for (key, label) in states {
    guard let count = counts[key], (0...8).contains(count) else { return nil }
    total += count
    if count > 0 || key == "running" { parts.append("\(label) \(count)") }
  }
  guard (1...8).contains(total) else { return nil }
  return ([appText("agent_activity.agent_total_22b9c14e6", "\(total)")] + parts).joined(separator: " · ")
}
