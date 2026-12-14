import Foundation

// Native progress labels leave receipts and authorization to their own records.
func agentActivityLabel(for event: String, payload: String) -> String? {
  switch event {
  case "agent.workflow.progress":
    guard let body = try? JSONDecoder().decode(JSONValue.self, from: Data(payload.utf8)) else { return nil }
    return workflowActivityLabels(in: body).last
  case "tool.start": return "正在执行工具操作…"
  case "tool.result": return "已收到工具结果，正在整理并继续…"
  case "exec.result": return "命令已返回，正在核对执行结果…"
  case "turn.auto_continue":
    struct Continuation: Decodable { let segment: Int }
    guard let continuation = try? JSONDecoder().decode(Continuation.self, from: Data(payload.utf8)),
          continuation.segment > 1 else { return nil }
    return "正在继续第 \(continuation.segment) 段"
  case "model.retry.scheduled", "model.retry.resumed", "model.retry.started":
    struct Retry: Decodable { let attempt: Int; let delay_ms: Int; let rateLimited: Bool? }
    guard let retry = try? JSONDecoder().decode(Retry.self, from: Data(payload.utf8)),
          retry.attempt > 0, retry.delay_ms > 0 else { return nil }
    if event == "model.retry.started" { return "正在第 \(retry.attempt) 次重试模型请求…" }
    let reason = retry.rateLimited == true ? "服务商限流" : "模型请求暂时失败"
    let seconds = (retry.delay_ms - 1) / 1000 + 1
    return "\(reason)，等待 \(seconds) 秒后进行第 \(retry.attempt) 次重试"
  case "model.progress":
    let field = "elapsed_ms="
    guard payload.hasPrefix(field), let milliseconds = UInt64(payload.dropFirst(field.count))
    else { return "正在等待模型响应…" }
    return "正在等待模型响应（\(milliseconds / 1000) 秒）"
  case "tool.outcome_unknown": return "工具效果尚未确认，请勿重复执行。"
  case "context.trimmed": return "已整理上下文，正在继续…"
  case "context.compacting": return "正在压缩上下文…"
  case "context.compacted": return "上下文压缩完成，正在继续…"
  case "context.compaction_skipped": return "正在继续当前任务…"
  case "knowledge.context": return "正在整理已授权的知识引用…"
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
      return "工作流阶段：\(prefix)\(prefix.count < title.count ? "…" : "")"
    case "agent-start", "agent-end":
      guard case .object(let info) = fields["info"],
            case .integer(let sequence) = info["seq"], sequence > 0 else { return nil }
      let child = "工作流子任务 \(sequence)"
      if type == "agent-start" { return "\(child) 已启动" }
      switch info["outcome"] {
      case .string("completed"): return "\(child) 已完成"
      case .string("failed"): return "\(child) 失败"
      default: return nil
      }
    default: return nil
    }
  }
}

func workflowStopNotice(requested: Bool, status: String?, detail: String?) -> String? {
  guard requested, status == "failed", detail == "cancelled" else { return nil }
  return "已请求停止，回合以失败结束。"
}

func agentBusyMessage(_ detail: String?) -> String {
  guard let detail, !detail.isEmpty else {
    return "当前会话暂不可用，请查看恢复与未决结果。原记录保留。"
  }
  switch detail {
  case "session locked":
    return "会话仍被占用，或冻结的执行配置不一致。原记录保留，请查看恢复与未决结果。"
  case "Permission mode changed during frozen turn":
    return "未完成回合的权限已变化，请恢复原权限或先结束该回合。原记录保留。"
  default:
    return detail
  }
}
