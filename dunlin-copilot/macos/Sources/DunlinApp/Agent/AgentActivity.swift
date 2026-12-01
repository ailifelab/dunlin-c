import Foundation

// Native host progress only. Parameters, receipts and authorization remain in
// the shared core and tool records; event payloads are not a user-facing title.
func agentActivityLabel(for event: String) -> String? {
  switch event {
  case "tool.start": return "正在执行工具操作…"
  case "tool.result": return "已收到工具结果，正在整理并继续…"
  case "exec.result": return "命令已返回，正在核对执行结果…"
  case "tool.outcome_unknown": return "工具效果尚未确认，请勿重复执行。"
  case "context.trimmed": return "已整理上下文，正在继续…"
  case "context.compacting": return "正在压缩上下文…"
  case "context.compacted": return "上下文压缩完成，正在继续…"
  case "context.compaction_skipped": return "正在继续当前任务…"
  case "knowledge.context": return "正在整理已授权的知识引用…"
  default: return nil
  }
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
