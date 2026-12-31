import SwiftUI

private struct RegisteredRemoteHost: Codable, Identifiable {
  var id: String { name }
  var name: String
  var host: String
  var port: Int
  var user: String
  var identity: String
  var known_hosts: String
  var revision: Int64
}

private struct RemoteHostDraft: Identifiable {
  let id = UUID()
  let epoch: Int64
  let revision: Int64
  var name: String
  var host: String
  var port: String
  var user: String
  var identity: String
  var knownHosts: String

  init(_ value: RegisteredRemoteHost? = nil, epoch: Int64) {
    self.epoch = epoch
    revision = value?.revision ?? 0
    name = value?.name ?? ""
    host = value?.host ?? ""
    port = String(value?.port ?? 22)
    user = value?.user ?? ""
    identity = value?.identity ?? ""
    knownHosts = value?.known_hosts ?? ""
  }

  var validationIssue: String? {
    if name.isEmpty || host.isEmpty || user.isEmpty || identity.isEmpty || knownHosts.isEmpty {
      return appText("remote_hosts_settings.fill_name_9f4c0e4ea")
    }
    if name.utf8.count > 64 || name.hasPrefix("-") ||
        !name.utf8.allSatisfy({ "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-".utf8.contains($0) }) {
      return appText("remote_hosts_settings.name_limits_letters_numbers_07c6e7cf0")
    }
    if host.contains("@") || host.hasPrefix("-") || host.contains(where: \.isWhitespace) {
      return appText("remote_hosts_settings.host_only_fills_1e7b2880f")
    }
    guard let number = Int(port), (1...65535).contains(number) else { return appText("remote_hosts_settings.port_must_5c1fa8fe4") }
    if !identity.hasPrefix("/") || !knownHosts.hasPrefix("/") {
      return appText("remote_hosts_settings.fill_out_absolute_2b4178a67")
    }
    return nil
  }

  // 界面只检查常见输入错误，目标合法性和版本冲突仍由 C 存储层裁定。
  func saveRequest(for currentEpoch: Int64) -> [String: Any]? {
    guard currentEpoch == epoch, validationIssue == nil, let number = Int(port) else { return nil }
    let fields: [String: Any] = ["name": name, "host": host, "port": number, "user": user,
                                 "identity": identity, "known_hosts": knownHosts]
    return ["op": "remote_hosts.save", "host": fields, "expectedRevision": revision]
  }
}

private struct RemoteHostCatalog {
  private static let pageSize = 8
  private(set) var hosts: [RegisteredRemoteHost] = []
  private(set) var page = 0
  var query = "" { didSet { page = 0 } }
  private var matches: [RegisteredRemoteHost] {
    let term = query.trimmingCharacters(in: .whitespacesAndNewlines)
    return term.isEmpty ? hosts : hosts.filter { $0.name.localizedCaseInsensitiveContains(term) }
  }
  var lastPage: Int { max(0, matches.count - 1) / Self.pageSize }
  var visible: ArraySlice<RegisteredRemoteHost> {
    matches.dropFirst(page * Self.pageSize).prefix(Self.pageSize)
  }
  mutating func show(_ index: Int) { page = min(lastPage, max(0, index)) }
  mutating func replace(_ rows: [RegisteredRemoteHost], focus: String?) {
    hosts = rows
    if focus != nil { query = "" }
    if let focus, let index = hosts.firstIndex(where: { $0.name == focus }) {
      show(index / Self.pageSize)
    } else { show(page) }
  }
}

private func remoteHostIssue(_ code: String?) -> String {
  switch code {
  case "remote host changed; reload before saving":
    return appText("remote_hosts_settings.name_already_exists_4e5792358")
  case "remote host limit128 reached": return appText("remote_hosts_settings.register_maximum_hosts_bae0352a0")
  case "remote host settings busy": return appText("remote_hosts_settings.host_setting_busy_2e686aa29")
  case "remote host in use": return appText("remote_hosts_settings.local_tasks_still_registered_9db5e61c4")
  case "remote host usage unavailable": return appText("remote_hosts_settings.couldnt_verify_local_task_references_fc0e8cd6c")
  case "remote host storage unavailable", "remote host read failed", "remote host settings write failed":
    return appText("remote_hosts_settings.cant_read_write_host_settings_2c1e93957")
  default: return appText("remote_hosts_settings.operation_complete_ce95fd7e4")
  }
}

struct RemoteHostsSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var catalog = RemoteHostCatalog()
  @State private var loadedEpoch: Int64?
  @State private var editor: RemoteHostDraft?
  @State private var removal: RegisteredRemoteHost?
  @State private var working = false
  @State private var issue = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      HStack {
        Text(appText("remote_hosts_settings.registered_host_abce548a3", "\(catalog.hosts.count)")).font(.headline).accessibilityAddTraits(.isHeader)
        if working { ProgressView().controlSize(.small) }
        Spacer()
        Button(appText("common.refresh")) { load() }
          .help(appText("remote_hosts_settings.rereads_registration_informati_95aef8e2b"))
          .accessibilityIdentifier("remote-host.refresh")
        Button(appText("remote_hosts_settings.add_remote_host_3ad41e148"), systemImage: "plus") {
          editor = RemoteHostDraft(epoch: store.identityEpoch)
        }.disabled(loadedEpoch != store.identityEpoch || catalog.hosts.count >= 128)
          .help(appText("remote_hosts_settings.registers_ssh_target_daf750dae"))
          .accessibilityIdentifier("remote-host.add")
      }
      if !issue.isEmpty {
        Text(issue).textSelection(.enabled).accessibilityIdentifier("remote-host.issue")
      }
      if catalog.hosts.count >= 128 {
        Text(appText("remote_hosts_settings.register_maximum_hosts_bae0352a0")).foregroundStyle(.secondary)
      }
      if !catalog.hosts.isEmpty && loadedEpoch == store.identityEpoch {
        HStack {
          TextField(appText("remote_hosts_settings.find_registered_name_6b2f12562"), text: $catalog.query).textFieldStyle(.roundedBorder)
            .help(appText("remote_hosts_settings.searches_names_all_baa9e3940"))
            .accessibilityIdentifier("remote-host.search")
          if !catalog.query.isEmpty {
            Button(appText("grant.clear_filter_657d9cbf4")) { catalog.query = "" }.help(appText("remote_hosts_settings.re_show_all_registrations_do_9348c2a6f"))
          }
        }
      }
      if catalog.hosts.isEmpty && loadedEpoch == store.identityEpoch {
        Text(appText("remote_hosts_settings.host_yet_cb3eff49e")).foregroundStyle(.secondary)
      } else if loadedEpoch == store.identityEpoch && catalog.visible.isEmpty {
        Text(appText("remote_hosts_settings.matching_registration_name_757c96398")).foregroundStyle(.secondary)
      } else if loadedEpoch == store.identityEpoch {
        ForEach(catalog.visible) { value in
          VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 12) {
              VStack(alignment: .leading, spacing: 4) {
                Text(value.name).font(.headline)
                // 端口是连接地址的一部分，不能按本地区域插入千位分隔符。
                Text(verbatim: "\(value.user)@\(value.host):\(value.port)").foregroundStyle(.secondary)
                  .lineLimit(1).truncationMode(.middle).textSelection(.enabled)
              }
              Spacer()
              Button(appText("agent_collaboration.edit_051836569")) { editor = RemoteHostDraft(value, epoch: store.identityEpoch) }
                .accessibilityLabel(appText("remote_hosts_settings.edit_host_243266d0d", "\(value.name)")).accessibilityIdentifier("remote-host.edit.\(value.name)")
                .help(appText("remote_hosts_settings.edits_address_login_user_e2a9d321e", "\(value.name)"))
              Button(appText("remote_hosts_settings.remove_0731bbf6a"), role: .destructive) { removal = value }
                .accessibilityLabel(appText("remote_hosts_settings.remove_host_172eb2b43", "\(value.name)")).accessibilityIdentifier("remote-host.remove.\(value.name)")
                .help(appText("remote_hosts_settings.only_delete_register_92fc3b6a4"))
            }
            DisclosureGroup(appText("remote_hosts_settings.registration_details_2728d5168")) {
              LabeledContent(appText("remote_hosts_settings.host_e87d9f23a"), value: value.host)
              LabeledContent(appText("remote_hosts_settings.ssh_port_1c22cc57a"), value: String(value.port))
              LabeledContent(appText("common.user"), value: value.user)
              LabeledContent(appText("remote_hosts_settings.private_key_path_366ed8217"), value: value.identity)
              LabeledContent(appText("remote_hosts_settings.known_hosts_path_bfd7ca692"), value: value.known_hosts)
              LabeledContent(appText("remote_hosts_settings.registered_version_15ec2b654"), value: String(value.revision))
            }
            .id(value.revision).textSelection(.enabled)
            .help(appText("remote_hosts_settings.viewes_address_b2584615f"))
            .accessibilityIdentifier("remote-host.details.\(value.name)")
          }.padding(14).background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
            .disabled(loadedEpoch != store.identityEpoch)
        }
      }
      if loadedEpoch == store.identityEpoch && catalog.lastPage > 0 {
        HStack {
          Spacer()
          Button(appText("common.previous")) { catalog.show(catalog.page - 1) }
            .disabled(catalog.page == 0).accessibilityIdentifier("remote-host.previous")
          Text("\(catalog.page + 1) / \(catalog.lastPage + 1)").monospacedDigit()
            .accessibilityLabel(appText("remote_hosts_settings.page_totalling_d5e85866b", "\(catalog.page + 1)", "\(catalog.lastPage + 1)"))
          Button(appText("common.next")) { catalog.show(catalog.page + 1) }
            .disabled(catalog.page == catalog.lastPage).accessibilityIdentifier("remote-host.next")
        }
      }
      Text(appText("remote_hosts_settings.ssh_exec_only_selects_0c6281ef0"))
        .font(.callout).foregroundStyle(.secondary)
    }
    .disabled(working || store.busy || !store.configurationReady)
    .onAppear { load() }
    .onChange(of: store.identityEpoch) { _, _ in
      editor = nil
      removal = nil
      catalog = RemoteHostCatalog()
      loadedEpoch = nil
      working = false
      load()
    }
    .sheet(item: $editor) { draft in
      RemoteHostEditor(draft: draft) { value in
        editor = nil
        load(focus: value.name, feedback: appText("remote_hosts_settings.saved_only_identity_available_93d4a2527", "\(value.name)"))
      }.settingsSheetSurface(store)
    }
    .confirmationDialog(appText("remote_hosts_settings.remove_remote_host_63b2888f0"), isPresented: Binding(
      get: { removal != nil }, set: { if !$0 { removal = nil } }), presenting: removal
    ) { value in
      Button(appText("remote_hosts_settings.remove_registration_a748de884"), role: .destructive) { remove(value) }
        .accessibilityIdentifier("remote-host.confirm-remove")
      Button(appText("common.cancel"), role: .cancel) {}
    } message: { value in
      Text(appText("remote_hosts_settings.removes_identity_e5585a6b8", "\(value.name)"))
    }
  }

  private func load(focus: String? = nil, feedback: String = "") {
    guard !working else { return }
    working = true
    issue = ""
    let epoch = store.identityEpoch
    store.workspaceRequest(["op": "remote_hosts.list"], as: [RegisteredRemoteHost].self) { reply in
      guard store.identityEpoch == epoch else { return }
      working = false
      guard reply.ok, let rows = reply.data else {
        loadedEpoch = nil
        catalog = RemoteHostCatalog()
        issue = feedback + appText("remote_hosts_settings.couldnt_load_latest_host_list_3eef9c981")
        return
      }
      loadedEpoch = epoch
      catalog.replace(rows, focus: focus)
      issue = feedback
    }
  }

  private func remove(_ value: RegisteredRemoteHost) {
    guard loadedEpoch == store.identityEpoch, !working, !store.busy, store.configurationReady else { return }
    working = true
    store.workspaceRequest(["op": "remote_hosts.remove", "name": value.name,
                            "expectedRevision": value.revision], as: NoData.self) { reply in
      working = false
      if reply.ok { load(feedback: appText("remote_hosts_settings.get_folder_27fc36b0d", "\(value.name)")) }
      else { issue = remoteHostIssue(reply.error) }
    }
  }
}

private struct RemoteHostEditor: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State var draft: RemoteHostDraft
  let saved: (RegisteredRemoteHost) -> Void
  @State private var working = false
  @State private var issue = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text(draft.revision == 0 ? appText("remote_hosts_settings.add_remote_host_19857b09e") : appText("remote_hosts_settings.edit_remote_host_f5fbd7413")).font(.title2.bold())
      Text(appText("remote_hosts_settings.only_identity_36c3209f3"))
        .foregroundStyle(.secondary)
      Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 14) {
        field(appText("chat_schedule.name_d44e9b3d3"), appText("remote_hosts_settings.example_office_2b2cca513"), $draft.name, "name",
              appText("remote_hosts_settings.abbreviations_used_chats_save_c1585e114"))
          .disabled(draft.revision != 0)
        field(appText("remote_hosts_settings.host_e87d9f23a"), appText("remote_hosts_settings.ip_hostname_2d72a36d7"), $draft.host, "host", appText("remote_hosts_settings.only_fill_remote_7b3f22f40"))
        field(appText("local_index_controls.port_e71ac32b5"), "22", $draft.port, "port", appText("remote_hosts_settings.port_which_239028bf9"))
        field(appText("common.user"), appText("remote_hosts_settings.remote_username_b4201ddbf"), $draft.user, "user", appText("remote_hosts_settings.fill_name_5fd3baac8"))
        field(appText("remote_hosts_settings.private_key_path_366ed8217"), appText("remote_hosts_settings.absolute_path_private_key_cd89b7157"), $draft.identity, "identity", appText("remote_hosts_settings.fill_full_path_e2230d784"))
        field(appText("remote_hosts_settings.known_hosts_path_bfd7ca692"), appText("remote_hosts_settings.absolute_path_known_hosts_e2ca40a6f"), $draft.knownHosts, "known-hosts",
              appText("remote_hosts_settings.local_file_check_1cedf5977"))
      }.textFieldStyle(.roundedBorder).disabled(working)
      if !issue.isEmpty {
        Text(issue).foregroundStyle(.red).textSelection(.enabled).accessibilityIdentifier("remote-host.issue")
      }
      HStack {
        Spacer()
        Button(appText("common.cancel")) { dismiss() }.keyboardShortcut(.cancelAction).disabled(working)
          .accessibilityIdentifier("remote-host.cancel")
        Button(working ? appText("remote_hosts_settings.saving_6bdb44350") : appText("remote_hosts_settings.save_remote_host_b05c3d3f8"), action: save)
          .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
          .disabled(working || store.busy || !store.configurationReady || draft.epoch != store.identityEpoch)
          .help(appText("remote_hosts_settings.saves_only_registration_inform_10c9c7958"))
          .accessibilityIdentifier("remote-host.save")
      }
    }.padding(24).frame(width: 580).interactiveDismissDisabled(working)
  }

  private func field(_ label: String, _ placeholder: String, _ value: Binding<String>,
                     _ id: String, _ hint: String) -> some View {
    GridRow {
      Text(label).help(hint)
      TextField(label, text: value, prompt: Text(placeholder))
        .labelsHidden().help(hint).accessibilityLabel(label).accessibilityHint(hint)
        .accessibilityIdentifier("remote-host." + id)
    }
  }

  private func save() {
    guard !working, !store.busy, store.configurationReady else { return }
    guard let request = draft.saveRequest(for: store.identityEpoch) else {
      issue = draft.validationIssue ?? appText("remote_hosts_settings.identity_changed_reopen_editor_68c8584a9")
      return
    }
    working = true
    issue = ""
    store.workspaceRequest(request, as: RegisteredRemoteHost.self) { reply in
      working = false
      if reply.ok, let value = reply.data { saved(value) }
      else { issue = remoteHostIssue(reply.error) }
    }
  }
}
