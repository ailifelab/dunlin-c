import CDesktop
import SwiftUI

struct ModelSwitchReview: Decodable, Identifiable {
  var id: String {
    [chat, targetID, historyHash, String(configRevision), imagePolicy ?? "images",
     pendingID ?? "", thinkingControl ?? ""].joined(separator: ":")
  }
  let chat: String
  let targetID: String
  let targetName: String
  let currentID: String
  let currentName: String
  let `protocol`: String
  let configRevision: Int64
  let historyHash: String
  let messageCount: Int
  let toolResults: Int
  let fileReceipts: Int
  let imageCount: Int
  let pendingImageCount: Int?
  let pendingID: String?
  let imagePolicy: String?
  let currentImagePolicy: String?
  let canTextOnly: Bool?
  let canSwitch: Bool
  let reason: String?
  let contextKnown: Bool
  let contextSelected: Int?
  let historyBytes: Int?
  let historyEstimateTokens: Int?
  let estimateKind: String
  let inputBudget: Int?
  let contextFit: String
  let thinkingControl: String?
  let configuration: ConfigRegistry?
}
struct ModelSwitchView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  let review: ModelSwitchReview
  private var needsCompression: Bool { review.contextFit == "requires_compaction" }
  var body: some View {
    VStack(alignment: .leading, spacing: 26) {
      Text(needsCompression ? appText("model_switch.target_model_needs_dcf7505e9") : appText("model_switch.switch_model_continue_ff56538a5")).font(.title.weight(.semibold))
      Text(appText("model_switch.chat_records_executed_operatio_8c4c6f78a")).font(.callout).foregroundStyle(.secondary)
      VStack(alignment: .leading, spacing: 0) {
        modelRow(review.currentName, detail: appText("model_switch.model_52f79fed1"))
        Divider()
        modelRow(review.targetName, detail: appText("model_switch.target_model_92c04fa7d", "\(protocolName)"))
      }.padding(.horizontal, 18).background(
        Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 12))
      VStack(alignment: .leading, spacing: 14) {
        Label(
          needsCompression ? appText("model_switch.historical_estimates_exceed_ta_3e640ec26") : review.canSwitch ? appText("model_switch.chat_record_retention_check_th_dc762a1e5") : appText("model_switch.need_validation_modelling_f6b8e15d3"),
          systemImage: review.canSwitch && !needsCompression ? "checkmark.circle" : "exclamationmark.triangle"
        )
        .font(.title3.weight(.semibold))
        Text(
          appText("model_switch.messages_kept_files_83c95bcef", "\(review.messageCount)", "\(review.fileReceipts)", "\(review.toolResults)")
        )
        Text(appText("model_switch.service_provider_exclusive_con_9a2db03ef"))
        if let control = review.thinkingControl {
          Text(appText("model_switch.default_thinker_slot_606ff9871", "\(effortLabel(control))"))
            .accessibilityIdentifier("model.switch.thinking")
        }
        if review.canTextOnly == true {
          Toggle(appText("model_switch.text_only_original_map_retaine_bef507045"), isOn: Binding(
            get: { review.imagePolicy == "textOnly" },
            set: {
              store.previewModelSwitch(
                to: review.targetID, imagePolicy: $0 ? "textOnly" : "images",
                allowSame: true, thinkingControl: review.thinkingControl,
                deferred: store.isDeferredModelReview(review))
            }
          )).toggleStyle(.checkbox).disabled(store.switchingModel)
            .accessibilityIdentifier("model.switch.textOnly")
          Text(review.imagePolicy == "textOnly"
            ? appText("model_switch.history_pictures_still_ec74596a9", "\(review.imageCount)")
            : appText("model_switch.history_pictures_image_occupan_d1599c812", "\(review.imageCount)"))
          if let count = review.pendingImageCount, count > 0 {
            Text(appText("model_switch.there_also_pictures_44d9ac369", "\(count)"))
          }
        }
        if review.contextKnown, let estimate = review.historyEstimateTokens, let budget = review.inputBudget {
          Text(appText("model_switch.saved_text_tool_a349eecb2", "\(estimate.formatted())", "\(budget.formatted())"))
            .accessibilityIdentifier("model.switch.historyEstimate")
          Text(needsCompression
               ? appText("model_switch.original_text_still_4b8579b49")
               : appText("model_switch.checks_rechecked_system_a35311c1c"))
          Text(appText("model_switch.inspirational_estimate_2f80888b1")).font(.caption)
        } else if review.estimateKind == "unmeasured" {
          Text(appText("model_switch.history_contains_unvalued_medi_d994a1fa2"))
            .accessibilityIdentifier("model.switch.historyUnmeasured")
        } else {
          Text(appText("model_switch.target_model_window_e9687f88a"))
        }
        if let bytes = review.historyBytes {
          Text(appText("model_switch.portable_text_record_bytes_sto_4d5c4259b", "\(bytes.formatted())")).font(.caption)
        }
        if !review.canSwitch { Text(modelSwitchExplanation(review.reason)) }

      }.font(.body).foregroundStyle(review.canSwitch && !needsCompression ? Color.accentColor : Color.orange)
        .padding(20).frame(maxWidth: .infinity, alignment: .leading)
        .background(
          (review.canSwitch && !needsCompression ? Color.accentColor : Color.orange).opacity(0.07),
          in: RoundedRectangle(cornerRadius: 12))
      Text(appText("model_switch.switches_affect_only_4bfb61c16")).font(.callout).foregroundStyle(.secondary)
      if !store.modelSwitchError.isEmpty {
        Text(store.modelSwitchError).foregroundStyle(.red).font(.callout).accessibilityIdentifier(
          "model.switch.error")
      }
      HStack {
        if !review.canSwitch {
          Button(appText("model_switch.model_settings_9ef24b784")) {
            store.cancelModelSwitch()
            store.showSettings("模型", using: openSettings)
          }
        } else if !store.modelSwitchError.isEmpty {
          Button(appText("model_switch.recheck_c25fb86b1")) {
            store.previewModelSwitch(
              to: review.targetID, imagePolicy: review.imagePolicy ?? "images",
              allowSame: true, thinkingControl: review.thinkingControl,
              deferred: store.isDeferredModelReview(review))
          }
        }
        Spacer()
        Button(appText("common.cancel"), action: store.cancelModelSwitch).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("model.switch.cancel")
        Button(store.switchingModel ? appText("model_switch.switching_4061f9492") : appText("model_switch.switch_continue_chat_dfd95b665")) { store.applyModelSwitch(review) }
          .buttonStyle(.borderedProminent).disabled(!review.canSwitch || store.switchingModel)
          .keyboardShortcut(.defaultAction)
          .accessibilityIdentifier("model.switch.apply")
      }.disabled(store.switchingModel)
    }.padding(32).frame(width: 760)
      .interactiveDismissDisabled(store.switchingModel || store.isDeferredModelReview(review))
      .accessibilityElement(children: .contain).accessibilityIdentifier("model.switch.review")
  }
  private var protocolName: String {
    switch review.protocol {
    case "chat": return "Chat"
    case "responses": return "Responses"
    case "anthropic": return "Messages"
    case "gemini": return "Gemini"
    case "ollama": return "Ollama"
    default: return review.protocol
    }
  }
  private func modelRow(_ name: String, detail: String) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      Text(name).font(.headline.weight(.medium))
      Text(detail).font(.callout).foregroundStyle(.secondary)
    }.padding(.vertical, 18).frame(maxWidth: .infinity, alignment: .leading)
  }
}
func modelSwitchExplanation(_ error: String?) -> String {
  switch error {
  case "model_switch_configuration_changed": return appText("model_switch.configuration_model_072b7190a")
  case "model_switch_history_changed": return appText("model_switch.chat_model_928416cc1")
  case "model_switch_active_checkpoint": return appText("model_switch.round_9d12150ec")
  case "model_switch_history_invalid": return appText("model_switch.chat_check_points_ec1790635")
  case "model_switch_model_missing": return appText("model_switch.target_model_removed_3b6208bf2")
  case "model_switch_model_unusable": return appText("model_switch.target_model_parameters_need_3f339ef01")
  case "model_switch_options_invalid": return appText("model_switch.target_model_does_81ef247cf")
  case "model_switch_options_active": return appText("model_switch.target_model_processing_5b089c254")
  case "model_switch_image_capability_unconfirmed": return appText("model_switch.chat_pending_content_contains_b62b45918")
  case "model_switch_image_protocol_unsupported": return appText("model_switch.protocol_does_ad322233c")
  case "model_switch_attachment_source_invalid": return appText("model_switch.source_verification_6e476b152")
  case "model_switch_legacy_image_projection_unavailable": return appText("model_switch.old_version_fb49b80d9")
  case "model_switch_chat_missing": return appText("model_switch.chat_does_exist_6e9e31ae2")
  default: return appText("model_switch.toggle_uncompleted_original_models_chat_d40347ca7")
  }
}
extension WorkspaceStore {
  func cancelModelSwitch() {
    guard !switchingModel else { return }
    let review = modelSwitchPlan
    modelSwitchRequestID = UUID()
    modelSwitchPlan = nil
    modelSwitchError = ""
    if let review { finishDeferredModelReview(review) }
  }
  func previewModelSwitch(
    to target: String, imagePolicy: String = "images", allowSame: Bool = false,
    thinkingControl: String? = nil, deferred: Bool = false
  ) {
    guard !selectedChatBusy, pendingIdentitySwitch == nil, !terminating, !workspaceTransitioning, !creatingChat, !switchingModel, !configSaving, !checkingConnection,
      configurationReady,
      profiles.contains(where: { $0.id == target }),
      !attachmentInteraction,
      target != profileID || selectedChat?.model != target || allowSame
    else { return }
    guard let chat = selected, let h = handle else {
      profileID = target
      saveSettings()
      return
    }
    let epoch = identityEpoch
    let request = UUID()
    modelSwitchRequestID = request
    modelSwitchError = ""
    switchingModel = true
    var body: [String: Any] = [
      "op": "chats.model.preview", "chat": chat, "target": target, "revision": configRevision,
      "imagePolicy": imagePolicy,
    ]
    if let thinkingControl { body["thinkingControl"] = thinkingControl }
    guard let data = try? JSONSerialization.data(withJSONObject: body),
      let raw = String(data: data, encoding: .utf8)
    else {
      switchingModel = false
      return
    }
    queue.async {
      let reply = self.decode(
        dc_workspace_request(h.raw, raw), as: WorkspaceReply<ModelSwitchReview>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.modelSwitchRequestID == request else { return }
        self.switchingModel = false
        guard self.selected == chat else { return }
        if let reply, reply.ok, let review = reply.data {
          if deferred { self.markDeferredModelReview(review) }
          self.modelSwitchPlan = review
        } else {
          let message = modelSwitchExplanation(reply?.error)
          if self.modelSwitchPlan == nil {
            self.error = message
          } else {
            self.modelSwitchError = message
          }
        }
      }
    }
  }
  func applyModelSwitch(_ review: ModelSwitchReview) {
    guard !selectedChatBusy, pendingIdentitySwitch == nil, !terminating, !workspaceTransitioning, !switchingModel, !configSaving, !checkingConnection,
      selected == review.chat, review.canSwitch, let h = handle
    else { return }
    let epoch = identityEpoch
    let request = UUID()
    modelSwitchRequestID = request
    switchingModel = true
    modelSwitchError = ""
    var body: [String: Any] = [
      "op": "chats.model.apply", "chat": review.chat, "target": review.targetID,
      "revision": review.configRevision, "currentID": review.currentID,
      "historyHash": review.historyHash,
      "pendingID": review.pendingID ?? "", "imagePolicy": review.imagePolicy ?? "images",
      "currentImagePolicy": review.currentImagePolicy ?? "images",
    ]
    if let control = review.thinkingControl { body["thinkingControl"] = control }
    guard let data = try? JSONSerialization.data(withJSONObject: body),
      let raw = String(data: data, encoding: .utf8)
    else {
      switchingModel = false
      return
    }
    queue.async {
      let reply = self.decode(
        dc_workspace_request(h.raw, raw), as: WorkspaceReply<ModelSwitchReview>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.modelSwitchRequestID == request else { return }
        self.switchingModel = false
        if let reply, reply.ok, let applied = reply.data {
          if let configuration = applied.configuration { self.acceptConfiguration(configuration) }
          if review.currentID != review.targetID {
            self.clearCredentialFailure(chat: review.chat, model: review.currentID)
          }
          self.profileID = review.targetID
          self.modelSwitchPlan = nil
          self.saveSettings()
          self.reload()
          self.finishDeferredModelReview(review)
        } else {
          self.modelSwitchError = modelSwitchExplanation(reply?.error)
        }
      }
    }
  }
}
