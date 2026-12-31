import SwiftUI

struct RecoveryState: Decodable {
  let stateHash: String
  let active: Bool
  let run: String
  let profile: String
  let pending: String
  let arguments: String
  let detail: String
  let unknownCount: Int64
}

struct RecoveryView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var state: RecoveryState?
  @State private var chatID = ""
  @State private var acknowledge = false
  @State private var showsDetails = false
  @State private var error = ""
  @State private var busy = false

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      if let state {
        if state.active && !state.pending.isEmpty && !showsDetails {
          unknownResult
        } else {
          checkpointDetails(state)
        }
      } else if error.isEmpty {
        ProgressView(appText("recovery.reading_recovery_record_3ad506050"))
      } else {
        Text(appText("recovery.couldnt_read_recovery_record_de8aa1d53")).font(.title2.weight(.semibold))
        SheetDismissButton(appText("common.close"), dismiss: dismiss)
      }
      if !error.isEmpty {
        Text(message(error)).font(.callout).foregroundStyle(.red).textSelection(.enabled)
      }
    }
    .padding(28)
    .frame(width: 680, alignment: .topLeading)
    .onAppear {
      chatID = store.selected ?? ""
      reload()
    }
    .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }

  private var unknownResult: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text(appText("recovery.results_operation_6e6653354")).font(.title2.weight(.semibold))
      Text(appText("recovery.last_run_interrupted_before_ffe88beea")).foregroundStyle(.secondary)
      VStack(alignment: .leading, spacing: 9) {
        Label(appText("recovery.order_avoid_duplication_e453b3450"), systemImage: "exclamationmark.triangle")
          .font(.headline)
        Text(appText("recovery.last_saved_step_request_be9fa04cb"))
        Text(appText("recovery.chat_92b78ae7c"))
      }
      .font(.callout).padding(18).frame(maxWidth: .infinity, alignment: .leading)
      .background(Color.orange.opacity(0.10), in: RoundedRectangle(cornerRadius: 10))
      HStack {
        Button(appText("recovery.view_saved_chats_47667b10d")) {
          if store.openChat(chatID) { dismiss() }
        }
        Button(appText("recovery.view_recovery_details_450f239ba")) { showsDetails = true }
          .accessibilityIdentifier("recovery.details")
      }
      Text(appText("recovery.new_chats_do_automatically_4269ed1cc"))
        .font(.callout).foregroundStyle(.secondary)
      HStack {
        Spacer()
        Button(appText("recovery.keep_close_01cb17f2c")) { dismiss() }
        Button(appText("recovery.open_new_chat_155588b6c")) {
          // A disconnected project still allows reading its original chat.
          // Start an independent ordinary chat if its default folder is offline.
          let projectID = store.chats.first { $0.id == chatID }?.project
          let project = store.projects.first { $0.id == projectID && $0.available }
          store.newChat(workspace: project?.path ?? "")
          dismiss()
        }
        .buttonStyle(.borderedProminent)
        .disabled(store.busy || store.creatingChat || store.switchingModel || store.workspaceTransitioning || store.attachmentInteraction)
        .accessibilityIdentifier("recovery.newChat")
      }
    }
  }

  @ViewBuilder
  private func checkpointDetails(_ state: RecoveryState) -> some View {
    HStack {
      Text(appText("recovery.recovery_outstanding_results_a954ae7d5")).font(.title2.weight(.semibold))
      Spacer()
      SheetDismissButton(appText("common.done"), dismiss: dismiss).disabled(busy)
    }
    GroupBox {
      VStack(alignment: .leading, spacing: 12) {
        Label(state.active ? appText("recovery.original_round_b67ab932e") : appText("recovery.active_round_currently_availab_c02edc8f2"),
              systemImage: state.active ? "clock.arrow.circlepath" : "checkmark.circle")
          .font(.headline)
        if !state.detail.isEmpty {
          Text(state.detail).font(.callout).foregroundStyle(.secondary)
        }
        if !state.pending.isEmpty {
          Text(appText("recovery.unresolved_calls_659a7e1ea", "\(state.pending)")).font(.callout.monospaced())
        }
        if state.unknownCount > 0 {
          Text(appText("recovery.chat_keeps_external_7df21d94b", "\(state.unknownCount)"))
            .foregroundStyle(.orange).font(.callout)
        }
      }.padding(12).frame(maxWidth: .infinity, alignment: .leading)
    }
    if !state.arguments.isEmpty {
      Text(appText("recovery.final_parameters_approved_196013933")).font(.headline)
      ScrollView {
        Text(state.arguments).font(.system(.callout, design: .monospaced))
          .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
      }.frame(maxHeight: 135)
    }
    if state.active {
      Text(appText("recovery.then_frozen_models_hints_db97d2f42"))
        .font(.callout).foregroundStyle(.secondary)
      if !state.pending.isEmpty {
        Toggle(appText("recovery.understand_external_effects_39efc30d2"), isOn: $acknowledge)
      } else if store.profileID.isEmpty {
        Text(appText("recovery.original_model_configuration_9a3c9d089")).foregroundStyle(.secondary)
      }
      HStack {
        if state.pending.isEmpty {
          Button(appText("recovery.continue_previous_round_67faf032e")) {
            guard store.selected == chatID else { return }
            dismiss()
            store.resume()
          }
          .buttonStyle(.borderedProminent)
          .disabled(busy || store.busy || store.profileID.isEmpty || !store.configurationReady)
        } else {
          Button(appText("common.back")) { showsDetails = false }
        }
        Spacer()
        Button(appText("recovery.end_round_keep_477b6b296"), role: .destructive) { abandon() }
          .disabled(busy || (!state.pending.isEmpty && !acknowledge))
      }
    }
  }

  private func reload() {
    guard !chatID.isEmpty else {
      error = "chat_not_found"
      return
    }
    store.workspaceRequest(["op": "recovery.inspect", "chat": chatID], as: RecoveryState.self) { reply in
      state = reply.data
      error = reply.error ?? ""
    }
  }

  private func abandon() {
    guard let state else { return }
    busy = true
    store.workspaceRequest([
      "op": "recovery.abandon", "chat": chatID, "stateHash": state.stateHash,
      "acknowledgeUnknown": acknowledge,
    ], as: RecoveryState.self) { reply in
      busy = false
      if reply.ok {
        self.state = reply.data
        error = ""
        if store.selected == chatID { store.dismissRunIssue() }
        store.reload()
        store.prepareIndex()
      } else {
        error = reply.error ?? appText("recovery.end_completed_6365c234f")
      }
    }
  }

  private func message(_ code: String) -> String {
    switch code {
    case "chat_not_found": return appText("recovery.get_folder_b2c277f77")
    case "recovery_state_changed": return appText("recovery.turn_status_changed_d7836f2d1")
    case "invalid_recovery_checkpoint", "invalid_recovery_pairing": return appText("recovery.recovering_records_incomplete_8475925e8")
    case "unknown_acknowledgement_required": return appText("recovery.confirm_description_8bb19bb20")
    default: return code
    }
  }
}
