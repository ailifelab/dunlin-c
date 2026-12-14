import CDesktop
import SwiftUI

struct WebSearchSettingsView: View {
  @EnvironmentObject private var store: WorkspaceStore
  @State private var settings: dc_web_search_settings?
  @State private var key = ""
  @State private var message = ""
  @State private var working = false

  var body: some View {
    SettingsPanel("Exa") {
      if let settings {
        Text(settings.enabled != 0 ? "网页搜索已启用" : "网页搜索未启用")
          .accessibilityIdentifier("web-search.status")
        if settings.pending_cleanup != 0 {
          Text("有已停用的凭据待从钥匙串清理。")
        }
      }
      if !canMigrateCredentialForCommand() {
        Text("当前应用缺少共享钥匙串权限。")
      } else {
        HStack {
          Text("API 密钥")
          Spacer()
          SecureField("Exa API 密钥", text: $key)
            .labelsHidden().textFieldStyle(.roundedBorder)
            .frame(maxWidth: 360)
            .accessibilityIdentifier("web-search.key")
        }
        HStack {
          Spacer()
          Button("保存并启用") { update(key) }
            .disabled(key.isEmpty)
            .accessibilityIdentifier("web-search.save")
          if let settings, settings.enabled != 0 || settings.pending_cleanup != 0 {
            Button("停用并移除凭据", role: .destructive) { update(nil) }
              .accessibilityIdentifier("web-search.remove")
          }
        }
        .disabled(store.busy || working || settings == nil)
      }
      if !message.isEmpty { Text(message).accessibilityIdentifier("web-search.result") }
    }
    .onAppear { refresh() }
    .onChange(of: store.identityEpoch) {
      key = ""
      message = ""
      settings = nil
      working = false
      refresh()
    }
  }

  private func refresh() {
    guard let handle = store.handle else { return }
    let epoch = store.identityEpoch
    store.queue.async {
      var value = dc_web_search_settings()
      let ok = dc_web_search_get_settings(handle.raw, &value) != 0
      let result = value
      DispatchQueue.main.async {
        guard epoch == store.identityEpoch else { return }
        settings = ok ? result : nil
        if !ok { message = "无法读取网页搜索设置。" }
      }
    }
  }

  private func update(_ secret: String?) {
    guard let handle = store.handle, let revision = settings?.revision, !store.busy else { return }
    if secret?.utf8.contains(0) == true {
      message = "密钥格式无效。"
      return
    }
    working = true
    key = ""
    let epoch = store.identityEpoch
    let removing = secret == nil
    store.queue.async {
      let status = dc_web_search_save_settings(handle.raw, revision, secret)
      DispatchQueue.main.async {
        guard epoch == store.identityEpoch else { return }
        working = false
        switch status {
        case DC_WEB_SEARCH_SAVED: message = removing ? "已停用。" : "已保存到钥匙串。"
        case DC_WEB_SEARCH_STALE: message = "设置已变更，请重试。"
        default: message = "无法更新网页搜索设置，请检查密钥和钥匙串。"
        }
        refresh()
      }
    }
  }
}
