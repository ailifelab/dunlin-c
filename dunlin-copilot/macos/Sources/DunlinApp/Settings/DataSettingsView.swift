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
  @State private var transcript: TranscriptImportReview?
  @State private var readingTranscript = false
  @State private var feedback = ""

  private struct DeletionReview: Identifiable {
    let id = UUID()
    let epoch: Int64
    let chats: [Chat]
    let identity: String
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 26) {
      card("文件访问", height: 151, lines: [
        "普通聊天：接收你主动添加的附件，二进制原件保存在本机。",
        "项目聊天：支持编辑文件与执行命令，授权范围可以独立调整。",
        "修改有差异记录，命令展示工作目录、参数、输出与退出码。",
      ]) { EmptyView() }
      card("本机存储", height: 138, lines: [
        "聊天、项目与索引保存在此 Mac，发送时内容交给所选模型服务。",
        "模型 API Key 保存在 macOS 钥匙串。导出日志前可预览内容。",
      ]) {
        action("在 Finder 中显示", id: "data.reveal") {
          NSWorkspace.shared.activateFileViewerSelecting([store.directory])
        }
      }
      card("数据管理", height: 186, lines: [
        "聊天正文可导出为 Markdown 或 JSON。JSON 可恢复为新的普通聊天。",
        "清除搜索索引后可从已提交历史重建，原始聊天保留。",
      ]) {
        VStack(spacing: 10) {
          action("重建搜索索引", id: "data.rebuildIndex") { store.confirmIndexRebuild() }
          action("查看归档", id: "data.archive", action: showArchive)
          action("从 JSON 恢复聊天…", id: "data.transcript.import", action: chooseTranscript)
            .disabled(readingTranscript || !store.canRestoreTranscript)
        }
      }
      if !store.indexWarning.isEmpty { Text(store.indexWarning).foregroundStyle(.orange) }
      VStack(alignment: .leading, spacing: 12) {
        HStack {
          Button("删除全部本机聊天…", role: .destructive) {
            deletion = DeletionReview(epoch: store.identityEpoch, chats: store.chats,
              identity: store.currentIdentity?.name ?? "当前身份")
          }.buttonStyle(.plain).foregroundStyle(.red)
            .disabled(!store.chatCatalogLoaded || store.chats.isEmpty || store.deletingChats)
            .accessibilityIdentifier("data.deleteAll")
          Spacer()
          Button("数据维护…") { maintenance = true }.buttonStyle(.link)
            .accessibilityIdentifier("data.maintenance")
        }
        Text("需要二次确认。仅清理当前身份的聊天，项目目录中的文件保留。")
          .font(.callout).foregroundStyle(.secondary)
        if !feedback.isEmpty { Text(feedback).font(.callout).textSelection(.enabled) }
      }.padding(.top, 14)
    }.padding(.top, 8)
    .sheet(isPresented: $maintenance) {
      VStack(alignment: .leading) {
        HStack { Text("数据维护").font(.title2.bold()); Spacer(); Button("完成") { maintenance = false } }
        DataMaintenanceView()
      }.padding(24).frame(width: 660, height: 560).settingsSheetSurface(store)
    }
    .sheet(item: $deletion) { plan in
      VStack(alignment: .leading, spacing: 16) {
        Text("删除全部本机聊天？").font(.title2.bold())
        Text("将从「\(plan.identity)」清理已列出的 \(plan.chats.count) 个聊天，包括已归档的聊天。")
        Text("聊天原文、草稿及其派生记录将被清理。项目文件保留。仍在运行的聊天会保留并列入结果。")
        HStack {
          Button("取消") { deletion = nil }.keyboardShortcut(.cancelAction)
          Spacer()
          Button("确认删除 \(plan.chats.count) 个聊天", role: .destructive) {
            deletion = nil
            guard store.identityEpoch == plan.epoch else { return }
            store.deleteReviewedChats(plan.chats) { count in
              feedback = "已清理 \(count) 个聊天。"
              if count < plan.chats.count { feedback += "另有 \(plan.chats.count-count) 个未清理，请核对任务或存储状态后重试。" }
            }
          }.accessibilityIdentifier("data.confirmDelete")
        }
      }.padding(24).frame(width: 480)
    }
    .sheet(item: $transcript) { review in
      VStack(alignment: .leading, spacing: 16) {
        Text("确认恢复聊天正文").font(.title2.bold())
        Text("将在「\(review.identity.name)」中创建新的普通聊天，共 \(review.summary.messages) 段正文。")
        Text(verbatim: review.summary.title).font(.headline).lineLimit(3)
        Text("只恢复用户和助手文本。附件、项目关联、工具记录及授权不会导入。")
          .foregroundStyle(.secondary)
        HStack {
          Button("取消") { transcript = nil }.keyboardShortcut(.cancelAction)
          Spacer()
          Button("恢复聊天") {
            transcript = nil
            store.restoreTranscript(review) { feedback = $0 }
          }.accessibilityIdentifier("data.transcript.confirm")
            .disabled(!store.canRestoreTranscript || review.epoch != store.identityEpoch)
        }
      }.padding(24).frame(width: 480)
    }
    .onChange(of: store.identityEpoch) { _, _ in
      transcript = nil
      readingTranscript = false
      feedback = ""
    }
  }

  private func chooseTranscript() {
    guard store.canRestoreTranscript, let identity = store.currentIdentity else { return }
    let epoch = store.identityEpoch
    let panel = NSOpenPanel()
    panel.title = "从 JSON 恢复聊天正文"
    panel.prompt = "预览"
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
        else { feedback = "请选择格式有效、大小不超过 8 MiB 的 UTF-8 JSON 聊天正文备份。" }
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

  private func action(_ title: String, id: String, action: @escaping () -> Void) -> some View {
    Button(action: action) { Text(title).frame(width: 144) }
      .controlSize(.large).accessibilityIdentifier(id)
  }

  private func card<Actions: View>(_ title: String, height: CGFloat, lines: [String],
    @ViewBuilder actions: () -> Actions) -> some View {
    HStack(spacing: 18) {
      VStack(alignment: .leading, spacing: 7) {
        Text(title).font(.title3.weight(.semibold)).padding(.bottom, 4)
        ForEach(lines, id: \.self) { Text($0).font(.body).foregroundStyle(.secondary) }
      }.frame(maxWidth: .infinity, alignment: .leading)
      actions()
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
  var body: some View {
    Form {
      Section("项目文件历史") {
        if let status {
          LabeledContent("文件操作记录", value: "\(status.operations) 条")
          LabeledContent(
            "去重后的快照文本",
            value: ByteCountFormatter.string(fromByteCount: status.blobBytes, countStyle: .file))
          Text("完整前后快照用于查看与回退；数据库页面和日志占用另计。删除聊天会清理它的历史，已执行的文件修改和命令效果保留。").font(.caption)
            .foregroundStyle(.secondary)
        }
      }
      Section("临时文件清理") {
        LabeledContent("待核对与清理", value: "\(status?.pendingStages ?? 0) 项")
        Button("重试临时文件清理") { cleanup() }.disabled(working || store.busy).accessibilityIdentifier(
          "data.cleanupStages")
        if working { ProgressView().controlSize(.small) }
        if (status?.pendingStages ?? 0) > 0 {
          Text("原目录不可用、文件不匹配或仍被使用时，会保留待办及验证所需快照。清理仅处理已验证属于应用的暂存文件。").font(.caption).foregroundStyle(
            .secondary)
          ForEach(pending) { item in
            VStack(alignment: .leading, spacing: 5) {
              Text(item.path).font(.callout)
              Text(item.root).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
            }
          }
          if (status?.pendingStages ?? 0) > 100 {
            Text("这里展示前 100 项，清理按批次继续。").font(.caption).foregroundStyle(.secondary)
          }
        }
      }
      Section("授权与本地数据") {
        Button("查看对话授权记录") { store.settingsSection = "授权记录" }
        Button("管理聊天检索索引") { store.settingsSection = "聊天检索" }
        Button("管理运行轨迹缓存") { store.settingsSection = "运行轨迹" }
        Button("打开系统设置…") {
          if let url = NSWorkspace.shared.urlForApplication(
            withBundleIdentifier: "com.apple.systempreferences")
          {
            NSWorkspace.shared.openApplication(at: url, configuration: .init())
          }
        }
        Text("系统设备权限在系统设置中管理。模型密钥在系统钥匙串保存，可从对应模型配置中管理。").font(.caption).foregroundStyle(.secondary)
      }
      Section("数据格式与回滚") {
        Text("旧客户端写入此数据会被阻止。回滚时请保留当前数据，并在另一个数据目录中使用升级前副本。")
          .font(.callout)
        if let migration {
          if migration.kind == "upgrade_backup" {
            LabeledContent("升级前数据副本", value: ByteCountFormatter.string(fromByteCount: migration.backupBytes, countStyle: .file))
            Text(migration.backup).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
            if migration.backupExists {
              Button("在访达中显示数据副本") {
                NSWorkspace.shared.activateFileViewerSelecting([store.directory.appendingPathComponent(migration.backup)])
              }.accessibilityIdentifier("data.upgradeBackup")
            } else {
              Text("副本已不在原位置，请核对已另存的数据。").font(.caption).foregroundStyle(.orange)
            }
          } else {
            Text(migration.kind == "initial_format" ? "此身份从当前格式创建，没有升级前副本。" : "未找到早期升级记录；当前数据保留。")
              .font(.caption).foregroundStyle(.secondary)
          }
        }
        Text("数据副本包含聊天和配置引用；恢复副本不会撤销文件修改或已执行命令。").font(.caption).foregroundStyle(.secondary)
      }
      if !error.isEmpty { Section { Text(error).foregroundStyle(.orange) } }
    }.formStyle(.grouped).scrollContentBackground(.hidden).onAppear { reload() }
  }
  private func reload() {
    store.readLocalView(["op": "chats.workspace.migration"], as: WorkspaceMigration.self) { r in
      if r.ok { migration = r.data } else { error = "数据升级记录暂不可读。" }
    }
    store.readLocalView(["op": "receipts.status"], as: FileHistoryStatus.self) { r in
      if r.ok { status = r.data } else { error = fileHistoryError(r.error) }
    }
    store.readLocalView(["op": "receipts.pending"], as: [PendingFileStage].self) { r in
      if r.ok { pending = r.data ?? [] }
    }
  }
  private func cleanup() {
    working = true
    store.workspaceRequest(["op": "receipts.cleanup"], as: FileHistoryStatus.self) { r in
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
      "## " + ($0.role == "user" ? "用户" : "助手") + "\n\n" + $0.content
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
    else { completion("身份或任务状态已变化，请重新预览。"); return }

    let id = UUID().uuidString
    creatingChat = true
    queue.async {
      let saved = dc_transcript_restore(handle.raw, id, review.identity.id, review.archive) != 0
      DispatchQueue.main.async {
        guard self.identityEpoch == review.epoch else { return }
        self.creatingChat = false
        if saved { self.reload() }
        completion(saved ? "聊天正文已恢复到新的普通聊天。" : "恢复失败，原有聊天保留。")
      }
    }
  }

  func exportTranscript(_ chat: Chat, format: TranscriptFormat) {
    guard !busy, !workspaceTransitioning, let handle else { return }
    let epoch = identityEpoch
    let panel = NSSavePanel()
    panel.title = "导出聊天"
    panel.message = "保存聊天中的用户和助手文本。请在分享前检查正文。"
    panel.allowedContentTypes = [format == .json ? .json : UTType(filenameExtension: "md") ?? .plainText]
    panel.nameFieldStringValue = chat.title.replacingOccurrences(of: "/", with: "-") + "." + format.suffix
    guard panel.runModal() == .OK, let url = panel.url, identityEpoch == epoch else { return }
    queue.async {
      do {
        let contents: Data
        switch format {
        case .json:
          guard let raw = dc_transcript_export(handle.raw, chat.id) else {
            DispatchQueue.main.async {
              if self.identityEpoch == epoch { self.error = "无法导出可恢复的 JSON：聊天不可读或超出正文备份限制。" }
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
        DispatchQueue.main.async { if self.identityEpoch == epoch { self.error = "聊天导出失败：" + error.localizedDescription } }
      }
    }
  }
}
