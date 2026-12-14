import CDesktop
import CryptoKit
import Foundation

struct ChatFollowup: Decodable, Sendable {
  let id: String
  let text: String
}

struct QueuedMessage: Decodable, Identifiable {
  let id: String
  let receipt: String
  let preview: String
  let text: String?
  let version: String?
  let attachmentCount: Int
}

struct ChatFollowupQueue: Decodable {
  let count: Int
  let head: ChatFollowup?
  let items: [QueuedMessage]
}

struct FollowupAttachmentSnapshot: Equatable {
  let revision: String
  let ids: [String]
}

struct ChatFollowupTarget: Sendable {
  let chat: String
  let item: ChatFollowup
}

struct ChatFollowupSubmission {
  let id: String
  let text: String
  let draftRevision: UUID?
  let epoch: Int64
  let steerRun: String?
  let attachments: FollowupAttachmentSnapshot?
}

struct FutureChatPermission {
  let mode: String
  let epoch: Int64
  let revision = UUID()
}

extension WorkspaceStore {
  var selectedFollowupQueue: ChatFollowupQueue? {
    selected.flatMap { followupQueue(for: $0) }
  }

  var selectedFollowupsChecking: Bool {
    selected.map { followupChecks[$0] != nil } ?? false
  }

  func followupQueue(for chat: String) -> ChatFollowupQueue? {
    guard let cached = followupQueues[chat], cached.epoch == identityEpoch else { return nil }
    return cached.queue
  }

  func followupSubmission(for chat: String) -> ChatFollowupSubmission? {
    guard let submission = followupSubmissions[chat], submission.epoch == identityEpoch else { return nil }
    return submission
  }

  func futurePermission(for chat: String?) -> FutureChatPermission? {
    guard let chat, let choice = futureChatPermissions[chat], choice.epoch == identityEpoch else { return nil }
    return choice
  }

  func stageFuturePermission(_ mode: String, chat: String, epoch: Int64) {
    guard selected == chat, identityEpoch == epoch, pendingIdentitySwitch == nil, !terminating else { return }
    guard ["request", "agent", "full-access"].contains(mode) else { return }
    futureChatPermissions[chat] = FutureChatPermission(mode: mode, epoch: epoch)
    rememberDefaultPermission(mode)
  }

  func readFollowups(_ chat: String, completion: ((ChatFollowupQueue?) -> Void)? = nil) {
    followupRequest(["op": "chat.followups.list", "chat": chat]) { reply in
      if let queue = reply?.data, reply?.ok == true {
        self.followupQueues[chat] = (self.identityEpoch, queue)
        completion?(queue)
      } else {
        completion?(nil)
      }
    }
  }

  func enqueueFollowup(_ chat: String, steerRun: String? = nil) {
    let attachments = steerRun == nil ? attachmentQueueRevision.map {
      FollowupAttachmentSnapshot(revision: $0, ids: [pendingAttachment?.id].compactMap { $0 } + queuedAttachments.map(\.id))
    } : nil
    if needsFollowupAcknowledgment(chat) {
      resolveFollowupAcknowledgment(chat)
      return
    }
    let submission = ChatFollowupSubmission(id: UUID().uuidString.lowercased(), text: draft,
      draftRevision: draftRevisions[chat], epoch: identityEpoch, steerRun: steerRun, attachments: attachments)
    drafts[chat] = submission.text
    draftSave?.cancel()
    // The same serial queue orders this write with any earlier debounced draft.
    submitFollowup(submission, chat: chat)
  }

  func needsFollowupAcknowledgment(_ chat: String) -> Bool {
    followupRetrySubmissions[chat]?.epoch == identityEpoch
  }

  func resolveFollowupAcknowledgment(_ chat: String) {
    guard selected == chat, pendingIdentitySwitch == nil, !terminating,
          followupSubmission(for: chat) == nil,
          let submission = followupRetrySubmissions[chat], submission.epoch == identityEpoch else { return }
    submitFollowup(submission, chat: chat)
  }

  private func submitFollowup(_ submission: ChatFollowupSubmission, chat: String) {
    followupSubmissions[chat] = submission
    var request: [String: Any] = ["op": "chat.followups.enqueue", "chat": chat,
                                  "id": submission.id, "text": submission.text]
    if let steerRun = submission.steerRun { request["steerRun"] = steerRun }
    if let attachments = submission.attachments {
      request["attachmentRevision"] = attachments.revision
      request["attachmentIDs"] = attachments.ids
    }
    followupRequest(request) { reply in
      guard self.followupSubmission(for: chat)?.id == submission.id else { return }
      self.followupSubmissions.removeValue(forKey: chat)
      if let queue = reply?.data, reply?.ok == true {
        self.followupRetrySubmissions.removeValue(forKey: chat)
        self.followupQueues[chat] = (self.identityEpoch, queue)
        if self.selected == chat, submission.attachments?.ids.isEmpty == false {
          self.reloadPendingAttachment()
        }
        if self.draftRevisions[chat] == submission.draftRevision && self.drafts[chat] == submission.text {
          self.drafts[chat] = ""
          if self.selected == chat && self.draft == submission.text { self.draft = "" }
        }
      } else {
        let ambiguous = reply == nil || reply?.ok == true
        self.followupRetrySubmissions[chat] = ambiguous ? submission : nil
        if self.selected == chat {
          self.error = ambiguous ? "未收到排队回执。请核对上次排队。" : "后续消息未保存，草稿已保留。请重试。"
          if reply?.error == "attachment_selection_changed" { self.reloadPendingAttachment() }
          if !ambiguous || self.draftRevisions[chat] != submission.draftRevision {
            self.persistDraft(chat)
          }
        } else if let latest = self.drafts[chat],
                  !ambiguous || self.draftRevisions[chat] != submission.draftRevision {
          self.persistDraft(chat, text: latest)
        }
      }
    }
  }

  func isEditingFollowup(in chat: String) -> Bool {
    followupEdits[chat]?.epoch == identityEpoch
  }

  func editFollowup(_ item: QueuedMessage, chat: String, epoch: Int64, text: String,
                    completion: @escaping (String?) -> Void) {
    guard selected == chat, identityEpoch == epoch, !terminating, pendingIdentitySwitch == nil,
          !isEditingFollowup(in: chat), item.text != nil,
          let version = item.version, version.utf8.count == 64,
          !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
          text.utf8.count <= 65536, !text.utf8.contains(0) else {
      completion("无法编辑这条待发消息，请重新读取队列。编辑内容未丢弃。")
      return
    }
    let token = UUID()
    let digest = SHA256.hash(data: Data(text.utf8)).map { String(format: "%02x", $0) }.joined()
    followupEdits[chat] = (epoch, token)
    let finish: (String?) -> Void = { error in
      guard self.identityEpoch == epoch, self.followupEdits[chat]?.token == token else { return }
      self.followupEdits.removeValue(forKey: chat)
      completion(error)
    }
    followupRequest(["op": "chat.followups.edit", "chat": chat, "id": item.id,
                     "receipt": item.receipt, "version": version, "text": text]) { reply in
      guard self.followupEdits[chat]?.token == token else { return }
      if reply?.ok == true, let queue = reply?.data {
        self.followupQueues[chat] = (epoch, queue)
        finish(nil)
      } else if reply == nil || reply?.ok == true {
        // A lost acknowledgment is not permission to withdraw/re-enqueue.
        // Resolve against the exact pending row and target content digest.
        self.readFollowups(chat) { queue in
          if let current = queue?.items.first(where: { $0.id == item.id && $0.receipt == item.receipt }),
             current.version == digest, current.text == text {
            finish(nil)
          } else {
            finish("未能确认编辑回执，消息可能已送达或发生变化。请核对会话和队列；当前编辑内容已保留。")
          }
        }
      } else {
        self.readFollowups(chat)
        finish(reply?.error == "followup_changed"
          ? "这条消息已变化、已送达或已撤回，未覆盖原内容。请核对队列；当前编辑内容已保留。"
          : "编辑未保存，请重试。当前编辑内容已保留。")
      }
    }
  }

  func withdrawFollowup(_ item: QueuedMessage, chat: String) {
    guard selected == chat, !terminating, pendingIdentitySwitch == nil, !isEditingFollowup(in: chat) else { return }
    followupRequest(["op": "chat.followups.withdraw", "chat": chat, "id": item.id,
                     "receipt": item.receipt]) { reply in
      if let queue = reply?.data, reply?.ok == true {
        self.followupQueues[chat] = (self.identityEpoch, queue)
      } else {
        self.readFollowups(chat)
        if self.selected == chat { self.error = "消息已变化，请核对发送队列。" }
      }
    }
  }

  private func followupRequest(_ request: [String: Any],
                               completion: @escaping (WorkspaceReply<ChatFollowupQueue>?) -> Void) {
    guard let handle, let data = try? JSONSerialization.data(withJSONObject: request) else {
      completion(nil)
      return
    }
    let epoch = identityEpoch
    draftQueue.async {
      let raw = dc_chat_draft_request(handle.raw, String(decoding: data, as: UTF8.self))
      let reply = self.decode(raw, as: WorkspaceReply<ChatFollowupQueue>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === handle else { return }
        completion(reply)
      }
    }
  }
}
