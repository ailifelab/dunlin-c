import CDesktop
import SwiftUI

// 只让保存回执描述刚写入的版本。重新进入页面时，设置记录不能证明钥匙串或网络可用。
private struct WebSearchUpdate {
  let status: dc_web_search_save_status
  let previousRevision: Int64
  let removing: Bool

  var readFailure: String {
    switch status {
    case DC_WEB_SEARCH_SAVED:
      return removing ? appText("web_search_settings.disable_request_succeeded_current_statu_242792d0f")
        : appText("web_search_settings.saving_request_successful_b7f29e923")
    case DC_WEB_SEARCH_STALE:
      return appText("web_search_settings.settings_changed_092315296")
    default:
      return removing ? appText("web_search_settings.couldnt_disable_status_unavailable_relo_547d5b04c")
        : appText("web_search_settings.save_failed_read_43943934f")
    }
  }

  func message(for current: dc_web_search_settings) -> String {
    switch status {
    case DC_WEB_SEARCH_SAVED:
      guard current.revision > 0, current.revision - 1 == previousRevision,
        (current.enabled == 0) == removing else { return appText("web_search_settings.settings_changed_check_6073937d6") }
      return removing ? appText("web_search_settings.disabled_adeb0212a") : appText("mcpsettings.saved_key_string_3852ea9b4")
    case DC_WEB_SEARCH_STALE: return appText("web_search_settings.settings_changed_f9b216a9a")
    default: return appText("web_search_settings.couldnt_update_web_search_settings_f0e90d093")
    }
  }
}

struct WebSearchSettingsView: View {
  @EnvironmentObject private var store: WorkspaceStore
  @State private var settings: dc_web_search_settings?
  @State private var key = ""
  @State private var message = ""
  @State private var working = false
  @State private var readID = UUID()
  @State private var pendingUpdate: WebSearchUpdate?

  private var hasSavedConfiguration: Bool {
    guard let settings else { return false }
    return settings.enabled != 0 && settings.revision > 0
  }

  private var keyHint: String {
    hasSavedConfiguration ? appText("web_search_settings.only_fill_changing_keys_16da82213") : appText("web_search_settings.enter_exa_api_key_4981602d8")
  }

  private var configurationHint: String? {
    guard hasSavedConfiguration else { return nil }
    // 更换失败时仍可能有旧配置，不能把它描述成本次保存成功。
    return message.isEmpty ? appText("web_search_settings.configure_saved_page_does_a25216f7e") : appText("web_search_settings.page_does_verify_264ded30f")
  }

  var body: some View {
    SettingsPanel("Exa") {
      if working {
        Text(appText("web_search_settings.updating_web_search_settings_af09cab67"))
      } else if let settings {
        Text(settings.enabled != 0 ? appText("web_search_settings.web_search_enabled_848ffb0ad") : appText("web_search_settings.web_search_enabled_3f8782cf6"))
          .accessibilityIdentifier("web-search.status")
        if let configurationHint {
          Text(configurationHint).font(.callout).foregroundStyle(.secondary)
            .accessibilityIdentifier("web-search.configuration")
        }
        if settings.pending_cleanup != 0 {
          Text(appText("web_search_settings.there_disabled_certificates_pe_8d8237d13"))
        }
      } else if message.isEmpty {
        Text(appText("web_search_settings.reading_web_search_settings_ede1ccd71"))
      }
      if !canMigrateCredentialForCommand() {
        Text(appText("web_search_settings.application_lacks_shared_74924d87c"))
      } else if settings != nil && !working {
        HStack {
          Text(appText("common.model_api_key"))
          Spacer()
          SecureField(appText("web_search_settings.exa_api_key_78e69e600"), text: $key, prompt: Text(keyHint))
            .labelsHidden().textFieldStyle(.roundedBorder)
            .frame(maxWidth: 360)
            .help(keyHint).accessibilityHint(Text(keyHint))
            .accessibilityIdentifier("web-search.key")
        }
        HStack {
          Spacer()
          Button(appText("web_search_settings.save_enable_8e3f6f877")) { update(key) }
            .disabled(key.isEmpty)
            .help(appText("web_search_settings.place_key_key_d671fed72"))
            .accessibilityIdentifier("web-search.save")
          if hasSavedConfiguration {
            Button(appText("web_search_settings.check_saved_keys_033bb3183"), action: checkCredential)
              .disabled(!key.isEmpty)
              .help(appText("web_search_settings.only_key_09f166768"))
              .accessibilityIdentifier("web-search.check")
          }
          if let settings, settings.enabled != 0 || settings.pending_cleanup != 0 {
            Button(appText("web_search_settings.disable_remove_certificates_e9c075d05"), role: .destructive) { update(nil) }
              .help(appText("web_search_settings.disables_search_e96b9041d"))
              .accessibilityIdentifier("web-search.remove")
          }
        }
        .disabled(store.busy || working || settings == nil)
      }
      if !message.isEmpty { Text(message).accessibilityIdentifier("web-search.result") }
      if !working && settings == nil && !message.isEmpty {
        Button(appText("extensions.reread_df7392cc9")) { refresh() }
          .help(appText("web_search_settings.read_only_local_configuration_c9fe7486f"))
          .accessibilityIdentifier("web-search.retry")
      }
    }
    .onAppear { refresh() }
    .onDisappear { key = "" }
    .onChange(of: store.identityEpoch) {
      key = ""
      message = ""
      settings = nil
      pendingUpdate = nil
      working = false
      refresh()
    }
  }

  // 只读取不含凭据的配置。页面刷新和主动检查后的版本核对使用相同的有效性判定。
  private nonisolated static func readConfiguration(_ handle: NativeStoreReference) -> dc_web_search_settings? {
    var value = dc_web_search_settings()
    guard dc_web_search_get_settings(handle.raw, &value) != 0, value.revision >= 0,
          value.enabled == 0 || (value.enabled == 1 && value.revision > 0) else { return nil }
    return value
  }

  private func checkCredential() {
    guard !working, !store.busy, key.isEmpty, hasSavedConfiguration,
          let handle = store.handle, let revision = settings?.revision else { return }
    let epoch = store.identityEpoch
    let request = UUID()
    readID = request
    working = true
    message = ""
    store.queue.async {
      let readable = dc_web_search_check_credential(handle.raw, revision) != 0
      let current = Self.readConfiguration(handle)
      let same = current?.revision == revision && current?.enabled == 1
      DispatchQueue.main.async {
        guard epoch == store.identityEpoch, readID == request else { return }
        working = false
        // 只给用户刚才点选的配置显示结果，过期后仅重取配置，不自动再读密钥。
        guard same, settings?.revision == revision else { refresh(); return }
        message = readable ? appText("web_search_settings.locally_available_2d5042cc9") : appText("web_search_settings.couldnt_read_valid_local_credentials_8b026a23c")
      }
    }
  }

  private func refresh() {
    guard !working else { return }
    let request = UUID()
    readID = request
    settings = nil
    message = ""
    let failure = pendingUpdate?.readFailure ?? appText("web_search_settings.couldnt_read_web_search_settings_446f407f4")
    guard let handle = store.handle else {
      message = failure
      return
    }
    let epoch = store.identityEpoch
    store.queue.async {
      let result = Self.readConfiguration(handle)
      DispatchQueue.main.async {
        guard epoch == store.identityEpoch, readID == request else { return }
        guard let result else {
          message = failure
          return
        }
        settings = result
        message = pendingUpdate?.message(for: result) ?? ""
        pendingUpdate = nil
      }
    }
  }

  private func update(_ secret: String?) {
    guard let handle = store.handle, let revision = settings?.revision, !store.busy, !working else { return }
    key = ""
    if secret?.utf8.contains(0) == true {
      message = appText("web_search_settings.key_format_invalid_dc06c281d")
      return
    }
    working = true
    message = ""
    let epoch = store.identityEpoch
    let removing = secret == nil
    store.queue.async {
      let status = dc_web_search_save_settings(handle.raw, revision, secret)
      DispatchQueue.main.async {
        guard epoch == store.identityEpoch else { return }
        working = false
        // 回读失败时只保留本次写入的回执，重新读取不需要密钥，也不能重放写入。
        pendingUpdate = WebSearchUpdate(status: status, previousRevision: revision, removing: removing)
        refresh()
      }
    }
  }
}
