import CDesktop
import Foundation

extension WorkspaceStore {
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
      completion(nil, "配置正在使用或已变化，价格记录未应用。请重新刷新。")
      return
    }
    let epoch = identityEpoch
    queue.async {
      let reply = self.decode(dc_observe_model_reference_price(h.raw, model, revision, raw),
        as: WorkspaceReply<ModelReferencePrice>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === h, self.configRevision == revision else {
          completion(nil, "身份或配置已变化，旧价格回执未应用。")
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
