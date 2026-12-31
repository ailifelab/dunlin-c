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
          else { completion(.failure(.init(message: appText("application_grant_batch.tool_authorization_records_dbbe85f3e")))) }
        }
      },
      platforms: { [weak self] before, exact, completion in
        guard current(), let self else { return }
        var query: [String: Any] = ["op": "grants.platform.page", "limit": exact == nil ? 200 : 1, "before": before]
        if let exact { query["id"] = exact }
        self.readLocalView(query, as: PlatformGrantPage.self) { reply in
          guard current() else { return }
          if reply.ok, let page = reply.data { completion(.success(page)) }
          else { completion(.failure(.init(message: appText("application_grant_batch.system_account_authorization_041b75cc9")))) }
        }
      },
      cancel: { row in current() && owners.contains(where: { $0.request(row.id) }) },
      revoke: { [weak self] row, completion in
        guard current(), let self else { completion(false); return }
        self.revokePlatformGrant(row) { reply in if current() { completion(reply.ok) } }
      },
      schedule: ApplicationGrantBatchHost.scheduleOnMain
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
      Text(batch.phase == .running || batch.phase == .done ? appText("application_grant_batch.batch_withdrawal_result_38491dc5d")
        : batch.scopedRecovery ? appText("application_grant_batch.check_retest_authorization_6c084c829") : appText("application_grant_batch.withdrawal_all_application_aut_550463218"))
        .font(.title2.weight(.semibold))
      Text(batch.scopedRecovery ? appText("application_grant_batch.scope_only_authorization_below_bbe4081fe")
        : appText("application_grant_batch.scope_all_chats_about_8886ce9df"))
        .fixedSize(horizontal: false, vertical: true)
      if batch.phase == .preparing {
        ProgressView(appText("application_grant_batch.reading_full_authorization_lis_573745ec6"))
      } else if batch.phase == .review {
        Text(batch.targets.isEmpty ? appText("application_grant_batch.there_currently_application_b46ea4f3b") : appText("application_grant_batch.pending_check_complete_a8be542c7", "\(batch.targets.count)"))
          .font(.headline).accessibilityIdentifier("grant.batch.count")
        Text(appText("application_grant_batch.tool_call_stop_852845e5c"))
          .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      } else {
        Text(batch.summary).accessibilityIdentifier("grant.batch.summary")
        if batch.phase == .running {
          ProgressView(batch.stopped ? appText("application_grant_batch.waiting_project_e67f69922") : appText("application_grant_batch.processing_item_item_d5c180807"))
          if let current = batch.current {
            Text(appText("application_grant_batch.text_4c0a929bb", "\(current.title)")).fixedSize(horizontal: false, vertical: true)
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
                    Button(appText("application_grant_batch.check_try_again_5dfb8a6f9")) { recovery = batch.recovery(for: result.target) }
                      .accessibilityLabel(appText("application_grant_batch.check_try_again_f2f3f8e82", "\(result.target.title)"))
                      .accessibilityIdentifier("grant.batch.retry.\(result.id)")
                  }
                  if case .platform(let row) = result.target, row.protocolName == "macos-tcc",
                     result.disposition == .needsReview {
                    Button(appText("application_grant_batch.open_system_settings_0407dbdaf")) { openPrivacy(row) }
                  }
                }
              }
              // 让结果、说明和重试按钮分别可定位，避免行标识覆盖多个同名按钮。
              .accessibilityElement(children: .contain)
              .accessibilityIdentifier("grant.batch.result.\(result.id)")
            }
          }
        // Review and receipt rows use the same record IDs but different content.
        // Replace the lazy container at phase transitions so it cannot retain
        // review-only rows after the durable receipts arrive.
        }.id(batch.phase).frame(maxWidth: .infinity, alignment: .leading).textSelection(.enabled)
      }.frame(maxWidth: .infinity, maxHeight: .infinity)
      if !batch.issue.isEmpty { Text(batch.issue).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true) }
      Text(appText("application_grant_batch.only_checklist_processed_3c94e9b84"))
        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      HStack {
        if batch.phase == .running {
          Button(appText("application_grant_batch.stop_follow_up_projects_1773a80de"), action: batch.stopRemaining).disabled(batch.stopped)
            .accessibilityIdentifier("grant.batch.stop")
          if batch.stopped {
            Button(appText("application_grant_batch.end_waiting_42845f300"), action: batch.endWaiting)
              .help(appText("application_grant_batch.only_end_user_interface_waitin_29bb0ab9c"))
              .accessibilityIdentifier("grant.batch.endWaiting")
          }
        }
        Spacer()
        if batch.phase != .running {
          Button(batch.phase == .review || batch.phase == .preparing ? appText("common.cancel") : appText("common.done")) { dismiss() }
            .keyboardShortcut(.cancelAction).accessibilityIdentifier("grant.batch.close")
        }
        if batch.phase == .review, !batch.targets.isEmpty {
          Button(appText("application_grant_batch.confirm_withdrawal_authorizati_5e8049aaf", "\(batch.targets.count)"), role: .destructive, action: batch.confirm)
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
      Text(store.chats.first { $0.id == target.chat }?.title ?? appText("application_grant_batch.chat_loaded_removed_b30ad8747"))
      Text(appText("application_grant_batch.chat_9648c67a0", "\(target.chat)"))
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
