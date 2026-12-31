import Foundation

var failures = 0
func check(_ result: Bool, _ name: String) {
  print(result ? "PASS" : "FAIL", name)
  if !result { failures += 1 }
}
let raw = #"{"id":"run:0:5","message":0,"through":5,"status":5,"text":"工具结果待核对。","detail":"工具结果待核对。","requiresRecovery":true,"canContinue":false}"#
func decode(_ value: String) throws -> AgentTurnOutcome {
  try JSONDecoder().decode(AgentTurnOutcome.self, from: Data(value.utf8))
}
let row = try decode(raw)
let other = try decode(raw.replacingOccurrences(of: "run:", with: "other:"))
let rows = [row, row, other]
let shown = AgentTurnOutcome.placements(rows, visibleSequences: [0, 6])
check(shown[0] == [row, other], "隐藏工具行锚定，重复输入一次显示，不同回合同文保留")
check(AgentTurnOutcome.placements(rows, visibleSequences: [])[-1] == [row, other], "历史无可见锚点")
check(row.visibleDetail == nil && row.detail == row.text, "同文详情隐藏，原始记录保留")
let distinct = try decode(raw.replacingOccurrences(of: #""detail":"工具结果待核对。""#, with: #""detail":"独立诊断""#))
check(distinct.visibleDetail == "独立诊断", "不同的技术详情保留")
check(shown[0]?.first?.text == "工具结果待核对。" && row.requiresRecovery == true && !row.canContinue,
      "复制正文单份，未决状态不变")
var host = QueueHost()
let error = "请求超时。已完成的操作保留，请查看工具记录。"
host.chatRunIssues["chat"] = .init(message: error)
check(host.followupPauseReason == "队列已保留，可继续发送队列。", "队列不复述横幅错误")
host.needsUnknownEffectReview = true
check(host.followupPauseReason?.contains("恢复原回合") == true, "未决队列保留恢复指引")
host.selectedChatBusy = true
check(host.followupPauseReason == nil, "运行中不显示暂停原因")
exit(failures == 0 ? 0 : 1)
