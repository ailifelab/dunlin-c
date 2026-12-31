import SwiftUI

// 工作台保留任务正文和结果。窗口只读共享 C 服务提供的状态、模型和修订。
struct ModelHelperHistoryView: View {
  private struct Row: Decodable, Identifiable, Equatable {
    let id, model, state: String
    let revision: Int64

    var label: String {
      switch state {
      case "queued": appText("model_helper_history.line_up_d6f766f2a")
      case "running": appText("agent_activity.running_1f0eb99b7")
      case "cancel_requested": appText("agent_activity.canceling_0b58e0113")
      case "cancelled": appText("agent_collaboration.canceled_a37778f17")
      case "reported": appText("model_helper_history.rewarded_db57b4826")
      case "failed": appText("common.failed")
      default: appText("grant.result_unknown_fb7e71452")
      }
    }
  }

  private struct Page: Decodable {
    let helpers: [Row]
    let before: String?
  }

  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let epoch: Int64
  @State private var pending = false
  @State private var lookup = ""
  @State private var page: Page?
  @State private var reading = false
  @State private var request = UUID()
  @State private var review: (row: Row, control: NativeHelperControl)?
  @State private var notice = ""

  private var current: Bool {
    store.identityEpoch == epoch && store.pendingIdentitySwitch == nil && !store.guestLocked
      && !store.workspaceTransitioning && !store.terminating
  }

  private func load(before: String? = nil) {
    guard current else { return }
    let token = UUID()
    request = token
    page = nil
    review = nil
    reading = true
    func receive(_ result: Page?) {
      guard current, request == token else { return }
      reading = false
      page = result
    }
    if pending {
      store.readLocalView(["op": "helpers.pending"], as: [NativeModelHelper].self) { result in
        let rows = result.data?.map { Row(id: $0.id, model: $0.model, state: "queued", revision: $0.revision) }
        receive(result.ok ? rows.map { Page(helpers: $0, before: nil) } : nil)
      }
    } else if !lookup.isEmpty {
      store.readLocalView(["op": "helpers.status", "id": lookup], as: Row.self) { result in
        receive(result.ok ? result.data.map { Page(helpers: [$0], before: nil) } : nil)
      }
    } else {
      var body = ["op": "helpers.history"]
      if let before { body["before"] = before }
      store.readLocalView(body, as: Page.self) { result in receive(result.ok ? result.data : nil) }
    }
  }

  private func prepare(_ row: Row, _ action: String) {
    guard current, let identity = store.currentIdentity?.id else { return }
    notice = ""
    review = (row, NativeHelperControl(id: row.id, identity: identity, action: action, epoch: epoch, revision: row.revision))
  }

  private func submit() {
    guard let review, current else { return }
    self.review = nil
    reading = true
    // 确认期间任务可能已经变更，先重读同一条，再由原生宿主及 C 重新校验领取资格。
    store.readLocalView(["op": "helpers.status", "id": review.row.id], as: Row.self) { result in
      guard current else { return }
      if result.ok, result.data == review.row, store.inboundMCP?.submitHelperControl(review.control) == true {
        notice = appText("model_helper_history.request_submitted_b2e691c4d")
      } else {
        notice = appText("model_helper_history.tasks_operating_conditions_b9d4cc03e")
      }
      load()
    }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Text(appText("model_helper_history.model_support_request_452b0cf7d")).font(.title3.weight(.semibold))
        Spacer()
        Button(appText("common.refresh")) { lookup = ""; notice = ""; load() }
          .disabled(reading).accessibilityIdentifier("agents.helpers.refresh")
        SheetDismissButton(appText("common.close"), dismiss: dismiss).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("agents.helpers.close")
      }
      HStack {
        Toggle(appText("model_helper_history.runable_only_68b6bcb7c"), isOn: $pending).accessibilityIdentifier("agents.helpers.pending")
          .onChange(of: pending) { _, _ in lookup = ""; notice = ""; load() }
        TextField(appText("model_helper_history.request_number_3230997dd"), text: $lookup).disabled(pending)
          .accessibilityIdentifier("agents.helpers.id")
        Button(appText("model_helper_history.query_number_93a4dc0b2")) { notice = ""; load() }
          .disabled(pending || lookup.isEmpty).accessibilityIdentifier("agents.helpers.find")
      }.disabled(reading)
      Text(appText("model_helper_history.only_numbering_modeling_config_e2a81e3ea")).font(.caption).foregroundStyle(.secondary)
      if reading {
        ProgressView(appText("model_helper_history.reading_346ff60e6"))
      } else if let page {
        if page.helpers.isEmpty {
          Text(pending ? appText("model_helper_history.support_requests_operational_007eee58c") : appText("model_helper_history.supplementary_request_assistan_ed9982a81"))
        }
        ScrollView {
          VStack(alignment: .leading, spacing: 9) {
            ForEach(page.helpers) { row in
              HStack {
                Text(verbatim: appText("model_helper_history.version_a2736f183", "\(row.id)", "\(row.model)", "\(row.revision)", "\(row.label)"))
                  .font(.callout).textSelection(.enabled)
                Spacer()
                if pending {
                  Button(appText("model_helper_history.run_39ea3f08e")) { prepare(row, "run") }.accessibilityIdentifier("agents.helpers.run." + row.id)
                }
                if row.state == "queued" || row.state == "running" {
                  Button(appText("model_helper_history.cancel_request_9921e4b7f")) { prepare(row, "cancel") }.accessibilityIdentifier("agents.helpers.cancel." + row.id)
                }
              }
            }
          }.frame(maxWidth: .infinity, alignment: .leading)
        }
        if let cursor = page.before {
          Button(appText("model_helper_history.requested_earlier_78a350587")) { notice = ""; load(before: cursor) }.accessibilityIdentifier("agents.helpers.next")
        }
      } else {
        Text(appText("model_helper_history.couldnt_load_request_check_id_dd8b7d448")).foregroundStyle(.red)
      }
      if let review {
        Divider()
        Text(verbatim: appText("model_helper_history.version_540ad4591", "\(review.control.identity)", "\(review.row.id)", "\(review.row.model)", "\(review.row.revision)"))
        Text(review.control.action == "run" ? appText("model_helper_history.send_original_desk_task_ad64e8683") : appText("model_helper_history.cancel_request_data_bc8b9334f"))
        HStack {
          Button(appText("common.back")) { self.review = nil }
          Button(review.control.action == "run" ? appText("model_helper_history.confirm_run_4942445bb") : appText("model_helper_history.confirm_cancel_b741efb62"), action: submit)
            .disabled(!current).accessibilityIdentifier("agents.helpers.confirm")
        }
      }
      if !notice.isEmpty { Text(notice).accessibilityIdentifier("agents.helpers.notice") }
    }
    .padding(20).frame(width: 660, height: 480, alignment: .topLeading)
    .onAppear { load() }
    .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }
}
