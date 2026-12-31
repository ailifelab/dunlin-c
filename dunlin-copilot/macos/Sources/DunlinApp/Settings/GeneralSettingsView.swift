import AppKit
import CDesktop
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
      settingsGroup(appText("general_settings.appearance_display_f9a9ffb5f")) {
        settingsRow(appText("settings.appearance"), detail: appText("general_settings.default_follow_mac_dark_89f47f6e6")) {
          ThemePicker().labelsHidden().fixedSize()
        }
        Divider()
        settingsRow(appText("general_settings.text_size_52826b6a0"), detail: appText("general_settings.also_select_9a69539b9")) {
          Picker(appText("general_settings.text_size_52826b6a0"), selection: $store.generalPreferences.textSize) {
            ForEach(ChatTextSize.allCases, id: \.self) { Text($0.title).tag($0) }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.text-size")
        }
        Divider()
        settingsRow(appText("settings.language"), detail: appText("settings.language_help")) {
          Picker(appText("settings.language"), selection: $store.generalPreferences.language) {
            Text(appText("settings.system")).tag("system")
            ForEach(AppLanguage.choices, id: \.code) { item in
              Text(verbatim: item.name).tag(item.code)
            }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.language")
        }
      }
      settingsGroup(appText("general_settings.chat_permissions_b4fa71731")) {
        settingsRow(appText("general_settings.default_permissions_501d0ddec"), detail: appText("general_settings.upon_resumption_new_chats_3d3223af8"),
          hint: appText("general_settings.selecting_permissions_next_af1e4d618")) {
          Text(permissionModeChoices.first { $0.0 == store.generalPreferences.defaultPermissionMode }?.1 ?? appText("common.request"))
          Button(appText("general_settings.resume_request_granted_dd6c495f2")) { store.rememberDefaultPermission("request") }
            .disabled(store.generalPreferences.defaultPermissionMode == "request")
            .accessibilityIdentifier("settings.reset-default-permission")
        }
      }
      settingsGroup(appText("general_settings.enter_notification_407a0f74e")) {
        settingsRow(appText("general_settings.send_message_008814832"), detail: appText("general_settings.default_send_return_e47718a52"),
          hint: appText("general_settings.select_unk_return_send_a4ff1fae7")) {
          Picker(appText("general_settings.send_message_008814832"), selection: $store.generalPreferences.sendKey) {
            ForEach(ChatSendKey.allCases, id: \.self) { Text($0.title).tag($0) }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.send-key")
        }
        Divider()
        settingsRow(appText("general_settings.chat_round_time_d7230dc8c"), detail: appText("general_settings.default_does_limit_eae6e4d1c"),
          hint: appText("general_settings.model_sets_separate_time_c11c38f1e")) {
          Picker(appText("general_settings.chat_round_time_d7230dc8c"), selection: $store.generalPreferences.turnTimeout) {
            ForEach(ChatTurnTimeout.allCases, id: \.self) { Text($0.title).tag($0) }
          }.labelsHidden().fixedSize().accessibilityIdentifier("settings.turn-timeout")
        }
        Divider()
        settingsRow(appText("general_settings.notification_completion_5d63cd5d4"), detail: appText("general_settings.default_closes_apply_6d858f757"),
          hint: appText("general_settings.need_allow_fb3803ebc")) {
          Toggle(
            appText("general_settings.notification_completion_5d63cd5d4"),
            isOn: Binding(
              get: { store.generalPreferences.notifyOnCompletion },
              set: { store.setCompletionNotifications($0) })
          )
          .labelsHidden().toggleStyle(.switch).disabled(store.notificationPending)
          .accessibilityIdentifier("settings.completion-notice")
        }
        if !store.notificationStatusKey.isEmpty {
          Text(appText(store.notificationStatusKey)).font(.caption).foregroundStyle(.secondary).frame(maxWidth:.infinity,alignment:.leading).padding(.bottom,12)
        }
        Divider()
        settingsRow(appText("general_settings.show_summary_public_reasoning_4f8280b71"), detail: appText("general_settings.default_closes_open_displays_a656b7426"),
          hint: appText("general_settings.change_only_display_421887858")) {
          Toggle(appText("general_settings.show_summary_public_reasoning_4f8280b71"), isOn: $store.showReasoning).labelsHidden().toggleStyle(.switch)
            .accessibilityIdentifier("settings.public-reasoning")
        }
      }
      settingsGroup(appText("general_settings.project_collaboration_1e9ae4f09")) {
        settingsRow(appText("general_settings.run_code_only_ff453691b"), detail: appText("general_settings.default_closes_enables_model_4dc0ad63e"),
          hint: appText("general_settings.enabled_project_chat_90c062554")) {
          Toggle(appText("general_settings.run_code_only_ff453691b"), isOn: $store.generalPreferences.projectPTCOnly)
            .labelsHidden().toggleStyle(.switch).disabled(store.busy)
            .accessibilityIdentifier("settings.project-ptc-only")
        }
        Divider()
        settingsRow(appText("general_settings.automatically_process_project__25a3b6de5"), detail: appText("general_settings.default_closes_open_249c0e708"),
          hint: appText("general_settings.next_round_may_continue_e132206d0")) {
          Toggle(appText("general_settings.automatically_process_project__25a3b6de5"), isOn: $store.generalPreferences.projectInboxAutoTurn)
            .labelsHidden().toggleStyle(.switch).disabled(store.busy)
            .accessibilityIdentifier("settings.project-inbox-auto-turn")
        }
        Divider()
        settingsRow(appText("general_settings.proposed_private_skill_draft_c96ce3282"), detail: appText("general_settings.default_closes_startup_09a3e2654"),
          hint: appText("general_settings.shows_recommendations_only_com_c139499d4")) {
          Toggle(appText("general_settings.proposed_private_skill_draft_c96ce3282"), isOn: $store.generalPreferences.suggestSkillDrafts)
            .labelsHidden().toggleStyle(.switch)
            .accessibilityIdentifier("settings.suggest-skill-drafts")
        }
      }
      PreferenceReadback(snapshot: .general(store.generalPreferences, store.theme, store.showReasoning),
        hint: appText("general_settings.only_check_appearance_0b7b94e2e"))
        .padding(.horizontal, 20)
      Text(appText("general_settings.changes_automatically_saved_f20f778b4"))
        .font(.body).foregroundStyle(.secondary).padding(.horizontal,20).padding(.top,16)
    }.onAppear { store.refreshNotificationStatus() }
  }
  private func settingsGroup<Content: View>(_ title: String, @ViewBuilder content: () -> Content)
    -> some View
  {
    VStack(alignment: .leading, spacing: 12) {
      Text(title).font(.headline.weight(.semibold)).padding(.horizontal,20).accessibilityAddTraits(.isHeader)
      VStack(spacing:0) {content()}.padding(.horizontal,20).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12))
    }
  }
  private func settingsRow<Control: View>(
    _ title: String, detail: String? = nil, hint: String? = nil, @ViewBuilder control: () -> Control
  ) -> some View {
    let help = hint ?? detail ?? title
    return HStack(spacing: 24) {
      VStack(alignment: .leading, spacing: 4) {
        Text(title).font(.body.weight(.medium))
        if let detail { Text(detail).font(.callout).foregroundStyle(.secondary) }
      }.help(help)
      Spacer(minLength: 10)
      control().help(help).accessibilityHint(help)
    }.padding(.vertical,8).frame(minHeight:48)
  }
}
struct ThemePicker: View {
  @EnvironmentObject var store: WorkspaceStore
  var body: some View {
    Picker(
      appText("settings.appearance"),
      selection: Binding(
        get: {
          ["system", "light", "dark"].contains(store.theme)
            || store.installedThemes.contains(where: { $0.id == store.theme })
            ? store.theme : "system"
        }, set: { store.theme = $0 })
    ) {
      Text(appText("settings.system")).tag("system")
      Text(appText("appearance.science_technology_84cc442dd")).tag("light")
      Text(appText("appearance.technology_black_5f4eaeb0b")).tag("dark")
      ForEach(store.installedThemes) { Text($0.name).tag($0.id) }
    }.accessibilityIdentifier("settings.theme")
      .onAppear { store.refreshThemes() }
  }
}
extension WorkspaceStore {
  func refreshNotificationStatus() {
    // 系统授权框尚未返回时，页面重开不能替换正在等待的授权回执。
    guard !notificationPending else { return }
    let request = UUID()
    notificationRequestID = request
    let epoch = identityEpoch
    UNUserNotificationCenter.current().getNotificationSettings { settings in
      let status = settings.authorizationStatus
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.notificationRequestID == request else { return }
        switch status {
        case .denied: self.notificationStatusKey = "general_settings.system_notification_closed_cc52ccc54"
        case .notDetermined: self.notificationStatusKey = "general_settings.system_asks_notice_b53385f9c"
        default: self.notificationStatusKey = ""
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
        self.notificationStatusKey =
          failed
          ? "general_settings.system_requested_f5ef74032"
          : allowed ? "" : "general_settings.system_does_allow_cf719944c"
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
        content.body = appText("general_settings.response_completed_407b69f6a")
        content.sound = .default
        UNUserNotificationCenter.current().add(
          UNNotificationRequest(
            identifier: "reply." + run.uuidString, content: content, trigger: nil))
      }
    }
  }
}

// 只核对当前页的普通选项。按应用启动时的解码规则处理旧版缺省值，结果只显示字段名。
enum PreferenceSnapshot: Equatable {
  case general(GeneralPreferences, String, Bool)
  case context(ContextPreferences)

  func differences(in data: Data) -> [String]? {
    guard let saved = try? JSONDecoder().decode(DesktopSettings.self, from: data) else { return nil }
    var names: [String] = []
    switch self {
    case let .general(current, theme, reasoning):
      let disk = saved.general ?? GeneralPreferences()
      if theme != saved.theme { names.append(appText("settings.appearance")) }
      if current.defaultPermissionMode != disk.defaultPermissionMode { names.append(appText("general_settings.new_chat_default_78714f8ad")) }
      if current.language != disk.language { names.append(appText("settings.language")) }
      if current.textSize != disk.textSize { names.append(appText("general_settings.text_size_52826b6a0")) }
      if current.sendKey != disk.sendKey { names.append(appText("general_settings.send_message_008814832")) }
      if current.turnTimeout != disk.turnTimeout { names.append(appText("general_settings.chat_round_time_d7230dc8c")) }
      if current.notifyOnCompletion != disk.notifyOnCompletion { names.append(appText("general_settings.notification_completion_5d63cd5d4")) }
      if reasoning != saved.showReasoning { names.append(appText("general_settings.show_summary_public_reasoning_4f8280b71")) }
      if current.projectPTCOnly != disk.projectPTCOnly { names.append(appText("general_settings.run_code_only_ff453691b")) }
      if current.projectInboxAutoTurn != disk.projectInboxAutoTurn { names.append(appText("general_settings.automatically_process_project__25a3b6de5")) }
      if current.suggestSkillDrafts != disk.suggestSkillDrafts { names.append(appText("general_settings.proposed_private_skill_draft_c96ce3282")) }
    case let .context(current):
      let disk = saved.context ?? ContextPreferences()
      if current.automatic != disk.automatic { names.append(appText("context_settings.auto_compression_5c8f67f07")) }
      if current.strategy != disk.strategy { names.append(appText("context_settings.default_policy_8088cc83b")) }
      if current.threshold != disk.threshold { names.append(appText("general_settings.trigger_threshold_aaae14201")) }
      if current.retainTurns != disk.retainTurns { names.append(appText("general_settings.retain_rotations_38a50fdc4")) }
      if (current.retainCompleteTurns == true) != (disk.retainCompleteTurns == true) { names.append(appText("general_settings.original_retention_mode_cbdadce93")) }
      if current.retainRatio != disk.retainRatio { names.append(appText("general_settings.retention_ratio_original_e51f310a2")) }
      if current.headroomTokens != disk.headroomTokens { names.append(appText("general_settings.collate_balance_1961a102c")) }
      if current.summaryOutput != disk.summaryOutput { names.append(appText("general_settings.summary_length_upper_limit_a85f283b0")) }
      if (current.shortenToolOutput == true) != (disk.shortenToolOutput == true) { names.append(appText("context_settings.shorten_too_long_tool_output_e86ae1071")) }
      if (current.omitHistoryImages == true) != (disk.omitHistoryImages == true) { names.append(appText("context_settings.remove_history_picture_content_70103233e")) }
    }
    return names
  }

  func read(in directory: URL) -> [String]? {
    // 与启动及换身份共用旧版格式识别。核对时缺失文件不能伪装成已保存的默认值。
    guard let saved = dc_read_macos_preferences(directory.path, 1) else { return nil }
    defer { dc_free(saved) }
    return differences(in: Data(String(cString: saved).utf8))
  }
}

struct PreferenceReadback: View {
  @EnvironmentObject private var store: WorkspaceStore
  let snapshot: PreferenceSnapshot
  let hint: String
  @State private var request: UUID?
  @State private var result = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      Button(request == nil ? appText("general_settings.check_saved_settings_3953fde92") : appText("general_settings.checking_9f7698381"), action: check)
        .disabled(request != nil || !canRead)
        .help(hint).accessibilityHint(hint).accessibilityIdentifier("settings.verify")
      if !result.isEmpty {
        Text(result).font(.callout).accessibilityIdentifier("settings.verify.result")
      }
    }
    .onChange(of: snapshot) { clear() }
    .onChange(of: store.identityEpoch) { clear() }
    .onChange(of: canRead) { clear() }
    .onDisappear { clear() }
  }

  private var canRead: Bool {
    store.handle != nil && store.pendingIdentitySwitch == nil && !store.guestLocked
  }

  private func clear() {
    request = nil
    result = ""
  }

  private func check() {
    guard request == nil, canRead else { return }
    let id = UUID(), epoch = store.identityEpoch, directory = store.directory
    request = id
    result = ""
    store.queue.async { [snapshot] in
      let changes = snapshot.read(in: directory)
      DispatchQueue.main.async {
        guard request == id else { return }
        request = nil
        guard epoch == store.identityEpoch, directory == store.directory,
              canRead else { return }
        guard let changes else {
          result = appText("general_settings.check_saved_1f4a230b0")
          return
        }
        result = changes.isEmpty ? appText("general_settings.checked_options_checked_ac0918315")
          : appText("general_settings.following_items_d5ac8371b") + changes.joined(separator: appText("common.list_separator"))
      }
    }
  }
}
