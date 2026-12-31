
// 追加到测试目录内 DataSettingsView 的副本，只暴露文件内原有的预览和恢复。
// 不构造成功回执，预览快照及恢复前的身份检查均由原方法完成。
@MainActor struct ArchiveReview23 {
  private let review: TranscriptImportReview
  var title: String { review.summary.title }
  var count: Int { review.summary.messages }
  init?(_ url: URL, _ identity: DesktopIdentity, _ epoch: Int64) {
    guard let value = TranscriptImportReview.read(url, identity:identity, epoch:epoch) else { return nil }
    review = value
  }
  func apply(_ store: WorkspaceStore, _ done: @escaping (String) -> Void) {
    store.restoreTranscript(review, completion:done)
  }
}

@MainActor func maintenance23(_ store: WorkspaceStore) -> NSView {
  NSHostingView(rootView:DataMaintenanceView().environmentObject(store))
}
