import AppKit
import SwiftUI
import UserNotifications

private struct ChatBodySizeKey: EnvironmentKey { static let defaultValue = CGFloat(ChatTextSize.standard.points) }
extension EnvironmentValues {
  var chatBodySize: CGFloat {
    get { self[ChatBodySizeKey.self] }
    set { self[ChatBodySizeKey.self] = newValue }
  }
}
struct GeneralSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  var body: some View {
    VStack(alignment: .leading, spacing: 24) {
      settingsGroup("外观与显示") {
        settingsRow("外观", detail: "科技白与科技黑随应用内置。") { ThemePicker().labelsHidden().fixedSize() }
        Divider()
        settingsRow("文字大小") {
          Picker("文字大小", selection: $store.generalPreferences.textSize) {
            ForEach(ChatTextSize.allCases, id: \.self) { Text($0.title).tag($0) }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.text-size")
        }
        Divider()
        settingsRow("语言") { Text("简体中文").foregroundStyle(.secondary) }
      }
      settingsGroup("新聊天权限") {
        settingsRow("当前默认权限", detail: "使用当前身份最后一次在聊天中选择的权限；已有单聊覆盖保持不变。") {
          Text(permissionModeChoices.first { $0.0 == store.generalPreferences.defaultPermissionMode }?.1 ?? "请求批准")
          Button("恢复为请求批准") { store.rememberDefaultPermission("request") }
        }
      }
      settingsGroup("输入与通知") {
        settingsRow("发送消息", detail: "Shift + Return 换行；输入法候选确认不会发送。") {
          Picker("发送消息", selection: $store.generalPreferences.sendKey) {
            ForEach(ChatSendKey.allCases, id: \.self) { Text($0.title).tag($0) }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.send-key")
        }
        Divider()
        settingsRow("聊天回合时限", detail: "默认不设整轮截止；工具仍受自身时限约束，模型仍受连接、首字节及空闲时限约束。停止与取消始终有效。应用于之后在本机手动发送的聊天回合。") {
          Picker("聊天回合时限", selection: $store.generalPreferences.turnTimeout) {
            ForEach(ChatTurnTimeout.allCases, id: \.self) { Text($0.title).tag($0) }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.turn-timeout")
        }
        Divider()
        settingsRow("完成时通知", detail: "应用不在前台时提醒。") {
          Toggle(
            "完成时通知",
            isOn: Binding(
              get: { store.generalPreferences.notifyOnCompletion },
              set: { store.setCompletionNotifications($0) })
          )
          .labelsHidden().toggleStyle(.switch).disabled(store.notificationPending)
          .accessibilityIdentifier("settings.completion-notice")
        }
        if !store.notificationStatus.isEmpty {
          Text(store.notificationStatus).font(.caption).foregroundStyle(.secondary).frame(maxWidth:.infinity,alignment:.leading).padding(.bottom,12)
        }
        Divider()
        settingsRow("显示公开推理摘要", detail: "仅显示服务商返回的可展示内容。") {
          Toggle("显示公开推理摘要", isOn: $store.showReasoning).labelsHidden().toggleStyle(.switch)
            .accessibilityIdentifier("settings.public-reasoning")
        }
        Divider()
        settingsRow("项目仅使用 run_code", detail: "需要启用兼容引擎。项目文件工具由 run_code 调用。") {
          Toggle("项目仅使用 run_code", isOn: $store.generalPreferences.projectPTCOnly)
            .labelsHidden().toggleStyle(.switch).disabled(store.busy)
            .accessibilityIdentifier("settings.project-ptc-only")
        }
        Divider()
        settingsRow("自动处理项目协作消息", detail: "发送后按顺序处理排队的协作回合，直到队列清空或运行停止。") {
          Toggle("自动处理项目协作消息", isOn: $store.generalPreferences.projectInboxAutoTurn)
            .labelsHidden().toggleStyle(.switch).disabled(store.busy)
            .accessibilityIdentifier("settings.project-inbox-auto-turn")
        }
        Divider()
        settingsRow("建议私有 Skill 草稿", detail: "在使用过工具的已完成回合显示建议，点开后由你编辑。") {
          Toggle("建议私有 Skill 草稿", isOn: $store.generalPreferences.suggestSkillDrafts)
            .labelsHidden().toggleStyle(.switch)
            .accessibilityIdentifier("settings.suggest-skill-drafts")
        }
      }
      Text("设置更改自动保存。系统透明度、对比度与动态效果设置会自动遵循。")
        .font(.body).foregroundStyle(.secondary).padding(.horizontal,20).padding(.top,16)
    }.onAppear { store.refreshNotificationStatus() }
  }
  private func settingsGroup<Content: View>(_ title: String, @ViewBuilder content: () -> Content)
    -> some View
  {
    VStack(alignment: .leading, spacing: 12) {
      Text(title).font(.headline.weight(.semibold)).padding(.horizontal,20)
      VStack(spacing:0) {content()}.padding(.horizontal,20).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12))
    }
  }
  private func settingsRow<Control: View>(
    _ title: String, detail: String? = nil, @ViewBuilder control: () -> Control
  ) -> some View {
    HStack(spacing: 24) {
      VStack(alignment: .leading, spacing: 4) {
        Text(title).font(.body.weight(.medium))
        if let detail { Text(detail).font(.callout).foregroundStyle(.secondary) }
      }
      Spacer(minLength: 10)
      control()
    }.padding(.vertical,8).frame(minHeight:48)
  }
}
struct ThemePicker: View {
  @EnvironmentObject var store: WorkspaceStore
  var body: some View {
    Picker(
      "外观",
      selection: Binding(
        get: {
          ["system", "light", "dark"].contains(store.theme)
            || store.installedThemes.contains(where: { $0.id == store.theme })
            ? store.theme : "system"
        }, set: { store.theme = $0 })
    ) {
      Text("跟随系统").tag("system")
      Text("科技白").tag("light")
      Text("科技黑").tag("dark")
      ForEach(store.installedThemes) { Text($0.name).tag($0.id) }
    }.accessibilityIdentifier("settings.theme")
      .onAppear { store.refreshThemes() }
  }
}
extension WorkspaceStore {
  func refreshNotificationStatus() {
    let epoch = identityEpoch
    UNUserNotificationCenter.current().getNotificationSettings { settings in
      let status = settings.authorizationStatus
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch else { return }
        switch status {
        case .denied: self.notificationStatus = "系统通知已关闭，可在系统设置的“通知”中开启 Dunlin Copilot。"
        case .notDetermined: self.notificationStatus = "首次开启时，系统会询问通知权限。"
        default: self.notificationStatus = ""
        }
      }
    }
  }
  func setCompletionNotifications(_ enabled: Bool) {
    notificationRequestID = UUID()
    guard enabled else {
      generalPreferences.notifyOnCompletion = false
      notificationPending = false
      saveSettings()
      return
    }
    let request = notificationRequestID
    let epoch = identityEpoch
    notificationPending = true
    UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .sound]) {
      allowed, error in
      let failed = error != nil
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.notificationRequestID == request else { return }
        self.notificationPending = false
        self.generalPreferences.notifyOnCompletion = allowed && !failed
        self.notificationStatus =
          failed
          ? "无法请求系统通知权限，请稍后重试。"
          : allowed ? "" : "系统未允许通知，可在系统设置的“通知”中开启 Dunlin Copilot。"
        self.saveSettings()
      }
    }
  }
  func notifyCompletion(run: UUID, succeeded: Bool) {
    guard succeeded, generalPreferences.notifyOnCompletion, !NSApp.isActive else { return }
    let epoch = identityEpoch
    UNUserNotificationCenter.current().getNotificationSettings { settings in
      guard
        settings.authorizationStatus == .authorized || settings.authorizationStatus == .provisional
      else { return }
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.generalPreferences.notifyOnCompletion,
          !NSApp.isActive
        else { return }
        let content = UNMutableNotificationContent()
        content.title = "Dunlin Copilot"
        content.body = "本次回复已完成。"
        content.sound = .default
        UNUserNotificationCenter.current().add(
          UNNotificationRequest(
            identifier: "reply." + run.uuidString, content: content, trigger: nil))
      }
    }
  }
}
