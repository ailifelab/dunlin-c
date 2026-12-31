import AppKit

// 只注入控件外的状态，文件地址由真实 NSItemProvider 异步提供。
@MainActor final class WorkspaceStore {
  var selected: String? = "a"
  var creatingChat = false
  var route = "chat", conversationPage = "chat"
  var workspaceTransitioning = false, terminating = false
  var pendingIdentitySwitch: String?
  var identityEpoch: Int64 = 1
  var fileDropGeneration = UUID()
  var chatStreamRunID: UUID?
  var attachmentBusy = false
  var canOrganizeDraftAttachments: Bool { !attachmentBusy }
  var draft = "已有草稿", attachmentError = ""
  var draftRevisions = ["a": UUID()]
  var staged: [URL] = []
  var pathWrites = 0
  var didFinishDrop: () -> Void = {}
  func editDraft(_ value: String) { draft = value; pathWrites += 1 }
  func addAttachmentFiles(_ files: [URL]) { staged += files }
}

@main enum ChatDelivery {
  @MainActor static func main() async throws {
    var failures = 0
    func check(_ ok: Bool, _ text: String) {
      print(ok ? "PASS" : "FAIL", text)
      if !ok { failures += 1 }
    }

    var cursor = ChatStreamCursor()
    let first = cursor.start(after: 4)
    precondition(cursor.requested(first))
    let model = cursor.ticket(first, through: 6, settlesModel: true)!
    let tool = cursor.ticket(first, through: 7, settlesModel: false)!
    check(cursor.applySnapshot(tool) == true && cursor.through == 7,
          "工具快照先到，包含已经提交的回复，实时区应收起")
    check(cursor.applySnapshot(model) == nil && cursor.applySnapshot(tool) == nil,
          "乱序和重复读取不得再次结算")
    let later = cursor.ticket(first, through: 8, settlesModel: false)!
    check(cursor.applySnapshot(later) == false, "已结算回复不影响后续工具快照")
    precondition(cursor.requested(first))
    let earlier = cursor.ticket(first, through: 9, settlesModel: false)!
    let reply = cursor.ticket(first, through: 10, settlesModel: true)!
    check(cursor.applySnapshot(earlier) == false && cursor.applySnapshot(reply) == true,
          "未覆盖回复的快照保留实时区，回复到达后再收起")
    let old = cursor.ticket(first, through: 11, settlesModel: true)!
    precondition(cursor.requested(first))
    let next = cursor.ticket(first, through: 12, settlesModel: false)!
    check(cursor.applySnapshot(old) == false && cursor.applySnapshot(next) == false,
          "上一模型请求的迟到快照不能收起新回复")
    let stopped = cursor.ticket(first, through: 13, settlesModel: true)!
    cursor.finish()
    check(cursor.applySnapshot(stopped) == nil, "停止后忽略旧回调")
    let second = cursor.start(after: 12)
    precondition(cursor.requested(second))
    let restarted = cursor.ticket(second, through: 14, settlesModel: false)!
    check(cursor.applySnapshot(stopped) == nil && cursor.applySnapshot(restarted) == false,
          "恢复时不继承上一运行的待结算状态")

    let path = URL(fileURLWithPath: "/owned/新 文件.txt")
    func provider(_ url: String) -> NSItemProvider {
      let source = NSItemProvider()
      source.registerDataRepresentation(forTypeIdentifier: FileDropReader.type, visibility: .all) { done in
        DispatchQueue.global().asyncAfter(deadline: .now() + 0.02) { done(Data(url.utf8), nil) }
        return nil
      }
      return source
    }
    for bad in ["file:relative.txt", "file:///owned/first%00tail", "file:///owned/path?query", "file:///owned/path#fragment"] {
      let result = await withCheckedContinuation { next in
        precondition(FileDropReader.read([provider(path.absoluteString), provider(bad)]) { next.resume(returning: $0) })
      }
      if case .failure(.unreadable) = result { check(true, "整批拒绝歧义地址 " + bad) }
      else { check(false, "整批拒绝歧义地址 " + bad) }
    }
    let store = WorkspaceStore()
    let escaped = URL(fileURLWithPath: "/owned/字面%00.txt")
    let literal = await withCheckedContinuation { next in
      precondition(FileDropReader.read([provider(escaped.absoluteString)]) { next.resume(returning: $0) })
    }
    check((try? literal.get()) == [escaped], "包含字面百分号的合法文件名保持不变")
    func drop(paths: Bool = true, then update: () -> Void) async throws {
      store.pathWrites = 0
      store.attachmentError = ""
      store.staged = []
      await withCheckedContinuation { next in
        store.didFinishDrop = { next.resume() }
        precondition(store.receiveFileDrop([provider(path.absoluteString)], asPaths: paths))
        update()
      }
      store.didFinishDrop = {}
    }
    try await drop {}
    check(store.draft == "已有草稿\n" + path.path && store.pathWrites == 1 && store.staged.isEmpty,
          "输入框只附加路径，保留原草稿")
    try await drop { store.chatStreamRunID = UUID(); store.draft = "下一轮" }
    check(store.draft == "下一轮" && store.pathWrites == 0 && !store.attachmentError.isEmpty,
          "发送后到达的拖入结果不能进入下一轮草稿")
    try await drop { store.chatStreamRunID = nil; store.draft = "已取消" }
    check(store.draft == "已取消" && store.pathWrites == 0 && !store.attachmentError.isEmpty,
          "运行已停止，迟到结果不得覆盖保留草稿")
    try await drop { store.draft = ""; store.draftRevisions["a"] = UUID() }
    check(store.draft.isEmpty && store.pathWrites == 0 && !store.attachmentError.isEmpty,
          "同一回合内草稿已清空，路径不能重新写回")
    try await drop { store.draftRevisions["a"] = UUID() }
    check(store.draft.isEmpty && store.pathWrites == 0 && !store.attachmentError.isEmpty,
          "编辑后恢复成原文字仍应识别为新草稿")
    try await drop { store.draft = "正在输入" }
    check(store.draft == "正在输入" && store.pathWrites == 0 && !store.attachmentError.isEmpty,
          "正文变化但版本号未更新时也不追加路径")
    try await drop { store.route = "projects" }
    check(store.pathWrites == 0 && store.staged.isEmpty, "离开聊天后不向隐藏输入框追加路径")
    store.route = "chat"
    try await drop { store.fileDropGeneration = UUID(); store.draft = "返回 A" }
    check(store.draft == "返回 A" && store.pathWrites == 0 && store.attachmentError.isEmpty,
          "A → B → A 后丢弃前一份请求和错误")
    try await drop { store.identityEpoch += 1; store.draft = "另一身份" }
    check(store.draft == "另一身份" && store.pathWrites == 0 && store.attachmentError.isEmpty,
          "同名聊天切换身份后拒绝旧路径")
    try await drop(paths: false) { store.chatStreamRunID = UUID() }
    check(!store.attachmentBusy && store.staged.isEmpty && !store.attachmentError.isEmpty,
          "附件区回合变化释放忙碌状态，不提交文件")
    try await drop(paths: false) {}
    check(!store.attachmentBusy && store.staged == [path] && store.pathWrites == 0,
          "附件区正常提交一次，不修改文本")
    if failures != 0 { print("FAILURES", failures); exit(1) }
  }
}
