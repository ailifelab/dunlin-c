import Foundation

STATUS_TYPE

@propertyWrapper final class State<Value> {
  var wrappedValue: Value
  init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}

struct Reply {
  let ok: Bool
  let error: String?
  let data: HistoryIndexStatus?
}

// 只接管消息边界，按真实工作区队列的顺序和身份代次投递合成回执。
final class Store {
  var indexWarning = ""
  var indexStatus: HistoryIndexStatus? = status(64)
  var identityEpoch = 1
  var requests = [[String: Any]]()
  var replies = [(Reply) -> Void]()
  var prepared = 0
  var invalidated = 0
  var ops: [String] { requests.compactMap { $0["op"] as? String } }
  func workspaceRequest(_ body: [String: Any], as: HistoryIndexStatus.Type,
                        completion: @escaping (Reply) -> Void) {
    requests.append(body)
    let epoch = identityEpoch
    replies.append { reply in
      if self.identityEpoch == epoch { completion(reply) }
    }
  }
  func settle(_ data: HistoryIndexStatus?, error: String? = nil) {
    guard !replies.isEmpty else { check(false, "没有对应请求却要求投递回执"); return }
    replies.removeFirst()(Reply(ok: error == nil, error: error, data: data))
  }
  func invalidateHistorySearch() { invalidated += 1 }
  func prepareIndex() { prepared += 1 }
  STORE_ACTIONS
}

struct Page {
  let store = Store()
  @State var saving = false
  @State var editingQuota = false
  @State var quota = 64
  @State var action: String? = nil
  VIEW_ACTIONS
  STATUS_TEXT
  var displayedStatus: String { store.indexStatus.map(statusText) ?? "" }
  func open() {
    guard let status = store.indexStatus else { return }
    OPEN_QUOTA
  }
  func cancel() { CANCEL_QUOTA }
  func apply() { APPLY_QUOTA }
  func automatic() { AUTO_QUOTA }
  func clear() { CLEAR_INDEX }
  func reload() { RELOAD_STATUS }
  func switchIdentity() {
    store.identityEpoch += 1
    store.indexStatus = nil
    store.indexWarning = ""
    RESET_IDENTITY
  }
}

func status(_ mib: Int64, paused: Bool = false, fault: Int = 0, automatic: Bool = false) -> HistoryIndexStatus {
  HistoryIndexStatus(automaticQuota: automatic, paused: paused, available: true,
    bytes: 1024, quota: mib * 1_048_576, documents: 2, pending: 0, prepared: 2, partial: 0, fault: fault)
}

private var failures = 0
func check(_ ok: Bool, _ label: String) {
  print(ok ? "PASS" : "FAIL", label)
  if !ok { failures += 1 }
}

@main enum IndexFeedback {
  static func quotaChecks() {
    let p = Page(), s = p.store
    p.open()
    p.quota = 128
    p.cancel()
    check(!p.editingQuota && s.ops.isEmpty, "取消不写入")
    p.open()
    check(p.quota == 64, "重新打开从已保存的容量开始")
    p.quota = 128
    p.apply()
    p.apply()
    p.cancel()
    check(p.editingQuota && p.saving, "等待配额回执时保持编辑框且不能取消")
    check(s.ops == ["index.quota"] && s.requests.first?["bytes"] as? Int64 == 134_217_728,
          "两次提交只写一次并按 MiB 换算")
    s.settle(nil, error: "storage_error")
    check(!p.saving && p.editingQuota && p.quota == 128 && !s.indexWarning.isEmpty,
          "容量保存失败保留草稿并给出反馈")
    check(s.indexStatus?.quota == 64 * 1_048_576 && s.prepared == 0, "失败不冒充新配额或触发整理")
    p.open()
    check(p.quota == 128, "重复打开不覆盖失败的 128 MiB 草稿")
    p.quota = 96
    p.apply()
    s.settle(status(96))
    check(s.ops == ["index.quota", "index.quota"] && s.requests.last?["bytes"] as? Int64 == 96 * 1_048_576,
          "明确重试才提交更正后的值")
    check(!p.editingQuota && !p.saving && s.indexWarning.isEmpty && s.prepared == 1 &&
          s.indexStatus?.quota == 96 * 1_048_576, "成功回执更新状态并关闭编辑框")
    p.automatic()
    s.settle(status(64, automatic: true))
    check((s.requests.last?["bytes"] as? NSNumber)?.intValue == 0 &&
          s.indexStatus?.automaticQuota == true, "自动配额仍以零提交")
    for mib in [0, 1, 4096, 4097] {
      let page = Page()
      page.open()
      page.quota = mib
      page.apply()
      if mib == 1 || mib == 4096 {
        check(page.store.requests.first?["bytes"] as? Int64 == Int64(mib) * 1_048_576,
              "允许自定容量边界 \(mib) MiB")
        page.store.settle(status(Int64(mib)))
      } else {
        check(page.store.ops.isEmpty && !page.saving && page.editingQuota, "拒绝越界容量 \(mib) MiB")
      }
    }
    let missing = Page()
    missing.open()
    missing.quota = 256
    missing.apply()
    missing.store.settle(nil)
    check(missing.editingQuota && !missing.saving && !missing.store.indexWarning.isEmpty &&
          missing.store.prepared == 0, "缺少数据的回执不关闭编辑框或冒充成功")
    missing.cancel()
    check(!missing.editingQuota && missing.store.ops == ["index.quota"], "失败后放弃不重复写入")
  }

  static func readChecks() {
    let p = Page(), s = p.store
    p.reload()
    s.settle(nil, error: "storage_error")
    check(!s.indexWarning.isEmpty && s.indexStatus == nil, "读失败显示提示且不显示旧状态")
    p.reload()
    s.settle(nil)
    check(!s.indexWarning.isEmpty && s.indexStatus == nil, "空数据不能消费读失败提示")
    p.reload()
    s.settle(status(96))
    check(s.indexWarning.isEmpty && s.indexStatus?.quota == 96 * 1_048_576,
          "读回成功撤下前一次读失败提示")
    check(s.ops == Array(repeating: "index.status", count: 3) && s.prepared == 0, "重新读取只发状态查询")
    s.indexWarning = "后台整理未完成"
    p.reload()
    s.settle(status(96, fault: 2))
    check(s.indexWarning == "后台整理未完成", "成功读取不覆盖独立的后台整理错误")
  }

  static func clearChecks() {
    for readFails in [false, true] {
      let p = Page(), s = p.store
      p.clear()
      s.settle(nil, error: "index_cleanup_pending")
      check(s.invalidated == 1 && s.prepared == 0, "清理待办使旧检索失效，不启动额外整理")
      check(p.saving && s.ops == ["index.clear", "index.status"], "暂停已提交，保持禁用并只补读一次")
      guard !s.replies.isEmpty else { continue }
      p.clear()
      check(s.ops == ["index.clear", "index.status"], "核对期间不重放清除")
      if readFails {
        s.settle(nil, error: "storage_error")
        check(!p.saving && s.indexStatus == nil && s.indexWarning.contains("清理"),
              "核对失败隐藏旧状态，保留清理待办提示")
        p.reload()
      }
      s.settle(status(64, paused: true, fault: 3))
      check(!p.saving && s.indexStatus?.paused == true && s.indexWarning.contains("清理") &&
            !s.indexWarning.contains("index_cleanup_pending"), "正确显示暂停和清理待办，不暴露内部错误码")
      check(p.displayedStatus.contains("已暂停") && p.displayedStatus.contains("待清理"),
            "状态行同时显示暂停与缓存待清理")
      check(s.ops == ["index.clear"] + Array(repeating: "index.status", count: readFails ? 2 : 1) &&
            s.invalidated == 1, "手动重读不再清除、不再次失效")
    }
    let p = Page(), s = p.store
    p.clear()
    s.settle(nil, error: "storage_error")
    check(!p.saving && s.indexStatus?.paused == false && s.invalidated == 0 && s.prepared == 0 &&
          !s.indexWarning.isEmpty && s.ops == ["index.clear"], "普通清除失败不冒充已暂停或失效检索")
    p.clear()
    s.settle(status(64, paused: true))
    check(!p.saving && s.indexStatus?.paused == true && s.invalidated == 1 && s.prepared == 1 &&
          s.indexWarning.isEmpty && s.ops == ["index.clear", "index.clear"], "清除成功保持原有失效与整理流程")
    let missing = Page()
    missing.clear()
    missing.store.settle(nil)
    check(missing.saving && missing.store.invalidated == 1 && missing.store.ops == ["index.clear", "index.status"],
          "清除成功但未附状态时也要核对，不能恢复旧控件")
    if !missing.store.replies.isEmpty {
      missing.store.settle(status(64, paused: true))
      check(!missing.saving && missing.store.indexStatus?.paused == true && missing.store.prepared == 0,
            "补读成功后恢复操作，不额外派发整理")
    }
  }

  static func main() {
    quotaChecks()
    readChecks()
    clearChecks()
    let p = Page()
    p.open()
    p.quota = 128
    p.apply()
    p.switchIdentity()
    p.store.settle(status(128))
    check(!p.saving && !p.editingQuota && p.store.indexStatus == nil && p.store.prepared == 0,
          "身份切换关闭编辑并忽略旧回执")
    print("failures", failures)
    if failures != 0 { exit(1) }
  }
}
