import AppKit
import CDesktop
import SwiftUI

struct ChatAttachment: Codable, Identifiable, Equatable {
  let id: String
  let name: String
  let kind: String
  let sha256: String
  let format: String
  let mime: String
  let bytes: Int
  let width: Int
  let height: Int
  var canonicalHash: String?
  var sequence: Int?
  var detail: String {
    let size = ByteCountFormatter.string(fromByteCount: Int64(bytes), countStyle: .file)
    switch format {
    case "png": return "PNG · \(width) × \(height) · \(size)"
    case "file": return "二进制文件 · \(size)"
    default: return "UTF-8 文本 · \(size)"
    }
  }
}
struct AttachmentPayload: Decodable {
  let id: String
  let name: String
  let kind: String
  let sha256: String
  let format: String
  let mime: String
  let bytes: Int
  let width: Int
  let height: Int
  let dataURL: String?
  let text: String?
  var record: ChatAttachment {
    ChatAttachment(id: id, name: name, kind: kind, sha256: sha256, format: format,
      mime: mime, bytes: bytes, width: width, height: height)
  }
  var png: Data? {
    guard format == "png", let url = dataURL, url.hasPrefix("data:image/png;base64,") else { return nil }
    return Data(base64Encoded: String(url.dropFirst(22)))
  }
  var opaqueFile: Data? {
    let prefix = "data:application/octet-stream;base64,"
    guard format == "file", let url = dataURL, url.hasPrefix(prefix),
      (0...1_048_576).contains(bytes),
      let data = Data(base64Encoded: String(url.dropFirst(prefix.count))),
      data.count == bytes else { return nil }
    return data
  }
}
struct PendingAttachmentList: Decodable {
  let items: [ChatAttachment]
  let revision: String
  let singleID: String?
}
struct AttachmentSelection: Identifiable {
  let id = UUID()
  let chat: String
  let epoch: Int64
  let payload: AttachmentPayload
  let file: URL?
  let bytes: Data?
  let expectedID: String?
  let adding: Bool
}
extension WorkspaceStore {
  var attachmentInteraction: Bool {
    attachmentBusy || attachmentSelection != nil || screenshotCapture != nil
  }
  var canEditAttachment: Bool {
    !selectedChatBusy && !creatingChat && !switchingModel && !attachmentInteraction
      && !workspaceTransitioning && attachmentsLoaded && selected != nil && selectedChat?.active != true
  }
  var canOrganizeDraftAttachments: Bool {
    canEditAttachment || (livePlanCheckpoint != nil && !creatingChat && !switchingModel
      && !attachmentInteraction && !workspaceTransitioning && attachmentsLoaded)
  }
  func resetAttachments() {
    attachmentRequestID = UUID()
    fileDropGeneration = UUID()
    pendingAttachment = nil
    queuedAttachments = []
    attachmentQueueRevision = nil
    attachmentsLoaded = false
    attachmentSelection = nil
    attachmentBusy = false
    attachmentError = ""
    screenshotCapture?.cancel()
    screenshotCapture = nil
  }
  func reloadPendingAttachment(preservingError: String = "") {
    let request = UUID()
    attachmentRequestID = request
    guard let chat = selected else { attachmentsLoaded = false; return }
    attachmentsLoaded = false
    let epoch = identityEpoch
    readLocalView(["op":"attachments.pendingList", "chat":chat], as: PendingAttachmentList.self) { reply in
      guard self.identityEpoch == epoch, self.selected == chat,
        self.attachmentRequestID == request else { return }
      if let list = reply.data, reply.ok {
        self.pendingAttachment = list.items.first { $0.id == list.singleID }
        self.queuedAttachments = list.items.filter { $0.id != list.singleID }
        self.attachmentQueueRevision = list.revision
        self.attachmentError = preservingError
        self.attachmentsLoaded = true
      } else {
        self.attachmentsLoaded = false
        self.attachmentError = self.attachmentMessage(reply.error)
      }
    }
  }
  func addAttachmentFiles(_ files: [URL]) {
    guard canOrganizeDraftAttachments, let chat = selected, !files.isEmpty else { return }
    let draftRun = selectedChatBusy ? livePlanCheckpoint : nil
    let epoch = identityEpoch
    attachmentBusy = true
    attachmentError = ""
    var failures: [String] = []
    func add(_ index: Int) {
      guard self.identityEpoch == epoch, self.selected == chat else { return }
      guard index < files.count else {
        self.attachmentBusy = false
        self.reloadPendingAttachment(preservingError: failures.joined(separator: "\n"))
        return
      }
      let file = files[index]
      let access = file.startAccessingSecurityScopedResource()
      var request = ["op":"attachments.queueFile", "chat":chat, "path":file.path,
        "format":file.pathExtension.lowercased() == "png" ? "png" : "file"]
      if let draftRun { request["draftRun"] = draftRun }
      self.workspaceRequest(request, as: ChatAttachment.self) { reply in
          if access { file.stopAccessingSecurityScopedResource() }
          guard self.identityEpoch == epoch, self.selected == chat else { return }
          if !reply.ok { failures.append(file.lastPathComponent + "：" + self.attachmentMessage(reply.error)) }
          add(index + 1)
        }
    }
    add(0)
  }
  func receiveFileDrop(_ providers: [NSItemProvider], asPaths: Bool) -> Bool {
    guard let chat = selected, !creatingChat,
      asPaths || (route == "chat" && canOrganizeDraftAttachments) else { return false }
    let epoch = identityEpoch, generation = fileDropGeneration
    let run = chatStreamRunID
    let accepted = FileDropReader.read(providers) { result in
      guard self.identityEpoch == epoch, self.selected == chat,
        self.fileDropGeneration == generation else { return }
      if !asPaths {
        self.attachmentBusy = false
        guard self.chatStreamRunID == run else {
          self.attachmentError = "回合已变化，请重新拖入文件。"
          return
        }
      }
      switch result {
      case .success(let files):
        if asPaths {
          let separator = self.draft.isEmpty || self.draft.hasSuffix("\n") ? "" : "\n"
          self.editDraft(self.draft + separator + files.map(\.path).joined(separator: "\n"))
        } else { self.addAttachmentFiles(files) }
      case .failure(.limit): self.attachmentError = "一次最多拖入 64 个文件，请分批添加。"
      case .failure(.unreadable): self.attachmentError = "无法读取拖入的文件地址，请重新拖入；已有草稿和附件保留。"
      }
    }
    if accepted && !asPaths { attachmentBusy = true }
    return accepted
  }
  func removeAttachment(_ attachment: ChatAttachment) {
    guard canOrganizeDraftAttachments, let chat = selected else { return }
    if pendingAttachment?.id == attachment.id { removePendingAttachment(); return }
    let epoch = identityEpoch
    attachmentBusy = true
    var request = ["op":"attachments.removeQueued", "chat":chat, "id":attachment.id,
      "revision":attachmentQueueRevision ?? ""]
    if let run = livePlanCheckpoint { request["draftRun"] = run }
    workspaceRequest(request, as: JSONValue.self) { reply in
        guard self.identityEpoch == epoch, self.selected == chat else { return }
        self.attachmentBusy = false
        self.reloadPendingAttachment(preservingError: reply.ok ? "" : self.attachmentMessage(reply.error))
      }
  }
  func chooseAttachment() {
    guard canOrganizeDraftAttachments, let chat = selected else { return }
    let epoch = identityEpoch
    let run = chatStreamRunID
    let panel = NSOpenPanel()
    panel.canChooseFiles = true
    panel.canChooseDirectories = false
    panel.allowsMultipleSelection = true
    if let row = selectedChat, row.workspaceAvailable == true, !row.workspace.isEmpty {
      panel.directoryURL = URL(fileURLWithPath: row.workspace, isDirectory: true)
    }
    panel.message = "可多选文件，单个文件最多 1 MiB。二进制文件先发送基本信息，允许读取工具时模型可按需读取。"
    panel.prompt = "添加附件"
    guard panel.runModal() == .OK, identityEpoch == epoch, selected == chat, chatStreamRunID == run else { return }
    addAttachmentFiles(panel.urls)
  }
  func previewAttachmentFile(_ url: URL) {
    guard canEditAttachment, let chat = selected, let h = handle else { return }
    let format = url.pathExtension.lowercased() == "png" ? "png" : "file"
    let epoch = identityEpoch
    let expected = pendingAttachment?.id
    let request = UUID()
    attachmentRequestID = request
    attachmentBusy = true
    attachmentError = ""
    let body: [String: Any] = ["op": "attachments.previewFile", "chat": chat,
      "path": url.path, "format": format]
    guard let data = try? JSONSerialization.data(withJSONObject: body),
      let raw = String(data: data, encoding: .utf8) else { attachmentBusy = false; return }
    queue.async {
      let reply = self.decode(dc_workspace_request(h.raw, raw), as: WorkspaceReply<AttachmentPayload>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.selected == chat, self.attachmentRequestID == request else { return }
        self.attachmentBusy = false
        if let reply, reply.ok, let payload = reply.data {
          self.attachmentSelection = AttachmentSelection(chat: chat, epoch: epoch, payload: payload,
            file: url, bytes: nil, expectedID: expected, adding: true)
        } else { self.attachmentError = self.attachmentMessage(reply?.error) }
      }
    }
  }
  func pasteAttachment(_ data: Data) {
    guard canEditAttachment else { return }
    previewAttachmentBytes(data, name: "剪贴板图片.png", origin: "clipboard")
  }
  func previewAttachmentBytes(_ data: Data, name: String, origin: String) {
    guard canEditAttachment, let chat = selected, handle != nil else { return }
    let epoch = identityEpoch
    let expected = pendingAttachment?.id
    let request = UUID()
    attachmentRequestID = request
    attachmentBusy = true
    attachmentError = ""
    queue.async {
      let reply = data.withUnsafeBytes { buffer in
        self.decode(dc_attachment_preview(name, origin, 1, buffer.baseAddress, buffer.count),
          as: WorkspaceReply<AttachmentPayload>.self)
      }
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.selected == chat, self.attachmentRequestID == request else { return }
        self.attachmentBusy = false
        if let reply, reply.ok, let payload = reply.data {
          self.attachmentSelection = AttachmentSelection(chat: chat, epoch: epoch, payload: payload,
            file: nil, bytes: data, expectedID: expected, adding: true)
        } else { self.attachmentError = self.attachmentMessage(reply?.error) }
      }
    }
  }
  func addSelectedAttachment(_ selection: AttachmentSelection) {
    guard !selectedChatBusy, !attachmentBusy, attachmentSelection?.id == selection.id,
      selected == selection.chat, identityEpoch == selection.epoch, selection.adding,
      let h = handle else { return }
    attachmentBusy = true
    attachmentError = ""
    queue.async {
      let raw: UnsafeMutablePointer<CChar>?
      if let url = selection.file {
        var body: [String: Any] = ["op": "attachments.stageFile", "chat": selection.chat,
          "path": url.path, "format": selection.payload.format, "expectedSHA": selection.payload.sha256]
        if let expected = selection.expectedID { body["expectedID"] = expected }
        let source = String(data: (try? JSONSerialization.data(withJSONObject: body)) ?? Data(), encoding: .utf8) ?? "{}"
        raw = dc_workspace_request(h.raw, source)
      } else if let bytes = selection.bytes {
        raw = bytes.withUnsafeBytes { buffer in
          if let expected = selection.expectedID {
            return expected.withCString { dc_attachment_stage(h.raw, selection.chat, $0,
              selection.payload.name, selection.payload.kind, 1, buffer.baseAddress, buffer.count) }
          }
          return dc_attachment_stage(h.raw, selection.chat, nil, selection.payload.name,
            selection.payload.kind, 1, buffer.baseAddress, buffer.count)
        }
      } else { raw = nil }
      let result = self.decode(raw, as: WorkspaceReply<ChatAttachment>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == selection.epoch, self.selected == selection.chat,
          self.attachmentSelection?.id == selection.id else { return }
        self.attachmentBusy = false
        if let result, result.ok, result.data != nil {
          self.attachmentSelection = nil
          self.reloadPendingAttachment()
        } else { self.attachmentError = self.attachmentMessage(result?.error) }
      }
    }
  }
  func removePendingAttachment() {
    guard canEditAttachment, let chat = selected, let attachment = pendingAttachment else { return }
    let epoch = identityEpoch
    attachmentBusy = true
    let request = ["op": "attachments.remove", "chat": chat, "expectedID": attachment.id]
    workspaceRequest(request, as: NoData.self) { result in
      guard self.identityEpoch == epoch, self.selected == chat else { return }
      self.attachmentBusy = false
      self.reloadPendingAttachment(preservingError: result.ok ? "" : self.attachmentMessage(result.error))
    }
  }
  func viewAttachment(_ attachment: ChatAttachment, chat: String) {
    guard !attachmentBusy, attachmentSelection == nil, selected == chat else { return }
    attachmentBusy = true
    attachmentError = ""
    let epoch = identityEpoch
    readAttachment(attachment, chat: chat) { reply in
      guard self.identityEpoch == epoch, self.selected == chat else { return }
      self.attachmentBusy = false
      if reply.ok, let payload = reply.data {
        self.attachmentSelection = AttachmentSelection(chat: chat, epoch: epoch, payload: payload,
          file: nil, bytes: nil, expectedID: nil, adding: false)
      } else { self.attachmentError = self.attachmentMessage(reply.error) }
    }
  }
  func exportAttachment(_ selection: AttachmentSelection, to destination: URL) {
    guard !selection.adding, attachmentSelection?.id == selection.id,
      identityEpoch == selection.epoch, selected == selection.chat,
      destination.isFileURL, let data = selection.payload.opaqueFile else { return }
    do {
      try data.write(to: destination, options: .atomic)
      attachmentError = ""
    } catch {
      attachmentError = "无法保存原文件。请检查所选位置的写入权限。"
    }
  }
  func readAttachment(_ attachment: ChatAttachment, chat: String,
    completion: @escaping (WorkspaceReply<AttachmentPayload>) -> Void) {
    var body: [String: Any] = ["op": "attachments.read", "chat": chat]
    if let seq = attachment.sequence, let hash = attachment.canonicalHash {
      body["sequence"] = seq; body["canonicalHash"] = hash
      body["attachmentID"] = attachment.id
    } else if queuedAttachments.contains(where: { $0.id == attachment.id }) {
      body = ["op":"attachments.readQueued", "chat":chat, "id":attachment.id]
    } else { body["draftID"] = attachment.id }
    readLocalView(body, as: AttachmentPayload.self, completion: completion)
  }
  func captureScreenshot() {
    guard canEditAttachment else { return }
    let epoch = identityEpoch
    let chat = selected
    attachmentError = ""
    let capture = ScreenshotCapture { [weak self] result in
      guard let self, self.identityEpoch == epoch, self.selected == chat else { return }
      self.screenshotCapture = nil
      switch result {
      case .success(let data): self.previewAttachmentBytes(data, name: "截图.png", origin: "screenshot")
      case .failure(let error): self.attachmentError = error.localizedDescription
      case .none: break
      }
    }
    screenshotCapture = capture
    capture.start()
  }
  func attachmentMessage(_ error: String?) -> String {
    switch error {
    case "attachment_queue_limit": return "待发文件最多 64 个，请发送或移除部分附件后再添加。"
    case "attachment_size_or_quota_limit", "attachment_file_type_or_size_limit":
      return "单个文件最多 1 MiB，PNG 最长边 1024 像素。超过 64 KiB 的文本以原文件保存。"
    case "attachment_file_changed_since_preview", "attachment_file_changed_during_read":
      return "文件在预览后发生变化，请重新选择并检查。原待发附件保留。"
    case "attachment_selection_changed": return "待发附件已变化，请重新读取后操作。"
    case "attachment_active_checkpoint": return "请先恢复或结束当前回合，再修改待发附件。"
    case "attachment_source_changed", "attachment_manifest_invalid": return "附件来源已变化，无法显示；原始数据保留。"
    case "attachment_upgrade_backup_or_schema_failed": return "无法完成附件数据升级或保存升级前副本，原聊天保留。"
    case "attachment_invalid_format_or_name", "attachment_payload_invalid": return "无法验证附件格式、文件名或原始内容。"
    case "attachment_file_unreadable": return "无法读取所选文件，请检查位置与读取权限。"
    default: return "附件操作未完成：" + (error ?? "无法读取本地数据")
    }
  }
}
