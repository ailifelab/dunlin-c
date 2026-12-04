import SwiftUI

extension WorkspaceStore {
  func makeApplicationGrantBatch() -> ApplicationGrantBatch {
    let epoch = identityEpoch
    let originalHandle = handle
    // Freeze owners before reads. A later run must never receive this batch's
    // cancellation merely because it occupies the same chat/worker slot.
    let owners = chatGrantCancellationOwners() + agentWorkers.values.map { box in
      GrantCancellationOwner(control: box.grantCancellation, cancel: { box.cancel() })
    }
    let current = { [weak self] in
      guard let self else { return false }
      return self.identityEpoch == epoch && self.handle === originalHandle
        && !self.terminating && self.pendingIdentitySwitch == nil
    }
    return ApplicationGrantBatch(host: ApplicationGrantBatchHost(
      isCurrent: current,
      tools: { [weak self] before, exact, completion in
        guard current(), let self else { return }
        var query: [String: Any] = ["op": "grants.list", "limit": 200, "before": before]
        if let exact { query["recordID"] = exact.id; query["chat"] = exact.chat }
        else { query["scope"] = "active" }
        self.readLocalView(query, as: [StoredGrant].self) { reply in
          guard current() else { return }
          if reply.ok, let rows = reply.data { completion(.success(rows)) }
          else { completion(.failure(.init(message: "工具授权记录暂不可读，请刷新后核对。"))) }
        }
      },
      platforms: { [weak self] before, exact, completion in
        guard current(), let self else { return }
        var query: [String: Any] = ["op": "grants.platform.page", "limit": exact == nil ? 200 : 1, "before": before]
        if let exact { query["id"] = exact }
        self.readLocalView(query, as: PlatformGrantPage.self) { reply in
          guard current() else { return }
          if reply.ok, let page = reply.data { completion(.success(page)) }
          else { completion(.failure(.init(message: "系统或账号授权记录暂不可读，请刷新后核对。"))) }
        }
      },
      cancel: { row in current() && owners.contains(where: { $0.request(row.id) }) },
      revoke: { [weak self] row, completion in
        guard current(), let self, let generation = row.generation else { completion(false); return }
        self.revokePlatformGrant(row, expectedGeneration: generation) { reply in if current() { completion(reply.ok) } }
      },
      schedule: { callback in DispatchQueue.main.asyncAfter(deadline: .now() + 0.15, execute: callback) }
    ))
  }
}

struct ApplicationGrantBatchView: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var batch: ApplicationGrantBatch
  @State private var recovery: ApplicationGrantBatch?

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(batch.phase == .running || batch.phase == .done ? "批量撤销结果"
        : batch.scopedRecovery ? "核对并重试这项授权" : "撤销全部应用授权")
        .font(.title2.weight(.semibold))
      Text(batch.scopedRecovery ? "范围：仅下方这一项授权。已重新读取当前记录，确认后只重试这一个项目。"
        : "范围：当前身份的全部聊天，包含生效中的工具调用授权，以及尚未确认撤销的系统和账号授权。当前列表的筛选条件不限制这个范围。")
        .fixedSize(horizontal: false, vertical: true)
      if batch.phase == .preparing {
        ProgressView("正在读取完整授权清单…")
      } else if batch.phase == .review {
        Text(batch.targets.isEmpty ? "当前没有需要处理的应用授权。" : "待处理 \(batch.targets.count) 项，请核对下方完整清单。")
          .font(.headline).accessibilityIdentifier("grant.batch.count")
        Text("工具调用将请求停止并等待结算；系统和账号项目会调用对应的系统或远端撤销服务。结果未知或已经在撤销的项目只核对，不重复执行。需要手动处理或重试的项目会单独列出。已发生的效果保留。")
          .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      } else {
        Text(batch.summary).accessibilityIdentifier("grant.batch.summary")
        if batch.phase == .running {
          ProgressView(batch.stopped ? "等待当前项目结算…" : "正在逐项处理…")
          if let current = batch.current {
            Text("当前：\(current.title)").fixedSize(horizontal: false, vertical: true)
          }
        }
      }
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 12) {
          if batch.phase == .review || batch.phase == .preparing || batch.phase == .failed {
            ForEach(batch.targets) { target in row(target) }
          } else {
            ForEach(batch.results) { result in
              VStack(alignment: .leading, spacing: 8) {
                row(result.target)
                Text(result.message).foregroundStyle(result.disposition == .needsReview ? .orange : .secondary)
                  .fixedSize(horizontal: false, vertical: true)
                  .accessibilityIdentifier("grant.batch.message.\(result.id)")
                if batch.phase == .done {
                  if result.retryable {
                    Button("核对并重试…") { recovery = batch.recovery(for: result.target) }
                      .accessibilityIdentifier("grant.batch.retry.\(result.id)")
                  }
                  if case .platform(let row) = result.target, row.protocolName == "macos-tcc",
                     result.disposition == .needsReview {
                    Button("打开系统设置") { openPrivacy(row) }
                  }
                }
              }.accessibilityIdentifier("grant.batch.result.\(result.id)")
            }
          }
        // Review and receipt rows use the same record IDs but different content.
        // Replace the lazy container at phase transitions so it cannot retain
        // review-only rows after the durable receipts arrive.
        }.id(batch.phase).frame(maxWidth: .infinity, alignment: .leading).textSelection(.enabled)
      }.frame(maxWidth: .infinity, maxHeight: .infinity)
      if !batch.issue.isEmpty { Text(batch.issue).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true) }
      Text("只处理这次核对的清单；之后新产生的授权不在本批次中，也不会关闭将来的工具授权。")
        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      HStack {
        if batch.phase == .running {
          Button("停止后续项目", action: batch.stopRemaining).disabled(batch.stopped)
            .accessibilityIdentifier("grant.batch.stop")
          if batch.stopped {
            Button("结束等待", action: batch.endWaiting)
              .help("仅结束界面等待；当前操作仍在原执行器结算，结果稍后在授权记录核对。")
              .accessibilityIdentifier("grant.batch.endWaiting")
          }
        }
        Spacer()
        if batch.phase != .running {
          Button(batch.phase == .review || batch.phase == .preparing ? "取消" : "完成") { dismiss() }
            .keyboardShortcut(.cancelAction).accessibilityIdentifier("grant.batch.close")
        }
        if batch.phase == .review, !batch.targets.isEmpty {
          Button("确认撤销这 \(batch.targets.count) 项授权", role: .destructive, action: batch.confirm)
            .accessibilityIdentifier("grant.batch.confirm")
        }
      }.fixedSize(horizontal: false, vertical: true)
    }.padding(26).frame(width: 650, height: 620)
      .onAppear(perform: batch.prepare).onDisappear(perform: batch.invalidate)
      .interactiveDismissDisabled(batch.phase == .running)
      .sheet(item: $recovery) { ApplicationGrantBatchView(batch: $0) }
  }

  private func row(_ target: ApplicationGrantTarget) -> some View {
    VStack(alignment: .leading, spacing: 4) {
      Text(target.title).fontWeight(.semibold)
      Text(store.chats.first { $0.id == target.chat }?.title ?? "未加载或已移除的聊天")
      Text("聊天：\(target.chat)")
      Text(target.detail).font(.system(.callout, design: .monospaced))
    }.fixedSize(horizontal: false, vertical: true).padding(12)
      .frame(maxWidth: .infinity, alignment: .leading)
      .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 9))
      .accessibilityIdentifier("grant.batch.item.\(target.id)")
  }
  private func openPrivacy(_ row: PlatformGrant) {
    let service = row.id.hasSuffix("-speech") ? "Privacy_SpeechRecognition"
      : row.id.hasSuffix("-camera") ? "Privacy_Camera" : "Privacy_Microphone"
    if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?\(service)") {
      NSWorkspace.shared.open(url)
    }
  }
}
