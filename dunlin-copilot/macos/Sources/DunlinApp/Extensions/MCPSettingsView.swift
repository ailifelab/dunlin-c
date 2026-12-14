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
  @State private var largeCatalog = false
  @State private var allowedTools = ""
  @State private var environment = ["ELECTRON_RUN_AS_NODE": "1"]
  @State private var resultLimit = 16384
  @State private var toolTimeoutMs = 15000
  @State private var explicitEmptyAllowlist = false
  private var selectedNames: [String]? {
    if allowedTools.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return explicitEmptyAllowlist ? [] : nil }
    return allowedTools.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }
  }
  private var formHasChanges: Bool {
    guard let existing = settings?.servers.first(where: { $0.serverName == name }) else { return true }
    return existing.transport != transport || existing.enabled != enabled
      || (existing.toolResultBytes ?? 16384) != resultLimit
      || (existing.toolCallTimeoutMs ?? 15000) != toolTimeoutMs
      || ((existing.messageBytes ?? 1048576) > 1048576) != largeCatalog
      || existing.allowedTools != selectedNames
      || (transport == "stdio" && (existing.command != command || existing.cwd != cwd || existing.args != arguments.split(separator: "\n").map(String.init) || existing.env != environment))
      || (transport == "streamable-http" && (existing.url != endpoint || (existing.authentication == "bearer") != bearer))
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text("连接外部工具服务器。启用的进程会在工具聊天开始时启动，每次工具调用仍需审批。")
      Text("MCP 客户端由原生 C 实现，外部插件独立安装并管理运行依赖。")
        .foregroundStyle(.secondary)
      ForEach(settings?.servers ?? []) { server in
        HStack {
          VStack(alignment: .leading) {
            Text(server.serverName).font(.headline)
            Text("\(server.transport) · \(server.enabled ? "已启用" : "已停用") · 单次结果 \((server.toolResultBytes ?? 16384) / 1024) KiB · 等待上限 \(server.toolCallTimeoutMs ?? 15000) ms").foregroundStyle(.secondary)
          }
          Spacer()
          Button("编辑") { edit(server) }
          if server.authentication == "bearer" {
            Button("凭据…") { credential = ""; credentialServer = server }
          }
          Button(server.enabled ? "停用" : "启用") { change(server, remove: false) }
          Button("移除") { change(server, remove: true) }
        }
      }
      HStack {
        Button("检查已保存的连接与工具列表") { probe() }.accessibilityIdentifier("mcp.probe")
        if working { ProgressView().controlSize(.small) }
      }
      if !probeIssue.isEmpty {
        Text(probeIssue).textSelection(.enabled).accessibilityIdentifier("mcp.probe-status")
      }
      ForEach(tools) { tool in Text(tool.alias).font(.system(.body, design: .monospaced)) }
      SettingsPanel("服务器连接") {
        HStack {
          Text("服务器名称").frame(width: 90, alignment: .leading)
          TextField("服务器名称", text: $name).labelsHidden().accessibilityIdentifier("mcp.name")
        }
        Picker("连接方式", selection: $transport) {
          Text("本机进程（stdio）").tag("stdio")
          Text("Streamable HTTP").tag("streamable-http")
        }
        if transport == "stdio" {
          HStack {
            Text("可执行文件").frame(width: 90, alignment: .leading)
            TextField("可执行文件的完整路径", text: $command).labelsHidden().accessibilityIdentifier("mcp.command")
          }
          HStack {
            Text("工作目录").frame(width: 90, alignment: .leading)
            TextField("工作目录的完整路径", text: $cwd)
          }
          Text("启动参数，每行一个；不会经过 shell 展开。")
          TextEditor(text: $arguments).settingsCodeField()
            .accessibilityIdentifier("mcp.args")
        } else {
          HStack {
            Text("服务器 URL").frame(width: 90, alignment: .leading)
            TextField("服务器 URL", text: $endpoint)
          }
          Toggle("使用 HTTPS Bearer 凭据", isOn: $bearer)
          if bearer { Text("保存服务器后，通过该服务器的“凭据…”按钮存入钥匙串。").foregroundStyle(.secondary) }
        }
        Toggle("启用此服务器", isOn: $enabled)
      }.textFieldStyle(.roundedBorder)
      SettingsPanel("工具与用量限制") {
        Toggle("允许大型工具目录", isOn: $largeCatalog)
        Text(largeCatalog ? "单条消息最多 4 MiB，完整目录最多 8 MiB。" : "单条消息最多 1 MiB，完整目录最多 2 MiB。")
          .font(.caption).foregroundStyle(.secondary)
        Text("允许的工具原名，每行一个；留空时仅接收小型目录。大型目录请只选择本次需要的工具。")
        TextEditor(text: $allowedTools).settingsCodeField()
          .accessibilityIdentifier("mcp.allowed-tools")
        if explicitEmptyAllowlist && selectedNames?.isEmpty == true {
          Text("当前允许列表为空，不向模型暴露工具。填写工具原名后保存才会启用。")
            .font(.caption).foregroundStyle(.secondary)
        }
        HStack {
          Text("工具响应等待上限（毫秒）").frame(width: 172, alignment: .leading)
          TextField("工具响应等待上限（毫秒）", value: $toolTimeoutMs, format: .number)
            .accessibilityIdentifier("mcp.timeout-ms")
        }
        Text("100–300000 毫秒。用于等待单次工具响应，不是工具的执行完成保证。超时后效果可能未知，不会自动重试；较长的浏览器任务可适当增加。")
          .font(.caption).foregroundStyle(.secondary)
        Picker("单次工具结果额度", selection: $resultLimit) {
          Text("16 KiB（默认）").tag(16384)
          Text("64 KiB").tag(65536)
          Text("128 KiB").tag(131072)
          Text("256 KiB").tag(262144)
          if ![16384,65536,131072,262144].contains(resultLimit) {
            Text("自定义 \(resultLimit) 字节").tag(resultLimit)
          }
        }.accessibilityIdentifier("mcp.result-limit")
        Text("增大结果额度会同步调整本轮消息与上下文的字节上限，仍受模型窗口和最多 4 MiB 的回合额度约束。超限结果不会自动重放。")
          .font(.caption).foregroundStyle(.secondary)
      }.textFieldStyle(.roundedBorder)
      Button("保存服务器") { add() }.accessibilityIdentifier("mcp.save")
        .disabled(!(100...300000).contains(toolTimeoutMs) || (transport != "stdio" && bearer && !endpoint.hasPrefix("https://")))
      if !issue.isEmpty { Text(issue).textSelection(.enabled) }
      Text("MCP 凭据在钥匙串中单独管理。请勿在启动参数中填写令牌。")
        .font(.caption).foregroundStyle(.secondary)
    }.disabled(working || store.busy || !store.configurationReady)
      .task { load() }
      .sheet(item: $credentialServer, onDismiss: { credential = "" }) { server in
        VStack(alignment: .leading, spacing: 12) {
          Text(server.serverName).font(.headline)
          if let url = server.url { Text(url).textSelection(.enabled) }
          SecureField("Bearer 令牌", text: $credential)
          HStack {
            Button("移除凭据", role: .destructive) { writeCredential(server, remove: true) }
            Spacer()
            Button("取消") { credentialServer = nil }
            Button("保存到钥匙串") { writeCredential(server, remove: false) }.disabled(credential.isEmpty)
          }
        }.padding(20).frame(minWidth: 460)
      }
      .onChange(of: formHasChanges) { _, changed in
        if changed && !working { issue = "有未保存的更改，当前生效额度见上方服务器列表。" }
      }
  }
  private func load() {
    working = true
    store.workspaceRequest(["op": "mcp.list"], as: NativeMCPSettings.self) { result in
      working = false
      if result.ok { settings = result.data } else { issue = result.error ?? "无法读取服务器设置。" }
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
        issue = actual.map { "已保存：\($0.serverName)，单次结果 \(($0.toolResultBytes ?? 16384) / 1024) KiB，下次工具聊天生效。" } ?? "已保存，下次工具聊天生效。"
      } else if result.ok {
        issue = "保存回执与提交不一致，请刷新核对；当前生效额度见上方服务器列表。"
      } else {
        issue = result.error == "mcp_pending_turn_requires_resolution" ? "未保存：仍有未结算回合，当前生效额度见上方服务器列表。请先在原聊天核对工具记录，使用恢复页的“结束回合并保留记录”，再保存设置；不会重放原调用。" : "未保存，请核对名称、完整路径和连接地址。"
      }
    }
  }
  private func add() {
    guard let settings, (100...300000).contains(toolTimeoutMs) else { return }
    let server = NativeMCPServer(serverName: name, transport: transport, enabled: enabled,
      command: transport == "stdio" ? command : nil,
      args: transport == "stdio" ? arguments.split(separator: "\n").map(String.init) : nil,
      env: transport == "stdio" ? environment : nil,
      cwd: transport == "stdio" ? cwd : nil,
      url: transport == "streamable-http" ? endpoint : nil,
      authentication: transport == "streamable-http" && bearer ? "bearer" : nil, toolCallTimeoutMs: toolTimeoutMs,
      messageBytes: largeCatalog ? 4194304 : 1048576,
      catalogBytes: largeCatalog ? 8388608 : 2097152, exposedBytes: 131072,
      allowedTools: selectedNames,
      toolResultBytes: resultLimit)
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
    largeCatalog = (server.messageBytes ?? 1048576) > 1048576
    allowedTools = (server.allowedTools ?? []).joined(separator: "\n")
    explicitEmptyAllowlist = server.allowedTools?.isEmpty == true
    resultLimit = server.toolResultBytes ?? 16384
    toolTimeoutMs = server.toolCallTimeoutMs ?? 15000
  }
  private func writeCredential(_ server: NativeMCPServer, remove: Bool) {
    guard !store.busy, let handle = store.handle, let endpoint = server.url else { return }
    let value = remove ? nil : credential
    guard value?.utf8.contains(0) != true else { issue = "凭据格式无效。"; return }
    credentialServer = nil; credential = ""; working = true
    let epoch = store.identityEpoch
    store.queue.async {
      let saved = dc_mcp_save_bearer(handle.raw, server.serverName, endpoint, value) != 0
      DispatchQueue.main.async {
        working = false
        guard epoch == store.identityEpoch else { return }
        issue = saved ? (remove ? "已移除凭据。" : "已保存到钥匙串。") : "无法更新凭据，请核对服务器、钥匙串和未完成的回合。"
      }
    }
  }
  private func probe() {
    working = true; probeIssue = ""; tools = []
    store.workspaceRequest(["op": "mcp.probe"], as: [NativeMCPTool].self) { result in
      working = false
      tools = result.data ?? []
      if result.ok { probeIssue = "连接检查完成，发现 \(tools.count) 个工具；尚未执行工具。" }
      else {
        switch result.error {
        case "mcp_connection_timeout":
          let server = result.diagnostic?.serverName.map { "「\($0)」" } ?? "MCP 服务器"
          let phase = result.diagnostic?.phase == "tools/list" ? "读取工具列表" : "建立会话"
          probeIssue = "\(server)\(phase)超时。服务恢复后可重新检查。"
        case "mcp_catalog_limit": probeIssue = "工具目录超过读取额度。可编辑服务器，明确启用大型目录后重试。"
        case "mcp_tool_selection_required": probeIssue = "目录较大，请从下列工具原名中选择允许的工具，填入允许列表后保存。"
        case "mcp_selected_tool_missing": probeIssue = "允许列表包含服务器未提供的工具，请核对下列工具原名。"
        case "mcp_credential_unavailable": probeIssue = "无法读取 MCP 凭据，请在服务器的“凭据…”中检查钥匙串。"
        case "mcp_auth_required": probeIssue = "MCP 服务器拒绝了当前认证，请核对连接和凭据。"
        case "mcp_tls_verification_failed": probeIssue = "MCP 服务器证书验证失败，请检查服务器地址、证书和系统信任设置。"
        default: probeIssue = "连接失败，请核对服务器路径、运行依赖和网络。"
        }
      }
    }
  }
}
