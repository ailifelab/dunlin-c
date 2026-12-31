import CDesktop
import Foundation

extension WorkspaceStore {
  // 保存可能已经提交而窗口尚未收到回执。发送请求前从同一个写者读取持久修订。
  @MainActor func referencePriceRouteIsCurrent(_ profile: ModelProfile, revision: Int64) async -> Bool {
    guard configurationReady, let h = handle, configRevision == revision,
      profile.providerID == "deepseek-account" else { return false }
    let epoch = identityEpoch
    let matches: Bool = await withCheckedContinuation { continuation in
      queue.async {
        let registry = self.loadConfiguration(h)
        continuation.resume(returning: registry?.revision == revision
          && registry?.models.contains(where: { $0.hasSameDeploymentRoute(as: profile) }) == true)
      }
    }
    return matches && identityEpoch == epoch && handle === h && configRevision == revision
      && configurationReady && !workspaceTransitioning && pendingIdentitySwitch == nil
      && !terminating && !busy && !hasChatRuns && !configSaving && !checkingConnection
      && !creatingChat && !switchingModel
  }

  func readReferencePrice(model: String, revision: Int64,
    completion: @escaping (ModelReferencePrice?) -> Void) {
    guard configurationReady, let h = handle, configRevision == revision else {
      completion(nil)
      return
    }
    let epoch = identityEpoch
    queue.async {
      let reply = self.decode(dc_read_model_reference_price(h.raw, model, revision),
        as: WorkspaceReply<ModelReferencePrice>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === h, self.configRevision == revision,
          reply?.ok == true, let quote = reply?.data, quote.isFresh else {
          completion(nil)
          return
        }
        completion(quote)
      }
    }
  }

  // Actual public network retrieval has already completed in the native host.
  // This direct ABI, rather than config/import JSON, establishes its origin.
  func observeReferencePrice(_ observation: ReferencePriceObservation, model: String,
    revision: Int64, completion: @escaping (ModelReferencePrice?, String) -> Void) {
    guard configurationReady, let h = handle, configRevision == revision,
      !busy, !hasChatRuns, !configSaving, !checkingConnection, !workspaceTransitioning,
      !creatingChat, !switchingModel, pendingIdentitySwitch == nil, !terminating,
      let data = try? JSONEncoder().encode(observation), let raw = String(data: data, encoding: .utf8)
    else {
      completion(nil, appText("model_reference_pricing.configuration_use_09c1d7c82"))
      return
    }
    let epoch = identityEpoch
    queue.async {
      let reply = self.decode(dc_observe_model_reference_price(h.raw, model, revision, raw),
        as: WorkspaceReply<ModelReferencePrice>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === h, self.configRevision == revision else {
          completion(nil, appText("model_reference_pricing.identity_configuration_changed_571964523"))
          return
        }
        guard reply?.ok == true, let quote = reply?.data, quote.isFresh else {
          completion(nil, self.configurationError(reply?.error))
          return
        }
        completion(quote, "")
      }
    }
  }
}
