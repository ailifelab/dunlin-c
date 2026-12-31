import SwiftUI

struct DeploymentConfirmationView: View {
  let review: ModelDeploymentReview
  let issue: String?
  let working: Bool
  let cancel: () -> Void
  let confirm: () -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(appText("deployment_confirmation.confirmation_retained_deployme_36a5a122e")).font(.title2.bold())
        VStack(alignment: .leading, spacing: 12) {
          LabeledContent(appText("deployment_confirmation.model_configuration_8cbcf741e"), value: review.profile.name)
          LabeledContent(appText("deployment_confirmation.configure_id_38a84eea7"), value: review.profile.id)
          LabeledContent(appText("deployment_confirmation.save_version_3c652be5c"), value: String(review.revision))
          LabeledContent(appText("deployment_confirmation.chile_02739d1ba"), value: review.profile.endpoint)
          LabeledContent(appText("deployment_confirmation.model_id_8b84338de"), value: review.profile.model)
          LabeledContent(appText("deployment_confirmation.agreements_ab2f31f30"), value: review.profile.protocolName)
          LabeledContent(appText("deployment_confirmation.service_reference_a7e3a962c"), value: review.profile.providerID ?? appText("deployment_confirmation.independent_connection_18e145c4a"))
          LabeledContent(appText("deployment_confirmation.method_authentication_d1ff8f98b"), value: review.profile.authentication ?? "auto")
          LabeledContent(appText("deployment_confirmation.evidentiary_references_d44911bf6"), value: review.profile.credentialID ?? appText("deployment_confirmation.independent_reference_specifie_b550db2ac"))
          LabeledContent(appText("deployment_confirmation.documented_version_ea6cd2967"), value: String(review.profile.credentialRevision ?? 0))
          LabeledContent(appText("deployment_confirmation.environmental_evidence_referen_6d5619340"), value: review.profile.keyEnvironment ?? appText("deployment_confirmation.specified_7409a6080"))
          Divider()
          LabeledContent(appText("deployment_confirmation.statement_deployment_window_7851ea4ab"), value: tokens(review.profile.deploymentLimit))
            .accessibilityIdentifier("model.deployment.review.window")
          LabeledContent(appText("deployment_confirmation.statement_deployment_maximum_o_bf40d6f5c"), value: tokens(review.profile.outputLimit))
            .accessibilityIdentifier("model.deployment.review.output")
          Text(appText("deployment_confirmation.confirms_only_above_a1e295ce6"))
          Divider()
          Text(appText("deployment_confirmation.services_watch_independent_sou_3a106be3c")).font(.headline)
          if let service = review.profile.capabilitiesRecord {
            LabeledContent(appText("deployment_confirmation.service_master_window_467b0e754"), value: service.contextLimit > 0 ? "\(service.contextLimit) tokens" : appText("deployment_confirmation.unknown_73adb1ddc"))
            LabeledContent(appText("deployment_confirmation.maximum_output_service_f712c1058"), value: service.outputLimit > 0 ? "\(service.outputLimit) tokens" : appText("deployment_confirmation.unknown_73adb1ddc"))
            LabeledContent(appText("deployment_confirmation.model_version_anchor_35e3bdc78"), value: service.modelRevision ?? appText("deployment_confirmation.services_reported_380d972f8"))
            LabeledContent(appText("deployment_confirmation.tokenizer_version_anchorpoint_0b623959f"), value: service.tokenizerRevision ?? appText("deployment_confirmation.services_reported_380d972f8"))
            LabeledContent(appText("deployment_confirmation.protocol_projection_version_1b7fbba22"), value: service.binding.protocolRevision)
          } else {
            Text(appText("deployment_confirmation.service_observation_currently__c30fe8161"))
          }
          Text(appText("deployment_confirmation.users_confirm_they_290e4618a"))
            .font(.callout).foregroundStyle(.secondary)
        }.textSelection(.enabled)
      if let issue { Text(issue).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true) }
      HStack {
        Button(appText("common.cancel"), action: cancel).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("model.deployment.review.cancel").disabled(working)
        Spacer()
        if working { ProgressView(appText("deployment_confirmation.recording_confirmation_33056127f")).controlSize(.small) }
        Button(appText("deployment_confirmation.confirm_above_depositary_decla_7909367cc"), action: confirm)
          .accessibilityIdentifier("model.deployment.review.confirm")
          .disabled(working || issue != nil)
      }
    }
    .padding(.vertical, 12)
  }

  private func tokens(_ value: Int?) -> String {
    guard let value, value > 0 else { return appText("deployment_confirmation.unknown_73adb1ddc") }
    return "\(value) tokens"
  }
}
