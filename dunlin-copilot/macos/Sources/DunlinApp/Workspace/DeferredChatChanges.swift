import SwiftUI

struct DeferredChatChanges {
  struct Model {
    let id: String
    let effort: String?
  }
  enum PlanWrite {
    case save(UUID, Int64, String)
    case submit(Int64)
    case submitAfterSave(UUID)
  }
  let epoch: Int64
  var model: Model?
  var plans: [PlanWrite] = []
  var schedules: [[String: Any]] = []
  var applying = false
  var reviewID: String?

  var isEmpty: Bool { model == nil && schedules.isEmpty && plans.isEmpty }
}

extension WorkspaceStore {
  func pendingChatChanges(for chat: String) -> DeferredChatChanges? {
    guard let changes = deferredChatChanges[chat], changes.epoch == identityEpoch,
          !changes.isEmpty else { return nil }
    return changes
  }

  var selectedChatChanges: DeferredChatChanges? {
    selected.flatMap { pendingChatChanges(for: $0) }
  }

  func deferChatModel(_ model: ModelProfile, effort: String) {
    guard let chat = selected, isChatRunning(chat), model.isChatVisible,
          model.availableEfforts.contains(effort), pendingIdentitySwitch == nil, !terminating else { return }
    var changes = pendingChatChanges(for: chat) ?? DeferredChatChanges(epoch: identityEpoch)
    let control = model.selectedThinkingControl == effort ? nil : effort
    changes.model = selectedChat?.model == model.id && control == nil ? nil : .init(id: model.id, effort: control)
    deferredChatChanges[chat] = changes.isEmpty ? nil : changes
  }

  func deferChatSchedule(_ request: [String: Any], chat: String, epoch: Int64) -> Bool {
    guard selected == chat, identityEpoch == epoch, isChatRunning(chat),
          request["chat"] as? String == chat, let op = request["op"] as? String,
          ["schedule.create", "schedule.update", "schedule.delete"].contains(op),
          pendingIdentitySwitch == nil, !terminating else { return false }
    var changes = pendingChatChanges(for: chat) ?? DeferredChatChanges(epoch: epoch)
    guard changes.schedules.count < 64 else { return false }
    changes.schedules.append(request)
    deferredChatChanges[chat] = changes
    return true
  }

  func deferPlanDraftSave(chat: String, revision: Int64, text: String) -> Bool {
    guard selected == chat, isChatRunning(chat), pendingIdentitySwitch == nil, !terminating,
          !text.utf8.contains(0), text.utf8.count <= 16_384 else { return false }
    var changes = pendingChatChanges(for: chat) ?? DeferredChatChanges(epoch: identityEpoch)
    guard changes.plans.isEmpty else { return false }
    changes.plans = [.save(UUID(), revision, text)]
    deferredChatChanges[chat] = changes
    return true
  }

  func canDeferPlanDraftSubmit(chat: String, revision: Int64, text: String, dirty: Bool) -> Bool {
    guard selected == chat, isChatRunning(chat), pendingIdentitySwitch == nil, !terminating else { return false }
    let plans = pendingChatChanges(for: chat)?.plans ?? []
    if plans.isEmpty { return !dirty && revision > 0 }
    if plans.count == 1, case .save(_, let base, let queuedText) = plans[0] {
      return base == revision && queuedText == text
    }
    return false
  }

  func deferPlanDraftSubmit(chat: String, revision: Int64, text: String, dirty: Bool) -> Bool {
    guard canDeferPlanDraftSubmit(chat: chat, revision: revision, text: text, dirty: dirty) else { return false }
    var changes = pendingChatChanges(for: chat) ?? DeferredChatChanges(epoch: identityEpoch)
    if let first = changes.plans.first, case .save(let id, _, _) = first {
      changes.plans.append(.submitAfterSave(id))
    } else {
      changes.plans.append(.submit(revision))
    }
    deferredChatChanges[chat] = changes
    return true
  }

  private func applyDeferredPlanWrite(_ action: DeferredChatChanges.PlanWrite, chat: String,
                                      completion: @escaping (Bool, Int64?) -> Void) {
    switch action {
    case .save(_, let revision, let body):
      workspaceRequest(["op": "plan.draft.save", "chat": chat, "draftRevision": revision, "plan": body],
                       as: PlanDraft.self) { reply in completion(reply.ok && reply.data != nil, reply.data?.draftRevision) }
    case .submit(let revision):
      workspaceRequest(["op": "plan.draft.submit", "chat": chat, "draftRevision": revision],
                       as: NoData.self) { reply in completion(reply.ok, nil) }
    case .submitAfterSave:
      completion(false, nil)
    }
  }

  // Called after a safe terminal result, before the text FIFO admits its head.
  // A false reply leaves the head untouched. A model review still needs consent.
  func applyDeferredChatChanges(chat: String, epoch: Int64, shouldContinue: @escaping () -> Bool = { true },
                                completion: @escaping (Bool) -> Void) {
    guard identityEpoch == epoch, pendingIdentitySwitch == nil, !terminating, shouldContinue() else {
      completion(false)
      return
    }
    guard var changes = pendingChatChanges(for: chat) else {
      completion(true)
      return
    }
    guard !changes.applying, changes.reviewID == nil, !busy, !isChatRunning(chat),
          selected == chat, !needsUnknownEffectReview, !workspaceTransitioning, !switchingModel else {
      completion(false)
      return
    }
    if let request = changes.schedules.first {
      changes.applying = true
      deferredChatChanges[chat] = changes
      workspaceRequest(request, as: NoData.self) { reply in
        guard self.identityEpoch == epoch, var current = self.pendingChatChanges(for: chat) else {
          completion(false)
          return
        }
        current.applying = false
        if reply.ok { current.schedules.removeFirst() }
        self.deferredChatChanges[chat] = current.isEmpty ? nil : current
        if reply.ok {
          self.applyDeferredChatChanges(chat: chat, epoch: epoch, shouldContinue: shouldContinue,
                                        completion: completion)
        } else {
          if self.selected == chat { self.error = "待处理的定时变更未保存，请核对当前任务或撤回变更。" }
          completion(false)
        }
      }
      return
    }
    if let action = changes.plans.first {
      changes.applying = true
      deferredChatChanges[chat] = changes
      applyDeferredPlanWrite(action, chat: chat) { ok, appliedRevision in
        guard self.identityEpoch == epoch, var current = self.pendingChatChanges(for: chat) else {
          completion(false)
          return
        }
        current.applying = false
        if ok {
          current.plans.removeFirst()
          if case .save(let id, _, _) = action, let appliedRevision,
             let next = current.plans.first, case .submitAfterSave(let savedID) = next, savedID == id {
            current.plans[0] = .submit(appliedRevision)
          }
        }
        self.deferredChatChanges[chat] = current.isEmpty ? nil : current
        if ok && shouldContinue() {
          self.applyDeferredChatChanges(chat: chat, epoch: epoch, shouldContinue: shouldContinue,
                                        completion: completion)
        } else {
          if !ok && self.selected == chat {
            self.error = "待处理的计划操作未提交，请核对草稿修订或撤回变更。"
          }
          completion(false)
        }
      }
      return
    }
    if let model = changes.model, modelSwitchPlan == nil {
      previewModelSwitch(to: model.id, allowSame: model.effort != nil,
                         thinkingControl: model.effort, deferred: true)
    }
    completion(false)
  }

  func markDeferredModelReview(_ review: ModelSwitchReview) {
    guard var changes = pendingChatChanges(for: review.chat), changes.model?.id == review.targetID else { return }
    changes.reviewID = review.id
    deferredChatChanges[review.chat] = changes
  }

  func isDeferredModelReview(_ review: ModelSwitchReview) -> Bool {
    pendingChatChanges(for: review.chat)?.reviewID == review.id
  }

  func finishDeferredModelReview(_ review: ModelSwitchReview) {
    guard var changes = pendingChatChanges(for: review.chat), changes.reviewID == review.id else { return }
    changes.model = nil
    changes.reviewID = nil
    deferredChatChanges[review.chat] = changes.isEmpty ? nil : changes
    deferredChatChangesDidResolve?(review.chat, changes.epoch)
  }

  func discardDeferredChatChanges(_ chat: String) {
    guard let changes = pendingChatChanges(for: chat), !changes.applying, changes.reviewID == nil,
          !switchingModel else { return }
    deferredChatChanges.removeValue(forKey: chat)
    deferredChatChangesDidResolve?(chat, changes.epoch)
  }
}

struct DeferredChatModelPicker: View {
  @EnvironmentObject private var store: WorkspaceStore

  var body: some View {
    Menu {
      ForEach(store.chatModelGroups) { group in
        Menu(group.name) {
          ForEach(group.models) { model in
            if model.availableEfforts.count > 1 {
              Menu(model.name) {
                ForEach(model.availableEfforts, id: \.self) { effort in
                  Button(effortLabel(effort)) { store.deferChatModel(model, effort: effort) }
                }
              }
            } else {
              Button(model.name) {
                store.deferChatModel(model, effort: model.availableEfforts.first ?? "default")
              }
            }
          }
        }
      }
    } label: {
      Label("选择下轮模型…", systemImage: "cpu")
    }.accessibilityIdentifier("model.switch")
  }
}
