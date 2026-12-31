import AppKit
import SwiftUI

extension WorkspaceStore {
  func confirmIndexRebuild() {
    let alert = NSAlert()
    alert.messageText = appText("index_settings.re_establishing_local_search_i_10b36bb29")
    alert.informativeText = appText("index_settings.original_chats_project_files_a727e9a68")
    alert.addButton(withTitle: appText("index_settings.rebuild_index_9b178a299"))
    alert.addButton(withTitle: appText("common.cancel"))
    if alert.runModal() == .alertFirstButtonReturn { indexOperation("index.rebuild") }
  }
  func reloadIndexStatus() {
    readIndexStatus {}
  }
  fileprivate var indexReadFailure: String { appText("index_settings.index_status_aec2a1923") }
  private func readIndexStatus(_ completion: @escaping () -> Void) {
    workspaceRequest(["op": "index.status"], as: HistoryIndexStatus.self) { result in
      defer { completion() }
      guard result.ok, let status = result.data else {
        self.indexStatus = nil
        if self.indexWarning.isEmpty { self.indexWarning = self.indexReadFailure }
        return
      }
      self.indexStatus = status
      // 后台整理和清理待办也使用此提示，能读到状态不代表这些操作已经完成。
      if self.indexWarning == self.indexReadFailure { self.indexWarning = "" }
    }
  }
  func indexOperation(_ op: String, value: Any? = nil, completion: @escaping (Bool) -> Void = { _ in }) {
    var body: [String: Any] = ["op": op]
    if let value { body[op == "index.quota" ? "bytes" : "value"] = value }
    workspaceRequest(body, as: HistoryIndexStatus.self) { result in
      if op == "index.clear" && (result.ok || result.error == "index_cleanup_pending") {
        self.invalidateHistorySearch()
        if !result.ok || result.data == nil {
          // 清除和暂停已提交。保持操作禁用至回读完成，只核对状态，不重放清除。
          if !result.ok {
            self.indexWarning = appText("index_settings.clearing_index_7296dddd1")
          }
          self.readIndexStatus { completion(false) }
          return
        }
      }
      guard result.ok, let status = result.data else {
        if result.ok {
          self.indexWarning = appText("index_settings.reread_check_0eb0f9029")
        } else if op == "index.quota" {
          self.indexWarning = appText("index_settings.couldnt_save_index_limit_check_543f966e8")
        } else {
          self.indexWarning = appText("index_settings.index_operation_completed_43f2b2b7f") + (result.error ?? appText("index_settings.local_service_error_6e9c742fe"))
        }
        completion(false)
        return
      }
      self.indexStatus = status
      self.indexWarning = ""
      self.prepareIndex()
      completion(true)
    }
  }
}
struct IndexSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openWindow) private var openWindow
  @Environment(\.dismiss) private var dismiss
  @State private var quota = 64
  @State private var editingQuota = false
  @State private var action: IndexReview?
  @State private var saving = false

  private enum IndexReview: String, Identifiable {
    case rebuild, clear
    var id: String { rawValue }
  }
  private func change(_ op: String, value: Any? = nil) {
    guard !saving else { return }
    saving = true
    store.indexOperation(op, value: value) { saved in
      saving = false
      if saved && op == "index.quota" { editingQuota = false }
    }
  }
  private func openQuota(_ status: HistoryIndexStatus) {
    guard !saving, !editingQuota else { return }
    quota = Int(status.quota / 1_048_576)
    editingQuota = true
  }
  private func cancelQuota() {
    guard !saving else { return }
    editingQuota = false
  }
  private func applyQuota() {
    // 零仅用于自动管理，手动编辑必须先校验再换算，失败时保留原输入。
    guard editingQuota, (1...4096).contains(quota) else { return }
    change("index.quota", value: Int64(quota) * 1_048_576)
  }
  private func row<Control:View>(_ name:String,_ description:String,@ViewBuilder control:()->Control)->some View {
    HStack(spacing:18) {
      VStack(alignment:.leading,spacing:4) {
        Text(name).font(.body.weight(.medium))
        Text(description).font(.callout).foregroundStyle(.secondary)
      }
      Spacer(minLength:14);control()
    }.padding(.horizontal,20).padding(.vertical,12).frame(minHeight:64)
  }
  private func statusText(_ status: HistoryIndexStatus) -> String {
    let prefix = status.paused ? appText("index_settings.paused_196f014b2") : ""
    if !status.available { return prefix + appText("index_settings.index_available_5d09e97c0") }
    if status.fault == 2 { return prefix + appText("index_settings.space_ceiling_full_5a6de9136") }
    if status.fault == 3 { return prefix + appText("index_settings.cache_pending_cleanup_cd20fd29e") }
    if status.fault != 0 { return prefix + appText("index_settings.collapse_finished_adc190fd1") }
    if status.paused { return prefix + appText("index_settings.processed_paragraph_365b5969e", "\(status.pending)") }
    return status.pending>0 ? appText("index_settings.paragraph_pending_resolution_b1d4460be", "\(status.pending)") : appText("index_settings.paragraph_collated_6c8fecf34", "\(status.documents)")
  }
  var body: some View {
    VStack(alignment:.leading,spacing:22) {
      if saving && !editingQuota {
        ProgressView(appText("index_settings.updating_index_settings_6dae0e486"))
      } else if let status=store.indexStatus {
        VStack(spacing:0) {
          row(appText("index_settings.local_chat_index_0b0f75444"),appText("index_settings.end_each_781afb302")) {
            Toggle(appText("index_settings.enable_local_chat_index_3b23b17f0"),isOn:Binding(get:{!status.paused},set:{change("index.pause",value:!$0)}))
              .toggleStyle(.switch).labelsHidden().accessibilityIdentifier("index.enabled")
          }
          Divider()
          row(appText("index_settings.retrieving_range_8d1e6ff11"),appText("index_settings.family_space_contains_only_cle_f3260b24f")) {Text(appText("index_settings.chats_identity_allowed_1a5d4bebd")).foregroundStyle(.secondary)}
          Divider()
          row(appText("index_settings.organisation_cfd7afed0"),appText("index_settings.new_messages_immediately_avail_efefcd8b3")) {
            Text(statusText(status)).foregroundStyle(status.fault != 0 ? Color.orange:.secondary)
              .accessibilityIdentifier("index.status")
          }
        }.background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
        VStack(alignment:.leading,spacing:8) {
          Text(appText("index_settings.storage_processing_5f550c1f0")).font(.headline)
          VStack(spacing:0) {
            row(appText("index_settings.treatment_9e09420bc"),appText("index_settings.keep_chatting_while_indexing_continues_3b404fa4c")) {Text(appText("index_settings.low_priority_backstage_local_b_494db7b95")).foregroundStyle(.secondary)}
            Divider()
            row(appText("index_settings.space_ceiling_0c93557e2"),appText("index_settings.suspends_sorting_04ede9036")) {
              Menu(status.automaticQuota ? appText("index_settings.automanaging_20d770080") : "\(status.quota/1_048_576) MiB") {
                Button(appText("index_settings.automanage_mib_2f92a13a5")) {change("index.quota",value:0)}
                Button(appText("index_settings.custom_capacity_d6099b60e")) { openQuota(status) }
              }.fixedSize().accessibilityIdentifier("index.quota")
            }
            Divider()
            row(appText("index_settings.local_semantic_search_40eb6b951"),appText("index_settings.optional_enhancements_require__3eb739872")) {
              Toggle(appText("index_settings.local_semantic_retrieval_42d8e6628"),isOn:.constant(false)).toggleStyle(.switch).labelsHidden().disabled(true)
            }
          }.background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
        }
        HStack {
          Button(status.paused ? appText("index_settings.keep_working_e4abeb797") : appText("index_settings.pause_cleanup_541465292")) {change("index.pause",value:!status.paused)}
            .accessibilityIdentifier("index.pause")
          Button(appText("index_settings.rebuild_index_4363903c2")){action = .rebuild}.accessibilityIdentifier("index.rebuild")
          Button(appText("index_settings.clear_index_9534b3983")){action = .clear}.accessibilityIdentifier("index.clear")
          Spacer()
          Button(appText("index_settings.search_old_chats_82844e9eb")){
            store.route="search";dismiss()
            if let window=NSApp.windows.first(where:{$0.identifier?.rawValue.contains("workspace")==true}) {window.makeKeyAndOrderFront(nil)}
            else {openWindow(id:"workspace")}
          }.buttonStyle(.borderedProminent)
        }
        Text(appText("index_settings.clearing_index_only_removes_95c5c106b", "\(status.documents)", "\(status.prepared)", "\(ByteCountFormatter.string(fromByteCount:status.bytes,countStyle:.file))"))
          .font(.caption).foregroundStyle(.secondary)
        if status.partial>0 {Text(appText("index_settings.range_candidates_1327ab1a2", "\(status.partial)")).font(.caption).foregroundStyle(.secondary)}
      } else if store.indexWarning.isEmpty {
        ProgressView(appText("index_settings.reading_local_index_8cddaeada"))
      } else if store.indexWarning != store.indexReadFailure {
        Text(store.indexReadFailure).foregroundStyle(.orange)
      }
      if !store.indexWarning.isEmpty {
        HStack {Text(store.indexWarning).foregroundStyle(.orange);Button(appText("extensions.reread_df7392cc9")){store.reloadIndexStatus()}}
      }
    }.disabled(saving).onAppear(perform:store.reloadIndexStatus)
      .onChange(of:store.identityEpoch){_,_ in saving=false;editingQuota=false;quota=64;action=nil}
      .sheet(isPresented:$editingQuota) {
        VStack(alignment:.leading,spacing:14) {
          Text(appText("index_settings.index_space_cap_c8f8c76f6")).font(.title2.weight(.semibold))
          TextField(appText("index_settings.capacity_mib_1657c5b1e"),value:$quota,format:.number).textFieldStyle(.roundedBorder)
          Text(appText("index_settings.allows_set_fb45aad94")).foregroundStyle(.secondary)
          if saving {
            ProgressView(appText("index_settings.saving_index_capacity_5ff6aa55a"))
          } else if !store.indexWarning.isEmpty {
            Text(store.indexWarning).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true)
              .accessibilityIdentifier("index.quota.feedback")
          }
          HStack {
            Button(appText("common.cancel")){ cancelQuota() }
            Spacer()
            Button(appText("index_settings.apply_quota_c586b59ca")){ applyQuota() }.disabled(!(1...4096).contains(quota))
          }
        }.padding(24).frame(width:430)
          .disabled(saving)
          .interactiveDismissDisabled(saving)
      }
      .alert(item:$action) { choice in
        let rebuilding=choice == .rebuild
        return Alert(title:Text(rebuilding ? appText("index_settings.re_establishing_local_search_i_10b36bb29"):appText("index_settings.clear_chat_index_b97c47861")),
          message:Text(rebuilding ? appText("index_settings.original_chats_project_files_a727e9a68") : appText("index_settings.clears_derivative_index_de5ece5df")),
          primaryButton:rebuilding ? .default(Text(appText("index_settings.rebuild_index_9b178a299"))){change("index.rebuild")} : .destructive(Text(appText("index_settings.clear_index_38a69f196"))){change("index.clear")},secondaryButton:.cancel(Text(appText("common.cancel"))))
      }
  }
}
