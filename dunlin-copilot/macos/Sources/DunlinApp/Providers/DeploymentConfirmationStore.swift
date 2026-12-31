import CDesktop
import Foundation

extension WorkspaceStore {
  func deploymentConfirmationIssue(_ review: ModelDeploymentReview) -> String? {
    guard review.matches(profiles.first(where: { $0.id == review.profile.id }),
      epoch: identityEpoch, revision: configRevision) else {
      return appText("deployment_confirmation.configuration_version_identity_6f0171aad")
    }
    guard configurationReady, handle != nil, !configSaving, !checkingConnection,
      !busy, !hasChatRuns, !creatingChat, !switchingModel, !workspaceTransitioning,
      pendingIdentitySwitch == nil, !terminating else {
      return appText("deployment_confirmation.configure_being_used_ed827236b")
    }
    guard !chats.contains(where: { $0.model == review.profile.id && $0.locksModelConfiguration }) else {
      return appText("deployment_confirmation.model_also_activities_184178995")
    }
    let window = review.profile.deploymentLimit ?? 0
    let output = review.profile.outputLimit ?? 0
    guard window >= 0, output >= 0, window <= Int(Int32.max), output <= Int(Int32.max),
      window > 0 || output > 0 else {
      return appText("deployment_confirmation.save_least_one_valid_4bbe77daf")
    }
    return nil
  }

  func confirmModelDeployment(_ review: ModelDeploymentReview,
    completion: @escaping (Bool, String) -> Void) {
    if let issue = deploymentConfirmationIssue(review) { completion(false, issue); return }
    guard let h = handle, let declaration = review.declarationJSON else {
      completion(false, appText("deployment_confirmation.could_encode_audited_6d192f893")); return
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
          completion(false, appText("deployment_confirmation.identity_request_4b7536c1c"))
          return
        }
        self.deploymentConfirmationRequest = nil
        self.configSaving = false
        guard review.matches(self.profiles.first(where: { $0.id == review.profile.id }),
          epoch: self.identityEpoch, revision: self.configRevision) else {
          completion(false, appText("deployment_confirmation.configuration_changed_77e7af6ea"))
          return
        }
        guard let latest, latest.revision >= review.revision else {
          self.configurationReady = false
          completion(false, appText("deployment_confirmation.could_check_confirmation_84a8072b7"))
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
        completion(true, appText("deployment_confirmation.user_confirmation_recorded_caebc9cd6"))
      }
    }
  }

  // Recovery is a local registry read, not a repeated confirmation or service probe.
  func reloadDeploymentConfiguration(completion: @escaping (Bool, String) -> Void) {
    guard let h = handle, !busy, !hasChatRuns, !configSaving, !checkingConnection,
      !creatingChat, !switchingModel, !workspaceTransitioning,
      pendingIdentitySwitch == nil, !terminating else {
      completion(false, appText("deployment_confirmation.configuration_use_db944db98")); return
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
          completion(false, appText("deployment_confirmation.configuration_changed_5946c35eb")); return
        }
        guard let latest, latest.revision >= revision else {
          self.configurationReady = false
          completion(false, appText("deployment_confirmation.save_configuration_read_421a14689")); return
        }
        self.acceptConfiguration(latest)
        completion(true, appText("deployment_confirmation.rereading_save_configuration_c_44290277b"))
      }
    }
  }

  private func deploymentConfirmationError(_ code: String?) -> String {
    switch code {
    case "configuration_active_route":
      return appText("deployment_confirmation.model_also_activities_8ef9528eb")
    case "configuration_deployment_declaration_changed", "configuration_revision_conflict":
      return appText("deployment_confirmation.saved_version_a4e188675")
    case "configuration_invalid":
      return appText("deployment_confirmation.stored_deployment_statement_10be829fa")
    default:
      return appText("deployment_confirmation.valid_new_confirmation_reply_6feefa41e")
    }
  }
}
