import CDesktop
import Foundation
import SwiftUI

struct NativeMCPServer: Codable, Identifiable, Equatable {
  var id: String { serverName }
  var serverName: String
  var transport: String
  var enabled: Bool
  var command: String?
  var args: [String]?
  var env: [String: String]?
  var cwd: String?
  var url: String?
  var authentication: String? = nil
  var toolCallTimeoutMs: Int?
  var messageBytes: Int?
  var catalogBytes: Int?
  var exposedBytes: Int?
  var allowedTools: [String]?
  var toolResultBytes: Int?
}
struct NativeMCPSettings: Decodable {
  var revision: Int64
  var servers: [NativeMCPServer]
}
struct NativeMCPTool: Decodable, Identifiable {
  var id: String { alias }
  var alias: String
  var serverName: String
}

// CLI 可独立设置每项额度。保留原始输入，避免非法文本回退到上一次的有效值后被保存。
struct NativeMCPLimitFields: Equatable {
  var timeout, result, message, catalog, exposed: String

  init(_ server: NativeMCPServer? = nil) {
    timeout = String(server?.toolCallTimeoutMs ?? 15000)
    result = String(server?.toolResultBytes ?? Int(DC_MCP_DEFAULT_RESULT_BYTES))
    message = String(server?.messageBytes ?? 1048576)
    catalog = String(server?.catalogBytes ?? 2097152)
    exposed = String(server?.exposedBytes ?? 131072)
  }

  var summary: String {
    appText("mcpsettings.waiting_ms_results_bytes_feab9a7df", "\(timeout)", "\(result)", "\(message)", "\(catalog)", "\(exposed)")
  }

  // 与 cli_desktop_number 和 dc_mcp_server_limits 同步，最终仍由 C 服务校验。
  var values: (timeout: Int, result: Int, message: Int, catalog: Int, exposed: Int)? {
    func number(_ text: String, _ range: ClosedRange<Int>) -> Int? {
      guard (1...10).contains(text.utf8.count), text.utf8.allSatisfy({ (48...57).contains($0) }),
            let n = Int(text), range.contains(n) else { return nil }
      return n
    }
    guard let timeout = number(timeout, 100...300000),
          let result = number(result, 256...Int(DC_MCP_MAX_RESULT_BYTES)),
          let message = number(message, 256...4194304),
          let catalog = number(catalog, 256...8388608), catalog >= message,
          let exposed = number(exposed, 256...1048576) else { return nil }
    return (timeout, result, message, catalog, exposed)
  }
}
private extension TextEditor {
  func settingsCodeField() -> some View {
    self.font(.body.monospaced())
      .scrollContentBackground(.hidden)
      .padding(8)
      .frame(minHeight: 80)
      .background(.primary.opacity(0.04), in: RoundedRectangle(cornerRadius: 8))
      .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(.primary.opacity(0.14)).allowsHitTesting(false))
  }
}

struct MCPSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var settings: NativeMCPSettings?
  @State private var working = false
  @State private var issue = ""
  @State private var probeIssue = ""
  @State private var tools: [NativeMCPTool] = []
  @State private var name = "tools"
  @State private var transport = "stdio"
  @State private var command = ""
  @State private var arguments = ""
  @State private var cwd = NSHomeDirectory()
  @State private var endpoint = "http://127.0.0.1:8080/mcp"
  @State private var bearer = false
  @State private var credentialServer: NativeMCPServer?
  @State private var credential = ""
  @State private var enabled = false
  @State private var limits = NativeMCPLimitFields()
  @State private var allowedTools = ""
  @State private var environment = ["ELECTRON_RUN_AS_NODE": "1"]
  @State private var showEnvironment = false
  @State private var explicitEmptyAllowlist = false
  private var selectedNames: [String]? {
    if explicitEmptyAllowlist { return [] }
    if allowedTools.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return nil }
    return allowedTools.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }
  }
  private var environmentChanged: Bool {
    guard transport == "stdio",
      let server = settings?.servers.first(where: { $0.serverName == name })
    else { return false }
    return server.env != environment
  }
  private var environmentFields: some View {
    VStack(alignment: .leading, spacing: 10) {
      Button { showEnvironment.toggle() } label: {
        Label(appText("mcpsettings.process_environment_afa4e3440", "\(environment.count)"), systemImage: showEnvironment ? "chevron.down" : "chevron.right")
      }.buttonStyle(.plain).accessibilityIdentifier("mcp.env.expand")
      if showEnvironment {
        Text(appText("mcpsettings.empty_value_removes_83473d93d"))
          .font(.caption).foregroundStyle(.secondary)
        ForEach(["ELECTRON_RUN_AS_NODE", "LANG", "LC_ALL", "HOME", "DSH_HOME", "TMPDIR", "PATH"], id: \.self) { key in
          HStack {
            Text(verbatim: key).font(.callout.monospaced()).frame(width: 166, alignment: .leading)
            TextField(key, text: Binding(
              get: { environment[key] ?? "" },
              set: { value in
                environment[key] = value.isEmpty ? nil : value
                enabled = false
              }), prompt: Text(key == "ELECTRON_RUN_AS_NODE" ? appText("mcpsettings.one_leave_empty_09faf51d0") : appText("mcpsettings.set_2f5f1d6fb")))
              .labelsHidden().accessibilityIdentifier("mcp.env." + key)
          }
        }
      }
      if environmentChanged {
        Text(appText("mcpsettings.process_environment_2f208d896"))
          .font(.callout).foregroundStyle(.secondary)
      }
    }
  }
  private var formHasChanges: Bool {
    guard let existing = settings?.servers.first(where: { $0.serverName == name }) else { return true }
    return existing.transport != transport || existing.enabled != enabled
      || NativeMCPLimitFields(existing) != limits
      || existing.allowedTools != selectedNames
      || (transport == "stdio" && (existing.command != command || existing.cwd != cwd || existing.args != arguments.split(separator: "\n").map(String.init) || existing.env != environment))
      || (transport == "streamable-http" && (existing.url != endpoint || (existing.authentication == "bearer") != bearer))
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text(appText("mcpsettings.connects_external_tool_servers_505cc8fd3"))
      Text(appText("mcpsettings.mcp_client_achieved_b817232a7"))
        .foregroundStyle(.secondary)
      ForEach(settings?.servers ?? []) { server in
        HStack {
          VStack(alignment: .leading) {
            Text(server.serverName).font(.headline)
            Text("\(server.transport) · \(server.enabled ? appText("interface.active") : appText("extensions.disabled_a8c3698b5"))")
            Text(NativeMCPLimitFields(server).summary).font(.caption).foregroundStyle(.secondary)
              .fixedSize(horizontal: false, vertical: true)
          }
          Spacer()
          Button(appText("agent_collaboration.edit_051836569")) { edit(server) }
            .accessibilityIdentifier("mcp.edit." + server.serverName)
          if server.authentication == "bearer" {
            Button(appText("mcpsettings.evidence_d30efc0b0")) { credential = ""; credentialServer = server }
          }
          Button(server.enabled ? appText("extensions.disable_4e6fd0e28") : appText("extensions.enable_f4f0ead11")) { change(server, remove: false) }
            .accessibilityIdentifier("mcp.toggle." + server.serverName)
          Button(appText("mcpsettings.remove_6135d4159")) { change(server, remove: true) }
            .accessibilityIdentifier("mcp.remove." + server.serverName)
        }
      }
      HStack {
        Button(appText("mcpsettings.check_list_saved_connections_371b3f929")) { probe() }.accessibilityIdentifier("mcp.probe")
        if working { ProgressView().controlSize(.small) }
      }
      if !probeIssue.isEmpty {
        Text(probeIssue).textSelection(.enabled).accessibilityIdentifier("mcp.probe-status")
      }
      ForEach(tools) { tool in Text(tool.alias).font(.system(.body, design: .monospaced)) }
      SettingsPanel(appText("mcpsettings.server_connection_45f971fd8")) {
        HStack {
          Text(appText("mcpsettings.server_name_ec79bfcf6")).frame(width: 90, alignment: .leading)
          TextField(appText("mcpsettings.server_name_ec79bfcf6"), text: $name).labelsHidden().accessibilityIdentifier("mcp.name")
        }
        Picker(appText("mcpsettings.connection_485a26050"), selection: $transport) {
          Text(appText("mcpsettings.local_process_stdio_3ab7c1d41")).tag("stdio")
          Text("Streamable HTTP").tag("streamable-http")
        }.accessibilityIdentifier("mcp.transport")
        if transport == "stdio" {
          HStack {
            Text(appText("mcpsettings.executable_8db734884")).frame(width: 90, alignment: .leading)
            TextField(appText("mcpsettings.full_path_executable_file_915e0ceb7"), text: $command).labelsHidden().accessibilityIdentifier("mcp.command")
          }
          HStack {
            Text(appText("mcpsettings.working_directory_3db7b06b5")).frame(width: 90, alignment: .leading)
            TextField(appText("mcpsettings.full_path_work_a5463d1a3"), text: $cwd)
              .accessibilityIdentifier("mcp.cwd")
          }
          Text(appText("mcpsettings.starts_parameter_one_per_8625f5775"))
          TextEditor(text: $arguments).settingsCodeField()
            .accessibilityIdentifier("mcp.args")
          environmentFields
        } else {
          HStack {
            Text(appText("mcpsettings.server_url_ee58ddc56")).frame(width: 90, alignment: .leading)
            TextField(appText("mcpsettings.server_url_ee58ddc56"), text: $endpoint)
              .accessibilityIdentifier("mcp.url")
          }
          Toggle(appText("mcpsettings.use_https_bearer_certificate_592948259"), isOn: $bearer)
          if bearer { Text(appText("mcpsettings.after_saving_server_6baaeaa01")).foregroundStyle(.secondary) }
        }
        Toggle(appText("mcpsettings.enable_server_d7c880e49"), isOn: $enabled)
          .disabled(environmentChanged).accessibilityIdentifier("mcp.enabled")
      }.textFieldStyle(.roundedBorder)
      SettingsPanel(appText("mcpsettings.tools_usage_limits_10112d87b")) {
        HStack {
          Text(appText("mcpsettings.message_directory_preset_30e87ca8c"))
          Button(appText("mcpsettings.default_mib_b86e08d86")) { limits.message = "1048576"; limits.catalog = "2097152" }
          Button(appText("mcpsettings.large_mib_5c713a7a2")) { limits.message = "4194304"; limits.catalog = "8388608" }
        }
        limitField(appText("mcpsettings.single_message_bytes_2f643bfa6"), $limits.message, "256–4194304", "mcp.message-bytes")
        limitField(appText("mcpsettings.full_tool_directory_bytes_8e1fd8453"), $limits.catalog, "256–8388608", "mcp.catalog-bytes")
        limitField(appText("mcpsettings.tool_definitions_provided_mode_c5eb797f5"), $limits.exposed, "256–1048576", "mcp.exposed-bytes")
        Toggle(appText("mcpsettings.do_disclose_any_tools_1e201e12b"), isOn: $explicitEmptyAllowlist).accessibilityIdentifier("mcp.allow.none")
        if !explicitEmptyAllowlist {
          Text(appText("mcpsettings.fills_original_name_3aa052b45"))
          TextEditor(text: $allowedTools).settingsCodeField()
            .accessibilityIdentifier("mcp.allowed-tools")
        }
        limitField(appText("mcpsettings.tool_response_waiting_limit_ms_160e26e4d"), $limits.timeout, "100–300000", "mcp.timeout-ms")
        Text(appText("mcpsettings.milliseconds_waiting_single_to_d2dfe7e40"))
          .font(.caption).foregroundStyle(.secondary)
        limitField(appText("mcpsettings.single_tool_results_bytes_d7cb18b31"), $limits.result, "256–\(DC_MCP_MAX_RESULT_BYTES)", "mcp.result-bytes")
        Menu(appText("mcpsettings.level_results_single_575d88754")) {
          Button(appText("mcpsettings.kib_default_460bc2c55")) { limits.result = String(DC_MCP_DEFAULT_RESULT_BYTES) }
          Button("64 KiB") { limits.result = "65536" }
          Button("128 KiB") { limits.result = "131072" }
          Button("256 KiB") { limits.result = String(DC_MCP_MAX_RESULT_BYTES) }
        }.fixedSize().accessibilityIdentifier("mcp.result-limit")
        if limits.values == nil {
          Text(appText("mcpsettings.enter_integer_decimal_number_e7725f678"))
            .foregroundStyle(.red).accessibilityIdentifier("mcp.limits-error")
        }
        Text(appText("mcpsettings.increases_amount_bbacd17fe"))
          .font(.caption).foregroundStyle(.secondary)
      }.textFieldStyle(.roundedBorder)
      Button(appText("mcpsettings.save_server_5cd0696d4")) { add() }.accessibilityIdentifier("mcp.save")
        .disabled(limits.values == nil || (transport != "stdio" && bearer && !endpoint.hasPrefix("https://")))
      if !issue.isEmpty { Text(issue).textSelection(.enabled) }
      Text(appText("mcpsettings.mcp_certificate_managed_a62e2b61f"))
        .font(.caption).foregroundStyle(.secondary)
    }.disabled(working || store.busy || !store.configurationReady)
      .task { load() }
      .sheet(item: $credentialServer, onDismiss: { credential = "" }) { server in
        VStack(alignment: .leading, spacing: 12) {
          Text(server.serverName).font(.headline)
          if let url = server.url { Text(url).textSelection(.enabled) }
          SecureField(appText("mcpsettings.bearer_token_5359e77b7"), text: $credential)
          HStack {
            Button(appText("mcpsettings.remove_certificate_f0a16e430"), role: .destructive) { writeCredential(server, remove: true) }
            Spacer()
            Button(appText("common.cancel")) { credentialServer = nil }
            Button(appText("mcpsettings.save_keystring_34c545bc7")) { writeCredential(server, remove: false) }.disabled(credential.isEmpty)
          }
        }.padding(20).frame(minWidth: 460)
      }
      .onChange(of: formHasChanges) { _, changed in
        if changed && !working { issue = appText("mcpsettings.are_unsaved_changes_current_level_1a24cb11d") }
      }
  }
  private func limitField(_ title: String, _ text: Binding<String>, _ range: String, _ identifier: String) -> some View {
    HStack {
      Text(title).frame(width: 202, alignment: .leading)
      TextField(title, text: text).labelsHidden().textFieldStyle(.roundedBorder)
        .accessibilityIdentifier(identifier)
      Text(range).font(.caption).foregroundStyle(.secondary).frame(width: 104, alignment: .leading)
    }
  }
  private func load() {
    working = true
    store.workspaceRequest(["op": "mcp.list"], as: NativeMCPSettings.self) { result in
      working = false
      if result.ok { settings = result.data } else { issue = result.error ?? appText("mcpsettings.couldnt_load_server_settings_7e88732e0") }
    }
  }
  private func save(_ rows: [NativeMCPServer]) {
    guard let settings, let data = try? JSONEncoder().encode(rows),
      let values = try? JSONSerialization.jsonObject(with: data) else { return }
    working = true; issue = ""; probeIssue = ""; tools = []
    store.workspaceRequest(["op": "mcp.save", "revision": settings.revision, "servers": values], as: NativeMCPSettings.self) { result in
      working = false
      if let actual = result.data { self.settings = actual }
      if result.ok, result.data?.servers == rows {
        let actual = result.data?.servers.first { $0.serverName == name }
        issue = actual.map { appText("mcpsettings.next_tool_chat_effective_b3551bfde", "\($0.serverName)", "\(NativeMCPLimitFields($0).summary)") } ?? appText("mcpsettings.saved_next_tool_chat_f5739900c")
      } else if result.ok {
        issue = appText("mcpsettings.saves_receipt_does_c284a5cf6")
      } else if result.error == "mcp_environment_invalid" {
        issue = appText("mcpsettings.saved_check_02bbe9258")
      } else if result.error == "mcp_environment_requires_disable" {
        issue = appText("mcpsettings.unsaved_uncheck_before_changin_99470f3d6")
      } else {
        issue = result.error == "mcp_pending_turn_requires_resolution" ? appText("mcpsettings.unsaved_there_still_open_702fe68f6") : appText("mcpsettings.saved_check_name_7975f9c65")
      }
    }
  }
  private func add() {
    guard let settings, let values = limits.values else { return }
    let server = NativeMCPServer(serverName: name, transport: transport, enabled: enabled,
      command: transport == "stdio" ? command : nil,
      args: transport == "stdio" ? arguments.split(separator: "\n").map(String.init) : nil,
      env: transport == "stdio" ? environment : nil,
      cwd: transport == "stdio" ? cwd : nil,
      url: transport == "streamable-http" ? endpoint : nil,
      authentication: transport == "streamable-http" && bearer ? "bearer" : nil, toolCallTimeoutMs: values.timeout,
      messageBytes: values.message, catalogBytes: values.catalog, exposedBytes: values.exposed,
      allowedTools: selectedNames, toolResultBytes: values.result)
    save(settings.servers.filter { $0.serverName != name } + [server])
  }
  private func change(_ server: NativeMCPServer, remove: Bool) {
    guard let settings else { return }
    var rows = settings.servers.filter { $0.serverName != server.serverName }
    if !remove { var updated = server; updated.enabled.toggle(); rows.append(updated) }
    save(rows)
  }
  private func edit(_ server: NativeMCPServer) {
    name = server.serverName; transport = server.transport; enabled = server.enabled
    command = server.command ?? ""; cwd = server.cwd ?? NSHomeDirectory()
    arguments = (server.args ?? []).joined(separator: "\n"); endpoint = server.url ?? ""
    bearer = server.authentication == "bearer"
    environment = server.env ?? [:]
    limits = NativeMCPLimitFields(server)
    allowedTools = (server.allowedTools ?? []).joined(separator: "\n")
    explicitEmptyAllowlist = server.allowedTools?.isEmpty == true
  }
  private func writeCredential(_ server: NativeMCPServer, remove: Bool) {
    guard !store.busy, let handle = store.handle, let endpoint = server.url else { return }
    let value = remove ? nil : credential
    guard value?.utf8.contains(0) != true else { issue = appText("mcpsettings.certificate_format_invalid_46fb95da6"); return }
    credentialServer = nil; credential = ""; working = true
    let epoch = store.identityEpoch
    store.queue.async {
      let saved = dc_mcp_save_bearer(handle.raw, server.serverName, endpoint, value) != 0
      DispatchQueue.main.async {
        working = false
        guard epoch == store.identityEpoch else { return }
        issue = saved ? (remove ? appText("mcpsettings.certificate_removed_fb338d4ef") : appText("mcpsettings.saved_key_string_3852ea9b4")) : appText("mcpsettings.could_update_certificate_80b25cc95")
      }
    }
  }
  private func probe() {
    working = true; probeIssue = ""; tools = []
    store.workspaceRequest(["op": "mcp.probe"], as: [NativeMCPTool].self) { result in
      working = false
      tools = result.data ?? []
      if result.ok { probeIssue = appText("mcpsettings.connection_check_completed_too_9e31d8298", "\(tools.count)") }
      else {
        switch result.error {
        case "mcp_connection_timeout":
          let server = result.diagnostic?.serverName.map { "「\($0)」" } ?? appText("mcpsettings.mcp_servers_a203f86cf")
          let phase = result.diagnostic?.phase == "tools/list" ? appText("mcpsettings.read_tool_list_8c9ac50dc") : appText("mcpsettings.create_chat_e51a65f4f")
          probeIssue = appText("mcpsettings.re_check_989455599", "\(server)", "\(phase)")
        case "mcp_catalog_limit": probeIssue = appText("mcpsettings.tool_directory_exceeds_64191635e")
        case "mcp_tool_selection_required": probeIssue = appText("mcpsettings.directory_larger_select_25af2d73e")
        case "mcp_selected_tool_missing": probeIssue = appText("mcpsettings.allows_list_include_368202284")
        case "mcp_credential_unavailable": probeIssue = appText("mcpsettings.possible_85e009520")
        case "mcp_auth_required": probeIssue = appText("mcpsettings.server_rejected_cf5f3e3cf")
        case "mcp_tls_verification_failed": probeIssue = appText("mcpsettings.mcp_server_certificate_authent_fafbb3f94")
        default: probeIssue = appText("mcpsettings.connection_failed_checking_ser_baff0b085")
        }
      }
    }
  }
}
