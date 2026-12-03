import CDesktop
import Foundation

struct ChatFollowup: Decodable, Sendable {
  let id: String
  let text: String
}

struct ChatFollowupQueue: Decodable {
  let count: Int
  let head: ChatFollowup?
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
    futureChatPermissions[chat] = FutureChatPermission(mode: mode, epoch: epoch)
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
    let previous = followupRetrySubmissions[chat]
    let submission = previous.flatMap {
      $0.epoch == identityEpoch && $0.text == draft && $0.draftRevision == draftRevisions[chat] &&
        $0.steerRun == steerRun ? $0 : nil
    } ?? ChatFollowupSubmission(id: UUID().uuidString.lowercased(), text: draft,
      draftRevision: draftRevisions[chat], epoch: identityEpoch, steerRun: steerRun)
    drafts[chat] = submission.text
    followupSubmissions[chat] = submission
    draftSave?.cancel()
    // The same serial queue orders this write with any earlier debounced draft.
    var request = ["op": "chat.followups.enqueue", "chat": chat,
                   "id": submission.id, "text": submission.text]
    if let steerRun { request["steerRun"] = steerRun }
    followupRequest(request) { reply in
      guard self.followupSubmission(for: chat)?.id == submission.id else { return }
      self.followupSubmissions.removeValue(forKey: chat)
      if let queue = reply?.data, reply?.ok == true {
        self.followupRetrySubmissions.removeValue(forKey: chat)
        self.followupQueues[chat] = (self.identityEpoch, queue)
        if self.draftRevisions[chat] == submission.draftRevision && self.drafts[chat] == submission.text {
          self.drafts[chat] = ""
          if self.selected == chat && self.draft == submission.text { self.draft = "" }
        }
      } else {
        self.followupRetrySubmissions[chat] = submission
        if self.selected == chat {
          self.error = "后续消息未保存，草稿已保留。请重试。"
          self.persistDraft(chat)
        } else if let latest = self.drafts[chat] {
          self.persistDraft(chat, text: latest)
        }
      }
    }
  }

  private func followupRequest(_ request: [String: String],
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
