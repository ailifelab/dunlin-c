import AppKit
import SwiftUI
import UniformTypeIdentifiers
import CDesktop

struct FileHistoryStatus: Decodable {
  let operations: Int64
  let blobBytes: Int64
  let pendingStages: Int64
  let cleaned: Int?
}
struct PendingFileStage: Decodable, Identifiable {
  let id: String
  let root: String
  let path: String
  let created: Int64
}
struct WorkspaceMigration: Decodable {
  let version: Int
  let backup: String
  let backupBytes: Int64
  let backupExists: Bool
  let kind: String
  let created: Int64
}
struct DataSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @Environment(\.openWindow) private var openWindow
  @State private var maintenance = false
  @State private var deletion: DeletionReview?
  @State private var reviewingDeletion = false
  @State private var transcript: TranscriptImportReview?
  @State private var readingTranscript = false
  @State private var feedback = ""

  private struct DeletionReview: Identifiable {
    let id = UUID()
    let epoch: Int64
    let chats: [ReviewedChat]
    let total: Int
    let identity: String
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 26) {
      card(appText("data_settings.file_access_1c41b4c3a"), height: 151, lines: [
        appText("data_settings.normal_chat_accepts_attachment_e12c1f19a"),
        appText("data_settings.project_chat_supports_editing_1ee94ff34"),
        appText("data_settings.changes_recorded_1c26d064d"),
      ]) { EmptyView() }
      card(appText("data_settings.local_storage_1c9ade48f"), height: 138, lines: [
        appText("data_settings.chats_items_indexes_eb79ecc22"),
        appText("data_settings.model_api_key_saves_0f3be27c1"),
      ]) {
        action(appText("catalog.show_finder_1280364b7"), id: "data.reveal", hint: appText("data_settings.local_data_directories_50f33cc82")) {
          NSWorkspace.shared.activateFileViewerSelecting([store.directory])
        }
      }
      card(appText("data_settings.data_management_9bb882c62"), height: 186, lines: [
        appText("data_settings.chat_body_exported_bbea530a1"),
        appText("data_settings.after_clearing_search_index_c411d50d0"),
      ]) {
        VStack(spacing: 10) {
          action(appText("data_settings.rebuild_search_index_a71015b71"), id: "data.rebuildIndex", hint: appText("data_settings.searching_missing_historical_273e2e71b")) {
            store.confirmIndexRebuild()
          }
          action(appText("data_settings.view_archive_6afa666f0"), id: "data.archive", hint: appText("data_settings.close_settings_go_309dddcf7"), action: showArchive)
          action(appText("data_settings.restart_chat_json_be64ce3e8"), id: "data.transcript.import",
                 hint: appText("data_settings.select_chat_body_backup_9a11d68d7"), action: chooseTranscript)
            .disabled(readingTranscript || !store.canRestoreTranscript)
        }
      }
      if !store.indexWarning.isEmpty { Text(store.indexWarning).foregroundStyle(.orange) }
      VStack(alignment: .leading, spacing: 12) {
        HStack {
          Button(appText("data_settings.remove_all_local_chats_3062c8282"), role: .destructive) {
            let snapshot = store.chats
            reviewingDeletion = true
            store.reviewChatDeletions(snapshot) { eligible in
              reviewingDeletion = false
              deletion = DeletionReview(epoch: store.identityEpoch, chats: eligible, total: snapshot.count,
                identity: store.currentIdentity?.name ?? appText("skills.identity_febfae60a"))
            }
          }.buttonStyle(.plain).foregroundStyle(.red)
            .disabled(reviewingDeletion || !store.chatCatalogLoaded || store.chats.isEmpty || store.deletingChats)
            .help(appText("data_settings.check_first_number_db9a4e254"))
            .accessibilityHint(appText("data_settings.opens_second_confirmation_wind_5076c953e"))
            .accessibilityIdentifier("data.deleteAll")
          Spacer()
          if reviewingDeletion { ProgressView(appText("data_settings.checking_chats_2efffb372")).controlSize(.small) }
          Button(appText("data_settings.data_maintenance_bf0213178")) { maintenance = true }.buttonStyle(.link)
            .help(appText("data_settings.views_history_fae36bf8b"))
            .accessibilityHint(appText("data_settings.view_copy_document_d7349e4ae"))
            .accessibilityIdentifier("data.maintenance")
        }
        Text(appText("data_settings.reconfirmation_required_only_c_a92f3489e"))
          .font(.callout).foregroundStyle(.secondary)
        if !feedback.isEmpty { Text(feedback).font(.callout).textSelection(.enabled) }
      }.padding(.top, 14)
    }.padding(.top, 8)
    .sheet(isPresented: $maintenance) {
      VStack(alignment: .leading) {
        HStack { Text(appText("data_settings.data_maintenance_89327228f")).font(.title2.bold()); Spacer(); Button(appText("common.done")) { maintenance = false } }
        DataMaintenanceView()
      }.padding(24).frame(width: 660, height: 560).settingsSheetSurface(store)
    }
    .sheet(item: $deletion) { plan in
      VStack(alignment: .leading, spacing: 16) {
        Text(appText("data_settings.delete_all_local_chats_f946fdea8")).font(.title2.bold())
        Text(appText("data_settings.chats_including_archived_chats_9848619f5", "\(plan.identity)", "\(plan.total)", "\(plan.chats.count)"))
        Text(appText("data_settings.original_chat_draft_902d94168"))
        HStack {
          Button(appText("common.cancel")) { deletion = nil }.keyboardShortcut(.cancelAction)
          Spacer()
          Button(appText("data_settings.confirm_delete_chats_1e71b3b65", "\(plan.chats.count)"), role: .destructive) {
            deletion = nil
            guard store.identityEpoch == plan.epoch else { return }
            store.deleteReviewedChats(plan.chats) { count in
              feedback = appText("data_settings.cleared_chats_dfd3579a3", "\(count)")
              if count < plan.total { feedback += appText("data_settings.further_cleared_f65b8e592", "\(plan.total-count)") }
            }
          }.disabled(plan.chats.isEmpty || store.identityEpoch != plan.epoch || store.workspaceTransitioning)
            .accessibilityIdentifier("data.confirmDelete")
        }
      }.padding(24).frame(width: 480)
    }
    .sheet(item: $transcript) { review in
      VStack(alignment: .leading, spacing: 16) {
        Text(appText("data_settings.confirm_recovery_chat_body_604ff9a06")).font(.title2.bold())
        Text(appText("data_settings.new_regular_chat_2d2de3840", "\(review.identity.name)", "\(review.summary.messages)"))
        Text(verbatim: review.summary.title).font(.headline).lineLimit(3)
        Text(appText("data_settings.only_user_assistant_04205f7d2"))
          .foregroundStyle(.secondary)
        HStack {
          Button(appText("common.cancel")) { transcript = nil }.keyboardShortcut(.cancelAction)
          Spacer()
          Button(appText("data_settings.restart_chat_d3d3a9c8e")) {
            transcript = nil
            store.restoreTranscript(review) { feedback = $0 }
          }.accessibilityIdentifier("data.transcript.confirm")
            .disabled(!store.canRestoreTranscript || review.epoch != store.identityEpoch)
        }
      }.padding(24).frame(width: 480)
    }
    .onChange(of: store.identityEpoch) { _, _ in
      deletion = nil
      reviewingDeletion = false
      maintenance = false
      transcript = nil
      readingTranscript = false
      feedback = ""
    }
  }

  private func chooseTranscript() {
    guard store.canRestoreTranscript, let identity = store.currentIdentity else { return }
    let epoch = store.identityEpoch
    let panel = NSOpenPanel()
    panel.title = appText("data_settings.restore_chat_body_json_918856f4c")
    panel.prompt = appText("data_settings.preview_13d61fea9")
    panel.allowedContentTypes = [.json]
    guard panel.runModal() == .OK, let url = panel.url, store.identityEpoch == epoch else { return }
    readingTranscript = true
    feedback = ""
    store.queue.async {
      let review = TranscriptImportReview.read(url, identity: identity, epoch: epoch)
      DispatchQueue.main.async {
        guard store.identityEpoch == epoch else { return }
        readingTranscript = false
        if let review { transcript = review }
        else { feedback = appText("data_settings.select_utf_json_c2e679dd2") }
      }
    }
  }

  private func showArchive() {
    store.route = "archive"
    dismiss()
    if let window = NSApp.windows.first(where: { $0.identifier?.rawValue.contains("workspace") == true }) {
      window.makeKeyAndOrderFront(nil)
    } else { openWindow(id: "workspace") }
  }

  private func action(_ title: String, id: String, hint: String, action: @escaping () -> Void) -> some View {
    Button(action: action) { Text(title).frame(minWidth: 144, maxWidth: .infinity) }
      .controlSize(.large).help(hint).accessibilityHint(hint).accessibilityIdentifier(id)
  }

  private func card<Actions: View>(_ title: String, height: CGFloat, lines: [String],
    @ViewBuilder actions: () -> Actions) -> some View {
    HStack(spacing: 18) {
      VStack(alignment: .leading, spacing: 7) {
        Text(title).font(.title3.weight(.semibold)).padding(.bottom, 4)
        ForEach(lines, id: \.self) { Text($0).font(.body).foregroundStyle(.secondary) }
      }.frame(maxWidth: .infinity, alignment: .leading)
      // 让同一组按钮按最长译文等宽排列，说明文字在剩余空间内换行。
      actions().fixedSize(horizontal: true, vertical: false)
    }.padding(.horizontal, 22).padding(.vertical, 16).frame(minHeight: height, alignment: .topLeading)
      .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12))
      .overlay { RoundedRectangle(cornerRadius: 12).strokeBorder(.separator.opacity(0.55)) }
  }
}

private struct TranscriptImportReview: Identifiable, Sendable {
  struct Summary: Decodable, Sendable { let title: String; let messages: Int }

  let id = UUID()
  let identity: DesktopIdentity
  let epoch: Int64
  let summary: Summary
  let archive: String

  static func read(_ url: URL, identity: DesktopIdentity, epoch: Int64) -> Self? {
    let access = url.startAccessingSecurityScopedResource()
    defer { if access { url.stopAccessingSecurityScopedResource() } }
    let fd = open(url.path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
    guard fd >= 0 else { return nil }
    let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
    var info = stat()
    let limit = 8 * 1024 * 1024
    guard fstat(fd, &info) == 0, info.st_mode & S_IFMT == S_IFREG, info.st_size <= limit,
      let data = try? handle.read(upToCount: limit + 1), data.count <= limit,
      !data.contains(0), let archive = String(data: data, encoding: .utf8),
      let raw = dc_transcript_preview(archive)
    else { return nil }
    defer { dc_free(raw) }
    guard let summary = try? JSONDecoder().decode(Summary.self, from: Data(String(cString: raw).utf8))
    else { return nil }
    return Self(identity: identity, epoch: epoch, summary: summary, archive: archive)
  }
}

private struct DataMaintenanceView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var status: FileHistoryStatus?
  @State private var pending: [PendingFileStage] = []
  @State private var working = false
  @State private var error = ""
  @State private var migration: WorkspaceMigration?
  @State private var requestID = UUID()
  var body: some View {
    Form {
      Section(appText("data_settings.project_file_history_bb6d80476")) {
        if let status {
          LabeledContent(appText("data_settings.file_operations_records_ce735e02d"), value: appText("data_settings.text_376dc4cad", "\(status.operations)"))
          LabeledContent(
            appText("data_settings.let_get_back_5a225dbb2"),
            value: ByteCountFormatter.string(fromByteCount: status.blobBytes, countStyle: .file))
          Text(appText("data_settings.full_front_back_snapshots_383bfa365")).font(.caption)
            .foregroundStyle(.secondary)
        }
      }
      Section(appText("data_settings.temporary_file_cleanup_f8281de2d")) {
        LabeledContent(appText("data_settings.pending_reconciliation_cleanup_f83386804"), value: status.map { appText("extensions.items_8af892e81", "\($0.pendingStages)") } ?? appText("data_settings.read_yet_c4cf69f35"))
        Button(appText("data_settings.retry_temporary_file_cleanup_15880f643")) { cleanup() }.disabled(working || store.busy)
          .help(appText("data_settings.only_files_b74b3fc5c"))
          .accessibilityHint(appText("data_settings.only_reconciled_application_su_75490d3f7"))
          .accessibilityIdentifier("data.cleanupStages")
        if working { ProgressView().controlSize(.small) }
        if (status?.pendingStages ?? 0) > 0 {
          Text(appText("data_settings.original_directory_540c35bfc")).font(.caption).foregroundStyle(
            .secondary)
          ForEach(pending) { item in
            VStack(alignment: .leading, spacing: 5) {
              Text(item.path).font(.callout)
              Text(item.root).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
            }
          }
          if (status?.pendingStages ?? 0) > 100 {
            Text(appText("data_settings.show_here_first_items_1d6e1b82b")).font(.caption).foregroundStyle(.secondary)
          }
        }
      }
      Section(appText("data_settings.authorization_local_data_64491f7a1")) {
        Button(appText("data_settings.check_records_fafdfd54c")) { store.settingsSection = "授权记录" }
        Button(appText("data_settings.manage_chat_search_index_2ad735c92")) { store.settingsSection = "聊天检索" }
        Button(appText("data_settings.manage_running_track_caches_87411e738")) { store.settingsSection = "运行轨迹" }
        Button(appText("data_settings.open_system_settings_2235adea8")) {
          if let url = NSWorkspace.shared.urlForApplication(
            withBundleIdentifier: "com.apple.systempreferences")
          {
            NSWorkspace.shared.openApplication(at: url, configuration: .init())
          }
        }
        Text(appText("data_settings.system_device_privileges_manag_f0abc839a")).font(.caption).foregroundStyle(.secondary)
      }
      Section(appText("data_settings.data_format_rollback_967602976")) {
        Text(appText("data_settings.writing_data_2cb7cfc0e"))
          .font(.callout)
        if let migration {
          if migration.kind == "upgrade_backup" {
            LabeledContent(appText("data_settings.copy_data_before_upgrade_3d498584e"), value: ByteCountFormatter.string(fromByteCount: migration.backupBytes, countStyle: .file))
            Text(migration.backup).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
            if migration.backupExists {
              Button(appText("data_settings.show_copy_data_1d17edf7b")) {
                NSWorkspace.shared.activateFileViewerSelecting([store.directory.appendingPathComponent(migration.backup)])
              }.accessibilityIdentifier("data.upgradeBackup")
            } else {
              Text(appText("data_settings.copies_longer_ea4f9e6d8")).font(.caption).foregroundStyle(.orange)
            }
          } else {
            Text(migration.kind == "initial_format" ? appText("data_settings.identity_created_83f8d0467") : appText("data_settings.early_upgrade_records_found_96c5e6d65"))
              .font(.caption).foregroundStyle(.secondary)
          }
        }
        Text(appText("data_settings.copy_data_contains_7a0bb11b4")).font(.caption).foregroundStyle(.secondary)
      }
      if !error.isEmpty { Section { Text(error).foregroundStyle(.orange) } }
    }.formStyle(.grouped).scrollContentBackground(.hidden).onAppear { reload() }
  }
  private func reload() {
    // 清理会触发新一轮读取，旧回执不能把已清理的文件重新显示为待办。
    let request = UUID()
    let epoch = store.identityEpoch
    requestID = request
    pending = []
    store.readLocalView(["op": "chats.workspace.migration"], as: WorkspaceMigration.self) { r in
      guard requestID == request, store.identityEpoch == epoch else { return }
      if r.ok { migration = r.data } else { error = appText("data_settings.records_data_upgrades_8a0b538db") }
    }
    store.readLocalView(["op": "receipts.status"], as: FileHistoryStatus.self) { r in
      guard requestID == request, store.identityEpoch == epoch else { return }
      if r.ok { status = r.data } else { error = fileHistoryError(r.error) }
    }
    store.readLocalView(["op": "receipts.pending"], as: [PendingFileStage].self) { r in
      guard requestID == request, store.identityEpoch == epoch else { return }
      if r.ok { pending = r.data ?? [] } else { error = fileHistoryError(r.error) }
    }
  }
  private func cleanup() {
    guard !working, !store.busy else { return }
    let epoch = store.identityEpoch
    working = true
    store.workspaceRequest(["op": "receipts.cleanup"], as: FileHistoryStatus.self) { r in
      guard store.identityEpoch == epoch else { return }
      working = false
      if r.ok {
        status = r.data
        error = ""
        reload()
      } else {
        error = fileHistoryError(r.error)
      }
    }
  }
}

enum TranscriptFormat: CaseIterable {
  case markdown, json
  var label: String { self == .markdown ? "Markdown…" : "JSON…" }
  var suffix: String { self == .markdown ? "md" : "json" }

  static func markdownContents(title: String, messages: [Message]) -> Data {
    let sections = messages.filter { $0.role == "user" || $0.role == "assistant" }.map {
      "## " + ($0.role == "user" ? appText("common.user") : appText("common.assistant")) + "\n\n" + $0.content
    }
    return Data((["# " + title] + sections).joined(separator: "\n\n").appending("\n").utf8)
  }
}

extension WorkspaceStore {
  fileprivate var canRestoreTranscript: Bool {
    !busy && !terminating && canRequestIdentitySwitch && handle != nil
  }

  fileprivate func restoreTranscript(_ review: TranscriptImportReview, completion: @escaping (String) -> Void) {
    guard canRestoreTranscript, let handle, identityEpoch == review.epoch,
      currentIdentity?.id == review.identity.id
    else { completion(appText("data_settings.status_status_025eff76c")); return }

    let id = UUID().uuidString
    creatingChat = true
    queue.async {
      let saved = dc_transcript_restore(handle.raw, id, review.identity.id, review.archive) != 0
      DispatchQueue.main.async {
        guard self.identityEpoch == review.epoch else { return }
        self.creatingChat = false
        if saved { self.reload() }
        completion(saved ? appText("data_settings.chat_body_returned_0a3ded28a") : appText("data_settings.resume_failed_original_chat_re_75ef079e5"))
      }
    }
  }

  func exportTranscript(_ chat: Chat, format: TranscriptFormat) {
    guard !busy, !workspaceTransitioning, handle != nil else { return }
    let epoch = identityEpoch
    let panel = NSSavePanel()
    panel.title = appText("data_settings.export_chat_fa8b4d9b8")
    panel.message = appText("data_settings.saves_user_assistant_text_33d0c8d33")
    panel.allowedContentTypes = [format == .json ? .json : UTType(filenameExtension: "md") ?? .plainText]
    panel.nameFieldStringValue = chat.title.replacingOccurrences(of: "/", with: "-") + "." + format.suffix
    // 从嵌套菜单进入时，先让 AppKit 结束菜单跟踪，避免保存面板截留键盘和取消事件。
    panel.begin { response in
      guard response == .OK, let url = panel.url, self.identityEpoch == epoch,
            !self.workspaceTransitioning, !self.terminating else { return }
      self.writeTranscript(chat, format: format, to: url)
    }
  }

  private func writeTranscript(_ chat: Chat, format: TranscriptFormat, to url: URL) {
    guard let handle else { return }
    let epoch = identityEpoch
    queue.async {
      do {
        let contents: Data
        switch format {
        case .json:
          guard let raw = dc_transcript_export(handle.raw, chat.id) else {
            DispatchQueue.main.async {
              if self.identityEpoch == epoch { self.error = appText("data_settings.could_export_recoverable_json_6d77cc216") }
            }
            return
          }
          defer { dc_free(raw) }
          contents = Data(bytes: raw, count: strlen(raw))
        case .markdown:
          guard let rows = self.decode(dc_messages(handle.raw, chat.id), as: [Message].self)
          else { throw CocoaError(.fileReadCorruptFile) }
          contents = TranscriptFormat.markdownContents(title: chat.title, messages: rows)
        }
        try contents.write(to: url, options: .atomic)
      } catch {
        DispatchQueue.main.async { if self.identityEpoch == epoch { self.error = appText("data_settings.chat_export_failed_058fcb567") + error.localizedDescription } }
      }
    }
  }
}
