import Foundation
import CDesktop

private var failures = 0
private func check(_ ok: Bool, _ label: String) {
  print(ok ? "PASS" : "FAIL", label)
  if !ok { failures += 1 }
}

@propertyWrapper private final class State<T> {
  var wrappedValue: T
  init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}

GOAL_TYPES
private struct WorkspaceReply<T> {
  let ok: Bool
  let error: String?
  let data: T?
}

private func sample(_ revision: Int64, id: String = "first", phase: String = "paused",
                    started: Int64 = 2) -> ChatGoal {
  ChatGoal(id: id, revision: revision, objective: revision == 1 ? "原目标" : "他人更新",
           phase: phase, activation: "disarmed", roundsStarted: started,
           maxGoalRounds: max(6, started), blockedReason: nil)
}

private final class GoalStore {
  var selected: String? = "A"
  var selectedChatBusy = false
  var identityEpoch: Int64 = 4
  var pendingIdentitySwitch: Bool?
  var chatStreamRunID: UUID?
  var calls = [String]()
  var edits = [[String: Any]]()
  var error: String? = "goal_stale_revision"
  var current: ChatGoal? = sample(2)
  var readable = true
  var replies = [() -> Void]()

  func workspaceRequest(_ body: [String: Any], as: ChatGoal.Type,
                        completion: @escaping (WorkspaceReply<ChatGoal>) -> Void) {
    precondition(body["chat"] as? String == "A")
    let op = body["op"] as! String
    calls.append(op)
    if op == "goal.edit" {
      edits.append(body)
      replies.append { [error] in completion(.init(ok: error == nil, error: error, data: nil)) }
    } else {
      precondition(op == "goal.get")
      replies.append { [current, readable] in
        completion(.init(ok: readable, error: nil, data: readable ? current : nil))
      }
    }
  }

  func readLocalView<T>(_ body: [String: String], as: T.Type, completion: (WorkspaceReply<T>) -> Void) {
    precondition(body["op"] == "goal.rounds")
    completion(.init(ok: true, error: nil, data: nil))
  }

  func drain() {
    while !replies.isEmpty { replies.removeFirst()() }
  }
}

private struct GoalPanel {
  let store = GoalStore()
  let chat = "A"
  let epoch: Int64 = 4
  GOAL_STATE
  GOAL_RULES
  GOAL_ACTIONS

  init() { _objective = State(wrappedValue: "") }

  func openEditor() {
    guard let goal, goal.phase != "complete" else { return }
    EDIT_ACTION
  }

  func submit() {
    goal = sample(1)
    loading = false
    openEditor()
    objective = "  本地\n草稿  "
    roundLimit = "9"
    saveEdit()
    saveEdit()
  }

  func audit(_ error: String) {
    store.error = error
    submit()
    store.drain()
    if editing == nil { openEditor() }
    let conflict = error == "goal_stale_revision"
    print(error, "calls", store.calls, "rounds", roundLimit)
    check(store.calls == (conflict ? ["goal.edit", "goal.get"] : ["goal.edit"]),
          "\(error) 不重放修改")
    check(objective == "  本地\n草稿  " && roundLimit == "9" && message != nil,
          "\(error) 保留原文、总轮数和反馈")
    check(canSubmit != conflict, "\(error) 仅冲突要求先核对")
  }

  func recover() {
    store.readable = false
    submit()
    store.drain()
    restoreDraft()
    saveEdit()
    check(readFailed && reviewingConflict && !canRestore && roundLimit == "9" &&
          store.edits.count == 1, "目标回读失败仍保留草稿，不能直接重交")
    store.readable = true
    refresh()
    store.current = sample(3, started: 10)
    refresh()
    store.replies.removeLast()()
    store.drain()
    openEditor()
    check(goal?.revision == 3 && editing?.revision == 1 && canRestore && !canSubmit &&
          objective == "  本地\n草稿  " && roundLimit == "9", "迟到回读与重复编辑不能覆盖草稿")
    store.selectedChatBusy = true
    restoreDraft()
    check(reviewingConflict && !canRestore, "聊天忙时不能恢复")
    store.selectedChatBusy = false
    restoreDraft()
    saveEdit()
    check(!reviewingConflict && editing?.revision == 3 && proposedLimit == nil &&
          store.edits.count == 1 && roundLimit == "9", "恢复只换用核对过的版本，重新校验已用轮数")
    roundLimit = "11"
    store.error = nil
    store.current = sample(4, started: 10)
    saveEdit()
    store.drain()
    let request = store.edits.last!
    check(store.edits.count == 2 && request["revision"] as? Int64 == 3 &&
          request["id"] as? String == "first" && request["objective"] as? String == "本地\n草稿" &&
          request["maxGoalRounds"] as? Int64 == 11 && goal?.revision == 4 &&
          editing == nil && objective.isEmpty && roundLimit.isEmpty, "另行保存只写一次，成功后清空编辑")
  }

  func repeatConflict() {
    submit()
    store.drain()
    store.pendingIdentitySwitch = true
    restoreDraft()
    check(reviewingConflict && !canRestore, "身份切换待确认时不恢复")
    store.pendingIdentitySwitch = nil
    restoreDraft()
    check(canSubmit && editing?.revision == 2 && roundLimit == "9" &&
          store.calls == ["goal.edit", "goal.get"], "恢复九轮草稿后仍需用户另行提交")
    store.current = sample(3)
    saveEdit()
    store.drain()
    saveEdit()
    check(reviewingConflict && !canSubmit && canRestore && goal?.revision == 3 &&
          objective == "  本地\n草稿  " && roundLimit == "9" &&
          store.edits.compactMap { $0["revision"] as? Int64 } == [1, 2] &&
          store.calls == ["goal.edit", "goal.get", "goal.edit", "goal.get"],
          "再次冲突仍保留草稿，不自动向第三版写入")
  }

  func unavailable(_ replacement: ChatGoal?, _ note: String) {
    store.current = replacement
    if replacement == nil { store.error = "goal_not_found" }
    submit()
    store.drain()
    restoreDraft()
    saveEdit()
    check(reviewingConflict && !canRestore && !canSubmit && editing?.id == "first" &&
          objective == "  本地\n草稿  " && roundLimit == "9" && store.edits.count == 1,
          "\(note) 仅可取回原文，不可套用或提交")
    finishEdit()
    check(!reviewingConflict && !canSubmit && editing == nil && objective.isEmpty && roundLimit.isEmpty,
          "\(note) 放弃后不带入新建")
  }

  func changeScope(identity: Bool, beforeReply: Bool) {
    submit()
    if !beforeReply { store.drain() }
    if identity { store.identityEpoch += 1 } else { store.selected = "B" }
    store.drain()
    restoreDraft()
    saveEdit()
    check(!canSubmit && !canRestore && editing?.revision == 1 && store.edits.count == 1 &&
          store.calls.count == (beforeReply ? 1 : 2),
          (identity ? "切换身份" : "切换聊天") + (beforeReply ? " 忽略旧修改回执" : " 禁止旧草稿恢复和保存"))
  }
}

private final class Queue {
  var tasks = [() -> Void]()
  func async(_ task: @escaping () -> Void) { tasks.append(task) }
  func run() { tasks.removeFirst()() }
}
private enum DispatchQueue { static let main = Queue() }
private typealias NativeStoreReference = Handle
private final class Handle {
  var raw: Handle { self }
  var row = dc_web_search_settings()
  var status = DC_WEB_SEARCH_SAVED
  var readable = true
  var reads = 0, writes = 0
}
private func dc_web_search_get_settings(_ h: Handle, _ row: inout dc_web_search_settings) -> Int {
  h.reads += 1
  row = h.row
  return h.readable ? 1 : 0
}
private func dc_web_search_save_settings(_ h: Handle, _ revision: Int64,
                                         _ value: String?) -> dc_web_search_save_status {
  precondition(revision == h.row.revision)
  h.writes += 1
  if h.status == DC_WEB_SEARCH_SAVED {
    h.row.revision += 1
    h.row.enabled = value == nil ? 0 : 1
  }
  return h.status
}
private final class SearchStore {
  var busy = false
  var identityEpoch: Int64 = 4
  var handle: Handle? = Handle()
  let queue = Queue()
  func deliver() { queue.run(); DispatchQueue.main.run() }
}

WEB_RECEIPT
private struct Search {
  let store = SearchStore()
  WEB_STATE
  WEB_ACTIONS
  func resetIdentity() {
    WEB_RESET
  }

  func audit(_ status: dc_web_search_save_status, removing: Bool) {
    let h = store.handle!
    h.row.revision = 3
    h.row.enabled = 1
    h.status = status
    refresh()
    store.deliver()
    let input = UUID().uuidString
    key = input
    update(removing ? nil : key)
    update(nil)
    store.deliver()
    h.readable = false
    store.deliver()
    let action = removing ? "停用" : "保存"
    let result = status == DC_WEB_SEARCH_SAVED ? "成功" : status == DC_WEB_SEARCH_STALE ? "变更" : "失败"
    check(key.isEmpty && !message.contains(input) && !working && settings == nil,
          "\(action) \(result) 清空输入且不回显")
    print(action, result, "committed_revision", h.row.revision)
    check(message.contains("无法读取") && message.contains(result) &&
          (status == DC_WEB_SEARCH_STALE || message.contains(action)),
          "\(action) \(result) 区分写入回执与回读失败")
    let first = message
    store.handle = nil
    refresh()
    check(message == first && !message.contains("已保存到钥匙串") && !message.contains("已移除"),
          "\(action) \(result) 无句柄不丢回执或推断当前状态")
    store.handle = h
    h.readable = true
    refresh()
    store.deliver()
    check(h.writes == 1 && h.reads == 3 && settings?.revision == h.row.revision,
          "\(action) \(result) 重新读取不重复写入")
    let expected = status == DC_WEB_SEARCH_SAVED ? (removing ? "已停用" : "已保存到钥匙串") :
      (status == DC_WEB_SEARCH_STALE ? "变更" : "无法更新")
    check(message.contains(expected) && pendingUpdate == nil && key.isEmpty,
          "\(action) \(result) 有效回读后按回执核对")
    refresh()
    store.deliver()
    check(message.isEmpty && h.writes == 1, "\(action) \(result) 回执仅核对一次")
  }

  func interrupted() {
    let h = store.handle!
    refresh()
    store.deliver()
    key = "invalid\u{0}input"
    update(key)
    check(key.isEmpty && store.queue.tasks.isEmpty && message.contains("格式无效"), "无效输入清空且不入队")
    key = UUID().uuidString
    update(key)
    store.queue.run()
    store.handle = nil
    DispatchQueue.main.run()
    let first = message
    check(first.contains("成功") && first.contains("无法读取") && first.contains("未验证") &&
          key.isEmpty && settings == nil, "保存后立即失去句柄，保留成功回执且不推断连接")
    store.handle = h
    h.row.revision = 0
    refresh()
    store.deliver()
    check(message == first && settings == nil, "无效启用版本不能消费回执")
    h.row.revision = 2
    refresh()
    store.deliver()
    check(message.contains("变更") && !message.contains("钥匙串") && h.writes == 1,
          "回读版本再次变化时不能重用旧成功提示")
    update(nil)
    store.deliver()
    store.queue.run()
    store.identityEpoch += 1
    store.handle = nil
    resetIdentity()
    DispatchQueue.main.run()
    check(pendingUpdate == nil && message == "无法读取网页搜索设置。" &&
          settings == nil && key.isEmpty && store.queue.tasks.isEmpty && h.writes == 2,
          "切换身份清除待核对回执，旧回读不覆盖或触发操作")
  }
}
@main private enum Checks {
  static func main() {
    GoalPanel().audit("goal_stale_revision")
    GoalPanel().audit("goal_storage_error")
    GoalPanel().recover()
    GoalPanel().repeatConflict()
    GoalPanel().unavailable(nil, "目标消失")
    GoalPanel().unavailable(sample(2, id: "other"), "目标替换")
    GoalPanel().unavailable(sample(2, phase: "complete"), "目标完成")
    GoalPanel().unavailable(sample(1), "版本未前进")
    for identity in [false, true] {
      for early in [false, true] { GoalPanel().changeScope(identity: identity, beforeReply: early) }
    }
    Search().interrupted()
    for status in [DC_WEB_SEARCH_SAVED, DC_WEB_SEARCH_FAILED, DC_WEB_SEARCH_STALE] {
      for remove in [false, true] { Search().audit(status, removing: remove) }
    }
    if failures > 0 { exit(1) }
  }
}
