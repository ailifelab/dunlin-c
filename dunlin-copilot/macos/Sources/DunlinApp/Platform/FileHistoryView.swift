import AppKit
import SwiftUI

struct FileReceipt: Decodable, Identifiable {
  let cursor: Int64
  let id: String
  let run: String
  let call: String
  let proposal: Int64
  let grant: Int64
  let project: String
  let root: String
  let device: String
  let inode: String
  let path: String
  let operation: String
  let beforeHash: String
  let afterHash: String
  let existed: Bool
  let afterExists: Bool
  let parent: String
  let state: String
  let detail: String
  let revision: Int64
  let created: Int64
  let finished: Int64
  let before: String?
  let after: String?
  let currentState: String?
  let currentHash: String?
  let currentRoot: String?
  let canRestore: Bool?
  let unknownAcknowledgementRequired: Bool?
  let plan: String?
  let planLifetimeSeconds: Int?
  var status: String {
    switch state {
    case "applied": return afterExists ? appText("file_history.changes_submitted_ba4470bcb") : appText("file_history.remove_submitted_74655607b")
    case "prepared": return appText("file_history.results_settled_e54a0b25c")
    case "unknown": return appText("file_history.effect_outstanding_2e2496a06")
    case "failed": return appText("file_history.published_successfully_4c48db243")
    default: return state
    }
  }
  var color: Color { state == "applied" ? .green : state == "failed" ? .secondary : .orange }
}
struct FileReceiptPage: Decodable {
  let items: [FileReceipt]
  let more: Bool
  let nextCursor: Int64
}
enum FileReceiptOrigin {
  case chat, inspector, history, tools

  var backLabel: String {
    switch self {
    case .chat: appText("tool_records.back_chat_5b8ac6b1b")
    case .inspector: appText("file_history.return_file_change_400ee5183")
    case .history: appText("file_history.return_change_record_ae990209c")
    case .tools: appText("file_history.return_tool_record_d1e8f6580")
    }
  }
}
struct FileReceiptSelection: Identifiable {
  let id: String
  let chat: String
  var origin: FileReceiptOrigin = .chat
}
struct FileRestoreResult: Decodable {
  let status: String
  let result: String
  let operationId: String?
}
func fileHistoryError(_ value: String?) -> String {
  switch value {
  case "file_restore_conflict_or_active": return appText("file_history.document_changed_since_2b1145b9d")
  case "file_restore_conflict_or_failed": return appText("file_history.return_07b3472d0")
  case "file_restore_outcome_unknown": return appText("file_history.refunds_yet_settled_1d1fd51da")
  case "file_restore_plan_stale": return appText("file_history.re_approve_f6e87e1d4")
  case "file_history_snapshot_invalid": return appText("file_history.document_history_snapshots_396ef6ed6")
  case "file_unknown_acknowledgement_required": return appText("file_history.first_check_actual_ef220cb35")
  case "active_checkpoint": return appText("file_history.previous_round_7511d490d")
  case "file_history_storage_error": return appText("file_history.document_history_incomplete_9efc5f588")
  case "file_receipt_not_found", "chat_not_found": return appText("file_history.delete_folder_73dd58413")
  default: return value ?? appText("file_history.document_history_operation_com_735098756")
  }
}
extension WorkspaceStore {
  func reloadReceipts(older: Bool = false) {
    guard let chat = selected else {
      receiptRows = []
      receiptMore = false
      return
    }
    let token = UUID()
    receiptRequestID = token
    var body: [String: Any] = ["op": "receipts.list", "chat": chat]
    if older { body["before"] = receiptCursor }
    readLocalView(body, as: FileReceiptPage.self) { r in
      guard self.selected == chat, self.receiptRequestID == token else { return }
      if let page = r.data, r.ok {
        self.receiptRows = older ? self.receiptRows + page.items : page.items
        self.receiptMore = page.more
        self.receiptCursor = page.nextCursor
        self.receiptError = ""
      } else {
        self.receiptError = fileHistoryError(r.error)
      }
    }
  }
}
struct FileHistoryListView: View {
  @EnvironmentObject var store: WorkspaceStore
  let onClose: () -> Void
  @State private var chat = ""
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      HStack {
        Text(appText("file_history.document_change_records_7f11706f7")).font(.title2.weight(.semibold))
        Spacer()
        Button(appText("common.refresh")) { store.reloadReceipts() }
        Button(appText("tool_records.back_chat_5b8ac6b1b"), action: onClose).accessibilityIdentifier("fileHistory.back")
      }
      Text(appText("file_history.currently_chatted_controlled_f_545f1eee3")).font(.callout).foregroundStyle(
        .secondary)
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 10) {
          ForEach(store.receiptRows) { r in
            Button {
              store.selectedReceipt = FileReceiptSelection(id: r.id, chat: chat, origin: .history)
            } label: {
              HStack(spacing: 14) {
                Image(
                  systemName: r.operation == "restore_file"
                    ? "arrow.uturn.backward.circle" : "doc.text"
                ).font(.title2).foregroundStyle(r.color)
                VStack(alignment: .leading, spacing: 6) {
                  Text(r.path).fontWeight(.medium)
                  Text(
                    Date(timeIntervalSince1970: Double(r.created)),
                    format: .dateTime.month().day().hour().minute().second()
                  ).font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
                Text(r.status).font(.callout).foregroundStyle(r.color)
                Image(systemName: "chevron.right").font(.caption).foregroundStyle(.secondary)
              }.padding(16).background(
                Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 12))
            }.buttonStyle(.plain).accessibilityIdentifier("receipt.row.\(r.id)")
          }
          if store.receiptMore { Button(appText("grant.loading_earlier_records_5164b0352")) { store.reloadReceipts(older: true) } }
          if store.receiptRows.isEmpty {
            ContentUnavailableView(
              appText("file_history.yet_document_reconciling_346debdbc"), systemImage: "doc.text.magnifyingglass",
              description: Text(appText("file_history.subsequent_documents_written_p_12268631c")))
          }
        }
      }
      if !store.receiptError.isEmpty { Text(store.receiptError).foregroundStyle(.orange) }
    }.padding(26).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading).onAppear {
      chat = store.selected ?? ""
      store.reloadReceipts()
    }
    .onChange(of: store.identityEpoch) { _, _ in onClose() }.onChange(of: store.selected) {
      _, value in if value != chat { onClose() }
    }
  }
}
struct FileReceiptView: View {
  let selection: FileReceiptSelection
  let onBack: () -> Void
  @EnvironmentObject var store: WorkspaceStore
  @State private var receipt: FileReceipt?
  @State private var candidate: FileReceipt?
  @State private var acknowledge = false
  @State private var working = false
  @State private var error = ""
  @State private var notice = ""
  @State private var requestID = UUID()
  @State private var activeReceiptID: String?
  private var receiptID: String { activeReceiptID ?? selection.id }
  private var chatActive: Bool { store.chats.first { $0.id == selection.chat }?.active ?? true }
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      HStack {
        Label(receipt?.path ?? appText("file_history.document_changes_4d016b2f1"), systemImage: "doc.text").font(.title3.weight(.semibold))
        Spacer()
        if let receipt {
          Text(receipt.status).foregroundStyle(receipt.color)
          if let root = receipt.currentRoot, !root.isEmpty, receipt.currentState == "matches_after", receipt.afterExists {
            Button(appText("file_history.open_editor_60e38465e")) {
              let file = URL(fileURLWithPath: root).appendingPathComponent(receipt.path).standardizedFileURL
              guard file.resolvingSymlinksInPath().path == file.path,
                let editor = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.apple.TextEdit")
              else { error = appText("file_history.file_moved_no_text_editor_22329b028"); return }
              NSWorkspace.shared.open([file], withApplicationAt: editor, configuration: .init()) { _, failure in
                if let failure { DispatchQueue.main.async { error = failure.localizedDescription } }
              }
            }.accessibilityIdentifier("receipt.editor")
          }
        }
        if let receipt, candidate == nil {
          Button(receipt.operation == "restore_file" ? appText("file_history.restore_backtopurpose_1de00a256") : appText("file_history.revert_change_1722ded17")) { prepare() }
            .disabled(working || store.busy || chatActive || receipt.currentState != "matches_after"
              || (!(receipt.canRestore ?? false) && !acknowledge))
            .accessibilityIdentifier("receipt.restore.preview")
        }
      }
      if let receipt {
        Text(appText("file_history.recording_items_b6639f988") + receipt.root).font(.caption).foregroundStyle(.secondary).textSelection(
          .enabled)
        if let candidate {
          Label(appText("file_history.revert_preview_2dea91f9e"), systemImage: "arrow.uturn.backward.circle").font(.headline)
          Text(appText("file_history.reverts_only_contents_5817ce8d0", "\(candidate.planLifetimeSeconds ?? 300)"))
            .font(.callout).foregroundStyle(.secondary)
          if let currentRoot = candidate.currentRoot, !currentRoot.isEmpty {
            Text(
              appText("file_history.objectives_4d2d25a28") + URL(fileURLWithPath: currentRoot).appendingPathComponent(candidate.path).path
            ).font(.caption).textSelection(.enabled)
          }
          diff(
            before: candidate.afterExists ? candidate.after ?? "" : appText("file_history.file_does_22e8055b8"),
            after: candidate.existed ? candidate.before ?? "" : appText("file_history.new_document_09f0ebca2"),
            beforeTitle: appText("file_history.matchable_contents_8bb386c13"), afterTitle: appText("file_history.what_going_5ca7ff7c7"))
          HStack {
            Button(appText("file_history.return_difference_b2d0309da")) { self.candidate = nil }
            Spacer()
            if working { ProgressView().controlSize(.small) }
            Button(appText("file_history.confirm_retreat_ed0830570")) { restore(candidate) }.buttonStyle(.borderedProminent).disabled(
              working || store.busy || chatActive
            ).accessibilityIdentifier("receipt.restore.confirm")
          }
        } else {
          ReceiptLineDiff(receipt: receipt)
          if receipt.currentState != "matches_after" {
            HStack {
              Label(currentState(receipt.currentState), systemImage: "exclamationmark.triangle")
                .font(.callout).foregroundStyle(.orange)
              Spacer()
              Button(appText("file_history.reload_difference_fe990e749")) { reload() }.disabled(working).accessibilityIdentifier("receipt.reload")
            }.padding(14).background(Color.orange.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
          }
          if receipt.unknownAcknowledgementRequired == true {
            Toggle(appText("file_history.checked_actual_documents_a3543d45e"), isOn: $acknowledge).font(.callout)
          }
          if chatActive {
            Text(appText("file_history.original_round_9a4ed4878")).font(.caption).foregroundStyle(.orange)
          }
          HStack {
            Menu(appText("file_history.save_full_snapshot_bf0a38ddc")) {
              Button(appText("file_history.before_modifying_872fba77b")) { save(receipt.before ?? "", suffix: "before") }.disabled(
                !receipt.existed)
              Button(appText("file_history.modified_875e249b7")) { save(receipt.after ?? "", suffix: "after") }.disabled(
                !receipt.afterExists)
            }
            if receipt.currentState == "matches_after" {
              Button(appText("file_history.reload_difference_fe990e749")) { reload() }.disabled(working).accessibilityIdentifier("receipt.reload")
            }
            Spacer()
          }
          Text(appText("file_history.round_revision_c06e51f6e", "\(receipt.run.prefix(8))", "\(receipt.operation)", "\(receipt.revision)")).font(
            .caption.monospaced()
          ).foregroundStyle(.secondary)
        }
      } else if error.isEmpty {
        ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
      } else {
        ContentUnavailableView(
          appText("file_history.document_history_available_adc43b01a"), systemImage: "doc.badge.ellipsis", description: Text(appText("file_history.original_data_kept_728fcb042")))
      }
      if !notice.isEmpty { Text(notice).foregroundStyle(.green).font(.callout) }
      if !error.isEmpty {
        Text(error).foregroundStyle(.orange).font(.callout).textSelection(.enabled)
      }
      Button(action: onBack) {
        Label(selection.origin.backLabel, systemImage: "chevron.backward")
      }.buttonStyle(.borderless).disabled(working).accessibilityIdentifier("receipt.back")
    }.padding(26).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
      .background(Color(nsColor: .windowBackgroundColor))
      .onAppear { reload() }
      .onChange(of: store.identityEpoch) { _, _ in onBack() }
  }
  private func currentState(_ value: String?) -> String {
    switch value {
    case "conflict": return appText("file_history.document_had_undergone_61add24fc")
    case "project_unavailable": return appText("file_history.original_directory_f10ffb4fb")
    default: return appText("file_history.document_e77da30cf")
    }
  }
  private func diff(before: String, after: String, beforeTitle: String, afterTitle: String)
    -> some View
  {
    HStack(alignment: .top, spacing: 1) {
      column(beforeTitle, before, .red)
      column(afterTitle, after, .green)
    }.frame(maxHeight: .infinity)
  }
  private func column(_ title: String, _ text: String, _ color: Color) -> some View {
    VStack(alignment: .leading, spacing: 12) {
      Text(title).font(.headline)
      if text.utf8.count > 65536 {
        Text(appText("file_history.before_user_interface_displays_752beaf7e")).font(.caption).foregroundStyle(.secondary)
      }
      ScrollView([.horizontal, .vertical]) {
        Text(text.utf8.count > 65536 ? String(text.prefix(20_000)) : text).font(
          .system(size: 12, design: .monospaced)
        ).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .topLeading).padding(12)
      }
    }.padding(14).frame(maxWidth: .infinity, maxHeight: .infinity).background(
      color.opacity(0.035), in: RoundedRectangle(cornerRadius: 10))
  }
  private func reload(preserveError: Bool = false) {
    let token = UUID()
    requestID = token
    store.readLocalView(
      ["op": "receipts.detail", "chat": selection.chat, "id": receiptID], as: FileReceipt.self
    ) { r in
      guard requestID == token else { return }
      if let value = r.data, r.ok {
        receipt = value
        if !preserveError { error = "" }
      } else {
        let failure = fileHistoryError(r.error)
        if preserveError && !error.isEmpty && error != failure {
          error += "\n" + failure
        } else {
          error = failure
        }
      }
    }
  }
  private func prepare() {
    guard !working, !store.busy, !chatActive else { return }
    working = true
    notice = ""
    store.workspaceRequest(
      [
        "op": "receipts.preview", "chat": selection.chat, "id": receiptID,
        "acknowledgeUnknown": acknowledge,
      ], as: FileReceipt.self
    ) { r in
      working = false
      if r.ok {
        candidate = r.data
        error = ""
      } else {
        error = fileHistoryError(r.error)
        reload(preserveError: true)
      }
    }
  }
  private func restore(_ candidate: FileReceipt) {
    guard !working, !store.busy, !chatActive else { return }
    guard let plan = candidate.plan else { return }
    working = true
    error = ""
    store.workspaceRequest(
      ["op": "receipts.restore", "chat": selection.chat, "plan": plan, "confirmed": true],
      as: FileRestoreResult.self
    ) { r in
      working = false
      self.candidate = nil
      if let next = r.data?.operationId {
        activeReceiptID = next
        receipt = nil
        acknowledge = false
      }
      if r.ok { notice = appText("file_history.return_submitted_5b2b22a07") } else { error = fileHistoryError(r.error) }
      store.reloadReceipts()
      store.reload()
      reload(preserveError: !r.ok)
    }
  }
  private func save(_ text: String, suffix: String) {
    let panel = NSSavePanel()
    panel.nameFieldStringValue =
      URL(fileURLWithPath: receipt?.path ?? "snapshot.txt").lastPathComponent + "." + suffix
      + ".txt"
    guard panel.runModal() == .OK, let url = panel.url else { return }
    do { try Data(text.utf8).write(to: url, options: .atomic) } catch {
      self.error = error.localizedDescription
    }
  }
}

private struct ReceiptLineDiff: View {
  let receipt: FileReceipt
  private struct Line: Identifiable {
    let id: Int
    let number: Int
    let marker: String
    let text: String
  }
  @State private var lines: [Line] = []
  @State private var ready = false
  @State private var truncated = false

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      if ready {
        if truncated {
          Text(appText("file_history.big_document_previews_only_1a1b47cbd")).font(.caption)
        } else {
          Text("+\(lines.filter { $0.marker == "+" }.count)  −\(lines.filter { $0.marker == "−" }.count)")
            .font(.caption.monospaced()).accessibilityLabel(appText("file_history.change_number_lines_4d4915310"))
        }
        ScrollView([.horizontal, .vertical]) {
          LazyVStack(alignment: .leading, spacing: 0) {
            ForEach(lines) { line in
              HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text("\(line.number)").foregroundStyle(.secondary).frame(width: 42, alignment: .trailing)
                Text(line.marker).frame(width: 15)
                Text(line.text.isEmpty ? " " : line.text).textSelection(.enabled)
              }.font(.system(.body, design: .monospaced)).padding(.vertical, 3).padding(.trailing, 10)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(line.marker == "+" ? Color.green.opacity(0.12) : line.marker == "−" ? Color.red.opacity(0.12) : .clear)
            }
          }
        }
      } else { ProgressView(appText("file_history.comparing_files_84e9d703a")) }
    }.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
      .padding(12).background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 10))
      .task(id: receipt.beforeHash + ":" + receipt.afterHash) {
        ready = false
        let before = receipt.before ?? "", after = receipt.after ?? ""
        let result = await Task.detached(priority: .userInitiated) { Self.compare(before, after) }.value
        guard !Task.isCancelled else { return }
        (lines, truncated) = result
        ready = true
      }
  }

  private nonisolated static func compare(_ before: String, _ after: String) -> ([Line], Bool) {
    func split(_ text: String) -> [String] {
      text.isEmpty ? [] : text.components(separatedBy: "\n")
    }
    let old = split(before), new = split(after)
    let large = before.utf8.count + after.utf8.count > 131072 || old.count + new.count > 2000
    var rows: [Line] = []
    func add(_ index: Int, _ marker: String, _ text: String) {
      rows.append(Line(id: rows.count, number: index + 1, marker: marker, text: text))
    }
    if large {
      for (i,text) in old.prefix(100).enumerated() { add(i, appText("file_history.text_6044e9f09"), String(text.prefix(800))) }
      for (i,text) in new.prefix(100).enumerated() { add(i, appText("file_history.text_60be66d61"), String(text.prefix(800))) }
      return (rows, true)
    }
    var removed = Set<Int>(), added = Set<Int>()
    for change in new.difference(from: old) {
      switch change {
      case .remove(let offset, _, _): removed.insert(offset)
      case .insert(let offset, _, _): added.insert(offset)
      }
    }
    var i = 0, j = 0
    while i < old.count || j < new.count {
      if removed.contains(i) { add(i, "−", old[i]); i += 1 }
      else if added.contains(j) { add(j, "+", new[j]); j += 1 }
      else { add(j, " ", new[j]); i += 1; j += 1 }
    }
    return (rows, false)
  }
}
