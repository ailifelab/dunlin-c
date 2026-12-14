import CDesktop
import Foundation

extension WorkspaceStore {
  func deploymentConfirmationIssue(_ review: ModelDeploymentReview) -> String? {
    guard review.matches(profiles.first(where: { $0.id == review.profile.id }),
      epoch: identityEpoch, revision: configRevision) else {
      return "保存的配置、版本或身份已变化，请取消后重新审核。"
    }
    guard configurationReady, handle != nil, !configSaving, !checkingConnection,
      !busy, !hasChatRuns, !creatingChat, !switchingModel, !workspaceTransitioning,
      pendingIdentitySwitch == nil, !terminating else {
      return "配置正在使用或切换，请结束当前操作后重新审核。"
    }
    guard !chats.contains(where: { $0.model == review.profile.id && $0.locksModelConfiguration }) else {
      return "此模型还有活动或待恢复回合，请先处理原回合，再确认部署。"
    }
    let window = review.profile.deploymentLimit ?? 0
    let output = review.profile.outputLimit ?? 0
    guard window >= 0, output >= 0, window <= Int(Int32.max), output <= Int(Int32.max),
      window > 0 || output > 0 else {
      return "请先保存至少一项有效的部署窗口或最大输出声明；0 表示未知。"
    }
    return nil
  }

  func confirmModelDeployment(_ review: ModelDeploymentReview,
    completion: @escaping (Bool, String) -> Void) {
    if let issue = deploymentConfirmationIssue(review) { completion(false, issue); return }
    guard let h = handle, let declaration = review.declarationJSON else {
      completion(false, "无法编码已审核的部署声明。"); return
    }
    let request = UUID()
    deploymentConfirmationRequest = request
    configSaving = true
    queue.async {
      // Direct native ABI only: there is intentionally no confirmation RPC.
      let reply = self.decode(dc_confirm_model_deployment(h.raw, review.profile.id,
        review.revision, declaration), as: WorkspaceReply<ConfigRegistry>.self)
      // Failure/NULL must be followed by a fresh registry read before a new review.
      let latest = (reply?.ok == true ? reply?.data : nil) ?? self.loadConfiguration(h)
      DispatchQueue.main.async {
        guard self.identityEpoch == review.epoch, self.handle === h,
          self.deploymentConfirmationRequest == request else {
          completion(false, "身份或请求已变化，回执未应用到当前身份。请重新读取保存配置。")
          return
        }
        self.deploymentConfirmationRequest = nil
        self.configSaving = false
        guard review.matches(self.profiles.first(where: { $0.id == review.profile.id }),
          epoch: self.identityEpoch, revision: self.configRevision) else {
          completion(false, "配置已变化，旧回执未覆盖当前配置。请重新读取后审核。")
          return
        }
        guard let latest, latest.revision >= review.revision else {
          self.configurationReady = false
          completion(false, "未能核对确认结果。请重新读取保存配置后再审核；不要直接重试确认。")
          return
        }
        self.acceptConfiguration(latest)
        guard reply?.ok == true,
          let saved = latest.models.first(where: { $0.id == review.profile.id }),
          saved.hasSameDeploymentRoute(as: review.profile),
          saved.deploymentLimit == review.profile.deploymentLimit,
          saved.outputLimit == review.profile.outputLimit,
          saved.confirmedDeploymentRecord != nil else {
          completion(false, self.deploymentConfirmationError(reply?.error))
          return
        }
        completion(true, "已记录用户确认；服务观察仍独立保存，确认不代表实测容量或精确 token 计量。")
      }
    }
  }

  // Recovery is a local registry read, not a repeated confirmation or service probe.
  func reloadDeploymentConfiguration(completion: @escaping (Bool, String) -> Void) {
    guard let h = handle, !busy, !hasChatRuns, !configSaving, !checkingConnection,
      !creatingChat, !switchingModel, !workspaceTransitioning,
      pendingIdentitySwitch == nil, !terminating else {
      completion(false, "配置正在使用，请稍后重新读取。"); return
    }
    let epoch = identityEpoch, revision = configRevision
    let request = UUID()
    deploymentConfirmationRequest = request
    configSaving = true
    queue.async {
      let latest = self.loadConfiguration(h)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.handle === h,
          self.deploymentConfirmationRequest == request else { return }
        self.deploymentConfirmationRequest = nil
        self.configSaving = false
        guard self.configRevision == revision else {
          completion(false, "配置已变化，旧读取结果未覆盖当前配置。"); return
        }
        guard let latest, latest.revision >= revision else {
          self.configurationReady = false
          completion(false, "保存配置未能读取，请重新读取成功后再审核。"); return
        }
        self.acceptConfiguration(latest)
        completion(true, "已重新读取保存配置；未执行确认，也未请求服务。")
      }
    }
  }

  private func deploymentConfirmationError(_ code: String?) -> String {
    switch code {
    case "configuration_active_route":
      return "模型还有活动或待恢复回合。请先处理原回合；尚未取得新的部署确认。"
    case "configuration_deployment_declaration_changed", "configuration_revision_conflict":
      return "保存的声明或配置版本已变化；已重新读取，请核对后重新审核。"
    case "configuration_invalid":
      return "保存的部署声明无效。请核对窗口与输出数值后重新保存、审核。"
    default:
      return "未取得有效的新确认回执；已重新读取保存配置。请核对所示状态后再审核。"
    }
  }
}
